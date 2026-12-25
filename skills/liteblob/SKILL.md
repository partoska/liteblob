---
name: liteblob
description: Run and use LiteBlob, a small streaming object storage server, with the liteblob CLI or its HTTP API. Use when the user wants to store, fetch, tag, list or delete files by UUID, run a local or containerized blob/object store, upload or download objects with curl or scripts, sync objects between servers and directories, benchmark the server, or embed the store in C++ (libliteblob) or write a storage plugin.
license: AGPL-3.0-or-later
metadata:
  author: Partoska Laboratory
  version: "2.0.2"
---

# LiteBlob (liteblob)

LiteBlob stores files ("objects") under UUIDs, with tags, behind a tiny HTTP API. The `liteblob` binary is both the server (`liteblob serve`) and its client (`put`, `get`, `head`, `tag`, `rm`, `ls`, `info`, `sync`, `gc`, `bench`). Bodies stream straight to storage and back, so objects of any size use little memory.

## Mental model

- An **object** is a body plus metadata: id, size, content type (and encoding), an optional filename, created and modified times, a SHA-256 of the body, and **tags** (`name=value` pairs).
- **Ids** are UUIDs. The server makes new ones as UUIDv7, which sort by creation time, so `ls` lists oldest first. A client may also choose the id (`put --id`, `PUT /<uuid>`).
- **Five verbs**: `POST /` creates, `GET /<id>` reads, `PUT /<id>` creates or replaces, `PATCH /<id>` changes tags only, `DELETE /<id>` removes. Plus `HEAD`, byte ranges, ETags (a version that changes with every write) and conditional requests.
- **Tags** travel as `x-tag-<name>: <value>` headers. Names and values are 1 to 64 characters of `[A-Za-z0-9_-]`, not starting with `-`; at most 32 tags per object. No spaces, dots, slashes or colons: `album=summer-2024` works, `album=Summer 2024` and `file=photo.jpg` do not (a filename has its own field, see `put`). Names ignore case and come back lowercase (`Album` and `album` are one tag); values keep their case.
- **Storage**: the built-in `fs` backend keeps bodies under `--store` and metadata (`.ini` files) under `--meta`, flat or in shard folders (`-o depth=1` or `2`, chosen when the store is created). Other backends are plugin libraries (`--plugin webdav`), found in `--plugin-path` (`LITEBLOB_PLUGIN_PATH`), in the `lib` directory next to `liteblob`'s `bin`, then on the system library path.
- **Writes are atomic**: a body and its metadata appear completely or not at all; `get -o` writes the output file whole or not at all.
- **The server defaults are conservative**: listens on `127.0.0.1:8081`, accepts objects up to **1 MiB** (`--limit`), stores into `./store` and `./meta` relative to its working directory, and needs no token.

## Installation

LiteBlob is available for macOS, Linux and Windows, and as a container image. If the environment cannot run installers, portable binaries or building from source are the fallbacks.

### Step 1: Install liteblob

#### Option A: Package manager (recommended)

Homebrew on macOS or Linux (x86_64 / arm64):

```bash
brew install partoska/tap/liteblob
```

Scoop on Windows (x64 / arm64):

```powershell
scoop bucket add partoska https://github.com/partoska/scoop-bucket
scoop install partoska/liteblob
```

npm on macOS, Linux (x64, arm64), or Windows (x64, arm64):

```bash
npm install -g @partoska/liteblob
npx @partoska/liteblob serve        # without installing
```

Prefer npm when Node.js is already available; prefer Homebrew or Scoop when it is already the system's package manager.

#### Option B: Container

```bash
docker run -d --name liteblob -p 127.0.0.1:8081:8081 -v liteblob:/data \
  -e LITEBLOB_TOKEN=change-me ghcr.io/partoska/liteblob
```

`-p 127.0.0.1:8081:8081` keeps the server to this machine; with `-p 8081:8081` other machines reach it, too: then choose a real token and put a TLS proxy in front. The image keeps objects in the `/data` volume, runs as an unprivileged user and has a health check. Settings are `LITEBLOB_*` variables or arguments after the image name (`... ghcr.io/partoska/liteblob --limit 1G`).

The image also has the S3 and WebDAV storage plugins, which need no volume. Always set `LITEBLOB_STORE` and `LITEBLOB_META` with them: the image presets both to folders in `/data`, which the plugins refuse. Pass credentials as variables without a value, so that they come from the environment and not from the command line:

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

#### Option C: Platform-specific binary from GitHub Releases

Download the latest release from GitHub:

**https://github.com/partoska/liteblob/releases**

If network access is available and you want exact commands, resolve the latest release via the GitHub Releases API rather than inventing versioned URLs:

```bash
curl -L https://api.github.com/repos/partoska/liteblob/releases/latest
```

Select the asset from `assets[].name`, use its `browser_download_url`, and verify against its `digest` when available. Do **not** hard-code a version or construct a release URL by guessing.

| Platform | Preferred interactive install | Portable/headless fallback |
|---|---|---|
| macOS | `liteblob_<version>_darwin_universal.pkg` | `liteblob_<version>_darwin_universal.tar.gz` or bare `liteblob_<version>_darwin_universal` |
| Debian/Ubuntu amd64 | `liteblob_<version>_linux_amd64.deb` | `liteblob_<version>_linux_amd64.tar.gz` or bare `liteblob_<version>_linux_amd64` |
| Debian/Ubuntu arm64 | `liteblob_<version>_linux_arm64.deb` | `liteblob_<version>_linux_arm64.tar.gz` or bare `liteblob_<version>_linux_arm64` |
| Debian/Raspberry Pi OS armhf | `liteblob_<version>_linux_armhf.deb` | `liteblob_<version>_linux_armhf.tar.gz` or bare `liteblob_<version>_linux_armhf` |
| Fedora/RHEL amd64 | `liteblob_<version>_linux_amd64.rpm` | `liteblob_<version>_linux_amd64.tar.gz` or bare `liteblob_<version>_linux_amd64` |
| Fedora/RHEL arm64 | `liteblob_<version>_linux_arm64.rpm` | `liteblob_<version>_linux_arm64.tar.gz` or bare `liteblob_<version>_linux_arm64` |
| Windows x64 | `liteblob_<version>_windows_amd64_setup.exe` or `.msi` | `liteblob_<version>_windows_amd64.zip` or bare `liteblob_<version>_windows_amd64.exe` |
| Windows arm64 | `liteblob_<version>_windows_arm64_setup.exe` | `liteblob_<version>_windows_arm64.zip` or bare `liteblob_<version>_windows_arm64.exe` |

Use `uname -s` for OS and `uname -m` for CPU architecture. Map `x86_64` to `amd64`; map `aarch64` or `arm64` to `arm64`; map `armv6l` or `armv7l` to `armhf`. A Raspberry Pi with a 64-bit kernel may still run a 32-bit system: there `dpkg --print-architecture` tells. On Linux, inspect `/etc/os-release` to choose `.deb` for Debian/Ubuntu-family systems and `.rpm` for Fedora/RHEL-family systems. On Windows, `$env:PROCESSOR_ARCHITECTURE` is `AMD64` or `ARM64`. The Linux binaries need glibc 2.39 or newer (Ubuntu 24.04, Debian 13); on older systems use the container image.

#### Install examples

```bash
sudo installer -pkg ./liteblob_<version>_darwin_universal.pkg -target /   # macOS
sudo apt install ./liteblob_<version>_linux_amd64.deb                     # Debian/Ubuntu
sudo dnf install ./liteblob_<version>_linux_amd64.rpm                     # Fedora/RHEL
```

Portable bare binary:

```bash
chmod +x ./liteblob_<version>_<platform>
mkdir -p ~/.local/bin
mv ./liteblob_<version>_<platform> ~/.local/bin/liteblob
```

Make sure `~/.local/bin` is on `PATH`. On Windows, put the bare `.exe` (renamed to `liteblob.exe`) in a directory on `PATH`. When the release API provides a `digest` such as `sha256:<hex>`, compare it with `shasum -a 256 <file>` before installing.

### Step 2: Verify the install

```bash
liteblob --version
```

## Running the server

```bash
mkdir -p ~/liteblob-data && cd ~/liteblob-data
liteblob serve                                         # 127.0.0.1:8081, ./store and ./meta
liteblob serve --store /srv/blobs/store --meta /srv/blobs/meta --limit 1G
LITEBLOB_TOKEN=secret liteblob serve --address 0.0.0.0 # reachable from other hosts, with a token
liteblob serve --port 0                                # any free port; read it from "Listening on: ..."
```

It logs one line per request to stdout and stops cleanly on Ctrl-C or SIGTERM. With Homebrew, `brew services start liteblob` keeps one running, with its data under Homebrew's `var/liteblob`.

| Option | Default | Meaning |
|---|---|---|
| `--store DIR`, `--meta DIR` | `store`, `meta` | Where bodies and metadata go (directories for `fs`). |
| `--address ADDR`, `-p/--port PORT` | `127.0.0.1`, `8081` | Listen address and port; `0.0.0.0` for every interface, port `0` for any free one. |
| `--limit SIZE` | `1M` | Largest object; larger uploads get `413`. Sizes take `K`, `M`, `G`. |
| `--token TOKEN` | none | Require `Authorization: Bearer TOKEN` on everything but `/_/health`. |
| `--content-type MODE` | `store` | `off` (ignore), `store` (keep what the client sends), `sniff` (also guess from the first bytes when missing). |
| `--plugin NAME`, `-o KEY=VALUE` | `fs` | Storage plugin and its options; fs knows `depth=0`, `1` or `2` (levels of shard folders; only when a store is created, default 0), `fsync=true` and `readonly=true`. |
| `--plugin-path DIRS` | | Directories searched for plugins first (`:`-separated, `;` on Windows). |
| `--cache SIZE` | `16M` | Read cache for small objects; `0` turns it off. |
| `--checksum TYPE` | `sha256` | `sha256` or `none`. |
| `--buffer SIZE` | `256K` | Streaming buffer per request; larger moves big objects faster. |
| `--network-threads N`, `--storage-threads N` | `2`, `4` | Threads for connections and for storage calls. |
| `--tags-max`, `--tag-name-max`, `--tag-value-max` | `32`, `64`, `64` | Lower the tag limits. |
| `-c/--config FILE` | | INI file with any of these settings. |

Run `liteblob serve --help` for the full list.

### Settings

Every setting is an option, a `LITEBLOB_<OPTION>` variable (`LITEBLOB_PORT`, `LITEBLOB_LIMIT`, `LITEBLOB_TOKEN`, ...) or a key in the `[liteblob]` section of a config file (`--config FILE` or `LITEBLOB_CONFIG`). Options win over variables, variables over the file. Pass the token as a variable, not as an option: options are visible in `ps`.

```ini
# liteblob.ini
[liteblob]
address = 127.0.0.1
port = 8081
store = /data/store
meta = /data/meta
limit = 256M

[plugin.fs]
fsync = true
```

## Client commands

The client commands talk to `--url` / `LITEBLOB_URL` (default `http://127.0.0.1:8081`; with a config file or `LITEBLOB_PORT`, its address and port on this machine) and send `--token` / `LITEBLOB_TOKEN`.

```
liteblob put [-t NAME=VALUE]... [--type MIME] [--encoding ENC] [--filename NAME] [--id UUID [--create]] [--print-url | --json] <file|->
liteblob get [-o FILE | -O] <id>
liteblob head [--json] <id>
liteblob tag <id> <name=value|name=>...
liteblob rm [-f] <id>...
liteblob ls [-l | --json] [-t NAME=VALUE]... [-n N]
liteblob info
liteblob sync [-n] [--delete] [-q] [--from-token T] [--to-token T] <from> <to>
liteblob gc [--store DIR --meta DIR | --config FILE] [--min-age 24h] [-n]
liteblob adopt [--store DIR --meta DIR | --config FILE]
liteblob bench [-s SIZE] [-n COUNT] [-j CLIENTS] [--keep] [--json]
liteblob <command> --help
```

| Command | Does | Prints |
|---|---|---|
| `put FILE` | Uploads a file (`-` reads stdin, streamed). The type comes from `--type`, else the file extension, else (stdin without `--encoding`) the first bytes: UTF-8 text is `text/plain`, common image, archive, audio and video formats are recognised, JSON and HTML count as plain text, so pass `--type` for those. The file's name is stored without its path; `--filename NAME` sets another one (or one for stdin), `--filename ""` none. Without `--id` the server makes a new id; with `--id` it creates or replaces that object; `--create` refuses to replace (exit `4`). | The id, the URL with `--print-url`, or the metadata with `--json`. |
| `get ID` | Downloads to stdout, or to `-o FILE` (written to a temporary file and renamed, so never half written). `-O` writes to the stored filename in the current directory, exits `4` if that file exists and `1` if the object has no filename. | The body; the filename with `-O`. |
| `head ID` | Shows metadata. | `key: value` lines (`id`, `size`, `content-type`, `filename`, `modified`, `sha256`, `version`, `tag.<name>`), or one JSON object with `--json`. |
| `tag ID name=value name=` | Sets tags and removes those given as `name=`; other tags stay. | Nothing. |
| `rm ID...` | Removes objects; `-f` ignores missing ones. | Nothing. |
| `ls` | Lists objects, oldest first; `-t` filters by tag (repeatable, all must match), `-n` stops after N. | Ids, one per line; `-l` adds size, modified time, type and tags; `--json` one JSON object per line. |
| `info` | Asks the server for version, plugin and limits. | JSON. |
| `sync FROM TO` | Copies missing or changed objects (size, type, filename or checksum differ) keeping ids, types, filenames and tags; updates tags that differ; `--delete` removes objects missing in FROM; `-n` only prints the plan. Each side is a server URL, a data directory holding `store/` and `meta/`, or a config file (`*.ini`, any plugin). When the source has a SHA-256, it is checked before the copy is published. Bodies are looked at on both sides: objects damaged in TO are copied again, objects damaged in FROM are reported (exit `1`), and storage that cannot answer, or an object stored by a newer LiteBlob, stops the sync. Unchanged bodies are compared by size and stored checksum, not read (where a storage does not tell sizes, its bodies are read to measure them). An object that someone else changes in TO meanwhile is left alone and reported; run it again. `--delete` deletes only after a complete listing, without any failure and after a second look at the source, which also has to confirm that it is still one complete, marked store (run `liteblob adopt` on one without marks first if it is complete; update a server that cannot confirm it); a source server that cannot check its bodies is refused; sources and dry runs are only read. Safe to run again to resume. | A summary line. |
| `gc` | Removes bodies that interrupted writes left behind. Works on the storage, not through a server; `-n` only shows them. Keep the default `--min-age` while anything writes to the store. A server keeps an fs store locked, so stop it first; with S3 or WebDAV it can keep running. Exit `1` when metadata is damaged or names a body that is missing or of another size; the bodies of those objects stay, as do those of objects stored by a newer LiteBlob. | One line per body and a summary. |
| `adopt` | Marks a store and a metadata location as one store. Only needed when LiteBlob refuses a pair that does belong together, e.g. after restoring one half, or for locations that hold objects but no marks yet. Refuses the two halves the wrong way round. | One line. |
| `bench` | Creates, reads, HEADs and removes objects (tagged `bench=1`) with concurrent clients. Use a scratch server. | Ops/s, throughput, p50/p99 per phase. |

JSON metadata looks like:

```json
{"id":"0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1","size":48213,"content_type":"image/jpeg","filename":"photo.jpg","created":"2026-07-14T09:12:03.120Z","modified":"2026-07-14T09:12:03.120Z","sha256":"e3464320…","version":"4f1c2a9e0b7d3e65","tags":{"album":"summer"}}
```

(`created` is missing from `head --json`, which reads HTTP headers that carry no creation time.)

### Exit codes

| Code | Meaning |
|---|---|
| `0` | Done. |
| `1` | Error: cannot connect, access denied (wrong or missing token), object too large, invalid tag, server error. The reason is on stderr. |
| `2` | Usage error: unknown option, missing argument, bad setting. |
| `3` | Not found: no object with that id. |
| `4` | Exists or changed: `put --create` on an existing id. |

Errors always go to stderr; stdout carries only results, so it is safe to capture.

## Common workflows

Store a file and remember its id:

```bash
id=$(liteblob put report.pdf -t kind=report -t year=2026) || exit 1
echo "stored as $id"
```

Fetch it back, or test for existence:

```bash
liteblob get "$id" -o report.pdf
if liteblob head "$id" >/dev/null 2>&1; then echo present; else
  case $? in 3) echo missing ;; *) echo "server problem" >&2 ;; esac
fi
```

Save the output of a command and hand over its URL (which works where the server is reachable; it never holds the token):

```bash
set -o pipefail                                    # keep the exit status of the tests (bash, zsh)
make test 2>&1 | liteblob put - --print-url -t kind=log
```

Stream without temporary files:

```bash
tar cz ./src | liteblob put - --type application/gzip -t kind=backup
liteblob get "$id" | tar xz -C ./restore
pg_dump mydb | gzip | liteblob put - --type application/sql --encoding gzip
```

Find objects by tag and act on them:

```bash
liteblob ls -t kind=backup                         # ids, oldest first
liteblob ls --json -t kind=backup | jq -r 'select(.size > 1000000) | .id'
liteblob ls -t kind=backup | head -n -5 | xargs -r liteblob rm   # keep the newest five (GNU head)
```

Retag:

```bash
liteblob tag "$id" status=archived draft=          # set status, remove draft
```

Copy or back up a whole store:

```bash
liteblob sync http://prod:8081 ./backup --dry-run  # plan first
liteblob sync http://prod:8081 ./backup            # data directory: ./backup/store, ./backup/meta
liteblob sync ./backup http://new-host:8081        # restore into another server
```

With a token:

```bash
export LITEBLOB_URL=http://blobs.internal:8081 LITEBLOB_TOKEN=...
liteblob ls -l
```

## HTTP API

Any HTTP client works; see [references/http-api.md](references/http-api.md) for every request, header and status code. The essentials with curl:

```bash
B=http://127.0.0.1:8081
P=$(curl -fsS -o /dev/null -w '%header{location}' --data-binary @photo.jpg \
      -H 'Content-Type: image/jpeg' -H 'x-tag-album: summer' "$B/")   # /<uuid>
curl -fsS -o downloaded.jpg "$B${P:?}"
curl -fsS -X PATCH -H 'x-tag-album: autumn' -H 'x-tag-draft;' "$B${P:?}"   # empty value removes
curl -fsS "$B/?format=json&tag.album=autumn&limit=100"
curl -fsS -X DELETE "$B${P:?}"
```

Always use `--data-binary` (not `-d`, which strips newlines) and set `Content-Type`; curl's default form type counts as no type. Always use `-f` with `-o`, and never the name of the uploaded file: without `-f`, curl writes an error message into the file and exits `0`.

## Embedding and plugins

For C++ programs, `libliteblob` offers the same store in-process, the HTTP server and a client (`find_package(LiteBlob)`, `#include <liteblob/liteblob.hpp>`), and a C ABI with a header-only C++ SDK for storage plugins. See [references/library.md](references/library.md).

## Guidance for the agent

- **Raise `--limit` for real files.** The default is 1 MiB; a larger upload fails with `413` (exit `1`, "too large"). Use e.g. `--limit 1G` or `LITEBLOB_LIMIT=1G`.
- **Choose where data lives.** Without `--store` and `--meta`, the server writes `./store` and `./meta` in its working directory. Start it from a dedicated directory or pass absolute paths; never point two servers at the same directories.
- **Validate tags before using them.** Map free text to `[A-Za-z0-9_-]` (e.g. replace spaces and dots with `-`), keep names lowercase, and keep original file names elsewhere (for example in your own index, or in the object body), not in tag values.
- **Use the exit status**, not output parsing, to tell "missing" (`3`) from "broken" (`1`) and "already there" (`4`).
- **Capture ids from stdout** of `put`; everything diagnostic is on stderr. Use `--json` when you need size, checksum or tags.
- **Prefer `get -o FILE`** over shell redirection when writing files: the file appears only when complete.
- **Expose it carefully.** The server speaks plain HTTP. For anything beyond localhost, set a token (`LITEBLOB_TOKEN`) and put a TLS-terminating reverse proxy in front; the client commands only speak `http://`, so point them at the proxy's backend address or use curl with `https://`.
- **Use `sync` for copies and migrations** rather than looping over `get`/`put`: it keeps ids, types and tags, streams bodies and can resume.
- **Don't run `bench` against production data**: it creates and deletes many objects (tagged `bench=1`).
- **One process per fs store.** A running server holds `store/.lock`: sync a live store through its URL, and stop the server before maintenance (`liteblob gc` removes what interrupted writes left behind). The depth of a store cannot change ("has depth N, not M"): leave the option out, or `liteblob sync` into a new store whose config file has another `depth` under `[plugin.fs]`.
- **"the metadata … does not belong to the bodies …" means a wrong `--store` or `--meta`.** Every store needs two locations of its own: two stores cannot share the default `./meta`. Check both paths first. Run `liteblob adopt` only when the user confirms that they belong together: with the wrong metadata, a later `gc` would remove live bodies.
- **Back up with `sync`, or both directories together.** When files of an fs store are restored by hand, store and meta must come from the same time, with the server stopped. Look at `liteblob gc -n` before `gc` after any restore.
- **Never edit or delete files in the store by hand.** Bodies are named `<uuid>.<version>` and the metadata says which one is current; go through the CLI or HTTP.
