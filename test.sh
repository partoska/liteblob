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

# Builds with tests (Debug, sanitizers on) and runs them with ctest. The HTTP
# tests start their own server on a free port; nothing else is needed.

set -e

cmake -S . -B ./build -DCMAKE_BUILD_TYPE=Debug -DWITH_SANITIZERS=ON -DWITH_TESTS=ON
cmake --build ./build --parallel
ctest --test-dir ./build --output-on-failure "$@"
