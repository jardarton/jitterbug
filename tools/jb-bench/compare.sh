#!/usr/bin/env bash
# Compares the speed of two builds in under a minute: their jb-bench in
# turn, several rounds, so that a change in the machine's load meets both.
#
#   tools/jb-bench/compare.sh OLD_BENCH NEW_BENCH [JB-BENCH OPTIONS]
#
# OLD_BENCH and NEW_BENCH are jb-bench binaries (copy the old one aside
# before rebuilding). The options go to both, after this script's own:
# 1x, 2x and 4x on one thread, 30 frames; --backend vk, --depth and the
# rest work as they do for jb-bench. ROUNDS (default 5) is how often each
# runs. Prints each configuration's lowest median in ms, old and new, and
# new / old (below 1 is faster), then the geometric mean of the ratios.
set -euo pipefail

old=${1:?usage: compare.sh OLD_BENCH NEW_BENCH [JB-BENCH OPTIONS]}
new=${2:?usage: compare.sh OLD_BENCH NEW_BENCH [JB-BENCH OPTIONS]}
shift 2
rounds=${ROUNDS:-5}
work=$(mktemp -d)
trap 'rm -r "$work"' EXIT

run() { # NAME BENCH OPTIONS...: its rows, each after its name
    local name=$1 bench=$2
    shift 2
    "$bench" --scales 1,2,4 --threads 1 --frames 30 --warmup 3 --csv "$@" 2>"$work/err" >"$work/out" ||
        { cat "$work/err" >&2; echo "compare.sh: $bench failed" >&2; exit 1; }
    sed -n "/^#/d; /^workload,/d; s/^/$name,/p" "$work/out" >>"$work/rows"
}
for ((i = 0; i < rounds; i++)); do
    # Each goes first every other round.
    if ((i % 2)); then
        run new "$new" "$@"
        run old "$old" "$@"
    else
        run old "$old" "$@"
        run new "$new" "$@"
    fi
done
awk -F, '
    { k = sprintf("%-12s %-4s %sx %3s", $2, $3, $4, $5) }
    !(k in seen) { seen[k] = 1; order[++n] = k }
    !(($1, k) in best) || $7 < best[$1, k] { best[$1, k] = $7 }
    END {
        printf "%-26s %9s %9s %7s\n", "workload opts scale threads", "old ms", "new ms", "new/old"
        for (i = 1; i <= n; i++) {
            k = order[i]
            if (!(("old", k) in best) || !(("new", k) in best)) {
                print "compare.sh: only one build ran " k > "/dev/stderr"
                exit 1
            }
            r = best["new", k] / best["old", k]
            sum += log(r)
            printf "%-27s %9.3f %9.3f %7.3f\n", k, best["old", k], best["new", k], r
        }
        if (!n) exit 1
        printf "geometric mean of %d: %.3f (%.2fx as fast)\n", n, exp(sum / n), exp(-sum / n)
    }' "$work/rows"
