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

#include <filesystem>
#include <liteblob/liteblob.hpp>
#include <string>

#include "backend.hpp"
#include "commands.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace cli
{

namespace
{

int
run_adopt (const parsed &p)
{
  settings s;
  std::string error;
  liteblob::config cfg;
  if (!load_settings (p, s, error)
      || !server_config (s, p.all ("option"), cfg, error))
    {
      return usage_error (ADOPT, error);
    }
  if (liteblob::builtin_name (cfg.plugin) == "fs")
    {
      for (const std::string &dir : { cfg.store, cfg.meta })
        {
          std::error_code ec;
          if (!std::filesystem::is_directory (dir, ec))
            {
              return report (liteblob::error{ liteblob::errc::not_found,
                                              "no directory " + dir });
            }
        }
    }
  cfg.cache = 0;
  cfg.read_only = true;
  if (const auto st = liteblob::store::open (cfg); st && (*st)->marked ())
    {
      out (cfg.store + " and " + cfg.meta
           + " are marked as one store already; nothing was changed\n");
      return EXIT_OK;
    }
  cfg.read_only = false;
  cfg.adopt = true;
  cfg.log = liteblob::stdio_log (liteblob::log_level::warn);
  auto st = liteblob::store::open (cfg);
  if (!st)
    {
      return report (st.err ());
    }
  out (cfg.store + " and " + cfg.meta + " are one store now\n");
  return EXIT_OK;
}

} // namespace

const command ADOPT{
  "adopt",
  "",
  "Marks a store and a metadata location as belonging together.",
  "Both locations of a store carry the same id, and LiteBlob refuses to "
  "open two that do not match: bodies next to the wrong metadata would "
  "look unused. When you know that they belong together, for example "
  "after restoring one of them from a backup, this gives them one id. "
  "The two the wrong way round are refused all the same. "
  "No object is changed. Look at 'liteblob gc --dry-run' afterwards.\n\n"
  "  liteblob adopt --store /data/store --meta /data/meta\n"
  "  liteblob adopt --config liteblob.ini",
  {
      { "config", 'c', "FILE", "Reads settings from an INI file.", true },
      { "plugin", 0, "NAME", "Storage plugin; see serve. Default: fs.", true },
      { "plugin-path", 0, "DIRS", "Directories to look for plugins in first.",
        true },
      { "option", 'o', "KEY=VALUE", "Sets a plugin option; repeatable.",
        false },
      { "store", 0, "DIR", "Object storage. Default: store.", true },
      { "meta", 0, "DIR", "Metadata storage. Default: meta.", true },
  },
  run_adopt,
  0,
  0
};

} // namespace cli
