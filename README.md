<p align="center">
  <img src="img/logo.svg" width="160" alt="LiteBlob logo">
</p>

# LiteBlob

[![Version](https://img.shields.io/badge/version-2.1.1-blue.svg)](https://github.com/partoska/liteblob/releases/tag/v2.1.1)
[![License](https://img.shields.io/badge/license-AGPL--3.0%20%2B%20plugin%20exception-green.svg)](#license)
[![Build](https://github.com/partoska/liteblob/actions/workflows/build.yml/badge.svg)](https://github.com/partoska/liteblob/actions/workflows/build.yml)
[![npm](https://img.shields.io/npm/v/@partoska/liteblob.svg)](https://www.npmjs.com/package/@partoska/liteblob)
[![Container](https://img.shields.io/badge/container-ghcr.io-blue.svg)](https://github.com/partoska/liteblob/pkgs/container/liteblob)

Simple, streaming object storage: files under UUIDs, with tags, over a tiny
HTTP API. One small binary, no database, in C++20.

- **liteblob** runs the server and talks to it: `put`, `get`, `tag`, `ls`,
  `rm`, plus `sync` between servers and directories, and a benchmark.
- **libliteblob** embeds the same streaming store, HTTP server and client in
  C++ programs, takes storage backends as plugins and never prints to stdout
  or stderr.

## Give stdout a URL

[Install it](#installation) and start a server in an empty directory. It
keeps objects of up to 64 MiB in `./store` and `./meta` here, and answers on
this machine only:

```bash
brew install partoska/tap/liteblob
liteblob serve --limit 64M
```

Run 42 has failed. In a second terminal, give its log a URL and fetch only the
line that matters, which starts after the 10 bytes of the first one:

```bash
url=$(printf 'PASS cart\nFAIL checkout\n' |
  liteblob put - --print-url -t run=42 -t kind=log)
echo "$url"
curl -r 10- "$url"
```

```
http://127.0.0.1:8081/0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1
FAIL checkout
```

Then store the report next to it. `ls` finds both by their run, with size, time,
type and tags, and the last line gets the report by nothing but its tags:

```bash
echo '{"failed":["checkout"]}' |
  liteblob put - --type application/json -t run=42 -t kind=report
liteblob ls -l -t run=42
liteblob get "$(liteblob ls -t run=42 -t kind=report -n 1)"
```

In a project of yours, it takes one line behind the tests. With `pipefail`, a
failing test still fails the whole line:

```console
$ set -o pipefail
$ make test 2>&1 | liteblob put - --print-url -t kind=log
http://127.0.0.1:8081/0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1
```

Without `--limit`, objects may have up to 1 MiB.

## Features

- Five verbs on UUIDs: `POST /` creates, `GET`, `PUT`, `PATCH` and `DELETE
  /<uuid>` read, replace, retag and remove; plus `HEAD`, byte ranges, ETags,
  conditional requests and JSON listings with paging and tag filters.
- Streaming end to end: a 1 GiB upload or download uses a few buffers of
  memory, and moves at about 0.8 GB/s up and 2 GB/s down per connection on a
  laptop ([Performance](#performance)).
- Tags as `x-tag-<name>: <value>` headers, stored with size, content type,
  timestamps and a SHA-256 computed while the body streams in.
- New ids are UUIDv7: time-ordered, so listings come oldest first.
- Safe writes, whatever the storage: a write stores a new body next to the
  old one, and a single step publishes it together with its metadata. A
  reader always gets one complete version, the previous one until then. That
  step is as good as the storage: a rename for files, one request for S3 and
  WebDAV. A few WebDAV servers cannot replace a file in one go; the plugin
  warns about them. When a remote storage does not confirm it, the write may have
  happened although it reports an error: look at the current version before
  trying again.
- Safe serving: `nosniff`, a sandboxing `Content-Security-Policy`, and HTML,
  SVG and scripts as downloads; optional bearer token.
- A filesystem backend built in, with plain files you can look at; other
  backends as plugins behind a stable C ABI with a header-only C++ SDK and a
  conformance test kit.
- Settings as options, `LITEBLOB_*` variables or an INI file; exit codes for
  scripts.

## Supported Platforms

| OS      | Architectures                                                |
| ------- | ------------------------------------------------------------ |
| macOS   | Universal (Intel & Apple Silicon), macOS 13.3+               |
| Linux   | amd64, arm64, armhf (ARMv6+); glibc 2.39+ for the binaries   |
| Windows | amd64, arm64                                                 |

On Windows, names beyond the code page of the system, such as `žluť 日本`, need
Windows 10 version 1903 or later.

## Installation

### Homebrew (macOS, Linux amd64/arm64)

```bash
brew install partoska/tap/liteblob
```

To keep a server running: `brew services start liteblob`.

### APT (Debian 13+, Ubuntu 24.04+, amd64/arm64/armhf)

```bash
curl -fsSL https://partoska.github.io/apt/setup.sh | sudo sh
sudo apt install liteblob
# Optional: the S3 and WebDAV storage plugins
sudo apt install liteblob-s3 liteblob-webdav
```

### Scoop (Windows)

```powershell
scoop bucket add partoska https://github.com/partoska/scoop-bucket
scoop install partoska/liteblob
```

### npm (macOS, Linux amd64/arm64, Windows)

```bash
npm install -g @partoska/liteblob
```

To try it without installing: `npx @partoska/liteblob serve`.

### Container (amd64, arm64)

```bash
docker run -d -p 127.0.0.1:8081:8081 -v liteblob:/data \
  -e LITEBLOB_TOKEN=change-me ghcr.io/partoska/liteblob
```

This serves only this machine; with `-p 8081:8081` others reach it, too, so
choose a real token then and put a TLS proxy in front. The image keeps
objects in the `/data` volume and runs as an unprivileged user. Settings are `LITEBLOB_*` variables or
arguments (`... ghcr.io/partoska/liteblob --limit 64M`). The commands need the same
token: `LITEBLOB_TOKEN=change-me liteblob ls`.

The image comes with the S3 and WebDAV [plugins](#plugins). Always set
`LITEBLOB_STORE` and `LITEBLOB_META` with them, because the image presets
both to folders in `/data`. A variable without a value, like `S3_SECRET_KEY`
here, is taken from your environment:

```bash
docker run -d -p 127.0.0.1:8081:8081 -e LITEBLOB_TOKEN=change-me \
  -e LITEBLOB_PLUGIN=s3 -e S3_REGION=eu-central-1 \
  -e S3_ACCESS_KEY -e S3_SECRET_KEY \
  -e LITEBLOB_STORE=photos/store -e LITEBLOB_META=photos/meta \
  ghcr.io/partoska/liteblob
docker run -d -p 127.0.0.1:8081:8081 -e LITEBLOB_TOKEN=change-me \
  -e LITEBLOB_PLUGIN=webdav -e WEBDAV_URL=https://dav.example.com/blobs \
  -e WEBDAV_USERNAME -e WEBDAV_PASSWORD \
  -e LITEBLOB_STORE=store -e LITEBLOB_META=meta \
  ghcr.io/partoska/liteblob
```

### Packages and binaries

Every [GitHub release](https://github.com/partoska/liteblob/releases) ships a
macOS `.pkg` installer, Linux `.deb` (amd64, arm64, armhf) and `.rpm` (amd64,
arm64) packages, Windows `_setup.exe` (amd64, arm64) and `.msi` (amd64)
installers, `.tar.gz` and `.zip` archives, bare binaries, and a `SHA256SUMS`
file. The packages also hold `libliteblob` with its headers, pkg-config file
and CMake package.

```bash
sudo apt install ./liteblob_<version>_linux_amd64.deb
# Raspberry Pi with 32-bit Raspberry Pi OS (every model, Pi Zero included)
sudo apt install ./liteblob_<version>_linux_armhf.deb
```

### Build from source

Prerequisites: CMake 3.20+, a C++20 compiler (GCC 13+, Clang 17+, Xcode 16+,
MSVC 2022) and Boost 1.81+ (headers only: Beast and Asio): `brew install cmake
boost` on macOS, `sudo apt install cmake g++ libboost-dev` on Debian and
Ubuntu.

```bash
git clone https://github.com/partoska/liteblob && cd liteblob
./build.sh
sudo ./install.sh
```

## Usage

```
liteblob <command> [options] [arguments]
```

| Command | Does |
|---|---|
| `serve` | Runs the server (also what `liteblob` does without a command) |
| `put` | Uploads a file (`-` for stdin) and prints its id |
| `get` | Downloads an object to stdout or a file |
| `head` | Shows an object's metadata |
| `tag` | Sets tags (`name=value`) and removes them (`name=`); others stay |
| `rm` | Removes objects |
| `ls` | Lists objects, oldest first |
| `info` | Shows the server's version, plugin and limits |
| `sync` | Copies new and changed objects between stores and servers |
| `gc` | Removes bodies that interrupted writes left behind |
| `adopt` | Marks a store and its metadata as [belonging together](#keeping-store-and-metadata-together), e.g. after a restore |
| `bench` | Measures a server: uploads, downloads, HEADs and removals |

`liteblob <command> --help` shows every option with its default and
variable. Exit codes: `0` ok, `1` error, `2` usage, `3` not found, `4` exists
or changed.

### Server

```bash
liteblob serve --store ./data/store --meta ./data/meta --limit 1G
```

This keeps files in the built-in filesystem store. Other storage needs a
[plugin](#plugins), which is installed separately:

```bash
liteblob serve --plugin webdav -o url=https://dav.example.com/blobs
```

The server answers on this machine only. To serve others, set a token, and
put a TLS proxy in front, as the server and the client commands speak plain
HTTP. `0.0.0.0` stands for every interface:

```bash
LITEBLOB_TOKEN=change-me liteblob serve --address 0.0.0.0
LITEBLOB_TOKEN=change-me liteblob ls --url http://blobs.internal:8081
```

| Option | Default | Description |
|---|---|---|
| `-c`, `--config` | | INI file with settings (below) |
| `--plugin` | `fs` | Built-in `fs`, a plugin name (`webdav` loads `libwebdav-liteblob.so`, see [Plugins](#plugins)) or a library path |
| `--plugin-path` | | Directories to look for plugins in first, separated by `:` (`;` on Windows) |
| `-o`, `--option` | | Plugin option `key=value`, repeatable; fs knows `depth=0\|1\|2` (levels of [shard folders](#storage-layout), chosen when a store is created), `fsync=true` and `readonly=true` |
| `--store` | `store` | Object storage (a directory for `fs`) |
| `--meta` | `meta` | Metadata storage (a directory for `fs`) |
| `--address` | `127.0.0.1` | Listen address |
| `-p`, `--port` | `8081` | Listen port (0: any free port) |
| `--limit` | `1M` | Largest object |
| `--buffer` | `256K` | Streaming buffers of each request (two, no larger than the object); larger moves big objects faster |
| `--network-threads` | `2` | Threads that serve connections |
| `--storage-threads` | `4` | Threads that run storage calls, so slow storage never holds up connections (0: the network threads) |
| `--token` | | Require `Authorization: Bearer <token>` on everything but `/_/health` |
| `--content-type` | `store` | Uploaded `Content-Type`: `off`, `store`, or `sniff` (guess from the first bytes when missing) |
| `--attachment-types` | HTML, SVG, XML, scripts | Media types served with `Content-Disposition: attachment` |
| `--cache` | `16M` | Read cache for small objects (0 turns it off) |
| `--checksum` | `sha256` | Checksum stored with each object: `sha256` or `none` |
| `--tags-max`, `--tag-name-max`, `--tag-value-max` | `32`, `64`, `64` | Tag limits, at most the build-time values |

Sizes are bytes or take a binary unit: `64K`, `64M`, `1G`. Options alone
(`liteblob --store ./data/store --port 8081`) run the server.

### Settings

Every setting is an option, a `LITEBLOB_<OPTION>` variable (`LITEBLOB_PORT`,
`LITEBLOB_CONTENT_TYPE`, ...), or a key in the `[liteblob]` section of the
config file given with `--config` or `LITEBLOB_CONFIG`. Options win over variables, variables over
the file. Give the token as a variable: options show in `ps`.

```ini
# liteblob.ini
[liteblob]
address = 127.0.0.1
port = 8081
store = /data/store
meta = /data/meta
limit = 64M
content-type = sniff

[plugin.fs]
fsync = true
```

The client commands read the same settings: without `--url` they reach the
server at the configured `address` and `port` on this machine, and
`LITEBLOB_TOKEN` serves the server and the clients alike.

### Client commands

| Example | What it does |
|---|---|
| `liteblob put photo.jpg -t kind=photo` | Stores a file and prints the new id |
| `make test 2>&1 \| liteblob put - --print-url` | Stores what comes from stdin and prints the URL |
| `tar cz src \| liteblob put - -t kind=backup` | The same, streamed, up to the server's `--limit` |
| `liteblob put --id <uuid> --create notes.txt` | Exits with `4` if the object exists |
| `liteblob get <uuid> -o photo.jpg` | Writes the file whole or not at all |
| `liteblob get <uuid> -O` | The same under its stored filename, here; exits with `4` if that file exists |
| `liteblob head <uuid>` | Shows the metadata (`--json`) |
| `liteblob tag <uuid> album=summer draft=` | Sets `album`, removes `draft` |
| `liteblob ls -l -t album=summer` | Lists by tag (`--json`: one object per line) |
| `liteblob rm <uuid>...` | Removes objects |
| `liteblob info` | Shows the server's version, plugin and limits |

`put` stores the name of the file, without its path. `--filename` gives another
one, or one for stdin, and `--filename ""` stores none.

They talk to `--url` (`LITEBLOB_URL`, default `http://127.0.0.1:8081`). The
type of an upload comes from `--type`, or else from the file extension; for
stdin, from the first bytes: text (UTF-8), images, archives and other common
formats, but never HTML or scripts. JSON, CSV and other text formats count as
plain text there, so name those with `--type`. Standard input is sent as it
arrives, and may pause for up to 5 minutes. The URL that `--print-url`
prints is the one the client used, without the token.

### Moving data

```bash
liteblob sync ./data http://new-host:8081 --dry-run
liteblob sync http://old:8081 s3.ini --delete
```

Each side is a server's URL, a data directory with `store/` and `meta/`, or a
config file, for any plugin.

`sync` copies objects that are missing or differ (size, type, filename,
checksum), updates tags that differ, keeps ids, and streams bodies through; run
it again to resume. When the source has a SHA-256, sync checks it before publishing
the copy, so a damaged body never replaces a good one; without checksums
(`--checksum none`) only the size is checked. An object without a checksum on
both sides is copied when its size, type or tags differ or the source is
newer, and counts as unchanged otherwise, whatever its bytes. Sources, and destinations in a
dry run, are only read: nothing is created, marked or cleaned up in them.

Every object is looked at on both sides, not only its metadata: whether its
body is there, with the right size. One that is damaged in the destination is
copied again; one that is damaged in the source is reported, and the sync
exits with `1`. A storage that cannot answer, or a directory it may not look
into, stops the sync before it changes anything, and so does an object stored
by a newer LiteBlob in a format this one does not read: update LiteBlob on
that side first. Bodies that count as unchanged are not read: sync compares the
checksums stored when they were written, so it does not notice a disk that
returns other bytes of the same number. A storage that does not tell the sizes
of its bodies is the exception: each body there is read to measure it, which
for a remote one means transferring it. A dry run to a destination that cannot
be looked at fails, instead of planning a copy of everything.

What sync changes in the destination is what it has listed there: an object
that somebody else writes or repairs meanwhile stays as it is, is reported,
and the next run looks at it anew.

`--delete` removes objects only after the whole source was listed, nothing
failed, and the source confirmed for each of them that it is gone. Right
before the first one, the source, a server too, has to confirm that it is
still [the store it was](#keeping-store-and-metadata-together), with every
file in its place. Otherwise nothing is deleted: its volume may not be
mounted, or some of its metadata may be missing. Run `liteblob adopt` on a
source without marks first, when it is right; a server that cannot confirm it
has to be updated.

A data directory takes objects of any size; a config file applies its
`limit`.

An fs store belongs to one process at a time (`store/.lock`): sync a store
that a server is using through the server's URL, and stop the server before
`gc`. HTTPS is not built in: put a TLS proxy in front of the server and give
the tools plain `http://` URLs behind it.

### Cleaning up

```bash
liteblob gc --config liteblob.ini --dry-run
liteblob gc --config liteblob.ini
```

The first only shows what is left over, the second removes it.

A write that a crash interrupts can leave a body that no object uses. It is
never served and only takes space, so run `gc` now and then, or after a crash.
It works on the storage itself, with any plugin, and leaves bodies younger
than `--min-age` (24 hours) alone, since a server may be about to publish
them; use a smaller age only while nothing else writes to the store. A server
keeps an fs store locked, so stop it first; with S3 or WebDAV it can keep
running. It never
removes a body of a damaged object: one whose metadata is unreadable, or
names a body that is missing or of another size (as after restoring an
incomplete backup), nor one of an object stored by a newer LiteBlob. When it
comes across any, it exits with `1`.

`gc` is not a check of the store: it removes bodies without metadata and
nothing else, does not compare checksums, and does not look for metadata
that got lost. It has to know that the two locations belong together, so
where a plugin keeps no [marks](#keeping-store-and-metadata-together) it only
lists what it would remove.

### Backups

`liteblob sync` to a second place makes a backup of a store in use. When you
copy or restore the files of an fs store yourself, stop the server and always
take both directories, store and meta, from the same time. LiteBlob notices
much of what a mixed pair would break: it does not open two directories that
are not marked as one store, and never deletes anything because of metadata
that names a body it cannot find. But no program can tell that metadata is missing
from a directory that looks complete, so look at `gc --dry-run` before `gc`
after a restore.

### Keeping store and metadata together

Bodies next to the metadata of another store would all look unused. So the
two locations of a store carry the same random id and what each is for
(`.store-id`), and LiteBlob refuses to open, sync or clean up two that
do not belong together: of two stores, swapped, one given twice, or a
new store next to the metadata of another one. Empty locations are marked
when a store first opens them; two that hold objects but no marks are opened
only to be read, and bodies whose marking was interrupted only with the
metadata that was marked with them. Every store needs a `--store` and a `--meta` of its own.
When the two do belong together, for example after one of them was restored
from a backup or when the objects were stored without marks, say so once, and
see which bodies would then be unused:

```bash
liteblob adopt --store /data/store --meta /data/meta
liteblob gc --store /data/store --meta /data/meta --dry-run
```

The two then get a new id, so a former half, such as the metadata directory
that was replaced, does not open with them any more. When their ids match,
because the restored directory is a complete copy, `adopt` changes nothing,
and the former directory still opens, too: delete it, or delete `.store-id`
from the restored one and then run `adopt`.

## HTTP API

| Request | Answer |
|---|---|
| `POST /` | `201 Created`, `Location: /<uuid>`, `ETag`, `Repr-Digest`; new ids are UUIDv7 |
| `PUT /<uuid>` | `201 Created`, or `204 No Content` when it replaced an object (`200` with its metadata for `Accept: application/json`); sets body, type, filename and tags |
| `GET /<uuid>` | The object, streamed, with `Content-Type`, `ETag`, `Repr-Digest`, `Last-Modified`, `x-tag-*` and, with a filename, `Content-Disposition` |
| `HEAD /<uuid>` | The same headers, no body |
| `PATCH /<uuid>` | `204`, or `200` with the metadata as for `PUT`; `x-tag-k: v` sets a tag, an empty `x-tag-k:` removes it, other tags stay |
| `DELETE /<uuid>` | `204 No Content`, or `404` |
| `GET /` | Ids as `text/plain`, one per line; `Accept: application/json` (or `?format=json`) lists metadata. `?limit=`, `?after=<id>`, `?tag.<name>=<value>`; the next page is in the `Link` header |
| `GET /?format=json&check=body` | The same after looking at every body: objects whose metadata is unreadable, or whose body is missing or of another size, are listed by id in `"damaged":[…]` instead |
| `GET /_/health` | `{"status":"ok"}`, never needs the token |
| `GET /_/info` | Version, plugin, limits, checksum, cache size |
| `GET /_/check` | `{"complete":true}` when the store is still the one that was opened and every file is in its place, else an error; lists all bodies |

```bash
base=http://127.0.0.1:8081
object=$(curl -fsS -o /dev/null -w '%header{location}' -H 'x-tag-kind: photo' \
  -H 'Content-Type: image/jpeg' --data-binary @photo.jpg "$base/")
curl -fsS -o downloaded.jpg "$base${object:?not stored}"
curl -fsS -r 0-1023 -o start.bin "$base${object:?}"
curl -fsS -X PATCH -H 'x-tag-album: summer' -H 'x-tag-kind;' "$base${object:?}"
curl -fsS "$base/?format=json&tag.album=summer"
```

`object` is the path from the `Location` header, `/<uuid>`; the shell stops
when the upload gave none. `start.bin` gets the first KiB, and the `PATCH` sets
one tag and removes another. `%header{location}` needs curl 7.84; an earlier
one shows the `Location` with `-i`.

- **Tags** are `x-tag-<name>: <value>` headers. Names and values use
  `[A-Za-z0-9_-]`, up to 64 characters each and 32 tags per object
  (build-time `LB_TAG_NAME_MAX`, `LB_TAG_VALUE_MAX`, `LB_TAGS_MAX`; the
  `--tag*-max` options lower them). Names ignore case, like header names:
  they are stored lowercase, and `Album` and `album` are one tag. Values
  keep their case.
- **Filenames** come with a `POST` or `PUT` as
  `Content-Disposition: attachment; filename="report.pdf"`, or
  `filename*=UTF-8''r%C3%A9sum%C3%A9.pdf` for any other characters, and go back
  the same way. Only the name is kept, up to 255 bytes, without a path. The
  server alone chooses between `inline` and `attachment`, and a `PUT` without a
  name removes it.
- **ETags** change with every write of an object, body or tags: a version
  of 16 hex digits in quotes. `If-None-Match` and `If-Modified-Since` give
  `304`; `If-Match` on `PUT`, `PATCH` and `DELETE` gives `412` when the
  object changed meanwhile, and `If-None-Match: *` makes `PUT` create-only.
  `PUT` with `If-Match: "damaged"` replaces an object only while it is
  damaged, so a repair never overwrites another one.
- **Digests**: `Repr-Digest: sha-256=:<base64>:` carries the body's SHA-256
  (RFC 9530). Send `Content-Digest` with a `PUT` or `POST` and the server
  stores the body only when it has that SHA-256 (`400` otherwise).
- **Ranges**: one `Range: bytes=…` range gives `206`, an unsatisfiable one
  `416`. To continue a download, send the `ETag` of its first part as
  `If-Range`: when the object has changed, the whole new one is sent. A date
  in `If-Range` always gives the whole object, since two versions can have
  the same one.
- **Uploads** may use `Content-Length` or chunked encoding and
  `Expect: 100-continue`. `POST` answers with the object's metadata as JSON
  when asked with `Accept: application/json`.
- **Safety**: objects are served with `X-Content-Type-Options: nosniff` and a
  sandboxing `Content-Security-Policy`; HTML, SVG, XML and scripts download
  instead of rendering. curl's default `application/x-www-form-urlencoded`
  counts as no type.
- **Errors** are `application/problem+json` (RFC 9457), e.g.
  `{"type":"about:blank","title":"Not Found","status":404,"detail":"no object …"}`.
  Bad input is `400`, objects over `--limit` `413`, a missing token `401`.

### Storage layout

The filesystem backend keeps two files per object:

```
store/<uuid>.<version>            a body; it never changes
meta/<uuid>.ini                   [meta] size, content_type, filename, created,
                                  modified, sha256, version, body; [tags]
store/.liteblob                   [layout] depth: levels of shard folders
store/.store-id, meta/.store-id   <id>-store and <id>-meta: two halves of one
                                  store
store/.lock, meta/.lock           held by the process using the store
store/.tmp/, meta/.tmp/           writes in progress
```

The metadata names the body in use (`body=<version>`), and an object exists
when its metadata does. Replacing an object writes a new body, then renames
new metadata over the old, then deletes the old body. Versions are internal:
the object's URL is always `/<uuid>`.

For very many objects, on file systems that are slow with large directories,
`-o depth=1` or `-o depth=2` spreads the files over shard folders named after
the last hex digits of the id: `store/3f/a1/<uuid>.<version>`. The depth is
chosen when a store is created and recorded in `store/.liteblob`; after that
it needs no option and cannot change. For another depth, copy the objects to a
new store:

```ini
# new.ini
[liteblob]
store = new/store
meta = new/meta
limit = 100G

[plugin.fs]
depth = 2
```

```bash
liteblob sync ./data new.ini
```

The `limit` has to fit the largest object. The copy takes as much space again,
and its objects have new ETags. When a server still writes to the old store,
sync from its URL first; then stop the writes and sync once more with
`--delete` (try it with `--dry-run`), or objects removed meanwhile are back.

With `-o fsync=true` every write reaches the disk before it is confirmed,
which costs speed. There are limits: when only the last part fails, telling
the disk about the new name in its folder, the server warns and goes on (on
Windows that part does not exist), and removals are not synced. After a power
failure such an object may be back in an earlier state, or unreadable.

A file of an object in a folder where the depth does not put it, or in one
that is no part of the store, stops listings, `sync` and `gc` with its path,
so that no object passes for a missing one: move it to its place, or out of
the store. So does metadata among the bodies, or the other way round, though
a listing may not notice it. Folders of the system or a NAS (`lost+found`, `@eaDir`) and hidden
ones do not count.

## Using libliteblob

```cmake
find_package(LiteBlob REQUIRED)
target_link_libraries(app PRIVATE LiteBlob::liteblob)
```

Store objects in-process, streaming:

```cpp
#include <liteblob/liteblob.hpp>

liteblob::config cfg;
cfg.store = "data/store";
cfg.meta = "data/meta";
// value() throws with the reason.
auto st = liteblob::store::open(cfg).value();

liteblob::write_options opts;
opts.tags = {{"kind", "photo"}};
opts.content_type = "image/jpeg";
auto up = st->create(opts).value();
up.write(chunk1).value();
up.write(chunk2).value();
// info.id, info.size, info.sha256, ...
liteblob::object_info info = up.commit().value();

auto down = st->get(info.id).value();
char buf[65536];
while (std::size_t n = down.read(buf, sizeof buf).value()) {
  /* use buf[0..n) */
}
```

Every call returns a `liteblob::result<T>`: test it with `if (!r)`, read
`r.err().what()` for the reason, or call `value()` to throw instead. The
library logs nothing unless `cfg.log` is set, for example to
`liteblob::stdio_log()`.

Talk to a server with the same shapes:

```cpp
liteblob::client_config cc;
cc.url = "http://127.0.0.1:8081";
cc.token = "...";
auto c = liteblob::client::open(cc).value();
auto made = c.create("hello").value();   // or c.put(id, source, size, options)
std::string body = c.get(made.id).value().read_all().value();

liteblob::client_write_options o;          // tags, type, conditions
o.if_match = "\"" + made.version + "\"";   // only if nobody changed it
o.sha256 = made.sha256;                    // only if the body is this one
c.put(made.id, "hello", o).value();
c.list({}, [](const liteblob::object_info& o) {
  /* every page */
  return true;
});
```

A client keeps its connection between requests; use one per thread.

Or serve it over HTTP:

```cpp
cfg.port = 0;   // any free port
liteblob::server srv(cfg, st);
srv.stop_on_signals();
srv.run();      // until SIGINT, SIGTERM or srv.stop()
```

The headers are documented in place; `./doc.sh` builds the API reference
into `docs/html` with Doxygen.

## Plugins

Plugins store objects elsewhere than in local files. The
[S3 plugin](https://github.com/partoska/liteblob-s3) puts them in Amazon S3 or
any S3-compatible object storage, the
[WebDAV plugin](https://github.com/partoska/liteblob-webdav) on any WebDAV
server, from a NAS to a cloud drive. The [container image](#container-amd64-arm64)
has both, and [APT](#apt-debian-13-ubuntu-2404-amd64arm64armhf) installs them as
packages; otherwise, get them from their own repositories. Clients notice no
difference, they talk to the LiteBlob server as always:

```bash
liteblob serve --plugin s3 -o region=eu-central-1 \
  --store photos/store --meta photos/meta
liteblob serve --plugin webdav -o url=https://dav.example.com/blobs
```

`--plugin webdav` loads `libwebdav-liteblob.so` (`.dylib` on macOS,
`webdav-liteblob.dll` on Windows) from the first place that has it:

1. the directories of `--plugin-path` (or `LITEBLOB_PLUGIN_PATH`, or
   `plugin-path` in the config file);
2. next to `liteblob`: the `lib` directory beside its `bin` directory, as it
   was started and with links resolved (so `/usr/local/lib`, or
   `/opt/homebrew/lib` for Homebrew), and on Windows the directory of
   `liteblob.exe`;
3. the system's library search path.

A path (`--plugin ./build/libmy-liteblob.so`) loads that file.

## Writing a plugin

A plugin is a shared library named `lib<name>-liteblob.so` (`.dylib` on
macOS, `<name>-liteblob.dll` on Windows) that exports
`liteblob_plugin_entry()`, defined in the C ABI `<liteblob/plugin.h>`. The
header-only C++ SDK does the plumbing: derive from
`liteblob::sdk::backend`, implement streaming writers and readers, and export
it with one macro. Plugins may use any license (see [License](#license)).

```cpp
#include <liteblob/plugin.hpp>

class my_backend : public liteblob::sdk::backend {
 public:
  my_backend(const liteblob::sdk::host& host, const liteblob::sdk::config& cfg);
  // Bodies:   open_writer, open_reader, stat, remove_body, list_bodies
  // Metadata: read_meta, put_meta, remove_meta, list
  // Optional: list_after, for storage that lists in id order from any id on;
  //           single_writer, when no other process can write to the store
};

LITEBLOB_PLUGIN(my_backend, "my", "1.0.0")
```

```cmake
find_package(LiteBlob REQUIRED)
add_library(my-liteblob MODULE my_backend.cpp)   # libmy-liteblob.so
target_link_libraries(my-liteblob PRIVATE LiteBlob::plugin)   # headers only
set_target_properties(my-liteblob PROPERTIES CXX_VISIBILITY_PRESET hidden)
if(APPLE)
  set_target_properties(my-liteblob PROPERTIES SUFFIX ".dylib")
endif()
```

Plugins store bodies, which never change once written, and one opaque
metadata blob per object, which `put_meta` must replace atomically. LiteBlob
does the rest: ids, validation, checksums, metadata, caching, and safe writes
on top of that one atomic step. `test/plugin_mem.cpp` is a
complete in-memory example. Check a plugin with the conformance kit:

```cpp
#include <liteblob/testing/conformance.hpp>

int main(int argc, char** argv) {
  liteblob::testing::add_conformance_tests("my", [] {
    liteblob::config cfg;
    cfg.plugin = "/path/to/libmy-liteblob.so";
    return cfg;   // a fresh, empty store each time
  });
  return lbtest::run(argc, argv);
}
```

## Agent skill

`skills/liteblob/` teaches AI coding agents to install and run LiteBlob and to
use it from the command line, over HTTP and from C++: the settings, exit
codes, tag rules and the usual pitfalls.

```bash
npx skills add partoska/liteblob
```

Every release also attaches it as `liteblob_<version>_skill.zip`, with the
`liteblob/` folder at its root, for agents that take a skill folder.

## Performance

```bash
# 1000 × 4 KiB, 8 clients: post, get, head, delete
liteblob bench
# One JSON line per phase.
liteblob bench -s 64M -n 8 -j 1 --json
```

`bench` stores its own objects on the server at `--url` and deletes them
afterwards (`--keep` leaves them). It prints the server's cache size, then
operations per second, throughput and the 50th and 99th percentile latency
of the successful requests of each phase. Objects over 1 MiB need a server
with a larger `--limit` (`liteblob serve --limit 64M` for the second line).

Measured on an Apple M1 Max (macOS, Release build, fs backend, server with
`--network-threads 4`, `bench` in its own process over loopback):

| Workload | POST | GET |
|---|---|---|
| 1 KiB, 1 client | 1670/s | 4960/s |
| 1 KiB, 16 clients | 5090/s | 20800/s |
| 64 KiB, 16 clients | 266 MiB/s | 1536 MiB/s |
| 4 MiB, 4 clients | 1375 MiB/s | 4185 MiB/s |
| 64 MiB, 1 client | 911 MiB/s | 2003 MiB/s |
| 256 MiB, 1 client | 793 MiB/s | 1929 MiB/s |

HEAD answers 8800/s for 1 client and 38000/s for 16. A small upload from a
single client takes about 0.56 ms: LiteBlob writes the body and the metadata
to temporary files and renames them into place, and it hashes every body.
SHA-256 uses the ARMv8 or x86 SHA instructions when the processor has them
(about 1.3 GB/s on the M1 Max).

Listing in pages (`GET /?limit=1000`) reads the whole store once, for the first
page: 0.1 s with 100,000 objects, 1.5 s with `depth=2`. The pages after it take less than a millisecond each. LiteBlob
keeps the ids in memory for that, 16 bytes per object, for up to a minute.

## Development

```bash
./build.sh            # Release build into ./build
./build.sh -d         # Debug build (-v adds verbose debug output)
./build.sh -s         # with address and undefined behaviour sanitizers
./build.sh -t         # with tests
./build.sh -p         # packages into dist/
./build.sh -j 8       # parallel build
./test.sh             # Debug + sanitizers build, then every test
./doc.sh              # API reference into docs/html (-c: check only)
```

CMake options: `WITH_CLI` (ON), `WITH_TESTS` (OFF), `WITH_SANITIZERS` (OFF),
`WITH_VERBOSE_DEBUG` (OFF).

```bash
./build/test/liteblob_http tag  # only HTTP tests whose names contain "tag"
./build/test/liteblob_store fs2.conformance
./build/test/liteblob_big 1G    # 1 GiB through PUT and GET in bounded memory
./build/test/liteblob_unit --list
test/test_cli.sh build/src/cli/liteblob   # the command line tool end to end
```

The tests use temporary stores and start their own servers on free ports;
nothing else needs to run. They use lbtest
(`<liteblob/testing/lbtest.hpp>`), a small header-only framework that is
installed with the library for plugin repositories.

```
src/lib/        libliteblob: public headers in inc/liteblob/, store, server,
                client, plugin host and the fs backend in src/
src/cli/        the liteblob tool: option parser, settings layers, commands
deps/bikini/    vendored INI library (MIT), used for metadata and settings
test/           unit, store (plugin conformance), HTTP, client, large-object
                and command line tests, an in-memory test plugin
cpack/ npm/ assets/ img/   packaging, installers and icons
```

## Contributing

Contributions are welcome — see [CONTRIBUTING.md](CONTRIBUTING.md). To report a
security issue, follow [SECURITY.md](SECURITY.md).

## License

GNU Affero General Public License v3.0 or later; see [LICENSE.md](LICENSE.md).
If you run a modified LiteBlob as a network service, offer its source to
its users.

Plugins are exempt: under the [LiteBlob Plugin Exception](LICENSE-EXCEPTION.txt),
an additional permission under section 7 of the AGPL, a storage plugin that
uses only the plugin interface (`plugin.h`, `plugin.hpp` and the conformance
kit) may be licensed under any terms, open or proprietary, and LiteBlob may
run with it loaded. Programs that embed libliteblob otherwise stay under the
AGPL.

Bikini in `deps/bikini` is MIT licensed. Contributions are accepted under the
same terms as LiteBlob.

## Contact

Project website: <https://lab.partoska.com/liteblob>. You can contact the
author(s) via email at ask &lt;at&gt; partoska.com.

## Copyright

Copyright (C) 2024-2026 Fabrika Charvat s.r.o.
Developed by Partoska Laboratory team, &lt;<https://lab.partoska.com>&gt;
