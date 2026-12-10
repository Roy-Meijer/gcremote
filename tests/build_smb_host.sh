#!/bin/bash
# libsmb2 for the Linux test build: the lib/libsmb2 submodule with tools/patches/libsmb2-*.patch on top, as the console build has it.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$HERE/smb2src; rm -rf $SRC; mkdir -p $SRC
cp -r $HERE/../lib/libsmb2/include $HERE/../lib/libsmb2/lib $SRC/
for p in $HERE/../tools/patches/libsmb2-*.patch; do
	patch -s -d $SRC -p1 < $p || { echo "$p does not apply"; exit 1; }
done
OBJ=$HERE/smbobj; rm -rf $OBJ; mkdir -p $OBJ
for f in $SRC/lib/*.c; do
	b=$(basename $f .c)
	case $b in aes_apple|krb5-wrapper|quic) continue;; esac
	gcc -O1 -g -DHAVE_CONFIG_H -I$HERE/smbhost -I$SRC/include -I$SRC/include/smb2 -I$SRC/lib -c $f -o $OBJ/$b.o 2>$OBJ/$b.err \
		|| { echo "FAILED $f"; head -5 $OBJ/$b.err; exit 1; }
done
rm -f $HERE/libsmb2_host.a; ar rcs $HERE/libsmb2_host.a $OBJ/*.o && ls -la $HERE/libsmb2_host.a
