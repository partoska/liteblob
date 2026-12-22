#!/usr/bin/env node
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

"use strict";

const { spawn } = require("child_process");

// Map `${process.platform}-${process.arch}` to the package + relative binary.
const TARGETS = {
  "darwin-x64": ["@partoska/liteblob-darwin", "bin/liteblob"],
  "darwin-arm64": ["@partoska/liteblob-darwin", "bin/liteblob"],
  "linux-x64": ["@partoska/liteblob-linux-x64", "bin/liteblob"],
  "linux-arm64": ["@partoska/liteblob-linux-arm64", "bin/liteblob"],
  "win32-x64": ["@partoska/liteblob-win32-x64", "bin/liteblob.exe"],
  "win32-arm64": ["@partoska/liteblob-win32-arm64", "bin/liteblob.exe"],
};

const key = `${process.platform}-${process.arch}`;
const target = TARGETS[key];
if (!target) {
  console.error(
    `liteblob: unsupported platform/architecture "${key}".\n` +
      `Supported: ${Object.keys(TARGETS).join(", ")}.`,
  );
  process.exit(1);
}

const [pkg, relPath] = target;
let binary;
try {
  binary = require.resolve(`${pkg}/${relPath}`);
} catch {
  console.error(
    `liteblob: could not find the native binary for "${key}".\n` +
      `The optional dependency "${pkg}" does not seem to be installed.\n` +
      `Try reinstalling liteblob (e.g. "npm install -g @partoska/liteblob"),\n` +
      `and make sure optional dependencies are not disabled.`,
  );
  process.exit(1);
}

// liteblob serve runs until it is stopped: pass the standard streams
// through, and hand termination signals to the server, so that it finishes
// its requests and exits on its own.
const child = spawn(binary, process.argv.slice(2), { stdio: "inherit" });
for (const sig of ["SIGINT", "SIGTERM", "SIGHUP"]) {
  process.on(sig, () => {
    if (child.exitCode === null) {
      child.kill(sig);
    }
  });
}
child.on("error", (err) => {
  console.error(`liteblob: failed to launch native binary: ${err.message}`);
  process.exit(1);
});

// Mirror the child's exit; the exit codes are meaningful to scripts.
child.on("exit", (code, signal) => {
  if (signal) {
    process.removeAllListeners(signal);
    process.kill(process.pid, signal);
  } else {
    process.exit(code === null ? 1 : code);
  }
});
