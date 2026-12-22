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

#include <cstdio>
#include <liteblob/log.hpp>
#include <string>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

log_sink
stdio_log (log_level min)
{
  return [min] (log_level level, std::string_view line)
    {
      if (level < min)
        {
          return;
        }
      std::string out;
      std::FILE *stream = stdout;
      if (level == log_level::warn)
        {
          out = "warn: ";
          stream = stderr;
        }
      else if (level == log_level::error)
        {
          out = "error: ";
          stream = stderr;
        }
      else if (level == log_level::debug)
        {
          out = "debug: ";
        }
      out.append (line);
      out.push_back ('\n');
      // C stdio locks the stream for each call: whole lines, never mixed.
      std::fwrite (out.data (), 1, out.size (), stream);
      std::fflush (stream);
    };
}

} // namespace liteblob
