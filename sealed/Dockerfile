# The sealed Creedfish build (creedfish-fair): one Linux x86-64 executable that speaks the Arena's
# `bot stdio` contract and runs on distroless cc-debian12 (glibc 2.36). Reproducible: the base images
# are pinned by digest, Debian packages come from snapshot.debian.org at a fixed date, Qt's sources and
# the connector's commit are pinned by hash, and the build uses SOURCE_DATE_EPOCH, fixed paths and no
# build ids.
# Build context: this repository's root, with Qt's two source tarballs in sealed/qt-src/.
#   docker buildx build --target out --output type=local,dest=out -f sealed/Dockerfile .
# Stages: qt (static Qt 6.8.3), glue (the connector), bot (Commander Wars), out (/creedfish alone).
FROM --platform=linux/amd64 debian:12@sha256:b67460dbc208490b4a9bc304fbf64bdbba683ac535343686e2fe5639eeffd9e6 AS qt
ARG SNAPSHOT=20261215T000000Z
ENV DEBIAN_FRONTEND=noninteractive LC_ALL=C.UTF-8 TZ=UTC SOURCE_DATE_EPOCH=1766534400 QT_RCC_SOURCE_DATE_OVERRIDE=1766534400
RUN rm -f /etc/apt/sources.list.d/* \
 && printf 'deb [check-valid-until=no] http://snapshot.debian.org/archive/debian/%s bookworm main\ndeb [check-valid-until=no] http://snapshot.debian.org/archive/debian-security/%s bookworm-security main\n' "$SNAPSHOT" "$SNAPSHOT" > /etc/apt/sources.list \
 && apt-get -o Acquire::Retries=5 update \
 && apt-get -o Acquire::Retries=5 install -y --no-install-recommends build-essential cmake ninja-build perl python3 xz-utils libssl-dev libgl-dev ca-certificates \
 && rm -rf /var/lib/apt/lists/*
COPY sealed/qt-src/ /src/qt/
COPY sealed/build-qt-static.sh /src/build-qt-static.sh
RUN /src/build-qt-static.sh /src/qt /opt/qt-static "$(nproc)" && rm -rf /src/qt/build-* /src/qt/*-everywhere-src-6.8.3

# The connector (libaw-arena connectors/creedfish: observation -> position, legality by libaw,
# action -> strict JSON), a Rust static library, from libaw-arena at a pinned commit.
FROM --platform=linux/amd64 rust@sha256:47145dcd375f5f2a29b245a79009b5a341c6001cf42e9bff5f5e5ab9f4abf16a AS glue
ARG ARENA_REPO=https://github.com/collinjackson/libaw-arena
ARG ARENA_REV=cd1236a5da723e88a7068c00db160c44c516a806
ENV CARGO_HOME=/cargo SOURCE_DATE_EPOCH=1766534400
RUN git init -q /arena && git -C /arena fetch -q --depth 1 "$ARENA_REPO" "$ARENA_REV" \
 && git -C /arena checkout -q FETCH_HEAD && test "$(git -C /arena rev-parse HEAD)" = "$ARENA_REV"
WORKDIR /arena/connectors/creedfish
RUN RUSTFLAGS="--remap-path-prefix=/arena=/build --remap-path-prefix=/cargo=/cargo-home" \
    cargo build --release --locked && sha256sum target/release/libcreedfish_glue.a

# Commander Wars carries its own copy of Qt's private QZipReader/QZipWriter (zipSupport/), which static
# QtCore also contains: --allow-multiple-definition keeps the first, Commander Wars' own, as a dynamic
# Qt build does.
FROM qt AS bot
ENV SOURCE_DATE_EPOCH=1766534400 QT_RCC_SOURCE_DATE_OVERRIDE=1766534400
COPY --from=glue /arena/connectors/creedfish/target/release/libcreedfish_glue.a /opt/glue/libcreedfish_glue.a
COPY sealed/gl-stub.sh /src/gl-stub.sh
RUN /src/gl-stub.sh /opt/qt-static
COPY . /src/cw/
RUN rm -rf /src/cw/sealed/qt-src && cmake -S /src/cw -B /build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=/opt/qt-static \
      -DOPENGL_opengl_LIBRARY=/opt/glstub/libGL.a -DOPENGL_gl_LIBRARY=/opt/glstub/libGL.a \
      -DOPENGL_glx_LIBRARY=/opt/glstub/libGL.a -DOPENGL_egl_LIBRARY=/opt/glstub/libGL.a -DX11_X11_LIB=/opt/glstub/libGL.a \
      -DAUDIOSUPPORT=OFF -DUPDATESUPPORT=OFF -DSCRIPTSOURCESUPPORT=OFF -DBUILD_TESTING=OFF \
      -DCREEDFISH_GLUE_LIB=/opt/glue/libcreedfish_glue.a \
      "-DCMAKE_CXX_FLAGS=-ffile-prefix-map=/src/cw=. -ffile-prefix-map=/build=. -fno-record-gcc-switches" \
      "-DCMAKE_EXE_LINKER_FLAGS=-Wl,--build-id=none -Wl,--allow-multiple-definition -static-libstdc++ -static-libgcc" \
 && cmake --build /build --target commander_wars \
 && strip --strip-all -o /creedfish /build/commander_wars \
 && readelf -d /creedfish | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p' | sort | tee /needed.txt \
 && ! grep -vxE 'libc\.so\.6|libm\.so\.6|ld-linux-x86-64\.so\.2' /needed.txt \
 && sha256sum /creedfish

FROM scratch AS out
COPY --from=bot /creedfish /creedfish
