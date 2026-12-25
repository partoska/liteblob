#!/usr/bin/env bash
#
# LiteBlob - Simple, streaming object storage.
# Copyright (C) 2024-2026 Fabrika Charvat s.r.o. All rights reserved.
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
#

# Checks that LiteBlob in a container image loads a plugin: an option that no
# plugin knows must be refused by the plugin itself.
#
#   check-image-plugin.sh <image> <plugin>

set -euo pipefail

OUT=$(docker run --rm "$1" --plugin "$2" -o invalid_option=1 2>&1) && {
  echo "Error: $2 accepted an invalid option." >&2
  exit 1
}
if ! grep -F "unknown option 'invalid_option'" <<<"${OUT}"; then
  echo "${OUT}" >&2
  exit 1
fi
