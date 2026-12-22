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

// Unit tests of library pieces that need no storage.

#include <algorithm>
#include <liteblob/liteblob.hpp>
#include <liteblob/testing/lbtest.hpp>
#include <map>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "cache.hpp"
#include "http_util.hpp"
#include "id_index.hpp"
#include "json.hpp"
#include "meta.hpp"
#include "sha256.hpp"
#include "sniff.hpp"

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Private
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

std::string
hash (const std::string &data, std::size_t chunk = 0)
{
  liteblob::sha256 h;
  if (chunk == 0)
    {
      h.update (data.data (), data.size ());
    }
  else
    {
      for (std::size_t pos = 0; pos < data.size (); pos += chunk)
        {
          h.update (data.data () + pos, std::min (chunk, data.size () - pos));
        }
    }
  return h.hex_digest ();
}

} // namespace

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Tests
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

LB_TEST (uuid_accepts_lowercase_hyphenated)
{
  LB_CHECK (liteblob::validate_uuid ("97d861e6-ac71-4e6e-8ff9-1fb4c4991540"));
  LB_CHECK (liteblob::validate_uuid ("00000000-0000-0000-0000-000000000000"));
}

LB_TEST (uuid_rejects_everything_else)
{
  LB_CHECK (!liteblob::validate_uuid (""));
  LB_CHECK (!liteblob::validate_uuid ("thisisnot-uuid"));
  LB_CHECK (!liteblob::validate_uuid ("97D861E6-AC71-4E6E-8FF9-1FB4C4991540"));
  LB_CHECK (!liteblob::validate_uuid ("97d861e6ac714e6e8ff91fb4c4991540"));
  LB_CHECK (!liteblob::validate_uuid ("97d861e6-ac71-4e6e-8ff9-1fb4c499154"));
  LB_CHECK (
      !liteblob::validate_uuid ("97d861e6-ac71-4e6e-8ff9-1fb4c49915400"));
  LB_CHECK (!liteblob::validate_uuid ("97d861e6-ac71-4e6e-8ff9_1fb4c4991540"));
  LB_CHECK (
      !liteblob::validate_uuid ("../d861e6-ac71-4e6e-8ff9-1fb4c4991540"));
}

LB_TEST (tag_names)
{
  LB_CHECK (liteblob::validate_tag_name ("category"));
  LB_CHECK (liteblob::validate_tag_name ("_private-1"));
  LB_CHECK (liteblob::validate_tag_name (std::string (LB_TAG_NAME_MAX, 'a')));
  LB_CHECK (!liteblob::validate_tag_name (""));
  LB_CHECK (!liteblob::validate_tag_name ("-leading"));
  LB_CHECK (!liteblob::validate_tag_name ("has space"));
  LB_CHECK (!liteblob::validate_tag_name ("dot.ted"));
  LB_CHECK (
      !liteblob::validate_tag_name (std::string (LB_TAG_NAME_MAX + 1, 'a')));
}

LB_TEST (tag_values)
{
  LB_CHECK (liteblob::validate_tag_value ("v1_0"));
  LB_CHECK (
      liteblob::validate_tag_value (std::string (LB_TAG_VALUE_MAX, 'z')));
  LB_CHECK (
      !liteblob::validate_tag_value (std::string (LB_TAG_VALUE_MAX + 1, 'z')));
  LB_CHECK (!liteblob::validate_tag_value ("a=b"));
}

LB_TEST (validators_are_constexpr)
{
  static_assert (
      liteblob::validate_uuid ("97d861e6-ac71-4e6e-8ff9-1fb4c4991540"));
  static_assert (!liteblob::validate_tag_name ("no spaces"));
}

LB_TEST (plugin_library_names)
{
  LB_CHECK_EQ (liteblob::plugin_library_name ("./x/libfs.so"), "./x/libfs.so");
  LB_CHECK_EQ (liteblob::plugin_library_name ("custom.dylib"), "custom.dylib");
#if defined(_WIN32)
  LB_CHECK_EQ (liteblob::plugin_library_name ("s3"), "s3-liteblob.dll");
#elif defined(__APPLE__)
  LB_CHECK_EQ (liteblob::plugin_library_name ("s3"), "libs3-liteblob.dylib");
#else
  LB_CHECK_EQ (liteblob::plugin_library_name ("s3"), "libs3-liteblob.so");
#endif
}

LB_TEST (fs_is_built_in)
{
  const auto names = liteblob::builtin_plugins ();
  LB_CHECK (std::find (names.begin (), names.end (), "fs") != names.end ());
}

LB_TEST (missing_plugin_is_explained)
{
  liteblob::config cfg;
  cfg.plugin = "./does-not-exist.so";
  auto st = liteblob::store::open (cfg);
  LB_REQUIRE (!st);
  LB_CHECK_EQ (st.code (), liteblob::errc::invalid);
  LB_CHECK (st.err ().what ().find ("does-not-exist") != std::string::npos);
}

LB_TEST (result_value_throws_on_error)
{
  liteblob::result<int> r = liteblob::fail (liteblob::errc::io, "disk gone");
  LB_CHECK (!r);
  LB_CHECK_EQ (r.err ().what (), "storage failure: disk gone");
  bool thrown = false;
  try
    {
      (void)r.value ();
    }
  catch (const std::runtime_error &)
    {
      thrown = true;
    }
  LB_CHECK (thrown);
  LB_CHECK_EQ (liteblob::result<int> (7).value (), 7);
}

LB_TEST (sha256_known_vectors)
{
  LB_CHECK_EQ (
      hash (""),
      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  LB_CHECK_EQ (
      hash ("abc"),
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  LB_CHECK_EQ (
      hash ("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
      "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

LB_TEST (sha256_every_implementation_agrees)
{
  // Random data of many lengths, hashed by each compression this machine
  // runs, must match the portable one.
  std::mt19937_64 rng (7);
  std::vector<std::string> inputs;
  for (std::size_t n :
       { 0, 1, 55, 56, 63, 64, 65, 127, 128, 1000, 4096, 65536 + 17, 1 << 20 })
    {
      std::string s (n, '\0');
      for (char &c : s)
        {
          c = static_cast<char> (rng ());
        }
      inputs.push_back (std::move (s));
    }
  const auto names = liteblob::sha256::implementations ();
  const std::string before = liteblob::sha256::implementation ();
  LB_REQUIRE (liteblob::sha256::use ("portable"));
  std::vector<std::string> expected;
  for (const auto &in : inputs)
    {
      expected.push_back (hash (in));
    }
  for (const char *name : names)
    {
      LB_REQUIRE (liteblob::sha256::use (name));
      for (std::size_t i = 0; i < inputs.size (); ++i)
        {
          LB_CHECK_EQ (hash (inputs[i]), expected[i]);
          LB_CHECK_EQ (hash (inputs[i], 100), expected[i]);
        }
      LB_CHECK_EQ (
          hash ("abc"),
          "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    }
  LB_CHECK (liteblob::sha256::use (before.c_str ()));
  lbtest::print (stdout,
                 "  sha256: using "
                     + std::string (liteblob::sha256::implementation ())
                     + " of " + std::to_string (names.size ()) + "\n");
}

LB_TEST (sha256_chunking_does_not_matter)
{
  const std::string million (1000000, 'a');
  const std::string expected
      = "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0";
  LB_CHECK_EQ (hash (million), expected);
  LB_CHECK_EQ (hash (million, 1), expected);
  LB_CHECK_EQ (hash (million, 63), expected);
  LB_CHECK_EQ (hash (million, 65537), expected);
}

LB_TEST (new_ids_are_uuid_v7)
{
  for (int i = 0; i < 100; ++i)
    {
      const std::string id = liteblob::new_id ();
      LB_REQUIRE (liteblob::validate_uuid (id));
      LB_CHECK_EQ (id[14], '7');
      LB_CHECK (id[19] == '8' || id[19] == '9' || id[19] == 'a'
                || id[19] == 'b');
    }
}

LB_TEST (new_ids_sort_by_time)
{
  const std::string a = liteblob::new_id ();
  std::this_thread::sleep_for (std::chrono::milliseconds (3));
  const std::string b = liteblob::new_id ();
  LB_CHECK (a < b);
  LB_CHECK (a != liteblob::new_id ());

  const std::int64_t ms
      = std::stoll (a.substr (0, 8) + a.substr (9, 4), nullptr, 16);
  LB_CHECK (std::abs (ms - liteblob::now_ms ()) < 60000);
}

LB_TEST (new_ids_sort_within_a_millisecond)
{
  // Far more ids than milliseconds pass: each must still be greater.
  std::string last = liteblob::new_id ();
  for (int i = 0; i < 20000; ++i)
    {
      const std::string id = liteblob::new_id ();
      LB_REQUIRE (id > last);
      last = id;
    }

  // From several threads: all distinct, each thread's in order.
  std::vector<std::vector<std::string>> made (4);
  std::vector<std::thread> threads;
  for (auto &v : made)
    {
      threads.emplace_back (
          [&v]
            {
              for (int i = 0; i < 5000; ++i)
                {
                  v.push_back (liteblob::new_id ());
                }
            });
    }
  for (auto &t : threads)
    {
      t.join ();
    }
  std::set<std::string> all;
  for (const auto &v : made)
    {
      LB_CHECK (std::is_sorted (v.begin (), v.end ()));
      all.insert (v.begin (), v.end ());
    }
  LB_CHECK_EQ (all.size (), 20000u);
}

LB_TEST (time_format)
{
  LB_CHECK_EQ (liteblob::format_time (0), "1970-01-01T00:00:00.000Z");
  LB_CHECK_EQ (liteblob::format_time (1797761730123),
               "2026-12-20T10:15:30.123Z");

  std::int64_t ms = 0;
  LB_REQUIRE (liteblob::parse_time ("2026-12-20T10:15:30.123Z", ms));
  LB_CHECK_EQ (ms, 1797761730123);
  LB_REQUIRE (liteblob::parse_time ("2026-12-20T10:15:30Z", ms));
  LB_CHECK_EQ (ms, 1797761730000);
  LB_CHECK (!liteblob::parse_time ("2026-12-20 10:15:30Z", ms));
  LB_CHECK (!liteblob::parse_time ("2026-13-20T10:15:30Z", ms));
  LB_CHECK (!liteblob::parse_time ("2026-12-20T10:15:30.123", ms));
  LB_CHECK (!liteblob::parse_time ("", ms));
}

LB_TEST (meta_round_trip)
{
  liteblob::object_info in;
  in.size = 184223;
  in.content_type = "text/plain; charset=utf-8";
  in.content_encoding = "gzip";
  in.filename = "; [caf\xc3\xa9] = #1 \"x\".txt";
  in.created_ms = 1797761730123;
  in.modified_ms = 1797761731000;
  in.sha256 = std::string (64, 'f');
  in.tags = { { "kind", "photo" }, { "owner", "u_1" } };

  const std::string text = liteblob::encode_meta (in);
  LB_CHECK (text.find ("[meta]") == 0);
  LB_CHECK (text.find ("format=2") != std::string::npos);
  LB_CHECK (text.find ("created=2026-12-20T10:15:30.123Z")
            != std::string::npos);

  liteblob::object_info out;
  bool has_meta = false;
  std::string why;
  LB_REQUIRE (liteblob::decode_meta (text, out, has_meta, why));
  LB_CHECK (has_meta);
  LB_CHECK_EQ (out.size, in.size);
  LB_CHECK_EQ (out.content_type, in.content_type);
  LB_CHECK_EQ (out.content_encoding, in.content_encoding);
  LB_CHECK_EQ (out.filename, in.filename);
  LB_CHECK_EQ (out.created_ms, in.created_ms);
  LB_CHECK_EQ (out.modified_ms, in.modified_ms);
  LB_CHECK_EQ (out.sha256, in.sha256);
  LB_CHECK (out.tags == in.tags);
}

LB_TEST (meta_ignores_a_filename_that_could_not_be_stored)
{
  // Written by hand: a second line would end up in a header.
  liteblob::object_info out;
  bool has_meta = false;
  std::string why;
  LB_REQUIRE (liteblob::decode_meta (
      "[meta]\nformat=1\nsize=1\nfilename=a\n\tx: y\n", out, has_meta, why));
  LB_CHECK_EQ (out.filename, "");
  LB_REQUIRE (liteblob::decode_meta (
      "[meta]\nformat=1\nsize=1\nfilename=../a\n", out, has_meta, why));
  LB_CHECK_EQ (out.filename, "");
}

LB_TEST (filenames)
{
  using liteblob::validate_filename;
  for (const char *good : { "a", "report.pdf", ".profile", "...", "a b.txt",
                            "100%.txt", "a\"b", "caf\xc3\xa9", "\xe2\x82\xac",
                            "\xf0\x9f\x98\x80.png", "\xf4\x8f\xbf\xbf" })
    {
      LB_CHECK (validate_filename (good));
    }
  for (const char *bad :
       { "", ".", "..", " a", "a ", "a/b", "a\\b", "a\nb", "a\x7f", "\x1b[0m",
         "\xc2\x85", "\xe9.txt", "a\xc3", "\xc0\xaf", "\xe0\x80\xaf",
         "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xf0\x80\x80\xaf", "\x80" })
    {
      LB_CHECK (!validate_filename (bad));
    }
  LB_CHECK (!validate_filename (std::string_view ("a\0b", 3)));
  LB_CHECK (validate_filename (std::string (LB_FILENAME_MAX, 'a')));
  LB_CHECK (!validate_filename (std::string (LB_FILENAME_MAX + 1, 'a')));
}

LB_TEST (disposition)
{
  using liteblob::http_util::disposition_field;
  using liteblob::http_util::parse_disposition;
  const std::pair<const char *, const char *> named[] = {
    { "", "" },
    { "inline", "" },
    { "attachment;", "" },
    { "attachment; filename=\"\"", "" },
    { "attachment; filename=a.txt", "a.txt" },
    { "Attachment ; FileName = \"a; b.txt\" ; size=3", "a; b.txt" },
    { "attachment; filename=\"a \\\"b\\\".txt\"", "a \"b\".txt" },
    { "attachment; filename=my file.txt; x=y", "my file.txt" },
    { "attachment; filename=\"caf\xc3\xa9\"", "caf\xc3\xa9" },
    { "attachment; filename=\"a+b%20c\"", "a+b%20c" },
    { "attachment; filename=\"_.txt\"; filename*=UTF-8''%e2%82%ac.txt",
      "\xe2\x82\xac.txt" },
    { "attachment; filename*=utf-8'en'a+b%20c; filename=x", "a+b c" },
    { "attachment; filename=x; filename*=iso-8859-1''%e9", "x" },
    { "attachment; filename=\"../../etc/passwd\"", "passwd" },
    { "attachment; filename=\"C:\\\\docs\\\\a.txt\"", "a.txt" },
    { "attachment; filename*=UTF-8''..%2F..%2Fa.txt", "a.txt" },
  };
  for (const auto &[field, name] : named)
    {
      const auto r = parse_disposition (field);
      LB_REQUIRE (r.ok ());
      LB_CHECK_EQ (*r, name);
    }
  for (const char *bad :
       { "; filename=a", "attachment; filename", "attachment; =a",
         "attachment; filename=\"a", "attachment; filename=\"a\\",
         "attachment; filename=\"a\" b", "attachment; filename=a; filename=b",
         "attachment; filename*=a.txt", "attachment; filename*=UTF-8''%zz",
         "attachment; filename*=UTF-8''%0d%0aX:%20y",
         "attachment; filename*=UTF-8''%00", "attachment; filename=\"..\"",
         "attachment; filename=\"dir/\"", "attachment; filename=\"\xe9\"" })
    {
      LB_CHECK (parse_disposition (bad).code () == liteblob::errc::invalid);
    }

  LB_CHECK_EQ (disposition_field ("inline", "a b.txt"),
               "inline; filename=\"a b.txt\"");
  LB_CHECK_EQ (disposition_field ("attachment", "caf\xc3\xa9 1.txt"),
               "attachment; filename=\"caf_ 1.txt\"; "
               "filename*=UTF-8''caf%C3%A9%201.txt");
  for (const char *name : { "a", "a\"b", "100%41.txt", "a;b=c'd", "a+b",
                            "\xf0\x9f\x98\x80 \xe2\x82\xac.png" })
    {
      LB_CHECK_EQ (
          parse_disposition (disposition_field ("inline", name)).value (),
          name);
    }
}

LB_TEST (meta_leaves_out_empty_fields)
{
  liteblob::object_info in;
  const std::string text = liteblob::encode_meta (in);
  LB_CHECK (text.find ("content_type") == std::string::npos);
  LB_CHECK (text.find ("content_encoding") == std::string::npos);
  LB_CHECK (text.find ("filename") == std::string::npos);
  LB_CHECK (text.find ("sha256") == std::string::npos);
  LB_CHECK (text.find ("[tags]") == std::string::npos);
}

LB_TEST (meta_reads_1x_sidecars)
{
  liteblob::object_info out;
  out.size = 12;
  bool has_meta = true;
  std::string why;
  LB_REQUIRE (liteblob::decode_meta ("[tags]\nkind=photo\nowner=u_1\n", out,
                                     has_meta, why));
  LB_CHECK (!has_meta);
  LB_CHECK_EQ (out.size, 12u);
  LB_CHECK_EQ (out.tags.size (), 2u);
  LB_CHECK_EQ (out.tags.at ("kind"), "photo");
}

LB_TEST (meta_cut_short_is_damaged)
{
  // Whatever is missing at the end shows, down to nothing at all.
  liteblob::object_info in;
  in.size = 5;
  in.tags = { { "kind", "photo" }, { "owner", "u_1" } };
  liteblob::body_ref body;
  for (const char *version : { "", "4f1c2a9e0b7d3e65" })
    {
      body.version = version;
      const std::string text = liteblob::encode_meta (in, body);
      liteblob::object_info out;
      liteblob::body_ref got;
      bool has_meta = false;
      std::string why;
      LB_REQUIRE (liteblob::decode_meta (text, out, has_meta, why, &got));
      LB_CHECK_EQ (got.version, body.version);
      for (std::size_t n = 0; n + 1 < text.size (); ++n)
        {
          LB_CHECK (!liteblob::decode_meta (text.substr (0, n), out, has_meta,
                                            why, &got));
          LB_CHECK (!why.empty ());
        }
    }

  // Metadata of the format before is complete when it names its body or
  // needs none; the store looks for that.
  liteblob::object_info out;
  bool has_meta = false;
  std::string why;
  LB_CHECK (liteblob::decode_meta ("[meta]\nformat=1\nsize=5\n", out, has_meta,
                                   why));
  LB_CHECK (!liteblob::decode_meta ("[meta]\nformat=2\nsize=5\n; end\n", out,
                                    has_meta, why));
}

LB_TEST (meta_of_newer_formats_is_recognized)
{
  using liteblob::newer_meta_format;
  LB_CHECK (newer_meta_format ("[meta]\nformat=3\nsize=5\n"));
  LB_CHECK (newer_meta_format ("; x\n[meta]\r\n  format = 12 \r\n"));
  // Whatever follows the format, in whatever syntax.
  LB_CHECK (newer_meta_format ("[meta]\nformat=3\n{\"new\": syntax\n[x"));
  LB_CHECK (!newer_meta_format ("[meta]\nformat=2\nsize=5\n"));
  LB_CHECK (!newer_meta_format ("[meta]\nsize=5\n[tags]\nformat=9\n"));
  LB_CHECK (!newer_meta_format ("[tags]\nformat=9\n"));
  LB_CHECK (!newer_meta_format ("[meta]\nformat=x\n"));
  // Spelled as the INI reader takes it, too.
  LB_CHECK (newer_meta_format ("[ meta ]\nformat=3\n"));
  LB_CHECK (newer_meta_format ("[meta]\nformat: 3\n"));
  LB_CHECK (!newer_meta_format ("[ meta ]\nformat: 2\n"));
  // The decoder says so as well, where the text parses.
  liteblob::object_info info;
  bool has_meta = false;
  bool newer = false;
  std::string why;
  LB_CHECK (!liteblob::decode_meta ("[meta]\nformat : 3\nsize=1\n", info,
                                    has_meta, why, nullptr, &newer));
  LB_CHECK (newer);
  LB_CHECK (!newer_meta_format (""));
}

LB_TEST (cache_stores_metadata_and_body)
{
  liteblob::object_cache cache (4096);
  liteblob::object_info info;
  info.size = 4;
  info.tags = { { "k", "v" } };
  cache.put ("a", info, std::make_shared<std::string> ("data"),
             cache.epoch ());

  liteblob::object_info got;
  liteblob::object_cache::body_ptr body;
  LB_REQUIRE (cache.get ("a", got, body));
  LB_CHECK_EQ (*body, "data");
  LB_CHECK_EQ (got.tags.at ("k"), "v");
}

LB_TEST (cache_evicts_least_recently_used)
{
  auto body = std::make_shared<std::string> (100, 'x');
  liteblob::object_info info;
  liteblob::object_cache cache (
      3 * liteblob::object_cache::entry_cost ("a", info, body->size ()));
  cache.put ("a", info, body, cache.epoch ());
  cache.put ("b", info, body, cache.epoch ());
  cache.put ("c", info, body, cache.epoch ());

  liteblob::object_cache::body_ptr got;
  LB_CHECK (cache.get ("a", info, got));       // a is now the most recent
  cache.put ("d", info, body, cache.epoch ()); // evicts b

  LB_CHECK (cache.get ("a", info, got));
  LB_CHECK (!cache.get ("b", info, got));
  LB_CHECK (cache.get ("d", info, got));
  LB_CHECK (cache.size () <= cache.max_size ());
}

LB_TEST (cache_charges_for_tags)
{
  // 32 long tags cost far more than a one-byte body.
  liteblob::object_info plain;
  liteblob::object_info tagged;
  for (int i = 0; i < 32; ++i)
    {
      tagged.tags[std::string (62, 'n') + std::to_string (10 + i)]
          = std::string (64, 'v');
    }
  const std::size_t small = liteblob::object_cache::entry_cost ("a", plain, 1);
  const std::size_t large
      = liteblob::object_cache::entry_cost ("a", tagged, 1);
  LB_CHECK (large > small + 32 * 128);

  liteblob::object_cache cache (10 * large);
  for (int i = 0; i < 100; ++i)
    {
      cache.put (std::to_string (i), tagged,
                 std::make_shared<std::string> ("x"), cache.epoch ());
    }
  LB_CHECK (cache.size () <= cache.max_size ());
  liteblob::object_info got;
  liteblob::object_cache::body_ptr body;
  LB_CHECK (!cache.get ("0", got, body));
  LB_CHECK (cache.get ("99", got, body));
  LB_CHECK_EQ (got.tags.size (), 32u);
}

LB_TEST (cache_drops_stale_reads)
{
  liteblob::object_cache cache (4096);
  liteblob::object_info info;
  const std::uint64_t seen = cache.epoch ();
  cache.invalidate ("a"); // A write happened while "a" was being read.
  cache.put ("a", info, std::make_shared<std::string> ("old"), seen);

  liteblob::object_cache::body_ptr got;
  LB_CHECK (!cache.get ("a", info, got));
}

LB_TEST (cache_skips_oversized_and_invalidates)
{
  liteblob::object_cache cache (400);
  liteblob::object_info info;
  cache.put ("big", info, std::make_shared<std::string> (100, 'x'),
             cache.epoch ());
  liteblob::object_cache::body_ptr got;
  LB_CHECK (!cache.get ("big", info, got));

  cache.put ("x", info, std::make_shared<std::string> ("1"), cache.epoch ());
  LB_CHECK (cache.get ("x", info, got));
  cache.invalidate ("x");
  LB_CHECK (!cache.get ("x", info, got));
  LB_CHECK_EQ (cache.size (), 0u);
}

LB_TEST (cache_disabled_with_zero_size)
{
  liteblob::object_cache cache (0);
  LB_CHECK (!cache.enabled ());
}

namespace hu = liteblob::http_util;

LB_TEST (http_dates)
{
  LB_CHECK_EQ (hu::format_date (784111777000),
               "Sun, 06 Nov 1994 08:49:37 GMT");
  LB_CHECK_EQ (hu::format_date (1797761730999),
               "Sun, 20 Dec 2026 10:15:30 GMT");
  std::int64_t ms = 0;
  LB_REQUIRE (hu::parse_date ("Sun, 06 Nov 1994 08:49:37 GMT", ms));
  LB_CHECK_EQ (ms, 784111777000);
  LB_CHECK (!hu::parse_date ("Sunday, 06-Nov-94 08:49:37 GMT", ms));
  LB_CHECK (!hu::parse_date ("Sun, 06 Foo 1994 08:49:37 GMT", ms));
  LB_CHECK (!hu::parse_date ("", ms));
}

LB_TEST (http_ranges)
{
  hu::byte_range r;
  LB_CHECK (hu::parse_range ("bytes=0-499", 1000, r) == hu::range_status::ok);
  LB_CHECK_EQ (r.offset, 0u);
  LB_CHECK_EQ (r.length, 500u);
  LB_CHECK (hu::parse_range ("bytes=500-", 1000, r) == hu::range_status::ok);
  LB_CHECK_EQ (r.length, 500u);
  LB_CHECK (hu::parse_range ("bytes=900-5000", 1000, r)
            == hu::range_status::ok);
  LB_CHECK_EQ (r.length, 100u);
  LB_CHECK (hu::parse_range ("bytes=-100", 1000, r) == hu::range_status::ok);
  LB_CHECK_EQ (r.offset, 900u);
  LB_CHECK (hu::parse_range ("bytes=-5000", 1000, r) == hu::range_status::ok);
  LB_CHECK_EQ (r.offset, 0u);
  LB_CHECK_EQ (r.length, 1000u);
  LB_CHECK (hu::parse_range ("bytes=1000-", 1000, r)
            == hu::range_status::unsatisfiable);
  LB_CHECK (hu::parse_range ("bytes=-0", 1000, r)
            == hu::range_status::unsatisfiable);
  LB_CHECK (hu::parse_range ("bytes=0-", 0, r)
            == hu::range_status::unsatisfiable);
  LB_CHECK (hu::parse_range ("bytes=5-1", 1000, r) == hu::range_status::none);
  LB_CHECK (hu::parse_range ("bytes=0-1,5-6", 1000, r)
            == hu::range_status::none);
  LB_CHECK (hu::parse_range ("items=0-1", 1000, r) == hu::range_status::none);
  LB_CHECK (hu::parse_range ("bytes=x-1", 1000, r) == hu::range_status::none);
}

LB_TEST (http_etags)
{
  liteblob::object_info info;
  info.size = 255;
  info.modified_ms = 4096;
  LB_CHECK_EQ (hu::etag (info), "\"ff-1000\"");
  info.sha256 = "abc";
  LB_CHECK_EQ (hu::etag (info), "\"abc\"");

  LB_CHECK (hu::etag_matches ("\"abc\"", "\"abc\"", false));
  LB_CHECK (hu::etag_matches ("\"x\", \"abc\"", "\"abc\"", false));
  LB_CHECK (hu::etag_matches ("*", "\"abc\"", false));
  LB_CHECK (hu::etag_matches ("W/\"abc\"", "\"abc\"", true));
  LB_CHECK (!hu::etag_matches ("W/\"abc\"", "\"abc\"", false));
  LB_CHECK (!hu::etag_matches ("\"abc\"", "W/\"abc\"", false));
  LB_CHECK (!hu::etag_matches ("\"abcd\"", "\"abc\"", true));
  LB_CHECK (!hu::etag_matches ("", "\"abc\"", true));
}

LB_TEST (http_query_and_text)
{
  auto q = hu::parse_query ("limit=10&tag.kind=a%20b&&flag&after=x+y");
  LB_REQUIRE_EQ (q.size (), 4u);
  LB_CHECK_EQ (q[0].second, "10");
  LB_CHECK_EQ (q[1].first, "tag.kind");
  LB_CHECK_EQ (q[1].second, "a b");
  LB_CHECK_EQ (q[2].first, "flag");
  LB_CHECK_EQ (q[3].second, "x y");
  std::string out;
  LB_CHECK (!hu::percent_decode ("%4", out));
  LB_CHECK (!hu::percent_decode ("%zz", out));

  LB_CHECK_EQ (hu::media_type (" Text/HTML ; charset=utf-8"), "text/html");
  LB_CHECK (hu::constant_time_equal ("token", "token"));
  LB_CHECK (!hu::constant_time_equal ("token", "tokeN"));
  LB_CHECK (!hu::constant_time_equal ("token", "tok"));

  std::string json;
  hu::json_string (json, "a\"b\\c\n\x01");
  LB_CHECK_EQ (json, "\"a\\\"b\\\\c\\n\\u0001\"");
}

LB_TEST (sniffing)
{
  using liteblob::sniff_content_type;
  LB_CHECK_EQ (sniff_content_type (std::string ("\x89PNG\r\n\x1a\n....", 12)),
               "image/png");
  LB_CHECK_EQ (sniff_content_type ("\xFF\xD8\xFF\xE0"), "image/jpeg");
  LB_CHECK_EQ (sniff_content_type ("GIF89a..."), "image/gif");
  LB_CHECK_EQ (sniff_content_type (std::string ("RIFF\x10\0\0\0WEBPVP8 ", 16)),
               "image/webp");
  LB_CHECK_EQ (sniff_content_type (std::string ("\0\0\0\x18"
                                                "ftypheic",
                                                12)),
               "image/heic");
  LB_CHECK_EQ (sniff_content_type (std::string ("\0\0\0\x18"
                                                "ftypisom",
                                                12)),
               "video/mp4");
  LB_CHECK_EQ (sniff_content_type ("%PDF-1.7"), "application/pdf");
  LB_CHECK_EQ (sniff_content_type ("PK\x03\x04"), "application/zip");
  LB_CHECK_EQ (sniff_content_type ("plain words\n"),
               "text/plain; charset=utf-8");
  LB_CHECK_EQ (sniff_content_type ("\xC5\xBElu\xC5\xA5ou\xC4\x8Dk\xC3\xBD"),
               "text/plain; charset=utf-8");
  LB_CHECK_EQ (sniff_content_type ("BMW and Audi"),
               "text/plain; charset=utf-8");
  LB_CHECK_EQ (sniff_content_type ("\033[31mFAIL\033[0m checkout\n"),
               "text/plain; charset=utf-8"); // A log with colours.
  // Never active content, whatever it looks like.
  LB_CHECK_EQ (sniff_content_type ("<html><script>x</script></html>"),
               "text/plain; charset=utf-8");
  LB_CHECK_EQ (sniff_content_type (std::string ("\0\1\2\3", 4)),
               "application/octet-stream");
  LB_CHECK_EQ (sniff_content_type (""), "application/octet-stream");
  LB_CHECK_EQ (sniff_content_type ("\xC3"), "text/plain; charset=utf-8");
  LB_CHECK_EQ (sniff_content_type ("\xC3\x28"), "application/octet-stream");
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - id index
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

std::string
index_id (int n)
{
  char buf[40];
  std::snprintf (buf, sizeof buf, "0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3f%02x", n);
  return buf;
}

std::vector<std::string>
index_ids (std::initializer_list<int> ns)
{
  std::vector<std::string> out;
  for (const int n : ns)
    {
      out.push_back (index_id (n));
    }
  return out;
}

// Ids stay good for twenty times this.
void
slow_listing ()
{
  std::this_thread::sleep_for (std::chrono::milliseconds (50));
}

} // namespace

LB_TEST (id_index_pages)
{
  liteblob::id_index index;
  std::vector<std::string> out;
  LB_CHECK (!index.page ("", 10, out));
  {
    liteblob::id_index::listing all (index);
    for (const int n : { 9, 1, 5, 3, 7, 5 })
      {
        all.add (index_id (n));
      }
    slow_listing ();
    all.sort ();
    LB_CHECK_EQ (all.size (), 5u);
    LB_CHECK (all.page ("", 2) == index_ids ({ 1, 3 }));
    all.keep ();
  }
  LB_REQUIRE (index.page (index_id (3), 2, out));
  LB_CHECK (out == index_ids ({ 5, 7 }));

  index.note (index_id (4), true);
  index.note (index_id (7), false);
  index.note (index_id (9), true); // Replaced.
  index.note (index_id (12), true);
  out.clear ();
  LB_REQUIRE (index.page (index_id (3), 10, out));
  LB_CHECK (out == index_ids ({ 4, 5, 9, 12 }));

  index.forget ();
  LB_CHECK (!index.page (index_id (3), 10, out));
}

LB_TEST (id_index_notes_changes_during_listings)
{
  liteblob::id_index index;
  std::vector<std::string> out;
  liteblob::id_index::listing early (index);
  index.note (index_id (2), true);
  {
    // Started later and done earlier: has the change already.
    liteblob::id_index::listing late (index);
    late.add (index_id (1));
    late.add (index_id (2));
    slow_listing ();
    late.sort ();
    late.keep ();
  }
  index.note (index_id (1), false);
  early.add (index_id (1));
  early.sort ();
  early.keep (); // Older than what is there: ignored.
  LB_REQUIRE (index.page ("0", 10, out));
  LB_CHECK (out == index_ids ({ 2 }));

  // A listing that missed an unknown change is not kept.
  liteblob::id_index::listing stale (index);
  stale.add (index_id (1));
  slow_listing ();
  index.forget ();
  stale.keep ();
  LB_CHECK (!index.page ("0", 10, out));
}

LB_TEST (id_index_expires)
{
  liteblob::id_index index;
  std::vector<std::string> out;
  liteblob::id_index::listing all (index);
  std::this_thread::sleep_for (std::chrono::milliseconds (2));
  all.keep ();
  std::this_thread::sleep_for (std::chrono::milliseconds (500));
  LB_CHECK (!index.page ("0", 10, out));
}

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Main
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

LB_TEST (json_reader)
{
  using liteblob::json::value;
  value v;
  std::string error;
  LB_REQUIRE (liteblob::json::parse (
      R"( {"a": [1, -2.5e3, true, false, null], "s": "q\"\\\/\n\u00e9\ud83d\ude00",
           "big": 18446744073709551615, "o": {}} )",
      v, error));
  LB_CHECK (v.is (value::kind::object));
  const value *a = v.find ("a");
  LB_REQUIRE (a != nullptr);
  LB_REQUIRE_EQ (a->items.size (), 5u);
  LB_CHECK_EQ (a->items[1].text, "-2.5e3");
  LB_CHECK (a->items[2].boolean);
  LB_CHECK (a->items[4].is (value::kind::null));
  LB_CHECK_EQ (v.find ("s")->text, "q\"\\/\n\xC3\xA9\xF0\x9F\x98\x80");
  std::uint64_t n = 0;
  LB_CHECK (v.find ("big")->to_uint (n));
  LB_CHECK_EQ (n, UINT64_MAX);
  LB_CHECK (!a->items[1].to_uint (n));
  LB_CHECK (v.find ("missing") == nullptr);

  for (const char *bad : { "", "{", "[1,]", "{\"a\" 1}", "\"\\x\"",
                           "\"\\ud800\"", "01x", "[1] 2", "tru", "\"a\nb\"" })
    {
      LB_CHECK (!liteblob::json::parse (bad, v, error));
    }
  std::string deep (100, '[');
  LB_CHECK (!liteblob::json::parse (deep, v, error));
}

LB_TEST (json_object_round_trip)
{
  liteblob::object_info info;
  info.id = "0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1";
  info.size = 1ull << 40;
  info.content_type = "text/plain; charset=utf-8";
  info.content_encoding = "gzip";
  info.filename = "a \"b\" \xe2\x82\xac.txt";
  info.created_ms = 1700000000123;
  info.modified_ms = 1700000000456;
  info.sha256 = std::string (64, 'a');
  info.tags = { { "kind", "photo" }, { "n", "1" } };
  liteblob::object_info back;
  LB_REQUIRE (liteblob::http_util::parse_object (
      liteblob::http_util::json_object (info), back));
  LB_CHECK_EQ (back.id, info.id);
  LB_CHECK_EQ (back.size, info.size);
  LB_CHECK_EQ (back.content_type, info.content_type);
  LB_CHECK_EQ (back.content_encoding, info.content_encoding);
  LB_CHECK_EQ (back.filename, info.filename);
  LB_CHECK_EQ (back.created_ms, info.created_ms);
  LB_CHECK_EQ (back.modified_ms, info.modified_ms);
  LB_CHECK_EQ (back.sha256, info.sha256);
  LB_CHECK (back.tags == info.tags);
  LB_CHECK (
      !liteblob::http_util::parse_object (R"({"id":"x","size":1})", back));
  LB_CHECK (!liteblob::http_util::parse_object (
      R"({"id":"0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1"})", back));
}

int
main (int argc, char **argv)
{
  return lbtest::run (argc, argv);
}
