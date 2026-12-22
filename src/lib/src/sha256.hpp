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

#ifndef LITEBLOB_SHA256_HPP_
#define LITEBLOB_SHA256_HPP_

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Types
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

// Incremental SHA-256 (FIPS 180-4), fed while an object streams in.
class sha256
{
public:
  sha256 ();

  // Adds bytes to the hash.
  void update (const void *data, std::size_t size);

  // Finishes the hash and returns it as 64 lowercase hex digits. The object
  // must not be updated afterwards.
  std::string hex_digest ();

  // The compression in use: "portable", "armv8" or "sha-ni", chosen once
  // from what the processor offers.
  static const char *implementation ();

  // Every compression this processor can run, the portable one first; for
  // tests, with use() to pick one (not thread-safe).
  static std::vector<const char *> implementations ();
  static bool use (const char *name);

private:
  std::array<std::uint32_t, 8> _state;
  std::array<std::uint8_t, 64> _buffer;
  std::size_t _buffered = 0;
  std::uint64_t _length = 0;
};

} // namespace liteblob

#endif
