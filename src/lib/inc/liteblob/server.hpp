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

#ifndef LITEBLOB_SERVER_HPP_
#define LITEBLOB_SERVER_HPP_

/**
 * @file
 * liteblob::server: the HTTP API in front of a store.
 */

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <liteblob/config.hpp>
#include <liteblob/store.hpp>
#include <memory>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Declarations
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

/**
 * HTTP server in front of a store.
 *
 * @code
 * auto st = liteblob::store::open(cfg).value();
 * liteblob::server srv(cfg, st);  // Binds and listens.
 * srv.stop_on_signals();          // Optional: SIGINT, SIGTERM.
 * srv.run();                      // Blocks until stop().
 * @endcode
 */
class server
{
public:
  /**
   * Binds to cfg.address and cfg.port and starts listening.
   *
   * @param cfg Server settings: address, port, threads, token, limits.
   * @param st  The store to serve.
   * @throws std::runtime_error with a readable reason, e.g. a port in use.
   */
  server (const config &cfg, std::shared_ptr<store> st);
  ~server ();

  server (const server &) = delete;
  server &operator= (const server &) = delete;

  /** @return The port the server listens on; useful when cfg.port was 0. */
  unsigned short port () const;

  /** Serves requests on cfg.network_threads threads until stop() is
   * called; the calling thread is one of them. */
  void run ();

  /** Makes run() return. Safe to call from any thread, before or during
   * run(). */
  void stop ();

  /** Makes SIGINT and SIGTERM call stop(). */
  void stop_on_signals ();

private:
  struct impl;
  std::unique_ptr<impl> _impl;
};

} // namespace liteblob

#endif
