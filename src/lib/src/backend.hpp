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

#ifndef LITEBLOB_BACKEND_HPP_
#define LITEBLOB_BACKEND_HPP_

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <liteblob/plugin.h>

#include <liteblob/config.hpp>
#include <liteblob/result.hpp>
#include <memory>
#include <string>
#include <vector>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Types
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

class library;

// What the log callback of plugins needs: the plugin's name and the sink.
struct host_context
{
  std::string name;
  log_sink log;
};

// A plugin instance behind the C ABI: built in or loaded from a library,
// which stays loaded as long as the backend lives.
class backend
{
public:
  // What makes a store the same one within this process. Makes the
  // locations of the built-in fs plugin absolute in cfg, so that a later
  // change of the working directory changes nothing; the names given to
  // other plugins mean what the plugin says, so they stay as they are and
  // count together with its options (which may name another server).
  static std::vector<std::string> identify (config &cfg);

  // Creates an instance of cfg.plugin with cfg.
  static result<std::shared_ptr<backend>> open (const config &cfg);

  ~backend ();
  backend (const backend &) = delete;
  backend &operator= (const backend &) = delete;

  const lb_plugin_api *api = nullptr;
  lb_instance *instance = nullptr;
  std::string name;
  std::string version;

  // Whether the plugin's table has list_after; one built before it was
  // added has a shorter table.
  bool has_list_after () const;

  // The same for read_store_id and write_store_id.
  bool has_store_ids () const;

private:
  backend () = default;
  std::shared_ptr<library> _library;
  std::unique_ptr<host_context> _context;
  std::unique_ptr<lb_host> _host;
};

// The name of the built-in plugin that cfg.plugin means, in any spelling
// ("fs", "libfs-liteblob.so", a path to one), or an empty string for others.
std::string builtin_name (const std::string &plugin);

// Maps a plugin status to an error code.
errc to_errc (lb_status status);

} // namespace liteblob

#endif
