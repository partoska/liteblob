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

#include "sniff.hpp"

#include <cstdint>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Private
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

bool
starts (std::string_view s, std::string_view prefix, std::size_t at = 0)
{
  return s.size () >= at + prefix.size ()
         && s.substr (at, prefix.size ()) == prefix;
}

// True for text without control characters other than tab, CR, LF, FF and
// ESC (logs with colours) that is valid UTF-8, allowing a sequence cut off at
// the end.
bool
is_text (std::string_view s)
{
  std::size_t i = 0;
  if (starts (s, "\xEF\xBB\xBF"))
    {
      i = 3;
    }
  while (i < s.size ())
    {
      const auto c = static_cast<std::uint8_t> (s[i]);
      if (c < 0x80)
        {
          if ((c < 0x20 && c != '\t' && c != '\n' && c != '\r' && c != '\f'
               && c != 0x1b)
              || c == 0x7f)
            {
              return false;
            }
          ++i;
          continue;
        }
      std::size_t len = 0;
      if ((c & 0xe0) == 0xc0 && c >= 0xc2)
        {
          len = 2;
        }
      else if ((c & 0xf0) == 0xe0)
        {
          len = 3;
        }
      else if ((c & 0xf8) == 0xf0 && c <= 0xf4)
        {
          len = 4;
        }
      else
        {
          return false;
        }
      for (std::size_t k = 1; k < len; ++k)
        {
          if (i + k >= s.size ())
            {
              return true; // Cut off by the sniffing window.
            }
          if ((static_cast<std::uint8_t> (s[i + k]) & 0xc0) != 0x80)
            {
              return false;
            }
        }
      i += len;
    }
  return true;
}

} // namespace

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

std::string
sniff_content_type (std::string_view h)
{
  using namespace std::string_view_literals;
  struct magic
  {
    std::string_view bytes;
    std::size_t at;
    const char *type;
  };
  static const magic MAGICS[] = {
    { "\x89PNG\r\n\x1a\n"sv, 0, "image/png" },
    { "\xFF\xD8\xFF"sv, 0, "image/jpeg" },
    { "GIF87a"sv, 0, "image/gif" },
    { "GIF89a"sv, 0, "image/gif" },
    { "II*\0"sv, 0, "image/tiff" },
    { "MM\0*"sv, 0, "image/tiff" },
    { "%PDF-"sv, 0, "application/pdf" },
    { "PK\x03\x04"sv, 0, "application/zip" },
    { "\x1f\x8b"sv, 0, "application/gzip" },
    { "BZh"sv, 0, "application/x-bzip2" },
    { "\xFD"
      "7zXZ\0"sv,
      0, "application/x-xz" },
    { "\x28\xB5\x2F\xFD"sv, 0, "application/zstd" },
    { "7z\xBC\xAF\x27\x1C"sv, 0, "application/x-7z-compressed" },
    { "Rar!\x1a\x07"sv, 0, "application/vnd.rar" },
    { "ustar"sv, 257, "application/x-tar" },
    { "ID3"sv, 0, "audio/mpeg" },
    { "OggS"sv, 0, "application/ogg" },
    { "fLaC"sv, 0, "audio/flac" },
    { "\x1A\x45\xDF\xA3"sv, 0, "video/webm" },
    { "wOFF"sv, 0, "font/woff" },
    { "wOF2"sv, 0, "font/woff2" },
    { "\0asm"sv, 0, "application/wasm" },
    { "SQLite format 3\0"sv, 0, "application/vnd.sqlite3" },
  };
  for (const auto &m : MAGICS)
    {
      if (starts (h, m.bytes, m.at))
        {
          return m.type;
        }
    }

  // "BM" alone is too common in text; the reserved header bytes are zero.
  if (starts (h, "BM") && h.size () >= 14 && h.substr (6, 4) == "\0\0\0\0"sv)
    {
      return "image/bmp";
    }

  if (starts (h, "RIFF") && h.size () >= 12)
    {
      const std::string_view kind = h.substr (8, 4);
      if (kind == "WEBP")
        {
          return "image/webp";
        }
      if (kind == "WAVE")
        {
          return "audio/wav";
        }
      if (kind == "AVI ")
        {
          return "video/x-msvideo";
        }
    }

  // ISO base media files: ....ftyp<brand>.
  if (starts (h, "ftyp", 4) && h.size () >= 12)
    {
      const std::string_view brand = h.substr (8, 4);
      if (brand == "avif" || brand == "avis")
        {
          return "image/avif";
        }
      if (brand == "heic" || brand == "heix" || brand == "mif1"
          || brand == "msf1")
        {
          return "image/heic";
        }
      if (brand == "qt  ")
        {
          return "video/quicktime";
        }
      if (brand == "M4A ")
        {
          return "audio/mp4";
        }
      return "video/mp4";
    }

  // MPEG audio frame sync without an ID3 tag.
  if (h.size () >= 2 && static_cast<std::uint8_t> (h[0]) == 0xFF
      && (static_cast<std::uint8_t> (h[1]) & 0xE0) == 0xE0)
    {
      return "audio/mpeg";
    }

  if (!h.empty () && is_text (h))
    {
      return "text/plain; charset=utf-8";
    }
  return "application/octet-stream";
}

} // namespace liteblob
