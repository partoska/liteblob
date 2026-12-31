#!/bin/bash
#
# LiteBlob - Simple, streaming object storage.
# Copyright (C) 2024-2026 Fabrika Charvat s.r.o.
# Developed by Partoska Laboratory team, <https://lab.partoska.com>
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU Affero General Public License as
# published by the Free Software Foundation, either version 3 of the
# License, or (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU Affero General Public License for more details.
#
# You should have received a copy of the GNU Affero General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.
#
# You can contact the author(s) via email at ask <at> partoska.com.
#
# Builds the API documentation of libliteblob into docs/html with Doxygen.
# Fails when a public declaration is undocumented, so CI can run it.
#
#   ./doc.sh        # docs/html/index.html
#   ./doc.sh -c     # check only: warnings, no output kept

set -euo pipefail
cd "$(dirname "$0")"

CHECK=0
case "${1:-}" in
    -c|--check) CHECK=1 ;;
    -h|--help) sed -n '/^# Builds the API/,/^$/p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
    "") ;;
    *) echo "doc.sh: unknown option $1" >&2; exit 2 ;;
esac

command -v doxygen >/dev/null || { echo "doc.sh: doxygen is not installed" >&2; exit 1; }

VERSION=$(sed -n 's/^#define LB_VERSION_[MP][A-Z]* \([0-9]*\).*/\1/p' src/lib/inc/liteblob/version.hpp | paste -sd. -)
OUT=docs
[ "$CHECK" -eq 1 ] && OUT=$(mktemp -d)
WARNINGS=$( (cat Doxyfile; echo "PROJECT_NUMBER = $VERSION"; echo "OUTPUT_DIRECTORY = $OUT") | doxygen - 2>&1 >/dev/null || true)
[ "$CHECK" -eq 1 ] && rm -rf "$OUT"

if [ -n "$WARNINGS" ]; then
    echo "$WARNINGS" >&2
    echo "doc.sh: $(echo "$WARNINGS" | wc -l | tr -d ' ') warnings" >&2
    exit 1
fi
[ "$CHECK" -eq 1 ] || echo "docs/html/index.html"
