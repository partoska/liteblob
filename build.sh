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

usage() {
    echo "Usage: $0 [-d [-v]] [-s] [-t] [-p] [-j <jobs>]"
    echo "Options:"
    echo "  -d    Make debug build"
    echo "  -v    Verbose debug"
    echo "  -s    Include sanitizers"
    echo "  -t    Include tests"
    echo "  -p    Build the packages into dist/ (CPack)"
    echo "  -j    Enable parallel build"
}

BUILD="Release"
SAN="OFF"
VERBOSE="OFF"
TEST="OFF"
JOBS="--parallel 1"
PACKAGE=0

while getopts ":hdsvtpj:" OPT; do
    case ${OPT} in
        h)
            usage
            exit 0
            ;;
        d)
            BUILD="Debug"
            ;;
        s)
            SAN="ON"
            ;;
        v)
            VERBOSE="ON"
            ;;
        t)
            TEST="ON"
            ;;
        p)
            PACKAGE=1
            ;;
        j)
            JOBS="--parallel ${OPTARG}"
            ;;
        \?)
            echo "Invalid option: -${OPTARG}" >&2
            usage
            exit 1
            ;;
    esac
done

cmake -S . -B ./build -DCMAKE_BUILD_TYPE=${BUILD} -DWITH_SANITIZERS=${SAN} -DWITH_VERBOSE_DEBUG=${VERBOSE} -DWITH_TESTS=${TEST} || exit 1
cmake --build ./build ${JOBS} || exit 1
if [ "${PACKAGE}" -eq 1 ]; then
    cpack --config ./build/CPackConfig.cmake || exit 1
fi

exit 0
