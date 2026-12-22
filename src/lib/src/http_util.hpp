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

#ifndef LITEBLOB_HTTP_UTIL_HPP_
#define LITEBLOB_HTTP_UTIL_HPP_

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

// HTTP details that need no networking: dates, byte ranges, entity tags,
// query strings and JSON text. Kept apart from the server so they can be
// unit-tested.

#include <cstdint>
#include <liteblob/result.hpp>
#include <liteblob/store.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Declarations
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob::json
{
struct value;
}

namespace liteblob::http_util
{

// Milliseconds since the Unix epoch as an IMF-fixdate,
// e.g. "Sun, 06 Nov 1994 08:49:37 GMT".
std::string format_date (std::int64_t ms);

// Parses an IMF-fixdate; the obsolete formats are not accepted.
bool parse_date (std::string_view text, std::int64_t &ms);

// A byte range of an object.
struct byte_range
{
  std::uint64_t offset = 0;
  std::uint64_t length = 0;
};

enum class range_status
{
  none,         // No usable Range header: send the whole object.
  ok,           // Send range.
  unsatisfiable // Answer 416.
};

// Interprets a Range header for an object of size bytes. Only single
// "bytes=" ranges are honoured; several ranges or bad syntax mean the
// whole object, as RFC 9110 allows.
range_status parse_range (std::string_view header, std::uint64_t size,
                          byte_range &range);

// The entity tag of an object: its version in quotes, which changes with
// every write; for objects stored without one, the SHA-256 in quotes or a
// weak tag from size and modification time.
std::string etag (const object_info &info);

// What a damaged object matches in If-Match, in place of an ETag.
inline constexpr std::string_view DAMAGED_TAG = "\"damaged\"";

// A Repr-Digest / Content-Digest value for a hex SHA-256:
// sha-256=:<base64>:.
std::string digest_field (std::string_view sha256_hex);

// The hex SHA-256 in a Repr-Digest or Content-Digest value; empty when it
// has none. False when the sha-256 member is malformed.
bool parse_digest_field (std::string_view field, std::string &sha256_hex);

// True when a list of entity tags (If-Match, If-None-Match) contains tag or
// "*". Weak comparison ignores W/ prefixes; strong comparison never matches
// weak tags.
bool etag_matches (std::string_view list, std::string_view tag, bool weak);

// Splits a query string into decoded name/value pairs.
std::vector<std::pair<std::string, std::string>>
parse_query (std::string_view query);

// Decodes %XX escapes and, with plus, '+' as space; false on bad escapes.
bool percent_decode (std::string_view in, std::string &out, bool plus = true);

// The error for a filename that validate_filename() refuses.
error invalid_filename ();

// The filename in a Content-Disposition value (RFC 6266), of a request or a
// response: filename* before filename, without any path in front of it.
// Empty when there is none; errc::invalid when the value is malformed or the
// name cannot be stored.
result<std::string> parse_disposition (std::string_view field);

// A Content-Disposition value with a valid filename. Names that are not
// plain ASCII come twice: with _ for what is not, and as filename*.
std::string disposition_field (std::string_view type,
                               std::string_view filename);

// The media type without parameters, in lowercase: "text/html".
std::string media_type (std::string_view content_type);

// Compares in time that depends only on the lengths.
bool constant_time_equal (std::string_view a, std::string_view b);

// Appends text as a JSON string, with quotes.
void json_string (std::string &out, std::string_view text);

// Reads what json_object() writes, as text or as a parsed JSON value.
bool parse_object (std::string_view json, object_info &out);
bool object_from_json (const json::value &v, object_info &out);

// The metadata of an object as a JSON object.
std::string json_object (const object_info &info);

} // namespace liteblob::http_util

#endif
