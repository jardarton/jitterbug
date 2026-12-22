#!/usr/bin/env bash
# No function or callback of the API has lost its JB_CALL (docs/testing.md,
# "The ABI's tables and symbol lists"):
#
#   convention.sh CLANG SOURCE FLAG...
#     CLANG    an unwrapped clang
#     SOURCE   the repository
#     FLAG     where <windows.h>, <vulkan/vulkan.h> and what the build
#              makes for src/vk are (-isystem, -I)
#
# On Windows a forgotten JB_CALL changes nothing until something is built
# with a default convention other than __cdecl. So that is done here: every
# source of the library, and tests/abi_layout.c, are parsed for x86-64
# Windows with vectorcall as the default (MSVC's /Gv). A prototype, a
# callback's type or an internal type a callback is assigned to that does
# not say JB_CALL is then of another type than what it meets, an error.
#
# A definition without JB_CALL takes its prototype's in clang and GCC, and
# is an error in MSVC with /Gv (C2373): those are looked for by their text.
#
# Exit status: 1 for a JB_CALL that is missing, 2 when it cannot tell.
set -euo pipefail

[ $# -ge 2 ] || { echo "usage: convention.sh CLANG SOURCE FLAG..." >&2; exit 2; }
clang=$1
cd "$2"
shift 2

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
# MinGW-w64's <windows.h> declares these three twice, the first time without
# a convention: declared before it, with theirs.
for name in And Or Xor; do
  echo "long __cdecl _Interlocked$name(long volatile *, long);"
done >"$work/first.h"

missing=0
sources=(src/*/*.c)
[ ${#sources[@]} -ge 40 ] || { echo "convention.sh: only ${#sources[@]} sources" >&2; exit 2; }
for source in "${sources[@]}" tests/abi_layout.c; do
  "$clang" --target=x86_64-w64-mingw32 -Xclang -fdefault-calling-conv=vectorcall -std=c11 \
    -fsyntax-only -ferror-limit=0 -include "$work/first.h" -Iinclude -Isrc "$@" "$source" ||
    missing=1
done

functions=0
while read -r name; do
  # From the start of a line, and not a call or a prototype.
  definitions=$(grep -nE "^[a-z].*[ *]$name\(" src/*/*.c | grep -v ';$' || true)
  [ -n "$definitions" ] || { echo "convention.sh: no definition of $name" >&2; exit 2; }
  if without=$(grep -vE "[ *]JB_CALL $name\(" <<<"$definitions"); then
    echo "defined without JB_CALL: $without"
    missing=1
  fi
  functions=$((functions + 1))
done < <(cat tests/abi/jitterbug.symbols tests/abi/jitterbug_vk.symbols)
[ $functions -gt 0 ] || { echo "convention.sh: no functions listed" >&2; exit 2; }

[ $missing = 0 ] || exit 1
echo "convention: ${#sources[@]} sources and the definitions of $functions functions say JB_CALL"
