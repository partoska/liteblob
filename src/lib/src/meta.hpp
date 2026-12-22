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

#ifndef LITEBLOB_META_HPP_
#define LITEBLOB_META_HPP_

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <cstdint>
#include <liteblob/store.hpp>
#include <string>
#include <string_view>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Declarations
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

// Version of the metadata format written by encode_meta().
constexpr int META_FORMAT = 2;

// Which stored body belongs to an object.
struct body_ref
{
  // The body's version; empty for the plain body of earlier versions.
  std::string version;
  // The object had a plain body, which may still be there: it must go
  // before the metadata does, or it would pass for an object of its own.
  bool plain_left = false;
};

// Metadata as INI text, parsed with bikini:
//
//   [meta]
//   format=2
//   size=184223
//   content_type=image/jpeg
//   content_encoding=gzip           (only when set)
//   filename=holiday.jpg            (only when set; UTF-8)
//   created=2026-12-20T10:15:30.123Z
//   modified=2026-12-20T10:15:30.123Z
//   sha256=9f86d0...                (only when computed)
//   version=4f1c2a9e0b7d3e65        (changes with every write)
//   body=4f1c2a9e0b7d3e65           (the version of the body in use, or
//                                    "plain" for one without a version)
//   plain_body=replaced             (only when a plain body was replaced)
//
//   [tags]
//   kind=photo
//
//   ; end
//
// The id is not stored; it is the object's name. Format 2 always has body
// and the last line, so that metadata that was cut short is recognised
// instead of passing for an object without tags or without a body.
std::string encode_meta (const object_info &info, const body_ref &body = {});

// Fills info from INI text; keeps the existing values of fields the text
// does not have, so 1.x files with only [tags] work. has_meta tells whether
// the text had a [meta] section. Tag names come back lowercase. Returns
// false and sets error for text that does not parse or has neither section,
// a [meta] section without a valid size, a missing or malformed body, text
// of format 2 without its last line, or a format newer than META_FORMAT,
// for which newer, when given, is set.
bool decode_meta (std::string_view text, object_info &info, bool &has_meta,
                  std::string &error, body_ref *body = nullptr,
                  bool *newer = nullptr);

// Whether text has a [meta] section of a format newer than META_FORMAT:
// written by a newer LiteBlob, so neither damaged nor to be replaced.
bool newer_meta_format (std::string_view text);

// Whether text is a version as written here: 16 lowercase hex digits.
bool is_version (std::string_view text);

// Milliseconds since the Unix epoch as UTC ISO 8601,
// e.g. 2026-12-20T10:15:30.123Z.
std::string format_time (std::int64_t ms);

// Parses what format_time() writes (also without milliseconds).
bool parse_time (std::string_view text, std::int64_t &ms);

// Current time in milliseconds since the Unix epoch.
std::int64_t now_ms ();

} // namespace liteblob

#endif
