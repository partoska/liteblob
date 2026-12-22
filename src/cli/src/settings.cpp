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

#include "settings.hpp"

#include <bikini.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <liteblob/plugin_loader.hpp>
#include <memory>
#include <set>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Private
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace cli
{

namespace
{

// Every key a config file may hold, whichever command reads it.
const std::set<std::string, std::less<>> FILE_KEYS
    = { "plugin",          "plugin-path",
        "store",           "meta",
        "address",         "port",
        "limit",           "buffer",
        "network-threads", "threads",
        "storage-threads", "token",
        "content-type",    "attachment-types",
        "cache",           "checksum",
        "tags-max",        "tag-name-max",
        "tag-value-max",   "url" };

std::string
lower (std::string s)
{
  for (char &c : s)
    {
      c = static_cast<char> (std::tolower (static_cast<unsigned char> (c)));
    }
  return s;
}

std::string
trim (std::string_view s)
{
  const std::size_t a = s.find_first_not_of (" \t");
  if (a == std::string_view::npos)
    {
      return {};
    }
  const std::size_t b = s.find_last_not_of (" \t");
  return std::string (s.substr (a, b - a + 1));
}

bool
parse_uint (std::string_view text, unsigned long long max,
            unsigned long long &out)
{
  if (text.empty () || text.size () > 20)
    {
      return false;
    }
  unsigned long long n = 0;
  for (const char c : text)
    {
      if (c < '0' || c > '9')
        {
          return false;
        }
      const auto d = static_cast<unsigned long long> (c - '0');
      if (n > (max - d) / 10)
        {
          return false;
        }
      n = n * 10 + d;
    }
  out = n;
  return true;
}

template <class T>
bool
number (const settings &s, const std::string &key, T &field,
        unsigned long long min, unsigned long long max, std::string &error)
{
  if (!s.has (key))
    {
      return true;
    }
  unsigned long long n = 0;
  if (!parse_uint (s.get (key), max, n) || n < min)
    {
      error = key + " must be a number from " + std::to_string (min) + " to "
              + std::to_string (max) + ", not '" + s.get (key) + "'";
      return false;
    }
  field = static_cast<T> (n);
  return true;
}

template <class T>
bool
size (const settings &s, const std::string &key, T &field,
      unsigned long long min, std::string &error)
{
  if (!s.has (key))
    {
      return true;
    }
  unsigned long long n = 0;
  if (!parse_size (s.get (key), n) || n < min
      || n > static_cast<unsigned long long> (static_cast<T> (-1)))
    {
      error = key + " must be a size such as 1048576, 64K, 64M or 1G, not '"
              + s.get (key) + "'";
      return false;
    }
  field = static_cast<T> (n);
  return true;
}

} // namespace

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Public
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

std::string
env_name (std::string_view key)
{
  std::string out = "LITEBLOB_";
  for (const char c : key)
    {
      out.push_back (c == '-' ? '_'
                              : static_cast<char> (std::toupper (
                                    static_cast<unsigned char> (c))));
    }
  return out;
}

bool
load_file (const std::string &path, settings &out, std::string &error)
{
  std::unique_ptr<BKIni, decltype (&bkDestroy)> ini (bkInit (0), &bkDestroy);
  if (ini == nullptr)
    {
      error = "out of memory";
      return false;
    }
  if (bkLoad (ini.get (), path.c_str ()) != BK_OK)
    {
      const BKError *e = bkError (ini.get ());
      error = path + ": " + e->message;
      if (e->status == BK_ESYNTAX
          && std::string_view (e->message).find ("outside of any section")
                 != std::string_view::npos)
        {
          error += "; settings go in [liteblob]";
        }
      return false;
    }
  for (BKSize i = 0; i < bkSectionCount (ini.get ()); ++i)
    {
      const BKSection *section = bkSectionAt (ini.get (), i);
      const std::string name = bkSectionName (section);
      std::map<std::string, std::string> *plugin = nullptr;
      if (name != "liteblob")
        {
          constexpr std::string_view PREFIX = "plugin.";
          if (name.rfind (PREFIX, 0) != 0 || name.size () == PREFIX.size ())
            {
              error = path + ": unknown section [" + name
                      + "]; settings go in [liteblob], plugin options in "
                        "[plugin.<name>]";
              return false;
            }
          plugin = &out.plugins[name.substr (PREFIX.size ())];
        }
      for (BKSize k = 0; k < bkKeyCount (section); ++k)
        {
          const std::string key = bkKeyAt (section, k);
          const std::string value = bkValueAt (section, k);
          if (plugin != nullptr)
            {
              (*plugin)[key] = value;
              continue;
            }
          if (FILE_KEYS.find (key) == FILE_KEYS.end ())
            {
              error = path + ": unknown setting '" + key + "'";
              return false;
            }
          out.values[key] = value;
        }
    }
  return true;
}

bool
load_settings (const parsed &p, settings &out, std::string &error)
{
  out = settings{};
  std::string file = p.get ("config");
  if (file.empty ())
    {
      if (const char *env = std::getenv ("LITEBLOB_CONFIG"))
        {
          file = env;
        }
    }
  if (!file.empty () && !load_file (file, out, error))
    {
      return false;
    }
  // Variables for every key a file may hold, not only the command's own
  // options: client commands find the server from address and port.
  std::set<std::string, std::less<>> keys = FILE_KEYS;
  for (const auto &o : p.cmd->options)
    {
      if (o.setting && o.name != "config")
        {
          keys.insert (o.name);
        }
    }
  for (const auto &key : keys)
    {
      if (const char *env = std::getenv (env_name (key).c_str ()))
        {
          out.values[key] = env;
        }
    }
  for (const auto &o : p.cmd->options)
    {
      if (o.setting && o.name != "config" && p.has (o.name))
        {
          out.values[o.name] = p.get (o.name);
        }
    }
  return true;
}

bool
parse_size (std::string_view text, unsigned long long &out)
{
  std::string t = trim (text);
  std::size_t digits = 0;
  while (digits < t.size ()
         && std::isdigit (static_cast<unsigned char> (t[digits])))
    {
      ++digits;
    }
  const std::string unit = lower (trim (std::string_view (t).substr (digits)));
  unsigned shift = 0;
  if (unit.empty () || unit == "b")
    {
      shift = 0;
    }
  else if (unit == "k" || unit == "kb" || unit == "kib")
    {
      shift = 10;
    }
  else if (unit == "m" || unit == "mb" || unit == "mib")
    {
      shift = 20;
    }
  else if (unit == "g" || unit == "gb" || unit == "gib")
    {
      shift = 30;
    }
  else if (unit == "t" || unit == "tb" || unit == "tib")
    {
      shift = 40;
    }
  else
    {
      return false;
    }
  unsigned long long n = 0;
  if (!parse_uint (std::string_view (t).substr (0, digits), ~0ull >> shift, n))
    {
      return false;
    }
  out = n << shift;
  return true;
}

std::string
plugin_short_name (const std::string &plugin)
{
  const std::size_t slash = plugin.find_last_of ("/\\");
  std::string name
      = slash == std::string::npos ? plugin : plugin.substr (slash + 1);
  const std::size_t dash = name.rfind ("-liteblob");
  if (dash != std::string::npos && dash > 0)
    {
      name = name.substr (0, dash);
      if (name.rfind ("lib", 0) == 0 && name.size () > 3)
        {
          name = name.substr (3);
        }
    }
  return name;
}

bool
server_config (const settings &s,
               const std::vector<std::string> &plugin_options,
               liteblob::config &cfg, std::string &error)
{
  cfg = liteblob::config{};
  for (const auto &[key, field] :
       { std::pair<const char *, std::string *>{ "plugin", &cfg.plugin },
         { "store", &cfg.store },
         { "meta", &cfg.meta },
         { "address", &cfg.address },
         { "token", &cfg.token } })
    {
      if (s.has (key))
        {
          *field = s.get (key);
        }
    }
  // Plugins given by short name: --plugin-path first, then next to liteblob.
  if (s.has ("plugin-path"))
    {
      cfg.plugin_path = liteblob::split_plugin_path (s.get ("plugin-path"));
    }
  for (auto &dir : liteblob::program_plugin_dirs ())
    {
      cfg.plugin_path.push_back (std::move (dir));
    }
  if (!number (s, "port", cfg.port, 0, 65535, error) ||
      // --threads is the LiteBlob 1.x name of --network-threads.
      !number (s, "threads", cfg.network_threads, 1, 1024, error)
      || !number (s, "network-threads", cfg.network_threads, 1, 1024, error)
      || !number (s, "storage-threads", cfg.storage_threads, 0, 1024, error)
      || !number (s, "tags-max", cfg.tags_max, 0, 1u << 20, error)
      || !number (s, "tag-name-max", cfg.tag_name_max, 1, 1u << 20, error)
      || !number (s, "tag-value-max", cfg.tag_value_max, 1, 1u << 20, error)
      || !size (s, "limit", cfg.limit, 0, error)
      || !size (s, "buffer", cfg.buffer, 512, error)
      || !size (s, "cache", cfg.cache, 0, error))
    {
      return false;
    }

  if (s.has ("content-type"))
    {
      const std::string mode = lower (s.get ("content-type"));
      if (mode == "off")
        {
          cfg.content_type = liteblob::content_type_mode::off;
        }
      else if (mode == "store")
        {
          cfg.content_type = liteblob::content_type_mode::store;
        }
      else if (mode == "sniff")
        {
          cfg.content_type = liteblob::content_type_mode::sniff;
        }
      else
        {
          error = "content-type must be off, store or sniff, not '"
                  + s.get ("content-type") + "'";
          return false;
        }
    }
  if (s.has ("checksum"))
    {
      const std::string c = lower (s.get ("checksum"));
      if (c != "sha256" && c != "none")
        {
          error = "checksum must be sha256 or none, not '" + s.get ("checksum")
                  + "'";
          return false;
        }
      cfg.checksum = c == "sha256";
    }
  if (s.has ("attachment-types"))
    {
      cfg.attachment_types.clear ();
      const std::string list = s.get ("attachment-types");
      std::size_t pos = 0;
      while (pos <= list.size ())
        {
          const std::size_t comma
              = std::min (list.find (',', pos), list.size ());
          std::string item = lower (trim (list.substr (pos, comma - pos)));
          if (!item.empty ())
            {
              cfg.attachment_types.push_back (item);
            }
          pos = comma + 1;
        }
    }

  // Plugin options: [plugin.<name>] of the plugin in use, then -o.
  if (auto it = s.plugins.find (plugin_short_name (cfg.plugin));
      it != s.plugins.end ())
    {
      cfg.options = it->second;
    }
  for (const auto &kv : plugin_options)
    {
      const auto eq = kv.find ('=');
      if (eq == 0 || eq == std::string::npos)
        {
          error = "a plugin option needs key=value, not '" + kv + "'";
          return false;
        }
      cfg.options[kv.substr (0, eq)] = kv.substr (eq + 1);
    }
  return true;
}

bool
client_config (const settings &s, liteblob::client_config &cfg,
               std::string &error)
{
  cfg = liteblob::client_config{};
  if (s.has ("url"))
    {
      cfg.url = s.get ("url");
    }
  else if (s.has ("address") || s.has ("port"))
    {
      // The server's own settings: reach it on this machine.
      std::string host = s.get ("address", "127.0.0.1");
      if (host == "0.0.0.0" || host.empty ())
        {
          host = "127.0.0.1";
        }
      else if (host == "::")
        {
          host = "::1";
        }
      if (host.find (':') != std::string::npos)
        {
          host = "[" + host + "]";
        }
      cfg.url = "http://" + host + ":" + s.get ("port", "8081");
    }
  cfg.token = s.get ("token");
  auto check = liteblob::client::open (cfg);
  if (!check)
    {
      error = check.err ().message;
      return false;
    }
  return true;
}

} // namespace cli
