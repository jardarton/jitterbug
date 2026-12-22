#!/usr/bin/env bash
# must_fail.sh STATUS TEXT COMMAND...
#
# Runs COMMAND, a check on something broken on purpose, which must fail in
# the way that break makes it: with exit status STATUS and with output that
# matches TEXT (grep -E). A pass, or a failure for another reason, fails,
# with the whole output; as expected, the first line that matches is shown.
set -uo pipefail

status=$1 text=$2
shift 2
out=$("$@" 2>&1)
got=$?
if [ "$got" != "$status" ]; then
  echo "$out"
  echo "must_fail.sh: exit $got, not $status: $*" >&2
  exit 1
fi
if ! line=$(grep -m1 -E -- "$text" <<<"$out"); then
  echo "$out"
  echo "must_fail.sh: exit $got, but nothing in the output matches \"$text\": $*" >&2
  exit 1
fi
echo "caught, exit $got: $line"
