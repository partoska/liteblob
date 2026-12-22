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

// liteblob bench: measures a server with concurrent clients: uploads,
// downloads and removals of objects of one size. Works against LiteBlob
// 1.x servers too.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <liteblob/liteblob.hpp>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

#include "commands.hpp"
#include "json.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace cli
{

namespace
{

using clock_type = std::chrono::steady_clock;

struct phase_result
{
  std::uint64_t ops = 0;
  std::uint64_t failed = 0;
  std::uint64_t bytes = 0;
  double seconds = 0;
  std::vector<double> latencies_ms;
  std::string first_error;
};

// Runs fn(client, index) for index in [0, count) on threads clients.
template <class Fn>
phase_result
run_phase (const liteblob::client_config &cfg, std::size_t count,
           unsigned threads, std::uint64_t bytes_per_op, Fn fn)
{
  phase_result r;
  std::atomic<std::size_t> next{ 0 };
  std::mutex m;
  const auto start = clock_type::now ();
  std::vector<std::thread> pool;
  for (unsigned t = 0; t < threads; ++t)
    {
      pool.emplace_back (
          [&]
            {
              auto c = liteblob::client::open (cfg).value ();
              std::vector<double> lat;
              std::uint64_t ok = 0, bad = 0;
              std::string error;
              for (;;)
                {
                  const std::size_t i = next.fetch_add (1);
                  if (i >= count)
                    {
                      break;
                    }
                  const auto t0 = clock_type::now ();
                  auto res = fn (c, i);
                  if (res)
                    {
                      // Latencies are of successful requests only.
                      lat.push_back (
                          std::chrono::duration<double, std::milli> (
                              clock_type::now () - t0)
                              .count ());
                      ++ok;
                    }
                  else
                    {
                      ++bad;
                      if (error.empty ())
                        {
                          error = res.err ().what ();
                        }
                    }
                }
              std::lock_guard<std::mutex> lock (m);
              r.ops += ok;
              r.failed += bad;
              r.latencies_ms.insert (r.latencies_ms.end (), lat.begin (),
                                     lat.end ());
              if (r.first_error.empty ())
                {
                  r.first_error = error;
                }
            });
    }
  for (auto &t : pool)
    {
      t.join ();
    }
  r.seconds
      = std::chrono::duration<double> (clock_type::now () - start).count ();
  r.bytes = r.ops * bytes_per_op;
  std::sort (r.latencies_ms.begin (), r.latencies_ms.end ());
  return r;
}

double
percentile (const std::vector<double> &sorted, double p)
{
  if (sorted.empty ())
    {
      return 0;
    }
  const auto i = static_cast<std::size_t> (
      p * static_cast<double> (sorted.size () - 1) + 0.5);
  return sorted[std::min (i, sorted.size () - 1)];
}

std::string
line (const char *name, const phase_result &r, bool json)
{
  const double s = r.seconds > 0 ? r.seconds : 1e-9;
  const double ops = static_cast<double> (r.ops) / s;
  const double mib = static_cast<double> (r.bytes) / (1024.0 * 1024.0) / s;
  const double p50 = percentile (r.latencies_ms, 0.5);
  const double p99 = percentile (r.latencies_ms, 0.99);
  std::string out;
  if (json)
    {
      out = std::format (
          "{{\"phase\":\"{}\",\"ops\":{},\"failed\":{},"
          "\"seconds\":{:.3f},\"ops_per_s\":{:.1f},\"mib_per_s\":{:.1f},"
          "\"p50_ms\":{:.3f},\"p99_ms\":{:.3f},\"max_ms\":{:.3f}}}\n",
          name, r.ops, r.failed, r.seconds, ops, mib, p50, p99,
          r.latencies_ms.empty () ? 0.0 : r.latencies_ms.back ());
    }
  else
    {
      out = std::format ("{:<7} {:>8} ops {:>9.1f} ops/s {:>9.1f} MiB/s   "
                         "p50 {:>8.3f} ms   p99 {:>8.3f} ms{}\n",
                         name, r.ops, ops, mib, p50, p99,
                         r.failed > 0 ? "   (failures)" : "");
    }
  if (!json && r.failed > 0)
    {
      out += "        " + std::to_string (r.failed)
             + " failed, first: " + r.first_error + "\n";
    }
  return out;
}

int
run_bench (const parsed &p)
{
  settings s;
  std::string error;
  liteblob::client_config cfg;
  if (!load_settings (p, s, error) || !client_config (s, cfg, error))
    {
      return usage_error (BENCH, error);
    }
  unsigned long long size = 4096, count = 1000, threads = 8;
  if (p.has ("size") && !parse_size (p.get ("size"), size))
    {
      return usage_error (BENCH, "--size needs a size such as 4K or 16M");
    }
  if (p.has ("count") && (!parse_size (p.get ("count"), count) || count == 0))
    {
      return usage_error (BENCH, "--count needs a positive number");
    }
  if (p.has ("concurrency")
      && (!parse_size (p.get ("concurrency"), threads) || threads == 0
          || threads > 1024))
    {
      return usage_error (BENCH, "--concurrency needs 1 to 1024");
    }
  const bool json = p.has ("json");

  // One block of random bytes, repeated: incompressible, little memory.
  std::vector<char> block (
      static_cast<std::size_t> (std::min<unsigned long long> (
          std::max<unsigned long long> (size, 1), 1 << 20)));
  std::mt19937_64 rng (42);
  for (char &c : block)
    {
      c = static_cast<char> (rng ());
    }
  const auto source = [&] (std::uint64_t &left)
    {
      return [&block, &left] (char *buf,
                              std::size_t cap) -> liteblob::result<std::size_t>
               {
                 const std::size_t n = static_cast<std::size_t> (
                     std::min<std::uint64_t> ({ left, cap, block.size () }));
                 std::copy_n (block.data (), n, buf);
                 left -= n;
                 return n;
               };
    };

  // The server's cache changes what GET measures: say how large it is.
  std::string cache = "unknown";
  if (auto c = liteblob::client::open (cfg); c)
    {
      if (auto info = c->info (); info)
        {
          liteblob::json::value v;
          std::string why;
          const liteblob::json::value *n = nullptr;
          if (liteblob::json::parse (*info, v, why)
              && (n = v.find ("cache")) != nullptr
              && n->is (liteblob::json::value::kind::number))
            {
              cache = n->text == "0" ? "off" : n->text + " bytes";
            }
        }
    }
  if (!json)
    {
      out (std::format ("{}: {} objects of {} bytes, {} clients, server "
                        "cache {}\n",
                        cfg.url, count, size, threads, cache));
    }

  std::vector<std::string> ids (static_cast<std::size_t> (count));
  liteblob::client_write_options o;
  o.tags["bench"] = "1";
  o.content_type = "application/octet-stream";
  auto put = run_phase (
      cfg, ids.size (), static_cast<unsigned> (threads), size,
      [&] (liteblob::client &c, std::size_t i) -> liteblob::result<void>
        {
          std::uint64_t left = size;
          auto info = c.create (source (left), size, o);
          if (!info)
            {
              return info.err ();
            }
          ids[i] = info->id;
          return {};
        });
  out (line ("post", put, json));

  auto get = run_phase (
      cfg, ids.size (), static_cast<unsigned> (threads), size,
      [&] (liteblob::client &c, std::size_t i) -> liteblob::result<void>
        {
          if (ids[i].empty ())
            {
              return liteblob::fail (liteblob::errc::not_found,
                                     "not uploaded");
            }
          auto d = c.get (ids[i]);
          if (!d)
            {
              return d.err ();
            }
          std::vector<char> buf (256 * 1024);
          for (;;)
            {
              auto n = d->read (buf.data (), buf.size ());
              if (!n)
                {
                  return n.err ();
                }
              if (*n == 0)
                {
                  return {};
                }
            }
        });
  out (line ("get", get, json));

  auto head = run_phase (
      cfg, ids.size (), static_cast<unsigned> (threads), 0,
      [&] (liteblob::client &c, std::size_t i) -> liteblob::result<void>
        {
          auto r = c.head (ids[i]);
          if (!r)
            {
              return r.err ();
            }
          return {};
        });
  out (line ("head", head, json));

  std::uint64_t failed = put.failed + get.failed + head.failed;
  if (!p.has ("keep"))
    {
      auto rm = run_phase (cfg, ids.size (), static_cast<unsigned> (threads),
                           0, [&] (liteblob::client &c, std::size_t i)
                             { return c.remove (ids[i]); });
      out (line ("delete", rm, json));
      failed += rm.failed;
    }
  return failed > 0 ? EXIT_ERROR : EXIT_OK;
}

} // namespace

const command BENCH{
  "bench",
  "",
  "Measures a server: uploads, downloads, HEADs and removals.",
  "Concurrent clients create --count objects of --size random bytes "
  "(tagged bench=1), read them back, ask for their metadata and remove "
  "them again (unless --keep). Run it on a scratch server.\n\n"
  "  liteblob bench --size 4K --count 10000 -j 16\n"
  "  liteblob bench --size 256M --count 4 -j 1",
  client_options ({
      { "size", 's', "SIZE", "Object size. Default: 4K.", false },
      { "count", 'n', "N", "Number of objects. Default: 1000.", false },
      { "concurrency", 'j', "N", "Parallel clients. Default: 8.", false },
      { "keep", 0, "", "Leaves the objects in place.", false },
      { "json", 0, "", "Prints one JSON line per phase.", false },
  }),
  run_bench,
  0,
  0
};

} // namespace cli
