#!/bin/sh
# Runs gb/gbdump.asm in the PyBoy emulator: reads whole cartridges through the picture, writes saves through the
# keys and reads them back, and tries the failure cases. Needs RGBDS (RGBDS=<dir> if not on the PATH) and a
# Python with PyBoy, numpy (PYTHON=<python>). The write tests take a few minutes.
set -e
cd "$(dirname "$0")"
R=${RGBDS:+$RGBDS/}
P=${PYTHON:-python3}
${R}rgbasm -o /tmp/gbdump.o ../gbdump.asm
${R}rgblink -o gbdump.gbc /tmp/gbdump.o
${R}rgbfix -C -v -p 0 -t GBDUMP gbdump.gbc
rm -f /tmp/gbdump.o
$P test_gbdump.py gbdump.gbc
$P test_gbwrite.py gbdump.gbc
$P test_gbwrite_c.py gbdump.gbc
$P test_gbwrite_fail.py gbdump.gbc
rm -f gbdump.gbc
