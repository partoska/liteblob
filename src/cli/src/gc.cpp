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

#include <charconv>
#include <cstdint>
#include <filesystem>
#include <liteblob/liteblob.hpp>
#include <string>
#include <string_view>

#include "backend.hpp"
#include "commands.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace cli
{

namespace
{

// Parses 90s, 30m, 24h, 7d or 0 into milliseconds.
bool
parse_age (std::string_view text, std::int64_t &ms)
{
  std::int64_t n = 0;
  const char *end = text.data () + text.size ();
  const auto [p, ec] = std::from_chars (text.data (), end, n);
  if (ec != std::errc () || n < 0 || n > 1000000)
    {
      return false;
    }
  const std::string_view unit (p, static_cast<std::size_t> (end - p));
  const std::int64_t s = unit == "s"   ? 1
                         : unit == "m" ? 60
                         : unit == "h" ? 60 * 60
                         : unit == "d" ? 24 * 60 * 60
                                       : 0;
  if (s == 0 && !(unit.empty () && n == 0))
    {
      return false;
    }
  ms = n * s * 1000;
  return true;
}

int
run_gc (const parsed &p)
{
  settings s;
  std::string error;
  liteblob::config cfg;
  if (!load_settings (p, s, error)
      || !server_config (s, p.all ("option"), cfg, error))
    {
      return usage_error (GC, error);
    }
  liteblob::sweep_options o;
  o.dry_run = p.has ("dry-run");
  if (p.has ("min-age") && !parse_age (p.get ("min-age"), o.min_age_ms))
    {
      return usage_error (GC, "the age must look like 90s, 30m, 24h or 7d");
    }
  cfg.read_only = o.dry_run;
  if (liteblob::builtin_name (cfg.plugin) == "fs")
    {
      // Opening would create a store that is not there.
      std::error_code ec;
      if (!std::filesystem::is_directory (cfg.store, ec))
        {
          return report (liteblob::error{ liteblob::errc::not_found,
                                          "no store directory " + cfg.store });
        }
    }
  if (!p.has ("quiet"))
    {
      o.report = [&o] (std::string_view line)
        {
          out ((o.dry_run ? "would remove " : "remove ") + std::string (line)
               + "\n");
        };
    }

  cfg.cache = 0;
  cfg.log = liteblob::stdio_log (liteblob::log_level::warn);
  auto st = liteblob::store::open (cfg);
  if (!st)
    {
      return report (st.err ());
    }
  const auto r = (*st)->sweep (o);
  if (!r)
    {
      return report (r.err ());
    }
  out (std::string (o.dry_run ? "dry run: " : "") + std::to_string (r->bodies)
       + " bodies, " + std::to_string (r->removed) + " unused ("
       + std::to_string (r->bytes) + " bytes"
       + (r->unsized_bodies > 0
              ? ", " + std::to_string (r->unsized_bodies) + " of unknown size"
              : std::string ())
       + ")" + (o.dry_run ? "" : " removed")
       + (r->failed > 0 ? ", " + std::to_string (r->failed) + " failed"
                        : std::string ())
       + "\n");
  return r->failed > 0 ? EXIT_ERROR : EXIT_OK;
}

} // namespace

const command GC{
  "gc",
  "",
  "Removes bodies that interrupted writes left behind.",
  "Works on the storage itself, not through a server. A server keeps an fs "
  "store locked, so stop it first; with other plugins it may keep running, "
  "as --min-age keeps the bodies it is writing. Such bodies are never "
  "served, they only take space, so there is no hurry.\n\n"
  "  liteblob gc --store /data/store --meta /data/meta --dry-run\n"
  "  liteblob gc --config liteblob.ini",
  {
      { "config", 'c', "FILE", "Reads settings from an INI file.", true },
      { "plugin", 0, "NAME", "Storage plugin; see serve. Default: fs.", true },
      { "plugin-path", 0, "DIRS", "Directories to look for plugins in first.",
        true },
      { "option", 'o', "KEY=VALUE", "Sets a plugin option; repeatable.",
        false },
      { "store", 0, "DIR", "Object storage. Default: store.", true },
      { "meta", 0, "DIR", "Metadata storage. Default: meta.", true },
      { "min-age", 0, "AGE",
        "Leaves younger bodies alone, which a server may be about to "
        "publish: 90s, 30m, 24h, 7d. Default: 24h.",
        false },
      { "dry-run", 'n', "", "Only prints what would be removed.", false },
      { "quiet", 'q', "", "Prints only the summary.", false },
  },
  run_gc,
  0,
  0
};

} // namespace cli
