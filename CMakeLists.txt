cmake_minimum_required(VERSION 3.24)

# The version lives in the public header.
file(STRINGS include/jitterbug.h _jb_version_lines REGEX "^#define JB_VERSION_(MAJOR|MINOR|PATCH) ")
foreach(_part MAJOR MINOR PATCH)
  if(NOT _jb_version_lines MATCHES "JB_VERSION_${_part} ([0-9]+)")
    message(FATAL_ERROR "JB_VERSION_${_part} not found in include/jitterbug.h")
  endif()
  set(_jb_${_part} "${CMAKE_MATCH_1}")
endforeach()

project(jitterbug VERSION "${_jb_MAJOR}.${_jb_MINOR}.${_jb_PATCH}" LANGUAGES C)

set(JB_VULKAN "AUTO" CACHE STRING "Build the Vulkan backend: AUTO, ON or OFF")
set_property(CACHE JB_VULKAN PROPERTY STRINGS AUTO ON OFF)
option(JB_TOOLS "Build the tools (jb-bench, jb-tex, jb-mesh, jb-view; the last three also with JB_TESTS)" OFF)
option(JB_EXAMPLES "Build the examples" OFF)
option(JB_TESTS "Build the tests" ${PROJECT_IS_TOP_LEVEL})
option(JB_DETERMINISM_SHORT
  "Run determinism_threads at 1 and 4 threads and fewer repeats (docs/testing.md)" OFF)
option(JB_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(JB_WERROR "Treat warnings as errors" OFF)
option(JB_THREADS "Rasterise on worker threads; OFF builds without a thread library" ON)
# Off when jitterbug is a subproject (add_subdirectory, FetchContent): the
# parent decides what it installs.
option(JB_INSTALL "Install the library, its header, CMake package and pkg-config file (and the tools with JB_TOOLS)"
  ${PROJECT_IS_TOP_LEVEL})
set(JB_LAVAPIPE_ICD "$ENV{JB_LAVAPIPE_ICD}" CACHE FILEPATH
  "Mesa's software Vulkan driver (lvp_icd.*.json), for Vulkan tests without a GPU")
# The Vulkan loader jitterbug_vk opens when the platform's names
# (libvulkan.so.1 ...) find none: a path, for an install whose loader is on
# no library path (the flake's packages set it to their vulkan-loader's).
# JB_VULKAN_LOADER at run time still overrides it.
set(JB_VULKAN_LOADER_DEFAULT "" CACHE STRING
  "The Vulkan loader the Vulkan backend opens when the platform's names find none")
set(JB_VK_LAYER_PATH "$ENV{JB_VK_LAYER_PATH}" CACHE PATH
  "Khronos' validation layer (the directory of VkLayer_khronos_validation.json), for the Vulkan tests")
option(JB_VK_TEST_PROGRAMS
  "Build the Vulkan test programs without JB_LAVAPIPE_ICD, to run on another machine's drivers (not registered as tests)"
  OFF)

# The web build is single-threaded by default: threads in a browser need
# SharedArrayBuffer, which a page has only when it is served cross-origin
# isolated (COOP and COEP headers; docs/design.md, "Design choices for
# 0.1"). JB_WASM_THREADS=ON builds with threads instead (-pthread, the
# worker pool of src/soft/workers.c on Web Workers), for pages that are
# isolated: JB_THREADS follows it under emscripten.
option(JB_WASM_THREADS
  "Build the WebAssembly targets with threads (-pthread; needs a cross-origin isolated page); emscripten only"
  OFF)
if(EMSCRIPTEN)
  if(JB_WASM_THREADS AND NOT JB_THREADS)
    message(STATUS "JB_THREADS forced ON: JB_WASM_THREADS builds the emscripten build with threads")
    set(JB_THREADS ON CACHE BOOL "Rasterise on worker threads; OFF builds without a thread library" FORCE)
  elseif(NOT JB_WASM_THREADS AND JB_THREADS)
    message(STATUS "JB_THREADS forced OFF: the emscripten build is single-threaded (JB_WASM_THREADS=OFF)")
    set(JB_THREADS OFF CACHE BOOL "Rasterise on worker threads; OFF builds without a thread library" FORCE)
  endif()
  message(STATUS "WebAssembly threads: ${JB_WASM_THREADS}")
endif()
# Threads under emscripten: every object, third_party/ ones included, is
# compiled for shared memory (-pthread: atomics and bulk memory), and every
# program links with it. A program's threads run on Web Workers, which it
# makes before it starts (PTHREAD_POOL_SIZE): a browser starts a new Worker
# only once the page's thread is back in its event loop, so a thread
# started by a call from the page, which the call then waits for, would
# never start on a Worker made then. Workers are made only beforehand, and
# a thread beyond them fails to start (EAGAIN, PTHREAD_POOL_SIZE_STRICT=2),
# which the software backend logs and draws on with the threads it has
# (jb_set_threads). Node starts a Worker at once, so there emscripten makes
# more as they are needed.
#   JB_WASM_NODE_POOL: the pool of the programs run under Node (the tests,
#   the headless examples, jb-bench): 16 Workers, more than the 16
#   threads the tests ask of one context at most (determinism_threads,
#   api_threads) need beside the caller; any more at once (seed_multi's
#   own two threads beside its contexts') are made as needed. Making them
#   adds about 0.1 s to a program's start.
#   JB_WASM_PAGE_THREADS: a page's module (examples/*/web). Its pool is the
#   size the page gives its factory as Module.jbPoolSize
#   (createDemo({jbPoolSize: 7}): the most threads it will ask for, less
#   its own thread, which is the first of them); none without it.
# Memory still grows with threads. Emscripten warns that this slows the
# JavaScript that reads the module's memory, but that is only the page's
# one look at each frame here: the demo's frame times at 3x under Node
# were the same with a fixed 256 MB, at 1 and at 8 threads.
set(JB_WASM_NODE_POOL "")
set(JB_WASM_PAGE_THREADS "")
if(EMSCRIPTEN AND JB_WASM_THREADS)
  add_compile_options(-pthread)
  add_link_options(-pthread -sPTHREAD_POOL_SIZE_STRICT=2 -Wno-pthreads-mem-growth)
  set(JB_WASM_NODE_POOL -sPTHREAD_POOL_SIZE=16)
  set(JB_WASM_PAGE_THREADS -sPTHREAD_POOL_SIZE=Module.jbPoolSize)
endif()
# Fixed-width WebAssembly SIMD (-msimd128) under emscripten; ignored
# elsewhere. OFF builds a module for engines without it, with the same
# pixels (the scalar code is the fallback of every vector path).
option(JB_WASM_SIMD "Build the WebAssembly targets with SIMD (-msimd128); emscripten only" ON)
if(EMSCRIPTEN)
  message(STATUS "WebAssembly SIMD: ${JB_WASM_SIMD}")
endif()

if(PROJECT_IS_TOP_LEVEL AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

include(GNUInstallDirs)
# Paths by their names alone, never resolving "..": through a symlink
# "a/link/../lib" is something other than "a/lib". jb_clean_path drops
# only what cannot change where a path leads: empty and "." elements (a
# doubled or trailing "/", "./lib"). jb_join_path appends sub to a
# directory, giving sub alone for ".". jb_under_prefix says whether
# absolute directory <path> is under <prefix>, and is false for any ".."
# in either.
function(jb_clean_path out path)
  set(_root "")
  if(path MATCHES "^//[^/]")
    set(_root "//")
  elseif(path MATCHES "^/")
    set(_root "/")
  endif()
  string(REPLACE "/" ";" _parts "${path}")
  set(_kept)
  foreach(_part IN LISTS _parts)
    if(NOT _part STREQUAL "" AND NOT _part STREQUAL ".")
      list(APPEND _kept "${_part}")
    endif()
  endforeach()
  list(JOIN _kept "/" _clean)
  set(_clean "${_root}${_clean}")
  if(_clean STREQUAL "")
    set(_clean .)
  endif()
  set(${out} "${_clean}" PARENT_SCOPE)
endfunction()
function(jb_join_path out dir sub)
  jb_clean_path(_dir "${dir}")
  if(_dir STREQUAL ".")
    set(${out} "${sub}" PARENT_SCOPE)
  elseif(_dir MATCHES "/$")
    set(${out} "${_dir}${sub}" PARENT_SCOPE)
  else()
    set(${out} "${_dir}/${sub}" PARENT_SCOPE)
  endif()
endfunction()
function(jb_under_prefix out prefix path)
  jb_clean_path(_prefix "${prefix}")
  jb_clean_path(_path "${path}")
  if(NOT IS_ABSOLUTE "${_prefix}" OR NOT IS_ABSOLUTE "${_path}"
      OR "/${_prefix}/" MATCHES "/\\.\\./" OR "/${_path}/" MATCHES "/\\.\\./")
    set(${out} OFF PARENT_SCOPE)
    return()
  endif()
  cmake_path(IS_PREFIX _prefix "${_path}" _under)
  set(${out} ${_under} PARENT_SCOPE)
endfunction()

# The install directories (_jb_install_<DIR>), relative to the prefix
# where they can be, so that a moved prefix (or cmake --install --prefix)
# keeps the CMake package working. All or nothing: when every directory
# the install uses is relative or (as Nix gives them) absolute under
# CMAKE_INSTALL_PREFIX, the absolute ones are made relative to it;
# otherwise all stay as given (jb_clean_path apart), and the install is
# not relocatable, as the parts given absolute must stay where they were
# put relative to each other (the CMake package, jitterbug.pc and the
# tools' RPATH name them).
set(_jb_install_dirs LIBDIR INCLUDEDIR BINDIR DATADIR)
set(_jb_relocatable ON)
foreach(_jb_dir ${_jb_install_dirs})
  if(IS_ABSOLUTE "${CMAKE_INSTALL_${_jb_dir}}")
    jb_under_prefix(_jb_in_prefix "${CMAKE_INSTALL_PREFIX}" "${CMAKE_INSTALL_${_jb_dir}}")
    if(NOT _jb_in_prefix)
      set(_jb_relocatable OFF)
    endif()
  endif()
endforeach()
jb_clean_path(_jb_clean_prefix "${CMAKE_INSTALL_PREFIX}")
foreach(_jb_dir ${_jb_install_dirs})
  jb_clean_path(_jb_install_${_jb_dir} "${CMAKE_INSTALL_${_jb_dir}}")
  if(_jb_relocatable AND IS_ABSOLUTE "${CMAKE_INSTALL_${_jb_dir}}")
    file(RELATIVE_PATH _jb_rel "${_jb_clean_prefix}" "${_jb_install_${_jb_dir}}")
    jb_clean_path(_jb_install_${_jb_dir} "${_jb_rel}")
  endif()
endforeach()

# Flags for everything we build ourselves (not for third_party/).
add_library(jb_build_flags INTERFACE)
if(MSVC)
  target_compile_options(jb_build_flags INTERFACE
    /W4 $<$<BOOL:${JB_WERROR}>:/WX>
    # Determinism (docs/determinism.md): IEEE 754 float semantics with no
    # contraction into fused multiply-adds (/fp:strict disables contraction
    # on both cl.exe and clang-cl).
    /fp:strict
    /D_CRT_SECURE_NO_WARNINGS
    # C5105: Windows 10 SDK 19041 winbase.h macro under /std:c11.
    # C5287: MSVC 19.44 warns on (int)enum1 == (int)enum2 in _Static_assert.
    /wd5105 /wd5287)
else()
  target_compile_options(jb_build_flags INTERFACE
    -Wall -Wextra -Wpedantic -Wshadow -Wstrict-prototypes -Wmissing-prototypes
    $<$<BOOL:${JB_WERROR}>:-Werror>
    # Determinism (docs/determinism.md, "How the code keeps it"): the float
    # options must give the same result on every compiler, so no
    # contraction into fused multiply-adds.
    # -ffast-math is refused in src/core/assumptions.c.
    -ffp-contract=off)
  # WebAssembly SIMD (JB_WASM_SIMD): the vector instructions every current
  # browser engine has. Integer lanes and no float reassociation, so the
  # results are those of the scalar build.
  if(EMSCRIPTEN AND JB_WASM_SIMD)
    target_compile_options(jb_build_flags INTERFACE -msimd128)
    target_link_options(jb_build_flags INTERFACE -msimd128)
  endif()
  if(JB_SANITIZE)
    # float-cast-overflow is not part of "undefined": a float or double
    # converted to an integer it does not fit is undefined behaviour too,
    # and the float geometry must never do it (src/geom/pipeline.c).
    target_compile_options(jb_build_flags INTERFACE
      -fsanitize=address,undefined,float-cast-overflow -fno-sanitize-recover=all
      -fno-omit-frame-pointer)
    target_link_options(jb_build_flags INTERFACE -fsanitize=address,undefined,float-cast-overflow)
  endif()
endif()

# The internals (docs/design.md, "Architecture"), one object library that the
# library and the tests that need internals link:
#   src/core   the context: GP0 drawing state, command decode, the backend
#              interface (backend.h), allocation (alloc.h)
#   src/raster what every backend shares: the per-primitive set-up records
#              both passes draw from, the wide-integer helpers of the
#              per-pixel work, and the queue policy (when to draw the
#              queue, palette snapshots, stale tiles)
#   src/soft   the software backend: both VRAMs, the primitive queue and
#              workers, the rasterisers, scanout
#   src/geom   the GTE and the precise-vertex table; screen-space clipping
#              (split.c); the GTE helpers' fixed-point maths (fixed.c), the
#              float maths (fmath.c), the friendly scene state (scene.c) and
#              3D pipeline (pipeline.c)
# Their symbols are hidden: a shared library exports only JB_API.
# JB_THREADS=OFF builds the worker pool (src/soft/workers.c) as the calling
# thread alone, with no thread library: a request for more threads is
# clamped to one and logged (include/jitterbug.h, jb_config.threads).
if(JB_THREADS AND NOT WIN32)
  find_package(Threads REQUIRED)
endif()
add_library(jb_internal OBJECT
  src/core/alloc.c
  src/core/context.c
  src/core/gp0.c
  src/core/layout.c
  src/core/placer.c
  src/raster/policy.c
  src/raster/setup.c
  src/soft/raster.c
  src/soft/raster_hires.c
  src/soft/scanout.c
  src/soft/soft.c
  src/soft/transfer.c
  src/soft/visibility.c
  src/soft/vspan.c
  src/soft/workers.c
  src/geom/fixed.c
  src/geom/fmath.c
  src/geom/gte.c
  src/geom/pipeline.c
  src/geom/precise.c
  src/geom/scene.c
  src/geom/split.c)
set_target_properties(jb_internal PROPERTIES
  C_STANDARD 11
  C_STANDARD_REQUIRED ON
  C_EXTENSIONS OFF
  C_VISIBILITY_PRESET hidden
  POSITION_INDEPENDENT_CODE ON)
target_include_directories(jb_internal PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src
  ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(jb_internal PRIVATE jb_build_flags)
# sqrtf (src/geom/fmath.h), the one C library maths function used.
if(UNIX AND NOT APPLE)
  target_link_libraries(jb_internal PUBLIC m)
endif()
if(JB_THREADS)
  if(NOT WIN32)
    target_link_libraries(jb_internal PUBLIC Threads::Threads)
  endif()
else()
  target_compile_definitions(jb_internal PRIVATE JBI_NO_THREADS)
endif()

# The library: the public API (src/api: jb_* in include/jitterbug.h) over
# the internals. BUILD_SHARED_LIBS=ON makes it a shared library that
# exports the JB_API functions and nothing else (tests/exports.cmake).
# JB_API_SOURCES are also built into the tests that need the public API's
# own internals (src/api), which a shared library hides.
set(JB_API_SOURCES
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/create.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/debug.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/display.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/draw2d.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/draw3d.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/files.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/font.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/frame.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/gte.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/gte_helpers.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/inflight.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/jbm.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/jbt.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/png.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/pool.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/prim.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/record.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/scene.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/stats.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/stream.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/texture.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/version.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/api/vram.c
  ${CMAKE_CURRENT_SOURCE_DIR}/src/core/assumptions.c)
add_library(jitterbug ${JB_API_SOURCES} $<TARGET_OBJECTS:jb_internal>)
add_library(jitterbug::jitterbug ALIAS jitterbug)
if(JB_THREADS AND NOT WIN32)
  target_link_libraries(jitterbug PRIVATE Threads::Threads)
endif()
# A WebAssembly library with threads is in shared memory: what links it
# must be compiled and linked with -pthread too, an installed one's users
# included.
if(EMSCRIPTEN AND JB_WASM_THREADS)
  target_compile_options(jitterbug INTERFACE -pthread)
  target_link_options(jitterbug INTERFACE -pthread)
endif()
# libm is the implementation's, not the header's: private, so a shared
# library does not pass it on (a static one does, as link-only).
if(UNIX AND NOT APPLE)
  target_link_libraries(jitterbug PRIVATE m)
endif()
# A Windows DLL's users declare its functions dllimport (JB_API), and all
# of its sources dllexport: jitterbug's by DEFINE_SYMBOL (below), and
# jb_internal's, which define the GTE helpers and the float maths of the
# API (src/geom/fixed.c, fmath.c).
if(WIN32 AND BUILD_SHARED_LIBS)
  target_compile_definitions(jitterbug INTERFACE JB_SHARED)
  target_compile_definitions(jb_internal PRIVATE JB_BUILD_SHARED)
endif()
target_include_directories(jitterbug PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${_jb_install_INCLUDEDIR}>)
target_include_directories(jitterbug PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
# Before 1.0 every minor version may break the ABI, so the soname has
# both (libjitterbug.so.0.MINOR); from 1.0 the major version alone.
if(PROJECT_VERSION_MAJOR EQUAL 0)
  set(_jb_soversion ${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR})
else()
  set(_jb_soversion ${PROJECT_VERSION_MAJOR})
endif()
# A DLL has no soname, and a program's import table names the file, so the
# file has the soversion: jitterbug-1.dll with every compiler (MinGW's
# "lib" left out). Import libraries keep the names without it.
function(jb_dll_name target)
  get_target_property(_type ${target} TYPE)
  if(WIN32 AND _type STREQUAL "SHARED_LIBRARY")
    set_target_properties(${target} PROPERTIES
      PREFIX ""
      RUNTIME_OUTPUT_NAME ${target}-${_jb_soversion})
  endif()
endfunction()
# The header is C99. The implementation is C11, for <stdatomic.h>.
set_target_properties(jitterbug PROPERTIES
  C_STANDARD 11
  C_STANDARD_REQUIRED ON
  C_EXTENSIONS OFF
  C_VISIBILITY_PRESET hidden
  DEFINE_SYMBOL JB_BUILD_SHARED
  VERSION ${PROJECT_VERSION}
  SOVERSION ${_jb_soversion})
jb_dll_name(jitterbug)
# jb_build_flags' options, as the library's own: linking the target, even
# as $<BUILD_INTERFACE:...>, would leave an empty $<LINK_ONLY:> in the
# installed static library's link interface.
target_compile_options(jitterbug PRIVATE
  $<TARGET_PROPERTY:jb_build_flags,INTERFACE_COMPILE_OPTIONS>)
target_link_options(jitterbug PRIVATE $<TARGET_PROPERTY:jb_build_flags,INTERFACE_LINK_OPTIONS>)

# The Vulkan backend, jitterbug_vk (include/jitterbug_vk.h, src/vk/vk.h): a
# library of its own beside jitterbug, which never depends on it. It opens libvulkan at run
# time (src/vk/loader.h), so it needs the Vulkan headers to build but no
# loader to link, and glslang to compile its shaders, which it embeds.
# JB_VULKAN=AUTO builds it when both are found; ON requires them.
#
# Under emscripten there is no Vulkan to open, and JB_VULKAN (AUTO or ON)
# builds jitterbug_vk as a stub of the same name, header, target
# (jitterbug::vulkan), install and package component, exporting the same
# functions (src/vk/stub.c): jb_vulkan always fails with
# JB_ERROR_UNSUPPORTED, so a program links jitterbug::vulkan everywhere
# and relies on jb_config.backend_fallback. JB_HAVE_VULKAN is the real
# backend alone; JB_VULKAN_STUB the stub.
set(JB_HAVE_VULKAN OFF)
set(JB_VULKAN_STUB OFF)
if(EMSCRIPTEN AND NOT JB_VULKAN STREQUAL "OFF")
  set(JB_VULKAN_STUB ON)
  message(STATUS "Vulkan backend: a stub under emscripten (jb_vulkan is JB_ERROR_UNSUPPORTED)")
elseif(NOT JB_VULKAN STREQUAL "OFF")
  find_package(Vulkan QUIET COMPONENTS glslangValidator)
  if(NOT Vulkan_GLSLANG_VALIDATOR_EXECUTABLE)
    find_program(Vulkan_GLSLANG_VALIDATOR_EXECUTABLE NAMES glslangValidator glslang)
  endif()
  set(_jb_vk_missing "")
  if(NOT Vulkan_INCLUDE_DIR OR NOT EXISTS "${Vulkan_INCLUDE_DIR}/vulkan/vulkan.h")
    list(APPEND _jb_vk_missing "the Vulkan headers")
  endif()
  if(NOT Vulkan_GLSLANG_VALIDATOR_EXECUTABLE)
    list(APPEND _jb_vk_missing "glslang (glslangValidator)")
  endif()
  if(_jb_vk_missing STREQUAL "")
    set(JB_HAVE_VULKAN ON)
  elseif(JB_VULKAN STREQUAL "ON")
    message(FATAL_ERROR "JB_VULKAN=ON, but these were not found: ${_jb_vk_missing}")
  else()
    message(STATUS "Vulkan backend disabled: no ${_jb_vk_missing}")
  endif()
endif()

# jb_vk_shader(<out_var> <source> <dir> [NAME <name>] [DEFINES <macro>...]):
# compiles a GLSL compute shader to SPIR-V for Vulkan 1.2 at build time, as
# the comma-separated words that a C array initialiser #includes
# (<dir>/<name>.spv.inc, its name in <out_var>; <name> the source's unless
# given), with each macro defined (-D) and no debug names (-g0). #include
# in the shader finds src/vk/shaders.
function(jb_vk_shader out src dir)
  cmake_parse_arguments(ARG "" "NAME" "DEFINES" ${ARGN})
  get_filename_component(_name "${src}" NAME_WE)
  if(ARG_NAME)
    set(_name "${ARG_NAME}")
  endif()
  set(_defs "")
  foreach(_d ${ARG_DEFINES})
    list(APPEND _defs "-D${_d}")
  endforeach()
  set(_out "${dir}/${_name}.spv.inc")
  add_custom_command(OUTPUT "${_out}"
    COMMAND "${Vulkan_GLSLANG_VALIDATOR_EXECUTABLE}" -V -g0 --target-env vulkan1.2 -x ${_defs}
      "-I${PROJECT_SOURCE_DIR}/src/vk/shaders" --depfile "${_out}.d" -o "${_out}" "${src}"
    DEPENDS "${src}"
    DEPFILE "${_out}.d"
    COMMENT "glslang: ${_name}"
    VERBATIM)
  set(${out} "${_out}" PARENT_SCOPE)
endfunction()

if(JB_HAVE_VULKAN)
  set(_jb_vk_spv_dir "${CMAKE_CURRENT_BINARY_DIR}/vk_shaders")
  file(MAKE_DIRECTORY "${_jb_vk_spv_dir}")
  set(_jb_vk_spv "")
  foreach(_shader load copy copy_rows replicate average snapshot scanout)
    jb_vk_shader(_inc "${CMAKE_CURRENT_SOURCE_DIR}/src/vk/shaders/${_shader}.comp"
      "${_jb_vk_spv_dir}")
    list(APPEND _jb_vk_spv "${_inc}")
  endforeach()
  # draw.comp, a module for each general pipeline (shaders.c), each
  # with that pipeline's code alone: draw_1x, draw_scaled_persp_z, ...
  foreach(_pass 1x scaled)
    foreach(_persp "" _persp)
      foreach(_z "" _z)
        set(_defines "")
        if(_pass STREQUAL "scaled")
          list(APPEND _defines JB_SCALED)
        endif()
        if(_persp)
          list(APPEND _defines JB_PERSP)
        endif()
        if(_z)
          list(APPEND _defines JB_DEPTH_EXPORT)
        endif()
        jb_vk_shader(_inc "${CMAKE_CURRENT_SOURCE_DIR}/src/vk/shaders/draw.comp"
          "${_jb_vk_spv_dir}" NAME draw_${_pass}${_persp}${_z} DEFINES ${_defines})
        list(APPEND _jb_vk_spv "${_inc}")
      endforeach()
    endforeach()
  endforeach()
  set(_jb_vk_sources
    src/vk/batch.c
    src/vk/devices.c
    src/vk/draw.c
    src/vk/dynlib.c
    src/vk/entry.c
    src/vk/loader.c
    src/vk/scaled.c
    src/vk/shaders.c
    src/vk/transfer.c
    src/vk/vk.c
    ${_jb_vk_spv})
  # jitterbug_vk, the library a program links for the Vulkan backend
  # (include/jitterbug_vk.h; jitterbug::vulkan, installed below): shared
  # or static as jitterbug is, with the same version and soname, and
  # linking jitterbug publicly (its header includes jitterbug.h, and a
  # program calls jb_create). jitterbug never links it.
  #
  # It is built against the core's internals: the queue policy and
  # set-up records (src/raster), the allocator, and the thread-count rule
  # (src/soft/workers.c). A static one takes them from libjitterbug.a,
  # which holds them all, so they are linked once; a shared one has its
  # own copy of those four sources (jb_vk_core), hidden like the rest, as
  # libjitterbug.so exports only the API. Either way jitterbug_vk exports
  # only the JB_VK_API functions (tests/exports.cmake) and holds no writable data.
  #
  # jb_vk_internal, with the tests, is the same sources as a static
  # library for the tests that reach the backend's internals (vk.h) beside
  # jb_internal, which a shared jitterbug_vk hides. jitterbug_vk_faults is
  # that with the fault hook (JBI_VK_FAULT_HOOK, src/vk/loader.h) that
  # makes chosen Vulkan calls fail, for the tests of the failure paths
  # (vk_backend). jitterbug_vk and jb_vk_internal have no hook in their
  # calls and refuse faults.
  # vk_loader_default.h: JB_VULKAN_LOADER_DEFAULT as a C string (its
  # backslashes, a Windows path's, and quotes escaped; anything else, ';'
  # included, as it is), or nothing; rewritten only when it changes.
  set(_jb_vk_gen_dir "${CMAKE_CURRENT_BINARY_DIR}/vk_generated")
  set(_jb_vk_loader_define "")
  if(NOT JB_VULKAN_LOADER_DEFAULT STREQUAL "")
    string(REPLACE "\\" "\\\\" _jb_vk_loader_c "${JB_VULKAN_LOADER_DEFAULT}")
    string(REPLACE "\"" "\\\"" _jb_vk_loader_c "${_jb_vk_loader_c}")
    set(_jb_vk_loader_define "#define JBI_VK_LOADER_DEFAULT \"${_jb_vk_loader_c}\"")
  endif()
  file(CONFIGURE OUTPUT "${_jb_vk_gen_dir}/vk_loader_default.h"
    CONTENT "/* Made by CMake from JB_VULKAN_LOADER_DEFAULT (src/vk/loader.c). */\n@_jb_vk_loader_define@\n"
    @ONLY)
  set(_jb_vk_targets jitterbug_vk)
  if(JB_TESTS)
    list(APPEND _jb_vk_targets jb_vk_internal jitterbug_vk_faults)
  endif()
  foreach(_t ${_jb_vk_targets})
    if(_t STREQUAL "jitterbug_vk")
      add_library(${_t} ${_jb_vk_sources})
    else()
      add_library(${_t} STATIC ${_jb_vk_sources})
    endif()
    set_target_properties(${_t} PROPERTIES
      C_STANDARD 11
      C_STANDARD_REQUIRED ON
      C_EXTENSIONS OFF
      C_VISIBILITY_PRESET hidden
      POSITION_INDEPENDENT_CODE ON)
    target_include_directories(${_t} PRIVATE "${_jb_vk_spv_dir}")
    target_include_directories(${_t} SYSTEM PRIVATE "${Vulkan_INCLUDE_DIR}")
    if(NOT JB_THREADS)
      target_compile_definitions(${_t} PRIVATE JBI_NO_THREADS)
    endif()
    # JB_VULKAN_LOADER_DEFAULT, through a header (below) rather than a -D,
    # which would split a path at a ';'.
    target_include_directories(${_t} PRIVATE "${_jb_vk_gen_dir}")
  endforeach()
  foreach(_t jb_vk_internal jitterbug_vk_faults)
    if(TARGET ${_t})
      target_include_directories(${_t} PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}/include)
      target_link_libraries(${_t} PRIVATE jb_build_flags ${CMAKE_DL_LIBS})
    endif()
  endforeach()
  if(TARGET jitterbug_vk_faults)
    target_compile_definitions(jitterbug_vk_faults PRIVATE JBI_VK_FAULT_HOOK)
  endif()

  add_library(jitterbug::vulkan ALIAS jitterbug_vk)
  target_include_directories(jitterbug_vk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(jitterbug_vk PUBLIC jitterbug PRIVATE ${CMAKE_DL_LIBS})
  target_compile_options(jitterbug_vk PRIVATE
    $<TARGET_PROPERTY:jb_build_flags,INTERFACE_COMPILE_OPTIONS>)
  target_link_options(jitterbug_vk PRIVATE
    $<TARGET_PROPERTY:jb_build_flags,INTERFACE_LINK_OPTIONS>)
  get_target_property(_jb_vk_type jitterbug_vk TYPE)
  if(_jb_vk_type STREQUAL "SHARED_LIBRARY")
    add_library(jb_vk_core OBJECT
      src/core/alloc.c
      src/raster/policy.c
      src/raster/setup.c
      src/soft/workers.c)
    set_target_properties(jb_vk_core PROPERTIES
      C_STANDARD 11
      C_STANDARD_REQUIRED ON
      C_EXTENSIONS OFF
      C_VISIBILITY_PRESET hidden
      POSITION_INDEPENDENT_CODE ON)
    target_include_directories(jb_vk_core PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
      ${CMAKE_CURRENT_SOURCE_DIR}/include)
    target_link_libraries(jb_vk_core PRIVATE jb_build_flags)
    if(NOT JB_THREADS)
      target_compile_definitions(jb_vk_core PRIVATE JBI_NO_THREADS)
    endif()
    target_sources(jitterbug_vk PRIVATE $<TARGET_OBJECTS:jb_vk_core>)
    # Installed beside libjitterbug, which it needs: found from its own
    # directory, wherever the prefix is moved.
    if(APPLE)
      set_target_properties(jitterbug_vk PROPERTIES INSTALL_RPATH "@loader_path")
    elseif(UNIX)
      set_target_properties(jitterbug_vk PROPERTIES INSTALL_RPATH "$ORIGIN")
    endif()
    if(JB_THREADS AND NOT WIN32)
      target_link_libraries(jitterbug_vk PRIVATE Threads::Threads)
    endif()
    # Its copy of workers.c calls fegetenv and fesetenv, libm's.
    if(UNIX AND NOT APPLE)
      target_link_libraries(jitterbug_vk PRIVATE m)
    endif()
    # Everything it calls is in it or in what it links (not on macOS,
    # whose linker has no -z defs; nor with the sanitizers, whose
    # runtime the program brings).
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT JB_SANITIZE)
      target_link_options(jitterbug_vk PRIVATE "LINKER:-z,defs")
    endif()
  endif()
  if(WIN32 AND _jb_vk_type STREQUAL "SHARED_LIBRARY")
    target_compile_definitions(jitterbug_vk INTERFACE JB_VK_SHARED)
  endif()
elseif(JB_VULKAN_STUB)
  # The stub (above): one source, no Vulkan headers, nothing opened.
  add_library(jitterbug_vk src/vk/stub.c)
  add_library(jitterbug::vulkan ALIAS jitterbug_vk)
  set_target_properties(jitterbug_vk PROPERTIES
    C_STANDARD 11
    C_STANDARD_REQUIRED ON
    C_EXTENSIONS OFF
    C_VISIBILITY_PRESET hidden)
  target_include_directories(jitterbug_vk PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(jitterbug_vk PUBLIC jitterbug)
  target_compile_options(jitterbug_vk PRIVATE
    $<TARGET_PROPERTY:jb_build_flags,INTERFACE_COMPILE_OPTIONS>)
  target_link_options(jitterbug_vk PRIVATE
    $<TARGET_PROPERTY:jb_build_flags,INTERFACE_LINK_OPTIONS>)
endif()
if(TARGET jitterbug_vk)
  set_target_properties(jitterbug_vk PROPERTIES
    EXPORT_NAME vulkan
    DEFINE_SYMBOL JB_VK_BUILD_SHARED
    VERSION ${PROJECT_VERSION}
    SOVERSION ${_jb_soversion})
  jb_dll_name(jitterbug_vk)
endif()

# The install (JB_INSTALL): the library, its header, the CMake package
# (find_package(jitterbug), the target jitterbug::jitterbug), the
# pkg-config file and the licence; and with the Vulkan backend
# jitterbug_vk, its header, the package's component "vulkan" (the target
# jitterbug::vulkan, in a file of its own that the package reads where it
# is installed) and jitterbug_vk.pc. tests/package checks what a user gets.
# The tools install their own (jb_install_tool, below).
jb_join_path(JB_LICENSE_DIR "${_jb_install_DATADIR}" licenses/jitterbug)
# A sanitized build is for the project's own tests: its static library
# does not carry the sanitizers' link flags, so a user linking it would
# fail on undefined __asan_* symbols. Its install is refused, first in
# every directory that installs anything (here and jb_install_tool), so
# that nothing is copied even when a directory's install runs alone or in
# parallel; configure, build and ctest are unaffected.
function(jb_refuse_sanitized_install)
  if(JB_SANITIZE)
    install(CODE [[
      message(FATAL_ERROR "jitterbug: a JB_SANITIZE=ON build is for running the project's own tests and cannot be installed (its library does not carry the sanitizers' link flags, so its users would fail to link); reconfigure with -DJB_SANITIZE=OFF to install")
    ]] ALL_COMPONENTS)
  endif()
endfunction()
if(JB_INSTALL)
  jb_refuse_sanitized_install()
  include(CMakePackageConfigHelpers)
  jb_join_path(_jb_cmake_dir "${_jb_install_LIBDIR}" cmake/jitterbug)
  install(TARGETS jitterbug EXPORT jitterbugTargets
    ARCHIVE DESTINATION ${_jb_install_LIBDIR}
    LIBRARY DESTINATION ${_jb_install_LIBDIR}
    RUNTIME DESTINATION ${_jb_install_BINDIR})
  install(FILES include/jitterbug.h DESTINATION ${_jb_install_INCLUDEDIR})
  install(EXPORT jitterbugTargets NAMESPACE jitterbug:: DESTINATION ${_jb_cmake_dir})
  if(TARGET jitterbug_vk)
    install(TARGETS jitterbug_vk EXPORT jitterbugVulkanTargets
      ARCHIVE DESTINATION ${_jb_install_LIBDIR}
      LIBRARY DESTINATION ${_jb_install_LIBDIR}
      RUNTIME DESTINATION ${_jb_install_BINDIR})
    install(FILES include/jitterbug_vk.h DESTINATION ${_jb_install_INCLUDEDIR})
    install(EXPORT jitterbugVulkanTargets NAMESPACE jitterbug:: DESTINATION ${_jb_cmake_dir})
  endif()
  get_target_property(_jb_type jitterbug TYPE)
  if(_jb_type STREQUAL "SHARED_LIBRARY")
    set(JB_PKG_SHARED ON)
  else()
    set(JB_PKG_SHARED OFF)
  endif()
  configure_package_config_file(cmake/jitterbugConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/jitterbugConfig.cmake
    INSTALL_DESTINATION ${_jb_cmake_dir}
    NO_SET_AND_CHECK_MACRO)
  # No API or ABI promise before 1.0 (include/jitterbug.h): 0.M.x is
  # compatible with a request for 0.M.y, y <= x, and no other 0.N is. From
  # 1.0 this becomes SameMajorVersion.
  if(PROJECT_VERSION_MAJOR EQUAL 0)
    set(_jb_compat SameMinorVersion)
  else()
    set(_jb_compat SameMajorVersion)
  endif()
  write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/jitterbugConfigVersion.cmake
    COMPATIBILITY ${_jb_compat})
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/jitterbugConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/jitterbugConfigVersion.cmake
    DESTINATION ${_jb_cmake_dir})

  # jitterbug.pc, relocatable: prefix is found from the file's own
  # directory (${pcfiledir}), and libdir and includedir from prefix. A
  # directory given absolute (as Nix gives them) stays absolute unless it
  # is under the prefix (by name alone: jb_under_prefix).
  set(_jb_prefix "${_jb_clean_prefix}")
  jb_join_path(_jb_pc_full "${CMAKE_INSTALL_FULL_LIBDIR}" pkgconfig)
  jb_under_prefix(_jb_pc_in_prefix "${_jb_prefix}" "${_jb_pc_full}")
  if(_jb_pc_in_prefix)
    file(RELATIVE_PATH _jb_up "${_jb_pc_full}" "${_jb_prefix}")
    string(REGEX REPLACE "/$" "" _jb_up "${_jb_up}")
    if(_jb_up STREQUAL "")
      set(JB_PC_PREFIX "\${pcfiledir}")
    else()
      set(JB_PC_PREFIX "\${pcfiledir}/${_jb_up}")
    endif()
  else()
    set(JB_PC_PREFIX "${_jb_prefix}")
  endif()
  foreach(_jb_dir LIBDIR INCLUDEDIR)
    jb_clean_path(_jb_full "${CMAKE_INSTALL_FULL_${_jb_dir}}")
    jb_under_prefix(_jb_in_prefix "${_jb_prefix}" "${_jb_full}")
    if(_jb_pc_in_prefix AND _jb_in_prefix)
      file(RELATIVE_PATH _jb_rel "${_jb_prefix}" "${_jb_full}")
      set(JB_PC_${_jb_dir} "\${prefix}/${_jb_rel}")
    else()
      set(JB_PC_${_jb_dir} "${_jb_full}")
    endif()
  endforeach()
  # What linking the static library needs besides it (pkg-config --static).
  set(_jb_private "")
  if(UNIX AND NOT APPLE)
    list(APPEND _jb_private -lm)
  endif()
  if(JB_THREADS AND NOT WIN32 AND CMAKE_THREAD_LIBS_INIT)
    list(APPEND _jb_private ${CMAKE_THREAD_LIBS_INIT})
  endif()
  if(EMSCRIPTEN AND JB_WASM_THREADS)
    list(APPEND _jb_private -pthread)
  endif()
  list(REMOVE_DUPLICATES _jb_private)
  list(JOIN _jb_private " " JB_PC_LIBS_PRIVATE)
  set(JB_PC_CFLAGS "")
  if(WIN32 AND JB_PKG_SHARED)
    set(JB_PC_CFLAGS " -DJB_SHARED")
  endif()
  if(EMSCRIPTEN AND JB_WASM_THREADS)
    string(APPEND JB_PC_CFLAGS " -pthread")
  endif()
  configure_file(cmake/jitterbug.pc.in ${CMAKE_CURRENT_BINARY_DIR}/jitterbug.pc @ONLY)
  jb_join_path(_jb_pc_dir "${_jb_install_LIBDIR}" pkgconfig)
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/jitterbug.pc DESTINATION ${_jb_pc_dir})
  # jitterbug_vk.pc: the same directories; jitterbug of this very release
  # (Requires), and for a static library the dynamic loader's library
  # (dlopen) besides, which the stub does not open.
  if(TARGET jitterbug_vk)
    set(_jb_vk_private "")
    if(JB_HAVE_VULKAN)
      foreach(_lib ${CMAKE_DL_LIBS})
        list(APPEND _jb_vk_private -l${_lib})
      endforeach()
    endif()
    list(JOIN _jb_vk_private " " JB_VK_PC_LIBS_PRIVATE)
    set(JB_VK_PC_CFLAGS "")
    if(WIN32 AND JB_PKG_SHARED)
      set(JB_VK_PC_CFLAGS " -DJB_VK_SHARED")
    endif()
    configure_file(cmake/jitterbug_vk.pc.in ${CMAKE_CURRENT_BINARY_DIR}/jitterbug_vk.pc @ONLY)
    install(FILES ${CMAKE_CURRENT_BINARY_DIR}/jitterbug_vk.pc DESTINATION ${_jb_pc_dir})
  endif()

  # Licences under share/licenses (kept where documentation is left out
  # of an install): jitterbug's, and with the tools those of the code
  # they have compiled in (jb_install_tool).
  install(FILES LICENSE DESTINATION ${JB_LICENSE_DIR})
endif()

# A tool's install, with JB_TOOLS (not when it is built only for the
# tests): the program (under emscripten its .js and the .wasm beside it),
# and the licence of each third_party/ directory compiled into it.
function(jb_install_tool target)
  if(NOT (JB_TOOLS AND JB_INSTALL))
    return()
  endif()
  jb_refuse_sanitized_install()
  install(TARGETS ${target} RUNTIME DESTINATION ${_jb_install_BINDIR})
  # Against a shared library, the installed tool finds it relative to
  # itself, so a prefix outside the loader's path needs no LD_LIBRARY_PATH.
  # The two full directories keep their relative place when the install
  # is relocated (all relative to the prefix, or all as given).
  get_target_property(_type jitterbug TYPE)
  if(UNIX AND _type STREQUAL "SHARED_LIBRARY")
    if(APPLE)
      set(_origin @loader_path)
    else()
      set(_origin $ORIGIN)
    endif()
    file(RELATIVE_PATH _rel ${CMAKE_INSTALL_FULL_BINDIR} ${CMAKE_INSTALL_FULL_LIBDIR})
    set_property(TARGET ${target} APPEND PROPERTY INSTALL_RPATH "${_origin}/${_rel}")
  endif()
  if(EMSCRIPTEN)
    install(FILES $<TARGET_FILE_DIR:${target}>/$<TARGET_FILE_BASE_NAME:${target}>.wasm
      DESTINATION ${_jb_install_BINDIR})
  endif()
  foreach(_dir ${ARGN})
    install(FILES ${PROJECT_SOURCE_DIR}/third_party/${_dir}/LICENSE
      DESTINATION ${JB_LICENSE_DIR}/${_dir})
  endforeach()
endfunction()

# The converters, jb-tex (PNG to .jbt) and jb-mesh (OBJ or glTF to .jbm):
# with JB_TOOLS, and with JB_TESTS for their tests (tests/CMakeLists.txt,
# "Files and converters"), so they are added before the tests.
if(JB_TOOLS OR JB_TESTS)
  add_subdirectory(tools/common)
  add_subdirectory(tools/jb-tex)
  add_subdirectory(tools/jb-mesh)
endif()

if(JB_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

# The viewer's headless verbs, jb-view (tools/jb-view): with JB_TOOLS, and
# with JB_TESTS for its tests, which use jb-tex and jb-mesh for their assets
# and tests/'s jb_expect_status and jb_vk_force_tests, so it comes after.
if(JB_TOOLS OR JB_TESTS)
  add_subdirectory(tools/jb-view)
endif()

if(JB_EXAMPLES)
  add_subdirectory(examples/first-light)
  add_subdirectory(examples/demo)
  add_subdirectory(examples/afterglow)
  add_subdirectory(examples/header-images)
  add_subdirectory(examples/sort-debug)
  # first-light's scene in a raylib window, when raylib and raygui are found.
  add_subdirectory(examples/raylib-settings)
endif()

# Tools: jb-bench (tools/jb-bench), and jb-tex, jb-mesh and jb-view above.
# tools/seed-record is a script, not built; tools/conformance-record is a
# project of its own, built only to regenerate tests/conformance.
if(JB_TOOLS)
  add_subdirectory(tools/jb-bench)
endif()
