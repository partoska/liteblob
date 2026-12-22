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

#ifndef LITEBLOB_UTIL_HPP_
#define LITEBLOB_UTIL_HPP_

/**
 * @file
 * Validation of ids and tags, and the build-time tag limits. Override a
 * limit with -D when building libliteblob; config can only lower them.
 */

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <cstddef>
#include <string_view>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Inline Implementations (Header-Only)
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

#ifndef LB_TAG_NAME_MAX
/** Longest accepted tag name, in characters. */
#define LB_TAG_NAME_MAX 64
#endif

#ifndef LB_TAG_VALUE_MAX
/** Longest accepted tag value, in characters. */
#define LB_TAG_VALUE_MAX 64
#endif

#ifndef LB_TAGS_MAX
/** Most tags one object may carry. */
#define LB_TAGS_MAX 32
#endif

#ifndef LB_FILENAME_MAX
/** Longest filename of an object in bytes; override with -D. */
#define LB_FILENAME_MAX 255
#endif

/**
 * @param uuid Text to check.
 * @return True for a lowercase, hyphenated UUID such as
 *         97d861e6-ac71-4e6e-8ff9-1fb4c4991540.
 */
constexpr bool
validate_uuid (std::string_view uuid)
{
  if (uuid.size () != 36)
    {
      return false;
    }

  for (std::size_t i = 0; i < uuid.size (); ++i)
    {
      const char c = uuid[i];
      if (i == 8 || i == 13 || i == 18 || i == 23)
        {
          if (c != '-')
            {
              return false;
            }
        }
      else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
        {
          return false;
        }
    }

  return true;
}

/**
 * @param name Text to check.
 * @return True for a filename that can be stored with an object: 1 to
 *         LB_FILENAME_MAX bytes of UTF-8 without control characters, / and
 *         \\, not starting or ending with a space, and neither . nor .. alone.
 */
constexpr bool
validate_filename (std::string_view name)
{
  if (name.empty () || name.size () > LB_FILENAME_MAX || name == "."
      || name == ".." || name.front () == ' ' || name.back () == ' ')
    {
      return false;
    }
  for (std::size_t i = 0; i < name.size ();)
    {
      const unsigned lead = static_cast<unsigned char> (name[i++]);
      if (lead < 0x80)
        {
          if (lead < 0x20 || lead == 0x7f || lead == '/' || lead == '\\')
            {
              return false;
            }
          continue;
        }
      const int more = lead >= 0xf0 ? 3 : lead >= 0xe0 ? 2 : 1;
      if (lead < 0xc2 || lead > 0xf4)
        {
          return false;
        }
      unsigned code = lead & (0x3fu >> more);
      for (int n = 0; n < more; ++n, ++i)
        {
          if (i == name.size ()
              || (static_cast<unsigned char> (name[i]) & 0xc0) != 0x80)
            {
              return false;
            }
          code = code << 6 | (static_cast<unsigned char> (name[i]) & 0x3f);
        }
      // Control characters, overlong forms, surrogates, past Unicode.
      if (code < 0xa0 || (more == 2 && code < 0x800)
          || (more == 3 && code < 0x10000) || (code >= 0xd800 && code < 0xe000)
          || code > 0x10ffff)
        {
          return false;
        }
    }
  return true;
}

/**
 * @param name Text to check.
 * @param max  Most characters allowed.
 * @return True for 1 to max characters from [A-Za-z0-9_-], not starting
 *         with a hyphen.
 */
constexpr bool
validate_name (std::string_view name, std::size_t max = LB_TAG_NAME_MAX)
{
  if (name.empty () || name.size () > max || name.front () == '-')
    {
      return false;
    }

  for (const char c : name)
    {
      if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9') || c == '_' || c == '-'))
        {
          return false;
        }
    }

  return true;
}

/**
 * @param name Text to check.
 * @return True for a tag name within LB_TAG_NAME_MAX.
 */
constexpr bool
validate_tag_name (std::string_view name)
{
  return validate_name (name, LB_TAG_NAME_MAX);
}

/**
 * @param value Text to check.
 * @return True for a tag value within LB_TAG_VALUE_MAX.
 */
constexpr bool
validate_tag_value (std::string_view value)
{
  return validate_name (value, LB_TAG_VALUE_MAX);
}

} // namespace liteblob

#endif
