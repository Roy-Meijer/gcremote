#!/bin/bash
# Build and run the unit tests of source/logfmt.c (sizes, speeds, times, hex, cartridge names).
HERE=$(cd "$(dirname "$0")" && pwd)
gcc -std=gnu11 -Wall -Wextra -fsanitize=address,undefined -I "$HERE/../source" "$HERE/../source/logfmt.c" "$HERE/test_logfmt.c" -o "$HERE/test_logfmt" || exit 2
"$HERE/test_logfmt"
