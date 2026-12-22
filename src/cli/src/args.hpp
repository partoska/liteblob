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

#ifndef LITEBLOB_CLI_ARGS_HPP_
#define LITEBLOB_CLI_ARGS_HPP_

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

// Command line parsing: commands with options, --long, -s, --long=value,
// -svalue, combined short flags, and -- to end the options.

#include <map>
#include <string>
#include <string_view>
#include <vector>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Declarations
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace cli
{

struct option
{
  std::string name;     // Long name, without --.
  char short_name = 0;  // 0 when there is none.
  std::string value;    // Name of the value in help; empty for a flag.
  std::string help;     // One sentence.
  bool setting = false; // Also a setting: LITEBLOB_<NAME> and config key.
};

struct parsed;

struct command
{
  std::string name;    // e.g. "put" or "fs migrate".
  std::string args;    // Positional arguments in help, e.g. "<file|->".
  std::string summary; // One line for the command list.
  std::string details; // Paragraphs for the command's help.
  std::vector<option> options;
  int (*run) (const parsed &p) = nullptr;
  std::size_t min_args = 0;
  std::size_t max_args = 0; // SIZE_MAX for any number.
};

struct parsed
{
  const command *cmd = nullptr;
  std::map<std::string, std::vector<std::string>> values;
  std::vector<std::string> args;

  bool
  has (const std::string &name) const
  {
    return values.count (name) > 0;
  }

  // The last value of an option, or fallback.
  std::string get (const std::string &name,
                   const std::string &fallback = {}) const;

  // Every value of a repeatable option.
  std::vector<std::string> all (const std::string &name) const;
};

// Parses args (without the program and command names). False and a
// message on a usage error; --help sets the "help" value.
bool parse (const command &cmd, const std::vector<std::string> &args,
            parsed &out, std::string &error);

// The help text of a command.
std::string help (const command &cmd);

// Writes text to stdout or stderr at once.
// False when not all of it could be written; main() then makes the exit code
// an error, so only a command with more to say has to look.
bool out (std::string_view text);
// Why writing to stdout failed, or an empty string.
std::string out_error ();
void err (std::string_view text);

} // namespace cli

#endif
