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

#ifndef LITEBLOB_LOG_HPP_
#define LITEBLOB_LOG_HPP_

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <functional>
#include <string_view>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Types
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

/** How much a log line matters, least first. */
enum class log_level
{
  debug, /**< Details for developers; only builds with -DDEBUG_SLOW=1. */
  info,  /**< Startup, the access log of the server, plugin notes. */
  warn,  /**< Something unexpected that LiteBlob worked around. */
  error  /**< A failure: a request or a storage operation failed. */
};

/**
 * Receives the log lines of the library: set it in config::log. The library
 * itself never writes to stdout or stderr; without a sink it is silent.
 *
 * The sink is called from any thread, also concurrently, so it must be
 * thread-safe. A line has no trailing newline.
 *
 * @param level How much the line matters.
 * @param line  The message.
 */
using log_sink = std::function<void (log_level level, std::string_view line)>;

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Declarations
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/**
 * A ready-made sink for applications: info and debug lines go to stdout,
 * warnings and errors to stderr with a "warn: " or "error: " prefix. Each
 * line is written with one call, so lines from several threads never mix.
 *
 * @param min Lines less important than this are dropped.
 * @return The sink, to put into config::log.
 */
log_sink stdio_log (log_level min = log_level::info);

} // namespace liteblob

#endif
