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
#
# The S3 and WebDAV plugins come with it, built against this tree from the
# release tags below. To build them from checkouts instead:
#
#   docker build -t liteblob --build-context s3-plugin=../liteblob-s3 \
#     --build-context webdav-plugin=../liteblob-webdav .

ARG S3_PLUGIN=v1.0.0
ARG WEBDAV_PLUGIN=v1.0.0

FROM scratch AS s3-plugin
ARG S3_PLUGIN
ADD https://github.com/partoska/liteblob-s3.git#${S3_PLUGIN} /

FROM scratch AS webdav-plugin
ARG WEBDAV_PLUGIN
ADD https://github.com/partoska/liteblob-webdav.git#${WEBDAV_PLUGIN} /

FROM debian:trixie-slim AS build
RUN apt-get update \
    && apt-get install -y --no-install-recommends cmake g++ make \
        libboost-dev libcurl4-openssl-dev \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt LICENSE.md LICENSE-EXCEPTION.txt README.md ./
COPY assets assets
COPY deps deps
COPY src src
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DWITH_TESTS=OFF \
    && cmake --build build --parallel "$(nproc)" \
    && cmake --install build --prefix /opt/liteblob --strip
COPY --from=s3-plugin / /plugins/s3
COPY --from=webdav-plugin / /plugins/webdav
RUN set -e; for name in s3 webdav; do \
        cmake -S "/plugins/$name" -B "/build/$name" \
            -DCMAKE_BUILD_TYPE=Release -DWITH_TESTS=OFF \
            -DCMAKE_PREFIX_PATH=/opt/liteblob -DCMAKE_INSTALL_LIBDIR=lib; \
        cmake --build "/build/$name" --parallel "$(nproc)"; \
        cmake --install "/build/$name" --prefix /opt/plugins --strip; \
    done

FROM debian:trixie-slim
LABEL org.opencontainers.image.title="LiteBlob" \
      org.opencontainers.image.description="Simple, streaming object storage" \
      org.opencontainers.image.url="https://lab.partoska.com/liteblob" \
      org.opencontainers.image.source="https://github.com/partoska/liteblob" \
      org.opencontainers.image.licenses="AGPL-3.0-or-later" \
      org.opencontainers.image.vendor="Partoska Laboratory"
# The plugins need libcurl, and certificates to verify https:// servers.
RUN apt-get update \
    && apt-get install -y --no-install-recommends ca-certificates libcurl4t64 \
    && rm -rf /var/lib/apt/lists/*
COPY --from=build /opt/liteblob/bin/liteblob /usr/local/bin/liteblob
COPY --from=build /opt/liteblob/share/doc/liteblob /usr/share/doc/liteblob
COPY --from=build /opt/plugins/lib/ /usr/local/lib/
COPY --from=build /opt/plugins/share/doc/ /usr/share/doc/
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
