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

#ifndef LITEBLOB_CLI_SETTINGS_HPP_
#define LITEBLOB_CLI_SETTINGS_HPP_

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

// Settings come in layers, later ones winning: defaults, the config file
// (--config or LITEBLOB_CONFIG), LITEBLOB_<NAME> environment variables,
// then options. Keys are the long option names. One config file serves
// the server and the client commands:
//
//   [liteblob]
//   address = 0.0.0.0
//   port = 8081
//   limit = 64M
//   token = s3cret
//
//   [plugin.fs]
//   fsync = true

#include <liteblob/client.hpp>
#include <liteblob/config.hpp>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "args.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Declarations
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace cli
{

struct settings
{
  std::map<std::string, std::string> values;
  // Options of [plugin.<name>] sections, by plugin name.
  std::map<std::string, std::map<std::string, std::string>> plugins;

  bool
  has (const std::string &key) const
  {
    return values.count (key) > 0;
  }
  std::string
  get (const std::string &key, const std::string &fallback = {}) const
  {
    auto it = values.find (key);
    return it == values.end () ? fallback : it->second;
  }
};

// LITEBLOB_<NAME> for a key, e.g. LITEBLOB_CONTENT_TYPE.
std::string env_name (std::string_view key);

// Loads the layers for the setting options of the parsed command.
bool load_settings (const parsed &p, settings &out, std::string &error);

// Reads a config file alone (for sync endpoints).
bool load_file (const std::string &path, settings &out, std::string &error);

// Sizes in bytes with an optional binary unit: 512, 64K, 64M, 1G, 2T
// (KiB, MB etc. mean the same).
bool parse_size (std::string_view text, unsigned long long &out);

// The short name of a plugin given by name or library path, e.g.
// "/opt/lib/libs3-liteblob.so" -> "s3".
std::string plugin_short_name (const std::string &plugin);

// Server settings; plugin_options are key=value pairs given with -o.
bool server_config (const settings &s,
                    const std::vector<std::string> &plugin_options,
                    liteblob::config &cfg, std::string &error);

// Client settings: url (or one made from address and port), token.
bool client_config (const settings &s, liteblob::client_config &cfg,
                    std::string &error);

} // namespace cli

#endif
