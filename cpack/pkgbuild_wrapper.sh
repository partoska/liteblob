#!/bin/bash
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

# Wrapper for pkgbuild that adjusts --root and --install-location so the
# package payload starts at /usr/local rather than /, avoiding the macOS 13+
# "trying to install content to the system volume" error that occurs when the
# payload contains a ./usr directory entry.

REAL_PKGBUILD=/usr/bin/pkgbuild
PREFIX="/usr/local"

args=()
while [[ $# -gt 0 ]]; do
    case "$1" in
        --root)
            args+=("--root" "${2}${PREFIX}")
            shift 2
            ;;
        --install-location)
            args+=("--install-location" "$PREFIX")
            shift 2
            ;;
        *)
            args+=("$1")
            shift
            ;;
    esac
done

exec "$REAL_PKGBUILD" "${args[@]}"
