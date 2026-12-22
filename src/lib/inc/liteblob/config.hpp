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

#ifndef LITEBLOB_CONFIG_HPP_
#define LITEBLOB_CONFIG_HPP_

/**
 * @file
 * liteblob::config: every setting of the store, its plugin and the server,
 * with the defaults of the liteblob tool.
 */

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <liteblob/log.hpp>
#include <liteblob/util.hpp>
#include <map>
#include <string>
#include <vector>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Types
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

/** What the server does with the Content-Type of uploads. */
enum class content_type_mode
{
  off,   /**< Ignore it; objects are served as application/octet-stream. */
  store, /**< Store it as sent. */
  sniff  /**< Store it; guess from the first bytes when missing or generic. */
};

/** Settings of the store, its plugin and the server. Aggregate: set the
 * fields one by one; the rest keep their defaults. */
struct config
{
  /** Plugin: a built-in name ("fs"), a library short name or a library path.
   */
  std::string plugin = "fs";

  /** Directories searched, in order, for the library of a plugin given by
   * short name, before the system's library search path; see
   * program_plugin_dirs() in plugin_loader.hpp. */
  std::vector<std::string> plugin_path;

  /** Object storage name; its meaning depends on the plugin (a directory for
   * fs). */
  std::string store = "store";

  /** Metadata storage name; its meaning depends on the plugin (a directory
   * for fs). */
  std::string meta = "meta";

  /** Accept store and meta as one store although nothing shows that they
   * belong together. store::open() refuses that otherwise, because objects
   * would be judged by the metadata of another store. Opening once with it
   * is enough: both locations then carry the id of one store. Opening fails
   * when they cannot, and when one of them is known to be the other half of
   * a store. */
  bool adopt = false;

  /** Only look: nothing is created, cleaned up or changed in the storage,
   * and every change through the store fails with errc::unsupported. An fs
   * store must be there already. */
  bool read_only = false;

  /** Plugin options, key=value (e.g. fsync=true for fs). */
  std::map<std::string, std::string> options;

  /** Address the server listens on. */
  std::string address = "127.0.0.1";

  /** Port the server listens on; 0 picks a free port (see server::port()). */
  unsigned short port = 8081;

  /** Largest accepted object, in bytes. */
  unsigned long long limit = 1 * 1024 * 1024;

  /** Size of the streaming buffers of each request, in bytes: a transfer
   * holds two, no larger than the object. Larger buffers move big objects
   * faster. */
  unsigned int buffer = 256 * 1024;

  /** Number of threads that serve connections. */
  unsigned int network_threads = 2;

  /** Number of threads that run storage calls, so slow storage never holds
   * up connections; 0 runs storage calls on the network threads. */
  unsigned int storage_threads = 4;

  /** Bearer token required in Authorization headers; empty allows everyone.
   * /_/health never needs it. */
  std::string token;

  /** Handling of the Content-Type of uploads. */
  content_type_mode content_type = content_type_mode::store;

  /** Media types served with Content-Disposition: attachment, so browsers
   * download them instead of rendering them (lowercase, without parameters).
   */
  std::vector<std::string> attachment_types
      = { "text/html",
          "application/xhtml+xml",
          "image/svg+xml",
          "text/xml",
          "application/xml",
          "text/javascript",
          "application/javascript",
          "application/x-shockwave-flash" };

  /** Size of the read cache, in bytes; 0 disables it. */
  unsigned long long cache = 16 * 1024 * 1024;

  /** Compute and store the SHA-256 of every object while it streams in. */
  bool checksum = true;

  /** Tag limits; they can only be lowered below the build-time maximums. */
  unsigned int tags_max = LB_TAGS_MAX;
  unsigned int tag_name_max = LB_TAG_NAME_MAX;   /**< Longest tag name. */
  unsigned int tag_value_max = LB_TAG_VALUE_MAX; /**< Longest tag value. */

  /** Receives the library's log lines (see log_sink, stdio_log()); empty
   * keeps the library silent. */
  log_sink log;
};

} // namespace liteblob

#endif
