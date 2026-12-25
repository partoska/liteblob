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

#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <liteblob/store.hpp>
#include <liteblob/util.hpp>
#include <map>
#include <mutex>
#include <random>
#include <set>
#include <thread>

#include "backend.hpp"
#include "cache.hpp"
#include "http_util.hpp"
#include "id_index.hpp"
#include "logging.hpp"
#include "meta.hpp"
#include "pairing.hpp"
#include "sha256.hpp"
#include "sniff.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Private
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

namespace
{

// Longest accepted Content-Type or Content-Encoding value.
constexpr std::size_t MEDIA_MAX = 255;

bool
valid_media_value (std::string_view v)
{
  if (v.size () > MEDIA_MAX)
    {
      return false;
    }
  for (const char c : v)
    {
      if (c < 0x20 || c > 0x7e)
        {
          return false;
        }
    }
  return true;
}

error
invalid_id (std::string_view id)
{
  return fail (errc::invalid, "'" + std::string (id.substr (0, 64))
                                  + "' is not a lowercase, hyphenated UUID");
}

bool
is_sha256_hex (std::string_view v)
{
  return v.size () == 64
         && std::all_of (
             v.begin (), v.end (), [] (char c)
               { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

std::string
lowercase (std::string_view s)
{
  std::string out (s);
  for (char &c : out)
    {
      if (c >= 'A' && c <= 'Z')
        {
          c = static_cast<char> (c - 'A' + 'a');
        }
    }
  return out;
}

// Tag names ignore case: they are stored lowercase, and two names that
// differ only in case are an error.
result<tag_map>
lowercase_tags (const tag_map &tags)
{
  tag_map out;
  for (const auto &[name, value] : tags)
    {
      if (!out.emplace (lowercase (name), value).second)
        {
          return fail (errc::invalid, "tag '" + lowercase (name)
                                          + "' is given twice (tag names "
                                            "ignore case)");
        }
    }
  return out;
}

// A new version token: 64 random bits as 16 hex digits.
std::string
new_version ()
{
  thread_local std::mt19937_64 rng{ std::random_device{}() };
  static const char *hex = "0123456789abcdef";
  std::uint64_t v = rng ();
  std::string out (16, '0');
  for (char &c : out)
    {
      c = hex[v & 0xf];
      v >>= 4;
    }
  return out;
}

int
sink_append (void *user, const void *data, std::size_t size)
{
  static_cast<std::string *> (user)->append (static_cast<const char *> (data),
                                             size);
  return 0;
}

int
list_forward (void *user, const char *id)
{
  auto *fn
      = static_cast<const std::function<bool (std::string_view)> *> (user);
  return (*fn) (id) ? 0 : 1;
}

} // namespace

// What every store opened in this process on the same plugin and locations
// shares: one plugin instance, one cache and one set of locks, so that all
// of them see the same objects and preconditions hold across them.
struct store_core
{
  std::shared_ptr<backend> plugin;
  std::map<std::string, std::string> options;
  object_cache cache;
  id_index ids; // For paging, when the plugin cannot list in order.

  // Serialize commits, tag updates and deletes of the same object within
  // this process; striped by id.
  std::array<std::mutex, 64> locks;

  // The id both locations are marked with, empty without marks; see
  // pairing.hpp.
  std::string store_id;

  // Whether the plugin was opened only for reading.
  const bool read_only;

  // Whether no other process can change what is cached.
  const bool single_writer;

  store_core (std::shared_ptr<backend> b, const config &c)
      : plugin (std::move (b)), options (c.options), cache (c.cache),
        read_only (c.read_only),
        single_writer (plugin->api->single_writer (plugin->instance) != 0)
  {
  }

  // Bodies being written that no metadata names yet, as "<id>.<version>":
  // a sweep leaves them alone, however old it may remove others.
  void
  begin (const std::string &body)
  {
    std::lock_guard<std::mutex> lock (_pending_mutex);
    _pending.insert (body);
  }
  void
  end (const std::string &body)
  {
    std::lock_guard<std::mutex> lock (_pending_mutex);
    _pending.erase (body);
  }
  bool
  pending (const std::string &body)
  {
    std::lock_guard<std::mutex> lock (_pending_mutex);
    return _pending.contains (body);
  }

private:
  std::mutex _pending_mutex;
  std::set<std::string> _pending;
};

// What makes a store the same one: what backend::identify() says.
using core_key = std::vector<std::string>;

// The stores open in this process, and those being opened. Opening one may
// take long and calls the log sink, which may open another store itself: so
// it happens outside the mutex, and only opens of the same store wait.
struct core_registry
{
  std::mutex mutex;
  std::condition_variable changed;
  std::map<core_key, std::weak_ptr<store_core>> open;
  std::map<core_key, std::thread::id> opening; // By which thread.
  std::map<std::thread::id, core_key> waiting; // For which store.

  // Whether the opening of key cannot end before this thread goes on: the
  // thread that opens it is this one, or waits for a store that is.
  bool
  waits_for_me (core_key key) const
  {
    for (std::size_t i = 0; i <= waiting.size (); ++i)
      {
        const auto by = opening.find (key);
        if (by == opening.end ())
          {
            return false;
          }
        if (by->second == std::this_thread::get_id ())
          {
            return true;
          }
        const auto next = waiting.find (by->second);
        if (next == waiting.end ())
          {
            return false;
          }
        key = next->second;
      }
    return true;
  }
};

core_registry &
registry ()
{
  static core_registry r;
  return r;
}

// The core of a store that is open already, if it can be shared.
result<std::shared_ptr<store_core>>
share_core (std::shared_ptr<store_core> core, const config &cfg)
{
  if (core->options != cfg.options)
    {
      return fail (errc::invalid,
                   "the store " + cfg.store
                       + " is open in this process already, with other "
                         "plugin options");
    }
  if (core->read_only && !cfg.read_only)
    {
      return fail (errc::invalid, "the store " + cfg.store
                                      + " is open in this process already, "
                                        "only for reading");
    }
  if (cfg.adopt && core->store_id.empty ())
    {
      return fail (errc::unsupported,
                   "the store " + cfg.store
                       + " is open in this process already, and its plugin "
                         "keeps no store ids");
    }
  return core;
}

result<std::shared_ptr<store_core>>
make_core (const config &cfg)
{
  auto b = backend::open (cfg);
  if (!b)
    {
      return b.err ();
    }
  // Before anything is read or removed: is this one store?
  auto id = check_pair (**b, cfg);
  if (!id)
    {
      return id.err ();
    }
  auto core = std::make_shared<store_core> (std::move (*b), cfg);
  core->store_id = *id;
  return core;
}

result<std::shared_ptr<store_core>>
open_core (const config &given)
{
  config cfg = given;
  if (cfg.adopt && cfg.read_only)
    {
      return fail (errc::invalid, "a store that is only read cannot be "
                                  "adopted");
    }
  const core_key key = backend::identify (cfg);
  if (cfg.store == cfg.meta)
    {
      return fail (errc::invalid, "store and meta are both " + cfg.store
                                      + ": give the metadata a location of "
                                        "its own");
    }

  core_registry &reg = registry ();
  const std::thread::id me = std::this_thread::get_id ();
  {
    std::unique_lock<std::mutex> lock (reg.mutex);
    for (;;)
      {
        if (auto it = reg.open.find (key); it != reg.open.end ())
          {
            if (auto core = it->second.lock ())
              {
                return share_core (std::move (core), cfg);
              }
          }
        if (!reg.opening.contains (key))
          {
            break;
          }
        if (reg.waits_for_me (key))
          {
            return fail (errc::invalid,
                         "the store " + cfg.store
                             + " is still being opened, and that waits for "
                               "this call (from a log sink?)");
          }
        reg.waiting[me] = key;
        reg.changed.wait (lock);
        reg.waiting.erase (me);
      }
    reg.opening[key] = me;
  }

  struct finish
  {
    core_registry &reg;
    const core_key &key;
    std::shared_ptr<store_core> core = nullptr;
    ~finish ()
    {
      {
        std::lock_guard<std::mutex> lock (reg.mutex);
        reg.opening.erase (key);
        std::erase_if (reg.open,
                       [] (const auto &e) { return e.second.expired (); });
        if (core != nullptr)
          {
            reg.open[key] = core;
          }
      }
      reg.changed.notify_all ();
    }
  } at_the_end{ reg, key };

  auto core = make_core (cfg);
  if (core)
    {
      at_the_end.core = *core;
    }
  return core;
}

// An object as found in the storage.
struct record
{
  object_info info;
  body_ref body;
  bool exists = false;   // The object is there.
  bool has_blob = false; // Metadata is there.
  bool bodyless = false; // Metadata is there, but not the body it names.
  std::string damage;    // Why the object cannot be used, if so.
  std::string revision;  // Of the metadata, when the plugin has one.
};

// How often a change starts over because another process was quicker.
constexpr int CONFLICTS_MAX = 10;

// Whether put_meta() may have stored the blob in spite of the error.
bool
is_uncertain (lb_status s)
{
  return s == LB_UNCERTAIN || s == LB_INTERNAL;
}

// State shared by a store and its uploads and downloads, so that they stay
// usable while the store object goes away.
struct shared_state
{
  config cfg;
  std::shared_ptr<store_core> core;
  std::shared_ptr<backend> plugin;
  object_cache &cache;

  shared_state (const config &c, std::shared_ptr<store_core> k)
      : cfg (c), core (std::move (k)), plugin (core->plugin),
        cache (core->cache)
  {
  }

  std::mutex &
  lock_for (std::string_view id)
  {
    return core
        ->locks[std::hash<std::string_view>{}(id) % core->locks.size ()];
  }

  result<void>
  validate_tags (const tag_map &tags) const
  {
    const std::size_t count_max
        = std::min<std::size_t> (cfg.tags_max, LB_TAGS_MAX);
    const std::size_t name_max
        = std::min<std::size_t> (cfg.tag_name_max, LB_TAG_NAME_MAX);
    const std::size_t value_max
        = std::min<std::size_t> (cfg.tag_value_max, LB_TAG_VALUE_MAX);

    if (tags.size () > count_max)
      {
        return fail (errc::invalid,
                     std::to_string (tags.size ()) + " tags given, at most "
                         + std::to_string (count_max) + " allowed");
      }
    for (const auto &[name, value] : tags)
      {
        if (!validate_name (name, name_max))
          {
            return fail (
                errc::invalid,
                "tag name '" + name.substr (0, 80) + "' is invalid: use 1 to "
                    + std::to_string (name_max)
                    + " characters of A-Z, a-z, 0-9, _ and -, not starting "
                      "with -");
          }
        if (!validate_name (value, value_max))
          {
            return fail (
                errc::invalid,
                "value of tag '" + name + "' is invalid: use 1 to "
                    + std::to_string (value_max)
                    + " characters of A-Z, a-z, 0-9, _ and -, not starting "
                      "with -");
          }
      }
    return {};
  }

  result<void>
  validate_options (const write_options &o) const
  {
    if (auto r = validate_tags (o.tags); !r)
      {
        return r;
      }
    if (!valid_media_value (o.content_type))
      {
        return fail (errc::invalid,
                     "content type is longer than 255 characters "
                     "or not printable ASCII");
      }
    if (!valid_media_value (o.content_encoding))
      {
        return fail (errc::invalid, "content encoding is longer than 255 "
                                    "characters or not printable ASCII");
      }
    if (!o.filename.empty () && !validate_filename (o.filename))
      {
        return http_util::invalid_filename ();
      }
    if (!o.sha256.empty () && !is_sha256_hex (o.sha256))
      {
        return fail (errc::invalid, "the expected SHA-256 must be 64 "
                                    "lowercase hex digits");
      }
    return {};
  }

  // What the storage has of an object. Errors are storage failures; an
  // object that is not there is a record without exists. look: whether to
  // see to the body with a version as well; metadata restored from a backup,
  // for one, may name a body that was replaced since.
  result<record>
  load (std::string_view id, body_check look = body_check::none)
  {
    auto rec = load_once (id, look);
    if (rec && rec->bodyless)
      {
        // Another process may have been removing or replacing the object
        // between the two looks: only what stays like this is damage.
        rec = load_once (id, look);
      }
    if (rec && !rec->damage.empty ())
      {
        LB_ERROR (cfg.log, "Object " << id << " is damaged: " << rec->damage);
      }
    return rec;
  }

  // The size of a body whose storage does not tell it, by reading it all.
  lb_status
  measure (const std::string &id, const std::string &version,
           std::uint64_t &size)
  {
    const lb_plugin_api *api = plugin->api;
    lb_reader *reader = nullptr;
    lb_status s = api->open_reader (plugin->instance, id.c_str (),
                                    version.c_str (), 0, &reader);
    if (s != LB_OK)
      {
        return s;
      }
    std::vector<char> buffer (64 * 1024);
    size = 0;
    for (std::size_t got = 1; s == LB_OK && got > 0;)
      {
        got = 0;
        s = api->read (reader, buffer.data (), buffer.size (), &got);
        size += got;
      }
    api->close_reader (reader);
    return s;
  }

  result<record>
  load_once (std::string_view id_view, body_check look)
  {
    const std::string id (id_view);
    record rec;
    rec.info.id = id;

    std::string text;
    char revision[LB_REVISION_MAX] = "";
    const lb_status s = plugin->api->read_meta (plugin->instance, id.c_str (),
                                                &sink_append, &text, revision);
    if (s != LB_OK && s != LB_NOT_FOUND)
      {
        return fail (to_errc (s), "reading metadata of " + id + " failed");
      }
    rec.has_blob = s == LB_OK;
    rec.revision = revision;

    bool has_meta = false;
    std::string why;
    // Never guess: a change based on damaged metadata would lose what it
    // holds, and taking the object for a missing one would let a sweep or a
    // sync delete what is left of it. It can still be replaced or removed
    // as a whole.
    const auto damaged = [&rec] (std::string reason)
      {
        rec.damage = std::move (reason);
        rec.exists = true;
        rec.body = {};
        rec.body.plain_left = true; // There may be one.
        return rec;
      };
    bool newer = false;
    if (rec.has_blob
        && !decode_meta (text, rec.info, has_meta, why, &rec.body, &newer))
      {
        if (newer || newer_meta_format (text))
          {
            // What it holds is not known here: repairing or removing it
            // would lose that.
            return fail (errc::too_new,
                         "object " + id + " was stored by a newer LiteBlob ("
                             + why + "); update LiteBlob to use it");
          }
        return damaged (std::move (why));
      }
    const bool versioned = !rec.body.version.empty ();
    if (versioned && look == body_check::none)
      {
        rec.exists = true;
        return rec;
      }

    // A plain body, of an earlier version, makes an object by itself.
    lb_stat st{};
    lb_status ss = plugin->api->stat (plugin->instance, id.c_str (),
                                      rec.body.version.c_str (), &st);
    if (ss == LB_OK && st.size == LB_SIZE_UNKNOWN
        && (!has_meta || look != body_check::none))
      {
        // Nothing else tells the size, or it has to be checked.
        ss = measure (id, rec.body.version, st.size);
      }
    if (ss != LB_OK && ss != LB_NOT_FOUND)
      {
        return fail (to_errc (ss), "looking for " + id + " failed");
      }
    rec.exists = ss == LB_OK;
    if (versioned)
      {
        rec.exists = true;
        if (ss != LB_OK)
          {
            rec.bodyless = true;
            rec.damage = "the body its metadata names is missing";
          }
        else
          {
            rec.damage = wrong_size (st, rec.info);
          }
        return rec;
      }
    // Metadata of earlier versions could stay behind without its body, with
    // [tags] alone. [meta] is written first, so that is never a part of
    // something longer.
    if (!rec.exists && has_meta)
      {
        rec.bodyless = true;
        return damaged ("its body is missing");
      }
    if (rec.exists && !has_meta)
      {
        rec.info.size = st.size;
        rec.info.created_ms = st.mtime_ms;
        rec.info.modified_ms = st.mtime_ms;
      }
    else if (rec.exists)
      {
        rec.damage = wrong_size (st, rec.info);
      }
    return rec;
  }

  // Why a body cannot be the one the metadata is about, or empty: one that
  // was cut short must not pass for the object, nor make a sweep remove a
  // whole one next to it.
  static std::string
  wrong_size (const lb_stat &st, const object_info &info)
  {
    return st.size == info.size || st.size == LB_SIZE_UNKNOWN
               ? std::string ()
               : "its body has " + std::to_string (st.size)
                     + " bytes, not the " + std::to_string (info.size)
                     + " its metadata says";
  }

  // The object of a record as preconditions and callers see it.
  static result<object_info>
  info_of (const record &rec)
  {
    if (!rec.exists)
      {
        return fail (errc::not_found, "no object " + rec.info.id);
      }
    if (!rec.damage.empty ())
      {
        return fail (errc::damaged,
                     "object " + rec.info.id + ": " + rec.damage);
      }
    return rec.info;
  }

  result<object_info>
  head (std::string_view id, body_check look)
  {
    auto rec = load (id, look);
    if (rec && rec->bodyless)
      {
        // Perhaps being removed in this process: wait for that.
        std::lock_guard<std::mutex> lock (lock_for (id));
        rec = load (id, look);
      }
    if (!rec)
      {
        return rec.err ();
      }
    return info_of (*rec);
  }

  // Looks into the cache. Where other processes may write to the store as
  // well, what is there counts only when the metadata still has its version.
  bool
  cached (const std::string &id, object_info &info,
          object_cache::body_ptr &body)
  {
    if (!cache.enabled () || !cache.get (id, info, body))
      {
        return false;
      }
    if (core->single_writer)
      {
        return true;
      }
    if (!info.version.empty ())
      {
        const auto rec = load (id);
        if (rec && rec->exists && rec->damage.empty ()
            && rec->info.version == info.version)
          {
            return true;
          }
      }
    cache.invalidate (id);
    info = {};
    body = nullptr;
    return false;
  }

  // Changes need a store that is not only read.
  result<void>
  writable () const
  {
    if (cfg.read_only)
      {
        return fail (errc::unsupported, "the store is open only for reading");
      }
    return {};
  }

  // Publishes metadata in place of what rec found.
  lb_status
  put_meta (const std::string &id, const std::string &meta, const record &rec)
  {
    return plugin->api->put_meta (
        plugin->instance, id.c_str (), meta.data (), meta.size (),
        rec.has_blob ? LB_PUT_REPLACE : LB_PUT_CREATE, rec.revision.c_str ());
  }

  // Removes a body nothing refers to. Failing to is no error of the
  // operation: the body only takes space until a sweep.
  void
  drop_body (const std::string &id, const std::string &version)
  {
    const lb_status s = plugin->api->remove_body (
        plugin->instance, id.c_str (), version.c_str ());
    if (s != LB_OK && s != LB_NOT_FOUND)
      {
        LB_WARN (cfg.log, "Cannot remove an unused body of "
                              << id << "; liteblob gc removes it later");
      }
  }
};

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - upload
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

struct upload::impl
{
  std::shared_ptr<shared_state> state;
  std::string id;
  write_options options;
  write_mode mode = write_mode::replace;
  bool fresh = false;  // The id was made here: no need to look for it.
  std::string version; // Of the new body, and of the object at first.
  lb_writer *writer = nullptr;
  std::uint64_t size = 0;
  sha256 hash;
  std::string head; // First bytes, kept for sniffing.
  bool replaced = false;

  bool pending = false; // Known to sweeps as being written.

  ~impl ()
  {
    discard ();
    settled ();
  }

  std::string
  body_name () const
  {
    return id + "." + version;
  }

  // From here on the body is either in use, gone or for a sweep to remove.
  void
  settled ()
  {
    if (std::exchange (pending, false))
      {
        state->core->end (body_name ());
      }
  }

  // Puts metadata that names the stored body; old receives what it
  // replaced. Removes the body again when that fails for sure.
  result<void> publish (const object_info &info, record &old);

  void
  discard ()
  {
    if (writer != nullptr)
      {
        state->plugin->api->abort (writer);
        writer = nullptr;
      }
  }
};

upload::upload (std::unique_ptr<impl> p) : _impl (std::move (p)) {}
upload::upload (upload &&) noexcept = default;
upload &upload::operator= (upload &&) noexcept = default;
upload::~upload () = default;

const std::string &
upload::id () const
{
  return _impl->id;
}
std::uint64_t
upload::size () const
{
  return _impl->size;
}
bool
upload::replaced () const
{
  return _impl->replaced;
}
void
upload::abort ()
{
  _impl->discard ();
}

result<void>
upload::write (const void *data, std::size_t size)
{
  impl &u = *_impl;
  if (u.writer == nullptr)
    {
      return fail (errc::invalid, "upload is already committed or aborted");
    }
  if (u.size + size > u.state->cfg.limit)
    {
      u.discard ();
      return fail (errc::too_large, "object is larger than the limit of "
                                        + std::to_string (u.state->cfg.limit)
                                        + " bytes");
    }
  if (size == 0)
    {
      return {};
    }
  if (u.state->cfg.checksum || !u.options.sha256.empty ())
    {
      u.hash.update (data, size);
    }
  if (u.options.sniff && u.head.size () < SNIFF_BYTES)
    {
      u.head.append (static_cast<const char *> (data),
                     std::min (size, SNIFF_BYTES - u.head.size ()));
    }
  const lb_status s = u.state->plugin->api->write (u.writer, data, size);
  if (s != LB_OK)
    {
      u.discard ();
      return fail (to_errc (s), "writing " + u.id + " failed");
    }
  u.size += size;
  return {};
}

result<object_info>
upload::commit ()
{
  impl &u = *_impl;
  if (u.writer == nullptr)
    {
      return fail (errc::invalid, "upload is already committed or aborted");
    }

  object_info info;
  info.id = u.id;
  info.size = u.size;
  info.content_type = u.options.content_type;
  if (info.content_type.empty () && u.options.sniff)
    {
      info.content_type = sniff_content_type (u.head);
    }
  info.content_encoding = u.options.content_encoding;
  info.filename = u.options.filename;
  info.created_ms = now_ms ();
  info.modified_ms = info.created_ms;
  info.version = u.version;
  if (u.state->cfg.checksum || !u.options.sha256.empty ())
    {
      const std::string digest = u.hash.hex_digest ();
      if (!u.options.sha256.empty () && digest != u.options.sha256)
        {
          u.discard ();
          return fail (errc::invalid, "the body of " + u.id + " has SHA-256 "
                                          + digest + ", not the expected "
                                          + u.options.sha256);
        }
      if (u.state->cfg.checksum)
        {
          info.sha256 = digest;
        }
    }
  info.tags = u.options.tags;

  // Store the body first: nothing refers to it yet.
  shared_state &st = *u.state;
  struct settle
  {
    impl &u;
    ~settle () { u.settled (); }
  } at_the_end{ u };
  const lb_status bs
      = st.plugin->api->commit (std::exchange (u.writer, nullptr));
  if (bs != LB_OK)
    {
      return fail (to_errc (bs), "storing " + u.id + " failed");
    }

  // Then publish it by putting metadata that names it.
  record old;
  auto published = u.publish (info, old);
  if (!published)
    {
      return published.err ();
    }
  u.replaced = old.exists;
  if (old.exists && (old.damage.empty () || !old.body.version.empty ()))
    {
      st.drop_body (u.id, old.body.version);
    }
  return info;
}

result<void>
upload::impl::publish (const object_info &info, record &old)
{
  impl &u = *this;
  shared_state &st = *u.state;
  std::lock_guard<std::mutex> lock (st.lock_for (u.id));
  const auto give_up = [&] (error e) -> result<void>
    {
      st.drop_body (u.id, u.version);
      return e;
    };

  lb_status s = LB_OK;
  for (int attempt = 0; attempt < CONFLICTS_MAX; ++attempt)
    {
      record cur;
      if (!u.fresh || u.options.check || u.options.repair || attempt > 0)
        {
          auto found = st.load (u.id, u.options.repair ? body_check::storage
                                                       : body_check::none);
          if (!found)
            {
              // After an uncertain put the body may be in use: keep it.
              return is_uncertain (s) ? result<void> (found.err ())
                                      : give_up (found.err ());
            }
          cur = std::move (*found);
          if (cur.exists && cur.body.version == u.version)
            {
              st.core->ids.note (u.id, true);
              return {}; // The put before went through after all.
            }
          if (is_uncertain (s))
            {
              LB_WARN (st.cfg.log, "Storing metadata of "
                                       << u.id
                                       << " failed without a clear answer; "
                                          "liteblob gc removes its new body "
                                          "if it stays unused");
              return fail (to_errc (s), "storing " + u.id + " failed");
            }
          if (u.options.repair && cur.damage.empty ())
            {
              return give_up (fail (errc::precondition,
                                    "object " + u.id + " is not damaged"));
            }
          if (u.options.check)
            {
              if (auto ok = u.options.check (shared_state::info_of (cur)); !ok)
                {
                  return give_up (ok.err ());
                }
            }
          if (cur.exists && u.mode == write_mode::create)
            {
              return give_up (
                  fail (errc::exists, "object " + u.id + " exists"));
            }
        }

      body_ref body;
      body.version = u.version;
      body.plain_left
          = cur.body.plain_left || (cur.exists && cur.body.version.empty ());
      std::string meta;
      try
        {
          meta = encode_meta (info, body);
        }
      catch (const std::exception &e)
        {
          return give_up (fail (errc::internal, e.what ()));
        }
      s = st.put_meta (u.id, meta, cur);
      st.cache.invalidate (u.id);
      old = std::move (cur);
      if (s == LB_OK)
        {
          st.core->ids.note (u.id, true);
          return {};
        }
      if (is_uncertain (s))
        {
          st.core->ids.forget ();
        }
      if (s != LB_EXISTS && s != LB_CONFLICT && !is_uncertain (s))
        {
          return give_up (fail (to_errc (s), "storing " + u.id + " failed"));
        }
    }
  // Every attempt ended in a conflict, or the last one without an answer.
  error e = fail (errc::io, "storing " + u.id
                                + " failed: other writers keep changing it");
  return is_uncertain (s) ? result<void> (e) : give_up (e);
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - download
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

struct download::impl
{
  std::shared_ptr<shared_state> state;
  object_info info;
  std::uint64_t offset = 0;
  std::uint64_t length = 0;
  std::uint64_t done = 0;

  std::optional<error> failure; // The first one; every read repeats it.

  // Either a cached body or an open reader.
  object_cache::body_ptr body;
  lb_reader *reader = nullptr;

  // Whether the reader is at the end of the body as well once all the bytes
  // the metadata tells of were read. Asked before the last ones are handed
  // on: whoever gets those takes the object for complete.
  result<void>
  at_end ()
  {
    char extra = 0;
    std::size_t got = 0;
    const lb_status s = state->plugin->api->read (reader, &extra, 1, &got);
    if (s != LB_OK)
      {
        return fail (to_errc (s), "reading " + info.id + " failed");
      }
    if (got > 0)
      {
        return fail (errc::damaged, "object " + info.id
                                        + ": its body has more than the "
                                        + std::to_string (info.size)
                                        + " bytes its metadata says");
      }
    return {};
  }

  error
  too_short (std::uint64_t at) const
  {
    return fail (errc::damaged, "object " + info.id + ": its body ends after "
                                    + std::to_string (at)
                                    + " bytes, its metadata says "
                                    + std::to_string (info.size));
  }

  ~impl ()
  {
    if (reader != nullptr)
      {
        state->plugin->api->close_reader (reader);
      }
  }
};

download::download (std::unique_ptr<impl> p) : _impl (std::move (p)) {}
download::download (download &&) noexcept = default;
download &download::operator= (download &&) noexcept = default;
download::~download () = default;

const object_info &
download::info () const
{
  return _impl->info;
}
std::uint64_t
download::offset () const
{
  return _impl->offset;
}
std::uint64_t
download::length () const
{
  return _impl->length;
}
std::uint64_t
download::remaining () const
{
  return _impl->length - _impl->done;
}

result<std::size_t>
download::read (void *buffer, std::size_t capacity)
{
  impl &d = *_impl;
  if (d.failure)
    {
      return *d.failure;
    }
  const auto failed = [&d] (error e) -> result<std::size_t>
    {
      d.failure = e;
      return e;
    };
  const std::size_t want = static_cast<std::size_t> (
      std::min<std::uint64_t> (capacity, d.length - d.done));
  if (want == 0)
    {
      return std::size_t{ 0 };
    }

  if (d.body != nullptr)
    {
      std::memcpy (buffer, d.body->data () + d.offset + d.done, want);
      d.done += want;
      return want;
    }

  std::size_t got = 0;
  const lb_status s
      = d.state->plugin->api->read (d.reader, buffer, want, &got);
  if (s != LB_OK)
    {
      return failed (fail (to_errc (s), "reading " + d.info.id + " failed"));
    }
  if (got == 0)
    {
      return failed (d.too_short (d.offset + d.done));
    }
  d.done += got;
  if (d.done == d.length && d.offset + d.length == d.info.size)
    {
      if (auto ok = d.at_end (); !ok)
        {
          return failed (ok.err ());
        }
    }
  return got;
}

result<std::string>
download::read_all ()
{
  if (_impl->failure)
    {
      return *_impl->failure;
    }
  std::string out;
  // Only where addresses have 32 bits can an object be larger.
  if (remaining () > out.max_size ())
    {
      return fail (errc::too_large, "object " + _impl->info.id + ": "
                                        + std::to_string (remaining ())
                                        + " bytes do not fit into memory");
    }
  out.resize (static_cast<std::size_t> (remaining ()));
  std::size_t pos = 0;
  while (pos < out.size ())
    {
      auto n = read (out.data () + pos, out.size () - pos);
      if (!n)
        {
          return n.err ();
        }
      pos += *n;
    }
  return out;
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - store
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

struct store::impl
{
  std::shared_ptr<shared_state> state;
};

store::store (std::unique_ptr<impl> p) : _impl (std::move (p)) {}
store::~store () = default;

result<std::shared_ptr<store>>
store::open (const config &cfg)
{
  auto core = open_core (cfg);
  if (!core)
    {
      return core.err ();
    }
  auto p = std::make_unique<impl> ();
  p->state = std::make_shared<shared_state> (cfg, std::move (*core));
  return std::shared_ptr<store> (new store (std::move (p)));
}

const std::string &
store::plugin_name () const
{
  return _impl->state->plugin->name;
}

const std::string &
store::plugin_version () const
{
  return _impl->state->plugin->version;
}

bool
store::marked () const
{
  return !_impl->state->core->store_id.empty ();
}

result<void>
store::confirm ()
{
  auto &st = _impl->state;
  if (st->core->store_id.empty ())
    {
      return fail (errc::unsupported,
                   "it is not marked as one store, so objects may be missing "
                   "in it");
    }
  // Plugins fail this for files of objects that no lookup finds.
  const lb_status s = st->plugin->api->list_bodies (
      st->plugin->instance,
      [] (void *, const char *, const char *, std::int64_t) { return 0; },
      nullptr);
  if (s != LB_OK)
    {
      return fail (to_errc (s), "listing bodies failed");
    }
  // Last, as a volume may go at any time.
  return recheck_pair (*st->plugin, st->cfg, st->core->store_id);
}

result<void>
store::validate_tags (const tag_map &tags) const
{
  auto lower = lowercase_tags (tags);
  if (!lower)
    {
      return lower.err ();
    }
  return _impl->state->validate_tags (*lower);
}

result<upload>
store::create (write_options options)
{
  if (options.repair)
    {
      return fail (errc::invalid, "a new object cannot be a repair");
    }
  auto up = put (new_id (), std::move (options), write_mode::create);
  if (up)
    {
      up->_impl->fresh = true;
    }
  return up;
}

result<upload>
store::put (std::string_view id, write_options options, write_mode mode)
{
  if (!validate_uuid (id))
    {
      return invalid_id (id);
    }
  auto &st = _impl->state;
  if (auto ok = st->writable (); !ok)
    {
      return ok.err ();
    }
  auto tags = lowercase_tags (options.tags);
  if (!tags)
    {
      return tags.err ();
    }
  options.tags = std::move (*tags);
  if (auto r = st->validate_options (options); !r)
    {
      return r.err ();
    }

  auto u = std::make_unique<upload::impl> ();
  u->state = st;
  u->id = std::string (id);
  u->options = std::move (options);
  u->mode = mode;
  u->version = new_version ();
  st->core->begin (u->body_name ());
  u->pending = true;
  const lb_status s = st->plugin->api->open_writer (
      st->plugin->instance, u->id.c_str (), u->version.c_str (), &u->writer);
  if (s != LB_OK)
    {
      u->writer = nullptr;
      return fail (to_errc (s), "cannot start writing " + u->id);
    }
  return upload (std::move (u));
}

result<object_info>
store::head (std::string_view id, body_check check)
{
  if (!validate_uuid (id))
    {
      return invalid_id (id);
    }
  auto &st = _impl->state;
  object_info info;
  object_cache::body_ptr body;
  if (check != body_check::storage
      && st->cached (std::string (id), info, body))
    {
      return info;
    }
  return st->head (id, check);
}

result<download>
store::get (std::string_view id_view, std::uint64_t offset,
            std::optional<std::uint64_t> length)
{
  if (!validate_uuid (id_view))
    {
      return invalid_id (id_view);
    }
  auto &st = _impl->state;
  const std::string id (id_view);

  auto d = std::make_unique<download::impl> ();
  d->state = st;

  const bool cached = st->cached (id, d->info, d->body);
  bool fill_cache = false;
  std::uint64_t epoch = 0;
  if (!cached)
    {
      // Metadata and body are opened under the object's lock, so that a
      // commit in between cannot pair the metadata of one version with the
      // body of another. An open reader keeps its version.
      std::lock_guard<std::mutex> lock (st->lock_for (id));
      epoch = st->cache.epoch ();
      std::string version;
      for (int attempt = 0;; ++attempt)
        {
          auto rec = st->load (id);
          if (!rec)
            {
              return rec.err ();
            }
          auto info = shared_state::info_of (*rec);
          if (!info)
            {
              return info.err ();
            }
          if (attempt > 0 && rec->body.version == version)
            {
              LB_ERROR (st->cfg.log, "The body of " << id
                                                    << " is missing (version '"
                                                    << version << "')");
              return fail (errc::damaged,
                           "object " + id
                               + ": the body its metadata names is missing");
            }
          version = rec->body.version;
          d->info = std::move (*info);
          if (offset > d->info.size)
            {
              return fail (errc::invalid,
                           "offset " + std::to_string (offset)
                               + " is past the end of " + id + " ("
                               + std::to_string (d->info.size) + " bytes)");
            }

          // Small objects are read whole and cached.
          fill_cache = st->cache.enabled ()
                       && d->info.size <= st->cache.max_object ();
          const lb_status s = st->plugin->api->open_reader (
              st->plugin->instance, id.c_str (), version.c_str (),
              fill_cache ? 0 : offset, &d->reader);
          if (s == LB_OK)
            {
              break;
            }
          d->reader = nullptr;
          // Not found: another process may have replaced the object since
          // its metadata was read, so look again.
          if (s != LB_NOT_FOUND || attempt >= CONFLICTS_MAX)
            {
              return fail (to_errc (s), "cannot open " + id);
            }
        }
    }

  if (fill_cache)
    {
      auto body = std::make_shared<std::string> ();
      body->resize (static_cast<std::size_t> (d->info.size));
      std::size_t pos = 0;
      lb_status s = LB_OK;
      while (pos < body->size ())
        {
          std::size_t got = 0;
          s = st->plugin->api->read (d->reader, body->data () + pos,
                                     body->size () - pos, &got);
          if (s != LB_OK || got == 0)
            {
              break;
            }
          pos += got;
        }
      if (s != LB_OK)
        {
          return fail (to_errc (s), "reading " + id + " failed");
        }
      if (pos != body->size ())
        {
          return d->too_short (pos);
        }
      if (auto ok = d->at_end (); !ok)
        {
          return ok.err ();
        }
      st->plugin->api->close_reader (d->reader);
      d->reader = nullptr;
      d->body = body;
      st->cache.put (id, d->info, body, epoch);
    }

  const std::uint64_t size = d->info.size;
  if (offset > size)
    {
      return fail (errc::invalid, "offset " + std::to_string (offset)
                                      + " is past the end of " + id + " ("
                                      + std::to_string (size) + " bytes)");
    }
  d->offset = offset;
  d->length = std::min<std::uint64_t> (length.value_or (size - offset),
                                       size - offset);
  if (size == 0 && d->reader != nullptr)
    {
      // There will be no last byte to hold back.
      if (auto ok = d->at_end (); !ok)
        {
          return ok.err ();
        }
    }
  return download (std::move (d));
}

result<object_info>
store::update_tags (std::string_view id, const tag_map &set,
                    const std::vector<std::string> &remove,
                    const precondition &check)
{
  if (!validate_uuid (id))
    {
      return invalid_id (id);
    }
  auto &st = _impl->state;
  if (auto ok = st->writable (); !ok)
    {
      return ok.err ();
    }
  auto lower_set = lowercase_tags (set);
  if (!lower_set)
    {
      return lower_set.err ();
    }
  const std::string key (id);
  std::lock_guard<std::mutex> lock (st->lock_for (id));
  const std::string version = new_version ();
  lb_status s = LB_OK;
  for (int attempt = 0; attempt < CONFLICTS_MAX; ++attempt)
    {
      auto rec = st->load (id, body_check::normal);
      if (!rec)
        {
          return rec.err ();
        }
      if (rec->exists && rec->info.version == version)
        {
          return rec->info; // The put before went through after all.
        }
      if (is_uncertain (s))
        {
          break;
        }
      auto info = shared_state::info_of (*rec);
      if (check)
        {
          if (auto ok = check (info); !ok)
            {
              return ok.err ();
            }
        }
      if (!info)
        {
          return info.err ();
        }
      for (const auto &name : remove)
        {
          info->tags.erase (lowercase (name));
        }
      for (const auto &[name, value] : *lower_set)
        {
          info->tags[name] = value;
        }
      if (auto r = st->validate_tags (info->tags); !r)
        {
          return r.err ();
        }
      info->modified_ms = now_ms ();
      info->version = version;

      std::string meta;
      try
        {
          meta = encode_meta (*info, rec->body);
        }
      catch (const std::exception &e)
        {
          return fail (errc::internal, e.what ());
        }
      s = st->put_meta (key, meta, *rec);
      st->cache.invalidate (key);
      if (s == LB_OK)
        {
          return info;
        }
      if (s != LB_EXISTS && s != LB_CONFLICT && !is_uncertain (s))
        {
          break;
        }
    }
  return fail (to_errc (s), "updating " + key + " failed");
}

result<void>
store::remove (std::string_view id, const precondition &check)
{
  if (!validate_uuid (id))
    {
      return invalid_id (id);
    }
  auto &st = _impl->state;
  if (auto ok = st->writable (); !ok)
    {
      return ok;
    }
  const lb_plugin_api *api = st->plugin->api;
  lb_instance *instance = st->plugin->instance;
  const std::string key (id);
  const auto failed = [&key] (lb_status s)
    { return fail (to_errc (s), "deleting " + key + " failed"); };

  std::lock_guard<std::mutex> lock (st->lock_for (id));
  result<record> rec = record{};
  bool plain = false;
  bool emptied = false; // The plain body is gone already, by our doing.
  lb_status s = LB_OK;
  for (int attempt = 0; attempt < CONFLICTS_MAX; ++attempt)
    {
      rec = st->load (id);
      if (!rec)
        {
          return rec.err ();
        }
      if (!emptied || !rec->bodyless)
        {
          auto info = shared_state::info_of (*rec);
          if (check)
            {
              if (auto ok = check (info); !ok)
                {
                  return ok.err ();
                }
            }
          if (!info && rec->damage.empty ())
            {
              return info.err ();
            }
        }

      // A plain body makes an object by itself, so it goes first; one with a
      // version is nothing without its metadata, so that goes first.
      // The body of damaged metadata is not known; a sweep finds it.
      plain = rec->body.version.empty () && rec->damage.empty ();
      st->cache.invalidate (key);
      if (plain || rec->body.plain_left)
        {
          s = api->remove_body (instance, key.c_str (), "");
          if (s != LB_OK && s != LB_NOT_FOUND)
            {
              st->core->ids.forget ();
              return failed (s);
            }
          emptied = true;
        }
      s = rec->has_blob ? api->remove_meta (instance, key.c_str (),
                                            rec->revision.c_str ())
                        : LB_OK;
      st->cache.invalidate (key);
      if (s != LB_CONFLICT)
        {
          break;
        }
      // Another process has changed the object since: look again.
    }
  if (s == LB_OK || s == LB_NOT_FOUND)
    {
      st->core->ids.note (key, false);
    }
  else
    {
      st->core->ids.forget (); // It may be gone, or still be listed.
    }
  if (plain && s == LB_NOT_FOUND)
    {
      return {};
    }
  if (s == LB_NOT_FOUND)
    {
      return fail (errc::not_found, "no object " + key);
    }
  if (s != LB_OK)
    {
      return failed (s);
    }
  if (!plain && rec->damage.empty ())
    {
      st->drop_body (key, rec->body.version);
    }
  return {};
}

result<void>
store::list (const std::function<bool (std::string_view)> &fn)
{
  auto &st = _impl->state;
  const std::function<bool (std::string_view)> filtered
      = [&fn] (std::string_view id) { return !validate_uuid (id) || fn (id); };
  const lb_status s = st->plugin->api->list (
      st->plugin->instance, &list_forward,
      const_cast<std::function<bool (std::string_view)> *> (&filtered));
  if (s != LB_OK)
    {
      return fail (to_errc (s), "listing objects failed");
    }
  return {};
}

result<std::vector<std::string>>
store::list ()
{
  std::vector<std::string> ids;
  auto r = list (
      [&ids] (std::string_view id)
        {
          ids.emplace_back (id);
          return true;
        });
  if (!r)
    {
      return r.err ();
    }
  std::sort (ids.begin (), ids.end ());
  ids.erase (std::unique (ids.begin (), ids.end ()), ids.end ());
  return ids;
}

result<std::vector<std::string>>
store::list (std::string_view after, std::size_t max)
{
  auto &st = _impl->state;
  std::vector<std::string> out;
  if (max == 0)
    {
      return out;
    }

  if (st->plugin->has_list_after ())
    {
      // Plugins get the part of after that looks like an id. Nothing is
      // skipped by that: it sorts before after itself.
      const std::string from (after.substr (
          0, std::min<std::size_t> (
                 after.find_first_not_of ("0123456789abcdef-"), 36)));
      bool sorted = true;
      const std::function<bool (std::string_view)> take
          = [&] (std::string_view id)
        {
          if (!validate_uuid (id) || id <= after
              || (!out.empty () && id == out.back ()))
            {
              return true;
            }
          sorted = out.empty () || id > out.back ();
          if (sorted)
            {
              out.emplace_back (id);
            }
          return sorted && out.size () < max;
        };
      const lb_status s = st->plugin->api->list_after (
          st->plugin->instance, from.c_str (), &list_forward,
          const_cast<std::function<bool (std::string_view)> *> (&take));
      if (s == LB_OK && sorted)
        {
          return out;
        }
      if (s != LB_OK && s != LB_UNSUPPORTED)
        {
          return fail (to_errc (s), "listing objects failed");
        }
      out.clear (); // Not in order after all: do it the other way.
    }

  id_index &index = st->core->ids;
  if (!after.empty () && index.page (after, max, out))
    {
      return out;
    }
  id_index::listing all (index);
  auto r = list (
      [&all] (std::string_view id)
        {
          all.add (id);
          return true;
        });
  if (!r)
    {
      return r.err ();
    }
  all.sort ();
  out = all.page (after, max);
  if (!after.empty () || out.size () < all.size ())
    {
      all.keep (); // More pages are likely to follow.
    }
  return out;
}

result<sweep_result>
store::sweep (const sweep_options &options)
{
  auto &st = _impl->state;
  const lb_plugin_api *api = st->plugin->api;
  lb_instance *instance = st->plugin->instance;
  if (auto ok = st->writable (); !ok && !options.dry_run)
    {
      return ok.err ();
    }

  // Next to the metadata of another store, every body would pass for an
  // unused one: only the marks of one store tell that it is not. A dry run
  // removes nothing.
  if (st->core->store_id.empty () && !options.dry_run)
    {
      return fail (errc::unsupported,
                   "the store is not marked as one store (plugin "
                       + st->plugin->name
                       + " keeps no store ids, or the store is only read), "
                         "so unused bodies cannot be told");
    }

  // Listed first, checked one by one after: a body is judged by metadata
  // read later than the listing, so one published meanwhile is kept.
  struct found
  {
    std::int64_t oldest;
    std::uint64_t seen = 0;
    std::vector<std::pair<std::string, std::string>> bodies;
  } all{ now_ms () - options.min_age_ms, 0, {} };
  const lb_status ls = api->list_bodies (
      instance,
      [] (void *user, const char *id, const char *version,
          std::int64_t mtime_ms)
        {
          auto *f = static_cast<found *> (user);
          if (validate_uuid (id) && (*version == '\0' || is_version (version)))
            {
              ++f->seen;
              if (mtime_ms <= f->oldest)
                {
                  f->bodies.emplace_back (id, version);
                }
            }
          return 0;
        },
      &all);
  if (ls != LB_OK)
    {
      return fail (to_errc (ls), "listing bodies failed");
    }

  sweep_result out;
  out.bodies = all.seen;
  std::set<std::string> damaged; // Counted once, however many bodies.
  for (const auto &[id, version] : all.bodies)
    {
      std::lock_guard<std::mutex> lock (st->lock_for (id));
      // Asked before the metadata is read: an upload that ends in between
      // has published its body by then.
      if (st->core->pending (id + "." + version))
        {
          continue;
        }
      // When another version is in use, this body goes only when that one
      // is there for sure, with its size: with older metadata, restored from
      // a backup, this may be the only whole one left. One look per body,
      // which measures a body of unknown size.
      auto rec = st->load (id, body_check::storage);
      if (!rec || !rec->damage.empty ())
        {
          out.failed += damaged.insert (id).second ? 1 : 0;
          continue;
        }
      if (rec->exists && rec->body.version == version)
        {
          continue;
        }
      // The metadata may only look missing: where its volume has gone, or
      // that of another store is mounted now, no body is known to be unused.
      if (!st->core->store_id.empty ())
        {
          if (auto same
              = recheck_pair (*st->plugin, st->cfg, st->core->store_id);
              !same)
            {
              return same.err ();
            }
        }
      lb_stat size{};
      if (api->stat (instance, id.c_str (), version.c_str (), &size) != LB_OK)
        {
          size.size = LB_SIZE_UNKNOWN;
        }
      if (!options.dry_run)
        {
          const lb_status s
              = api->remove_body (instance, id.c_str (), version.c_str ());
          if (s != LB_OK && s != LB_NOT_FOUND)
            {
              ++out.failed;
              continue;
            }
        }
      ++out.removed;
      if (size.size == LB_SIZE_UNKNOWN)
        {
          ++out.unsized_bodies;
        }
      else
        {
          out.bytes += size.size;
        }
      if (options.report)
        {
          options.report (id + (version.empty () ? "" : "." + version));
        }
    }
  return out;
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - ids
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

std::string
new_id ()
{
  thread_local std::mt19937_64 rng{ []
                                      {
                                        std::random_device rd;
                                        std::seed_seq seq{ rd (), rd (), rd (),
                                                           rd (), rd (), rd (),
                                                           rd (), rd () };
                                        return std::mt19937_64 (seq);
                                      }() };

  // 48 bits of Unix time in milliseconds, version 7, a 12-bit counter
  // (RFC 9562, method 1) so ids made in one millisecond still sort in the
  // order they were made, variant 10, then 62 random bits. The counter
  // starts at a random value in its lower half; when it runs out, the
  // timestamp moves on by one.
  static std::mutex m;
  static std::uint64_t last_ms = 0;
  static std::uint32_t counter = 0;
  std::uint64_t ms = static_cast<std::uint64_t> (now_ms ());
  std::uint32_t seq = 0;
  {
    std::lock_guard<std::mutex> lock (m);
    if (ms <= last_ms)
      {
        ms = last_ms;
        if (++counter > 0xfff)
          {
            ++ms;
            counter = static_cast<std::uint32_t> (rng () & 0x7ff);
          }
      }
    else
      {
        counter = static_cast<std::uint32_t> (rng () & 0x7ff);
      }
    last_ms = ms;
    seq = counter;
  }

  std::uint8_t b[16];
  const std::uint64_t r = rng ();
  for (int i = 0; i < 6; ++i)
    {
      b[i] = static_cast<std::uint8_t> (ms >> (40 - 8 * i));
    }
  b[6] = static_cast<std::uint8_t> (0x70 | (seq >> 8));
  b[7] = static_cast<std::uint8_t> (seq & 0xff);
  for (int i = 0; i < 8; ++i)
    {
      b[8 + i] = static_cast<std::uint8_t> (r >> (8 * i));
    }
  b[8] = static_cast<std::uint8_t> ((b[8] & 0x3f) | 0x80);

  static const char *hex = "0123456789abcdef";
  std::string out;
  out.reserve (36);
  for (int i = 0; i < 16; ++i)
    {
      if (i == 4 || i == 6 || i == 8 || i == 10)
        {
          out.push_back ('-');
        }
      out.push_back (hex[b[i] >> 4]);
      out.push_back (hex[b[i] & 0x0f]);
    }
  return out;
}

} // namespace liteblob
