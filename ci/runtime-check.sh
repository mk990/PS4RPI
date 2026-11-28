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
$CC $flags -ffunction-sections -fdata-sections -Wl,--gc-sections -I"$root/RPI" -I"$root/ci/stubs" "$root/ci/test-pkg.c" "$root/RPI/util.c" -o "$build/pkg"
"$build/network"
"$build/server"
"$build/sfo"
"$build/pkg"
$CC $flags -ffunction-sections -fdata-sections -Wl,--gc-sections -I"$root/RPI" -I"$root/ci/stubs" "$root/ci/test-installer.c" -o "$build/installer"
"$build/installer"
$CC $flags -pthread -I"$root/RPI" "$root/ci/test-tv.c" "$root/RPI/tv_state.c" "$root/RPI/tv_render.c" -o "$build/tv"
# Do not retain unused endpoint tables through ASan global registration: this
# test links only the accept loop; stack/heap sanitizer checks remain enabled.
$CC $flags -mllvm -asan-globals=0 -ffunction-sections -fdata-sections -Wl,--gc-sections -pthread -I"$root/RPI" -I"$root/ci/stubs" "$root/ci/test-reconnect.c" -o "$build/reconnect"
"$build/tv"
"$build/reconnect"
$CC $flags -pthread -I"$root/RPI" -I"$root/ci/stubs" "$root/ci/test-video.c" -o "$build/video"
"$build/video"
$CC $flags -iquote "$root/RPI" -I"$root/ps5/compat" -I"$root/ci/stubs" \
    "$root/ci/test-console-share.c" "$root/RPI/console_share.c" "$root/RPI/power_api.c" \
    "$root/RPI/sandbird.c" -pthread -o "$build/console-share"
python3 "$root/ci/test-console-share.py" "$build/console-share"
