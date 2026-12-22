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

#include <boost/asio/connect.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <liteblob/client.hpp>
#include <liteblob/util.hpp>
#include <liteblob/version.hpp>
#include <optional>
#include <vector>

#include "http_util.hpp"
#include "json.hpp"
#include "timeouts.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Private
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

namespace
{

namespace beast = boost::beast;
namespace http = beast::http;
namespace net = boost::asio;
namespace hu = http_util;
using tcp = net::ip::tcp;

// Reconnect rather than reuse a connection idle this long: the server
// closes idle connections after 30 seconds.
constexpr auto IDLE_REUSE = std::chrono::seconds (20);

// Largest JSON or error answer read into memory.
constexpr std::uint64_t ANSWER_LIMIT = 64ull << 20;

// Room kept in the read buffer; Beast reads no more than 64 KiB at once.
constexpr std::size_t READ_ROOM = 64 * 1024;

constexpr std::string_view TAG_PREFIX = "x-tag-";

// Checks tags before they become headers: a bad name would make the request
// itself malformed, and the server could not say what was wrong.
result<void>
check_tags (const tag_map &set, const std::vector<std::string> &remove = {})
{
  for (const auto &[name, value] : set)
    {
      if (!validate_tag_name (name))
        {
          return fail (errc::invalid, "invalid tag name '" + name + "'");
        }
      if (!validate_tag_value (value))
        {
          return fail (errc::invalid, "invalid value of tag '" + name + "'");
        }
    }
  for (const auto &name : remove)
    {
      if (!validate_tag_name (name))
        {
          return fail (errc::invalid, "invalid tag name '" + name + "'");
        }
    }
  return {};
}

struct url_parts
{
  std::string host;
  std::string port;
  std::string prefix; // Path without the trailing slash, may be empty.
  std::string host_header;
};

result<url_parts>
parse_url (std::string_view url)
{
  constexpr std::string_view HTTP = "http://";
  if (url.substr (0, 8) == "https://")
    {
      return fail (errc::unsupported,
                   "https is not supported; put a TLS proxy in front of the "
                   "server and talk plain http to it, or use an http:// URL");
    }
  if (url.substr (0, HTTP.size ()) != HTTP)
    {
      return fail (errc::invalid, "the URL must start with http://, not '"
                                      + std::string (url) + "'");
    }
  url.remove_prefix (HTTP.size ());
  const std::size_t slash = url.find ('/');
  std::string_view authority = url.substr (0, slash);
  std::string_view path = slash == std::string_view::npos ? std::string_view{}
                                                          : url.substr (slash);
  while (!path.empty () && path.back () == '/')
    {
      path.remove_suffix (1);
    }

  url_parts out;
  out.port = "80";
  if (!authority.empty () && authority.front () == '[')
    {
      const std::size_t close = authority.find (']');
      if (close == std::string_view::npos)
        {
          return fail (errc::invalid, "unclosed [ in the URL");
        }
      out.host = std::string (authority.substr (1, close - 1));
      std::string_view rest = authority.substr (close + 1);
      if (!rest.empty ())
        {
          if (rest.front () != ':')
            {
              return fail (errc::invalid, "bad URL authority");
            }
          out.port = std::string (rest.substr (1));
        }
    }
  else
    {
      const std::size_t colon = authority.rfind (':');
      out.host = std::string (authority.substr (0, colon));
      if (colon != std::string_view::npos)
        {
          out.port = std::string (authority.substr (colon + 1));
        }
    }
  if (out.host.empty () || out.port.empty ()
      || out.port.find_first_not_of ("0123456789") != std::string::npos)
    {
      return fail (errc::invalid, "bad host or port in the URL");
    }
  if (authority.find ('@') != std::string_view::npos)
    {
      return fail (errc::invalid,
                   "no credentials in the URL, please; use the token setting");
    }
  out.prefix = std::string (path);
  out.host_header = std::string (authority);
  return out;
}

void
percent_encode (std::string &out, std::string_view text)
{
  static constexpr char HEX[] = "0123456789ABCDEF";
  for (const char c : text)
    {
      const auto u = static_cast<unsigned char> (c);
      if (std::isalnum (u) || c == '-' || c == '_' || c == '.' || c == '~')
        {
          out.push_back (c);
        }
      else
        {
          out.push_back ('%');
          out.push_back (HEX[u >> 4]);
          out.push_back (HEX[u & 15]);
        }
    }
}

bool
iequals_prefix (std::string_view text, std::string_view prefix)
{
  if (text.size () < prefix.size ())
    {
      return false;
    }
  for (std::size_t i = 0; i < prefix.size (); ++i)
    {
      if (std::tolower (static_cast<unsigned char> (text[i])) != prefix[i])
        {
          return false;
        }
    }
  return true;
}

// Turns an answer that is not a success into an error, using the detail
// of a problem+json body when there is one.
error
to_error (unsigned status, std::string_view reason, std::string_view body)
{
  errc code = errc::io;
  switch (status)
    {
    case 400:
      code = errc::invalid;
      break;
    case 401:
    case 403:
      code = errc::denied;
      break;
    case 404:
      code = errc::not_found;
      break;
    case 409:
      code = errc::exists;
      break;
    case 412:
      code = errc::precondition;
      break;
    case 413:
      code = errc::too_large;
      break;
    case 501:
      code = errc::unsupported;
      break;
    case 500:
      code = errc::internal;
      break;
    default:
      break;
    }
  std::string message;
  json::value v;
  std::string ignored;
  if (json::parse (body, v, ignored))
    {
      for (const char *key : { "detail", "title" })
        {
          const json::value *m = v.find (key);
          if (m != nullptr && m->is (json::value::kind::string))
            {
              message = m->text;
              break;
            }
        }
    }
  if (message.empty ())
    {
      message = "HTTP " + std::to_string (status) + " " + std::string (reason);
    }
  if (status == 401)
    {
      message += " (check the token)";
    }
  return error{ code, message };
}

// First and last byte of a Content-Range: bytes a-b/total.
bool
parse_content_range (std::string_view v, std::uint64_t &first,
                     std::uint64_t &last)
{
  if (v.substr (0, 6) != "bytes ")
    {
      return false;
    }
  v.remove_prefix (6);
  const std::size_t dash = v.find ('-');
  const std::size_t slash = v.find ('/');
  if (dash == std::string_view::npos || slash == std::string_view::npos
      || slash < dash)
    {
      return false;
    }
  const auto num = [] (std::string_view t, std::uint64_t &n)
    {
      auto [p, ec] = std::from_chars (t.data (), t.data () + t.size (), n);
      return ec == std::errc () && p == t.data () + t.size () && !t.empty ();
    };
  return num (v.substr (0, dash), first)
         && num (v.substr (dash + 1, slash - dash - 1), last) && last >= first;
}

template <class Fields>
object_info
info_from_headers (std::string_view id, const Fields &h)
{
  object_info info;
  info.id = std::string (id);
  info.content_type = std::string (h[http::field::content_type]);
  info.content_encoding = std::string (h[http::field::content_encoding]);
  if (auto name = hu::parse_disposition (h[http::field::content_disposition]))
    {
      info.filename = std::move (*name);
    }
  if (!hu::parse_digest_field (h["Repr-Digest"], info.sha256))
    {
      info.sha256.clear ();
    }
  const std::string_view etag = h[http::field::etag];
  if (etag.size () == 18 && etag.front () == '"' && etag.back () == '"')
    {
      info.version = std::string (etag.substr (1, 16));
    }
  hu::parse_date (h[http::field::last_modified], info.modified_ms);
  for (const auto &field : h)
    {
      const std::string_view name = field.name_string ();
      if (iequals_prefix (name, TAG_PREFIX)
          && name.size () > TAG_PREFIX.size ())
        {
          info.tags[std::string (name.substr (TAG_PREFIX.size ()))]
              = std::string (field.value ());
        }
    }
  // The total size: from Content-Range for a part, else Content-Length.
  const std::string_view range = h[http::field::content_range];
  const std::string_view length = h[http::field::content_length];
  const std::size_t slash = range.rfind ('/');
  const std::string_view total
      = slash == std::string_view::npos ? length : range.substr (slash + 1);
  std::uint64_t n = 0;
  for (const char c : total)
    {
      if (c < '0' || c > '9')
        {
          n = 0;
          break;
        }
      n = n * 10 + static_cast<std::uint64_t> (c - '0');
    }
  info.size = n;
  return info;
}

} // namespace

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Connection
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

struct client::impl
{
  client_config cfg;
  url_parts url;
  net::io_context ioc;
  std::optional<beast::tcp_stream> stream;
  beast::flat_buffer buffer;
  std::chrono::steady_clock::time_point idle_since;
  std::optional<tcp::resolver::results_type> endpoints;

  // Bumped by every request; a download stays valid while it matches.
  std::uint64_t generation = 0;

  // A download has not read its body to the end: the connection is not
  // ready for another request.
  bool busy = false;

  // Runs one asynchronous operation to its end, with the timeout.
  template <class Start>
  beast::error_code
  run (Start &&start)
  {
    beast::error_code result = net::error::would_block;
    stream->expires_after (std::chrono::milliseconds (cfg.timeout_ms));
    start ([&result] (beast::error_code ec, auto &&...) { result = ec; });
    ioc.restart ();
    ioc.run ();
    return result;
  }

  // Writes what the serializer has, and reads until the parser is done or
  // full () says so. Each has the timeout for every step, not for all: slow
  // is not silent.
  template <class Serializer>
  beast::error_code
  write (Serializer &sr)
  {
    beast::error_code ec;
    sr.split (false);
    sr.limit (timeouts::WRITE_MAX);
    do
      {
        ec = run ([&] (auto handler)
                    { http::async_write_some (*stream, sr, handler); });
      }
    while (!ec && !sr.is_done ());
    return ec;
  }

  template <class Parser, class Full>
  beast::error_code
  read (Parser &parser, const Full &full)
  {
    beast::error_code ec;
    // Eager, it would wait for the next chunk before returning with one.
    parser.eager (false);
    while (!ec && !parser.is_done () && !full ())
      {
        ec = run (
            [&] (auto handler)
              { http::async_read_some (*stream, buffer, parser, handler); });
      }
    return ec;
  }

  template <class Parser>
  beast::error_code
  read (Parser &parser)
  {
    return read (parser, [] { return false; });
  }

  void
  close ()
  {
    if (stream)
      {
        beast::error_code ec;
        stream->socket ().shutdown (tcp::socket::shutdown_both, ec);
        stream->close ();
        stream.reset ();
      }
    buffer.clear ();
  }

  // Ends an exchange: keeps the connection for the next one or closes it.
  void
  finish (bool keep_alive)
  {
    if (keep_alive)
      {
        idle_since = std::chrono::steady_clock::now ();
      }
    else
      {
        close ();
      }
  }

  // Connects unless an open connection can be reused; tells which.
  result<bool>
  connect ()
  {
    if (busy)
      {
        busy = false;
        close ();
      }
    if (stream && std::chrono::steady_clock::now () - idle_since < IDLE_REUSE
        && still_open ())
      {
        return true;
      }
    close ();
    if (!endpoints)
      {
        tcp::resolver resolver (ioc);
        beast::error_code ec;
        auto found = resolver.resolve (url.host, url.port, ec);
        if (ec)
          {
            return fail (errc::io,
                         "cannot resolve " + url.host + ": " + ec.message ());
          }
        endpoints = std::move (found);
      }
    stream.emplace (ioc);
    const beast::error_code ec = run (
        [&] (auto handler) { stream->async_connect (*endpoints, handler); });
    if (ec)
      {
        close ();
        return fail (errc::io, "cannot connect to " + url.host_header + ": "
                                   + ec.message ());
      }
    stream->socket ().set_option (tcp::no_delay (true));
    return false;
  }

  // Whether the server has not closed a kept-alive connection, without
  // waiting: a request sent on one it has closed would fail without an
  // answer, and a change must not be sent twice.
  bool
  still_open ()
  {
    auto &socket = stream->socket ();
    beast::error_code ec;
    socket.non_blocking (true, ec);
    if (ec)
      {
        return false;
      }
    char c = 0;
    const std::size_t n = socket.receive (boost::asio::buffer (&c, 1),
                                          tcp::socket::message_peek, ec);
    beast::error_code ignored;
    socket.non_blocking (false, ignored);
    // Nothing to read is the one good answer: bytes nobody asked for, or
    // the end of the stream, mean the connection is done.
    return n == 0 && ec == boost::asio::error::would_block;
  }

  std::string
  target (std::string_view rest) const
  {
    return url.prefix + std::string (rest);
  }

  template <class Body>
  void
  decorate (http::request<Body> &req) const
  {
    req.set (http::field::host, url.host_header);
    req.set (http::field::user_agent, "liteblob/" LB_VERSION);
    if (!cfg.token.empty ())
      {
        req.set (http::field::authorization, "Bearer " + cfg.token);
      }
  }

  result<std::string>
  io_error (const char *what, beast::error_code ec)
  {
    close ();
    return fail (errc::io, std::string (what) + " " + url.host_header + ": "
                               + ec.message ());
  }

  // Sends a request without a streamed body and reads the whole answer.
  // A GET or HEAD on a reused connection that fails before any answer is sent
  // again once: the server may have closed it meanwhile. A change is not:
  // the server may have made it, and somebody else another one since, which
  // sending it again would undo.
  template <class Body>
  result<http::response<http::string_body>>
  exchange (http::request<Body> &req)
  {
    ++generation;
    decorate (req);
    req.prepare_payload ();
    const bool head = req.method () == http::verb::head;
    const bool reads = head || req.method () == http::verb::get;
    for (int attempt = 0;; ++attempt)
      {
        auto reused = connect ();
        if (!reused)
          {
            return reused.err ();
          }
        http::response_parser<http::string_body> parser;
        parser.body_limit (ANSWER_LIMIT);
        parser.skip (head);
        beast::error_code ec = run (
            [&] (auto handler) { http::async_write (*stream, req, handler); });
        if (!ec)
          {
            ec = read (parser);
          }
        if (ec)
          {
            close ();
            if (*reused && attempt == 0 && !parser.got_some () && reads)
              {
                continue;
              }
            if (!reads)
              {
                return fail (errc::io,
                             "no answer from " + url.host_header + " ("
                                 + ec.message ()
                                 + "); the change may or may not have been "
                                   "made");
              }
            return fail (errc::io, "request to " + url.host_header
                                       + " failed: " + ec.message ());
          }
        auto res = parser.release ();
        finish (res.keep_alive ());
        return res;
      }
  }

  // Sends a request whose body comes from source; size, when known, goes
  // into Content-Length, otherwise the body is chunked.
  result<http::response<http::string_body>>
  upload (http::request<http::buffer_body> &req, const body_source &source,
          std::optional<std::uint64_t> size)
  {
    ++generation;
    decorate (req);
    if (size)
      {
        req.content_length (*size);
      }
    else
      {
        req.chunked (true);
      }
    std::size_t chunk_size = cfg.buffer > 0 ? cfg.buffer : 256 * 1024;
    if (size && *size < chunk_size)
      {
        chunk_size = std::max<std::size_t> (*size, 1);
      }
    std::vector<char> chunk (chunk_size);
    std::vector<char> tail (4096);
    // With a known size, the end of the source is confirmed before the last
    // byte goes out: once the server has them all, it publishes the body,
    // and a source that fails or gives more must not have changed anything.
    const auto confirm_end = [&] () -> result<void>
      {
        auto more = source (tail.data (), tail.size ());
        if (!more)
          {
            return more.err ();
          }
        if (*more > 0)
          {
            return fail (errc::invalid, "the body is longer than its size");
          }
        return {};
      };
    bool pulled = false;
    if (size && *size == 0)
      {
        // The headers alone are the whole request.
        if (auto ok = confirm_end (); !ok)
          {
            return ok.err ();
          }
        pulled = true;
      }
    for (int attempt = 0;; ++attempt)
      {
        auto reused = connect ();
        if (!reused)
          {
            return reused.err ();
          }
        req.body ().data = nullptr;
        req.body ().size = 0;
        req.body ().more = true;
        http::request_serializer<http::buffer_body> sr{ req };
        beast::error_code ec
            = run ([&] (auto handler)
                     { http::async_write_header (*stream, sr, handler); });
        std::uint64_t sent = 0;
        bool ended = size && *size == 0;
        while (!ec && !sr.is_done ())
          {
            result<std::size_t> n = std::size_t{ 0 };
            if (!ended)
              {
                n = source (chunk.data (), chunk.size ());
                pulled = true;
              }
            if (!n)
              {
                close ();
                return n.err ();
              }
            sent += *n;
            if (size && sent > *size)
              {
                close ();
                return fail (errc::invalid,
                             "the body is longer than its size");
              }
            if (size && *n > 0 && sent == *size)
              {
                if (auto ok = confirm_end (); !ok)
                  {
                    close ();
                    return ok.err ();
                  }
                ended = true;
              }
            const bool last = *n == 0;
            if (last && size && sent != *size)
              {
                close ();
                return fail (errc::invalid, "the body ended before its size");
              }
            req.body ().data = last ? nullptr : chunk.data ();
            req.body ().size = *n;
            req.body ().more = !last;
            ec = write (sr);
            if (ec == http::error::need_buffer)
              {
                ec = {};
              }
            if (last)
              {
                break;
              }
          }

        // Read the answer, also after a failed write: the server may have
        // answered early (413, 401) and closed.
        http::response_parser<http::string_body> parser;
        parser.body_limit (ANSWER_LIMIT);
        const beast::error_code write_ec = ec;
        if (stream)
          {
            ec = read (parser);
          }
        if (ec || !parser.is_done ())
          {
            close ();
            if (*reused && attempt == 0 && !pulled)
              {
                continue;
              }
            const beast::error_code why = write_ec ? write_ec : ec;
            return fail (errc::io, "upload to " + url.host_header
                                       + " failed: " + why.message ());
          }
        auto res = parser.release ();
        finish (res.keep_alive () && !write_ec);
        return res;
      }
  }

  result<object_info>
  write (http::verb verb, std::string_view id, const body_source &source,
         std::optional<std::uint64_t> size,
         const client_write_options &options, write_mode mode)
  {
    if (!id.empty () && !validate_uuid (id))
      {
        return fail (errc::invalid, "not a UUID: '" + std::string (id) + "'");
      }
    if (auto ok = check_tags (options.tags); !ok)
      {
        return ok.err ();
      }
    http::request<http::buffer_body> req{ verb,
                                          target ("/" + std::string (id)),
                                          11 };
    req.set (http::field::accept, "application/json");
    if (!options.content_type.empty ())
      {
        req.set (http::field::content_type, options.content_type);
      }
    if (!options.content_encoding.empty ())
      {
        req.set (http::field::content_encoding, options.content_encoding);
      }
    if (!options.filename.empty ())
      {
        if (!validate_filename (options.filename))
          {
            return hu::invalid_filename ();
          }
        req.set (http::field::content_disposition,
                 hu::disposition_field ("attachment", options.filename));
      }
    for (const auto &[name, value] : options.tags)
      {
        req.set (std::string (TAG_PREFIX) + name, value);
      }
    if (mode == write_mode::create)
      {
        req.set (http::field::if_none_match, "*");
      }
    if (!options.sha256.empty ())
      {
        if (options.sha256.size () != 64
            || options.sha256.find_first_not_of ("0123456789abcdef")
                   != std::string::npos)
          {
            return fail (errc::invalid, "the expected SHA-256 must be 64 "
                                        "lowercase hex digits");
          }
        req.set ("Content-Digest", hu::digest_field (options.sha256));
      }
    if (!options.if_match.empty ())
      {
        req.set (http::field::if_match, options.if_match);
      }
    auto res = upload (req, source, size);
    if (!res)
      {
        return res.err ();
      }
    const unsigned status = res->result_int ();
    if (status == 412 && mode == write_mode::create)
      {
        return fail (errc::exists, "the object exists");
      }
    if (status == 412)
      {
        return fail (errc::precondition, "the object has another ETag");
      }
    if (status != 200 && status != 201 && status != 204)
      {
        return to_error (status, res->reason (), res->body ());
      }
    object_info info;
    if (hu::parse_object (res->body (), info))
      {
        return info;
      }
    // An older server answers without a body: rebuild from the headers.
    std::string_view location = (*res)[http::field::location];
    const std::size_t slash = location.rfind ('/');
    info = info_from_headers (slash == std::string_view::npos
                                  ? location
                                  : location.substr (slash + 1),
                              *res);
    info.content_type = options.content_type;
    info.tags = options.tags;
    return info;
  }
};

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Download
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

struct client::download::impl
{
  std::shared_ptr<client::impl> c;
  std::uint64_t generation = 0;
  http::response_parser<http::buffer_body> parser;
  object_info info;
  std::uint64_t remaining = 0;
  bool done = false;

  bool
  owns_connection () const
  {
    return c && c->generation == generation && c->stream;
  }

  void
  end ()
  {
    done = true;
    if (owns_connection ())
      {
        c->busy = false;
        c->finish (parser.get ().keep_alive ());
      }
  }

  ~impl ()
  {
    if (!done && owns_connection ())
      {
        c->busy = false;
        c->close ();
      }
  }
};

client::download::download (std::unique_ptr<impl> p) : _impl (std::move (p)) {}
client::download::download (download &&) noexcept = default;
client::download &client::download::operator= (download &&) noexcept = default;
client::download::~download () = default;

const object_info &
client::download::info () const
{
  return _impl->info;
}

std::uint64_t
client::download::remaining () const
{
  return _impl->remaining;
}

result<std::size_t>
client::download::read (void *buffer, std::size_t capacity)
{
  impl &d = *_impl;
  if (d.done || capacity == 0)
    {
      return std::size_t{ 0 };
    }
  if (!d.owns_connection ())
    {
      d.done = true;
      return fail (
          errc::io,
          "the download was abandoned: the client sent another request");
    }
  for (;;)
    {
      auto &body = d.parser.get ().body ();
      body.data = buffer;
      body.size = capacity;
      beast::error_code ec
          = d.c->read (d.parser, [&body] { return body.size == 0; });
      if (ec == http::error::need_buffer)
        {
          ec = {};
        }
      const std::size_t n = capacity - d.parser.get ().body ().size;
      d.remaining -= std::min<std::uint64_t> (n, d.remaining);
      if (d.parser.is_done ())
        {
          d.end ();
          return n;
        }
      if (ec)
        {
          d.done = true;
          d.c->busy = false;
          d.c->close ();
          return fail (errc::io, "download failed: " + ec.message ());
        }
      if (n > 0)
        {
          return n;
        }
    }
}

result<std::string>
client::download::read_all ()
{
  std::string out;
  out.reserve (static_cast<std::size_t> (
      std::min<std::uint64_t> (remaining (), 64 * 1024 * 1024)));
  std::vector<char> chunk (256 * 1024);
  for (;;)
    {
      auto n = read (chunk.data (), chunk.size ());
      if (!n)
        {
          return n.err ();
        }
      if (*n == 0)
        {
          return out;
        }
      out.append (chunk.data (), *n);
    }
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Client
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

result<client>
client::open (const client_config &cfg)
{
  auto url = parse_url (cfg.url);
  if (!url)
    {
      return url.err ();
    }
  auto p = std::make_shared<impl> ();
  p->cfg = cfg;
  p->url = std::move (*url);
  // Beast reads at most as much as the buffer has room for (64 KiB at
  // most): without room a body arrives in pieces of a few hundred bytes.
  p->buffer.reserve (READ_ROOM);
  return client (std::move (p));
}

client::client (std::shared_ptr<impl> p) : _impl (std::move (p)) {}
client::client (client &&) noexcept = default;
client &client::operator= (client &&) noexcept = default;
client::~client ()
{
  if (_impl)
    {
      _impl->close ();
    }
}

namespace
{

body_source
string_source (std::string_view data)
{
  return [data] (char *buffer,
                 std::size_t capacity) mutable -> result<std::size_t>
           {
             const std::size_t n = std::min (capacity, data.size ());
             std::copy_n (data.data (), n, buffer);
             data.remove_prefix (n);
             return n;
           };
}

} // namespace

result<object_info>
client::create (std::string_view data, const client_write_options &options)
{
  return create (string_source (data), data.size (), options);
}

result<object_info>
client::create (const body_source &body, std::optional<std::uint64_t> size,
                const client_write_options &options)
{
  if (!options.if_match.empty ())
    {
      return fail (errc::invalid,
                   "a new object has no ETag to match; use put() for that");
    }
  return _impl->write (http::verb::post, {}, body, size, options,
                       write_mode::replace);
}

result<object_info>
client::put (std::string_view id, std::string_view data,
             const client_write_options &options, write_mode mode)
{
  return put (id, string_source (data), data.size (), options, mode);
}

result<object_info>
client::put (std::string_view id, const body_source &body,
             std::optional<std::uint64_t> size,
             const client_write_options &options, write_mode mode)
{
  if (id.empty ())
    {
      return fail (errc::invalid, "put needs an id; use create for a new one");
    }
  return _impl->write (http::verb::put, id, body, size, options, mode);
}

result<object_info>
client::head (std::string_view id)
{
  if (!validate_uuid (id))
    {
      return fail (errc::invalid, "not a UUID: '" + std::string (id) + "'");
    }
  http::request<http::empty_body> req{ http::verb::head,
                                       _impl->target ("/" + std::string (id)),
                                       11 };
  auto res = _impl->exchange (req);
  if (!res)
    {
      return res.err ();
    }
  if (res->result_int () != 200)
    {
      return to_error (res->result_int (), res->reason (), {});
    }
  return info_from_headers (id, *res);
}

result<client::download>
client::get (std::string_view id, std::uint64_t offset,
             std::optional<std::uint64_t> length)
{
  if (!validate_uuid (id))
    {
      return fail (errc::invalid, "not a UUID: '" + std::string (id) + "'");
    }
  if (length && *length == 0)
    {
      return fail (errc::invalid, "a range needs at least one byte");
    }
  impl &c = *_impl;
  ++c.generation;
  http::request<http::empty_body> req{ http::verb::get,
                                       c.target ("/" + std::string (id)), 11 };
  c.decorate (req);
  // A length past the largest offset means "to the end".
  const bool bounded = length && *length - 1 <= UINT64_MAX - offset;
  const std::uint64_t most = bounded ? *length : UINT64_MAX;
  const bool ranged = offset > 0 || bounded;
  if (ranged)
    {
      std::string range = "bytes=" + std::to_string (offset) + "-";
      if (bounded)
        {
          range += std::to_string (offset + most - 1);
        }
      req.set (http::field::range, range);
    }

  auto d = std::make_unique<download::impl> ();
  for (int attempt = 0;; ++attempt)
    {
      auto reused = c.connect ();
      if (!reused)
        {
          return reused.err ();
        }
      d = std::make_unique<download::impl> ();
      d->parser.body_limit (boost::none);
      beast::error_code ec = c.run (
          [&] (auto handler) { http::async_write (*c.stream, req, handler); });
      if (!ec)
        {
          ec = c.run (
              [&] (auto handler)
                {
                  http::async_read_header (*c.stream, c.buffer, d->parser,
                                           handler);
                });
        }
      if (ec)
        {
          c.close ();
          if (*reused && attempt == 0 && !d->parser.got_some ())
            {
              continue;
            }
          return fail (errc::io, "request to " + c.url.host_header
                                     + " failed: " + ec.message ());
        }
      break;
    }
  d->c = _impl;
  d->generation = c.generation;
  c.busy = true;
  const auto &res = d->parser.get ();
  const unsigned status = res.result_int ();
  if (status != 200 && status != 206)
    {
      // Read the (small) problem body for its detail.
      download failed (std::move (d));
      std::string body;
      char chunk[4096];
      while (body.size () < 65536)
        {
          auto n = failed.read (chunk, sizeof chunk);
          if (!n || *n == 0)
            {
              break;
            }
          body.append (chunk, *n);
        }
      const auto &h = failed._impl->parser.get ();
      if (status == 416)
        {
          return fail (errc::invalid, "the range is outside the object");
        }
      return to_error (status, h.reason (), body);
    }
  // A part must be the one asked for; a whole object is not a part.
  if (ranged)
    {
      std::uint64_t first = 0, last = 0;
      const bool part
          = status == 206
            && parse_content_range (res[http::field::content_range], first,
                                    last)
            && first == offset && (!bounded || last - first < most);
      if (!part)
        {
          c.close ();
          c.busy = false;
          return fail (errc::io, "the server did not answer with the range "
                                 "asked for");
        }
    }
  d->info = info_from_headers (id, res);
  d->remaining
      = res.has_content_length ()
            ? static_cast<std::uint64_t> (*d->parser.content_length ())
            : 0;
  if (d->parser.is_done ())
    {
      d->end ();
    }
  return download (std::move (d));
}

result<object_info>
client::update_tags (std::string_view id, const tag_map &set,
                     const std::vector<std::string> &remove,
                     std::string_view if_match)
{
  if (!validate_uuid (id))
    {
      return fail (errc::invalid, "not a UUID: '" + std::string (id) + "'");
    }
  if (auto ok = check_tags (set, remove); !ok)
    {
      return ok.err ();
    }
  http::request<http::empty_body> req{ http::verb::patch,
                                       _impl->target ("/" + std::string (id)),
                                       11 };
  req.set (http::field::accept, "application/json");
  for (const auto &[name, value] : set)
    {
      req.set (std::string (TAG_PREFIX) + name, value);
    }
  for (const auto &name : remove)
    {
      req.set (std::string (TAG_PREFIX) + name, "");
    }
  if (!if_match.empty ())
    {
      req.set (http::field::if_match, if_match);
    }
  auto res = _impl->exchange (req);
  if (!res)
    {
      return res.err ();
    }
  const unsigned status = res->result_int ();
  if (status == 412)
    {
      return fail (errc::precondition, "the object has another ETag");
    }
  if (status != 200 && status != 204)
    {
      return to_error (status, res->reason (), res->body ());
    }
  object_info info;
  if (hu::parse_object (res->body (), info))
    {
      return info;
    }
  return head (id);
}

result<void>
client::remove (std::string_view id, std::string_view if_match)
{
  if (!validate_uuid (id))
    {
      return fail (errc::invalid, "not a UUID: '" + std::string (id) + "'");
    }
  http::request<http::empty_body> req{ http::verb::delete_,
                                       _impl->target ("/" + std::string (id)),
                                       11 };
  if (!if_match.empty ())
    {
      req.set (http::field::if_match, if_match);
    }
  auto res = _impl->exchange (req);
  if (!res)
    {
      return res.err ();
    }
  const unsigned status = res->result_int ();
  if (status == 412)
    {
      return fail (errc::precondition, "the object has another ETag");
    }
  if (status != 200 && status != 204)
    {
      return to_error (status, res->reason (), res->body ());
    }
  return {};
}

result<list_page>
client::list (const list_query &query)
{
  std::string target = "/?format=json";
  if (query.limit > 0)
    {
      target += "&limit=" + std::to_string (query.limit);
    }
  if (!query.after.empty ())
    {
      target += "&after=";
      percent_encode (target, query.after);
    }
  if (query.check)
    {
      target += "&check=body";
    }
  for (const auto &[name, value] : query.tags)
    {
      target += "&tag.";
      percent_encode (target, name);
      target += "=";
      percent_encode (target, value);
    }
  http::request<http::empty_body> req{ http::verb::get, _impl->target (target),
                                       11 };
  req.set (http::field::accept, "application/json");
  auto res = _impl->exchange (req);
  if (!res)
    {
      return res.err ();
    }
  if (res->result_int () != 200)
    {
      return to_error (res->result_int (), res->reason (), res->body ());
    }
  json::value v;
  std::string why;
  if (!json::parse (res->body (), v, why))
    {
      return fail (errc::io, "the listing is not JSON: " + why);
    }
  const json::value *objects = v.find ("objects");
  if (objects == nullptr || !objects->is (json::value::kind::array))
    {
      return fail (errc::io, "the listing has no objects array");
    }
  list_page page;
  page.objects.reserve (objects->items.size ());
  for (const auto &item : objects->items)
    {
      object_info info;
      if (!hu::object_from_json (item, info))
        {
          return fail (errc::io, "the listing has a malformed object");
        }
      page.objects.push_back (std::move (info));
    }
  const json::value *damaged = v.find ("damaged");
  if (damaged != nullptr && !damaged->is (json::value::kind::array))
    {
      return fail (errc::io, "the listing has no array of damaged objects");
    }
  if (query.check && damaged == nullptr)
    {
      return fail (errc::unsupported,
                   "the server lists objects without looking at their bodies");
    }
  if (damaged != nullptr)
    {
      for (const auto &item : damaged->items)
        {
          if (!item.is (json::value::kind::string)
              || !validate_uuid (item.text))
            {
              return fail (errc::io, "the listing has a malformed id");
            }
          page.damaged.push_back (item.text);
        }
    }
  if (const json::value *next = v.find ("next");
      next != nullptr && next->is (json::value::kind::string))
    {
      page.next = next->text;
    }
  return page;
}

result<void>
client::list (const list_query &query,
              const std::function<bool (const object_info &)> &fn)
{
  list_query q = query;
  for (;;)
    {
      auto page = list (q);
      if (!page)
        {
          return page.err ();
        }
      for (const auto &info : page->objects)
        {
          if (!fn (info))
            {
              return {};
            }
        }
      if (!page->damaged.empty ())
        {
          return fail (errc::damaged, "object " + page->damaged.front ());
        }
      if (page->next.empty ())
        {
          return {};
        }
      q.after = page->next;
    }
}

std::string
client::url (std::string_view id) const
{
  return "http://" + _impl->url.host_header + _impl->url.prefix + "/"
         + std::string (id);
}

result<std::string>
client::info ()
{
  http::request<http::empty_body> req{ http::verb::get,
                                       _impl->target ("/_/info"), 11 };
  auto res = _impl->exchange (req);
  if (!res)
    {
      return res.err ();
    }
  if (res->result_int () != 200)
    {
      return to_error (res->result_int (), res->reason (), res->body ());
    }
  return std::move (res->body ());
}

result<void>
client::confirm ()
{
  http::request<http::empty_body> req{ http::verb::get,
                                       _impl->target ("/_/check"), 11 };
  const unsigned int usual = _impl->cfg.timeout_ms;
  _impl->cfg.timeout_ms
      = std::max (usual, static_cast<unsigned int> (timeouts::body.count ()));
  auto res = _impl->exchange (req);
  _impl->cfg.timeout_ms = usual;
  if (!res)
    {
      return res.err ();
    }
  if (res->result_int () == 404)
    {
      return fail (errc::unsupported,
                   "the server cannot tell whether its store is complete: "
                   "update it");
    }
  if (res->result_int () != 200)
    {
      return to_error (res->result_int (), res->reason (), res->body ());
    }
  json::value v;
  std::string ignored;
  if (json::parse (res->body (), v, ignored))
    {
      const json::value *complete = v.find ("complete");
      if (complete != nullptr && complete->is (json::value::kind::boolean)
          && complete->boolean)
        {
          return {};
        }
    }
  return fail (errc::unsupported,
               "the server did not say that its store is complete");
}

} // namespace liteblob
