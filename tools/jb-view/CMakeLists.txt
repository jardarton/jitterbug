# tools/jb-view: a .jbm mesh or a .jbt texture drawn without a window, and
# written as PNGs (png, sheet) or reported on (inspect); jb-view.c says what
# each file does and `jb-view --help` how to use it. Strict C99 against
# <jitterbug.h> and the .jbm header's layout (src/api/formats.h), with
# jitterbug_vk where the Vulkan backend is built (--backend vulkan). Built
# with JB_TOOLS, and with JB_TESTS for its tests; added after tests/ so that
# its Vulkan test can use jb_vk_force_tests.
add_executable(jb-view jb-view.c view.c inspect.c sheet.c image.c)
target_link_libraries(jb-view PRIVATE jb_tools)
set_target_properties(jb-view PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(NOT MSVC)
  target_compile_options(jb-view PRIVATE -pedantic-errors)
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

# The tests, on assets made from tests/files/inputs by jb-tex and jb-mesh
# (jb_view_assets, the fixture every other test needs), each command run
# by check.cmake or jb_expect_status (tests/CMakeLists.txt) through
# CMAKE_CROSSCOMPILING_EMULATOR where there is one (Node):
#   jb_view_png, jb_view_png_texture, jb_view_sheet, jb_view_sheet_grid,
#   jb_view_inspect, jb_view_inspect_texture
#                       each verb on a mesh with its texture and on a
#                       palette-animated texture
#   jb_view_same        the PNGs and the JSON report the same bytes run
#                       twice, at 1 thread and at 4, with every switch on
#   jb_view_refused     a frame too small for the mesh (--max-primitives):
#                       jb_draw_mesh refused, status 3
#   jb_view_undrawn     a quad hidden behind another (hidden.obj, below):
#                       reported as hidden, and --fail-on-undrawn gives
#                       status 4
#   jb_view_usage, jb_view_bad_input, jb_view_bad_palette, jb_view_help
#                       the command line's refusals (status 2), an input
#                       that is not a .jbm or .jbt and a palette it lacks
#                       (status 1), and the usage text
#   jb_view_fallback    --backend vulkan without a Vulkan backend (the
#                       emscripten stub, or a build without jitterbug_vk):
#                       drawn on the software one, said so on stderr
#   jb_view_json        inspect --json is valid JSON (python3 -m json.tool;
#                       where python3 is found)
#   jb_view_vk          on Vulkan (--require-vulkan, in the Vulkan tests'
#                       environment: jb_vk_force_tests), the same PNGs as the
#                       software backend's
set(_jv_dir ${CMAKE_CURRENT_BINARY_DIR}/test)
set(_jv_in ${PROJECT_SOURCE_DIR}/tests/files/inputs)
set(_jv_check ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_SOURCE_DIR}/check.cmake --)
set(_jv ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:jb-view>)
set(_jv_tex ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:jb-tex>)
set(_jv_mesh ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:jb-mesh>)
set(_jv_box ${_jv_dir}/box.jbm ${_jv_dir}/rocks8.jbt)
set(_jv_tests)

# A quad wholly behind a larger one from the default view, for the undrawn
# report: written here, as text, and converted by jb_view_assets.
file(WRITE ${_jv_dir}/hidden.obj
  "# jb-view's tests: a small quad hidden behind a large one\n"
  "v -40 -40 0\nv 40 -40 0\nv 40 40 0\nv -40 40 0\n"
  "v -10 -10 -20\nv 10 -10 -20\nv 10 10 -20\nv -10 10 -20\n"
  "usemtl front\nf 1 2 3 4\nusemtl back\nf 5 6 7 8\n")

add_test(NAME jb_view_assets
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/assets ${_jv_check}
    ${_jv_tex} ${_jv_in}/rocks.png ${_jv_dir}/rocks8.jbt
    --then ${_jv_tex} --depth 4 --frame ${_jv_in}/water1.png --frame ${_jv_in}/water2.png
      ${_jv_in}/water0.png ${_jv_dir}/water4.jbt
    --then ${_jv_mesh} --texture stone=${_jv_dir}/rocks8.jbt ${_jv_in}/box.obj ${_jv_dir}/box.jbm
    --then ${_jv_mesh} ${_jv_dir}/hidden.obj ${_jv_dir}/hidden.jbm)
set_tests_properties(jb_view_assets PROPERTIES FIXTURES_SETUP jb_view)

add_test(NAME jb_view_png
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/png "-DOUTPUT=box\\.png: 320 x 240" ${_jv_check}
    ${_jv} png ${_jv_box} -o ${_jv_dir}/box.png --ids ${_jv_dir}/box-ids.png
      --buckets ${_jv_dir}/box-buckets.png)
add_test(NAME jb_view_png_texture
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/png-texture "-DOUTPUT=water\\.png: 320 x 240"
    ${_jv_check} ${_jv} png ${_jv_dir}/water4.jbt --palette 2 -o ${_jv_dir}/water.png)
add_test(NAME jb_view_sheet
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/sheet "-DOUTPUT=sheet\\.png: [0-9]+ x [0-9]+, 8 cells"
    ${_jv_check} ${_jv} sheet ${_jv_box} -o ${_jv_dir}/sheet.png)
add_test(NAME jb_view_sheet_grid
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/sheet-grid "-DOUTPUT=grid\\.png: [0-9]+ x [0-9]+, 6 cells"
    ${_jv_check} ${_jv} sheet ${_jv_box} --rows 1x/2x,precise --cols base/dither/persp,subdiv=16
      --cell-scale 2 -o ${_jv_dir}/grid.png)
add_test(NAME jb_view_inspect
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/inspect
    "-DOUTPUT=refused:  0 calls.*undrawn:  0 draws.*at \\(160, 120\\): colour [0-9a-f]+, id [0-9]+, mesh face.*status:   0"
    ${_jv_check} ${_jv} inspect ${_jv_box} --at 160,120)
add_test(NAME jb_view_inspect_texture
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/inspect-texture
    "-DOUTPUT=texture, 16 x 16, 4-bit, 3 palettes \\(showing 1\\).*1 with an ID"
    ${_jv_check} ${_jv} inspect ${_jv_dir}/water4.jbt --palette 1)
list(APPEND _jv_tests jb_view_png jb_view_png_texture jb_view_sheet jb_view_sheet_grid
  jb_view_inspect jb_view_inspect_texture)

# Determinism: every switch on, run at 1 thread and at 4.
set(_jv_all --scale 2 --dither --perspective --precise --subdivision 16 --geometry float
  --widescreen --rotate 10,20,0)
add_test(NAME jb_view_same
  COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/same
    "-DSAME=${_jv_dir}/same/a.png|${_jv_dir}/same/b.png|${_jv_dir}/same/a-ids.png|${_jv_dir}/same/b-ids.png|${_jv_dir}/same/stdout-1.txt|${_jv_dir}/same/stdout-3.txt|${_jv_dir}/same/a-sheet.png|${_jv_dir}/same/b-sheet.png"
    ${_jv_check}
    ${_jv} png ${_jv_box} ${_jv_all} --threads 1 -o ${_jv_dir}/same/a.png
      --ids ${_jv_dir}/same/a-ids.png
    --then ${_jv} inspect --json ${_jv_box} ${_jv_all} --threads 1 --at 300,200
    --then ${_jv} png ${_jv_box} ${_jv_all} --threads 4 -o ${_jv_dir}/same/b.png
      --ids ${_jv_dir}/same/b-ids.png
    --then ${_jv} inspect --json ${_jv_box} ${_jv_all} --threads 4 --at 300,200
    --then ${_jv} sheet ${_jv_box} --threads 1 -o ${_jv_dir}/same/a-sheet.png
    --then ${_jv} sheet ${_jv_box} --threads 4 -o ${_jv_dir}/same/b-sheet.png)
list(APPEND _jv_tests jb_view_same)

jb_expect_status(jb_view_refused 3
  "refused:  1 call: out of memory 1.  first:  jb_draw_mesh: the frame is full.*max_primitives.*[1-9][0-9]* dropped \\(frame full\\).  dropped: .*not examined.*status:   3 \\(calls refused\\)"
  NOT "Sanitizer|runtime error"
  COMMAND jb-view inspect --max-primitives 2 ${_jv_box})
jb_expect_status(jb_view_undrawn 4
  "undrawn:  1 draw recorded primitives but show no pixel.* 2 mesh face +1 +1 +[0-9]+: hidden.*status:   4"
  NOT "Sanitizer|runtime error"
  COMMAND jb-view inspect --fail-on-undrawn ${_jv_dir}/hidden.jbm)
jb_expect_status(jb_view_usage 2 "--bogus: not an option"
  NOT "Sanitizer|runtime error"
  COMMAND jb-view png --bogus ${_jv_box} -o ${_jv_dir}/never.png)
jb_expect_status(jb_view_bad_input 1 "box\\.obj: neither a \\.jbm mesh nor a \\.jbt texture"
  NOT "Sanitizer|runtime error"
  COMMAND jb-view png ${_jv_in}/box.obj -o ${_jv_dir}/never.png)
jb_expect_status(jb_view_bad_palette 1 "--palette 3: .*water4\\.jbt has 3 palettes \\(0\\.\\.2\\)"
  NOT "Sanitizer|runtime error"
  COMMAND jb-view png ${_jv_dir}/water4.jbt --palette 3 -o ${_jv_dir}/never.png)
jb_expect_status(jb_view_help 0 "Exit status:.*--fail-on-undrawn"
  NOT "Sanitizer|runtime error"
  COMMAND jb-view --help)
list(APPEND _jv_tests jb_view_refused jb_view_undrawn jb_view_usage jb_view_bad_input
  jb_view_bad_palette)

if(EMSCRIPTEN OR NOT TARGET jitterbug_vk)
  jb_expect_status(jb_view_fallback 0 "drawing on the software backend.*backend:  software"
    NOT "Sanitizer|runtime error"
    COMMAND jb-view inspect --backend vulkan ${_jv_box})
  list(APPEND _jv_tests jb_view_fallback)
endif()

find_program(JB_VIEW_PYTHON NAMES python3)
if(JB_VIEW_PYTHON)
  add_test(NAME jb_view_json
    COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/json -DJSON=${JB_VIEW_PYTHON} "-DSTATUS=0|3|0"
      ${_jv_check}
      ${_jv} inspect --json ${_jv_box} --at 160,120 --at 0,0 --at 5000,5
      --then ${_jv} inspect --json --max-primitives 2 ${_jv_box}
      --then ${_jv} inspect --json ${_jv_dir}/water4.jbt --palette 2 --at 160,120)
  list(APPEND _jv_tests jb_view_json)
else()
  message(STATUS "No python3: skipping jb_view_json")
endif()

if(TARGET jitterbug_vk AND NOT EMSCRIPTEN AND COMMAND jb_vk_force_tests)
  set(_jv_vk --scale 2 --dither --perspective --precise --subdivision 16)
  add_test(NAME jb_view_vk
    COMMAND ${CMAKE_COMMAND} -DDIR=${_jv_dir}/vk
      "-DSAME=${_jv_dir}/vk/soft.png|${_jv_dir}/vk/vk.png|${_jv_dir}/vk/soft-ids.png|${_jv_dir}/vk/vk-ids.png|${_jv_dir}/vk/soft-sheet.png|${_jv_dir}/vk/vk-sheet.png"
      ${_jv_check}
      ${_jv} png ${_jv_box} ${_jv_vk} -o ${_jv_dir}/vk/soft.png --ids ${_jv_dir}/vk/soft-ids.png
      --then ${_jv} png ${_jv_box} ${_jv_vk} --require-vulkan -o ${_jv_dir}/vk/vk.png
        --ids ${_jv_dir}/vk/vk-ids.png
      --then ${_jv} sheet ${_jv_box} -o ${_jv_dir}/vk/soft-sheet.png
      --then ${_jv} sheet ${_jv_box} --require-vulkan -o ${_jv_dir}/vk/vk-sheet.png)
  jb_vk_force_tests(jb_view_vk)
  list(APPEND _jv_tests jb_view_vk)
endif()

set_tests_properties(${_jv_tests} PROPERTIES FIXTURES_REQUIRED jb_view)
