#!/bin/bash
# A static, headless Qt 6.8.3 for the sealed Creedfish build: qtbase (Core, Gui, Widgets, Network, Xml,
# Sql with SQLite, OpenGL, the offscreen platform) and qtdeclarative (Qml), all third-party code bundled,
# no X11, D-Bus or ICU.
# - OpenSSL is loaded at run time, only if a TLS socket is opened, which the bot never does.
# - OpenGL is there only because Commander Wars' window is a QOpenGLWindow. The bot never makes a GL
#   context, and links a stub for Qt's few direct GL calls (gl-stub.sh).
# Usage: build-qt-static.sh SRC_DIR PREFIX [JOBS]
# Reproducible: the mime database is compressed with `gzip -n` (QT_AVOID_CMAKE_ARCHIVING_API; CMake's
# archiver stamps the build time into it), and rcc takes its file times from QT_RCC_SOURCE_DATE_OVERRIDE.
# SRC_DIR holds the two source tarballs, checked against these hashes (Qt's published .sha256 files):
set -euo pipefail
SRC=$1; PREFIX=$2; JOBS=${3:-8}
cd "$SRC"
sha256sum -c - <<'SUMS'
56001b905601bb9023d399f3ba780d7fa940f3e4861e496a7c490331f49e0b80  qtbase-everywhere-src-6.8.3.tar.xz
1f03a2b8f5588b4face7da87926e9b2c1372b3a32157c52df07a75067a9db1af  qtdeclarative-everywhere-src-6.8.3.tar.xz
SUMS
for m in qtbase qtdeclarative; do [ -d $m-everywhere-src-6.8.3 ] || tar xf $m-everywhere-src-6.8.3.tar.xz; done
rm -rf build-qtbase build-qtdeclarative; mkdir build-qtbase build-qtdeclarative
cd build-qtbase
../qtbase-everywhere-src-6.8.3/configure -prefix "$PREFIX" -static -release -opensource -confirm-license \
  -nomake examples -nomake tests -opengl desktop -no-xcb -no-xcb-xlib -qpa offscreen -no-dbus -no-glib -no-icu \
  -no-fontconfig -qt-zlib -qt-pcre -qt-libpng -qt-libjpeg -qt-harfbuzz -qt-freetype -qt-doubleconversion \
  -openssl-runtime -no-feature-vulkan -no-libudev -no-evdev -no-libinput -no-feature-mtdev -no-feature-tslib -no-gtk -no-zstd \
  -no-feature-brotli -no-feature-gssapi -no-feature-libproxy -sql-sqlite -qt-sqlite -no-sql-psql -no-sql-mysql -no-sql-odbc \
  -no-feature-cups -no-feature-printsupport -- -DQT_BUILD_TESTS_BY_DEFAULT=OFF -DQT_AVOID_CMAKE_ARCHIVING_API=ON
cmake --build . --parallel "$JOBS"
cmake --install .
# Free the qtbase build tree and sources before qtdeclarative (a small disk is enough then).
cd .. && rm -rf build-qtbase qtbase-everywhere-src-6.8.3
cd build-qtdeclarative
"$PREFIX/bin/qt-configure-module" ../qtdeclarative-everywhere-src-6.8.3 -no-feature-qml-debug
cmake --build . --parallel "$JOBS"
cmake --install .
echo "static Qt in $PREFIX"
