# libliteblob (C++20)

The release packages (not Homebrew, Scoop or npm, which carry only the tool) install `libliteblob.a`, the headers under `include/liteblob/`, a pkg-config file and a CMake package. The library needs Boost 1.81+ headers (Beast, Asio) at build time and nothing at run time. Every header is documented in place (Doxygen).

```cmake
find_package(LiteBlob REQUIRED)
target_link_libraries(app PRIVATE LiteBlob::liteblob)
```

```bash
c++ -std=c++20 app.cpp $(pkg-config --cflags --libs liteblob)
```

`#include <liteblob/liteblob.hpp>` brings in everything below.

## Results, not exceptions

Every call returns `liteblob::result<T>` (or `result<void>`):

```cpp
auto r = st->head(id);
if (!r) {
  if (r.code() == liteblob::errc::not_found) { /* ... */ }
  std::cerr << r.err().what() << "\n";   // the reason
}
liteblob::object_info info = st->head(id).value();   // value() throws instead
```

`errc` values: `invalid`, `not_found`, `exists`, `too_large`, `precondition`, `denied`, `unsupported`, `io`, `damaged`, `too_new`, `internal` (each maps to an HTTP status in the server).

## The store, in-process

```cpp
liteblob::config cfg;            // all settings with their defaults
cfg.store = "data/store";
cfg.meta = "data/meta";
cfg.limit = 1ull << 30;          // largest object, bytes
cfg.log = liteblob::stdio_log(); // the library is silent unless given a sink
auto st = liteblob::store::open(cfg).value();   // std::shared_ptr<liteblob::store>, thread-safe

// Write: stream chunks into an upload, then commit (nothing is visible before).
liteblob::write_options opts;
opts.tags = {{"kind", "photo"}};
opts.content_type = "image/jpeg";
opts.filename = "photo.jpg";         // optional; UTF-8, no path
auto up = st->create(opts).value();              // new UUIDv7; st->put(id, opts, mode) for a chosen id
up.write(chunk.data(), chunk.size()).value();    // repeat; value() throws on failure
liteblob::object_info info = up.commit().value(); // id, size, sha256, times, tags
// Destroying an upload without commit() discards it (or call up.abort()).

// Read: stream chunks out of a download.
auto down = st->get(info.id).value();            // get(id, offset, length) for a range
char buf[65536];
while (std::size_t n = down.read(buf, sizeof buf).value()) { /* use buf[0..n) */ }
std::string small = st->get(info.id).value().read_all().value();

st->head(info.id);                               // metadata
st->update_tags(info.id, {{"album", "summer"}}, {"draft"});   // set, remove
st->remove(info.id);
st->list([](std::string_view id) { return true; });          // every id, in no particular order; false stops
auto page = st->list(after, 1000).value();                   // sorted ids greater than after ("" for the first page)
st->sweep();                                     // removes bodies that interrupted writes left (as `liteblob gc`)
```

- `write_mode::create` with `put` fails with `errc::exists` when the object is there.
- A `precondition` (`write_options::check`, and the last argument of `update_tags` and `remove`) receives the current metadata (or its `not_found` error) under the object's lock and returns an error (normally `errc::precondition`) to refuse the change: compare-and-swap on the ETag.
- `write_options::sniff = true` guesses a missing content type from the first bytes.
- `write_options::sha256` (hex) is the body's expected SHA-256: `commit()` fails with `errc::invalid` and stores nothing when the body has another.
- `object_info::version` changes with every write, body or tags; the ETag is made of it.
- Tag names ignore case and are stored lowercase; two names that differ only in case are an error.
- Opening the same store twice in one process shares one instance (cache, locks); an fs store is held by one process at a time (`store/.lock`).
- `config::read_only = true` only looks: nothing is created, marked or cleaned up in the storage, and changes fail with `errc::unsupported`.
- `head`, `get` and `update_tags` fail with `errc::damaged` when the metadata is unreadable or the body it names is missing or of another size (a large `get` finds out at its last `read`); `errc::io` means that the storage did not answer, which says nothing about the object. `errc::too_new` is an object stored by a newer LiteBlob: nothing reads, changes, removes or sweeps it here. `write_options::repair = true` replaces an object only while it is damaged (`put` only; `create` refuses it with `errc::invalid`). `head(id, body_check::none)` leaves out the look for the body, for listings of many objects; the other checks read the body when the storage does not tell its size, and `body_check::storage` never answers from the cache.
- A precondition holds against other processes, too, when the storage can replace and delete conditionally; it may run more than once.
- `st->marked()` tells whether the locations are marked as one store. An empty one that is not may be a volume that is not mounted. `st->confirm()` (and `client::confirm()`) checks before you delete copies elsewhere: it fails unless the store is marked, still the one that was opened, and has every file in its place.
- `store` and `meta` must be the two locations of one store; `store::open` fails with `errc::invalid` otherwise. Empty ones are marked when they are first opened; ones that hold objects but no marks open only with `read_only`. `config::adopt = true` accepts a pair by hand, as `liteblob adopt` does.
- A log sink may open other stores, but not the one whose opening calls it.
- `liteblob::new_id()` makes a UUIDv7; `liteblob::validate_uuid`, `validate_tag_name`, `validate_tag_value` (in `<liteblob/util.hpp>`) check input.
- Uploads and downloads keep the store's plugin alive; use any number of them from any threads.

## The HTTP server

```cpp
cfg.address = "0.0.0.0";
cfg.port = 0;                        // any free port
cfg.token = "secret";                // optional
liteblob::server srv(cfg, st);       // binds now; throws std::runtime_error on failure
std::cout << srv.port() << "\n";
srv.stop_on_signals();               // SIGINT, SIGTERM
srv.run();                           // blocks; srv.stop() from another thread ends it
```

## The client

```cpp
liteblob::client_config cc;
cc.url = "http://127.0.0.1:8081";    // http only
cc.token = "secret";
auto c = liteblob::client::open(cc).value();   // one kept-alive connection; one client per thread
// Reads that lose their connection are sent again; a change never is: a lost
// answer is errc::io ("may or may not have been made"), so look before retrying.

liteblob::object_info made = c.create("hello").value();
liteblob::client_write_options o;     // tags, type, encoding, plus:
o.sha256 = "…";                       // expected body SHA-256 (Content-Digest)
o.if_match = "\"" + made.version + "\"";   // only while unchanged (If-Match); put() only
c.put(made.id, "replaced", o, liteblob::write_mode::replace);

// Stream an upload of unknown size from any source; an error from it, or more
// bytes than a given size, stores nothing:
std::ifstream in("big.iso", std::ios::binary);
liteblob::client_write_options iso;
iso.tags = {{"kind", "iso"}};
c.create([&](char* buf, std::size_t cap) -> liteblob::result<std::size_t> {
  in.read(buf, static_cast<std::streamsize>(cap));
  if (in.bad()) return liteblob::fail(liteblob::errc::io, "cannot read big.iso");
  return static_cast<std::size_t>(in.gcount());   // 0 ends the body
}, std::nullopt, iso);

std::string url = c.url(made.id);    // for other HTTP clients; never holds the token
auto d = c.get(made.id).value();     // read it to the end before the next request
std::string body = d.read_all().value();

liteblob::list_query q;
q.tags = {{"kind", "photo"}};
c.list(q, [](const liteblob::object_info& o) { return true; });   // every page
liteblob::list_page page = c.list(q).value();                     // one page; page.next continues
c.update_tags(made.id, {{"album", "autumn"}});     // a 4th argument: If-Match
c.remove(made.id);                                // a 2nd argument: If-Match
```

## Writing a storage plugin

A plugin is a shared library `lib<name>-liteblob.so` (`.dylib` on macOS, `<name>-liteblob.dll` on Windows) exporting `liteblob_plugin_entry()` from the C ABI in `<liteblob/plugin.h>`. The server loads it with `--plugin <name>` (or a path) and passes `-o key=value` options; a name is looked up in `config::plugin_path` (the CLI fills it from `--plugin-path` / `LITEBLOB_PLUGIN_PATH` and `program_plugin_dirs()`, the `lib` directory next to the program), then on the system library path. Plugins store immutable bodies and one opaque metadata blob per id; LiteBlob does ids, validation, checksums, metadata format, caching and safe writes.

```cpp
#include <liteblob/plugin.hpp>

namespace sdk = liteblob::sdk;

class my_backend : public sdk::backend {
 public:
  my_backend(const sdk::host& host, const sdk::config& cfg)
      : _host(host), _bucket(cfg.option("bucket", "default")) {}   // throw to refuse

  // Bodies, addressed by id and version; they never change.
  sdk::status open_writer(std::string_view id, std::string_view version,
                          std::unique_ptr<sdk::writer>& out) override;
  sdk::status open_reader(std::string_view id, std::string_view version, std::uint64_t offset,
                          std::unique_ptr<sdk::reader>& out) override;
  sdk::status stat(std::string_view id, std::string_view version, sdk::stat_info& out) override;
  sdk::status remove_body(std::string_view id, std::string_view version) override;
  sdk::status list_bodies(const body_fn& fn) override;   // fn(id, version, mtime_ms)

  // Metadata, one blob per id.
  sdk::status read_meta(std::string_view id, std::string& meta, std::string& revision) override;
  sdk::status put_meta(std::string_view id, sdk::bytes meta, lb_put_mode mode,
                       std::string_view revision) override;
  sdk::status remove_meta(std::string_view id, std::string_view revision) override;
  sdk::status list(const std::function<bool(std::string_view)>& fn) override;

  // Optional: the same in ascending order, starting after an id.
  sdk::status list_after(std::string_view after,
                         const std::function<bool(std::string_view)>& fn) override;

  // Optional: whether no other process can write to this store. Default: false.
  bool single_writer() const override;

  // Optional: a short text kept in each of the two locations (LB_ROOT_STORE, LB_ROOT_META).
  // LiteBlob marks the two as halves of one store with it. Keep the text as it is.
  sdk::status read_store_id(lb_root root, std::string& id) override;
  sdk::status write_store_id(lb_root root, std::string_view id, lb_put_mode mode) override;

 private:
  sdk::host _host;   // _host.info("..."), warn, error: the server's log
  std::string _bucket;
};

LITEBLOB_PLUGIN(my_backend, "my", "1.0.0")
```

- LiteBlob writes a new body first, then metadata that names it, then removes the old body. So `put_meta` is the one step that publishes a write, and it must be atomic: a reader gets the old blob or the new one.
- `put_meta` with `LB_PUT_CREATE` returns `status::exists` when there is metadata. With `LB_PUT_REPLACE` and a revision (whatever `read_meta` returned, e.g. an ETag) it returns `status::conflict` when the blob has changed since; `remove_meta` with a revision does the same. Storage without conditional writes returns an empty revision, and then one server only may write to it.
- `single_writer` returns true when the plugin keeps other processes out, or when its storage has no conditional writes. LiteBlob then serves cached objects without asking; otherwise it first reads the metadata, so that a change by another server shows at once.
- `stat` must give the exact size: a body of another size than its metadata says counts as damaged. When the storage does not tell, set it to `LB_SIZE_UNKNOWN`: LiteBlob then reads the body where it has to know. Never guess, and never return `not_found` for a body that could not be looked for.
- Return `status::uncertain` when a `put_meta` may or may not have taken effect (a lost answer): LiteBlob looks before it decides. After any other error the old blob must still be there.
- A `writer` gets `write(bytes)` calls, then `commit()`, after which the whole body is stored. A writer destroyed without commit discards everything.
- Name files `sdk::body_name(id, version)` (`<uuid>.<version>`) and read them back with `sdk::parse_body_name`.
- Override `list_after` only when the storage can start a sorted listing at any id. Without it LiteBlob calls `list` for the first page and keeps the ids for the next ones.
- With `cfg.mode == LB_OPEN_READ` the store is only looked at: create, probe and clean up nothing in the constructor, and fail when there is no store.
- A `reader` fills buffers until it returns size 0.
- Every function may be called from several threads at once. Exceptions never cross the ABI: the SDK turns them into `status::internal` and a log line.
- Build it as a `MODULE` library with hidden visibility against `LiteBlob::plugin` from `find_package(LiteBlob)`: the plugin headers only, nothing to link (on macOS set `SUFFIX ".dylib"`, which LiteBlob looks for). The test program links `LiteBlob::liteblob` for the store and the conformance kit.

Test it with the conformance kit, which runs the same checks as the built-in backend passes:

```cpp
#include <liteblob/testing/conformance.hpp>

int main(int argc, char** argv) {
  liteblob::testing::add_conformance_tests("my", [] {
    liteblob::config cfg;
    cfg.plugin = "/path/to/libmy-liteblob.so";
    cfg.options["bucket"] = "test-" + liteblob::new_id();   // a fresh, empty store each time
    return cfg;
  });
  return lbtest::run(argc, argv);   // arguments filter tests by name; --list lists them
}
```

`<liteblob/testing/lbtest.hpp>` is the small test framework behind it (`LB_TEST`, `LB_CHECK`, `LB_CHECK_EQ`, `LB_REQUIRE`), usable for the plugin's own tests too.
