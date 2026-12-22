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

// An in-memory storage plugin, built as a shared library and loaded with
// dlopen() by the tests: proof that the C ABI and the SDK work for plugins
// outside libliteblob, and the smallest complete example of a plugin.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <liteblob/plugin.hpp>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

using liteblob::sdk::bytes;
using liteblob::sdk::status;

struct body
{
  std::shared_ptr<const std::string> data;
  std::int64_t mtime_ms = 0;
};

struct metadata
{
  std::string blob;
  std::uint64_t revision = 0;
};

std::int64_t
now_ms ()
{
  using namespace std::chrono;
  return duration_cast<milliseconds> (system_clock::now ().time_since_epoch ())
      .count ();
}

class mem_backend;

class mem_writer : public liteblob::sdk::writer
{
public:
  mem_writer (mem_backend &b, std::string key) : _b (b), _key (std::move (key))
  {
  }

  status
  write (bytes data) override
  {
    _body.append (reinterpret_cast<const char *> (data.data ()), data.size ());
    return status::ok;
  }

  status commit () override;

private:
  mem_backend &_b;
  std::string _key;
  std::string _body;
};

class mem_reader : public liteblob::sdk::reader
{
public:
  mem_reader (std::shared_ptr<const std::string> body, std::uint64_t offset,
              std::size_t most)
      : _body (std::move (body)),
        _pos (std::min<std::uint64_t> (offset, _body->size ())), _most (most)
  {
  }

  status
  read (liteblob::sdk::mutable_bytes buffer, std::size_t &size) override
  {
    // Short reads are allowed; the option short_reads=N makes them.
    size = std::min<std::size_t> (
        { buffer.size (), _body->size () - _pos, _most });
    std::memcpy (buffer.data (), _body->data () + _pos, size);
    _pos += size;
    return status::ok;
  }

private:
  std::shared_ptr<const std::string> _body;
  std::size_t _pos;
  std::size_t _most;
};

class mem_backend : public liteblob::sdk::backend
{
public:
  mem_backend (const liteblob::sdk::host &host,
               const liteblob::sdk::config &cfg)
      : _host (host)
  {
    if (cfg.option ("fail", "") == "yes")
      {
        throw std::runtime_error ("asked to fail");
      }
    // Test options: short_reads=N reads at most N bytes at a time;
    // fail_meta=<id> fails reading that object's metadata; fail_put=<how>
    // makes every second put_meta() fail: "clean" stores nothing, "lost"
    // stores nothing and cannot tell, "late" stores and cannot tell, and
    // "race" lets another writer in first; fail_remove=yes fails to remove
    // bodies; list_delay=MS makes every whole listing take that long;
    // ordered=yes lists from any id on, ordered=wrong claims to; plain=<id>
    // starts with a plain body without metadata; unsized=yes tells no
    // sizes; fail_stat=<id> fails looking for that object's bodies;
    // cut=<text> keeps only the first byte of a body with that text.
    const std::string most = cfg.option ("short_reads", "");
    if (!most.empty ())
      {
        _most = static_cast<std::size_t> (std::stoul (most));
      }
    _fail_meta = cfg.option ("fail_meta", "");
    // revision=long|nul gives revisions the plugin interface cannot hold;
    // failed gives a long one together with an error.
    const std::string revision = cfg.option ("revision", "");
    _fail_revision = revision == "failed";
    if (revision == "long" || _fail_revision)
      {
        _revision_tail.assign (LB_REVISION_MAX, 'x');
      }
    else if (revision == "nul")
      {
        _revision_tail.assign (1, '\0');
      }
    _fail_put = cfg.option ("fail_put", "");
    _fail_remove = cfg.option ("fail_remove", "") == "yes";
    _delay = std::chrono::milliseconds (
        std::stol (std::string (cfg.option ("list_delay", "0"))));
    _ordered = cfg.option ("ordered", "no");
    _unsized = cfg.option ("unsized", "") == "yes";
    _log_reads = cfg.option ("log_reads", "") == "yes";
    _fail_stat = cfg.option ("fail_stat", "");
    _cut = cfg.option ("cut", "");
    if (const std::string id = cfg.option ("plain", ""); !id.empty ())
      {
        store (key_of (id, ""), "plain");
      }
    host.info ("memory store ready, mode " + std::to_string (cfg.mode));
  }

  // "<id>.<version>", or "<id>." for a plain body.
  static std::string
  key_of (std::string_view id, std::string_view version)
  {
    return std::string (id) + "." + std::string (version);
  }

  status
  open_writer (std::string_view id, std::string_view version,
               std::unique_ptr<liteblob::sdk::writer> &out) override
  {
    out = std::make_unique<mem_writer> (*this, key_of (id, version));
    return status::ok;
  }

  status
  open_reader (std::string_view id, std::string_view version,
               std::uint64_t offset,
               std::unique_ptr<liteblob::sdk::reader> &out) override
  {
    std::lock_guard<std::mutex> lock (_mutex);
    auto it = _bodies.find (key_of (id, version));
    if (it == _bodies.end ())
      {
        return status::not_found;
      }
    if (_log_reads)
      {
        _host.info ("opened body " + std::string (version));
      }
    out = std::make_unique<mem_reader> (it->second.data, offset, _most);
    return status::ok;
  }

  status
  stat (std::string_view id, std::string_view version,
        liteblob::sdk::stat_info &out) override
  {
    std::lock_guard<std::mutex> lock (_mutex);
    auto it = _bodies.find (key_of (id, version));
    if (it == _bodies.end ())
      {
        return status::not_found;
      }
    if (id == _fail_stat)
      {
        return status::io;
      }
    out.size = it->second.data->size ();
    if (_unsized)
      {
        out.size = LB_SIZE_UNKNOWN;
      }
    out.mtime_ms = it->second.mtime_ms;
    return status::ok;
  }

  status
  remove_body (std::string_view id, std::string_view version) override
  {
    if (_fail_remove)
      {
        return status::io;
      }
    std::lock_guard<std::mutex> lock (_mutex);
    return _bodies.erase (key_of (id, version)) > 0 ? status::ok
                                                    : status::not_found;
  }

  status
  read_meta (std::string_view id, std::string &meta,
             std::string &revision) override
  {
    std::lock_guard<std::mutex> lock (_mutex);
    auto it = _metas.find (id);
    if (it == _metas.end ())
      {
        return status::not_found;
      }
    if (id == _fail_meta)
      {
        return status::io;
      }
    meta = it->second.blob;
    revision = std::to_string (it->second.revision) + _revision_tail;
    return _fail_revision ? status::io : status::ok;
  }

  status
  put_meta (std::string_view id, bytes meta, lb_put_mode mode,
            std::string_view revision) override
  {
    std::lock_guard<std::mutex> lock (_mutex);
    const bool fail = !_fail_put.empty () && ++_puts % 2 == 0;
    if (fail && _fail_put == "clean")
      {
        return status::io;
      }
    if (fail && _fail_put == "lost")
      {
        return status::uncertain;
      }
    if (fail && _fail_put == "race")
      {
        if (auto it = _metas.find (id); it != _metas.end ())
          {
            it->second.revision = ++_revisions;
          }
      }
    auto it = _metas.find (id);
    if (mode == LB_PUT_CREATE && it != _metas.end ())
      {
        return status::exists;
      }
    if (!revision.empty ()
        && (it == _metas.end ()
            || std::to_string (it->second.revision) != revision))
      {
        return status::conflict;
      }
    metadata &m = _metas[std::string (id)];
    m.blob.assign (reinterpret_cast<const char *> (meta.data ()),
                   meta.size ());
    m.revision = ++_revisions;
    return fail && _fail_put == "late" ? status::uncertain : status::ok;
  }

  status
  remove_meta (std::string_view id, std::string_view revision) override
  {
    std::lock_guard<std::mutex> lock (_mutex);
    auto it = _metas.find (id);
    if (it == _metas.end ())
      {
        return status::not_found;
      }
    if (!revision.empty () && std::to_string (it->second.revision) != revision)
      {
        return status::conflict;
      }
    _metas.erase (it);
    return status::ok;
  }

  // In descending order: a listing may come in any.
  status
  list (const std::function<bool (std::string_view)> &fn) override
  {
    _host.info ("whole listing"); // Counted by the tests.
    std::vector<std::string> ids = ids_after ("");
    std::this_thread::sleep_for (_delay);
    std::reverse (ids.begin (), ids.end ());
    return hand_out (ids, fn);
  }

  status
  list_after (std::string_view after,
              const std::function<bool (std::string_view)> &fn) override
  {
    if (_ordered == "no")
      {
        return status::unsupported;
      }
    std::vector<std::string> ids = ids_after (after);
    if (_ordered == "wrong")
      {
        std::reverse (ids.begin (), ids.end ());
      }
    return hand_out (ids, fn);
  }

  status
  read_store_id (lb_root root, std::string &id) override
  {
    std::lock_guard<std::mutex> lock (_mutex);
    id = _store_ids[root];
    return id.empty () ? status::not_found : status::ok;
  }

  status
  write_store_id (lb_root root, std::string_view id, lb_put_mode mode) override
  {
    std::lock_guard<std::mutex> lock (_mutex);
    if (mode == LB_PUT_CREATE && !_store_ids[root].empty ())
      {
        return status::exists;
      }
    _host.info ("store id written");
    _store_ids[root] = std::string (id);
    return status::ok;
  }

  status
  list_bodies (const body_fn &fn) override
  {
    std::vector<std::pair<std::string, std::int64_t>> all;
    {
      std::lock_guard<std::mutex> lock (_mutex);
      for (const auto &[key, b] : _bodies)
        {
          all.emplace_back (key, b.mtime_ms);
        }
    }
    for (const auto &[key, mtime_ms] : all)
      {
        const std::string_view k = key;
        if (!fn (k.substr (0, 36), k.substr (37), mtime_ms))
          {
            break;
          }
      }
    return status::ok;
  }

  void
  store (const std::string &key, std::string data)
  {
    if (!_cut.empty () && data == _cut)
      {
        data.resize (1);
      }
    std::lock_guard<std::mutex> lock (_mutex);
    _bodies[key] = { std::make_shared<const std::string> (std::move (data)),
                     now_ms () };
  }

private:
  // Ids with metadata or a plain body, from after (included) on.
  std::vector<std::string>
  ids_after (std::string_view after)
  {
    std::lock_guard<std::mutex> lock (_mutex);
    std::vector<std::string> ids;
    for (auto it = _metas.lower_bound (after); it != _metas.end (); ++it)
      {
        ids.push_back (it->first);
      }
    for (auto it = _bodies.lower_bound (after); it != _bodies.end (); ++it)
      {
        if (it->first.size () == 37) // "<id>.", a plain one.
          {
            ids.push_back (it->first.substr (0, 36));
          }
      }
    std::sort (ids.begin (), ids.end ());
    ids.erase (std::unique (ids.begin (), ids.end ()), ids.end ());
    return ids;
  }

  static status
  hand_out (const std::vector<std::string> &ids,
            const std::function<bool (std::string_view)> &fn)
  {
    for (const auto &id : ids)
      {
        if (!fn (id))
          {
            break;
          }
      }
    return status::ok;
  }

  std::mutex _mutex;
  std::map<std::string, body, std::less<>> _bodies;
  std::map<std::string, metadata, std::less<>> _metas;
  std::string _store_ids[2];
  std::uint64_t _revisions = 0;
  std::uint64_t _puts = 0;
  std::size_t _most = SIZE_MAX;
  std::string _fail_meta;
  std::string _revision_tail;
  bool _fail_revision = false;
  std::string _fail_put;
  std::string _ordered;
  bool _unsized = false;
  bool _log_reads = false;
  std::string _fail_stat;
  std::string _cut;
  std::chrono::milliseconds _delay{ 0 };
  liteblob::sdk::host _host;
  bool _fail_remove = false;
};

status
mem_writer::commit ()
{
  _b.store (_key, std::move (_body));
  return status::ok;
}

} // namespace

#ifndef LITEBLOB_TEST_SHORT_TABLE
LITEBLOB_PLUGIN (mem_backend, "mem", "1.0.0")
#else
// As built before list_after was added: a shorter table, with nothing good
// behind its end.
LITEBLOB_PLUGIN_BUILTIN (mem_backend, full_entry, "mem", "1.0.0")

extern "C" LB_PLUGIN_EXPORT const lb_plugin_api *
liteblob_plugin_entry (std::uint32_t host_abi)
{
  static lb_plugin_api api = *full_entry (LB_PLUGIN_ABI);
  api.struct_size = offsetof (lb_plugin_api, list_after);
  api.list_after = [] (lb_instance *, const char *, lb_list_fn, void *)
    { return LB_INTERNAL; };
  return host_abi == LB_PLUGIN_ABI ? &api : nullptr;
}
#endif
