#!/bin/sh
# Link agent test: build the agent and a stand-in game with devkitARM
# (Docker), patch the game like the kernel would, drive it inside mGBA.
set -e
cd "$(dirname "$0")"
ROOT=$(cd ../.. && pwd)
./setup_mgba.sh
mkdir -p out

docker run --rm --platform linux/amd64 -v "$ROOT":/src -w /src/tests/agent devkitpro/devkitarm sh -ec '
  P=$DEVKITARM/bin/arm-none-eabi
  $P-as -mcpu=arm7tdmi ../../source/gba_link_agent.s -o out/agent.o
  $P-objcopy -O binary -j .iwram out/agent.o out/agent.bin
  $P-gcc -mthumb -mthumb-interwork -O2 -Wall -specs=gba.specs rom.c \
    -I$DEVKITPRO/libgba/include -L$DEVKITPRO/libgba/lib -lgba -o out/rom.elf
  $P-objcopy -O binary out/rom.elf out/rom.gba
  gbafix out/rom.gba -tLINK >/dev/null
'
python3 "$ROOT/tools/agent_patch.py" out/rom.gba out/agent.bin out/patched.gba

[ "$(uname)" = Darwin ] && FRAMEWORKS="-framework CoreFoundation"
cc -O1 -o out/harness harness.c -I.mgba/src/include -I.mgba/build/include \
  .mgba/build/libmgba.a -lm $FRAMEWORKS
./out/harness out/patched.gba
