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

// HTTP tests: an in-process server with the filesystem plugin on a free
// port, storing into a temporary directory. Tests run in order; some build
// on the state left by the one before (Upsert, Read, Remove, ReadDeleted).

#include <algorithm>
#include <boost/asio/read.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <liteblob/liteblob.hpp>
#include <liteblob/testing/lbtest.hpp>
#include <map>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "http.hpp"
#include "http_util.hpp"
#include "sha256.hpp"
#include "timeouts.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Fixture
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

namespace fs = std::filesystem;
using testhttp::header_list;
using testhttp::response;
using verb = testhttp::http::verb;

const std::string TEST_BODY = "<<< TEST DATA >>>";
const std::string TEST_UUID = "97d861e6-ac71-4e6e-8ff9-1fb4c4991540";

unsigned short g_port = 0;
fs::path g_meta_dir;

response
get (const std::string &target)
{
  return testhttp::request (g_port, verb::get, target);
}

response
post (const std::string &body, const header_list &headers = {})
{
  return testhttp::request (g_port, verb::post, "/", body, headers);
}

response
put (const std::string &target, const std::string &body,
     const header_list &headers = {})
{
  return testhttp::request (g_port, verb::put, target, body, headers);
}

response
del (const std::string &target)
{
  return testhttp::request (g_port, verb::delete_, target);
}

// Creates an object and returns its location, e.g. "/<uuid>".
std::string
create (const std::string &body, const header_list &headers = {})
{
  response res = post (body, headers);
  LB_REQUIRE_EQ (res.status, 201);
  return res.header ("location");
}

std::vector<std::string>
listed ()
{
  response res = get ("/");
  LB_REQUIRE_EQ (res.status, 200);
  std::vector<std::string> ids;
  std::istringstream stream (res.body);
  std::string line;
  while (std::getline (stream, line))
    {
      if (!line.empty ())
        {
          ids.push_back (line);
        }
    }
  return ids;
}

bool
contains (const std::vector<std::string> &v, const std::string &s)
{
  return std::find (v.begin (), v.end (), s) != v.end ();
}

// Lines of a tag file after its "[tags]" header.
// Lines of one section of an INI file, without the section header.
std::vector<std::string>
ini_section (const fs::path &path, const std::string &section)
{
  std::ifstream file (path);
  std::vector<std::string> lines;
  std::string line;
  bool inside = false;
  while (std::getline (file, line))
    {
      if (!line.empty () && line.front () == '[')
        {
          inside = line == "[" + section + "]";
        }
      else if (inside && !line.empty () && line.front () != ';')
        {
          lines.push_back (line);
        }
    }
  return lines;
}

// Where the fs plugin keeps the metadata of an object.
fs::path
meta_file (const std::string &location)
{
  const std::string id = location.substr (1);
  return g_meta_dir / (id + ".ini");
}

} // namespace

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Tests
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

LB_TEST (read_invalid) { LB_CHECK_EQ (get ("/thisisnot-uuid").status, 400); }

LB_TEST (read_nothing) { LB_CHECK_EQ (get ("/").status, 200); }

LB_TEST (read_not_existing)
{
  LB_CHECK_EQ (get ("/" + TEST_UUID).status, 404);
}

LB_TEST (invalid_method)
{
  response res = testhttp::request (g_port, verb::post, "/" + TEST_UUID);
  LB_CHECK_EQ (res.status, 405);
  LB_CHECK_EQ (res.header ("allow"), "GET, HEAD, PUT, PATCH, DELETE");
  LB_CHECK_EQ (testhttp::request (g_port, verb::head, "/" + TEST_UUID).status,
               404);
}

LB_TEST (upsert)
{
  response res = put ("/" + TEST_UUID, TEST_BODY);
  LB_CHECK_EQ (res.status, 201);
  LB_CHECK_EQ (res.header ("location"), "/" + TEST_UUID);
}

LB_TEST (read)
{
  response res = get ("/" + TEST_UUID);
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.body, TEST_BODY);
}

LB_TEST (remove) { LB_CHECK_EQ (del ("/" + TEST_UUID).status, 204); }

LB_TEST (read_deleted) { LB_CHECK_EQ (get ("/" + TEST_UUID).status, 404); }

LB_TEST (create_read_delete)
{
  const std::string location = create (TEST_BODY);
  LB_CHECK (liteblob::validate_uuid (location.substr (1)));

  response res = get (location);
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.body, TEST_BODY);

  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (tagging)
{
  const std::string location
      = create (TEST_BODY, { { "x-tag-category", "document" },
                             { "x-tag-department", "finance" },
                             { "x-tag-priority", "high" } });
  const fs::path tag_file = meta_file (location);
  LB_REQUIRE (fs::exists (tag_file));

  std::vector<std::string> meta = ini_section (tag_file, "meta");
  LB_CHECK (contains (meta, "format=2"));
  LB_CHECK (contains (meta, "size=" + std::to_string (TEST_BODY.size ())));

  std::vector<std::string> lines = ini_section (tag_file, "tags");
  LB_CHECK_EQ (lines.size (), 3u);
  LB_CHECK (contains (lines, "category=document"));
  LB_CHECK (contains (lines, "department=finance"));
  LB_CHECK (contains (lines, "priority=high"));

  response res
      = put (location, TEST_BODY,
             { { "x-tag-status", "updated" }, { "x-tag-version", "v2" } });
  LB_CHECK_EQ (res.status, 204);

  lines = ini_section (tag_file, "tags");
  LB_CHECK_EQ (lines.size (), 2u);
  LB_CHECK (contains (lines, "status=updated"));
  LB_CHECK (contains (lines, "version=v2"));

  LB_CHECK_EQ (del (location).status, 204);
  LB_CHECK (!fs::exists (tag_file));
}

LB_TEST (tag_reading)
{
  const std::string location
      = create (TEST_BODY, { { "x-tag-author", "john_doe" },
                             { "x-tag-version", "v1_0" },
                             { "x-tag-project", "liteblob" } });

  response res = get (location);
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.body, TEST_BODY);
  LB_CHECK_EQ (res.header ("x-tag-author"), "john_doe");
  LB_CHECK_EQ (res.header ("x-tag-version"), "v1_0");
  LB_CHECK_EQ (res.header ("x-tag-project"), "liteblob");

  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (tag_upsert)
{
  const std::string location = create (
      TEST_BODY, { { "x-tag-status", "draft" }, { "x-tag-owner", "alice" } });

  response res = get (location);
  LB_CHECK_EQ (res.header ("x-tag-status"), "draft");
  LB_CHECK_EQ (res.header ("x-tag-owner"), "alice");

  res = put (location, TEST_BODY,
             { { "x-tag-status", "published" }, { "x-tag-reviewer", "bob" } });
  LB_CHECK_EQ (res.status, 204);

  // PUT replaces the tags.
  res = get (location);
  LB_CHECK (!res.has_header ("x-tag-owner"));
  LB_CHECK_EQ (res.header ("x-tag-status"), "published");
  LB_CHECK_EQ (res.header ("x-tag-reviewer"), "bob");

  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (tag_empty_read)
{
  const std::string location = create (TEST_BODY);

  response res = get (location);
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.body, TEST_BODY);
  for (const auto &[name, value] : res.headers)
    {
      LB_CHECK (name.rfind ("x-tag-", 0) != 0);
    }

  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (invalid_tags)
{
  LB_CHECK_EQ (post (TEST_BODY, { { "x-tag-bad", "has space" } }).status, 400);
  LB_CHECK_EQ (
      post (TEST_BODY, { { "x-tag-bad", std::string (65, 'a') } }).status,
      400);
  LB_CHECK_EQ (
      post (TEST_BODY, { { "x-tag-" + std::string (65, 'a'), "v" } }).status,
      400);
}

LB_TEST (cache_hit)
{
  const std::string data = "Cache test data content";
  const std::string location = create (data);

  for (int i = 0; i < 2; ++i)
    {
      response res = get (location);
      LB_CHECK_EQ (res.status, 200);
      LB_CHECK_EQ (res.body, data);
    }

  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (cache_with_tags)
{
  const std::string location
      = create (TEST_BODY,
                { { "x-tag-cached", "yes" }, { "x-tag-test", "cache_test" } });

  // The second read comes from the cache and still carries the tags.
  for (int i = 0; i < 2; ++i)
    {
      response res = get (location);
      LB_CHECK_EQ (res.status, 200);
      LB_CHECK_EQ (res.body, TEST_BODY);
      LB_CHECK_EQ (res.header ("x-tag-cached"), "yes");
      LB_CHECK_EQ (res.header ("x-tag-test"), "cache_test");
    }

  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (cache_eviction)
{
  const std::string large (1024, 'X');
  std::vector<std::string> locations;
  for (int i = 0; i < 20; ++i)
    {
      locations.push_back (create (large + std::to_string (i)));
    }

  for (std::size_t i = 0; i < locations.size (); ++i)
    {
      response res = get (locations[i]);
      LB_CHECK_EQ (res.status, 200);
      LB_CHECK_EQ (res.body, large + std::to_string (i));
    }

  LB_CHECK_EQ (get (locations[0]).status, 200);

  for (const auto &location : locations)
    {
      LB_CHECK_EQ (del (location).status, 204);
    }
}

LB_TEST (cache_invalidation)
{
  const std::string data = "Data to be cached and invalidated";
  const std::string location = create (data);
  LB_CHECK_EQ (get (location).body, data);

  LB_CHECK_EQ (del (location).status, 204);
  LB_CHECK_EQ (get (location).status, 404);
}

LB_TEST (cache_upsert_invalidation)
{
  const std::string location = create ("Original data");
  LB_CHECK_EQ (get (location).body, "Original data");

  LB_CHECK_EQ (put (location, "Updated data after upsert").status, 204);

  response res = get (location);
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.body, "Updated data after upsert");

  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (list_empty)
{
  response res = get ("/");
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.body, "");
}

LB_TEST (list_single_object)
{
  const std::string location = create (TEST_BODY);

  response res = get ("/");
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.body, location.substr (1) + "\n");

  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (list_multiple_objects)
{
  std::vector<std::string> locations;
  for (int i = 0; i < 5; ++i)
    {
      locations.push_back (create (TEST_BODY + std::to_string (i)));
    }

  std::vector<std::string> ids = listed ();
  LB_CHECK_EQ (ids.size (), 5u);
  for (const auto &id : ids)
    {
      LB_CHECK (liteblob::validate_uuid (id));
    }
  for (const auto &location : locations)
    {
      LB_CHECK (contains (ids, location.substr (1)));
    }

  for (const auto &location : locations)
    {
      LB_CHECK_EQ (del (location).status, 204);
    }
}

LB_TEST (list_after_delete)
{
  std::vector<std::string> locations;
  for (int i = 0; i < 3; ++i)
    {
      locations.push_back (create (TEST_BODY + std::to_string (i)));
    }
  LB_CHECK_EQ (del (locations[1]).status, 204);

  std::vector<std::string> ids = listed ();
  LB_CHECK_EQ (ids.size (), 2u);
  LB_CHECK (!contains (ids, locations[1].substr (1)));
  LB_CHECK (contains (ids, locations[0].substr (1)));
  LB_CHECK (contains (ids, locations[2].substr (1)));

  LB_CHECK_EQ (del (locations[0]).status, 204);
  LB_CHECK_EQ (del (locations[2]).status, 204);
}

LB_TEST (list_after_upsert)
{
  const std::string location = create (TEST_BODY);
  LB_CHECK_EQ (listed ().size (), 1u);

  LB_CHECK_EQ (put (location, "Updated content").status, 204);
  LB_CHECK_EQ (listed ().size (), 1u);

  const std::string new_uuid = "12345678-1234-1234-1234-123456789abc";
  LB_CHECK_EQ (put ("/" + new_uuid, TEST_BODY).status, 201);
  LB_CHECK_EQ (listed ().size (), 2u);

  LB_CHECK_EQ (del (location).status, 204);
  LB_CHECK_EQ (del ("/" + new_uuid).status, 204);
}

LB_TEST (object_too_large)
{
  // The announced size alone is enough for the server to refuse.
  response res = testhttp::raw_request (
      g_port,
      "POST / HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Length: 1048577\r\n\r\n");
  LB_CHECK_EQ (res.status, 413);
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Tests of the 2.0 API
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

response
send (verb method, const std::string &target, const header_list &headers = {},
      const std::string &body = {})
{
  return testhttp::request (g_port, method, target, body, headers);
}

// Sends requests over one connection and reads one response per request;
// 1xx responses are read and skipped.
std::vector<response>
on_one_connection (unsigned short port,
                   const std::vector<std::string> &requests)
{
  namespace net = testhttp::net;
  namespace http = testhttp::http;
  net::io_context ioc;
  testhttp::tcp::resolver resolver (ioc);
  testhttp::beast::tcp_stream stream (ioc);
  stream.connect (resolver.resolve ("127.0.0.1", std::to_string (port)));
  testhttp::beast::flat_buffer buffer;
  std::vector<response> out;
  for (const auto &text : requests)
    {
      net::write (stream, net::buffer (text));
      for (;;)
        {
          http::response_parser<http::string_body> parser;
          if (text.rfind ("HEAD ", 0) == 0)
            {
              parser.skip (true);
            }
          http::read (stream, buffer, parser);
          response res;
          res.status = static_cast<int> (parser.get ().result_int ());
          res.body = parser.get ().body ();
          for (const auto &field : parser.get ())
            {
              res.headers[testhttp::lower (std::string (field.name_string ()))]
                  = std::string (field.value ());
            }
          if (res.status >= 200)
            {
              out.push_back (std::move (res));
              break;
            }
        }
    }
  return out;
}

// The Repr-Digest of a body.
std::string
digest_of (const std::string &data)
{
  liteblob::sha256 h;
  h.update (data.data (), data.size ());
  return liteblob::http_util::digest_field (h.hex_digest ());
}

// ETags are 16 hex digits in quotes and change with every write.
bool
is_version_etag (const std::string &tag)
{
  return tag.size () == 18 && tag.front () == '"' && tag.back () == '"'
         && tag.find_first_not_of ("0123456789abcdef", 1) == 17;
}

fs::path
fresh_root ()
{
  static int counter = 0;
  fs::path dir
      = g_meta_dir.parent_path () / ("extra" + std::to_string (++counter));
  fs::create_directories (dir);
  return dir;
}

liteblob::config
extra_config ()
{
  const fs::path root = fresh_root ();
  liteblob::config cfg;
  cfg.store = (root / "store").string ();
  cfg.meta = (root / "meta").string ();
  return cfg;
}

} // namespace

LB_TEST (get_describes_the_object)
{
  const std::string location
      = create ("hello", { { "content-type", "text/plain; charset=utf-8" },
                           { "x-tag-kind", "note" } });
  response res = get (location);
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.body, "hello");
  LB_CHECK_EQ (res.header ("content-type"), "text/plain; charset=utf-8");
  LB_CHECK_EQ (res.header ("content-length"), "5");
  LB_CHECK (is_version_etag (res.header ("etag")));
  LB_CHECK_EQ (res.header ("repr-digest"), digest_of ("hello"));
  LB_CHECK_EQ (res.header ("accept-ranges"), "bytes");
  LB_CHECK_EQ (res.header ("x-content-type-options"), "nosniff");
  LB_CHECK (res.header ("content-security-policy").find ("sandbox")
            != std::string::npos);
  LB_CHECK (res.header ("last-modified").find (" GMT") != std::string::npos);
  LB_CHECK (res.has_header ("date"));
  LB_CHECK_EQ (res.header ("x-tag-kind"), "note");
  LB_CHECK (!res.has_header ("content-disposition"));
  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (head_sends_headers_only)
{
  const std::string location = create ("twelve bytes");
  response res = send (verb::head, location);
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.header ("content-length"), "12");
  LB_CHECK (is_version_etag (res.header ("etag")));
  LB_CHECK_EQ (res.header ("repr-digest"), digest_of ("twelve bytes"));
  LB_CHECK (res.body.empty ());

  // The connection stays usable after HEAD.
  const std::string target = location + " HTTP/1.1\r\nHost: x\r\n\r\n";
  auto both
      = on_one_connection (g_port, { "HEAD " + target, "GET " + target });
  LB_REQUIRE_EQ (both.size (), 2u);
  LB_CHECK_EQ (both[1].body, "twelve bytes");
  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (untyped_objects_are_octet_streams)
{
  const std::string location = create ("x");
  LB_CHECK_EQ (get (location).header ("content-type"),
               "application/octet-stream");
  LB_CHECK_EQ (del (location).status, 204);

  const std::string curl_default = create (
      "x", { { "content-type", "application/x-www-form-urlencoded" } });
  LB_CHECK_EQ (get (curl_default).header ("content-type"),
               "application/octet-stream");
  LB_CHECK_EQ (del (curl_default).status, 204);
}

LB_TEST (empty_objects)
{
  const std::string location = create ("");
  response res = get (location);
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.header ("content-length"), "0");
  LB_CHECK (res.body.empty ());
  LB_CHECK_EQ (send (verb::head, location).header ("content-length"), "0");
  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (risky_types_download)
{
  const std::string location = create ("<script>alert(1)</script>",
                                       { { "content-type", "Text/HTML" } });
  response res = get (location);
  LB_CHECK_EQ (res.header ("content-disposition"), "attachment");
  LB_CHECK_EQ (res.header ("x-content-type-options"), "nosniff");
  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (filenames_come_back)
{
  const std::string cd = "content-disposition";
  std::string location
      = create ("x", { { "content-type", "image/png" },
                       { cd, "attachment; filename=\"a b.png\"" } });
  const std::string plain = "inline; filename=\"a b.png\"";
  LB_CHECK_EQ (get (location).header (cd), plain);
  LB_CHECK_EQ (send (verb::head, location).header (cd), plain);
  LB_CHECK_EQ (
      send (verb::get, location, { { "range", "bytes=0-0" } }).header (cd),
      plain);

  // Tags change without it; a replacement without a name has none.
  response res
      = send (verb::patch, location,
              { { "x-tag-a", "b" }, { "accept", "application/json" } });
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK (res.body.find ("\"filename\":\"a b.png\"") != std::string::npos);
  LB_CHECK_EQ (get (location).header (cd), plain);
  LB_CHECK_EQ (put (location, "y").status, 204);
  LB_CHECK (!get (location).has_header (cd));
  LB_CHECK_EQ (del (location).status, 204);

  // Raw UTF-8, as curl sends it. Who uploads does not choose the type.
  location = create ("<script>alert(1)</script>",
                     { { "content-type", "text/html" },
                       { cd, "inline; filename=\"caf\xc3\xa9.html\"" } });
  LB_CHECK_EQ (get (location).header (cd),
               "attachment; filename=\"caf_.html\"; "
               "filename*=UTF-8''caf%C3%A9.html");
  LB_CHECK_EQ (del (location).status, 204);

  // Without a name the header says nothing.
  location = create ("x", { { cd, "attachment" } });
  LB_CHECK (!get (location).has_header (cd));
  LB_CHECK_EQ (del (location).status, 204);

  for (const std::string bad :
       { "attachment; filename=\"a", "attachment; filename*=UTF-8''%0Aa",
         "attachment; filename=\"..\"" })
    {
      LB_CHECK_EQ (send (verb::post, "/", { { cd, bad } }).status, 400);
    }
  LB_CHECK_EQ (
      send (verb::post, "/",
            { { cd, "attachment; filename=" + std::string (256, 'a') } })
          .status,
      400);
}

LB_TEST (ranges)
{
  const std::string location = create ("0123456789");
  response res = send (verb::get, location, { { "range", "bytes=2-5" } });
  LB_CHECK_EQ (res.status, 206);
  LB_CHECK_EQ (res.body, "2345");
  LB_CHECK_EQ (res.header ("content-range"), "bytes 2-5/10");
  LB_CHECK_EQ (res.header ("content-length"), "4");

  res = send (verb::get, location, { { "range", "bytes=-3" } });
  LB_CHECK_EQ (res.status, 206);
  LB_CHECK_EQ (res.body, "789");

  res = send (verb::get, location, { { "range", "bytes=7-" } });
  LB_CHECK_EQ (res.body, "789");

  res = send (verb::get, location, { { "range", "bytes=10-" } });
  LB_CHECK_EQ (res.status, 416);
  LB_CHECK_EQ (res.header ("content-range"), "bytes */10");

  res = send (verb::get, location, { { "range", "bytes=0-1,4-5" } });
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.body, "0123456789");

  // A stale If-Range means the whole, current object.
  res = send (verb::get, location,
              { { "range", "bytes=0-1" }, { "if-range", "\"old\"" } });
  LB_CHECK_EQ (res.status, 200);
  res = send (verb::get, location,
              { { "range", "bytes=0-1" },
                { "if-range", get (location).header ("etag") } });
  LB_CHECK_EQ (res.status, 206);
  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (conditional_get)
{
  const std::string location = create ("cache me", { { "x-tag-v", "1" } });
  const std::string tag = get (location).header ("etag");

  response res = send (verb::get, location, { { "if-none-match", tag } });
  LB_CHECK_EQ (res.status, 304);
  LB_CHECK (res.body.empty ());
  LB_CHECK_EQ (res.header ("etag"), tag);
  LB_CHECK_EQ (res.header ("x-tag-v"), "1");

  res = send (verb::get, location,
              { { "if-none-match", "\"other\", " + tag } });
  LB_CHECK_EQ (res.status, 304);
  res = send (verb::get, location, { { "if-none-match", "\"other\"" } });
  LB_CHECK_EQ (res.status, 200);

  res = send (verb::get, location,
              { { "if-modified-since", "Fri, 01 Jan 2100 00:00:00 GMT" } });
  LB_CHECK_EQ (res.status, 304);
  res = send (verb::get, location,
              { { "if-modified-since", "Thu, 01 Jan 1970 00:00:00 GMT" } });
  LB_CHECK_EQ (res.status, 200);

  res = send (verb::get, location, { { "if-match", "\"other\"" } });
  LB_CHECK_EQ (res.status, 412);
  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (conditional_put)
{
  const std::string id = "/0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1";
  response res = put (id, "v1", { { "if-match", "\"nope\"" } });
  LB_CHECK_EQ (res.status, 412);

  res = put (id, "v1", { { "if-none-match", "*" } });
  LB_CHECK_EQ (res.status, 201);
  const std::string v1 = res.header ("etag");
  LB_CHECK (is_version_etag (v1));
  LB_CHECK_EQ (res.header ("repr-digest"), digest_of ("v1"));
  LB_CHECK_EQ (res.header ("location"), id);

  res = put (id, "v2", { { "if-none-match", "*" } });
  LB_CHECK_EQ (res.status, 412);
  LB_CHECK_EQ (get (id).body, "v1");

  res = put (id, "v2", { { "if-match", "\"nope\"" } });
  LB_CHECK_EQ (res.status, 412);
  res = put (id, "v2", { { "if-match", v1 } });
  LB_CHECK_EQ (res.status, 204);
  const std::string v2 = res.header ("etag");
  LB_CHECK_EQ (get (id).body, "v2");

  // A tag change is a change too: the same If-Match works only once.
  res = send (verb::patch, id, { { "x-tag-a", "1" }, { "if-match", v2 } });
  LB_CHECK_EQ (res.status, 204);
  const std::string v3 = res.header ("etag");
  LB_CHECK (v3 != v2);
  res = send (verb::patch, id, { { "x-tag-a", "2" }, { "if-match", v2 } });
  LB_CHECK_EQ (res.status, 412);
  LB_CHECK_EQ (get (id).header ("x-tag-a"), "1");

  res = send (verb::delete_, id, { { "if-match", v1 } });
  LB_CHECK_EQ (res.status, 412);
  res = send (verb::delete_, id, { { "if-match", v3 } });
  LB_CHECK_EQ (res.status, 204);
}

LB_TEST (patch_merges_tags)
{
  const std::string location
      = create ("body", { { "x-tag-a", "1" }, { "x-tag-b", "2" } });
  response res
      = send (verb::patch, location,
              { { "x-tag-b", "3" }, { "x-tag-c", "4" }, { "x-tag-a", "" } });
  LB_CHECK_EQ (res.status, 204);
  LB_CHECK_EQ (res.header ("x-tag-c"), "4");

  res = get (location);
  LB_CHECK_EQ (res.body, "body");
  LB_CHECK (!res.has_header ("x-tag-a"));
  LB_CHECK_EQ (res.header ("x-tag-b"), "3");
  LB_CHECK_EQ (res.header ("x-tag-c"), "4");

  LB_CHECK_EQ (send (verb::patch, location).status, 400);
  LB_CHECK_EQ (send (verb::patch, location, { { "x-tag-bad", "a b" } }).status,
               400);
  LB_CHECK_EQ (send (verb::patch, location,
                     { { "x-tag-d", "5" }, { "if-match", "\"nope\"" } })
                   .status,
               412);
  LB_CHECK_EQ (
      send (verb::patch, "/" + TEST_UUID, { { "x-tag-d", "5" } }).status, 404);
  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (tag_prefix_ignores_case)
{
  const std::string location = create ("x", { { "X-Tag-Kind", "photo" } });
  response res = get (location);
  LB_CHECK_EQ (res.header ("x-tag-kind"), "photo");
  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (too_many_tags)
{
  header_list tags;
  for (int i = 0; i < LB_TAGS_MAX + 1; ++i)
    {
      tags.emplace_back ("x-tag-t" + std::to_string (i), "v");
    }
  LB_CHECK_EQ (post ("x", tags).status, 400);
}

LB_TEST (errors_are_problems)
{
  response res = get ("/" + TEST_UUID);
  LB_CHECK_EQ (res.status, 404);
  LB_CHECK_EQ (res.header ("content-type"), "application/problem+json");
  LB_CHECK (res.body.find ("\"status\":404") != std::string::npos);
  LB_CHECK (res.body.find ("\"title\":\"Not Found\"") != std::string::npos);

  res = get ("/nope");
  LB_CHECK_EQ (res.status, 400);
  LB_CHECK (res.body.find ("UUID") != std::string::npos);

  res = send (verb::put, "/");
  LB_CHECK_EQ (res.status, 405);
  LB_CHECK_EQ (res.header ("allow"), "GET, HEAD, POST");
  LB_CHECK_EQ (get ("/_/nothing").status, 404);
}

LB_TEST (post_can_answer_json)
{
  response res = post ("abc", { { "accept", "application/json" },
                                { "x-tag-k", "v" },
                                { "content-type", "text/plain" } });
  LB_CHECK_EQ (res.status, 201);
  LB_CHECK_EQ (res.header ("content-type"), "application/json");
  const std::string location = res.header ("location");
  LB_CHECK (res.body.find ("\"id\":\"" + location.substr (1) + "\"")
            != std::string::npos);
  LB_CHECK (res.body.find ("\"sha256\":\"ba7816bf") != std::string::npos);
  LB_CHECK (res.body.find ("\"tags\":{\"k\":\"v\"}") != std::string::npos);
  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (list_pages_and_filters)
{
  std::vector<std::string> ids;
  for (int i = 0; i < 5; ++i)
    {
      ids.push_back (
          create ("x", { { "x-tag-n", i % 2 == 0 ? "even" : "odd" } })
              .substr (1));
    }
  std::sort (ids.begin (), ids.end ());

  response res = send (verb::get, "/?limit=2");
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.body, ids[0] + "\n" + ids[1] + "\n");
  LB_CHECK_EQ (res.header ("link"),
               "</?after=" + ids[1] + "&limit=2>; rel=\"next\"");

  res = send (verb::get, "/?limit=2&after=" + ids[1]);
  LB_CHECK_EQ (res.body, ids[2] + "\n" + ids[3] + "\n");
  res = send (verb::get, "/?limit=2&after=" + ids[3]);
  LB_CHECK_EQ (res.body, ids[4] + "\n");
  LB_CHECK (!res.has_header ("link"));

  res = send (verb::get, "/?tag.n=even");
  LB_CHECK_EQ (std::count (res.body.begin (), res.body.end (), '\n'), 3);

  res = send (verb::get, "/?limit=1", { { "accept", "application/json" } });
  LB_CHECK_EQ (res.header ("content-type"), "application/json");
  LB_CHECK (res.body.find ("{\"objects\":[{\"id\":\"" + ids[0] + "\"") == 0);
  LB_CHECK (res.body.find ("\"next\":\"" + ids[0] + "\"")
            != std::string::npos);
  res = send (verb::get, "/?format=json&tag.n=odd");
  LB_CHECK (res.body.find ("\"next\":null") != std::string::npos);
  LB_CHECK (res.body.find ("\"n\":\"odd\"") != std::string::npos);
  LB_CHECK (res.body.find ("\"n\":\"even\"") == std::string::npos);

  LB_CHECK_EQ (send (verb::get, "/?limit=0").status, 400);
  LB_CHECK_EQ (send (verb::get, "/?colour=red").status, 400);
  for (const auto &id : ids)
    {
      LB_CHECK_EQ (del ("/" + id).status, 204);
    }
}

LB_TEST (health_and_info)
{
  response res = get ("/_/health");
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.body, "{\"status\":\"ok\"}\n");
  res = get ("/_/info");
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK (res.body.find ("\"version\":\"" LB_VERSION "\"")
            != std::string::npos);
  LB_CHECK (res.body.find ("\"plugin\":{\"name\":\"fs\"")
            != std::string::npos);
  LB_CHECK (res.body.find ("\"checksum\":\"sha256\"") != std::string::npos);
  res = get ("/_/check");
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.body, "{\"complete\":true}\n");
}

LB_TEST (keep_alive_across_requests)
{
  const std::string body = "kept alive";
  auto responses = on_one_connection (
      g_port, { "POST / HTTP/1.1\r\nHost: x\r\nContent-Length: "
                    + std::to_string (body.size ()) + "\r\n\r\n" + body,
                "GET /_/health HTTP/1.1\r\nHost: x\r\n\r\n",
                "GET /_/health HTTP/1.1\r\nHost: x\r\n\r\n" });
  LB_REQUIRE_EQ (responses.size (), 3u);
  LB_CHECK_EQ (responses[0].status, 201);
  LB_CHECK_EQ (responses[2].status, 200);
  LB_CHECK_EQ (del (responses[0].header ("location")).status, 204);
}

LB_TEST (chunked_upload)
{
  auto responses = on_one_connection (
      g_port, { "POST / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n"
                "\r\n5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n" });
  LB_REQUIRE_EQ (responses.size (), 1u);
  LB_REQUIRE_EQ (responses[0].status, 201);
  const std::string location = responses[0].header ("location");
  LB_CHECK_EQ (get (location).body, "hello world");
  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (expect_continue)
{
  namespace net = testhttp::net;
  namespace http = testhttp::http;
  net::io_context ioc;
  testhttp::tcp::resolver resolver (ioc);
  testhttp::beast::tcp_stream stream (ioc);
  stream.connect (resolver.resolve ("127.0.0.1", std::to_string (g_port)));
  testhttp::beast::flat_buffer buffer;

  const std::string head
      = "POST / HTTP/1.1\r\nHost: x\r\nExpect: 100-continue\r\n"
        "Content-Length: 4\r\n\r\n";
  net::write (stream, net::buffer (head));
  http::response<http::empty_body> cont;
  http::read (stream, buffer, cont);
  LB_CHECK_EQ (cont.result_int (), 100u);

  net::write (stream, net::buffer (std::string ("body")));
  http::response<http::string_body> res;
  http::read (stream, buffer, res);
  LB_REQUIRE_EQ (res.result_int (), 201u);
  const std::string location (res[http::field::location]);
  LB_CHECK_EQ (get (location).body, "body");
  LB_CHECK_EQ (del (location).status, 204);

  // Refused before the body comes: no 100, just the answer.
  net::write (stream,
              net::buffer (std::string ("POST / HTTP/1.1\r\nHost: x\r\n"
                                        "Expect: 100-continue\r\n"
                                        "Content-Length: 99999999\r\n\r\n")));
  http::response<http::string_body> refused;
  http::read (stream, buffer, refused);
  LB_CHECK_EQ (refused.result_int (), 413u);
}

LB_TEST (token_protects_everything_but_health)
{
  auto cfg = extra_config ();
  cfg.token = "s3cret";
  testhttp::running_server srv (cfg);

  auto res = testhttp::request (srv.port (), verb::get, "/");
  LB_CHECK_EQ (res.status, 401);
  LB_CHECK_EQ (res.header ("www-authenticate"), "Bearer realm=\"liteblob\"");
  res = testhttp::request (srv.port (), verb::post, "/", "x",
                           { { "authorization", "Bearer wrong" } });
  LB_CHECK_EQ (res.status, 401);
  res = testhttp::request (srv.port (), verb::post, "/", "x",
                           { { "authorization", "Bearer s3cret" } });
  LB_CHECK_EQ (res.status, 201);
  res = testhttp::request (srv.port (), verb::get, "/_/health");
  LB_CHECK_EQ (res.status, 200);
  res = testhttp::request (srv.port (), verb::get, "/_/info");
  LB_CHECK_EQ (res.status, 401);
}

LB_TEST (content_type_modes)
{
  const std::string png ("\x89PNG\r\n\x1a\n\0\0\0\rIHDR", 16);
  {
    auto cfg = extra_config ();
    cfg.content_type = liteblob::content_type_mode::sniff;
    testhttp::running_server srv (cfg);
    auto res = testhttp::request (
        srv.port (), verb::post, "/", png,
        { { "content-type", "application/octet-stream" } });
    LB_REQUIRE_EQ (res.status, 201);
    res = testhttp::request (srv.port (), verb::get, res.header ("location"));
    LB_CHECK_EQ (res.header ("content-type"), "image/png");

    res = testhttp::request (srv.port (), verb::post, "/", "plain words");
    res = testhttp::request (srv.port (), verb::get, res.header ("location"));
    LB_CHECK_EQ (res.header ("content-type"), "text/plain; charset=utf-8");

    // curl's default for --data-binary does not count as a type.
    res = testhttp::request (
        srv.port (), verb::post, "/", png,
        { { "content-type", "application/x-www-form-urlencoded" } });
    res = testhttp::request (srv.port (), verb::get, res.header ("location"));
    LB_CHECK_EQ (res.header ("content-type"), "image/png");

    res = testhttp::request (srv.port (), verb::post, "/", png,
                             { { "content-type", "image/x-custom" } });
    res = testhttp::request (srv.port (), verb::get, res.header ("location"));
    LB_CHECK_EQ (res.header ("content-type"), "image/x-custom");
  }
  {
    auto cfg = extra_config ();
    cfg.content_type = liteblob::content_type_mode::off;
    testhttp::running_server srv (cfg);
    auto res = testhttp::request (srv.port (), verb::post, "/", "x",
                                  { { "content-type", "text/html" } });
    res = testhttp::request (srv.port (), verb::get, res.header ("location"));
    LB_CHECK_EQ (res.header ("content-type"), "application/octet-stream");
    LB_CHECK (!res.has_header ("content-disposition"));
  }
}

LB_TEST (early_answers_arrive)
{
  namespace net = testhttp::net;
  // The client still sends when the answer is out: it must be able to, and
  // to read the answer after that.
  net::io_context ioc;
  testhttp::tcp::socket socket (ioc);
  socket.connect ({ net::ip::make_address ("127.0.0.1"), g_port });
  net::write (socket,
              net::buffer (std::string ("POST / HTTP/1.1\r\nHost: x\r\n"
                                        "Content-Length: 99999999\r\n\r\n")));
  const std::string piece (100000, 'x');
  for (int i = 0; i < 3; ++i)
    {
      std::this_thread::sleep_for (std::chrono::milliseconds (100));
      boost::beast::error_code ec;
      net::write (socket, net::buffer (piece), ec);
      LB_CHECK (!ec);
    }
  std::string answer;
  boost::beast::error_code ec;
  net::read (socket, net::dynamic_buffer (answer), ec);
  LB_CHECK (ec == net::error::eof);
  LB_CHECK (answer.starts_with ("HTTP/1.1 413 "));
}

LB_TEST (chunked_upload_over_limit)
{
  auto cfg = extra_config ();
  cfg.limit = 8;
  testhttp::running_server srv (cfg);
  response res = testhttp::raw_request (
      srv.port (),
      "POST / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n\r\n"
      "5\r\nhello\r\n6\r\n world\r\n0\r\n\r\n");
  LB_CHECK_EQ (res.status, 413);
  LB_CHECK (testhttp::request (srv.port (), verb::get, "/").body.empty ());
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Existing clients and stores
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

// Requests as older LiteBlob clients send them, and the answers they accept.
LB_TEST (existing_client_create_read_delete)
{
  const std::string photo
      = std::string ("\xFF\xD8\xFF\xE0", 4) + std::string (100000, '\x42');
  response res = post (photo, { { "content-type", "application/octet-stream" },
                                { "x-tag-album", "a-123" },
                                { "x-tag-owner", "o-9" } });
  LB_REQUIRE (res.status == 200 || res.status == 201 || res.status == 204);
  const std::string location = res.header ("location");
  // They take the id from the end: a slash and 36 characters.
  LB_REQUIRE_EQ (location.size (), 37u);
  LB_CHECK_EQ (location[0], '/');
  LB_CHECK (location.find_first_not_of ("0123456789abcdefABCDEF-", 1)
            == std::string::npos);

  res = send (verb::get, location,
              { { "accept-type", "application/octet-stream" } });
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK (res.body == photo);
  LB_CHECK_EQ (res.header ("x-tag-album"), "a-123");
  LB_CHECK_EQ (res.header ("x-tag-owner"), "o-9");

  res = del (location);
  LB_CHECK (res.status == 200 || res.status == 204);
  res = send (verb::get, location,
              { { "accept-type", "application/octet-stream" } });
  LB_CHECK (res.status >= 400 && res.status < 500);
}

LB_TEST (store_and_command_line_of_an_earlier_version)
{
  // The store an earlier server left behind, adopted once, then opened with
  // the path of the former fs library as --plugin.
  auto cfg = extra_config ();
  const std::string id = "97d861e6-ac71-4e6e-8ff9-1fb4c4991540";
  fs::create_directories (cfg.store);
  fs::create_directories (cfg.meta);
  std::ofstream (fs::path (cfg.store) / id, std::ios::binary) << "old photo";
  std::ofstream (fs::path (cfg.meta) / (id + ".ini")) << "[tags]\nalbum=old\n";
  cfg.adopt = true;
  LB_REQUIRE (liteblob::store::open (cfg).ok ());
  cfg.adopt = false;
  cfg.plugin = "/opt/liteblob/lib/libfs-liteblob.so";
  cfg.limit = 67108864;
  testhttp::running_server srv (cfg);

  response res = testhttp::request (srv.port (), verb::get, "/" + id);
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.body, "old photo");
  LB_CHECK_EQ (res.header ("x-tag-album"), "old");
  LB_CHECK_EQ (res.header ("content-type"), "application/octet-stream");
  // Size and time, and as good for a condition as a version.
  const std::string etag = res.header ("etag");
  LB_CHECK (etag.rfind ("\"9-", 0) == 0);
  res = testhttp::request (srv.port (), verb::delete_, "/" + id, {},
                           { { "if-match", "\"9-1\"" } });
  LB_CHECK_EQ (res.status, 412);
  res = testhttp::request (srv.port (), verb::delete_, "/" + id, {},
                           { { "if-match", etag } });
  LB_CHECK_EQ (res.status, 204);
}

LB_TEST (short_plugin_reads_send_the_whole_body)
{
  // A plugin may return fewer bytes than asked for, on any read.
  liteblob::config cfg = extra_config ();
  cfg.plugin = LITEBLOB_TEST_MEM_PLUGIN;
  cfg.options["short_reads"] = "3";
  cfg.cache = 0;
  testhttp::running_server srv (cfg);
  const std::string id = "/0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1";
  response res = testhttp::request (srv.port (), verb::put, id, "abcdefgh");
  LB_REQUIRE_EQ (res.status, 201);
  res = testhttp::request (srv.port (), verb::get, id);
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.body, "abcdefgh");
  res = testhttp::request (srv.port (), verb::get, id, {},
                           { { "range", "bytes=2-6" } });
  LB_CHECK_EQ (res.status, 206);
  LB_CHECK_EQ (res.body, "cdefg");
}

LB_TEST (listing_reports_unreadable_metadata)
{
  // An object whose metadata cannot be read is an error, not a gap.
  const std::string bad = "0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1";
  liteblob::config cfg = extra_config ();
  cfg.plugin = LITEBLOB_TEST_MEM_PLUGIN;
  cfg.options["fail_meta"] = bad;
  cfg.cache = 0;
  testhttp::running_server srv (cfg);
  LB_REQUIRE_EQ (
      testhttp::request (srv.port (), verb::put, "/" + bad, "x").status, 201);
  LB_REQUIRE_EQ (testhttp::request (srv.port (), verb::post, "/", "y").status,
                 201);
  LB_CHECK_EQ (testhttp::request (srv.port (), verb::head, "/" + bad).status,
               500);
  response res = testhttp::request (srv.port (), verb::get, "/?format=json");
  LB_CHECK_EQ (res.status, 500);
  res = testhttp::request (srv.port (), verb::get, "/");
  LB_CHECK_EQ (res.status, 200); // Ids alone need no metadata.
}

LB_TEST (tag_names_ignore_case)
{
  const std::string location = create ("x", { { "x-tag-Album", "Summer" } });
  response res = send (
      verb::patch, location,
      { { "x-tag-ALBUM", "Winter" }, { "accept", "application/json" } });
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK (res.body.find ("\"tags\":{\"album\":\"Winter\"}")
            != std::string::npos);
  res = send (verb::get, "/?format=json&tag.Album=Winter");
  LB_CHECK (res.body.find (location.substr (1)) != std::string::npos);
  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (content_digest_guards_the_body)
{
  const std::string id = "/0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1";
  LB_REQUIRE_EQ (put (id, "aaa").status, 201);
  response res = put (id, "bbb", { { "content-digest", digest_of ("ccc") } });
  LB_CHECK_EQ (res.status, 400);
  LB_CHECK_EQ (get (id).body, "aaa");
  res = put (id, "bbb", { { "content-digest", "sha-256=:nonsense:" } });
  LB_CHECK_EQ (res.status, 400);
  res = put (id, "bbb", { { "content-digest", digest_of ("bbb") } });
  LB_CHECK_EQ (res.status, 204);
  LB_CHECK_EQ (get (id).body, "bbb");
  LB_CHECK_EQ (del (id).status, 204);
}

LB_TEST (if_range_needs_an_etag)
{
  const std::string location = create ("0123456789");
  const response first = get (location);
  const auto resume = [&] (const char *validator)
    {
      return send (verb::get, location,
                   { { "range", "bytes=0-1" },
                     { "if-range", first.header (validator) } });
    };
  LB_CHECK_EQ (resume ("etag").status, 206);

  // Another write in the same second has the same date, so a date is never
  // enough to continue a download: the answer is the whole object.
  LB_CHECK_EQ (resume ("last-modified").status, 200);
  LB_REQUIRE_EQ (put (location, "ABCDEFGHIJ").status, 204);
  for (const char *validator : { "etag", "last-modified" })
    {
      const response again = resume (validator);
      LB_CHECK_EQ (again.status, 200);
      LB_CHECK_EQ (again.body, "ABCDEFGHIJ");
    }
  response res;
  res = send (verb::get, location,
              { { "range", "bytes=0-1" },
                { "if-range", "Thu, 01 Jan 1970 00:00:00 GMT" } });
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (del (location).status, 204);
}

LB_TEST (next_link_keeps_the_format)
{
  const std::string a = create ("a");
  const std::string b = create ("b");
  response res = send (verb::get, "/?format=json&limit=1");
  const std::string link = res.header ("link");
  LB_CHECK (link.find ("&format=json") != std::string::npos);
  res = send (verb::get, link.substr (1, link.find ('>') - 1));
  LB_CHECK_EQ (res.header ("content-type"), "application/json");
  LB_CHECK_EQ (del (a).status, 204);
  LB_CHECK_EQ (del (b).status, 204);
}

LB_TEST (list_page_borders)
{
  std::vector<std::string> ids;
  for (int i = 0; i < 6; ++i)
    {
      ids.push_back (create ("x").substr (1));
    }
  std::sort (ids.begin (), ids.end ());
  const auto lines = [&ids] (std::size_t from, std::size_t to)
    {
      std::string out;
      for (std::size_t i = from; i < to; ++i)
        {
          out += ids[i] + "\n";
        }
      return out;
    };

  // Exactly as many as fit: no next page.
  response res = send (verb::get, "/?limit=6");
  LB_CHECK_EQ (res.body, lines (0, 6));
  LB_CHECK (!res.has_header ("link"));
  res = send (verb::get, "/?limit=5");
  LB_CHECK_EQ (res.body, lines (0, 5));
  LB_CHECK (res.has_header ("link"));
  res = send (verb::get, "/?limit=18446744073709551615");
  LB_CHECK_EQ (res.body, lines (0, 6));
  res = send (verb::get, "/?limit=3&after=" + ids[2]);
  LB_CHECK_EQ (res.body, lines (3, 6));
  LB_CHECK (!res.has_header ("link"));

  // A cursor need not be an object, nor an id.
  LB_CHECK_EQ (send (verb::get, "/?limit=9&after=0").body, lines (0, 6));
  LB_CHECK_EQ (send (verb::get, "/?after=" + ids[4]).body, lines (5, 6));
  res = send (verb::get, "/?limit=9&after=zebra");
  LB_CHECK_EQ (res.status, 200);
  LB_CHECK_EQ (res.body, "");
  LB_CHECK (send (verb::get, "/?format=json&after=" + ids[5]).body
            == "{\"objects\":[],\"next\":null}\n");

  // Changes between two pages show on the second.
  LB_CHECK_EQ (send (verb::get, "/?limit=2").body, lines (0, 2));
  LB_CHECK_EQ (del ("/" + ids[1]).status, 204); // The cursor itself.
  LB_CHECK_EQ (del ("/" + ids[3]).status, 204);
  ids.push_back (create ("y").substr (1));
  res = send (verb::get, "/?limit=9&after=" + ids[1]);
  LB_CHECK_EQ (res.body, lines (2, 3) + lines (4, 7));
  for (const std::size_t i : { 0u, 2u, 4u, 5u, 6u })
    {
      LB_CHECK_EQ (del ("/" + ids[i]).status, 204);
    }
}

LB_TEST (list_filter_looks_past_a_batch)
{
  // Matches far apart: the server reads the ids in several steps.
  liteblob::config cfg = extra_config ();
  cfg.plugin = LITEBLOB_TEST_MEM_PLUGIN;
  testhttp::running_server srv (cfg);
  auto st = liteblob::store::open (cfg);
  LB_REQUIRE (st.ok ());
  std::vector<std::string> matches;
  for (int i = 0; i < 2500; ++i)
    {
      liteblob::write_options o;
      if (i % 1100 == 1099)
        {
          o.tags["pick"] = "yes";
        }
      auto up = (*st)->create (o);
      LB_REQUIRE (up.ok ());
      LB_REQUIRE (up->commit ().ok ());
      if (!o.tags.empty ())
        {
          matches.push_back (up->id ());
        }
    }
  LB_REQUIRE_EQ (matches.size (), 2u);
  response res
      = testhttp::request (srv.port (), verb::get, "/?limit=1&tag.pick=yes");
  LB_CHECK_EQ (res.body, matches[0] + "\n");
  LB_CHECK_EQ (res.header ("link"), "</?after=" + matches[0]
                                        + "&limit=1&tag.pick=yes>; "
                                          "rel=\"next\"");
  res = testhttp::request (srv.port (), verb::get,
                           "/?limit=1&tag.pick=yes&after=" + matches[0]);
  LB_CHECK_EQ (res.body, matches[1] + "\n");
  LB_CHECK (!res.has_header ("link"));
}

// Shortens the server's time limit within bodies for one test.
struct short_body_timeout
{
  short_body_timeout ()
  {
    liteblob::timeouts::body = std::chrono::milliseconds (400);
  }
  ~short_body_timeout () { liteblob::timeouts::body = _saved; }
  std::chrono::milliseconds _saved = liteblob::timeouts::body;
};

LB_TEST (slow_uploads_go_on_and_silent_ones_end)
{
  const short_body_timeout limit;
  testhttp::running_server srv (extra_config ());
  // Pieces that take longer than the limit together, then a pause that is
  // longer than it.
  for (const bool silent : { false, true })
    {
      testhttp::net::io_context ioc;
      testhttp::tcp::socket s (ioc);
      s.connect (
          { testhttp::net::ip::make_address ("127.0.0.1"), srv.port () });
      const auto send = [&s] (const std::string &text)
        {
          testhttp::beast::error_code ec;
          testhttp::net::write (s, testhttp::net::buffer (text), ec);
        };
      send ("POST / HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\n"
            "\r\n");
      for (int i = 0; i < 8; ++i)
        {
          send ("1\r\nx\r\n");
          std::this_thread::sleep_for (std::chrono::milliseconds (100));
        }
      if (silent)
        {
          std::this_thread::sleep_for (std::chrono::milliseconds (900));
        }
      send ("0\r\n\r\n");
      testhttp::beast::flat_buffer buffer;
      testhttp::http::response<testhttp::http::string_body> res;
      testhttp::beast::error_code ec;
      testhttp::http::read (s, buffer, res, ec);
      LB_CHECK_EQ (!ec && res.result_int () == 201, !silent);
    }
  // Nothing of the one that went silent is there.
  LB_CHECK_EQ (testhttp::request (srv.port (), verb::get, "/").body.size (),
               37u);
}

LB_TEST (slow_downloads_go_on)
{
  // One piece that takes longer than the limit, also after the system has
  // taken what it can (4 MiB on Linux and macOS), to a client that reads
  // steadily. The sender sees that only now and then: Linux has it wait
  // until a third of the taken data is gone.
  const short_body_timeout limit;
  constexpr std::size_t SIZE = 12 << 20;
  constexpr double BYTES_PER_MS = 10 << 10;
  auto cfg = extra_config ();
  cfg.plugin = LITEBLOB_TEST_MEM_PLUGIN;
  cfg.limit = SIZE;
  cfg.buffer = SIZE;
  testhttp::running_server srv (cfg);
  const std::string data (SIZE, 'd');
  const std::string location
      = testhttp::request (srv.port (), verb::post, "/", data)
            .header ("location");

  testhttp::net::io_context ioc;
  testhttp::tcp::socket s (ioc);
  s.open (testhttp::tcp::v4 ());
  s.set_option (testhttp::net::socket_base::receive_buffer_size (64 * 1024));
  s.connect ({ testhttp::net::ip::make_address ("127.0.0.1"), srv.port () });
  const std::string head
      = "GET " + location
        + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
  testhttp::net::write (s, testhttp::net::buffer (head));
  std::string got;
  std::vector<char> piece (64 * 1024);
  testhttp::beast::error_code ec;
  const auto start = std::chrono::steady_clock::now ();
  while (!ec)
    {
      const std::size_t n = s.read_some (testhttp::net::buffer (piece), ec);
      got.append (piece.data (), n);
      std::this_thread::sleep_until (
          start
          + std::chrono::milliseconds (static_cast<long> (
              static_cast<double> (got.size ()) / BYTES_PER_MS)));
    }
  LB_CHECK (got.ends_with (data));
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Main
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

int
main (int argc, char **argv)
{
  const fs::path root
      = fs::temp_directory_path ()
        / ("liteblob-test-" + std::to_string (std::random_device{}()));
  fs::create_directories (root);

  liteblob::config cfg;
  cfg.plugin = "fs";
  cfg.store = (root / "store").string ();
  cfg.meta = (root / "meta").string ();
  cfg.port = 0;
  g_meta_dir = cfg.meta;

  int status = 1;
  {
    auto st = liteblob::store::open (cfg);
    if (!st)
      {
        std::cerr << st.err ().what () << "\n";
        return 1;
      }

    liteblob::server srv (cfg, *st);
    g_port = srv.port ();
    std::thread runner ([&srv] { srv.run (); });

    status = lbtest::run (argc, argv);

    srv.stop ();
    runner.join ();
  }

  fs::remove_all (root);
  return status;
}
