#!/usr/bin/env bash
# The ABI of a build of jitterbug against the baseline release's
# (docs/testing.md, "ABI checks"), with libabigail's abidiff:
#
#   abidiff.sh LIBRARY BASELINE BUILD
#     LIBRARY          jitterbug or jitterbug_vk
#     BASELINE, BUILD  install prefixes: lib/libLIBRARY.so and include/
#
# Exits 0 when a program built against BASELINE runs with BUILD: nothing
# changed, or only functions added. Any other status is a failure:
# abidiff's own (a sum: 1 error, 2 usage, 4 a change, 8 an incompatible
# one), or 100 when the two cannot be compared at all.
#
# It compares two libraries, never a stored .abixml, which libabigail 2.10
# aborts on with these flags. Without debug information abidiff sees the
# symbols alone and calls the rest unchanged, even with
# --fail-no-debug-info, so that is checked first. What it cannot see:
# macros and unnamed enums (tests/abi_layout.c pins those).
set -euo pipefail

[ $# = 3 ] || { echo "usage: abidiff.sh LIBRARY BASELINE BUILD" >&2; exit 100; }
refuse() { echo "abidiff.sh: $*" >&2; exit 100; }

old=$(realpath -e "$2/lib/lib$1.so") || refuse "no lib$1.so in $2"
new=$(realpath -e "$3/lib/lib$1.so") || refuse "no lib$1.so in $3"
[ "$old" != "$new" ] || refuse "$old compared with itself"
for lib in "$old" "$new"; do
  sections=$(readelf -SW "$lib") || refuse "readelf cannot read $lib"
  grep -q ' \.debug_info ' <<<"$sections" || refuse "no debug information in $lib"
done
echo "abidiff: $old"
echo "     and $new"
status=0
abidiff --headers-dir1 "$2/include" --headers-dir2 "$3/include" --drop-private-types \
  --no-added-syms --ignore-soname --harmless --fail-no-debug-info "$old" "$new" || status=$?
echo "abidiff: lib$1: exit $status"
exit $status
