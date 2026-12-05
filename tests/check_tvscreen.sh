#!/bin/bash
# Golden-text tests of the TV layout (source/tvscreen.c). UPDATE_GOLDEN=1 rewrites tests/golden/tv-*.txt.
# usage: check_tvscreen.sh <scratch dir>
HERE=$(cd "$(dirname "$0")" && pwd); S=${1:?scratch dir}; rc=0
gcc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -I "$HERE/../source" \
    "$HERE/../source/tvscreen.c" "$HERE/../source/logfmt.c" "$HERE/test_tvscreen.c" -o "$HERE/test_tvscreen" || exit 2
gcc -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -I "$HERE/../source" \
    "$HERE/../source/tvdraw.c" "$HERE/../source/tvscreen.c" "$HERE/../source/logfmt.c" "$HERE/test_tvdraw.c" -lm -o "$HERE/test_tvdraw" || exit 2
gcc -std=gnu11 -Wall -Wextra -Werror -I "$HERE/shim" -I "$HERE/../source" "$HERE/test_gbtimeout.c" -o "$HERE/test_gbtimeout" || exit 2
"$HERE/test_gbtimeout" || rc=1
gcc -std=gnu11 -Wall -Wextra -Werror -Wno-unused-function -fsanitize=address,undefined -I "$HERE/../source" "$HERE/test_ghjson.c" -o "$HERE/test_ghjson" || exit 2
"$HERE/test_ghjson" || rc=1
OUT=$(mktemp -d "$S/tvgolden.XXXXXX") || exit 2
"$HERE/test_tvscreen" "$OUT" || rc=1
"$HERE/test_tvdraw" "$OUT" || rc=1
if [ -n "${UPDATE_GOLDEN:-}" ]; then
	mkdir -p "$HERE/golden"; cp "$OUT"/tv-*.txt "$OUT"/tvimg.txt "$HERE/golden/"; echo "golden files written"
else
	for f in "$OUT"/tv-*.txt "$OUT"/tvimg.txt; do
		g="$HERE/golden/$(basename "$f")"
		[ -f "$g" ] || { echo "no golden file for $(basename "$f")"; rc=1; continue; }
		diff -u "$g" "$f" || rc=1
	done
fi
rm -rf "$OUT"
exit $rc
