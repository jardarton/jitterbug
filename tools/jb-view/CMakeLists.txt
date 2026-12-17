# tools/jb-view: a .jbm mesh or a .jbt texture drawn without a window, and
# written as PNGs (png, sheet) or reported on (inspect), or shown in a window
# (show); jb-view.c says what each file does and `jb-view --help` how to use
# it. Strict C99 against <jitterbug.h> and the .jbm header's layout
# (src/api/formats.h), with jitterbug_vk where the Vulkan backend is built
# (--backend vulkan). Built with JB_TOOLS, and with JB_TESTS for its tests;
# added after tests/ so that its Vulkan test can use jb_vk_force_tests.
#
# show's window (show.c, JB_VIEW_WINDOW) is built in where raylib 6 and
# raygui 5 are found (cmake/raylib.cmake; not for emscripten), with
# JB_VIEW_WINDOW AUTO, the default; ON requires them, OFF leaves the window
# out. Without it `jb-view show` says so and exits 1; the other verbs, and
# show --self-test (ui.c, show_test.c), are the same in every build.
set(JB_VIEW_WINDOW AUTO CACHE STRING "jb-view show's window (raylib and raygui): AUTO, ON or OFF")
set_property(CACHE JB_VIEW_WINDOW PROPERTY STRINGS AUTO ON OFF)
add_executable(jb-view jb-view.c view.c inspect.c sheet.c image.c json.c platform.c ui.c
  show_test.c)
target_link_libraries(jb-view PRIVATE jb_tools)
set_target_properties(jb-view PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(NOT MSVC)
  target_compile_options(jb-view PRIVATE -pedantic-errors)
endif()
set(_jv_window FALSE)
if(NOT JB_VIEW_WINDOW STREQUAL "OFF")
  include(${PROJECT_SOURCE_DIR}/cmake/raylib.cmake)
  jb_find_raylib(_jv_window)
  if(_jv_window)
    target_sources(jb-view PRIVATE show.c)
    target_link_libraries(jb-view PRIVATE jb_raygui)
    target_compile_definitions(jb-view PRIVATE JB_VIEW_WINDOW)
    message(STATUS "jb-view show: with its window (raylib and raygui)")
  elseif(JB_VIEW_WINDOW STREQUAL "ON")
    message(FATAL_ERROR "JB_VIEW_WINDOW=ON: ${_jv_window_WHY}")
  else()
    message(STATUS "jb-view show: no window (${_jv_window_WHY})")
  endif()
endif()
# sqrtf.
if(UNIX AND NOT APPLE)
  target_link_libraries(jb-view PRIVATE m)
endif()
if(TARGET jitterbug_vk)
  target_link_libraries(jb-view PRIVATE jitterbug_vk)
  target_compile_definitions(jb-view PRIVATE JB_VIEW_VK)
endif()
if(EMSCRIPTEN)
  # With JB_WASM_THREADS, the Workers of the programs run under Node.
  target_link_options(jb-view PRIVATE ${JB_WASM_NODE_POOL})
endif()
jb_install_tool(jb-view)

if(NOT JB_TESTS)
  return()
endif()

# jb-view-probe (probe.c): the tests' look at the PNGs, pixel by pixel, and
# their truncated files.
add_executable(jb-view-probe probe.c)
target_link_libraries(jb-view-probe PRIVATE jb_tools jb_tools_png)
set_target_properties(jb-view-probe PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)

# jb_view_image (test_image.c): image.c's rescaling and allocation, pixel
# by pixel.
add_executable(test_jb_view_image test_image.c image.c)
target_link_libraries(test_jb_view_image PRIVATE jb_tools)
set_target_properties(test_jb_view_image PROPERTIES
  C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
add_test(NAME jb_view_image COMMAND test_jb_view_image)

# The tests, on assets made from tests/files/inputs by jb-tex and jb-mesh
# and from the OBJs written below (jb_view_assets, the fixture the others
# need), each command run by check.cmake (which empties its directory
# first, so no stale output can pass) or jb_expect_status
# (tests/CMakeLists.txt), through CMAKE_CROSSCOMPILING_EMULATOR where there
# is one (Node). jb-view-probe reads back the PNGs' pixels.
#   jb_view_png, jb_view_png_texture, jb_view_sheet, jb_view_sheet_grid,
#   jb_view_inspect, jb_view_inspect_texture
#                       each verb on a mesh with its texture and on a
#                       palette-animated texture
#   jb_view_same        the PNGs and the JSON report the same bytes run
#                       twice, at 1 thread and at 4, with every switch on
#   jb_view_refused     a frame too small for the mesh (--max-primitives):
#                       jb_draw_mesh refused, status 3
#   jb_view_undrawn     a quad hidden behind another (hidden.obj): reported
#                       as hidden, and --fail-on-undrawn gives status 4
#   jb_view_nopixels    a sliver that covers no pixel (nopix.obj): reported
#                       as having no pixels, status 4
#   jb_view_translucent the two quads, both blended: neither is undrawn
#                       (each shows with its own blending off, the other
#                       still blended), the pixel in the middle has no ID
#   jb_view_buckets     the first-bucket map: a ramp of colours, and a
#                       face cut into polygons of several buckets hatched
#   jb_view_sheet_large a sheet over the 256 MiB budget, refused before
#                       anything is drawn (on wasm32 too)
#   jb_view_sheet_labels  a 1 x 1 display: the labels still drawn whole
#   jb_view_truncated_jbm, jb_view_truncated_jbt
#                       files with the right magic, cut short: status 1
#   jb_view_camera_fov, jb_view_camera_far
#                       a field of view too narrow to frame (status 2,
#                       naming --fov); a target and distance far out but
#                       representable in float, which draws
#   jb_view_strict, jb_view_strict_empty
#                       --strict: a slot given the checker, nothing drawn
#   jb_view_usage, jb_view_option_value, jb_view_same_path,
#   jb_view_require_conflict, jb_view_require_conflict2, jb_view_dashdash,
#   jb_view_bad_input, jb_view_bad_palette, jb_view_help
#                       the command line: refusals (status 2), "--" before
#                       a file named with a '-', an input that is not a
#                       .jbm or .jbt and a palette it lacks (status 1), and
#                       the usage text
#   jb_view_stdout_full, jb_view_sigpipe
#                       stdout that takes nothing (/dev/full), and a pipe
#                       whose reader has gone: status 1
#   jb_view_camera_up   a camera the renderer refuses once in float (up
#                       parallel to the view): status 2, naming the options
#   jb_view_strict_ids  --strict the same with and without --ids, and in a
#                       sheet; not_clear_colour counting colours alone
#   jb_view_materials   probes in meshes of 65535 and 65536 materials
#   jb_view_fallback, jb_view_require_fails
#                       without a Vulkan backend (the emscripten stub, or
#                       a build without jitterbug_vk): --backend vulkan
#                       draws on software and says so; --require-vulkan
#                       fails
#   jb_view_json, jb_view_json_values
#                       inspect --json is valid JSON, and its values read
#                       back (a UTF-8 path among them), where python3 is
#   jb_view_vk          on Vulkan (--require-vulkan, in the Vulkan tests'
#                       environment: jb_vk_force_tests), the same PNGs,
#                       first-bucket map and JSON report (but for its
#                       backend) as the software backend's
#   jb_view_probes      png and inspect --only-face, --opaque and
#                       --unblend-face: one face alone (described by its
#                       index in the mesh), blended faces' IDs showing,
#                       faces out of range refused (status 1), and --opaque
#                       with --unblend-face the same PNG as --opaque alone
#   jb_view_probes_held, jb_view_probes_held_json, jb_view_probes_opaque
#                       inspect's own probes with the options: with
#                       --unblend-face, another blended face showing no ID
#                       is not probed but reported not known (probing it
#                       would blend the requested face again); under
#                       --opaque none is made, and a face hidden is undrawn
#   jb_view_inspect_main  inspect without probe options, text and JSON, on
#                       the box, the palette texture and the blended quads:
#                       byte for byte what jb-view 0.8.0 wrote (fixtures/),
#                       but for the version
#   jb_view_show, jb_view_show_blended, jb_view_show_texture
#                       show --self-test (show_test.c, in every build: no
#                       window): the viewer's keys, drags and wheel turned
#                       into switches on the live context, camera and
#                       probes; a frame drawn only when something drawn
#                       changed; the view modes, the readout and the probes
#                       it gives (on the textured box, and on the two
#                       blended quads for the unblend probe); a texture's
#                       palettes stepped round and its zoom; the backend
#                       switched and back (the same pixels on Vulkan, or
#                       the fallback said). Each view saved is drawn again
#                       from the png command printed for it, by jb-view's
#                       own parser and png verb in the test, then by
#                       show_check.cmake as a process, and must be the
#                       same bytes; the printed inspect command must report
#                       the pixel pinned in the readout's words (one
#                       function makes both); and, where python3 is, the
#                       JSON saved beside each view must read back, name its
#                       commands as printed and agree with the inspect
#                       --json its inspect command gives (show_json_check.py)
#                       The self-test also checks: saves that would write
#                       over a file (a .png or .json there, the input, a
#                       symbolic link where the .json goes, made by the
#                       test where there are links) refused (both files
#                       made only where nothing is: O_EXCL), the default
#                       name skipping a number whose .json or .png is there
#                       (as another viewer's would be); a
#                       failed frame and a failed image leaving the frame on
#                       show stale (no readout, picking or save) until one
#                       succeeds (a test hook, fail_next); angles of 1e15
#                       turned at once, values at the options' limits given
#                       back as they take them, a pin outside the frame
#                       dropped at a change of scale and named by no --at;
#                       and the window's word wrapping on a long text with
#                       runs of spaces, nothing written past its line
#   jb_view_show_screenshot  show --screenshot to a hard link of the input
#                       mesh (with JB_VIEW_WINDOW, not Windows): refused,
#                       status 1, the mesh as it was
#   jb_view_show_bytes  a mesh named with a byte that is not UTF-8 (0xFF):
#                       the saved JSON gives the commands' bytes in
#                       argv_hex, and they run (POSIX shell and python3).
#                       On macOS, whose file systems (APFS) take only UTF-8
#                       names, a name with a character beyond ASCII (U+00E9)
#                       instead: the JSON strings give its bytes as they
#                       are, and the commands run
#   jb_view_show_fallback  the same with no Vulkan loader to be had
#                       (JB_VULKAN_LOADER naming none, or a build without
#                       jitterbug_vk): Vulkan asked for, software drawing,
#                       and the viewer says so
#   jb_view_show_vk     on Vulkan (jb_vk_force_tests): a short self-test
#                       begun on Vulkan (--require-vulkan): switches and the
#                       IDs drawn there and saved (their commands on Vulkan
#                       the same bytes), then switched to software and back,
#                       the same pixels
#   jb_view_show_keys   show --keys with a character that is no key:
#                       status 2
#   jb_view_show_window show --window-test: frames drawn with switches and
#                       views changed in a hidden window (with JB_VIEW_WINDOW),
#                       what the window shows read back and the frame found
#                       there pixel for pixel, enlarged and shrunk (a half,
#                       a third, a quarter): each window pixel the texel
#                       the mouse would pick there; skipped (77) where no window
#                       opens (no display), and run under Xvfb by the
#                       flake's checks.jb-view. Without JB_VIEW_WINDOW,
#                       jb_view_show_nowindow instead: status 1, saying so
set(_jv_dir ${CMAKE_CURRENT_BINARY_DIR}/test)
set(_jv_a ${_jv_dir}/assets)
set(_jv_in ${PROJECT_SOURCE_DIR}/tests/files/inputs)
set(_jv_check ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/check.cmake --)
set(_jv ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:jb-view>)
set(_jv_probe ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:jb-view-probe>)
set(_jv_tex ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:jb-tex>)
set(_jv_mesh ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:jb-mesh>)
set(_jv_box ${_jv_a}/box.jbm ${_jv_a}/rocks8.jbt)
set(_jv_tests)
set(_jv_ok NOT "Sanitizer|runtime error")

# The OBJs, written here as text and converted by jb_view_assets: a quad
# wholly behind a larger one from the default view, and a sliver beside a
# quad that covers no pixel.
file(WRITE ${_jv_dir}/src/hidden.obj
  "# jb-view's tests: a small quad hidden behind a large one\n"
  "v -40 -40 0\nv 40 -40 0\nv 40 40 0\nv -40 40 0\n"
  "v -10 -10 -20\nv 10 -10 -20\nv 10 10 -20\nv -10 10 -20\n"
  "usemtl front\nf 1 2 3 4\nusemtl back\nf 5 6 7 8\n")
file(WRITE ${_jv_dir}/src/nopix.obj
  "# jb-view's tests: a quad, and a sliver that covers no pixel\n"
  "v -40 -40 0\nv 40 -40 0\nv 40 40 0\nv -40 40 0\n"
  "v 60 10 0\nv 100 11 0\nv 80 11 0\n"
  "usemtl quad\nf 1 2 3 4\nusemtl speck\nf 5 6 7\n")

add_test(NAME jb_view_assets
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_a} ${_jv_check}
    ${_jv_tex} ${_jv_in}/rocks.png ${_jv_a}/rocks8.jbt
    --then ${_jv_tex} --depth 4 --frame ${_jv_in}/water1.png --frame ${_jv_in}/water2.png
      ${_jv_in}/water0.png ${_jv_a}/water4.jbt
    --then ${_jv_mesh} --texture stone=${_jv_a}/rocks8.jbt ${_jv_in}/box.obj ${_jv_a}/box.jbm
    --then ${_jv_mesh} ${_jv_dir}/src/hidden.obj ${_jv_a}/hidden.jbm
    --then ${_jv_mesh} --blend *=half ${_jv_dir}/src/hidden.obj ${_jv_a}/translucent.jbm
    --then ${_jv_mesh} --double-sided * ${_jv_dir}/src/nopix.obj ${_jv_a}/nopix.jbm
    --then ${_jv_probe} head 100 ${_jv_a}/box.jbm ${_jv_a}/truncated.jbm
    --then ${_jv_probe} head 40 ${_jv_a}/water4.jbt ${_jv_a}/truncated.jbt
    --then ${CMAKE_COMMAND} -E copy ${_jv_a}/box.jbm ${_jv_a}/-box.jbm
    --then ${CMAKE_COMMAND} -E copy ${_jv_a}/box.jbm "${_jv_a}/bé.jbm")
set_tests_properties(jb_view_assets PROPERTIES FIXTURES_SETUP jb_view)

# Each verb.
add_test(NAME jb_view_png
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/png
    "-DOUTPUT_0=box\\.png: 320 x 240\n.*box-ids\\.png: 320 x 240 \\(draw IDs\\)\n.*box-buckets\\.png: 320 x 240 \\(first-bucket map\\)"
    "-DOUTPUT_1=size 320 x 240\nat 160,120 [0-9a-f]+\ncount 000000 [1-9]"
    ${_jv_check}
    ${_jv} png ${_jv_box} -o ${_jv_dir}/png/box.png --ids ${_jv_dir}/png/box-ids.png
      --buckets ${_jv_dir}/png/box-buckets.png
    --then ${_jv_probe} png ${_jv_dir}/png/box-ids.png --at 160,120 --count 000000)
add_test(NAME jb_view_png_texture
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/png-texture "-DOUTPUT_0=water\\.png: 320 x 240"
    ${_jv_check} ${_jv} png ${_jv_a}/water4.jbt --palette 2 -o ${_jv_dir}/png-texture/water.png)
add_test(NAME jb_view_sheet
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/sheet "-DOUTPUT=sheet\\.png: [0-9]+ x [0-9]+, 8 cells"
    ${_jv_check} ${_jv} sheet ${_jv_box} -o ${_jv_dir}/sheet/sheet.png)
add_test(NAME jb_view_sheet_grid
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/sheet-grid
    "-DOUTPUT=grid\\.png: [0-9]+ x [0-9]+, 6 cells"
    ${_jv_check} ${_jv} sheet ${_jv_box} --rows 1x/2x,precise --cols base/dither/persp,subdiv=16
      --cell-scale 2 -o ${_jv_dir}/sheet-grid/grid.png)
add_test(NAME jb_view_inspect
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/inspect
    "-DOUTPUT=refused:  0 calls.*no ID \\(the clear, or only blended writes\\).*undrawn:  0 draws.*at \\(160, 120\\): colour [0-9a-f]+, id [0-9]+, mesh face.*at \\(2, 2\\): colour [0-9a-f]+, no ID.*status:   0"
    ${_jv_check} ${_jv} inspect ${_jv_box} --at 160,120 --at 2,2)
add_test(NAME jb_view_inspect_texture
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/inspect-texture
    "-DOUTPUT=texture, 16 x 16, 4-bit, 3 palettes \\(showing 1\\).*1 with an ID"
    ${_jv_check} ${_jv} inspect ${_jv_a}/water4.jbt --palette 1)
list(APPEND _jv_tests jb_view_png jb_view_png_texture jb_view_sheet jb_view_sheet_grid
  jb_view_inspect jb_view_inspect_texture)

# Determinism: every switch on, run at 1 thread and at 4.
set(_jv_all --scale 2 --dither --perspective --precise --subdivision 16 --geometry float
  --widescreen --rotate 10,20,0)
set(_s ${_jv_dir}/same)
add_test(NAME jb_view_same
  COMMAND ${CMAKE_COMMAND} -DDIR=${_s}
    "-DSAME=${_s}/a.png|${_s}/b.png|${_s}/a-ids.png|${_s}/b-ids.png|${_s}/a-b.png|${_s}/b-b.png|${_s}/stdout-1.txt|${_s}/stdout-3.txt|${_s}/a-sheet.png|${_s}/b-sheet.png"
    ${_jv_check}
    ${_jv} png ${_jv_box} ${_jv_all} --threads 1 -o ${_s}/a.png --ids ${_s}/a-ids.png
      --buckets ${_s}/a-b.png
    --then ${_jv} inspect --json ${_jv_box} ${_jv_all} --threads 1 --at 300,200
    --then ${_jv} png ${_jv_box} ${_jv_all} --threads 4 -o ${_s}/b.png --ids ${_s}/b-ids.png
      --buckets ${_s}/b-b.png
    --then ${_jv} inspect --json ${_jv_box} ${_jv_all} --threads 4 --at 300,200
    --then ${_jv} sheet ${_jv_box} --threads 1 -o ${_s}/a-sheet.png
    --then ${_jv} sheet ${_jv_box} --threads 4 -o ${_s}/b-sheet.png)
list(APPEND _jv_tests jb_view_same)

# What inspect finds.
jb_expect_status(jb_view_refused 3
  "refused:  1 call: out of memory 1.  first:  jb_draw_mesh: the frame is full.*max_primitives.*[1-9][0-9]* dropped \\(frame full\\).  dropped: .*not examined.*status:   3 \\(calls refused\\)"
  ${_jv_ok} COMMAND jb-view inspect --max-primitives 2 ${_jv_box})
jb_expect_status(jb_view_undrawn 4
  "undrawn:  1 draw recorded primitives but show no pixel.* 2 mesh face +1 +1 +[0-9]+: hidden.*status:   4"
  ${_jv_ok} COMMAND jb-view inspect --fail-on-undrawn ${_jv_a}/hidden.jbm)
jb_expect_status(jb_view_nopixels 4
  "undrawn:  1 draw recorded primitives but show no pixel.* 2 mesh face +1 +1 +[0-9]+: no pixels.*status:   4"
  ${_jv_ok} COMMAND jb-view inspect --fail-on-undrawn ${_jv_a}/nopix.jbm)
jb_expect_status(jb_view_translucent 0
  "\"no_id\": 76800.*\"pixels_unblended_in_place\": [1-9][0-9]*.*\"pixels_unblended_in_place\": [1-9][0-9]*.*\"undrawn\": \\[\\].*\"x\": 160, \"y\": 120, \"colour\": \"[0-9a-f]+\", \"id\": 0, \"what\": \"no id\".*\"status\": 0"
  ${_jv_ok}
  COMMAND jb-view inspect --json --fail-on-undrawn --at 160,120 ${_jv_a}/translucent.jbm)
list(APPEND _jv_tests jb_view_refused jb_view_undrawn jb_view_nopixels jb_view_translucent)

# The first-bucket map: the box's faces in several colours of the ramp;
# close up on the float path, the face filling the frame cut into polygons
# of several buckets (inspect: "buckets"), hatched with white.
add_test(NAME jb_view_buckets
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/buckets
    "-DOUTPUT_1=colours ([4-9]|[1-9][0-9]+)\ncount ffffff 0"
    "-DOUTPUT_2=mesh face +1 .* clipped buckets"
    "-DOUTPUT_4=count ffffff [1-9][0-9]*\ncount 0000ff [1-9][0-9]*"
    ${_jv_check}
    ${_jv} png ${_jv_box} --buckets ${_jv_dir}/buckets/box.png
    --then ${_jv_probe} png ${_jv_dir}/buckets/box.png --colours --count ffffff
    --then ${_jv} inspect ${_jv_box} --geometry float --distance 55
    --then ${_jv} png ${_jv_box} --geometry float --distance 55
      --buckets ${_jv_dir}/buckets/near.png
    --then ${_jv_probe} png ${_jv_dir}/buckets/near.png --count ffffff --count 0000ff)
list(APPEND _jv_tests jb_view_buckets)

# Sheets: too large (refused before drawing), and labels on cells too small
# for them (each column as wide as its label: ink of the label's colour,
# efefef, in the label strip above the 1 x 1 cell).
jb_expect_status(jb_view_sheet_large 1
  "the sheet would be [0-9]+ x [0-9]+ pixels \\([0-9]+ MiB\\): .*256 MiB"
  ${_jv_ok}
  COMMAND jb-view sheet ${_jv_box} --size 1024x512 --cell-scale 8 --cell base --cell base
    --cell base -o ${_jv_dir}/never.png)
add_test(NAME jb_view_sheet_labels
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/sheet-labels
    "-DOUTPUT_0=s\\.png: 180 x 21, 1 cells"
    "-DOUTPUT_1=count efefef [1-9][0-9]*"
    ${_jv_check}
    ${_jv} sheet ${_jv_a}/hidden.jbm --size 1x1 --cell 2x,precise,dither
      -o ${_jv_dir}/sheet-labels/s.png
    --then ${_jv_probe} png ${_jv_dir}/sheet-labels/s.png --count efefef 4,4,96,12)
list(APPEND _jv_tests jb_view_sheet_large jb_view_sheet_labels)

# Broken inputs and cameras.
jb_expect_status(jb_view_truncated_jbm 1 "truncated\\.jbm: (jb_mesh_load_mem: |shorter|its texture slots)"
  ${_jv_ok} COMMAND jb-view png ${_jv_a}/truncated.jbm -o ${_jv_dir}/never.png)
jb_expect_status(jb_view_truncated_jbt 1 "truncated\\.jbt: jb_texture_parse: "
  ${_jv_ok} COMMAND jb-view png ${_jv_a}/truncated.jbt -o ${_jv_dir}/never.png)
jb_expect_status(jb_view_camera_fov 2 "no camera can be made: --fov 1e-38: "
  ${_jv_ok} COMMAND jb-view png ${_jv_box} --fov 1e-38 -o ${_jv_dir}/never.png)
jb_expect_status(jb_view_camera_far 0 "camera:   eye \\(100000002004087734272\\.00"
  ${_jv_ok} COMMAND jb-view inspect ${_jv_box} --target 1e20,0,0 --distance 2e20 --yaw 0)
jb_expect_status(jb_view_strict 5 "--strict: 1 texture slot drawn with the checker.*status:   5"
  ${_jv_ok} COMMAND jb-view inspect --strict ${_jv_a}/box.jbm)
jb_expect_status(jb_view_strict_empty 5 "--strict: nothing drawn"
  ${_jv_ok} COMMAND jb-view png --strict ${_jv_box} --distance 1 -o ${_jv_dir}/strict.png)
jb_expect_status(jb_view_camera_up 2
  "no camera can be made: --target 1e\\+20,1e\\+20,1e\\+20 --distance 1e\\+13 --yaw 0 --pitch 89: .*up is parallel"
  ${_jv_ok}
  COMMAND jb-view png ${_jv_box} --target 1e20,1e20,1e20 --distance 1e13 --pitch 89 --yaw 0
    -o ${_jv_dir}/never.png)
# One frame, one answer: the quad lit to the clear colour exactly, so only
# its IDs say it was drawn; --strict draws with them whatever else is
# asked, and inspect counts no pixel off the clear colour.
add_test(NAME jb_view_strict_ids
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/strict-ids "-DSTATUS=0|0|0|0"
    "-DOUTPUT_3=\"drawn\": [1-9][0-9]*, .*\"not_clear_colour\": 0}"
    ${_jv_check}
    ${_jv} png ${_jv_a}/hidden.jbm --clear adadad --strict -o ${_jv_dir}/strict-ids/a.png
    --then ${_jv} png ${_jv_a}/hidden.jbm --clear adadad --strict -o ${_jv_dir}/strict-ids/b.png
      --ids ${_jv_dir}/strict-ids/b-ids.png
    --then ${_jv} sheet ${_jv_a}/hidden.jbm --clear adadad --strict --cell base
      -o ${_jv_dir}/strict-ids/s.png
    --then ${_jv} inspect --json ${_jv_a}/hidden.jbm --clear adadad)
# Blended faces probed in a mesh of 65535 and of 65536 materials (padded
# with unused ones): one slot more, or an unused one taken.
add_test(NAME jb_view_materials
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/materials "-DSTATUS=0|0|0|0"
    "-DOUTPUT_1=65535 materials.*16006 with its blending off.*785 with its blending off.*undrawn:  0 draws.*status:   0"
    "-DOUTPUT_3=65536 materials.*16006 with its blending off.*785 with its blending off.*undrawn:  0 draws.*status:   0"
    ${_jv_check}
    ${_jv_probe} pad ${_jv_a}/translucent.jbm ${_jv_dir}/materials/m65535.jbm 65535
    --then ${_jv} inspect --fail-on-undrawn ${_jv_dir}/materials/m65535.jbm
    --then ${_jv_probe} pad ${_jv_a}/translucent.jbm ${_jv_dir}/materials/m65536.jbm 65536
    --then ${_jv} inspect --fail-on-undrawn ${_jv_dir}/materials/m65536.jbm)
list(APPEND _jv_tests jb_view_truncated_jbm jb_view_truncated_jbt jb_view_camera_fov
  jb_view_camera_far jb_view_camera_up jb_view_strict jb_view_strict_empty jb_view_strict_ids
  jb_view_materials)

# The command line.
jb_expect_status(jb_view_usage 2 "--bogus: not an option"
  ${_jv_ok} COMMAND jb-view png --bogus ${_jv_box} -o ${_jv_dir}/never.png)
jb_expect_status(jb_view_option_value 2 "-o needs a value, not the option \"--ids\""
  ${_jv_ok} COMMAND jb-view png ${_jv_box} -o --ids ${_jv_dir}/never.png)
# One file named two ways: refused before anything is written. The same
# string; "./"; "sub/../"; and, where there are symbolic links, a link to a
# file already written and a link to one not written yet.
set(_p ${_jv_dir}/same-path)
set(_jv_same_status "0|2|2|2")
set(_jv_same_links)
if(NOT WIN32)
  set(_jv_same_status "0|2|2|2|0|2|0|2")
  set(_jv_same_links
    --then ${CMAKE_COMMAND} -E create_symlink same.png ${_p}/alias.png
    --then ${_jv} png ${_jv_box} -o ${_p}/same.png --ids ${_p}/alias.png
    --then ${CMAKE_COMMAND} -E create_symlink new.png ${_p}/dangling.png
    --then ${_jv} png ${_jv_box} -o ${_p}/new.png --ids ${_p}/dangling.png)
endif()
add_test(NAME jb_view_same_path
  COMMAND ${CMAKE_COMMAND} -DDIR=${_p} "-DSTATUS=${_jv_same_status}"
    "-DOUTPUT_1=-o .* and --ids .* are the same file"
    "-DOUTPUT_2=-o .* and --buckets .*/\./same\.png are the same file"
    "-DOUTPUT_3=--ids .* and --buckets .*/sub/\.\./same\.png are the same file"
    ${_jv_check}
    ${CMAKE_COMMAND} -E make_directory ${_p}/sub
    --then ${_jv} png ${_jv_box} -o ${_p}/same.png --ids ${_p}/same.png
    --then ${_jv} png ${_jv_box} -o ${_p}/same.png --buckets ${_p}/./same.png
    --then ${_jv} png ${_jv_box} --ids ${_p}/same.png --buckets ${_p}/sub/../same.png
    ${_jv_same_links})
jb_expect_status(jb_view_require_conflict 2 "--require-vulkan and --backend software"
  ${_jv_ok} COMMAND jb-view inspect --require-vulkan --backend software ${_jv_box})
jb_expect_status(jb_view_require_conflict2 2 "--require-vulkan and --backend software"
  ${_jv_ok} COMMAND jb-view inspect --backend software --require-vulkan ${_jv_box})
# "--" before a file named with a '-', given as it is in its directory.
add_test(NAME jb_view_dashdash
  COMMAND ${CMAKE_COMMAND} -DSTATUS=0 "-DOUTPUT=dash\\.png: 320 x 240"
    -P ${PROJECT_SOURCE_DIR}/tests/conformance/expect-status.cmake --
    ${_jv} png -o ${_jv_dir}/dash.png -- -box.jbm rocks8.jbt
  WORKING_DIRECTORY ${_jv_a})
jb_expect_status(jb_view_bad_input 1 "box\\.obj: neither a \\.jbm mesh nor a \\.jbt texture"
  ${_jv_ok} COMMAND jb-view png ${_jv_in}/box.obj -o ${_jv_dir}/never.png)
jb_expect_status(jb_view_bad_palette 1 "--palette 3: .*water4\\.jbt has 3 palettes \\(0\\.\\.2\\)"
  ${_jv_ok} COMMAND jb-view png ${_jv_a}/water4.jbt --palette 3 -o ${_jv_dir}/never.png)
jb_expect_status(jb_view_help 0 "Exit status:.*--fail-on-undrawn.*--strict"
  ${_jv_ok} COMMAND jb-view --help)
list(APPEND _jv_tests jb_view_usage jb_view_option_value jb_view_same_path
  jb_view_require_conflict jb_view_require_conflict2 jb_view_dashdash jb_view_bad_input
  jb_view_bad_palette)

# stdout that takes nothing (where /dev/full exists; not on Windows nor
# under Node): status 1, also with calls refused.
if(EXISTS /dev/full AND NOT WIN32 AND NOT EMSCRIPTEN)
  add_test(NAME jb_view_stdout_full
    COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/stdout-full -DSTDOUT_FILE=/dev/full -DSTATUS=1
      "-DOUTPUT=cannot write to stdout" ${_jv_check}
      ${_jv} inspect ${_jv_box}
      --then ${_jv} inspect --max-primitives 2 ${_jv_box})
  list(APPEND _jv_tests jb_view_stdout_full)
endif()

# A reader that has gone (a pipe closed before jb-view writes): the write
# fails and jb-view exits 1, rather than SIGPIPE ending it (where there is
# a shell: not on Windows nor under Node).
find_program(JB_VIEW_SH NAMES sh)
if(JB_VIEW_SH AND NOT WIN32 AND NOT EMSCRIPTEN)
  set(_q ${_jv_dir}/sigpipe)
  add_test(NAME jb_view_sigpipe
    COMMAND ${CMAKE_COMMAND} -DDIR=${_q} "-DOUTPUT_1=^1"
      "-DOUTPUT_0=cannot write to stdout" ${_jv_check}
      ${JB_VIEW_SH} -c "{ sleep 1; \"$0\" inspect \"$1\" \"$2\"; echo $? > \"$3\"; } | true"
        $<TARGET_FILE:jb-view> ${_jv_box} ${_q}/status.txt
      --then ${CMAKE_COMMAND} -E cat ${_q}/status.txt)
  list(APPEND _jv_tests jb_view_sigpipe)
endif()

if(EMSCRIPTEN OR NOT TARGET jitterbug_vk)
  jb_expect_status(jb_view_fallback 0 "drawing on the software backend.*backend:  software"
    ${_jv_ok} COMMAND jb-view inspect --backend vulkan ${_jv_box})
  jb_expect_status(jb_view_require_fails 1
    "(cannot make a context: .*\\(on Vulkan\\)|this build has no Vulkan backend)"
    ${_jv_ok} COMMAND jb-view inspect --require-vulkan ${_jv_box})
  list(APPEND _jv_tests jb_view_fallback jb_view_require_fails)
endif()

find_program(JB_VIEW_PYTHON NAMES python3)
if(JB_VIEW_PYTHON)
  add_test(NAME jb_view_json
    COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/json -DJSON=${JB_VIEW_PYTHON} "-DSTATUS=0|3|0"
      ${_jv_check}
      ${_jv} inspect --json ${_jv_box} --at 160,120 --at 0,0 --at 5000,5
      --then ${_jv} inspect --json --max-primitives 2 ${_jv_box}
      --then ${_jv} inspect --json ${_jv_a}/water4.jbt --palette 2 --at 160,120)
  add_test(NAME jb_view_json_values
    COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/json-values "-DSTATUS=0|0"
      "-DOUTPUT_1=values read back" ${_jv_check}
      ${_jv} inspect --json "${_jv_a}/bé.jbm" ${_jv_a}/rocks8.jbt --at 160,120
      --then ${JB_VIEW_PYTHON} -I ${CMAKE_CURRENT_SOURCE_DIR}/json_check.py
        ${_jv_dir}/json-values/stdout-0.txt "bé.jbm")
  list(APPEND _jv_tests jb_view_json jb_view_json_values)
else()
  message(STATUS "No python3: skipping jb_view_json and jb_view_json_values")
endif()

if(TARGET jitterbug_vk AND NOT EMSCRIPTEN AND COMMAND jb_vk_force_tests)
  set(_jv_vk --scale 2 --dither --perspective --precise --subdivision 16)
  set(_k ${_jv_dir}/vk)
  add_test(NAME jb_view_vk
    COMMAND ${CMAKE_COMMAND} -DDIR=${_k}
      "-DSAME=${_k}/soft.png|${_k}/vk.png|${_k}/soft-ids.png|${_k}/vk-ids.png|${_k}/soft-b.png|${_k}/vk-b.png|${_k}/soft-sheet.png|${_k}/vk-sheet.png"
      "-DSAME_TEXT=${_k}/stdout-4.txt|${_k}/stdout-5.txt" "-DIGNORE=\"backend\": "
      "-DOUTPUT_5=\"backend\": \"Vulkan: "
      ${_jv_check}
      ${_jv} png ${_jv_box} ${_jv_vk} -o ${_k}/soft.png --ids ${_k}/soft-ids.png
        --buckets ${_k}/soft-b.png
      --then ${_jv} png ${_jv_box} ${_jv_vk} --require-vulkan -o ${_k}/vk.png
        --ids ${_k}/vk-ids.png --buckets ${_k}/vk-b.png
      --then ${_jv} sheet ${_jv_box} -o ${_k}/soft-sheet.png
      --then ${_jv} sheet ${_jv_box} --require-vulkan -o ${_k}/vk-sheet.png
      --then ${_jv} inspect --json ${_jv_box} ${_jv_vk} --at 300,200
      --then ${_jv} inspect --json ${_jv_box} ${_jv_vk} --require-vulkan --at 300,200)
  jb_vk_force_tests(jb_view_vk)
  list(APPEND _jv_tests jb_view_vk)
endif()

# Probes from the command line.
add_test(NAME jb_view_probes
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/probes "-DSTATUS=0|0|0|1|1|0|0"
    "-DSAME=${_jv_dir}/probes/opaque.png|${_jv_dir}/probes/opaque-unblend.png"
    "-DOUTPUT_0=probes:   face 3 alone.*draws:    1 with an ID.*\n +1 mesh face +3 +0 +[0-9]+ +[0-9]+ +1 +[1-9]"
    "-DOUTPUT_1=\"probes\": {\"only_face\": null, \"opaque\": true, \"unblend_face\": null}.*\"x\": 160, \"y\": 120, \"colour\": \"[0-9a-f]+\", \"id\": [1-9]"
    "-DOUTPUT_2=probes:   face 0 unblended.*at \\(160, 120\\): colour [0-9a-f]+, id 1, mesh face 0 "
    "-DOUTPUT_3=--only-face 9: .*box\\.jbm has 9 faces \\(0\\.\\.8\\)"
    "-DOUTPUT_4=--unblend-face 2: .*translucent\\.jbm has 2 faces"
    ${_jv_check}
    ${_jv} inspect ${_jv_box} --only-face 3
    --then ${_jv} inspect --json ${_jv_a}/translucent.jbm --opaque --at 160,120
    --then ${_jv} inspect ${_jv_a}/translucent.jbm --unblend-face 0 --at 160,120
    --then ${_jv} png ${_jv_box} --only-face 9 -o ${_jv_dir}/probes/never.png
    --then ${_jv} png ${_jv_a}/translucent.jbm --unblend-face 2 -o ${_jv_dir}/probes/never.png
    --then ${_jv} png ${_jv_a}/translucent.jbm --opaque -o ${_jv_dir}/probes/opaque.png
    --then ${_jv} png ${_jv_a}/translucent.jbm --opaque --unblend-face 1
      -o ${_jv_dir}/probes/opaque-unblend.png)
# inspect without probe options: byte for byte what jb-view 0.8.0 wrote
# (fixtures/, recorded by it; the version lines aside), relative paths run
# in the assets' directory.
set(_f ${CMAKE_CURRENT_SOURCE_DIR}/fixtures)
set(_i ${_jv_dir}/inspect-main)
add_test(NAME jb_view_inspect_main
  COMMAND ${CMAKE_COMMAND} -DDIR=${_i}
    "-DSAME_TEXT=${_i}/stdout-0.txt|${_f}/inspect-box.json|${_i}/stdout-1.txt|${_f}/inspect-box.txt|${_i}/stdout-2.txt|${_f}/inspect-water4.json|${_i}/stdout-3.txt|${_f}/inspect-translucent.json"
    "-DIGNORE=(\"version\": |\\(jitterbug [0-9])"
    ${_jv_check}
    ${_jv} inspect --json box.jbm rocks8.jbt --at 160,120 --at 2,2
    --then ${_jv} inspect box.jbm rocks8.jbt --at 160,120
    --then ${_jv} inspect --json water4.jbt --palette 2 --at 160,120
    --then ${_jv} inspect --json translucent.jbm --at 160,120
  WORKING_DIRECTORY ${_jv_a})
# inspect's own probes with the probe options: with --unblend-face the
# other blended face showing no ID is not probed (its probe would blend the
# requested face again), and is not known, not counted; under --opaque no
# probe is made, and a face with no ID is undrawn.
jb_expect_status(jb_view_probes_held 0
  "2 mesh face +1 +1 +[0-9]+ +[0-9]+ +1 +0 +0\\.0% blended \\(not probed\\).*undrawn:  0 draws.*1 blended draw with no ID not probed \\(--unblend-face 0 holds the probe's material\\): not known, not counted"
  ${_jv_ok}
  COMMAND jb-view inspect ${_jv_a}/translucent.jbm --unblend-face 0 --fail-on-undrawn)
jb_expect_status(jb_view_probes_held_json 0
  "\"face\": 1, [^}]*\"pixels_unblended_in_place\": null}.*\"undrawn_unknown\": 1,"
  ${_jv_ok}
  COMMAND jb-view inspect --json ${_jv_a}/translucent.jbm --unblend-face 0)
jb_expect_status(jb_view_probes_opaque 4
  "undrawn:  1 draw recorded.*mesh face +1 +1 +[0-9]+: hidden"
  NOT "with its blending off|not probed|Sanitizer|runtime error"
  COMMAND jb-view inspect ${_jv_a}/translucent.jbm --opaque --fail-on-undrawn)
list(APPEND _jv_tests jb_view_probes jb_view_inspect_main jb_view_probes_held
  jb_view_probes_held_json jb_view_probes_opaque)

# show: the viewer's state without a window, and the window where built.
set(_jv_show ${CMAKE_COMMAND} -DJV=$<TARGET_FILE:jb-view>)
if(CMAKE_CROSSCOMPILING_EMULATOR)
  list(APPEND _jv_show "-DEMU=${CMAKE_CROSSCOMPILING_EMULATOR}")
endif()
if(JB_VIEW_PYTHON)
  list(APPEND _jv_show "-DJSON=${JB_VIEW_PYTHON}")
endif()
set(_jv_show_check -P ${CMAKE_CURRENT_SOURCE_DIR}/show_check.cmake --)
# Where there are symbolic links, one where a save's JSON would go: the
# self-test finds it and checks the save is refused.
set(_jv_link)
if(NOT WIN32 AND NOT EMSCRIPTEN)
  set(_jv_link -DLINK=${_jv_dir}/show/v-link.json -DLINK_TARGET=${_jv_a}/hidden.jbm)
endif()
add_test(NAME jb_view_show
  COMMAND ${_jv_show} -DDIR=${_jv_dir}/show "-DOUTPUT=PASS: [0-9]+ checks, 0 failed" ${_jv_link}
    ${_jv_show_check} ${_jv_box} -o ${_jv_dir}/show/v)
add_test(NAME jb_view_show_blended
  COMMAND ${_jv_show} -DDIR=${_jv_dir}/show-blended
    "-DOUTPUT=round trip unblend.*PASS: [0-9]+ checks, 0 failed"
    ${_jv_show_check} ${_jv_a}/translucent.jbm -o ${_jv_dir}/show-blended/v)
add_test(NAME jb_view_show_texture
  COMMAND ${_jv_show} -DDIR=${_jv_dir}/show-texture
    "-DOUTPUT=round trip palette.*PASS: [0-9]+ checks, 0 failed"
    ${_jv_show_check} ${_jv_a}/water4.jbt -o ${_jv_dir}/show-texture/v)
jb_expect_status(jb_view_show_keys 2 "--keys 2j: 'j' is no key of show's"
  ${_jv_ok} COMMAND jb-view show --self-test ${_jv_box} --keys 2j)
list(APPEND _jv_tests jb_view_show jb_view_show_blended jb_view_show_texture jb_view_show_keys)
# A file name that is not valid UTF-8 (byte 0xFF): the saved JSON gives
# the commands' bytes in argv_hex, and they run (POSIX, with python3). On
# macOS, which refuses such a name (EILSEQ), one in UTF-8 beyond ASCII
# (U+00E9, bytes C3 A9).
if(JB_VIEW_PYTHON AND JB_VIEW_SH AND NOT WIN32 AND NOT EMSCRIPTEN)
  set(_b ${_jv_dir}/show-bytes)
  if(APPLE)
    set(_jv_bytes "\\303\\251")
  else()
    set(_jv_bytes "\\377")
  endif()
  add_test(NAME jb_view_show_bytes
    COMMAND ${JB_VIEW_SH} -c "rm -rf \"$3\" && mkdir -p \"$3\" && n=\"$3/b$(printf '${_jv_bytes}')x.jbm\" && cp \"$2\" \"$n\" && \"$1\" show --self-test \"$n\" \"$4\" -o \"$3/v\" > \"$3/stdout.txt\" && \"$5\" -I \"$6\" \"$3/stdout.txt\" \"$1\""
      sh $<TARGET_FILE:jb-view> ${_jv_a}/box.jbm ${_b} ${_jv_a}/rocks8.jbt ${JB_VIEW_PYTHON}
      ${CMAKE_CURRENT_SOURCE_DIR}/show_json_check.py)
  set_tests_properties(jb_view_show_bytes PROPERTIES
    PASS_REGULAR_EXPRESSION "show_json_check.py: [1-9][0-9]* saved views")
  list(APPEND _jv_tests jb_view_show_bytes)
endif()
if(NOT EMSCRIPTEN)
  add_test(NAME jb_view_show_fallback
    COMMAND ${_jv_show} -DDIR=${_jv_dir}/show-fallback
      "-DOUTPUT=backend: Vulkan asked for, software .*PASS: [0-9]+ checks, 0 failed"
      ${_jv_show_check} ${_jv_box} -o ${_jv_dir}/show-fallback/v)
  set_tests_properties(jb_view_show_fallback PROPERTIES
    ENVIRONMENT "JB_VULKAN_LOADER=${_jv_dir}/no-such-libvulkan.so")
  list(APPEND _jv_tests jb_view_show_fallback)
endif()
if(TARGET jitterbug_vk AND NOT EMSCRIPTEN AND COMMAND jb_vk_force_tests)
  add_test(NAME jb_view_show_vk
    COMMAND ${_jv_show} -DDIR=${_jv_dir}/show-vk
      "-DOUTPUT=: a mesh, Vulkan.*backend: software, same pixels.*PASS: [0-9]+ checks, 0 failed"
      ${_jv_show_check} ${_jv_box} --require-vulkan -o ${_jv_dir}/show-vk/v)
  jb_vk_force_tests(jb_view_show_vk)
  list(APPEND _jv_tests jb_view_show_vk)
endif()
if(_jv_window)
  add_test(NAME jb_view_show_window COMMAND jb-view show --window-test ${_jv_box})
  if(NOT WIN32)
    # A screenshot path that is a hard link to the input: refused before
    # any window opens, the mesh left as it was.
    set(_s ${_jv_dir}/show-shot)
    add_test(NAME jb_view_show_screenshot
      COMMAND ${CMAKE_COMMAND} -DDIR=${_s} "-DSTATUS=0|0|1"
        "-DOUTPUT_2=--screenshot .*shot\\.png is the input .*m\\.jbm: not written over"
        "-DSAME=${_s}/m.jbm|${_jv_a}/box.jbm" ${_jv_check}
        ${CMAKE_COMMAND} -E copy ${_jv_a}/box.jbm ${_s}/m.jbm
        --then ${CMAKE_COMMAND} -E create_hardlink ${_s}/m.jbm ${_s}/shot.png
        --then ${_jv} show ${_s}/m.jbm --frames 1 --screenshot ${_s}/shot.png)
    list(APPEND _jv_tests jb_view_show_screenshot)
  endif()
  set_tests_properties(jb_view_show_window PROPERTIES SKIP_RETURN_CODE 77
    PASS_REGULAR_EXPRESSION "PASS: 0 failure|SKIP: no window")
else()
  jb_expect_status(jb_view_show_nowindow 1 "show: this build of jb-view has no window"
    ${_jv_ok} COMMAND jb-view show ${_jv_box})
  list(APPEND _jv_tests jb_view_show_nowindow)
endif()
if(_jv_window)
  list(APPEND _jv_tests jb_view_show_window)
endif()

set_tests_properties(${_jv_tests} PROPERTIES FIXTURES_REQUIRED jb_view)
