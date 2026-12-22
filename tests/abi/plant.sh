#!/usr/bin/env bash
# Breaks a copy of jitterbug's source in one way, for the ABI checks to be
# run against (flake.nix, checks.abi and checks.old-binary): each must
# catch the breaks that are its to catch.
#
#   plant.sh BREAK [SOURCE]    SOURCE (.) is changed in place
#
#   tail-field       a field in jb_mesh_draw's tail padding: no size, no
#                    offset and no symbol changes
#   tail-field-read  the same, and the library reads it, refusing what is
#                    not 0: an old program's padding
#   removed-symbol   jb_text_size no longer exported
#   added-function   jb_planted, a new function: no break
#   blend-mapping    the console's blend modes swapped behind JB_BLEND_*,
#                    the headers as they were
#   vk-field         a field before the end of jb_vulkan_device
#
# Text it looks for that is not there exactly once is an error, so a break
# cannot quietly turn into none when the source changes.
set -euo pipefail

name=${1:?usage: plant.sh BREAK [SOURCE]}
root=${2:-.}

# change FILE OLD NEW: OLD, which FILE has once, becomes NEW. (awk: bash's
# own matching takes minutes on a file the size of jitterbug.h.)
change() {
  local file=$root/$1
  if ! OLD=$2 NEW=$3 LC_ALL=C awk '
    BEGIN { RS = "\001"; old = ENVIRON["OLD"] }
    { text = text $0 }
    END {
      at = index(text, old)
      rest = substr(text, at + length(old))
      if (at == 0 || index(rest, old) > 0)
        exit 1
      printf "%s%s%s", substr(text, 1, at - 1), ENVIRON["NEW"], rest
    }' "$file" >"$file.planted"; then
    rm -f "$file.planted"
    echo "plant.sh $name: not exactly once in $1: $2" >&2
    exit 1
  fi
  cat "$file.planted" >"$file"
  rm "$file.planted"
}

tail_field() {
  change include/jitterbug.h $'    int subdivision;\n} jb_mesh_draw;' \
    $'    int subdivision;\n    int planted;\n} jb_mesh_draw;'
}

case $name in
tail-field)
  tail_field
  ;;
tail-field-read)
  tail_field
  change src/api/draw3d.c $'    mesh = draw->mesh;\n' \
    $'    if (draw->planted != 0)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "%s: planted 0x%x is not 0", fn,
                            (unsigned)draw->planted);
    mesh = draw->mesh;\n'
  ;;
removed-symbol)
  change include/jitterbug.h 'JB_API jb_result jb_text_size(' 'jb_result jb_text_size('
  ;;
added-function)
  change include/jitterbug.h 'JB_API const char *jb_version_string(void);' \
    $'JB_API const char *jb_version_string(void);\nJB_API int jb_planted(void);'
  printf '\nint jb_planted(void)\n{\n    return 1;\n}\n' >>"$root/src/api/version.c"
  ;;
blend-mapping)
  change src/api/prim.c 'return (uint32_t)(b - 1);' 'return (uint32_t)(b - 1) ^ 1u;'
  ;;
vk-field)
  change include/jitterbug_vk.h $'    int max_scale;\n    int preferred;' \
    $'    int max_scale;\n    int planted;\n    int preferred;'
  ;;
*)
  echo "plant.sh: no break named $name" >&2
  exit 1
  ;;
esac
