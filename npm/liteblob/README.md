# @partoska/liteblob

LiteBlob — simple, streaming object storage. Store files under UUIDs, with
tags, over a tiny HTTP API: one small native binary, no database.

Pipe a test log to LiteBlob, get a URL back, and fetch just the failing line:
see the [Quick Start](#quick-start).

[![npm version](https://img.shields.io/npm/v/@partoska/liteblob.svg)](https://www.npmjs.com/package/@partoska/liteblob)
[![License](https://img.shields.io/badge/license-AGPL--3.0-green.svg)](https://github.com/partoska/liteblob/blob/main/LICENSE.md)

## What is this?

`liteblob` runs an object storage server and talks to it. Objects are
addressed by UUID: `POST /` creates one, `GET`, `PUT`, `PATCH` and `DELETE
/<uuid>` read, replace, retag and remove it.

**Key features:**

- Streaming end to end: objects of any size use a few buffers of memory.
- Tags as `x-tag-<name>` headers, stored with size, content type, timestamps
  and a SHA-256.
- Time-ordered UUIDv7 ids; listings with paging and tag filters.
- `HEAD`, byte ranges, ETags and conditional requests.
- Safe writes (readers get one complete version) and safe serving (`nosniff`, HTML
  and scripts as downloads); optional bearer token.
- Client commands for scripts, with meaningful exit codes, and `sync` between
  servers and directories.
- Works on macOS 13.3 or later (universal), Linux (x64, arm64) with glibc
  2.39 or later, and Windows (x64, arm64).

## Install

```bash
npm install -g @partoska/liteblob
```

Or try it without installing:

```bash
npx @partoska/liteblob serve
```

This installs a small launcher plus the prebuilt native binary for your
platform, selected automatically. No compiler or build tools are required.

## Quick Start

Start a server in an empty directory; objects go to `./store` and `./meta`:

```bash
liteblob serve
```

Then, in a second terminal:

```bash
url=$(printf 'PASS cart\nFAIL checkout\n' |
  liteblob put - --print-url -t run=42 -t kind=log)
echo "$url"
curl -r 10- "$url"
liteblob ls -l -t run=42 -t kind=log
```

Any output gets a URL. The `curl` prints only `FAIL checkout`, all after the 10
bytes of the first line, and `ls` lists every log of this run. The end of the
URL is the object's id:

```bash
id=${url##*/}
liteblob get "$id" -o checkout.log
liteblob tag "$id" kind=solved
liteblob ls -l -t run=42 -t kind=solved
liteblob rm "$id"
```

`get` writes the file whole or not at all, and `rm` leaves it alone.

Without installing, put `npx @partoska/liteblob` in place of `liteblob`.
Objects may have up to 1 MiB; `liteblob serve --limit 1G` raises that.

Run `liteblob --help`, or `liteblob <command> --help`, for every option.
Settings are options, `LITEBLOB_*` variables (`LITEBLOB_TOKEN`,
`LITEBLOB_PORT`, ...) or an INI file. Exit codes: `0` ok, `1` error, `2`
usage, `3` not found, `4` exists or changed.

## How this package works

`@partoska/liteblob` follows the per-platform `optionalDependencies` model.
The package you install ships only a tiny Node launcher; the native binary
comes from one of these platform packages, and npm installs only the one
matching your OS and CPU:

- `@partoska/liteblob-darwin` — macOS 13.3+ universal (Intel + Apple Silicon)
- `@partoska/liteblob-linux-x64` — glibc 2.39+ (Ubuntu 24.04, Debian 13,
  Fedora 40 or later; not Alpine)
- `@partoska/liteblob-linux-arm64` — the same
- `@partoska/liteblob-win32-x64`
- `@partoska/liteblob-win32-arm64`

The launcher runs the binary with the standard streams passed through, hands
`SIGINT` and `SIGTERM` to a running server so it shuts down cleanly, and
exits with the binary's status.

## Troubleshooting

### "Unsupported platform" or "could not find the native binary"

Optional dependencies were probably skipped during install (for example with
`npm install --omit=optional`, or behind a strict CI mirror). Reinstall with
optional dependencies enabled:

```bash
npm install -g @partoska/liteblob
```

## License

AGPL-3.0-or-later, with an
[exception for plugins](https://github.com/partoska/liteblob/blob/main/LICENSE-EXCEPTION.txt).
Copyright (C) 2024-2026 Fabrika Charvat s.r.o. Developed by the
[Partoska Laboratory](https://lab.partoska.com) team.

## Links

- **Project website:** <https://lab.partoska.com/liteblob>
- **Source & issues:** <https://github.com/partoska/liteblob>
