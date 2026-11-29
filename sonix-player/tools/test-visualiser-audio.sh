#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
binary=$(mktemp "${TMPDIR:-/tmp}/sonix-visualiser-test.XXXXXX")
trap 'rm -f "$binary"' EXIT
${CC:-cc} -std=c11 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -Werror -I. \
    tests/visualiser-audio-test.c src/system/audio/visualiser_audio.c -o "$binary"
"$binary"
