# Under emscripten every test runs under Node (the toolchain's
# CMAKE_CROSSCOMPILING_EMULATOR): with the real file system for the traces
# and PNGs in the source tree, its exit status passed on, memory that grows
# for the scaled VRAMs (64 MB at 8x), and the 8 MB stack native tests get
# (each worker thread's too). The build is single-threaded (JB_THREADS
# off) unless JB_WASM_THREADS is on, when every test has the pool of
# Workers the Node programs get (JB_WASM_NODE_POOL); what a
# single-threaded build leaves out is said where each test is added.
if(EMSCRIPTEN)
  add_link_options(-sNODERAWFS=1 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=4GB
    -sSTACK_SIZE=8MB ${JB_WASM_NODE_POOL})
  # Compiled as every build is, but linked at -O1: at -O3 each of about
  # ninety programs goes through all of Binaryen's passes, most of the
  # build's time. The examples, their pages and jb-bench, which check the
  # frame hashes too, are linked as users link.
  add_link_options($<$<CONFIG:Release>:-O1>)
endif()

# version: the library reports the version its header declares. Built as
# strict C99, so it also proves the public header is C99.
add_executable(test_version version.c)
target_link_libraries(test_version PRIVATE jitterbug jb_build_flags)
set_target_properties(test_version PROPERTIES
  C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(NOT MSVC)
  target_compile_options(test_version PRIVATE -pedantic-errors)
endif()
add_test(NAME version COMMAND test_version)

# header_cxx: the public header from C++.
include(CheckLanguage)
check_language(CXX)
if(CMAKE_CXX_COMPILER)
  enable_language(CXX)
  add_executable(test_header_cxx header_cxx.cpp)
  target_link_libraries(test_header_cxx PRIVATE jitterbug)
  set_target_properties(test_header_cxx PROPERTIES
    CXX_STANDARD 11 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
  if(NOT MSVC)
    target_compile_options(test_header_cxx PRIVATE -Wall -Wextra -pedantic-errors
      $<$<BOOL:${JB_WERROR}>:-Werror>)
    if(JB_SANITIZE)
      target_compile_options(test_header_cxx PRIVATE -fsanitize=address,undefined)
      target_link_options(test_header_cxx PRIVATE -fsanitize=address,undefined)
    endif()
  endif()
  add_test(NAME header_cxx COMMAND test_header_cxx)
  # abi_layout_cxx: abi_layout (below) as C++11.
  add_executable(test_abi_layout_cxx abi_layout_cxx.cpp)
  set_target_properties(test_abi_layout_cxx PROPERTIES
    CXX_STANDARD 11 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
  target_include_directories(test_abi_layout_cxx PRIVATE ${PROJECT_SOURCE_DIR}/src)
  target_link_libraries(test_abi_layout_cxx PRIVATE jitterbug)
  if(NOT MSVC)
    target_compile_options(test_abi_layout_cxx PRIVATE -Wall -Wextra -pedantic-errors
      -Werror=missing-field-initializers -Werror=switch $<$<BOOL:${JB_WERROR}>:-Werror>)
    if(JB_SANITIZE)
      target_compile_options(test_abi_layout_cxx PRIVATE -fsanitize=address,undefined)
      target_link_options(test_abi_layout_cxx PRIVATE -fsanitize=address,undefined)
    endif()
  endif()
  add_test(NAME abi_layout_cxx COMMAND test_abi_layout_cxx)
else()
  message(STATUS "No C++ compiler: skipping the header_cxx test")
endif()

# abi_layout: the layouts, constants and signatures compiled into programs
# (abi_layout.c; its tables, abi/tables.h, are made by abi/tables.py).
# jitterbug_vk's functions are only declared, so it needs no JB_VULKAN.
#   abi_layout_bites_*  the compiler refuses the test, with the message
#                       meant to say so, once the headers are changed in a
#                       way that breaks compiled programs
#                       (abi/layout_bites.cmake)
add_executable(test_abi_layout abi_layout.c)
set_target_properties(test_abi_layout PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(test_abi_layout PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_abi_layout PRIVATE jitterbug jb_build_flags)
if(NOT MSVC)
  target_compile_options(test_abi_layout PRIVATE -Werror=missing-field-initializers -Werror=switch)
endif()
add_test(NAME abi_layout COMMAND test_abi_layout)
if(NOT MSVC AND NOT EMSCRIPTEN)
  foreach(_jb_bite tail_field field_type blend_values sixth_result signature handshake)
    set(_jb_n abi_layout_bites_${_jb_bite})
    set(_jb_args -DBITE=${_jb_bite} -DSOURCE=${PROJECT_SOURCE_DIR})
    add_test(NAME ${_jb_n} COMMAND ${CMAKE_COMMAND} ${_jb_args} -DCC=${CMAKE_C_COMPILER}
      -DUNIT=abi_layout.c -DWORK=${CMAKE_CURRENT_BINARY_DIR}/${_jb_n}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/abi/layout_bites.cmake)
    if(CMAKE_CXX_COMPILER)
      add_test(NAME ${_jb_n}_cxx COMMAND ${CMAKE_COMMAND} ${_jb_args} -DCC=${CMAKE_CXX_COMPILER}
        -DUNIT=abi_layout_cxx.cpp -DWORK=${CMAKE_CURRENT_BINARY_DIR}/${_jb_n}_cxx
        -P ${CMAKE_CURRENT_SOURCE_DIR}/abi/layout_bites.cmake)
    endif()
  endforeach()
endif()

# assumptions: what src/core/assumptions.c asserts when it is compiled,
# checked again on values the compiler can't fold.
add_executable(test_assumptions assumptions.c)
target_link_libraries(test_assumptions PRIVATE jb_build_flags)
set_target_properties(test_assumptions PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
add_test(NAME assumptions COMMAND test_assumptions)

# jb_expect_status(NAME STATUS REGEX [NOT REGEX] COMMAND TARGET ARGS...): a
# test that requires an exact exit status and a diagnostic. The program
# must exit with exactly STATUS and print something REGEX matches (and
# nothing the NOT regex matches); PASS_REGULAR_EXPRESSION and WILL_FAIL
# would ignore the exit status. Run by conformance/expect-status.cmake,
# through CMAKE_CROSSCOMPILING_EMULATOR when there is one. Also used by
# conformance/CMakeLists.txt.
function(jb_expect_status name status regex)
  cmake_parse_arguments(PARSE_ARGV 3 _e "" "NOT" "COMMAND")
  if(NOT _e_COMMAND)
    message(FATAL_ERROR "jb_expect_status(${name}): COMMAND TARGET ARGS... is required")
  endif()
  list(POP_FRONT _e_COMMAND _target)
  set(_not)
  if(DEFINED _e_NOT)
    set(_not "-DNOT_OUTPUT=${_e_NOT}")
  endif()
  add_test(NAME ${name}
    COMMAND ${CMAKE_COMMAND} -DSTATUS=${status} "-DOUTPUT=${regex}" ${_not}
      -P ${PROJECT_SOURCE_DIR}/tests/conformance/expect-status.cmake --
      ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:${_target}> ${_e_COMMAND})
endfunction()

# isa: the CPU has, and executes, every instruction-set extension the
# compiler may use (tests/isa.c lists the instructions). With
# JB_ISA_EXPECT=x86-64-v3 (the x86-64-v3 check in flake.nix) it runs as
# `test_isa --expect x86-64-v3` and fails unless the build was compiled for
# x86-64-v3 and the CPU, or the QEMU model, advertises (CPUID) and executes
# every requirement of it beyond the baseline, as the x86-64 psABI defines
# the levels (from x86-64-v2: CMPXCHG16B, LAHF-SAHF, POPCNT, SSE3, SSE4.1,
# SSE4.2, SSSE3; from x86-64-v3: AVX, AVX2, BMI1, BMI2, F16C, FMA, LZCNT,
# MOVBE, and OSXSAVE, checked with xgetbv). Elsewhere it checks what the
# compiler was told it may use, which on the x86-64 baseline is nothing.
set(JB_ISA_EXPECT "" CACHE STRING "isa: the instruction-set level the build must be for (x86-64-v3)")
add_executable(test_isa isa.c)
target_link_libraries(test_isa PRIVATE jb_build_flags)
if(JB_ISA_EXPECT STREQUAL "")
  add_test(NAME isa COMMAND test_isa)
elseif(JB_ISA_EXPECT STREQUAL "x86-64-v3")
  add_test(NAME isa COMMAND test_isa --expect ${JB_ISA_EXPECT})
else()
  message(FATAL_ERROR "JB_ISA_EXPECT: only x86-64-v3 is known, not ${JB_ISA_EXPECT}")
endif()

# The device the Vulkan tests run on. By default Mesa's software driver
# (JB_LAVAPIPE_ICD), with no GPU and no display, as the flake's checks run
# them. JB_VK_TEST_DEVICE (a CMake cache entry, or the environment variable
# of that name when the build is configured) puts every one of them on
# another device instead, a real GPU: the loader's own drivers, or only
# JB_VK_TEST_ICD's where that is given (a driver manifest, *_icd.*.json),
# and among their devices the one whose name contains JB_VK_TEST_DEVICE
# (or the one at that index, a decimal number; src/vk/loader.c), which
# the tests get as JB_VULKAN_DEVICE and vk_backend and vk_smoke check
# they ran on:
#   cmake -B build-gpu -DJB_VK_TEST_DEVICE=RADV -DJB_LAVAPIPE_ICD=
# (docs/testing.md, "Running the Vulkan tests on a GPU"). Implicit layers
# stay off and the loader sees the validation layer (JB_VK_LAYER_PATH)
# alone besides; the backend opens the loader itself (src/vk/loader.h), so
# its directory is put on the library path. tests/lsan.supp: a driver's
# own leaks are not ours to fix.
set(JB_VK_TEST_DEVICE "$ENV{JB_VK_TEST_DEVICE}" CACHE STRING
  "Run the Vulkan tests on the device whose name contains this, not on lavapipe")
set(JB_VK_TEST_ICD "$ENV{JB_VK_TEST_ICD}" CACHE FILEPATH
  "With JB_VK_TEST_DEVICE: the driver manifest the Vulkan tests load (default: the loader's own)")
# Shared object library for the public API sources (JB_API_SOURCES), used
# by the tests that call src/api internals hidden by a shared library so
# those translation units are compiled once rather than per test.
add_library(jb_api_objects OBJECT ${JB_API_SOURCES})
set_target_properties(jb_api_objects PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(jb_api_objects PRIVATE
  ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(jb_api_objects PRIVATE jb_build_flags)

# JB_VK_TEST_VALIDATION: AUTO runs the Vulkan tests with Khronos'
# validation layer where it is found, and requires it on lavapipe when
# the build asked for Vulkan (JB_VULKAN=ON, as the flake's checks do); ON
# requires it on any device; OFF runs without it (on a GPU, for timings,
# or where the layer is not installed).
set(JB_VK_TEST_VALIDATION "AUTO" CACHE STRING
  "The Vulkan tests with Khronos' validation layer: AUTO, ON or OFF")
set_property(CACHE JB_VK_TEST_VALIDATION PROPERTY STRINGS AUTO ON OFF)
# JB_VK_TEST_SUITE: which Vulkan tests are registered when a test device
# is available:
#   FULL    every Vulkan test (the default; clang and sanitize checks)
#   HOST    host C code coverage: vk_smoke, vk_backend, vk_entry,
#           api_backend_*, parity_seed_vk, parity_depth_3x_vk, plus the
#           jb_vk_force / jb-bench / raylib-settings Vulkan tests (gcc and
#           O0 checks, where SPIR-V and lavapipe are identical to clang)
#   SHARED  only the tests that link the shared libjitterbug_vk library
#           (vk_smoke, api_backend_*, exports_vk, libdeps_vk,
#           libdeps_bites, jb_bench_check*_vk, raylib_settings)
set(JB_VK_TEST_SUITE "FULL" CACHE STRING
  "Vulkan test suite scope: FULL, HOST or SHARED")
set_property(CACHE JB_VK_TEST_SUITE PROPERTY STRINGS FULL HOST SHARED)
if(NOT JB_VK_TEST_SUITE MATCHES "^(FULL|HOST|SHARED)$")
  message(FATAL_ERROR "JB_VK_TEST_SUITE is FULL, HOST or SHARED, not ${JB_VK_TEST_SUITE}")
endif()
# Non-empty strings, not CMake truth: a device index 0 (or a name such as
# "N") is a choice, though if() reads it as false.
set(_jb_vk_tests OFF)
set(_jb_vk_device "")
set(_jb_vk_icd "")
# The name the public API's tests (api_backend_vulkan) expect in
# jb_backend_name: llvmpipe's on lavapipe, JB_VK_TEST_DEVICE's on a
# device it names, and for an index any ("Vulkan: ", which every name
# begins with).
set(_jb_vk_api_name "")
if(JB_HAVE_VULKAN AND NOT "${JB_VK_TEST_DEVICE}" STREQUAL "")
  set(_jb_vk_tests ON)
  set(_jb_vk_device "${JB_VK_TEST_DEVICE}")
  set(_jb_vk_icd "${JB_VK_TEST_ICD}")
  set(_jb_vk_on "${JB_VK_TEST_DEVICE}")
  if(_jb_vk_device MATCHES "^[0-9]+$")
    set(_jb_vk_api_name "Vulkan: ")
  else()
    set(_jb_vk_api_name "${_jb_vk_device}")
  endif()
elseif(JB_HAVE_VULKAN AND NOT "${JB_LAVAPIPE_ICD}" STREQUAL "")
  set(_jb_vk_tests ON)
  set(_jb_vk_icd "${JB_LAVAPIPE_ICD}")
  set(_jb_vk_on lavapipe)
  set(_jb_vk_api_name llvmpipe)
endif()
if(_jb_vk_tests)
  set(_jb_vk_env
    "VK_LOADER_LAYERS_DISABLE=~implicit~"
    "LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/lsan.supp:print_suppressions=0")
  if(NOT _jb_vk_icd STREQUAL "")
    list(APPEND _jb_vk_env "VK_DRIVER_FILES=${_jb_vk_icd}" "VK_ICD_FILENAMES=${_jb_vk_icd}")
  endif()
  # vk_backend checks the name of the device it ran on (an index names
  # none).
  set(_jb_vk_expect_device --expect-device llvmpipe)
  if(NOT _jb_vk_device STREQUAL "")
    list(APPEND _jb_vk_env "JB_VULKAN_DEVICE=${_jb_vk_device}")
    if(_jb_vk_device MATCHES "^[0-9]+$")
      set(_jb_vk_expect_device "")
    else()
      set(_jb_vk_expect_device --expect-device "${_jb_vk_device}")
    endif()
  endif()
  # The loader the tests have, by its path where it is known: Vulkan_LIBRARY
  # (not on Windows, where it is the SDK's import library, vulkan-1.lib),
  # else the build's JB_VULKAN_LOADER_DEFAULT; on macOS also one on
  # DYLD_LIBRARY_PATH. "" where the tests find it at run time by its name
  # (libvulkan.so.1 on the library path, vulkan-1.dll).
  set(_jb_vk_loader "")
  if(Vulkan_LIBRARY AND NOT WIN32 AND NOT Vulkan_LIBRARY MATCHES "MoltenVK")
    set(_jb_vk_loader "${Vulkan_LIBRARY}")
  elseif(NOT JB_VULKAN_LOADER_DEFAULT STREQUAL "")
    set(_jb_vk_loader "${JB_VULKAN_LOADER_DEFAULT}")
  endif()
  set(_jb_dyld_dirs "")
  if(APPLE)
    string(REPLACE ":" ";" _jb_dyld_dirs "$ENV{DYLD_LIBRARY_PATH}")
  endif()
  if(APPLE AND _jb_vk_loader STREQUAL "")
    find_library(_jb_vk_dyld_loader NAMES vulkan.1 vulkan HINTS ${_jb_dyld_dirs} NO_CACHE)
    if(_jb_vk_dyld_loader)
      set(_jb_vk_loader "${_jb_vk_dyld_loader}")
    endif()
  endif()
  # macOS: MoltenVK's library, which the backend opens itself where there
  # is no loader (src/vk/loader.c): JB_VK_TEST_MOLTENVK, else the
  # JB_VK_TEST_ICD manifest's library_path, else one found on
  # DYLD_LIBRARY_PATH or where libraries are installed.
  set(_jb_vk_moltenvk "")
  if(APPLE)
    set(JB_VK_TEST_MOLTENVK "" CACHE FILEPATH
      "macOS: MoltenVK's library for the Vulkan tests (default: JB_VK_TEST_ICD's, or found)")
    set(_jb_vk_moltenvk "${JB_VK_TEST_MOLTENVK}")
    if(_jb_vk_moltenvk STREQUAL "" AND NOT _jb_vk_icd STREQUAL "" AND EXISTS "${_jb_vk_icd}")
      file(READ "${_jb_vk_icd}" _jb_icd_json)
      string(JSON _jb_icd_lib ERROR_VARIABLE _jb_icd_err GET "${_jb_icd_json}" ICD library_path)
      if(_jb_icd_err STREQUAL "NOTFOUND" AND _jb_icd_lib MATCHES "libMoltenVK\\.dylib$")
        if(NOT IS_ABSOLUTE "${_jb_icd_lib}")
          get_filename_component(_jb_icd_dir "${_jb_vk_icd}" DIRECTORY)
          set(_jb_icd_lib "${_jb_icd_dir}/${_jb_icd_lib}")
        endif()
        set(_jb_vk_moltenvk "${_jb_icd_lib}")
      endif()
    endif()
    if(_jb_vk_moltenvk STREQUAL "")
      find_library(_jb_vk_found_moltenvk NAMES MoltenVK HINTS ${_jb_dyld_dirs} NO_CACHE)
      if(_jb_vk_found_moltenvk)
        set(_jb_vk_moltenvk "${_jb_vk_found_moltenvk}")
      endif()
    endif()
  endif()
  # The loader's own tests (a driver manifest it reads, the fake loader in
  # front of it, the validation layer) run wherever there is a loader,
  # known by its path or not: everywhere but macOS with no loader found,
  # where the tests run on MoltenVK alone (its directory on
  # DYLD_LIBRARY_PATH where it is known) without them.
  set(_jb_vk_has_loader ON)
  set(_jb_vk_env_mod "")
  set(_jb_vk_lib_dir "")
  if(APPLE AND _jb_vk_loader STREQUAL "")
    set(_jb_vk_has_loader OFF)
    set(_jb_where "found at run time: JB_VK_TEST_MOLTENVK not set")
    if(NOT _jb_vk_moltenvk STREQUAL "")
      get_filename_component(_jb_vk_lib_dir "${_jb_vk_moltenvk}" DIRECTORY)
      set(_jb_where "${_jb_vk_moltenvk}")
    endif()
    message(STATUS "No Vulkan loader (Vulkan_LIBRARY, JB_VULKAN_LOADER_DEFAULT, "
      "DYLD_LIBRARY_PATH): the Vulkan tests run on MoltenVK alone "
      "(${_jb_where}), without validation and without the loader's own tests")
  elseif(Vulkan_LIBRARY)
    get_filename_component(_jb_vk_lib_dir "${Vulkan_LIBRARY}" DIRECTORY)
  endif()
  if(NOT _jb_vk_lib_dir STREQUAL "")
    # macOS: dyld's DYLD_LIBRARY_PATH, tried first for any library a
    # program opens (src/vk/dynlib.c), as the Vulkan SDK's setup-env.sh
    # sets it.
    if(APPLE)
      list(APPEND _jb_vk_env_mod "DYLD_LIBRARY_PATH=path_list_prepend:${_jb_vk_lib_dir}")
    else()
      list(APPEND _jb_vk_env_mod "LD_LIBRARY_PATH=path_list_prepend:${_jb_vk_lib_dir}")
    endif()
  endif()
  # Validation: always with synchronisation validation: a layer that can
  # enable it through neither VK_EXT_layer_settings nor
  # VK_EXT_validation_features is refused when the backend is created
  # (src/vk/loader.c), so the tests fail rather than run without it.
  set(_jb_vk_validation "")
  set(_jb_vk_layers "")
  if(NOT JB_VK_TEST_VALIDATION MATCHES "^(AUTO|ON|OFF)$")
    message(FATAL_ERROR "JB_VK_TEST_VALIDATION is AUTO, ON or OFF, not ${JB_VK_TEST_VALIDATION}")
  endif()
  if(NOT _jb_vk_has_loader)
    if(JB_VK_TEST_VALIDATION STREQUAL "ON")
      message(FATAL_ERROR "JB_VK_TEST_VALIDATION=ON needs a Vulkan loader (Vulkan_LIBRARY or "
        "JB_VULKAN_LOADER_DEFAULT): MoltenVK alone has no layers")
    endif()
  elseif(NOT JB_VK_TEST_VALIDATION STREQUAL "OFF")
    set(_jb_vk_layers "${JB_VK_LAYER_PATH}")
    if(NOT _jb_vk_layers)
      find_path(JB_VK_LAYER_FOUND VkLayer_khronos_validation.json
        PATH_SUFFIXES share/vulkan/explicit_layer.d)
      if(JB_VK_LAYER_FOUND)
        set(_jb_vk_layers "${JB_VK_LAYER_FOUND}")
      endif()
    endif()
  endif()
  if(_jb_vk_layers AND EXISTS "${_jb_vk_layers}/VkLayer_khronos_validation.json")
    list(APPEND _jb_vk_env "VK_ADD_LAYER_PATH=${_jb_vk_layers}")
    set(_jb_vk_validation --validation)
  elseif(JB_VK_TEST_VALIDATION STREQUAL "ON" OR
      (JB_VK_TEST_VALIDATION STREQUAL "AUTO" AND JB_VULKAN STREQUAL "ON" AND
       _jb_vk_on STREQUAL "lavapipe"))
    message(FATAL_ERROR "The Vulkan tests on ${_jb_vk_on} need a validation layer: set "
      "JB_VK_LAYER_PATH to the directory of VkLayer_khronos_validation.json")
  elseif(JB_VK_TEST_VALIDATION STREQUAL "OFF")
    message(STATUS "JB_VK_TEST_VALIDATION=OFF: the Vulkan tests run without validation")
  elseif(NOT _jb_vk_has_loader)
    # MoltenVK alone: said above.
  else()
    message(STATUS "No Vulkan validation layer (JB_VK_LAYER_PATH): the Vulkan tests run without it")
  endif()
  if(NOT _jb_vk_icd STREQUAL "")
    message(STATUS "The Vulkan tests run on ${_jb_vk_on} (${_jb_vk_icd})")
  else()
    message(STATUS "The Vulkan tests run on ${_jb_vk_on} (the loader's own drivers)")
  endif()
endif()

# vk_smoke: the machine can run the Vulkan tests: an instance and a device
# with what the Vulkan backend needs (Vulkan 1.2, a compute queue,
# shaderInt64, timelineSemaphore) on lavapipe, or on JB_VK_TEST_DEVICE. It
# tests the machine, not jitterbug.
if(_jb_vk_tests AND TARGET Vulkan::Vulkan)
  add_executable(test_vk_smoke vk_smoke.c)
  target_link_libraries(test_vk_smoke PRIVATE Vulkan::Vulkan jb_build_flags)
  set_target_properties(test_vk_smoke PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  add_test(NAME vk_smoke COMMAND test_vk_smoke)
  set_tests_properties(vk_smoke PROPERTIES ENVIRONMENT "${_jb_vk_env}")
elseif(_jb_vk_tests)
  # It links the loader, which the backend and its other tests open
  # themselves: they run without it.
  message(STATUS "No Vulkan loader library found (Vulkan_LIBRARY): vk_smoke not built")
elseif(JB_HAVE_VULKAN)
  message(STATUS "Neither JB_LAVAPIPE_ICD nor JB_VK_TEST_DEVICE set: skipping the Vulkan tests")
endif()

# vk_backend: the Vulkan backend (src/vk) against the software one, byte
# for byte, through the backend operations: fills, loads, copies, stores
# and scanout, and its creation and configuration (vk_backend.c). It must
# run on lavapipe ("llvmpipe"), or on JB_VK_TEST_DEVICE, with no
# validation error.
# vk_wide: src/vk/shaders/wide.glsl on the device against src/raster/wide.h
# on the shared boundary vectors and random inputs.
# With JB_VK_TEST_PROGRAMS the programs are built without a test device
# too, for another machine's drivers (the Windows package, tools/windows),
# and not registered.
if((_jb_vk_tests AND NOT JB_VK_TEST_SUITE STREQUAL "SHARED")
    OR (JB_HAVE_VULKAN AND JB_VK_TEST_PROGRAMS))
  add_executable(test_vk_backend vk_backend.c)
  # The build with the fault hook (CMakeLists.txt): vk_backend fails
  # chosen Vulkan calls.
  target_link_libraries(test_vk_backend PRIVATE jitterbug_vk_faults jb_internal jb_build_flags)
  set_target_properties(test_vk_backend PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)

  set(_jb_vk_test_spv "${CMAKE_CURRENT_BINARY_DIR}/vk_shaders")
  file(MAKE_DIRECTORY "${_jb_vk_test_spv}")
  jb_vk_shader(_jb_vk_wide_inc "${CMAKE_CURRENT_SOURCE_DIR}/vk_wide.comp" "${_jb_vk_test_spv}")
  jb_vk_shader(_jb_vk_persp_inc "${CMAKE_CURRENT_SOURCE_DIR}/vk_persp.comp" "${_jb_vk_test_spv}")
  add_executable(test_vk_wide vk_wide.c "${_jb_vk_wide_inc}" "${_jb_vk_persp_inc}")
  target_include_directories(test_vk_wide PRIVATE "${_jb_vk_test_spv}")
  target_link_libraries(test_vk_wide PRIVATE jb_vk_internal jb_internal jb_build_flags)
  set_target_properties(test_vk_wide PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
endif()
if(_jb_vk_tests AND NOT JB_VK_TEST_SUITE STREQUAL "SHARED")
  set(_jb_vk_core_tests "")
  foreach(_part 1 2 3 4)
    add_test(NAME vk_backend_${_part}
      COMMAND test_vk_backend ${_jb_vk_validation} ${_jb_vk_expect_device} --part ${_part})
    list(APPEND _jb_vk_core_tests vk_backend_${_part})
  endforeach()
  if(JB_VK_TEST_SUITE STREQUAL "FULL")
    add_test(NAME vk_wide COMMAND test_vk_wide ${_jb_vk_validation})
    list(APPEND _jb_vk_core_tests vk_wide)
  endif()

  set_tests_properties(${_jb_vk_core_tests} PROPERTIES ENVIRONMENT "${_jb_vk_env}")
  if(_jb_vk_env_mod)
    set_tests_properties(${_jb_vk_core_tests} PROPERTIES ENVIRONMENT_MODIFICATION
      "${_jb_vk_env_mod}")
  endif()
endif()

# The Vulkan backend through the public API alone (api_backend.c), linked
# as a program links it (jitterbug and jitterbug_vk, shared or static):
#   api_backend_no_loader  JB_VULKAN_LOADER names a loader that is not
#                          there: forced, JB_ERROR_UNSUPPORTED; with the
#                          fallback, the software backend (in every native
#                          build with jitterbug_vk, lavapipe or not); and
#                          jb_vulkan_devices finds no Vulkan
#   api_backend_stub       the same for the WebAssembly stub, under Node
#   api_backend_no_driver  a loader with no driver (VK_DRIVER_FILES naming
#                          none): the same
#   api_backend_no_device  JB_VULKAN_DEVICE naming a device that is not
#                          there: the same (and api_backend_no_devices,
#                          _no_int64 and _limit below)
#   api_backend_vulkan     on the tests' device, with validation: forced and with the
#                          fallback, on Vulkan with the software backend's
#                          pixels, and every host allocation failing in
#                          turn out of memory, never a fallback
# vk_entry: the entry point where the public API cannot make it fail
# (vk_entry.c): another release's request, device and host memory, a
# driver that will not start, the loader; built from the library's
# sources with the fault build of the backend.
if(TARGET jitterbug_vk)
  add_executable(test_api_backend api_backend.c)
  target_link_libraries(test_api_backend PRIVATE jitterbug_vk jb_build_flags)
  set_target_properties(test_api_backend PROPERTIES
    C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  if(NOT MSVC)
    target_compile_options(test_api_backend PRIVATE -pedantic-errors)
  endif()
  if(JB_VULKAN_STUB)
    # The WebAssembly stub (CMakeLists.txt): under Node, jb_vulkan forced
    # is JB_ERROR_UNSUPPORTED, the fallback the software backend with its
    # pixels, and jb_vulkan_devices finds no Vulkan.
    add_test(NAME api_backend_stub
      COMMAND test_api_backend unavailable "no Vulkan in a WebAssembly build" none)
  else()
    add_test(NAME api_backend_no_loader
      COMMAND test_api_backend unavailable "no Vulkan loader" none)
    set_tests_properties(api_backend_no_loader PROPERTIES ENVIRONMENT
      "JB_VULKAN_LOADER=${CMAKE_CURRENT_BINARY_DIR}/no-such-vulkan/libvulkan.so.1")
  endif()
  # On the Vulkan tests' device (lavapipe, or JB_VK_TEST_DEVICE's):
  #   api_backend_devices      the list and jb_config.backend_device
  #                            (by id, index and name; ones that are not
  #                            there), jb_vulkan_context_device
  #   api_backend_devices_env  the same with JB_VULKAN_DEVICE naming no
  #                            device: the field wins over it
  if(_jb_vk_tests)
    add_test(NAME api_backend_no_device
      COMMAND test_api_backend unavailable "no suitable Vulkan device matches")
    add_test(NAME api_backend_vulkan COMMAND test_api_backend vulkan "${_jb_vk_api_name}")
    add_test(NAME api_backend_devices COMMAND test_api_backend devices "${_jb_vk_api_name}")
    add_test(NAME api_backend_devices_env
      COMMAND test_api_backend devices "${_jb_vk_api_name}" env)
    set(_jb_vk_api_env ${_jb_vk_env})
    if(_jb_vk_validation)
      list(APPEND _jb_vk_api_env JB_VULKAN_VALIDATION=1)
    endif()
    set_tests_properties(api_backend_vulkan api_backend_devices PROPERTIES
      ENVIRONMENT "${_jb_vk_api_env}")
    set_tests_properties(api_backend_devices_env PROPERTIES ENVIRONMENT
      "${_jb_vk_api_env};JB_VULKAN_DEVICE=no such device")
    set_tests_properties(api_backend_no_device PROPERTIES ENVIRONMENT
      "${_jb_vk_env};JB_VULKAN_DEVICE=no such device")
    # The loader's own tests (_jb_vk_has_loader): none on MoltenVK alone.
    set(_jb_vk_loader_tests "")
    if(_jb_vk_has_loader)
      add_test(NAME api_backend_no_driver
        COMMAND test_api_backend unavailable "no Vulkan driver the loader can use" none)
      set(_jb_vk_no_driver "${CMAKE_CURRENT_BINARY_DIR}/no-such-driver.json")
      set_tests_properties(api_backend_no_driver PROPERTIES ENVIRONMENT
        "VK_DRIVER_FILES=${_jb_vk_no_driver};VK_ICD_FILENAMES=${_jb_vk_no_driver};VK_LOADER_LAYERS_DISABLE=~implicit~;LSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/lsan.supp:print_suppressions=0")
      list(APPEND _jb_vk_loader_tests api_backend_no_driver)
    endif()

    set(_jb_vk_entry_test "")
    if(NOT JB_VK_TEST_SUITE STREQUAL "SHARED")
      add_executable(test_vk_entry vk_entry.c $<TARGET_OBJECTS:jb_api_objects>)
      target_include_directories(test_vk_entry PRIVATE ${PROJECT_SOURCE_DIR}/src)
      target_link_libraries(test_vk_entry PRIVATE jitterbug_vk_faults jb_internal jb_build_flags)
      set_target_properties(test_vk_entry PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
      # JB_THREADS=OFF: a pool with no chunk marks (src/soft/workers.c).
      if(NOT JB_THREADS)
        target_compile_definitions(test_vk_entry PRIVATE JBI_NO_THREADS)
      endif()
      add_test(NAME vk_entry COMMAND test_vk_entry ${_jb_vk_validation})
      # The library it names as the loader option (JB_TEST_VK_LOADER): on
      # macOS the tests' loader by its path, which may be on no library
      # path (JB_VULKAN_LOADER_DEFAULT), or on MoltenVK alone MoltenVK's,
      # by its name where its path is not known; elsewhere the platform's
      # name for the loader (vk_entry.c: vulkan-1.dll, libvulkan.so.1).
      set(_jb_entry_env ${_jb_vk_env})
      if(APPLE AND _jb_vk_has_loader)
        list(APPEND _jb_entry_env "JB_TEST_VK_LOADER=${_jb_vk_loader}")
      elseif(APPLE AND NOT _jb_vk_moltenvk STREQUAL "")
        list(APPEND _jb_entry_env "JB_TEST_VK_LOADER=${_jb_vk_moltenvk}")
      elseif(APPLE)
        list(APPEND _jb_entry_env "JB_TEST_VK_LOADER=libMoltenVK.dylib")
      endif()
      set_tests_properties(vk_entry PROPERTIES ENVIRONMENT "${_jb_entry_env}")
      set(_jb_vk_entry_test vk_entry)
    endif()

    # What lavapipe has, taken away by a loader of the tests' own in front
    # of the real one (vk_fake_loader.c, JB_FAKE_VULKAN):
    #   api_backend_no_devices  the loader enumerates no device
    #   api_backend_no_int64    the device lacks shaderInt64
    #   api_backend_limit       its storage buffers hold 5 MB: 3x is
    #                           unsupported at creation and as a resize,
    #                           which keeps the old scale and pixels
    set(_jb_vk_fake_tests)
    if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE) AND _jb_vk_has_loader)
      add_library(jb_vk_fake_loader MODULE vk_fake_loader.c)
      target_include_directories(jb_vk_fake_loader SYSTEM PRIVATE "${Vulkan_INCLUDE_DIR}")
      target_link_libraries(jb_vk_fake_loader PRIVATE ${CMAKE_DL_LIBS})
      set_target_properties(jb_vk_fake_loader PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
        PREFIX "lib" SUFFIX ".so" LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
      # By the generator's own path for it: a multi-config one (Ninja
      # Multi-Config, Xcode, Visual Studio) puts it under the configuration.
      # The real loader by its path where it is known, else by its name on
      # the library path (vk_fake_loader.c).
      set(_jb_fake "JB_VULKAN_LOADER=$<TARGET_FILE:jb_vk_fake_loader>")
      if(NOT _jb_vk_loader STREQUAL "")
        list(APPEND _jb_fake "JB_FAKE_REAL_LOADER=${_jb_vk_loader}")
      endif()
      add_test(NAME api_backend_no_devices
        COMMAND test_api_backend unavailable "jitterbug: no Vulkan device" 0)
      add_test(NAME api_backend_no_int64
        COMMAND test_api_backend unavailable "lacks shaderInt64" lacks:shaderInt64)
      # Several devices, all lavapipe under identities of the fake loader's
      # own (JB_FAKE_DEVICES: TYPE:NAME:UUID-BYTE[:FLAGS], api_backend.c's
      # fake for what each shows), with validation. They are the only
      # devices, whatever JB_VK_TEST_DEVICE says: JB_VULKAN_DEVICE cleared
      # (so that "none named" is the automatic choice) and the driver
      # lavapipe's where the build has it (the fake loader also takes
      # llvmpipe from the loader's devices where it is there).
      set(_jb_fake_env "${_jb_fake}" "JB_VULKAN_DEVICE=")
      if(NOT "${JB_LAVAPIPE_ICD}" STREQUAL "")
        list(APPEND _jb_fake_env "VK_DRIVER_FILES=${JB_LAVAPIPE_ICD}"
          "VK_ICD_FILENAMES=${JB_LAVAPIPE_ICD}")
      endif()
      set(_jb_fake_scenarios
        "rank|i:Fake Integrated:a1,d:Fake Discrete:a2|"
        "tie|c:Fake CPU A:b1,c:Fake CPU B:b2|"
        "capacity|c:Fake CPU A:c1,c:Fake CPU B:c2,d:Fake Discrete:c3|"
        "unusable|d:Fake GPU X:d1:n,d:Fake GPU:d2|"
        "dup|d:Fake Twin:e1,d:Fake Twin:e1|"
        "incomplete|i:Fake A:f1,d:Fake B:f2|JB_FAKE_INCOMPLETE=1"
        "unsettled|i:Fake A:f1,d:Fake B:f2|JB_FAKE_INCOMPLETE=100"
        "unrelated|d:Fake Huge:a7:h,c:Fake Small:a8|"
        "vanish|i:Fake A:f1,d:Fake B:f2|JB_FAKE_VANISH=1")
      # The general devices test on the duplicate ids too: by id ambiguous.
      add_test(NAME api_backend_fake_devices_dup COMMAND test_api_backend devices "Fake Twin")
      set_tests_properties(api_backend_fake_devices_dup PROPERTIES ENVIRONMENT
        "${_jb_vk_api_env};${_jb_fake_env};JB_FAKE_DEVICES=d:Fake Twin:e1,d:Fake Twin:e1")
      list(APPEND _jb_vk_fake_tests api_backend_fake_devices_dup)
      foreach(_s ${_jb_fake_scenarios})
        string(REPLACE "|" ";" _s "${_s}")
        list(GET _s 0 _name)
        list(GET _s 1 _devices)
        list(LENGTH _s _len)
        set(_env ${_jb_vk_api_env} ${_jb_fake_env} "JB_FAKE_DEVICES=${_devices}")
        if(_len GREATER 2)
          list(GET _s 2 _extra)
          if(NOT _extra STREQUAL "")
            list(APPEND _env "${_extra}")
          endif()
        endif()
        add_test(NAME api_backend_fake_${_name} COMMAND test_api_backend fake ${_name})
        set_tests_properties(api_backend_fake_${_name} PROPERTIES ENVIRONMENT "${_env}")
        list(APPEND _jb_vk_fake_tests api_backend_fake_${_name})
      endforeach()
      # A loader with no vkDestroyInstance: the instance is left, leaked,
      # which LeakSanitizer is not to report.
      add_test(NAME api_backend_fake_no_destroy COMMAND test_api_backend fake no-destroy)
      set_tests_properties(api_backend_fake_no_destroy PROPERTIES ENVIRONMENT
        "${_jb_vk_env};${_jb_fake_env};JB_FAKE_VULKAN=no-destroy-instance;ASAN_OPTIONS=detect_leaks=0;LSAN_OPTIONS=detect_leaks=0")
      list(APPEND _jb_vk_fake_tests api_backend_fake_no_destroy)
      add_test(NAME api_backend_limit COMMAND test_api_backend limit)
      set_tests_properties(api_backend_no_devices PROPERTIES ENVIRONMENT
        "${_jb_vk_env};${_jb_fake};JB_FAKE_VULKAN=no-devices")
      set_tests_properties(api_backend_no_int64 PROPERTIES ENVIRONMENT
        "${_jb_vk_env};${_jb_fake};JB_FAKE_VULKAN=no-int64")
      set_tests_properties(api_backend_limit PROPERTIES ENVIRONMENT
        "${_jb_vk_api_env};${_jb_fake};JB_FAKE_VULKAN=storage=5242880")
      list(APPEND _jb_vk_fake_tests api_backend_no_devices api_backend_no_int64
        api_backend_limit)
      # Extension lists that grow between count and fill, cut short before
      # the portability extensions (JB_FAKE_EXT_INCOMPLETE), which the fake
      # loader requires enabled wherever they are listed:
      #   api_backend_fake_short_lists     once a list: read again, the
      #                                    tests' device as ever
      #   api_backend_fake_unsettled_lists never settling: no Vulkan
      add_test(NAME api_backend_fake_short_lists
        COMMAND test_api_backend devices "${_jb_vk_api_name}")
      set_tests_properties(api_backend_fake_short_lists PROPERTIES ENVIRONMENT
        "${_jb_vk_api_env};${_jb_fake};JB_FAKE_EXT_INCOMPLETE=1")
      add_test(NAME api_backend_fake_unsettled_lists
        COMMAND test_api_backend unavailable "instance extensions kept changing" none)
      set_tests_properties(api_backend_fake_unsettled_lists PROPERTIES ENVIRONMENT
        "${_jb_vk_env};${_jb_fake};JB_FAKE_EXT_INCOMPLETE=1000")
      list(APPEND _jb_vk_fake_tests api_backend_fake_short_lists
        api_backend_fake_unsettled_lists)
    endif()
    # api_backend_moltenvk (macOS): api_backend_vulkan with MoltenVK itself
    # opened as the loader, as the backend opens it where no loader is
    # installed (src/vk/loader.c), when JB_VK_TEST_ICD is MoltenVK's
    # manifest. With no loader there are no layers: no validation.
    set(_jb_vk_direct_test "")
    if(NOT _jb_vk_moltenvk STREQUAL "")
      add_test(NAME api_backend_moltenvk
        COMMAND test_api_backend vulkan "${_jb_vk_api_name}")
      set_tests_properties(api_backend_moltenvk PROPERTIES ENVIRONMENT
        "${_jb_vk_env};JB_VULKAN_LOADER=${_jb_vk_moltenvk}")
      set(_jb_vk_direct_test api_backend_moltenvk)
    endif()
    set(_jb_vk_api_tests ${_jb_vk_loader_tests} api_backend_no_device api_backend_vulkan
      api_backend_devices api_backend_devices_env ${_jb_vk_entry_test} ${_jb_vk_fake_tests}
      ${_jb_vk_direct_test})
    set_tests_properties(${_jb_vk_api_tests} PROPERTIES
      FAIL_REGULAR_EXPRESSION "Vulkan validation error")
    if(_jb_vk_env_mod)
      set_tests_properties(${_jb_vk_api_tests} PROPERTIES ENVIRONMENT_MODIFICATION
        "${_jb_vk_env_mod}")
    endif()

    # api_backend_not_a_loader: a library named as the loader is by its
    # first name, with no vkGetInstanceProcAddr (vk_not_a_loader.c), first
    # on the library path: the backend's search opens it first, passes
    # over it (logged) and goes on to the real loader by its other name,
    # on which the tests' device works. The real loader is reached through
    # a link of that other name of the test's own, next on the path: not
    # by the name the decoy has, which dyld would take from the decoy's
    # directory for any path (DYLD_LIBRARY_PATH matches the file name), the
    # build's default included.
    if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE) AND NOT _jb_vk_loader STREQUAL "")
      if(APPLE)
        set(_jb_first libvulkan.1.dylib)
        set(_jb_second libvulkan.dylib)
        set(_jb_path_var DYLD_LIBRARY_PATH)
      else()
        set(_jb_first libvulkan.so.1)
        set(_jb_second libvulkan.so)
        set(_jb_path_var LD_LIBRARY_PATH)
      endif()
      file(REAL_PATH "${_jb_vk_loader}" _jb_loader_file)
      set(_jb_real "${CMAKE_CURRENT_BINARY_DIR}/not-a-loader-real")
      file(MAKE_DIRECTORY "${_jb_real}")
      file(CREATE_LINK "${_jb_loader_file}" "${_jb_real}/${_jb_second}" SYMBOLIC)
      add_library(jb_vk_not_a_loader MODULE vk_not_a_loader.c)
      set_target_properties(jb_vk_not_a_loader PROPERTIES
        C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
        PREFIX "" SUFFIX "" OUTPUT_NAME "${_jb_first}"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/not-a-loader")
      add_test(NAME api_backend_not_a_loader COMMAND test_api_backend vulkan
        "${_jb_vk_api_name}" "not a Vulkan loader; passed over")
      set(_jb_mod ${_jb_vk_env_mod} "${_jb_path_var}=path_list_prepend:${_jb_real}"
        "${_jb_path_var}=path_list_prepend:$<TARGET_FILE_DIR:jb_vk_not_a_loader>")
      set_tests_properties(api_backend_not_a_loader PROPERTIES
        ENVIRONMENT "${_jb_vk_api_env}" ENVIRONMENT_MODIFICATION "${_jb_mod}"
        FAIL_REGULAR_EXPRESSION "Vulkan validation error")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE)
      message(STATUS "Vulkan loader test off: api_backend_not_a_loader (the loader's path is "
        "not known: Vulkan_LIBRARY, JB_VULKAN_LOADER_DEFAULT)")
    endif()
    if(NOT _jb_vk_has_loader)
      message(STATUS "Vulkan loader tests off: api_backend_no_driver and the fake loader's "
        "(MoltenVK alone, no loader)")
    elseif(NOT (CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE))
      message(STATUS "Vulkan loader tests off: the fake loader's (Linux and macOS only)")
    endif()

    # api_backend_moltenvk_alone (macOS): with no loader anywhere the
    # search finds (none in the build, JB_VULKAN_LOADER_DEFAULT; none in
    # /usr/local/lib or /opt/homebrew/lib) and only MoltenVK on
    # DYLD_LIBRARY_PATH, the search falls back to MoltenVK itself, says
    # so, and the tests' device works on it.
    if(NOT _jb_vk_moltenvk STREQUAL "")
      file(GLOB _jb_installed_loaders /usr/local/lib/libvulkan*.dylib
        /opt/homebrew/lib/libvulkan*.dylib)
      if(JB_VULKAN_LOADER_DEFAULT STREQUAL "" AND NOT _jb_installed_loaders)
        set(_jb_alone "${CMAKE_CURRENT_BINARY_DIR}/moltenvk-alone")
        file(MAKE_DIRECTORY "${_jb_alone}")
        file(CREATE_LINK "${_jb_vk_moltenvk}" "${_jb_alone}/libMoltenVK.dylib" SYMBOLIC)
        add_test(NAME api_backend_moltenvk_alone COMMAND test_api_backend vulkan
          "${_jb_vk_api_name}" "no Vulkan loader; MoltenVK opened directly")
        set_tests_properties(api_backend_moltenvk_alone PROPERTIES
          ENVIRONMENT "${_jb_vk_env};DYLD_LIBRARY_PATH=${_jb_alone}"
          FAIL_REGULAR_EXPRESSION "Vulkan validation error")
      else()
        message(STATUS "A Vulkan loader the search finds (JB_VULKAN_LOADER_DEFAULT, "
          "/usr/local/lib, /opt/homebrew/lib): api_backend_moltenvk_alone not built")
      endif()
    endif()
  endif()
endif()

# The backend a test runs on (backend_select.h): JB_TEST_BACKEND=soft (the
# default), vk (with the Vulkan backend built in: JB_TEST_VK) or
# soft-broken-copy (a software backend known to be wrong). The tests built
# with it run on any backend, through the context's factory and the
# backends' test-only operations (src/core/backend.h), and carry the label
# "backend":
#   JB_TEST_BACKEND=vk ctest -L backend
# runs every one of them on Vulkan, and fails (exit status 2) where that
# backend is not there rather than run on soft.
add_library(jb_test_backend STATIC backend_select.c)
set_target_properties(jb_test_backend PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(jb_test_backend PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(jb_test_backend PUBLIC jb_internal PRIVATE jb_build_flags)
if(JB_HAVE_VULKAN)
  target_compile_definitions(jb_test_backend PRIVATE JB_TEST_VK)
  target_link_libraries(jb_test_backend PUBLIC jb_vk_internal)
endif()
set(_jb_backend_tests)

# The seed's own tests, copied with it (tests/gte), and a smoke test of the
# GPU. They link the internals (jb_internal) directly.
function(jb_seed_test name)
  add_executable(test_${name} ${ARGN})
  set_target_properties(test_${name} PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  target_link_libraries(test_${name} PRIVATE jb_internal jb_build_flags)
  add_test(NAME ${name} COMMAND test_${name})
endfunction()

# gte: the GTE against hand-worked cases.
jb_seed_test(gte gte/gte_test.c)

# gte_precise: the precise-vertex records against the GTE.
jb_seed_test(gte_precise gte/precise_test.c)
if(NOT MSVC)
  target_link_libraries(test_gte_precise PRIVATE m)
endif()

# gpu_smoke: GP0 words drawn at 1x and 2x with 1 and 4 threads. Built with
# the precise-vertex table as the context's precise source, and again with
# a stand-in source that knows nothing (precise_stub.c).
jb_seed_test(gpu_smoke gpu_smoke.c)
jb_seed_test(gpu_smoke_stub gpu_smoke.c precise_stub.c)
target_compile_definitions(test_gpu_smoke_stub PRIVATE JB_SMOKE_STUB)
target_link_libraries(test_gpu_smoke PRIVATE jb_test_backend)
target_link_libraries(test_gpu_smoke_stub PRIVATE jb_test_backend)
list(APPEND _jb_backend_tests gpu_smoke gpu_smoke_stub)

# checkpoint: drawing, transfers and 1x resolves rolled back; configuration
# refused while a checkpoint is active.
# backend_factory: the backend comes from the configuration's factory, the
# software one by default; one that cannot be made fails the context with
# its reason (unsupported or out of memory), never falling back, and
# jb_create's internal form maps that to JB_ERROR_UNSUPPORTED or
# JB_ERROR_OUT_OF_MEMORY. Built from the library's sources (it calls
# src/api/api.h's jbi_api_create).
add_executable(test_backend_factory backend_factory.c $<TARGET_OBJECTS:jb_api_objects>)
set_target_properties(test_backend_factory PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(test_backend_factory PRIVATE
  ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_backend_factory PRIVATE jb_internal jb_build_flags)
add_test(NAME backend_factory COMMAND test_backend_factory)

# stats_internal: the frame's statistics where the public API cannot show
# what is checked (a full frame doing no geometry after the face that
# found it full; stats_internal.c lists the rest). Built from the
# library's sources, as backend_factory is.
add_executable(test_stats_internal stats_internal.c $<TARGET_OBJECTS:jb_api_objects>)
set_target_properties(test_stats_internal PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(test_stats_internal PRIVATE
  ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_stats_internal PRIVATE jb_internal jb_build_flags)
add_test(NAME stats_internal COMMAND test_stats_internal)

# geom_parallel: a mesh draw's faces on worker threads give what one
# thread gives (src/api/draw3d.c): frames of large meshes at 2, 4 and 16
# threads, chunk sizes, the GTE's data registers poisoned between faces,
# the context's own pool (for a backend without one) and frames too small
# for the draws, against the same frames on one thread. Built from the
# library's sources, as stats_internal is.
add_executable(test_geom_parallel geom_parallel.c $<TARGET_OBJECTS:jb_api_objects>)
set_target_properties(test_geom_parallel PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(test_geom_parallel PRIVATE
  ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_geom_parallel PRIVATE jb_internal jb_build_flags)
add_test(NAME geom_parallel COMMAND test_geom_parallel)

jb_seed_test(checkpoint checkpoint.c)
target_link_libraries(test_checkpoint PRIVATE jb_test_backend)
list(APPEND _jb_backend_tests checkpoint)

# Replacement of earlier draws must preserve colour, mask and depth.
jb_seed_test(coverage coverage.c)
target_link_libraries(test_coverage PRIVATE jb_test_backend)
list(APPEND _jb_backend_tests coverage)

# pool_ordered: the worker pool's ordered job (src/soft/workers.h) on its
# own: thousands of small and large jobs, some stopped by a merge, with
# ordinary jobs between them; every item computed once and merged once in
# order, in the caller's rounding mode where the host can set it.
jb_seed_test(pool_ordered pool_ordered.c)

# queue_policy: the queue policy (src/raster/policy.h) on its own, crafted
# streams in and the events out, compared as text with what its rules say:
# the sequences every backend acting on it is held to.
jb_seed_test(queue_policy queue_policy.c)

# soft_deferred: exact 1x dependencies and overwrites above 1x.
jb_seed_test(soft_deferred soft_deferred.c)
# soft_transfer: scaling and moving rows in the software backend.
jb_seed_test(soft_transfer soft_transfer.c)
# soft_reuse: shaded backgrounds, changed sources and command bank wraps.
jb_seed_test(soft_reuse soft_reuse.c)
# soft_visibility: hidden scaled rows, palette and depth conditions.
jb_seed_test(soft_visibility soft_visibility.c)

# seed_rtt: a drawn 15-bit texture sampled above 1x, which the recorded
# scenes never do (the scaled rasteriser's sub-texel sampling).
jb_seed_test(seed_rtt seed_rtt.c precise_stub.c)
target_link_libraries(test_seed_rtt PRIVATE jb_test_backend)
list(APPEND _jb_backend_tests seed_rtt)

# seed_persp: the perspective helpers in src/raster/persp.h, which a call
# trace can't reach (the arithmetic half of the seed test's perspective
# clamp checks).
jb_seed_test(seed_persp seed_persp.c)

# persp_exact: the integer perspective evaluator of src/raster/persp.h
# against an exact evaluation: a seeded fuzz over the inputs the
# rasterisers can give it (slivers, extreme depths, representative scales
# and span lengths) and far outside them, the thin strip outside a triangle where
# values must saturate before they are shifted, and the two failures of
# the double evaluator of 0.1. __int128, so not with MSVC.
if(NOT MSVC)
  jb_seed_test(persp_exact persp_exact.c)
  target_link_libraries(test_persp_exact PRIVATE m)
endif()

# depth_exact: depth export's integer arithmetic (src/raster/depth.h):
# the binary32 conversion against the host's correctly rounded one, and
# triangles' and lines' depths against exact quotients, on a seeded fuzz;
# the record and plane forms of a triangle's W agree. __int128, so not
# with MSVC.
if(NOT MSVC)
  jb_seed_test(depth_exact depth_exact.c)
  target_link_libraries(test_depth_exact PRIVATE m)
endif()

# seed_fixes: the seed's small defects, fixed without changing a pixel.
jb_seed_test(seed_fixes seed_fixes.c)
target_link_libraries(test_seed_fixes PRIVATE jb_test_backend)
list(APPEND _jb_backend_tests seed_fixes)

# context_lifecycle: many contexts created, drawn with and destroyed, alone
# and several at once; their worker threads are joined (counted), and under
# the sanitizers nothing leaks.
# seed_multi: two contexts replaying two different scenes, interleaved on
# one thread and at once on two; every result of each matches the scene
# alone.
# Neither is built single-threaded: context_lifecycle checks that each
# context runs the threads it asked for and counts them (/proc/self/task,
# task_threads on macOS; not under emscripten, where they are Web Workers
# kept in a pool);
# seed_multi starts two threads of its own (pthreads), and its scenes check
# the thread counts they recorded.
if(JB_THREADS)
  jb_seed_test(context_lifecycle context_lifecycle.c)

  add_executable(test_seed_multi seed_multi.c)
  set_target_properties(test_seed_multi PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  target_link_libraries(test_seed_multi PRIVATE jb_internal jb_test_backend jb_build_flags)
  if(NOT WIN32)
    target_link_libraries(test_seed_multi PRIVATE Threads::Threads)
  endif()
  add_test(NAME seed_multi COMMAND test_seed_multi ${PROJECT_SOURCE_DIR}/tests/seed)
  list(APPEND _jb_backend_tests seed_multi)
endif()

# PNG reading and writing for the golden images (third_party/stb), built
# without the project's warning flags.
add_library(jb_stb STATIC stb.c)
target_include_directories(jb_stb SYSTEM PUBLIC ${PROJECT_SOURCE_DIR}/third_party/stb)
set_target_properties(jb_stb PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
if(NOT MSVC)
  target_link_libraries(jb_stb PRIVATE m)
endif()

# Reading the seed traces (trace.h), for seed_replay and api_golden.
add_library(jb_trace STATIC trace.c)
set_target_properties(jb_trace PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(jb_trace PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(jb_trace PUBLIC jb_stb PRIVATE jb_build_flags)

# The seed checkpoint (docs/testing.md, "Seed traces and re-blessing"):
# the seed's GPU test scenes, recorded as traces with golden images
# (tests/seed, FORMAT.md), replayed
# against a context with the fake precise table seed_replay.c provides.
#   seed_NN-name    one scene alone, from its prelude
#   seed_sequence   all of them in order in one process, every capture
#   seed_sequence_1t, seed_sequence_8t   the same with 1 and 8 threads
#                   forced at every configuration
# A mismatch writes *.png.out images into tests/seed-out in the build tree.
# Single-threaded (JB_THREADS off), every run forces one thread instead:
# the replayer checks each configuration's thread count, and the recorded
# counts of 2 to 8 cannot be met. So seed_NN runs with --threads 1, and
# seed_sequence and seed_sequence_8t are left out (seed_sequence_1t is the
# same sequence).
add_executable(test_seed_replay seed_replay.c)
set_target_properties(test_seed_replay PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_link_libraries(test_seed_replay PRIVATE jb_internal jb_test_backend jb_trace jb_stb
  jb_build_flags)
# It refuses to --bless or --record-scale into the source tree's tests/seed
# (tools/seed-record/rebless.sh works on a copy and installs it).
target_compile_definitions(test_seed_replay PRIVATE
  JB_SEED_SOURCE_DIR="${PROJECT_SOURCE_DIR}/tests/seed")
# Exactly the scenes of tools/seed-record/scenes.txt (the re-blessing
# tools require the same list), in its order.
file(GLOB _jb_seed_traces CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/tests/seed/*.jbt)
list(SORT _jb_seed_traces)
set(_jb_seed_list ${PROJECT_SOURCE_DIR}/tools/seed-record/scenes.txt)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_jb_seed_list})
file(STRINGS ${_jb_seed_list} _jb_seed_names REGEX "^[^#]")
set(_jb_seed_want)
foreach(_name ${_jb_seed_names})
  list(APPEND _jb_seed_want ${PROJECT_SOURCE_DIR}/tests/seed/${_name}.jbt)
endforeach()
if(NOT _jb_seed_traces STREQUAL _jb_seed_want)
  message(FATAL_ERROR "tests/seed: the traces are not the scenes of ${_jb_seed_list}")
endif()
set(_jb_seed_out ${CMAKE_CURRENT_BINARY_DIR}/seed-out)
file(MAKE_DIRECTORY ${_jb_seed_out})
if(JB_THREADS)
  set(_jb_one_thread)
  set(_jb_forced_threads 1 8)
else()
  set(_jb_one_thread --threads 1)
  set(_jb_forced_threads 1)
endif()
foreach(_trace ${_jb_seed_traces})
  get_filename_component(_scene ${_trace} NAME_WE)
  add_test(NAME seed_${_scene} COMMAND test_seed_replay ${_jb_one_thread} ${_trace}
    WORKING_DIRECTORY ${_jb_seed_out})
  list(APPEND _jb_backend_tests seed_${_scene})
endforeach()
if(JB_THREADS)
  add_test(NAME seed_sequence COMMAND test_seed_replay --sequence ${_jb_seed_traces}
    WORKING_DIRECTORY ${_jb_seed_out})
  list(APPEND _jb_backend_tests seed_sequence)
endif()
foreach(_threads ${_jb_forced_threads})
  add_test(NAME seed_sequence_${_threads}t
    COMMAND test_seed_replay --threads ${_threads} --sequence ${_jb_seed_traces}
    WORKING_DIRECTORY ${_jb_seed_out})
  list(APPEND _jb_backend_tests seed_sequence_${_threads}t)
endforeach()

# The re-blessing tools refuse to report a comparison they did not make
# (docs/testing.md, "Seed traces and re-blessing"):
#   seed_compare_missing   --compare with a directory of no dumps
#   seed_compare_aliased   --dump and --compare the same directory
#   seed_bless_source      --bless into the source tree's tests/seed
# each exit status 2 with the message matched (jb_expect_status, both
# required); and natively (measure.sh runs the
# replayer it is given directly)
#   seed_measure           measure.sh with replayers that do not replay
#                          fails, and with the replayer against itself
#                          passes having compared every image.
set(_jb_seed_tools ${CMAKE_CURRENT_BINARY_DIR}/seed-tools)
file(MAKE_DIRECTORY ${_jb_seed_tools}/empty ${_jb_seed_tools}/same)
list(GET _jb_seed_traces 0 _jb_seed_first)
jb_expect_status(seed_compare_missing 2 "--compare [^\n]*: references missing"
  COMMAND test_seed_replay --compare ${_jb_seed_tools}/empty ${_jb_one_thread} ${_jb_seed_first})
set_tests_properties(seed_compare_missing PROPERTIES WORKING_DIRECTORY ${_jb_seed_out})
jb_expect_status(seed_compare_aliased 2 "--dump and --compare are the same directory"
  COMMAND test_seed_replay --dump ${_jb_seed_tools}/same --compare ${_jb_seed_tools}/same
    ${_jb_seed_first})
set_tests_properties(seed_compare_aliased PROPERTIES WORKING_DIRECTORY ${_jb_seed_out})
jb_expect_status(seed_bless_source 2 "will not write into [^\n]*tests/seed"
  COMMAND test_seed_replay --bless ${PROJECT_SOURCE_DIR}/tests/seed --sequence ${_jb_seed_traces})
set_tests_properties(seed_bless_source PROPERTIES WORKING_DIRECTORY ${_jb_seed_out})
find_program(_jb_bash bash)
find_program(_jb_false false)
if(NOT CMAKE_CROSSCOMPILING_EMULATOR AND NOT JB_DETERMINISM_SHORT AND _jb_bash AND _jb_false)
  add_test(NAME seed_measure
    COMMAND ${CMAKE_COMMAND} -DBASH=${_jb_bash}
      -DMEASURE=${PROJECT_SOURCE_DIR}/tools/seed-record/measure.sh
      -DREPLAY=$<TARGET_FILE:test_seed_replay> -DFALSE=${_jb_false}
      -DWORK=${_jb_seed_tools}/measure -P ${CMAKE_CURRENT_SOURCE_DIR}/seed_measure.cmake)
endif()

# seed_audit_compare: the polygon-interpolation audit's comparison
# (tools/seed-record/audit/compare.c) on synthetic captures
# (tools/seed-record/audit/selftest.c): changes the envelope allows pass,
# the rest (among them a same-primitive blend from 0x0001 to 0xffff and a
# change no primitive wrote) fail, wrong input is refused.
if(NOT MSVC)
  add_executable(test_seed_audit_compare ${PROJECT_SOURCE_DIR}/tools/seed-record/audit/selftest.c)
  set_target_properties(test_seed_audit_compare PROPERTIES
    C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  target_link_libraries(test_seed_audit_compare PRIVATE jb_build_flags)
  file(MAKE_DIRECTORY ${_jb_seed_tools}/audit)
  add_test(NAME seed_audit_compare COMMAND test_seed_audit_compare ${_jb_seed_tools}/audit)
endif()

# The same sequence at other internal scales (FORMAT.md, "Other scales"):
# every scale above 1x the traces set becomes S, and what then differs from
# the recording is checked against tests/seed/scaled/Sx.txt and its images,
# which the seed GPU wrote as committed and tools/seed-record/rebless.sh
# has rewritten after each hardware fix since (tests/seed/CHANGES.md).
#   seed_scale<S>   S = 3, 4, 8, at the recorded thread counts
#   seed_scale<S>_1t, seed_scale<S>_8t   S = 3, 4, with 1 and 8 forced
# Not 8 with forced threads: hashing the 64 MB scaled VRAM at every capture
# makes a scale-8 run take about 10 s under the sanitizers.
# Single-threaded, as above: only the runs forcing one thread, at 3, 4 and
# 8 (seed_scale8_1t standing for seed_scale8).
set(_jb_seed_scaled ${PROJECT_SOURCE_DIR}/tests/seed/scaled)
foreach(_scale 3 4 8)
  if(NOT JB_THREADS)
    add_test(NAME seed_scale${_scale}_1t
      COMMAND test_seed_replay --threads 1 --scale ${_scale} ${_jb_seed_scaled}
        --sequence ${_jb_seed_traces}
      WORKING_DIRECTORY ${_jb_seed_out})
    list(APPEND _jb_backend_tests seed_scale${_scale}_1t)
    continue()
  endif()
  add_test(NAME seed_scale${_scale}
    COMMAND test_seed_replay --scale ${_scale} ${_jb_seed_scaled} --sequence ${_jb_seed_traces}
    WORKING_DIRECTORY ${_jb_seed_out})
  list(APPEND _jb_backend_tests seed_scale${_scale})
  if(_scale EQUAL 8)
    continue()
  endif()
  foreach(_threads 1 8)
    add_test(NAME seed_scale${_scale}_${_threads}t
      COMMAND test_seed_replay --threads ${_threads} --scale ${_scale} ${_jb_seed_scaled}
        --sequence ${_jb_seed_traces}
      WORKING_DIRECTORY ${_jb_seed_out})
    list(APPEND _jb_backend_tests seed_scale${_scale}_${_threads}t)
  endforeach()
endforeach()

# The public API (include/jitterbug.h). Each test is strict C99 against
# <jitterbug.h> only (api_test.h is C99 helpers over it), except those
# that deliberately compare with the internals, which are C11 and also link
# jb_internal:
#   api_errors   bad configurations, NULL arguments, error strings, the
#                allocator callbacks (counted, and failing at every
#                allocation), many contexts created and destroyed
#   api_read     GPUREAD (round trips, odd sizes, wrapping, GP1(10h)) and
#                GPUSTAT after each command that changes it
#   api_frame    jb_frame: sizes, contents (against the VRAM read back at
#                1x, against the internal scanout at 2x), display disabled,
#                display modes, 24-bit mode, no allocation per call
#   api_frame_alpha  jb_frame's A by jb_set_frame_alpha: against the mask
#                bit read back at 1x, against 1x's each pixel N x N times
#                at 2x to 8x, 24-bit mode, display disabled, errors, no
#                allocation per switch, and the friendly level's use (also
#                on Vulkan: api_frame_alpha_vk)
#   api_depth    depth export (jb_set_depth_export, jb_frame_depth): the
#                lifecycle, exact depths of the friendly level's meshes and
#                billboards and of console polygons the GTE projected, the
#                pixels that write none, colours unchanged by it, the same
#                depths at every thread count
#   api_projection  jb_frame_projection: its fields as the switches change
#                them, its errors, and its matrices against what the 3D
#                draws draw: where small triangles land and the depths they
#                and a floor export, on both paths, at 1x to 4x, with
#                widescreen and precise vertices off and on, and the GTE
#                path's near plane (also on Vulkan: api_projection_vk)
#   api_debug    debug draw IDs (jb_set_debug_ids, jb_frame_ids,
#                jb_debug_record): a scene's IDs and descriptions at every
#                scale, path, option and thread count, the pixels that write
#                none, the flags, depth export's setting kept, and memory
#                failures (also on Vulkan: api_debug_vk)
#   api_stats    the frame's statistics (jb_frame_stats): every count of
#                a scene of known fates, the same at every scale, thread
#                count, option and with debug IDs, a frame that fills, when
#                they reset, the first refusal (also on Vulkan:
#                api_stats_vk)
#   api_inflight frames in flight (jb_frame_submit, jb_frame_get): every
#                frame equal to what jb_frame, jb_frame_depth, jb_frame_ids,
#                jb_frame_stats and jb_frame_projection give at the submit on
#                a twin context, with VRAM writes and every setting changed
#                while frames are in flight, at 1x to 8x on 1 and 4 threads;
#                the frame last returned kept; misuse, teardown with frames
#                pending, memory failures (also on Vulkan: api_inflight_vk)
#   api_png      PNG files (jb_frame_save_png, jb_png_write): read back
#                with stb_image, RGB and RGBA, the same bytes for the same
#                pixels (stored hashes), compression, every error (also on
#                Vulkan: api_png_vk)
#   api_stream  one word list fed whole, word by word and in random
#                chunks, and against the core decoder; random streams too
#   api_robust   a seeded random GP0/GP1 stream at 1x and 2x (under the
#                sanitizers: no crash, no report)
#   api_golden_* the seed's scenes through the public API (api_golden.c)
function(jb_api_test name)
  cmake_parse_arguments(ARG "INTERNAL" "" "" ${ARGN})
  add_executable(test_${name} ${name}.c ${ARG_UNPARSED_ARGUMENTS})
  if(ARG_INTERNAL)
    set_target_properties(test_${name} PROPERTIES
      C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    if(WIN32 AND BUILD_SHARED_LIBS)
      # The API's sources rather than the DLL: its import library defines
      # the API functions that are in jb_internal (src/geom) a second time.
      target_sources(test_${name} PRIVATE $<TARGET_OBJECTS:jb_api_objects>)
    else()
      target_link_libraries(test_${name} PRIVATE jitterbug)
    endif()
    target_link_libraries(test_${name} PRIVATE jb_internal jb_build_flags)
  else()
    set_target_properties(test_${name} PROPERTIES
      C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    target_link_libraries(test_${name} PRIVATE jitterbug jb_build_flags)
    if(NOT MSVC)
      target_compile_options(test_${name} PRIVATE -pedantic-errors)
    endif()
  endif()
endfunction()

jb_api_test(api_stream INTERNAL)
add_test(NAME api_stream COMMAND test_api_stream)
jb_api_test(api_errors)
add_test(NAME api_errors COMMAND test_api_errors)
jb_api_test(api_read)
add_test(NAME api_read COMMAND test_api_read)
jb_api_test(api_frame INTERNAL)
add_test(NAME api_frame COMMAND test_api_frame)
jb_api_test(api_frame_alpha)
add_test(NAME api_frame_alpha COMMAND test_api_frame_alpha)
# frame_rows: jb_frame's bytes against a reference worked out from the VRAM
# uploaded, for frames of 1 Mpx and more (whose widening is shared between
# worker threads) and smaller ones: display areas wrapping at the right and
# bottom edges, an odd width (427), 24-bit, both alpha modes, 1x to 8x, 1, 4
# and 16 threads (also on Vulkan: frame_rows_vk).
jb_api_test(frame_rows)
add_test(NAME frame_rows COMMAND test_frame_rows)
jb_api_test(api_depth)
add_test(NAME api_depth COMMAND test_api_depth)
jb_api_test(api_projection)
add_test(NAME api_projection COMMAND test_api_projection)
if(UNIX AND NOT APPLE)
  target_link_libraries(test_api_projection PRIVATE m) # floor, fabs: libm, not pulled in by a shared libjitterbug
endif()
jb_api_test(api_debug)
add_test(NAME api_debug COMMAND test_api_debug)
jb_api_test(api_stats)
add_test(NAME api_stats COMMAND test_api_stats)
jb_api_test(api_inflight)
add_test(NAME api_inflight COMMAND test_api_inflight)
jb_api_test(api_png)
target_link_libraries(test_api_png PRIVATE jb_stb)
add_test(NAME api_png COMMAND test_api_png)
# frame_widen: jb_frame's 15-bit to RGBA widening (display.c,
# jbi_frame_rgba) against a reference, every BGR555 value, every length to
# 80 pixels, misaligned starts: the WebAssembly SIMD path and the loop give
# the same bytes. Built from the library's sources (jbi_frame_rgba is
# internal).
add_executable(test_frame_widen frame_widen.c $<TARGET_OBJECTS:jb_api_objects>)
set_target_properties(test_frame_widen PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(test_frame_widen PRIVATE
  ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_frame_widen PRIVATE jb_internal jb_build_flags)
add_test(NAME frame_widen COMMAND test_frame_widen)
jb_api_test(api_robust)
add_test(NAME api_robust COMMAND test_api_robust)

# The calls over the console's commands, each against what it stands for:
#   api_prim     jb_prim_* and the drawing-state calls against the GP0
#                words the header says they send: a seeded run of every
#                kind, at 1x and 2x, 1 and 4 threads, with the range rule
#   api_vram     jb_vram_* against GP0(A0h), GP0(C0h) with GPUREAD,
#                GP0(02h) and GP0(80h)
#   api_gte      the context's GTE against the internal one (jbi_gte),
#                register by register over seeded inputs and every
#                command, and hand-checked cases
#   api_options  precise vertices and perspective-correct textures against
#                the internal path with the same precise table, toggled at
#                run time; jb_set_scale and jb_set_threads keep VRAM
jb_api_test(api_prim)
add_test(NAME api_prim COMMAND test_api_prim)
jb_api_test(api_vram)
add_test(NAME api_vram COMMAND test_api_vram)
jb_api_test(api_gte INTERNAL)
add_test(NAME api_gte COMMAND test_api_gte)
jb_api_test(api_options INTERNAL)
add_test(NAME api_options COMMAND test_api_options)
# The GTE helpers and the friendly geometry (include/jitterbug.h, GTE
# helpers and Scene geometry):
#   api_gte_helpers  each helper against the jb_gte_write/command/read
#                    sequence the header gives for it, over seeded inputs;
#                    NCLIP and AVSZ as pure functions against the commands;
#                    the sine table, the products against MVMVA, the
#                    rotation from its definition
#   geom_float       jb_sinf, jb_cosf, jb_tanf against long double within
#                    one ulp, over every float range, and the vector and
#                    matrix helpers; hashes of their bits stored in the
#                    source, so every build must give the same bits
#   geom_pipeline    the scene setters, the per-draw quantisation and its
#                    limits, and faces through both paths: exact faces of
#                    the GTE path against hand-written jb_gte_* code with
#                    the same registers, clipping, and stored hashes of
#                    the float path's results
jb_api_test(api_gte_helpers)
add_test(NAME api_gte_helpers COMMAND test_api_gte_helpers)
jb_api_test(geom_float)
add_test(NAME geom_float COMMAND test_geom_float)
jb_api_test(geom_pipeline INTERNAL)
add_test(NAME geom_pipeline COMMAND test_geom_pipeline)
# geom_subdiv: subdivision of mesh faces (jb_set_subdivision): split counts
# against the threshold and the depth cap, the metric (across the near
# plane too, either end first), shared edges cut alike with no T-junction
# and exact areas on a grazing floor and closed boxes, piece bounds over
# seeded faces, every piece taking its face's bucket and facing, and the
# config, setter and per-draw values with their refusals and precedence
# (geom_subdiv.c).
jb_api_test(geom_subdiv INTERNAL)
add_test(NAME geom_subdiv COMMAND test_geom_subdiv)
if(UNIX AND NOT APPLE)
  target_link_libraries(test_api_gte_helpers PRIVATE m)
  target_link_libraries(test_geom_float PRIVATE m)
  target_link_libraries(test_geom_subdiv PRIVATE m)
endif()
# rules: the rules fitted to ps1-tests' dumps where those cover them
# thinly (x-flip start for every u0, line ties in all eight directions, line
# and quad colours), at 1x to 3x (rules.c).
jb_api_test(rules)
add_test(NAME rules COMMAND test_rules)

# clut_cache: the CLUT cache with the queue and workers, at 1x to 3x and 1
# to 8 threads, and switched off (clut_cache.c says what each case checks),
# on the backend JB_TEST_BACKEND names: built from the library's sources,
# as it calls src/api/api.h's jbi_api_create.
add_executable(test_clut_cache clut_cache.c $<TARGET_OBJECTS:jb_api_objects>)
set_target_properties(test_clut_cache PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(test_clut_cache PRIVATE
  ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_clut_cache PRIVATE jb_internal jb_test_backend jb_build_flags)
add_test(NAME clut_cache COMMAND test_clut_cache)
list(APPEND _jb_backend_tests clut_cache)

# api_threads: thread requests in this build (JB_THREADS on or off): all
# accepted; single-threaded, more than one is clamped to one and logged;
# the frame is the same at every count.
jb_api_test(api_threads)
add_test(NAME api_threads COMMAND test_api_threads)
if(NOT JB_THREADS)
  target_compile_definitions(test_api_threads PRIVATE JB_TEST_SINGLE_THREADED)
endif()

# Textures placed in VRAM (include/jitterbug.h, Textures):
#   placer       the placer (src/core/placer.h) against a brute-force model
#                of its documented first fit: seeded create and free
#                sequences over several display layouts and reservations,
#                every answer equal to the model's, every rectangle checked
#                for the rules and overlap; hand-made edge cases
#   api_texture  jb_texture_create and the calls beside it through the
#                public API: VRAM contents and packing, drawing with the
#                textures, repeat and the texture window, palettes and the
#                CLUT cache, reservations, display layouts and widescreen,
#                full VRAM, every error, no allocation, a random sequence
#                checked from the jb_texture fields alone
#   font         the library's font (src/api/font.c): drawn from VRAM, every
#                glyph inside its cell and not empty but space, a stored
#                hash of the bitmap; and jbi_texture_window. It calls the
#                public API's internals, which a shared library hides, so it
#                is built from the library's sources (JB_API_SOURCES) and
#                the internals rather than linked with the library.
jb_api_test(placer INTERNAL)
add_test(NAME placer COMMAND test_placer)
jb_api_test(api_texture)
add_test(NAME api_texture COMMAND test_api_texture)
add_executable(test_font font.c $<TARGET_OBJECTS:jb_api_objects>)
set_target_properties(test_font PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(test_font PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(test_font PRIVATE jb_internal jb_build_flags)
add_test(NAME font COMMAND test_font)
# api_draw2d: sprites and text (api_draw2d.c says what each part checks):
# sprites against jb_prim_rect and jb_prim_poly at 1x to 3x, their texels
# by hand, clipping, repeat textures through every 2D draw, text against
# the font's bitmap, every error. It reads the font's glyphs, so it is
# built from the library's sources, as font is.
add_executable(test_api_draw2d api_draw2d.c $<TARGET_OBJECTS:jb_api_objects>)
set_target_properties(test_api_draw2d PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(test_api_draw2d PRIVATE ${PROJECT_SOURCE_DIR}/include)
target_link_libraries(test_api_draw2d PRIVATE jb_internal jb_build_flags)
add_test(NAME api_draw2d COMMAND test_api_draw2d)

# The friendly level:
#   api_friendly    the frame, the ordering table, the sticky error, the new
#                   options and the helpers, through <jitterbug.h> alone
#                   (api_friendly.c lists the cases)
#   api_records     records, the frame's buckets and the screen-space
#                   splitter from the inside: records and jb_ot equal to
#                   jb_prim_* at 1x to 3x and 1 and 4 threads, sub-pixel data
#                   equal to the precise table at 2x, clipping exact enough
#                   (api_records.c). It needs functions of src/api that a
#                   shared library does not export, so it compiles those
#                   sources itself rather than link the library.
#   friendly_scene  a friendly 2D scene's frames against the hashes in
#                   friendly_scene.txt, the same file for every build
#                   (docs/determinism.md); --print gives the hashes after a
#                   deliberate change.
jb_api_test(api_friendly)
add_test(NAME api_friendly COMMAND test_api_friendly)
add_executable(test_api_records api_records.c $<TARGET_OBJECTS:jb_api_objects>)
set_target_properties(test_api_records PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(test_api_records PRIVATE
  ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_api_records PRIVATE jb_internal jb_build_flags)
add_test(NAME api_records COMMAND test_api_records)
# split_fuzz: the splitter's invariants (src/geom/split.h) on its pieces,
# sampled exactly, for seeded runs of the shapes that broke earlier
# designs (split_fuzz.c). Its oracle uses __int128, so not with MSVC.
if(NOT MSVC)
  jb_seed_test(split_fuzz split_fuzz.c)
endif()
# The friendly 3D draws:
#   api_draw3d    jb_draw_mesh against hand-written jb_gte_* and jb_ot code
#                 (the same frames at 1x to 3x, precise and perspective,
#                 fog, 1 and 4 threads), a walk through a floor and a wall
#                 with no holes and no pixel twice, culling, ordering,
#                 billboards, 3D lines, every error, and the same for
#                 subdivided meshes (pieces against console code, no
#                 holes, overlaps only on slivers rounding turns over, less
#                 wobble as the threshold falls) (api_draw3d.c). Built
#                 from the library's sources, like api_records.
#   draw3d_scene  a 3D scene's frames against draw3d_scene.txt, the same
#                 file for every build (docs/determinism.md): both paths,
#                 1x, 2x, precise vertices, perspective-correct, and
#                 subdivision at 1x, 2x and 3x.
add_executable(test_api_draw3d api_draw3d.c $<TARGET_OBJECTS:jb_api_objects>)
set_target_properties(test_api_draw3d PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(test_api_draw3d PRIVATE
  ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_api_draw3d PRIVATE jb_internal jb_build_flags)
add_test(NAME api_draw3d COMMAND test_api_draw3d)
jb_api_test(draw3d_scene)
add_test(NAME draw3d_scene
  COMMAND test_draw3d_scene ${CMAKE_CURRENT_SOURCE_DIR}/draw3d_scene.txt)
jb_api_test(friendly_scene)
add_test(NAME friendly_scene
  COMMAND test_friendly_scene ${CMAKE_CURRENT_SOURCE_DIR}/friendly_scene.txt)
# sprite_scene: a scene of sprites and text (sprite_scene.c) against the
# hashes in sprite_scene.txt, the same file for every build
# (docs/determinism.md); --print gives the hashes after a deliberate change.
jb_api_test(sprite_scene)
add_test(NAME sprite_scene
  COMMAND test_sprite_scene ${CMAKE_CURRENT_SOURCE_DIR}/sprite_scene.txt)

# The stored-hash runners refuse a file that lists a run twice in place of
# another: for each of friendly_scene, sprite_scene and draw3d_scene, its
# file with the last run left out and the first listed again (written into
# the build tree from the real one) must fail, naming the missing run
# (<scene>_duplicate, exit status 1, jb_expect_status).
foreach(_scene friendly_scene sprite_scene draw3d_scene)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${CMAKE_CURRENT_SOURCE_DIR}/${_scene}.txt)
  file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/${_scene}.txt _rows REGEX "^[a-z]")
  list(GET _rows 0 _first)
  list(GET _rows -1 _last)
  list(REMOVE_ITEM _rows "${_last}")
  list(APPEND _rows "${_first}")
  list(JOIN _rows "\n" _text)
  file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/${_scene}_duplicate.txt "${_text}\n")
  string(REGEX MATCH "^[^ ]+" _missing "${_last}")
  jb_expect_status(${_scene}_duplicate 1 "no stored hash for ${_missing}"
    COMMAND test_${_scene} ${CMAKE_CURRENT_BINARY_DIR}/${_scene}_duplicate.txt)
endforeach()

# The seed's scenes through the public API (api_golden.c says how each op
# is expressed and what is compared): every scene alone at the scale it
# draws at, and again with 3x for every scale above 1x.
jb_api_test(api_golden)
target_link_libraries(test_api_golden PRIVATE jb_trace)
add_test(NAME api_golden COMMAND test_api_golden ${_jb_seed_traces})
add_test(NAME api_golden_scale3 COMMAND test_api_golden --scale 3 ${_jb_seed_traces})

# dll_consumer: a program on the two Windows DLLs (dll_consumer.c), which it
# must find: beside it, or through PATH (Wine: WINEPATH).
if(WIN32 AND BUILD_SHARED_LIBS AND TARGET jitterbug_vk)
  add_executable(test_dll_consumer dll_consumer.c)
  set_target_properties(test_dll_consumer PROPERTIES
    C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  target_link_libraries(test_dll_consumer PRIVATE jitterbug_vk jb_build_flags)
  add_test(NAME dll_consumer COMMAND test_dll_consumer)
endif()

# exports: a shared build exports exactly the JB_API functions of the
# header; a static one defines them all and holds no writable data
# (tests/exports.cmake). The header's functions are those of the checked-in
# list, abi/jitterbug.symbols. Not under emscripten: WebAssembly memory has no
# read-only segments, so nm reports every constant (string literals,
# tables) as data, and "no writable data" cannot be read from the symbols.
# The native builds check it.
if(NOT EMSCRIPTEN AND NOT MSVC)
  get_target_property(_jb_type jitterbug TYPE)
  add_test(NAME exports COMMAND ${CMAKE_COMMAND} -DLIB=$<TARGET_FILE:jitterbug> -DTYPE=${_jb_type}
    -DNM=${CMAKE_NM} -DHEADER=${PROJECT_SOURCE_DIR}/include/jitterbug.h -DSANITIZED=${JB_SANITIZE}
    -DOBJDUMP=${CMAKE_OBJDUMP} -DSYMBOLS=${CMAKE_CURRENT_SOURCE_DIR}/abi/jitterbug.symbols
    -P ${CMAKE_CURRENT_SOURCE_DIR}/exports.cmake)
  # jitterbug_vk exports the functions of include/jitterbug_vk.h alone
  # (jb_vulkan, jb_vulkan_devices, jb_vulkan_context_device) and holds no
  # writable data either: its function tables are each backend's own.
  # And it has no fault hook (jbi_vk_faulted), which only
  # jitterbug_vk_faults, the tests' build, has. Shared, it imports from
  # jitterbug what abi/jitterbug_vk.imports lists and nothing else.
  if(TARGET jitterbug_vk)
    get_target_property(_jb_vk_type jitterbug_vk TYPE)
    add_test(NAME exports_vk COMMAND ${CMAKE_COMMAND} -DLIB=$<TARGET_FILE:jitterbug_vk>
      -DTYPE=${_jb_vk_type} -DNM=${CMAKE_NM}
      -DHEADER=${PROJECT_SOURCE_DIR}/include/jitterbug_vk.h -DMACRO=JB_VK_API -DMIN=3
      -DABSENT=jbi_vk_faulted -DSANITIZED=${JB_SANITIZE} -DOBJDUMP=${CMAKE_OBJDUMP}
      -DSYMBOLS=${CMAKE_CURRENT_SOURCE_DIR}/abi/jitterbug_vk.symbols
      -DIMPORTS=${CMAKE_CURRENT_SOURCE_DIR}/abi/jitterbug_vk.imports
      -P ${CMAKE_CURRENT_SOURCE_DIR}/exports.cmake)
  endif()
  # exports_bites_removed, _added: the check fails a header (a copy in the
  # build tree) without a listed function, or with one that is not listed.
  # exports_bites_import: it fails a library that needs one more function
  # of a shared jitterbug than jitterbug_vk may (exports_bites.c). Each must
  # exit with cmake -P's status for an error, 1, and its own message.
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    ${PROJECT_SOURCE_DIR}/include/jitterbug.h)
  include(${CMAKE_CURRENT_SOURCE_DIR}/abi/edit_once.cmake)
  file(READ ${PROJECT_SOURCE_DIR}/include/jitterbug.h _jb_removed)
  set(_jb_added "${_jb_removed}")
  set(_jb_decl "JB_API[^;()]*[ *]jb_version_string\\(void\\);")
  edit_once(_jb_removed "${_jb_decl}" "" "exports_bites_removed, jitterbug.h")
  edit_once(_jb_added "${_jb_decl}"
    "JB_API const char *jb_version_string(void);\nJB_API int jb_added(void);"
    "exports_bites_added, jitterbug.h")
  set(_jb_removed_expect "no[ \n]+longer[ \n]+declares[ \n]+jb_version_string,[ \n]+listed")
  set(_jb_added_expect "declares[ \n]+jb_added,[ \n]+not[ \n]+listed")
  foreach(_jb_bites removed added)
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/exports_${_jb_bites}.h "${_jb_${_jb_bites}}")
    add_test(NAME exports_bites_${_jb_bites} COMMAND ${CMAKE_COMMAND}
      -DSTATUS=1 "-DOUTPUT=${_jb_${_jb_bites}_expect}"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/conformance/expect-status.cmake -- ${CMAKE_COMMAND}
      -DLIB=$<TARGET_FILE:jitterbug> -DTYPE=${_jb_type} -DNM=${CMAKE_NM} -DOBJDUMP=${CMAKE_OBJDUMP}
      -DHEADER=${CMAKE_CURRENT_BINARY_DIR}/exports_${_jb_bites}.h -DSANITIZED=${JB_SANITIZE}
      -DSYMBOLS=${CMAKE_CURRENT_SOURCE_DIR}/abi/jitterbug.symbols
      -P ${CMAKE_CURRENT_SOURCE_DIR}/exports.cmake)
  endforeach()
  if(_jb_type STREQUAL "SHARED_LIBRARY")
    add_library(jb_exports_import SHARED exports_bites.c)
    target_compile_definitions(jb_exports_import PRIVATE JB_BITES_IMPORT)
    target_link_libraries(jb_exports_import PRIVATE jitterbug)
    add_test(NAME exports_bites_import COMMAND ${CMAKE_COMMAND} -DSTATUS=1
      "-DOUTPUT=imports[ \n]+jb_result_string[ \n]+from[ \n]+the[ \n]+core,[ \n]+not[ \n]+listed"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/conformance/expect-status.cmake -- ${CMAKE_COMMAND}
      -DLIB=$<TARGET_FILE:jb_exports_import> -DTYPE=SHARED_LIBRARY -DNM=${CMAKE_NM}
      -DOBJDUMP=${CMAKE_OBJDUMP} -DHEADER=${CMAKE_CURRENT_SOURCE_DIR}/exports_bites.c
      -DMACRO=JB_BITES_API -DMIN=1 -DSANITIZED=${JB_SANITIZE}
      -DIMPORTS=${CMAKE_CURRENT_SOURCE_DIR}/abi/jitterbug_vk.imports
      -P ${CMAKE_CURRENT_SOURCE_DIR}/exports.cmake)
  endif()
  # exports_bites*: on macOS, where exports.cmake reads Mach-O, the check
  # fails each of exports_bites.c's bad libraries, dylib and archive (the
  # tests expect its message): with an absolute symbol and data named
  # without C's leading underscore (exports_bites*), with jb_bites under
  # that name alone (*_unprefixed*), and with writable data named like
  # GCC's own labels (*_lc*). exports_fixture* pass the library as it is.
  # (CMake wraps an error's long lines: the expected words may be split.)
  if(APPLE)
    foreach(_jb_bites fixture bites bites_unprefixed bites_lc)
      foreach(_jb_kind SHARED STATIC)
        set(_jb_t jb_exports_${_jb_bites}_${_jb_kind})
        add_library(${_jb_t} ${_jb_kind} exports_bites.c)
        if(_jb_bites STREQUAL "bites")
          target_compile_definitions(${_jb_t} PRIVATE JB_BITES_EXTRA)
        elseif(_jb_bites STREQUAL "bites_unprefixed")
          target_compile_definitions(${_jb_t} PRIVATE JB_BITES_UNPREFIXED)
        elseif(_jb_bites STREQUAL "bites_lc")
          target_compile_definitions(${_jb_t} PRIVATE JB_BITES_LC)
        endif()
        set(_jb_n exports_${_jb_bites})
        if(_jb_kind STREQUAL "STATIC")
          set(_jb_n ${_jb_n}_static)
        endif()
        add_test(NAME ${_jb_n} COMMAND ${CMAKE_COMMAND} -DLIB=$<TARGET_FILE:${_jb_t}>
          -DTYPE=${_jb_kind}_LIBRARY -DNM=${CMAKE_NM}
          -DHEADER=${CMAKE_CURRENT_SOURCE_DIR}/exports_bites.c -DMACRO=JB_BITES_API -DMIN=1
          -DSANITIZED=${JB_SANITIZE} -P ${CMAKE_CURRENT_SOURCE_DIR}/exports.cmake)
      endforeach()
    endforeach()
    set_tests_properties(exports_bites PROPERTIES
      PASS_REGULAR_EXPRESSION "exports[ \n]+_absolute_extra;_jb_bites;counter\n")
    set_tests_properties(exports_bites_static PROPERTIES
      PASS_REGULAR_EXPRESSION "holds[ \n]+writable[ \n]+data:[ \n]+counter\n")
    set_tests_properties(exports_bites_unprefixed PROPERTIES
      PASS_REGULAR_EXPRESSION "exports[ \n]+jb_bites[ \n]+but the header declares[ \n]+_jb_bites\n")
    set_tests_properties(exports_bites_unprefixed_static PROPERTIES
      PASS_REGULAR_EXPRESSION "does[ \n]+not[ \n]+define[ \n]+_jb_bites\n")
    set_tests_properties(exports_bites_lc PROPERTIES
      PASS_REGULAR_EXPRESSION "exports[ \n]+_jb_bites;_lC42\n")
    set_tests_properties(exports_bites_lc_static PROPERTIES
      PASS_REGULAR_EXPRESSION "holds[ \n]+writable[ \n]+data:[ \n]+_lC42;_lC43\n")
  endif()
  # libdeps: jitterbug refers to no Vulkan function and nothing of
  # jitterbug_vk, and (shared) needs neither libvulkan nor libjitterbug_vk;
  # jitterbug_vk refers to no Vulkan function and does not need libvulkan,
  # which it opens (tests/package/libdeps.cmake, run on the installed
  # libraries too). libdeps_bites: the check fails jitterbug_vk taken for
  # the core, which opens the loader (dlopen). On macOS a dylib's
  # libraries are read with otool.
  set(_jb_libdeps -DNM=${CMAKE_NM})
  if(APPLE)
    # Not found (-NOTFOUND), a shared build's libdeps fails saying so.
    find_program(_jb_otool NAMES otool llvm-otool)
    list(APPEND _jb_libdeps -DOTOOL=${_jb_otool})
  else()
    set(_jb_readelf "${CMAKE_READELF}")
    if(NOT _jb_readelf)
      find_program(_jb_readelf NAMES readelf)
    endif()
    if(_jb_readelf)
      list(APPEND _jb_libdeps -DREADELF=${_jb_readelf})
    endif()
  endif()
  if(NOT WIN32)
    add_test(NAME libdeps COMMAND ${CMAKE_COMMAND} -DLIB=$<TARGET_FILE:jitterbug>
      -DTYPE=${_jb_type} -DROLE=core ${_jb_libdeps}
      -P ${PROJECT_SOURCE_DIR}/tests/package/libdeps.cmake)
    if(TARGET jitterbug_vk)
      add_test(NAME libdeps_vk COMMAND ${CMAKE_COMMAND} -DLIB=$<TARGET_FILE:jitterbug_vk>
        -DTYPE=${_jb_vk_type} -DROLE=vk ${_jb_libdeps}
        -P ${PROJECT_SOURCE_DIR}/tests/package/libdeps.cmake)
      add_test(NAME libdeps_bites COMMAND ${CMAKE_COMMAND} -DLIB=$<TARGET_FILE:jitterbug_vk>
        -DTYPE=${_jb_vk_type} -DROLE=core ${_jb_libdeps}
        -P ${PROJECT_SOURCE_DIR}/tests/package/libdeps.cmake)
      set_tests_properties(libdeps_bites PROPERTIES
        PASS_REGULAR_EXPRESSION "refers[ \n]+to(.|\n)*dlopen")
    endif()
  endif()
endif()

# Conformance against the console: ps1-tests' GPU programs
# (tests/conformance/CMakeLists.txt).
add_subdirectory(conformance)

# ---- GTE conformance (begin) ----------------------------------------------
# The console's GTE results from ps1-tests (third_party/ps1-tests/gte, its
# README.md; converted by tools/gte-cases), replayed through the public API
# by gte/conformance.c: every register and FLAG after each case, exactly,
# with the options off and again with precise_vertices and
# perspective_correct on (which must change no register).
#   gte_test_all   gte/test-all's 1150 cases (registers cleared before
#                  each). gte-fuzz's log holds the same cases in another
#                  order (tools/gte-cases checks that), so it is not kept.
# Strict C99 against <jitterbug.h> only. Runs everywhere, wasm32 too.
add_executable(test_gte_conformance gte/conformance.c)
set_target_properties(test_gte_conformance PROPERTIES
  C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_link_libraries(test_gte_conformance PRIVATE jitterbug jb_build_flags)
if(NOT MSVC)
  target_compile_options(test_gte_conformance PRIVATE -pedantic-errors)
endif()
# The test states what the file holds (cases 1..1150, 50 for each of the 22
# commands and 50 without one), and the runner refuses anything else:
#   gte_test_all_partial   the file cut to its first case: refused
#   gte_test_all_no_case   --case 1151, which is not a case: refused
# (each exit status 2 with its message, jb_expect_status)
set(_gte_all ${PROJECT_SOURCE_DIR}/third_party/ps1-tests/gte/test-all.txt)
set(_gte_counts --cases 1150 --per-command 50)
add_test(NAME gte_test_all COMMAND test_gte_conformance ${_gte_all} ${_gte_counts})
file(STRINGS ${_gte_all} _gte_lines)
set(_gte_cut "")
set(_gte_cases 0)
foreach(_line IN LISTS _gte_lines)
  if(_line MATCHES "^cases ")
    set(_line "cases 1")
  elseif(_line MATCHES "^case ")
    math(EXPR _gte_cases "${_gte_cases} + 1")
    if(_gte_cases GREATER 1)
      continue()
    endif()
  endif()
  string(APPEND _gte_cut "${_line}\n")
endforeach()
file(CONFIGURE OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/gte-test-all-first-case.txt
  CONTENT "${_gte_cut}" @ONLY NEWLINE_STYLE LF)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_gte_all})
jb_expect_status(gte_test_all_partial 2 "1 cases, not the 1150 stated"
  COMMAND test_gte_conformance
  ${CMAKE_CURRENT_BINARY_DIR}/gte-test-all-first-case.txt ${_gte_counts})
jb_expect_status(gte_test_all_no_case 2 "--case 1151: there is no such case"
  COMMAND test_gte_conformance
  ${_gte_all} ${_gte_counts} --case 1151)
# ---- GTE conformance (end) ------------------------------------------------

# ---- Determinism (docs/determinism.md) ------------------------------------
# determinism_threads: random GP0 streams made to need the queue's order, a
# flood of more primitives than the queue holds, the seed scenes in order,
# jb-bench's workloads (the console-level first-light scene of
# tests/console_scene, heavy, fill), and friendly 3D frames of large meshes
# (mesh, and mesh-full, whose frames fill part of the way through a mesh
# draw), at 1x, 2x and 3x with
# the float options off and on, each at 1, 2, 3, 4, 8 and 16 threads and
# with the count changing as it draws, the GP0 words cut three ways. Every
# run must give the hash stored in determinism_threads.txt, the same file
# for every build. A thread request the library does not meet (it logs
# "started only N of M") fails the case. Single-threaded (JB_THREADS off,
# emscripten without JB_WASM_THREADS) every request is one thread, so it
# checks the same hashes on one and says so.
jb_api_test(determinism_threads
  ${PROJECT_SOURCE_DIR}/tools/jb-bench/firstlight.c
  ${PROJECT_SOURCE_DIR}/tools/jb-bench/heavy.c
  ${PROJECT_SOURCE_DIR}/tools/jb-bench/stats.c
  ${PROJECT_SOURCE_DIR}/tests/console_scene/scene.c)
target_include_directories(test_determinism_threads PRIVATE
  ${PROJECT_SOURCE_DIR}/tools/jb-bench ${PROJECT_SOURCE_DIR}/tests/console_scene)
target_link_libraries(test_determinism_threads PRIVATE jb_trace)
if(NOT JB_THREADS)
  target_compile_definitions(test_determinism_threads PRIVATE JB_TEST_SINGLE_THREADED)
endif()
set(_jb_det_args "")
if(JB_DETERMINISM_SHORT)
  set(_jb_det_args --short)
endif()
add_test(NAME determinism_threads
  COMMAND test_determinism_threads ${_jb_det_args}
    ${CMAKE_CURRENT_SOURCE_DIR}/determinism_threads.txt ${_jb_seed_traces})

# console_scene: first-light as it was first written, on the console-level
# API alone (jb_vram_load, the GTE by hand, the program's own ordering
# table, jb_prim_*, GP1 words): the one whole program on that level, kept
# with the frame hashes it was recorded with (tests/console_scene/scene.h).
# Headless: tests/console_scene/main.c draws the runs of its expected.txt,
# at 1 thread and, where the build has threads (natively, and wasm with
# JB_WASM_THREADS), at 4.
if(NOT TARGET console_scene)
  add_library(console_scene STATIC ${PROJECT_SOURCE_DIR}/tests/console_scene/scene.c)
  target_include_directories(console_scene PUBLIC ${PROJECT_SOURCE_DIR}/tests/console_scene)
  target_link_libraries(console_scene PUBLIC jitterbug PRIVATE jb_build_flags)
  set_target_properties(console_scene PROPERTIES
    C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
endif()
add_executable(test_console_scene console_scene/main.c)
target_link_libraries(test_console_scene PRIVATE console_scene jb_build_flags)
set_target_properties(test_console_scene PROPERTIES
  C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(NOT MSVC)
  target_compile_options(test_console_scene PRIVATE -pedantic-errors)
endif()
add_test(NAME console_scene
  COMMAND test_console_scene --threads 1 --expect ${CMAKE_CURRENT_SOURCE_DIR}/console_scene/expected.txt)
if(JB_THREADS)
  add_test(NAME console_scene_4t
    COMMAND test_console_scene --threads 4 --expect ${CMAKE_CURRENT_SOURCE_DIR}/console_scene/expected.txt)
endif()
# ---- end of Determinism -----------------------------------------------------

# ---- Fuzzing (docs/testing.md, "Differential fuzzing") -------------------
# fuzz_robust: seeded crash fuzzing through the public API: any words,
# every command byte cut short (from a reset command buffer), the largest
# transfers cut short, random splits of the stream, mixed with GPUREAD, the
# jb_vram_* calls (in and out of range), jb_set_scale, jb_set_threads, the
# float options, the GTE, GP1 and jb_frame, from 1x and from 3x; and a batch
# of more primitives than the software backend queues, on four threads and
# on one. It needs no reference: under the sanitizer build it is the check
# for crashes and accesses outside VRAM. The differential half (against
# psxstack) is tools/fuzz-diff.
jb_api_test(fuzz_robust)
add_test(NAME fuzz_robust COMMAND test_fuzz_robust)
# line_clip: a rule differential fuzzing cannot referee (psxstack dithers
# no line; docs/testing.md, "What differential fuzzing cannot check"):
# every line, flat or Gouraud, dithered or not, clipped by the drawing area
# alone, against an exact
# evaluation, at 1x and 2x.
jb_api_test(line_clip)
add_test(NAME line_clip COMMAND test_line_clip)
# ---- end of Fuzzing ---------------------------------------------------------

# ---- Files and converters (docs/formats.md; tools/jb-tex, tools/jb-mesh) ----
# On the inputs in files/inputs (made by files/make-inputs.py) and the
# converters' pinned outputs in files/expected (docs/testing.md, "File,
# converter and loader tests"):
#   convert_OUTPUT  each line of files/conversions.txt: the converter run
#                   through CMAKE_CROSSCOMPILING_EMULATOR when there is one,
#                   its output byte for byte files/expected/OUTPUT, so every
#                   build (both compilers, the sanitizers, x86-64-v3, arm64,
#                   wasm32 under Node) converts alike
#   jb_tex_*, jb_mesh_*  what each converter refuses, with its message, and no
#                   sanitizer report (a leak on the way out included)
#   api_files       the loaders through the public API, on the version 1
#                   files kept in files/v1, which never change: the same VRAM
#                   as jb_texture_create, meshes, the round trip (the files
#                   drawn, frames against stored hashes) and every refusal
#                   (api_files.c)
#   fuzz_files      the loaders on seeded mutations of the pinned files: no
#                   crash, no read outside them, no leak (fuzz_files.c); with
#                   -DJB_LIBFUZZER=ON and clang, also a libFuzzer target,
#                   fuzz_files_libfuzzer, run briefly over the pinned files
file(STRINGS files/conversions.txt _jb_conversions REGEX "^[^#]")
foreach(_line IN LISTS _jb_conversions)
  separate_arguments(_parts UNIX_COMMAND "${_line}")
  list(POP_FRONT _parts _out _tool)
  add_test(NAME convert_${_out}
    COMMAND ${CMAKE_COMMAND} -DOUT=${CMAKE_CURRENT_BINARY_DIR}/files/${_out}
      -DEXPECTED=${CMAKE_CURRENT_SOURCE_DIR}/files/expected/${_out}
      -P ${CMAKE_CURRENT_SOURCE_DIR}/files/convert.cmake --
      ${CMAKE_CROSSCOMPILING_EMULATOR} $<TARGET_FILE:${_tool}> ${_parts}
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}/files)
endforeach()
set(_in ${CMAKE_CURRENT_SOURCE_DIR}/files/inputs)
set(_ex ${CMAKE_CURRENT_SOURCE_DIR}/files/expected)
set(_to ${CMAKE_CURRENT_BINARY_DIR}/files/refused)
jb_expect_status(jb_tex_too_wide 1 "wide.png: 300 x 2 pixels; a texture is 1..256 each way"
  NOT "Sanitizer|runtime error"
  COMMAND jb-tex ${_in}/wide.png ${_to}.jbt)
jb_expect_status(jb_tex_repeat_size 1 "--repeat needs power-of-two sizes 8..256, not 64 x 24"
  NOT "Sanitizer|runtime error"
  COMMAND jb-tex --repeat ${_in}/sky.png ${_to}.jbt)
jb_expect_status(jb_tex_depth 1 "--depth 7: not 4, 8 or 15"
  NOT "Sanitizer|runtime error"
  COMMAND jb-tex --depth 7 ${_in}/sky.png ${_to}.jbt)
jb_expect_status(jb_tex_frame_15 1 "--frame needs a palette"
  NOT "Sanitizer|runtime error"
  COMMAND jb-tex --depth 15 --frame ${_in}/water1.png ${_in}/water0.png ${_to}.jbt)
jb_expect_status(jb_tex_frame_size 1 "sky.png: 64 x 24; a frame must be the input's size, 16 x 16"
  NOT "Sanitizer|runtime error"
  COMMAND jb-tex --frame ${_in}/sky.png ${_in}/water0.png ${_to}.jbt)
jb_expect_status(jb_tex_not_png 1 "box.obj: cannot read it as a PNG"
  NOT "Sanitizer|runtime error"
  COMMAND jb-tex ${_in}/box.obj ${_to}.jbt)
jb_expect_status(jb_tex_usage 1 "usage: jb-tex" NOT "Sanitizer|runtime error"
  COMMAND jb-tex ${_in}/sky.png)
jb_expect_status(jb_mesh_unknown_material 1 "no material is named \"marble\"; the materials are: \"stone\" \"glass\""
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh --texture marble=${_ex}/rocks8.jbt ${_in}/box.obj ${_to}.jbm)
jb_expect_status(jb_mesh_scale 1 "face 0, corner 0: x = -40 times the scale 1000 is outside the int16 positions"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh --scale 1000 ${_in}/box.obj ${_to}.jbm)
jb_expect_status(jb_mesh_tiles_need_repeat 1 "outside the 32 x 32 texture .*0..1; a .jbt made with --repeat may tile"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh --texture default=${_ex}/rocks8.jbt ${_in}/tiled.obj ${_to}.jbm)
jb_expect_status(jb_mesh_no_uv 1 "has no texture coordinates, but its material \"base\" is textured"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh --texture base=${_ex}/tiles4.jbt ${_in}/pyramid.gltf ${_to}.jbm)
jb_expect_status(jb_mesh_input_kind 1 "the input must be .obj, .gltf or .glb"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh ${_in}/box.mtl ${_to}.jbm)
jb_expect_status(jb_mesh_bad_index 1 "broken.obj:5: face corner \"9\""
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh ${_in}/broken.obj ${_to}.jbm)
jb_expect_status(jb_mesh_flat_face 1 "flat.obj:7: a face of 5 corners with no area"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh ${_in}/flat.obj ${_to}.jbm)
jb_expect_status(jb_mesh_doubled_face 1 "doubled.obj:6: a face of 5 corners that cannot be cut into triangles"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh ${_in}/doubled.obj ${_to}.jbm)
jb_expect_status(jb_mesh_huge_face 1 "huge.obj:5: a face of more than 1024 corners"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh ${_in}/huge.obj ${_to}.jbm)
# The most corners jb-mesh cuts (a status 0 test, not a pinned output).
jb_expect_status(jb_mesh_most_corners 0 "1022 triangles"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh --fit 1000 ${_in}/most.obj ${_to}-most.jbm)
jb_expect_status(jb_mesh_nan_face 1 "nan.obj:7: a face of 5 corners with no area"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh --fit 1000 ${_in}/nan.obj ${_to}.jbm)
jb_expect_status(jb_mesh_unnamed 1 "unnamed.obj:5: usemtl needs a name"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh ${_in}/unnamed.obj ${_to}.jbm)
jb_expect_status(jb_mesh_unnamed_mtl 1 "unnamed.mtl:2: newmtl needs a name"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh ${_in}/unnamed-mtl.obj ${_to}.jbm)
jb_expect_status(jb_mesh_missing_texture 1 "nothing.png: cannot read it"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh --texture stone=${_in}/nothing.png ${_in}/box.obj ${_to}.jbm)
jb_expect_status(jb_mesh_not_a_texture 1 "box.mtl: neither a .jbt nor a PNG"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh --texture stone=${_in}/box.mtl ${_in}/box.obj ${_to}.jbm)
# Accessors of the wrong type, which cgltf_validate passes: a MAT4 COLOR_0
# (16 floats, more than a colour's room) and a VEC2 NORMAL.
jb_expect_status(jb_mesh_gltf_color_type 1 "primitive 0: its COLOR_0 is not VEC3 or VEC4"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh ${_in}/badcolor.gltf ${_to}.jbm)
jb_expect_status(jb_mesh_gltf_normal_type 1 "primitive 0: its NORMAL is not VEC3"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh ${_in}/badnormal.gltf ${_to}.jbm)
# An OBJ named .gltf: not JSON.
file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/files)
file(COPY_FILE ${_in}/box.obj ${CMAKE_CURRENT_BINARY_DIR}/files/box-as.gltf)
jb_expect_status(jb_mesh_bad_gltf 1 "box-as.gltf: (invalid JSON|not glTF or GLB)"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh ${CMAKE_CURRENT_BINARY_DIR}/files/box-as.gltf ${_to}.jbm)
jb_expect_status(jb_mesh_blend 1 "the mode is none, half, add, sub or quarter"
  NOT "Sanitizer|runtime error"
  COMMAND jb-mesh --blend glass=lighten ${_in}/box.obj ${_to}.jbm)

jb_api_test(api_files)
target_include_directories(test_api_files PRIVATE ${PROJECT_SOURCE_DIR}/src)
add_test(NAME api_files COMMAND test_api_files ${CMAKE_CURRENT_SOURCE_DIR}/files)
jb_api_test(fuzz_files)
target_include_directories(test_fuzz_files PRIVATE ${PROJECT_SOURCE_DIR}/src)
add_test(NAME fuzz_files COMMAND test_fuzz_files ${CMAKE_CURRENT_SOURCE_DIR}/files)
option(JB_LIBFUZZER "Build the loaders' libFuzzer target (clang only)" OFF)
if(JB_LIBFUZZER)
  if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "JB_LIBFUZZER needs clang")
  endif()
  add_executable(fuzz_files_libfuzzer fuzz_files_libfuzzer.c)
  target_include_directories(fuzz_files_libfuzzer PRIVATE ${PROJECT_SOURCE_DIR}/src)
  target_link_libraries(fuzz_files_libfuzzer PRIVATE jitterbug jb_build_flags)
  target_compile_options(fuzz_files_libfuzzer PRIVATE -fsanitize=fuzzer)
  target_link_options(fuzz_files_libfuzzer PRIVATE -fsanitize=fuzzer)
  # libFuzzer adds what it finds to the first directory: one in the build,
  # never the pinned files, which it only reads.
  file(MAKE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/files/corpus)
  add_test(NAME fuzz_files_libfuzzer
    COMMAND fuzz_files_libfuzzer -runs=200000 -seed=1 ${CMAKE_CURRENT_BINARY_DIR}/files/corpus
      ${CMAKE_CURRENT_SOURCE_DIR}/files/expected)
endif()
# ---- end of Files and converters --------------------------------------------

# ---- Hardware probe (tools/probe) -------------------------------------------
# The probe's player and protocol (tools/probe/probe/probe.c) and the host's
# side (tools/probe/host) built for the host, and run against each other.
# The lists are the conformance programs' (tests/conformance/fixtures.txt:
# the ten in the repository always, the three fetched ones when
# JB_CONFORMANCE_FETCHED is set, as for the conformance tests, and a status
# message names those left out) and the seven open-question lists
# (tests/conformance/open/fixtures.txt). Each is played as its fixture
# says: to pass PASSES of its main loop, then a window of two passes that
# must not change VRAM (tests/conformance/FORMAT.md, "Playing a list").
#   probe_sim_NAME, probe_sim_open_NAME
#                      every list played by the probe's own code over a HAL
#                      whose GPU is a jitterbug context (GP0, GP1, GPUREAD
#                      and GPUSTAT only) and whose serial line is a loopback
#                      to the host's side; the result (all 16 bits of VRAM,
#                      the reads, checks, waits, the main loop's summary)
#                      must equal jitterbug's own player's (tests/probe/sim.c)
#   probe_sim_faults_* the same with bytes flipped or dropped on the line,
#                      each way: detected, sent again, the result unchanged
#   probe_sim_naks     a damaged frame each way, answered by a NAK
#   probe_sim_refuse_* a list whose CRC-32 does not match, one that is not a
#                      list, a main loop without a pass, a pass without one:
#                      the probe refuses them
#   probe_sim_late_loop, probe_sim_early
#                      the main loop's rule on the console's side: a loop
#                      that draws only in pass 3, compared at pass 1, and a
#                      list compared at a pass after it had settled; the
#                      probe reports each as jitterbug's player does and the
#                      host refuses the result
#   probe_sim_readback_*  a GPU that never becomes ready for the read-back
#                      or never offers VRAM (GPUSTAT bits 26/28, 27), at a
#                      main loop checkpoint and after the list: the probe
#                      fails the session and sends no R_DONE
#   probe_sim_prepare_* a GPU unready during the preparation before the
#                      list only: the probe fails the session before the
#                      list (JBP_E_PREPARE), or waits when it is ready in time
#   probe_sim_dma_stall a DMA that takes longer than the host's ACK
#                      interval: the probe's PROGRESS keeps the host from
#                      sending again; one that never ends is stopped
#   probe_sim_dma_direction, probe_sim_dma_direction_error
#                      a DMA started with direction 1 fails the run, in a
#                      session that completes and in one refused
#   probe_sim_frames   START, LIST, ACK and NAK frames well and badly made,
#                      sent to the probe's own code, idle and in a session,
#                      and a host that never lets the line go idle
#   probe_sim_packets  the list reader (tests/conformance/jbc.c) refusing a
#                      list whose LOOP or END is inside a GPU packet
#   probe_sim_fuzz     sessions made and damaged at random (seeded): the
#                      probe sends R_DONE only for the list START announced,
#                      and a flooding host does not hold it
#   probe_host_frames, probe_host_files, probe_host_fuzz
#                      the host's side against bad control frames, results
#                      of another list, a result frame with the last seq
#                      that is not the last frame, a probe that never lets
#                      the line go idle, and result files damaged by
#                      hand and at random (tests/probe/host.c)
#   probe_runner_NAME, probe_runner_open_NAME
#                      the conformance runner with each simulated result as
#                      its reference, bound to the list's fixture as a
#                      console's result is (the runner reads the fixture
#                      from the table itself, jb_probe_reference below):
#                      all 16 bits, no exclusion. Both sides are jitterbug,
#                      so these test the binding and the comparison, not a
#                      GPU; probe_runner_bad_* show that they can fail
#   probe_runner_bad_* the same binding refusing (exit status 2) a result of
#                      another list, of another pass, from another platform,
#                      damaged or cut short, not clean (a WAIT, DMA or
#                      vertical blank that timed out, a check not the
#                      list's: probe_sim_unclean*), a simulated
#                      result named as a console's (--probe-fixtures), and
#                      finding (1) one wrong mask or colour bit or a check
#                      the console failed
#   probe_cli_*        jbprobe info, to-png and compare, compare refusing an
#                      unclean result that info and to-png still read
# Every test whose outcome is a refusal or a difference, and those judged by
# their output, require their exact exit status and the diagnostic
# (jb_expect_status, tests/conformance/CMakeLists.txt).
#   probe_pty_*        jbprobe send over a pseudo-terminal
#   probe_line_*       jbprobe send against a line that never takes its
#                      output, or a connection never made: it gives up at
#                      its time limit; an ACK of the START that
#                      comes after its limit is not taken
#   conformance_probe_NAME  each console result in tests/conformance/probe,
#                      by its line in tests/conformance/probe/fixtures.txt
#                      (none yet: docs/testing.md, "`tests/conformance/probe/`")
add_library(jb_probe_host STATIC
  ${PROJECT_SOURCE_DIR}/tools/probe/common/jbp_frame.c
  ${PROJECT_SOURCE_DIR}/tools/probe/host/jbp_result.c
  ${PROJECT_SOURCE_DIR}/tools/probe/host/jbh_session.c)
set_target_properties(jb_probe_host PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(jb_probe_host PUBLIC
  ${PROJECT_SOURCE_DIR}/tools/probe/common ${PROJECT_SOURCE_DIR}/tools/probe/host)
target_link_libraries(jb_probe_host PRIVATE jb_build_flags)

add_executable(test_probe_sim probe/sim.c ${PROJECT_SOURCE_DIR}/tools/probe/probe/probe.c)
set_target_properties(test_probe_sim PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(test_probe_sim PRIVATE ${PROJECT_SOURCE_DIR}/tools/probe/probe)
target_link_libraries(test_probe_sim PRIVATE jb_probe_host jb_jbc jitterbug jb_build_flags)
target_link_libraries(test_conformance_conformance PRIVATE jb_probe_host)
add_executable(test_probe_host probe/host.c)
set_target_properties(test_probe_host PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_link_libraries(test_probe_host PRIVATE jb_probe_host jb_build_flags)

set(_probe_out ${CMAKE_CURRENT_BINARY_DIR}/probe-out)
file(MAKE_DIRECTORY ${_probe_out})

# The open-question lists: open/fixtures.txt, one line for each open/*.jbc.
set(_probe_open_dir ${PROJECT_SOURCE_DIR}/tests/conformance/open)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_probe_open_dir}/fixtures.txt)
file(STRINGS ${_probe_open_dir}/fixtures.txt _probe_lines)
set(_probe_open)
foreach(_line ${_probe_lines})
  if(_line MATCHES "^#" OR _line STREQUAL "")
    continue()
  endif()
  string(REGEX REPLACE " +" ";" _f "${_line}")
  list(LENGTH _f _n)
  if(NOT _n EQUAL 7)
    message(FATAL_ERROR "tests/conformance/open/fixtures.txt: bad line: ${_line}")
  endif()
  list(GET _f 0 _p)
  list(GET _f 1 _where)
  list(GET _f 2 _ref)
  list(GET _f 3 _passes)
  list(GET _f 4 _expects)
  list(GET _f 5 _words)
  list(GET _f 6 _sum)
  if(NOT _where STREQUAL "open" OR NOT _ref STREQUAL "probe" OR NOT _passes MATCHES "^[0-9]+$" OR
     NOT _expects MATCHES "^[0-9]+$" OR NOT _words MATCHES "^[0-9]+$" OR NOT _sum MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "tests/conformance/open/fixtures.txt: bad line: ${_line}")
  endif()
  if(NOT EXISTS ${_probe_open_dir}/${_p}.jbc)
    message(FATAL_ERROR "tests/conformance/open/fixtures.txt: ${_p}.jbc is missing")
  endif()
  list(APPEND _probe_open ${_p})
  set(_probe_open_${_p}_id --fixtures ${_probe_open_dir}/fixtures.txt --fixture ${_p})
  set(_probe_open_${_p}_passes ${_passes})
endforeach()
file(GLOB _probe_found RELATIVE ${_probe_open_dir} CONFIGURE_DEPENDS ${_probe_open_dir}/*.jbc)
foreach(_f ${_probe_found})
  string(REGEX REPLACE "\\.jbc$" "" _p "${_f}")
  if(NOT _p IN_LIST _probe_open)
    message(FATAL_ERROR "tests/conformance/open/${_f} is not in tests/conformance/open/fixtures.txt")
  endif()
endforeach()

# A simulated probe result as the runner's reference, bound to its list's
# fixture: the runner is given the table and the name (ID: --fixtures TABLE
# --fixture NAME) and reads the list's identity and pass from the table
# itself, the result and the platform it must come from, and never an
# exclusion. Console results (conformance_probe_*, below) name their own
# result and exclusion through tests/conformance/probe/fixtures.txt.
function(jb_probe_reference test list result platform)
  cmake_parse_arguments(PARSE_ARGV 4 _r "" "" "ID;EXTRA")
  add_test(NAME ${test}
    COMMAND test_conformance_conformance ${_r_ID} --probe ${result} --platform ${platform}
      ${_r_EXTRA} ${list})
endfunction()

# Every list this build has, played on the simulated probe; the result is
# then the reference of probe_runner_*.
set(_probe_sims)
foreach(_p ${JBC_PROGRAMS})
  if(_p IN_LIST JBC_MISSING)
    continue()
  endif()
  list(APPEND _probe_sims ${_p})
  add_test(NAME probe_sim_${_p}
    COMMAND test_probe_sim --passes ${JBC_${_p}_PASSES} --save ${_probe_out}/${_p}.jbpr
      ${JBC_${_p}_LIST})
  set_tests_properties(probe_sim_${_p} PROPERTIES FIXTURES_SETUP probe_${_p})
  jb_probe_reference(probe_runner_${_p} ${JBC_${_p}_LIST} ${_probe_out}/${_p}.jbpr simulation
    ID ${JBC_${_p}_ID})
  set_tests_properties(probe_runner_${_p} PROPERTIES FIXTURES_REQUIRED probe_${_p})
endforeach()
foreach(_p ${_probe_open})
  add_test(NAME probe_sim_open_${_p}
    COMMAND test_probe_sim --passes ${_probe_open_${_p}_passes} --save ${_probe_out}/open-${_p}.jbpr
      ${_probe_open_dir}/${_p}.jbc)
  set_tests_properties(probe_sim_open_${_p} PROPERTIES FIXTURES_SETUP probe_open_${_p})
  jb_probe_reference(probe_runner_open_${_p} ${_probe_open_dir}/${_p}.jbc
    ${_probe_out}/open-${_p}.jbpr simulation ID ${_probe_open_${_p}_id})
  set_tests_properties(probe_runner_open_${_p} PROPERTIES FIXTURES_REQUIRED probe_open_${_p})
endforeach()
if(JBC_MISSING)
  list(JOIN JBC_MISSING ", " _m)
  message(STATUS "probe: not built for ${_m} (probe_sim_*, probe_runner_*): their lists are "
    "fetched (JB_CONFORMANCE_FETCHED, as for the conformance tests)")
endif()
# No test of these may pass for want of lists.
list(LENGTH _probe_sims _n_sims)
list(LENGTH _probe_open _n_open)
if(_n_sims LESS 10 OR _n_open LESS 7)
  message(FATAL_ERROR "probe: ${_n_sims} ps1-tests lists and ${_n_open} open lists found; "
    "at least 10 and 7 are in the repository")
endif()

# Faults: host to probe within the START and the first list frame, and in
# an ACK of the results; probe to host within the summary and VRAM frames
# and in an ACK of the list.
set(_probe_faults
  "h2p:flip:20;h2p:flip:300;h2p:drop:900;p2h:flip:700;p2h:drop:5000;p2h:flip:400000;p2h:drop:900000")
set(_probe_fault_args)
foreach(_f ${_probe_faults})
  list(APPEND _probe_fault_args --fault ${_f})
endforeach()
foreach(_p triangle mask-bit clut-cache)
  add_test(NAME probe_sim_faults_${_p}
    COMMAND test_probe_sim --passes ${JBC_${_p}_PASSES} ${_probe_fault_args} ${JBC_${_p}_LIST})
endforeach()
# probe_sim_naks: one byte flipped in the first LIST frame (h2p:flip:300)
# and one in a VRAM frame (p2h:flip:400000): each side must answer the
# damaged frame with a NAK (--expect-naks), not only recover by its timer.
add_test(NAME probe_sim_naks
  COMMAND test_probe_sim --passes 1 --fault h2p:flip:300 --fault p2h:flip:400000 --expect-naks
    ${JBC_triangle_LIST})
add_test(NAME probe_sim_refuse_crc
  COMMAND test_probe_sim --passes 1 --lie-crc --expect-error 6 ${JBC_triangle_LIST})
add_test(NAME probe_sim_refuse_magic
  COMMAND test_probe_sim --passes 1 --bad-magic --expect-error 1 ${JBC_triangle_LIST})
# JBP_E_PASSES (9): a main loop with no pass to compare at; a pass for a
# list without a main loop.
add_test(NAME probe_sim_refuse_no_pass
  COMMAND test_probe_sim --passes 0 --expect-error 9 ${JBC_triangle_LIST})
add_test(NAME probe_sim_refuse_pass_without_loop
  COMMAND test_probe_sim --passes 1 --expect-error 9 ${_probe_open_dir}/quad-order.jbc)
# The main loop's rule: the late loop is unchanged by pass 2 and changed by
# pass 3, so "until a pass leaves VRAM unchanged" would stop at pass 1 and
# take it; with the window the probe reports pass 3 and the host refuses.
# triangle settles in pass 1: stated at pass 2, pass 2 changes nothing.
# test_probe_sim --expect-refused exits 0 when the host refused the result
# as required: the status and the reason are both required.
jb_expect_status(probe_sim_late_loop 0
  "refused as expected: the main loop is not at a fixed point at pass 1: pass 3 .*\nOK\n"
  COMMAND test_probe_sim --passes 1 --late-loop --expect-refused)
jb_expect_status(probe_sim_early 0 "refused as expected: the main loop had settled before pass 2.*\nOK\n"
  COMMAND test_probe_sim --passes 2 --expect-refused ${JBC_triangle_LIST})

# Read-backs the GPU never allows: the simulated GPU stops
# showing ready for a command (GPUSTAT bits 26 and 28: never-idle) or VRAM
# ready to read (bit 27: never-read, with GPUREAD then stale) once K + 1
# read-back commands (GP0(C0h) and its two parameters) have been written.
# triangle
# (P 1, window 2) reads VRAM back after passes 1, 2 and 3 (256 commands
# each), then for the results: K 300 is at a main loop checkpoint, 768
# after the list, in the results' read-back; 767 from the last command of
# the last checkpoint, so that the ready wait after the list (restore)
# fails, before the summary is sent (--expect-no-results). quad-order has
# no main loop. Each must fail with JBP_E_NOT_IDLE (11) or JBP_E_READBACK
# (12), no R_DONE, and no GP0 word may reach the GPU while it shows not
# ready (test_probe_sim checks that in every run).
foreach(_c "idle_checkpoint;never-idle:300;11;triangle" "idle_end;never-idle:768;11;triangle"
    "idle_restore;never-idle:767;11;triangle;--expect-no-results"
    "read_checkpoint;never-read:300;12;triangle" "read_end;never-read:768;12;triangle")
  list(GET _c 0 _what)
  list(GET _c 1 _fault)
  list(GET _c 2 _code)
  list(GET _c 3 _p)
  set(_more)
  list(LENGTH _c _n)
  if(_n GREATER 4)
    list(GET _c 4 _more)
  endif()
  add_test(NAME probe_sim_readback_${_what}
    COMMAND test_probe_sim --passes ${JBC_${_p}_PASSES} --gpu ${_fault} --expect-error ${_code} ${_more}
      ${JBC_${_p}_LIST})
endforeach()
add_test(NAME probe_sim_readback_no_loop
  COMMAND test_probe_sim --passes 0 --gpu never-read:0 --expect-error 12 ${_probe_open_dir}/quad-order.jbc)
# A GPU unready during the preparation before the list only: GPUSTAT
# bits 26 and 28 clear for MS ms from the probe's GP1(00h) (prep-busy) or
# from the last word of its fills (fill-busy), ready again while the list
# plays. Longer than the probe's 1 s wait, the session fails with
# JBP_E_PREPARE (15) before any word of the list reaches the GPU; shorter,
# the probe waits and the session completes as jitterbug's player.
foreach(_c "prepare_busy;prep-busy:1500;15" "prepare_fill_busy;fill-busy:1500;15"
    "prepare_slow;prep-busy:500;" "prepare_fill_slow;fill-busy:500;")
  list(GET _c 0 _what)
  list(GET _c 1 _fault)
  list(GET _c 2 _code)
  if(_code STREQUAL "")
    set(_expect)
  else()
    set(_expect --expect-error ${_code})
  endif()
  add_test(NAME probe_sim_${_what}
    COMMAND test_probe_sim --passes ${JBC_triangle_PASSES} --gpu ${_fault} ${_expect} ${JBC_triangle_LIST})
endforeach()
# A DMA busy for 10 s with --wait-ms 20000: longer than the host's
# 3 s ACK interval; the probe's PROGRESS while it polls must keep the host
# from sending the list frame again, and it must not be stopped. One that
# never ends is stopped (hal_gp0_dma_stop, exactly once a transfer)
# after the wait limit and counted, and the session still completes.
add_test(NAME probe_sim_dma_stall
  COMMAND test_probe_sim --passes 1 --gpu dma-stall:10000 --wait-ms 20000 --expect-no-resend
    ${JBC_triangle_LIST})
add_test(NAME probe_sim_dma_never_ends
  COMMAND test_probe_sim --passes 1 --gpu dma-stall:0 --wait-ms 5000 --expect-no-resend
    ${JBC_triangle_LIST})
# A DMA started with GPUSTAT's DMA direction 1, not 2
# (--dma-direction-1): the run fails (exit status 1, the reason in the
# output) in a normal run and in one where the probe is to refuse the
# session after that DMA (never-idle:300, error 11) alike.
jb_expect_status(probe_sim_dma_direction 1 "\nFAIL: 1 DMA transfers with GPUSTAT's DMA direction not 2"
  COMMAND test_probe_sim --passes 1 --dma-direction-1 ${JBC_triangle_LIST})
jb_expect_status(probe_sim_dma_direction_error 1
  "\nFAIL: 1 DMA transfers with GPUSTAT's DMA direction not 2.*\nrefused as expected: error 11"
  COMMAND test_probe_sim --passes 1 --dma-direction-1 --gpu never-idle:300 --expect-error 11
    ${JBC_triangle_LIST})
# These print OK last and FAIL for a failed case: exit status 0, OK and no
# FAIL are all required.
foreach(_c "probe_sim_frames;test_probe_sim;--frames" "probe_sim_packets;test_probe_sim;--packets"
    "probe_sim_fuzz;test_probe_sim;--fuzz;1;300" "probe_host_frames;test_probe_host;--frames"
    "probe_host_files;test_probe_host;--files;${_probe_out}/mask-bit.jbpr"
    "probe_host_fuzz;test_probe_host;--fuzz;1;300;${_probe_out}/mask-bit.jbpr")
  list(POP_FRONT _c _t)
  jb_expect_status(${_t} 0 "\nOK\n$" NOT "FAIL" COMMAND ${_c})
endforeach()
set_tests_properties(probe_host_files probe_host_fuzz PROPERTIES FIXTURES_REQUIRED probe_mask-bit)

# The binding refusing what it must (exit status 2, the reason in the
# output) and finding one wrong bit (exit status 1): results made from
# triangle's and mask-bit's by probe_sim_tampered.
add_test(NAME probe_sim_tampered
  COMMAND test_probe_sim --passes 1
    --save-tampered mask-bit ${_probe_out}/bad-mask-bit.jbpr
    --save-tampered colour-bit ${_probe_out}/bad-colour-bit.jbpr
    --save-tampered raw-bit ${_probe_out}/bad-raw-bit.jbpr
    --save-tampered passes ${_probe_out}/bad-passes.jbpr
    --save-tampered truncated ${_probe_out}/bad-truncated.jbpr
    ${JBC_triangle_LIST})
set_tests_properties(probe_sim_tampered PROPERTIES FIXTURES_SETUP probe_tampered)
# Each with the exit status it requires: 2 for a result refused, 1 for one
# that differs (expect-status.cmake).
function(jb_probe_bad what needs result p platform status expect)
  jb_expect_status(probe_runner_bad_${what} ${status} "${expect}"
    COMMAND test_conformance_conformance ${JBC_${p}_ID} --probe ${result} --platform ${platform}
      ${JBC_${p}_LIST})
  set_tests_properties(probe_runner_bad_${what} PROPERTIES FIXTURES_REQUIRED ${needs})
endfunction()
jb_probe_bad(wrong_list probe_triangle ${_probe_out}/triangle.jbpr quad simulation 2
  "ERROR [^\n]*: a result of gpu/triangle [^\n]*not of this list")
jb_probe_bad(wrong_pass probe_tampered ${_probe_out}/bad-passes.jbpr triangle simulation 2
  "ERROR [^\n]*: played to pass 2 with a window of 2; the fixture triangle says pass 1")
jb_probe_bad(wrong_platform probe_triangle ${_probe_out}/triangle.jbpr triangle console 2
  "ERROR [^\n]*: from the host simulation \\(platform 2\\), and the reference must be from a console")
jb_probe_bad(damaged probe_tampered ${_probe_out}/bad-raw-bit.jbpr triangle simulation 2
  "ERROR [^\n]*: VRAM CRC-32 0x")
jb_probe_bad(truncated probe_tampered ${_probe_out}/bad-truncated.jbpr triangle simulation 2
  "ERROR [^\n]*: a record is cut short or malformed")
jb_probe_bad(mask_bit probe_tampered ${_probe_out}/bad-mask-bit.jbpr triangle simulation 1
  "\n  \\(0, 0\\): ours 0x7fff, console 0xffff\nVRAM: 1 pixels differ")
jb_probe_bad(colour_bit probe_tampered ${_probe_out}/bad-colour-bit.jbpr triangle simulation 1
  "\n  \\(0, 0\\): ours 0x7fff, console 0x7ffe\nVRAM: 1 pixels differ")
# A result that is not clean is no reference, whatever its VRAM and
# reads: a WAIT that timed out (a forged result, made against the
# current file format), a DMA transfer or a vertical blank that timed out,
# a check of another list. The console failing a check is not a refusal
# but a failure (1), with the check named.
foreach(_c "wait_timeout;2;ERROR [^\n]*: no reference: not clean: 1 of [0-9]+ waits \\(WAIT, DRAWSYNC\\) timed out, the first at word"
    "dma_timeout;2;ERROR [^\n]*: no reference: not clean: 1 of 1 DMA transfers timed out"
    "vsync_timeout;2;ERROR [^\n]*: no reference: not clean: 1 of 3 vertical blanks timed out"
    "other_check;2;ERROR [^\n]*: no reference: its check 0 [^\n]* is not the list's"
    "console_check;1;THE CONSOLE FAILED check 1 [^\n]*\n.*mask-bit: DIFFERS from the console's result, but the console failed [0-9]+ of the list's checks")
  list(GET _c 0 _what)
  list(GET _c 1 _status)
  list(GET _c 2 _expect)
  if(_what MATCHES "check")
    set(_p mask-bit)
  else()
    set(_p triangle)
  endif()
  jb_probe_bad(${_what} probe_unclean ${_probe_out}/unclean-${_what}.jbpr ${_p} simulation
    ${_status} "${_expect}")
endforeach()
add_test(NAME probe_sim_unclean
  COMMAND test_probe_sim --passes 1
    --save-tampered wait-timeout ${_probe_out}/unclean-wait_timeout.jbpr
    --save-tampered dma-timeout ${_probe_out}/unclean-dma_timeout.jbpr
    --save-tampered vsync-timeout ${_probe_out}/unclean-vsync_timeout.jbpr
    ${JBC_triangle_LIST})
add_test(NAME probe_sim_unclean_checks
  COMMAND test_probe_sim --passes 1
    --save-tampered other-check ${_probe_out}/unclean-other_check.jbpr
    --save-tampered console-check ${_probe_out}/unclean-console_check.jbpr
    ${JBC_mask-bit_LIST})
set_tests_properties(probe_sim_unclean probe_sim_unclean_checks PROPERTIES FIXTURES_SETUP probe_unclean)
# An unclean capture stays readable for diagnosis (jbprobe info, below).
# A dump is not an option beside a probe result (or at all: the table
# names the dump).
jb_expect_status(probe_runner_bad_with_dump 2 "ERROR --dump: the fixture table states"
  COMMAND test_conformance_conformance ${JBC_triangle_ID}
    --dump ${PROJECT_SOURCE_DIR}/third_party/ps1-tests/gpu/triangle/vram.png
    --probe ${_probe_out}/triangle.jbpr --platform simulation ${JBC_triangle_LIST})
set_tests_properties(probe_runner_bad_with_dump PROPERTIES FIXTURES_REQUIRED probe_triangle)

# Console results kept as references (docs/testing.md,
# "`tests/conformance/probe/`"):
# each NAME.jbpr there has a line in tests/conformance/probe/fixtures.txt,
#   NAME TABLE [EXCLUDE PIXELS CHECKSUM]
# TABLE ps1-tests: the program NAME of tests/conformance/fixtures.txt;
# open: the list NAME of tests/conformance/open/fixtures.txt. That line is
# the fixture the result is bound to; the exclusion (a file there, its
# pixel count and checksum, as in fixtures.txt) is the only one it may
# have, and none by default: a dump's exclusion is not a probe result's.
set(_probe_refs_dir ${PROJECT_SOURCE_DIR}/tests/conformance/probe)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_probe_refs_dir}/fixtures.txt)
file(STRINGS ${_probe_refs_dir}/fixtures.txt _probe_lines)
set(_probe_refs_named)
set(_probe_refs_missing)
foreach(_line ${_probe_lines})
  if(_line MATCHES "^#" OR _line STREQUAL "")
    continue()
  endif()
  string(REGEX REPLACE " +" ";" _f "${_line}")
  list(LENGTH _f _n)
  if(NOT (_n EQUAL 2 OR _n EQUAL 5))
    message(FATAL_ERROR "tests/conformance/probe/fixtures.txt: bad line: ${_line}")
  endif()
  list(GET _f 0 _p)
  list(GET _f 1 _table)
  if(_n EQUAL 5)
    list(GET _f 2 _ex)
    list(GET _f 3 _expix)
    list(GET _f 4 _exsum)
    if(NOT EXISTS ${_probe_refs_dir}/${_ex})
      message(FATAL_ERROR "tests/conformance/probe/fixtures.txt: ${_ex} is missing")
    endif()
    list(APPEND _probe_refs_named ${_ex})
  endif()
  if(NOT EXISTS ${_probe_refs_dir}/${_p}.jbpr)
    message(FATAL_ERROR "tests/conformance/probe/fixtures.txt: ${_p}.jbpr is missing")
  endif()
  list(APPEND _probe_refs_named ${_p}.jbpr)
  if(_table STREQUAL "ps1-tests" AND _p IN_LIST JBC_PROGRAMS)
    if(_p IN_LIST JBC_MISSING)
      list(APPEND _probe_refs_missing ${_p})
      continue()
    endif()
    set(_list ${JBC_${_p}_LIST})
  elseif(_table STREQUAL "open" AND _p IN_LIST _probe_open)
    set(_list ${_probe_open_dir}/${_p}.jbc)
  else()
    message(FATAL_ERROR "tests/conformance/probe/fixtures.txt: ${_p} is not a list of ${_table}")
  endif()
  file(MAKE_DIRECTORY ${_probe_out}/console)
  # The runner reads the result (NAME.jbpr beside the table), the fixture
  # its line names, the platform (a console) and the exclusion from the
  # tables itself.
  add_test(NAME conformance_probe_${_p}
    COMMAND test_conformance_conformance --probe-fixtures ${_probe_refs_dir}/fixtures.txt
      --fixture ${_p} --out ${_probe_out}/console ${_list})
endforeach()
# The same mode on a table of its own in the build tree, naming a simulated
# result: refused (2), since a console result must come from a console.
set(_probe_ctable ${_probe_out}/console-table)
file(MAKE_DIRECTORY ${_probe_ctable}/probe)
file(COPY_FILE ${PROJECT_SOURCE_DIR}/tests/conformance/fixtures.txt ${_probe_ctable}/fixtures.txt)
file(WRITE ${_probe_ctable}/probe/fixtures.txt "triangle ps1-tests\n")
add_test(NAME probe_sim_console_table
  COMMAND test_probe_sim --passes 1 --save ${_probe_ctable}/probe/triangle.jbpr ${JBC_triangle_LIST})
set_tests_properties(probe_sim_console_table PROPERTIES FIXTURES_SETUP probe_console_table)
jb_expect_status(probe_runner_bad_console_table 2
  "ERROR [^\n]*triangle.jbpr: from the host simulation \\(platform 2\\), and the reference must be from a console"
  COMMAND test_conformance_conformance --probe-fixtures ${_probe_ctable}/probe/fixtures.txt
    --fixture triangle ${JBC_triangle_LIST})
set_tests_properties(probe_runner_bad_console_table PROPERTIES FIXTURES_REQUIRED probe_console_table)
file(GLOB _probe_found RELATIVE ${_probe_refs_dir} CONFIGURE_DEPENDS
  ${_probe_refs_dir}/*.jbpr ${_probe_refs_dir}/*.exclude)
foreach(_f ${_probe_found})
  if(NOT _f IN_LIST _probe_refs_named)
    message(FATAL_ERROR "tests/conformance/probe/${_f} is not in tests/conformance/probe/fixtures.txt")
  endif()
endforeach()
if(_probe_refs_missing)
  list(JOIN _probe_refs_missing ", " _m)
  message(STATUS "probe: console results not tested for ${_m}: their lists are fetched "
    "(JB_CONFORMANCE_FETCHED)")
endif()

# jbprobe (tools/probe/host/jbprobe.c), the host's tool: POSIX (a tty or
# TCP), so not under emscripten. Its compare is the runner itself, built in
# with main renamed. probe_cli_*: info, to-png and compare on simulated
# results, compare bound to a fixture table as the tests are.
if(UNIX AND NOT EMSCRIPTEN)
  add_library(jb_probe_runner OBJECT conformance/conformance.c)
  set_target_properties(jb_probe_runner PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  target_compile_definitions(jb_probe_runner PRIVATE main=jbc_conformance_main)
  target_link_libraries(jb_probe_runner PRIVATE jb_jbc jb_probe_host jb_build_flags)
  target_compile_options(jb_probe_runner PRIVATE -include ${CMAKE_CURRENT_SOURCE_DIR}/probe/runner_entry.h)
  add_executable(jbprobe ${PROJECT_SOURCE_DIR}/tools/probe/host/jbprobe.c $<TARGET_OBJECTS:jb_probe_runner>)
  set_target_properties(jbprobe PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  target_link_libraries(jbprobe PRIVATE jb_probe_host jb_jbc jb_stb jitterbug jb_build_flags)
  file(MAKE_DIRECTORY ${_probe_out}/png)
  add_test(NAME probe_cli_info COMMAND jbprobe info ${_probe_out}/mask-bit.jbpr)
  add_test(NAME probe_cli_to_png COMMAND jbprobe to-png ${_probe_out}/mask-bit.jbpr ${_probe_out}/png
    ${JBC_mask-bit_LIST})
  jb_expect_status(probe_cli_compare 0 "\nclut-cache: MATCHES\n"
    COMMAND jbprobe compare ${_probe_out}/clut-cache.jbpr
      ${JBC_clut-cache_LIST} --fixtures ${PROJECT_SOURCE_DIR}/tests/conformance/fixtures.txt
      --platform simulation --out ${_probe_out})
  jb_expect_status(probe_cli_compare_open 0 "\nquad-order: MATCHES\n"
    COMMAND jbprobe compare ${_probe_out}/open-quad-order.jbpr
      ${_probe_open_dir}/quad-order.jbc --fixtures ${_probe_open_dir}/fixtures.txt
      --platform simulation --out ${_probe_out})
  set_tests_properties(probe_cli_info probe_cli_to_png PROPERTIES FIXTURES_REQUIRED probe_mask-bit)
  # A file that does not parse, and one that parses and is not sound: each
  # refused, with nothing left allocated (LeakSanitizer in the
  # sanitizer build reports into the output, which fails the test).
  jb_expect_status(probe_cli_info_malformed 2 "a record is cut short or malformed"
    COMMAND jbprobe info ${_probe_out}/bad-truncated.jbpr)
  jb_expect_status(probe_cli_to_png_unsound 2 "VRAM CRC-32 0x"
    COMMAND jbprobe to-png ${_probe_out}/bad-raw-bit.jbpr ${_probe_out}/png)
  set_tests_properties(probe_cli_info_malformed probe_cli_to_png_unsound PROPERTIES
    FIXTURES_REQUIRED probe_tampered FAIL_REGULAR_EXPRESSION "Sanitizer|runtime error")
  set_tests_properties(probe_cli_compare PROPERTIES FIXTURES_REQUIRED probe_clut-cache)
  set_tests_properties(probe_cli_compare_open PROPERTIES FIXTURES_REQUIRED probe_open_quad-order)
  # jbprobe compare applies the runner's rules: an unclean capture
  # is refused there (2), and jbprobe info and to-png still read it.
  jb_expect_status(probe_cli_compare_unclean 2 "no reference: not clean: 1 of [0-9]+ waits"
    COMMAND jbprobe compare ${_probe_out}/unclean-wait_timeout.jbpr ${JBC_triangle_LIST}
      --fixtures ${PROJECT_SOURCE_DIR}/tests/conformance/fixtures.txt --platform simulation)
  jb_expect_status(probe_cli_info_unclean 0
    "waits: [0-9]+, 1 timed out.*complete, but NOT usable as a reference: not clean"
    COMMAND jbprobe info ${_probe_out}/unclean-wait_timeout.jbpr)
  file(MAKE_DIRECTORY ${_probe_out}/png-unclean)
  jb_expect_status(probe_cli_to_png_unclean 0 "wrote [^\n]*/vram.png"
    COMMAND jbprobe to-png ${_probe_out}/unclean-wait_timeout.jbpr ${_probe_out}/png-unclean)
  set_tests_properties(probe_cli_compare_unclean probe_cli_info_unclean probe_cli_to_png_unclean
    PROPERTIES FIXTURES_REQUIRED probe_unclean)

  # probe_pty_NAME: the probe's code and `jbprobe send --tty` over a
  # pseudo-terminal, in real time, jbprobe on a thread of its own
  # (sim.c built with JBP_SIM_PTY). mask-bit and uv-interpolation always,
  # texture-overflow (DMA in blocks) when it is fetched.
  if(JB_THREADS)
    add_library(jb_probe_jbprobe OBJECT ${PROJECT_SOURCE_DIR}/tools/probe/host/jbprobe.c)
    set_target_properties(jb_probe_jbprobe PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    target_compile_definitions(jb_probe_jbprobe PRIVATE main=jbprobe_main)
    target_compile_options(jb_probe_jbprobe PRIVATE -include ${CMAKE_CURRENT_SOURCE_DIR}/probe/jbprobe_entry.h)
    target_link_libraries(jb_probe_jbprobe PRIVATE jb_probe_host jb_jbc jb_stb jb_build_flags)
    add_executable(test_probe_pty probe/sim.c ${PROJECT_SOURCE_DIR}/tools/probe/probe/probe.c
      $<TARGET_OBJECTS:jb_probe_jbprobe> $<TARGET_OBJECTS:jb_probe_runner>)
    set_target_properties(test_probe_pty PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    target_compile_definitions(test_probe_pty PRIVATE JBP_SIM_PTY)
    target_include_directories(test_probe_pty PRIVATE ${PROJECT_SOURCE_DIR}/tools/probe/probe)
    target_link_libraries(test_probe_pty PRIVATE jb_probe_host jb_jbc jb_stb jitterbug Threads::Threads
      jb_build_flags)
    set(_probe_pty mask-bit uv-interpolation)
    if(NOT texture-overflow IN_LIST JBC_MISSING)
      list(APPEND _probe_pty texture-overflow)
    endif()
    option(JB_REQUIRE_PTY "probe_pty_* fail, rather than skip, without a pseudo-terminal" OFF)
    foreach(_p ${_probe_pty})
      add_test(NAME probe_pty_${_p}
        COMMAND test_probe_pty --passes ${JBC_${_p}_PASSES} --save ${_probe_out}/${_p}.pty.jbpr
          ${JBC_${_p}_LIST})
      # 77: no pseudo-terminal (a sandbox without /dev/ptmx): skipped,
      # unless JB_REQUIRE_PTY (set by the flake's checks) makes it a failure.
      if(NOT JB_REQUIRE_PTY)
        set_tests_properties(probe_pty_${_p} PROPERTIES SKIP_RETURN_CODE 77)
      endif()
    endforeach()

    # probe_line_*: jbprobe send against a line that never takes its output
    # (tests/probe/line.c): a pseudo-terminal and a TCP connection
    # whose peer floods valid NAKs and never reads, and a TCP listener that
    # never completes the connection. jbprobe must give up at its START
    # limit, shortened here to 3 s with --start-ms (the default stays the
    # protocol's minute), within 2 s more, with the reason.
    add_executable(test_probe_line probe/line.c $<TARGET_OBJECTS:jb_probe_jbprobe>
      $<TARGET_OBJECTS:jb_probe_runner>)
    set_target_properties(test_probe_line PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
    target_link_libraries(test_probe_line PRIVATE jb_probe_host jb_jbc jb_stb jitterbug Threads::Threads
      jb_build_flags)
    # Each requires exit status 0 (77: no pseudo-terminal or loopback,
    # skipped unless JB_REQUIRE_PTY); test_probe_line itself requires
    # jbprobe's exit status, its time and its reason.
    # probe_line_pty_late_ack: a START limit of 1 ms, and the START
    # acknowledged 5 ms after the peer read it: jbprobe must fail the
    # session with that limit's reason and never send the list.
    foreach(_m pty-naks tcp-naks tcp-connect pty-late-ack)
      string(REPLACE "-" "_" _what ${_m})
      set(_limit 3000)
      if(_m STREQUAL "pty-late-ack")
        set(_limit 1)
      endif()
      add_test(NAME probe_line_${_what} COMMAND test_probe_line ${_m} ${_limit} ${JBC_triangle_LIST})
      set_tests_properties(probe_line_${_what} PROPERTIES TIMEOUT 30)
      if(NOT JB_REQUIRE_PTY)
        set_tests_properties(probe_line_${_what} PROPERTIES SKIP_RETURN_CODE 77)
      endif()
    endforeach()
  endif()
endif()
# ---- end of Hardware probe ---------------------------------------------------

# ---- Draw-mode latch, scaled slivers and lines ----------------------------
# api_draw_mode: jb_set_dither changes only GP0(E1h)'s bit 9 (not the
#   GPUSTAT bit 15 latch, the page, bit 10 or the flips), and the helpers
#   that send GP0(E1h) keep the latch.
# hires_slivers: thin triangles in every direction, precise vertices off
#   and on, at 1x, 2x, 3x, 4x and 8x, every pixel's coverage, colour and
#   texture coordinate against an exact (128-bit) evaluation of the rule.
# hires_lines: lines in all eight octants, many slopes and near-ties, at
#   1x, 2x, 3x, 4x and 8x, drawn from either end, every pixel against an
#   exact rational evaluation of the rule.
# Both use __int128 (GCC and Clang), so not with MSVC.
jb_api_test(api_draw_mode)
add_test(NAME api_draw_mode COMMAND test_api_draw_mode)
if(NOT MSVC)
  jb_api_test(hires_slivers)
  add_test(NAME hires_slivers COMMAND test_hires_slivers)
  jb_api_test(hires_lines)
  add_test(NAME hires_lines COMMAND test_hires_lines)
endif()
# ---- end of draw-mode latch, scaled slivers and lines --------------------

# ---- Scaled triangle set-ups: narrow (64-bit) against wide (128-bit) -------
# hires_wide: compiles src/soft/raster_hires.c again with every triangle
#   set up wide (its test hooks) and compares every pixel of random
#   triangles, Gouraud and textured, at 2x, 3x, 4x and 8x, precise vertices
#   off and on, with the library's narrow set-up; every integer-vertex
#   triangle must be set up narrow. __int128, so not with MSVC.
if(NOT MSVC)
  jb_api_test(hires_wide INTERNAL)
  add_test(NAME hires_wide COMMAND test_hires_wide)
endif()
# ---- end of Scaled triangle set-ups ------------------------------------------

# ---- Set-up records and wide helpers (src/raster) ----------------------------
# raster_records: the per-primitive records against the rasterisers that
#   draw from them. Both passes are compiled again with their per-pixel
#   hooks, and every pixel of random triangles (1x affine and perspective,
#   scaled narrow, wide and perspective, at 2x, 3x and 8x) is computed alone
#   from its record by the closed forms of src/raster/setup.h, the
#   perspective and scaled values on two 64-bit words as a shader would,
#   and compared with what the span loops draw; every pixel written by
#   random triangles, rectangles and lines lies within its record's bounds.
# raster_wide: src/raster/wide.h's helpers, on __int128 and on two words,
#   against the boundary vectors of wide_vectors.h (which a shader test can
#   reuse) and against __int128 on random inputs.
# __int128, so not with MSVC.
if(NOT MSVC)
  jb_seed_test(raster_records raster_records.c raster_records_1x.c raster_records_hi.c)
  jb_seed_test(raster_wide raster_wide.c)
endif()
# soft_spans: the vector rows of src/soft/vspan.c against the scalar loops, on
#   random triangles and rectangles at 1x and scaled.
jb_seed_test(soft_spans soft_spans.c soft_spans_1x.c soft_spans_hi.c)
# ---- end of Set-up records and wide helpers --------------------------------

# ---- Parity between backends (parity.c) --------------------------------------
# The same command streams on the software backend and on the candidate
# (JB_TEST_BACKEND, soft by default), compared at the streams' own
# observation points: both VRAM planes, stored pixels, GPUREAD and GPUSTAT
# words, scanout bytes and frames (parity.c lists them). On soft against
# soft every one must agree:
#   parity_seed, parity_seed_scale3   the seed traces in sequence, at the
#                       recorded scales and with every scale above 1x 3
#   parity_jbc, parity_jbc_2x   the conformance lists (the fetched ones
#                       too with JB_CONFORMANCE_FETCHED) through the public
#                       API, at 1x and at 2x on four threads, through pass 8
#                       of their main loops (rectangles settles at pass 6),
#                       their last frame also with JB_FRAME_ALPHA_MASK
#   parity_fuzz_phase2  seeded streams of fills, loads, stores, copies,
#                       mask settings and scanouts at 1x (the Vulkan
#                       backend's phase 2), each scanout also as jb_frame
#                       widens it in either frame alpha mode (alpha)
#   parity_fuzz_phase3  the same with untextured triangles among them
#                       (phase 3)
#   parity_fuzz_lines_rects   phase 3's with lines and untextured
#                       rectangles among them (part of phase 4)
#   parity_fuzz_tex     the same with textured triangles (no rectangles)
#                       and the CLUT cache switched (phase 4)
#   parity_fuzz_all, parity_fuzz_all_3x   every feature, at 1x and at 3x
#                       on three threads with exact_1x off (stale tiles)
#   parity_fuzz_vram_3x  every feature but primitives (vram: phase2,
#                       checkpoint, config, stale tiles marked and resolved,
#                       raw plane writes, scale changes) at 3x on four
#                       threads with exact_1x off, with alpha as phase2's
#   parity_fuzz_draw_3x the scaled pass's drawing at 3x on three threads:
#                       triangles, lines and rectangles, textured, with
#                       sub-pixel positions and slivers (precise), VRAM
#                       loaded at 1x first (preload), the cache and
#                       configuration switched
# and they carry the labels "backend" and "parity" (with the phase whose
# features they need: phase2, phase3, phase4 for parity_jbc and
# parity_fuzz_all, which are 1x, and the line, rect and tex ones, or
# phase6 for the scaled ones and the seed traces, which change scale), so that
#   JB_TEST_BACKEND=vk ctest -L phase3
# is the parity a phase of the Vulkan backend is gated on. The runner
# itself is checked against a backend known to be wrong
# (soft-broken-copy, backend_select.h), which it must catch and localise
# to the first copy (exit status 1):
#   parity_broken_copy, parity_broken_copy_seed
# and against one that loses the last fill of a batch (soft-drop-last-fill)
# on a queue, which it must catch at the end of the input, where both
# finish their queued work (exit status 1; built with threads only, and
# refusing to run if the contexts do not queue):
#   parity_dropped_fill
# and against one that loses a row of a load straight after another load
# (soft-merged-loads), a fault of batching alone: parity/merged-loads.jbc,
# written by hand, loads row 0, waits (DRAWSYNC) and loads row 1. The
# instrumented run's raw read at the wait separates the two loads and
# hides the fault; the plain run, with only the stream's own
# observations, must catch it:
#   parity_merged_loads
# and against one that draws everything but reports a primitive it did
# not draw (soft-phantom-undrawn), as a backend that does not support
# everything yet does: the report alone must fail the input (exit status
# 1, "did not draw"), with it as the candidate and as the reference:
#   parity_phantom_undrawn, parity_phantom_undrawn_reference
# and so must a test on the backend selection that replays a scene on it
# (backend_select.h, jbt_destroy: every runner fails on undrawn primitives),
# though every hash matches:
#   backend_phantom_undrawn
# and, without the Vulkan backend in the build, it and a test asked for
# vk refuse to run rather than run on soft (exit status 2):
#   parity_vk_missing, backend_vk_missing
# And backend_broken_copy: a seed scene with copies, replayed on
# soft-broken-copy by JB_TEST_BACKEND, fails (the variable does choose the
# backend).
# Built from the library's sources, as api_records is: it creates public
# contexts on a backend with src/api/api.h's jbi_api_create.
add_executable(test_parity parity.c conformance/jbc.c $<TARGET_OBJECTS:jb_api_objects>)
set_target_properties(test_parity PROPERTIES
  C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(test_parity PRIVATE
  ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/conformance)
target_link_libraries(test_parity PRIVATE jb_internal jb_test_backend jb_trace jb_stb
  jb_build_flags)
add_test(NAME parity_seed COMMAND test_parity seed ${_jb_seed_traces})
add_test(NAME parity_seed_scale3 COMMAND test_parity --scale 3 seed ${_jb_seed_traces})
add_test(NAME parity_jbc COMMAND test_parity --passes 8 jbc ${JB_CONFORMANCE_LISTS})
add_test(NAME parity_jbc_2x
  COMMAND test_parity --passes 8 --scale 2 --threads 4 jbc ${JB_CONFORMANCE_LISTS})
add_test(NAME parity_fuzz_phase2 COMMAND test_parity fuzz 1 40 300 phase2,alpha)
add_test(NAME parity_fuzz_phase3 COMMAND test_parity fuzz 1 40 300 phase3)
add_test(NAME parity_fuzz_lines_rects COMMAND test_parity fuzz 1 40 300 phase3,line,rect)
add_test(NAME parity_fuzz_tex COMMAND test_parity fuzz 1 40 300 phase3,tex,cache)
add_test(NAME parity_fuzz_all COMMAND test_parity fuzz 1 40 300 all)
add_test(NAME parity_fuzz_all_3x
  COMMAND test_parity --scale 3 --threads 3 --exact-1x 0 fuzz 1 10 200 all)
add_test(NAME parity_fuzz_vram_3x
  COMMAND test_parity --scale 3 --threads 4 --exact-1x 0 fuzz 1 10 300 vram,alpha)
add_test(NAME parity_fuzz_draw_3x
  COMMAND test_parity --scale 3 --threads 3 fuzz 1 10 300
    tri,line,rect,tex,cache,config,mask,precise,preload)
set_tests_properties(parity_fuzz_phase2 PROPERTIES LABELS "backend;parity;phase2")
set_tests_properties(parity_fuzz_phase3 PROPERTIES LABELS "backend;parity;phase3")
set_tests_properties(parity_fuzz_lines_rects PROPERTIES LABELS "backend;parity;phase4")
set_tests_properties(parity_fuzz_tex PROPERTIES LABELS "backend;parity;phase4")
set_tests_properties(parity_jbc PROPERTIES LABELS "backend;parity;phase4")
set_tests_properties(parity_fuzz_all PROPERTIES LABELS "backend;parity;phase5")
set_tests_properties(parity_seed parity_seed_scale3 parity_jbc_2x parity_fuzz_all_3x
  parity_fuzz_vram_3x parity_fuzz_draw_3x PROPERTIES LABELS "backend;parity;phase6")
# parity_depth, parity_depth_3x: depth export's planes (fuzz feature depth:
# a window of 64 to 640 columns, triangles and single lines with depths
# among the drawing, fills, loads and copies) compared with the VRAM
# planes, and each scanout's depth as jb_frame_depth reads it, soft against
# soft on three threads (their queues and bands against each other's runs
# at every observation point); on Vulkan below (parity_depth_*_vk).
add_test(NAME parity_depth COMMAND test_parity --threads 3 fuzz 1 12 300 all,depth)
add_test(NAME parity_depth_3x
  COMMAND test_parity --scale 3 --threads 3 fuzz 1 8 300 phase4,depth,precise,rescale)
set_tests_properties(parity_depth parity_depth_3x PROPERTIES LABELS "backend;parity")
jb_expect_status(parity_broken_copy 1
  "LOCALISED fuzz seed 1[^\n]*first mismatch is in the planes, at op [0-9]+ of seed 1: copy"
  COMMAND test_parity --backend soft-broken-copy fuzz 1 3 200 phase2)
jb_expect_status(parity_broken_copy_seed 1
  "LOCALISED [^\n]*first mismatch is in the planes, at op [0-9]+ of 08-transfers_and_order \\(COPY\\)"
  COMMAND test_parity --backend soft-broken-copy seed ${_jb_seed_traces})
jb_expect_status(backend_broken_copy 1 "FAIL 08-transfers_and_order op [0-9]+ \\(CAPTURE\\)"
  COMMAND test_seed_replay ${_jb_one_thread} ${PROJECT_SOURCE_DIR}/tests/seed/08-transfers_and_order.jbt)
set_tests_properties(backend_broken_copy PROPERTIES ENVIRONMENT JB_TEST_BACKEND=soft-broken-copy
  WORKING_DIRECTORY ${_jb_seed_out})
jb_expect_status(parity_merged_loads 1
  "DIFF [^\n]*merged-loads.jbc \\(plain run\\)" NOT "\\(instrumented run\\)"
  COMMAND test_parity --backend soft-merged-loads jbc ${CMAKE_CURRENT_SOURCE_DIR}/parity/merged-loads.jbc)
jb_expect_status(parity_phantom_undrawn 1
  "soft-phantom-undrawn \\(the candidate\\) did not draw 1 primitive it does not support yet"
  NOT "LOCALISED"
  COMMAND test_parity --backend soft-phantom-undrawn fuzz 1 1 100 phase3)
jb_expect_status(parity_phantom_undrawn_reference 1
  "soft-phantom-undrawn \\(the reference\\) did not draw 1 primitive it does not support yet"
  NOT "LOCALISED"
  COMMAND test_parity --reference soft-phantom-undrawn --backend soft fuzz 1 1 100 phase3)
jb_expect_status(backend_phantom_undrawn 1
  "FAIL soft-phantom-undrawn: 1 primitive left undrawn \\(not supported yet\\): the run fails"
  NOT "FAIL 10-scene"
  COMMAND test_seed_replay ${_jb_one_thread} ${PROJECT_SOURCE_DIR}/tests/seed/10-scene.jbt)
set_tests_properties(backend_phantom_undrawn PROPERTIES
  ENVIRONMENT JB_TEST_BACKEND=soft-phantom-undrawn WORKING_DIRECTORY ${_jb_seed_out})
if(JB_THREADS)
  jb_expect_status(parity_dropped_fill 1
    "DIFF fuzz seed 1[^\n]*the end of the input, with everything queued drawn: the 1x plane"
    COMMAND test_parity --backend soft-drop-last-fill --threads 4 --require-threads 4
      fuzz 1 1 1 fill)
endif()
if(NOT JB_HAVE_VULKAN)
  jb_expect_status(parity_vk_missing 2 "backend vk: this build has no Vulkan backend"
    COMMAND test_parity --backend vk fuzz 1 1 1 phase2)
  jb_expect_status(backend_vk_missing 2 "JB_TEST_BACKEND=vk: this build has no Vulkan backend"
    COMMAND test_gpu_smoke)
  set_tests_properties(backend_vk_missing PROPERTIES ENVIRONMENT JB_TEST_BACKEND=vk)
endif()
# ---- end of Parity between backends ------------------------------------------

# ---- The tests that run on any backend, on Vulkan ----------------------------
# The "backend" and "parity" tests again with JB_TEST_BACKEND=vk, on
# lavapipe with the validation layer (JB_VULKAN_VALIDATION, which reports
# to stderr in these tests: any "Vulkan validation error" fails them) and
# the environment of the other Vulkan tests (_jb_vk_env). Only what the
# Vulkan backend draws so far is registered, labelled "vk" besides its
# soft twin's labels:
#   parity_fuzz_phase2_vk      parity_fuzz_phase2's first 16 seeds on Vulkan
#                              (alpha among them: jb_frame's R, G, B, A of
#                              each scanout in either frame alpha mode)
#                              (each readback waits for the device, so 16
#                              keep it to a few seconds; draws at once,
#                              as soft on one thread)
#   parity_fuzz_phase2_4t_vk   the next 16 seeds on four threads (queued: fills wait
#                              for the policy's flushes)
#   parity_seed_phase2_vk      the one seed scene of transfers and scanout
#                              alone (09-display_24bit)
#   parity_jbc_phase2_vk       the one conformance list of transfers alone
#                              (mask-bit), through the public API
#   seed_09-display_24bit_vk   seed_09-display_24bit replayed on Vulkan
#   parity_fuzz_phase3_vk      parity_fuzz_phase3's first 16 seeds on Vulkan
#                              (16 for the same reason; drawn at once, a
#                              run of DRAWs at a time)
#   parity_fuzz_phase3_4t_vk   the next 16 on four threads (triangles and
#                              fills queued until the policy flushes)
#   parity_seed_phase3_vk, parity_seed_phase3_4t_vk   the seed scenes of
#                              fills, transfers and untextured triangles
#                              alone (00-fill_convention, 01-shared_edges,
#                              02-gouraud_and_dither), each from its
#                              prelude, on one thread and on four
#   parity_jbc_phase3_vk       the conformance lists of untextured
#                              triangles alone (triangle, quad)
#   seed_00-fill_convention_vk, seed_01-shared_edges_vk,
#   seed_02-gouraud_and_dither_vk   those scenes replayed on Vulkan
#   parity_fuzz_phase4_vk, parity_fuzz_phase4_4t_vk   16 seeds of every
#                              feature but checkpoint (phase4: everything
#                              phase 4 draws at 1x) on Vulkan, and the
#                              next 16 on four threads (queued)
#   parity_fuzz_lines_rects_vk, parity_fuzz_lines_rects_4t_vk
#                              parity_fuzz_lines_rects's (lines and
#                              untextured rectangles), the same way
#   parity_fuzz_tex_vk, parity_fuzz_tex_4t_vk   parity_fuzz_tex's
#                              (textured triangles, the CLUT cache,
#                              perspective; drawn at once, released runs
#                              split at their hazards and self-sampling
#                              ones serial; queued, the policy's ALONE
#                              serial), the same way
#   parity_seed_phase4_vk, parity_seed_phase4_4t_vk   every 1x seed
#                              scene (00-fill_convention to 10-scene,
#                              21-persp_floor_1x to 23-persp_clamp_1x: the
#                              earlier phases' ones too), each from its
#                              prelude, on one thread and on four
#   parity_jbc_vk, parity_jbc_4t_vk   parity_jbc on Vulkan: every
#                              conformance list (the fetched ones too with
#                              JB_CONFORMANCE_FETCHED) at 1x through pass 8,
#                              on one thread and on four
#   seed_03-textures_vk ... seed_23-persp_clamp_1x_vk   the scenes the
#                              earlier phases do not replay, replayed on
#                              Vulkan against their hashes
#   parity_vk_phantom_undrawn  a stream of rectangles at 2x on Vulkan
#                              counting each as not drawn though it draws
#                              it (vk-phantom-undrawn, backend_select.h):
#                              it differs by that report alone (exit
#                              status 1, jbt_unsupported_draws on Vulkan's
#                              own count), as a backend that left any
#                              primitive undrawn would (it was
#                              parity_vk_scaled_undrawn while the scaled
#                              pass was missing)
#   parity_vk_phantom_undrawn_reference   the same with it as the
#                              reference
#   parity_fuzz_phase5_vk, parity_fuzz_phase5_4t_vk   parity_fuzz_all's
#                              first 16 seeds on Vulkan (every feature,
#                              checkpoints too), and the next 16 on four
#                              threads (queued)
#   parity_fuzz_vram_<N>x_vk, parity_fuzz_vram_<N>x_stale_vk,
#   parity_fuzz_vram_<N>x_4t_vk, parity_fuzz_vram_<N>x_stale_4t_vk
#                              the vram streams (every feature but
#                              primitives) at 2x, 3x and 4x, 4 seeds each,
#                              and at 8x, one (its planes are 64 MiB): with
#                              exact_1x on, and off (stale: tiles marked
#                              stale and resolved), on one thread and on
#                              four (queued), each its own seeds, with
#                              alpha (as parity_fuzz_phase2_vk's)
#   parity_fuzz_draw_<N>x_vk, parity_fuzz_draw_<N>x_4t_vk   the scaled
#                              pass's drawing streams (triangles, lines,
#                              rectangles, textured, sub-pixel positions
#                              and slivers, VRAM preloaded) at 2x to 8x,
#                              one thread and four
#   parity_fuzz_mixed_<N>x_vk, parity_fuzz_mixed_<N>x_stale_vk,
#   parity_fuzz_mixed_<N>x_4t_vk, parity_fuzz_mixed_<N>x_stale_4t_vk
#                              every feature together (all, vram, precise,
#                              preload, alpha) at 2x to 8x, exact_1x on and
#                              off, one thread and four
#   parity_fuzz_draw_<N>x_int_vk, parity_vk_wide_<N>x, parity_vk_wide_<N>x_int
#                              the scaled triangles' 64-bit and 128-bit
#                              routes at 2x to 8x: drawing streams with
#                              integer vertices alone, and Vulkan as routed
#                              against Vulkan with every triangle wide
#                              (vk-wide), with and without precise vertices
#   parity_lines_lp256_vk, parity_lines_3x_lp256_vk,
#   parity_seed_lines_lp256_vk lines on lavapipe's 8-wide vectors (x86-64)
#   seed_11-hires_skip_1x_vk ... seed_20-hires_threads_vk,
#   seed_24-persp_floor_2x_vk ... seed_27-persp_threads_vk   the scaled
#                              seed scenes replayed on Vulkan
#   checkpoint_vk, clut_cache_vk, gpu_smoke_vk, gpu_smoke_stub_vk,
#   seed_fixes_vk, seed_rtt_vk those tests in full on Vulkan, at every
#                              scale they use (checkpoints that change
#                              scale among them)
#   seed_sequence_vk, seed_sequence_1t_vk, seed_sequence_8t_vk   every
#                              scene in sequence, at the recorded threads
#                              and with 1 and 8 forced
#   seed_scale3_vk, seed_scale4_vk, seed_scale8_vk   the sequence at 3x, 4x
#                              and 8x against tests/seed/scaled
#   seed_multi_vk              seed_multi's own pairs, two Vulkan contexts
#                              interleaved and at once
#   parity_seed_vk, parity_seed_scale3_vk, parity_jbc_2x_vk,
#   parity_fuzz_all_3x_vk      parity_seed, parity_seed_scale3,
#                              parity_jbc_2x and parity_fuzz_all_3x with
#                              Vulkan as the candidate
#   friendly_scene_vk, sprite_scene_vk, draw3d_scene_vk, api_golden_vk,
#   api_golden_scale3_vk, console_scene_vk, console_scene_4t_vk, first_light_vk,
#   first_light_4t_vk, demo_vk, demo_4t_vk, demo_gaps_*_vk,
#   demo_fade_1x_vk, demo_fade_2x_vk, demo_pier_vk
#                              the public API's stored-hash scenes and the
#                              examples with jb_create forced onto Vulkan,
#                              every run at its scale (vk_force.c)
#   api_frame_alpha_vk         api_frame_alpha with jb_create forced onto
#                              Vulkan the same way (its checks are its own)
#   vk_force_undrawn, vk_force_undrawn_teardown   vk_force.c's guard: a
#                              rectangle counted as undrawn on Vulkan (at
#                              2x, JB_VK_FORCE_PHANTOM) by a program that
#                              returns 0, its contexts left live or
#                              destroyed, must exit 1 with the report
# With those, every seed scene and conformance stream is compared on
# Vulkan at every scale the suite plays it at, and every test on the
# backend selection runs in full there, as
#   JB_TEST_BACKEND=vk ctest -L backend
# (with the lavapipe environment) does for all of them at once.
# jb_vk_force (vk_force.c): every context jb_create makes, on Vulkan, for
# the forced runs below and the examples'. Not in a shared build, whose
# library does not export jbi_api_create. With JB_VK_TEST_PROGRAMS also
# without lavapipe, for the examples' programs alone (first-light's: the
# Windows package, tools/windows).
if(JB_HAVE_VULKAN AND NOT BUILD_SHARED_LIBS AND NOT MSVC
    AND ((_jb_vk_tests AND NOT JB_VK_TEST_SUITE STREQUAL "SHARED") OR JB_VK_TEST_PROGRAMS))
  if(APPLE)
    # Apple's ld has no --wrap: vk_force.c's wrappers are jb_create and
    # jb_destroy themselves, and the library's own, renamed, come from a
    # copy of src/api/create.c (vk_force_real.c), both linked as objects
    # (an object library) so that they come before the library's.
    add_library(jb_vk_force OBJECT vk_force.c vk_force_real.c)
    set_source_files_properties(vk_force.c PROPERTIES COMPILE_DEFINITIONS
      "__wrap_jb_create=jb_create;__wrap_jb_destroy=jb_destroy")
  else()
    add_library(jb_vk_force STATIC vk_force.c)
    target_link_options(jb_vk_force INTERFACE -Wl,--wrap=jb_create -Wl,--wrap=jb_destroy)
  endif()
  set_target_properties(jb_vk_force PROPERTIES
    C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  target_include_directories(jb_vk_force PRIVATE
    ${PROJECT_SOURCE_DIR}/include ${PROJECT_SOURCE_DIR}/src)
  target_link_libraries(jb_vk_force PRIVATE jb_build_flags PUBLIC jitterbug jitterbug_vk)
endif()
if(JB_HAVE_VULKAN AND _jb_vk_tests)
  set(_jb_vk_run_env ${_jb_vk_env} JB_TEST_BACKEND=vk)
  if(_jb_vk_validation)
    list(APPEND _jb_vk_run_env JB_VULKAN_VALIDATION=1)
  endif()
  # jb_vk_force_tests(TEST...): tests of programs linked with jb_vk_force
  # (or jitterbug_vk directly, such as jb-bench), in the environment of the
  # other Vulkan variants, failing on a validation error, on no context made
  # on Vulkan, or on primitives Vulkan left undrawn. Defined in all
  # JB_VK_TEST_SUITE modes so examples/ and tools/jb-bench can register
  # their Vulkan tests where applicable.
  set_property(GLOBAL PROPERTY JB_VK_TEST_ENV "${_jb_vk_run_env}")
  set_property(GLOBAL PROPERTY JB_VK_TEST_ENV_MOD "${_jb_vk_env_mod}")
  function(jb_vk_force_tests)
    get_property(_env GLOBAL PROPERTY JB_VK_TEST_ENV)
    get_property(_mod GLOBAL PROPERTY JB_VK_TEST_ENV_MOD)
    set_tests_properties(${ARGN} PROPERTIES LABELS "phase5;phase6;vk" ENVIRONMENT "${_env}"
      FAIL_REGULAR_EXPRESSION
      "Vulkan validation error;jb_vk_force: no context on Vulkan;jb_vk_force: [0-9]+ primitives? not drawn on Vulkan")
    if(_mod)
      set_tests_properties(${ARGN} PROPERTIES ENVIRONMENT_MODIFICATION "${_mod}")
    endif()
  endfunction()
  # jb_vk_cpu_tests(CPU TEST...): Vulkan tests, their environment already
  # set, run with lavapipe's LLVM making its code for the x86 CPU that
  # LLVM calls CPU rather than for this one (lavapipe_cpu.c, LD_PRELOADed),
  # with llvmpipe's shader cache off; skipped (status 77) where this CPU
  # cannot run that code, and failing if LLVM never took the name. Only on
  # lavapipe on x86-64 Linux in the FULL scope, and not in sanitized
  # builds (whose runtime must come first among the libraries a program
  # loads); elsewhere the function is not defined, and examples/ test for
  # it. The CPU these tests take is sapphirerapids, for which lavapipe
  # (Mesa 26.3, LLVM 21) miscompiled draw.comp's 1x depth pipeline
  # (draw.comp, DEPTH_SHARE): hosted CI drew wrong frames on the runners
  # with such CPUs alone.
  if(_jb_vk_on STREQUAL "lavapipe" AND JB_VK_TEST_SUITE STREQUAL "FULL"
      AND CMAKE_SYSTEM_NAME STREQUAL "Linux"
      AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" AND NOT JB_SANITIZE)
    add_library(jb_lavapipe_cpu MODULE lavapipe_cpu.c)
    target_link_libraries(jb_lavapipe_cpu PRIVATE jb_build_flags)
    set_target_properties(jb_lavapipe_cpu PROPERTIES
      C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF
      PREFIX "lib" SUFFIX ".so" LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
    set_property(GLOBAL PROPERTY JB_VK_CPU_MODULE
      "${CMAKE_CURRENT_BINARY_DIR}/libjb_lavapipe_cpu.so")
    function(jb_vk_cpu_tests _cpu)
      get_property(_lib GLOBAL PROPERTY JB_VK_CPU_MODULE)
      foreach(_t ${ARGN})
        get_test_property(${_t} ENVIRONMENT _env)
        get_test_property(${_t} FAIL_REGULAR_EXPRESSION _fail)
        if(NOT _env)
          set(_env "")
        endif()
        if(NOT _fail)
          set(_fail "")
        endif()
        list(APPEND _env "LD_PRELOAD=${_lib}" "JB_LAVAPIPE_CPU=${_cpu}"
          "MESA_SHADER_CACHE_DISABLE=true")
        list(APPEND _fail "jb_lavapipe_cpu: LLVM never asked")
        set_tests_properties(${_t} PROPERTIES ENVIRONMENT "${_env}"
          FAIL_REGULAR_EXPRESSION "${_fail}" SKIP_RETURN_CODE 77)
      endforeach()
    endfunction()
  endif()
endif()
# The programs of the public API's tests forced onto Vulkan (jb_vk_force):
# the stored-hash scenes and the self-checking API tests, registered below
# in the FULL scope, and built with JB_VK_TEST_PROGRAMS for another
# machine's drivers (the Windows package, tools/windows).
if(TARGET jb_vk_force
    AND ((_jb_vk_tests AND JB_VK_TEST_SUITE STREQUAL "FULL") OR JB_VK_TEST_PROGRAMS))
  # jb_vk_force_program(NAME SOURCE [LIBRARY...]): the libraries before
  # jb_vk_force, whose wrapped jb_create they call.
  function(jb_vk_force_program _name _source)
    add_executable(${_name} ${_source})
    target_link_libraries(${_name} PRIVATE ${ARGN} jb_vk_force jb_build_flags)
    set_target_properties(${_name} PROPERTIES
      C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  endfunction()
  foreach(_scene friendly_scene sprite_scene draw3d_scene)
    jb_vk_force_program(test_${_scene}_vk ${_scene}.c)
  endforeach()
  jb_vk_force_program(test_api_golden_vk api_golden.c jb_trace)
  jb_vk_force_program(test_console_scene_vk console_scene/main.c console_scene)
  jb_vk_force_program(test_api_frame_alpha_vk api_frame_alpha.c)
  jb_vk_force_program(test_frame_rows_vk frame_rows.c)
  foreach(_api api_depth api_projection api_debug api_stats api_inflight)
    jb_vk_force_program(test_${_api}_vk ${_api}.c)
  endforeach()
  jb_vk_force_program(test_api_png_vk api_png.c jb_stb)
  if(UNIX AND NOT APPLE)
    target_link_libraries(test_api_projection_vk PRIVATE m)
  endif()
endif()
if(JB_HAVE_VULKAN AND _jb_vk_tests AND NOT JB_VK_TEST_SUITE STREQUAL "SHARED")
  set(_jb_vk_variants "")
  set(_jb_vk_lp256 "")
  set(_jb_vk_spr "")
  set(_jb_vk_phase5_api "")
  set(_jb_vk_force_guard "")
  set(_jb_vk_phantom "")
  if(JB_VK_TEST_SUITE STREQUAL "HOST")
    # HOST scope (gcc, O0): SPIR-V and lavapipe are identical to clang, so
    # run two representative parity tests (1x/scaled seeds and 3x depth)
    # alongside vk_backend, vk_entry, api_backend_* and the example/bench
    # Vulkan checks.
    add_test(NAME parity_seed_vk COMMAND test_parity seed ${_jb_seed_traces})
    add_test(NAME parity_depth_3x_vk
      COMMAND test_parity --scale 3 --threads 3 fuzz 3001 3004 300
        phase4,checkpoint,stale,rescale,depth,precise,preload)
    set_tests_properties(parity_seed_vk PROPERTIES LABELS "backend;parity;phase6;vk")
    set_tests_properties(parity_depth_3x_vk PROPERTIES LABELS "backend;parity;vk")
    set(_jb_vk_variants parity_seed_vk parity_depth_3x_vk)
  else()
    # FULL scope: every Vulkan feature, scale route, depth path, sync mode
    # and API scene without duplicating earlier phase subsets subsumed by
    # later phases or repeating all seven scales (vk_wide tests div_n
    # exhaustively across scales 1..8).
    # 1x full-feature fuzz (all + alpha) and dense 1x texture/CLUT fuzz,
    # plus all conformance lists at 1x on 1 and 4 threads.
    add_test(NAME parity_fuzz_phase5_vk COMMAND test_parity fuzz 1 16 300 all,alpha)
    add_test(NAME parity_fuzz_tex_vk COMMAND test_parity fuzz 1 8 300 phase3,tex,cache)
    add_test(NAME parity_jbc_vk COMMAND test_parity --passes 8 jbc ${JB_CONFORMANCE_LISTS})
    set(_jb_vk_1x parity_fuzz_phase5_vk parity_fuzz_tex_vk parity_jbc_vk)
    if(JB_THREADS)
      add_test(NAME parity_fuzz_phase5_4t_vk
        COMMAND test_parity --threads 4 --require-threads 4 fuzz 17 32 300 all,alpha)
      add_test(NAME parity_jbc_4t_vk
        COMMAND test_parity --passes 8 --threads 4 --require-threads 4 jbc ${JB_CONFORMANCE_LISTS})
      list(APPEND _jb_vk_1x parity_fuzz_phase5_4t_vk parity_jbc_4t_vk)
    endif()
    set_tests_properties(parity_fuzz_phase5_vk PROPERTIES LABELS "backend;parity;phase2;phase3;phase4;phase5;vk")
    if(JB_THREADS)
      set_tests_properties(parity_fuzz_phase5_4t_vk PROPERTIES LABELS "backend;parity;phase2;phase3;phase4;phase5;vk")
      set_tests_properties(parity_jbc_4t_vk PROPERTIES LABELS "backend;parity;phase4;vk")
    endif()
    set_tests_properties(parity_fuzz_tex_vk parity_jbc_vk PROPERTIES LABELS "backend;parity;phase4;vk")
    list(APPEND _jb_vk_variants ${_jb_vk_1x})

    # Scaled VRAM (stale tiles + alpha, queued where threads exist);
    # exact/other scales are covered by parity_fuzz_mixed below.
    if(JB_THREADS)
      add_test(NAME parity_fuzz_vram_3x_stale_4t_vk
        COMMAND test_parity --scale 3 --exact-1x 0 --threads 4 --require-threads 4
          fuzz 1 4 300 vram,alpha)
      set(_jb_vk_vram parity_fuzz_vram_3x_stale_4t_vk)
    else()
      add_test(NAME parity_fuzz_vram_3x_stale_vk
        COMMAND test_parity --scale 3 --exact-1x 0 fuzz 1 4 300 vram,alpha)
      set(_jb_vk_vram parity_fuzz_vram_3x_stale_vk)
    endif()
    set_tests_properties(${_jb_vk_vram} PROPERTIES LABELS "backend;parity;phase6;vk")
    list(APPEND _jb_vk_variants ${_jb_vk_vram})

    # Scaled drawing: representative scales 2x (even), 3x (non-power-of-two),
    # 8x (maximum), plus 3x queued (4t) and 3x integer-only (narrow route).
    set(_jb_vk_draw_features tri,line,rect,tex,cache,config,mask,precise,preload)
    set(_jb_vk_phase6_draw "")
    foreach(_spec "2;8" "3;8" "8;4")
      list(GET _spec 0 _n)
      list(GET _spec 1 _last)
      add_test(NAME parity_fuzz_draw_${_n}x_vk
        COMMAND test_parity --scale ${_n} fuzz 1 ${_last} 300 ${_jb_vk_draw_features})
      list(APPEND _jb_vk_phase6_draw parity_fuzz_draw_${_n}x_vk)
    endforeach()
    if(JB_THREADS)
      add_test(NAME parity_fuzz_draw_3x_4t_vk
        COMMAND test_parity --scale 3 --threads 4 --require-threads 4
          fuzz 9 16 300 ${_jb_vk_draw_features})
      list(APPEND _jb_vk_phase6_draw parity_fuzz_draw_3x_4t_vk)
    endif()
    add_test(NAME parity_fuzz_draw_3x_int_vk
      COMMAND test_parity --scale 3 fuzz 2001 2004 300
        tri,line,rect,tex,cache,config,mask,preload)
    list(APPEND _jb_vk_phase6_draw parity_fuzz_draw_3x_int_vk)

    # Scaled mixed (all features + stale + rescale): 2x, 3x, 8x with
    # exact_1x on and off, plus 3x stale queued (4t).
    set(_jb_vk_seed 1001)
    foreach(_spec "2;4" "3;4" "8;2")
      list(GET _spec 0 _n)
      list(GET _spec 1 _seeds)
      foreach(_exact 1 0)
        set(_name parity_fuzz_mixed_${_n}x)
        if(_exact EQUAL 0)
          string(APPEND _name _stale)
        endif()
        math(EXPR _last "${_jb_vk_seed} + ${_seeds} - 1")
        add_test(NAME ${_name}_vk
          COMMAND test_parity --scale ${_n} --exact-1x ${_exact}
            fuzz ${_jb_vk_seed} ${_last} 300 all,vram,precise,preload,alpha)
        list(APPEND _jb_vk_phase6_draw ${_name}_vk)
        math(EXPR _jb_vk_seed "${_last} + 1")
      endforeach()
    endforeach()
    if(JB_THREADS)
      add_test(NAME parity_fuzz_mixed_3x_stale_4t_vk
        COMMAND test_parity --scale 3 --exact-1x 0 --threads 4 --require-threads 4
          fuzz 1051 1054 300 all,vram,precise,preload,alpha)
      list(APPEND _jb_vk_phase6_draw parity_fuzz_mixed_3x_stale_4t_vk)
    endif()

    # Vulkan narrow-vs-wide triangle routing at 2x, 3x and 8x (precise and
    # integer vertices).
    set(_jb_vk_seed 2011)
    foreach(_n 2 3 8)
      math(EXPR _last "${_jb_vk_seed} + 1")
      add_test(NAME parity_vk_wide_${_n}x
        COMMAND test_parity --reference vk-wide --scale ${_n} fuzz ${_jb_vk_seed} ${_last} 300
          tri,tex,cache,config,mask,precise,preload)
      add_test(NAME parity_vk_wide_${_n}x_int
        COMMAND test_parity --reference vk-wide --scale ${_n} fuzz ${_jb_vk_seed} ${_last} 300
          tri,tex,cache,config,mask,preload)
      list(APPEND _jb_vk_phase6_draw parity_vk_wide_${_n}x parity_vk_wide_${_n}x_int)
      math(EXPR _jb_vk_seed "${_last} + 1")
    endforeach()

    # Lavapipe 8-wide vector line miscompile guard (x86-64).
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
      add_test(NAME parity_lines_lp256_vk COMMAND test_parity fuzz 1 8 300 line)
      add_test(NAME parity_lines_3x_lp256_vk
        COMMAND test_parity --scale 3 fuzz 1 4 300 line,precise,preload)
      add_test(NAME parity_seed_lines_lp256_vk
        COMMAND test_parity --alone seed ${PROJECT_SOURCE_DIR}/tests/seed/07-lines.jbt)
      set(_jb_vk_lp256 parity_lines_lp256_vk parity_lines_3x_lp256_vk parity_seed_lines_lp256_vk)
      list(APPEND _jb_vk_phase6_draw ${_jb_vk_lp256})
    endif()
    set_tests_properties(${_jb_vk_phase6_draw} PROPERTIES LABELS "backend;parity;phase6;vk")
    list(APPEND _jb_vk_variants ${_jb_vk_phase6_draw})

    # Depth export parity at 1x, 2x, 3x and 8x (plus 1x and 3x on 4 threads).
    set(_jb_vk_depth "")
    set(_jb_vk_seed 3001)
    foreach(_spec "1;4" "2;4" "3;4" "8;2")
      list(GET _spec 0 _n)
      list(GET _spec 1 _seeds)
      if(_n EQUAL 1)
        set(_features all,depth,rescale)
      else()
        set(_features phase4,checkpoint,stale,rescale,depth,precise,preload)
      endif()
      math(EXPR _last "${_jb_vk_seed} + ${_seeds} - 1")
      add_test(NAME parity_depth_${_n}x_vk
        COMMAND test_parity --scale ${_n} fuzz ${_jb_vk_seed} ${_last} 300 ${_features})
      list(APPEND _jb_vk_depth parity_depth_${_n}x_vk)
      math(EXPR _jb_vk_seed "${_last} + 1")
      if(JB_THREADS AND (_n EQUAL 1 OR _n EQUAL 3))
        math(EXPR _last "${_jb_vk_seed} + ${_seeds} - 1")
        add_test(NAME parity_depth_${_n}x_4t_vk
          COMMAND test_parity --scale ${_n} --threads 4 --require-threads 4
            fuzz ${_jb_vk_seed} ${_last} 300 ${_features})
        list(APPEND _jb_vk_depth parity_depth_${_n}x_4t_vk)
        math(EXPR _jb_vk_seed "${_last} + 1")
      endif()
    endforeach()
    # Workgroup pixel storage (vk-px-shared) and unshared depth plane
    # (vk-no-depth-share) at 1x and 3x.
    add_test(NAME parity_px_shared_1x_vk
      COMMAND test_parity --backend vk-px-shared fuzz 3101 3104 300 all,depth,rescale)
    add_test(NAME parity_px_shared_3x_vk
      COMMAND test_parity --backend vk-px-shared --scale 3 fuzz 3109 3112 300
        phase4,checkpoint,stale,rescale,depth,precise,preload)
    add_test(NAME parity_no_depth_share_1x_vk
      COMMAND test_parity --backend vk-no-depth-share fuzz 3001 3004 300 all,depth,rescale)
    add_test(NAME parity_no_depth_share_3x_vk
      COMMAND test_parity --backend vk-no-depth-share --scale 3 fuzz 3117 3120 300
        phase4,checkpoint,stale,rescale,depth,precise,preload)
    list(APPEND _jb_vk_depth parity_px_shared_1x_vk parity_px_shared_3x_vk
      parity_no_depth_share_1x_vk parity_no_depth_share_3x_vk)
    # Lines alone with depth export, semi-transparent and mask checked
    # among them, in the scaled pass (and at 1x, the scale changed), also
    # in workgroup memory as on a GPU: Intel's Windows driver for the UHD
    # Graphics 630 drew every one of these scaled streams wrongly before
    # rect_line.glsl's line_put and scaled.glsl's hline_put checked the mask
    # once (docs/determinism.md).
    add_test(NAME parity_depth_lines_2x_vk
      COMMAND test_parity --scale 2 fuzz 3201 3212 100 line,mask,depth,precise,preload)
    add_test(NAME parity_depth_lines_px_shared_3x_vk
      COMMAND test_parity --backend vk-px-shared --scale 3 fuzz 3213 3224 100
        line,mask,depth,precise,preload)
    add_test(NAME parity_depth_lines_px_shared_1x_vk
      COMMAND test_parity --backend vk-px-shared fuzz 3225 3236 100 line,mask,depth,rescale)
    list(APPEND _jb_vk_depth parity_depth_lines_2x_vk parity_depth_lines_px_shared_3x_vk
      parity_depth_lines_px_shared_1x_vk)
    # Perspective-correct triangles in the 1x depth pipeline (precise
    # vertices make a stream's textured triangles perspective-correct,
    # which the 1x runs above leave out); and the same with lavapipe's code
    # made for Sapphire Rapids (jb_vk_cpu_tests, below), which seeds 3141,
    # 3144 and 3147 drew wrongly before draw.comp's DEPTH_SHARE.
    add_test(NAME parity_depth_persp_1x_vk
      COMMAND test_parity --scale 1 --threads 4 fuzz 3141 3148 300 all,depth,precise)
    list(APPEND _jb_vk_depth parity_depth_persp_1x_vk)
    if(COMMAND jb_vk_cpu_tests)
      add_test(NAME parity_depth_persp_1x_spr_vk
        COMMAND test_parity --scale 1 --threads 4 fuzz 3141 3148 300 all,depth,precise)
      list(APPEND _jb_vk_depth parity_depth_persp_1x_spr_vk)
      set(_jb_vk_spr parity_depth_persp_1x_spr_vk)
    endif()
    set_tests_properties(${_jb_vk_depth} PROPERTIES LABELS "backend;parity;vk")
    list(APPEND _jb_vk_variants ${_jb_vk_depth})

    # Backend-selection tests and full seed sequences on Vulkan (individual
    # seed_NN_vk runs are covered by seed_sequence_vk and parity_seed_vk).
    set(_jb_vk_phase6 "")
    add_test(NAME checkpoint_vk COMMAND test_checkpoint)
    add_test(NAME clut_cache_vk COMMAND test_clut_cache)
    add_test(NAME gpu_smoke_vk COMMAND test_gpu_smoke)
    add_test(NAME gpu_smoke_stub_vk COMMAND test_gpu_smoke_stub)
    add_test(NAME seed_fixes_vk COMMAND test_seed_fixes)
    add_test(NAME seed_rtt_vk COMMAND test_seed_rtt)
    list(APPEND _jb_vk_phase6 checkpoint_vk clut_cache_vk gpu_smoke_vk gpu_smoke_stub_vk
      seed_fixes_vk seed_rtt_vk)
    foreach(_threads ${_jb_forced_threads})
      add_test(NAME seed_sequence_${_threads}t_vk
        COMMAND test_seed_replay --threads ${_threads} --sequence ${_jb_seed_traces}
        WORKING_DIRECTORY ${_jb_seed_out})
      list(APPEND _jb_vk_phase6 seed_sequence_${_threads}t_vk)
    endforeach()
    if(JB_THREADS)
      add_test(NAME seed_sequence_vk COMMAND test_seed_replay --sequence ${_jb_seed_traces}
        WORKING_DIRECTORY ${_jb_seed_out})
      add_test(NAME seed_multi_vk COMMAND test_seed_multi ${PROJECT_SOURCE_DIR}/tests/seed)
      list(APPEND _jb_vk_phase6 seed_sequence_vk seed_multi_vk)
      foreach(_scale 3 4 8)
        add_test(NAME seed_scale${_scale}_vk
          COMMAND test_seed_replay --scale ${_scale} ${_jb_seed_scaled} --sequence ${_jb_seed_traces}
          WORKING_DIRECTORY ${_jb_seed_out})
        list(APPEND _jb_vk_phase6 seed_scale${_scale}_vk)
      endforeach()
    else()
      foreach(_scale 3 4 8)
        add_test(NAME seed_scale${_scale}_1t_vk
          COMMAND test_seed_replay --threads 1 --scale ${_scale} ${_jb_seed_scaled}
            --sequence ${_jb_seed_traces}
          WORKING_DIRECTORY ${_jb_seed_out})
        list(APPEND _jb_vk_phase6 seed_scale${_scale}_1t_vk)
      endforeach()
    endif()
    set_tests_properties(${_jb_vk_phase6} PROPERTIES LABELS "backend;phase6;vk")
    add_test(NAME parity_seed_vk COMMAND test_parity seed ${_jb_seed_traces})
    add_test(NAME parity_seed_scale3_vk COMMAND test_parity --scale 3 seed ${_jb_seed_traces})
    add_test(NAME parity_fuzz_all_3x_vk
      COMMAND test_parity --scale 3 --threads 3 --exact-1x 0 fuzz 1 10 200 all)
    add_test(NAME parity_jbc_2x_vk
      COMMAND test_parity --passes 8 --scale 2 --threads 4 jbc ${JB_CONFORMANCE_LISTS})
    set(_jb_vk_phase6_seed parity_seed_vk parity_seed_scale3_vk parity_fuzz_all_3x_vk
      parity_jbc_2x_vk)
    set_tests_properties(${_jb_vk_phase6_seed} PROPERTIES LABELS "backend;parity;phase6;vk")
    list(APPEND _jb_vk_variants ${_jb_vk_phase6} ${_jb_vk_phase6_seed})

    # Public API stored-hash scenes and self-checking API tests forced onto
    # Vulkan via jb_vk_force (their programs built above).
    if(TARGET test_api_png_vk)
      set(_jb_vk_api)
      foreach(_scene friendly_scene sprite_scene draw3d_scene)
        add_test(NAME ${_scene}_vk
          COMMAND test_${_scene}_vk ${CMAKE_CURRENT_SOURCE_DIR}/${_scene}.txt)
        list(APPEND _jb_vk_api ${_scene}_vk)
      endforeach()
      add_test(NAME api_golden_vk COMMAND test_api_golden_vk ${_jb_seed_traces})
      add_test(NAME api_golden_scale3_vk COMMAND test_api_golden_vk --scale 3 ${_jb_seed_traces})
      add_test(NAME console_scene_vk
        COMMAND test_console_scene_vk --threads 1
          --expect ${CMAKE_CURRENT_SOURCE_DIR}/console_scene/expected.txt)
      list(APPEND _jb_vk_api api_golden_vk api_golden_scale3_vk console_scene_vk)
      add_test(NAME api_frame_alpha_vk COMMAND test_api_frame_alpha_vk)
      add_test(NAME frame_rows_vk COMMAND test_frame_rows_vk)
      list(APPEND _jb_vk_api api_frame_alpha_vk frame_rows_vk)
      foreach(_api api_depth api_projection api_debug api_stats api_inflight api_png)
        add_test(NAME ${_api}_vk COMMAND test_${_api}_vk --short)
        list(APPEND _jb_vk_api ${_api}_vk)
      endforeach()
      # api_png and api_png_vk write the same files (api_png_*.png, in
      # the tests' directory): never at once.
      set_tests_properties(api_png api_png_vk PROPERTIES RESOURCE_LOCK api_png_files)
      if(JB_THREADS)
        add_test(NAME console_scene_4t_vk
          COMMAND test_console_scene_vk --threads 4
            --expect ${CMAKE_CURRENT_SOURCE_DIR}/console_scene/expected.txt)
        list(APPEND _jb_vk_api console_scene_4t_vk)
      endif()
      list(APPEND _jb_vk_phase5_api ${_jb_vk_api})
    endif()
    if(TARGET jb_vk_force)
      add_executable(test_vk_force_undrawn vk_force_undrawn.c)
      target_link_libraries(test_vk_force_undrawn PRIVATE jb_vk_force jb_build_flags)
      set_target_properties(test_vk_force_undrawn PROPERTIES
        C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
      jb_expect_status(vk_force_undrawn 1 "jb_vk_force: 1 primitive not drawn on Vulkan"
        NOT "Vulkan validation error" COMMAND test_vk_force_undrawn)
      jb_expect_status(vk_force_undrawn_teardown 1 "jb_vk_force: 1 primitive not drawn on Vulkan"
        NOT "Vulkan validation error" COMMAND test_vk_force_undrawn --teardown)
      set(_jb_vk_force_guard vk_force_undrawn vk_force_undrawn_teardown)
    endif()

    jb_expect_status(parity_vk_phantom_undrawn 1
      "vk-phantom-undrawn \\(the candidate\\) did not draw [0-9]+ primitives? it does not support yet"
      NOT "Vulkan validation error|LOCALISED"
      COMMAND test_parity --backend vk-phantom-undrawn --scale 2 fuzz 1 1 100 rect)
    jb_expect_status(parity_vk_phantom_undrawn_reference 1
      "vk-phantom-undrawn \\(the reference\\) did not draw [0-9]+ primitives? it does not support yet"
      NOT "Vulkan validation error|LOCALISED"
      COMMAND test_parity --reference vk-phantom-undrawn --backend soft --scale 2
        fuzz 1 1 100 rect)
    set_tests_properties(parity_vk_phantom_undrawn parity_vk_phantom_undrawn_reference PROPERTIES
      LABELS "parity;vk")
    set(_jb_vk_phantom parity_vk_phantom_undrawn parity_vk_phantom_undrawn_reference)
  endif()

  if(_jb_vk_variants OR _jb_vk_phantom)
    set_tests_properties(${_jb_vk_variants} ${_jb_vk_phantom}
      PROPERTIES ENVIRONMENT "${_jb_vk_run_env}")
    if(_jb_vk_env_mod)
      set_tests_properties(${_jb_vk_variants} ${_jb_vk_phantom}
        PROPERTIES ENVIRONMENT_MODIFICATION "${_jb_vk_env_mod}")
    endif()
  endif()
  if(_jb_vk_variants)
    set_tests_properties(${_jb_vk_variants} PROPERTIES
      FAIL_REGULAR_EXPRESSION "Vulkan validation error")
  endif()
  if(_jb_vk_lp256)
    set_tests_properties(${_jb_vk_lp256} PROPERTIES
      ENVIRONMENT "${_jb_vk_run_env};LP_NATIVE_VECTOR_WIDTH=256")
  endif()
  if(_jb_vk_spr)
    jb_vk_cpu_tests(sapphirerapids ${_jb_vk_spr})
  endif()
  if(_jb_vk_phase5_api)
    jb_vk_force_tests(${_jb_vk_phase5_api})
  endif()
  if(_jb_vk_force_guard)
    get_property(_env GLOBAL PROPERTY JB_VK_TEST_ENV)
    set_tests_properties(${_jb_vk_force_guard} PROPERTIES LABELS "phase6;vk"
      ENVIRONMENT "${_env};JB_VK_FORCE_PHANTOM=1")
    if(_jb_vk_env_mod)
      set_tests_properties(${_jb_vk_force_guard} PROPERTIES
        ENVIRONMENT_MODIFICATION "${_jb_vk_env_mod}")
    endif()
  endif()
endif()
# ---- end of the tests on Vulkan -----------------------------------------------

# ---- Tests that run on any backend -------------------------------------------
# Labelled "backend" (backend_select.h says how a run picks the backend).
set_tests_properties(${_jb_backend_tests} PROPERTIES LABELS backend)

# The longest tests start first (CTest's COST, in seconds alone on a
# desktop), so that a parallel run does not end waiting for one of them.
foreach(_t_cost vk_backend_1:40 vk_backend_2:40 parity_jbc_2x_vk:30 determinism_threads:30
    seed_measure:22 demo_inflight_vk:20 demo_4t_vk:20 demo_vk:20 geom_parallel:16 parity_fuzz_vram_3x:14 seed_scale8:14
    api_projection:10)
  string(REPLACE ":" ";" _t_cost "${_t_cost}")
  list(GET _t_cost 0 _t)
  list(GET _t_cost 1 _cost)
  if(TEST ${_t})
    set_tests_properties(${_t} PROPERTIES COST ${_cost})
  endif()
endforeach()
