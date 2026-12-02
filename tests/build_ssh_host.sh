#!/bin/bash
# wolfCrypt + wolfSSH for the Linux test build (same settings as the console, little endian).
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$HERE/../lib
OBJ=$HERE/sshobj; rm -rf $OBJ; mkdir -p $OBJ
CFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -DGCREMOTE_HOST_BUILD -DWOLFSSL_USER_SETTINGS -DWOLFSSH_USER_SETTINGS -I$HERE/../source -I$SRC/wolfssl -I$SRC/wolfssh -Wno-cpp"
for f in $SRC/wolfssl/wolfcrypt/src/*.c $SRC/wolfssh/src/{internal,ssh,io,log,port,keygen,ossh}.c; do
	b=$(basename $f .c)
	case $b in misc|evp|async*|*_test|benchmark|*_asm) continue;; esac
	gcc $CFLAGS -c $f -o $OBJ/$(basename $(dirname $(dirname $f)))_$b.o 2>$OBJ/$b.err || { echo "FAILED $f"; head -3 $OBJ/$b.err; exit 1; }
done
rm -f $HERE/libgcssh_host.a; ar rcs $HERE/libgcssh_host.a $OBJ/*.o && ls -la $HERE/libgcssh_host.a
