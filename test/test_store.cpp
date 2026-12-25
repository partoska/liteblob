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

// Store tests without HTTP: the conformance kit against the fs plugin and
// the in-memory test plugin, fs layout details and
// the store's own limits.

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <format>
#include <fstream>
#include <latch>
#include <liteblob/liteblob.hpp>
#include <liteblob/testing/conformance.hpp>
#include <liteblob/testing/lbtest.hpp>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifndef _WIN32
#include <unistd.h>
#endif

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Private
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

namespace fs = std::filesystem;
using liteblob::errc;
using liteblob::testing::detail::put_object;
using liteblob::testing::detail::read_object;
using liteblob::testing::detail::with_tags;

fs::path g_root;

// A fresh directory under the test root.
fs::path
fresh_dir ()
{
  static std::atomic<int> counter{ 0 };
  fs::path dir = g_root / ("t" + std::to_string (++counter));
  fs::create_directories (dir);
  return dir;
}

// Two levels of shard folders, unless told otherwise.
liteblob::config
fs_config (const fs::path &dir, const char *depth = "2")
{
  liteblob::config cfg;
  cfg.plugin = "fs";
  if (depth != nullptr)
    {
      cfg.options["depth"] = depth;
    }
  cfg.store = (dir / "store").string ();
  cfg.meta = (dir / "meta").string ();
  return cfg;
}

std::shared_ptr<liteblob::store>
open_store (const liteblob::config &cfg)
{
  auto st = liteblob::store::open (cfg);
  if (!st)
    {
      lbtest::print (stderr, "  " + st.err ().what () + "\n");
    }
  LB_REQUIRE (st.ok ());
  return *st;
}

// Opens files written by hand, which carry no store marks.
std::shared_ptr<liteblob::store>
adopt_store (liteblob::config cfg)
{
  cfg.adopt = true;
  return open_store (cfg);
}

void
write_file (const fs::path &path, const std::string &data)
{
  fs::create_directories (path.parent_path ());
  std::ofstream out (path, std::ios::binary);
  out << data;
}

std::string
read_file (const fs::path &path)
{
  std::ifstream in (path, std::ios::binary);
  return std::string (std::istreambuf_iterator<char> (in), {});
}

std::size_t
count_files (const fs::path &dir)
{
  std::size_t n = 0;
  for (const auto &e : fs::directory_iterator (dir))
    {
      n += e.is_regular_file () ? 1 : 0;
    }
  return n;
}

std::vector<std::string>
sorted_ids (liteblob::store &st)
{
  auto ids = st.list ().value ();
  std::sort (ids.begin (), ids.end ());
  return ids;
}

const std::string ID = "0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1";

// The files of the bodies of id in dir, <id>.<version> or <id>.
std::vector<fs::path>
bodies_in (const fs::path &dir, const std::string &id = ID)
{
  std::vector<fs::path> out;
  std::error_code ec;
  for (const auto &e : fs::directory_iterator (dir, ec))
    {
      if (e.path ().filename ().string ().rfind (id, 0) == 0)
        {
          out.push_back (e.path ());
        }
    }
  return out;
}

// Everything a sweep would remove, whatever its age.
liteblob::sweep_result
sweep_all (liteblob::store &st, bool dry_run = false)
{
  liteblob::sweep_options o;
  o.min_age_ms = -60000;
  o.dry_run = dry_run;
  auto r = st.sweep (o);
  LB_REQUIRE (r.ok ());
  return *r;
}

} // namespace

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - fs layout
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

LB_TEST (fs_shards_by_last_four_digits)
{
  const fs::path dir = fresh_dir ();
  auto st = open_store (fs_config (dir));
  put_object (*st, ID, "body", with_tags ({ { "k", "v" } }));

  const auto bodies = bodies_in (dir / "store" / "3f" / "a1");
  LB_REQUIRE_EQ (bodies.size (), 1u);
  LB_CHECK_EQ (read_file (bodies[0]), "body");
  const std::string meta
      = read_file (dir / "meta" / "3f" / "a1" / (ID + ".ini"));
  LB_CHECK (meta.find ("body=" + bodies[0].filename ().string ().substr (37))
            != std::string::npos);
  LB_CHECK (meta.find ("[meta]") == 0);
  LB_CHECK (meta.find ("[tags]\nk=v") != std::string::npos);
  LB_CHECK (!fs::exists (dir / "store" / ID));
}

LB_TEST (log_lines_go_to_the_sink_only)
{
  const fs::path dir = fresh_dir ();
  std::vector<std::pair<liteblob::log_level, std::string>> lines;
  std::mutex m;
  auto cfg = fs_config (dir);
  cfg.log = [&] (liteblob::log_level level, std::string_view line)
    {
      std::lock_guard<std::mutex> lock (m);
      lines.emplace_back (level, std::string (line));
    };
  auto st = open_store (cfg);
  put_object (*st, ID, "body");
  std::ofstream (dir / "meta" / "3f" / "a1" / (ID + ".ini")) << "[broken\n";
  LB_REQUIRE_EQ (st->head (ID).code (), errc::damaged);
  int errors = 0;
  for (const auto &[level, line] : lines)
    {
      if (level == liteblob::log_level::error)
        {
          ++errors;
          LB_CHECK (line.find ("damaged") != std::string::npos);
        }
    }
  LB_CHECK_EQ (errors, 1);
  LB_CHECK (lines.front ().second.rfind ("fs: ", 0) == 0); // Plugin lines.
}

LB_TEST (fs_rejects_bad_options)
{
  const fs::path dir = fresh_dir ();
  auto cfg = fs_config (dir);
  for (const char *depth : { "3", "", "-1", "two" })
    {
      cfg.options = { { "depth", depth } };
      LB_CHECK (!liteblob::store::open (cfg));
    }

  cfg.options = { { "colour", "blue" } };
  auto st = liteblob::store::open (cfg);
  LB_REQUIRE (!st);
  LB_CHECK (st.err ().what ().find ("colour") != std::string::npos);

  cfg.options = { { "fsync", "maybe" } };
  LB_CHECK (!liteblob::store::open (cfg));

  cfg.options = { { "fsync", "true" } };
  put_object (*open_store (cfg), ID, "synced");
  LB_CHECK_EQ (read_object (*open_store (cfg), ID), "synced");
}

LB_TEST (fs_temp_files_do_not_stay)
{
  const fs::path dir = fresh_dir ();
  auto st = open_store (fs_config (dir));
  put_object (*st, ID, "kept");
  {
    auto up = st->put (ID);
    LB_REQUIRE (up.ok ());
    LB_REQUIRE (up->write ("dropped").ok ());
  }
  LB_CHECK_EQ (count_files (dir / "store" / ".tmp"), 0u);
  LB_CHECK_EQ (count_files (dir / "meta" / ".tmp"), 0u);

  // Leftovers of a crash are removed when the store opens.
  const fs::path tmp = dir / "store" / ".tmp";
  const std::string suffix = ".0123456789abcdef.tmp";
  const fs::path stale = tmp / (ID + suffix);
  const fs::path stale_mark = tmp / ("store-id" + suffix);
  const fs::path fresh = tmp / (ID + ".fedcba9876543210.tmp");
  const fs::path report = tmp / "report.txt"; // Not one of ours.
  const fs::path other = tmp / ("report" + suffix);
  const fs::path odd = tmp / (ID + ".0123456789abcdeX.tmp");
  const auto make_old = [] (const fs::path &file)
    {
      write_file (file, "x");
      fs::last_write_time (file, fs::file_time_type::clock::now ()
                                     - std::chrono::hours (2));
    };
  for (const fs::path &file : { stale, stale_mark, report, other, odd })
    {
      make_old (file);
    }
  write_file (fresh, "x");
  // A layout is only written among the bodies.
  const fs::path stale_layout = tmp / ("layout" + suffix);
  const fs::path no_layout = dir / "meta" / ".tmp" / ("layout" + suffix);
  make_old (stale_layout);
  make_old (no_layout);
  const fs::path folder
      = tmp / ("0190f5e2-7c3a-7d1e-9b2a-000000000000" + suffix);
  fs::create_directory (folder);
  // Not every Windows runtime can set the time of a folder; then it is one
  // more that is too young to go.
  std::error_code folder_ec;
  fs::last_write_time (
      folder, fs::file_time_type::clock::now () - std::chrono::hours (2),
      folder_ec);
#ifndef _WIN32
  LB_CHECK (!folder_ec);
#endif
#ifndef _WIN32
  const fs::path link
      = tmp / ("0190f5e2-7c3a-7d1e-9b2a-000000000001" + suffix);
  fs::create_symlink (report, link); // To an old file.
#endif
  st.reset ();
  open_store (fs_config (dir));
  LB_CHECK (!fs::exists (stale));
  LB_CHECK (!fs::exists (stale_mark));
  LB_CHECK (fs::exists (fresh));
  LB_CHECK (fs::exists (report));
  LB_CHECK (fs::exists (other));
  LB_CHECK (fs::exists (odd));
  LB_CHECK (!fs::exists (stale_layout));
  LB_CHECK (fs::exists (no_layout));
  LB_CHECK (fs::is_directory (folder));
#ifndef _WIN32
  LB_CHECK (fs::is_symlink (link));
#endif

  // Nor from the halves of two stores.
  const fs::path second = fresh_dir ();
  open_store (fs_config (second));
  auto mixed = fs_config (dir);
  mixed.meta = fs_config (second).meta;
  make_old (stale);
  fs::create_directories (second / "meta" / ".tmp");
  make_old (second / "meta" / ".tmp" / stale.filename ());
  LB_CHECK (!liteblob::store::open (mixed));
  LB_CHECK (fs::exists (stale));
  LB_CHECK (fs::exists (second / "meta" / ".tmp" / stale.filename ()));

  // Nothing goes from a pair that is refused, and no folder is made in it.
  make_old (stale);
  fs::remove (dir / "store" / ".store-id");
  fs::remove (dir / "meta" / ".store-id");
  fs::remove_all (dir / "meta" / ".tmp");
  LB_CHECK (!liteblob::store::open (fs_config (dir)));
  LB_CHECK (fs::exists (stale));
  LB_CHECK (!fs::exists (dir / "meta" / ".tmp"));
}

LB_TEST (fs_list_ignores_strangers)
{
  const fs::path dir = fresh_dir ();
  auto st = open_store (fs_config (dir));
  put_object (*st, ID, "x");
  write_file (dir / "store" / "README", "not an object");
  write_file (dir / "store" / "3f" / "a1" / "notes.txt", "not an object");
  write_file (dir / "store" / "zz" / "a1" / ID, "not a shard");
  LB_CHECK ((st->list ().value () == std::vector<std::string>{ ID }));
}

LB_TEST (fs_replace_removes_the_old_body)
{
  const fs::path dir = fresh_dir ();
  const fs::path shard = dir / "store" / "3f" / "a1";
  auto st = open_store (fs_config (dir));
  put_object (*st, ID, "first");
  const auto first = bodies_in (shard);
  put_object (*st, ID, "second");
  const auto second = bodies_in (shard);
  LB_REQUIRE_EQ (first.size (), 1u);
  LB_REQUIRE_EQ (second.size (), 1u);
  LB_CHECK (first[0] != second[0]);

  // A tag update changes the version, not the body.
  const auto before = st->head (ID).value ();
  LB_REQUIRE (st->update_tags (ID, { { "k", "v" } }).ok ());
  LB_CHECK (bodies_in (shard) == second);
  LB_CHECK (st->head (ID).value ().version != before.version);
  LB_CHECK_EQ (read_object (*st, ID), "second");
  LB_REQUIRE (st->remove (ID).ok ());
  LB_CHECK (bodies_in (shard).empty ());
}

LB_TEST (fs_crash_leaves_the_old_version_and_a_body_to_sweep)
{
  // What a crash leaves behind: a new body, stored but not published.
  const fs::path dir = fresh_dir ();
  const fs::path shard = dir / "store" / "3f" / "a1";
  const std::string id2 = "0190f5e2-7c3a-7d1e-9b2a-000000003fa1";
  {
    auto st = open_store (fs_config (dir));
    put_object (*st, ID, "old");
  }
  const fs::path replacing = shard / (ID + ".00000000000000aa");
  const fs::path creating = shard / (id2 + ".00000000000000bb");
  write_file (replacing, "new!!");
  write_file (creating, "half");

  auto st = open_store (fs_config (dir));
  LB_CHECK_EQ (read_object (*st, ID), "old");
  LB_CHECK_EQ (st->head (id2).code (), errc::not_found);
  LB_CHECK ((st->list ().value () == std::vector<std::string>{ ID }));

  // Young bodies stay: another process may be about to publish them.
  auto young = st->sweep ();
  LB_REQUIRE (young.ok ());
  LB_CHECK_EQ (young->bodies, 3u);
  LB_CHECK_EQ (young->removed, 0u);
  LB_CHECK_EQ (sweep_all (*st, true).removed, 2u);
  LB_CHECK (fs::exists (replacing));

  const auto swept = sweep_all (*st);
  LB_CHECK_EQ (swept.removed, 2u);
  LB_CHECK_EQ (swept.bytes, 9u);
  LB_CHECK_EQ (swept.failed, 0u);
  LB_CHECK (!fs::exists (replacing));
  LB_CHECK (!fs::exists (creating));
  LB_CHECK_EQ (read_object (*st, ID), "old");
}

LB_TEST (fs_damaged_objects_can_be_replaced_and_removed)
{
  const fs::path dir = fresh_dir ();
  auto cfg = fs_config (dir);
  cfg.cache = 0;
  auto st = open_store (cfg);
  const fs::path meta = dir / "meta" / "3f" / "a1" / (ID + ".ini");
  put_object (*st, ID, "one");
  write_file (meta, "[meta\n");
  LB_CHECK_EQ (st->get (ID).code (), errc::damaged);
  LB_CHECK_EQ (sweep_all (*st).failed, 1u); // Not known whose body it is.
  auto up = st->put (ID, {}, liteblob::write_mode::create);
  LB_REQUIRE (up.ok ());
  LB_CHECK_EQ (up->commit ().code (), errc::exists);

  put_object (*st, ID, "two");
  LB_CHECK_EQ (read_object (*st, ID), "two");
  LB_CHECK_EQ (sweep_all (*st).removed, 1u);

  write_file (meta, "[meta\n");
  LB_CHECK (st->remove (ID).ok ());
  LB_CHECK_EQ (st->head (ID).code (), errc::not_found);
  LB_CHECK_EQ (sweep_all (*st).removed, 1u);
}

LB_TEST (fs_plain_bodies_stay_readable)
{
  // Sharded objects stored before bodies had versions.
  const fs::path dir = fresh_dir ();
  const fs::path plain = dir / "store" / "3f" / "a1" / ID;
  const fs::path meta = dir / "meta" / "3f" / "a1" / (ID + ".ini");
  write_file (plain, "plain");
  write_file (meta, "[meta]\nformat=1\nsize=5\n[tags]\nk=v\n");
  // Metadata left without its body is no object.
  const std::string gone = "0190f5e2-7c3a-7d1e-9b2a-000000000001";
  write_file (dir / "meta" / "00" / "01" / (gone + ".ini"), "[tags]\nk=v\n");
  // One with [meta] names a body, so without it something is wrong.
  const std::string lost = "0190f5e2-7c3a-7d1e-9b2a-000000000002";
  write_file (dir / "meta" / "00" / "02" / (lost + ".ini"),
              "[meta]\nformat=1\nsize=5\n");

  auto cfg = fs_config (dir);
  cfg.cache = 0;
  auto st = adopt_store (cfg);
  LB_CHECK_EQ (read_object (*st, ID), "plain");
  LB_CHECK_EQ (st->head (gone).code (), errc::not_found);
  LB_CHECK_EQ (st->head (lost).code (), errc::damaged);
  LB_CHECK_EQ (st->get (lost).code (), errc::damaged);
  LB_REQUIRE (st->remove (lost).ok ());
  LB_CHECK_EQ (st->head (lost).code (), errc::not_found);
  put_object (*st, gone, "again");
  LB_CHECK_EQ (read_object (*st, gone), "again");

  LB_REQUIRE (st->update_tags (ID, { { "n", "1" } }).ok ());
  LB_CHECK_EQ (read_object (*st, ID), "plain");
  put_object (*st, ID, "versioned");
  LB_CHECK (!fs::exists (plain));

  // A replaced plain body that could not be removed must not come back as
  // an object when the new version is deleted.
  write_file (plain, "plain");
  LB_CHECK_EQ (read_object (*st, ID), "versioned");
  LB_REQUIRE (st->update_tags (ID, { { "n", "2" } }).ok ());
  LB_REQUIRE (st->remove (ID).ok ());
  LB_CHECK (!fs::exists (plain));
  LB_CHECK_EQ (st->head (ID).code (), errc::not_found);
}

// The id of a store whose two directories are marked with it.
std::string
store_id_of (const fs::path &dir)
{
  const std::string store = read_file (dir / "store" / ".store-id");
  const std::string tags = read_file (dir / "meta" / ".store-id");
  LB_CHECK (store.ends_with ("-store\n"));
  LB_CHECK (tags.ends_with ("-meta\n"));
  const std::string id = store.substr (0, store.find ('-'));
  LB_CHECK_EQ (tags.substr (0, tags.find ('-')), id);
  return id;
}

LB_TEST (fs_refuses_directories_in_the_wrong_place)
{
  const fs::path dir = fresh_dir ();
  put_object (*open_store (fs_config (dir)), ID, "kept");
  const fs::path store = dir / "store";
  const fs::path tags = dir / "meta";
  const auto refused = [] (const fs::path &s, const fs::path &t)
    {
      for (int how = 0; how < 3; ++how)
        {
          auto cfg = fs_config ({});
          cfg.store = s.string ();
          cfg.meta = t.string ();
          cfg.read_only = how == 1;
          cfg.adopt = how == 2; // Not even then.
          LB_CHECK_EQ (liteblob::store::open (cfg).code (), errc::invalid);
        }
    };
  refused (tags, store);
  refused (store, store);
  refused (store, store / ".." / "store");
  refused (store, tags / ".." / "store" / ".");
  // Also a store without marks, with and without shards.
  fs::remove (store / ".store-id");
  fs::remove (tags / ".store-id");
  refused (tags, store);
  LB_CHECK (!fs::exists (tags / ".store-id"));
  LB_CHECK_EQ (read_object (*adopt_store (fs_config (dir)), ID), "kept");
  const fs::path flat = fresh_dir ();
  write_file (flat / "store" / ID, "flat");
  write_file (flat / "meta" / (ID + ".ini"), "[tags]\na=b\n");
  refused (flat / "meta", flat / "store");
}

LB_TEST (fs_metadata_serves_one_store)
{
  // Two stores that share the default metadata directory, both still empty.
  const fs::path dir = fresh_dir ();
  auto photos = fs_config (dir);
  photos.store = (dir / "photos").string ();
  auto videos = fs_config (dir);
  videos.store = (dir / "videos").string ();
  open_store (photos);
  LB_CHECK_EQ (liteblob::store::open (videos).code (), errc::invalid);
  LB_CHECK (!fs::exists (dir / "videos"));
  fs::create_directories (dir / "videos");
  LB_CHECK_EQ (liteblob::store::open (videos).code (), errc::invalid);
  for (const auto &e : fs::directory_iterator (dir / "videos"))
    {
      LB_CHECK_EQ (e.path ().filename (), ".lock"); // Nothing else.
    }
  // And a store that is given another, empty metadata directory.
  auto other = photos;
  other.meta = (dir / "other").string ();
  LB_CHECK_EQ (liteblob::store::open (other).code (), errc::invalid);
  LB_CHECK (!fs::exists (dir / "other"));
  open_store (photos);
}

LB_TEST (fs_finishes_marking_a_new_store)
{
  // Stopped after the first mark, or after the second.
  for (const bool tags_too : { false, true })
    {
      const fs::path dir = fresh_dir ();
      open_store (fs_config (dir));
      const std::string id = store_id_of (dir);
      write_file (dir / "store" / ".store-id", id + "-store-new\n");
      if (!tags_too)
        {
          fs::remove (dir / "meta" / ".store-id");
        }
      open_store (fs_config (dir));
      LB_CHECK_EQ (store_id_of (dir), id);
    }
}

LB_TEST (fs_interrupted_marking_trusts_no_empty_metadata)
{
  // The store's mark says unfinished, and the metadata was mistyped: its
  // empty directory must not become that of the bodies.
  const fs::path dir = fresh_dir ();
  put_object (*open_store (fs_config (dir)), ID, "kept");
  const std::string id = store_id_of (dir);
  write_file (dir / "store" / ".store-id", id + "-store-new\n");
  fs::create_directories (dir / "typo");
  auto cfg = fs_config (dir);
  cfg.meta = (dir / "typo").string ();
  LB_CHECK_EQ (liteblob::store::open (cfg).code (), errc::invalid);
  LB_CHECK (!fs::exists (dir / "typo" / ".store-id"));
  // Told to use it, the store gets a new id, and the former half is out.
  fs::copy (dir / "store", dir / "other", fs::copy_options::recursive);
  cfg.store = (dir / "other").string ();
  adopt_store (cfg);
  cfg.meta = (dir / "meta").string ();
  LB_CHECK_EQ (liteblob::store::open (cfg).code (), errc::invalid);
  // With the metadata that has its mark, it is finished.
  LB_CHECK_EQ (read_object (*open_store (fs_config (dir)), ID), "kept");
  LB_CHECK_EQ (store_id_of (dir), id);
}

LB_TEST (fs_adopting_retires_the_other_half)
{
  const fs::path dir = fresh_dir ();
  put_object (*open_store (fs_config (dir)), ID, "kept");
  const auto store_mark
      = [&dir] { return read_file (dir / "store" / ".store-id"); };
  auto restored = fs_config (dir);
  restored.meta = (dir / "restored").string ();
  for (const bool marked : { false, true })
    {
      const std::string former = store_mark ();
      // A copy without its mark, then one with that of another store.
      fs::remove_all (dir / "restored");
      fs::copy (dir / "meta", dir / "restored", fs::copy_options::recursive);
      fs::remove (dir / "restored" / ".store-id");
      if (marked)
        {
          write_file (dir / "restored" / ".store-id", "another-meta\n");
        }
      const std::string other = "0190f5e2-7c3a-7d1e-9b2a-000000000000";
      put_object (*adopt_store (restored), other, "new");

      // The former metadata does not know the new object, so a sweep with
      // it would remove the body.
      LB_CHECK_EQ (liteblob::store::open (fs_config (dir)).code (),
                   errc::invalid);
      LB_CHECK_EQ (read_object (*open_store (restored), other), "new");

      // Adopting what belongs together already changes nothing.
      const std::string now = store_mark ();
      LB_CHECK (now != former);
      adopt_store (restored);
      LB_CHECK_EQ (store_mark (), now);

      adopt_store (fs_config (dir));
      LB_CHECK_EQ (liteblob::store::open (restored).code (), errc::invalid);
    }
}

LB_TEST (fs_restored_metadata_deletes_nothing)
{
  // Yesterday's metadata, whose body was replaced since.
  const fs::path dir = fresh_dir ();
  auto cfg = fs_config (dir);
  cfg.cache = 0;
  auto st = open_store (cfg);
  put_object (*st, ID, "old");
  const fs::path meta = dir / "meta" / "3f" / "a1" / (ID + ".ini");
  const std::string yesterday = read_file (meta);
  put_object (*st, ID, "new");
  const std::string today = read_file (meta);
  write_file (meta, yesterday);
  LB_CHECK_EQ (st->head (ID).code (), errc::damaged);
  LB_CHECK_EQ (st->head (ID, liteblob::body_check::none).code (), errc::ok);
  LB_CHECK_EQ (st->get (ID).code (), errc::damaged);
  LB_CHECK_EQ (st->update_tags (ID, { { "a", "b" } }).code (), errc::damaged);
  LB_CHECK_EQ (read_file (meta), yesterday);
  for (const bool dry_run : { true, false })
    {
      const auto swept = sweep_all (*st, dry_run);
      LB_CHECK_EQ (swept.removed, 0u);
      LB_CHECK_EQ (swept.failed, 1u);
    }
  write_file (meta, today);
  LB_CHECK_EQ (read_object (*st, ID), "new");
  // What is really unused still goes.
  write_file (dir / "store" / "3f" / "a1" / (ID + ".0123456789abcdef"), "x");
  LB_CHECK_EQ (sweep_all (*st).removed, 1u);
  LB_CHECK_EQ (read_object (*st, ID), "new");
}

LB_TEST (fs_body_cut_short_deletes_nothing)
{
  // Older metadata again, and only a part of its body.
  const fs::path dir = fresh_dir ();
  auto cfg = fs_config (dir);
  cfg.cache = 0;
  auto st = open_store (cfg);
  put_object (*st, ID, "old");
  const fs::path meta = dir / "meta" / "3f" / "a1" / (ID + ".ini");
  const std::string yesterday = read_file (meta);
  const fs::path body = bodies_in (dir / "store" / "3f" / "a1").at (0);
  put_object (*st, ID, "new");
  const std::string today = read_file (meta);
  for (const char *part : { "o", "", "old and more" })
    {
      write_file (meta, yesterday);
      write_file (body, part);
      LB_CHECK_EQ (st->head (ID).code (), errc::damaged);
      LB_CHECK_EQ (st->update_tags (ID, { { "a", "b" } }).code (),
                   errc::damaged);
      LB_CHECK_EQ (read_file (meta), yesterday);
      const auto swept = sweep_all (*st);
      LB_CHECK_EQ (swept.removed, 0u);
      LB_CHECK_EQ (swept.failed, 1u);
    }
  // The whole one was kept, and now the damaged one goes.
  write_file (meta, today);
  LB_CHECK_EQ (sweep_all (*st).removed, 1u);
  LB_CHECK_EQ (read_object (*st, ID), "new");
}

#ifndef _WIN32 // There the file would really take up the space.
LB_TEST (fs_bodies_over_4_gib)
{
  // Sizes and offsets that 32 bits do not hold. The body is a sparse file,
  // grown behind the store's back.
  constexpr std::uint64_t SIZE = (5ull << 30) + 3;
  const fs::path dir = fresh_dir ();
  auto cfg = fs_config (dir);
  cfg.cache = 0;
  auto st = open_store (cfg);
  put_object (*st, ID, "abc");
  const fs::path body = bodies_in (dir / "store" / "3f" / "a1").at (0);
  fs::resize_file (body, SIZE - 3);
  {
    std::ofstream out (body, std::ios::binary | std::ios::app);
    out << "end";
  }
  LB_REQUIRE_EQ (fs::file_size (body), SIZE);
  const fs::path meta = dir / "meta" / "3f" / "a1" / (ID + ".ini");
  std::string text = read_file (meta);
  const std::size_t at = text.find ("size");
  LB_REQUIRE (at != std::string::npos);
  const std::size_t digit = text.find ('3', at);
  LB_REQUIRE (digit != std::string::npos);
  text.replace (digit, 1, std::to_string (SIZE));
  write_file (meta, text);

  auto info = st->head (ID);
  LB_REQUIRE (info.ok ());
  LB_CHECK_EQ (info->size, SIZE);
  auto tail = st->get (ID, SIZE - 5);
  LB_REQUIRE (tail.ok ());
  LB_CHECK_EQ (tail->read_all ().value (), std::string ("\0\0end", 5));
  auto head = st->get (ID, 0, 4);
  LB_REQUIRE (head.ok ());
  LB_CHECK_EQ (head->read_all ().value (), std::string ("abc\0", 4));
  if (sizeof (std::size_t) < 8)
    {
      // Refused, not cut short.
      auto whole = st->get (ID);
      LB_REQUIRE (whole.ok ());
      LB_CHECK_EQ (whole->read_all ().code (), errc::too_large);
    }
}
#endif

LB_TEST (fs_bodies_of_another_size_are_found_everywhere)
{
  // No older version around, and a cache that must not learn of it.
  for (const char *text : { "a", "", "aaaa" })
    {
      const fs::path dir = fresh_dir ();
      put_object (*open_store (fs_config (dir)), ID, "aaa");
      const fs::path body = bodies_in (dir / "store" / "3f" / "a1").at (0);
      write_file (body, text);
      for (const std::uint64_t cache : { 0u, 1u << 20 })
        {
          auto cfg = fs_config (dir);
          cfg.cache = cache;
          auto st = open_store (cfg);
          for (int i = 0; i < 2; ++i)
            {
              LB_CHECK_EQ (st->head (ID).code (), errc::damaged);
              auto down = st->get (ID);
              LB_CHECK (!down || !down->read_all ());
              LB_CHECK_EQ ((down ? down->read_all ().code () : down.code ()),
                           errc::damaged);
            }
          const auto swept = sweep_all (*st, true);
          LB_CHECK_EQ (swept.removed, 0u);
          LB_CHECK_EQ (swept.failed, 1u);
        }
    }
  // An empty object with something in its body.
  const fs::path dir = fresh_dir ();
  auto cfg = fs_config (dir);
  cfg.cache = 0;
  auto st = open_store (cfg);
  put_object (*st, ID, "");
  LB_CHECK_EQ (read_object (*st, ID), "");
  write_file (bodies_in (dir / "store" / "3f" / "a1").at (0), "x");
  LB_CHECK_EQ (st->get (ID).code (), errc::damaged);
}

LB_TEST (repairs_replace_only_damaged_objects)
{
  const fs::path dir = fresh_dir ();
  auto cfg = fs_config (dir);
  auto st = open_store (cfg);
  const auto repair = [&st] (const std::function<void ()> &meanwhile = {})
    {
      liteblob::write_options o;
      o.repair = true;
      auto up = st->put (ID, o);
      LB_REQUIRE (up.ok ());
      LB_REQUIRE (up->write ("repaired").ok ());
      if (meanwhile)
        {
          meanwhile ();
        }
      return up->commit ().code ();
    };
  const fs::path shard = dir / "store" / "3f" / "a1";
  const fs::path meta = dir / "meta" / "3f" / "a1" / (ID + ".ini");
  LB_CHECK_EQ (repair (), errc::precondition); // There is none.
  liteblob::write_options fresh;
  fresh.repair = true;
  LB_CHECK_EQ (st->create (fresh).code (), errc::invalid);
  LB_CHECK ((st->list ().value ().empty ()));
  put_object (*st, ID, "whole");
  LB_CHECK_EQ (repair (), errc::precondition);
  LB_CHECK_EQ (read_object (*st, ID), "whole");

  const std::map<std::string, std::function<void ()>> damages{
    { "lost", [&] { fs::remove (bodies_in (shard).at (0)); } },
    { "cut", [&] { write_file (bodies_in (shard).at (0), "wh"); } },
    { "metadata", [&] { write_file (meta, "[meta]\nformat=2\n"); } },
  };
  for (const auto &[_, damage] : damages)
    {
      damage ();
      LB_CHECK_EQ (repair (), errc::ok);
      LB_CHECK_EQ (read_object (*st, ID), "repaired");
      // Somebody else was quicker: theirs stays.
      damage ();
      LB_CHECK_EQ (repair ([&] { put_object (*st, ID, "newest"); }),
                   errc::precondition);
      LB_CHECK_EQ (read_object (*st, ID), "newest");
      sweep_all (*st); // What damaged metadata left behind.
      LB_CHECK_EQ (bodies_in (shard).size (), 1u);
    }
}

LB_TEST (stores_know_whether_they_were_used)
{
  const fs::path dir = fresh_dir ();
  fs::create_directories (dir / "store");
  fs::create_directories (dir / "meta");
  auto cfg = fs_config (dir);
  cfg.read_only = true;
  LB_CHECK (!open_store (cfg)->marked ());
  LB_CHECK_EQ (open_store (cfg)->confirm ().code (), errc::unsupported);
  LB_CHECK (open_store (fs_config (dir))->marked ());
  LB_CHECK (open_store (cfg)->marked ());
  LB_CHECK (open_store (cfg)->confirm ().ok ());
}

LB_TEST (adopting_succeeds_only_with_marks)
{
  const fs::path dir = fresh_dir ();
  auto cfg = fs_config (dir);
  cfg.adopt = true;
  LB_CHECK_EQ (liteblob::store::open (cfg).code (), errc::invalid);
  LB_CHECK (fs::is_empty (dir)); // Nothing to adopt, nothing made.
  fs::create_directories (dir / "store");
  fs::create_directories (dir / "meta");
  cfg.options["readonly"] = "yes";
  LB_CHECK_EQ (liteblob::store::open (cfg).code (), errc::unsupported);
  cfg.options.clear ();
  open_store (cfg);
  LB_CHECK_EQ (store_id_of (dir).size (), 32u);

  liteblob::config none;
  none.plugin = LITEBLOB_TEST_MEM_SHORT_PLUGIN;
  none.adopt = true;
  LB_CHECK_EQ (liteblob::store::open (none).code (), errc::unsupported);
}

LB_TEST (fs_refuses_the_metadata_of_another_store)
{
  const fs::path a = fresh_dir ();
  const fs::path b = fresh_dir ();
  put_object (*open_store (fs_config (a)), ID, "a");
  put_object (*open_store (fs_config (b)), ID, "b");
  const std::string id_a = store_id_of (a);
  LB_CHECK_EQ (id_a.size (), 32u);
  LB_CHECK (store_id_of (b) != id_a);

  const auto refused = [] (const fs::path &store, const fs::path &tags)
    {
      for (const char *readonly : { "yes", "no" })
        {
          auto cfg = fs_config ({});
          cfg.store = store.string ();
          cfg.meta = tags.string ();
          cfg.options["readonly"] = readonly;
          const auto st = liteblob::store::open (cfg);
          LB_REQUIRE (!st);
          LB_CHECK_EQ (st.code (), errc::invalid);
          // It says which paths, or the one that is missing.
          const std::string why = st.err ().what ();
          const auto named = [&why] (const fs::path &p)
            {
              return why.find (fs::weakly_canonical (p).string ())
                     != std::string::npos;
            };
          LB_CHECK (named (store));
          LB_CHECK (named (tags) || !fs::exists (store));
        }
    };
  refused (a / "store", b / "meta");

  // Nor with one half unmarked, empty or not.
  const fs::path empty = fresh_dir ();
  fs::create_directories (empty / "store");
  fs::create_directories (empty / "meta");
  refused (a / "store", empty / "meta");
  refused (empty / "store", a / "meta");
  LB_CHECK (!fs::exists (empty / "store" / ".store-id"));
  LB_CHECK (!fs::exists (empty / "meta" / ".store-id"));

  // Nothing is made next to the data for a mistyped path.
  refused (a / "store", a / "tagz");
  refused (a / "stor", a / "meta");
  LB_CHECK (!fs::exists (a / "tagz"));
  LB_CHECK (!fs::exists (a / "stor"));

  LB_CHECK_EQ (read_object (*open_store (fs_config (a)), ID), "a");

  // Until told that they belong together.
  auto cfg = fs_config (a);
  cfg.meta = (b / "meta").string ();
  cfg.adopt = true;
  auto st = open_store (cfg);
  // Both have this object, but the body of one is not that of the other.
  LB_CHECK_EQ (st->head (ID, liteblob::body_check::none).code (), errc::ok);
  LB_CHECK_EQ (st->head (ID).code (), errc::damaged);
  st.reset ();
  cfg.adopt = false;
  open_store (cfg);
}

LB_TEST (fs_needs_its_marks)
{
  const fs::path dir = fresh_dir ();
  auto cfg = fs_config (dir);
  put_object (*open_store (cfg), ID, "kept");
  const fs::path ids[]
      = { dir / "store" / ".store-id", dir / "meta" / ".store-id" };
  for (int missing = 1; missing < 4; ++missing)
    {
      // Neither, or one (copied from elsewhere, or lost).
      const std::string before = read_file (ids[0]);
      for (int i = 0; i < 2; ++i)
        {
          if ((missing & (1 << i)) != 0)
            {
              fs::remove (ids[i]);
            }
        }
      // Read-only, a store without marks opens: nothing can be lost.
      auto c = cfg;
      c.read_only = true;
      LB_CHECK_EQ (liteblob::store::open (c).code (),
                   missing == 3 ? errc::ok : errc::invalid);
      const auto refused = liteblob::store::open (cfg);
      LB_REQUIRE (!refused);
      LB_CHECK (refused.err ().what ().find ("liteblob adopt")
                != std::string::npos);
      LB_CHECK_EQ (read_object (*adopt_store (cfg), ID), "kept");
      LB_CHECK_EQ (store_id_of (dir).size (), 32u);
      // A new id: a half with the former one no longer fits.
      LB_CHECK (read_file (ids[0]) != before);
    }
}

LB_TEST (fs_names_the_old_metadata_directory)
{
  // Its metadata in "tags", as the directory was called before.
  const fs::path dir = fresh_dir ();
  auto old = fs_config (dir);
  old.meta = (dir / "tags").string ();
  put_object (*open_store (old), ID, "kept");
  const auto st = liteblob::store::open (fs_config (dir));
  LB_REQUIRE (!st);
  LB_CHECK (st.err ().what ().find ("rename it") != std::string::npos);
  LB_CHECK (!fs::exists (dir / "meta"));
  fs::rename (dir / "tags", dir / "meta");
  LB_CHECK_EQ (read_object (*open_store (fs_config (dir)), ID), "kept");
}

LB_TEST (fs_depth_is_chosen_once)
{
  const std::vector<std::pair<const char *, fs::path>> layouts
      = { { nullptr, "" }, { "0", "" }, { "1", "a1" }, { "2", "3f/a1" } };
  for (const auto &[depth, where] : layouts)
    {
      const fs::path dir = fresh_dir ();
      put_object (*open_store (fs_config (dir, depth)), ID, "here");
      LB_CHECK_EQ (bodies_in (dir / "store" / where).size (), 1u);
      LB_CHECK (fs::exists (dir / "meta" / where / (ID + ".ini")));
      const std::string recorded = read_file (dir / "store" / ".liteblob");
      LB_CHECK (recorded.find (std::string ("depth = ")
                               + (depth != nullptr ? depth : "0") + "\n")
                != std::string::npos);

      // The recorded depth holds, asked for or not; another is refused.
      auto st = open_store (fs_config (dir, nullptr));
      LB_CHECK_EQ (read_object (*st, ID), "here");
      LB_CHECK ((st->list ().value () == std::vector<std::string>{ ID }));
      st.reset ();
      for (const char *other : { "0", "1", "2" })
        {
          const bool same
              = std::string_view (depth != nullptr ? depth : "0") == other;
          LB_CHECK_EQ (liteblob::store::open (fs_config (dir, other)).ok (),
                       same);
        }

      // Without its record, nothing tells where the objects are.
      fs::remove (dir / "store" / ".liteblob");
      LB_CHECK (!liteblob::store::open (fs_config (dir, nullptr)));
      write_file (dir / "store" / ".liteblob", "[layout]\ndepth = 7\n");
      LB_CHECK (!liteblob::store::open (fs_config (dir, nullptr)));
    }
}

LB_TEST (fs_adopts_objects_of_any_depth)
{
  // Bodies without a version, as earlier versions stored them, one of them
  // without metadata, and no layout file.
  const std::string bare = "0190f5e2-7c3a-7d1e-9b2a-000000000000";
  const std::vector<std::array<std::string, 3>> layouts
      = { { "0", "", "" }, { "1", "a1", "00" }, { "2", "3f/a1", "00/00" } };
  for (const auto &[depth, where, other] : layouts)
    {
      const fs::path dir = fresh_dir ();
      write_file (dir / "store" / where / ID, "tagged");
      write_file (dir / "meta" / where / (ID + ".ini"), "[tags]\nkind=old\n");
      write_file (dir / "store" / other / bare, "bare");
      LB_CHECK (!liteblob::store::open (fs_config (dir, nullptr)));
      LB_CHECK (!fs::exists (dir / "store" / ".liteblob"));

      // Only another depth than that of the files is refused.
      auto wrong = fs_config (dir, depth == "2" ? "1" : "2");
      wrong.adopt = true;
      LB_CHECK (!liteblob::store::open (wrong));

      auto st = adopt_store (fs_config (dir, nullptr));
      LB_CHECK (
          read_file (dir / "store" / ".liteblob").find ("depth = " + depth)
          != std::string::npos);
      LB_CHECK (sorted_ids (*st) == (std::vector<std::string>{ bare, ID }));
      LB_CHECK_EQ (read_object (*st, bare), "bare");
      LB_CHECK_EQ (st->head (ID).value ().tags.at ("kind"), "old");
      put_object (*st, ID, "new");
      st.reset ();
      st = open_store (fs_config (dir, nullptr));
      LB_CHECK_EQ (read_object (*st, ID), "new");
      LB_CHECK (sorted_ids (*st) == (std::vector<std::string>{ bare, ID }));
    }
}

LB_TEST (fs_misplaced_files_hide_nothing)
{
  // A body or its metadata where no lookup finds it: neither a listing nor
  // a sweep may go on as if there were none.
  for (const std::string tree : { "meta", "store" })
    {
      for (const std::string where :
           { ".", "a1", "00/00", "3f/a2", "a1/3f", "3f", "3f/a1/a1",
             "3f/a1/old", "meta", "Copy of meta/3f/a1" })
        {
          for (const char *depth : { "0", "1", "2" })
            {
              const fs::path dir = fresh_dir ();
              auto st = open_store (fs_config (dir, depth));
              put_object (*st, ID, "kept");
              put_object (*st, "0190f5e2-7c3a-7d1e-9b2a-000000000000", "x");
              fs::path file;
              for (const auto &e :
                   fs::recursive_directory_iterator (dir / tree))
                {
                  if (e.path ().filename ().string ().starts_with (ID))
                    {
                      file = e.path ();
                    }
                }
              const fs::path to = dir / tree / where / file.filename ();
              if (fs::weakly_canonical (to) == fs::weakly_canonical (file))
                {
                  continue;
                }
              fs::create_directories (to.parent_path ());
              fs::rename (file, to);
              LB_CHECK_EQ (
                  st->list ([] (std::string_view) { return true; }).code (),
                  tree == "meta" ? errc::io : errc::ok);
              liteblob::sweep_options o;
              o.min_age_ms = 0;
              const auto r = st->sweep (o);
              LB_CHECK_EQ (r.code (), errc::io);
              LB_CHECK (fs::exists (to));
            }
        }
    }
}

LB_TEST (fs_metadata_among_the_bodies_is_found)
{
  for (const char *depth : { "0", "1", "2" })
    {
      const fs::path dir = fresh_dir ();
      auto st = open_store (fs_config (dir, depth));
      put_object (*st, ID, "kept");
      put_object (*st, "0190f5e2-7c3a-7d1e-9b2a-000000000000", "x");
      LB_CHECK (st->confirm ().ok ());
      // The same folders, but under the other root, one way and the other.
      for (const bool meta : { true, false })
        {
          const fs::path from = dir / (meta ? "meta" : "store");
          const fs::path to = dir / (meta ? "store" : "meta");
          fs::path file;
          for (const auto &e : fs::recursive_directory_iterator (from))
            {
              if (e.path ().filename ().string ().starts_with (ID))
                {
                  file = e.path ();
                }
            }
          const fs::path wrong = to / file.lexically_relative (from);
          fs::rename (file, wrong);
          LB_CHECK_EQ (st->confirm ().code (), errc::io);
          liteblob::sweep_options o;
          o.min_age_ms = 0;
          LB_CHECK_EQ (st->sweep (o).code (), errc::io);
          fs::rename (wrong, file);
        }
      LB_CHECK (st->confirm ().ok ());
      LB_CHECK_EQ (read_object (*st, ID), "kept");
    }
}

#ifndef _WIN32 // Folders with an open file in them cannot be moved there.
LB_TEST (fs_stores_confirm_only_while_they_are_there)
{
  const fs::path dir = fresh_dir ();
  auto cfg = fs_config (dir);
  cfg.cache = 0;
  auto st = open_store (cfg);
  LB_CHECK (st->confirm ().ok ()); // Empty, but a store.
  put_object (*st, ID, "kept");
  LB_CHECK (st->confirm ().ok ());

  // Its volume goes, and leaves the empty directories it was mounted on.
  fs::rename (dir, dir.string () + "-gone");
  fs::create_directories (dir / "store");
  fs::create_directories (dir / "meta");
  LB_CHECK_EQ (st->head (ID).code (), errc::not_found);
  LB_CHECK_EQ (st->confirm ().code (), errc::io);
  // Another store there is not this one.
  for (const std::string half : { "store", "meta" })
    {
      write_file (dir / half / ".store-id",
                  "00112233445566778899aabbccddeeff-" + half + "\n");
    }
  LB_CHECK_EQ (st->confirm ().code (), errc::io);
  fs::remove_all (dir);
  fs::rename (dir.string () + "-gone", dir);
  LB_CHECK (st->confirm ().ok ());
}
#endif

#ifndef _WIN32 // Folders with an open file in them cannot be moved there.
LB_TEST (fs_sweeps_stop_when_the_metadata_is_another)
{
  // Two bodies that nothing uses, and one object that is in use. Its
  // metadata goes before the sweep, or once the first body is gone.
  for (const bool before : { true, false })
    {
      for (const bool replaced : { false, true })
        {
          const fs::path dir = fresh_dir ();
          auto cfg = fs_config (dir, "0");
          cfg.cache = 0;
          auto st = open_store (cfg);
          put_object (*st, ID, "the only copy");
          const std::string unused[]
              = { "00000000-0000-7000-8000-000000000001.0123456789abcdef",
                  "ffffffff-ffff-7fff-bfff-ffffffffffff.0123456789abcdef" };
          for (const std::string &name : unused)
            {
              write_file (dir / "store" / name, "x");
            }
          const fs::path other = fresh_dir ();
          open_store (fs_config (other));
          const auto lose = [&]
            {
              if (fs::exists (dir / "away"))
                {
                  return;
                }
              fs::rename (dir / "meta", dir / "away");
              if (replaced)
                {
                  fs::copy (other / "meta", dir / "meta",
                            fs::copy_options::recursive);
                }
              else
                {
                  fs::create_directory (dir / "meta");
                }
            };
          if (before)
            {
              lose ();
            }
          liteblob::sweep_options o;
          o.min_age_ms = 0;
          o.report = [&] (std::string_view) { lose (); };
          if (before)
            {
              o.dry_run = true;
              LB_CHECK_EQ (st->sweep (o).code (), errc::io);
              o.dry_run = false;
            }
          LB_CHECK_EQ (st->sweep (o).code (), errc::io);
          std::size_t left = 0;
          for (const std::string &name : unused)
            {
              left += fs::exists (dir / "store" / name) ? 1 : 0;
            }
          LB_CHECK (left >= (before ? 2u : 1u));

          fs::remove_all (dir / "meta");
          fs::rename (dir / "away", dir / "meta");
          LB_CHECK_EQ (read_object (*st, ID), "the only copy");
          o.report = {};
          LB_CHECK_EQ (st->sweep (o).value ().removed, left);
          LB_CHECK_EQ (read_object (*st, ID), "the only copy");
        }
    }
}
#endif

LB_TEST (fs_first_writes_at_once)
{
  // Copies may come without the empty .tmp folders.
  std::atomic<int> failed = 0;
  for (int round = 0; round < 10; ++round)
    {
      const fs::path dir = fresh_dir ();
      open_store (fs_config (dir));
      fs::remove_all (dir / "store" / ".tmp");
      fs::remove_all (dir / "meta" / ".tmp");
      auto st = open_store (fs_config (dir));
      std::latch go (8);
      std::vector<std::thread> writers;
      for (int i = 0; i < 8; ++i)
        {
          writers.emplace_back (
              [&]
                {
                  go.arrive_and_wait ();
                  auto up = st->create ();
                  if (!up || !up->write ("x") || !up->commit ())
                    {
                      ++failed;
                    }
                });
        }
      for (auto &w : writers)
        {
          w.join ();
        }
    }
  LB_CHECK_EQ (failed.load (), 0);
}

LB_TEST (fs_foreign_folders_do_not_matter)
{
  const fs::path dir = fresh_dir ();
  auto cfg = fs_config (dir, "0");
  cfg.meta = (dir / "store" / "meta").string (); // One within the other.
  put_object (*open_store (cfg), ID, "kept");
  for (const char *name : { "lost+found", "@eaDir", ".Trashes", "#recycle" })
    {
      for (const fs::path &root :
           { fs::path (cfg.store), fs::path (cfg.meta) })
        {
          write_file (root / name / (ID + ".ini"), "x");
        }
    }
  write_file (dir / "store" / "notes" / "readme.txt", "x");
  auto st = open_store (cfg);
  LB_CHECK_EQ (st->list ().value ().size (), 1u);
  liteblob::sweep_options o;
  o.min_age_ms = 0;
  LB_CHECK (st->sweep (o).ok ());
  LB_CHECK_EQ (read_object (*st, ID), "kept");
}

LB_TEST (fs_refuses_layouts_it_does_not_know)
{
  const fs::path dir = fresh_dir ();
  put_object (*open_store (fs_config (dir)), ID, "kept");
  const fs::path file = dir / "store" / ".liteblob";
  const std::string whole = read_file (file);
  for (const char *format : { "2", "99", "x" })
    {
      write_file (file, std::string ("[layout]\nformat = ") + format
                            + "\ndepth = 2\n");
      for (const bool read_only : { false, true })
        {
          auto cfg = fs_config (dir, nullptr);
          cfg.read_only = read_only;
          LB_CHECK (!liteblob::store::open (cfg));
        }
    }
  write_file (file, whole);
  LB_CHECK_EQ (read_object (*open_store (fs_config (dir)), ID), "kept");
}

LB_TEST (fs_metadata_cut_short_deletes_nothing)
{
  const fs::path dir = fresh_dir ();
  auto cfg = fs_config (dir);
  cfg.cache = 0;
  auto st = open_store (cfg);
  put_object (*st, ID, "body", with_tags ({ { "k", "v" } }));
  const fs::path meta = dir / "meta" / "3f" / "a1" / (ID + ".ini");
  const std::string whole = read_file (meta);
  for (const std::size_t n :
       { std::size_t (0), whole.find ("body="), whole.find ("[tags]"),
         whole.find ("k=v"), whole.size () - 3 })
    {
      write_file (meta, whole.substr (0, n));
      LB_CHECK_EQ (st->head (ID).code (), errc::damaged);
      LB_CHECK_EQ (st->get (ID).code (), errc::damaged);
      LB_CHECK_EQ (st->update_tags (ID, { { "a", "b" } }).code (),
                   errc::damaged);
      const auto swept = sweep_all (*st);
      LB_CHECK_EQ (swept.removed, 0u);
      LB_CHECK_EQ (swept.failed, 1u);
    }
  write_file (meta, whole);
  LB_CHECK_EQ (read_object (*st, ID), "body");
}

LB_TEST (fs_store_survives_a_change_of_directory)
{
  const fs::path home = fs::current_path ();
  const fs::path a = fresh_dir ();
  const fs::path b = fresh_dir ();
  liteblob::config cfg;
  cfg.store = "store";
  cfg.meta = "meta";
  cfg.cache = 0;
  fs::current_path (a);
  auto in_a = open_store (cfg);
  fs::current_path (b);
  auto in_b = open_store (cfg);
  put_object (*in_a, ID, "a");
  const bool apart = in_b->head (ID).code () == errc::not_found;
  put_object (*in_b, ID, "b");
  fs::current_path (home);
  LB_CHECK (apart);
  LB_CHECK_EQ (read_object (*in_a, ID), "a");
  LB_CHECK_EQ (read_object (*in_b, ID), "b");
  LB_CHECK_EQ (bodies_in (a / "store").size (), 1u);
  LB_CHECK_EQ (bodies_in (b / "store").size (), 1u);
}

LB_TEST (fs_store_is_shared_in_a_process)
{
  // Two opens of one store see the same objects and the same cache.
  auto cfg = fs_config (fresh_dir ());
  auto a = open_store (cfg);
  auto b = open_store (cfg);
  put_object (*a, ID, "first");
  LB_CHECK_EQ (read_object (*a, ID), "first");
  put_object (*b, ID, "second");
  LB_CHECK_EQ (read_object (*a, ID), "second");
}

#ifndef _WIN32
// Permission tests: root reads and writes anything.
bool
permissions_apply ()
{
  return ::geteuid () != 0;
}

LB_TEST (fs_failed_write_keeps_the_old_version)
{
  if (!permissions_apply ())
    {
      return;
    }
  const fs::path dir = fresh_dir ();
  auto st = open_store (fs_config (dir));
  const auto before = put_object (*st, ID, "aaa");

  // The new body is stored when the metadata cannot be.
  const fs::path shard = dir / "meta" / "3f" / "a1";
  fs::permissions (shard, fs::perms::owner_read | fs::perms::owner_exec);
  auto up = st->put (ID);
  LB_REQUIRE (up.ok ());
  LB_REQUIRE (up->write ("BBBBBBBB").ok ());
  const auto replaced = up->commit ();

  // A create fails the same way and leaves no body.
  const std::string id2 = "0190f5e2-7c3a-7d1e-9b2a-000000003fa1";
  auto up2 = st->put (id2);
  LB_REQUIRE (up2.ok ());
  LB_REQUIRE (up2->write ("new").ok ());
  const auto created = up2->commit ();
  fs::permissions (shard, fs::perms::owner_all);

  LB_CHECK_EQ (replaced.code (), errc::io);
  LB_CHECK_EQ (created.code (), errc::io);
  st.reset ();
  st = open_store (fs_config (dir));
  LB_CHECK_EQ (read_object (*st, ID), "aaa");
  LB_CHECK_EQ (st->head (ID).value ().sha256, before.sha256);
  LB_CHECK_EQ (st->head (id2).code (), errc::not_found);
  LB_CHECK_EQ (sweep_all (*st).removed, 0u); // The new bodies are gone.
  LB_CHECK_EQ (count_files (dir / "store" / ".tmp"), 0u);
  LB_CHECK_EQ (count_files (dir / "meta" / ".tmp"), 0u);
}

LB_TEST (fs_newer_metadata_is_left_alone)
{
  const fs::path dir = fresh_dir ();
  auto cfg = fs_config (dir);
  cfg.cache = 0;
  auto st = open_store (cfg);
  put_object (*st, ID, "old");
  put_object (*st, ID, "aaa", with_tags ({ { "kind", "original" } }));
  const fs::path meta = dir / "meta" / "3f" / "a1" / (ID + ".ini");
  std::string text = read_file (meta);
  const auto at = text.find ("format=2\n");
  LB_REQUIRE (at != std::string::npos);
  text.replace (at, 9, "format=3\nextra_field=kept\n");
  write_file (meta, text);
  const fs::path shard = dir / "store" / "3f" / "a1";
  const auto bodies = bodies_in (shard).size ();

  LB_CHECK_EQ (st->head (ID).code (), errc::too_new);
  LB_CHECK_EQ (st->get (ID).code (), errc::too_new);
  LB_CHECK_EQ (st->update_tags (ID, { { "kind", "changed" } }).code (),
               errc::too_new);
  LB_CHECK_EQ (st->remove (ID).code (), errc::too_new);
  for (const bool repair : { false, true })
    {
      liteblob::write_options o;
      o.repair = repair;
      auto up = st->put (ID, o);
      LB_REQUIRE (up.ok ());
      LB_REQUIRE (up->write ("new").ok ());
      LB_CHECK_EQ (up->commit ().code (), errc::too_new);
    }
  const auto swept = sweep_all (*st);
  LB_CHECK_EQ (swept.removed, 0u);
  LB_CHECK_EQ (swept.failed, 1u);
  LB_CHECK_EQ (bodies_in (shard).size (), bodies);
  LB_CHECK_EQ (read_file (meta), text);

  // Also when what follows the format does not parse here.
  write_file (meta, text + "{ another: syntax }\n");
  LB_CHECK_EQ (st->head (ID).code (), errc::too_new);
  LB_CHECK_EQ (sweep_all (*st).removed, 0u);
}

LB_TEST (fs_metadata_errors_change_nothing)
{
  if (!permissions_apply ())
    {
      return;
    }
  const fs::path dir = fresh_dir ();
  auto cfg = fs_config (dir);
  cfg.cache = 0;
  auto st = open_store (cfg);
  put_object (*st, ID, "aaa", with_tags ({ { "kind", "original" } }));
  const fs::path meta = dir / "meta" / "3f" / "a1" / (ID + ".ini");
  const std::string initial = read_file (meta);

  // Unreadable metadata is an error, not an object without tags.
  fs::permissions (meta, fs::perms::none);
  LB_CHECK_EQ (st->head (ID).code (), errc::io);
  LB_CHECK_EQ (st->get (ID).code (), errc::io);
  LB_CHECK_EQ (st->update_tags (ID, { { "new", "added" } }).code (), errc::io);
  fs::permissions (meta, fs::perms::owner_read | fs::perms::owner_write);
  LB_CHECK_EQ (read_file (meta), initial);

  // So is metadata that does not parse or has no size.
  for (const std::string bad :
       { "[meta\n", "[meta]\nformat=1\n", "[meta]\nsize=3\nbody=../../x\n" })
    {
      write_file (meta, bad);
      LB_CHECK_EQ (st->head (ID).code (), errc::damaged);
      LB_CHECK_EQ (st->update_tags (ID, { { "new", "added" } }).code (),
                   errc::damaged);
      LB_CHECK_EQ (read_file (meta), bad);
    }
  write_file (meta, initial);

  // A delete that cannot remove the metadata changes nothing.
  const fs::path shard = meta.parent_path ();
  fs::permissions (shard, fs::perms::owner_read | fs::perms::owner_exec);
  const auto kept = st->remove (ID);
  fs::permissions (shard, fs::perms::owner_all);
  LB_CHECK_EQ (kept.code (), errc::io);
  LB_CHECK_EQ (read_object (*st, ID), "aaa");

  // One that cannot remove the body removes the object all the same.
  const fs::path bodies = dir / "store" / "3f" / "a1";
  fs::permissions (bodies, fs::perms::owner_read | fs::perms::owner_exec);
  const auto removed = st->remove (ID);
  fs::permissions (bodies, fs::perms::owner_all);
  LB_CHECK (removed.ok ());
  LB_CHECK_EQ (st->head (ID).code (), errc::not_found);
  LB_CHECK_EQ (st->get (ID).code (), errc::not_found);
  LB_CHECK ((st->list ().value ().empty ()));
  LB_CHECK_EQ (sweep_all (*st).removed, 1u);
}

LB_TEST (fs_bodies_it_cannot_look_at_are_not_missing)
{
  if (!permissions_apply ())
    {
      return;
    }
  const fs::path dir = fresh_dir ();
  auto cfg = fs_config (dir);
  cfg.cache = 0;
  auto st = open_store (cfg);
  put_object (*st, ID, "aaa");
  const fs::path shard = dir / "store" / "3f" / "a1";
  const fs::path meta = dir / "meta" / "3f" / "a1" / (ID + ".ini");
  const auto locked = [&] (const std::function<void ()> &fn)
    {
      // The names can be read, the files not looked at.
      fs::permissions (shard, fs::perms::owner_read);
      fn ();
      fs::permissions (shard, fs::perms::owner_all);
    };
  const auto checks = [&] (bool plain)
    {
      locked (
          [&]
            {
              LB_CHECK_EQ (st->head (ID).code (), errc::io);
              LB_CHECK_EQ (
                  st->head (ID, liteblob::body_check::storage).code (),
                  errc::io);
              LB_CHECK_EQ (st->get (ID).code (), errc::io);
              LB_CHECK_EQ (st->sweep ().code (), errc::io);
              if (plain)
                {
                  // Removing a versioned one needs no look at the body.
                  LB_CHECK_EQ (st->remove (ID).code (), errc::io);
                }
            });
      LB_CHECK_EQ (read_object (*st, ID), "aaa");
    };
  checks (false);

  // A plain body, with [tags] only.
  const fs::path body = bodies_in (shard).at (0);
  fs::rename (body, shard / ID);
  write_file (meta, "[tags]\nkind=log\n");
  LB_CHECK_EQ (st->head (ID).value ().size, 3u);
  checks (true);
  // Listed all the same: heads tell what is there.
  locked ([&] { LB_CHECK_EQ (st->list ().value ().size (), 1u); });
}

LB_TEST (fs_shards_in_the_way_hide_nothing)
{
  // A file, or a link to nowhere (an offline volume), where a shard
  // belongs: what was in it is not missing.
  for (const std::string tree : { "meta", "store" })
    {
      for (const bool link : { false, true })
        {
          const fs::path dir = fresh_dir ();
          auto cfg = fs_config (dir);
          cfg.cache = 0;
          auto st = open_store (cfg);
          put_object (*st, ID, "aaa");
          const fs::path shard = dir / tree / "3f" / "a1";
          fs::rename (shard, dir / "saved");
          if (link)
            {
              fs::create_directory_symlink (dir / "offline", shard);
            }
          else
            {
              write_file (shard, "not a shard");
            }
          LB_CHECK_EQ (st->head (ID).code (), errc::io);
          LB_CHECK_EQ (st->get (ID).code (), errc::io);
          LB_CHECK_EQ (st->sweep ().code (), errc::io);
          if (tree == "meta")
            {
              LB_CHECK_EQ (st->list ().code (), errc::io);
              LB_CHECK_EQ (st->remove (ID).code (), errc::io);
            }
          fs::remove (shard);
          fs::rename (dir / "saved", shard);
          LB_CHECK_EQ (read_object (*st, ID), "aaa");
        }
    }

  // Metadata that is surely gone leaves a body for the sweep.
  const fs::path dir = fresh_dir ();
  auto st = open_store (fs_config (dir));
  put_object (*st, ID, "aaa");
  fs::remove (dir / "meta" / "3f" / "a1" / (ID + ".ini"));
  LB_CHECK_EQ (st->head (ID).code (), errc::not_found);
  LB_CHECK_EQ (sweep_all (*st).removed, 1u);
}

LB_TEST (fs_list_reports_unreadable_shards)
{
  if (!permissions_apply ())
    {
      return;
    }
  const fs::path dir = fresh_dir ();
  auto st = open_store (fs_config (dir));
  put_object (*st, ID, "x");
  const fs::path shard = dir / "meta" / "3f" / "a1";
  fs::permissions (shard, fs::perms::none);
  const auto listed = st->list ();
  fs::permissions (shard, fs::perms::owner_all);
  LB_CHECK_EQ (listed.code (), errc::io);

  const fs::path bodies = dir / "store" / "3f" / "a1";
  fs::permissions (bodies, fs::perms::none);
  const auto swept = st->sweep ();
  fs::permissions (bodies, fs::perms::owner_all);
  LB_CHECK_EQ (swept.code (), errc::io);
}
#endif

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Store
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

LB_TEST (store_enforces_size_limit)
{
  auto cfg = fs_config (fresh_dir ());
  cfg.limit = 10;
  auto st = open_store (cfg);
  auto up = st->put (ID);
  LB_REQUIRE (up.ok ());
  LB_REQUIRE (up->write ("12345").ok ());
  LB_REQUIRE (up->write ("67890").ok ());
  auto r = up->write ("1");
  LB_CHECK_EQ (r.code (), errc::too_large);
  LB_CHECK_EQ (up->commit ().code (), errc::invalid);
  LB_CHECK_EQ (st->head (ID).code (), errc::not_found);
}

LB_TEST (store_enforces_tag_limits)
{
  auto cfg = fs_config (fresh_dir ());
  cfg.tags_max = 2;
  cfg.tag_name_max = 4;
  cfg.tag_value_max = 3;
  auto st = open_store (cfg);

  LB_CHECK (st->validate_tags ({ { "name", "val" }, { "b", "c" } }).ok ());
  LB_CHECK_EQ (
      st->validate_tags ({ { "a", "1" }, { "b", "2" }, { "c", "3" } }).code (),
      errc::invalid);
  auto r = st->validate_tags ({ { "names", "v" } });
  LB_CHECK_EQ (r.code (), errc::invalid);
  LB_CHECK (r.err ().what ().find ("1 to 4") != std::string::npos);
  LB_CHECK_EQ (st->validate_tags ({ { "n", "long" } }).code (), errc::invalid);
  LB_CHECK_EQ (st->put (ID, with_tags ({ { "n", "long" } })).code (),
               errc::invalid);

  // Runtime limits never go above the build-time ones.
  cfg.tag_value_max = 100000;
  auto wide = open_store (cfg);
  LB_CHECK_EQ (wide->validate_tags (
                       { { "n", std::string (LB_TAG_VALUE_MAX + 1, 'v') } })
                   .code (),
               errc::invalid);
}

LB_TEST (store_rejects_bad_content_type)
{
  auto st = open_store (fs_config (fresh_dir ()));
  liteblob::write_options o;
  o.content_type = "text/plain\r\nX-Evil: 1";
  LB_CHECK_EQ (st->put (ID, o).code (), errc::invalid);
  o.content_type = std::string (300, 'a');
  LB_CHECK_EQ (st->put (ID, o).code (), errc::invalid);
}

LB_TEST (store_without_checksum)
{
  auto cfg = fs_config (fresh_dir ());
  cfg.checksum = false;
  auto st = open_store (cfg);
  LB_CHECK (put_object (*st, ID, "abc").sha256.empty ());
  LB_CHECK (st->head (ID).value ().sha256.empty ());
}

LB_TEST (store_cache_follows_writes)
{
  auto cfg = fs_config (fresh_dir ());
  cfg.cache = 1024 * 1024;
  auto st = open_store (cfg);
  put_object (*st, ID, "first", with_tags ({ { "v", "1" } }));
  LB_CHECK_EQ (read_object (*st, ID), "first");
  LB_CHECK_EQ (read_object (*st, ID), "first");

  put_object (*st, ID, "second", with_tags ({ { "v", "2" } }));
  LB_CHECK_EQ (read_object (*st, ID), "second");
  LB_CHECK_EQ (st->head (ID).value ().tags.at ("v"), "2");

  LB_REQUIRE (st->update_tags (ID, { { "v", "3" } }).ok ());
  LB_CHECK_EQ (st->get (ID).value ().info ().tags.at ("v"), "3");

  // Ranges of cached objects.
  auto part = st->get (ID, 2, 3);
  LB_REQUIRE (part.ok ());
  LB_CHECK_EQ (part->read_all ().value (), "con");

  LB_REQUIRE (st->remove (ID).ok ());
  LB_CHECK_EQ (st->get (ID).code (), errc::not_found);
}

LB_TEST (store_outlives_handles)
{
  auto st = open_store (fs_config (fresh_dir ()));
  put_object (*st, ID, "still here");
  auto down = st->get (ID);
  LB_REQUIRE (down.ok ());
  auto up = st->create ();
  LB_REQUIRE (up.ok ());
  st.reset ();
  LB_CHECK_EQ (down->read_all ().value (), "still here");
  LB_REQUIRE (up->write ("late").ok ());
  LB_CHECK (up->commit ().ok ());
}

// A mem store with test options; see test/plugin_mem.cpp.
liteblob::config
mem_config (std::map<std::string, std::string> options)
{
  static std::atomic<int> counter{ 0 };
  liteblob::config cfg;
  cfg.plugin = LITEBLOB_TEST_MEM_PLUGIN;
  cfg.store = "faults" + std::to_string (++counter);
  cfg.options = std::move (options);
  cfg.cache = 0;
  return cfg;
}

LB_TEST (sizes_the_storage_does_not_tell)
{
  // A plain body has no metadata to tell its size either.
  auto st
      = adopt_store (mem_config ({ { "unsized", "yes" }, { "plain", ID } }));
  LB_CHECK_EQ (st->head (ID).value ().size, 5u);
  LB_CHECK_EQ (st->head (ID, liteblob::body_check::none).value ().size, 5u);
  LB_CHECK_EQ (read_object (*st, ID), "plain");

  // Bodies a sweep removes are counted, but add no bytes.
  st = open_store (
      mem_config ({ { "unsized", "yes" }, { "fail_remove", "yes" } }));
  put_object (*st, ID, "old");
  put_object (*st, ID, "new");
  auto swept = sweep_all (*st, true);
  LB_CHECK_EQ (swept.removed, 1u);
  LB_CHECK_EQ (swept.bytes, 0u);
  LB_CHECK_EQ (swept.unsized_bodies, 1u);

  // The version in use is cut short: the whole one stays.
  st = open_store (mem_config ({ { "unsized", "yes" },
                                 { "fail_remove", "yes" },
                                 { "cut", "partial" } }));
  put_object (*st, ID, "old");
  put_object (*st, ID, "partial");
  LB_CHECK_EQ (st->head (ID, liteblob::body_check::storage).code (),
               errc::damaged);
  swept = sweep_all (*st, true);
  LB_CHECK_EQ (swept.removed, 0u);
  LB_CHECK_EQ (swept.failed, 1u);

  // The only version, cut short: every check measures it.
  st = open_store (
      mem_config ({ { "unsized", "yes" }, { "cut", "partial" } }));
  put_object (*st, ID, "partial");
  LB_CHECK_EQ (st->head (ID).code (), errc::damaged);
  LB_CHECK_EQ (st->update_tags (ID, { { "kind", "changed" } }).code (),
               errc::damaged);
  LB_CHECK_EQ (sweep_all (*st, true).failed, 1u);
  put_object (*st, ID, "whole");
  LB_CHECK_EQ (st->head (ID).value ().size, 5u);
  LB_CHECK (st->update_tags (ID, { { "kind", "changed" } }).ok ());
  LB_CHECK_EQ (sweep_all (*st, true).failed, 0u);

  // A sweep measures once per body, not once per look.
  for (const bool unsized : { false, true })
    {
      auto cfg = mem_config ({ { "unsized", unsized ? "yes" : "no" },
                               { "fail_remove", "yes" },
                               { "log_reads", "yes" } });
      auto opened = std::make_shared<std::atomic<int>> (0);
      cfg.log = [opened] (liteblob::log_level, std::string_view line)
        {
          if (line.find ("opened body") != std::string_view::npos)
            {
              ++*opened;
            }
        };
      st = open_store (cfg);
      for (int i = 0; i < 5; ++i)
        {
          put_object (*st, ID, "version");
        }
      *opened = 0;
      const auto plan = sweep_all (*st, true);
      LB_CHECK_EQ (plan.removed, 4u);
      LB_CHECK_EQ (opened->load (), unsized ? 5 : 0);
    }
}

LB_TEST (a_storage_failure_is_no_damage)
{
  auto st = open_store (mem_config ({ { "fail_stat", ID } }));
  put_object (*st, ID, "whole");
  LB_CHECK_EQ (st->head (ID).code (), errc::io);
  liteblob::write_options o;
  o.repair = true;
  auto up = st->put (ID, o);
  LB_REQUIRE (up.ok ());
  LB_REQUIRE (up->write ("repaired").ok ());
  LB_CHECK_EQ (up->commit ().code (), errc::io);
  LB_CHECK_EQ (read_object (*st, ID), "whole");
}

// Replaces ID, whose first version has the body "old".
liteblob::result<liteblob::object_info>
replace_after_first (liteblob::store &st)
{
  put_object (st, ID, "old");
  auto up = st.put (ID);
  LB_REQUIRE (up.ok ());
  LB_REQUIRE (up->write ("new").ok ());
  return up->commit ();
}

LB_TEST (revisions_that_do_not_fit_are_errors)
{
  // Without its revision, a change would replace whatever is there.
  for (const char *kind : { "long", "nul", "failed" })
    {
      const auto st = open_store (mem_config ({ { "revision", kind } }));
      put_object (*st, ID, "kept");
      LB_CHECK_EQ (st->head (ID).code (), errc::io);
      LB_CHECK_EQ (st->update_tags (ID, { { "a", "b" } }, {}).code (),
                   errc::io);
      LB_CHECK_EQ (st->remove (ID).code (), errc::io);
    }
}

LB_TEST (failed_put_keeps_the_old_version)
{
  auto st = open_store (mem_config ({ { "fail_put", "clean" } }));
  LB_CHECK_EQ (replace_after_first (*st).code (), errc::io);
  LB_CHECK_EQ (read_object (*st, ID), "old");
  LB_CHECK_EQ (sweep_all (*st).removed, 0u);
}

LB_TEST (lost_put_keeps_both_bodies_until_a_sweep)
{
  // Without an answer the new body may still get published: it must stay.
  auto st = open_store (mem_config ({ { "fail_put", "lost" } }));
  LB_CHECK_EQ (replace_after_first (*st).code (), errc::io);
  LB_CHECK_EQ (read_object (*st, ID), "old");
  LB_CHECK_EQ (sweep_all (*st).removed, 1u);
  LB_CHECK_EQ (read_object (*st, ID), "old");
}

LB_TEST (late_put_is_a_success)
{
  auto st = open_store (mem_config ({ { "fail_put", "late" } }));
  LB_CHECK (replace_after_first (*st).ok ());
  LB_CHECK_EQ (read_object (*st, ID), "new");
  LB_REQUIRE (st->update_tags (ID, { { "a", "1" } }).ok ());
  LB_REQUIRE (st->update_tags (ID, { { "b", "2" } }).ok ());
  LB_CHECK_EQ (st->head (ID).value ().tags.size (), 2u);
  LB_CHECK_EQ (sweep_all (*st).removed, 0u);
}

LB_TEST (racing_put_starts_over)
{
  auto st = open_store (mem_config ({ { "fail_put", "race" } }));
  LB_CHECK (replace_after_first (*st).ok ());
  LB_CHECK_EQ (read_object (*st, ID), "new");
  LB_REQUIRE (st->update_tags (ID, { { "a", "1" } }).ok ());
  LB_REQUIRE (st->update_tags (ID, { { "b", "2" } }).ok ());
  LB_CHECK_EQ (st->head (ID).value ().tags.size (), 2u);
  LB_CHECK_EQ (sweep_all (*st).removed, 0u);
}

LB_TEST (first_writes_make_folders_together)
{
  // Each round, writers of different objects need the same new folders: one
  // that another writer makes just now must not pass for a broken link.
  auto st = open_store (fs_config (fresh_dir ()));
  constexpr int WRITERS = 4;
  constexpr int ROUNDS = 256;
  std::atomic<int> failed{ 0 };
  std::barrier sync (WRITERS);
  std::vector<std::thread> writers;
  for (int t = 0; t < WRITERS; ++t)
    {
      writers.emplace_back (
          [&, t]
            {
              for (int i = 0; i < ROUNDS; ++i)
                {
                  std::string id = ID;
                  id.front () = static_cast<char> ('0' + t);
                  id.replace (32, 4, std::format ("{:02x}{:02x}", i, i));
                  sync.arrive_and_wait ();
                  auto up = st->put (id);
                  if (!up || !up->write ("data") || !up->commit ())
                    {
                      ++failed;
                    }
                }
            });
    }
  for (auto &w : writers)
    {
      w.join ();
    }
  LB_CHECK_EQ (failed.load (), 0);
}

LB_TEST (sweep_spares_uploads_in_progress)
{
  // On fs a body appears when it is committed, just before its metadata, so
  // sweep all the time while objects are written and replaced.
  for (const bool mem : { false, true })
    {
      auto cfg = mem ? mem_config ({}) : fs_config (fresh_dir ());
      cfg.cache = 0;
      auto st = open_store (cfg);
      std::atomic<bool> done{ false };
      std::atomic<int> lost{ 0 };
      std::vector<std::thread> writers;
      for (int t = 0; t < 4; ++t)
        {
          writers.emplace_back (
              [&, t]
                {
                  std::string id = ID;
                  id.back () = static_cast<char> ('0' + t);
                  for (int i = 0; i < 200; ++i)
                    {
                      auto up = st->put (id);
                      if (!up || !up->write ("data") || !up->commit ()
                          || !st->get (id))
                        {
                          ++lost;
                        }
                    }
                });
        }
      std::thread sweeper (
          [&]
            {
              liteblob::sweep_options o;
              o.min_age_ms = -60000;
              while (!done)
                {
                  if (!st->sweep (o))
                    {
                      ++lost;
                    }
                }
            });
      for (auto &w : writers)
        {
          w.join ();
        }
      done = true;
      sweeper.join ();
      LB_CHECK_EQ (lost.load (), 0);
      LB_CHECK_EQ (sweep_all (*st).bodies, 4u);
    }
}

LB_TEST (sweep_needs_store_ids)
{
  // A plugin that keeps none cannot tell another store's metadata.
  liteblob::config cfg;
  cfg.plugin = LITEBLOB_TEST_MEM_SHORT_PLUGIN;
  auto st = open_store (cfg);
  put_object (*st, ID, "body");
  LB_CHECK_EQ (st->sweep ({}).code (), errc::unsupported);
  LB_CHECK_EQ (sweep_all (*st, true).removed, 0u); // Looking is no harm.
  LB_CHECK_EQ (read_object (*st, ID), "body");
}

LB_TEST (reading_only_changes_nothing)
{
  const fs::path dir = fresh_dir ();
  auto cfg = fs_config (dir);
  cfg.read_only = true;
  LB_CHECK_EQ (liteblob::store::open (cfg).code (), errc::invalid);
  LB_CHECK (fs::is_empty (dir));

  // Plugins are told, and the store refuses changes for them.
  auto mem = mem_config ({ { "plain", ID } });
  std::string log;
  mem.log = [&log] (liteblob::log_level, std::string_view line)
    { log += std::string (line) + "\n"; };
  mem.read_only = true;
  {
    auto st = open_store (mem);
    LB_CHECK (log.find ("mode 1") != std::string::npos);
    LB_CHECK_EQ (read_object (*st, ID), "plain");
    LB_CHECK_EQ (st->create ().code (), errc::unsupported);
    LB_CHECK_EQ (st->put (ID).code (), errc::unsupported);
    LB_CHECK_EQ (st->update_tags (ID, {}).code (), errc::unsupported);
    LB_CHECK_EQ (st->remove (ID).code (), errc::unsupported);
    LB_CHECK_EQ (st->sweep ({}).code (), errc::unsupported);
    LB_CHECK_EQ (sweep_all (*st, true).removed, 0u);
    LB_CHECK (log.find ("store id written") == std::string::npos);
    // Not to be had for writing meanwhile.
    auto rw = mem;
    rw.read_only = false;
    LB_CHECK_EQ (liteblob::store::open (rw).code (), errc::invalid);
  }
  mem.read_only = false;
  adopt_store (mem);
  LB_CHECK (log.find ("store id written") != std::string::npos);
}

// Two stores that share their storage but nothing else, like two servers.
std::pair<std::shared_ptr<liteblob::store>, std::shared_ptr<liteblob::store>>
two_servers ()
{
  liteblob::config cfg;
  cfg.plugin = LITEBLOB_TEST_MEM_SHARED_PLUGIN;
  auto a = open_store (cfg);
  cfg.options["short_reads"] = "2";
  return { a, open_store (cfg) };
}

LB_TEST (cached_objects_follow_other_servers)
{
  const auto [a, b] = two_servers ();
  const std::string id = liteblob::new_id ();
  put_object (*b, id, "old");
  LB_CHECK_EQ (read_object (*a, id), "old");
  put_object (*b, id, "new");
  LB_CHECK_EQ (a->head (id)->version, b->head (id)->version);
  LB_CHECK_EQ (read_object (*a, id), "new");
  LB_REQUIRE (b->update_tags (id, { { "k", "v" } }).ok ());
  LB_CHECK_EQ (a->head (id)->tags.size (), 1u);
  LB_CHECK_EQ (a->get (id)->info ().tags.size (), 1u);
  LB_REQUIRE (b->remove (id).ok ());
  LB_CHECK_EQ (a->head (id).code (), errc::not_found);
  LB_CHECK_EQ (a->get (id).code (), errc::not_found);
}

LB_TEST (deleting_spares_what_other_servers_store)
{
  const auto servers = two_servers ();
  auto &a = *servers.first;
  auto &b = *servers.second;
  const std::string id = liteblob::new_id ();
  put_object (a, id, "old");
  const std::string version = a.head (id)->version;
  int looks = 0;
  const auto stored = a.remove (
      id,
      [&] (const liteblob::result<liteblob::object_info> &now)
          -> liteblob::result<void>
        {
          if (!now || now->version != version)
            {
              return liteblob::fail (errc::precondition, "changed");
            }
          ++looks;
          put_object (b, id, "new");
          return {};
        });
  LB_CHECK_EQ (looks, 1);
  LB_CHECK_EQ (stored.code (), errc::precondition);
  LB_CHECK_EQ (read_object (a, id), "new");

  // Without a condition on the version, the new one goes as well.
  looks = 0;
  LB_CHECK (a.remove (id,
                      [&] (const liteblob::result<liteblob::object_info> &)
                          -> liteblob::result<void>
                        {
                          if (++looks == 1)
                            {
                              put_object (b, id, "newer");
                            }
                          return {};
                        })
                .ok ());
  LB_CHECK_EQ (looks, 2);
  LB_CHECK_EQ (b.head (id).code (), errc::not_found);
  LB_CHECK_EQ (sweep_all (a).removed, 0u);
}

LB_TEST (stores_open_side_by_side)
{
  // A slow listing while one store opens: others do not wait for it, and
  // its log sink may open one.
  auto fast = mem_config ({});
  fast.store = "fast";
  fast.meta = "fast-meta";
  auto slow = mem_config ({ { "list_delay", "300" } });
  std::mutex m;
  std::condition_variable cv;
  bool listing = false;
  errc nested = errc::internal;
  errc itself = errc::ok;
  slow.log = [&] (liteblob::log_level, std::string_view line)
    {
      if (line.find ("whole listing") == std::string_view::npos)
        {
          return;
        }
      nested = liteblob::store::open (fast).code ();
      auto again = slow;
      again.log = nullptr;
      itself = liteblob::store::open (again).code ();
      std::lock_guard<std::mutex> lock (m);
      listing = true;
      cv.notify_all ();
    };
  std::atomic<bool> done{ false };
  std::shared_ptr<liteblob::store> first;
  std::thread opener (
      [&]
        {
          first = liteblob::store::open (slow).value ();
          done = true;
        });
  {
    std::unique_lock<std::mutex> lock (m);
    LB_CHECK (cv.wait_for (lock, std::chrono::seconds (20),
                           [&] { return listing; }));
  }
  open_store (fast);
  LB_CHECK (!done.load ());
  // The same store waits, and gets the one that was opened.
  auto same = slow;
  same.log = nullptr;
  auto second = open_store (same);
  opener.join ();
  LB_CHECK_EQ (nested, errc::ok);
  LB_CHECK_EQ (itself, errc::invalid);
  put_object (*first, ID, "shared");
  LB_CHECK_EQ (read_object (*second, ID), "shared");
}

LB_TEST (stores_that_open_each_other_do_not_hang)
{
  // Each log sink opens the store that the other thread is opening.
  liteblob::config cfg[2] = { mem_config ({}), mem_config ({}) };
  cfg[1].store = "b";
  cfg[1].meta = "b-meta";
  std::atomic<int> there{ 0 };
  std::atomic<int> refused{ 0 };
  std::atomic<int> opened{ 0 };
  std::thread threads[2];
  for (int i = 0; i < 2; ++i)
    {
      auto mine = cfg[i];
      mine.log = [&, i, first = true] (liteblob::log_level,
                                       std::string_view line) mutable
        {
          if (first && line.find ("whole listing") != std::string_view::npos)
            {
              first = false;
              ++there;
              while (there < 2)
                {
                  std::this_thread::yield ();
                }
              auto other = liteblob::store::open (cfg[1 - i]);
              refused += other.code () == errc::invalid ? 1 : 0;
            }
        };
      threads[i] = std::thread (
          [mine, &opened] { opened += liteblob::store::open (mine).ok (); });
    }
  threads[0].join ();
  threads[1].join ();
  LB_CHECK_EQ (opened.load (), 2);
  LB_CHECK_EQ (refused.load (), 1);
}

LB_TEST (failed_cleanup_is_no_failure)
{
  auto st = open_store (mem_config ({ { "fail_remove", "yes" } }));
  LB_CHECK (replace_after_first (*st).ok ());
  LB_CHECK_EQ (read_object (*st, ID), "new");
  LB_CHECK (st->remove (ID).ok ());
  LB_CHECK_EQ (st->head (ID).code (), errc::not_found);
  LB_CHECK_EQ (sweep_all (*st).failed, 2u);
}

// All ids, read in pages of max.
std::vector<std::string>
paged (liteblob::store &st, std::size_t max)
{
  std::vector<std::string> all;
  for (;;)
    {
      auto page = st.list (all.empty () ? "" : all.back (), max);
      LB_REQUIRE (page.ok ());
      all.insert (all.end (), page->begin (), page->end ());
      if (page->size () < max)
        {
          return all;
        }
    }
}

// Counts the whole listings a mem store makes.
std::shared_ptr<std::atomic<int>>
count_listings (liteblob::config &cfg)
{
  auto count = std::make_shared<std::atomic<int>> (0);
  cfg.log = [count] (liteblob::log_level, std::string_view line)
    { *count += line.find ("whole listing") != std::string_view::npos; };
  return count;
}

LB_TEST (paging_lists_the_storage_once)
{
  // Ids stay good for twenty times what listing took: here a second.
  liteblob::config cfg = mem_config ({ { "list_delay", "50" } });
  const auto listings = count_listings (cfg);
  auto st = open_store (cfg);
  *listings = 0; // Opening a store without ids looks into it.
  std::vector<std::string> ids;
  for (int i = 0; i < 60; ++i)
    {
      ids.push_back (put_object (*st, liteblob::new_id (), "x").id);
    }
  LB_CHECK (paged (*st, 7) == ids);
  LB_CHECK_EQ (listings->load (), 1);
  LB_CHECK (paged (*st, 60) == ids); // A first page always lists.
  LB_CHECK_EQ (listings->load (), 2);
}

LB_TEST (paging_uses_ordered_listings)
{
  for (const std::string ordered : { "yes", "wrong" })
    {
      liteblob::config cfg
          = mem_config ({ { "ordered", ordered }, { "plain", ID } });
      const auto listings = count_listings (cfg);
      auto st = adopt_store (cfg);
      *listings = 0;
      std::vector<std::string> ids{ ID };
      for (int i = 0; i < 20; ++i)
        {
          ids.push_back (put_object (*st, liteblob::new_id (), "x").id);
        }
      std::sort (ids.begin (), ids.end ());
      LB_CHECK (paged (*st, 6) == ids);
      LB_CHECK_EQ (listings->load () == 0, ordered == "yes");
    }
}

LB_TEST (paging_works_with_earlier_plugins)
{
  liteblob::config cfg = mem_config ({ { "ordered", "yes" } });
  cfg.plugin = LITEBLOB_TEST_MEM_SHORT_PLUGIN;
  const auto listings = count_listings (cfg);
  auto st = open_store (cfg);
  *listings = 0; // Opening a store without ids looks into it.
  put_object (*st, ID, "x");
  LB_CHECK ((paged (*st, 1) == std::vector<std::string>{ ID }));
  LB_CHECK (listings->load () > 0);
}

LB_TEST (paging_follows_changes_during_the_listing)
{
  // The plugin takes its ids first and hands them out 200 ms later.
  auto st = open_store (mem_config ({ { "list_delay", "200" } }));
  std::vector<std::string> ids;
  for (int i = 0; i < 10; ++i)
    {
      ids.push_back (put_object (*st, liteblob::new_id (), "x").id);
    }
  std::thread first ([&] { LB_CHECK (st->list ("", 2).ok ()); });
  std::this_thread::sleep_for (std::chrono::milliseconds (50));
  LB_CHECK (st->remove (ids[5]).ok ());
  ids.erase (ids.begin () + 5);
  ids.push_back (put_object (*st, liteblob::new_id (), "x").id);
  first.join ();
  LB_CHECK ((st->list (ids[1], 100).value ()
             == std::vector<std::string> (ids.begin () + 2, ids.end ())));
}

LB_TEST (paging_while_others_write)
{
  // Objects that stay are on exactly one page, whatever happens around them.
  auto st = open_store (mem_config ({ { "list_delay", "1" } }));
  std::vector<std::string> ids;
  for (int i = 0; i < 200; ++i)
    {
      ids.push_back (put_object (*st, liteblob::new_id (), "x").id);
    }
  std::atomic<bool> stop{ false };
  std::vector<std::thread> writers;
  for (int t = 0; t < 3; ++t)
    {
      writers.emplace_back (
          [&]
            {
              while (!stop)
                {
                  const auto info = put_object (*st, liteblob::new_id (), "y");
                  LB_CHECK (st->remove (info.id).ok ());
                }
            });
    }
  for (int round = 0; round < 20; ++round)
    {
      std::vector<std::string> seen;
      std::string after;
      while (after < ids.back ())
        {
          auto page = st->list (after, 17);
          LB_REQUIRE (page.ok () && !page->empty ());
          seen.insert (seen.end (), page->begin (), page->end ());
          after = seen.back ();
        }
      LB_CHECK (std::is_sorted (seen.begin (), seen.end ()));
      std::erase_if (seen, [&] (const auto &id) { return id > ids.back (); });
      LB_CHECK (seen == ids);
    }
  stop = true;
  for (auto &w : writers)
    {
      w.join ();
    }
}

LB_TEST (paging_lists_plain_bodies_once)
{
  const fs::path dir = fresh_dir ();
  const std::string bare = "0190f5e2-7c3a-7d1e-9b2a-000000000000";
  write_file (dir / "store" / "3f" / "a1" / ID, "with tags");
  write_file (dir / "meta" / "3f" / "a1" / (ID + ".ini"), "[tags]\na=b\n");
  write_file (dir / "store" / "00" / "00" / bare, "without");
  write_file (dir / "meta" / "00" / "00" / (bare + ".ini"), "[tags]\n");
  auto st = adopt_store (fs_config (dir));
  const std::string last = put_object (*st, liteblob::new_id (), "x").id;
  const std::vector<std::string> all{ bare, ID, last };
  for (const std::size_t max : { 1u, 2u, 3u, 4u })
    {
      LB_CHECK (paged (*st, max) == all);
    }
}

LB_TEST (plugin_library_loads)
{
  liteblob::config cfg;
  cfg.plugin = LITEBLOB_TEST_MEM_PLUGIN;
  auto st = open_store (cfg);
  LB_CHECK_EQ (st->plugin_name (), "mem");
  LB_CHECK_EQ (st->plugin_version (), "1.0.0");

  // Options may name another server, so with others it is another store.
  cfg.options["fail"] = "yes";
  auto failed = liteblob::store::open (cfg);
  LB_REQUIRE (!failed);
  LB_CHECK (failed.err ().what ().find ("asked to fail") != std::string::npos);
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Main
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

int
main (int argc, char **argv)
{
  g_root
      = fs::temp_directory_path ()
        / ("liteblob-store-test-" + std::to_string (std::random_device{}()));
  fs::create_directories (g_root);

  // Keeps the plugin loaded: AddressSanitizer on macOS remembers the globals
  // of a library after it is unloaded, and would find them in the next one
  // that is loaded at the same address.
  std::vector<std::shared_ptr<liteblob::store>> loaded;
  for (const char *plugin :
       { LITEBLOB_TEST_MEM_PLUGIN, LITEBLOB_TEST_MEM_SHORT_PLUGIN,
         LITEBLOB_TEST_MEM_SHARED_PLUGIN })
    {
      auto cfg = mem_config ({});
      cfg.plugin = plugin;
      loaded.push_back (open_store (cfg));
    }

  liteblob::testing::add_conformance_tests (
      "fs", [] { return fs_config (fresh_dir (), nullptr); });
  liteblob::testing::add_conformance_tests (
      "fs1", [] { return fs_config (fresh_dir (), "1"); });
  liteblob::testing::add_conformance_tests (
      "fs2", [] { return fs_config (fresh_dir ()); });
  liteblob::testing::add_conformance_tests ("mem",
                                            []
                                              {
                                                liteblob::config cfg;
                                                cfg.plugin
                                                    = LITEBLOB_TEST_MEM_PLUGIN;
                                                return cfg;
                                              });

  liteblob::testing::add_conformance_tests (
      "mem_unsized", [] { return mem_config ({ { "unsized", "yes" } }); });

  const int status = lbtest::run (argc, argv);
  std::error_code ec;
  fs::remove_all (g_root, ec);
  return status;
}
