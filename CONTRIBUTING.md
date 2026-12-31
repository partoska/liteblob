# Contributing to LiteBlob

Thank you for your interest in contributing! Here's everything you need to get started.

## Getting Started

### Prerequisites

- A C++20 compiler: GCC 13+, Clang 17+, Xcode 16+, or MSVC 2022
- CMake 3.20+ (3.23+ to package for macOS)
- Boost 1.81+ headers (Beast and Asio): `brew install boost`,
  `sudo apt install libboost-dev`, or `mingw-w64-ucrt-x86_64-boost` in MSYS2
- Git, and bash for the scripts and the command line tests
  (Git Bash or MSYS2 on Windows)
- curl for the command line tests; with Python 3 they check more

### Building

```bash
git clone https://github.com/partoska/liteblob.git
cd liteblob

# Debug build with sanitizers and tests (recommended for development)
./build.sh -d -s -t -j 8

# The tool will be at: build/src/cli/liteblob
# (build/bin/liteblob.exe on Windows)
```

### Build options

| Flag | Description |
|------|-------------|
| `-d` | Debug build (includes debug symbols) |
| `-s` | Enable address and undefined behavior sanitizers (GCC/Clang) |
| `-t` | Build and register the tests |
| `-v` | Verbose debug logging (`DEBUG_SLOW` macro) |
| `-j N` | Use N parallel build jobs |
| `-p` | Create the installation packages in `dist/` |

### Running tests

```bash
# Debug + sanitizers build, then every test
./test.sh
# The tests of an existing build
ctest --test-dir build --output-on-failure
# Only tests whose names contain "tag"
./build/test/liteblob_http tag
```

The tests start their own servers on free ports and use temporary stores;
nothing else needs to run. `test_store.cpp` runs the plugin conformance kit
against the fs backend and an in-memory test plugin, `test_http.cpp` and
`test_client.cpp` cover the server and the client, `test_big.cpp` checks that
large objects stream in bounded memory, and `test_cli.sh` drives the
`liteblob` tool end to end.

For changes to threading or the server, also run the tests under
ThreadSanitizer: configure a separate build with
`-DCMAKE_CXX_FLAGS="-fsanitize=thread -O1"` and
`-DCMAKE_EXE_LINKER_FLAGS="-fsanitize=thread"`. For performance changes,
compare `liteblob bench` against a Release server before and after.

## Submitting Changes

1. Fork the repository and create a branch from `main`.
2. Make your changes — keep commits focused and atomic.
3. Run a debug build with sanitizers and tests (`./build.sh -d -s -t`) and verify it builds cleanly.
4. Run the tests (`./test.sh`) and verify they all pass.
5. Format your code with `clang-format` (configuration is in `.clang-format`).
6. If you changed a public header, run `./doc.sh -c`: every public declaration needs a doc comment.
7. Open a pull request with a clear description of what you changed and why.

## Code Style

- **Standard**: C++20, no compiler extensions; the copy of Bikini in `deps/` is C99 and is never edited here: change it in its repository, then run `deps/vendor.sh update bikini <version>`. CI runs `deps/vendor.sh check`.
- **Formatter**: `clang-format` (GNU style with braces on every block — run it before committing; `deps/` is skipped).
- **Naming**: `snake_case` for types, functions and variables, `_member` for private members, `UPPER_CASE` for macros and constants, `LB_` / `LITEBLOB_` prefixes for public macros.
- **Errors**: library calls return `liteblob::result<T>`; exceptions stay inside (and never cross the plugin ABI).
- **Library rules**: the library never prints (everything goes to the `config::log` sink); each public class documents whether it may be shared between threads.
- **Comments**: full sentences ending with a period. Public headers carry Doxygen comments (`@param`, `@return`, `/**< */` for members).
- **Warnings**: all warnings are errors (`-Wall -Wextra -Werror -pedantic`, `/W4 /WX` on MSVC) — fix them, don't suppress them. With GCC, set struct fields one by one rather than using designated initializers that leave fields out.
- **Headers**: every source file starts with the license header of the existing files.

## Changing the Command Line or the HTTP API

When adding or changing a command, an option or an HTTP behavior, also update:

1. `src/cli/src/` — the built-in help (`liteblob <command> --help`)
2. `test/test_cli.sh` or `test/test_http.cpp` — the tests
3. `README.md` — the usage and HTTP API sections
4. `npm/liteblob/README.md` — the quick start
5. `assets/installer/README.*.txt` — the quick start of the installers
6. `skills/liteblob/` — the agent skill and its references

## Writing a Plugin

Storage plugins live in their own repositories and build against the
installed package (`find_package(LiteBlob)`); see "Writing a plugin" in the
README. Plugins may use their own license: see
[LICENSE-EXCEPTION.txt](LICENSE-EXCEPTION.txt).

## Reporting Issues

Please use the GitHub issue tracker. Bug reports are most useful when they include:

- The version of `liteblob` (`liteblob --version`) and how you installed it
- Your operating system and architecture
- The server's settings (without the token) and plugin
- The exact command or HTTP request, and its exit status or response
- The server's log lines around the problem

## License

By contributing, you agree that your contributions will be licensed under
the GNU Affero General Public License v3.0 or later with the LiteBlob Plugin
Exception ([LICENSE.md](LICENSE.md), [LICENSE-EXCEPTION.txt](LICENSE-EXCEPTION.txt)),
and you confirm that you have the right to submit them under these terms.
