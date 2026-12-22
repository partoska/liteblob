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

// The HTTP server: Boost.Beast with C++20 coroutines. Each connection is one
// coroutine on its own strand. Bodies stream in both directions through one
// buffer per request, so memory use does not depend on object sizes. Storage
// calls run on a worker pool, so slow storage never stalls the network
// threads.

#include <algorithm>
#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/signal_set.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/thread_pool.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <liteblob/server.hpp>
#include <liteblob/store.hpp>
#include <liteblob/util.hpp>
#include <liteblob/version.hpp>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "http_util.hpp"
#include "logging.hpp"
#include "meta.hpp"
#include "timeouts.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Typedefs
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace beast = boost::beast;
namespace http = beast::http;
namespace net = boost::asio;
using tcp = net::ip::tcp;
using net::awaitable;
using net::use_awaitable;

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Private
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

namespace hu = liteblob::http_util;
using liteblob::errc;
using liteblob::object_info;

constexpr auto as_tuple = net::as_tuple (use_awaitable);

// Largest request header.
constexpr std::uint32_t HEADER_LIMIT = 16 * 1024;

// Room kept in a connection's read buffer while a body arrives; Beast
// reads no more than 64 KiB at once.
constexpr std::size_t READ_ROOM = 64 * 1024;

// Default and largest page of a JSON listing.
constexpr std::uint64_t LIST_PAGE = 1000;
constexpr std::uint64_t LIST_PAGE_MAX = 10000;

// Response headers of object content that keep browsers from running it.
constexpr const char *CONTENT_POLICY
    = "default-src 'none'; style-src 'unsafe-inline'; sandbox";

using parser_type = http::request_parser<http::buffer_body>;

// What every connection shares.
struct shared
{
  liteblob::config cfg;
  std::shared_ptr<liteblob::store> st;
  std::unique_ptr<net::thread_pool> storage_pool;
  std::size_t chunk = 256 * 1024;
};

// Runs fn on the worker pool and resumes on the caller's executor; runs it
// in place without storage threads.
template <class F>
awaitable<std::invoke_result_t<F &>>
offload (shared &sh, F fn)
{
  using R = std::invoke_result_t<F &>;
  if (!sh.storage_pool)
    {
      co_return fn ();
    }
  std::optional<R> out;
  co_await net::co_spawn (
      *sh.storage_pool,
      [&] () -> awaitable<void>
        {
          out.emplace (fn ());
          co_return;
        },
      use_awaitable);
  co_return std::move (*out);
}

// One request and its response.
struct exchange
{
  shared &sh;
  beast::tcp_stream &stream;
  beast::flat_buffer &buffer;
  parser_type &parser;
  std::string_view path;
  std::string_view query;
  bool head = false;
  bool keep_alive = true;
  unsigned status = 0;
  std::uint64_t sent = 0;
  std::chrono::steady_clock::time_point start
      = std::chrono::steady_clock::now ();

  http::request<http::buffer_body> &
  req ()
  {
    return parser.get ();
  }
  liteblob::store &
  st ()
  {
    return *sh.st;
  }
};

// Fills the headers every response carries.
template <class Body>
void
prepare (exchange &x, http::response<Body> &res, http::status status)
{
  res.result (status);
  res.version (x.req ().version ());
  res.set (http::field::server, LB_SERVER);
  res.set (http::field::date, hu::format_date (liteblob::now_ms ()));
  // A body left unread makes the connection unusable for the next request.
  x.keep_alive = x.keep_alive && x.req ().keep_alive () && x.parser.is_done ();
  res.keep_alive (x.keep_alive);
  x.status = static_cast<unsigned> (status);
}

void
set_tags (http::fields &f, const liteblob::tag_map &tags)
{
  for (const auto &[name, value] : tags)
    {
      f.set ("x-tag-" + name, value);
    }
}

// Writes what the serializer has, up to the end or the first error, which
// is need_buffer when a buffer_body wants more; returns the bytes written.
// The time limit starts over whenever the client has taken some.
template <class Serializer>
awaitable<std::pair<beast::error_code, std::size_t>>
write_out (exchange &x, Serializer &sr)
{
  std::size_t total = 0;
  sr.split (false);
  sr.limit (liteblob::timeouts::WRITE_MAX);
  do
    {
      x.stream.expires_after (liteblob::timeouts::body);
      auto [ec, n] = co_await http::async_write_some (x.stream, sr, as_tuple);
      total += n;
      if (ec)
        {
          co_return std::pair{ ec, total };
        }
    }
  while (!sr.is_done ());
  co_return std::pair{ beast::error_code{}, total };
}

// Writes a complete response.
template <class Body>
awaitable<void>
send (exchange &x, http::response<Body> &res)
{
  http::response_serializer<Body> sr{ res };
  const auto [ec, n] = co_await write_out (x, sr);
  if (ec)
    {
      LB_DEBUG (x.sh.cfg.log, "write failed: " << ec.message ());
      x.keep_alive = false;
    }
  x.sent += n;
}

// Sends a response with a text body; for HEAD only its headers.
awaitable<void>
send_text (exchange &x, http::status status, std::string_view content_type,
           std::string body, const http::fields &extra = {})
{
  http::response<http::string_body> res;
  prepare (x, res, status);
  for (const auto &f : extra)
    {
      res.set (f.name_string (), f.value ());
    }
  res.set (http::field::content_type, content_type);
  const std::size_t size = body.size ();
  if (!x.head)
    {
      res.body () = std::move (body);
    }
  res.prepare_payload ();
  res.content_length (size);
  co_await send (x, res);
}

// Sends a response without a body.
awaitable<void>
send_empty (exchange &x, http::status status, const http::fields &extra = {})
{
  http::response<http::empty_body> res;
  prepare (x, res, status);
  for (const auto &f : extra)
    {
      res.set (f.name_string (), f.value ());
    }
  if (status != http::status::not_modified
      && status != http::status::no_content)
    {
      res.content_length (0);
    }
  co_await send (x, res);
}

// Sends an RFC 9457 problem: application/problem+json.
awaitable<void>
send_problem (exchange &x, http::status status, std::string_view detail,
              const http::fields &extra = {})
{
  std::string body = "{\"type\":\"about:blank\",\"title\":";
  hu::json_string (body, http::obsolete_reason (status));
  body += ",\"status\":" + std::to_string (static_cast<unsigned> (status));
  if (!detail.empty ())
    {
      body += ",\"detail\":";
      hu::json_string (body, detail);
    }
  body += "}\n";
  co_await send_text (x, status, "application/problem+json", std::move (body),
                      extra);
}

http::status
status_for (errc code)
{
  switch (code)
    {
    case errc::not_found:
      return http::status::not_found;
    case errc::invalid:
      return http::status::bad_request;
    case errc::exists:
      return http::status::conflict;
    case errc::too_large:
      return http::status::payload_too_large;
    case errc::precondition:
      return http::status::precondition_failed;
    case errc::denied:
      return http::status::forbidden;
    case errc::unsupported:
      return http::status::not_implemented;
    default:
      return http::status::internal_server_error;
    }
}

awaitable<void>
send_error (exchange &x, const liteblob::error &err)
{
  const http::status status = status_for (err.code);
  if (status == http::status::internal_server_error)
    {
      LB_ERROR (x.sh.cfg.log, err.what ());
    }
  else
    {
      LB_DEBUG (x.sh.cfg.log, err.what ());
    }
  co_await send_problem (x, status, err.message);
}

// Tags from x-tag-<name> headers, case-insensitive in the prefix.
liteblob::tag_map
request_tags (exchange &x, std::vector<std::string> *empty)
{
  liteblob::tag_map tags;
  for (const auto &field : x.req ())
    {
      const std::string_view name = field.name_string ();
      if (name.size () > 6 && beast::iequals (name.substr (0, 6), "x-tag-"))
        {
          if (field.value ().empty () && empty != nullptr)
            {
              empty->emplace_back (name.substr (6));
            }
          else
            {
              tags[std::string (name.substr (6))]
                  = std::string (field.value ());
            }
        }
    }
  return tags;
}

liteblob::write_options
request_options (exchange &x)
{
  liteblob::write_options o;
  o.tags = request_tags (x, nullptr);
  std::string_view type = x.req ()[http::field::content_type];
  // curl -d and --data-binary send this unless told otherwise; nobody posts
  // an HTML form to a blob store, so it means "no type given".
  if (hu::media_type (type) == "application/x-www-form-urlencoded")
    {
      type = {};
    }
  switch (x.sh.cfg.content_type)
    {
    case liteblob::content_type_mode::off:
      break;
    case liteblob::content_type_mode::store:
      o.content_type = std::string (type);
      break;
    case liteblob::content_type_mode::sniff:
      if (type.empty () || hu::media_type (type) == "application/octet-stream")
        {
          o.sniff = true;
        }
      else
        {
          o.content_type = std::string (type);
        }
      break;
    }
  o.content_encoding = std::string (x.req ()[http::field::content_encoding]);
  return o;
}

// The filename of Content-Disposition, the header that also carries it back.
liteblob::result<void>
request_filename (exchange &x, liteblob::write_options &o)
{
  auto name
      = hu::parse_disposition (x.req ()[http::field::content_disposition]);
  if (!name)
    {
      return name.err ();
    }
  o.filename = std::move (*name);
  return {};
}

// The body's SHA-256 a client expects (Content-Digest, or Repr-Digest,
// which is the same for a body sent as stored); the store refuses to
// publish another one.
liteblob::result<void>
request_digest (exchange &x, liteblob::write_options &o)
{
  for (const auto field : { "Content-Digest", "Repr-Digest" })
    {
      const std::string_view v = x.req ()[field];
      if (v.empty ())
        {
          continue;
        }
      if (!hu::parse_digest_field (v, o.sha256))
        {
          return liteblob::fail (errc::invalid,
                                 std::string (field)
                                     + " has a malformed sha-256 member");
        }
      if (!o.sha256.empty ())
        {
          break;
        }
    }
  return {};
}

// If-Match and If-None-Match against the current state of an object.
liteblob::precondition
conditions (exchange &x)
{
  std::string if_match (x.req ()[http::field::if_match]);
  std::string if_none (x.req ()[http::field::if_none_match]);
  if (if_match.empty () && if_none.empty ())
    {
      return {};
    }
  return
      [if_match, if_none] (
          const liteblob::result<object_info> &cur) -> liteblob::result<void>
        {
          if (!cur && cur.code () != errc::not_found)
            {
              return cur.err ();
            }
          if (!if_match.empty ()
              && (!cur
                  || !hu::etag_matches (if_match, hu::etag (*cur), false)))
            {
              return liteblob::fail (
                  errc::precondition,
                  cur ? "If-Match does not match the object"
                      : "If-Match needs an existing object");
            }
          if (!if_none.empty () && cur
              && hu::etag_matches (if_none, hu::etag (*cur), true))
            {
              return liteblob::fail (errc::precondition,
                                     "If-None-Match matches the object");
            }
          return {};
        };
}

// Reads the next piece of the request body into buf, filling it unless
// the body ends first; 0 at the end.
awaitable<liteblob::result<std::size_t>>
read_chunk (exchange &x, std::vector<char> &buf)
{
  if (x.parser.is_done ())
    {
      co_return std::size_t{ 0 };
    }
  x.req ().body ().data = buf.data ();
  x.req ().body ().size = buf.size ();
  // The time limit starts over whenever something arrives. Not eager: that
  // would go on to the next chunk of a chunked body, and wait for it,
  // before it returned with this one.
  x.parser.eager (false);
  while (x.req ().body ().size > 0 && !x.parser.is_done ())
    {
      x.stream.expires_after (liteblob::timeouts::body);
      auto [ec, n] = co_await http::async_read_some (x.stream, x.buffer,
                                                     x.parser, as_tuple);
      if (ec == http::error::need_buffer)
        {
          ec = {};
        }
      if (ec == http::error::body_limit)
        {
          x.keep_alive = false;
          co_return liteblob::fail (errc::too_large,
                                    "object is larger than the limit of "
                                        + std::to_string (x.sh.cfg.limit)
                                        + " bytes");
        }
      if (ec)
        {
          x.keep_alive = false;
          co_return liteblob::fail (
              errc::invalid, "cannot read the request body: " + ec.message ());
        }
    }
  co_return buf.size () - x.req ().body ().size;
}

// Streams the request body into up.
awaitable<liteblob::result<void>>
receive (exchange &x, liteblob::upload &up)
{
  if (beast::iequals (x.req ()[http::field::expect], "100-continue"))
    {
      http::response<http::empty_body> cont{ http::status::continue_,
                                             x.req ().version () };
      x.stream.expires_after (liteblob::timeouts::IDLE);
      auto [ec, n] = co_await http::async_write (x.stream, cont, as_tuple);
      if (ec)
        {
          x.keep_alive = false;
          co_return liteblob::fail (errc::invalid, "client went away");
        }
    }

  // Beast reads at most as much as the buffer has room for (64 KiB at
  // most); without room a body arrives in pieces of a few hundred bytes.
  x.buffer.reserve (READ_ROOM);

  // Two buffers: the next chunk arrives while the last one is stored.
  // Neither is larger than the body.
  std::size_t size = x.sh.chunk;
  if (const auto length = x.parser.content_length ())
    {
      size = static_cast<std::size_t> (
          std::clamp<std::uint64_t> (*length, 1, x.sh.chunk));
    }
  std::vector<char> a (size);
  std::vector<char> b (size);
  auto got = co_await read_chunk (x, a);
  while (got && *got > 0)
    {
      const std::size_t n = *got;
      if (x.parser.is_done ())
        {
          auto r = co_await offload (x.sh, [&up, &a, n]
                                       { return up.write (a.data (), n); });
          if (!r)
            {
              x.keep_alive = false;
            }
          co_return r;
        }
      using namespace net::experimental::awaitable_operators;
      auto [r, next] = co_await (
          offload (x.sh, [&up, &a, n] { return up.write (a.data (), n); })
          && read_chunk (x, b));
      if (!r)
        {
          x.keep_alive = false;
          co_return r;
        }
      got = std::move (next);
      std::swap (a, b);
    }
  if (!got)
    {
      co_return got.err ();
    }
  co_return liteblob::result<void>{};
}

// Headers that describe an object in GET, HEAD and 304 responses.
void
describe (exchange &x, http::fields &f, const object_info &info)
{
  f.set (http::field::etag, hu::etag (info));
  f.set (http::field::last_modified, hu::format_date (info.modified_ms));
  if (!info.sha256.empty ())
    {
      f.set ("Repr-Digest", hu::digest_field (info.sha256));
    }
  set_tags (f, info.tags);
  (void)x;
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Handlers
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

awaitable<void>
handle_get (exchange &x, const std::string &id)
{
  auto &req = x.req ();
  std::optional<liteblob::download> down;
  object_info info;
  hu::byte_range range;
  hu::range_status ranged = hu::range_status::none;

  // Without a Range header the object is opened and its first chunk read
  // in one trip to the storage threads; the conditions are checked afterwards.
  const bool whole = !x.head && req[http::field::range].empty ();
  std::vector<char> a;
  std::optional<liteblob::result<std::size_t>> first;
  if (whole)
    {
      auto d = co_await offload (
          x.sh,
          [&] () -> liteblob::result<liteblob::download>
            {
              auto d = x.st ().get (id);
              if (d && d->remaining () > 0)
                {
                  a.resize (static_cast<std::size_t> (
                      std::min<std::uint64_t> (d->remaining (), x.sh.chunk)));
                  first = d->read (a.data (), a.size ());
                }
              return d;
            });
      if (!d)
        {
          co_return co_await send_error (x, d.err ());
        }
      down.emplace (std::move (*d));
    }

  // The object may change between the metadata and the body; then the
  // download's metadata differs and the ranges are worked out again.
  for (int attempt = 0; attempt < 3; ++attempt)
    {
      if (whole)
        {
          info = down->info ();
        }
      else
        {
          auto head
              = co_await offload (x.sh, [&] { return x.st ().head (id); });
          if (!head)
            {
              co_return co_await send_error (x, head.err ());
            }
          info = std::move (*head);
        }
      const std::string tag = hu::etag (info);

      const std::string_view if_match = req[http::field::if_match];
      if (!if_match.empty () && !hu::etag_matches (if_match, tag, false))
        {
          co_return co_await send_problem (
              x, http::status::precondition_failed,
              "If-Match does not match the object");
        }
      const std::string_view if_none = req[http::field::if_none_match];
      bool fresh = !if_none.empty () && hu::etag_matches (if_none, tag, true);
      std::int64_t since = 0;
      if (if_none.empty ()
          && hu::parse_date (req[http::field::if_modified_since], since))
        {
          fresh = info.modified_ms / 1000 <= since / 1000;
        }
      if (fresh)
        {
          http::fields f;
          describe (x, f, info);
          co_return co_await send_empty (x, http::status::not_modified, f);
        }

      ranged = hu::range_status::none;
      const std::string_view range_header = req[http::field::range];
      const std::string_view if_range = req[http::field::if_range];
      // If-Range continues a download, so only an ETag will do: a date has
      // whole seconds, and an object may change twice within one. With a
      // date the whole object is sent, which is always right.
      const bool range_valid
          = if_range.empty () || hu::etag_matches (if_range, tag, false);
      if (!range_header.empty () && range_valid)
        {
          ranged = hu::parse_range (range_header, info.size, range);
        }
      if (ranged == hu::range_status::unsatisfiable)
        {
          http::fields f;
          f.set (http::field::content_range,
                 "bytes */" + std::to_string (info.size));
          co_return co_await send_problem (
              x, http::status::range_not_satisfiable,
              "the object has " + std::to_string (info.size) + " bytes", f);
        }
      if (ranged == hu::range_status::none)
        {
          range = { 0, info.size };
        }
      if (x.head || whole)
        {
          break;
        }

      auto d = co_await offload (
          x.sh, [&] { return x.st ().get (id, range.offset, range.length); });
      if (!d)
        {
          co_return co_await send_error (x, d.err ());
        }
      if (hu::etag (d->info ()) == tag)
        {
          down.emplace (std::move (*d));
          break;
        }
    }
  if (!x.head && !down)
    {
      co_return co_await send_problem (x, http::status::service_unavailable,
                                       "the object keeps changing; try again");
    }

  // Two buffers: the next chunk is read from storage while the last one
  // goes out. Neither is larger than the body. The first chunk is read
  // before the status line, so that a failing read can still answer with
  // an error.
  const std::size_t size = static_cast<std::size_t> (
      std::min<std::uint64_t> (range.length, x.sh.chunk));
  std::vector<char> b;
  const auto read_into = [&] (std::vector<char> &buf)
    {
      return offload (x.sh,
                      [&down, &buf] () -> liteblob::result<std::size_t>
                        {
                          if (down->remaining () == 0)
                            {
                              return std::size_t{ 0 };
                            }
                          return down->read (buf.data (), buf.size ());
                        });
    };
  liteblob::result<std::size_t> got = std::size_t{ 0 };
  if (!x.head)
    {
      if (first)
        {
          got = std::move (*first);
        }
      else if (down->remaining () > 0)
        {
          a.resize (size);
          got = co_await read_into (a);
        }
      if (!got)
        {
          co_return co_await send_error (x, got.err ());
        }
      if (*got == 0 && range.length > 0)
        {
          co_return co_await send_error (
              x, { errc::io, "object " + id + " ended early" });
        }
      // A plugin may return fewer bytes than asked for: more reads follow.
      if (down->remaining () > 0)
        {
          a.resize (size);
          b.resize (size);
        }
    }

  http::response<http::buffer_body> res;
  prepare (x, res,
           ranged == hu::range_status::ok ? http::status::partial_content
                                          : http::status::ok);
  describe (x, res.base (), info);
  const std::string type
      = x.sh.cfg.content_type == liteblob::content_type_mode::off
                || info.content_type.empty ()
            ? std::string ("application/octet-stream")
            : info.content_type;
  res.set (http::field::content_type, type);
  if (!info.content_encoding.empty ())
    {
      res.set (http::field::content_encoding, info.content_encoding);
    }
  res.set (http::field::accept_ranges, "bytes");
  res.set ("x-content-type-options", "nosniff");
  res.set ("content-security-policy", CONTENT_POLICY);
  const std::string media = hu::media_type (type);
  // Whether it opens in a browser is decided here alone, never by who
  // uploaded it.
  const auto &risky = x.sh.cfg.attachment_types;
  const bool attach
      = std::find (risky.begin (), risky.end (), media) != risky.end ();
  if (!info.filename.empty ())
    {
      res.set (http::field::content_disposition,
               hu::disposition_field (attach ? "attachment" : "inline",
                                      info.filename));
    }
  else if (attach)
    {
      res.set (http::field::content_disposition, "attachment");
    }
  if (ranged == hu::range_status::ok)
    {
      res.set (http::field::content_range,
               "bytes " + std::to_string (range.offset) + "-"
                   + std::to_string (range.offset + range.length - 1) + "/"
                   + std::to_string (info.size));
    }
  res.content_length (range.length);
  res.body ().data = nullptr;
  res.body ().size = 0;
  res.body ().more = !x.head && range.length > 0;

  http::response_serializer<http::buffer_body> sr{ res };
  x.stream.expires_after (liteblob::timeouts::IDLE);
  auto [hec, hn] = co_await http::async_write_header (x.stream, sr, as_tuple);
  x.sent += hn;
  if (hec)
    {
      x.keep_alive = false;
      co_return;
    }
  if (x.head)
    {
      co_return;
    }

  const auto broken = [&] (const liteblob::result<std::size_t> &got)
    {
      // The status line is out; all that is left is to cut the connection,
      // so the client sees a short body.
      LB_ERROR (x.sh.cfg.log, (got ? std::string ("object ended early: ") + id
                                   : got.err ().what ()));
      x.keep_alive = false;
    };
  while (down->remaining () > 0 || (got && *got > 0))
    {
      if (!got || *got == 0)
        {
          broken (got);
          co_return;
        }
      res.body ().data = a.data ();
      res.body ().size = *got;
      res.body ().more = down->remaining () > 0;
      std::pair<beast::error_code, std::size_t> written;
      if (res.body ().more)
        {
          using namespace net::experimental::awaitable_operators;
          std::tie (written, got)
              = co_await (write_out (x, sr) && read_into (b));
        }
      else
        {
          written = co_await write_out (x, sr);
        }
      auto [wec, wn] = written;
      if (wec == http::error::need_buffer)
        {
          wec = {};
        }
      x.sent += wn;
      if (wec)
        {
          LB_DEBUG (x.sh.cfg.log, "write failed: " << wec.message ());
          x.keep_alive = false;
          co_return;
        }
      if (!res.body ().more)
        {
          break;
        }
      std::swap (a, b);
    }
  if (!sr.is_done ())
    {
      res.body ().data = nullptr;
      res.body ().size = 0;
      res.body ().more = false;
      const auto [wec, wn] = co_await write_out (x, sr);
      if (wec && wec != http::error::need_buffer)
        {
          x.keep_alive = false;
        }
    }
}

// Whether the client asked for the object's metadata as JSON.
bool
wants_json (exchange &x)
{
  return x.req ()[http::field::accept].find ("application/json")
         != std::string_view::npos;
}

// POST / and PUT /{id}.
awaitable<void>
handle_write (exchange &x, const std::string *id)
{
  liteblob::write_options o = request_options (x);
  if (auto r = request_digest (x, o); !r)
    {
      co_return co_await send_error (x, r.err ());
    }
  if (auto r = request_filename (x, o); !r)
    {
      co_return co_await send_error (x, r.err ());
    }
  liteblob::write_mode mode = liteblob::write_mode::replace;
  if (id != nullptr)
    {
      o.repair = x.req ()[http::field::if_match] == hu::DAMAGED_TAG;
      if (!o.repair)
        {
          o.check = conditions (x);
        }
      if (x.req ()[http::field::if_none_match] == "*")
        {
          mode = liteblob::write_mode::create;
        }
      // Refuse early, before the body comes; the checks repeat at commit.
      if (o.repair)
        {
          const auto cur = co_await offload (
              x.sh, [&]
                { return x.st ().head (*id, liteblob::body_check::storage); });
          if (cur || cur.code () == errc::not_found)
            {
              co_return co_await send_problem (
                  x, http::status::precondition_failed,
                  "the object is not damaged");
            }
          if (cur.code () != errc::damaged)
            {
              co_return co_await send_error (x, cur.err ());
            }
        }
      if (o.check)
        {
          auto ok = o.check (
              co_await offload (x.sh, [&] { return x.st ().head (*id); }));
          if (!ok)
            {
              co_return co_await send_error (x, ok.err ());
            }
        }
    }

  auto up = co_await offload (x.sh,
                              [&]
                                {
                                  return id == nullptr
                                             ? x.st ().create (o)
                                             : x.st ().put (*id, o, mode);
                                });
  if (!up)
    {
      co_return co_await send_error (x, up.err ());
    }
  if (auto r = co_await receive (x, *up); !r)
    {
      co_return co_await send_error (x, r.err ());
    }
  auto info = co_await offload (x.sh, [&] { return up->commit (); });
  if (!info)
    {
      if (info.code () == errc::exists && mode == liteblob::write_mode::create)
        {
          co_return co_await send_problem (
              x, http::status::precondition_failed, "the object exists");
        }
      co_return co_await send_error (x, info.err ());
    }

  http::fields f;
  f.set (http::field::location, "/" + info->id);
  f.set (http::field::etag, hu::etag (*info));
  if (!info->sha256.empty ())
    {
      f.set ("Repr-Digest", hu::digest_field (info->sha256));
    }
  const http::status status = id != nullptr && up->replaced ()
                                  ? http::status::no_content
                                  : http::status::created;
  if (wants_json (x))
    {
      // A replace answers 200 rather than 204, which has no body.
      co_return co_await send_text (
          x, status == http::status::created ? status : http::status::ok,
          "application/json", hu::json_object (*info) + "\n", f);
    }
  co_await send_empty (x, status, f);
}

awaitable<void>
handle_patch (exchange &x, const std::string &id)
{
  std::vector<std::string> removed;
  liteblob::tag_map set = request_tags (x, &removed);
  if (set.empty () && removed.empty ())
    {
      co_return co_await send_problem (
          x, http::status::bad_request,
          "PATCH changes tags: send x-tag-<name>: <value> to set a tag and an "
          "empty x-tag-<name>: to remove one");
    }
  auto check = conditions (x);
  auto info = co_await offload (
      x.sh, [&] { return x.st ().update_tags (id, set, removed, check); });
  if (!info)
    {
      co_return co_await send_error (x, info.err ());
    }
  http::fields f;
  describe (x, f, *info);
  if (wants_json (x))
    {
      co_return co_await send_text (x, http::status::ok, "application/json",
                                    hu::json_object (*info) + "\n", f);
    }
  co_await send_empty (x, http::status::no_content, f);
}

awaitable<void>
handle_delete (exchange &x, const std::string &id)
{
  auto check = conditions (x);
  auto r = co_await offload (x.sh, [&] { return x.st ().remove (id, check); });
  if (!r)
    {
      co_return co_await send_error (x, r.err ());
    }
  co_await send_empty (x, http::status::no_content);
}

awaitable<void>
handle_list (exchange &x)
{
  const std::string_view accept = x.req ()[http::field::accept];
  bool json = accept.find ("application/json") != std::string_view::npos;
  std::optional<std::uint64_t> limit;
  std::string after;
  std::string format; // As given in the query, kept in the next link.
  bool check = false; // Look at every body, too.
  liteblob::tag_map filter;
  for (auto &[name, value] : hu::parse_query (x.query))
    {
      if (name == "limit")
        {
          std::uint64_t n = 0;
          auto [p, ec] = std::from_chars (value.data (),
                                          value.data () + value.size (), n);
          if (ec != std::errc () || p != value.data () + value.size ()
              || n == 0)
            {
              co_return co_await send_problem (
                  x, http::status::bad_request,
                  "limit must be a positive number");
            }
          limit = n;
        }
      else if (name == "after")
        {
          after = value;
        }
      else if (name == "format")
        {
          json = value == "json";
          format = value;
        }
      else if (name == "check")
        {
          if (value != "body")
            {
              co_return co_await send_problem (x, http::status::bad_request,
                                               "check must be body");
            }
          check = true;
        }
      else if (name.rfind ("tag.", 0) == 0 && name.size () > 4)
        {
          // Tag names ignore case and are stored lowercase.
          std::string tag = name.substr (4);
          for (char &c : tag)
            {
              c = static_cast<char> (
                  std::tolower (static_cast<unsigned char> (c)));
            }
          filter[tag] = value;
        }
      else
        {
          co_return co_await send_problem (
              x, http::status::bad_request,
              "unknown query parameter '" + name
                  + "' (known: limit, after, format, check, tag.<name>)");
        }
    }
  if (check && !json)
    {
      co_return co_await send_problem (x, http::status::bad_request,
                                       "check=body needs format=json");
    }
  if (json)
    {
      limit = std::min (limit.value_or (LIST_PAGE), LIST_PAGE_MAX);
    }
  const bool need_meta = json || !filter.empty ();

  struct page
  {
    std::vector<object_info> items;
    std::vector<std::string> damaged; // With check: these cannot be read.
    std::string last;                 // The last id on the page.
    std::string next;

    std::size_t
    size () const
    {
      return items.size () + damaged.size ();
    }
  };
  // Not from the cache with check: it is about what is in the storage.
  const auto look
      = check ? liteblob::body_check::storage : liteblob::body_check::none;
  const auto collect = [&] () -> liteblob::result<page>
    {
      page p;
      std::string at = after;
      for (;;)
        {
          // One id more than fits tells whether there is a next page. A
          // filter may drop most of them, so it looks at more at once.
          std::size_t count = SIZE_MAX;
          if (limit)
            {
              count = static_cast<std::size_t> (std::min<std::uint64_t> (
                          *limit - p.size (), SIZE_MAX - 1))
                      + 1;
              if (!filter.empty ())
                {
                  count = std::max<std::size_t> (count, LIST_PAGE);
                }
            }
          auto ids = x.st ().list (at, count);
          if (!ids)
            {
              return ids.err ();
            }
          for (const auto &id : *ids)
            {
              object_info info;
              info.id = id;
              if (need_meta)
                {
                  auto h = x.st ().head (id, look);
                  if (!h && h.code () == errc::not_found)
                    {
                      continue; // Deleted meanwhile.
                    }
                  if (h.code () == errc::damaged && check)
                    {
                      // The filter cannot tell: name it all the same.
                      if (p.size () == *limit)
                        {
                          p.next = p.last;
                          return p;
                        }
                      p.damaged.push_back (id);
                      p.last = id;
                      continue;
                    }
                  if (!h)
                    {
                      // A page must not leave out an object that is there,
                      // and one that cannot be looked at now is not damaged.
                      return h.err ();
                    }
                  info = std::move (*h);
                  bool match = true;
                  for (const auto &[k, v] : filter)
                    {
                      auto it = info.tags.find (k);
                      match
                          = match && it != info.tags.end () && it->second == v;
                    }
                  if (!match)
                    {
                      continue;
                    }
                }
              if (limit && p.size () == *limit)
                {
                  p.next = p.last;
                  return p;
                }
              p.last = id;
              p.items.push_back (std::move (info));
            }
          if (ids->size () < count)
            {
              return p;
            }
          at = ids->back ();
        }
    };
  auto listed = co_await offload (x.sh, collect);
  if (!listed)
    {
      co_return co_await send_error (x, listed.err ());
    }

  http::fields f;
  if (!listed->next.empty ())
    {
      std::string link = "</?after=" + listed->next;
      if (limit)
        {
          link += "&limit=" + std::to_string (*limit);
        }
      if (format == "json")
        {
          link += "&format=json";
        }
      if (check)
        {
          link += "&check=body";
        }
      for (const auto &[k, v] : filter)
        {
          link += "&tag." + k + "=" + v;
        }
      f.set (http::field::link, link + ">; rel=\"next\"");
    }

  std::string body;
  if (json)
    {
      body = "{\"objects\":[";
      for (std::size_t i = 0; i < listed->items.size (); ++i)
        {
          if (i > 0)
            {
              body.push_back (',');
            }
          body += hu::json_object (listed->items[i]);
        }
      body.push_back (']');
      if (check)
        {
          body += ",\"damaged\":[";
          for (std::size_t i = 0; i < listed->damaged.size (); ++i)
            {
              if (i > 0)
                {
                  body.push_back (',');
                }
              hu::json_string (body, listed->damaged[i]);
            }
          body.push_back (']');
        }
      body += ",\"next\":";
      if (listed->next.empty ())
        {
          body += "null";
        }
      else
        {
          hu::json_string (body, listed->next);
        }
      body += "}\n";
      co_return co_await send_text (x, http::status::ok, "application/json",
                                    std::move (body), f);
    }
  for (const auto &info : listed->items)
    {
      body += info.id;
      body.push_back ('\n');
    }
  co_await send_text (x, http::status::ok, "text/plain; charset=utf-8",
                      std::move (body), f);
}

awaitable<void>
handle_info (exchange &x)
{
  const auto &c = x.sh.cfg;
  std::string body = "{\"name\":\"liteblob\",\"version\":";
  hu::json_string (body, LB_VERSION);
  body += ",\"plugin\":{\"name\":";
  hu::json_string (body, x.st ().plugin_name ());
  body += ",\"version\":";
  hu::json_string (body, x.st ().plugin_version ());
  body += "},\"limits\":{\"object\":" + std::to_string (c.limit) + ",\"tags\":"
          + std::to_string (std::min<unsigned> (c.tags_max, LB_TAGS_MAX))
          + ",\"tag_name\":"
          + std::to_string (
              std::min<unsigned> (c.tag_name_max, LB_TAG_NAME_MAX))
          + ",\"tag_value\":"
          + std::to_string (
              std::min<unsigned> (c.tag_value_max, LB_TAG_VALUE_MAX))
          + "},\"checksum\":";
  hu::json_string (body, c.checksum ? "sha256" : "none");
  body += ",\"cache\":" + std::to_string (c.cache);
  body += ",\"content_type\":";
  switch (c.content_type)
    {
    case liteblob::content_type_mode::off:
      body += "\"off\"";
      break;
    case liteblob::content_type_mode::store:
      body += "\"store\"";
      break;
    case liteblob::content_type_mode::sniff:
      body += "\"sniff\"";
      break;
    }
  body += "}\n";
  co_await send_text (x, http::status::ok, "application/json",
                      std::move (body));
}

awaitable<void>
method_not_allowed (exchange &x, std::string_view allow)
{
  http::fields f;
  f.set (http::field::allow, allow);
  co_await send_problem (
      x, http::status::method_not_allowed,
      std::string (x.req ().method_string ()) + " is not allowed here", f);
}

bool
authorized (exchange &x)
{
  const std::string &token = x.sh.cfg.token;
  if (token.empty ())
    {
      return true;
    }
  const std::string_view auth = x.req ()[http::field::authorization];
  return auth.size () > 7 && beast::iequals (auth.substr (0, 7), "Bearer ")
         && hu::constant_time_equal (auth.substr (7), token);
}

awaitable<void>
route (exchange &x)
{
  const http::verb method = x.req ().method ();
  x.head = method == http::verb::head;
  const bool reading = method == http::verb::get || x.head;

  const std::string_view target = x.req ().target ();
  const auto q = target.find ('?');
  x.path = target.substr (0, q);
  x.query = q == std::string_view::npos ? std::string_view ()
                                        : target.substr (q + 1);

  if (x.path == "/_/health")
    {
      if (!reading)
        {
          co_return co_await method_not_allowed (x, "GET, HEAD");
        }
      co_return co_await send_text (x, http::status::ok, "application/json",
                                    "{\"status\":\"ok\"}\n");
    }

  if (!authorized (x))
    {
      http::fields f;
      f.set (http::field::www_authenticate, "Bearer realm=\"liteblob\"");
      co_return co_await send_problem (x, http::status::unauthorized,
                                       "send Authorization: Bearer <token>",
                                       f);
    }

  if (x.path == "/_/info")
    {
      if (!reading)
        {
          co_return co_await method_not_allowed (x, "GET, HEAD");
        }
      co_return co_await handle_info (x);
    }
  if (x.path == "/_/check")
    {
      if (!reading)
        {
          co_return co_await method_not_allowed (x, "GET, HEAD");
        }
      const auto ok
          = co_await offload (x.sh, [&] { return x.st ().confirm (); });
      if (!ok)
        {
          co_return co_await send_error (x, ok.err ());
        }
      co_return co_await send_text (x, http::status::ok, "application/json",
                                    "{\"complete\":true}\n");
    }
  if (x.path.substr (0, 3) == "/_/")
    {
      co_return co_await send_problem (x, http::status::not_found,
                                       "no such endpoint");
    }

  if (x.path == "/")
    {
      if (reading)
        {
          co_return co_await handle_list (x);
        }
      if (method == http::verb::post)
        {
          co_return co_await handle_write (x, nullptr);
        }
      co_return co_await method_not_allowed (x, "GET, HEAD, POST");
    }

  const std::string id (x.path.substr (1));
  if (!liteblob::validate_uuid (id))
    {
      co_return co_await send_problem (
          x, http::status::bad_request,
          "'" + id.substr (0, 64) + "' is not a lowercase, hyphenated UUID");
    }
  switch (method)
    {
    case http::verb::get:
    case http::verb::head:
      co_return co_await handle_get (x, id);
    case http::verb::put:
      co_return co_await handle_write (x, &id);
    case http::verb::patch:
      co_return co_await handle_patch (x, id);
    case http::verb::delete_:
      co_return co_await handle_delete (x, id);
    default:
      co_return co_await method_not_allowed (x,
                                             "GET, HEAD, PUT, PATCH, DELETE");
    }
}

void
log_exchange (exchange &x)
{
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds> (
                      std::chrono::steady_clock::now () - x.start)
                      .count ();
  LB_INFO (x.sh.cfg.log, x.req ().method_string ()
                             << " " << x.req ().target () << " " << x.status
                             << " " << x.sent << " " << ms << "ms");
}

// Reads what still comes of a request that was answered early (413, 401),
// for a moment. Closing a connection with unread data resets it, and then
// the client may lose the answer.
awaitable<void>
linger (beast::tcp_stream &stream)
{
  std::vector<char> scrap (READ_ROOM);
  stream.expires_after (liteblob::timeouts::LINGER); // For all of it.
  for (;;)
    {
      auto [ec, n]
          = co_await stream.async_read_some (net::buffer (scrap), as_tuple);
      if (ec)
        {
          co_return;
        }
    }
}

awaitable<void>
session (tcp::socket socket, std::shared_ptr<shared> sh)
{
  beast::tcp_stream stream (std::move (socket));
  beast::flat_buffer buffer;
  bool unread = false; // The last request, or a part of it.

  for (;;)
    {
      parser_type parser;
      parser.header_limit (HEADER_LIMIT);
      parser.body_limit (sh->cfg.limit);

      stream.expires_after (liteblob::timeouts::IDLE);
      auto [ec, n] = co_await http::async_read_header (stream, buffer, parser,
                                                       as_tuple);
      if (ec == http::error::end_of_stream || ec == net::error::eof
          || ec == beast::error::timeout || ec == net::error::connection_reset
          || ec == net::error::operation_aborted)
        {
          break;
        }

      exchange x{ *sh, stream, buffer, parser, {}, {}, false, true, 0, 0 };
      bool failed = false;
      try
        {
          if (ec == http::error::body_limit)
            {
              x.keep_alive = false;
              co_await send_problem (x, http::status::payload_too_large,
                                     "object is larger than the limit of "
                                         + std::to_string (sh->cfg.limit)
                                         + " bytes");
            }
          else if (ec)
            {
              // Nothing useful to answer to a request that does not parse.
              LB_DEBUG (sh->cfg.log, "bad request: " << ec.message ());
              http::response<http::string_body> res{ http::status::bad_request,
                                                     11 };
              res.set (http::field::server, LB_SERVER);
              res.keep_alive (false);
              res.prepare_payload ();
              co_await http::async_write (stream, res, as_tuple);
              unread = true;
              break;
            }
          else
            {
              co_await route (x);
            }
        }
      catch (const std::exception &e)
        {
          LB_ERROR (sh->cfg.log, "request failed: " << e.what ());
          failed = true;
        }
      if (failed)
        {
          x.keep_alive = false;
          if (x.status == 0)
            {
              co_await send_problem (x, http::status::internal_server_error,
                                     "");
            }
        }
      log_exchange (x);
      if (!x.keep_alive)
        {
          unread = !parser.is_done ();
          break;
        }
      // An idle connection gives back the room a body needed.
      if (buffer.size () == 0 && buffer.capacity () > HEADER_LIMIT)
        {
          buffer.shrink_to_fit ();
        }
    }

  beast::error_code ignored;
  stream.socket ().shutdown (tcp::socket::shutdown_send, ignored);
  if (unread && !ignored)
    {
      co_await linger (stream);
    }
}

awaitable<void>
accept_loop (tcp::acceptor &acceptor, std::shared_ptr<shared> sh)
{
  auto ex = co_await net::this_coro::executor;
  for (;;)
    {
      auto [ec, socket]
          = co_await acceptor.async_accept (net::make_strand (ex), as_tuple);
      if (ec == net::error::operation_aborted)
        {
          co_return;
        }
      if (ec)
        {
          // Usually out of file descriptors; give connections time to close.
          LB_ERROR (sh->cfg.log, "accept failed: " << ec.message ());
          net::steady_timer pause (ex, std::chrono::milliseconds (100));
          co_await pause.async_wait (as_tuple);
          continue;
        }
      auto socket_ex = socket.get_executor ();
      net::co_spawn (socket_ex, session (std::move (socket), sh),
                     net::detached);
    }
}

} // namespace

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

struct server::impl
{
  std::shared_ptr<shared> sh;
  net::io_context ioc;
  tcp::acceptor acceptor;
  std::unique_ptr<net::signal_set> signals;

  impl (const config &c, std::shared_ptr<store> st)
      : sh (std::make_shared<shared> ()),
        ioc (
            static_cast<int> (c.network_threads == 0 ? 1 : c.network_threads)),
        acceptor (ioc)
  {
    if (st == nullptr)
      {
        throw std::runtime_error ("no store given");
      }
    sh->cfg = c;
    sh->st = std::move (st);
    sh->chunk = std::clamp<std::size_t> (c.buffer, 4096, 4 * 1024 * 1024);
    if (c.storage_threads > 0)
      {
        sh->storage_pool
            = std::make_unique<net::thread_pool> (c.storage_threads);
      }

    beast::error_code ec;
    const net::ip::address address = net::ip::make_address (c.address, ec);
    if (ec)
      {
        throw std::runtime_error ("invalid server address '" + c.address
                                  + "'");
      }
    const tcp::endpoint endpoint{ address, c.port };
    const std::string where = c.address + ":" + std::to_string (c.port);

    acceptor.open (endpoint.protocol (), ec);
    if (!ec)
      {
        acceptor.set_option (net::socket_base::reuse_address (true), ec);
      }
    if (!ec)
      {
        acceptor.bind (endpoint, ec);
      }
    if (!ec)
      {
        acceptor.listen (net::socket_base::max_listen_connections, ec);
      }
    if (ec)
      {
        throw std::runtime_error ("cannot listen on " + where + ": "
                                  + ec.message ());
      }

    LB_INFO (sh->cfg.log,
             "Listening on: "
                 << acceptor.local_endpoint ().address ().to_string () << ":"
                 << acceptor.local_endpoint ().port ());
    net::co_spawn (ioc, accept_loop (acceptor, sh), net::detached);
  }

  ~impl ()
  {
    // Storage calls still running post their results to the io_context, so
    // the storage threads must be done before it goes away.
    ioc.stop ();
    if (sh->storage_pool)
      {
        sh->storage_pool->stop ();
        sh->storage_pool->join ();
        sh->storage_pool.reset ();
      }
  }
};

server::server (const config &cfg, std::shared_ptr<store> st)
    : _impl (std::make_unique<impl> (cfg, std::move (st)))
{
}

server::~server () = default;

unsigned short
server::port () const
{
  return _impl->acceptor.local_endpoint ().port ();
}

void
server::run ()
{
  const unsigned int threads = _impl->sh->cfg.network_threads == 0
                                   ? 1
                                   : _impl->sh->cfg.network_threads;

  std::vector<std::thread> pool;
  pool.reserve (threads - 1);
  for (unsigned int i = 1; i < threads; ++i)
    {
      pool.emplace_back ([this] { _impl->ioc.run (); });
    }

  _impl->ioc.run ();

  for (auto &t : pool)
    {
      t.join ();
    }

  LB_INFO (_impl->sh->cfg.log, "Shutting down ...");
}

void
server::stop ()
{
  _impl->ioc.stop ();
}

void
server::stop_on_signals ()
{
  _impl->signals
      = std::make_unique<net::signal_set> (_impl->ioc, SIGINT, SIGTERM);
  _impl->signals->async_wait (
      [this] (const beast::error_code &ec, int)
        {
          if (!ec)
            {
              stop ();
            }
        });
}

} // namespace liteblob
