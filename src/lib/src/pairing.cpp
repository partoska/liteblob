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

#include "pairing.hpp"

#include <liteblob/store.hpp>
#include <optional>
#include <random>
#include <string>
#include <string_view>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Private
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

using liteblob::backend;
using liteblob::config;
using liteblob::errc;
using liteblob::fail;
using liteblob::result;

// How often to start over when another process writes the ids as well.
constexpr int ATTEMPTS = 5;

liteblob::error
mismatch (const backend &b, const config &cfg, const std::string &why,
          bool can_adopt = true)
{
  return fail (errc::invalid,
               liteblob::refusal (cfg.store, cfg.meta, why,
                                  can_adopt && b.has_store_ids ()));
}

// The mark of a location: empty when there is none, nullopt when the plugin
// keeps none.
result<std::optional<std::string>>
read_mark (const backend &b, const config &cfg, lb_root root)
{
  const std::string &where = root == LB_ROOT_STORE ? cfg.store : cfg.meta;
  char text[LB_STORE_ID_MAX] = "";
  const lb_status s = b.api->read_store_id (b.instance, root, text);
  if (s == LB_NOT_FOUND)
    {
      return std::optional<std::string> ("");
    }
  if (s == LB_UNSUPPORTED)
    {
      return std::optional<std::string> ();
    }
  if (s != LB_OK)
    {
      return fail (liteblob::to_errc (s),
                   "cannot read the store id in " + where);
    }
  if (text[0] == '\0')
    {
      return fail (errc::io, "the store id in " + where + " is empty");
    }
  return std::optional<std::string> (text);
}

constexpr std::string_view STORE_MARK = "-store";
constexpr std::string_view NEW_STORE_MARK = "-store-new";
constexpr std::string_view META_MARK = "-meta";

// A mark taken apart; no id when it is none of ours.
struct mark
{
  std::string id;
  std::string_view role;
};

mark
parse_mark (const std::string &text)
{
  for (const std::string_view role : { STORE_MARK, NEW_STORE_MARK, META_MARK })
    {
      if (text.size () > role.size () && text.ends_with (role))
        {
          return { text.substr (0, text.size () - role.size ()), role };
        }
    }
  return {};
}

// The marks of the two locations, by what they say of each other.
struct pair_state
{
  enum kind
  {
    paired,     // One store.
    unfinished, // Marking them was interrupted.
    unmarked,   // Neither has a mark: a new store, or an earlier version's.
    half,       // Only one has: another store may own it.
    differ,     // Of two stores, or marks LiteBlob does not know.
    misplaced   // One is the other half of a store: never to be used so.
  } is = unmarked;
  std::string id;  // The id they carry, if any.
  std::string why; // For half, differ and misplaced.
};

// A new random store id.
std::string
new_store_id ()
{
  static const char *hex = "0123456789abcdef";
  std::random_device rd;
  std::string out;
  while (out.size () < 32)
    {
      for (unsigned v = rd (), i = 0; i < 8; ++i, v >>= 4)
        {
          out += hex[v & 0xf];
        }
    }
  return out;
}

// The marks for an id. The store's comes first and says so until the
// metadata has its own, so that an interruption in between shows.
std::string
store_mark (const std::string &id, bool finished)
{
  return id + std::string (finished ? STORE_MARK : NEW_STORE_MARK);
}

std::string
meta_mark (const std::string &id)
{
  return id + std::string (META_MARK);
}

// Compares the text of the two marks; empty for none.
pair_state
compare_marks (const std::string &store, const std::string &meta)
{
  const mark s = parse_mark (store);
  const mark t = parse_mark (meta);
  if (s.role == META_MARK)
    {
      return { pair_state::misplaced, "",
               "the place given for the bodies is marked as the metadata of a "
               "store" };
    }
  if (!t.id.empty () && t.role != META_MARK)
    {
      return { pair_state::misplaced, "",
               "it is marked as the place of the bodies of a store" };
    }
  const std::string id = !s.id.empty () ? s.id : t.id;
  if ((!store.empty () && s.id.empty ()) || (!meta.empty () && t.id.empty ()))
    {
      return { pair_state::differ, id, "their store ids are not valid" };
    }
  if (store.empty () && meta.empty ())
    {
      return {};
    }
  if (!store.empty () && !meta.empty () && s.id != t.id)
    {
      return { pair_state::differ, id, "the two carry different store ids" };
    }
  if (s.role == NEW_STORE_MARK)
    {
      return { pair_state::unfinished, id, "" };
    }
  if (store.empty () || meta.empty ())
    {
      return { pair_state::half, id,
               std::string ("only the ")
                   + (meta.empty () ? "bodies are" : "metadata is")
                   + " marked as part of a store, and nothing shows that the "
                     "other one is its other half" };
    }
  return { pair_state::paired, id, "" };
}

// Whether there is neither a body nor metadata: a new store, which is
// marked without asking.
result<bool>
is_empty (const backend &b)
{
  bool any = false;
  const auto found = [] (void *user, const char *, const char *, std::int64_t)
    {
      *static_cast<bool *> (user) = true;
      return 1;
    };
  lb_status s = b.api->list_bodies (b.instance, found, &any);
  if (s == LB_OK && !any)
    {
      s = b.api->list (
          b.instance,
          [] (void *user, const char *)
            {
              *static_cast<bool *> (user) = true;
              return 1;
            },
          &any);
    }
  if (s != LB_OK)
    {
      return fail (liteblob::to_errc (s), "listing the store failed");
    }
  return !any;
}

} // namespace

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

std::string
refusal (const std::string &store, const std::string &meta,
         const std::string &why, bool can_adopt)
{
  return "the metadata in " + meta + " does not belong to the bodies in "
         + store + ": " + why
         + ". Every store needs two locations of its own; check both"
         + (can_adopt ? "; if they are right, 'liteblob adopt' makes them "
                        "one store"
                      : "");
}

result<std::string>
check_pair (const backend &b, const config &cfg)
{
  const auto no_marks = [&] () -> result<std::string>
    {
      if (cfg.adopt)
        {
          return fail (errc::unsupported,
                       "plugin " + b.name
                           + " keeps no store ids here (or only reads), so "
                             "nothing can be adopted");
        }
      return std::string ();
    };
  if (!b.has_store_ids ())
    {
      return no_marks ();
    }
  for (int attempt = 0; attempt < ATTEMPTS; ++attempt)
    {
      const auto store = read_mark (b, cfg, LB_ROOT_STORE);
      if (!store)
        {
          return store.err ();
        }
      if (!*store)
        {
          return no_marks ();
        }
      const auto meta = read_mark (b, cfg, LB_ROOT_META);
      if (!meta)
        {
          return meta.err ();
        }
      const std::string on_store = **store;
      const std::string on_meta = meta->value_or ("");
      pair_state pair = compare_marks (on_store, on_meta);
      if (pair.is == pair_state::paired)
        {
          return pair.id;
        }
      if (pair.is == pair_state::misplaced)
        {
          return mismatch (b, cfg, pair.why, false);
        }
      if (!cfg.adopt)
        {
          if (pair.is == pair_state::differ || pair.is == pair_state::half)
            {
              return mismatch (b, cfg, pair.why);
            }
          // Without a mark on the metadata, only a store without objects is
          // sure to have none elsewhere, also when marking it was
          // interrupted.
          if ((pair.is == pair_state::unmarked
               || (pair.is == pair_state::unfinished && on_meta.empty ()))
              && !cfg.read_only)
            {
              const auto empty = is_empty (b);
              if (!empty)
                {
                  return empty.err ();
                }
              if (!*empty)
                {
                  const auto now = read_mark (b, cfg, LB_ROOT_STORE);
                  if (now && *now && **now != on_store)
                    {
                      continue; // Another process has marked it just now.
                    }
                  return mismatch (
                      b, cfg,
                      pair.is == pair_state::unmarked
                          ? "neither is marked as part of a store, so nothing "
                            "shows that they belong together"
                          : "marking them as one store was interrupted, and "
                            "the metadata has no mark, so nothing shows that "
                            "it is that of the bodies");
                }
            }
        }
      if (cfg.read_only)
        {
          return std::string (); // Nothing is written, so nothing can be lost.
        }

      // The store's mark first, as unfinished until the metadata has its
      // own; another server doing this at the same time goes by it.
      // Two that did not match get a new id: with that of one of them, its
      // former other half would still pass for it.
      const bool finishing = pair.is == pair_state::unfinished
                             && (!on_meta.empty () || !cfg.adopt);
      const std::string id = finishing ? pair.id : new_store_id ();
      const auto write =
          [&] (lb_root root, const std::string &there, const std::string &mark)
        {
          return there == mark
                     ? LB_OK
                     : b.api->write_store_id (b.instance, root, mark.c_str (),
                                              there.empty () ? LB_PUT_CREATE
                                                             : LB_PUT_REPLACE);
        };
      const std::string finished = store_mark (id, true);
      lb_status s = LB_OK;
      if (on_store != finished)
        {
          s = write (LB_ROOT_STORE, on_store, store_mark (id, false));
        }
      if (s == LB_OK)
        {
          s = write (LB_ROOT_META, on_meta, meta_mark (id));
        }
      if (s == LB_OK && on_store != finished)
        {
          s = b.api->write_store_id (b.instance, LB_ROOT_STORE,
                                     finished.c_str (), LB_PUT_REPLACE);
        }
      if (s == LB_UNSUPPORTED)
        {
          return no_marks ();
        }
      if (s != LB_OK && s != LB_EXISTS)
        {
          return fail (to_errc (s), "cannot write the store id in " + cfg.store
                                        + " and " + cfg.meta);
        }
      // Read both again: they may be another process' now.
    }
  return fail (errc::io, "cannot settle the store id of " + cfg.store + " and "
                             + cfg.meta);
}

bool
is_pair (const std::string &store, const std::string &meta)
{
  return compare_marks (store, meta).is == pair_state::paired;
}

result<void>
recheck_pair (const backend &b, const config &cfg, const std::string &id)
{
  const auto store = read_mark (b, cfg, LB_ROOT_STORE);
  if (!store)
    {
      return store.err ();
    }
  const auto meta = read_mark (b, cfg, LB_ROOT_META);
  if (!meta)
    {
      return meta.err ();
    }
  const pair_state now
      = compare_marks (store->value_or (""), meta->value_or (""));
  if (now.is != pair_state::paired || now.id != id)
    {
      return fail (errc::io, cfg.store + " and " + cfg.meta
                                 + " are not marked any more as the store "
                                   "that was opened: is a volume gone?");
    }
  return {};
}

} // namespace liteblob
