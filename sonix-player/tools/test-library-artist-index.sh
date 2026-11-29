#!/bin/sh
# In-memory SQL/index checks; no device, card, or ALSA runtime needed.
set -eu
cd "$(dirname "$0")/.."
test_dir=$(mktemp -d "${TMPDIR:-/tmp}/sonix-index-test.XXXXXX")
trap 'rm -rf "$test_dir"' EXIT
# audio.h is transitively included but this test uses no ALSA types or calls.
mkdir -p "$test_dir/include/alsa"
touch "$test_dir/include/alsa/asoundlib.h"
case $(uname -s) in
    Darwin) platform_flags='-Dst_mtim=st_mtimespec -Wl,-dead_strip -Wl,-undefined,dynamic_lookup' ;;
    *) platform_flags='-Wl,--gc-sections' ;;
esac
${CC:-cc} -O1 -ffunction-sections -fdata-sections -DHOST_BUILD=1 -DLV_CONF_INCLUDE_SIMPLE=1 \
    -I"$test_dir/include" -I. -Ilvgl $platform_flags tests/library-artist-index-test.c \
    src/system/db/sqlite3_impl.c -lpthread -lm -o "$test_dir/test"
"$test_dir/test"
