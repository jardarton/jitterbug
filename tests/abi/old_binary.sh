#!/usr/bin/env bash
# Runs a program built against one jitterbug (tests/abi/consumer.c) with
# the shared libraries of another, unchanged (docs/testing.md, "ABI
# checks"):
#
#   old_binary.sh [--own] PROGRAM BUILT CORE VK MODE...
#     BUILT     the install prefix PROGRAM was built against
#     CORE, VK  the prefixes to take libjitterbug and libjitterbug_vk from
#     MODE      software, vulkan, fallback, skew (consumer.c)
#   LAVAPIPE_ICD, VULKAN_LOADER   lavapipe's manifest and libvulkan, for
#                 vulkan and skew
#   FILES         the baseline's tests/files/expected
#
# CORE and VK must not be BUILT, unless --own says that this run is of the
# program with its own libraries; and the program itself checks that the
# two libraries it has loaded are theirs (/proc/self/maps). So a run
# cannot quietly be one of the baseline with itself.
#
# Before 1.0 the soname has the minor version, so the loader would refuse
# a later minor's library: names of 0.x a program needs are made here,
# links to the libraries under test. From 1.0 on the loader finds
# libjitterbug.so.1 by itself, or the check fails. It searches one
# directory, with CORE's names for libjitterbug and VK's for
# libjitterbug_vk: an install has both, and CORE's libjitterbug_vk must
# not be found.
#
# Exit status: the program's (consumer.c), or 100 when it was not run.
set -euo pipefail

refuse() { echo "old_binary.sh: $*" >&2; exit 100; }
own=0
if [ "${1:-}" = --own ]; then own=1; shift; fi
[ $# -ge 5 ] || refuse "usage: old_binary.sh [--own] PROGRAM BUILT CORE VK MODE..."
program=$1 built=$2
core=$(realpath -e "$3/lib/libjitterbug.so")
vk=$(realpath -e "$4/lib/libjitterbug_vk.so")
core_names=("$(realpath "$3/lib")"/libjitterbug.so*)
vk_names=("$(realpath "$4/lib")"/libjitterbug_vk.so*)
running=$3 backend=$4
shift 4

for name in jitterbug jitterbug_vk; do
  [ $name = jitterbug ] && new=$core || new=$vk
  old=$(realpath -e "$built/lib/lib$name.so")
  if [ $own = 0 ] && [ "$old" = "$new" ]; then
    refuse "$new is what $program was built against"
  elif [ $own = 1 ] && [ "$old" != "$new" ]; then
    refuse "--own, but $program was built against $old, not $new"
  fi
done

version() {
  sed -nE 's/^#define JB_VERSION_(MAJOR|MINOR|PATCH) ([0-9]+)$/\2/p' "$1/include/jitterbug.h" |
    paste -sd.
}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir "$work/names" "$work/home"
ln -s "${core_names[@]}" "${vk_names[@]}" "$work/names/"
dynamic=$(readelf -dW "$program")
for name in jitterbug jitterbug_vk; do
  [ $name = jitterbug ] && new=$core || new=$vk
  needed=$(sed -nE "s/.*\(NEEDED\).*\[(lib$name\.so[^]]*)\].*/\1/p" <<<"$dynamic")
  [ -n "$needed" ] || refuse "$program does not need lib$name"
  case $needed in
  lib$name.so.0.*) ln -sf "$new" "$work/names/$needed" ;;
  esac
done

for mode; do
  run=(env LD_BIND_NOW=1 "LD_LIBRARY_PATH=$work/names" "HOME=$work/home")
  case $mode in
  vulkan | skew)
    run+=("JB_VULKAN_LOADER=$VULKAN_LOADER" "VK_DRIVER_FILES=$LAVAPIPE_ICD"
      "VK_ICD_FILENAMES=$LAVAPIPE_ICD" 'VK_LOADER_LAYERS_DISABLE=~implicit~')
    ;;
  fallback) run+=("JB_VULKAN_LOADER=$work/no-vulkan/libvulkan.so.1") ;;
  esac
  "${run[@]}" "$program" "$mode" --core "$core" --vk "$vk" --built "$(version "$built")" \
    --running "$(version "$running")" --backend "$(version "$backend")" \
    --files "$FILES" ${PRINT:+--print}
done
