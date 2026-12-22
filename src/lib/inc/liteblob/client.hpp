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

#ifndef LITEBLOB_CLIENT_HPP_
#define LITEBLOB_CLIENT_HPP_

/**
 * @file
 * liteblob::client talks to a LiteBlob server over HTTP, with the same
 * shapes as liteblob::store: bodies stream both ways, results are
 * result<T>, metadata is object_info.
 *
 * @code
 * liteblob::client_config cfg;
 * cfg.url = "http://127.0.0.1:8081";
 * auto c = liteblob::client::open(cfg).value();
 * auto info = c.create("hello").value();
 * std::string body = c.get(info.id).value().read_all().value();
 * @endcode
 *
 * A client keeps one connection open between requests and is not
 * thread-safe: use one per thread. A download holds the connection until
 * it is read to the end; starting another request first abandons it.
 * Plain HTTP only; put a TLS proxy in front of the server for HTTPS.
 */

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <cstddef>
#include <cstdint>
#include <functional>
#include <liteblob/result.hpp>
#include <liteblob/store.hpp>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Declarations
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

/** Where and how a client connects. */
struct client_config
{
  /** http://host[:port][/prefix]; the port defaults to 80. */
  std::string url = "http://127.0.0.1:8081";

  /** Sent as Authorization: Bearer TOKEN when not empty. */
  std::string token;

  /** Gives up on a request when the server stays silent this long. */
  unsigned int timeout_ms = 30000;

  /** Upload chunk size in bytes. */
  std::size_t buffer = 256 * 1024;
};

/** What to send along with a body to a server. */
struct client_write_options
{
  tag_map tags;                 /**< Tags of the object; names ignore case. */
  std::string content_type;     /**< Media type; empty for none. */
  std::string content_encoding; /**< Content encoding; empty for none. */
  std::string filename; /**< As validate_filename() allows; empty for none. */

  /** The body's expected SHA-256 (lowercase hex), sent as Content-Digest:
   * the server stores nothing when the body has another one (400). */
  std::string sha256;

  /** Replace only while the object has this ETag (If-Match); a mismatch
   * fails with errc::precondition. Empty for no condition. The ETag
   * "damaged" (with its quotes) stands for any damaged object. For put()
   * only: create() refuses it with errc::invalid. */
  std::string if_match;
};

/** Which objects client::list() returns. */
struct list_query
{
  tag_map tags;          /**< Only objects with all of these tags. */
  std::string after;     /**< Start after this id. */
  std::size_t limit = 0; /**< Page size; 0 means the server's default. */

  /** Have the server look at the body of every object, too, instead of
   * taking the word of its metadata. Objects that cannot be read are then in
   * list_page::damaged instead of failing the whole listing. */
  bool check = false;
};

/** One page of a listing. */
struct list_page
{
  std::vector<object_info> objects; /**< The objects, sorted by id. */

  /** With list_query::check: ids of objects whose metadata or body cannot be
   * read, or do not fit together. */
  std::vector<std::string> damaged;
  std::string next; /**< The id to continue after; empty on the last page. */
};

/**
 * Supplies an upload body, piece by piece.
 *
 * @param buffer   Where to put the next bytes.
 * @param capacity Size of buffer.
 * @return Bytes written into buffer, 0 at the end; an error aborts the
 *         upload with it. Nothing is stored then, nor when the source gives
 *         more or fewer bytes than a size given with it: with a size, the
 *         last bytes go out only after the source has said that it ended.
 */
using body_source
    = std::function<result<std::size_t> (char *buffer, std::size_t capacity)>;

/** A connection to a LiteBlob server. A GET or HEAD that loses its
 * connection before any answer is sent again once; a change never is, since
 * the server may have made it and somebody else another one since. Such a
 * change fails with errc::io, and may or may not have been made. */
class client
{
public:
  /** A body being received; read it to the end before the next request. */
  class download
  {
  public:
    /** Movable, not copyable. */
    download (download &&) noexcept;
    /** Movable, not copyable. */
    download &operator= (download &&) noexcept;
    ~download ();

    /** @return Metadata from the response headers. created_ms is not sent
     * in headers and stays 0. */
    const object_info &info () const;

    /** @return Bytes not read yet. */
    std::uint64_t remaining () const;

    /**
     * Reads the next bytes.
     *
     * @param buffer   Where to put them.
     * @param capacity Size of buffer.
     * @return Bytes read, 0 at the end; an error when the connection
     *         breaks or another request has started.
     */
    result<std::size_t> read (void *buffer, std::size_t capacity);

    /** @return The rest of the body, in memory. */
    result<std::string> read_all ();

  private:
    friend class client;
    struct impl;
    explicit download (std::unique_ptr<impl> p);
    std::unique_ptr<impl> _impl;
  };

  /**
   * Makes a client; it connects on the first request.
   *
   * @param cfg Server URL, token and timeouts.
   * @return The client; errc::invalid for a malformed URL or credentials
   *         in it, errc::unsupported for https://.
   */
  static result<client> open (const client_config &cfg);

  /** Movable, not copyable. */
  client (client &&) noexcept;
  /** Movable, not copyable. */
  client &operator= (client &&) noexcept;
  ~client ();

  /**
   * Stores a new object under a new id (POST /).
   *
   * @param data    The whole body.
   * @param options Tags, content type and conditions.
   * @return The new object's metadata.
   */
  result<object_info> create (std::string_view data,
                              const client_write_options &options = {});

  /**
   * Stores a new object under a new id, streaming its body (POST /).
   *
   * @param body    Supplies the body.
   * @param size    Size of the body; without it the body is sent chunked.
   * @param options Tags, content type and conditions.
   * @return The new object's metadata.
   */
  result<object_info> create (const body_source &body,
                              std::optional<std::uint64_t> size,
                              const client_write_options &options = {});

  /**
   * Creates or replaces an object (PUT /ID).
   *
   * @param id      UUID of the object.
   * @param data    The whole body.
   * @param options Tags, content type and conditions.
   * @param mode    write_mode::create fails with errc::exists when the
   *                object is there already.
   * @return The object's metadata.
   */
  result<object_info> put (std::string_view id, std::string_view data,
                           const client_write_options &options = {},
                           write_mode mode = write_mode::replace);

  /**
   * Creates or replaces an object, streaming its body (PUT /ID).
   *
   * @param id      UUID of the object.
   * @param body    Supplies the body.
   * @param size    Size of the body; without it the body is sent chunked.
   * @param options Tags, content type and conditions.
   * @param mode    write_mode::create fails with errc::exists when the
   *                object is there already.
   * @return The object's metadata.
   */
  result<object_info> put (std::string_view id, const body_source &body,
                           std::optional<std::uint64_t> size,
                           const client_write_options &options = {},
                           write_mode mode = write_mode::replace);

  /**
   * @param id UUID of the object.
   * @return The object's metadata (HEAD /ID), or errc::not_found.
   */
  result<object_info> head (std::string_view id);

  /**
   * Starts receiving an object (GET /ID).
   *
   * @param id     UUID of the object.
   * @param offset First byte; with length, sent as a Range header.
   * @param length Most bytes; all that follow offset by default.
   * @return The download, or errc::not_found.
   */
  result<download> get (std::string_view id, std::uint64_t offset = 0,
                        std::optional<std::uint64_t> length = std::nullopt);

  /**
   * Changes tags, keeping the others (PATCH /ID).
   *
   * @param id     UUID of the object.
   * @param set    Tags to add or change.
   * @param remove Names of tags to remove.
   * @param if_match Change only while the object has this ETag; a mismatch
   *                 fails with errc::precondition. Empty for no condition.
   * @return The updated metadata.
   */
  result<object_info> update_tags (std::string_view id, const tag_map &set,
                                   const std::vector<std::string> &remove = {},
                                   std::string_view if_match = {});

  /**
   * Deletes an object (DELETE /ID).
   *
   * @param id       UUID of the object.
   * @param if_match Delete only while the object has this ETag; a mismatch
   *                 fails with errc::precondition. Empty for no condition.
   * @return Success or errc::not_found.
   */
  result<void> remove (std::string_view id, std::string_view if_match = {});

  /**
   * @param query Tag filter, start and page size.
   * @return One page of the listing.
   */
  result<list_page> list (const list_query &query = {});

  /**
   * Walks every page of the listing.
   *
   * @param query Tag filter, start and page size. With list_query::check a
   *              damaged object ends the walk with errc::damaged.
   * @param fn    Called with each object; return false to stop.
   */
  result<void> list (const list_query &query,
                     const std::function<bool (const object_info &)> &fn);

  /**
   * The address of an object on this server, for other HTTP clients. It
   * never holds the token: a server that asks for one still does.
   *
   * @param id UUID of the object; not looked up.
   * @return client_config::url without trailing slashes, "/" and the id.
   */
  std::string url (std::string_view id) const;

  /** @return The server's GET /_/info answer, as JSON text. */
  result<std::string> info ();

  /**
   * Has the server check that its store is complete, with GET /_/check; see
   * store::confirm(). It may take the server a while, so this waits for the
   * answer for 5 minutes, or client_config::timeout_ms when that is longer.
   *
   * @return Success, errc::unsupported when the store is not marked or the
   *         server is too old to tell, or why it is not complete.
   */
  result<void> confirm ();

private:
  struct impl;
  explicit client (std::shared_ptr<impl> p);
  std::shared_ptr<impl> _impl;
};

} // namespace liteblob

#endif
