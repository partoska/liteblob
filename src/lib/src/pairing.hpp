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

#ifndef LITEBLOB_PAIRING_HPP_
#define LITEBLOB_PAIRING_HPP_

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <liteblob/config.hpp>
#include <liteblob/result.hpp>
#include <string>

#include "backend.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Declarations
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

// A store has two locations, and its metadata says which bodies are in use:
// next to the metadata of another store, or of none, every body looks like
// one to clean up. So both locations carry a mark with the same random store
// id and what the location is for, and check_pair() compares them.

// Why the two locations are refused, for the user. can_adopt: whether
// 'liteblob adopt' would accept them.
std::string refusal (const std::string &store, const std::string &meta,
                     const std::string &why, bool can_adopt);

// Checks that cfg.store and cfg.meta belong together before a store is used:
// both must carry the marks of one store. Empty locations are marked; others
// without marks are refused, unless cfg.adopt (which accepts all but
// misplaced ones, and fails when the marks cannot be written) or
// cfg.read_only (nothing is written, so nothing is lost). The store id when
// both are marked now; empty for a plugin that keeps no marks, or a store
// that is only read.
result<std::string> check_pair (const backend &b, const config &cfg);

// Whether the two marks, empty for none, are those of one store.
bool is_pair (const std::string &store, const std::string &meta);

// Whether both still carry the marks of the store with that id. Where a
// volume has gone, there may be empty directories in its place.
result<void> recheck_pair (const backend &b, const config &cfg,
                           const std::string &id);

} // namespace liteblob

#endif
