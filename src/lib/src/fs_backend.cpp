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

// The filesystem backend, compiled into libliteblob as plugin "fs".
//
// Layout:
//
//   <store>/.liteblob                 [layout] format, depth, plain_bodies
//   <store>/<uuid>.<version>          body (depth 0)
//   <meta>/<uuid>.ini                 metadata (depth 0)
//   <store>/3f/a1/<uuid>.<version>    body (depth 2); 3f and a1 are the
//                                     uuid's last four hex digits, depth 1
//                                     has the last two alone
//   <store>/.tmp/, <meta>/.tmp/       files being written
//   <store>/.lock, <meta>/.lock       held by the process using the store
//
// The depth is chosen when a store is created and recorded together with
// its mark (.store-id, see pairing.cpp), so a store that is marked has a
// layout file. The WebDAV plugin uses the same files.
//
// Bodies and metadata are written to temporary files and renamed into
// place, so readers never see half-written files and an aborted upload
// leaves nothing behind. The host stores a body under a new version first
// and publishes it with the rename of the metadata that names it (see
// <liteblob/plugin.h>); nothing here depends on a second step, so there is
// nothing to recover after a crash. Bodies named <uuid> alone come from
// earlier versions.
//
// Options: depth=0|1|2, fsync=true|false, readonly=true|false.

// 64-bit file offsets on 32-bit Linux, too, where files over 2 GiB cannot
// even be opened otherwise. It has to come before every header.
#if defined(__linux__) && !defined(_FILE_OFFSET_BITS)
#define _FILE_OFFSET_BITS 64
#endif

#include <algorithm>
#include <bikini.h>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <liteblob/plugin.hpp>
#include <liteblob/util.hpp>
#include <liteblob/version.hpp>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <set>
#include <span>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "pairing.hpp"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <fcntl.h>
#include <io.h>
#include <sys/locking.h>
#include <sys/stat.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#if defined(__APPLE__)
#include <stdio.h> // renamex_np
#elif defined(__linux__)
#include <sys/syscall.h>
#endif

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Private
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

namespace fs = std::filesystem;
#ifndef _WIN32
static_assert (sizeof (off_t) == 8, "large files need 64-bit offsets");
#endif
using liteblob::sdk::bytes;
using liteblob::sdk::status;

// Temporary files older than this are left over from a crash.
constexpr auto STALE_TEMP = std::chrono::hours (1);

constexpr const char *LOCK_FILE = ".lock";
constexpr const char *STORE_ID_FILE = ".store-id";

constexpr const char *LAYOUT_FILE = ".liteblob";

// Most levels of shard directories.
constexpr int MAX_DEPTH = 2;

// The directory of an object: the last hex digits of the uuid, two per
// level.
fs::path
shard_dir (const fs::path &root, std::string_view id, int depth)
{
  fs::path dir = root;
  for (int level = depth; level > 0; --level)
    {
      dir /= std::string (
          id.substr (36 - 2 * static_cast<std::size_t> (level), 2));
    }
  return dir;
}

// The depth a text gives, or nullopt.
std::optional<int>
parse_depth (std::string_view text)
{
  return text.size () == 1 && text[0] >= '0' && text[0] <= '0' + MAX_DEPTH
             ? std::optional<int> (text[0] - '0')
             : std::nullopt;
}

// Where the files of a store are.
struct layout
{
  int depth = 0;
  bool plain = false;    // There may be bodies named <uuid> alone.
  bool recorded = false; // In the layout file.
};

// Whether name is that of a body or a metadata file.
bool
is_object_file (std::string_view name)
{
  std::string_view id;
  std::string_view version;
  return liteblob::sdk::parse_body_name (name, id, version)
         || (name.size () == 40 && name.ends_with (".ini")
             && liteblob::validate_uuid (name.substr (0, 36)));
}

bool
is_shard_name (const std::string &name)
{
  return name.size () == 2
         && std::isxdigit (static_cast<unsigned char> (name[0]))
         && std::isxdigit (static_cast<unsigned char> (name[1]))
         && !std::isupper (static_cast<unsigned char> (name[0]))
         && !std::isupper (static_cast<unsigned char> (name[1]));
}

// Whether a folder that is no part of a store cannot hold objects that
// somebody has moved: those of the system, of NAS software and hidden ones
// (.tmp, .Trashes, @eaDir, #recycle, $RECYCLE.BIN).
bool
is_foreign_dir (const std::string &name)
{
  return std::string_view (".@#$").find (name[0]) != std::string_view::npos
         || name == "lost+found" || name == "System Volume Information";
}

// One file of an object under a directory, and how deep it lies; the name
// is empty when there is none.
struct sample
{
  std::string name;
  int level = 0;
  fs::path path;
};

sample
find_sample (const fs::path &dir, int level = 0)
{
  std::vector<fs::path> shards;
  std::error_code ec;
  for (fs::directory_iterator it (dir, ec), end; !ec && it != end;
       it.increment (ec))
    {
      const std::string name = it->path ().filename ().string ();
      std::error_code tec;
      if (is_object_file (name) && it->is_regular_file (tec))
        {
          return { name, level, it->path () };
        }
      if (level < MAX_DEPTH && is_shard_name (name) && it->is_directory (tec))
        {
          shards.push_back (it->path ());
        }
    }
  for (const fs::path &shard : shards)
    {
      if (sample found = find_sample (shard, level + 1); !found.name.empty ())
        {
          return found;
        }
    }
  return {};
}

// Explains, when the metadata directory is missing and a directory called
// tags, as it was called before, is next to it; else empty.
std::string
old_meta_dir (const fs::path &meta)
{
  std::error_code ec;
  const fs::path old = meta.parent_path () / "tags";
  if (meta.filename () != "meta" || fs::exists (meta, ec) || ec
      || !fs::is_directory (old, ec))
    {
      return {};
    }
  return "there is no metadata directory " + meta.string () + ", but "
         + old.string () + " is next to it: rename it to " + meta.string ()
         + ", or give it as the metadata location";
}

// A body where the metadata belongs, or the other way: the two locations
// may be swapped. Empty when the files looked at are right.
fs::path
swapped_file (const fs::path &store, const fs::path &meta)
{
  if (const sample s = find_sample (store); s.name.ends_with (".ini"))
    {
      return s.path;
    }
  const sample m = find_sample (meta);
  return m.name.ends_with (".ini") ? fs::path () : m.path;
}

#ifdef _WIN32
// The error of the last Windows call. Those that matter here become errno
// values, which compare the same with every C++ runtime.
std::error_code
last_error ()
{
  const DWORD e = ::GetLastError ();
  switch (e)
    {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
      return std::make_error_code (std::errc::no_such_file_or_directory);
    case ERROR_ACCESS_DENIED:
    case ERROR_SHARING_VIOLATION:
      return std::make_error_code (std::errc::permission_denied);
    default:
      return { static_cast<int> (e), std::system_category () };
    }
}

// Other handles may read, replace and remove the file meanwhile, as they
// may on other systems.
constexpr DWORD SHARE_ALL
    = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
#endif

// Runs fn, which sets ec. Windows refuses access to a file for a moment
// while it is being removed or replaced, or while a virus scanner looks at
// it: there it is tried again, for a quarter of a second.
template <class Fn>
void
patiently ([[maybe_unused]] std::error_code &ec, const Fn &fn)
{
  fn ();
#ifdef _WIN32
  for (int ms = 1; ms <= 128
                   && (ec == std::errc::permission_denied
                       || (ec.category () == std::system_category ()
                           && (ec.value () == ERROR_ACCESS_DENIED
                               || ec.value () == ERROR_SHARING_VIOLATION)));
       ms *= 2)
    {
      std::this_thread::sleep_for (std::chrono::milliseconds (ms));
      fn ();
    }
#endif
}

// Whether ec tells that there is no such file.
bool
is_missing (const std::error_code &ec)
{
  return ec == std::errc::no_such_file_or_directory
         || ec == std::errc::not_a_directory;
}

// Removes a file, also one that is being read; false when it is not there
// (without an error) or cannot be removed.
bool
unlink_file (const fs::path &path, std::error_code &ec)
{
  bool removed = false;
  patiently (ec,
             [&]
               {
#ifdef _WIN32
                 ec.clear ();
                 removed = ::DeleteFileW (path.c_str ()) != 0;
                 if (!removed)
                   {
                     ec = last_error ();
                     if (is_missing (ec))
                       {
                         ec.clear ();
                       }
                   }
#else
                 removed = fs::remove (path, ec);
#endif
               });
  return removed;
}

#ifdef _WIN32
// Renames from to to, also while to is being read: MoveFileEx, which
// fs::rename() uses, refuses that. False where the file system cannot.
bool
posix_rename (const fs::path &from, const fs::path &to)
{
  // FILE_RENAME_INFO with flags, and their values, which only newer headers
  // have.
  struct rename_info
  {
    DWORD flags;
    HANDLE root;
    DWORD name_size;
    WCHAR name[1];
  };
  constexpr DWORD REPLACE_IF_EXISTS = 0x1;
  constexpr DWORD POSIX_SEMANTICS = 0x2;
  constexpr int RENAME_INFO_EX = 22; // FileRenameInfoEx

  std::error_code ec;
  const std::wstring name = fs::absolute (to, ec).wstring ();
  if (ec)
    {
      return false;
    }
  const HANDLE h
      = ::CreateFileW (from.c_str (), DELETE | SYNCHRONIZE, SHARE_ALL, nullptr,
                       OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
  if (h == INVALID_HANDLE_VALUE)
    {
      return false;
    }
  const std::size_t name_size = name.size () * sizeof (WCHAR);
  // Room for the terminator as well, which the structure has.
  const std::size_t size = sizeof (rename_info) + name_size;
  std::vector<std::max_align_t> room (size / sizeof (std::max_align_t) + 1);
  auto *info = reinterpret_cast<rename_info *> (room.data ());
  info->flags = REPLACE_IF_EXISTS | POSIX_SEMANTICS;
  info->root = nullptr;
  info->name_size = static_cast<DWORD> (name_size);
  std::memcpy (reinterpret_cast<char *> (info) + offsetof (rename_info, name),
               name.data (), name_size);
  const bool ok
      = ::SetFileInformationByHandle (
            h, static_cast<FILE_INFO_BY_HANDLE_CLASS> (RENAME_INFO_EX), info,
            static_cast<DWORD> (size))
        != 0;
  ::CloseHandle (h);
  return ok;
}
#endif

// Renames from to to, replacing it.
void
replace_file (const fs::path &from, const fs::path &to, std::error_code &ec)
{
  patiently (ec,
             [&]
               {
                 ec.clear ();
#ifdef _WIN32
                 if (posix_rename (from, to))
                   {
                     return;
                   }
#endif
                 fs::rename (from, to, ec);
               });
}

// Whether a file is there. Unknown when the system cannot tell, for one
// without the permission to look: that must never pass for a missing file.
enum class presence
{
  here,
  missing,
  unknown
};

// After a file under root looked missing: whether it surely is. Every
// directory on the way that is there has to be one. A file, or a link to
// nowhere, in the place of a shard hides what may be behind it, and the
// system says "not found" for the file all the same (ENOTDIR, ENOENT).
presence
confirm_missing (const fs::path &root, const fs::path &path,
                 std::error_code &ec)
{
  const fs::path rel = path.lexically_relative (root);
  const auto parts = std::distance (rel.begin (), rel.end ());
  fs::path at = root;
  std::ptrdiff_t n = 0;
  for (const fs::path &part : rel)
    {
      at /= part;
      const bool last = ++n == parts;
      fs::file_status s;
      patiently (ec, [&] { s = fs::status (at, ec); });
      if (s.type () == fs::file_type::not_found)
        {
          const fs::file_status l = fs::symlink_status (at, ec);
          if (l.type () == fs::file_type::not_found)
            {
              ec.clear ();
              return presence::missing;
            }
          if (!ec)
            {
              // A link to nowhere, or another writer has made it just now:
              // only the link still looks missing.
              patiently (ec, [&] { s = fs::status (at, ec); });
            }
        }
      if (s.type () == fs::file_type::not_found)
        {
          if (!ec || is_missing (ec))
            {
              // A link to nowhere: an offline volume, perhaps.
              ec = std::make_error_code (std::errc::no_such_file_or_directory);
            }
          return presence::unknown;
        }
      if (ec)
        {
          return presence::unknown;
        }
      if (!last && s.type () != fs::file_type::directory)
        {
          ec = std::make_error_code (std::errc::not_a_directory);
          return presence::unknown;
        }
    }
  return presence::here;
}

enum class move_result
{
  ok,
  exists,
  failed
};

// Renames from to to, failing with exists when to is there already.
// Uses the system's no-replace rename where there is one (one call, no
// hard link), else a hard link and an unlink.
move_result
rename_exclusive (const fs::path &from, const fs::path &to,
                  std::error_code &ec)
{
  ec.clear ();
#if defined(__APPLE__)
  if (::renamex_np (from.c_str (), to.c_str (), RENAME_EXCL) == 0)
    {
      return move_result::ok;
    }
  if (errno == EEXIST)
    {
      return move_result::exists;
    }
  if (errno != ENOTSUP && errno != EINVAL)
    {
      ec.assign (errno, std::generic_category ());
      return move_result::failed;
    }
#elif defined(__linux__) && defined(SYS_renameat2)
  constexpr unsigned NOREPLACE = 1; // RENAME_NOREPLACE
  if (::syscall (SYS_renameat2, AT_FDCWD, from.c_str (), AT_FDCWD, to.c_str (),
                 NOREPLACE)
      == 0)
    {
      return move_result::ok;
    }
  if (errno == EEXIST)
    {
      return move_result::exists;
    }
  if (errno != ENOSYS && errno != EINVAL && errno != ENOTSUP)
    {
      ec.assign (errno, std::generic_category ());
      return move_result::failed;
    }
#endif
  patiently (ec, [&] { fs::create_hard_link (from, to, ec); });
  if (ec == std::errc::file_exists)
    {
      ec.clear ();
      return move_result::exists;
    }
  if (!ec)
    {
      unlink_file (from, ec);
      ec.clear ();
      return move_result::ok;
    }
  // No hard links on this file system: rename, which may replace.
  std::error_code xec;
  if (fs::exists (to, xec))
    {
      ec.clear ();
      return move_result::exists;
    }
  if (xec)
    {
      ec = xec; // It may be there: do not replace it.
      return move_result::failed;
    }
  replace_file (from, to, ec);
  return ec ? move_result::failed : move_result::ok;
}

// Moves a finished temporary file into place, creating the shard
// directories only when they are missing.
move_result
place_file (const fs::path &from, const fs::path &to, bool exclusive,
            std::error_code &ec)
{
  for (int attempt = 0; attempt < 2; ++attempt)
    {
      move_result r = move_result::ok;
      if (exclusive)
        {
          r = rename_exclusive (from, to, ec);
        }
      else
        {
          replace_file (from, to, ec);
          r = ec ? move_result::failed : move_result::ok;
        }
      if (r != move_result::failed || attempt > 0)
        {
          return r;
        }
      // The error code for a missing directory differs between systems (and
      // Windows runtimes), and another writer may have made it just now, so
      // try again whatever the error was.
      std::error_code dec;
      fs::create_directories (to.parent_path (), dec);
    }
  return move_result::failed;
}

// Size and modification time of a regular file with one system call.
// Anything else at path counts as missing.
presence
stat_file (const fs::path &path, std::uint64_t &size, std::int64_t &mtime_ms,
           std::error_code &ec)
{
#ifdef _WIN32
  // All from one handle: between two calls the file may go.
  BY_HANDLE_FILE_INFORMATION info{};
  patiently (ec,
             [&]
               {
                 ec.clear ();
                 const HANDLE h = ::CreateFileW (
                     path.c_str (), FILE_READ_ATTRIBUTES, SHARE_ALL, nullptr,
                     OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
                 if (h == INVALID_HANDLE_VALUE)
                   {
                     ec = last_error ();
                     return;
                   }
                 if (::GetFileInformationByHandle (h, &info) == 0)
                   {
                     ec = last_error ();
                   }
                 ::CloseHandle (h);
               });
  if (ec)
    {
      return is_missing (ec) ? presence::missing : presence::unknown;
    }
  if ((info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
    {
      return presence::missing;
    }
  size = (static_cast<std::uint64_t> (info.nFileSizeHigh) << 32)
         | info.nFileSizeLow;
  // Units of 100 ns since 1601.
  const std::int64_t ticks
      = (static_cast<std::int64_t> (info.ftLastWriteTime.dwHighDateTime) << 32)
        | info.ftLastWriteTime.dwLowDateTime;
  mtime_ms = ticks / 10000 - 11644473600000;
  return presence::here;
#else
  struct ::stat st{};
  if (::stat (path.c_str (), &st) != 0)
    {
      ec = std::error_code (errno, std::generic_category ());
      return errno == ENOENT || errno == ENOTDIR ? presence::missing
                                                 : presence::unknown;
    }
  if (!S_ISREG (st.st_mode))
    {
      return presence::missing;
    }
  size = static_cast<std::uint64_t> (st.st_size);
#if defined(__APPLE__)
  const auto &ts = st.st_mtimespec;
#else
  const auto &ts = st.st_mtim;
#endif
  mtime_ms = static_cast<std::int64_t> (ts.tv_sec) * 1000
             + static_cast<std::int64_t> (ts.tv_nsec) / 1000000;
  return presence::here;
#endif
}

// stat_file (), where a missing file is one that surely is: see
// confirm_missing ().
presence
stat_sure (const fs::path &root, const fs::path &path, std::uint64_t &size,
           std::int64_t &mtime_ms, std::error_code &ec)
{
  for (int attempt = 0;; ++attempt)
    {
      const presence p = stat_file (path, size, mtime_ms, ec);
      if (p != presence::missing)
        {
          return p;
        }
      const presence c = confirm_missing (root, path, ec);
      if (c != presence::here || attempt > 0)
        {
          // There after all, twice: it comes and goes, as a missing one.
          return c == presence::here ? presence::missing : c;
        }
    }
}

bool sync_dir (const fs::path &dir);

// A file opened for writing through its descriptor, so it can be synced.
class out_file
{
public:
  out_file () = default;
  out_file (const out_file &) = delete;
  out_file &operator= (const out_file &) = delete;
  ~out_file () { close (); }

  bool
  open (const fs::path &path)
  {
#ifdef _WIN32
    _fd = _wopen (path.c_str (), _O_WRONLY | _O_CREAT | _O_TRUNC | _O_BINARY,
                  _S_IREAD | _S_IWRITE);
#else
    _fd = ::open (path.c_str (), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC,
                  0644);
#endif
    return _fd >= 0;
  }

  bool
  write (const void *data, std::size_t size)
  {
    const char *p = static_cast<const char *> (data);
    while (size > 0)
      {
#ifdef _WIN32
        const unsigned int chunk = static_cast<unsigned int> (
            std::min<std::size_t> (size, 1u << 30));
        const int n = _write (_fd, p, chunk);
#else
        const ssize_t n = ::write (_fd, p, size);
#endif
        if (n < 0)
          {
            if (errno == EINTR)
              {
                continue;
              }
            return false;
          }
        p += n;
        size -= static_cast<std::size_t> (n);
      }
    return true;
  }

  bool
  sync ()
  {
#ifdef _WIN32
    return _commit (_fd) == 0;
#else
    return ::fsync (_fd) == 0;
#endif
  }

  bool
  close ()
  {
    if (_fd < 0)
      {
        return true;
      }
#ifdef _WIN32
    const bool ok = _close (_fd) == 0;
#else
    const bool ok = ::close (_fd) == 0;
#endif
    _fd = -1;
    return ok;
  }

private:
  int _fd = -1;
};

// A file opened for reading, which may be replaced or removed meanwhile.
class in_file
{
public:
  in_file () = default;
  in_file (const in_file &) = delete;
  in_file &operator= (const in_file &) = delete;
  ~in_file ()
  {
    if (_fd >= 0)
      {
#ifdef _WIN32
        _close (_fd);
#else
        ::close (_fd);
#endif
      }
  }

  bool
  open (const fs::path &path, std::error_code &ec)
  {
    patiently (ec,
               [&]
                 {
                   ec.clear ();
#ifdef _WIN32
                   // Unlike this, _wopen() keeps others from removing it.
                   const HANDLE h = ::CreateFileW (
                       path.c_str (), GENERIC_READ, SHARE_ALL, nullptr,
                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                   if (h == INVALID_HANDLE_VALUE)
                     {
                       ec = last_error ();
                       return;
                     }
                   _fd = _open_osfhandle (reinterpret_cast<std::intptr_t> (h),
                                          _O_RDONLY | _O_BINARY);
                   if (_fd < 0)
                     {
                       ec.assign (errno, std::generic_category ());
                       ::CloseHandle (h);
                     }
#else
                   _fd = ::open (path.c_str (), O_RDONLY | O_CLOEXEC);
                   if (_fd < 0)
                     {
                       ec.assign (errno, std::generic_category ());
                     }
#endif
                 });
    return _fd >= 0;
  }

  bool
  seek (std::uint64_t offset)
  {
#ifdef _WIN32
    return _lseeki64 (_fd, static_cast<std::int64_t> (offset), SEEK_SET) >= 0;
#else
    return ::lseek (_fd, static_cast<off_t> (offset), SEEK_SET) >= 0;
#endif
  }

  // Fills data unless the file ends first; size receives what was read.
  bool
  read (void *data, std::size_t room, std::size_t &size)
  {
    char *p = static_cast<char *> (data);
    size = 0;
    while (size < room)
      {
        const std::size_t chunk
            = std::min<std::size_t> (room - size, 1u << 30);
#ifdef _WIN32
        const int n = _read (_fd, p + size, static_cast<unsigned int> (chunk));
#else
        const ssize_t n = ::read (_fd, p + size, chunk);
#endif
        if (n < 0)
          {
            if (errno == EINTR)
              {
                continue;
              }
            return false;
          }
        if (n == 0)
          {
            break;
          }
        size += static_cast<std::size_t> (n);
      }
    return true;
  }

private:
  int _fd = -1;
};

std::string
random_suffix ()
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

bool
parse_bool (const std::string &v, bool &out)
{
  if (v == "1" || v == "true" || v == "yes" || v == "on")
    {
      out = true;
      return true;
    }
  if (v == "0" || v == "false" || v == "no" || v == "off")
    {
      out = false;
      return true;
    }
  return false;
}

enum class read_result
{
  ok,
  missing,
  failed
};

// Reads a whole file; tells a file that is not there from one that cannot
// be read.
read_result
read_file (const fs::path &path, std::string &out)
{
  out.clear ();
  in_file in;
  std::error_code ec;
  if (!in.open (path, ec))
    {
      return is_missing (ec) ? read_result::missing : read_result::failed;
    }
  char piece[4096];
  std::size_t n = 0;
  do
    {
      if (!in.read (piece, sizeof piece, n))
        {
          return read_result::failed;
        }
      out.append (piece, n);
    }
  while (n == sizeof piece);
  return read_result::ok;
}

// Makes renames in dir durable; a no-op where directories cannot be
// synced.
bool
sync_dir (const fs::path &dir)
{
#ifdef _WIN32
  (void)dir;
  return true;
#else
  const int fd = ::open (dir.c_str (), O_RDONLY | O_CLOEXEC);
  if (fd < 0)
    {
      return false;
    }
  const bool ok = ::fsync (fd) == 0 || errno == EINVAL;
  ::close (fd);
  return ok;
#endif
}

// An exclusive advisory lock on a file, held until destroyed: keeps a
// second process from using the same store.
class file_lock
{
public:
  file_lock () = default;
  file_lock (const file_lock &) = delete;
  file_lock &operator= (const file_lock &) = delete;
  ~file_lock ()
  {
    if (_fd >= 0)
      {
#ifdef _WIN32
        _close (_fd);
#else
        ::close (_fd);
#endif
      }
  }

  // False with a reason when the file cannot be locked.
  bool
  acquire (const fs::path &path, std::string &why)
  {
#ifdef _WIN32
    _fd = _wopen (path.c_str (), _O_RDWR | _O_CREAT | _O_BINARY,
                  _S_IREAD | _S_IWRITE);
#else
    _fd = ::open (path.c_str (), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
#endif
    if (_fd < 0)
      {
        why = "cannot open " + path.string () + ": " + std::strerror (errno);
        return false;
      }
#ifdef _WIN32
    const bool locked = _locking (_fd, _LK_NBLCK, 1) == 0;
#else
    const bool locked = ::flock (_fd, LOCK_EX | LOCK_NB) == 0;
#endif
    if (!locked)
      {
        why = errno == EACCES || errno == EWOULDBLOCK
                  ? "the store " + path.parent_path ().string ()
                        + " is in use by another process"
                  : "cannot lock " + path.string () + ": "
                        + std::strerror (errno);
        return false;
      }
    return true;
  }

  // A shared lock for a reader: fails while a writer holds the file, and
  // succeeds without one when the file is not there (no writer has used
  // the store).
  bool
  acquire_shared (const fs::path &path, std::string &why)
  {
#ifdef _WIN32
    _fd = _wopen (path.c_str (), _O_RDONLY | _O_BINARY);
#else
    _fd = ::open (path.c_str (), O_RDONLY | O_CLOEXEC);
#endif
    if (_fd < 0)
      {
        return errno == ENOENT;
      }
#ifdef _WIN32
    // No shared mode here: _locking is exclusive.
    const bool locked = _locking (_fd, _LK_NBLCK, 1) == 0;
#else
    const bool locked = ::flock (_fd, LOCK_SH | LOCK_NB) == 0;
#endif
    if (!locked)
      {
        why = "the store " + path.parent_path ().string ()
              + " is in use by another process";
        return false;
      }
    return true;
  }

private:
  int _fd = -1;
};

// The locks of a store: one in each of its two directories, so that neither
// can be used by two processes, not even as part of different stores.
class store_lock
{
public:
  bool
  acquire (const fs::path &store, const fs::path &meta, bool shared,
           std::string &why)
  {
    // A directory that is not there is not made for the lock: the store
    // is refused, or it is made with the store's marks.
    const auto lock = [&] (file_lock &l, const fs::path &dir)
      {
        std::error_code dec;
        return !fs::is_directory (dir, dec)
               || (shared ? l.acquire_shared (dir / LOCK_FILE, why)
                          : l.acquire (dir / LOCK_FILE, why));
      };
    std::error_code ec;
    return lock (_store, store)
           && (fs::equivalent (store, meta, ec) || lock (_meta, meta));
  }

private:
  file_lock _store;
  file_lock _meta;
};

// The id in the .store-id file of a directory.
read_result
read_id_file (const fs::path &dir, std::string &id)
{
  const read_result r = read_file (dir / STORE_ID_FILE, id);
  while (!id.empty () && (id.back () == '\n' || id.back () == '\r'))
    {
      id.pop_back ();
    }
  return r;
}

// The layout in the file of a store, or nullopt when there is none. Throws
// when it cannot be read or tells no depth.
std::optional<layout>
read_layout (const fs::path &path)
{
  std::string text;
  switch (read_file (path, text))
    {
    case read_result::missing:
      return std::nullopt;
    case read_result::failed:
      throw std::runtime_error ("cannot read " + path.string ());
    case read_result::ok:
      break;
    }
  const std::unique_ptr<BKIni, decltype (&bkDestroy)> ini (bkInit (BK_FNONE),
                                                           &bkDestroy);
  const char *depth = nullptr;
  if (ini && bkParse (ini.get (), text.c_str ()) == BK_OK)
    {
      depth = bkGet (ini.get (), "layout", "depth");
      const char *format = bkGet (ini.get (), "layout", "format");
      if (format != nullptr && std::string_view (format) != "1")
        {
          throw std::runtime_error (path.string () + " has format " + format
                                    + ", which this version of LiteBlob does "
                                      "not know: update LiteBlob");
        }
    }
  const std::optional<int> n
      = depth != nullptr ? parse_depth (depth) : std::nullopt;
  if (!n)
    {
      throw std::runtime_error (path.string ()
                                + " has no valid [layout] depth (0, 1 or 2)");
    }
  const char *plain = bkGet (ini.get (), "layout", "plain_bodies");
  return layout{ *n, plain == nullptr || std::string_view (plain) != "no",
                 true };
}

} // namespace

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Backend
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace liteblob
{

class fs_backend : public sdk::backend
{
public:
  fs_backend (const sdk::host &host, const sdk::config &cfg)
      : _host (host), _store (cfg.store.empty () ? "store" : cfg.store),
        _meta (cfg.meta.empty () ? "meta" : cfg.meta)
  {
    std::optional<int> depth;
    for (const auto &[key, value] : cfg.options)
      {
        if (key == "depth")
          {
            depth = parse_depth (value);
            if (!depth)
              {
                throw std::runtime_error (
                    "option depth must be 0, 1 or 2, not '" + value + "'");
              }
          }
        else if (key == "fsync")
          {
            if (!parse_bool (value, _fsync))
              {
                throw std::runtime_error (
                    "option fsync must be true or false, not '" + value + "'");
              }
          }
        else if (key == "readonly")
          {
            if (!parse_bool (value, _readonly))
              {
                throw std::runtime_error (
                    "option readonly must be true or false, not '" + value
                    + "'");
              }
          }
        else
          {
            throw std::runtime_error (
                "unknown option '" + key
                + "' (fs knows depth, fsync and readonly)");
          }
      }

    _readonly = _readonly || cfg.mode == LB_OPEN_READ;
    const bool adopt = cfg.mode == LB_OPEN_ADOPT;
    if (_readonly || adopt)
      {
        for (const fs::path &dir : { _store, _meta })
          {
            std::error_code ec;
            if (!fs::is_directory (dir, ec) && (adopt || dir == _store))
              {
                throw std::runtime_error (
                    std::string (dir == _store ? "no store directory "
                                               : "no metadata directory ")
                    + dir.string ());
              }
          }
      }

    // Nothing is made or changed in directories that are refused. Whether
    // the two belong together, their store marks tell (see pairing.cpp).
    std::error_code ec;
    if (fs::equivalent (_store, _meta, ec))
      {
        throw std::runtime_error (_store.string () + " and " + _meta.string ()
                                  + " are one directory");
      }
    if (const std::string why = old_meta_dir (_meta); !why.empty ())
      {
        throw std::runtime_error (why);
      }
    if (const fs::path file = swapped_file (_store, _meta); !file.empty ())
      {
        const bool is_meta = file.extension () == ".ini";
        throw std::runtime_error (liteblob::refusal (
            _store.string (), _meta.string (),
            file.string () + " is "
                + (is_meta ? "metadata among the bodies"
                           : "a body among the metadata")
                + ": the two are swapped, or it has to go to its place",
            false));
      }
    _layout = find_layout (depth);
    // Directories are made for a new store, not next to the half of
    // another one (the store is refused then).
    if (!_readonly
        && fs::exists (_store / STORE_ID_FILE, ec)
               == fs::exists (_meta / STORE_ID_FILE, ec))
      {
        fs::create_directories (_store);
        fs::create_directories (_meta);
      }
    std::string why;
    if (!_lock.acquire (_store, _meta, _readonly, why))
      {
        throw std::runtime_error (why);
      }
    // Another process may have made the store before it was locked.
    _layout = find_layout (depth);
    // Nothing goes from two that will be refused.
    std::string store_id;
    std::string meta_id;
    if (!_readonly && read_id_file (_store, store_id) == read_result::ok
        && read_id_file (_meta, meta_id) == read_result::ok
        && liteblob::is_pair (store_id, meta_id))
      {
        remove_stale_temps (_store);
        remove_stale_temps (_meta);
      }

    _host.info ("Filesystem store " + _store.string () + ", metadata "
                + _meta.string () + ", depth " + std::to_string (_layout.depth)
                + (_fsync ? ", fsync" : "")
                + (_readonly ? ", read-only" : ""));
  }

  // The layout of the store: the recorded one, else that of the objects
  // that are there (stored before layouts were recorded), else the one
  // asked for.
  layout
  find_layout (const std::optional<int> &asked) const
  {
    const fs::path file = _store / LAYOUT_FILE;
    std::optional<layout> l = read_layout (file);
    if (!l)
      {
        std::string id;
        if (const read_result r = read_id_file (_store, id);
            r != read_result::missing)
          {
            throw std::runtime_error (
                r == read_result::ok
                    ? "the layout file " + file.string ()
                          + " is missing, so objects may be anywhere; restore "
                            "it ([layout], format=1, depth=N)"
                    : "cannot read the store id in " + _store.string ());
          }
        sample s = find_sample (_store);
        if (s.name.empty ())
          {
            s = find_sample (_meta);
          }
        if (s.name.empty ())
          {
            return { asked.value_or (0), false, false };
          }
        l = layout{ s.level, true, false };
      }
    if (asked && *asked != l->depth)
      {
        throw std::runtime_error (
            "the store " + _store.string () + " has depth "
            + std::to_string (l->depth) + ", not " + std::to_string (*asked)
            + "; it cannot change, but 'liteblob sync' copies the objects to "
              "a new store of another depth");
      }
    return *l;
  }

  // Paths of an object's files.
  fs::path
  body_path (std::string_view id, std::string_view version) const
  {
    return shard (_store, id) / sdk::body_name (id, version);
  }
  fs::path
  meta_path (std::string_view id) const
  {
    return shard (_meta, id) / (std::string (id) + ".ini");
  }
  bool
  fsync () const
  {
    return _fsync;
  }
  const sdk::host &
  host () const
  {
    return _host;
  }

  // Creates a temporary file, and <root>/.tmp when it is not there.
  static bool
  open_temp (out_file &f, const fs::path &path)
  {
    if (f.open (path))
      {
        return true;
      }
    if (errno != ENOENT)
      {
        return false;
      }
    // Another thread may have made it just now, which is no error.
    std::error_code ec;
    fs::create_directory (path.parent_path (), ec);
    return !ec && f.open (path);
  }

  // A new temporary file in <root>/.tmp.
  static fs::path
  temp_path (const fs::path &root, std::string_view id)
  {
    return root / ".tmp"
           / (std::string (id) + "." + random_suffix () + ".tmp");
  }
  const fs::path &
  store_root () const
  {
    return _store;
  }

  // Size and time of a body, and where it is: ok, not_found, or io when
  // that cannot be told.
  status
  find_body (std::string_view id, std::string_view version,
             sdk::stat_info &info, fs::path &where) const
  {
    std::error_code ec;
    where = body_path (id, version);
    switch (stat_sure (_store, where, info.size, info.mtime_ms, ec))
      {
      case presence::here:
        return status::ok;
      case presence::missing:
        return status::not_found;
      case presence::unknown:
        break;
      }
    _host.error ("cannot look at " + where.string () + ": " + ec.message ());
    return status::io;
  }

  // Writes data to a new file at path (synced with the fsync option).
  bool
  write_new (const fs::path &path, bytes data)
  {
    out_file f;
    if (!open_temp (f, path) || !f.write (data.data (), data.size ())
        || (_fsync && !f.sync ()) || !f.close ())
      {
        _host.error ("cannot write " + path.string () + ": "
                     + std::strerror (errno));
        std::error_code ec;
        unlink_file (path, ec);
        return false;
      }
    return true;
  }

  // Syncs a directory after renames in it, with the fsync option, and the
  // ones above it up to the root, which may have been made for the file.
  void
  sync_after_rename (const fs::path &dir)
  {
    for (fs::path at = dir; _fsync; at = at.parent_path ())
      {
        if (!sync_dir (at))
          {
            _host.warn ("cannot sync " + at.string () + ": "
                        + std::strerror (errno));
          }
        if (at == _store || at == _meta || at == at.parent_path ())
          {
            break;
          }
      }
  }

  status open_writer (std::string_view id, std::string_view version,
                      std::unique_ptr<sdk::writer> &out) override;

  status open_reader (std::string_view id, std::string_view version,
                      std::uint64_t offset,
                      std::unique_ptr<sdk::reader> &out) override;

  status
  stat (std::string_view id, std::string_view version,
        sdk::stat_info &out) override
  {
    if (!sdk::is_body (id, version))
      {
        return status::invalid;
      }
    fs::path where;
    return find_body (id, version, out, where);
  }

  status
  remove_body (std::string_view id, std::string_view version) override
  {
    if (!sdk::is_body (id, version))
      {
        return status::invalid;
      }
    if (_readonly)
      {
        return status::unsupported;
      }
    bool removed = false;
    if (!remove_file (body_path (id, version), removed))
      {
        return status::io;
      }
    return removed ? status::ok : status::not_found;
  }

  // The lock keeps other processes out, and the host takes turns within
  // this one: metadata needs no revision.
  bool
  single_writer () const override
  {
    return true;
  }

  status
  read_meta (std::string_view id, std::string &meta,
             std::string &revision) override
  {
    if (!validate_uuid (id))
      {
        return status::invalid;
      }
    revision.clear ();
    const fs::path p = meta_path (id);
    read_result r = read_file (p, meta);
    std::error_code ec;
    if (r == read_result::missing)
      {
        switch (confirm_missing (_meta, p, ec))
          {
          case presence::missing:
            break;
          case presence::here: // Written just now.
            r = read_file (p, meta);
            break;
          case presence::unknown:
            _host.error ("cannot read " + p.string () + ": " + ec.message ());
            return status::io;
          }
      }
    switch (r)
      {
      case read_result::ok:
        return status::ok;
      case read_result::failed:
        _host.error ("cannot read " + p.string ());
        return status::io;
      case read_result::missing:
        break;
      }
    return status::not_found;
  }

  status
  put_meta (std::string_view id, bytes meta, lb_put_mode mode,
            std::string_view) override
  {
    if (!validate_uuid (id))
      {
        return status::invalid;
      }
    if (_readonly)
      {
        return status::unsupported;
      }
    std::error_code ec;
    const bool create = mode == LB_PUT_CREATE;

    const fs::path tmp = temp_path (_meta, id);
    if (!write_new (tmp, meta))
      {
        return status::io;
      }
    const fs::path mp = meta_path (id);
    const move_result r = place_file (tmp, mp, create, ec);
    if (r != move_result::ok)
      {
        if (r == move_result::failed)
          {
            _host.error ("cannot write " + mp.string () + ": "
                         + ec.message ());
          }
        unlink_file (tmp, ec);
        return r == move_result::exists ? status::exists : status::io;
      }
    sync_after_rename (mp.parent_path ());
    return status::ok;
  }

  status
  remove_meta (std::string_view id, std::string_view) override
  {
    if (!validate_uuid (id))
      {
        return status::invalid;
      }
    if (_readonly)
      {
        return status::unsupported;
      }
    bool removed = false;
    if (!remove_file (meta_path (id), removed))
      {
        return status::io;
      }
    return removed ? status::ok : status::not_found;
  }

  status
  list (const std::function<bool (std::string_view)> &fn) override
  {
    bool go_on = true;
    std::set<std::string, std::less<>> seen;
    if (!walk (_meta, go_on,
               [&] (const fs::directory_entry &, const std::string &name)
                 {
                   if (!name.ends_with (".ini"))
                     {
                       return true;
                     }
                   const std::string id = name.substr (0, 36);
                   if (_layout.plain)
                     {
                       seen.insert (id);
                     }
                   return fn (id);
                 }))
      {
        return status::io;
      }
    if (!go_on || !_layout.plain)
      {
        return status::ok;
      }
    // Plain bodies without metadata are objects as well.
    return walk (_store, go_on,
                 [&] (const fs::directory_entry &, const std::string &name)
                   {
                     return name.size () != 36 || seen.contains (name)
                            || fn (name);
                   })
               ? status::ok
               : status::io;
  }

  status
  list_bodies (const body_fn &fn) override
  {
    bool go_on = true;
    bool failed = false;
    // Bodies are judged by their metadata: a file of it that lies where no
    // lookup finds it would condemn the body it names.
    if (!walk (_meta, go_on,
               [] (const fs::directory_entry &, const std::string &)
                 { return true; }))
      {
        return status::io;
      }
    return walk (
               _store, go_on,
               [&] (const fs::directory_entry &entry, const std::string &name)
                 {
                   std::string_view id;
                   std::string_view version;
                   if (!sdk::parse_body_name (name, id, version))
                     {
                       return true;
                     }
                   std::uint64_t size = 0;
                   std::int64_t mtime_ms = 0;
                   std::error_code ec;
                   switch (stat_file (entry.path (), size, mtime_ms, ec))
                     {
                     case presence::here:
                       return fn (id, version, mtime_ms);
                     case presence::missing:
                       return true; // Removed since it was listed.
                     case presence::unknown:
                       break;
                     }
                   _host.error ("cannot look at " + entry.path ().string ()
                                + ": " + ec.message ());
                   failed = true;
                   return false;
                 }) && !failed
               ? status::ok
               : status::io;
  }

  status
  read_store_id (lb_root root, std::string &id) override
  {
    const fs::path &dir = root == LB_ROOT_STORE ? _store : _meta;
    switch (read_id_file (dir, id))
      {
      case read_result::ok:
        return status::ok;
      case read_result::missing:
        return status::not_found;
      case read_result::failed:
        break;
      }
    _host.error ("cannot read " + (dir / STORE_ID_FILE).string ());
    return status::io;
  }

  status
  write_store_id (lb_root root, std::string_view id, lb_put_mode mode) override
  {
    if (_readonly)
      {
        return status::unsupported;
      }
    // This makes a store of the directory, or adopts one: from here on its
    // layout is recorded.
    if (root == LB_ROOT_STORE && !_layout.recorded && !write_layout ())
      {
        return status::io;
      }
    const fs::path &dir = root == LB_ROOT_STORE ? _store : _meta;
    const fs::path target = dir / STORE_ID_FILE;
    const fs::path tmp = temp_path (dir, "store-id");
    const std::string line = std::string (id) + "\n";
    if (!write_new (tmp, std::as_bytes (std::span (line))))
      {
        return status::io;
      }
    std::error_code ec;
    const move_result r = place_file (tmp, target, mode == LB_PUT_CREATE, ec);
    if (r == move_result::ok)
      {
        sync_after_rename (dir);
        return status::ok;
      }
    if (r == move_result::failed)
      {
        _host.error ("cannot write " + target.string () + ": "
                     + ec.message ());
      }
    unlink_file (tmp, ec);
    return r == move_result::exists ? status::exists : status::io;
  }

private:
  fs::path
  shard (const fs::path &root, std::string_view id) const
  {
    return shard_dir (root, id, _layout.depth);
  }

  bool
  write_layout ()
  {
    const std::string text
        = "[layout]\nformat = 1\ndepth = " + std::to_string (_layout.depth)
          + "\n" + (_layout.plain ? "" : "plain_bodies = no\n");
    const fs::path target = _store / LAYOUT_FILE;
    const fs::path tmp = temp_path (_store, "layout");
    if (!write_new (tmp, std::as_bytes (std::span (text))))
      {
        return false;
      }
    std::error_code ec;
    if (place_file (tmp, target, false, ec) != move_result::ok)
      {
        _host.error ("cannot write " + target.string () + ": "
                     + ec.message ());
        unlink_file (tmp, ec);
        return false;
      }
    _layout.recorded = true;
    return true;
  }

  // Removes a file that may not be there; removed is set when it was.
  bool
  remove_file (const fs::path &path, bool &removed)
  {
    std::error_code ec;
    removed = unlink_file (path, ec) || removed;
    if (ec)
      {
        _host.error ("cannot delete " + path.string () + ": " + ec.message ());
        return false;
      }
    return true;
  }

  // Calls fn (entry, name) with every body and metadata file under root
  // until it returns false, which clears go_on. False when a directory
  // cannot be read, or a file lies where no lookup would find it: an
  // incomplete listing must not pass for a complete one.
  template <class Fn>
  bool
  walk (const fs::path &root, bool &go_on, const Fn &fn)
  {
    std::string why;
    const auto checked
        = [&] (const fs::directory_entry &entry, const std::string &name)
      {
        // Metadata among the bodies, or the other way.
        const bool is_meta = name.ends_with (".ini");
        if (is_meta != (&root == &_meta))
          {
            why = entry.path ().string () + " does not belong there: its "
                  + "place is under " + (is_meta ? _meta : _store).string ();
            return false;
          }
        return fn (entry, name);
      };
    if (!walk_dir (root, "", checked, go_on, why) || !why.empty ())
      {
        _host.error ("cannot list " + root.string () + ": " + why);
        return false;
      }
    return true;
  }

  // digits are those of the shard directories down to dir, two for each.
  template <class Fn>
  bool
  walk_dir (const fs::path &dir, const std::string &digits, const Fn &fn,
            bool &go_on, std::string &why) const
  {
    const auto level = static_cast<int> (digits.size () / 2);
    std::error_code ec;
    const auto failed = [&] (const fs::path &where)
      {
        why = where.string () + ": " + ec.message ();
        return false;
      };
    fs::directory_iterator it (dir, ec);
    for (const fs::directory_iterator end; !ec && go_on && it != end;
         it.increment (ec))
      {
        // The type usually comes with the directory entry; status() would
        // ask the file system about every single file.
        const std::string name = it->path ().filename ().string ();
        bool directory = false;
        bool regular = false;
        patiently (ec,
                   [&]
                     {
                       directory = it->is_directory (ec);
                       regular = !ec && !directory && it->is_regular_file (ec);
                     });
        const bool object = is_object_file (name);
        const bool shard = level < MAX_DEPTH && is_shard_name (name);
        if (!directory && !regular
            && (!ec || ec == std::errc::no_such_file_or_directory))
          {
            // Removed since the directory was read, or a link to nowhere,
            // which may hide a shard or a file: an offline volume, perhaps.
            std::error_code lec;
            if ((shard || object)
                && fs::is_symlink (fs::symlink_status (it->path (), lec)))
              {
                ec = std::make_error_code (
                    std::errc::no_such_file_or_directory);
                return failed (it->path ());
              }
            if (ec)
              {
                ec.clear ();
                continue;
              }
          }
        if (ec)
          {
            return failed (it->path ());
          }
        if (shard && !directory && level < _layout.depth)
          {
            // A file in the place of a shard: what belongs there is not
            // listed.
            ec = std::make_error_code (std::errc::not_a_directory);
            return failed (it->path ());
          }
        if (directory)
          {
            // Below the depth of the store as well, where nothing belongs.
            if (shard ? !walk_dir (it->path (), digits + name, fn, go_on, why)
                      : !holds_no_objects (*it, why))
              {
                return false;
              }
            continue;
          }
        if (!object || !regular)
          {
            continue;
          }
        if (level != _layout.depth
            || name.compare (36 - digits.size (), digits.size (), digits) != 0)
          {
            why = it->path ().string () + " does not belong there in a store "
                  + "of depth " + std::to_string (_layout.depth)
                  + ": its place is under "
                  + shard_dir (root_of (dir, level), name, _layout.depth)
                        .string ();
            return false;
          }
        go_on = fn (*it, name);
      }
    return ec ? failed (dir) : true;
  }

  // Whether a directory where no lookup goes holds no file of an object: it
  // would pass for missing. Links are not followed.
  bool
  holds_no_objects (const fs::directory_entry &dir, std::string &why) const
  {
    std::error_code ec;
    if (dir.is_symlink (ec)
        || is_foreign_dir (dir.path ().filename ().string ())
        || fs::equivalent (dir.path (), _store, ec)
        || fs::equivalent (dir.path (), _meta, ec))
      {
        return true;
      }
    ec.clear ();
    fs::directory_iterator it (dir.path (), ec);
    for (const fs::directory_iterator end; !ec && it != end; it.increment (ec))
      {
        const std::string name = it->path ().filename ().string ();
        std::error_code tec;
        if (it->is_directory (tec))
          {
            if (!holds_no_objects (*it, why))
              {
                return false;
              }
          }
        else if (is_object_file (name))
          {
            why = it->path ().string ()
                  + " belongs to an object, but its folder is not part of the "
                    "store: move it to its place in a store of depth "
                  + std::to_string (_layout.depth) + ", or out of the store";
            return false;
          }
      }
    if (ec && ec != std::errc::no_such_file_or_directory)
      {
        why = dir.path ().string () + ": " + ec.message ();
        return false;
      }
    return true;
  }

  // The directory that many levels above dir.
  static fs::path
  root_of (fs::path dir, int levels)
  {
    for (; levels > 0; --levels)
      {
        dir = dir.parent_path ();
      }
    return dir;
  }

  // Whether temp_path() makes such names: <what>.<16 hex digits>.tmp, with
  // the id of an object, store-id or, among the bodies, layout.
  static bool
  is_temp_name (std::string_view name, bool in_store)
  {
    if (name.size () <= 21)
      {
        return false;
      }
    const std::string_view what = name.substr (0, name.size () - 21);
    return (validate_uuid (what) || what == "store-id"
            || (in_store && what == "layout"))
           && name.ends_with (".tmp") && name[what.size ()] == '.'
           && name.substr (name.size () - 20, 16)
                      .find_first_not_of ("0123456789abcdef")
                  == std::string_view::npos;
  }

  // What uploads and other writes of a crashed process left behind; other
  // files, folders and links are not ours to remove.
  void
  remove_stale_temps (const fs::path &root)
  {
    std::error_code ec;
    const auto now = fs::file_time_type::clock::now ();
    for (fs::directory_iterator it (root / ".tmp", ec), end; !ec && it != end;
         it.increment (ec))
      {
        std::error_code tec;
        if (is_temp_name (it->path ().filename ().string (), root == _store)
            && fs::is_regular_file (it->symlink_status (tec))
            && now - it->last_write_time (tec) > STALE_TEMP && !tec)
          {
            unlink_file (it->path (), tec);
          }
      }
  }

  sdk::host _host;
  fs::path _store;
  fs::path _meta;
  bool _fsync = false;
  bool _readonly = false;
  layout _layout;
  store_lock _lock;
};

/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 * Definitions - Writer and reader
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

namespace
{

class fs_writer : public sdk::writer
{
public:
  fs_writer (fs_backend &b, std::string id, fs::path target)
      : _b (b), _id (std::move (id)), _target (std::move (target))
  {
  }

  ~fs_writer () override
  {
    if (!_tmp.empty ())
      {
        _file.close ();
        std::error_code ec;
        unlink_file (_tmp, ec);
      }
  }

  bool
  open ()
  {
    _tmp = fs_backend::temp_path (_b.store_root (), _id);
    if (!fs_backend::open_temp (_file, _tmp))
      {
        _b.host ().error ("cannot create " + _tmp.string () + ": "
                          + std::strerror (errno));
        _tmp.clear ();
        return false;
      }
    return true;
  }

  status
  write (bytes data) override
  {
    if (!_file.write (data.data (), data.size ()))
      {
        _b.host ().error ("cannot write " + _tmp.string () + ": "
                          + std::strerror (errno));
        return status::io;
      }
    return status::ok;
  }

  status
  commit () override
  {
    if ((_b.fsync () && !_file.sync ()) || !_file.close ())
      {
        _b.host ().error ("cannot finish " + _tmp.string () + ": "
                          + std::strerror (errno));
        return status::io;
      }
    std::error_code ec;
    if (place_file (_tmp, _target, false, ec) != move_result::ok)
      {
        _b.host ().error ("cannot write " + _target.string () + ": "
                          + ec.message ());
        return status::io;
      }
    _tmp.clear ();
    _b.sync_after_rename (_target.parent_path ());
    return status::ok;
  }

private:
  fs_backend &_b;
  std::string _id;
  fs::path _target;
  fs::path _tmp;
  out_file _file;
};

class fs_reader : public sdk::reader
{
public:
  bool
  open (const fs::path &path, std::uint64_t offset)
  {
    std::error_code ec;
    return _in.open (path, ec) && (offset == 0 || _in.seek (offset));
  }

  status
  read (sdk::mutable_bytes buffer, std::size_t &size) override
  {
    return _in.read (buffer.data (), buffer.size (), size) ? status::ok
                                                           : status::io;
  }

private:
  in_file _in;
};

} // namespace

status
fs_backend::open_writer (std::string_view id, std::string_view version,
                         std::unique_ptr<sdk::writer> &out)
{
  if (!sdk::is_body (id, version))
    {
      return status::invalid;
    }
  if (_readonly)
    {
      return status::unsupported;
    }
  auto w = std::make_unique<fs_writer> (*this, std::string (id),
                                        body_path (id, version));
  if (!w->open ())
    {
      return status::io;
    }
  out = std::move (w);
  return status::ok;
}

status
fs_backend::open_reader (std::string_view id, std::string_view version,
                         std::uint64_t offset,
                         std::unique_ptr<sdk::reader> &out)
{
  if (!sdk::is_body (id, version))
    {
      return status::invalid;
    }
  sdk::stat_info info;
  fs::path body;
  if (const status s = find_body (id, version, info, body); s != status::ok)
    {
      return s;
    }
  auto r = std::make_unique<fs_reader> ();
  if (!r->open (body, offset))
    {
      return status::io;
    }
  out = std::move (r);
  return status::ok;
}

} // namespace liteblob

LITEBLOB_PLUGIN_BUILTIN (liteblob::fs_backend, liteblob_fs_plugin_entry, "fs",
                         LB_VERSION)
