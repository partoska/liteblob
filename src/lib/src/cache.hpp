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

#ifndef LITEBLOB_CACHE_HPP_
#define LITEBLOB_CACHE_HPP_

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <cstddef>
#include <cstdint>
#include <list>
#include <liteblob/store.hpp>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Types
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

// LRU cache of small objects: metadata and body, by id.
//
// Every invalidation bumps an epoch. A reader notes the epoch before it
// reads from storage and passes it to put(); put() drops the entry when any
// write happened in between, so a slow reader never caches stale data.
class object_cache
{
public:
  using body_ptr = std::shared_ptr<const std::string>;

  explicit object_cache (std::size_t max_size) : _max_size (max_size) {}

  object_cache (const object_cache &) = delete;
  object_cache &operator= (const object_cache &) = delete;

  bool
  enabled () const
  {
    return _max_size > 0;
  }
  std::size_t
  max_size () const
  {
    return _max_size;
  }

  // Largest body worth caching: an eighth of the cache, at most 1 MiB.
  std::size_t
  max_object () const
  {
    return std::min<std::size_t> (_max_size / 8, 1024 * 1024);
  }

  std::uint64_t
  epoch () const
  {
    std::lock_guard<std::mutex> lock (_mutex);
    return _epoch;
  }

  // What an entry costs against the budget: every string it holds plus the
  // bookkeeping of the list, the index and each tag, roughly.
  static std::size_t
  entry_cost (const std::string &id, const object_info &info,
              std::size_t body_size)
  {
    constexpr std::size_t ENTRY = 320; // List and index nodes, info, body.
    constexpr std::size_t TAG = 96;    // A tag node with two strings.
    std::size_t n = ENTRY + body_size + 2 * id.size () + info.id.size ()
                    + info.content_type.size () + info.content_encoding.size ()
                    + info.filename.size () + info.sha256.size ()
                    + info.version.size ();
    for (const auto &[name, value] : info.tags)
      {
        n += TAG + name.size () + value.size ();
      }
    return n;
  }

  bool
  get (const std::string &id, object_info &info, body_ptr &body)
  {
    std::shared_ptr<const object_info> meta;
    {
      std::lock_guard<std::mutex> lock (_mutex);
      auto it = _map.find (id);
      if (it == _map.end ())
        {
          return false;
        }
      _entries.splice (_entries.begin (), _entries, it->second);
      meta = it->second->info;
      body = it->second->body;
    }
    // Copied outside the lock: tags make it the larger part.
    info = *meta;
    return true;
  }

  void
  put (const std::string &id, const object_info &info, body_ptr body,
       std::uint64_t seen_epoch)
  {
    const std::size_t cost = entry_cost (id, info, body->size ());
    if (!enabled () || cost > _max_size)
      {
        return;
      }

    auto meta = std::make_shared<const object_info> (info);
    std::lock_guard<std::mutex> lock (_mutex);
    if (seen_epoch != _epoch)
      {
        return;
      }
    erase_locked (id);
    while (_size + cost > _max_size && !_entries.empty ())
      {
        _size -= _entries.back ().cost;
        _map.erase (_entries.back ().id);
        _entries.pop_back ();
      }
    _entries.push_front (
        entry{ id, std::move (meta), std::move (body), cost });
    _map[id] = _entries.begin ();
    _size += cost;
  }

  void
  invalidate (const std::string &id)
  {
    std::lock_guard<std::mutex> lock (_mutex);
    ++_epoch;
    erase_locked (id);
  }

  std::size_t
  size () const
  {
    std::lock_guard<std::mutex> lock (_mutex);
    return _size;
  }

private:
  struct entry
  {
    std::string id;
    std::shared_ptr<const object_info> info;
    body_ptr body;
    std::size_t cost;
  };

  void
  erase_locked (const std::string &id)
  {
    auto it = _map.find (id);
    if (it != _map.end ())
      {
        _size -= it->second->cost;
        _entries.erase (it->second);
        _map.erase (it);
      }
  }

  std::list<entry> _entries;
  std::unordered_map<std::string, std::list<entry>::iterator> _map;
  std::size_t _max_size;
  std::size_t _size = 0;
  std::uint64_t _epoch = 0;
  mutable std::mutex _mutex;
};

} // namespace liteblob

#endif
