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
# What the armhf packages are built in: Raspberry Pi OS, whose compiler makes
# code for ARMv6, so that they run on every Raspberry Pi. Debian's own armhf
# needs ARMv7. There is no image of Trixie, the first release with a
# compiler that knows <format>, so this one is upgraded to it.
#
#   docker build --platform linux/arm/v6 -t liteblob-armhf .github/armhf
#   docker run --rm --platform linux/arm/v6 -v "$PWD":/src -w /src \
#     liteblob-armhf <command>

FROM balenalib/rpi-raspbian:bookworm
ENV DEBIAN_FRONTEND=noninteractive
RUN sed -i 's/bookworm/trixie/g' /etc/apt/sources.list \
    && apt-get update \
    && apt-get dist-upgrade -y -o Dpkg::Options::=--force-confnew \
    && apt-get install -y --no-install-recommends \
        cmake dpkg-dev file g++ libboost-dev make \
    && rm -rf /var/lib/apt/lists/*
# The base image has an entry point of its own.
ENTRYPOINT []
CMD ["bash"]
