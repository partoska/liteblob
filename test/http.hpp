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

#ifndef LITEBLOB_TEST_HTTP_HPP_
#define LITEBLOB_TEST_HTTP_HPP_

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

// A small synchronous HTTP client for the tests, on Boost.Beast: one
// connection per request.

#include <algorithm>
#include <boost/asio/connect.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <cctype>
#include <liteblob/server.hpp>
#include <liteblob/store.hpp>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace testhttp
{

namespace beast = boost::beast;
namespace http = beast::http;
namespace net = boost::asio;
using tcp = net::ip::tcp;

struct response
{
  int status = 0;
  std::string body;
  // Header names in lowercase.
  std::map<std::string, std::string> headers;

  std::string
  header (const std::string &name) const
  {
    auto it = headers.find (name);
    return it == headers.end () ? std::string () : it->second;
  }

  bool
  has_header (const std::string &name) const
  {
    return headers.count (name) != 0;
  }
};

using header_list = std::vector<std::pair<std::string, std::string>>;

inline std::string
lower (std::string s)
{
  std::transform (s.begin (), s.end (), s.begin (),
                  [] (unsigned char c) { return std::tolower (c); });
  return s;
}

inline response
request (unsigned short port, http::verb method, const std::string &target,
         const std::string &body = std::string (),
         const header_list &headers = header_list ())
{
  net::io_context ioc;
  tcp::resolver resolver (ioc);
  beast::tcp_stream stream (ioc);
  stream.connect (resolver.resolve ("127.0.0.1", std::to_string (port)));

  http::request<http::string_body> req{ method, target, 11 };
  req.set (http::field::host, "127.0.0.1");
  for (const auto &h : headers)
    {
      req.set (h.first, h.second);
    }
  if (method == http::verb::post || method == http::verb::put
      || !body.empty ())
    {
      req.body () = body;
      req.prepare_payload ();
    }
  http::write (stream, req);

  beast::flat_buffer buffer;
  http::response_parser<http::string_body> parser;
  parser.body_limit (64 * 1024 * 1024);
  if (method == http::verb::head)
    {
      parser.skip (true);
    }
  http::read (stream, buffer, parser);

  response res;
  res.status = static_cast<int> (parser.get ().result_int ());
  res.body = parser.get ().body ();
  for (const auto &field : parser.get ())
    {
      res.headers[lower (std::string (field.name_string ()))]
          = std::string (field.value ());
    }

  beast::error_code ec;
  stream.socket ().shutdown (tcp::socket::shutdown_both, ec);
  return res;
}

// Sends raw request text, then reads the response; for requests the regular
// client cannot express, such as headers that announce a body never sent.
inline response
raw_request (unsigned short port, const std::string &text)
{
  net::io_context ioc;
  tcp::resolver resolver (ioc);
  beast::tcp_stream stream (ioc);
  stream.connect (resolver.resolve ("127.0.0.1", std::to_string (port)));
  net::write (stream, net::buffer (text));

  beast::flat_buffer buffer;
  http::response_parser<http::string_body> parser;
  http::read (stream, buffer, parser);

  response res;
  res.status = static_cast<int> (parser.get ().result_int ());
  res.body = parser.get ().body ();
  for (const auto &field : parser.get ())
    {
      res.headers[lower (std::string (field.name_string ()))]
          = std::string (field.value ());
    }
  return res;
}

// A server with its own configuration on a free port, for one test.
class running_server
{
public:
  explicit running_server (liteblob::config cfg)
  {
    cfg.port = 0;
    _store = liteblob::store::open (cfg).value ();
    _server = std::make_unique<liteblob::server> (cfg, _store);
    _thread = std::thread ([this] { _server->run (); });
  }

  ~running_server ()
  {
    _server->stop ();
    _thread.join ();
  }

  running_server (const running_server &) = delete;
  running_server &operator= (const running_server &) = delete;

  unsigned short
  port () const
  {
    return _server->port ();
  }

private:
  std::shared_ptr<liteblob::store> _store;
  std::unique_ptr<liteblob::server> _server;
  std::thread _thread;
};

} // namespace testhttp

#endif
