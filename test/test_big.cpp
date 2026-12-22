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

// Streams a large object through PUT and GET and checks that the process
// does not grow with the object: neither the server nor this client holds
// more than a few buffers. The size defaults to 64 MiB; pass another as the
// first argument, e.g. 1G:
//
//   ./build/test/liteblob_big 1G

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <liteblob/liteblob.hpp>
#include <liteblob/testing/lbtest.hpp>
#include <random>
#include <string>
#include <vector>

#ifndef _WIN32
#include <sys/resource.h>
#endif

#include "http.hpp"
#include "http_util.hpp"
#include "sha256.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Private
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

namespace fs = std::filesystem;
namespace http = testhttp::http;
namespace net = testhttp::net;
using testhttp::beast::tcp_stream;

// AddressSanitizer keeps freed memory in a quarantine, so the resident size
// says nothing there, and everything runs far slower.
#if defined(__SANITIZE_ADDRESS__)
#define LB_UNDER_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define LB_UNDER_ASAN 1
#endif
#endif
#ifndef LB_UNDER_ASAN
#define LB_UNDER_ASAN 0
#endif

std::uint64_t g_size = (LB_UNDER_ASAN ? 16ull : 64ull) << 20;

// Growth of the peak resident size this test allows.
[[maybe_unused]] constexpr std::uint64_t MEMORY_BUDGET = 64ull << 20;

constexpr std::size_t CHUNK = 1 << 20;

// Peak resident size of the process so far, in bytes.
std::uint64_t
peak_rss ()
{
#ifdef _WIN32
  return 0;
#else
  rusage usage{};
  getrusage (RUSAGE_SELF, &usage);
#ifdef __APPLE__
  return static_cast<std::uint64_t> (usage.ru_maxrss);
#else
  return static_cast<std::uint64_t> (usage.ru_maxrss) * 1024;
#endif
#endif
}

// Deterministic bytes, cheap to make.
void
fill (std::vector<char> &buf, std::uint64_t &state)
{
  auto *words = reinterpret_cast<std::uint64_t *> (buf.data ());
  for (std::size_t i = 0; i < buf.size () / 8; ++i)
    {
      state ^= state << 13;
      state ^= state >> 7;
      state ^= state << 17;
      words[i] = state;
    }
}

tcp_stream
connect (net::io_context &ioc, unsigned short port)
{
  testhttp::tcp::resolver resolver (ioc);
  tcp_stream stream (ioc);
  stream.connect (resolver.resolve ("127.0.0.1", std::to_string (port)));
  return stream;
}

double
mib_per_s (std::uint64_t bytes, std::chrono::steady_clock::duration d)
{
  const double s = std::chrono::duration<double> (d).count ();
  return static_cast<double> (bytes) / (1024.0 * 1024.0) / (s > 0 ? s : 1e-9);
}

} // namespace

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Tests
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

LB_TEST (large_round_trip_in_bounded_memory)
{
  const fs::path root
      = fs::temp_directory_path ()
        / ("liteblob-big-" + std::to_string (std::random_device{}()));
  liteblob::config cfg;
  cfg.store = (root / "store").string ();
  cfg.meta = (root / "meta").string ();
  cfg.limit = g_size + 1;
  testhttp::running_server srv (cfg);
  const std::string id = "0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1";

  // Warm up allocators and the connection machinery first.
  LB_REQUIRE_EQ (
      testhttp::request (srv.port (), testhttp::http::verb::get, "/_/health")
          .status,
      200);
  const std::uint64_t baseline = peak_rss ();
  std::vector<char> buf (CHUNK);
  net::io_context ioc;

  // Upload.
  liteblob::sha256 sent_hash;
  auto start = std::chrono::steady_clock::now ();
  {
    tcp_stream stream = connect (ioc, srv.port ());
    http::request<http::buffer_body> req{ http::verb::put, "/" + id, 11 };
    req.set (http::field::host, "127.0.0.1");
    req.content_length (g_size);
    req.body ().data = nullptr;
    req.body ().more = true;
    http::request_serializer<http::buffer_body> sr{ req };
    http::write_header (stream, sr);

    std::uint64_t state = 0x9E3779B97F4A7C15ull;
    std::uint64_t left = g_size;
    while (left > 0)
      {
        fill (buf, state);
        const std::size_t n = static_cast<std::size_t> (
            std::min<std::uint64_t> (left, buf.size ()));
        sent_hash.update (buf.data (), n);
        left -= n;
        req.body ().data = buf.data ();
        req.body ().size = n;
        req.body ().more = left > 0;
        testhttp::beast::error_code ec;
        http::write (stream, sr, ec);
        if (ec == http::error::need_buffer)
          {
            ec = {};
          }
        LB_REQUIRE (!ec);
      }
    if (!sr.is_done ())
      {
        req.body ().data = nullptr;
        req.body ().more = false;
        http::write (stream, sr);
      }

    testhttp::beast::flat_buffer rbuf;
    http::response<http::string_body> res;
    http::read (stream, rbuf, res);
    LB_REQUIRE_EQ (res.result_int (), 201u);
    LB_CHECK_EQ (std::string (res["repr-digest"]),
                 liteblob::http_util::digest_field (sent_hash.hex_digest ()));
  }
  const auto upload_time = std::chrono::steady_clock::now () - start;

  // Download.
  liteblob::sha256 got_hash;
  std::uint64_t received = 0;
  start = std::chrono::steady_clock::now ();
  {
    tcp_stream stream = connect (ioc, srv.port ());
    http::request<http::empty_body> req{ http::verb::get, "/" + id, 11 };
    req.set (http::field::host, "127.0.0.1");
    http::write (stream, req);

    testhttp::beast::flat_buffer rbuf;
    rbuf.reserve (buf.size ()); // Beast reads only as much as fits.
    http::response_parser<http::buffer_body> parser;
    parser.body_limit (boost::none);
    http::read_header (stream, rbuf, parser);
    LB_REQUIRE_EQ (parser.get ().result_int (), 200u);
    while (!parser.is_done ())
      {
        parser.get ().body ().data = buf.data ();
        parser.get ().body ().size = buf.size ();
        testhttp::beast::error_code ec;
        http::read (stream, rbuf, parser, ec);
        if (ec == http::error::need_buffer)
          {
            ec = {};
          }
        LB_REQUIRE (!ec);
        const std::size_t n = buf.size () - parser.get ().body ().size;
        got_hash.update (buf.data (), n);
        received += n;
      }
  }
  const auto download_time = std::chrono::steady_clock::now () - start;

  LB_CHECK_EQ (received, g_size);
  // sent_hash was finished above; compare against the server's digest.
  auto head
      = testhttp::request (srv.port (), testhttp::http::verb::head, "/" + id);
  LB_CHECK_EQ (head.header ("repr-digest"),
               liteblob::http_util::digest_field (got_hash.hex_digest ()));

  const std::uint64_t growth = peak_rss () - baseline;
  lbtest::print (
      stdout,
      "  " + std::to_string (g_size >> 20) + " MiB up "
          + std::to_string (static_cast<int> (mib_per_s (g_size, upload_time)))
          + " MiB/s, down "
          + std::to_string (
              static_cast<int> (mib_per_s (received, download_time)))
          + " MiB/s, peak memory growth " + std::to_string (growth >> 20)
          + " MiB\n");
#if !defined(_WIN32) && !LB_UNDER_ASAN
  LB_CHECK (growth < MEMORY_BUDGET);
#else
  lbtest::print (stdout, "  (memory budget not checked in this build)\n");
#endif

  std::error_code ec;
  fs::remove_all (root, ec);
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Main
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

int
main (int argc, char **argv)
{
  std::vector<char *> rest{ argv[0] };
  for (int i = 1; i < argc; ++i)
    {
      char *end = nullptr;
      const unsigned long long n = std::strtoull (argv[i], &end, 10);
      if (n > 0 && end != argv[i])
        {
          const std::string unit (end);
          const std::uint64_t scale = unit == "G"   ? (1ull << 30)
                                      : unit == "M" ? (1ull << 20)
                                      : unit == "K" ? (1ull << 10)
                                                    : 1ull;
          g_size = n * scale;
        }
      else
        {
          rest.push_back (argv[i]);
        }
    }
  return lbtest::run (static_cast<int> (rest.size ()), rest.data ());
}
