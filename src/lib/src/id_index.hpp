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

#ifndef LITEBLOB_ID_INDEX_HPP_
#define LITEBLOB_ID_INDEX_HPP_

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <vector>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Types
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

// The sorted ids of the last whole listing, kept for a while so that paging
// through a store does not list it again for every page.
//
// Changes made through the store are noted, with a running number, and
// applied when a page is read. A listing remembers the number it started at:
// changes after it may or may not be in what it found, so they are applied on
// top. Changes by anyone else show with the next listing.
class id_index
{
public:
  // An id as its 16 bytes, which sort like the text.
  using key = std::array<unsigned char, 16>;
  using clock = std::chrono::steady_clock;

  // Ids stay good for this many times what listing them took, so listing
  // again costs little next to it, but never longer than KEEP_MAX.
  static constexpr int KEEP_FACTOR = 20;
  static constexpr std::chrono::seconds KEEP_MAX{ 60 };

  // Changes kept before the ids are dropped instead.
  static constexpr std::size_t CHANGES_MAX = 100000;

  // A listing in progress.
  class listing
  {
  public:
    explicit listing (id_index &index)
        : _index (index), _began (clock::now ()), _start (index.begin ())
    {
    }
    ~listing ()
    {
      if (!_done)
        {
          _index.end (_start);
        }
    }
    listing (const listing &) = delete;
    listing &operator= (const listing &) = delete;

    // Takes a valid id, in any order.
    void
    add (std::string_view id)
    {
      _ids.push_back (pack (id));
    }
    void
    sort ()
    {
      std::sort (_ids.begin (), _ids.end ());
      _ids.erase (std::unique (_ids.begin (), _ids.end ()), _ids.end ());
    }
    std::size_t
    size () const
    {
      return _ids.size ();
    }
    std::vector<std::string>
    page (std::string_view after, std::size_t max) const
    {
      std::vector<std::string> out;
      for (auto it = first_after (_ids, after);
           it != _ids.end () && out.size () < max; ++it)
        {
          out.push_back (unpack (*it));
        }
      return out;
    }

    // Leaves the ids in the index; the last call.
    void
    keep ()
    {
      _done = true;
      _index.install (_start, _began, std::move (_ids));
    }

  private:
    id_index &_index;
    clock::time_point _began;
    std::uint64_t _start;
    std::vector<key> _ids;
    bool _done = false;
  };

  id_index () = default;
  id_index (const id_index &) = delete;
  id_index &operator= (const id_index &) = delete;

  // An object was created or removed. Called with its lock held, so that
  // the changes of one object come in order.
  void
  note (std::string_view id, bool exists)
  {
    std::lock_guard<std::mutex> lock (_mutex);
    expire_locked ();
    if (!_have && _listings.empty ())
      {
        return;
      }
    _changes[pack (id)] = { ++_seq, exists };
    if (_changes.size () > CHANGES_MAX)
      {
        forget_locked ();
      }
  }

  // Something may have changed, nobody knows what: list again.
  void
  forget ()
  {
    std::lock_guard<std::mutex> lock (_mutex);
    forget_locked ();
  }

  // Reads up to max ids greater than after; false when there are no ids, or
  // only old ones.
  bool
  page (std::string_view after, std::size_t max, std::vector<std::string> &out)
  {
    std::lock_guard<std::mutex> lock (_mutex);
    expire_locked ();
    if (!_have)
      {
        return false;
      }
    auto it = first_after (_ids, after);
    auto change = _changes.upper_bound (after);
    while (out.size () < max
           && (it != _ids.end () || change != _changes.end ()))
      {
        if (change == _changes.end ()
            || (it != _ids.end () && *it < change->first))
          {
            out.push_back (unpack (*it++));
            continue;
          }
        if (it != _ids.end () && *it == change->first)
          {
            ++it;
          }
        if (change->second.exists)
          {
            out.push_back (unpack (change->first));
          }
        ++change;
      }
    return true;
  }

private:
  struct change
  {
    std::uint64_t seq;
    bool exists;
  };

  // Orders ids, also against any text.
  struct less
  {
    using is_transparent = void;
    bool
    operator() (const key &a, const key &b) const
    {
      return a < b;
    }
    bool
    operator() (std::string_view a, const key &b) const
    {
      return a < unpack (b);
    }
  };

  static key
  pack (std::string_view id)
  {
    key out{};
    std::size_t digit = 0;
    for (const char c : id)
      {
        if (c != '-' && digit < 32)
          {
            const int v = c <= '9' ? c - '0' : c - 'a' + 10;
            out[digit / 2] = static_cast<unsigned char> (
                out[digit / 2] | (digit % 2 == 0 ? v << 4 : v));
            ++digit;
          }
      }
    return out;
  }

  static std::string
  unpack (const key &k)
  {
    static const char *hex = "0123456789abcdef";
    std::string out;
    out.reserve (36);
    for (std::size_t i = 0; i < k.size (); ++i)
      {
        if (i == 4 || i == 6 || i == 8 || i == 10)
          {
            out.push_back ('-');
          }
        out.push_back (hex[k[i] >> 4]);
        out.push_back (hex[k[i] & 0xf]);
      }
    return out;
  }

  static std::vector<key>::const_iterator
  first_after (const std::vector<key> &ids, std::string_view after)
  {
    return std::upper_bound (ids.begin (), ids.end (), after, less{});
  }

  std::uint64_t
  begin ()
  {
    std::lock_guard<std::mutex> lock (_mutex);
    _listings.insert (_seq);
    return _seq;
  }

  void
  end (std::uint64_t start)
  {
    std::lock_guard<std::mutex> lock (_mutex);
    end_locked (start);
  }

  void
  end_locked (std::uint64_t start)
  {
    _listings.erase (_listings.find (start));
    prune_locked ();
  }

  void
  install (std::uint64_t start, clock::time_point began, std::vector<key> ids)
  {
    std::lock_guard<std::mutex> lock (_mutex);
    // Not when changes since then were lost, or a later listing is there.
    if (start >= _lost && (!_have || start >= _start))
      {
        const clock::time_point now = clock::now ();
        _ids = std::move (ids);
        _have = true;
        _start = start;
        _expires = now
                   + std::min<clock::duration> (KEEP_FACTOR * (now - began),
                                                KEEP_MAX);
      }
    end_locked (start);
  }

  void
  expire_locked ()
  {
    if (_have && clock::now () >= _expires)
      {
        drop_locked ();
      }
  }

  void
  drop_locked ()
  {
    _have = false;
    std::vector<key> ().swap (_ids);
    prune_locked ();
  }

  void
  forget_locked ()
  {
    _lost = ++_seq;
    _changes.clear ();
    drop_locked ();
  }

  // Drops the changes that everything still in use has seen.
  void
  prune_locked ()
  {
    std::uint64_t seen = _have ? _start : _seq;
    if (!_listings.empty ())
      {
        seen = std::min (seen, *_listings.begin ());
      }
    std::erase_if (_changes,
                   [seen] (const auto &c) { return c.second.seq <= seen; });
  }

  std::mutex _mutex;
  std::vector<key> _ids;
  bool _have = false;
  std::uint64_t _start = 0; // Of the listing the ids are from.
  clock::time_point _expires;
  std::map<key, change, less> _changes;
  std::multiset<std::uint64_t> _listings; // Where those in progress started.
  std::uint64_t _seq = 0;
  std::uint64_t _lost = 0; // Changes up to here are not all noted.
};

} // namespace liteblob

#endif
