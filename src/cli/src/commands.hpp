/*
 * LiteBlob - Simple, streaming object storage.
 * Copyright (C) 2024-2026 Fabrika Charvat s.r.o.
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

#ifndef LITEBLOB_CLI_COMMANDS_HPP_
#define LITEBLOB_CLI_COMMANDS_HPP_

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <liteblob/client.hpp>
#include <liteblob/result.hpp>
#include <optional>
#include <string_view>
#include <vector>

#include "args.hpp"
#include "settings.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Declarations
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace cli
{

// Exit codes.
constexpr int EXIT_OK = 0;
constexpr int EXIT_ERROR = 1;
constexpr int EXIT_USAGE = 2;
constexpr int EXIT_NOT_FOUND = 3;
constexpr int EXIT_EXISTS = 4; // Also a failed precondition.

// The exit code for an error.
int exit_code (const liteblob::error &e);

// Prints "liteblob: <context>: <error>" and returns its exit code.
int report (const liteblob::error &e, std::string_view context = {});

// Prints a usage error of a command and returns EXIT_USAGE.
int usage_error (const command &cmd, std::string_view message);

// Options shared by the commands that talk to a server.
std::vector<option> client_options (std::vector<option> own);

// Opens a client from the client options; on failure prints why and
// sets the exit code.
std::optional<liteblob::client> open_client (const parsed &p, int &code);

// The logo with version, copyright and license, line by line.
extern const std::vector<const char *> LOGO;

// The commands, in help order.
extern const command SERVE;
extern const command PUT;
extern const command GET;
extern const command HEAD;
extern const command TAG;
extern const command RM;
extern const command LS;
extern const command INFO;
extern const command SYNC;
extern const command GC;
extern const command ADOPT;
extern const command BENCH;

} // namespace cli

#endif
