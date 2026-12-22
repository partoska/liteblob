## What does this PR do?

<!-- Brief description of the change. -->

## Why?

<!-- Motivation, linked issue, or context. -->

## Checklist

- [ ] Builds cleanly with `./build.sh -d -s -t` (debug + sanitizers + tests)
- [ ] Tests pass with `./test.sh`
- [ ] Code formatted with `clang-format`
- [ ] Public header changed? Documented (`./doc.sh -c` passes) and covered by a test
- [ ] Threads or server changed? Tests pass under ThreadSanitizer
- [ ] CLI or HTTP change? `README.md`, `npm/liteblob/README.md`, `assets/installer/README.*.txt` and `skills/liteblob/` updated
