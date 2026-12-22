#!/usr/bin/env bash
# Breaks a copy of jitterbug's source in one way, for the ABI checks to be
# run against (flake.nix, checks.abi, checks.old-binary and, for no-call-*,
# checks.windows-dll): each must catch the breaks that are its to catch.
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
#   core-version     the next patch release, nothing else changed: no break,
#                    but its core and this tree's jitterbug_vk are a pair
#                    that must be refused
#   vk-handshake     jitterbug_vk asks the core it runs with which release
#                    it is, not itself, so it takes any core
#   no-call-prototype, no-call-callback, no-call-internal,
#   no-call-definition
#                    JB_CALL forgotten: in jb_text_size's prototype, in
#                    jb_log_fn, in the core's type for it, and where
#                    jb_version is defined
#
# What it looks for that is not there exactly once is an error, so a break
# cannot quietly turn into none when the source changes.
set -euo pipefail

name=${1:?usage: plant.sh BREAK [SOURCE]}
root=${2:-.}

# rewrite FILE WHAT PROGRAM [VARIABLE=VALUE...]: FILE as the awk PROGRAM
# prints it from the whole text; it exits 1 when WHAT is not there once.
# (awk: bash's own matching takes minutes on a file the size of
# jitterbug.h.)
rewrite() {
  local file=$root/$1 what=$2 program=$3
  shift 3
  if ! env LC_ALL=C "$@" awk '
    BEGIN { RS = "\001" }
    { text = text $0 }
    END { '"$program"' }' "$file" >"$file.planted"; then
    rm -f "$file.planted"
    echo "plant.sh $name: not exactly once in ${file#"$root"/}: $what" >&2
    exit 1
  fi
  cat "$file.planted" >"$file"
  rm "$file.planted"
}

# change FILE OLD NEW: the text OLD becomes NEW.
change() {
  rewrite "$1" "$2" '
      old = ENVIRON["OLD"]
      at = index(text, old)
      rest = substr(text, at + length(old))
      if (at == 0 || index(rest, old) > 0)
        exit 1
      printf "%s%s%s", substr(text, 1, at - 1), ENVIRON["NEW"], rest' "OLD=$2" "NEW=$3"
}

# declaration FILE SYMBOL hide|after [TEXT]: SYMBOL's JB_API declaration,
# whatever stands between JB_API and the name, without its JB_API, or with
# TEXT after it.
declaration() {
  rewrite "$1" "a JB_API declaration of $2" '
      form = "JB_API[^;(]*[ *\n]" ENVIRON["SYMBOL"] "[ \n]*\\([^;]*;"
      if (!match(text, form))
        exit 1
      before = substr(text, 1, RSTART - 1)
      found = substr(text, RSTART, RLENGTH)
      rest = substr(text, RSTART + RLENGTH)
      if (match(rest, form))
        exit 1
      if (ENVIRON["HOW"] == "hide")
        found = substr(found, length("JB_API") + 1)
      printf "%s%s%s%s", before, found, ENVIRON["TEXT"], rest' "SYMBOL=$2" "HOW=$3" "TEXT=${4:-}"
}

# next_patch FILE: JB_VERSION_PATCH, one higher.
next_patch() {
  rewrite "$1" 'JB_VERSION_PATCH and its number' '
      form = "\n#define JB_VERSION_PATCH [0-9]+\n"
      if (!match(text, form))
        exit 1
      before = substr(text, 1, RSTART - 1)
      found = substr(text, RSTART, RLENGTH)
      rest = substr(text, RSTART + RLENGTH)
      if (match(rest, form))
        exit 1
      split(found, word, /[ \n]+/)
      printf "%s\n#define JB_VERSION_PATCH %d\n%s", before, word[4] + 1, rest'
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
  declaration include/jitterbug.h jb_text_size hide
  ;;
added-function)
  declaration include/jitterbug.h jb_version_string after $'\nJB_API int JB_CALL jb_planted(void);'
  printf '\nint JB_CALL jb_planted(void)\n{\n    return 1;\n}\n' >>"$root/src/api/version.c"
  ;;
blend-mapping)
  change src/api/prim.c 'return (uint32_t)(b - 1);' 'return (uint32_t)(b - 1) ^ 1u;'
  ;;
vk-field)
  change include/jitterbug_vk.h $'    int max_scale;\n    int preferred;' \
    $'    int max_scale;\n    int planted;\n    int preferred;'
  ;;
core-version)
  next_patch include/jitterbug.h
  ;;
vk-handshake)
  change src/vk/entry.c 'if (req->version != JB_VERSION) {' 'if (req->version != jb_version()) {'
  ;;
no-call-prototype)
  change include/jitterbug.h 'JB_CALL jb_text_size(' 'jb_text_size('
  ;;
no-call-callback)
  change include/jitterbug.h '(JB_CALL *jb_log_fn)' '(*jb_log_fn)'
  ;;
no-call-internal)
  change src/core/config.h '(JB_CALL *jbi_log_fn)' '(*jbi_log_fn)'
  ;;
no-call-definition)
  change src/api/version.c 'JB_CALL jb_version(' 'jb_version('
  ;;
*)
  echo "plant.sh: no break named $name" >&2
  exit 1
  ;;
esac
