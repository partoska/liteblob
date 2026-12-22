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

#ifndef LITEBLOB_JSON_HPP_
#define LITEBLOB_JSON_HPP_

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

// A small JSON reader for what LiteBlob servers send: object metadata and
// listings. Numbers keep their text, so 64-bit sizes stay exact.

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Declarations
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob::json
{

struct value
{
  enum class kind
  {
    null,
    boolean,
    number,
    string,
    array,
    object
  };

  kind type = kind::null;
  bool boolean = false;
  std::string text; // A string, or the text of a number.
  std::vector<value> items;
  std::vector<std::pair<std::string, value>> members;

  bool
  is (kind k) const
  {
    return type == k;
  }

  // The member of an object, or nullptr.
  const value *find (std::string_view key) const;

  // A number that is a non-negative integer, or false.
  bool to_uint (std::uint64_t &out) const;
};

// Parses one JSON text; error says what is wrong otherwise.
bool parse (std::string_view text, value &out, std::string &error);

} // namespace liteblob::json

#endif
