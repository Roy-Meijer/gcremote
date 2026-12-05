#!/bin/bash
# Format images of several sizes with format.c and check each with dosfstools' fsck.fat.
# usage: check_format.sh <scratch dir>
HERE=$(cd "$(dirname "$0")" && pwd); S=$1; rc=0
gcc -Wall -Wno-unused-parameter -fsanitize=address,undefined -I "$HERE/shim" -I "$HERE/../source" \
    "$HERE/../source/format.c" "$HERE/test_format.c" -o "$HERE/test_format" || exit 2
for sz in 3842048 131072 2097152 4194304 15523840 62333952 250000000; do
	img=$S/fmt.img; part=$S/fmt.part; rm -f $img $part
	out=$("$HERE/test_format" $img $sz) || { echo "$sz: $out"; rc=1; continue; }
	# copy the partition out (sparse; everything after the root directory is zeros anyway)
	python3 - "$img" "$part" <<'PY'
import struct, sys
img, part = sys.argv[1], sys.argv[2]
f = open(img, "rb"); mbr = f.read(512)
start, size = struct.unpack("<II", mbr[454:462])
f.seek(start * 512); boot = f.read(512)
spc, rsv, nfat = boot[13], struct.unpack("<H", boot[14:16])[0], boot[16]
fatsz = struct.unpack("<I", boot[36:40])[0]
used = rsv + nfat * fatsz + spc * 4
f.seek(start * 512); data = f.read(used * 512)
o = open(part, "wb"); o.write(data); o.truncate(size * 512); o.close()
PY
	res=$(fsck.fat -n -v $part 2>&1)
	clean=$(echo "$res" | grep -c -E "^$part: 1 files, 1/")     # the volume label counts as one entry
	echo "$sz sectors ($((sz/2048)) MB): $(echo "$out" | sed 's/plan: //')"
	echo "$res" | grep -E "bytes per cluster|Data area|Volume label" | sed 's/^/    /'
	if [ "$clean" != 1 ] || echo "$res" | grep -q -i -E "error|differ|wrong|invalid|bad cluster|mismatch|free cluster summary wrong|Fix\\?|Perform changes"; then echo "    FSCK PROBLEM:"; echo "$res" | tail -8; rc=1; fi
	rm -f $img $part
done
echo "== too small:"; "$HERE/test_format" $S/fmt.img 100000; rm -f $S/fmt.img

# exFAT: the same sizes and a 128 GB card, checked with exfatprogs' fsck.exfat
if command -v fsck.exfat >/dev/null; then
for sz in 3842048 40000 2097152 4194304 15523840 62333952 124735488 250000000; do
	img=$S/fmt.img; part=$S/fmt.part; rm -f $img $part
	out=$("$HERE/test_format" $img $sz exfat) || { echo "exfat $sz: $out"; rc=1; continue; }
	python3 - "$img" "$part" <<'PY'
import struct, sys
img, part = sys.argv[1], sys.argv[2]
f = open(img, "rb"); mbr = f.read(512)
start, size = struct.unpack("<II", mbr[454:462])
assert mbr[450] == 0x07, "partition type"
f.seek(start * 512); boot = f.read(512)
heap, count, root = struct.unpack("<III", boot[88:100])
spc = 1 << boot[109]
used = heap + (root - 1) * spc
f.seek(start * 512); data = f.read(used * 512)
o = open(part, "wb"); o.write(data); o.truncate(size * 512); o.close()
PY
	res=$(fsck.exfat -n -v $part 2>&1); frc=$?
	echo "exfat $sz sectors ($((sz/2048)) MB): $(echo "$out" | sed 's/plan: //')"
	echo "$res" | grep -E "cluster size|clean|directories|files" | sed 's/^/    /'
	if [ $frc != 0 ] || ! echo "$res" | grep -q "clean"; then echo "    FSCK PROBLEM:"; echo "$res" | tail -12; rc=1; fi
	rm -f $img $part
done
echo "== exfat too small:"; "$HERE/test_format" $S/fmt.img 20000 exfat; rm -f $S/fmt.img
else echo "fsck.exfat missing (exfatprogs): exFAT not checked"; fi
exit $rc
