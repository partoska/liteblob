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

#include "http_util.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cstring>
#include <format>
#include <liteblob/util.hpp>
#include <optional>

#include "json.hpp"
#include "meta.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Private
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

constexpr const char *DAYS[]
    = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
constexpr const char *MONTHS[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                                   "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };

std::string_view
trim (std::string_view s)
{
  while (!s.empty () && (s.front () == ' ' || s.front () == '\t'))
    {
      s.remove_prefix (1);
    }
  while (!s.empty () && (s.back () == ' ' || s.back () == '\t'))
    {
      s.remove_suffix (1);
    }
  return s;
}

bool
parse_u64 (std::string_view s, std::uint64_t &out)
{
  if (s.empty ())
    {
      return false;
    }
  const char *end = s.data () + s.size ();
  auto [p, ec] = std::from_chars (s.data (), end, out);
  return ec == std::errc () && p == end;
}

bool
parse_int (std::string_view s, int &out)
{
  const char *end = s.data () + s.size ();
  auto [p, ec] = std::from_chars (s.data (), end, out);
  return ec == std::errc () && p == end && !s.empty ();
}

int
hex_value (char c)
{
  if (c >= '0' && c <= '9')
    {
      return c - '0';
    }
  if (c >= 'a' && c <= 'f')
    {
      return c - 'a' + 10;
    }
  if (c >= 'A' && c <= 'F')
    {
      return c - 'A' + 10;
    }
  return -1;
}

// A token of RFC 9110, such as the name of a parameter.
bool
is_token (std::string_view s)
{
  return !s.empty ()
         && std::all_of (
             s.begin (), s.end (),
             [] (char c)
               {
                 return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z')
                        || (c >= 'A' && c <= 'Z')
                        || (c != '\0'
                            && std::strchr ("!#$%&'*+-.^_`|~", c) != nullptr);
               });
}

// Compares ASCII words without regard to case.
bool
same_word (std::string_view a, std::string_view b)
{
  const auto low = [] (char c)
    { return c >= 'A' && c <= 'Z' ? static_cast<char> (c - 'A' + 'a') : c; };
  return std::equal (a.begin (), a.end (), b.begin (), b.end (),
                     [&] (char x, char y) { return low (x) == low (y); });
}

} // namespace

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob::http_util
{

std::string
format_date (std::int64_t ms)
{
  using namespace std::chrono;
  const sys_seconds tp
      = floor<seconds> (sys_time<milliseconds>{ milliseconds (ms) });
  const sys_days day = floor<days> (tp);
  const year_month_day ymd{ day };
  const hh_mm_ss<seconds> tod{ tp - day };
  const weekday wd{ day };

  return std::format ("{}, {:02} {} {:04} {:02}:{:02}:{:02} GMT",
                      DAYS[wd.c_encoding ()],
                      static_cast<unsigned> (ymd.day ()),
                      MONTHS[static_cast<unsigned> (ymd.month ()) - 1],
                      static_cast<int> (ymd.year ()), tod.hours ().count (),
                      tod.minutes ().count (), tod.seconds ().count ());
}

bool
parse_date (std::string_view t, std::int64_t &ms)
{
  // Sun, 06 Nov 1994 08:49:37 GMT
  if (t.size () != 29 || t.substr (3, 2) != ", " || t[7] != ' ' || t[11] != ' '
      || t[16] != ' ' || t[19] != ':' || t[22] != ':'
      || t.substr (25) != " GMT")
    {
      return false;
    }
  int d, y, h, mi, s;
  if (!parse_int (t.substr (5, 2), d) || !parse_int (t.substr (12, 4), y)
      || !parse_int (t.substr (17, 2), h) || !parse_int (t.substr (20, 2), mi)
      || !parse_int (t.substr (23, 2), s))
    {
      return false;
    }
  unsigned mo = 0;
  for (unsigned i = 0; i < 12; ++i)
    {
      if (t.substr (8, 3) == MONTHS[i])
        {
          mo = i + 1;
        }
    }
  using namespace std::chrono;
  const year_month_day ymd{ year (y), month (mo),
                            day (static_cast<unsigned> (d)) };
  if (mo == 0 || !ymd.ok () || h > 23 || mi > 59 || s > 60)
    {
      return false;
    }
  ms = (sys_days (ymd) + hours (h) + minutes (mi) + seconds (s))
           .time_since_epoch ()
           .count ()
       * 1000;
  return true;
}

range_status
parse_range (std::string_view header, std::uint64_t size, byte_range &range)
{
  header = trim (header);
  if (header.substr (0, 6) != "bytes=")
    {
      return range_status::none;
    }
  const std::string_view spec = trim (header.substr (6));
  if (spec.find (',') != std::string_view::npos)
    {
      return range_status::none;
    }
  const auto dash = spec.find ('-');
  if (dash == std::string_view::npos)
    {
      return range_status::none;
    }
  const std::string_view first = trim (spec.substr (0, dash));
  const std::string_view last = trim (spec.substr (dash + 1));

  std::uint64_t a = 0, b = 0;
  if (first.empty ())
    {
      // bytes=-N: the last N bytes.
      if (!parse_u64 (last, b))
        {
          return range_status::none;
        }
      if (b == 0 || size == 0)
        {
          return range_status::unsatisfiable;
        }
      range.length = std::min (b, size);
      range.offset = size - range.length;
      return range_status::ok;
    }

  if (!parse_u64 (first, a))
    {
      return range_status::none;
    }
  if (!last.empty ())
    {
      if (!parse_u64 (last, b) || b < a)
        {
          return range_status::none;
        }
    }
  if (a >= size)
    {
      return range_status::unsatisfiable;
    }
  const std::uint64_t end = last.empty () ? size - 1 : std::min (b, size - 1);
  range.offset = a;
  range.length = end - a + 1;
  return range_status::ok;
}

std::string
etag (const object_info &info)
{
  if (!info.version.empty ())
    {
      return "\"" + info.version + "\"";
    }
  if (!info.sha256.empty ())
    {
      return "\"" + info.sha256 + "\"";
    }
  // A plain body, of an earlier version. Every write through LiteBlob gives
  // the object a version, so size and time tell it from what replaces it.
  return std::format ("\"{:x}-{:x}\"", info.size,
                      static_cast<std::uint64_t> (info.modified_ms));
}

namespace
{

constexpr const char *BASE64
    = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr const char *HEX = "0123456789abcdef";

} // namespace

std::string
digest_field (std::string_view hex)
{
  std::string raw;
  for (std::size_t i = 0; i + 1 < hex.size (); i += 2)
    {
      raw.push_back (static_cast<char> (hex_value (hex[i]) * 16
                                        + hex_value (hex[i + 1])));
    }
  std::string out = "sha-256=:";
  std::size_t i = 0;
  for (; i + 2 < raw.size (); i += 3)
    {
      const unsigned v = static_cast<unsigned char> (raw[i]) << 16
                         | static_cast<unsigned char> (raw[i + 1]) << 8
                         | static_cast<unsigned char> (raw[i + 2]);
      out += BASE64[v >> 18];
      out += BASE64[(v >> 12) & 63];
      out += BASE64[(v >> 6) & 63];
      out += BASE64[v & 63];
    }
  if (i < raw.size ())
    {
      unsigned v = static_cast<unsigned char> (raw[i]) << 16;
      if (i + 1 < raw.size ())
        {
          v |= static_cast<unsigned char> (raw[i + 1]) << 8;
        }
      out += BASE64[v >> 18];
      out += BASE64[(v >> 12) & 63];
      out += i + 1 < raw.size () ? BASE64[(v >> 6) & 63] : '=';
      out += '=';
    }
  return out + ":";
}

bool
parse_digest_field (std::string_view field, std::string &hex)
{
  hex.clear ();
  // A dictionary of algorithm=:base64: members; only sha-256 counts.
  while (!field.empty ())
    {
      const std::size_t comma = field.find (',');
      std::string_view member = field.substr (0, comma);
      field = comma == std::string_view::npos ? std::string_view ()
                                              : field.substr (comma + 1);
      while (!member.empty ()
             && (member.front () == ' ' || member.front () == '\t'))
        {
          member.remove_prefix (1);
        }
      while (!member.empty ()
             && (member.back () == ' ' || member.back () == '\t'))
        {
          member.remove_suffix (1);
        }
      const std::size_t eq = member.find ('=');
      if (eq == std::string_view::npos)
        {
          continue;
        }
      std::string name (member.substr (0, eq));
      for (char &c : name)
        {
          c = static_cast<char> (
              std::tolower (static_cast<unsigned char> (c)));
        }
      if (name != "sha-256")
        {
          continue;
        }
      std::string_view v = member.substr (eq + 1);
      if (v.size () < 2 || v.front () != ':' || v.back () != ':')
        {
          return false;
        }
      v = v.substr (1, v.size () - 2);
      std::string raw;
      unsigned acc = 0;
      int bits = 0;
      for (const char c : v)
        {
          if (c == '=')
            {
              break;
            }
          const char *p = std::strchr (BASE64, c);
          if (p == nullptr || c == '\0')
            {
              return false;
            }
          acc = (acc << 6) | static_cast<unsigned> (p - BASE64);
          bits += 6;
          if (bits >= 8)
            {
              bits -= 8;
              raw.push_back (static_cast<char> ((acc >> bits) & 0xff));
            }
        }
      if (raw.size () != 32)
        {
          return false;
        }
      for (const char c : raw)
        {
          hex += HEX[static_cast<unsigned char> (c) >> 4];
          hex += HEX[static_cast<unsigned char> (c) & 15];
        }
      return true;
    }
  return true;
}

bool
etag_matches (std::string_view list, std::string_view tag, bool weak)
{
  auto opaque = [] (std::string_view t, bool &is_weak)
    {
      is_weak = t.substr (0, 2) == "W/";
      return is_weak ? t.substr (2) : t;
    };
  bool tag_weak = false;
  const std::string_view tag_value = opaque (tag, tag_weak);

  while (!list.empty ())
    {
      const auto comma = list.find (',');
      const std::string_view item = trim (list.substr (0, comma));
      list = comma == std::string_view::npos ? std::string_view ()
                                             : list.substr (comma + 1);
      if (item == "*")
        {
          return true;
        }
      bool item_weak = false;
      const std::string_view value = opaque (item, item_weak);
      if (value == tag_value && (weak || (!item_weak && !tag_weak)))
        {
          return true;
        }
    }
  return false;
}

bool
percent_decode (std::string_view in, std::string &out, bool plus)
{
  out.clear ();
  out.reserve (in.size ());
  for (std::size_t i = 0; i < in.size (); ++i)
    {
      if (in[i] == '%')
        {
          if (i + 2 >= in.size ())
            {
              return false;
            }
          const int hi = hex_value (in[i + 1]);
          const int lo = hex_value (in[i + 2]);
          if (hi < 0 || lo < 0)
            {
              return false;
            }
          out.push_back (static_cast<char> (hi * 16 + lo));
          i += 2;
        }
      else if (in[i] == '+' && plus)
        {
          out.push_back (' ');
        }
      else
        {
          out.push_back (in[i]);
        }
    }
  return true;
}

error
invalid_filename ()
{
  return fail (errc::invalid,
               "the filename is invalid: use 1 to "
                   + std::to_string (LB_FILENAME_MAX)
                   + " bytes of UTF-8 without control characters or a path, "
                     "not starting or ending with a space");
}

result<std::string>
parse_disposition (std::string_view field)
{
  const auto malformed = []
    { return fail (errc::invalid, "Content-Disposition is malformed"); };
  field = trim (field);
  if (field.empty ())
    {
      return std::string ();
    }

  // The type says how to show the object, which is not up to the sender.
  std::size_t end = field.find (';');
  if (!is_token (trim (field.substr (0, end))))
    {
      return malformed ();
    }
  std::optional<std::string> plain, extended;
  while (end != std::string_view::npos)
    {
      field = trim (field.substr (end + 1));
      if (field.empty ())
        {
          break;
        }
      const std::size_t eq = field.find ('=');
      const std::string_view name = trim (field.substr (0, eq));
      if (eq == std::string_view::npos || !is_token (name))
        {
          return malformed ();
        }
      field = trim (field.substr (eq + 1));

      std::string value;
      if (!field.empty () && field.front () == '"')
        {
          std::size_t i = 1;
          for (; i < field.size () && field[i] != '"'; ++i)
            {
              if (field[i] == '\\' && ++i == field.size ())
                {
                  break;
                }
              value.push_back (field[i]);
            }
          if (i >= field.size ())
            {
              return malformed (); // No closing quote.
            }
          field = trim (field.substr (i + 1));
          if (!field.empty () && field.front () != ';')
            {
              return malformed ();
            }
          end = field.empty () ? std::string_view::npos : 0;
        }
      else
        {
          // Without quotes only a token is allowed, but names with spaces
          // are sent like this, too, and it is clear what they mean.
          end = field.find (';');
          value = std::string (trim (field.substr (0, end)));
        }

      const bool ext = same_word (name, "filename*");
      if (!ext && !same_word (name, "filename"))
        {
          continue;
        }
      if (ext ? extended.has_value () : plain.has_value ())
        {
          return malformed ();
        }
      if (!ext)
        {
          plain = std::move (value);
          continue;
        }
      // RFC 8187: charset'language'text. Other charsets are left to filename.
      const std::size_t first = value.find ('\'');
      const std::size_t second
          = first == std::string::npos ? first : value.find ('\'', first + 1);
      std::string decoded;
      if (second == std::string::npos
          || !percent_decode (std::string_view (value).substr (second + 1),
                              decoded, false))
        {
          return malformed ();
        }
      if (same_word (std::string_view (value).substr (0, first), "utf-8"))
        {
          extended = std::move (decoded);
        }
    }

  const std::string full = extended ? *extended : plain.value_or ("");
  if (full.empty ())
    {
      return full;
    }
  std::string_view base = full;
  if (const auto slash = base.find_last_of ("/\\");
      slash != std::string_view::npos)
    {
      base = base.substr (slash + 1);
    }
  base = trim (base);
  if (!validate_filename (base))
    {
      return invalid_filename ();
    }
  return std::string (base);
}

std::string
disposition_field (std::string_view type, std::string_view filename)
{
  std::string ascii, encoded;
  bool plain = true;
  for (const char c : filename)
    {
      const unsigned char u = static_cast<unsigned char> (c);
      if (u >= 0x80 || c == '"' || c == '\\' || c == '%')
        {
          plain = false;
          if ((u & 0xc0) != 0x80) // One for each character.
            {
              ascii.push_back ('_');
            }
        }
      else
        {
          ascii.push_back (c);
        }
      if (std::isalnum (u) != 0
          || (u < 0x80 && std::strchr ("!#$&+-.^_`|~", c) != nullptr))
        {
          encoded.push_back (c);
        }
      else
        {
          encoded += std::format ("%{:02X}", static_cast<unsigned> (u));
        }
    }
  std::string out = std::string (type) + "; filename=\"" + ascii + "\"";
  if (!plain)
    {
      out += "; filename*=UTF-8''" + encoded;
    }
  return out;
}

std::vector<std::pair<std::string, std::string>>
parse_query (std::string_view query)
{
  std::vector<std::pair<std::string, std::string>> out;
  while (!query.empty ())
    {
      const auto amp = query.find ('&');
      const std::string_view item = query.substr (0, amp);
      query = amp == std::string_view::npos ? std::string_view ()
                                            : query.substr (amp + 1);
      if (item.empty ())
        {
          continue;
        }
      const auto eq = item.find ('=');
      std::string name, value;
      if (!percent_decode (item.substr (0, eq), name)
          || (eq != std::string_view::npos
              && !percent_decode (item.substr (eq + 1), value)))
        {
          continue;
        }
      out.emplace_back (std::move (name), std::move (value));
    }
  return out;
}

std::string
media_type (std::string_view content_type)
{
  content_type = trim (content_type.substr (0, content_type.find (';')));
  std::string out (content_type);
  for (char &c : out)
    {
      if (c >= 'A' && c <= 'Z')
        {
          c = static_cast<char> (c - 'A' + 'a');
        }
    }
  return out;
}

bool
constant_time_equal (std::string_view a, std::string_view b)
{
  if (a.size () != b.size ())
    {
      return false;
    }
  unsigned char diff = 0;
  for (std::size_t i = 0; i < a.size (); ++i)
    {
      diff |= static_cast<unsigned char> (a[i] ^ b[i]);
    }
  return diff == 0;
}

void
json_string (std::string &out, std::string_view text)
{
  static const char *hex = "0123456789abcdef";
  out.push_back ('"');
  for (const char c : text)
    {
      switch (c)
        {
        case '"':
          out += "\\\"";
          break;
        case '\\':
          out += "\\\\";
          break;
        case '\n':
          out += "\\n";
          break;
        case '\r':
          out += "\\r";
          break;
        case '\t':
          out += "\\t";
          break;
        default:
          if (static_cast<unsigned char> (c) < 0x20)
            {
              out += "\\u00";
              out.push_back (hex[(c >> 4) & 0xf]);
              out.push_back (hex[c & 0xf]);
            }
          else
            {
              out.push_back (c);
            }
        }
    }
  out.push_back ('"');
}

std::string
json_object (const object_info &info)
{
  std::string out = "{\"id\":";
  json_string (out, info.id);
  out += ",\"size\":" + std::to_string (info.size);
  out += ",\"content_type\":";
  json_string (out, info.content_type.empty () ? "application/octet-stream"
                                               : info.content_type);
  if (!info.content_encoding.empty ())
    {
      out += ",\"content_encoding\":";
      json_string (out, info.content_encoding);
    }
  if (!info.filename.empty ())
    {
      out += ",\"filename\":";
      json_string (out, info.filename);
    }
  // Unknown when the metadata came from headers (HEAD has no such header).
  if (info.created_ms != 0)
    {
      out += ",\"created\":";
      json_string (out, format_time (info.created_ms));
    }
  out += ",\"modified\":";
  json_string (out, format_time (info.modified_ms));
  if (!info.sha256.empty ())
    {
      out += ",\"sha256\":";
      json_string (out, info.sha256);
    }
  if (!info.version.empty ())
    {
      out += ",\"version\":";
      json_string (out, info.version);
    }
  out += ",\"tags\":{";
  bool first = true;
  for (const auto &[name, value] : info.tags)
    {
      if (!first)
        {
          out.push_back (',');
        }
      first = false;
      json_string (out, name);
      out.push_back (':');
      json_string (out, value);
    }
  out += "}}";
  return out;
}

bool
parse_object (std::string_view text, object_info &out)
{
  json::value v;
  std::string error;
  if (!json::parse (text, v, error) || !v.is (json::value::kind::object))
    {
      return false;
    }
  return object_from_json (v, out);
}

bool
object_from_json (const json::value &v, object_info &out)
{
  if (!v.is (json::value::kind::object))
    {
      return false;
    }
  out = object_info{};
  const auto str = [&] (const char *key, std::string &field)
    {
      const json::value *m = v.find (key);
      if (m != nullptr && m->is (json::value::kind::string))
        {
          field = m->text;
        }
    };
  str ("id", out.id);
  if (!validate_uuid (out.id))
    {
      return false;
    }
  if (const json::value *size = v.find ("size");
      size == nullptr || !size->to_uint (out.size))
    {
      return false;
    }
  str ("content_type", out.content_type);
  str ("content_encoding", out.content_encoding);
  str ("filename", out.filename);
  if (!validate_filename (out.filename))
    {
      out.filename.clear ();
    }
  str ("sha256", out.sha256);
  str ("version", out.version);
  std::string created, modified;
  str ("created", created);
  str ("modified", modified);
  if (!created.empty () && !parse_time (created, out.created_ms))
    {
      return false;
    }
  if (!modified.empty () && !parse_time (modified, out.modified_ms))
    {
      return false;
    }
  if (const json::value *tags = v.find ("tags");
      tags != nullptr && tags->is (json::value::kind::object))
    {
      for (const auto &[name, value] : tags->members)
        {
          if (value.is (json::value::kind::string))
            {
              out.tags[name] = value.text;
            }
        }
    }
  return true;
}

} // namespace liteblob::http_util
