#!/bin/sh
set -eu
root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
build=$(mktemp -d /tmp/ps4rpi-tests.XXXXXX)
trap 'rm -rf "$build"' EXIT HUP INT TERM
CC=${CC:-clang}
flags="-std=gnu11 -D_DEFAULT_SOURCE -g -O1 -fno-omit-frame-pointer -fsanitize=address,undefined -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-deprecated-non-prototype"
$CC $flags -I"$root/RPI" -I"$root/ci/stubs" "$root/ci/test-network.c" "$root/RPI/net.c" -o "$build/network"
$CC $flags -I"$root/RPI" -I"$root/ci/stubs" "$root/ci/test-server.c" -pthread -o "$build/server"
$CC $flags -I"$root/RPI" -I"$root/ci/stubs" "$root/ci/test-sfo.c" -o "$build/sfo"
"$build/network"
"$build/server"
"$build/sfo"
