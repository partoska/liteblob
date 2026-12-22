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
 * This file is part of the Plugin Interface: as an additional permission
 * under section 7 of the GNU AGPL, plugins that use it may be licensed
 * under terms of their choice; see LICENSE-EXCEPTION.txt.
 *
 * You can contact the author(s) via email at ask <at> partoska.com.
 */

#ifndef LITEBLOB_LBTEST_HPP_
#define LITEBLOB_LBTEST_HPP_

/**
 * @file
 * lbtest: a minimal, header-only test framework.
 *
 * @code
 * LB_TEST(adds_numbers) {
 *   LB_CHECK_EQ(1 + 1, 2);       // records a failure and goes on
 *   LB_REQUIRE(ptr != nullptr);  // records a failure and ends the test
 * }
 *
 * int main(int argc, char** argv) { return lbtest::run(argc, argv); }
 * @endcode
 *
 * Tests run in the order they are defined. Arguments select tests whose
 * names contain one of them; --list prints the names. The exit status is 0
 * when every selected test passed, 1 otherwise.
 */

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <exception>
#include <functional>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace lbtest
{

/**
 * Prints a whole line through C stdio, which locks per call: safe while
 * servers under test log from other threads.
 */
inline void
print (std::FILE *stream, const std::string &line)
{
  std::fwrite (line.data (), 1, line.size (), stream);
  std::fflush (stream);
}

/** @cond internal */
struct test_case
{
  std::string name;
  std::function<void ()> fn;
  const char *file;
  int line;
};

/** @endcond */

/** Thrown by LB_REQUIRE to end the current test. */
struct abort_test
{
};

/** @cond internal */
inline std::vector<test_case> &
registry ()
{
  static std::vector<test_case> tests;
  return tests;
}

inline int &
current_failures ()
{
  static int failures = 0;
  return failures;
}
/** @endcond */

/**
 * Adds a test at run time, e.g. one per configuration of a suite.
 *
 * @param name Name of the test, used by filters and in the output.
 * @param fn   The test; LB_CHECK and LB_REQUIRE work inside it.
 * @param file Source file reported for unexpected exceptions.
 * @param line Source line reported for unexpected exceptions.
 */
inline void
add (std::string name, std::function<void ()> fn, const char *file = "",
     int line = 0)
{
  registry ().push_back ({ std::move (name), std::move (fn), file, line });
}

/** @cond internal */
struct registrar
{
  registrar (const char *name, void (*fn) (), const char *file, int line)
  {
    add (name, fn, file, line);
  }
};

/** @endcond */

/**
 * @param value Any value.
 * @return The value as text when it can be streamed (strings quoted), a
 *         placeholder otherwise.
 */
template <class T>
std::string
describe (const T &value)
{
  if constexpr (requires (std::ostream &os, const T &v) { os << v; })
    {
      std::ostringstream os;
      if constexpr (std::is_convertible_v<T, std::string_view>)
        {
          os << '"' << value << '"';
        }
      else
        {
          os << value;
        }
      return os.str ();
    }
  else
    {
      return "(value)";
    }
}

/** @cond internal */
inline void
fail (const char *file, int line, const std::string &what, bool fatal)
{
  ++current_failures ();
  print (stderr, "  " + std::string (file) + ":" + std::to_string (line) + ": "
                     + what + "\n");
  if (fatal)
    {
      throw abort_test{};
    }
}

inline void
check (bool ok, const char *expr, const char *file, int line, bool fatal)
{
  if (!ok)
    {
      fail (file, line, std::string ("check failed: ") + expr, fatal);
    }
}

template <class A, class B>
void
check_eq (const A &a, const B &b, const char *ea, const char *eb,
          const char *file, int line, bool fatal)
{
  if (!(a == b))
    {
      fail (file, line,
            std::string ("expected ") + ea + " == " + eb + "\n    left:  "
                + describe (a) + "\n    right: " + describe (b),
            fatal);
    }
}

inline bool
selected (const std::string &name, const std::vector<std::string> &filters)
{
  if (filters.empty ())
    {
      return true;
    }
  for (const auto &f : filters)
    {
      if (name.find (f) != std::string::npos)
        {
          return true;
        }
    }
  return false;
}

/** @endcond */

/**
 * Runs the registered tests in order and prints PASS or FAIL for each.
 *
 * @param argc Argument count of main().
 * @param argv Arguments: filters (a test runs when its name contains one)
 *             or --list, which prints the names instead.
 * @return 0 when every selected test passed, 1 otherwise.
 */
inline int
run (int argc, char **argv)
{
  std::vector<std::string> filters;
  for (int i = 1; i < argc; ++i)
    {
      if (std::strcmp (argv[i], "--list") == 0)
        {
          for (const auto &t : registry ())
            {
              print (stdout, t.name + "\n");
            }
          return 0;
        }
      filters.emplace_back (argv[i]);
    }

  int passed = 0;
  int failed = 0;
  for (const auto &f : filters)
    {
      // A mistyped name must not pass for a test that has passed.
      if (std::none_of (registry ().begin (), registry ().end (),
                        [&f] (const auto &t)
                          { return selected (t.name, { f }); }))
        {
          ++failed;
          print (stdout, "FAIL  no test matches " + f + "\n");
        }
    }
  for (const auto &t : registry ())
    {
      if (!selected (t.name, filters))
        {
          continue;
        }

      current_failures () = 0;
      const auto start = std::chrono::steady_clock::now ();
      try
        {
          t.fn ();
        }
      catch (const abort_test &)
        {
        }
      catch (const std::exception &e)
        {
          fail (t.file, t.line,
                std::string ("unexpected exception: ") + e.what (), false);
        }
      catch (...)
        {
          fail (t.file, t.line, "unexpected exception", false);
        }
      const auto ms = std::chrono::duration_cast<std::chrono::milliseconds> (
                          std::chrono::steady_clock::now () - start)
                          .count ();

      const std::string timing = " (" + std::to_string (ms) + " ms)\n";
      if (current_failures () == 0)
        {
          ++passed;
          print (stdout, "PASS  " + t.name + timing);
        }
      else
        {
          ++failed;
          print (stdout, "FAIL  " + t.name + timing);
        }
    }

  print (stdout, "\n" + std::to_string (passed) + " passed, "
                     + std::to_string (failed) + " failed\n");
  return failed == 0 ? 0 : 1;
}

} // namespace lbtest

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Macros
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/** Defines and registers a test function called name. */
#define LB_TEST(name)                                                         \
  static void lbtest_##name ();                                               \
  static const ::lbtest::registrar lbtest_reg_##name (#name, lbtest_##name,   \
                                                      __FILE__, __LINE__);    \
  static void lbtest_##name ()

/** Records a failure when cond is false and goes on. */
#define LB_CHECK(cond)                                                        \
  ::lbtest::check (static_cast<bool> (cond), #cond, __FILE__, __LINE__, false)
/** Records a failure when cond is false and ends the test. */
#define LB_REQUIRE(cond)                                                      \
  ::lbtest::check (static_cast<bool> (cond), #cond, __FILE__, __LINE__, true)
/** Records a failure showing both values when a != b and goes on. */
#define LB_CHECK_EQ(a, b)                                                     \
  ::lbtest::check_eq ((a), (b), #a, #b, __FILE__, __LINE__, false)
/** Records a failure showing both values when a != b and ends the test. */
#define LB_REQUIRE_EQ(a, b)                                                   \
  ::lbtest::check_eq ((a), (b), #a, #b, __FILE__, __LINE__, true)

#endif
