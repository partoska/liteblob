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

#ifndef LITEBLOB_PLUGIN_H_
#define LITEBLOB_PLUGIN_H_

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/**
 * @file
 * The LiteBlob plugin interface: a plain C ABI, so that a plugin built with
 * one compiler, standard library or Boost version loads into a host built
 * with another.
 *
 * A plugin library exports one function,
 *
 * @code
 *   const lb_plugin_api *liteblob_plugin_entry(uint32_t host_abi);
 * @endcode
 *
 * which returns its table of functions, or NULL when it cannot serve that
 * ABI version. Plugins written in C++ use <liteblob/plugin.hpp> and the
 * LITEBLOB_PLUGIN() macro instead of filling the table by hand.
 *
 * A plugin stores two kinds of things:
 *
 *   - bodies, written and read as a stream of chunks, and
 *   - metadata, one small opaque blob per object, which the host encodes
 *     and decodes. The plugin never needs to understand it.
 *
 * The host builds safe writes out of them. A body never changes: every
 * write stores a new one under the object's UUID (lowercase, hyphenated) and
 * a version, 16 lowercase hex digits. The metadata names the version in
 * use, so putting the metadata is the one step that publishes a write, and
 * the plugin must make that step atomic: a reader gets the old blob or the
 * new one, never a mix or nothing. The host removes the body that was
 * replaced afterwards. A write that fails or is interrupted leaves at most
 * a body no metadata names, which "liteblob gc" removes.
 *
 * An empty version is the plain body of an object, as earlier versions of
 * LiteBlob stored it; a plugin without such data treats it like any other
 * version. The usual names are "<uuid>.<version>" and "<uuid>" for bodies,
 * and "<uuid>.ini" for metadata.
 *
 * Every function may be called from several threads at once, for different
 * objects or the same object; a writer or reader is used by one thread at a
 * time. Functions never throw across the boundary.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C"
{
#endif

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Macros
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

/** Version of this interface. A host loads only plugins of its version. */
#define LB_PLUGIN_ABI 2

/** Name of the function every plugin library exports. */
#define LB_PLUGIN_ENTRY "liteblob_plugin_entry"

/** Marks the entry function as exported from the plugin library. */
#if defined(_WIN32)
#define LB_PLUGIN_EXPORT __declspec (dllexport)
#else
#define LB_PLUGIN_EXPORT __attribute__ ((visibility ("default")))
#endif

  /* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
   * Types
   * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

  /** Result of every plugin function. */
  typedef enum lb_status
  {
    LB_OK = 0,
    LB_NOT_FOUND = 1,   /**< No such object, for certain. When the storage
                           cannot tell (no permission, no answer), return an
                           error such as LB_IO: the host takes what is not
                           found for removed, or for damaged. */
    LB_EXISTS = 2,      /**< There is metadata, and LB_PUT_CREATE was given. */
    LB_INVALID = 3,     /**< Bad argument, e.g. a malformed id or option. */
    LB_IO = 4,          /**< Storage failure; details go to the host log. */
    LB_UNSUPPORTED = 5, /**< The plugin cannot do this. */
    LB_INTERNAL = 6,    /**< Anything else, e.g. out of memory. */
    LB_CONFLICT = 7,    /**< The metadata is not the revision expected. */
    LB_UNCERTAIN = 8    /**< put_meta() failed, but may have stored the blob or
                           may still do so, e.g. a request without an answer. */
  } lb_status;

  /** Levels of lb_host.log. */
  typedef enum lb_log_level
  {
    LB_LOG_DEBUG = 0,
    LB_LOG_INFO = 1,
    LB_LOG_WARN = 2,
    LB_LOG_ERROR = 3
  } lb_log_level;

  /** What put_meta() does about metadata that is there already. */
  typedef enum lb_put_mode
  {
    LB_PUT_REPLACE = 0, /**< Create the metadata or replace it. */
    LB_PUT_CREATE = 1   /**< Create it; LB_EXISTS if it is there already. */
  } lb_put_mode;

  /** The two locations of a store. */
  typedef enum lb_root
  {
    LB_ROOT_STORE = 0, /**< Where the bodies are (lb_config.store). */
    LB_ROOT_META = 1   /**< Where the metadata is (lb_config.meta). */
  } lb_root;

/** Room for the revision of a metadata blob, with its NUL. */
#define LB_REVISION_MAX 128

/** Room for the id of a store, with its NUL. */
#define LB_STORE_ID_MAX 64

/** lb_stat.size of a body whose size the storage does not tell. */
#define LB_SIZE_UNKNOWN UINT64_MAX

  /** Services of the host, valid for the lifetime of the plugin instance. */
  typedef struct lb_host
  {
    uint32_t abi; /**< LB_PLUGIN_ABI of the host. */
    void *ctx;    /**< Passed back to every function below. */

    /** Writes a line to the host log; message is NUL-terminated UTF-8. */
    void (*log) (void *ctx, lb_log_level level, const char *message);
  } lb_host;

  /** One key=value option, e.g. from --option fsync=true on the command line.
   */
  typedef struct lb_option
  {
    const char *key;   /**< Option name. */
    const char *value; /**< Option value. */
  } lb_option;

  /** What a store is opened for. */
  typedef enum lb_open_mode
  {
    LB_OPEN_NORMAL = 0, /**< Reading and writing; may create a new store. */
    LB_OPEN_READ = 1,   /**< Only looking: create(), too, must not change
                           anything in the storage, not even clean up. */
    LB_OPEN_ADOPT = 2   /**< Like normal, but the host will accept locations
                           that do not show that they belong together. They
                           have to be there already. */
  } lb_open_mode;

  /** Configuration of a plugin instance; valid only during create(). */
  typedef struct lb_config
  {
    const char *store; /**< Object storage name (meaning is the plugin's). */
    const char *meta;  /**< Metadata storage name. */
    const lb_option *options; /**< Plugin options. */
    size_t option_count;      /**< Number of options. */
    lb_open_mode mode;        /**< What the store is opened for. */
  } lb_config;

  /** Size and modification time of a stored body. */
  typedef struct lb_stat
  {
    uint64_t size;    /**< Size of the body in bytes, or LB_SIZE_UNKNOWN. The
                         host takes a body of another size than its metadata
                         says for damaged, and reads a body of unknown size
                         to measure it wherever it checks one (sync and gc
                         read every such body whole). */
    int64_t mtime_ms; /**< Milliseconds since the Unix epoch, UTC. */
  } lb_stat;

  /** Receives bytes, e.g. a metadata blob. Returns 0 to go on, anything else
   * to stop. */
  typedef int (*lb_sink) (void *user, const void *data, size_t size);

  /** Receives one object id during a listing. Returns 0 to go on, anything
   * else to stop. */
  typedef int (*lb_list_fn) (void *user, const char *id);

  /** Receives one stored body during a listing: its object, its version
   * (empty for a plain body) and when it was written, in milliseconds since
   * the Unix epoch. Returns 0 to go on, anything else to stop. */
  typedef int (*lb_body_fn) (void *user, const char *id, const char *version,
                             int64_t mtime_ms);

  /** Opaque handles owned by the plugin. */
  typedef struct lb_instance lb_instance;
  typedef struct lb_writer lb_writer; /**< A body being written. */
  typedef struct lb_reader lb_reader; /**< A body being read. */

  /** The functions of a plugin. Fields may be added at the end in later minor
   * versions; struct_size tells the host how many there are. */
  typedef struct lb_plugin_api
  {
    uint32_t abi;         /**< LB_PLUGIN_ABI the plugin was built for. */
    uint32_t struct_size; /**< sizeof(lb_plugin_api) of the plugin. */
    const char *name;     /**< Short name, e.g. "fs". */
    const char *version;  /**< Plugin version, e.g. "2.0.0". */

    /** Creates an instance. On failure returns NULL and writes a readable,
     * NUL-terminated reason into error (at most error_size bytes). */
    lb_instance *(*create) (const lb_host *host, const lb_config *config,
                            char *error, size_t error_size);

    /** Destroys an instance; no writer or reader of it is still open. */
    void (*destroy) (lb_instance *instance);

    /** Not 0 when only one process at a time can write to this store: the
     * plugin keeps others out, or its storage cannot replace conditionally.
     * The host then serves what it has cached without asking; otherwise it
     * looks at the metadata first, as another host may have changed it. */
    int (*single_writer) (lb_instance *instance);

    /** Starts writing the body of an object under a new version. */
    lb_status (*open_writer) (lb_instance *instance, const char *id,
                              const char *version, lb_writer **writer);

    /** Appends a chunk to the body. */
    lb_status (*write) (lb_writer *writer, const void *data, size_t size);

    /** Stores the whole body under its id and version, as durably as the
     * plugin can, and frees the writer whatever the result. The host puts
     * metadata that names the body only after LB_OK. */
    lb_status (*commit) (lb_writer *writer);

    /** Discards the writer and everything written to it. */
    void (*abort) (lb_writer *writer);

    /** Opens a body for reading from offset on; LB_NOT_FOUND when there is
     * none of that version. An open reader should go on when the body is
     * removed. */
    lb_status (*open_reader) (lb_instance *instance, const char *id,
                              const char *version, uint64_t offset,
                              lb_reader **reader);

    /** Reads up to capacity bytes; *size 0 means the end of the body. */
    lb_status (*read) (lb_reader *reader, void *buffer, size_t capacity,
                       size_t *size);

    /** Frees a reader. */
    void (*close_reader) (lb_reader *reader);

    /** Size and modification time of a body; LB_NOT_FOUND when there is
     * none of that version. */
    lb_status (*stat) (lb_instance *instance, const char *id,
                       const char *version, lb_stat *stat);

    /** Deletes a body; LB_NOT_FOUND when there is none of that version, or
     * LB_OK when the storage does not tell. */
    lb_status (*remove_body) (lb_instance *instance, const char *id,
                              const char *version);

    /** Hands the metadata blob to sink; LB_NOT_FOUND when the object has
     * none, LB_IO when that cannot be told. revision (LB_REVISION_MAX bytes)
     * receives a NUL-terminated token that changes with every put, e.g. an
     * ETag, or stays empty when the plugin cannot replace conditionally. */
    lb_status (*read_meta) (lb_instance *instance, const char *id,
                            lb_sink sink, void *user, char *revision);

    /** Stores the metadata blob in one atomic step. With LB_PUT_CREATE,
     * LB_EXISTS when there is one already, also when another process was
     * quicker. With LB_PUT_REPLACE and a non-empty revision, LB_CONFLICT
     * when the blob there is not of that revision any more, or is gone;
     * without one, replaces whatever is there. LB_UNCERTAIN when the blob
     * may have been stored all the same: the host looks, and keeps the new
     * body. After any other error the old blob must still be there. */
    lb_status (*put_meta) (lb_instance *instance, const char *id,
                           const void *meta, size_t meta_size,
                           lb_put_mode mode, const char *revision);

    /** Deletes the metadata; LB_NOT_FOUND when there is none, or LB_OK when
     * the storage does not tell. With a non-empty revision, LB_CONFLICT when
     * the blob there is of another one: a host that decided on what it read
     * must not delete what another one has published since. */
    lb_status (*remove_meta) (lb_instance *instance, const char *id,
                              const char *revision);

    /** Calls fn once with every id that has metadata or a plain body, in no
     * particular order. LB_IO when the listing is not complete. */
    lb_status (*list) (lb_instance *instance, lb_list_fn fn, void *user);

    /** Calls fn with every stored body, in no particular order. LB_IO when
     * the listing is not complete. */
    lb_status (*list_bodies) (lb_instance *instance, lb_body_fn fn,
                              void *user);

    /** Optional, for storage that lists in id order from any point on: like
     * list, but in ascending order and only with ids greater than after, at
     * a cost that does not grow with what comes before them. after is empty
     * or the beginning of an id, up to a whole one; fn may also get the id
     * equal to it. NULL or LB_UNSUPPORTED when the plugin cannot do this:
     * the host then uses list and keeps the ids for a while. */
    lb_status (*list_after) (lb_instance *instance, const char *after,
                             lb_list_fn fn, void *user);

    /** Optional: reads the store id kept in one of the two locations into id
     * (LB_STORE_ID_MAX bytes, NUL-terminated); LB_NOT_FOUND when there is
     * none. The host puts the same id into both and compares them when a
     * store opens, so that bodies are never judged by the metadata of
     * another store. What is in it is the host's business: keep it as it
     * is. NULL or LB_UNSUPPORTED when the plugin keeps none. */
    lb_status (*read_store_id) (lb_instance *instance, lb_root root, char *id);

    /** Optional, with read_store_id: keeps the store id in a location, e.g.
     * in a file named ".store-id". With LB_PUT_CREATE, LB_EXISTS when there
     * is one already. LB_UNSUPPORTED when the store is only read. */
    lb_status (*write_store_id) (lb_instance *instance, lb_root root,
                                 const char *id, lb_put_mode mode);
  } lb_plugin_api;

  /** Signature of liteblob_plugin_entry(). */
  typedef const lb_plugin_api *(*lb_plugin_entry_fn) (uint32_t host_abi);

#ifdef __cplusplus
}
#endif

#endif
