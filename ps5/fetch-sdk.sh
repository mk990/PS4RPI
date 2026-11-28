#!/bin/sh
set -eu

# Run from the Makefile's working directory.
if [ -f .deps/PS5SDK/crt/crt.c ]; then
    exit 0
fi
mkdir -p .deps
stage=$(mktemp -d .deps/fetch.XXXXXXXX)
trap 'rm -rf "$stage"' EXIT
revision=a2e03a2a0231a3a3397fa6cd087a01ca6d04f273
curl --fail --silent --show-error --location --retry 2 \
    "https://api.github.com/repos/PS5Dev/PS5SDK/tarball/$revision" -o "$stage/sdk.tgz"
printf '%s  %s\n' 1ad15addcf769b896d7e31293bfbcc8cf87c295d1aba47b8272230dfc5b53cc5 "$stage/sdk.tgz" | sha256sum -c -
mkdir "$stage/PS5SDK"
tar -xzf "$stage/sdk.tgz" -C "$stage/PS5SDK" --strip-components=1
# Two independent builds may fetch at once. Publish only a complete tree.
mv -T "$stage/PS5SDK" .deps/PS5SDK || test -f .deps/PS5SDK/crt/crt.c
