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

#ifndef LITEBLOB_CONFORMANCE_HPP_
#define LITEBLOB_CONFORMANCE_HPP_

/**
 * @file
 * Conformance tests for storage plugins: what every plugin must do, checked
 * through liteblob::store, so through the C ABI as the server uses it.
 *
 * @code
 * #include <liteblob/testing/conformance.hpp>
 *
 * int main(int argc, char** argv) {
 *   liteblob::testing::add_conformance_tests("s3", [] {
 *     liteblob::config cfg;
 *     cfg.plugin = "/path/to/libs3-liteblob.so";
 *     cfg.options["bucket"] = make_empty_test_bucket();
 *     return cfg;
 *   });
 *   return lbtest::run(argc, argv);
 * }
 * @endcode
 *
 * make_config is called once per test and must return the configuration
 * of a fresh, empty store. The kit turns the cache off, so the plugin
 * itself answers every call, and checksums on.
 */

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Includes
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <format>
#include <functional>
#include <liteblob/config.hpp>
#include <liteblob/store.hpp>
#include <liteblob/testing/lbtest.hpp>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob::testing
{

namespace detail
{

using store_ptr = std::shared_ptr<store>;

/** Bytes of every value, in a pattern that shows misplaced chunks. */
inline std::string
pattern (std::size_t size, unsigned seed = 1)
{
  std::string out (size, '\0');
  std::uint32_t x = seed * 2654435761u + 1;
  for (auto &c : out)
    {
      x = x * 1664525u + 1013904223u;
      c = static_cast<char> (x >> 24);
    }
  return out;
}

inline write_options
with_tags (tag_map tags)
{
  write_options o;
  o.tags = std::move (tags);
  return o;
}

/** Stores data under id in chunks of chunk bytes. */
inline object_info
put_object (store &st, const std::string &id, const std::string &data,
            write_options options = {}, std::size_t chunk = 7919)
{
  auto up = st.put (id, std::move (options));
  LB_REQUIRE (up.ok ());
  for (std::size_t pos = 0; pos < data.size (); pos += chunk)
    {
      const std::size_t n = std::min (chunk, data.size () - pos);
      LB_REQUIRE (up->write (data.data () + pos, n).ok ());
    }
  auto info = up->commit ();
  if (!info)
    {
      lbtest::print (stderr, "  commit failed: " + info.err ().what () + "\n");
    }
  LB_REQUIRE (info.ok ());
  return *info;
}

inline std::string
read_object (store &st, const std::string &id)
{
  auto down = st.get (id);
  if (!down)
    {
      lbtest::print (stderr, "  get failed: " + down.err ().what () + "\n");
    }
  LB_REQUIRE (down.ok ());
  auto data = down->read_all ();
  LB_REQUIRE (data.ok ());
  return *data;
}

inline std::vector<std::string>
all_ids (store &st)
{
  auto ids = st.list ();
  LB_REQUIRE (ids.ok ());
  return *ids;
}

inline std::vector<std::string>
page_of (store &st, const std::string &after, std::size_t max)
{
  auto ids = st.list (after, max);
  LB_REQUIRE (ids.ok ());
  return *ids;
}

/** Bodies in the store, all of which must belong to objects. */
inline std::uint64_t
used_bodies (store &st)
{
  sweep_options o;
  o.min_age_ms = -24ll * 60 * 60 * 1000; // The clocks may differ.
  o.dry_run = true;
  auto r = st.sweep (o);
  LB_REQUIRE (r.ok ());
  LB_CHECK_EQ (r->removed, 0u);
  LB_CHECK_EQ (r->failed, 0u);
  return r->bodies;
}

/** Distinct, valid ids for tests. */
inline std::string
test_id (unsigned n)
{
  return std::format ("00000000-0000-4000-8000-{:012x}", n);
}

} // namespace detail

/** Registers the conformance tests as "<prefix>.conformance.<name>". */
inline void
add_conformance_tests (const std::string &prefix,
                       std::function<config ()> make_config)
{
  using namespace detail;

  auto open = [make_config] () -> store_ptr
    {
      config cfg = make_config ();
      cfg.cache = 0;
      cfg.checksum = true;
      cfg.limit = 64ull * 1024 * 1024;
      auto st = store::open (cfg);
      if (!st)
        {
          lbtest::print (
              stderr, "  cannot open the store: " + st.err ().what () + "\n");
        }
      LB_REQUIRE (st.ok ());
      return *st;
    };

  auto add = [&] (const char *name, std::function<void (store &)> fn)
    {
      lbtest::add (prefix + ".conformance." + name,
                   [open, fn] { fn (*open ()); });
    };

  add ("empty_store_lists_nothing",
       [] (store &st) { LB_CHECK (all_ids (st).empty ()); });

  add ("round_trip",
       [] (store &st)
         {
           const std::string data = pattern (300 * 1024 + 17);
           const object_info info = put_object (st, test_id (1), data);
           LB_CHECK_EQ (info.id, test_id (1));
           LB_CHECK_EQ (info.size, data.size ());
           LB_CHECK (read_object (st, test_id (1)) == data);
         });

  add ("empty_object",
       [] (store &st)
         {
           put_object (st, test_id (1), "");
           LB_CHECK_EQ (read_object (st, test_id (1)), "");
           auto info = st.head (test_id (1));
           LB_REQUIRE (info.ok ());
           LB_CHECK_EQ (info->size, 0u);
           LB_CHECK_EQ (all_ids (st).size (), 1u);
         });

  add ("metadata",
       [] (store &st)
         {
           write_options o;
           o.tags = { { "kind", "photo" }, { "owner", "u_42" } };
           o.content_type = "image/jpeg";
           o.content_encoding = "identity";
           o.filename = "caf\xc3\xa9; 1 = 100%.jpg";
           put_object (st, test_id (1), "abc", o);

           auto info = st.head (test_id (1));
           LB_REQUIRE (info.ok ());
           LB_CHECK_EQ (info->id, test_id (1));
           LB_CHECK_EQ (info->size, 3u);
           LB_CHECK_EQ (info->content_type, "image/jpeg");
           LB_CHECK_EQ (info->content_encoding, "identity");
           LB_CHECK_EQ (info->filename, o.filename);
           LB_CHECK_EQ (info->sha256, "ba7816bf8f01cfea414140de5dae2223b00361a"
                                      "396177a9cb410ff61f20015ad");
           LB_CHECK (info->created_ms > 0);
           LB_CHECK_EQ (info->created_ms, info->modified_ms);
           LB_CHECK (info->tags == o.tags);

           auto down = st.get (test_id (1));
           LB_REQUIRE (down.ok ());
           LB_CHECK (down->info ().tags == o.tags);
         });

  add ("replace",
       [] (store &st)
         {
           put_object (st, test_id (1), pattern (5000, 1),
                       with_tags ({ { "v", "1" }, { "a", "x" } }));

           auto up = st.put (test_id (1), with_tags ({ { "v", "2" } }));
           LB_REQUIRE (up.ok ());
           const std::string second = pattern (100, 2);
           LB_REQUIRE (up->write (second).ok ());
           LB_REQUIRE (up->commit ().ok ());
           LB_CHECK (up->replaced ());

           LB_CHECK (read_object (st, test_id (1)) == second);
           auto info = st.head (test_id (1));
           LB_REQUIRE (info.ok ());
           LB_CHECK_EQ (info->size, 100u);
           LB_CHECK ((info->tags == tag_map{ { "v", "2" } }));
           LB_CHECK_EQ (all_ids (st).size (), 1u);
           LB_CHECK_EQ (used_bodies (st), 1u);
         });

  add ("first_write_is_no_replace",
       [] (store &st)
         {
           auto up = st.put (test_id (1));
           LB_REQUIRE (up.ok ());
           LB_REQUIRE (up->commit ().ok ());
           LB_CHECK (!up->replaced ());
         });

  add ("create_mode_refuses_existing",
       [] (store &st)
         {
           put_object (st, test_id (1), "first");
           auto up = st.put (test_id (1), {}, write_mode::create);
           LB_REQUIRE (up.ok ());
           LB_REQUIRE (up->write ("second").ok ());
           auto r = up->commit ();
           LB_CHECK_EQ (r.code (), errc::exists);
           LB_CHECK_EQ (read_object (st, test_id (1)), "first");
           LB_CHECK_EQ (used_bodies (st), 1u);
         });

  add ("create_makes_new_ids",
       [] (store &st)
         {
           std::set<std::string> ids;
           for (int i = 0; i < 20; ++i)
             {
               auto up = st.create ();
               LB_REQUIRE (up.ok ());
               LB_REQUIRE (up->write ("x").ok ());
               auto info = up->commit ();
               LB_REQUIRE (info.ok ());
               ids.insert (info->id);
             }
           LB_CHECK_EQ (ids.size (), 20u);
           LB_CHECK_EQ (all_ids (st).size (), 20u);
         });

  add ("abort_leaves_nothing",
       [] (store &st)
         {
           {
             auto up = st.put (test_id (1));
             LB_REQUIRE (up.ok ());
             LB_REQUIRE (up->write (pattern (10000)).ok ());
             up->abort ();
             LB_CHECK (!up->commit ().ok ());
           }
           {
             auto up = st.put (test_id (2));
             LB_REQUIRE (up.ok ());
             LB_REQUIRE (up->write ("dropped without commit").ok ());
           }
           LB_CHECK_EQ (st.head (test_id (1)).code (), errc::not_found);
           LB_CHECK_EQ (st.head (test_id (2)).code (), errc::not_found);
           LB_CHECK (all_ids (st).empty ());
           LB_CHECK_EQ (used_bodies (st), 0u);
         });

  add ("abort_keeps_previous_version",
       [] (store &st)
         {
           put_object (st, test_id (1), "old");
           {
             auto up = st.put (test_id (1));
             LB_REQUIRE (up.ok ());
             LB_REQUIRE (up->write ("new").ok ());
           }
           LB_CHECK_EQ (read_object (st, test_id (1)), "old");
         });

  add ("missing_objects",
       [] (store &st)
         {
           LB_CHECK_EQ (st.head (test_id (9)).code (), errc::not_found);
           LB_CHECK_EQ (st.get (test_id (9)).code (), errc::not_found);
           LB_CHECK_EQ (st.remove (test_id (9)).code (), errc::not_found);
           LB_CHECK_EQ (st.update_tags (test_id (9), { { "a", "b" } }).code (),
                        errc::not_found);
         });

  add ("invalid_ids",
       [] (store &st)
         {
           for (const char *id : { "", "nope", "../etc/passwd",
                                   "97D861E6-AC71-4E6E-8FF9-1FB4C4991540" })
             {
               LB_CHECK_EQ (st.head (id).code (), errc::invalid);
               LB_CHECK_EQ (st.put (id).code (), errc::invalid);
               LB_CHECK_EQ (st.get (id).code (), errc::invalid);
               LB_CHECK_EQ (st.remove (id).code (), errc::invalid);
             }
         });

  add ("ranges",
       [] (store &st)
         {
           const std::string data = pattern (70000);
           put_object (st, test_id (1), data);

           auto part = st.get (test_id (1), 1000, 5000);
           LB_REQUIRE (part.ok ());
           LB_CHECK_EQ (part->offset (), 1000u);
           LB_CHECK_EQ (part->length (), 5000u);
           LB_CHECK_EQ (part->info ().size, data.size ());
           auto bytes = part->read_all ();
           LB_REQUIRE (bytes.ok ());
           LB_CHECK (*bytes == data.substr (1000, 5000));

           auto tail = st.get (test_id (1), 69990);
           LB_REQUIRE (tail.ok ());
           LB_CHECK (tail->read_all ().value () == data.substr (69990));

           auto past = st.get (test_id (1), 69990, 1000);
           LB_REQUIRE (past.ok ());
           LB_CHECK_EQ (past->length (), 10u);

           auto end = st.get (test_id (1), data.size ());
           LB_REQUIRE (end.ok ());
           LB_CHECK_EQ (end->length (), 0u);

           LB_CHECK_EQ (st.get (test_id (1), data.size () + 1).code (),
                        errc::invalid);
         });

  add ("small_reads",
       [] (store &st)
         {
           const std::string data = pattern (1000);
           put_object (st, test_id (1), data);
           auto down = st.get (test_id (1));
           LB_REQUIRE (down.ok ());
           std::string got;
           char buf[3];
           for (;;)
             {
               auto n = down->read (buf, sizeof buf);
               LB_REQUIRE (n.ok ());
               if (*n == 0)
                 {
                   break;
                 }
               got.append (buf, *n);
             }
           LB_CHECK (got == data);
         });

  add ("update_tags",
       [] (store &st)
         {
           put_object (st, test_id (1), "body",
                       with_tags ({ { "a", "1" }, { "b", "2" } }));
           auto info = st.update_tags (
               test_id (1), { { "b", "3" }, { "c", "4" } }, { "a" });
           LB_REQUIRE (info.ok ());
           const tag_map expected{ { "b", "3" }, { "c", "4" } };
           LB_CHECK (info->tags == expected);

           auto head = st.head (test_id (1));
           LB_REQUIRE (head.ok ());
           LB_CHECK (head->tags == expected);
           LB_CHECK_EQ (head->size, 4u);
           LB_CHECK (head->modified_ms >= head->created_ms);
           LB_CHECK_EQ (read_object (st, test_id (1)), "body");

           LB_CHECK_EQ (
               st.update_tags (test_id (1), { { "bad tag", "x" } }).code (),
               errc::invalid);
         });

  add ("remove",
       [] (store &st)
         {
           put_object (st, test_id (1), "one", with_tags ({ { "a", "1" } }));
           put_object (st, test_id (2), "two");
           LB_REQUIRE (st.remove (test_id (1)).ok ());
           LB_CHECK_EQ (st.head (test_id (1)).code (), errc::not_found);
           LB_CHECK_EQ (st.remove (test_id (1)).code (), errc::not_found);
           LB_CHECK (
               (all_ids (st) == std::vector<std::string>{ test_id (2) }));
           LB_CHECK_EQ (used_bodies (st), 1u);

           // A new object under the same id starts without the old tags.
           put_object (st, test_id (1), "again");
           LB_CHECK (st.head (test_id (1)).value ().tags.empty ());
         });

  // A size stat() reports has to be exact, and one it cannot tell
  // LB_SIZE_UNKNOWN: anything else makes whole objects look damaged.
  add ("sizes_are_exact",
       [] (store &st)
         {
           unsigned n = 0;
           for (const std::size_t size : { 0u, 1u, 4096u, 300000u })
             {
               const std::string id = test_id (++n);
               const std::string body = pattern (size, n);
               put_object (st, id, body);
               for (const auto look :
                    { body_check::normal, body_check::storage })
                 {
                   const auto info = st.head (id, look);
                   LB_REQUIRE (info.ok ());
                   LB_CHECK_EQ (info->size, size);
                 }
               write_options repair;
               repair.repair = true;
               auto up = st.put (id, repair);
               LB_REQUIRE (up.ok ());
               LB_REQUIRE (up->write ("not needed").ok ());
               LB_CHECK_EQ (up->commit ().code (), errc::precondition);
               LB_CHECK (read_object (st, id) == body);
             }
           LB_CHECK_EQ (used_bodies (st), n);
         });

  add ("list_many",
       [] (store &st)
         {
           std::vector<std::string> expected;
           for (unsigned i = 0; i < 300; ++i)
             {
               // Spread the ids over many shards.
               const std::string id = test_id (i * 2654435761u % 0xffffffu);
               put_object (st, id, "x");
               expected.push_back (id);
             }
           std::sort (expected.begin (), expected.end ());
           expected.erase (std::unique (expected.begin (), expected.end ()),
                           expected.end ());
           LB_CHECK (all_ids (st) == expected);
         });

  add ("list_pages",
       [] (store &st)
         {
           std::vector<std::string> ids;
           for (unsigned i = 0; i < 23; ++i)
             {
               ids.push_back (test_id (i * 2654435761u % 0xffffffu));
               put_object (st, ids.back (), "x");
             }
           std::sort (ids.begin (), ids.end ());
           for (const std::size_t max : { 1u, 7u, 22u, 23u, 24u })
             {
               std::vector<std::string> seen;
               std::string after;
               for (;;)
                 {
                   const auto page = page_of (st, after, max);
                   seen.insert (seen.end (), page.begin (), page.end ());
                   LB_REQUIRE (seen.size () <= ids.size ());
                   if (page.size () < max)
                     {
                       break;
                     }
                   after = page.back ();
                 }
               LB_CHECK (seen == ids);
             }

           // The cursor is any text, not only an id that is there.
           LB_CHECK (page_of (st, "0", 100) == ids);
           LB_CHECK (page_of (st, "not an id", 100).empty ());
           LB_CHECK (page_of (st, ids.back (), 100).empty ());
           LB_CHECK (page_of (st, "", 0).empty ());
           const std::string gone = ids[3];
           LB_REQUIRE (st.remove (gone).ok ());
           LB_CHECK (
               (page_of (st, gone, 1) == std::vector<std::string>{ ids[4] }));
         });

  add ("list_pages_follow_changes",
       [] (store &st)
         {
           for (unsigned i = 1; i <= 10; ++i)
             {
               put_object (st, test_id (i * 10), "x");
             }
           LB_CHECK (
               (page_of (st, "", 2)
                == std::vector<std::string>{ test_id (10), test_id (20) }));
           put_object (st, test_id (15), "before the cursor");
           put_object (st, test_id (55), "after it");
           put_object (st, test_id (70), "replaced");
           LB_REQUIRE (st.remove (test_id (40)).ok ());
           LB_REQUIRE (st.remove (test_id (100)).ok ());
           put_object (st, test_id (60), "removed and back");
           LB_REQUIRE (st.remove (test_id (60)).ok ());
           put_object (st, test_id (60), "again");
           LB_CHECK ((page_of (st, test_id (20), 3)
                      == std::vector<std::string>{ test_id (30), test_id (50),
                                                   test_id (55) }));
           LB_CHECK (
               (page_of (st, test_id (55), 5)
                == std::vector<std::string>{ test_id (60), test_id (70),
                                             test_id (80), test_id (90) }));
         });

  add ("list_stops_early",
       [] (store &st)
         {
           for (unsigned i = 0; i < 10; ++i)
             {
               put_object (st, test_id (i), "x");
             }
           int calls = 0;
           LB_REQUIRE (
               st.list ([&] (std::string_view) { return ++calls < 3; }).ok ());
           LB_CHECK_EQ (calls, 3);
         });

  add ("concurrent_writers",
       [] (store &st)
         {
           std::vector<std::thread> threads;
           std::atomic<int> failures{ 0 };
           for (unsigned t = 0; t < 4; ++t)
             {
               threads.emplace_back (
                   [&st, &failures, t]
                     {
                       for (unsigned i = 0; i < 25; ++i)
                         {
                           const std::string id = test_id (t * 1000 + i);
                           auto up = st.put (id);
                           if (!up || !up->write (pattern (2000, t * 1000 + i))
                               || !up->commit ())
                             {
                               ++failures;
                             }
                         }
                     });
             }
           for (auto &t : threads)
             {
               t.join ();
             }
           LB_CHECK_EQ (failures.load (), 0);
           LB_CHECK_EQ (all_ids (st).size (), 100u);
           LB_CHECK (read_object (st, test_id (3007)) == pattern (2000, 3007));
         });

  add ("concurrent_replace_is_atomic",
       [] (store &st)
         {
           // Each version v has body pattern (20000, v) and tag v=<v>: a
           // reader must always get one whole version, with its own
           // metadata, and every read and commit must succeed.
           const auto version = [] (unsigned v)
             { return with_tags ({ { "v", std::to_string (v) } }); };
           put_object (st, test_id (1), pattern (20000, 0), version (0));
           std::atomic<bool> stop{ false };
           std::atomic<int> torn{ 0 };
           std::atomic<int> reads{ 0 };
           std::atomic<int> read_errors{ 0 };
           std::atomic<int> commit_errors{ 0 };

           std::thread reader (
               [&]
                 {
                   while (!stop || reads == 0)
                     {
                       auto down = st.get (test_id (1));
                       if (!down)
                         {
                           ++read_errors;
                           continue;
                         }
                       auto data = down->read_all ();
                       if (!data)
                         {
                           ++read_errors;
                           continue;
                         }
                       ++reads;
                       const auto &tags = down->info ().tags;
                       const auto v = tags.find ("v");
                       if (v == tags.end () || down->info ().size != 20000
                           || *data
                                  != pattern (20000,
                                              static_cast<unsigned> (
                                                  std::stoul (v->second))))
                         {
                           ++torn;
                         }
                     }
                 });

           std::vector<std::thread> writers;
           for (unsigned t = 1; t < 8; ++t)
             {
               writers.emplace_back (
                   [&, t]
                     {
                       for (int i = 0; i < 5; ++i)
                         {
                           auto up = st.put (test_id (1), version (t));
                           if (!up || !up->write (pattern (20000, t))
                               || !up->commit ())
                             {
                               ++commit_errors;
                             }
                         }
                     });
             }
           for (auto &w : writers)
             {
               w.join ();
             }
           stop = true;
           reader.join ();
           LB_CHECK_EQ (commit_errors.load (), 0);
           LB_CHECK_EQ (read_errors.load (), 0);
           LB_CHECK (reads.load () > 0);
           LB_CHECK_EQ (torn.load (), 0);
           LB_CHECK_EQ (used_bodies (st), 1u);
         });

  add ("create_lets_one_writer_win",
       [] (store &st)
         {
           std::vector<std::thread> threads;
           std::atomic<int> created{ 0 };
           std::atomic<int> refused{ 0 };
           for (unsigned t = 0; t < 6; ++t)
             {
               threads.emplace_back (
                   [&st, &created, &refused, t]
                     {
                       auto up = st.put (test_id (1), {}, write_mode::create);
                       if (!up || !up->write (pattern (100, t)))
                         {
                           return;
                         }
                       const auto r = up->commit ();
                       created += r.ok () ? 1 : 0;
                       refused += r.code () == errc::exists ? 1 : 0;
                     });
             }
           for (auto &t : threads)
             {
               t.join ();
             }
           LB_CHECK_EQ (created.load (), 1);
           LB_CHECK_EQ (refused.load (), 5);
           LB_CHECK_EQ (used_bodies (st), 1u);
         });
}

} // namespace liteblob::testing

#endif
