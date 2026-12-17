# examples/afterglow: the Afterglow reel (README.md here), the published
# web page and the README's banner.
#   afterglow_scene     afterglow.c: the reel, behind afterglow.h, with no
#                       platform code
#   afterglow-headless  main_headless.c: hashes, PNGs and the checks against
#                       expected.txt without a window; the tests run it
#   afterglow_record    rewrites expected.txt with the hashes the reel gives
#                       now (cmake --build build --target afterglow_record)
#   afterglow-web       the page's module: afterglow.js and .wasm, or with
#                       JB_WASM_THREADS afterglow-threads.js and .wasm, also
#                       copied into web/ (emscripten only)
#   afterglow-page      the page itself (emscripten, without threads):
#                       web/index.html, which loads its renderer worker
#                       (web/renderer.js, then worker.js) and the module
#                       beside it (web/afterglow.js; a threaded build's
#                       web/afterglow-threads.js and .wasm may join them,
#                       and without them the page takes one thread), and the
#                       single file web/afterglow-offline.html, which carries
#                       everything and also plays from file://. Serve web/.
#   afterglow-tool      afterglow.c's own command line (AFTERGLOW_MAIN; the
#                       art scripts build it with build.sh), under Node, for
#                       the cues the page's sound follows (emscripten only)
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

if(EMSCRIPTEN)
  # The page's module: Afterglow() resolves to it, in a browser, in a
  # Worker or under Node, with the functions worker.js calls.
  set(_afterglow_exports
    _render,_afterglow_prepare,_afterglow_shutdown,_afterglow_hash,_afterglow_records,_afterglow_primitives,_afterglow_ids,_afterglow_set_threads)
  set(_afterglow_module_options
    --no-entry -sEXPORTED_FUNCTIONS=${_afterglow_exports} -sEXPORTED_RUNTIME_METHODS=HEAPU8,wasmMemory
    -sMODULARIZE=1 -sEXPORT_NAME=Afterglow -sENVIRONMENT=web,node,worker -sFILESYSTEM=0
    -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=64MB -sSTACK_SIZE=1MB)
  add_executable(afterglow-web afterglow.c)
  set_target_properties(afterglow-web PROPERTIES OUTPUT_NAME afterglow SUFFIX .js)
  if(JB_WASM_THREADS)
    set_target_properties(afterglow-web PROPERTIES OUTPUT_NAME afterglow-threads)
  endif()
  target_link_libraries(afterglow-web PRIVATE jitterbug)
  jb_demo_c99(afterglow-web)
  # Threaded, its pool is the size the renderer gives its factory
  # (Module.jbPoolSize, web/renderer.js).
  target_link_options(afterglow-web PRIVATE ${_afterglow_module_options} ${JB_WASM_PAGE_THREADS})
  # Beside the page, which loads it from its own directory.
  add_custom_command(TARGET afterglow-web POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory ${CMAKE_CURRENT_BINARY_DIR}/web
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:afterglow-web>
      $<TARGET_FILE_DIR:afterglow-web>/$<TARGET_FILE_BASE_NAME:afterglow-web>.wasm
      ${CMAKE_CURRENT_BINARY_DIR}/web/
    VERBATIM)

  if(JB_TESTS)
    # The JavaScript's reader of expected.txt (web/reference.cjs, which
    # the pages' table and the checks use): the file itself, CRLF and
    # reordered copies read the same, broken ones are refused.
    add_test(NAME afterglow_reference
      COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} ${CMAKE_CURRENT_SOURCE_DIR}/web/test-reference.cjs
        ${_afterglow_expected})
    # The page's own module under Node: the functions worker.js calls
    # exist, and frames of every run hash as expected.txt says, both by
    # afterglow_hash and over the module's memory in JavaScript (hash.js).
    add_test(NAME afterglow_web_module
      COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} ${CMAKE_CURRENT_SOURCE_DIR}/web/test-module.cjs
        $<TARGET_FILE:afterglow-web> ${CMAKE_CURRENT_SOURCE_DIR} ${_afterglow_expected}
        ${JB_AFTERGLOW_STEP} 5)
    # The threaded module draws them on four threads a context.
    if(JB_WASM_THREADS)
      add_test(NAME afterglow_web_module_4t
        COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} ${CMAKE_CURRENT_SOURCE_DIR}/web/test-module.cjs
          $<TARGET_FILE:afterglow-web> ${CMAKE_CURRENT_SOURCE_DIR} ${_afterglow_expected}
          ${JB_AFTERGLOW_STEP} 17 4)
    endif()
  endif()

  if(NOT JB_WASM_THREADS)
    # The art tool's command line under Node, for `afterglow-tool cues`.
    # Its own flags (not jb_build_flags: it is the art scripts' program),
    # with the determinism ones.
    add_executable(afterglow-tool afterglow.c)
    target_compile_definitions(afterglow-tool PRIVATE AFTERGLOW_MAIN)
    target_compile_options(afterglow-tool PRIVATE -ffp-contract=off)
    set_target_properties(afterglow-tool PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
    target_link_libraries(afterglow-tool PRIVATE jitterbug)
    target_link_options(afterglow-tool PRIVATE
      -sNODERAWFS=1 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1MB)

    # The single-file player's module: the same, carried in the page.
    add_executable(afterglow-single afterglow.c)
    set_target_properties(afterglow-single PROPERTIES SUFFIX .js)
    target_link_libraries(afterglow-single PRIVATE jitterbug)
    jb_demo_c99(afterglow-single)
    target_link_options(afterglow-single PRIVATE ${_afterglow_module_options}
      -sSINGLE_FILE=1 -sSINGLE_FILE_BINARY_ENCODE=0)

    # The pages (web/assemble.cjs): player.html with its parts and the
    # reference, served (index.html, renderer.js beside it, and the
    # service worker that isolates it on GitHub Pages,
    # third_party/coi-serviceworker, with its licence, MIT) and in one
    # file (afterglow-offline.html).
    set(_afterglow_parts player.html worker.js sound.js transport.js hash.js expected.txt
      web/assemble.cjs web/reference.cjs web/renderer.js web/coi.html)
    list(TRANSFORM _afterglow_parts PREPEND ${CMAKE_CURRENT_SOURCE_DIR}/)
    set(_afterglow_web ${CMAKE_CURRENT_BINARY_DIR}/web)
    add_custom_command(
      OUTPUT ${_afterglow_web}/index.html ${_afterglow_web}/renderer.js ${_afterglow_web}/worker.js
        ${_afterglow_web}/afterglow-offline.html ${_afterglow_web}/cues.json
      COMMAND ${CMAKE_COMMAND} -E make_directory ${_afterglow_web}
      COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} ${CMAKE_CURRENT_SOURCE_DIR}/web/assemble.cjs
        ${CMAKE_CURRENT_SOURCE_DIR} $<TARGET_FILE:afterglow-tool> $<TARGET_FILE:afterglow-single>
        ${_afterglow_web}
      DEPENDS ${_afterglow_parts} afterglow-tool afterglow-single
      COMMENT "Assembling the Afterglow pages" VERBATIM)
    add_custom_target(afterglow-page ALL
      DEPENDS ${_afterglow_web}/index.html ${_afterglow_web}/renderer.js ${_afterglow_web}/worker.js
        ${_afterglow_web}/afterglow-offline.html afterglow-web)
    configure_file(${PROJECT_SOURCE_DIR}/third_party/coi-serviceworker/coi-serviceworker.js
      ${_afterglow_web}/coi-serviceworker.js COPYONLY)
    configure_file(${PROJECT_SOURCE_DIR}/third_party/coi-serviceworker/LICENSE
      ${_afterglow_web}/coi-serviceworker.LICENSE COPYONLY)
    if(JB_TESTS)
      # The page as built: every file it loads is in web/, and web/'s own
      # worker.js and afterglow.js draw frames that match expected.txt.
      add_test(NAME afterglow_page
        COMMAND ${CMAKE_CROSSCOMPILING_EMULATOR} ${CMAKE_CURRENT_SOURCE_DIR}/web/test-page.cjs
          ${_afterglow_web} ${CMAKE_CURRENT_SOURCE_DIR})
    endif()
  endif()
endif()
