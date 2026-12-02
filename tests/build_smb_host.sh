#!/bin/bash
# libsmb2 for the Linux test build (the console uses the copy in libogc2, same version).
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$HERE/../lib/libsmb2
OBJ=$HERE/smbobj; rm -rf $OBJ; mkdir -p $OBJ
for f in $SRC/lib/*.c; do
	b=$(basename $f .c)
	case $b in aes_apple|krb5-wrapper|quic) continue;; esac
	gcc -O1 -g -DHAVE_CONFIG_H -I$HERE/smbhost -I$SRC/include -I$SRC/include/smb2 -I$SRC/lib -c $f -o $OBJ/$b.o 2>$OBJ/$b.err \
		|| { echo "FAILED $f"; head -5 $OBJ/$b.err; exit 1; }
done
rm -f $HERE/libsmb2_host.a; ar rcs $HERE/libsmb2_host.a $OBJ/*.o && ls -la $HERE/libsmb2_host.a
