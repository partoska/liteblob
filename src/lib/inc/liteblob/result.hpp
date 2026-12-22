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

#ifndef LITEBLOB_RESULT_HPP_
#define LITEBLOB_RESULT_HPP_

/**
 * @file
 * Results without exceptions: every operation of the store, the client and
 * the fs tools returns a result<T>, a value or an error.
 */

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Types
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

/** What went wrong; the server maps each to an HTTP status. */
enum class errc
{
  ok = 0,       /**< No error. */
  not_found,    /**< No such object (404). */
  exists,       /**< The object exists and must not (409). */
  invalid,      /**< Bad input: id, tag, option (400). */
  too_large,    /**< Over the object size limit (413). */
  precondition, /**< A precondition of the change does not hold (412). */
  denied,       /**< Not allowed, e.g. a missing or wrong token (401, 403). */
  io,           /**< Storage failure (500). */
  damaged,      /**< What the storage has of the object does not fit together:
                   its metadata is unreadable, or its body missing or of
                   another size (500). Unlike io, this is certain. */
  unsupported,  /**< The plugin cannot do this (501). */
  too_new,      /**< Stored by a newer LiteBlob, in a format this one does
                   not read; nothing changes or removes it (500). */
  internal      /**< Anything else (500). */
};

/**
 * @param code An error code.
 * @return Its short English name, e.g. "not found".
 */
constexpr const char *
to_string (errc code)
{
  switch (code)
    {
    case errc::ok:
      return "ok";
    case errc::not_found:
      return "not found";
    case errc::exists:
      return "already exists";
    case errc::invalid:
      return "invalid input";
    case errc::too_large:
      return "too large";
    case errc::precondition:
      return "precondition failed";
    case errc::denied:
      return "access denied";
    case errc::io:
      return "storage failure";
    case errc::damaged:
      return "damaged";
    case errc::unsupported:
      return "not supported";
    case errc::too_new:
      return "too new";
    case errc::internal:
      return "internal error";
    }
  return "unknown error";
}

/** An error code with a readable explanation. */
struct error
{
  errc code = errc::internal; /**< What went wrong. */
  std::string message;        /**< Details for people; may be empty. */

  /** @return The code's name and the message, e.g. "not found: no object
   * 0190...". */
  std::string
  what () const
  {
    return message.empty () ? to_string (code)
                            : std::string (to_string (code)) + ": " + message;
  }
};

/**
 * A value or an error.
 *
 * @code
 * liteblob::result<liteblob::object_info> r = st->head(id);
 * if (!r) {
 *   std::cerr << r.err().what() << '\n';
 *   return;
 * }
 * use(r->size);
 * @endcode
 *
 * @tparam T Type of the value.
 */
template <class T> class result
{
public:
  /** A successful result holding value. */
  result (T value) : _value (std::move (value)) {}
  /** A failed result; build one with fail(). */
  result (error e) : _error (std::move (e)) {}

  /** @return True on success. */
  explicit
  operator bool () const
  {
    return _value.has_value ();
  }
  /** @return True on success. */
  bool
  ok () const
  {
    return _value.has_value ();
  }

  /** @return The value; throws std::runtime_error with err().what() on
   * failure. */
  T &
  value () &
  {
    check ();
    return *_value;
  }
  /** @copydoc value() & */
  const T &
  value () const &
  {
    check ();
    return *_value;
  }
  /** @copydoc value() & */
  T &&
  value () &&
  {
    check ();
    return std::move (*_value);
  }

  /** Access to the value; throws like value(). */
  T *
  operator->()
  {
    return &value ();
  }
  /** Access to the value; throws like value(). */
  const T *
  operator->() const
  {
    return &value ();
  }
  /** The value; throws like value(). */
  T &
  operator* () &
  {
    return value ();
  }
  /** The value; throws like value(). */
  const T &
  operator* () const &
  {
    return value ();
  }

  /** @return The error; meaningful only on failure. */
  const error &
  err () const
  {
    return _error;
  }
  /** @return The error code, errc::ok on success. */
  errc
  code () const
  {
    return ok () ? errc::ok : _error.code;
  }

private:
  void
  check () const
  {
    if (!_value)
      {
        throw std::runtime_error (_error.what ());
      }
  }

  std::optional<T> _value;
  error _error;
};

/** Success or an error, without a value. */
template <> class result<void>
{
public:
  /** Success. */
  result () = default;
  /** A failure; build one with fail(). */
  result (error e) : _failed (true), _error (std::move (e)) {}

  /** @return True on success. */
  explicit
  operator bool () const
  {
    return !_failed;
  }
  /** @return True on success. */
  bool
  ok () const
  {
    return !_failed;
  }
  /** @return The error; meaningful only on failure. */
  const error &
  err () const
  {
    return _error;
  }
  /** @return The error code, errc::ok on success. */
  errc
  code () const
  {
    return _failed ? _error.code : errc::ok;
  }

  /** Throws std::runtime_error with err().what() on failure, like
   * result<T>::value(). */
  void
  value () const
  {
    if (_failed)
      {
        throw std::runtime_error (_error.what ());
      }
  }

private:
  bool _failed = false;
  error _error;
};

/**
 * Builds an error for a failed result.
 *
 * @code
 * return liteblob::fail(liteblob::errc::invalid, "bad tag 'x'");
 * @endcode
 *
 * @param code    What went wrong.
 * @param message Details for people.
 * @return The error, convertible to any result<T>.
 */
inline error
fail (errc code, std::string message = std::string ())
{
  return error{ code, std::move (message) };
}

} // namespace liteblob

#endif
