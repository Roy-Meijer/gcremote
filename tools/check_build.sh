#!/bin/bash
# Checks a fresh build: everything the DOL loader and the drivers need survived into gcremote.elf.
# usage: tools/check_build.sh   (in the repository root, after make; DEVKITPPC set or devkitPPC in /opt/devkitpro)
set -u
B=${DEVKITPPC:-/opt/devkitpro/devkitPPC}/bin
[ -f gcremote.dol ] && [ -f gcremote.elf ] || { echo "no gcremote.dol / gcremote.elf"; exit 1; }
missing=0
for sym in dolrun_stub_start dolrun_stub_end run_dol dol_check AR_StartDMA __lwp_thread_stopmultitasking \
           flippy_mkdir flippy_pwrite flippy_closefrom dvmProbeMountDiscIface net_select accept_thread session_thread; do
	$B/powerpc-eabi-nm gcremote.elf | grep -q -E " [TtDdBb] $sym(\.|$)" || { echo "MISSING SYMBOL: $sym"; missing=1; }
done
# run_dol must really reach the boot code
$B/powerpc-eabi-objdump -d gcremote.elf | awk '/<run_dol>:/{f=1} f&&/<__lwp_thread_stopmultitasking>/{ok=1} f&&/^$/{f=0} END{exit ok?0:1}' \
	|| { echo "run_dol does not call the boot path"; missing=1; }
[ $missing = 0 ] || exit 1
S=$($B/powerpc-eabi-nm gcremote.elf | awk '$3=="dolrun_stub_start"{print $1}'); E=$($B/powerpc-eabi-nm gcremote.elf | awk '$3=="dolrun_stub_end"{print $1}')
echo "boot stub: $((0x$E - 0x$S)) bytes"
ls -la gcremote.dol; md5sum gcremote.dol; sha256sum gcremote.dol
strings gcremote.dol | grep -m1 -E '^ build [0-9]{4}-[0-9]{2}-[0-9]{2}[a-z]+$' || true
