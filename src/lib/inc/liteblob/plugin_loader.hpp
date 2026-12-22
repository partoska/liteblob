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

#ifndef LITEBLOB_PLUGIN_LOADER_HPP_
#define LITEBLOB_PLUGIN_LOADER_HPP_

/**
 * @file
 * How plugin names map to library files.
 */

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <string>
#include <vector>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Declarations
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

/**
 * Turns a short plugin name into its library file name.
 *
 * @param name Short name such as "s3", or a path.
 * @return libs3-liteblob.so on Linux, libs3-liteblob.dylib on macOS,
 *         s3-liteblob.dll on Windows; a name with a path separator or a
 *         dot unchanged.
 */
std::string plugin_library_name (const std::string &name);

/** @return Names of the plugins compiled into libliteblob, e.g. "fs". */
std::vector<std::string> builtin_plugins ();

/**
 * Directories next to the running program where plugins are installed with
 * it: on Windows the program's own directory, elsewhere the lib directory
 * beside its bin directory, both as the program was started (through a
 * symbolic link, e.g. /opt/homebrew/bin/liteblob → /opt/homebrew/lib) and
 * with links resolved.
 *
 * @return Existing directories, without duplicates; empty when the
 *         program's path cannot be found.
 */
std::vector<std::string> program_plugin_dirs ();

/**
 * Splits a search path such as the value of LITEBLOB_PLUGIN_PATH.
 *
 * @param path Directories separated by ':' (';' on Windows).
 * @return The directories, empty ones left out.
 */
std::vector<std::string> split_plugin_path (const std::string &path);

} // namespace liteblob

#endif
