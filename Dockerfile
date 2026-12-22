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
# The liteblob server in a container: built from this tree, run as an
# unprivileged user, objects in the /data volume.
#
#   docker build -t liteblob .
#   docker run -p 127.0.0.1:8081:8081 -v liteblob:/data liteblob
#
# Every setting is a LITEBLOB_<OPTION> variable (LITEBLOB_TOKEN,
# LITEBLOB_LIMIT, ...) or an argument: docker run liteblob --limit 64M.

FROM debian:trixie-slim AS build
RUN apt-get update \
    && apt-get install -y --no-install-recommends cmake g++ make libboost-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt LICENSE.md LICENSE-EXCEPTION.txt README.md ./
COPY assets assets
COPY deps deps
COPY src src
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DWITH_TESTS=OFF \
    && cmake --build build --parallel "$(nproc)" \
    && cmake --install build --prefix /opt/liteblob --strip

FROM debian:trixie-slim
LABEL org.opencontainers.image.title="LiteBlob" \
      org.opencontainers.image.description="Simple, streaming object storage" \
      org.opencontainers.image.url="https://lab.partoska.com/liteblob" \
      org.opencontainers.image.source="https://github.com/partoska/liteblob" \
      org.opencontainers.image.licenses="AGPL-3.0-or-later" \
      org.opencontainers.image.vendor="Partoska Laboratory"
COPY --from=build /opt/liteblob/bin/liteblob /usr/local/bin/liteblob
COPY --from=build /opt/liteblob/share/doc/liteblob /usr/share/doc/liteblob
RUN useradd --system --uid 10001 --home-dir /data liteblob \
    && mkdir -p /data && chown liteblob:liteblob /data
USER liteblob
WORKDIR /data
VOLUME /data
ENV LITEBLOB_ADDRESS=0.0.0.0 \
    LITEBLOB_PORT=8081 \
    LITEBLOB_STORE=/data/store \
    LITEBLOB_META=/data/meta
EXPOSE 8081
HEALTHCHECK --interval=30s --timeout=5s --start-period=5s \
    CMD ["liteblob", "info"]
ENTRYPOINT ["liteblob", "serve"]
