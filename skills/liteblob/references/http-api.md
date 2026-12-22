# LiteBlob HTTP API

Plain HTTP/1.1, keep-alive. Objects are addressed by UUID at `/<uuid>`; everything under `/_/` is the server's own.

## Requests

| Request | Success | Notes |
|---|---|---|
| `POST /` | `201 Created`, `Location: /<uuid>`, `ETag`, `Repr-Digest` | Creates an object with a new UUIDv7. With `Accept: application/json` the body is the object's metadata. |
| `PUT /<uuid>` | `201 Created` (new) or `204 No Content` (replaced); `200` with JSON metadata when replaced with `Accept: application/json` | Creates or replaces body, type, encoding, filename **and tags** (what is not sent is dropped). `If-None-Match: *` makes it create-only (`412` when the object exists); `If-Match: <etag>` replaces only that version. |
| `GET /<uuid>` | `200 OK`, or `206 Partial Content` for a range | Streams the body with `Content-Type`, `Content-Length`, `ETag`, `Repr-Digest`, `Last-Modified`, `Accept-Ranges: bytes`, one `x-tag-<name>` header per tag and, for an object with a filename, `Content-Disposition`. |
| `HEAD /<uuid>` | `200 OK` | The same headers as `GET`, no body. |
| `PATCH /<uuid>` | `204 No Content`, or `200` with JSON metadata when `Accept: application/json` | Changes tags only: `x-tag-k: v` sets `k`, an empty `x-tag-k:` removes it, other tags stay. Honors `If-Match`. |
| `DELETE /<uuid>` | `204 No Content` | `404` when missing. Honors `If-Match`. |
| `GET /` | `200 OK` | Lists objects, oldest first (see Listing). |
| `GET /_/health` | `200`, `{"status":"ok"}` | Never needs the token; for load balancers and health checks. |
| `GET /_/info` | `200`, JSON | `{"name":"liteblob","version":…,"plugin":{"name":…,"version":…},"limits":{"object":…,"tags":…,"tag_name":…,"tag_value":…},"checksum":…,"content_type":…}` |
| `GET /_/check` | `200`, `{"complete":true}` | Confirms that the store is still the one the server opened and that every file is in its place, by listing all bodies. `501` for a store without marks, `500` when something is missing or misplaced. `liteblob sync --delete` asks it before it deletes anything. |

## Request headers

| Header | Used by | Meaning |
|---|---|---|
| `Authorization: Bearer <token>` | all but `/_/health` | Required when the server runs with a token; otherwise `401`. |
| `Content-Type` | `POST`, `PUT` | Stored and served back. Missing, or curl's default `application/x-www-form-urlencoded`, counts as no type (served as `application/octet-stream`, or guessed when the server runs with `--content-type sniff`). |
| `Content-Encoding` | `POST`, `PUT` | Stored and served back as is (e.g. `gzip`); the server never decodes. |
| `Content-Disposition` | `POST`, `PUT` | Only its filename counts: `attachment; filename="report.pdf"`, or `filename*=UTF-8''r%C3%A9sum%C3%A9.pdf` for other characters than ASCII (raw UTF-8 in `filename` works, too). See Filenames. |
| `Content-Length` or `Transfer-Encoding: chunked` | `POST`, `PUT` | Either works; chunked uploads stream data of unknown size. |
| `Expect: 100-continue` | `POST`, `PUT` | Honored; a request that would be refused (too large, no token) is answered before the body is sent. |
| `x-tag-<name>: <value>` | `POST`, `PUT`, `PATCH` | Tags; see Tags. |
| `Range: bytes=a-b` | `GET` | One range: `bytes=0-1023`, `bytes=1024-`, `bytes=-500` (last 500). Several ranges, or one that does not parse, are answered with the whole object (`200`). |
| `If-Range` | `GET` | With `Range`: the range only if the ETag still matches, else the whole object. A date always gives the whole object (two versions can share one), so resume with the ETag. |
| `Content-Digest: sha-256=:<base64>:` | `POST`, `PUT` | The body's expected SHA-256 (RFC 9530): `400` and nothing stored when the body has another. |
| `If-None-Match`, `If-Modified-Since` | `GET`, `HEAD` | `304 Not Modified` when unchanged. |
| `If-Match` | `PUT`, `PATCH`, `DELETE` | `412 Precondition Failed` unless the current ETag matches. |
| `If-None-Match: *` | `PUT` | Create-only. |
| `Accept: application/json` | `POST`, `PUT`, `PATCH`, `GET /` | Metadata (or a JSON listing) in the answer. |

## Tags

- `x-tag-<name>: <value>`. Names and values: 1 to 64 characters from `[A-Za-z0-9_-]`, not starting with `-`; at most 32 tags per object. A server may be configured with lower limits (`GET /_/info` shows them). Violations are `400`.
- Tag names ignore case, like header names: they are stored and answered lowercase, so `x-tag-Album` and `x-tag-album` set the same tag, and `?tag.Album=` filters on it. Values keep their case.
- An empty value means "remove" in `PATCH`. In `curl`, send an empty header with a semicolon: `-H 'x-tag-draft;'`.

## Filenames

- An optional name of 1 to 255 bytes of UTF-8. A path in front of it is dropped; control characters, a name such as `..` or a malformed header are `400`, and nothing is stored.
- `GET` and `HEAD` send it back as `Content-Disposition: inline; filename="report.pdf"`, with `filename*` added when the name needs it. The server alone chooses `inline` or `attachment` (see Response safety headers), whatever the upload said.
- In JSON metadata it is `filename`, plain UTF-8.
- `PATCH` cannot change it, and `PUT` without the header removes it. Names need not be unique, and listings cannot be filtered by them: use a tag for that.

## ETags and conditional requests

- The ETag is the object's version in quotes, 16 hex digits (`"4f1c2a9e0b7d3e65"`), new with every write: `PUT` and `PATCH` both change it.
- The body's SHA-256 is in `Repr-Digest: sha-256=:<base64>:` and in the JSON metadata (`sha256`, hex), unless the server runs with `--checksum none`.
- Optimistic concurrency: read the ETag with `HEAD`, then `PUT`/`PATCH`/`DELETE` with `If-Match: <etag>`; `412` means someone changed it meanwhile, tags included.
- Repair: `PUT` with `If-Match: "damaged"` replaces an object only while it is damaged (see `check=body`), else `412`.

## Listing

`GET /` lists objects oldest first (UUIDv7 order).

| Query | Meaning |
|---|---|
| `limit=N` | At most N objects in this page. |
| `after=<uuid>` | Start after this id (the cursor for the next page). |
| `tag.<name>=<value>` | Only objects with that tag; repeatable, all must match. |
| `format=json` | JSON, same as `Accept: application/json`. |
| `check=body` | With JSON: look at the body of every object, too. Objects whose metadata is unreadable, or whose body is missing or of another size, are then listed by id in `"damaged":[…]` instead of among the objects. When the storage cannot answer for one, the whole request fails with `500`. |

- Plain text (default): one id per line.
- JSON: `{"objects":[<metadata>,…],"next":"<uuid>"}`; `next` is present when there may be more.
- Both carry `Link: </?after=<uuid>&limit=N>; rel="next"` when there is a next page. Keep requesting with `after=<next>` until there is no `next`.
- On most storage the first page reads the whole store and the next ones are cheap, so walk a store by following `next`, not by asking for the first page again. Objects created or removed through this server between two pages show on the pages still to come; changes that reach the storage another way can take up to a minute.

Object metadata JSON:

```json
{"id":"0190f5e2-7c3a-7d1e-9b2a-5c6d7e8f3fa1","size":48213,"content_type":"image/jpeg","content_encoding":"gzip","filename":"photo.jpg","created":"2026-07-14T09:12:03.120Z","modified":"2026-07-14T09:12:03.120Z","sha256":"e3464320…","version":"4f1c2a9e0b7d3e65","tags":{"album":"summer"}}
```

`content_encoding` and `filename` appear only when set, `sha256` only when the server stores checksums.

## Response safety headers

Every object is served with `X-Content-Type-Options: nosniff` and `Content-Security-Policy: default-src 'none'; style-src 'unsafe-inline'; sandbox`. HTML, SVG, XML and script types (configurable with `--attachment-types`) also get `Content-Disposition: attachment`, so browsers download them instead of rendering them.

## Errors

Errors are `application/problem+json` (RFC 9457):

```json
{"type":"about:blank","title":"Not Found","status":404,"detail":"no object 0190f5e2-…"}
```

| Status | When |
|---|---|
| `400 Bad Request` | Not a UUID, bad tag or filename, malformed request. |
| `401 Unauthorized` | Token required and missing or wrong. |
| `404 Not Found` | No such object. |
| `405 Method Not Allowed` | E.g. `POST /<uuid>` or `OPTIONS`. |
| `412 Precondition Failed` | `If-Match` / `If-None-Match: *` did not hold. |
| `413 Payload Too Large` | Body over the server's `--limit`. |
| `416 Range Not Satisfiable` | Range beyond the end. |
| `500 Internal Server Error` | Storage failure, damaged metadata, a body that is missing or of the wrong size, or an object stored by a newer LiteBlob (nothing changes it until LiteBlob is updated); details in the server log. |

## curl cheat sheet

```bash
B=http://127.0.0.1:8081
AUTH=(-H "Authorization: Bearer $LITEBLOB_TOKEN")      # when a token is set

# create, capture the id from Location
id=$(curl -fsS "${AUTH[@]}" --data-binary @photo.jpg -H 'Content-Type: image/jpeg' \
       -H 'x-tag-album: summer' -o /dev/null -w '%header{location}' "$B/" | tr -d /)

curl -fsS "${AUTH[@]}" -o downloaded.jpg "$B/$id"                    # read
curl -fsS "${AUTH[@]}" -I "$B/$id"                                   # metadata only
curl -fsS "${AUTH[@]}" -r 0-1023 -o start.bin "$B/$id"               # first KiB
curl -fsS "${AUTH[@]}" -X PUT --data-binary @new.jpg -H 'Content-Type: image/jpeg' "$B/$id"
curl -fsS "${AUTH[@]}" -X PATCH -H 'x-tag-album: autumn' -H 'x-tag-draft;' "$B/$id"
curl -fsS "${AUTH[@]}" -X DELETE "$B/$id"
curl -fsS "${AUTH[@]}" "$B/?format=json&tag.album=summer&limit=100"
curl -fsS "$B/_/health"
```

`%header{location}` needs curl 7.84 or newer; otherwise use `-i` and read the `Location` header, or `Accept: application/json` and read `id` from the body.
