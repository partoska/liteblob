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

// The commands that work on objects through a server: put, get, head, tag,
// rm, ls and info.

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <liteblob/liteblob.hpp>
#include <optional>
#include <random>
#include <system_error>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "commands.hpp"
#include "http_util.hpp"
#include "meta.hpp"
#include "sniff.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Shared
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace cli
{

namespace fs = std::filesystem;
using liteblob::errc;

int
exit_code (const liteblob::error &e)
{
  switch (e.code)
    {
    case errc::not_found:
      return EXIT_NOT_FOUND;
    case errc::exists:
    case errc::precondition:
      return EXIT_EXISTS;
    default:
      return EXIT_ERROR;
    }
}

int
report (const liteblob::error &e, std::string_view context)
{
  std::string line = "liteblob: ";
  if (!context.empty ())
    {
      line += std::string (context) + ": ";
    }
  err (line + e.what () + "\n");
  return exit_code (e);
}

int
usage_error (const command &cmd, std::string_view message)
{
  err ("liteblob " + cmd.name + ": " + std::string (message)
       + "\nTry 'liteblob " + cmd.name + " --help'.\n");
  return EXIT_USAGE;
}

std::vector<option>
client_options (std::vector<option> own)
{
  own.push_back (
      { "url", 'u', "URL",
        "The server. Default: http://127.0.0.1:8081, or the address "
        "and port of the config file.",
        true });
  own.push_back (
      { "token", 0, "TOKEN", "Bearer token for the server.", true });
  own.push_back (
      { "config", 'c', "FILE", "Reads settings from an INI file.", true });
  return own;
}

std::optional<liteblob::client>
open_client (const parsed &p, int &code)
{
  settings s;
  std::string error;
  liteblob::client_config cfg;
  if (!load_settings (p, s, error) || !client_config (s, cfg, error))
    {
      code = usage_error (*p.cmd, error);
      return std::nullopt;
    }
  auto c = liteblob::client::open (cfg);
  if (!c)
    {
      code = report (c.err ());
      return std::nullopt;
    }
  return std::move (*c);
}

namespace
{

void
binary_stdio ()
{
#ifdef _WIN32
  _setmode (_fileno (stdin), _O_BINARY);
  _setmode (_fileno (stdout), _O_BINARY);
#endif
}

// Reads what stdin has, waiting only while there is nothing: a program that
// writes into an upload now and then keeps it going. 0 at the end.
liteblob::result<std::size_t>
read_stdin (char *buffer, std::size_t capacity)
{
  for (;;)
    {
#ifdef _WIN32
      const auto n = _read (
          0, buffer,
          static_cast<unsigned> (std::min<std::size_t> (capacity, 1 << 20)));
#else
      const auto n = ::read (STDIN_FILENO, buffer, capacity);
#endif
      if (n >= 0)
        {
          return static_cast<std::size_t> (n);
        }
      if (errno != EINTR)
        {
          return liteblob::fail (errc::io, std::string ("cannot read -: ")
                                               + std::strerror (errno));
        }
    }
}

// name=value pairs; name= alone means removal when removals is given.
bool
parse_tags (const std::vector<std::string> &items, liteblob::tag_map &set,
            std::vector<std::string> *removals, std::string &error)
{
  for (const auto &item : items)
    {
      const std::size_t eq = item.find ('=');
      if (eq == 0 || eq == std::string::npos)
        {
          error = "a tag is name=value, not '" + item + "'";
          return false;
        }
      const std::string name = item.substr (0, eq);
      const std::string value = item.substr (eq + 1);
      if (value.empty ())
        {
          if (removals == nullptr)
            {
              error = "tag " + name + " needs a value";
              return false;
            }
          removals->push_back (name);
        }
      else
        {
          set[name] = value;
        }
    }
  return true;
}

// A media type for common file name extensions; empty when unknown.
std::string
guess_type (const std::string &path)
{
  static const std::pair<const char *, const char *> TYPES[] = {
    { "txt", "text/plain; charset=utf-8" },
    { "md", "text/markdown; charset=utf-8" },
    { "csv", "text/csv; charset=utf-8" },
    { "log", "text/plain; charset=utf-8" },
    { "json", "application/json" },
    { "ndjson", "application/x-ndjson" },
    { "yaml", "application/yaml" },
    { "yml", "application/yaml" },
    { "toml", "application/toml" },
    { "xml", "application/xml" },
    { "html", "text/html; charset=utf-8" },
    { "htm", "text/html; charset=utf-8" },
    { "css", "text/css; charset=utf-8" },
    { "js", "text/javascript; charset=utf-8" },
    { "mjs", "text/javascript; charset=utf-8" },
    { "svg", "image/svg+xml" },
    { "png", "image/png" },
    { "jpg", "image/jpeg" },
    { "jpeg", "image/jpeg" },
    { "gif", "image/gif" },
    { "webp", "image/webp" },
    { "avif", "image/avif" },
    { "heic", "image/heic" },
    { "bmp", "image/bmp" },
    { "ico", "image/vnd.microsoft.icon" },
    { "tif", "image/tiff" },
    { "tiff", "image/tiff" },
    { "pdf", "application/pdf" },
    { "zip", "application/zip" },
    { "gz", "application/gzip" },
    { "tgz", "application/gzip" },
    { "tar", "application/x-tar" },
    { "bz2", "application/x-bzip2" },
    { "xz", "application/x-xz" },
    { "zst", "application/zstd" },
    { "7z", "application/x-7z-compressed" },
    { "mp3", "audio/mpeg" },
    { "wav", "audio/wav" },
    { "ogg", "audio/ogg" },
    { "flac", "audio/flac" },
    { "m4a", "audio/mp4" },
    { "mp4", "video/mp4" },
    { "mov", "video/quicktime" },
    { "webm", "video/webm" },
    { "mkv", "video/x-matroska" },
    { "woff", "font/woff" },
    { "woff2", "font/woff2" },
    { "ttf", "font/ttf" },
    { "otf", "font/otf" },
    { "wasm", "application/wasm" },
    { "epub", "application/epub+zip" },
    { "docx", "application/"
              "vnd.openxmlformats-officedocument.wordprocessingml.document" },
    { "xlsx",
      "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet" },
    { "pptx",
      "application/"
      "vnd.openxmlformats-officedocument.presentationml.presentation" },
    { "sqlite", "application/vnd.sqlite3" },
    { "db", "application/vnd.sqlite3" },
  };
  std::string ext = fs::path (path).extension ().string ();
  if (ext.size () < 2)
    {
      return {};
    }
  ext.erase (0, 1);
  for (char &c : ext)
    {
      c = static_cast<char> (std::tolower (static_cast<unsigned char> (c)));
    }
  for (const auto &[e, type] : TYPES)
    {
      if (ext == e)
        {
          return type;
        }
    }
  return {};
}

// The last part of a path as UTF-8, without blanks around it.
std::string
file_name (const std::string &path)
{
  const std::u8string u = fs::path (path).filename ().u8string ();
  std::string name (u.begin (), u.end ());
  const auto first = name.find_first_not_of (' ');
  return first == std::string::npos
             ? std::string ()
             : name.substr (first, name.find_last_not_of (' ') - first + 1);
}

// Whether the system takes a filename for an ordinary file. The name comes
// from whoever stored the object.
bool
usable_name (const std::string &name)
{
#ifdef _WIN32
  // Devices, streams (a:b) and names that Windows would change.
  if (name.find_first_of ("<>:\"|?*") != std::string::npos
      || name.back () == '.')
    {
      return false;
    }
  std::string stem = name.substr (0, name.find ('.'));
  while (!stem.empty () && stem.back () == ' ')
    {
      stem.pop_back ();
    }
  for (char &c : stem)
    {
      c = static_cast<char> (std::toupper (static_cast<unsigned char> (c)));
    }
  static const char *const DEVICES[]
      = { "CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$" };
  for (const char *device : DEVICES)
    {
      if (stem == device)
        {
          return false;
        }
    }
  // COM1 to COM9 and LPT1 to LPT9, also with a superscript digit.
  return !(stem.size () >= 4 && stem.size () <= 5
           && (stem.starts_with ("COM") || stem.starts_with ("LPT"))
           && std::isalpha (static_cast<unsigned char> (stem[3])) == 0);
#else
  return liteblob::validate_filename (name);
#endif
}

std::string
human_lines (const liteblob::object_info &info)
{
  std::string s = "id: " + info.id + "\n";
  s += "size: " + std::to_string (info.size) + "\n";
  s += "content-type: "
       + (info.content_type.empty () ? std::string ("application/octet-stream")
                                     : info.content_type)
       + "\n";
  if (!info.content_encoding.empty ())
    {
      s += "content-encoding: " + info.content_encoding + "\n";
    }
  if (!info.filename.empty ())
    {
      s += "filename: " + info.filename + "\n";
    }
  if (info.created_ms != 0)
    {
      s += "created: " + liteblob::format_time (info.created_ms) + "\n";
    }
  if (info.modified_ms != 0)
    {
      s += "modified: " + liteblob::format_time (info.modified_ms) + "\n";
    }
  if (!info.sha256.empty ())
    {
      s += "sha256: " + info.sha256 + "\n";
    }
  if (!info.version.empty ())
    {
      s += "version: " + info.version + "\n";
    }
  for (const auto &[name, value] : info.tags)
    {
      s += "tag." + name + ": " + value + "\n";
    }
  return s;
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Commands
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

int
run_put (const parsed &p)
{
  liteblob::client_write_options o;
  std::string error;
  if (!parse_tags (p.all ("tag"), o.tags, nullptr, error))
    {
      return usage_error (PUT, error);
    }
  if (p.has ("print-url") && p.has ("json"))
    {
      return usage_error (PUT, "--print-url and --json exclude each other");
    }
  const std::string id = p.get ("id");
  if (p.has ("create") && id.empty ())
    {
      return usage_error (PUT, "--create needs --id (a new id is always new)");
    }
  if (!id.empty () && !liteblob::validate_uuid (id))
    {
      return usage_error (PUT, "--id must be a UUID, not '" + id + "'");
    }
  const std::string path = p.args[0];
  o.content_type = p.get ("type", path == "-" ? "" : guess_type (path));
  o.content_encoding = p.get ("encoding");
  if (p.has ("filename"))
    {
      o.filename = p.get ("filename");
      if (!o.filename.empty () && !liteblob::validate_filename (o.filename))
        {
          return usage_error (
              PUT, liteblob::http_util::invalid_filename ().message);
        }
    }
  else if (path != "-")
    {
      // The object matters more than a name nobody asked for.
      o.filename = file_name (path);
      if (!liteblob::validate_filename (o.filename))
        {
          err ("liteblob: storing " + path + " without its filename: "
               + liteblob::http_util::invalid_filename ().message + "\n");
          o.filename.clear ();
        }
    }

  int code = 0;
  auto client = open_client (p, code);
  if (!client)
    {
      return code;
    }
  liteblob::client &c = *client;

  std::optional<std::uint64_t> size;
  std::ifstream file;
  binary_stdio ();
  if (path != "-")
    {
      std::error_code ec;
      size = fs::file_size (path, ec);
      if (ec)
        {
          return report ({ errc::not_found, path + ": " + ec.message () });
        }
      file.open (path, std::ios::binary);
      if (!file)
        {
          return report ({ errc::io, "cannot open " + path });
        }
    }
  // Piped data has no file name to tell its type, so its first bytes do;
  // not when they are encoded, since they would tell the encoding.
  std::string head;
  if (path == "-" && !p.has ("type") && o.content_encoding.empty ())
    {
      std::size_t have = 0;
      head.resize (liteblob::SNIFF_BYTES);
      while (have < head.size ())
        {
          const auto n = read_stdin (&head[have], head.size () - have);
          if (!n)
            {
              return report (n.err ());
            }
          if (*n == 0)
            {
              break;
            }
          have += *n;
        }
      head.resize (have);
      o.content_type = liteblob::sniff_content_type (head);
      if (o.content_type == "application/octet-stream")
        {
          o.content_type.clear (); // Not known: leave it to the server.
        }
    }
  std::size_t head_sent = 0;
  const liteblob::body_source source =
      [&file, &path, &head, &head_sent] (
          char *buffer, std::size_t capacity) -> liteblob::result<std::size_t>
    {
      if (head_sent < head.size ())
        {
          const std::size_t n = head.copy (buffer, capacity, head_sent);
          head_sent += n;
          return n;
        }
      if (path == "-")
        {
          return read_stdin (buffer, capacity);
        }
      file.read (buffer, static_cast<std::streamsize> (capacity));
      if (file.bad ())
        {
          return liteblob::fail (errc::io, "cannot read " + path);
        }
      return static_cast<std::size_t> (file.gcount ());
    };

  const auto mode = p.has ("create") ? liteblob::write_mode::create
                                     : liteblob::write_mode::replace;
  auto info = id.empty () ? c.create (source, size, o)
                          : c.put (id, source, size, o, mode);
  if (!info)
    {
      return report (info.err (), path);
    }
  if (!out ((p.has ("json")        ? liteblob::http_util::json_object (*info)
             : p.has ("print-url") ? c.url (info->id)
                                   : info->id)
            + "\n"))
    {
      // So that a script need not upload it again.
      err ("liteblob: the object is stored as " + info->id
           + ", but the output could not be written: " + out_error () + "\n");
      return EXIT_ERROR;
    }
  return EXIT_OK;
}

int
run_get (const parsed &p)
{
  const bool named = p.has ("remote-name");
  if (named && p.has ("output"))
    {
      return usage_error (GET,
                          "--remote-name and --output exclude each other");
    }
  int code = 0;
  auto client = open_client (p, code);
  if (!client)
    {
      return code;
    }
  liteblob::client &c = *client;
  auto down = c.get (p.args[0]);
  if (!down)
    {
      return report (down.err (), p.args[0]);
    }
  std::vector<char> buffer (256 * 1024);
  std::string output = p.get ("output");
  if (!named && (output.empty () || output == "-"))
    {
      binary_stdio ();
      for (;;)
        {
          auto n = down->read (buffer.data (), buffer.size ());
          if (!n)
            {
              return report (n.err (), p.args[0]);
            }
          if (*n == 0)
            {
              // Buffered output may fail only now.
              if (std::fflush (stdout) != 0 || std::ferror (stdout))
                {
                  return report ({ errc::io, "cannot write to stdout" });
                }
              return EXIT_OK;
            }
          if (std::fwrite (buffer.data (), 1, *n, stdout) != *n)
            {
              return report ({ errc::io, "cannot write to stdout" });
            }
        }
    }

  fs::path target (output);
  // With a name chosen by someone else, nothing is ever overwritten.
  const auto taken = [&target]
    {
      std::error_code ec;
      return fs::symlink_status (target, ec).type ()
             != fs::file_type::not_found;
    };
  if (named)
    {
      output = down->info ().filename;
      if (output.empty ())
        {
          return report (
              { errc::invalid, "the object has no filename; use --output" },
              p.args[0]);
        }
      if (!usable_name (output))
        {
          return report ({ errc::invalid, "the filename '" + output
                                              + "' cannot be used here; use "
                                                "--output" },
                         p.args[0]);
        }
      target = fs::path (std::u8string (output.begin (), output.end ()));
      if (taken ())
        {
          return report ({ errc::exists, output + " exists" }, p.args[0]);
        }
    }

  // Into a temporary file next to the output, renamed when complete. Its
  // name does not hold the other one, which may be as long as names get.
  const fs::path temp
      = target.parent_path ()
        / (".liteblob-" + std::to_string (std::random_device{}()));
  std::ofstream file (temp, std::ios::binary);
  if (!file)
    {
      return report ({ errc::io, "cannot write " + temp.string () });
    }
  const auto give_up = [&] (const liteblob::error &e)
    {
      file.close ();
      std::error_code ec;
      fs::remove (temp, ec);
      return report (e, p.args[0]);
    };
  for (;;)
    {
      auto n = down->read (buffer.data (), buffer.size ());
      if (!n)
        {
          return give_up (n.err ());
        }
      if (*n == 0)
        {
          break;
        }
      file.write (buffer.data (), static_cast<std::streamsize> (*n));
      if (!file)
        {
          return give_up ({ errc::io, "cannot write " + temp.string () });
        }
    }
  // Buffered writes may report their first error only on close.
  file.close ();
  if (!file)
    {
      return give_up ({ errc::io, "cannot write " + temp.string () });
    }
  if (named && taken ())
    {
      return give_up ({ errc::exists, output + " exists" });
    }
  std::error_code ec;
  fs::rename (temp, target, ec);
  if (ec)
    {
      return give_up (
          { errc::io, "cannot rename to " + output + ": " + ec.message () });
    }
  if (named)
    {
      out (output + "\n");
    }
  return EXIT_OK;
}

int
run_head (const parsed &p)
{
  int code = 0;
  auto client = open_client (p, code);
  if (!client)
    {
      return code;
    }
  liteblob::client &c = *client;
  auto info = c.head (p.args[0]);
  if (!info)
    {
      return report (info.err (), p.args[0]);
    }
  out (p.has ("json") ? liteblob::http_util::json_object (*info) + "\n"
                      : human_lines (*info));
  return EXIT_OK;
}

int
run_tag (const parsed &p)
{
  liteblob::tag_map set;
  std::vector<std::string> removals;
  std::string error;
  std::vector<std::string> items (p.args.begin () + 1, p.args.end ());
  if (!parse_tags (items, set, &removals, error))
    {
      return usage_error (TAG, error);
    }
  int code = 0;
  auto client = open_client (p, code);
  if (!client)
    {
      return code;
    }
  liteblob::client &c = *client;
  auto info = c.update_tags (p.args[0], set, removals);
  if (!info)
    {
      return report (info.err (), p.args[0]);
    }
  return EXIT_OK;
}

int
run_rm (const parsed &p)
{
  int code = 0;
  auto client = open_client (p, code);
  if (!client)
    {
      return code;
    }
  liteblob::client &c = *client;
  int worst = EXIT_OK;
  for (const auto &id : p.args)
    {
      auto r = c.remove (id);
      if (!r && !(p.has ("force") && r.code () == errc::not_found))
        {
          const int e = report (r.err (), id);
          worst = worst == EXIT_OK ? e : worst;
        }
    }
  return worst;
}

int
run_ls (const parsed &p)
{
  liteblob::list_query q;
  std::string error;
  if (!parse_tags (p.all ("tag"), q.tags, nullptr, error))
    {
      return usage_error (LS, error);
    }
  std::uint64_t limit = 0;
  if (p.has ("limit"))
    {
      unsigned long long n = 0;
      if (!parse_size (p.get ("limit"), n) || n == 0)
        {
          return usage_error (LS, "--limit needs a positive number");
        }
      limit = n;
      q.limit
          = static_cast<std::size_t> (std::min<unsigned long long> (n, 1000));
    }
  int code = 0;
  auto client = open_client (p, code);
  if (!client)
    {
      return code;
    }
  liteblob::client &c = *client;
  const bool json = p.has ("json");
  const bool lng = p.has ("long");
  std::uint64_t count = 0;
  auto r = c.list (
      q,
      [&] (const liteblob::object_info &info)
        {
          if (json)
            {
              out (liteblob::http_util::json_object (info) + "\n");
            }
          else if (lng)
            {
              std::string size = std::to_string (info.size);
              std::string line
                  = info.id + "  "
                    + std::string (size.size () < 12 ? 12 - size.size () : 0,
                                   ' ')
                    + size + "  " + liteblob::format_time (info.modified_ms)
                    + "  "
                    + (info.content_type.empty () ? "-" : info.content_type);
              for (const auto &[name, value] : info.tags)
                {
                  line += "  " + name + "=" + value;
                }
              out (line + "\n");
            }
          else
            {
              out (info.id + "\n");
            }
          return limit == 0 || ++count < limit;
        });
  if (!r)
    {
      return report (r.err ());
    }
  return EXIT_OK;
}

int
run_info (const parsed &p)
{
  int code = 0;
  auto client = open_client (p, code);
  if (!client)
    {
      return code;
    }
  liteblob::client &c = *client;
  auto info = c.info ();
  if (!info)
    {
      return report (info.err ());
    }
  std::string text = *info;
  if (text.empty () || text.back () != '\n')
    {
      text.push_back ('\n');
    }
  out (text);
  return EXIT_OK;
}

} // namespace

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Command table
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

const command PUT{
  "put",
  "<file|->",
  "Uploads a file (- for stdin) and prints its id.",
  "Without --id the server makes a new id (UUIDv7, sorted by time). The "
  "Content-Type comes from --type, or else the file name extension, for "
  "stdin the first bytes: text, images, archives and other common formats, "
  "never HTML or scripts. The file's name, without its path, is stored, "
  "too.\n\n"
  "  liteblob put photo.jpg -t kind=photo\n"
  "  make test 2>&1 | liteblob put - --print-url\n"
  "  tar cz dir | liteblob put - -t kind=backup\n"
  "  liteblob put --id 0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1 --create a.txt",
  client_options ({
      { "tag", 't', "NAME=VALUE", "Sets a tag; repeatable.", false },
      { "type", 0, "MIME", "Content-Type of the object.", false },
      { "encoding", 0, "ENC", "Content-Encoding of the object, e.g. gzip.",
        false },
      { "filename", 0, "NAME",
        "Filename of the object instead of the file's own; empty for none.",
        false },
      { "id", 0, "UUID", "Creates or replaces the object with this id.",
        false },
      { "create", 0, "", "With --id: fails (exit 4) if the object exists.",
        false },
      { "print-url", 0, "", "Prints the object's URL instead of the id.",
        false },
      { "json", 0, "", "Prints the metadata as JSON instead of the id.",
        false },
  }),
  run_put,
  1,
  1
};

const command GET{
  "get",
  "<id>",
  "Downloads an object to stdout or a file.",
  "With --output the object goes into a temporary file that is renamed "
  "once complete, so the file is never half written. With --remote-name "
  "it goes into the current directory under the filename it was stored "
  "with, which is printed; a file that is there already is left alone "
  "(exit 4).\n\n"
  "  liteblob get 0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1 -o photo.jpg\n"
  "  liteblob get 0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1 -O",
  client_options ({
      { "output", 'o', "FILE", "Writes to FILE instead of stdout.", false },
      { "remote-name", 'O', "", "Writes to a file with the stored filename.",
        false },
  }),
  run_get,
  1,
  1
};

const command HEAD{ "head",
                    "<id>",
                    "Shows an object's metadata.",
                    "",
                    client_options ({
                        { "json", 0, "", "Prints JSON.", false },
                    }),
                    run_head,
                    1,
                    1 };

const command TAG{
  "tag",
  "<id> <name=value|name=>...",
  "Sets tags (name=value) and removes them (name=); others stay.",
  "  liteblob tag 0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1 album=summer draft=",
  client_options ({}),
  run_tag,
  2,
  SIZE_MAX
};

const command RM{
  "rm",
  "<id>...",
  "Removes objects.",
  "",
  client_options ({
      { "force", 'f', "", "Ignores objects that do not exist.", false },
  }),
  run_rm,
  1,
  SIZE_MAX
};

const command LS{
  "ls",
  "",
  "Lists objects, oldest first.",
  "--json prints one JSON object per line.\n\n"
  "  liteblob ls -l -t album=summer\n"
  "  liteblob ls --json | jq -r 'select(.size > 1000000) | .id'",
  client_options ({
      { "long", 'l', "", "Prints id, size, modified, type and tags.", false },
      { "json", 0, "", "Prints the metadata as JSON lines.", false },
      { "tag", 't', "NAME=VALUE", "Only objects with this tag; repeatable.",
        false },
      { "limit", 'n', "N", "Stops after N objects.", false },
  }),
  run_ls,
  0,
  0
};

const command INFO{ "info",
                    "",
                    "Shows the server's version, plugin and limits.",
                    "",
                    client_options ({}),
                    run_info,
                    0,
                    0 };

} // namespace cli
