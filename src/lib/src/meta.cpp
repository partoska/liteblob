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

#include "meta.hpp"

#include <bikini.h>

#include <charconv>
#include <chrono>
#include <format>
#include <liteblob/util.hpp>
#include <memory>
#include <new>
#include <stdexcept>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Private
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

using ini_ptr = std::unique_ptr<BKIni, decltype (&bkDestroy)>;

// The last line of metadata, and the body of an object without versions.
constexpr std::string_view END_LINE = "; end";
constexpr std::string_view PLAIN = "plain";

// Whether text ends with END_LINE as a line of its own.
bool
is_complete (std::string_view text)
{
  while (!text.empty () && (text.back () == '\n' || text.back () == '\r'))
    {
      text.remove_suffix (1);
    }
  return text.ends_with (END_LINE) && text.size () > END_LINE.size ()
         && text[text.size () - END_LINE.size () - 1] == '\n';
}

ini_ptr
make_ini ()
{
  return ini_ptr (bkInit (BK_FNONE), &bkDestroy);
}

BKSize
append (BKVoid *user, const BKChar *data, BKSize size)
{
  static_cast<std::string *> (user)->append (data, size);
  return size;
}

bool
parse_uint (std::string_view text, std::uint64_t &out)
{
  const char *end = text.data () + text.size ();
  auto [p, ec] = std::from_chars (text.data (), end, out);
  return ec == std::errc () && p == end && !text.empty ();
}

bool
parse_digits (std::string_view text, std::size_t pos, std::size_t count,
              int &out)
{
  if (pos + count > text.size ())
    {
      return false;
    }
  out = 0;
  for (std::size_t i = pos; i < pos + count; ++i)
    {
      if (text[i] < '0' || text[i] > '9')
        {
          return false;
        }
      out = out * 10 + (text[i] - '0');
    }
  return true;
}

} // namespace

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

std::int64_t
now_ms ()
{
  using namespace std::chrono;
  return duration_cast<milliseconds> (system_clock::now ().time_since_epoch ())
      .count ();
}

std::string
format_time (std::int64_t ms)
{
  using namespace std::chrono;
  const sys_time<milliseconds> tp{ milliseconds (ms) };
  const sys_days day = floor<days> (tp);
  const year_month_day ymd{ day };
  const hh_mm_ss<milliseconds> tod{ tp - day };

  return std::format ("{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:03}Z",
                      static_cast<int> (ymd.year ()),
                      static_cast<unsigned> (ymd.month ()),
                      static_cast<unsigned> (ymd.day ()),
                      tod.hours ().count (), tod.minutes ().count (),
                      tod.seconds ().count (), tod.subseconds ().count ());
}

bool
parse_time (std::string_view text, std::int64_t &ms)
{
  // YYYY-MM-DDTHH:MM:SS[.mmm]Z
  int y, mo, d, h, mi, s, frac = 0;
  if (!parse_digits (text, 0, 4, y) || text.size () < 20 || text[4] != '-'
      || !parse_digits (text, 5, 2, mo) || text[7] != '-'
      || !parse_digits (text, 8, 2, d) || text[10] != 'T'
      || !parse_digits (text, 11, 2, h) || text[13] != ':'
      || !parse_digits (text, 14, 2, mi) || text[16] != ':'
      || !parse_digits (text, 17, 2, s))
    {
      return false;
    }

  std::size_t pos = 19;
  if (text[pos] == '.')
    {
      if (!parse_digits (text, pos + 1, 3, frac))
        {
          return false;
        }
      pos += 4;
    }
  if (pos + 1 != text.size () || text[pos] != 'Z')
    {
      return false;
    }

  using namespace std::chrono;
  const year_month_day ymd{ year (y), month (static_cast<unsigned> (mo)),
                            day (static_cast<unsigned> (d)) };
  if (!ymd.ok () || h > 23 || mi > 59 || s > 60)
    {
      return false;
    }
  const sys_time<milliseconds> tp = sys_days (ymd) + hours (h) + minutes (mi)
                                    + seconds (s) + milliseconds (frac);
  ms = tp.time_since_epoch ().count ();
  return true;
}

bool
is_version (std::string_view text)
{
  return text.size () == 16
         && text.find_first_not_of ("0123456789abcdef")
                == std::string_view::npos;
}

std::string
encode_meta (const object_info &info, const body_ref &body)
{
  ini_ptr ini = make_ini ();
  if (ini == nullptr)
    {
      throw std::bad_alloc ();
    }
  bkSetDelimiter (ini.get (), "=");

  auto set = [&] (const char *section, const std::string &key,
                  const std::string &value)
    {
      if (bkSet (ini.get (), section, key.c_str (), value.c_str ()) != BK_OK)
        {
          throw std::runtime_error (std::string ("cannot encode metadata: ")
                                    + bkError (ini.get ())->message);
        }
    };

  set ("meta", "format", std::to_string (META_FORMAT));
  set ("meta", "size", std::to_string (info.size));
  if (!info.content_type.empty ())
    {
      set ("meta", "content_type", info.content_type);
    }
  if (!info.content_encoding.empty ())
    {
      set ("meta", "content_encoding", info.content_encoding);
    }
  if (!info.filename.empty ())
    {
      set ("meta", "filename", info.filename);
    }
  set ("meta", "created", format_time (info.created_ms));
  set ("meta", "modified", format_time (info.modified_ms));
  if (!info.sha256.empty ())
    {
      set ("meta", "sha256", info.sha256);
    }
  if (!info.version.empty ())
    {
      set ("meta", "version", info.version);
    }
  set ("meta", "body",
       body.version.empty () ? std::string (PLAIN) : body.version);
  if (body.plain_left)
    {
      set ("meta", "plain_body", "replaced");
    }

  if (!info.tags.empty ())
    {
      bkSectionSet (ini.get (), "tags");
      for (const auto &[name, value] : info.tags)
        {
          set ("tags", name, value);
        }
    }

  std::string out;
  if (bkWrite (ini.get (), &append, &out) != BK_OK)
    {
      throw std::runtime_error ("cannot encode metadata");
    }
  if (!out.empty () && out.back () != '\n')
    {
      out += '\n';
    }
  out += END_LINE;
  out += '\n';
  return out;
}

bool
newer_meta_format (std::string_view text)
{
  // Line by line, up to the format in [meta]: a newer format may write
  // anything after it, in a syntax that does not parse here.
  const auto trim = [] (std::string_view s)
    {
      const auto b = s.find_first_not_of (" \t\r");
      const auto e = s.find_last_not_of (" \t\r");
      return b == std::string_view::npos ? std::string_view ()
                                         : s.substr (b, e - b + 1);
    };
  bool in_meta = false;
  while (!text.empty ())
    {
      const auto nl = text.find ('\n');
      const std::string_view line = trim (text.substr (0, nl));
      text = nl == std::string_view::npos ? std::string_view ()
                                          : text.substr (nl + 1);
      if (line.empty () || line[0] == ';' || line[0] == '#')
        {
          continue;
        }
      if (line[0] == '[')
        {
          if (in_meta)
            {
              return false; // [meta] without a format.
            }
          // As the INI reader takes it: blanks inside the brackets too.
          const auto close = line.rfind (']');
          in_meta = close != std::string_view::npos
                    && trim (line.substr (1, close - 1)) == "meta";
          continue;
        }
      const auto eq = line.find_first_of ("=:");
      if (in_meta && eq != std::string_view::npos
          && trim (line.substr (0, eq)) == "format")
        {
          std::uint64_t format = 0;
          return parse_uint (trim (line.substr (eq + 1)), format)
                 && format > META_FORMAT;
        }
    }
  return false;
}

bool
decode_meta (std::string_view text, object_info &info, bool &has_meta,
             std::string &error, body_ref *body, bool *newer)
{
  has_meta = false;
  ini_ptr ini = make_ini ();
  if (ini == nullptr)
    {
      error = "out of memory";
      return false;
    }

  const std::string copy (text);
  if (bkParse (ini.get (), copy.c_str ()) != BK_OK)
    {
      error = bkError (ini.get ())->message;
      return false;
    }

  const BKSection *meta = bkSectionFind (ini.get (), "meta");
  if (meta == nullptr && bkSectionFind (ini.get (), "tags") == nullptr)
    {
      error = "it has neither [meta] nor [tags]";
      return false;
    }
  if (meta != nullptr)
    {
      has_meta = true;
      auto get = [&] (const char *key) -> const char *
        { return bkSectionGet (meta, key); };
      std::uint64_t n;
      std::int64_t t;
      std::uint64_t format = 1;
      if (const char *v = get ("format");
          v != nullptr && (!parse_uint (v, format) || format > META_FORMAT))
        {
          error = "format " + std::string (v) + " is not known";
          if (newer != nullptr)
            {
              *newer = format > META_FORMAT;
            }
          return false;
        }
      if (format >= 2 && !is_complete (text))
        {
          error = "it is cut short";
          return false;
        }
      if (const char *v = get ("size"); v != nullptr && parse_uint (v, n))
        {
          info.size = n;
        }
      else
        {
          error = "[meta] has no valid size";
          return false;
        }
      if (const char *v = get ("content_type"))
        {
          info.content_type = v;
        }
      if (const char *v = get ("content_encoding"))
        {
          info.content_encoding = v;
        }
      // It ends up in a header, so one that somebody else wrote there and
      // that could not have been stored counts as none.
      if (const char *v = get ("filename");
          v != nullptr && validate_filename (v))
        {
          info.filename = v;
        }
      if (const char *v = get ("created"); v != nullptr && parse_time (v, t))
        {
          info.created_ms = t;
        }
      if (const char *v = get ("modified"); v != nullptr && parse_time (v, t))
        {
          info.modified_ms = t;
        }
      if (const char *v = get ("sha256"))
        {
          info.sha256 = v;
        }
      if (const char *v = get ("version"))
        {
          info.version = v;
        }
      if (const char *v = get ("body"); v != nullptr && v != PLAIN)
        {
          // It becomes part of a file name or a key.
          if (!is_version (v))
            {
              error = "[meta] has a malformed body version";
              return false;
            }
          if (body != nullptr)
            {
              body->version = v;
            }
        }
      else if (v == nullptr && format >= 2)
        {
          error = "[meta] does not name a body";
          return false;
        }
      if (body != nullptr)
        {
          body->plain_left = get ("plain_body") != nullptr;
        }
    }

  if (const BKSection *tags = bkSectionFind (ini.get (), "tags"))
    {
      info.tags.clear ();
      for (BKSize i = 0; i < bkKeyCount (tags); ++i)
        {
          // Names ignore case; older files may have uppercase letters.
          std::string name = bkKeyAt (tags, i);
          for (char &c : name)
            {
              if (c >= 'A' && c <= 'Z')
                {
                  c = static_cast<char> (c - 'A' + 'a');
                }
            }
          info.tags[name] = bkValueAt (tags, i);
        }
    }

  return true;
}

} // namespace liteblob
