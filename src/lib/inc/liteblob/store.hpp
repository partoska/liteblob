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

#ifndef LITEBLOB_STORE_HPP_
#define LITEBLOB_STORE_HPP_

/**
 * @file
 * The object store: streaming access to objects through a storage plugin,
 * in-process, without HTTP. The server and the command line tool use only
 * this API.
 *
 * @code
 * liteblob::config cfg;
 * cfg.store = "data/store";
 * cfg.meta = "data/meta";
 * auto st = liteblob::store::open(cfg).value();
 *
 * liteblob::write_options opts;
 * opts.tags = {{"kind", "photo"}};
 * opts.content_type = "image/jpeg";
 * auto up = st->create(opts).value();
 * up.write(chunk1).value();
 * up.write(chunk2).value();
 * liteblob::object_info info = up.commit().value();  // info.id, info.sha256
 *
 * auto down = st->get(info.id).value();
 * char buf[65536];
 * while (std::size_t n = down.read(buf, sizeof buf).value()) {
 *   // Use buf[0, n).
 * }
 * @endcode
 */

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <cstddef>
#include <cstdint>
#include <functional>
#include <liteblob/config.hpp>
#include <liteblob/result.hpp>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Types
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

/** Tags of an object, by name; names and values as util.hpp allows. */
using tag_map = std::map<std::string, std::string>;

/** Everything known about a stored object. */
struct object_info
{
  std::string id;               /**< Lowercase hyphenated UUID. */
  std::uint64_t size = 0;       /**< Size of the body in bytes. */
  std::string content_type;     /**< Media type; empty when unknown. */
  std::string content_encoding; /**< E.g. gzip; empty when none. */
  std::string filename;         /**< UTF-8, no path; empty when none. */
  std::int64_t created_ms = 0;  /**< Milliseconds since the Unix epoch. */
  std::int64_t modified_ms = 0; /**< Last change, body or tags. */
  std::string sha256;           /**< Lowercase hex; empty if not computed. */
  /** Opaque token (16 lowercase hex digits) that changes with every write
   * of the object, body or tags; the ETag is made of it. Empty for objects
   * stored without one. */
  std::string version;
  tag_map tags; /**< The object's tags; names are lowercase. */
};

/**
 * A condition on the current state of an object, checked atomically with
 * the change it guards: within this process always, and against other
 * processes when the storage can replace and delete conditionally. It runs
 * again when one of them was quicker.
 *
 * @param current The object's metadata, or errc::not_found.
 * @return Success to allow the change, or an error (usually
 *         errc::precondition) to refuse it; the change then fails with it.
 */
using precondition
    = std::function<result<void> (const result<object_info> &current)>;

/** What to store along with a body. */
struct write_options
{
  /** Tags of the new object. Names ignore case and are stored lowercase;
   * two names that differ only in case are an error. */
  tag_map tags;
  std::string content_type;     /**< Media type; empty for none. */
  std::string content_encoding; /**< Content encoding; empty for none. */
  std::string filename; /**< As validate_filename() allows; empty for none. */

  /** The body's expected SHA-256 (lowercase hex), or empty: commit() fails
   * with errc::invalid and stores nothing when the body has another one. */
  std::string sha256;

  /** Without content_type, guess one from the first bytes (see
   * sniff_content_type()). */
  bool sniff = false;

  /** Checked just before commit() makes the object visible. */
  precondition check;

  /** Only replace an object that is damaged: commit() looks again at its
   * metadata and body, and fails with errc::precondition when there is
   * nothing to repair, for example because somebody else has done it.
   * store::create() refuses it with errc::invalid. */
  bool repair = false;
};

/** How store::put() treats an existing object. */
enum class write_mode
{
  replace, /**< Create or replace. */
  create   /**< Create only; commit() fails with errc::exists otherwise. */
};

/** What store::head() does about the body of an object. */
enum class body_check
{
  none,   /**< Takes the word of the metadata: one look at the storage less,
             which listings of many objects do without. */
  normal, /**< Looks whether it is there, with the size the metadata says,
             unless the object is cached. Where the storage does not tell
             the size, reads the whole body to measure it. */
  storage /**< The same, but always in the storage. */
};

class store;

/**
 * Streams one object into the store: write() any number of chunks, then
 * commit(). Nothing is visible before commit(); destroying an upload that
 * was not committed discards it. Not thread-safe; move it between threads
 * freely.
 */
class upload
{
public:
  /** Movable, not copyable. */
  upload (upload &&) noexcept;
  /** Movable, not copyable. */
  upload &operator= (upload &&) noexcept;
  ~upload ();

  /** @return The id the object is stored under. */
  const std::string &id () const;

  /** @return Bytes written so far. */
  std::uint64_t size () const;

  /**
   * Appends a chunk. Past config::limit the upload is aborted.
   *
   * @param data Bytes to append.
   * @param size Number of bytes.
   * @return Success, errc::too_large past the limit, or a storage error.
   */
  result<void> write (const void *data, std::size_t size);

  /** Appends a chunk; see write(const void*, std::size_t). */
  result<void>
  write (std::string_view data)
  {
    return write (data.data (), data.size ());
  }

  /**
   * Stores body and metadata as one object; readers see the old object or
   * the new one, never a mix.
   *
   * @return The new object's metadata; errc::exists in write_mode::create
   *         when the object is there, or the precondition's error.
   */
  result<object_info> commit ();

  /** @return True when commit() replaced an existing object. */
  bool replaced () const;

  /** Discards everything written. */
  void abort ();

private:
  friend class store;
  struct impl;
  explicit upload (std::unique_ptr<impl> p);
  std::unique_ptr<impl> _impl;
};

/**
 * Streams one object, or a range of it, out of the store. The download
 * keeps the version it opened, even if the object changes meanwhile. Not
 * thread-safe.
 */
class download
{
public:
  /** Movable, not copyable. */
  download (download &&) noexcept;
  /** Movable, not copyable. */
  download &operator= (download &&) noexcept;
  ~download ();

  /** @return The object's metadata; size is the whole object's size. */
  const object_info &info () const;

  /** @return First byte this download delivers. */
  std::uint64_t offset () const;

  /** @return Number of bytes this download delivers. */
  std::uint64_t length () const;

  /** @return Bytes not yet read. */
  std::uint64_t remaining () const;

  /**
   * Reads the next bytes.
   *
   * @param buffer   Where to put them.
   * @param capacity Size of buffer.
   * @return Bytes read, 0 at the end; or a storage error.
   */
  result<std::size_t> read (void *buffer, std::size_t capacity);

  /** @return Everything that remains, in memory. */
  result<std::string> read_all ();

private:
  friend class store;
  struct impl;
  explicit download (std::unique_ptr<impl> p);
  std::unique_ptr<impl> _impl;
};

/** Settings of store::sweep(). */
struct sweep_options
{
  /** Leaves bodies younger than this alone: another process may be about to
   * publish them. Uploads of this process are safe whatever the age, so use
   * a small one only when no other process writes to the store.
   * Milliseconds. */
  std::int64_t min_age_ms = 24ll * 60 * 60 * 1000;
  bool dry_run = false; /**< Only counts and reports. */
  /** Called with a line per body removed, may be empty. */
  std::function<void (std::string_view)> report;
};

/** What store::sweep() did. */
struct sweep_result
{
  std::uint64_t bodies = 0;         /**< Bodies in the store. */
  std::uint64_t removed = 0;        /**< Removed, or found in a dry run. */
  std::uint64_t bytes = 0;          /**< Size of the removed bodies. */
  std::uint64_t unsized_bodies = 0; /**< Removed bodies that are not in bytes,
                                       since the storage does not tell their
                                       size. */
  std::uint64_t failed = 0; /**< Could not be checked or removed, or belong
                               to a damaged object. */
};

/**
 * Objects in a storage plugin. Safe to use from several threads at once;
 * uploads and downloads keep the plugin alive after the store is gone.
 */
class store
{
public:
  /**
   * Opens a store.
   *
   * @param cfg Settings; cfg.plugin is a built-in name ("fs"), a short
   *            name of a plugin library ("s3" for libs3-liteblob.so) or a
   *            path to one.
   * @return The store, or errc::invalid / errc::unsupported with the reason
   *         the plugin could not start.
   */
  static result<std::shared_ptr<store>> open (const config &cfg);

  ~store ();
  store (const store &) = delete;
  store &operator= (const store &) = delete;

  /** @return Name the plugin reports, e.g. "fs". */
  const std::string &plugin_name () const;

  /** @return Version the plugin reports. */
  const std::string &plugin_version () const;

  /** @return Whether both locations are marked as one store, as opening a
   *         store for writing does. Without marks, an empty one may just as
   *         well be a volume that is not mounted. */
  bool marked () const;

  /**
   * Checks that what this store does not list is not there, before anything
   * is deleted elsewhere because of that: both locations still have to carry
   * the marks they had when the store was opened, and no file of an object
   * may lie where no lookup finds it. Lists all bodies.
   *
   * @return Success, errc::unsupported for a store that is not marked(), or
   *         errc::io when the marks have changed, or files are misplaced or
   *         cannot be listed.
   */
  result<void> confirm ();

  /**
   * Starts a new object under a fresh id from new_id().
   *
   * @param options Tags, content type and a precondition.
   * @return The upload; errc::invalid for tags or a content type the
   *         configuration does not allow.
   */
  result<upload> create (write_options options = {});

  /**
   * Starts storing an object under a given id.
   *
   * @param id      UUID of the object.
   * @param options Tags, content type and a precondition.
   * @param mode    Whether an existing object may be replaced.
   * @return The upload, or errc::invalid for a bad id or tags.
   */
  result<upload> put (std::string_view id, write_options options = {},
                      write_mode mode = write_mode::replace);

  /**
   * @param id   UUID of the object.
   * @param body How sure to be of the body.
   * @return The object's metadata, errc::not_found, errc::damaged when the
   *         metadata is damaged or the body it names is missing or of
   *         another size, or errc::io when the storage cannot tell.
   */
  result<object_info> head (std::string_view id,
                            body_check body = body_check::normal);

  /**
   * Opens an object for reading.
   *
   * @param id     UUID of the object.
   * @param offset First byte to read.
   * @param length Most bytes to read; all that follow offset by default.
   * @return The download, errc::not_found, or errc::invalid for an offset
   *         past the end.
   */
  result<download> get (std::string_view id, std::uint64_t offset = 0,
                        std::optional<std::uint64_t> length = std::nullopt);

  /**
   * Changes tags, keeping the others.
   *
   * @param id     UUID of the object.
   * @param set    Tags to add or change.
   * @param remove Names of tags to remove.
   * @param check  Condition on the object, checked atomically.
   * @return The updated metadata, errc::not_found or the check's error.
   */
  result<object_info> update_tags (std::string_view id, const tag_map &set,
                                   const std::vector<std::string> &remove = {},
                                   const precondition &check = {});

  /**
   * Deletes an object.
   *
   * @param id    UUID of the object.
   * @param check Condition on the object, checked atomically.
   * @return Success, errc::not_found or the check's error.
   */
  result<void> remove (std::string_view id, const precondition &check = {});

  /**
   * Visits every object id, in no particular order.
   *
   * @param fn Called with each id; return false to stop.
   */
  result<void> list (const std::function<bool (std::string_view)> &fn);

  /** @return All object ids, sorted (UUIDv7 ids sort by creation). */
  result<std::vector<std::string>> list ();

  /**
   * One page of the sorted ids. The first page (after is empty) always asks
   * the storage. Unless the storage can list from any id on, later pages come
   * from ids kept from that listing for up to a minute: they follow what this
   * process creates and removes, other changes show with the next listing.
   *
   * @param after Only ids greater than this; empty starts at the first.
   * @param max   Most ids to return.
   * @return The ids, sorted; fewer than max only at the end.
   */
  result<std::vector<std::string>> list (std::string_view after,
                                         std::size_t max);

  /**
   * Removes bodies that belong to no object: what writes leave behind when
   * they are interrupted, or when the storage fails while they clean up.
   * Such bodies are never served; they only take space.
   *
   * The marks of a marked() store are read again before each removal, so
   * nothing goes once its metadata is not the one it was opened with.
   *
   * @param options What to remove.
   * @return What was found and removed, or why the bodies could not be
   *         listed; errc::io when the marks have changed, after which
   *         nothing more is removed.
   */
  result<sweep_result> sweep (const sweep_options &options = {});

  /**
   * Checks tags against the configured limits.
   *
   * @param tags Tags to check.
   * @return Success, or errc::invalid explaining the first problem.
   */
  result<void> validate_tags (const tag_map &tags) const;

private:
  struct impl;
  explicit store (std::unique_ptr<impl> p);
  std::unique_ptr<impl> _impl;
};

/**
 * Makes a new UUID, version 7 (RFC 9562): 48 bits of Unix time in
 * milliseconds, a 12-bit counter, so that ids made within one millisecond
 * still sort in creation order, and 62 random bits.
 *
 * @return The id, lowercase and hyphenated.
 */
std::string new_id ();

/**
 * Guesses a media type from the first bytes of an object by their magic
 * numbers (images, audio, video, documents, archives), or as
 * "text/plain; charset=utf-8" for printable UTF-8. Never guesses HTML, SVG,
 * XML or scripts.
 *
 * @param head The first bytes; a few hundred are enough.
 * @return The media type; application/octet-stream when unknown.
 */
std::string sniff_content_type (std::string_view head);

} // namespace liteblob

#endif
