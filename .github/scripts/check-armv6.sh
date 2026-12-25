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

# Checks that a binary runs on every Raspberry Pi: code for ARMv7 stops on a
# Pi Zero or Pi 1 with an illegal instruction.
#
#   check-armv6.sh <binary>

set -euo pipefail

ATTRIBUTES=$(readelf -A "$1")
grep -E "Tag_CPU_arch:|Tag_FP_arch:|Tag_ABI_VFP_args:" <<<"${ATTRIBUTES}"
if ! grep -q "Tag_CPU_arch: v6" <<<"${ATTRIBUTES}"; then
  echo "::error::$1 is not ARMv6, it will not run on a Pi Zero or Pi 1" >&2
  exit 1
fi
