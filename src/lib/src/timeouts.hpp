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

#ifndef LITEBLOB_TIMEOUTS_HPP_
#define LITEBLOB_TIMEOUTS_HPP_

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <chrono>
#include <cstddef>
#include <limits>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob::timeouts
{

// Longest wait of the server for a request and its header.
constexpr std::chrono::seconds IDLE{ 30 };

// Longest silence within a body: how long nothing at all arrives, or is
// accepted, not how long a body or a piece of it takes. A build that pipes
// its output into an upload may well be quiet for a while. Tests shorten it
// before they start a server.
inline std::chrono::milliseconds body = std::chrono::minutes (5);

// How long the server reads on after it has answered a request without
// reading all of it, so that the client gets the answer; see linger().
constexpr std::chrono::seconds LINGER{ 2 };

// Most bytes given to the system in one write. Windows finishes a write only
// when it has taken all of them, so that a large piece on a slow connection
// would pass for silence; other systems take what fits.
#ifdef _WIN32
constexpr std::size_t WRITE_MAX = 64 * 1024;
#else
constexpr std::size_t WRITE_MAX = std::numeric_limits<std::size_t>::max ();
#endif

} // namespace liteblob::timeouts

#endif
