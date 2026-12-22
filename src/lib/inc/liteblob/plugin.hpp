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

#ifndef LITEBLOB_PLUGIN_HPP_
#define LITEBLOB_PLUGIN_HPP_

/**
 * @file
 * The C++ plugin SDK: header-only, on top of the C ABI in <liteblob/plugin.h>.
 *
 * @code
 * class my_backend : public liteblob::sdk::backend {
 *  public:
 *   my_backend(const liteblob::sdk::host& host,
 *              const liteblob::sdk::config& config);   // may throw
 *   ... override the pure virtual functions ...
 * };
 *
 * LITEBLOB_PLUGIN(my_backend, "mine", "1.0.0")
 * @endcode
 *
 * Exceptions never cross the ABI: one thrown by the constructor becomes the
 * creation error, one thrown by any other function becomes
 * status::internal and a line in the host log.
 */

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <liteblob/plugin.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Types
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob::sdk
{

/** Result of every backend function; mirrors lb_status. */
enum class status : int
{
  ok = LB_OK,
  not_found = LB_NOT_FOUND,
  exists = LB_EXISTS,
  invalid = LB_INVALID,
  io = LB_IO,
  unsupported = LB_UNSUPPORTED,
  internal = LB_INTERNAL,
  conflict = LB_CONFLICT,
  uncertain = LB_UNCERTAIN
};

/** Bytes handed to a backend. */
using bytes = std::span<const std::byte>;
/** Room a backend fills. */
using mutable_bytes = std::span<std::byte>;

/** Whether text is an object id: a lowercase, hyphenated UUID. */
constexpr bool
is_id (std::string_view text)
{
  if (text.size () != 36)
    {
      return false;
    }
  for (std::size_t i = 0; i < text.size (); ++i)
    {
      const char c = text[i];
      const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
      if (dash ? c != '-'
               : !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
        {
          return false;
        }
    }
  return true;
}

/** Whether text is the version of a body: 16 lowercase hex digits. */
constexpr bool
is_version (std::string_view text)
{
  return text.size () == 16
         && text.find_first_not_of ("0123456789abcdef")
                == std::string_view::npos;
}

/** Whether id and version, which may be empty, name a body. */
constexpr bool
is_body (std::string_view id, std::string_view version)
{
  return is_id (id) && (version.empty () || is_version (version));
}

/** The usual name of a body: "<id>.<version>", or "<id>" for a plain one. */
inline std::string
body_name (std::string_view id, std::string_view version)
{
  std::string out (id);
  if (!version.empty ())
    {
      out += '.';
      out += version;
    }
  return out;
}

/**
 * Splits what body_name() makes.
 *
 * @param name    A file name or the end of a key.
 * @param id      Receives the id.
 * @param version Receives the version, empty for a plain body.
 * @return Whether name is the name of a body.
 */
constexpr bool
parse_body_name (std::string_view name, std::string_view &id,
                 std::string_view &version)
{
  id = name.substr (0, 36);
  version = name.size () > 37 ? name.substr (37) : std::string_view ();
  return is_id (id)
         && (name.size () == 36 || (name[36] == '.' && is_version (version)));
}

/** Size and modification time of a stored body. */
struct stat_info
{
  std::uint64_t size = 0;    /**< Size of the body in bytes. */
  std::int64_t mtime_ms = 0; /**< Milliseconds since the Unix epoch, UTC. */
};

/** Services of the host: logging into the host application's log. */
class host
{
public:
  /** Wraps the host table given to the plugin. */
  explicit host (const lb_host &h) : _host (h) {}

  /**
   * Writes a line to the host log.
   *
   * @param level   How much it matters.
   * @param message The line, without a newline.
   */
  void
  log (lb_log_level level, const std::string &message) const
  {
    if (_host.log != nullptr)
      {
        _host.log (_host.ctx, level, message.c_str ());
      }
  }

  /** Logs a debug line; see log(). */
  void
  debug (const std::string &message) const
  {
    log (LB_LOG_DEBUG, message);
  }
  /** Logs an info line; see log(). */
  void
  info (const std::string &message) const
  {
    log (LB_LOG_INFO, message);
  }
  /** Logs a warning; see log(). */
  void
  warn (const std::string &message) const
  {
    log (LB_LOG_WARN, message);
  }
  /** Logs an error; see log(). */
  void
  error (const std::string &message) const
  {
    log (LB_LOG_ERROR, message);
  }

private:
  lb_host _host;
};

/** Configuration of a backend instance. */
struct config
{
  std::string store; /**< Object storage name; its meaning is the plugin's. */
  std::string meta;  /**< Metadata storage name. */
  std::map<std::string, std::string, std::less<>>
      options; /**< -o key=value. */

  /** What the store is opened for; with LB_OPEN_READ the constructor must
   * not change anything in the storage either. */
  lb_open_mode mode = LB_OPEN_NORMAL;

  /** The option value for key, or fallback when it is not set. */
  std::string
  option (std::string_view key, std::string_view fallback) const
  {
    auto it = options.find (key);
    return it == options.end () ? std::string (fallback) : it->second;
  }
};

/**
 * Writes one body. Destroying a writer that was not committed discards
 * everything written to it.
 */
class writer
{
public:
  virtual ~writer () = default;

  /** Appends a chunk to the body. */
  virtual status write (bytes data) = 0;

  /** Stores the whole body under its id and version. Called at most once. */
  virtual status commit () = 0;
};

/** Reads one body. Destroying a reader closes it. */
class reader
{
public:
  virtual ~reader () = default;

  /** Reads up to buffer.size() bytes into buffer; size 0 means the end. */
  virtual status read (mutable_bytes buffer, std::size_t &size) = 0;
};

/**
 * A storage backend. See <liteblob/plugin.h> for the meaning of each
 * function; all of them may be called from several threads at once.
 */
class backend
{
public:
  virtual ~backend () = default;

  /**
   * Starts writing a body.
   *
   * @param id      UUID of the object.
   * @param version Version of the new body: 16 lowercase hex digits.
   * @param out     Receives the writer.
   */
  virtual status open_writer (std::string_view id, std::string_view version,
                              std::unique_ptr<writer> &out) = 0;

  /**
   * Opens a body for reading.
   *
   * @param id      UUID of the object.
   * @param version Version of the body; empty for a plain one.
   * @param offset  First byte to read.
   * @param out     Receives the reader.
   * @return status::ok, or status::not_found.
   */
  virtual status open_reader (std::string_view id, std::string_view version,
                              std::uint64_t offset,
                              std::unique_ptr<reader> &out) = 0;

  /**
   * @param id      UUID of the object.
   * @param version Version of the body; empty for a plain one.
   * @param out     Receives size and modification time of the body.
   * @return status::ok, or status::not_found.
   */
  virtual status stat (std::string_view id, std::string_view version,
                       stat_info &out) = 0;

  /**
   * Deletes a body.
   *
   * @param id      UUID of the object.
   * @param version Version of the body; empty for a plain one.
   * @return status::ok, or status::not_found.
   */
  virtual status remove_body (std::string_view id, std::string_view version)
      = 0;

  /**
   * Reads the metadata blob of an object.
   *
   * @param id       UUID of the object.
   * @param meta     Receives the blob.
   * @param revision Receives a token that changes with every put, shorter
   *                 than LB_REVISION_MAX and without NUL bytes, or reading
   *                 fails; left empty when the plugin cannot replace
   *                 conditionally.
   * @return status::ok, or status::not_found when there is none.
   */
  virtual status read_meta (std::string_view id, std::string &meta,
                            std::string &revision) = 0;

  /**
   * Stores the metadata blob of an object in one atomic step: this is what
   * publishes a write.
   *
   * @param id       UUID of the object.
   * @param meta     The new blob.
   * @param mode     LB_PUT_CREATE fails with status::exists when there is
   *                 one already.
   * @param revision With LB_PUT_REPLACE, the revision to replace: fails
   *                 with status::conflict when it is another one now. Empty
   *                 replaces whatever is there.
   * @return status::uncertain when the blob may have been stored in spite of
   *         the failure; after any other error the old one is still there.
   */
  virtual status put_meta (std::string_view id, bytes meta, lb_put_mode mode,
                           std::string_view revision) = 0;

  /**
   * Deletes the metadata of an object.
   *
   * @param id       UUID of the object.
   * @param revision The revision to delete: fails with status::conflict when
   *                 it is another one now. Empty deletes whatever is there.
   * @return status::ok, or status::not_found when there is none.
   */
  virtual status remove_meta (std::string_view id, std::string_view revision)
      = 0;

  /**
   * Whether only one process at a time can write to this store: because the
   * plugin keeps others out, or because its storage cannot replace
   * conditionally. LiteBlob then serves cached objects without asking the
   * storage whether another process has changed them.
   *
   * @return false unless overridden, which is always safe.
   */
  virtual bool
  single_writer () const
  {
    return false;
  }

  /** Calls fn once with every id that has metadata or a plain body, until
   * fn returns false. */
  virtual status list (const std::function<bool (std::string_view)> &fn) = 0;

  /** Receives the id, version and modification time of a body; returns false
   * to stop. */
  using body_fn = std::function<bool (
      std::string_view id, std::string_view version, std::int64_t mtime_ms)>;

  /** Calls fn with every stored body until fn returns false. */
  virtual status list_bodies (const body_fn &fn) = 0;

  /**
   * Like list(), but in ascending order and only with ids greater than
   * after. For storage that can start a sorted listing at any point; without
   * it, LiteBlob pages through the ids of list().
   *
   * @param after Empty, or the beginning of an id, up to a whole one; fn may
   *              also get the id equal to it.
   * @param fn    Called with each id; returns false to stop.
   * @return status::unsupported when the plugin cannot do this.
   */
  virtual status
  list_after (std::string_view after,
              const std::function<bool (std::string_view)> &fn)
  {
    (void)after;
    (void)fn;
    return status::unsupported;
  }

  /**
   * Reads the store id kept in one of the two locations. LiteBlob puts the
   * same id into both and compares them when it opens a store, so that a
   * mistyped location is noticed before anything is judged by it.
   *
   * @param root LB_ROOT_STORE or LB_ROOT_META.
   * @param id   Receives the id, shorter than LB_STORE_ID_MAX.
   * @return status::ok, status::not_found when there is none, or
   *         status::unsupported when the plugin keeps none.
   */
  virtual status
  read_store_id (lb_root root, std::string &id)
  {
    (void)root;
    (void)id;
    return status::unsupported;
  }

  /**
   * Keeps the store id in one of the two locations, e.g. in a file named
   * ".store-id".
   *
   * @param root LB_ROOT_STORE or LB_ROOT_META.
   * @param id   The id.
   * @param mode LB_PUT_CREATE fails with status::exists when there is one
   *             already.
   * @return status::unsupported when the store is only read.
   */
  virtual status
  write_store_id (lb_root root, std::string_view id, lb_put_mode mode)
  {
    (void)root;
    (void)id;
    (void)mode;
    return status::unsupported;
  }
};

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - ABI bridge
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace detail
{

struct instance_box
{
  host services;
  std::unique_ptr<backend> impl;
};

struct writer_box
{
  host services;
  std::unique_ptr<writer> impl;
};

struct reader_box
{
  host services;
  std::unique_ptr<reader> impl;
};

inline lb_status
to_c (status s)
{
  return static_cast<lb_status> (s);
}

inline bytes
as_bytes (const void *data, std::size_t size)
{
  return bytes (static_cast<const std::byte *> (data), size);
}

/** Runs fn, turning exceptions into LB_INTERNAL and a log line. */
template <class Fn>
lb_status
guarded (const host &services, const char *what, Fn &&fn) noexcept
{
  try
    {
      return to_c (fn ());
    }
  catch (const std::exception &e)
    {
      try
        {
          services.error (std::string (what) + ": " + e.what ());
        }
      catch (...)
        {
        }
    }
  catch (...)
    {
      try
        {
          services.error (std::string (what) + ": unknown exception");
        }
      catch (...)
        {
        }
    }
  return LB_INTERNAL;
}

template <class T> struct bridge
{
  static instance_box *
  box (lb_instance *i)
  {
    return reinterpret_cast<instance_box *> (i);
  }

  static lb_instance *
  create (const lb_host *h, const lb_config *c, char *error,
          std::size_t error_size) noexcept
  {
    try
      {
        config cfg;
        cfg.store = c->store != nullptr ? c->store : "";
        cfg.meta = c->meta != nullptr ? c->meta : "";
        for (std::size_t i = 0; i < c->option_count; ++i)
          {
            cfg.options[c->options[i].key] = c->options[i].value;
          }
        cfg.mode = c->mode;
        auto b = std::make_unique<instance_box> (
            instance_box{ host (*h), nullptr });
        b->impl = std::make_unique<T> (b->services, cfg);
        return reinterpret_cast<lb_instance *> (b.release ());
      }
    catch (const std::exception &e)
      {
        copy_error (error, error_size, e.what ());
      }
    catch (...)
      {
        copy_error (error, error_size, "unknown exception");
      }
    return nullptr;
  }

  static void
  copy_error (char *error, std::size_t size, const char *text)
  {
    if (error != nullptr && size > 0)
      {
        std::strncpy (error, text, size - 1);
        error[size - 1] = '\0';
      }
  }

  static void
  destroy (lb_instance *i) noexcept
  {
    delete box (i);
  }

  static int
  single_writer (lb_instance *i) noexcept
  {
    try
      {
        return box (i)->impl->single_writer () ? 1 : 0;
      }
    catch (...)
      {
        return 0;
      }
  }

  static lb_status
  open_writer (lb_instance *i, const char *id, const char *version,
               lb_writer **out) noexcept
  {
    instance_box *b = box (i);
    return guarded (b->services, "open_writer",
                    [&]
                      {
                        std::unique_ptr<writer> w;
                        status s = b->impl->open_writer (id, version, w);
                        if (s == status::ok)
                          {
                            *out = reinterpret_cast<lb_writer *> (
                                new writer_box{ b->services, std::move (w) });
                          }
                        return s;
                      });
  }

  static lb_status
  write (lb_writer *w, const void *data, std::size_t size) noexcept
  {
    auto *wb = reinterpret_cast<writer_box *> (w);
    return guarded (wb->services, "write",
                    [&] { return wb->impl->write (as_bytes (data, size)); });
  }

  static lb_status
  commit (lb_writer *w) noexcept
  {
    std::unique_ptr<writer_box> wb (reinterpret_cast<writer_box *> (w));
    return guarded (wb->services, "commit",
                    [&] { return wb->impl->commit (); });
  }

  static void
  abort (lb_writer *w) noexcept
  {
    delete reinterpret_cast<writer_box *> (w);
  }

  static lb_status
  open_reader (lb_instance *i, const char *id, const char *version,
               std::uint64_t offset, lb_reader **out) noexcept
  {
    instance_box *b = box (i);
    return guarded (b->services, "open_reader",
                    [&]
                      {
                        std::unique_ptr<reader> r;
                        status s
                            = b->impl->open_reader (id, version, offset, r);
                        if (s == status::ok)
                          {
                            *out = reinterpret_cast<lb_reader *> (
                                new reader_box{ b->services, std::move (r) });
                          }
                        return s;
                      });
  }

  static lb_status
  read (lb_reader *r, void *buffer, std::size_t capacity,
        std::size_t *size) noexcept
  {
    auto *rb = reinterpret_cast<reader_box *> (r);
    return guarded (
        rb->services, "read",
        [&]
          {
            *size = 0;
            return rb->impl->read (
                mutable_bytes (static_cast<std::byte *> (buffer), capacity),
                *size);
          });
  }

  static void
  close_reader (lb_reader *r) noexcept
  {
    delete reinterpret_cast<reader_box *> (r);
  }

  static lb_status
  stat (lb_instance *i, const char *id, const char *version,
        lb_stat *out) noexcept
  {
    instance_box *b = box (i);
    return guarded (b->services, "stat",
                    [&]
                      {
                        stat_info info;
                        status s = b->impl->stat (id, version, info);
                        out->size = info.size;
                        out->mtime_ms = info.mtime_ms;
                        return s;
                      });
  }

  static lb_status
  remove_body (lb_instance *i, const char *id, const char *version) noexcept
  {
    instance_box *b = box (i);
    return guarded (b->services, "remove_body",
                    [&] { return b->impl->remove_body (id, version); });
  }

  static lb_status
  read_meta (lb_instance *i, const char *id, lb_sink sink, void *user,
             char *revision) noexcept
  {
    instance_box *b = box (i);
    return guarded (b->services, "read_meta",
                    [&]
                      {
                        std::string meta;
                        std::string rev;
                        status s = b->impl->read_meta (id, meta, rev);
                        *revision = '\0';
                        if (s != status::ok)
                          {
                            return s;
                          }
                        // Cut short or left out, it would let a change
                        // replace whatever is there.
                        if (rev.size () >= LB_REVISION_MAX
                            || rev.find ('\0') != std::string::npos)
                          {
                            b->services.error (
                                "read_meta gave a revision that is too long "
                                "or holds a NUL byte");
                            return status::io;
                          }
                        std::memcpy (revision, rev.c_str (), rev.size () + 1);
                        if (!meta.empty ())
                          {
                            sink (user, meta.data (), meta.size ());
                          }
                        return s;
                      });
  }

  static lb_status
  put_meta (lb_instance *i, const char *id, const void *meta, std::size_t size,
            lb_put_mode mode, const char *revision) noexcept
  {
    instance_box *b = box (i);
    return guarded (b->services, "put_meta",
                    [&]
                      {
                        return b->impl->put_meta (
                            id, as_bytes (meta, size), mode,
                            revision != nullptr ? revision : "");
                      });
  }

  static lb_status
  remove_meta (lb_instance *i, const char *id, const char *revision) noexcept
  {
    instance_box *b = box (i);
    return guarded (b->services, "remove_meta",
                    [&]
                      {
                        return b->impl->remove_meta (
                            id, revision != nullptr ? revision : "");
                      });
  }

  static lb_status
  list (lb_instance *i, lb_list_fn fn, void *user) noexcept
  {
    instance_box *b = box (i);
    return guarded (b->services, "list",
                    [&]
                      {
                        return b->impl->list (
                            [&] (std::string_view id)
                              {
                                const std::string copy (id);
                                return fn (user, copy.c_str ()) == 0;
                              });
                      });
  }

  static lb_status
  list_bodies (lb_instance *i, lb_body_fn fn, void *user) noexcept
  {
    instance_box *b = box (i);
    return guarded (b->services, "list_bodies",
                    [&]
                      {
                        return b->impl->list_bodies (
                            [&] (std::string_view id, std::string_view version,
                                 std::int64_t mtime_ms)
                              {
                                const std::string i_copy (id);
                                const std::string v_copy (version);
                                return fn (user, i_copy.c_str (),
                                           v_copy.c_str (), mtime_ms)
                                       == 0;
                              });
                      });
  }

  static lb_status
  list_after (lb_instance *i, const char *after, lb_list_fn fn,
              void *user) noexcept
  {
    instance_box *b = box (i);
    return guarded (b->services, "list_after",
                    [&]
                      {
                        return b->impl->list_after (
                            after,
                            [&] (std::string_view id)
                              {
                                const std::string copy (id);
                                return fn (user, copy.c_str ()) == 0;
                              });
                      });
  }

  static lb_status
  read_store_id (lb_instance *i, lb_root root, char *out) noexcept
  {
    instance_box *b = box (i);
    out[0] = '\0';
    return guarded (b->services, "read_store_id",
                    [&]
                      {
                        std::string id;
                        const status s = b->impl->read_store_id (root, id);
                        if (s != status::ok)
                          {
                            return s;
                          }
                        if (id.size () >= LB_STORE_ID_MAX)
                          {
                            return status::io;
                          }
                        std::memcpy (out, id.c_str (), id.size () + 1);
                        return s;
                      });
  }

  static lb_status
  write_store_id (lb_instance *i, lb_root root, const char *id,
                  lb_put_mode mode) noexcept
  {
    instance_box *b = box (i);
    return guarded (b->services, "write_store_id",
                    [&] { return b->impl->write_store_id (root, id, mode); });
  }

  static const lb_plugin_api *
  entry (std::uint32_t host_abi, const char *name,
         const char *version) noexcept
  {
    static const lb_plugin_api api = { LB_PLUGIN_ABI,  sizeof (lb_plugin_api),
                                       name,           version,
                                       &create,        &destroy,
                                       &single_writer, &open_writer,
                                       &write,         &commit,
                                       &abort,         &open_reader,
                                       &read,          &close_reader,
                                       &stat,          &remove_body,
                                       &read_meta,     &put_meta,
                                       &remove_meta,   &list,
                                       &list_bodies,   &list_after,
                                       &read_store_id, &write_store_id };
    return host_abi == LB_PLUGIN_ABI ? &api : nullptr;
  }
};

} // namespace detail

} // namespace liteblob::sdk

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Macros
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/** Exports Class as the plugin of this shared library. */
#define LITEBLOB_PLUGIN(Class, name, version)                                 \
  extern "C" LB_PLUGIN_EXPORT const lb_plugin_api *liteblob_plugin_entry (    \
      std::uint32_t host_abi)                                                 \
  {                                                                           \
    return ::liteblob::sdk::detail::bridge<Class>::entry (host_abi, name,     \
                                                          version);           \
  }

/**
 * Defines entry function symbol for Class, for plugins compiled into the
 * host instead of loaded from a library.
 */
#define LITEBLOB_PLUGIN_BUILTIN(Class, symbol, name, version)                 \
  extern "C" const lb_plugin_api *symbol (std::uint32_t host_abi)             \
  {                                                                           \
    return ::liteblob::sdk::detail::bridge<Class>::entry (host_abi, name,     \
                                                          version);           \
  }

#endif
