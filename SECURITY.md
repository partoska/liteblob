# Security Policy

## Supported Versions

Only the latest release receives security fixes.

## Reporting a Vulnerability

Please **do not** open a public GitHub issue for security vulnerabilities.

Use [GitHub's private vulnerability reporting](https://github.com/partoska/liteblob/security/advisories/new) to submit a report. You can expect:

- Acknowledgement within **168 hours**.
- A fix or mitigation plan within **90 days**, depending on severity.
- Credit in the release notes if you would like it.

## Scope

LiteBlob is a network server that stores data sent by its clients. Please
report anything that lets a client:

- read, write or delete objects without the configured token, or reach files
  outside the configured store and meta directories;
- crash the server, make it use memory that grows with the size of an
  object, or keep it busy without end;
- get stored content rendered as active content in a browser despite the
  `nosniff`, `Content-Security-Policy` and attachment headers;
- corrupt or lose objects, for example by interrupting an upload.

Also report crashes, out-of-bounds access or leaks in `libliteblob`, the
`liteblob` client commands or the plugin host.

Out of scope: the absence of TLS (LiteBlob speaks plain HTTP by design; put a
TLS-terminating proxy in front of it), servers run without a token on
interfaces reachable by untrusted clients, and vulnerabilities in
third-party plugins, which belong to their own projects.
