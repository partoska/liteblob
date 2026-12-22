/*
 * LiteBlob - Simple, streaming object storage.
 * Copyright (C) 2024-2026 Fabrika Charvat s.r.o. All rights reserved.
 * Developed by Partoska Laboratory team, <https://lab.partoska.com>
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as
 * published by the Free Software Foundation, either version 3 of the
 * License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 *
 * You can contact the author(s) via email at ask <at> partoska.com.
 */

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

// liteblob::client against an in-process server.

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <liteblob/liteblob.hpp>
#include <liteblob/testing/lbtest.hpp>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "http.hpp"
#include "http_util.hpp"
#include "sha256.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Private
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

namespace fs = std::filesystem;
using liteblob::errc;

// A server on a fresh store, removed afterwards.
struct fixture
{
  explicit fixture (liteblob::config cfg = {}) : root (make_root ())
  {
    cfg.store = (root / "store").string ();
    cfg.meta = (root / "meta").string ();
    server = std::make_unique<testhttp::running_server> (cfg);
  }
  ~fixture ()
  {
    server.reset ();
    std::error_code ec;
    fs::remove_all (root, ec);
  }

  liteblob::client
  client (std::string token = {}) const
  {
    liteblob::client_config c;
    c.url = url ();
    c.token = std::move (token);
    return liteblob::client::open (c).value ();
  }

  std::string
  url () const
  {
    return "http://127.0.0.1:" + std::to_string (server->port ());
  }

  static fs::path
  make_root ()
  {
    return fs::temp_directory_path ()
           / ("liteblob-client-" + std::to_string (std::random_device{}()));
  }

  fs::path root;
  std::unique_ptr<testhttp::running_server> server;
};

liteblob::client_write_options
with (liteblob::tag_map tags, std::string type = {})
{
  liteblob::client_write_options o;
  o.tags = std::move (tags);
  o.content_type = std::move (type);
  return o;
}

liteblob::result<liteblob::client>
open_url (const std::string &url)
{
  liteblob::client_config c;
  c.url = url;
  return liteblob::client::open (c);
}

liteblob::list_query
query (std::size_t limit, liteblob::tag_map tags = {})
{
  liteblob::list_query q;
  q.limit = limit;
  q.tags = std::move (tags);
  return q;
}

std::string
sha (std::string_view data)
{
  liteblob::sha256 h;
  h.update (data.data (), data.size ());
  return h.hex_digest ();
}

// A source that hands out pieces, or the error of a piece without text.
liteblob::body_source
pieces (std::vector<std::optional<std::string>> list)
{
  auto at = std::make_shared<std::size_t> (0);
  auto all = std::make_shared<std::vector<std::optional<std::string>>> (
      std::move (list));
  return
      [at, all] (char *buf, std::size_t cap) -> liteblob::result<std::size_t>
        {
          if (*at == all->size ())
            {
              return std::size_t{ 0 };
            }
          const auto &piece = (*all)[(*at)++];
          if (!piece)
            {
              return liteblob::fail (errc::io, "source failed");
            }
          LB_REQUIRE (piece->size () <= cap);
          std::copy (piece->begin (), piece->end (), buf);
          return piece->size ();
        };
}

// A server that answers GET with one byte, and DELETE by closing the
// connection without an answer, as when the answer is lost after the
// server made the change.
class lossy_server
{
public:
  explicit lossy_server (bool close_after_get)
      : _close_after_get (close_after_get), _thread ([this] { run (); })
  {
  }
  ~lossy_server ()
  {
    _stop = true;
    testhttp::net::ip::tcp::socket wake (_ioc);
    boost::system::error_code ec;
    wake.connect (_acceptor.local_endpoint (), ec);
    _thread.join ();
  }

  std::string
  url () const
  {
    return "http://127.0.0.1:"
           + std::to_string (_acceptor.local_endpoint ().port ());
  }

  std::atomic<int> deletes{ 0 };
  std::atomic<int> connections{ 0 };

private:
  void
  run ()
  {
    namespace http = testhttp::http;
    while (!_stop)
      {
        testhttp::net::ip::tcp::socket s (_ioc);
        boost::system::error_code ec;
        _acceptor.accept (s, ec);
        if (ec || _stop)
          {
            return;
          }
        ++connections;
        testhttp::beast::flat_buffer buffer;
        for (;;)
          {
            http::request<http::string_body> req;
            http::read (s, buffer, req, ec);
            if (ec)
              {
                break;
              }
            if (req.method () == http::verb::delete_)
              {
                ++deletes;
                break;
              }
            http::response<http::string_body> res{ http::status::ok, 11 };
            res.set (http::field::content_type, "application/octet-stream");
            res.body () = "x";
            res.keep_alive (true);
            res.prepare_payload ();
            http::write (s, res, ec);
            if (ec || _close_after_get)
              {
                break;
              }
          }
        s.close (ec);
      }
  }

  bool _close_after_get;
  std::atomic<bool> _stop{ false };
  testhttp::net::io_context _ioc;
  testhttp::net::ip::tcp::acceptor _acceptor{
    _ioc, { testhttp::net::ip::make_address ("127.0.0.1"), 0 }
  };
  std::thread _thread;
};

// More than the system takes at once (4 MiB on Linux and macOS).
constexpr std::size_t SLOW_UPLOAD = 12 << 20;

// Answers one GET with ten bytes, one every 60 ms, and stops after five
// when it is to go silent; reads one upload slowly.
void
slow_peer (testhttp::tcp::acceptor &acceptor, bool silent)
{
  namespace net = testhttp::net;
  const auto wait = [] (int ms)
    { std::this_thread::sleep_for (std::chrono::milliseconds (ms)); };
  testhttp::beast::error_code ec;
  auto s = acceptor.accept ();
  std::vector<char> piece (64 * 1024);
  std::string head;
  while (!ec && head.find ("\r\n\r\n") == std::string::npos)
    {
      head.append (piece.data (), s.read_some (net::buffer (piece), ec));
    }
  if (head.starts_with ("GET"))
    {
      net::write (s,
                  net::buffer (std::string (
                      "HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\n")),
                  ec);
      for (int i = 0; i < (silent ? 5 : 10); ++i)
        {
          wait (60);
          net::write (s, net::buffer ("x", 1), ec);
        }
      wait (silent ? 1000 : 0);
      return;
    }
  std::size_t left = SLOW_UPLOAD - (head.size () - head.find ("\r\n\r\n") - 4);
  const auto start = std::chrono::steady_clock::now ();
  while (!ec && left > 0)
    {
      left -= std::min (left, s.read_some (net::buffer (piece), ec));
      // 10 MiB/s, but quick at the end: the client waits for the answer
      // while the system still sends what it has taken.
      if (left > (4 << 20))
        {
          std::this_thread::sleep_until (
              start
              + std::chrono::milliseconds ((SLOW_UPLOAD - left) / (10 << 10)));
        }
    }
  net::write (
      s,
      net::buffer (std::string ("HTTP/1.1 201 Created\r\nLocation: "
                                "/0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1\r\n"
                                "Content-Length: 0\r\n\r\n")),
      ec);
}

} // namespace

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Tests
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

LB_TEST (client_sends_and_reads_filenames)
{
  fixture f;
  auto c = f.client ();
  liteblob::client_write_options o;
  o.filename = "caf\xc3\xa9 \"1\" 100%.txt";
  const auto made = c.create ("hello", o).value ();
  LB_CHECK_EQ (made.filename, o.filename);
  LB_CHECK_EQ (c.head (made.id).value ().filename, o.filename);
  auto d = c.get (made.id).value ();
  LB_CHECK_EQ (d.info ().filename, o.filename);
  LB_CHECK_EQ (d.read_all ().value (), "hello");
  c.list ({},
          [&] (const liteblob::object_info &info)
            {
              LB_CHECK_EQ (info.filename, o.filename);
              return true;
            })
      .value ();

  o.filename = "a\r\nx: y";
  LB_CHECK (c.create ("hello", o).code () == liteblob::errc::invalid);
}

LB_TEST (client_round_trip)
{
  fixture f;
  auto c = f.client ();

  auto made
      = c.create ("hello", with ({ { "kind", "greeting" } }, "text/plain"));
  LB_REQUIRE (made.ok ());
  LB_CHECK (liteblob::validate_uuid (made->id));
  LB_CHECK_EQ (made->size, 5u);
  LB_CHECK_EQ (made->sha256, sha ("hello"));
  LB_CHECK_EQ (made->content_type, "text/plain");
  LB_CHECK_EQ (made->tags.at ("kind"), "greeting");
  LB_CHECK (made->created_ms > 0);

  auto head = c.head (made->id);
  LB_REQUIRE (head.ok ());
  LB_CHECK_EQ (head->size, 5u);
  LB_CHECK_EQ (head->sha256, made->sha256);
  LB_CHECK_EQ (head->tags.at ("kind"), "greeting");

  auto down = c.get (made->id);
  LB_REQUIRE (down.ok ());
  LB_CHECK_EQ (down->info ().content_type, "text/plain");
  LB_CHECK_EQ (down->remaining (), 5u);
  LB_CHECK_EQ (down->read_all ().value (), "hello");

  auto replaced = c.put (made->id, "bye", with ({ { "kind", "farewell" } }));
  LB_REQUIRE (replaced.ok ());
  LB_CHECK_EQ (replaced->size, 3u);
  LB_CHECK_EQ (c.get (made->id)->read_all ().value (), "bye");

  auto tagged = c.update_tags (made->id, { { "album", "x" } }, { "kind" });
  LB_REQUIRE (tagged.ok ());
  LB_CHECK_EQ (tagged->tags.size (), 1u);
  LB_CHECK_EQ (tagged->tags.at ("album"), "x");

  auto page = c.list ();
  LB_REQUIRE (page.ok ());
  LB_REQUIRE_EQ (page->objects.size (), 1u);
  LB_CHECK_EQ (page->objects[0].id, made->id);
  LB_CHECK (page->next.empty ());

  LB_CHECK (c.remove (made->id).ok ());
  LB_CHECK_EQ (c.get (made->id).code (), errc::not_found);
  LB_CHECK_EQ (c.head (made->id).code (), errc::not_found);
  LB_CHECK_EQ (c.remove (made->id).code (), errc::not_found);
  LB_CHECK (c.info ().value ().find ("\"plugin\"") != std::string::npos);
  LB_CHECK (c.confirm ().ok ());
}

LB_TEST (client_uploads_change_nothing_unless_whole)
{
  fixture f;
  auto c = f.client ();
  const std::string id = "0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1";
  LB_REQUIRE (c.put (id, "aaa").ok ());
  // The source fails, or gives more, after the declared size: the server
  // must not have all of it yet.
  LB_CHECK (!c.put (id, pieces ({ "new", std::nullopt }), 3).ok ());
  LB_CHECK (!c.put (id, pieces ({ "new", "!" }), 3).ok ());
  LB_CHECK (!c.put (id, pieces ({ std::nullopt }), 0).ok ());
  LB_CHECK (!c.put (id, pieces ({ "x" }), 0).ok ());
  LB_CHECK (!c.create (pieces ({ "new", std::nullopt }), 3).ok ());
  LB_CHECK (!c.put (id, pieces ({ "new", std::nullopt }), std::nullopt).ok ());
  LB_CHECK_EQ (c.get (id)->read_all ().value (), "aaa");
  LB_CHECK_EQ (c.list ().value ().objects.size (), 1u);

  LB_CHECK (c.put (id, pieces ({ "ne", "w" }), 3).ok ());
  LB_CHECK_EQ (c.get (id)->read_all ().value (), "new");
  LB_CHECK (c.put (id, pieces ({}), 0).ok ());
  LB_CHECK_EQ (c.get (id)->read_all ().value (), "");

  // A new object has nothing to match.
  liteblob::client_write_options o;
  o.if_match = "\"x\"";
  LB_CHECK_EQ (c.create ("new", o).code (), errc::invalid);
  LB_CHECK_EQ (c.list ().value ().objects.size (), 1u);
}

LB_TEST (client_sends_no_change_twice)
{
  const std::string id = "0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1";
  {
    // The answer to a DELETE is lost: it may have been made, and somebody
    // may have stored the object again since. It is not sent again.
    lossy_server s (false);
    auto c = open_url (s.url ()).value ();
    LB_CHECK_EQ (c.get (id)->read_all ().value (), "x");
    const auto removed = c.remove (id);
    LB_CHECK_EQ (removed.code (), errc::io);
    LB_CHECK_EQ (s.deletes.load (), 1);
  }
  {
    // A connection the server has closed is not used for the next request.
    lossy_server s (true);
    auto c = open_url (s.url ()).value ();
    LB_CHECK_EQ (c.get (id)->read_all ().value (), "x");
    std::this_thread::sleep_for (std::chrono::milliseconds (50));
    LB_CHECK_EQ (c.get (id)->read_all ().value (), "x");
    LB_CHECK_EQ (s.connections.load (), 2);
  }
}

LB_TEST (client_streams_without_a_size)
{
  fixture f;
  auto c = f.client ();
  const std::string piece (100000, 'z');
  int left = 5;
  const liteblob::body_source source
      = [&] (char *buf, std::size_t cap) -> liteblob::result<std::size_t>
    {
      if (left == 0)
        {
          return std::size_t{ 0 };
        }
      --left;
      const std::size_t n = std::min (cap, piece.size ());
      std::copy_n (piece.data (), n, buf);
      return n;
    };
  auto info = c.create (source, std::nullopt);
  LB_REQUIRE (info.ok ());
  const std::size_t chunk = std::min<std::size_t> (
      liteblob::client_config{}.buffer, piece.size ());
  LB_CHECK_EQ (info->size, 5u * chunk);
  LB_CHECK_EQ (c.get (info->id)->read_all ().value (),
               std::string (5 * chunk, 'z'));

  // A source that fails aborts the upload; the client stays usable.
  const liteblob::body_source broken
      = [] (char *, std::size_t) -> liteblob::result<std::size_t>
    { return liteblob::fail (errc::io, "disk gone"); };
  auto bad = c.create (broken, 10);
  LB_CHECK_EQ (bad.code (), errc::io);
  LB_CHECK_EQ (c.list ().value ().objects.size (), 1u);
}

LB_TEST (client_ranges_and_empty_objects)
{
  fixture f;
  auto c = f.client ();
  auto info = c.create ("0123456789").value ();
  auto part = c.get (info.id, 2, 3);
  LB_REQUIRE (part.ok ());
  LB_CHECK_EQ (part->info ().size, 10u);
  LB_CHECK_EQ (part->read_all ().value (), "234");
  LB_CHECK_EQ (c.get (info.id, 7)->read_all ().value (), "789");
  LB_CHECK_EQ (c.get (info.id, 20).code (), errc::invalid);

  auto empty = c.create ("").value ();
  auto down = c.get (empty.id);
  LB_REQUIRE (down.ok ());
  LB_CHECK_EQ (down->read_all ().value (), "");
  LB_CHECK_EQ (c.head (empty.id)->size, 0u);
}

LB_TEST (client_ranges_past_the_end)
{
  fixture f;
  auto c = f.client ();
  auto made = c.create ("01234567");
  LB_REQUIRE (made.ok ());
  // A length past the largest offset reads to the end.
  auto part = c.get (made->id, 4, UINT64_MAX);
  LB_REQUIRE (part.ok ());
  std::string got;
  char buf[16];
  for (;;)
    {
      auto n = part->read (buf, sizeof buf);
      LB_REQUIRE (n.ok ());
      if (*n == 0)
        {
          break;
        }
      got.append (buf, *n);
    }
  LB_CHECK_EQ (got, "4567");
}

LB_TEST (client_conditions_and_digests)
{
  fixture f;
  auto c = f.client ();
  const std::string id = "0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1";
  auto v1 = c.put (id, "aaa");
  LB_REQUIRE (v1.ok ());
  LB_CHECK_EQ (v1->sha256, sha ("aaa"));
  LB_CHECK_EQ (v1->version.size (), 16u);

  // The server refuses a body that is not the one expected.
  liteblob::client_write_options o;
  o.sha256 = sha ("ccc");
  LB_CHECK_EQ (c.put (id, "bbb", o).code (), errc::invalid);
  LB_CHECK_EQ (c.head (id).value ().sha256, sha ("aaa"));

  // If-Match guards replaces, tag changes and deletes.
  const std::string etag = "\"" + v1->version + "\"";
  o.sha256 = sha ("bbb");
  o.if_match = etag;
  auto v2 = c.put (id, "bbb", o);
  LB_REQUIRE (v2.ok ());
  LB_CHECK_EQ (c.put (id, "zzz", o).code (), errc::precondition);
  LB_CHECK_EQ (c.update_tags (id, { { "a", "1" } }, {}, etag).code (),
               errc::precondition);
  LB_CHECK_EQ (c.remove (id, etag).code (), errc::precondition);
  LB_CHECK (c.remove (id, "\"" + v2->version + "\"").ok ());
}

LB_TEST (client_errors)
{
  liteblob::config cfg;
  cfg.limit = 100;
  cfg.token = "secret";
  fixture f (cfg);

  auto anonymous = f.client ();
  LB_CHECK_EQ (anonymous.create ("x").code (), errc::denied);
  LB_CHECK_EQ (anonymous.list ().code (), errc::denied);

  auto c = f.client ("secret");
  LB_CHECK_EQ (c.create (std::string (101, 'x')).code (), errc::too_large);
  // The connection survives the refusal.
  auto info = c.create ("x");
  LB_REQUIRE (info.ok ());
  LB_CHECK_EQ (c.put (info->id, "y", {}, liteblob::write_mode::create).code (),
               errc::exists);
  LB_CHECK_EQ (c.put ("not-a-uuid", "y").code (), errc::invalid);
  LB_CHECK_EQ (c.create ("x", with ({ { "bad name", "v" } })).code (),
               errc::invalid);
  LB_CHECK_EQ (c.update_tags (info->id, { { "bad name", "v" } }).code (),
               errc::invalid);
  LB_CHECK_EQ (c.update_tags (info->id, { { "ok", "bad value" } }).code (),
               errc::invalid);
  LB_CHECK_EQ (c.update_tags (info->id, {}, { "bad name" }).code (),
               errc::invalid);
  // HEAD has no creation time, so JSON leaves it out.
  auto meta = c.head (info->id);
  LB_REQUIRE (meta.ok ());
  LB_CHECK_EQ (liteblob::http_util::json_object (*meta).find ("created"),
               std::string::npos);

  LB_CHECK_EQ (open_url ("https://example.com").code (), errc::unsupported);
  LB_CHECK_EQ (open_url ("http://u:p@host").code (), errc::invalid);
  LB_CHECK_EQ (open_url ("ftp://host").code (), errc::invalid);
  LB_CHECK (open_url ("http://[::1]:8081/x/").ok ());

  // Nothing listens on port 1.
  auto nowhere = open_url ("http://127.0.0.1:1").value ();
  LB_CHECK_EQ (nowhere.list ().code (), errc::io);
}

LB_TEST (client_makes_urls)
{
  const std::string id = "0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1";
  for (const auto &[base, expected] :
       std::vector<std::pair<std::string, std::string>>{
           { "http://127.0.0.1:8081", "http://127.0.0.1:8081/" },
           { "http://127.0.0.1:8081/", "http://127.0.0.1:8081/" },
           { "http://blobs.internal", "http://blobs.internal/" },
           { "http://[::1]:8081/files//", "http://[::1]:8081/files/" } })
    {
      liteblob::client_config cfg;
      cfg.url = base;
      cfg.token = "s3cret";
      auto c = liteblob::client::open (cfg);
      LB_REQUIRE (c.ok ());
      LB_CHECK_EQ (c->url (id), expected + id);
    }
}

LB_TEST (client_lists_damaged_objects)
{
  fixture f; // With its cache: the check is about the storage.
  auto c = f.client ();
  std::vector<std::string> ids;
  for (int i = 0; i < 5; ++i)
    {
      ids.push_back (c.create ("body").value ().id);
      LB_CHECK_EQ (c.get (ids.back ())->read_all ().value (), "body");
    }
  // The body of one is lost, that of another cut short.
  for (const int i : { 1, 4 })
    {
      for (const auto &e :
           std::filesystem::recursive_directory_iterator (f.root / "store"))
        {
          if (e.path ().filename ().string ().rfind (ids[i], 0) == 0)
            {
              if (i == 1)
                {
                  std::filesystem::remove (e.path ());
                }
              else
                {
                  std::filesystem::resize_file (e.path (), 1);
                }
              break;
            }
        }
    }
  LB_CHECK_EQ (c.list ().value ().objects.size (), 5u);
  for (const std::size_t limit : { 0, 1, 2, 5 })
    {
      liteblob::list_query q;
      q.check = true;
      q.limit = limit;
      std::vector<std::string> good, bad;
      do
        {
          auto page = c.list (q);
          LB_REQUIRE (page.ok ());
          LB_CHECK (limit == 0
                    || page->objects.size () + page->damaged.size () <= limit);
          for (const auto &info : page->objects)
            {
              good.push_back (info.id);
            }
          bad.insert (bad.end (), page->damaged.begin (),
                      page->damaged.end ());
          q.after = page->next;
        }
      while (!q.after.empty ());
      LB_CHECK_EQ (good.size (), 3u);
      LB_REQUIRE_EQ (bad.size (), 2u);
      LB_CHECK_EQ (bad[0], ids[1]);
      LB_CHECK_EQ (bad[1], ids[4]);
      LB_CHECK_EQ (c.list (q, [] (const auto &) { return true; }).code (),
                   errc::damaged);
    }
  // Repairs replace nothing else, and tell so before the body is sent.
  liteblob::client_write_options repair;
  repair.if_match = "\"damaged\"";
  LB_CHECK_EQ (c.put (ids[0], "again", repair).code (), errc::precondition);
  LB_CHECK_EQ (c.put (liteblob::new_id (), "none", repair).code (),
               errc::precondition);
  LB_CHECK_EQ (c.get (ids[0])->read_all ().value (), "body");
  LB_CHECK (c.put (ids[1], "again", repair).ok ());
  LB_CHECK_EQ (c.get (ids[1])->read_all ().value (), "again");
  LB_CHECK_EQ (c.put (ids[1], "twice", repair).code (), errc::precondition);
  LB_CHECK_EQ (testhttp::request (f.server->port (),
                                  boost::beast::http::verb::get,
                                  "/?check=body")
                   .status,
               400);
  LB_CHECK_EQ (testhttp::request (f.server->port (),
                                  boost::beast::http::verb::get,
                                  "/?format=json&check=all")
                   .status,
               400);
}

LB_TEST (client_lists_pages_and_tags)
{
  fixture f;
  auto c = f.client ();
  std::vector<std::string> ids;
  for (int i = 0; i < 25; ++i)
    {
      ids.push_back (c.create ("o", with ({ { "odd", i % 2 ? "yes" : "no" } }))
                         .value ()
                         .id);
    }
  auto first = c.list (query (10));
  LB_REQUIRE (first.ok ());
  LB_CHECK_EQ (first->objects.size (), 10u);
  LB_CHECK_EQ (first->next, ids[9]);

  std::vector<std::string> all;
  LB_CHECK (c.list (query (10),
                    [&] (const liteblob::object_info &info)
                      {
                        all.push_back (info.id);
                        return true;
                      })
                .ok ());
  LB_CHECK (all == ids);

  std::size_t odd = 0;
  LB_CHECK (c.list (query (0, { { "odd", "yes" } }),
                    [&] (const liteblob::object_info &)
                      {
                        ++odd;
                        return true;
                      })
                .ok ());
  LB_CHECK_EQ (odd, 12u);
}

LB_TEST (client_abandoned_download)
{
  fixture f;
  auto c = f.client ();
  const std::string big (1 << 20, 'b');
  auto info = c.create (big);
  LB_REQUIRE (info.ok ());
  auto down = c.get (info->id);
  LB_REQUIRE (down.ok ());
  char buf[16];
  LB_CHECK (down->read (buf, sizeof buf).ok ());

  // Another request abandons the download; both report it plainly.
  LB_CHECK (c.head (info->id).ok ());
  LB_CHECK_EQ (down->read (buf, sizeof buf).code (), errc::io);
  LB_CHECK_EQ (c.get (info->id)->read_all ().value ().size (), big.size ());

  // Dropping a download half read closes its connection; the next request
  // opens a new one.
  {
    auto half = c.get (info->id);
    LB_REQUIRE (half.ok ());
    LB_CHECK (half->read (buf, sizeof buf).ok ());
  }
  auto again = c.head (info->id);
  LB_CHECK (again.ok ());
  if (!again)
    {
      lbtest::print (stderr, again.err ().what () + "\n");
    }
}

LB_TEST (slow_is_not_silent)
{
  // The timeout is for a silence, not for a whole body or piece.
  testhttp::net::io_context ioc;
  testhttp::tcp::acceptor acceptor (
      ioc, { testhttp::net::ip::make_address ("127.0.0.1"), 0 });
  // Small, or the system takes the whole upload at once.
  acceptor.set_option (
      testhttp::net::socket_base::receive_buffer_size (64 * 1024));
  liteblob::client_config cfg;
  cfg.url = "http://127.0.0.1:"
            + std::to_string (acceptor.local_endpoint ().port ());
  cfg.timeout_ms = 400;
  cfg.buffer = SLOW_UPLOAD;
  for (const bool silent : { false, true })
    {
      std::thread peer ([&] { slow_peer (acceptor, silent); });
      auto c = liteblob::client::open (cfg).value ();
      auto down = c.get ("0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1");
      LB_CHECK (down.ok ());
      if (down)
        {
          const auto body = down->read_all ();
          LB_CHECK_EQ (body.ok () && *body == "xxxxxxxxxx", !silent);
        }
      peer.join ();
    }
  std::thread peer ([&] { slow_peer (acceptor, false); });
  auto c = liteblob::client::open (cfg).value ();
  LB_CHECK (c.create (std::string (SLOW_UPLOAD, 'u')).ok ());
  peer.join ();
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Main
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

int
main (int argc, char **argv)
{
  return lbtest::run (argc, argv);
}
