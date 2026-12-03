#!/bin/sh
# Assembles gbdump.asm into gbdump.bin (the first 2 KB: what the GBA copies into the Game Boy's
# video RAM). Needs RGBDS (rgbasm, rgblink); RGBDS=<dir> if they are not on the PATH.
set -e
cd "$(dirname "$0")"
R=${RGBDS:+$RGBDS/}
${R}rgbasm -o gbdump.o gbdump.asm
${R}rgblink -x -o gbdump.full gbdump.o
head -c 2048 gbdump.full > gbdump.bin
rm -f gbdump.o gbdump.full
