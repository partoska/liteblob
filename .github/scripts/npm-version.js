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

const fs = require("fs");
const path = require("path");

const ROOT = path.join(__dirname, "..", "..", "npm");
const MAIN = "liteblob";

const [mode, version] = process.argv.slice(2);
if (!["stamp", "verify"].includes(mode) || !/^\d+\.\d+\.\d+$/.test(version || "")) {
  console.error("usage: npm-version.js stamp|verify <x.y.z>");
  process.exit(2);
}

const dirs = fs
  .readdirSync(ROOT)
  .filter((d) => fs.existsSync(path.join(ROOT, d, "package.json")));
const platforms = dirs.filter((d) => d !== MAIN);

let ok = true;
for (const dir of dirs) {
  const file = path.join(ROOT, dir, "package.json");
  const pkg = JSON.parse(fs.readFileSync(file, "utf8"));

  if (dir === MAIN) {
    const expected = platforms.map((p) => `@partoska/${p}`).sort();
    const actual = Object.keys(pkg.optionalDependencies || {}).sort();
    if (JSON.stringify(expected) !== JSON.stringify(actual)) {
      console.error(
        `::error::npm/${MAIN} optionalDependencies [${actual}] do not match platform packages [${expected}]`,
      );
      ok = false;
    }
  }

  if (mode === "stamp") {
    pkg.version = version;
    for (const k of Object.keys(pkg.optionalDependencies || {})) {
      pkg.optionalDependencies[k] = version;
    }
    fs.writeFileSync(file, JSON.stringify(pkg, null, 2) + "\n");
    continue;
  }

  if (pkg.version !== version) {
    console.error(`::error::npm/${dir}/package.json version ${pkg.version} != ${version}`);
    ok = false;
  }
  for (const [k, v] of Object.entries(pkg.optionalDependencies || {})) {
    if (v !== version) {
      console.error(`::error::npm/${dir} optionalDependency ${k} pinned to ${v} != ${version}`);
      ok = false;
    }
  }
}

if (!ok) process.exit(1);
console.log(`${mode === "stamp" ? "stamped" : "verified"} ${dirs.length} packages at ${version}`);
