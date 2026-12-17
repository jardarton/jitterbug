# examples/afterglow: the Afterglow reel (README.md here).
#   afterglow_scene     afterglow.c: the reel, behind afterglow.h, with no
#                       platform code
#   afterglow-headless  main_headless.c: hashes, PNGs and the checks against
#                       expected.txt without a window; the tests run it
#   afterglow_record    rewrites expected.txt with the hashes the reel gives
#                       now (cmake --build build --target afterglow_record)
# The reel's code is strict C99 against <jitterbug.h> alone, with the
# library's warning and determinism flags (jb_build_flags: -ffp-contract=off).

add_library(afterglow_scene STATIC afterglow.c)
target_include_directories(afterglow_scene PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(afterglow_scene PUBLIC jitterbug)
# The reel calls libm itself (sqrtf, fmaxf, lroundf), which a shared
# jitterbug does not pass on.
if(UNIX AND NOT APPLE)
  target_link_libraries(afterglow_scene PUBLIC m)
endif()
jb_demo_c99(afterglow_scene)

add_executable(afterglow-headless main_headless.c)
target_link_libraries(afterglow-headless PRIVATE afterglow_scene)
jb_demo_c99(afterglow-headless)
if(EMSCRIPTEN)
  # Under Node, as demo-headless: the real file system, the exit status,
  # memory to grow into, and with JB_WASM_THREADS the Node pool. The reel's
  # static frame buffers (about 24 MB) must fit the initial memory, which
  # shared memory (threads) does not size by itself.
  target_link_options(afterglow-headless PRIVATE
    -sNODERAWFS=1 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=64MB -sMAXIMUM_MEMORY=4GB
    -sSTACK_SIZE=1MB ${JB_WASM_NODE_POOL})
endif()

set(_afterglow_expected ${CMAKE_CURRENT_SOURCE_DIR}/expected.txt)
if(NOT EMSCRIPTEN)
  add_custom_target(afterglow_record
    COMMAND afterglow-headless --record ${_afterglow_expected}
    COMMENT "Re-recording examples/afterglow/expected.txt" VERBATIM)
endif()

# The tests: frames of every run of expected.txt (1x, 3x and Guided), every
# JB_AFTERGLOW_STEP-th from a different first frame for each test, so that
# together they cover more of the reel; the whole reel is the flake's
# checks.afterglow-reel. With JB_DETERMINISM_SHORT (the checks under QEMU)
# a longer stride.
if(JB_TESTS)
  if(JB_DETERMINISM_SHORT)
    set(_afterglow_step 111)
  else()
    set(_afterglow_step 23)
  endif()
  set(JB_AFTERGLOW_STEP ${_afterglow_step} CACHE STRING
    "The stride of the afterglow tests' frames (expected.txt holds all 2220 of each run)")
  set(_afterglow_args --step ${JB_AFTERGLOW_STEP} --expect ${_afterglow_expected})
  # afterglow: one thread per context; afterglow_4t: four, where the build
  # has threads (natively, and wasm with JB_WASM_THREADS).
  add_test(NAME afterglow COMMAND afterglow-headless --threads 1 --start 0 ${_afterglow_args})
  if(JB_THREADS)
    add_test(NAME afterglow_4t COMMAND afterglow-headless --threads 4 --start 11 ${_afterglow_args})
  endif()
  # afterglow_vk: the same frames with every context forced onto Vulkan
  # (tests/vk_force.c), on lavapipe with validation: the end card's "same
  # pixels on CPU, Vulkan and WebAssembly".
  if(TARGET jb_vk_force)
    add_executable(afterglow-headless-vk main_headless.c)
    target_link_libraries(afterglow-headless-vk PRIVATE afterglow_scene jb_vk_force)
    jb_demo_c99(afterglow-headless-vk)
  endif()
  if(TARGET jb_vk_force AND COMMAND jb_vk_force_tests)
    add_test(NAME afterglow_vk COMMAND afterglow-headless-vk --threads 1 --start 0 ${_afterglow_args})
    jb_vk_force_tests(afterglow_vk)
  endif()
endif()
