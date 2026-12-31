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

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <liteblob/version.hpp>
#include <string>
#include <vector>

#include "commands.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

using cli::command;

const std::vector<std::pair<const char *, std::vector<const command *>>> GROUPS
    = {
        { "Server", { &cli::SERVE } },
        { "Objects",
          { &cli::PUT, &cli::GET, &cli::HEAD, &cli::TAG, &cli::RM, &cli::LS,
            &cli::INFO } },
        { "Maintenance", { &cli::SYNC, &cli::GC, &cli::ADOPT, &cli::BENCH } },
      };

std::string
general_help ()
{
  std::string text;
  for (const char *line : cli::LOGO)
    {
      text += std::string (line) + "\n";
    }
  text += "Simple, streaming object storage.\n\n"
          "Usage: liteblob <command> [options] [arguments]\n";
  for (const auto &[group, cmds] : GROUPS)
    {
      text += std::string ("\n") + group + ":\n";
      for (const command *c : cmds)
        {
          std::string name = "  " + c->name;
          name.resize (15, ' ');
          text += name + c->summary + "\n";
        }
    }
  text += "\nliteblob without a command, or with options only, runs serve.\n"
          "Run 'liteblob <command> --help' for its options. Settings come "
          "from\n"
          "options, then LITEBLOB_<OPTION> variables, then the config file\n"
          "(--config or LITEBLOB_CONFIG).\n\n"
          "Exit codes: 0 ok, 1 error, 2 usage, 3 not found, 4 exists or "
          "changed.\n";
  return text;
}

const command *
find (const std::string &name)
{
  for (const auto &[group, cmds] : GROUPS)
    {
      for (const command *c : cmds)
        {
          if (c->name == name)
            {
              return c;
            }
        }
    }
  return nullptr;
}

int
run (const command &cmd, const std::vector<std::string> &args)
{
  cli::parsed p;
  std::string error;
  if (!cli::parse (cmd, args, p, error))
    {
      return cli::usage_error (cmd, error);
    }
  if (p.has ("help"))
    {
      cli::out (cli::help (cmd));
      return cli::EXIT_OK;
    }
  return cmd.run (p);
}

int
dispatch (const std::vector<std::string> &args)
{
  if (args.empty ())
    {
      return run (cli::SERVE, args);
    }
  const std::string first = args.front ();
  if (first == "--help" || first == "-h" || first == "help")
    {
      if (first == "help" && args.size () > 1)
        {
          if (const command *c = find (args[1]))
            {
              cli::out (cli::help (*c));
              return cli::EXIT_OK;
            }
          cli::err ("liteblob: no command '" + args[1] + "'\n");
          return cli::EXIT_USAGE;
        }
      cli::out (general_help ());
      return cli::EXIT_OK;
    }
  if (first == "--version" || first == "-V" || first == "version")
    {
      cli::out ("liteblob " LB_VERSION "\n");
      return cli::EXIT_OK;
    }
  if (first[0] == '-')
    {
      // LiteBlob 1.x style: liteblob --store ... runs the server.
      return run (cli::SERVE, args);
    }
  if (const command *c = find (first))
    {
      return run (*c, { args.begin () + 1, args.end () });
    }
  cli::err ("liteblob: no command '" + first
            + "'; run 'liteblob --help' for the list\n");
  return cli::EXIT_USAGE;
}

} // namespace

int
main (int argc, char *argv[])
{
  const int code = dispatch ({ argv + 1, argv + argc });
  if (code == cli::EXIT_OK && !cli::out_error ().empty ())
    {
      // Whoever reads the output has not got all of it.
      cli::err ("liteblob: cannot write the output: " + cli::out_error ()
                + "\n");
      return cli::EXIT_ERROR;
    }
  return code;
}
