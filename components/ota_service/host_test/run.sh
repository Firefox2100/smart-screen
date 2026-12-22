#!/usr/bin/env sh
set -eu
here=$(cd "$(dirname "$0")" && pwd)
out=$(mktemp -d)
"${CC:-cc}" -std=gnu11 -Wall -Wextra -Werror -fsanitize=address,undefined -I"$here/../include" \
    "$here/test_version.c" "$here/../ota_version.c" -o "$out/test"
"$out/test"
