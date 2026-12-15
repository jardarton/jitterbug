#!/usr/bin/env bash
# The Windows package (flake.nix, packages.windows-vk-tests): the programs
# run.ps1 runs, the data they read, run.ps1 and build-info.txt, in
# OUT/jitterbug-win.
#
#   tools/windows/package.sh BUILD SOURCE OUT
#
# BUILD is a Windows build with JB_TESTS, JB_TOOLS, JB_EXAMPLES and
# JB_VK_TEST_PROGRAMS, its programs built; SOURCE the source tree. The
# conformance lists are the ones the build's parity_jbc plays
# (JB_CONFORMANCE_FETCHED's too), with their notices.
set -euo pipefail

build=$1 src=$2 out=$3
pkg=$out/jitterbug-win

# The programs on either backend (JB_TEST_BACKEND), those on soft alone
# and their counterparts with jb_create forced onto Vulkan (jb_vk_force,
# tests/vk_force.c), and the self-checking API tests forced onto Vulkan.
programs=(
    tests/test_parity
    tests/test_vk_backend
    tests/test_vk_wide
    tests/test_seed_replay
    tests/test_seed_multi
    tests/test_seed_fixes
    tests/test_seed_rtt
    tests/test_checkpoint
    tests/test_clut_cache
    tests/test_gpu_smoke
    tests/test_gpu_smoke_stub
    tools/jb-bench/jb-bench
)
for p in friendly_scene sprite_scene draw3d_scene api_golden console_scene; do
    programs+=("tests/test_$p" "tests/test_${p}_vk")
done
for p in first-light/first-light-headless demo/demo-headless; do
    programs+=("examples/$p" "examples/$p-vk")
done
for p in api_frame_alpha frame_rows api_depth api_projection api_debug api_stats api_inflight \
    api_png; do
    programs+=("tests/test_${p}_vk")
done

mkdir -p "$pkg/bin" "$pkg/data/seed/scaled" "$pkg/data/conformance" "$pkg/data/first-light" \
    "$pkg/data/demo" "$pkg/data/scenes" "$pkg/licenses"
for p in "${programs[@]}"; do
    install -m 644 "$build/$p.exe" "$pkg/bin/"
done

# The seed traces, their golden images and the other scales' references.
install -m 644 "$src"/tests/seed/*.jbt "$src"/tests/seed/*.png "$pkg/data/seed/"
install -m 644 "$src"/tests/seed/scaled/* "$pkg/data/seed/scaled/"

# The conformance lists parity_jbc plays.
mapfile -t lists < <(cd "$build" && ctest --show-only=json-v1 |
    jq -r '.tests[] | select(.name == "parity_jbc") | .command | .[index("jbc") + 1:] | .[]')
[ "${#lists[@]}" -gt 0 ] || { echo "package.sh: parity_jbc plays no lists" >&2; exit 1; }
for l in "${lists[@]}"; do
    [ ! -e "$pkg/data/conformance/$(basename "$l")" ] ||
        { echo "package.sh: two lists named $(basename "$l")" >&2; exit 1; }
    install -m 644 "$l" "$pkg/data/conformance/"
done
fetched=$(grep '^JB_CONFORMANCE_FETCHED:' "$build/CMakeCache.txt" | cut -d= -f2-)
if [ -n "$fetched" ]; then
    install -m 644 "$fetched/NOTICE.md" "$pkg/data/conformance/NOTICE.md"
    install -m 644 "$fetched/third_party/ps1-tests/LICENSE" "$pkg/licenses/ps1-tests-LICENSE"
    install -m 644 "$fetched/third_party/psn00bsdk/LICENSE.md" "$pkg/licenses/psn00bsdk-LICENSE.md"
fi

install -m 644 "$src/examples/first-light/expected.txt" \
    "$src/examples/first-light/expected-depth.txt" "$pkg/data/first-light/"
install -m 644 "$src/examples/demo/expected.txt" "$pkg/data/demo/"
# The stored hashes of the public API's scenes.
install -m 644 "$src"/tests/{friendly,sprite,draw3d}_scene.txt "$pkg/data/scenes/"
install -m 644 "$src/tests/console_scene/expected.txt" "$pkg/data/scenes/console_scene.txt"
install -m 644 "$src/tools/windows/run.ps1" "$pkg/"
# jitterbug's licence and those of the code compiled into the programs.
install -m 644 "$src/LICENSE" "$pkg/licenses/jitterbug-LICENSE"
install -m 644 "$src/third_party/stb/LICENSE" "$pkg/licenses/stb-LICENSE"

# What it was built with, for run.ps1's summary.
cache() { grep "^$1:" "$build/CMakeCache.txt" | cut -d= -f2-; }
version=$(grep -E '^#define JB_VERSION_(MAJOR|MINOR|PATCH) ' "$src/include/jitterbug.h" |
    awk '{print $3}' | paste -sd.)
type=$(cache CMAKE_BUILD_TYPE)
{
    echo "jitterbug $version, x86_64-w64-mingw32 (UCRT), $type"
    echo "$("$(cache CMAKE_C_COMPILER)" --version | head -n 1)"
    echo "flags: $(cache CMAKE_C_FLAGS) $(cache "CMAKE_C_FLAGS_${type^^}") -ffp-contract=off," \
        "linked $(cache CMAKE_EXE_LINKER_FLAGS)"
} > "$pkg/build-info.txt"
