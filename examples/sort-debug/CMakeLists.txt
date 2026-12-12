# examples/sort-debug: grass tufts on terrain, drawn once without a window,
# to show billboards' sort points (jb_billboard.sort_point) and debug draw
# IDs (jb_set_debug_ids, jb_frame_ids, jb_debug_record); sort-debug.c says
# how to run it. Strict C99 against <jitterbug.h>; the PNG writer is the
# vendored stb_image_write (png.c), built without the warning flags.

add_library(sort_debug_png STATIC png.c)
target_include_directories(sort_debug_png SYSTEM PUBLIC ${PROJECT_SOURCE_DIR}/third_party/stb)
set_target_properties(sort_debug_png PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)

add_executable(sort-debug sort-debug.c)
target_link_libraries(sort-debug PRIVATE jitterbug sort_debug_png jb_build_flags)
set_target_properties(sort-debug PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(NOT MSVC)
  target_compile_options(sort-debug PRIVATE -pedantic-errors)
endif()
if(EMSCRIPTEN)
  # Under Node: the real file system (the PNGs), the exit status and memory
  # to grow into for the scaled VRAM.
  target_link_options(sort-debug PRIVATE
    -sNODERAWFS=1 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4GB -sSTACK_SIZE=1MB)
endif()

if(JB_TESTS)
  # A tuft in the far half of its ground quad, at pixel (124, 192): hidden
  # by the quad when sorted by its centre, shown with its sort point, on
  # both geometry paths, and at 2x with both PNGs written (the facing-
  # weighted corner of jb_billboard's recipe: --sort-point).
  add_test(NAME sort_debug COMMAND sort-debug --at 124,192)
  set_tests_properties(sort_debug PROPERTIES
    PASS_REGULAR_EXPRESSION "\\(124, 192\\): id [0-9]+, mesh face \"terrain\"")
  add_test(NAME sort_debug_sort_point COMMAND sort-debug --sort-point --at 124,192)
  set_tests_properties(sort_debug_sort_point PROPERTIES
    PASS_REGULAR_EXPRESSION "\\(124, 192\\): id [0-9]+, billboard \"tufts\".* sort-point")
  add_test(NAME sort_debug_float COMMAND sort-debug --float --sort-point --at 124,192)
  set_tests_properties(sort_debug_float PROPERTIES
    PASS_REGULAR_EXPRESSION "\\(124, 192\\): id [0-9]+, billboard \"tufts\".* sort-point")
  add_test(NAME sort_debug_2x
    COMMAND sort-debug --scale 2 --sort-point --at 249,385
      --ids ${CMAKE_CURRENT_BINARY_DIR}/sort-debug-ids.png
      --buckets ${CMAKE_CURRENT_BINARY_DIR}/sort-debug-buckets.png)
  set_tests_properties(sort_debug_2x PROPERTIES
    PASS_REGULAR_EXPRESSION "\\(249, 385\\): id [0-9]+, billboard \"tufts\".* sort-point")
  # The marker above is printed only once the PNGs are written: a PNG that
  # cannot be written fails the run, before anything is printed.
  add_test(NAME sort_debug_png_refused
    COMMAND sort-debug --at 0,0 --ids ${CMAKE_CURRENT_BINARY_DIR}/no-such-directory/ids.png)
  set_tests_properties(sort_debug_png_refused PROPERTIES WILL_FAIL TRUE)
  # A device that takes no bytes: every write checked, the run fails
  # (where /dev/full exists; not on Windows nor under Node).
  if(EXISTS /dev/full AND NOT WIN32 AND NOT EMSCRIPTEN)
    add_test(NAME sort_debug_png_full
      COMMAND sort-debug --at 0,0 --ids /dev/full
        --buckets ${CMAKE_CURRENT_BINARY_DIR}/sort-debug-full-buckets.png)
    set_tests_properties(sort_debug_png_full PROPERTIES WILL_FAIL TRUE)
  endif()
endif()
