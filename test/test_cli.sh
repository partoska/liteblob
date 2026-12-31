#!/usr/bin/env bash
#
# LiteBlob - Simple, streaming object storage.
# Copyright (C) 2024-2026 Fabrika Charvat s.r.o.
# Developed by Partoska Laboratory team, <https://lab.partoska.com>
#
# This program is free software: you can redistribute it and/or modify it
# under the terms of the GNU Affero General Public License as published by
# the Free Software Foundation, either version 3 of the License, or (at your
# option) any later version. See LICENSE.md.
#
# Tests the liteblob command line tool end to end: servers on free ports,
# the client commands, settings layers and sync.
#
#   test/test_cli.sh ./build/src/cli/liteblob

set -u

LB="$(cd "$(dirname "${1:?usage: test_cli.sh <path to liteblob> [<test plugin>]}")" && pwd)/$(basename "$1")"
MEM=""
[ -n "${2:-}" ] && MEM="$(cd "$(dirname "$2")" && pwd)/$(basename "$2")"
WORK="$(mktemp -d "${TMPDIR:-/tmp}/liteblob-cli.XXXXXX")"
PIDS=()
PASSED=0
FAILED=0

cleanup() {
    for pid in "${PIDS[@]:-}"; do
        [ -n "$pid" ] && kill "$pid" 2>/dev/null && wait "$pid" 2>/dev/null
    done
    rm -rf "$WORK"
}
trap cleanup EXIT

# Settings from the environment of whoever runs the tests stay out.
unset LITEBLOB_CONFIG LITEBLOB_URL LITEBLOB_TOKEN LITEBLOB_PORT LITEBLOB_STORE \
    LITEBLOB_META LITEBLOB_LIMIT LITEBLOB_PLUGIN LITEBLOB_PLUGIN_PATH 2>/dev/null

cd "$WORK" || exit 1

pass() { PASSED=$((PASSED + 1)); echo "PASS  $1"; }
fail() { FAILED=$((FAILED + 1)); echo "FAIL  $1"; [ -n "${2:-}" ] && echo "  $2"; }

# expect <name> <exit code> <command...>: runs it, keeps stdout in $OUT and
# stderr in $ERR.
expect() {
    local name="$1" code="$2"
    shift 2
    "$@" >"$WORK/out" 2>"$WORK/err"
    local got=$?
    OUT="$(cat "$WORK/out")"
    ERR="$(cat "$WORK/err")"
    if [ "$got" -eq "$code" ]; then
        pass "$name"
    else
        fail "$name" "exit $got, wanted $code; stderr: $ERR"
    fi
}

# limited <command...>: for a server that should refuse to start; stops it
# after 10 s when it does not.
limited() {
    "$@" &
    local pid=$!
    (sleep 10 && kill "$pid") >/dev/null 2>&1 &
    local guard=$!
    wait "$pid"
    local got=$?
    kill "$guard" 2>/dev/null
    return "$got"
}

# contains <name> <haystack> <needle>
contains() {
    case "$2" in
        *"$3"*) pass "$1" ;;
        *) fail "$1" "'$3' not in: $2" ;;
    esac
}

# start <log> <args...>: starts a server on a free port; sets $PORT. The
# client variables of the tests (LITEBLOB_TOKEN serves both) stay out.
start() {
    local log="$1"
    shift
    env -u LITEBLOB_TOKEN -u LITEBLOB_URL "$LB" serve --port 0 "$@" >"$log" 2>&1 &
    PIDS+=($!)
    PORT=""
    for _ in $(seq 1 100); do
        PORT="$(sed -n 's/^Listening on: .*:\([0-9][0-9]*\)$/\1/p' "$log" | head -1)"
        [ -n "$PORT" ] && return 0
        sleep 0.05
    done
    echo "server did not start:"
    cat "$log"
    exit 1
}

# source_server <script> <args...>: starts a server written in Python (see
# serve.py) on a free port; sets $PORT.
source_server() {
    local ready
    ready="$(mktemp "$WORK/port.XXXXXX")" # Its own: a late one tells nobody.
    python3 "$1" "$ready" "${@:2}" &
    PIDS+=($!)
    for _ in $(seq 600); do [ -s "$ready" ] && break; sleep 0.05; done
    PORT="$(cat "$ready")"
    [ -n "$PORT" ] && return 0
    echo "$1 did not start"
    exit 1
}

cat >serve.py <<'EOF'
import http.server
import socketserver


class Server(http.server.HTTPServer):
    def server_bind(self):
        # HTTPServer asks for the name of the host, which takes a while where
        # no name server answers.
        socketserver.TCPServer.server_bind(self)
        self.server_name, self.server_port = self.server_address[:2]


def serve(port_file, handler):
    with Server(("127.0.0.1", 0), handler) as s:
        with open(port_file, "w") as f:
            f.write(str(s.server_port))
        s.serve_forever()
EOF

# --- Help and usage --------------------------------------------------------

expect "help" 0 "$LB" --help
contains "help lists commands" "$OUT" "adopt"
contains "help shows the logo" "$OUT" "/____/_/"
contains "help shows the version" "$OUT" "LiteBlob v"
contains "help shows the license" "$OUT" "Licensed under the GNU AGPL"
expect "version" 0 "$LB" --version
contains "version text" "$OUT" "liteblob "
expect "short version" 0 "$LB" -V
contains "short version text" "$OUT" "liteblob "
expect "command help" 0 "$LB" put --help
contains "command help shows variables" "$OUT" "[LITEBLOB_URL]"
expect "help command" 0 "$LB" help adopt
expect "unknown command" 2 "$LB" frobnicate
expect "unknown option" 2 "$LB" ls --frob
expect "missing argument" 2 "$LB" get
expect "bad tag" 2 "$LB" put x.txt -t novalue
expect "bad size" 2 "$LB" serve --limit 12Q
contains "bad size says why" "$ERR" "limit must be a size"
expect "bad mode" 2 "$LB" serve --content-type guess

# --- Server and client commands ---------------------------------------------

printf '[liteblob]\ntoken = s3cret\nlimit = 64K\n\n[plugin.fs]\nfsync = yes\n' >lb.ini
start a.log --config lb.ini --store a/store --meta a/meta
URL="http://127.0.0.1:$PORT"
export LITEBLOB_URL="$URL" LITEBLOB_TOKEN=s3cret

echo "hello" >hello.txt
expect "put" 0 "$LB" put hello.txt -t kind=greeting
ID="$OUT"
contains "put prints a uuid" "$ID" "-7"
contains "config file plugin options" "$(cat a.log)" ", fsync"
expect "get" 0 "$LB" get "$ID"
[ "$OUT" = "hello" ] && pass "get body" || fail "get body" "$OUT"
expect "head" 0 "$LB" head "$ID"
contains "head type from extension" "$OUT" "content-type: text/plain; charset=utf-8"
contains "head tag" "$OUT" "tag.kind: greeting"
expect "head json" 0 "$LB" head "$ID" --json
contains "head json sha256" "$OUT" '"sha256":"5891b5b522d5df086d0ff0b110fbd9d21bb4fc7163af34d08286a2e846f6be03"'
expect "tag" 0 "$LB" tag "$ID" album=summer kind=
expect "ls long" 0 "$LB" ls -l
contains "ls long tags" "$OUT" "album=summer"
expect "ls tag filter" 0 "$LB" ls -t album=summer
[ "$OUT" = "$ID" ] && pass "ls tag filter id" || fail "ls tag filter id" "$OUT"
expect "ls json" 0 "$LB" ls --json
contains "ls json line" "$OUT" "\"id\":\"$ID\""
expect "info" 0 "$LB" info
contains "info limit from config" "$OUT" '"object":65536'

head -c 50000 /dev/urandom >blob.bin
expect "put stdin" 0 sh -c "cat blob.bin | '$LB' put - --id 01aaaaaa-aaaa-7aaa-8aaa-aaaaaaaaaaab"
expect "put prints a url" 0 sh -c "echo log | '$LB' put - --print-url --url '$URL/'"
[ "$(curl -fsS -H 'Authorization: Bearer s3cret' "$OUT")" = log ] && pass "the url works" || fail "the url works" "$OUT"
case "$OUT" in
    "$URL"/????????-????-7*) pass "the url is all of the output" ;;
    *) fail "the url is all of the output" "$OUT" ;;
esac
"$LB" rm "${OUT##*/}"
# type_of <name> <type> <put options...>: the type stdin is stored with.
type_of() {
    local name="$1" want="$2" id
    shift 2
    id="$("$LB" put - "$@")"
    contains "$name" "$("$LB" head "$id")" "content-type: $want"
    "$LB" get "$id" >piped.out
    "$LB" rm "$id"
}
printf 'PASS cart\n\033[31mFAIL\033[0m checkout\n' >log.txt
type_of "piped log is text" "text/plain; charset=utf-8" <log.txt
cmp -s log.txt piped.out && pass "piped log unchanged" || fail "piped log unchanged"
gzip -c blob.bin >blob.gz
type_of "piped gzip" "application/gzip" <blob.gz
cmp -s blob.gz piped.out && pass "piped gzip unchanged" || fail "piped gzip unchanged"
type_of "--type wins" "text/x-log" --type text/x-log <log.txt
type_of "piped HTML is only text" "text/plain; charset=utf-8" <<<'<html><script>alert(1)</script>'
type_of "piped binary data" "application/octet-stream" < <(printf '\001\002\000\003')
type_of "encoded data is not guessed" "application/octet-stream" --encoding gzip <blob.gz
type_of "empty input" "application/octet-stream" </dev/null
[ -s piped.out ] && fail "empty input stays empty" || pass "empty input stays empty"
UID1=01aaaaaa-aaaa-7aaa-8aaa-aaaaaaaaaaac
expect "put with an id prints its url" 0 "$LB" put hello.txt --id "$UID1" --print-url
[ "$OUT" = "$URL/$UID1" ] && pass "url of the given id" || fail "url of the given id" "$OUT"
"$LB" rm "$UID1"
expect "url or json, not both" 2 "$LB" put hello.txt --print-url --json
expect "get to file" 0 "$LB" get 01aaaaaa-aaaa-7aaa-8aaa-aaaaaaaaaaab -o copy.bin
cmp -s blob.bin copy.bin && pass "file round trip" || fail "file round trip"
ls -a | grep -q '^\.liteblob-' && fail "no temp file left" || pass "no temp file left"

# Filenames: the file's own by default, never with its path.
mkdir -p names/in names/out
echo named >"names/in/výkaz 1.txt"
expect "put stores the filename" 0 "$LB" put "names/in/výkaz 1.txt"
NID="$OUT"
contains "head filename" "$("$LB" head "$NID")" "filename: výkaz 1.txt"
contains "json filename" "$("$LB" ls --json)" '"filename":"výkaz 1.txt"'
cd names/out || exit 1
expect "get by its filename" 0 "$LB" get "$NID" -O
[ "$OUT" = "výkaz 1.txt" ] && pass "get prints the filename" || fail "get prints the filename" "$OUT"
[ "$(cat "výkaz 1.txt")" = named ] && pass "get writes that file" || fail "get writes that file"
echo mine >"výkaz 1.txt"
expect "get does not overwrite" 4 "$LB" get "$NID" -O
[ "$(cat "výkaz 1.txt")" = mine ] && pass "the file stays" || fail "the file stays"
[ "$(ls -A | wc -l)" -eq 1 ] && pass "nothing else is left" || fail "nothing else is left" "$(ls -A)"
cd "$WORK" || exit 1
expect "output or remote name, not both" 2 "$LB" get "$NID" -O -o x
expect "put without a filename" 0 "$LB" put hello.txt --id "$NID" --filename ""
expect "get without a filename" 1 "$LB" get "$NID" -O
contains "get without a filename says so" "$ERR" "has no filename"
expect "put stdin with a filename" 0 sh -c "echo x | '$LB' put - --id $NID --filename build.log"
contains "filename of stdin" "$("$LB" head "$NID")" "filename: build.log"
expect "put with a path as filename" 2 "$LB" put hello.txt --filename ../x
LONG="$(printf 'n%.0s' $(seq 1 255))"
echo long >"names/in/$LONG"
"$LB" put "names/in/$LONG" --id "$NID" >/dev/null
(cd names/out && "$LB" get "$NID" -O >/dev/null) && [ -s "names/out/$LONG" ] && pass "longest filename" || fail "longest filename"
"$LB" rm "$NID"
expect "create existing" 4 "$LB" put hello.txt --id 01aaaaaa-aaaa-7aaa-8aaa-aaaaaaaaaaab --create
expect "create needs id" 2 "$LB" put hello.txt --create
head -c 70000 /dev/zero >large.bin
expect "too large" 1 "$LB" put large.bin
contains "too large says so" "$ERR" "too large"
expect "missing object" 3 "$LB" get 01aaaaaa-aaaa-7aaa-8aaa-aaaaaaaaaaaa
expect "missing head" 3 "$LB" head 01aaaaaa-aaaa-7aaa-8aaa-aaaaaaaaaaaa
expect "rm" 0 "$LB" rm 01aaaaaa-aaaa-7aaa-8aaa-aaaaaaaaaaab
expect "rm missing" 3 "$LB" rm 01aaaaaa-aaaa-7aaa-8aaa-aaaaaaaaaaab
expect "rm force" 0 "$LB" rm -f 01aaaaaa-aaaa-7aaa-8aaa-aaaaaaaaaaab

BEFORE=$("$LB" ls | wc -l)
expect "bench" 0 "$LB" bench -s 1K -n 20 -j 2 --json
contains "bench post" "$OUT" '"phase":"post","ops":20'
contains "bench delete" "$OUT" '"phase":"delete","ops":20'
[ "$("$LB" ls | wc -l)" -eq "$BEFORE" ] && pass "bench cleans up" || fail "bench cleans up"
expect "bench too large" 1 "$LB" bench -s 1M -n 1
expect "bench bad size" 2 "$LB" bench -s lots

# --- Settings layers --------------------------------------------------------

expect "wrong token from environment" 1 env LITEBLOB_TOKEN=wrong "$LB" ls
contains "denied says so" "$ERR" "access denied"
expect "option beats environment" 0 env LITEBLOB_TOKEN=wrong "$LB" ls --token s3cret
expect "url from config address and port" 0 env -u LITEBLOB_URL "$LB" ls \
    --config <(printf '[liteblob]\nport = %s\ntoken = s3cret\n' "$PORT")
expect "url from LITEBLOB_PORT" 0 env -u LITEBLOB_URL LITEBLOB_PORT="$PORT" "$LB" ls
printf '[liteblob]\nbogus = 1\n' >bad.ini
expect "unknown config key" 2 "$LB" ls --config bad.ini
contains "unknown config key says which" "$ERR" "bogus"
printf 'port = 1\n' >bad.ini
expect "config key outside a section" 2 "$LB" ls --config bad.ini
contains "config key outside a section points to [liteblob]" "$ERR" "settings go in [liteblob]"
printf '[server]\nport = 1\n' >bad.ini
expect "unknown config section" 2 "$LB" ls --config bad.ini
contains "unknown config section says which" "$ERR" "[server]"
expect "https refused" 2 "$LB" ls --url https://example.com
expect "nobody listening" 1 "$LB" ls --url http://127.0.0.1:1

# --- LiteBlob 1.x command line ---------------------------------------------

env -u LITEBLOB_TOKEN "$LB" --store old/store --meta old/meta --port 0 --limit 1048576 --threads 3 >old.log 2>&1 &
PIDS+=($!)
for _ in $(seq 1 100); do
    OLDPORT="$(sed -n 's/^Listening on: .*:\([0-9][0-9]*\)$/\1/p' old.log | head -1)"
    [ -n "$OLDPORT" ] && break
    sleep 0.05
done
expect "1.x style options run the server" 0 env -u LITEBLOB_TOKEN "$LB" ls --url "http://127.0.0.1:$OLDPORT"

expect "storage threads out of range" 2 "$LB" serve --storage-threads 5000
expect "network threads not a number" 2 "$LB" serve --network-threads many
start threads.log --store t/store --meta t/meta --network-threads 3 --storage-threads 1
expect "server with thread settings" 0 env -u LITEBLOB_TOKEN "$LB" info --url "http://127.0.0.1:$PORT"

# --- sync -------------------------------------------------------------------

for i in 1 2 3; do echo "object $i" | "$LB" put - -t n="$i" >/dev/null; done
expect "sync dry run" 0 "$LB" sync "$URL" ./copy --dry-run
contains "sync dry run plan" "$OUT" "would copy"
[ ! -e copy ] && pass "dry run creates nothing" || fail "dry run creates nothing"
expect "sync to directory" 0 "$LB" sync "$URL" ./copy
contains "sync copied all" "$OUT" "4 copied"
expect "sync again" 0 "$LB" sync "$URL" ./copy
contains "sync again unchanged" "$OUT" "0 copied (0 B), 0 retagged, 0 deleted, 4 unchanged"
"$LB" tag "$ID" album=autumn >/dev/null
expect "sync retags" 0 "$LB" sync "$URL" ./copy -q
contains "sync retag count" "$OUT" "1 retagged"
grep -rq '^filename=hello.txt$' copy/meta && pass "sync keeps filenames" || fail "sync keeps filenames"
"$LB" put hello.txt --id "$ID" -t album=autumn --filename other.txt >/dev/null
expect "sync a new filename" 0 "$LB" sync "$URL" ./copy -q
contains "sync copies for a new filename" "$OUT" "1 copied"
grep -rq '^filename=other.txt$' copy/meta && pass "sync updates filenames" || fail "sync updates filenames"

start b.log --store b/store --meta b/meta
expect "sync directory to server" 0 env -u LITEBLOB_TOKEN "$LB" sync ./copy "http://127.0.0.1:$PORT"
expect "synced object readable" 0 env -u LITEBLOB_TOKEN "$LB" get "$ID" --url "http://127.0.0.1:$PORT"
[ "$OUT" = "hello" ] && pass "synced body" || fail "synced body" "$OUT"
"$LB" rm "$ID" >/dev/null
expect "sync delete" 0 "$LB" sync "$URL" "http://127.0.0.1:$PORT" --to-token "" --delete
contains "sync deleted one" "$OUT" "1 deleted"
expect "sync store dir refused" 1 "$LB" sync ./copy/store ./x
expect "sync missing source" 3 "$LB" sync ./nowhere ./x

# --- Data safety ------------------------------------------------------------

# A store in use by a server cannot be opened by another process.
"$LB" adopt --store a/store --meta a/meta >inuse.out 2>&1
[ $? -ne 0 ] && pass "store in use refused" || fail "store in use refused"
contains "store in use says so" "$(cat inuse.out)" "in use by another process"

# Sources and dry runs are only read: nothing is created in them.
printf '[liteblob]\nstore = typo/store\nmeta = typo/meta\n' >typo.ini
expect "sync from a missing ini source" 3 "$LB" sync typo.ini ./copy --delete -n
[ ! -e typo ] && pass "missing source not created" || fail "missing source not created"
printf '[liteblob]\nstore = newcopy/store\nmeta = newcopy/meta\n' >to.ini
expect "dry run to a new ini destination" 0 "$LB" sync ./copy to.ini -n
[ ! -e newcopy ] && pass "dry run creates no destination" || fail "dry run creates no destination"

# A server writes c/; it stops before c/ is synced as a directory.
start c.log --store c/store --meta c/meta -o depth=2
CURL="http://127.0.0.1:$PORT"
CPID=$!
CID=0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1
printf aaa >aaa.txt
printf bbb >bbb.txt
env -u LITEBLOB_TOKEN "$LB" put --id "$CID" aaa.txt --url "$CURL" >/dev/null
kill "$CPID" && wait "$CPID" 2>/dev/null
expect "sync to a backup" 0 "$LB" sync ./c ./cbk
start c2.log --store c/store --meta c/meta
CPID=$!
env -u LITEBLOB_TOKEN "$LB" put --id "$CID" bbb.txt --url "http://127.0.0.1:$PORT" >/dev/null
kill "$CPID" && wait "$CPID" 2>/dev/null

# A source body that no longer matches its checksum leaves the backup alone.
CBODY="$(ls "c/store/${CID:32:2}/${CID:34:2}/$CID".*)"
printf ccc >"$CBODY"
expect "sync refuses a corrupt source" 1 "$LB" sync ./c ./cbk
contains "sync says why" "$ERR" "SHA-256"
[ "$(cat "cbk/store/$CID".*)" = aaa ] && pass "backup kept" || fail "backup kept"
printf bbb >"$CBODY"

# An incomplete source listing deletes nothing.
if [ "$(id -u)" -ne 0 ]; then
    chmod 000 "c/meta/${CID:32:2}/${CID:34:2}"
    expect "sync with an unreadable source shard" 1 "$LB" sync ./c ./cbk --delete -n
    chmod 755 "c/meta/${CID:32:2}/${CID:34:2}"
    case "$OUT" in
        *"would delete"*) fail "nothing to delete" "$OUT" ;;
        *) pass "nothing to delete" ;;
    esac
    # Bodies that cannot be looked at are not missing ones.
    chmod 400 "c/store/${CID:32:2}/${CID:34:2}"
    expect "sync with a body shard it cannot look into" 1 "$LB" sync ./c ./cbk --delete -n
    chmod 755 "c/store/${CID:32:2}/${CID:34:2}"
    case "$OUT" in
        *"would delete"*|*"would copy"*) fail "nothing to change" "$OUT" ;;
        *) pass "nothing to change" ;;
    esac
fi

# Metadata of a newer LiteBlob in the backup is neither damaged nor replaced.
CMETA="cbk/meta/$CID.ini"
cp "$CMETA" newer.ini
sed 's/^format=2$/format=3\
extra_field=kept/' newer.ini >"$CMETA"
cp "$CMETA" newer-expected.ini
expect "sync to a backup with newer metadata" 1 "$LB" sync ./c ./cbk
contains "it says to update" "$ERR" "newer LiteBlob"
cmp -s "$CMETA" newer-expected.ini && pass "newer metadata kept" || fail "newer metadata kept"
expect "gc keeps its bodies" 1 "$LB" gc --store cbk/store --meta cbk/meta --min-age 0
cmp -s "$CMETA" newer-expected.ini && pass "and its metadata" || fail "and its metadata"
cp newer.ini "$CMETA"

# A dry run to a backup it cannot look at is no plan for a new one.
if [ "$(id -u)" -ne 0 ]; then
    chmod 400 cbk
    expect "dry run to a backup it cannot look into" 1 "$LB" sync ./c ./cbk -n
    chmod 755 cbk
    contains "it says why" "$ERR" "cbk/store"
fi
printf x >notadir
expect "dry run to a file" 1 "$LB" sync ./c ./notadir -n
# Half a store is no new one, in a dry run either.
mv cbk/store cbk-bodies
expect "dry run to metadata without bodies" 1 "$LB" sync ./c ./cbk -n
expect "and the sync itself" 1 "$LB" sync ./c ./cbk
mv cbk-bodies cbk/store
expect "dry run to a new directory" 0 "$LB" sync ./c ./new/backup -n
[ ! -e new ] && pass "nothing made" || fail "nothing made"

# A body an interrupted write left behind is never listed, and gc removes it.
STRAY="c/store/${CID:32:2}/${CID:34:2}/$CID.00000000000000aa"
printf half >"$STRAY"
expect "gc dry run" 0 "$LB" gc --store c/store --meta c/meta --min-age 0 -n
contains "gc dry run names the body" "$OUT" "would remove $CID.00000000000000aa"
[ -f "$STRAY" ] && pass "gc dry run removes nothing" || fail "gc dry run removes nothing"
expect "gc leaves young bodies" 0 "$LB" gc --store c/store --meta c/meta
[ -f "$STRAY" ] && pass "young body kept" || fail "young body kept"
expect "gc" 0 "$LB" gc --store c/store --meta c/meta --min-age 0
contains "gc sums up" "$OUT" "2 bodies, 1 unused (4 bytes) removed"
[ ! -f "$STRAY" ] && [ "$(cat "$CBODY")" = bbb ] && pass "gc removed only the unused body" || fail "gc removed only the unused body"
expect "gc of a missing store" 3 "$LB" gc --store nowhere/store --meta nowhere/meta
[ ! -d nowhere ] && pass "gc creates nothing" || fail "gc creates nothing"
expect "gc with a bad age" 2 "$LB" gc --min-age soon

# Bodies next to the wrong metadata look unused: nothing opens such a pair.
mkdir -p empty
for TAGS in empty cbk/missing a/meta; do
    expect "gc with metadata $TAGS refused" 1 "$LB" gc --store c/store --meta "$TAGS" --min-age 0 -n
    contains "gc names the metadata $TAGS" "$ERR" "$TAGS"
    expect "serve with metadata $TAGS refused" 1 limited "$LB" serve --store c/store --meta "$TAGS" --port 0
    printf '[liteblob]\nstore = c/store\nmeta = %s\n' "$TAGS" >pair.ini
    expect "sync with metadata $TAGS refused" 1 "$LB" sync pair.ini ./cbk --delete -n
done
[ ! -e cbk/missing ] && [ -z "$(ls empty)" ] && pass "refusing creates nothing" || fail "refusing creates nothing"

# Metadata that was cut short is an error, not a missing object.
CMETA="c/meta/${CID:32:2}/${CID:34:2}/$CID.ini"
cp "$CMETA" whole.ini
for LINES in 0 3; do
    awk -v n="$LINES" 'NR <= n' whole.ini >"$CMETA"
    expect "gc with $LINES lines of metadata" 1 "$LB" gc --store c/store --meta c/meta --min-age 0
    expect "sync with $LINES lines of metadata" 1 "$LB" sync ./c ./cbk --delete
done
cp whole.ini "$CMETA"
[ "$(cat "$CBODY")" = bbb ] && [ -f "$(ls "cbk/store/$CID".*)" ] && pass "both copies kept" || fail "both copies kept"

# Restored metadata without the id: adopt pairs it again.
cp -R c/meta restored
printf 'another\n' >restored/.store-id
expect "restored metadata refused" 1 "$LB" gc --store c/store --meta restored -n
contains "refusal names adopt" "$ERR" "liteblob adopt"
expect "adopt" 0 "$LB" adopt --store c/store --meta restored
expect "adopted store opens" 0 "$LB" gc --store c/store --meta restored -n
contains "adopted store has its object" "$OUT" "1 bodies, 0 unused"
expect "adopt of a missing directory" 3 "$LB" adopt --store c/store --meta nowhere
expect "adopt back" 0 "$LB" adopt --store c/store --meta c/meta

# The two directories the wrong way round, given twice, or another name for
# the fs plugin: nothing is deleted, nothing is made.
printf '[liteblob]\nstore = c/meta\nmeta = c/store\n' >swapped.ini
expect "sync from swapped directories" 1 "$LB" sync swapped.ini ./cbk --delete -n
expect "adopt of swapped directories" 1 "$LB" adopt --store c/meta --meta c/store
for TAGS in c/store ./c/store c/store/../store; do
    expect "gc with the bodies as metadata $TAGS" 1 "$LB" gc --store c/store --meta "$TAGS" --min-age 0 -n
done
for FS in fs libfs-liteblob.so; do
    printf '[liteblob]\nplugin = %s\nstore = typo/store\nmeta = typo/meta\n' "$FS" >typo.ini
    expect "sync from a missing $FS store" 3 "$LB" sync typo.ini ./cbk --delete -n
    expect "sync to a missing $FS store, dry" 0 "$LB" sync ./cbk typo.ini -n
    [ ! -e typo ] && pass "$FS store not made" || fail "$FS store not made"
done

# A source that fails while sync asks for the objects to delete.
if command -v python3 >/dev/null; then
    cat >broken.py <<'EOF'
import http.server
import sys

from serve import serve


class Source(http.server.BaseHTTPRequestHandler):
    seen = 0

    def log_message(self, *args):
        pass

    def answer(self, status, data=b""):
        self.send_response(status)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        self.answer(200, b"{}" if self.path.startswith("/_/") else b'{"objects":[],"damaged":[],"next":null}')

    def do_HEAD(self):
        Source.seen += 1
        self.answer(404 if Source.seen == 1 else 500)


serve(sys.argv[1], Source)
EOF
    env -u LITEBLOB_TOKEN "$LB" sync ./cbk ./two >/dev/null
    start two.log --store two/store --meta two/meta
    TWO=$!
    echo second | env -u LITEBLOB_TOKEN "$LB" put - --url "http://127.0.0.1:$PORT" >/dev/null
    kill "$TWO" && wait "$TWO" 2>/dev/null
    source_server broken.py
    expect "sync from a failing source" 1 env -u LITEBLOB_TOKEN "$LB" sync "http://127.0.0.1:$PORT" ./two --delete
    contains "it deletes nothing" "$OUT" " 0 deleted"
    contains "it says so" "$ERR" "not deleting 2 objects"
fi

# Metadata without its body is no object, on either side of a sync.
nt() { env -u LITEBLOB_TOKEN "$@"; }
start lost.log --store lost/store --meta lost/meta
LPID=$!
LURL="http://127.0.0.1:$PORT"
A="$(printf aaa | nt "$LB" put - --url "$LURL")"
kill "$LPID" && wait "$LPID" 2>/dev/null
nt "$LB" sync ./lost ./lostbk >/dev/null
LOST="$(find lost/store -name "$A.*")"
start lostbk.log --store lostbk/store --meta lostbk/meta
BURL="http://127.0.0.1:$PORT"
B="$(printf only-here | nt "$LB" put - --url "$BURL")"
start lost2.log --store lost/store --meta lost/meta
LURL="http://127.0.0.1:$PORT"
mv "$LOST" lost.body
expect "sync from a damaged server" 1 nt "$LB" sync "$LURL" "$BURL" --delete
contains "it names the object" "$ERR" "$A: "
contains "it deletes nothing" "$OUT" " 0 deleted, 0 unchanged"
expect "what it did not have stays" 0 nt "$LB" get "$B" --url "$BURL"
mv lost.body "$LOST"
BACKUP="$(find lostbk/store -name "$A.*")"
printf a >"$BACKUP"
expect "sync to a damaged server" 0 nt "$LB" sync "$LURL" "$BURL"
contains "it repairs the object" "$OUT" "damaged in the destination"
expect "the backup is whole" 0 nt "$LB" get "$A" --url "$BURL"
[ "$OUT" = aaa ] && pass "with its body" || fail "with its body" "$OUT"
rm "$(find lostbk/store -name "$B.*")"
expect "damaged, and nothing to repair it with" 1 nt "$LB" sync "$LURL" "$BURL" --delete
contains "it is named" "$ERR" "$B: "

# An empty source has to be a store before everything goes.
mkdir -p unmounted/store unmounted/meta
expect "sync from directories never used" 1 "$LB" sync ./unmounted ./c --delete -n
contains "it asks about the volume" "$ERR" "mounted"
contains "it would delete nothing" "$OUT" " 0 deleted"
expect "adopt them" 0 "$LB" adopt --store unmounted/store --meta unmounted/meta
expect "adopt them again" 0 "$LB" adopt --store unmounted/store --meta unmounted/meta
contains "it says so" "$OUT" "nothing was changed"
expect "sync from an empty store" 0 "$LB" sync ./unmounted ./c --delete -n
contains "it would delete" "$OUT" "would delete"

# Someone else writes to the destination while a sync runs: that stays.
if command -v python3 >/dev/null; then
    cat >between.py <<'EOF'
import http.server
import sys
import urllib.request

from serve import serve

port_file, source, destination, empty = sys.argv[1:5]


class Source(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def answer(self, status, data=b"", headers=()):
        self.send_response(status)
        for name, value in headers:
            if name.lower().startswith(("x-tag-", "etag", "repr-", "content-", "last-")):
                self.send_header(name, value)
        if not headers:
            self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_GET(self):
        if empty == "yes" and not self.path.startswith("/_/"):
            return self.answer(200, b'{"objects":[],"damaged":[],"next":null}')
        # Servers that refuse the check for damaged bodies, or ignore it.
        path = self.path
        if empty in ("refuses", "ignores") and "check=body" in path:
            if empty == "refuses":
                return self.answer(400)
            path = path.replace("&check=body", "")
        if empty == "repair" and len(path) == 37:
            put = urllib.request.Request(destination + path, b"newest", method="PUT")
            urllib.request.urlopen(put).close()
        with urllib.request.urlopen(source + path) as r:
            self.answer(200, r.read(), r.getheaders() if len(path) == 37 else ())

    def do_HEAD(self):
        put = urllib.request.Request(destination + self.path, b"new", {"x-tag-kind": "new"}, method="PUT")
        urllib.request.urlopen(put).close()
        if empty == "yes":
            return self.answer(404)
        with urllib.request.urlopen(urllib.request.Request(source + self.path, method="HEAD")) as r:
            self.answer(200, headers=r.getheaders())


serve(port_file, Source)
EOF
    # between <how>: a source in front of $LURL that writes to $DURL.
    between() {
        source_server between.py "$LURL" "$DURL" "$1"
        XURL="http://127.0.0.1:$PORT"
    }
    # A plain body of an earlier version, adopted.
    mkdir -p plain/store plain/meta
    printf old >"plain/store/$A"
    "$LB" adopt --store plain/store --meta plain/meta >/dev/null
    start plain.log --store plain/store --meta plain/meta
    DURL="http://127.0.0.1:$PORT"
    between yes
    expect "delete what was just replaced (plain)" 1 nt "$LB" sync "$XURL" "$DURL" --delete
    contains "it says so" "$ERR" "during the sync"
    expect "delete what was just replaced" 1 nt "$LB" sync "$XURL" "$DURL" --delete
    expect "the new object is there" 0 nt "$LB" get "$A" --url "$DURL"
    [ "$OUT" = new ] && pass "as it was written" || fail "as it was written" "$OUT"
    printf aaa | nt "$LB" put - --id "$A" -t kind=old --url "$DURL" >/dev/null
    between no
    expect "retag what was just replaced" 1 nt "$LB" sync "$XURL" "$DURL"
    expect "the new tags are there" 0 nt "$LB" head "$A" --url "$DURL"
    contains "not those of the source" "$OUT" "kind: new"
    # Someone else repairs a damaged object first: theirs stays.
    printf broken | nt "$LB" put - --id "$A" --url "$DURL" >/dev/null
    rm "$(find plain/store -name "$A.*")"
    between repair
    expect "repair what was just repaired" 1 nt "$LB" sync "$XURL" "$DURL"
    contains "it says that it changed" "$ERR" "during the sync"
    expect "the other repair is there" 0 nt "$LB" get "$A" --url "$DURL"
    [ "$OUT" = newest ] && pass "as it was repaired" || fail "as it was repaired" "$OUT"
    # A source that cannot tell damaged objects is refused.
    echo extra | nt "$LB" put - --url "$DURL" >/dev/null
    for HOW in refuses ignores; do
        between "$HOW"
        expect "a source that $HOW the check is refused" 1 nt "$LB" sync "$XURL" "$DURL" --delete
        contains "it says why ($HOW)" "$ERR" "cannot look at the bodies"
    done
    # Without anyone in between, a plain object goes like any other.
    rm -rf plain2 && mkdir -p plain2/store plain2/meta
    printf old >"plain2/store/$A"
    "$LB" adopt --store plain2/store --meta plain2/meta >/dev/null
    start plain2.log --store plain2/store --meta plain2/meta
    expect "delete a plain object" 0 nt "$LB" sync ./unmounted "http://127.0.0.1:$PORT" --delete
    contains "it is gone" "$OUT" " 1 deleted"
fi

# A server that ignores content types: every sync but the first copies nothing.
for MODE in off sniff; do
    start "t-$MODE.log" --store "t-$MODE/store" --meta "t-$MODE/meta" --content-type "$MODE"
    TURL="http://127.0.0.1:$PORT"
    env -u LITEBLOB_TOKEN "$LB" sync ./c "$TURL" >/dev/null
    expect "sync to --content-type $MODE" 0 env -u LITEBLOB_TOKEN "$LB" sync ./c "$TURL"
    contains "sync to --content-type $MODE settles" "$OUT" "0 copied"
done
start keep.log --store k/store --meta k/meta
KPID=$!
env -u LITEBLOB_TOKEN "$LB" put --id "$CID" --type text/x-kept aaa.txt --url "http://127.0.0.1:$PORT" >/dev/null
kill "$KPID" && wait "$KPID" 2>/dev/null
start keep2.log --store k/store --meta k/meta --content-type off
expect "sync from --content-type off" 0 env -u LITEBLOB_TOKEN "$LB" sync "http://127.0.0.1:$PORT" ./kbk
expect "and again" 0 env -u LITEBLOB_TOKEN "$LB" sync "http://127.0.0.1:$PORT" ./kbk
contains "sync from --content-type off settles" "$OUT" "1 unchanged"
contains "the stored type came through" "$(cat "kbk/meta/$CID.ini")" "text/x-kept"

# get -o keeps the file it would replace when writing fails.
# (ulimit -f 1: files up to 512 bytes, room for the error message only.)
head -c 4000 /dev/zero >zeros.bin
GID="$("$LB" put zeros.bin)"
printf keep >kept.out
( trap '' XFSZ; ulimit -f 1; "$LB" get "$GID" -o kept.out >get.err 2>&1 )
[ $? -ne 0 ] && pass "get -o write failure exits non-zero" || fail "get -o write failure exits non-zero"
contains "get -o says why" "$(cat get.err)" "cannot write"
[ "$(cat kept.out)" = keep ] && pass "get -o keeps the old file" || fail "get -o keeps the old file" "$(cat kept.out)"

# A result that cannot be written is an error, and the upload is not lost.
echo log >line.txt
( head -c 1015 /dev/zero; trap '' XFSZ; ulimit -f 1; "$LB" put line.txt --print-url ) >short.out 2>short.err
[ $? -ne 0 ] && pass "put without its output fails" || fail "put without its output fails"
SID="$(sed -n 's/.*stored as \([0-9a-f-]*\),.*/\1/p' short.err)"
expect "put names the object it stored" 0 "$LB" get "$SID"
[ "$OUT" = log ] && pass "that object is whole" || fail "that object is whole" "$OUT"
( head -c 1015 /dev/zero; trap '' XFSZ; ulimit -f 1; "$LB" ls ) >short.out 2>short.err
[ $? -ne 0 ] && pass "ls without its output fails" || fail "ls without its output fails"

# --- Plugin search ----------------------------------------------------------

if [ -n "$MEM" ]; then
    case "$(uname -s)" in
        Darwin) MEMLIB=libmem-liteblob.dylib ;;
        *) MEMLIB=libmem-liteblob.so ;;
    esac
    mkdir -p plugins inst/bin inst/lib real/bin real/lib home/bin home/lib
    cp "$MEM" "plugins/$MEMLIB"

    "$LB" serve --plugin mem --port 0 >nolib.log 2>&1
    [ $? -ne 0 ] && pass "plugin not found fails" || fail "plugin not found fails"
    contains "plugin not found says where" "$(cat nolib.log)" "$MEMLIB"

    start p1.log --plugin mem --plugin-path "$WORK/nowhere:$WORK/plugins"
    expect "plugin from --plugin-path" 0 "$LB" ls --url "http://127.0.0.1:$PORT"
    contains "plugin from --plugin-path loaded" "$(cat p1.log)" "$WORK/plugins/$MEMLIB"

    export LITEBLOB_PLUGIN_PATH="$WORK/plugins"
    start p3.log --plugin mem
    unset LITEBLOB_PLUGIN_PATH
    contains "plugin from LITEBLOB_PLUGIN_PATH" "$(cat p3.log)" "$WORK/plugins/$MEMLIB"

    # Installed together: <prefix>/bin/liteblob finds <prefix>/lib.
    cp "$LB" inst/bin/liteblob
    cp "$MEM" "inst/lib/$MEMLIB"
    LB_SAVED="$LB"
    LB="$WORK/inst/bin/liteblob"
    start p4.log --plugin mem
    contains "plugin next to liteblob" "$(cat p4.log)" "/inst/lib/$MEMLIB"

    # Started through a link (a package manager's bin): the link's lib counts.
    cp "$LB_SAVED" real/bin/liteblob
    ln -s "$WORK/real/bin/liteblob" home/bin/liteblob
    cp "$MEM" "home/lib/$MEMLIB"
    LB="$WORK/home/bin/liteblob"
    start p5.log --plugin mem
    contains "plugin next to a linked liteblob" "$(cat p5.log)" "/home/lib/$MEMLIB"
    LB="$LB_SAVED"
fi

# --- Without checksums ------------------------------------------------------

# Tags never go to another body of the same size, whichever is newer.
start nsrc.log --store nsrc/store --meta nsrc/meta --checksum none
NSRC="http://127.0.0.1:$PORT"
start ndst.log --store ndst/store --meta ndst/meta
NDST="http://127.0.0.1:$PORT"
printf FIRST | nt "$LB" put - --id "$CID" -t name=first --url "$NSRC" >/dev/null
sleep 0.05
printf OTHER | nt "$LB" put - --id "$CID" -t name=other --url "$NDST" >/dev/null
expect "sync without checksums" 0 nt "$LB" sync "$NSRC" "$NDST"
contains "it copies" "$OUT" "1 copied"
expect "get the copy" 0 nt "$LB" get "$CID" --url "$NDST"
[ "$OUT" = FIRST ] && pass "body and tags are of one object" || fail "body and tags are of one object" "$OUT"
expect "sync again" 0 nt "$LB" sync "$NSRC" "$NDST"
contains "nothing to do" "$OUT" "1 unchanged"

# A pipe is read as it fills, not in whole buffers.
(printf '%600s' x; sleep 0.2; echo end) | nt "$LB" put - --url "$NDST" >slow.id
expect "a pipe with pauses" 0 nt "$LB" get "$(cat slow.id)" --url "$NDST"
contains "arrives whole" "$OUT" "end"

# --- Sources that are not marked --------------------------------------------

# Bodies with only some of their metadata: copied from, never deleted by.
cp -R ndst part
rm part/store/.store-id part/meta/.store-id "part/meta/$CID.ini"
expect "sync from an unmarked source" 0 nt "$LB" sync ./part "$NDST" -n
expect "but not with --delete" 1 nt "$LB" sync ./part "$NDST" --delete
contains "it says why" "$ERR" "not marked as one store"
contains "nothing is deleted" "$OUT" " 0 deleted"
# The same with the marking interrupted.
sed 's/-store$/-store-new/' ndst/store/.store-id >part/store/.store-id
expect "nor when marking it was interrupted" 1 nt "$LB" sync ./part "$NDST" --delete
expect "the object is there" 0 nt "$LB" get "$CID" --url "$NDST"

# --- Sources that lose their data --------------------------------------------

# Servers say it as well: one that only reads empty directories, one whose
# plugin keeps no marks, and one whose volume goes while it runs.
mkdir -p mnt/store mnt/meta
start mnt.log --store mnt/store --meta mnt/meta -o readonly=true
expect "a read-only server of nothing deletes nothing" 1 nt "$LB" sync "http://127.0.0.1:$PORT" "$NDST" --delete
contains "it says why" "$ERR" "is its volume mounted?"
contains "nothing is deleted" "$OUT" " 0 deleted"
start gone.log --store gone/store --meta gone/meta --cache 0
GURL="http://127.0.0.1:$PORT"
expect "an empty store is one" 0 nt "$LB" sync "$GURL" "$NDST" --delete -n
contains "and would delete" "$OUT" "would delete $CID"
mv gone gone.away
mkdir -p gone/store gone/meta
expect "a server without its volume deletes nothing" 1 nt "$LB" sync "$GURL" "$NDST" --delete
contains "it says why" "$ERR" "is a volume gone?"
expect "the object is still there" 0 nt "$LB" get "$CID" --url "$NDST"

# Metadata that was moved among the bodies: no reason to delete the object.
cp -R ndst mixed
mv "mixed/meta/$CID.ini" mixed/store/
expect "metadata among the bodies deletes nothing" 1 nt "$LB" sync ./mixed "$NDST" --delete
contains "it names the file" "$ERR" "mixed/store/$CID.ini"
expect "nor does gc" 1 "$LB" gc --store mixed/store --meta mixed/meta --min-age 0
expect "the object is there after all" 0 nt "$LB" get "$CID" --url "$NDST"
SHORT="${MEM/test-mem/test-mem-short}" # It keeps no marks.
if [ -n "$MEM" ] && [ -f "$SHORT" ]; then
    start marks.log --plugin "$SHORT" --store marks-store --meta marks-meta
    expect "a plugin without marks deletes nothing" 1 nt "$LB" sync "http://127.0.0.1:$PORT" "$NDST" --delete
fi

# --- fs depth ---------------------------------------------------------------

OLD=97d861e6-ac71-4e6e-8ff9-1fb4c4991540
mkdir -p v1/store v1/tags
echo "from before" >v1/store/$OLD
printf '[tags]\nkind = old\n' >v1/tags/$OLD.ini
expect "metadata in tags is named" 1 "$LB" gc --store v1/store --meta v1/meta
contains "it says to rename it" "$ERR" "rename it"
mv v1/tags v1/meta
expect "a store without marks does not open" 1 "$LB" gc --store v1/store --meta v1/meta
contains "it names adopt" "$ERR" "liteblob adopt"
expect "adopt with another depth" 1 "$LB" adopt --store v1/store --meta v1/meta -o depth=2
expect "adopt from settings" 0 env LITEBLOB_STORE=v1/store LITEBLOB_META=v1/meta "$LB" adopt
expect "the adopted store opens" 0 "$LB" gc --store v1/store --meta v1/meta -n
contains "with its object" "$OUT" "1 bodies, 0 unused"

# Another depth: sync into a new store.
printf '[liteblob]\nstore = v2/store\nmeta = v2/meta\n[plugin.fs]\ndepth = 2\n' >v2.ini
expect "sync to a store of another depth" 0 "$LB" sync ./v1 v2.ini
[ -f v2/meta/15/40/$OLD.ini ] && pass "in shard folders" || fail "in shard folders"
expect "and again" 0 "$LB" sync ./v1 ./v2 --delete
contains "nothing differs" "$OUT" "1 unchanged"

echo
echo "$PASSED passed, $FAILED failed"
[ "$FAILED" -eq 0 ]
