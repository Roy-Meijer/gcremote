#!/bin/bash
# wolfCrypt + wolfSSH for the Linux test build (same settings as the console, little endian).
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$HERE/../lib
SAN=${SAN:-address,undefined}
LIB=$HERE/libgcssh_host.a; [ "$SAN" = address,undefined ] || LIB=$HERE/libgcssh_host_tsan.a
OBJ=$HERE/sshobj; rm -rf $OBJ; mkdir -p $OBJ
CFLAGS="-O1 -g -fsanitize=$SAN -fno-sanitize=signed-integer-overflow -fno-omit-frame-pointer -DGCREMOTE_HOST_BUILD -DWOLFSSL_USER_SETTINGS -DWOLFSSH_USER_SETTINGS -I$HERE/../source -I$SRC/wolfssl -I$SRC/wolfssh -Wno-cpp"
for f in $SRC/wolfssl/wolfcrypt/src/*.c $SRC/wolfssh/src/{internal,ssh,io,log,port,keygen,ossh}.c $SRC/wolfssl/src/{internal,wolfio,keys,ssl,tls,tls13}.c; do
	b=$(basename $f .c)
	case $b in misc|evp|async*|*_test|benchmark|*_asm) continue;; esac
	gcc $CFLAGS -I$SRC/wolfssl -c $f -o $OBJ/$(basename $(dirname $(dirname $f)))_$(basename $(dirname $f))_$b.o 2>$OBJ/$b.err || { echo "FAILED $f"; head -3 $OBJ/$b.err; exit 1; }
done
rm -f $LIB; ar rcs $LIB $OBJ/*.o && ls -la $LIB
