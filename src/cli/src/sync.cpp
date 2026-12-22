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

// liteblob sync: makes one store hold what another holds. Either side is a
// server (http://...), a data directory with store/ and meta/ (fs), or a
// config file (*.ini, any plugin). Bodies stream from one side to the
// other; nothing is held in memory.

#include <algorithm>
#include <filesystem>
#include <format>
#include <iterator>
#include <liteblob/liteblob.hpp>
#include <map>
#include <memory>
#include <set>
#include <vector>

#include "backend.hpp"
#include "commands.hpp"
#include "http_util.hpp"
#include "json.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Endpoints
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace cli
{

namespace
{

namespace fs = std::filesystem;
using liteblob::errc;
using liteblob::fail;
using liteblob::object_info;
using liteblob::result;

constexpr std::size_t CHUNK = 256 * 1024;

std::string
normal_type (const std::string &t)
{
  return t == "application/octet-stream" ? std::string () : t;
}

// An open body with the metadata of the same version.
struct reader
{
  virtual ~reader () = default;
  virtual const object_info &info () const = 0;
  virtual result<std::size_t> read (char *buffer, std::size_t capacity) = 0;
};

template <class Download> struct download_reader : reader
{
  explicit download_reader (Download d)
      : down (std::move (d)), about (down.info ())
  {
  }
  const object_info &
  info () const override
  {
    return about;
  }
  result<std::size_t>
  read (char *buffer, std::size_t capacity) override
  {
    return down.read (buffer, capacity);
  }
  Download down;
  object_info about;
};

// What an endpoint has. The bodies were looked at as well: metadata alone
// would pass an object off as unchanged that is not there any more.
struct listing
{
  std::vector<object_info> objects;
  std::vector<std::string> damaged; // For sure, not only out of reach.
};

// What a write may find in the destination: the object as it was listed, or
// none. Another one was written by someone else since.
struct expected
{
  const object_info *listed = nullptr;
  bool damaged = false; // There is one, and it still has to be no good.
};

struct endpoint
{
  virtual ~endpoint () = default;
  virtual result<listing> list () = 0;
  virtual result<object_info> head (const std::string &id) = 0;

  // Whether what this does not list is surely not there: a volume may not be
  // mounted, or be gone by now. Asked right before objects are deleted.
  virtual result<void>
  confirm ()
  {
    return fail (errc::unsupported, "it cannot tell");
  }

  // Opens the object that was listed as info.
  virtual result<std::unique_ptr<reader>> open (const object_info &listed) = 0;

  // Whether writes here keep the content type they are given, and whether
  // they guess one when there is none.
  virtual bool
  keeps_types () const
  {
    return true;
  }
  virtual bool
  guesses_types () const
  {
    return false;
  }

  // Stores the body r reads with the metadata of r's version. The
  // destination checks the body against that metadata's size and SHA-256
  // before it publishes anything, so a mismatch keeps what it had.
  // Like the other changes, it fails with errc::precondition when the
  // object is not the expected one any more.
  virtual result<object_info> write (reader &r, const expected &there) = 0;
  virtual result<void> retag (const object_info &listed,
                              const liteblob::tag_map &set,
                              const std::vector<std::string> &remove) = 0;

  virtual result<void> remove (const object_info &listed) = 0;
};

// The object that was listed, in a condition on it.
liteblob::precondition
unchanged (const object_info &listed)
{
  return [tag = liteblob::http_util::etag (listed)] (
             const result<object_info> &now) -> result<void>
           {
             if (!now)
               {
                 return now.err ();
               }
             if (liteblob::http_util::etag (*now) != tag)
               {
                 return fail (errc::precondition, "it is another version now");
               }
             return {};
           };
}

template <class Options>
Options
options_of (const object_info &src)
{
  Options o;
  o.tags = src.tags;
  o.content_type = normal_type (src.content_type);
  o.content_encoding = src.content_encoding;
  o.filename = src.filename;
  o.sha256 = src.sha256;
  return o;
}

// Passes on at most size bytes of a reader and fails when it has another
// number of them.
result<std::size_t>
read_exactly (reader &r, std::uint64_t size, std::uint64_t &done, char *buffer,
              std::size_t capacity)
{
  const std::size_t want = static_cast<std::size_t> (
      std::min<std::uint64_t> (capacity, size - done));
  if (want == 0)
    {
      char extra = 0;
      auto n = r.read (&extra, 1);
      if (!n)
        {
          return n.err ();
        }
      if (*n != 0)
        {
          return fail (errc::io, "the source has more than its "
                                     + std::to_string (size) + " bytes");
        }
      return std::size_t{ 0 };
    }
  auto n = r.read (buffer, want);
  if (!n)
    {
      return n.err ();
    }
  if (*n == 0)
    {
      return fail (errc::io, "the source ended after " + std::to_string (done)
                                 + " of its " + std::to_string (size)
                                 + " bytes");
    }
  done += *n;
  return n;
}

liteblob::write_mode
mode_for (const expected &there)
{
  return there.listed == nullptr && !there.damaged
             ? liteblob::write_mode::create
             : liteblob::write_mode::replace;
}

struct remote : endpoint
{
  remote (liteblob::client client, std::string types)
      : c (std::move (client)), types (std::move (types))
  {
  }

  bool
  keeps_types () const override
  {
    return types != "off";
  }
  bool
  guesses_types () const override
  {
    return types == "sniff";
  }

  result<listing>
  list () override
  {
    listing all;
    liteblob::list_query q;
    q.check = true;
    for (;;)
      {
        auto page = c.list (q);
        if (page.code () == errc::invalid || page.code () == errc::unsupported)
          {
            // Its answers would come from the metadata alone, and damaged
            // objects could pass for unchanged.
            return fail (errc::unsupported,
                         "the server cannot look at the bodies of the "
                         "objects it lists: update it");
          }
        if (!page)
          {
            return page.err ();
          }
        std::move (page->objects.begin (), page->objects.end (),
                   std::back_inserter (all.objects));
        all.damaged.insert (all.damaged.end (), page->damaged.begin (),
                            page->damaged.end ());
        if (page->next.empty ())
          {
            break;
          }
        q.after = page->next;
      }
    return all;
  }

  result<object_info>
  head (const std::string &id) override
  {
    return c.head (id);
  }

  result<void>
  confirm () override
  {
    return c.confirm ();
  }

  result<std::unique_ptr<reader>>
  open (const object_info &listed) override
  {
    auto d = c.get (listed.id);
    if (!d)
      {
        return d.err ();
      }
    auto r = std::make_unique<download_reader<liteblob::client::download>> (
        std::move (*d));
    // A server may send every body as application/octet-stream whatever it
    // has stored; its listing has the type, of the same version only.
    if (!listed.version.empty () && r->about.version == listed.version)
      {
        r->about.content_type = listed.content_type;
      }
    return std::unique_ptr<reader> (std::move (r));
  }

  result<object_info>
  write (reader &r, const expected &there) override
  {
    // The server checks the SHA-256 (Content-Digest) before it publishes.
    const object_info &src = r.info ();
    auto options = options_of<liteblob::client_write_options> (src);
    if (there.listed != nullptr)
      {
        options.if_match = liteblob::http_util::etag (*there.listed);
      }
    else if (there.damaged)
      {
        options.if_match = liteblob::http_util::DAMAGED_TAG;
      }
    std::uint64_t done = 0;
    return c.put (
        src.id, [&] (char *buffer, std::size_t capacity)
          { return read_exactly (r, src.size, done, buffer, capacity); },
        src.size, options, mode_for (there));
  }

  result<void>
  retag (const object_info &listed, const liteblob::tag_map &set,
         const std::vector<std::string> &remove) override
  {
    auto r = c.update_tags (listed.id, set, remove,
                            liteblob::http_util::etag (listed));
    if (!r)
      {
        return r.err ();
      }
    return {};
  }

  result<void>
  remove (const object_info &listed) override
  {
    auto r = c.remove (listed.id, liteblob::http_util::etag (listed));
    // The condition does not hold for an object that is gone either.
    if (r.code () == errc::precondition
        && c.head (listed.id).code () == errc::not_found)
      {
        return {};
      }
    return r;
  }

  liteblob::client c;
  std::string types; // The server's --content-type.
};

// A destination that does not exist yet, in a dry run: nothing is created.
struct nothing : endpoint
{
  result<listing>
  list () override
  {
    return listing{};
  }
  result<object_info>
  head (const std::string &) override
  {
    return fail (errc::not_found, "empty");
  }
  result<std::unique_ptr<reader>>
  open (const object_info &) override
  {
    return fail (errc::not_found, "empty");
  }
  result<object_info>
  write (reader &, const expected &) override
  {
    return fail (errc::unsupported, "dry run");
  }
  result<void>
  retag (const object_info &, const liteblob::tag_map &,
         const std::vector<std::string> &) override
  {
    return fail (errc::unsupported, "dry run");
  }
  result<void>
  remove (const object_info &) override
  {
    return fail (errc::unsupported, "dry run");
  }
};

struct local : endpoint
{
  explicit local (std::shared_ptr<liteblob::store> st) : st (std::move (st)) {}

  result<void>
  confirm () override
  {
    return st->confirm ();
  }

  result<listing>
  list () override
  {
    auto ids = st->list ();
    if (!ids)
      {
        return ids.err ();
      }
    listing all;
    all.objects.reserve (ids->size ());
    for (const auto &id : *ids)
      {
        auto info = st->head (id, liteblob::body_check::storage);
        if (info)
          {
            all.objects.push_back (std::move (*info));
          }
        else if (info.code () == errc::damaged)
          {
            all.damaged.push_back (id);
          }
        else if (info.code () != errc::not_found)
          {
            return info.err (); // Nobody knows what is there.
          }
      }
    return all;
  }

  result<object_info>
  head (const std::string &id) override
  {
    return st->head (id);
  }

  result<std::unique_ptr<reader>>
  open (const object_info &listed) override
  {
    auto d = st->get (listed.id);
    if (!d)
      {
        return d.err ();
      }
    return std::unique_ptr<reader> (
        new download_reader<liteblob::download> (std::move (*d)));
  }

  result<object_info>
  write (reader &r, const expected &there) override
  {
    // The store checks the SHA-256 before commit() publishes.
    const object_info &src = r.info ();
    auto options = options_of<liteblob::write_options> (src);
    if (there.listed != nullptr)
      {
        options.check = unchanged (*there.listed);
      }
    options.repair = there.damaged;
    auto up = st->put (src.id, std::move (options), mode_for (there));
    if (!up)
      {
        return up.err ();
      }
    std::vector<char> buffer (CHUNK);
    std::uint64_t done = 0;
    for (;;)
      {
        auto n
            = read_exactly (r, src.size, done, buffer.data (), buffer.size ());
        if (!n)
          {
            up->abort ();
            return n.err ();
          }
        if (*n == 0)
          {
            break;
          }
        if (auto w = up->write (buffer.data (), *n); !w)
          {
            up->abort ();
            return w.err ();
          }
      }
    return up->commit ();
  }

  result<void>
  retag (const object_info &listed, const liteblob::tag_map &set,
         const std::vector<std::string> &remove) override
  {
    auto r = st->update_tags (listed.id, set, remove, unchanged (listed));
    if (!r)
      {
        return r.err ();
      }
    return {};
  }

  result<void>
  remove (const object_info &listed) override
  {
    return st->remove (listed.id, unchanged (listed));
  }

  std::shared_ptr<liteblob::store> st;
};

// Opens an endpoint: a URL, a config file or a data directory.
enum class presence
{
  here,
  absent,
  unknown
};

// Whether a directory is there. Absent only for sure: the first of its
// parents that is there is a directory, and no link on the way points
// nowhere. A destination that cannot be looked at must not pass for a new,
// empty one.
presence
surely_absent (const fs::path &path, std::error_code &ec)
{
  fs::path at = path;
  for (bool first = true;; first = false)
    {
      const fs::file_status s = fs::status (at, ec);
      if (s.type () != fs::file_type::not_found)
        {
          if (ec)
            {
              return presence::unknown;
            }
          if (s.type () != fs::file_type::directory)
            {
              ec = std::make_error_code (std::errc::not_a_directory);
              return presence::unknown;
            }
          return first ? presence::here : presence::absent;
        }
      const fs::file_status l = fs::symlink_status (at, ec);
      if (l.type () != fs::file_type::not_found)
        {
          if (!ec)
            {
              ec = std::make_error_code (std::errc::no_such_file_or_directory);
            }
          return presence::unknown; // A link to nowhere.
        }
      const fs::path up = at.parent_path ();
      if (up.empty () || up == at)
        {
          ec.clear ();
          return presence::absent;
        }
      at = up;
    }
}

result<std::unique_ptr<endpoint>>
open_endpoint (const std::string &spec, const std::string &token,
               bool is_source, bool dry)
{
  if (spec.rfind ("http://", 0) == 0 || spec.rfind ("https://", 0) == 0)
    {
      liteblob::client_config cfg;
      cfg.url = spec;
      cfg.token = token;
      auto c = liteblob::client::open (cfg);
      if (!c)
        {
          return c.err ();
        }
      std::string types;
      std::string error;
      liteblob::json::value v;
      if (auto about = c->info ();
          about && liteblob::json::parse (*about, v, error))
        {
          if (const auto *t = v.find ("content_type"); t != nullptr)
            {
              types = t->text;
            }
        }
      return std::unique_ptr<endpoint> (new remote (std::move (*c), types));
    }

  liteblob::config cfg;
  const fs::path path (spec);
  if (path.extension () == ".ini")
    {
      settings s;
      std::string error;
      if (!load_file (spec, s, error) || !server_config (s, {}, cfg, error))
        {
          return fail (errc::invalid, error);
        }
    }
  else
    {
      std::error_code ec;
      if (fs::exists (path / ".store-id", ec))
        {
          return fail (
              errc::invalid,
              spec
                  + " is one directory of a store; give the directory that "
                    "holds store/ and meta/, or a config file");
        }
      cfg.store = (path / "store").string ();
      cfg.meta = (path / "meta").string ();
      // A data directory has no server in front of it, so no size limit:
      // it takes whatever the other side holds.
      cfg.limit = UINT64_MAX;
    }

  // A store that is only read (a source, or a destination in a dry run) is
  // opened like that: nothing is created, marked or cleaned up in it. An fs
  // store must be there already.
  cfg.read_only = is_source || dry;
  if (cfg.read_only && liteblob::builtin_name (cfg.plugin) == "fs")
    {
      std::error_code ec;
      switch (surely_absent (cfg.store, ec))
        {
        case presence::here:
          break;
        case presence::unknown:
          return fail (errc::io,
                       "cannot look at " + cfg.store + ": " + ec.message ());
        case presence::absent:
          if (!is_source)
            {
              // A new destination, unless its metadata is there (or cannot
              // be looked at): then it is half of a store, which the sync
              // itself would refuse.
              switch (surely_absent (cfg.meta, ec))
                {
                case presence::absent:
                  // What a dry run would copy is all.
                  return std::unique_ptr<endpoint> (new nothing ());
                case presence::unknown:
                  return fail (errc::io, "cannot look at " + cfg.meta + ": "
                                             + ec.message ());
                case presence::here:
                  break;
                }
              return fail (errc::invalid,
                           cfg.meta + " is there without " + cfg.store
                               + "; restore that, or give another "
                                 "destination");
            }
          return fail (errc::not_found,
                       "no store directory " + cfg.store
                           + "; give a directory with store/ and meta/, a "
                             "config file or a URL");
        }
    }
  cfg.cache = 0;
  // Stdout is for the report: only warnings and errors, on stderr.
  cfg.log = liteblob::stdio_log (liteblob::log_level::warn);
  auto st = liteblob::store::open (cfg);
  if (!st)
    {
      return st.err ();
    }
  return std::unique_ptr<endpoint> (new local (std::move (*st)));
}

std::string
human_size (std::uint64_t n)
{
  const char *units[] = { "B", "KiB", "MiB", "GiB", "TiB" };
  double v = static_cast<double> (n);
  int u = 0;
  while (v >= 1024 && u < 4)
    {
      v /= 1024;
      ++u;
    }
  return u == 0 ? std::format ("{} B", n)
                : std::format ("{:.1f} {}", v, units[u]);
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Command
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

enum class action
{
  none,
  copy,
  retag
};

action
decide (const object_info &src, const object_info *dst, const endpoint &to)
{
  // A type the destination will not take over is no difference, or the
  // object would be copied again every time.
  const std::string type = normal_type (src.content_type);
  const bool same_type
      = dst != nullptr
        && (type == normal_type (dst->content_type) || !to.keeps_types ()
            || (type.empty () && to.guesses_types ()));
  if (dst == nullptr || src.size != dst->size || !same_type
      || src.content_encoding != dst->content_encoding
      || src.filename != dst->filename)
    {
      return action::copy;
    }
  if (!src.sha256.empty () && !dst->sha256.empty ())
    {
      return src.sha256 != dst->sha256 ? action::copy
             : src.tags != dst->tags   ? action::retag
                                       : action::none;
    }
  // Without checksums on both sides, nothing shows that the bodies are the
  // same: the tags of one must not end up on the other.
  return src.modified_ms > dst->modified_ms || src.tags != dst->tags
             ? action::copy
             : action::none;
}

// Whether the source still has the object that was listed, so that the tags
// of the listing are those of its body.
bool
same_object (const object_info &now, const object_info &listed)
{
  return now.version == listed.version && now.size == listed.size
         && now.sha256 == listed.sha256 && now.tags == listed.tags;
}

int
run_sync (const parsed &p)
{
  settings s;
  std::string error;
  if (!load_settings (p, s, error))
    {
      return usage_error (SYNC, error);
    }
  const bool dry = p.has ("dry-run");
  const bool quiet = p.has ("quiet");
  const std::string token = s.get ("token");

  auto from
      = open_endpoint (p.args[0], p.get ("from-token", token), true, dry);
  if (!from)
    {
      return report (from.err (), p.args[0]);
    }
  auto to = open_endpoint (p.args[1], p.get ("to-token", token), false, dry);
  if (!to)
    {
      return report (to.err (), p.args[1]);
    }
  auto src = (*from)->list ();
  if (!src)
    {
      return report (src.err (), p.args[0]);
    }
  auto dst = (*to)->list ();
  if (!dst)
    {
      return report (dst.err (), p.args[1]);
    }
  std::map<std::string, const object_info *> there;
  for (const auto &info : dst->objects)
    {
      there[info.id] = &info;
    }
  std::set<std::string> broken (dst->damaged.begin (), dst->damaged.end ());

  const std::string would = dry ? "would " : "";
  std::uint64_t copied = 0, bytes = 0, retagged = 0, deleted = 0,
                unchanged = 0, failed = 0;
  const auto say = [&] (const std::string &line)
    {
      if (!quiet)
        {
          out (line + "\n");
        }
    };
  const auto problem = [&] (const liteblob::error &e, const std::string &id)
    {
      ++failed;
      report (e, id);
    };
  const auto refused = [&] (const liteblob::error &e, const std::string &id)
    {
      if (e.code == errc::precondition || e.code == errc::exists)
        {
          problem ({ e.code, "changed in " + p.args[1]
                                 + " during the sync, and left as it is; run "
                                   "it again" },
                   id);
          return;
        }
      problem (e, id);
    };

  for (const auto &id : src->damaged)
    {
      problem ({ errc::io, "cannot be read in " + p.args[0]
                               + ": its metadata or body is damaged or "
                                 "missing" },
               id);
      there.erase (id);
      broken.erase (id);
    }
  for (const auto &info : src->objects)
    {
      auto it = there.find (info.id);
      const object_info *d = it == there.end () ? nullptr : it->second;
      const expected before{ d, broken.erase (info.id) > 0 };
      action what = decide (info, d, **to);
      if (what == action::retag)
        {
          // The body has to be there for its tags to mean anything, and
          // still be the one that was listed with them.
          auto h = (*from)->head (info.id);
          if (!h)
            {
              problem (h.err (), info.id);
              there.erase (it);
              continue;
            }
          if (!same_object (*h, info))
            {
              what = action::copy;
            }
        }
      switch (what)
        {
        case action::none:
          ++unchanged;
          break;
        case action::retag:
          {
            std::vector<std::string> removed;
            for (const auto &[name, _] : d->tags)
              {
                if (info.tags.count (name) == 0)
                  {
                    removed.push_back (name);
                  }
              }
            say (would + "tag " + info.id);
            if (!dry)
              {
                if (auto r = (*to)->retag (*d, info.tags, removed); !r)
                  {
                    refused (r.err (), info.id);
                    break;
                  }
              }
            ++retagged;
            break;
          }
        case action::copy:
          {
            say (would + "copy " + info.id + " (" + human_size (info.size)
                 + (before.damaged ? ", damaged in the destination)" : ")"));
            if (!dry)
              {
                auto r = (*from)->open (info);
                if (!r)
                  {
                    problem (r.err (), info.id);
                    break;
                  }
                if (auto w = (*to)->write (**r, before); !w)
                  {
                    refused (w.err (), info.id);
                    break;
                  }
              }
            ++copied;
            bytes += info.size;
            break;
          }
        }
      if (it != there.end ())
        {
          there.erase (it);
        }
    }

  for (const auto &id : broken)
    {
      problem ({ errc::io, "cannot be read in " + p.args[1] + ", and "
                               + p.args[0] + " does not have it" },
               id);
    }

  // Deleting needs the whole source: after any failure, delete nothing. All
  // the objects are looked for in the source again before the first one
  // goes: a source that cannot answer for one may be wrong about the others.
  std::vector<const object_info *> gone;
  if (p.has ("delete") && failed == 0)
    {
      for (const auto &[id, info] : there)
        {
          auto h = (*from)->head (id);
          if (!h && h.code () != errc::not_found)
            {
              problem (h.err (), id);
              break;
            }
          if (!h)
            {
              gone.push_back (info);
            }
        }
    }
  // An unmounted volume, or bodies next to only some of their metadata, list
  // too little and find nothing. So the source has to be a store for sure,
  // the one it was, with every file in its place.
  if (!gone.empty () && failed == 0)
    {
      if (auto ok = (*from)->confirm (); !ok)
        {
          std::string why = ok.err ().message;
          if (ok.code () == errc::unsupported)
            {
              why += src->objects.empty ()
                         ? ", and it is empty: is its volume mounted?"
                         : ".";
              why += " If --delete is to go by it, run 'liteblob adopt' for "
                     "its two locations first";
            }
          problem ({ ok.code (), why }, p.args[0]);
        }
    }
  const bool deleting = p.has ("delete") && failed == 0;
  if (p.has ("delete") && !deleting && !there.empty ())
    {
      report ({ errc::io, "not deleting " + std::to_string (there.size ())
                              + " objects missing in the source" },
              p.args[1]);
    }
  if (deleting)
    {
      for (const object_info *info : gone)
        {
          say (would + "delete " + info->id);
          if (!dry)
            {
              if (auto r = (*to)->remove (*info);
                  !r && r.code () != errc::not_found)
                {
                  refused (r.err (), info->id);
                  continue;
                }
            }
          ++deleted;
        }
    }

  std::string summary
      = std::string (dry ? "dry run: " : "") + std::to_string (copied)
        + " copied (" + human_size (bytes) + "), " + std::to_string (retagged)
        + " retagged, " + std::to_string (deleted) + " deleted, "
        + std::to_string (unchanged) + " unchanged";
  if (!deleting && !there.empty ())
    {
      summary += ", " + std::to_string (there.size ())
                 + " only in the destination";
    }
  if (failed > 0)
    {
      summary += ", " + std::to_string (failed) + " failed";
    }
  out (summary + "\n");
  return failed > 0 ? EXIT_ERROR : EXIT_OK;
}

} // namespace

const command SYNC{
  "sync",
  "<from> <to>",
  "Copies new and changed objects between stores and servers.",
  "Each side is a server URL (http://host:port), a data directory holding "
  "store/ and meta/ (fs), or a config file (*.ini, any plugin). Objects "
  "keep their ids, types and tags; bodies stream through. An object is "
  "copied when it is missing or damaged in <to>, or when its size, type or "
  "checksum differs; when only tags differ, the tags are updated. Every "
  "object is looked at on both sides, not only its metadata, and one that "
  "changes in <to> during the sync is left alone. Unchanged bodies are not "
  "read: they are compared by size and stored checksum (where a storage "
  "does not tell sizes, its bodies are read to measure them). The "
  "destination "
  "checks every body against the size and SHA-256 of the source's metadata "
  "before it publishes it; a source without checksums has only its size "
  "checked. "
  "Sources, and destinations in a dry run, are only read. "
  "--delete deletes only after the whole source was listed and every copy "
  "succeeded, and nothing for an empty source that never was a store. Sync a "
  "store a server is using through its URL. Run it "
  "again to resume.\n\n"
  "  liteblob sync ./data http://new-host:8081 --dry-run\n"
  "  liteblob sync http://old:8081 s3.ini --delete",
  {
      { "dry-run", 'n', "", "Only prints what would change.", false },
      { "delete", 0, "", "Also removes objects missing in <from>.", false },
      { "quiet", 'q', "", "Prints only the summary.", false },
      { "token", 0, "TOKEN", "Token for both servers.", true },
      { "from-token", 0, "TOKEN", "Token for the <from> server.", false },
      { "to-token", 0, "TOKEN", "Token for the <to> server.", false },
  },
  run_sync,
  2,
  2
};

} // namespace cli
