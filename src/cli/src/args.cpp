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

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include "args.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <optional>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace cli
{

namespace
{

const option HELP_OPTION{ "help", 'h', "", "Shows this help.", false };

const option *
find_long (const command &cmd, std::string_view name)
{
  if (name == HELP_OPTION.name)
    {
      return &HELP_OPTION;
    }
  for (const auto &o : cmd.options)
    {
      if (o.name == name)
        {
          return &o;
        }
    }
  return nullptr;
}

const option *
find_short (const command &cmd, char c)
{
  if (c == HELP_OPTION.short_name)
    {
      return &HELP_OPTION;
    }
  for (const auto &o : cmd.options)
    {
      if (o.short_name == c)
        {
          return &o;
        }
    }
  return nullptr;
}

// Wraps text at width, indenting continuation lines.
std::string
wrap (std::string_view text, std::size_t indent, std::size_t width = 79)
{
  std::string out;
  std::size_t col = indent;
  std::size_t pos = 0;
  bool first = true;
  while (pos < text.size ())
    {
      std::size_t end = text.find (' ', pos);
      if (end == std::string_view::npos)
        {
          end = text.size ();
        }
      const std::string_view word = text.substr (pos, end - pos);
      if (!first && col + 1 + word.size () > width)
        {
          out += "\n" + std::string (indent, ' ');
          col = indent;
        }
      else if (!first)
        {
          out += ' ';
          ++col;
        }
      out += word;
      col += word.size ();
      first = false;
      pos = end + 1;
    }
  return out;
}

} // namespace

std::string
parsed::get (const std::string &name, const std::string &fallback) const
{
  auto it = values.find (name);
  return it == values.end () || it->second.empty () ? fallback
                                                    : it->second.back ();
}

std::vector<std::string>
parsed::all (const std::string &name) const
{
  auto it = values.find (name);
  return it == values.end () ? std::vector<std::string>{} : it->second;
}

bool
parse (const command &cmd, const std::vector<std::string> &args, parsed &out,
       std::string &error)
{
  out = parsed{};
  out.cmd = &cmd;
  bool options_done = false;
  for (std::size_t i = 0; i < args.size (); ++i)
    {
      const std::string &a = args[i];
      if (options_done || a == "-" || a.size () < 2 || a[0] != '-')
        {
          out.args.push_back (a);
          continue;
        }
      if (a == "--")
        {
          options_done = true;
          continue;
        }
      const auto take_value
          = [&] (const option &o, std::optional<std::string> inline_value)
        {
          if (inline_value)
            {
              out.values[o.name].push_back (*inline_value);
              return true;
            }
          if (i + 1 >= args.size ())
            {
              error = "--" + o.name + " needs a value (" + o.value + ")";
              return false;
            }
          out.values[o.name].push_back (args[++i]);
          return true;
        };
      if (a[1] == '-')
        {
          const std::size_t eq = a.find ('=');
          const std::string name = a.substr (
              2, eq == std::string::npos ? std::string::npos : eq - 2);
          const option *o = find_long (cmd, name);
          if (o == nullptr)
            {
              error = "unknown option --" + name;
              return false;
            }
          if (o->value.empty ())
            {
              if (eq != std::string::npos)
                {
                  error = "--" + name + " takes no value";
                  return false;
                }
              out.values[o->name].push_back ("true");
            }
          else if (!take_value (*o, eq == std::string::npos
                                        ? std::nullopt
                                        : std::optional (a.substr (eq + 1))))
            {
              return false;
            }
          continue;
        }
      // Short options: -x, -xVALUE, or several flags at once (-lq).
      for (std::size_t k = 1; k < a.size (); ++k)
        {
          const option *o = find_short (cmd, a[k]);
          if (o == nullptr)
            {
              error = std::string ("unknown option -") + a[k];
              return false;
            }
          if (o->value.empty ())
            {
              out.values[o->name].push_back ("true");
              continue;
            }
          std::optional<std::string> rest;
          if (k + 1 < a.size ())
            {
              rest = a.substr (k + 1);
              if (!rest->empty () && rest->front () == '=')
                {
                  rest->erase (0, 1);
                }
            }
          if (!take_value (*o, rest))
            {
              return false;
            }
          break;
        }
    }
  if (out.has ("help"))
    {
      return true;
    }
  if (out.args.size () < cmd.min_args)
    {
      error = "missing " + (cmd.args.empty () ? "arguments" : cmd.args);
      return false;
    }
  if (out.args.size () > cmd.max_args)
    {
      error = "unexpected argument '" + out.args[cmd.max_args] + "'";
      return false;
    }
  return true;
}

std::string
help (const command &cmd)
{
  std::string text = "Usage: liteblob " + cmd.name;
  if (!cmd.options.empty ())
    {
      text += " [options]";
    }
  if (!cmd.args.empty ())
    {
      text += " " + cmd.args;
    }
  text += "\n\n" + wrap (cmd.summary, 0) + "\n";
  std::size_t pos = 0;
  while (pos < cmd.details.size ())
    {
      std::size_t end = cmd.details.find ("\n\n", pos);
      if (end == std::string::npos)
        {
          end = cmd.details.size ();
        }
      const std::string para = cmd.details.substr (pos, end - pos);
      // Lines starting with two spaces are examples: kept as they are.
      text
          += "\n" + (para.rfind ("  ", 0) == 0 ? para : wrap (para, 0)) + "\n";
      pos = end + 2;
    }

  std::vector<option> all = cmd.options;
  all.push_back (HELP_OPTION);
  std::vector<std::string> heads;
  std::size_t widest = 0;
  for (const auto &o : all)
    {
      std::string h = o.short_name ? std::string ("-") + o.short_name + ", "
                                   : std::string ("    ");
      h += "--" + o.name;
      if (!o.value.empty ())
        {
          h += " " + o.value;
        }
      widest = std::max (widest, h.size ());
      heads.push_back (std::move (h));
    }
  widest = std::min<std::size_t> (widest, 30);
  text += "\nOptions:\n";
  for (std::size_t i = 0; i < all.size (); ++i)
    {
      std::string line = "  " + heads[i];
      std::string help_text = all[i].help;
      if (all[i].setting)
        {
          std::string env = "LITEBLOB_" + all[i].name;
          for (char &c : env)
            {
              c = c == '-' ? '_'
                           : static_cast<char> (std::toupper (
                                 static_cast<unsigned char> (c)));
            }
          help_text += " [" + env + "]";
        }
      if (heads[i].size () > widest)
        {
          line += "\n" + std::string (widest + 4, ' ');
        }
      else
        {
          line += std::string (widest - heads[i].size () + 2, ' ');
        }
      line += wrap (help_text, widest + 4);
      text += line + "\n";
    }
  return text;
}

namespace
{
std::string failed_output;
} // namespace

bool
out (std::string_view text)
{
  errno = 0;
  if (std::fwrite (text.data (), 1, text.size (), stdout) == text.size ()
      && std::fflush (stdout) == 0)
    {
      return true;
    }
  if (failed_output.empty ())
    {
      failed_output = errno != 0 ? std::strerror (errno) : "write error";
    }
  return false;
}

std::string
out_error ()
{
  return failed_output;
}

void
err (std::string_view text)
{
  std::fwrite (text.data (), 1, text.size (), stderr);
  std::fflush (stderr);
}

} // namespace cli
