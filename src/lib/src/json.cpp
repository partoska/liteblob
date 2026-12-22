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

#include "json.hpp"

#include <cctype>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Private
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob::json
{

namespace
{

constexpr int MAX_DEPTH = 64;

class parser
{
public:
  explicit parser (std::string_view text) : _s (text) {}

  bool
  run (value &out, std::string &error)
  {
    skip_space ();
    if (!parse_value (out, 0))
      {
        error = _error + " at offset " + std::to_string (_i);
        return false;
      }
    skip_space ();
    if (_i != _s.size ())
      {
        error = "unexpected text after the value at offset "
                + std::to_string (_i);
        return false;
      }
    return true;
  }

private:
  bool
  fail (const char *what)
  {
    _error = what;
    return false;
  }

  void
  skip_space ()
  {
    while (_i < _s.size ()
           && (_s[_i] == ' ' || _s[_i] == '\t' || _s[_i] == '\n'
               || _s[_i] == '\r'))
      {
        ++_i;
      }
  }

  bool
  literal (std::string_view word)
  {
    if (_s.substr (_i, word.size ()) != word)
      {
        return fail ("unknown literal");
      }
    _i += word.size ();
    return true;
  }

  bool
  parse_value (value &out, int depth)
  {
    if (depth > MAX_DEPTH)
      {
        return fail ("nested too deeply");
      }
    if (_i >= _s.size ())
      {
        return fail ("unexpected end");
      }
    switch (_s[_i])
      {
      case '{':
        return parse_object (out, depth);
      case '[':
        return parse_array (out, depth);
      case '"':
        out.type = value::kind::string;
        return parse_string (out.text);
      case 't':
        out.type = value::kind::boolean;
        out.boolean = true;
        return literal ("true");
      case 'f':
        out.type = value::kind::boolean;
        out.boolean = false;
        return literal ("false");
      case 'n':
        out.type = value::kind::null;
        return literal ("null");
      default:
        return parse_number (out);
      }
  }

  bool
  parse_object (value &out, int depth)
  {
    out.type = value::kind::object;
    ++_i;
    skip_space ();
    if (_i < _s.size () && _s[_i] == '}')
      {
        ++_i;
        return true;
      }
    for (;;)
      {
        skip_space ();
        if (_i >= _s.size () || _s[_i] != '"')
          {
            return fail ("expected a member name");
          }
        std::string key;
        if (!parse_string (key))
          {
            return false;
          }
        skip_space ();
        if (_i >= _s.size () || _s[_i] != ':')
          {
            return fail ("expected ':'");
          }
        ++_i;
        skip_space ();
        value v;
        if (!parse_value (v, depth + 1))
          {
            return false;
          }
        out.members.emplace_back (std::move (key), std::move (v));
        skip_space ();
        if (_i < _s.size () && _s[_i] == ',')
          {
            ++_i;
            continue;
          }
        if (_i < _s.size () && _s[_i] == '}')
          {
            ++_i;
            return true;
          }
        return fail ("expected ',' or '}'");
      }
  }

  bool
  parse_array (value &out, int depth)
  {
    out.type = value::kind::array;
    ++_i;
    skip_space ();
    if (_i < _s.size () && _s[_i] == ']')
      {
        ++_i;
        return true;
      }
    for (;;)
      {
        skip_space ();
        value v;
        if (!parse_value (v, depth + 1))
          {
            return false;
          }
        out.items.push_back (std::move (v));
        skip_space ();
        if (_i < _s.size () && _s[_i] == ',')
          {
            ++_i;
            continue;
          }
        if (_i < _s.size () && _s[_i] == ']')
          {
            ++_i;
            return true;
          }
        return fail ("expected ',' or ']'");
      }
  }

  bool
  parse_number (value &out)
  {
    const std::size_t start = _i;
    if (_i < _s.size () && _s[_i] == '-')
      {
        ++_i;
      }
    const auto digits = [&]
      {
        const std::size_t from = _i;
        while (_i < _s.size ()
               && std::isdigit (static_cast<unsigned char> (_s[_i])))
          {
            ++_i;
          }
        return _i > from;
      };
    if (!digits ())
      {
        return fail ("expected a value");
      }
    if (_i < _s.size () && _s[_i] == '.')
      {
        ++_i;
        if (!digits ())
          {
            return fail ("expected digits after '.'");
          }
      }
    if (_i < _s.size () && (_s[_i] == 'e' || _s[_i] == 'E'))
      {
        ++_i;
        if (_i < _s.size () && (_s[_i] == '+' || _s[_i] == '-'))
          {
            ++_i;
          }
        if (!digits ())
          {
            return fail ("expected an exponent");
          }
      }
    out.type = value::kind::number;
    out.text = std::string (_s.substr (start, _i - start));
    return true;
  }

  static void
  append_utf8 (std::string &out, std::uint32_t cp)
  {
    if (cp < 0x80)
      {
        out.push_back (static_cast<char> (cp));
      }
    else if (cp < 0x800)
      {
        out.push_back (static_cast<char> (0xC0 | (cp >> 6)));
        out.push_back (static_cast<char> (0x80 | (cp & 0x3F)));
      }
    else if (cp < 0x10000)
      {
        out.push_back (static_cast<char> (0xE0 | (cp >> 12)));
        out.push_back (static_cast<char> (0x80 | ((cp >> 6) & 0x3F)));
        out.push_back (static_cast<char> (0x80 | (cp & 0x3F)));
      }
    else
      {
        out.push_back (static_cast<char> (0xF0 | (cp >> 18)));
        out.push_back (static_cast<char> (0x80 | ((cp >> 12) & 0x3F)));
        out.push_back (static_cast<char> (0x80 | ((cp >> 6) & 0x3F)));
        out.push_back (static_cast<char> (0x80 | (cp & 0x3F)));
      }
  }

  bool
  hex4 (std::uint32_t &out)
  {
    if (_i + 4 > _s.size ())
      {
        return fail ("short \\u escape");
      }
    out = 0;
    for (int k = 0; k < 4; ++k)
      {
        const char c = _s[_i++];
        out <<= 4;
        if (c >= '0' && c <= '9')
          {
            out |= static_cast<std::uint32_t> (c - '0');
          }
        else if (c >= 'a' && c <= 'f')
          {
            out |= static_cast<std::uint32_t> (c - 'a' + 10);
          }
        else if (c >= 'A' && c <= 'F')
          {
            out |= static_cast<std::uint32_t> (c - 'A' + 10);
          }
        else
          {
            return fail ("bad \\u escape");
          }
      }
    return true;
  }

  bool
  parse_string (std::string &out)
  {
    ++_i; // The opening quote.
    out.clear ();
    while (_i < _s.size ())
      {
        const char c = _s[_i++];
        if (c == '"')
          {
            return true;
          }
        if (static_cast<unsigned char> (c) < 0x20)
          {
            return fail ("control character in a string");
          }
        if (c != '\\')
          {
            out.push_back (c);
            continue;
          }
        if (_i >= _s.size ())
          {
            break;
          }
        const char e = _s[_i++];
        switch (e)
          {
          case '"':
          case '\\':
          case '/':
            out.push_back (e);
            break;
          case 'b':
            out.push_back ('\b');
            break;
          case 'f':
            out.push_back ('\f');
            break;
          case 'n':
            out.push_back ('\n');
            break;
          case 'r':
            out.push_back ('\r');
            break;
          case 't':
            out.push_back ('\t');
            break;
          case 'u':
            {
              std::uint32_t cp = 0;
              if (!hex4 (cp))
                {
                  return false;
                }
              if (cp >= 0xD800 && cp <= 0xDBFF)
                {
                  std::uint32_t low = 0;
                  if (_s.substr (_i, 2) != "\\u")
                    {
                      return fail ("lone surrogate");
                    }
                  _i += 2;
                  if (!hex4 (low) || low < 0xDC00 || low > 0xDFFF)
                    {
                      return fail ("bad surrogate pair");
                    }
                  cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                }
              else if (cp >= 0xDC00 && cp <= 0xDFFF)
                {
                  return fail ("lone surrogate");
                }
              append_utf8 (out, cp);
              break;
            }
          default:
            return fail ("unknown escape");
          }
      }
    return fail ("unterminated string");
  }

  std::string_view _s;
  std::size_t _i = 0;
  std::string _error;
};

} // namespace

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Public
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

const value *
value::find (std::string_view key) const
{
  for (const auto &[k, v] : members)
    {
      if (k == key)
        {
          return &v;
        }
    }
  return nullptr;
}

bool
value::to_uint (std::uint64_t &out) const
{
  if (type != kind::number || text.empty () || text.size () > 20)
    {
      return false;
    }
  std::uint64_t n = 0;
  for (const char c : text)
    {
      if (c < '0' || c > '9')
        {
          return false;
        }
      const std::uint64_t d = static_cast<std::uint64_t> (c - '0');
      if (n > (UINT64_MAX - d) / 10)
        {
          return false;
        }
      n = n * 10 + d;
    }
  out = n;
  return true;
}

bool
parse (std::string_view text, value &out, std::string &error)
{
  out = value{};
  return parser (text).run (out, error);
}

} // namespace liteblob::json
