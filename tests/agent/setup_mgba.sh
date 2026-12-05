#!/bin/sh
# Build a headless libmgba (0.10.5) for the agent test harness.
set -e
cd "$(dirname "$0")"
[ -f .mgba/build/libmgba.a ] && exit 0
[ -d .mgba/src ] || git clone -q --depth 1 --branch 0.10.5 https://github.com/mgba-emu/mgba.git .mgba/src
cmake -S .mgba/src -B .mgba/build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_POLICY_VERSION_MINIMUM=3.5 \
  -DBUILD_SHARED=OFF -DBUILD_STATIC=ON -DBUILD_QT=OFF -DBUILD_SDL=OFF \
  -DBUILD_LIBRETRO=OFF -DBUILD_PERF=OFF -DBUILD_TEST=OFF -DBUILD_SUITE=OFF \
  -DBUILD_HEADLESS=OFF -DBUILD_EXAMPLE=OFF -DBUILD_PYTHON=OFF -DBUILD_GL=OFF -DBUILD_GLES2=OFF -DBUILD_GLES3=OFF \
  -DUSE_FFMPEG=OFF -DUSE_ZLIB=OFF -DUSE_MINIZIP=OFF -DUSE_PNG=OFF -DUSE_LIBZIP=OFF \
  -DUSE_SQLITE3=OFF -DUSE_ELF=OFF -DUSE_LUA=OFF -DUSE_JSON_C=OFF -DUSE_EDITLINE=OFF \
  -DUSE_GDB_STUB=OFF -DUSE_DEBUGGERS=OFF -DUSE_DISCORD_RPC=OFF -DUSE_EPOXY=OFF -DUSE_LZMA=OFF \
  -DM_CORE_GB=OFF >/dev/null
cmake --build .mgba/build --target mgba >/dev/null
