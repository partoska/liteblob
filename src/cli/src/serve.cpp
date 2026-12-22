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

#include <cstdlib>
#include <exception>
#include <liteblob/liteblob.hpp>

#include "commands.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace cli
{

namespace
{

void
print_logo (const liteblob::log_sink &log)
{
  for (const char *line :
       { "", "   __   _ __      ___  __     __ ",
         "  / /  (_) /____ / _ )/ /__  / / ",
         " / /__/ / __/ -_) _  / / _ \\/ _ \\",
         "/____/_/\\__/\\__/____/_/\\___/_.__/", "",
         "LiteBlob v" LB_VERSION ", <https://lab.partoska.com/liteblob>",
         "Copyright (C) 2024-2026 Fabrika Charvat s.r.o. All rights reserved.",
         "", "Licensed under the GNU Affero General Public License v3.0:",
         "https://www.gnu.org/licenses/agpl-3.0.html", "" })
    {
      log (liteblob::log_level::info, line);
    }
}

int
run_serve (const parsed &p)
{
  settings s;
  std::string error;
  liteblob::config cfg;
  if (!load_settings (p, s, error)
      || !server_config (s, p.all ("option"), cfg, error))
    {
      return usage_error (SERVE, error);
    }
#if DEBUG_SLOW
  cfg.log = liteblob::stdio_log (liteblob::log_level::debug);
#else
  cfg.log = liteblob::stdio_log ();
#endif
  print_logo (cfg.log);
  try
    {
      auto st = liteblob::store::open (cfg);
      if (!st)
        {
          return report (st.err ());
        }
      cfg.log (liteblob::log_level::info, "Plugin: " + (*st)->plugin_name ()
                                              + " "
                                              + (*st)->plugin_version ());
      if (!cfg.token.empty () && cfg.address != "127.0.0.1"
          && cfg.address != "::1" && cfg.address != "localhost")
        {
          cfg.log (
              liteblob::log_level::info,
              "Token required; send it over TLS (a proxy in front) only.");
        }
      liteblob::server srv (cfg, *st);
      srv.stop_on_signals ();
      srv.run ();
    }
  catch (const std::exception &e)
    {
      return report (liteblob::error{ liteblob::errc::internal, e.what () });
    }
  return EXIT_OK;
}

} // namespace

const command SERVE{
  "serve",
  "",
  "Runs the server (also what liteblob does without a command).",
  "Serves the HTTP API on --address and --port until interrupted (Ctrl+C, "
  "SIGTERM). Sizes take binary units: 64K, 64M, 1G.\n\n"
  "  liteblob serve --store ./data/store --meta ./data/meta\n"
  "  liteblob serve --config /etc/liteblob.ini --address 0.0.0.0\n"
  "  liteblob serve --plugin s3 --store photos/store --meta photos/meta",
  {
      { "config", 'c', "FILE", "Reads settings from an INI file.", true },
      { "plugin", 0, "NAME",
        "Storage plugin: fs (built in), a name (s3 loads "
        "libs3-liteblob.so from --plugin-path, the lib directory next to "
        "liteblob or the system's library path) or a library path. "
        "Default: fs.",
        true },
      { "plugin-path", 0, "DIRS",
        "Directories to look for plugins in first, separated by ':' (';' on "
        "Windows).",
        true },
      { "option", 'o', "KEY=VALUE",
        "Sets a plugin option; repeatable. fs knows depth=0|1|2 (levels of "
        "shard folders, chosen when a store is created; 0), fsync=true and "
        "readonly=true.",
        false },
      { "store", 0, "DIR",
        "Object storage (a directory for fs). Default: store.", true },
      { "meta", 0, "DIR",
        "Metadata storage (a directory for fs). Default: meta.", true },
      { "address", 0, "ADDR", "Listen address. Default: 127.0.0.1.", true },
      { "port", 'p', "PORT", "Listen port; 0 picks a free one. Default: 8081.",
        true },
      { "limit", 0, "SIZE", "Largest object. Default: 1M.", true },
      { "buffer", 0, "SIZE",
        "Streaming buffers of each request (two, no larger than the object). "
        "Default: 256K.",
        true },
      { "network-threads", 0, "N",
        "Threads that serve connections. Default: 2.", true },
      { "storage-threads", 0, "N",
        "Threads that run storage calls, so slow storage never holds up "
        "connections; 0 runs them on the network threads. Default: 4.",
        true },
      { "threads", 0, "N", "LiteBlob 1.x name of --network-threads.", true },
      { "token", 0, "TOKEN",
        "Requires Authorization: Bearer TOKEN on every request but "
        "/_/health. Prefer the variable: options show in ps.",
        true },
      { "content-type", 0, "MODE",
        "Content-Type of uploads: off, store or sniff (guess from the "
        "first bytes when missing). Default: store.",
        true },
      { "attachment-types", 0, "LIST",
        "Comma-separated media types served as downloads. Default: HTML, "
        "SVG, XML and scripts.",
        true },
      { "cache", 0, "SIZE", "Read cache; 0 turns it off. Default: 16M.",
        true },
      { "checksum", 0, "TYPE", "sha256 or none. Default: sha256.", true },
      { "tags-max", 0, "N", "Most tags per object. Default: 32.", true },
      { "tag-name-max", 0, "N", "Longest tag name. Default: 64.", true },
      { "tag-value-max", 0, "N", "Longest tag value. Default: 64.", true },
  },
  run_serve,
  0,
  0
};

} // namespace cli
