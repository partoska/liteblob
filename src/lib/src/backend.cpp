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

#include "backend.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <liteblob/plugin_loader.hpp>
#include <stdexcept>
#include <vector>

#include "logging.hpp"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(__linux__)
#include <sys/auxv.h>
#endif

// Entry points of the plugins compiled into libliteblob.
extern "C" const lb_plugin_api *liteblob_fs_plugin_entry (uint32_t host_abi);

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Private
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

// An open shared library, closed on destruction.
class library
{
public:
  library (const library &) = delete;
  library &operator= (const library &) = delete;

  explicit library (const std::string &path) : _path (path)
  {
#ifdef _WIN32
    _handle = LoadLibraryA (path.c_str ());
    if (_handle == nullptr)
      {
        throw std::runtime_error ("cannot load plugin library '" + path
                                  + "': error code "
                                  + std::to_string (GetLastError ()));
      }
#else
    // RTLD_LOCAL keeps the plugin's symbols away from libraries loaded later.
    _handle = dlopen (path.c_str (), RTLD_NOW | RTLD_LOCAL);
    if (_handle == nullptr)
      {
        throw std::runtime_error ("cannot load plugin library '" + path
                                  + "': " + dlerror ());
      }
#endif
  }

  ~library ()
  {
#ifdef _WIN32
    FreeLibrary (_handle);
#else
    dlclose (_handle);
#endif
  }

  lb_plugin_entry_fn
  entry () const
  {
#ifdef _WIN32
    auto fn = reinterpret_cast<lb_plugin_entry_fn> (
        reinterpret_cast<void *> (GetProcAddress (_handle, LB_PLUGIN_ENTRY)));
#else
    auto fn = reinterpret_cast<lb_plugin_entry_fn> (
        dlsym (_handle, LB_PLUGIN_ENTRY));
#endif
    if (fn == nullptr)
      {
        throw std::runtime_error ("'" + _path
                                  + "' is not a LiteBlob plugin: it does not "
                                    "export " LB_PLUGIN_ENTRY "()");
      }
    return fn;
  }

  const std::string &
  path () const
  {
    return _path;
  }

private:
#ifdef _WIN32
  HMODULE _handle = nullptr;
#else
  void *_handle = nullptr;
#endif
  std::string _path;
};

namespace
{

struct builtin
{
  const char *name;
  lb_plugin_entry_fn entry;
};

const builtin BUILTINS[] = { { "fs", &liteblob_fs_plugin_entry } };

namespace fs = std::filesystem;

// The running program's path as it was started (not resolving links where
// the system tells), absolute; empty when unknown.
fs::path
program_path ()
{
  std::error_code ec;
#if defined(_WIN32)
  std::wstring buffer (32768, L'\0');
  const DWORD n = GetModuleFileNameW (nullptr, buffer.data (),
                                      static_cast<DWORD> (buffer.size ()));
  if (n == 0 || n >= buffer.size ())
    {
      return {};
    }
  buffer.resize (n);
  return fs::path (buffer);
#elif defined(__APPLE__)
  uint32_t size = 0;
  _NSGetExecutablePath (nullptr, &size);
  std::string buffer (size, '\0');
  if (_NSGetExecutablePath (buffer.data (), &size) != 0)
    {
      return {};
    }
  buffer.resize (std::strlen (buffer.c_str ()));
  return fs::absolute (buffer, ec).lexically_normal ();
#elif defined(__linux__)
  // AT_EXECFN is the path given to execve, links not resolved.
  const auto *name = reinterpret_cast<const char *> (getauxval (AT_EXECFN));
  if (name != nullptr && *name != '\0')
    {
      return fs::absolute (name, ec).lexically_normal ();
    }
  return fs::read_symlink ("/proc/self/exe", ec);
#else
  return {};
#endif
}

std::string
join_dirs (const std::vector<std::string> &dirs)
{
  std::string text;
  for (const auto &d : dirs)
    {
      text += (text.empty () ? "" : ", ") + d;
    }
  return text;
}

// Log callback handed to plugins; ctx is the backend's host_context.
void
host_log (void *ctx, lb_log_level level, const char *message)
{
  const auto *c = static_cast<const host_context *> (ctx);
  switch (level)
    {
    case LB_LOG_DEBUG:
      LB_DEBUG (c->log, c->name << ": " << message);
      break;
    case LB_LOG_INFO:
      LB_INFO (c->log, c->name << ": " << message);
      break;
    case LB_LOG_WARN:
      LB_WARN (c->log, c->name << ": " << message);
      break;
    case LB_LOG_ERROR:
    default:
      LB_ERROR (c->log, c->name << ": " << message);
      break;
    }
}

} // namespace

} // namespace liteblob

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

std::string
plugin_library_name (const std::string &name)
{
  if (name.find_first_of ("/\\.") != std::string::npos)
    {
      return name;
    }

#if defined(_WIN32)
  return name + "-liteblob.dll";
#elif defined(__APPLE__)
  return "lib" + name + "-liteblob.dylib";
#else
  return "lib" + name + "-liteblob.so";
#endif
}

std::vector<std::string>
builtin_plugins ()
{
  std::vector<std::string> names;
  for (const auto &b : BUILTINS)
    {
      names.emplace_back (b.name);
    }
  return names;
}

std::vector<std::string>
program_plugin_dirs ()
{
  std::vector<std::string> dirs;
  const fs::path program = program_path ();
  if (program.empty ())
    {
      return dirs;
    }
  std::error_code ec;
  for (const fs::path &p : { program, fs::canonical (program, ec) })
    {
      if (p.empty ())
        {
          continue;
        }
#ifdef _WIN32
      const fs::path dir = p.parent_path ();
#else
      const fs::path dir = p.parent_path ().parent_path () / "lib";
#endif
      const std::string text = dir.string ();
      if (fs::is_directory (dir, ec)
          && std::find (dirs.begin (), dirs.end (), text) == dirs.end ())
        {
          dirs.push_back (text);
        }
    }
  return dirs;
}

std::vector<std::string>
split_plugin_path (const std::string &path)
{
#ifdef _WIN32
  const char separator = ';';
#else
  const char separator = ':';
#endif
  std::vector<std::string> dirs;
  std::size_t start = 0;
  while (start <= path.size ())
    {
      std::size_t end = path.find (separator, start);
      if (end == std::string::npos)
        {
          end = path.size ();
        }
      if (end > start)
        {
          dirs.push_back (path.substr (start, end - start));
        }
      start = end + 1;
    }
  return dirs;
}

errc
to_errc (lb_status status)
{
  switch (status)
    {
    case LB_OK:
      return errc::ok;
    case LB_NOT_FOUND:
      return errc::not_found;
    case LB_EXISTS:
      return errc::exists;
    case LB_INVALID:
      return errc::invalid;
    case LB_IO:
    case LB_CONFLICT:
    case LB_UNCERTAIN:
      return errc::io;
    case LB_UNSUPPORTED:
      return errc::unsupported;
    case LB_INTERNAL:
    default:
      return errc::internal;
    }
}

namespace
{

// The entry of cfg.plugin when it is built in. LiteBlob 1.x shipped fs as a
// library; the names of old command lines keep working.
const builtin *
find_builtin (const std::string &plugin)
{
  const std::string file = plugin.substr (plugin.find_last_of ("/\\") + 1);
  for (const auto &b : BUILTINS)
    {
      if (plugin == b.name || file == plugin_library_name (b.name)
          || file == "lib" + std::string (b.name) + "-liteblob.so")
        {
          return &b;
        }
    }
  return nullptr;
}

// A directory as it is now, whatever the working directory becomes.
std::string
local_path (const std::string &where)
{
  std::error_code ec;
  const fs::path full = fs::absolute (where, ec);
  if (ec)
    {
      return where;
    }
  const fs::path p = fs::weakly_canonical (full, ec);
  return ec ? full.string () : p.string ();
}

// The library file of a short name in cfg.plugin_path, or cfg.plugin when
// that is a path; empty when the system has to find it.
std::string
library_file (const config &cfg)
{
  const std::string file = plugin_library_name (cfg.plugin);
  std::error_code ec;
  if (file == cfg.plugin)
    {
      return fs::is_regular_file (file, ec) ? file : std::string ();
    }
  for (const auto &dir : cfg.plugin_path)
    {
      const fs::path candidate = fs::path (dir) / file;
      if (!dir.empty () && fs::is_regular_file (candidate, ec))
        {
          return candidate.string ();
        }
    }
  return {};
}

// Loads the library of cfg.plugin: a short name from the first directory of
// cfg.plugin_path that has it, else (and a path always) through the system.
std::shared_ptr<library>
load_library (const config &cfg)
{
  const std::string file = plugin_library_name (cfg.plugin);
  const bool short_name = file != cfg.plugin;
  if (short_name)
    {
      if (const std::string found = library_file (cfg); !found.empty ())
        {
          return std::make_shared<library> (found);
        }
    }
  try
    {
      return std::make_shared<library> (file);
    }
  catch (const std::exception &e)
    {
      if (!short_name || cfg.plugin_path.empty ())
        {
          throw;
        }
      throw std::runtime_error (std::string (e.what ()) + " (not in "
                                + join_dirs (cfg.plugin_path) + " either)");
    }
}

} // namespace

std::string
builtin_name (const std::string &plugin)
{
  const builtin *b = find_builtin (plugin);
  return b != nullptr ? b->name : "";
}

std::vector<std::string>
backend::identify (config &cfg)
{
  if (const builtin *b = find_builtin (cfg.plugin))
    {
      cfg.store = local_path (cfg.store.empty () ? "store" : cfg.store);
      cfg.meta = local_path (cfg.meta.empty () ? "meta" : cfg.meta);
      return { b->name, cfg.store, cfg.meta };
    }
  const std::string file = library_file (cfg);
  std::vector<std::string> key
      = { file.empty () ? cfg.plugin : local_path (file), cfg.store,
          cfg.meta };
  for (const auto &[name, value] : cfg.options)
    {
      key.push_back (name + "=" + value);
    }
  return key;
}

result<std::shared_ptr<backend>>
backend::open (const config &cfg)
{
  if (cfg.plugin.empty ())
    {
      return fail (errc::invalid, "no plugin given (e.g. --plugin fs)");
    }

  std::shared_ptr<backend> b (new backend ());
  lb_plugin_entry_fn entry = nullptr;
  if (const builtin *found = find_builtin (cfg.plugin))
    {
      if (cfg.plugin != found->name)
        {
          LB_WARN (cfg.log, "Plugin "
                                << found->name
                                << " is built in now; using it instead of "
                                << cfg.plugin);
        }
      entry = found->entry;
    }

  try
    {
      if (entry == nullptr)
        {
          b->_library = load_library (cfg);
          entry = b->_library->entry ();
          LB_INFO (cfg.log, "Loaded plugin library: " << b->_library->path ());
        }
    }
  catch (const std::exception &e)
    {
      return fail (errc::invalid, e.what ());
    }

  b->api = entry (LB_PLUGIN_ABI);
  if (b->api == nullptr || b->api->abi != LB_PLUGIN_ABI
      || b->api->struct_size < offsetof (lb_plugin_api, list_after))
    {
      return fail (errc::unsupported,
                   "plugin '" + cfg.plugin
                       + "' was built for another version of the LiteBlob "
                         "plugin interface (this LiteBlob needs ABI "
                       + std::to_string (LB_PLUGIN_ABI) + ")");
    }
  b->name = b->api->name != nullptr ? b->api->name : cfg.plugin;
  b->version = b->api->version != nullptr ? b->api->version : "";

  // The host struct must outlive the instance; ctx points at the name and
  // log sink, which live in the backend as well.
  b->_context = std::make_unique<host_context> ();
  b->_context->name = b->name;
  b->_context->log = cfg.log;
  b->_host = std::make_unique<lb_host> ();
  b->_host->abi = LB_PLUGIN_ABI;
  b->_host->ctx = b->_context.get ();
  b->_host->log = &host_log;

  std::vector<lb_option> options;
  options.reserve (cfg.options.size ());
  for (const auto &[key, value] : cfg.options)
    {
      options.push_back ({ key.c_str (), value.c_str () });
    }
  const lb_config c{ cfg.store.c_str (), cfg.meta.c_str (), options.data (),
                     options.size (),
                     cfg.read_only ? LB_OPEN_READ
                     : cfg.adopt   ? LB_OPEN_ADOPT
                                   : LB_OPEN_NORMAL };

  char error[512] = { 0 };
  b->instance = b->api->create (b->_host.get (), &c, error, sizeof error);
  if (b->instance == nullptr)
    {
      return fail (errc::invalid,
                   "plugin '" + b->name + "' failed to start: "
                       + (error[0] != '\0' ? error : "no reason"));
    }

  return b;
}

bool
backend::has_list_after () const
{
  return api->struct_size
             >= offsetof (lb_plugin_api, list_after) + sizeof api->list_after
         && api->list_after != nullptr;
}

bool
backend::has_store_ids () const
{
  return api->struct_size >= offsetof (lb_plugin_api, write_store_id)
                                 + sizeof api->write_store_id
         && api->read_store_id != nullptr && api->write_store_id != nullptr;
}

backend::~backend ()
{
  if (instance != nullptr)
    {
      api->destroy (instance);
    }
}

} // namespace liteblob
