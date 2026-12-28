# syntax=docker/dockerfile:1
#
# A game's dedicated server in a Linux container (ADR 0117, docs/guides/dedicated-servers.md).
#
# The build stage builds the server, <game>_server, with only the libraries servers use
# (tools/server/vcpkg.json), and the second stage is a small Ubuntu with the server alone, run as a
# user without rights. The build context is the project: the engine's own folder for its samples,
# or a game's folder, with the engine's folder or SDK given as the "engine" build context.
#
# The engine's sample, from the engine's folder:
#     docker build -f tools/server/Dockerfile --build-context engine=. \
#         --build-arg TARGET=dream_arcade_duo_server -t arcade-duo-server .
# A game made with `dream new`, from its folder:
#     docker build -f "$DREAM_ENGINE_SDK/tools/server/Dockerfile" \
#         --build-context engine="$DREAM_ENGINE_SDK" --build-arg TARGET=my_game_server \
#         --build-arg PORT=27015 -t my-game-server .
# The image is for the machine building it, x86-64 or arm64, such as a Mac with Apple silicon;
# --platform linux/amd64 or linux/arm64 picks one.
# Running it, with settings after the image's name, as on the server's command line:
#     docker run -d --name server -p 27015:27015/udp arcade-duo-server duo.port=27015
# Its crash reports go to /server/data/crash_reports, and the same build command with
#     --target symbols --output symbols
# in place of -t and the image's name writes symbols/server.debug, which reads them (ADR 0157).

ARG UBUNTU=ubuntu:24.04

# The compilers and vcpkg, a stage of its own so that building against a changed project reuses it.
# vcpkg builds libsodium with autoconf, autoconf-archive, automake and libtool.
FROM ${UBUNTU} AS toolchain

RUN apt-get -o Acquire::Retries=5 update \
    && apt-get -o Acquire::Retries=5 install -y --no-install-recommends \
        autoconf autoconf-archive automake build-essential ca-certificates cmake curl git libtool \
        ninja-build pkg-config python3 tar unzip zip \
    && rm -rf /var/lib/apt/lists/*

# Tries downloads again when a server doesn't answer.
COPY --from=engine tools/retry.py /opt/retry.py

# vcpkg at the commit the servers' vcpkg.json names as its baseline, fetched alone.
COPY --from=engine tools/server/vcpkg.json /engine-manifest/vcpkg.json
RUN baseline="$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["builtin-baseline"])' /engine-manifest/vcpkg.json)" \
    && git init -q /opt/vcpkg \
    && git -C /opt/vcpkg remote add origin https://github.com/microsoft/vcpkg \
    && python3 /opt/retry.py -- git -C /opt/vcpkg fetch -q --depth 1 origin "$baseline" \
    && git -C /opt/vcpkg checkout -q FETCH_HEAD \
    && python3 /opt/retry.py -- /opt/vcpkg/bootstrap-vcpkg.sh -disableMetrics

FROM toolchain AS build

COPY --from=engine . /engine
COPY . /project

# The server and its assets, packed into assets.pak beside it, and apart, in /symbols, the debug
# information that names the functions and lines in its crash reports. vcpkg's built libraries are kept
# between builds on this machine, so a change to the game doesn't build them again. TARGETARCH,
# which Docker gives, is the image's architecture, and picks vcpkg's triplet for it.
ARG TARGET
ARG BUILD_TYPE=Release
ARG TARGETARCH
RUN --mount=type=cache,target=/root/.cache/vcpkg \
    test -n "$TARGET" || { echo "Give the server's target: --build-arg TARGET=<game>_server"; exit 1; } \
    && case "${TARGETARCH:-$(uname -m)}" in \
        amd64|x86_64) triplet=x64-linux ;; \
        arm64|aarch64) triplet=arm64-linux ;; \
        *) echo "No vcpkg triplet for ${TARGETARCH:-$(uname -m)}: build for amd64 or arm64"; exit 1 ;; \
       esac \
    && python3 /opt/retry.py --if-download-fails -- cmake -S /project -B /build -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE=/opt/vcpkg/scripts/buildsystems/vcpkg.cmake \
        -DVCPKG_TARGET_TRIPLET="$triplet" \
        -DVCPKG_MANIFEST_DIR=/engine/tools/server \
        -DVCPKG_OVERLAY_PORTS=/engine/cmake/ports \
        -DDreamEngine_DIR=/engine/cmake \
        -DCMAKE_BUILD_TYPE="$BUILD_TYPE" \
        -DDREAM_SERVERS_ONLY=ON \
        -DDREAM_BUILD_TESTS=OFF \
        -DDREAM_BUILD_EDITOR=OFF \
        -DDREAM_COOK_MODELS=OFF \
        -DDREAM_INSTALL_SDK=OFF \
    && cmake --build /build --target "${TARGET}_package" \
    && package="$(find /build -type d -name "${TARGET}_package" | head -n 1)" \
    && mkdir -p /out/data /symbols \
    && cp "$package/assets.pak" /out/ \
    && cp "$package/$TARGET" /out/server \
    && objcopy --only-keep-debug /out/server /symbols/server.debug \
    && strip /out/server

# Only the symbols, for --target symbols. The image players' matches run on doesn't have them.
FROM scratch AS symbols
COPY --from=build /symbols/ /

FROM ${UBUNTU}

# libcurl, which the server loads to reach online services over HTTPS (ADR 0119), and the
# certificates that check them.
RUN apt-get -o Acquire::Retries=5 update \
    && apt-get -o Acquire::Retries=5 install -y --no-install-recommends ca-certificates libcurl4t64 \
    && rm -rf /var/lib/apt/lists/*

# A user of its own, which can write only to the server's data folder.
RUN useradd --system --no-create-home --home-dir /server --shell /usr/sbin/nologin dream
COPY --from=build /out/ /server/
RUN chown -R dream:dream /server/data
USER dream
WORKDIR /server

ARG PORT=27015
EXPOSE ${PORT}/udp
# docker stop sends SIGTERM, which the server takes as a request to quit.
STOPSIGNAL SIGTERM
# Healthy while its main loop runs (ADR 0130): the headless platform writes the health file every
# 5 seconds, so a server that stopped or hangs is unhealthy within half a minute, and a container
# platform can replace it. Crash reports go to the data folder, the only one the server can write
# to and the one kept in a volume (ADR 0157). Settings given after the image's name come after these.
HEALTHCHECK --interval=5s --timeout=3s --start-period=30s --retries=3 \
    CMD ["/bin/sh", "-c", "test $(( $(date +%s) - $(stat -c %Y /tmp/dream-health) )) -lt 30"]
ENTRYPOINT ["/server/server", "platform.headless.health_file=/tmp/dream-health", \
    "crash_report.directory=/server/data/crash_reports"]
