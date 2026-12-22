# What a user of an installed jitterbug gets (cmake -P), checked by
# building and running consumer.c against it:
#
#   cmake -DSOURCE=<jitterbug source> -DWORK=<empty dir> [-DSHARED=ON]
#         [-DTOOLCHAIN=<toolchain file> -DEMULATOR=<runner>] [-DCC=<compiler>]
#         [-DGENERATOR=Ninja] -P tests/package/check.cmake
#     builds jitterbug (tests off, tools on), installs it into WORK/prefix,
#     moves that to WORK/moved (the install must be relocatable), and
#     checks it: what was installed, and that nothing in the CMake package
#     or jitterbug.pc names the build, the source or the first prefix; then
#     consumer.c through find_package, through pkg-config (--static for a
#     static library) and through add_subdirectory of SOURCE.
#     TOOLCHAIN (emscripten's) cross-builds, EMULATOR runs the programs,
#     and pkg-config is left out.
#     ABSOLUTE=ON gives the install directories (CMAKE_INSTALL_LIBDIR,
#     INCLUDEDIR, BINDIR and DATADIR) as absolute paths inside the prefix
#     (as Nix gives them), and installs with --prefix into WORK/stage
#     (moved from there): the install must still be relocatable, and
#     nothing must land in the configured prefix. ABSOLUTE=ROOT gives
#     LIBDIR as the prefix itself, ABSOLUTE=SLASH as lib/ (a trailing /).
#
#   cmake -DPREFIX=<installed prefix> -DWORK=<empty dir> [-DSHARED=ON]
#         [-DTOOLS=ON] ... -P tests/package/check.cmake
#     the same for an install made elsewhere (the flake's packages.default),
#     through find_package and pkg-config; TOOLS: it has the tools too.
#
# Either way, -DVULKAN=ON: with the Vulkan backend (JB_VULKAN=ON when
# building), which must be installed (jitterbug_vk.h, libjitterbug_vk,
# the package's component "vulkan", jitterbug_vk.pc) and is used by
# consumer_vk.c, through each of the three ways too, run with no Vulkan
# loader (JB_VULKAN_LOADER naming none: the software backend) and, with
# -DLAVAPIPE_ICD=<lvp_icd.*.json> -DVULKAN_LOADER_DIR=<libvulkan's
# directory>, on lavapipe (Vulkan); with -DLOADER_DEFAULT=ON as well
# (the install was built with JB_VULKAN_LOADER_DEFAULT naming the loader,
# as the flake's packages are) it runs there with no library path, so the
# loader must be found through that default. With TOOLCHAIN (emscripten)
# it is the stub (CMakeLists.txt, JB_VULKAN_STUB), installed the same way
# and run as with no Vulkan loader. Without it (JB_VULKAN=OFF), none of
# that may be installed and the component is not found. And the installed
# libraries are checked as tests/package/libdeps.cmake checks them:
# jitterbug never depends on Vulkan, nor jitterbug_vk on libvulkan.
cmake_minimum_required(VERSION 3.24)

if(NOT WORK)
  message(FATAL_ERROR "WORK is not set")
endif()
if(NOT SOURCE AND NOT PREFIX)
  message(FATAL_ERROR "set SOURCE (build and install) or PREFIX (an install)")
endif()
if(NOT DEFINED SHARED)
  set(SHARED OFF)
endif()
if(NOT CC)
  set(CC cc)
endif()
if(NOT VULKAN)
  set(VULKAN OFF)
endif()
set(_here ${CMAKE_CURRENT_LIST_DIR})
file(REMOVE_RECURSE ${WORK})
file(MAKE_DIRECTORY ${WORK})

set(_gen)
if(GENERATOR)
  set(_gen -G ${GENERATOR})
endif()
set(_cross)
if(TOOLCHAIN)
  set(_cross -DCMAKE_TOOLCHAIN_FILE=${TOOLCHAIN})
endif()

function(run)
  execute_process(COMMAND ${ARGN} RESULT_VARIABLE _rc)
  if(NOT _rc EQUAL 0)
    list(JOIN ARGN " " _cmd)
    message(FATAL_ERROR "failed (${_rc}): ${_cmd}")
  endif()
endfunction()

# Runs a consumer: it must print "jitterbug <version>: ok". ARGN: its
# arguments, after ENV its environment (cmake -E env).
function(run_consumer what program)
  cmake_parse_arguments(PARSE_ARGV 2 _r "" "" "ARGS;ENV")
  set(_env)
  if(_r_ENV)
    set(_env ${CMAKE_COMMAND} -E env ${_r_ENV})
  endif()
  execute_process(COMMAND ${_env} ${EMULATOR} ${program} ${_r_ARGS} RESULT_VARIABLE _rc
    OUTPUT_VARIABLE _out ERROR_VARIABLE _out)
  if(NOT _rc EQUAL 0 OR NOT _out MATCHES "^jitterbug [0-9]+\\.[0-9]+\\.[0-9]+: ok")
    message(FATAL_ERROR "${what}: ${program} ${_r_ARGS} failed (${_rc}):\n${_out}")
  endif()
  string(STRIP "${_out}" _out)
  message(STATUS "${what}: ${_out}")
endfunction()

# Runs consumer_vk: on the software backend with no Vulkan loader, and on
# Vulkan where lavapipe is given (it must say so).
function(run_consumer_vk what program)
  run_consumer("${what}, no Vulkan" ${program} ARGS software
    ENV JB_VULKAN_LOADER=${WORK}/no-vulkan/libvulkan.so.1)
  if(LAVAPIPE_ICD AND LOADER_DEFAULT)
    run_consumer("${what}, lavapipe, the default loader" ${program} ARGS vulkan
      ENV --unset=LD_LIBRARY_PATH VK_DRIVER_FILES=${LAVAPIPE_ICD} VK_ICD_FILENAMES=${LAVAPIPE_ICD}
        VK_LOADER_LAYERS_DISABLE=~implicit~ HOME=${WORK})
  elseif(LAVAPIPE_ICD)
    run_consumer("${what}, lavapipe" ${program} ARGS vulkan
      ENV VK_DRIVER_FILES=${LAVAPIPE_ICD} VK_ICD_FILENAMES=${LAVAPIPE_ICD}
        VK_LOADER_LAYERS_DISABLE=~implicit~ LD_LIBRARY_PATH=${VULKAN_LOADER_DIR}
        HOME=${WORK})
  endif()
endfunction()

# The consumer project (CMakeLists.txt here), configured with ARGN,
# built, and both its programs run.
function(consume what dir)
  run(${CMAKE_COMMAND} -S ${_here} -B ${dir} ${_gen} ${_cross} -DCMAKE_BUILD_TYPE=Release
    -DJB_CONSUMER_VERSION=${_v} -DJB_CONSUMER_VULKAN=${VULKAN} ${ARGN})
  run(${CMAKE_COMMAND} --build ${dir})
  foreach(_p consumer consumer_cxx consumer_vk consumer_vk_cxx)
    file(GLOB _exe ${dir}/${_p} ${dir}/${_p}.js ${dir}/${_p}.exe)
    if(_exe AND _p MATCHES "_vk")
      run_consumer_vk("${what} (${_p})" ${_exe})
    elseif(_exe)
      run_consumer("${what} (${_p})" ${_exe})
    elseif(_p STREQUAL "consumer" OR (VULKAN AND _p STREQUAL "consumer_vk"))
      message(FATAL_ERROR "${what}: no ${_p} in ${dir}")
    endif()
  endforeach()
endfunction()

if(SOURCE)
  set(_build ${WORK}/build)
  set(_dirs)
  set(_installed ${WORK}/prefix)
  if(ABSOLUTE)
    if(ABSOLUTE STREQUAL "ROOT")
      set(_libdir ${WORK}/prefix)
    elseif(ABSOLUTE STREQUAL "SLASH")
      set(_libdir ${WORK}/prefix/lib/)
    else()
      set(_libdir ${WORK}/prefix/lib)
    endif()
    set(_dirs -DCMAKE_INSTALL_LIBDIR=${_libdir}
      -DCMAKE_INSTALL_INCLUDEDIR=${WORK}/prefix/include -DCMAKE_INSTALL_BINDIR=${WORK}/prefix/bin
      -DCMAKE_INSTALL_DATADIR=${WORK}/prefix/share)
    set(_installed ${WORK}/stage)
  endif()
  run(${CMAKE_COMMAND} -S ${SOURCE} -B ${_build} ${_gen} ${_cross} -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_INSTALL_PREFIX=${WORK}/prefix -DBUILD_SHARED_LIBS=${SHARED} ${_dirs}
    -DJB_TESTS=OFF -DJB_TOOLS=ON -DJB_EXAMPLES=OFF -DJB_VULKAN=${VULKAN} -DJB_WERROR=ON)
  run(${CMAKE_COMMAND} --build ${_build})
  run(${CMAKE_COMMAND} --install ${_build} --prefix ${_installed})
  if(ABSOLUTE AND EXISTS ${WORK}/prefix)
    message(FATAL_ERROR "the install with --prefix ${_installed} wrote into ${WORK}/prefix")
  endif()
  file(RENAME ${_installed} ${WORK}/moved)
  set(PREFIX ${WORK}/moved)
endif()

# What was installed. The library's directory is where jitterbug.pc is
# (GNUInstallDirs may call it lib or lib64; Nix gives it absolute, so for
# an install made elsewhere the package may be in another output).
file(GLOB_RECURSE _pc LIST_DIRECTORIES false ${PREFIX}/*/jitterbug.pc)
file(GLOB_RECURSE _config LIST_DIRECTORIES false ${PREFIX}/*/jitterbugConfig.cmake)
list(LENGTH _pc _npc)
list(LENGTH _config _nconfig)
if(NOT _npc EQUAL 1 OR NOT _nconfig EQUAL 1)
  message(FATAL_ERROR "${PREFIX}: expected one jitterbug.pc and one jitterbugConfig.cmake, "
    "found ${_pc} ${_config}")
endif()
get_filename_component(_pcdir ${_pc} DIRECTORY)
get_filename_component(_cmakedir ${_config} DIRECTORY)
foreach(_f jitterbugConfigVersion.cmake jitterbugTargets.cmake)
  if(NOT EXISTS ${_cmakedir}/${_f})
    message(FATAL_ERROR "${_cmakedir}: no ${_f}")
  endif()
endforeach()
foreach(_f include/jitterbug.h share/licenses/jitterbug/LICENSE)
  if(NOT EXISTS ${PREFIX}/${_f})
    message(FATAL_ERROR "${PREFIX}: no ${_f}")
  endif()
endforeach()
# Its version, by which the consumers ask for it, comes from its header
# alone, so nothing here changes with a release.
file(STRINGS ${PREFIX}/include/jitterbug.h _v REGEX "^#define JB_VERSION_(MAJOR|MINOR|PATCH) ")
string(REGEX REPLACE "[^;]*JB_VERSION_[A-Z]+ ([0-9]+)" "\\1" _v "${_v}")
list(JOIN _v "." _v)
# The Vulkan backend: all of it, or none of it. The libraries are found
# by name in the library directory (the .pc's).
file(GLOB _vk_files ${PREFIX}/include/jitterbug_vk.h ${_pcdir}/jitterbug_vk.pc
  ${_cmakedir}/jitterbugVulkanTargets.cmake)
file(GLOB _core_libs ${_pcdir}/../libjitterbug.* ${_pcdir}/../jitterbug.*)
file(GLOB _vk_libs ${_pcdir}/../libjitterbug_vk.* ${_pcdir}/../jitterbug_vk.*)
list(LENGTH _vk_files _nvk)
if(VULKAN AND (NOT _nvk EQUAL 3 OR NOT _vk_libs))
  message(FATAL_ERROR "${PREFIX}: the Vulkan backend is not all installed: ${_vk_files} ${_vk_libs}")
elseif(NOT VULKAN AND (_vk_files OR _vk_libs))
  message(FATAL_ERROR "${PREFIX}: built without Vulkan, but has ${_vk_files} ${_vk_libs}")
endif()
if(SOURCE OR TOOLS)
  # The tools (JB_TOOLS), and the licences of what they have compiled in.
  set(_ext "")
  if(TOOLCHAIN)
    set(_ext .js)
  endif()
  foreach(_f bin/jb-tex${_ext} bin/jb-mesh${_ext} bin/jb-bench${_ext}
      share/licenses/jitterbug/cgltf/LICENSE share/licenses/jitterbug/stb/LICENSE)
    if(NOT EXISTS ${PREFIX}/${_f})
      message(FATAL_ERROR "${PREFIX}: no ${_f}")
    endif()
  endforeach()
  if(TOOLCHAIN AND NOT EXISTS ${PREFIX}/bin/jb-tex.wasm)
    message(FATAL_ERROR "${PREFIX}: no bin/jb-tex.wasm beside jb-tex.js")
  endif()
  # They start from the moved prefix with no library path set: a shared
  # build finds the library through the tools' relative RPATH.
  if(NOT TOOLCHAIN)
    unset(ENV{LD_LIBRARY_PATH})
    unset(ENV{DYLD_LIBRARY_PATH})
    foreach(_t jb-tex jb-mesh)
      run(${PREFIX}/bin/${_t} --help)
    endforeach()
  endif()
endif()

# The package names nothing of the build: no internal target, no build or
# source directory, and (moved) not the prefix it was installed into.
file(GLOB _package ${_cmakedir}/*.cmake)
file(GLOB _pcs ${_pcdir}/jitterbug*.pc)
set(_forbidden jb_build_flags jb_internal jb_vk_internal jb_vk_core jitterbug_vk_faults
  "LINK_ONLY:>")
if(SOURCE)
  list(APPEND _forbidden ${SOURCE} ${WORK}/build ${WORK}/prefix ${WORK}/stage)
endif()
foreach(_f ${_package} ${_pcs})
  file(READ ${_f} _text)
  foreach(_word ${_forbidden})
    string(FIND "${_text}" "${_word}" _at)
    if(NOT _at EQUAL -1)
      message(FATAL_ERROR "${_f} names ${_word}")
    endif()
  endforeach()
endforeach()
# A static library brings its private dependencies as link-only (libm,
# which macOS has in its C library); a shared one none at all.
file(GLOB _targets ${_cmakedir}/jitterbugTargets.cmake)
file(READ ${_targets} _text)
if(SHARED)
  if(_text MATCHES "INTERFACE_LINK_LIBRARIES")
    message(FATAL_ERROR "${_targets}: the shared library passes on link libraries")
  endif()
elseif(NOT TOOLCHAIN AND NOT CMAKE_HOST_APPLE AND NOT _text MATCHES "\\$<LINK_ONLY:m>")
  message(FATAL_ERROR "${_targets}: the static library does not bring libm")
endif()
# jitterbug::vulkan brings jitterbug::jitterbug, and a static one the
# dynamic loader's library (dlopen) too, which macOS has in its C library.
if(VULKAN)
  file(READ ${_cmakedir}/jitterbugVulkanTargets.cmake _text)
  # The WebAssembly stub (TOOLCHAIN) opens nothing: jitterbug alone.
  if((SHARED OR TOOLCHAIN OR CMAKE_HOST_APPLE)
      AND NOT _text MATCHES "INTERFACE_LINK_LIBRARIES \"jitterbug::jitterbug\"\n")
    message(FATAL_ERROR "jitterbugVulkanTargets.cmake: the library links more than jitterbug")
  elseif(NOT SHARED AND NOT TOOLCHAIN AND NOT CMAKE_HOST_APPLE
      AND NOT _text MATCHES "INTERFACE_LINK_LIBRARIES \"jitterbug::jitterbug;\\\\?\\$<LINK_ONLY:dl>\"")
    message(FATAL_ERROR "jitterbugVulkanTargets.cmake: the static library does not bring "
      "jitterbug and libdl")
  endif()
endif()

# What the libraries need (libdeps.cmake): no Vulkan in jitterbug, and
# jitterbug_vk opening it rather than linking it. ELF and Mach-O (macOS,
# otool) only: not for wasm, whose libraries have no Vulkan anyway.
if(NOT TOOLCHAIN)
  find_program(_nm NAMES nm llvm-nm REQUIRED)
  set(_deps -DNM=${_nm})
  if(CMAKE_HOST_APPLE)
    find_program(_otool NAMES otool llvm-otool REQUIRED)
    list(APPEND _deps -DOTOOL=${_otool})
  else()
    find_program(_readelf NAMES readelf llvm-readelf)
    if(_readelf)
      list(APPEND _deps -DREADELF=${_readelf})
    endif()
  endif()
  set(_type STATIC_LIBRARY)
  if(SHARED)
    set(_type SHARED_LIBRARY)
  endif()
  foreach(_role core vk)
    if(_role STREQUAL "core")
      set(_libs ${_core_libs})
    else()
      set(_libs ${_vk_libs})
    endif()
    foreach(_lib ${_libs})
      if(NOT IS_SYMLINK ${_lib})
        run(${CMAKE_COMMAND} -DLIB=${_lib} -DTYPE=${_type} -DROLE=${_role} ${_deps}
          -P ${_here}/libdeps.cmake)
      endif()
    endforeach()
  endforeach()
endif()

# find_package, from CMAKE_PREFIX_PATH (and the root path a cross
# toolchain searches only under).
set(_find -DCMAKE_PREFIX_PATH=${PREFIX})
# A package directly under the prefix (ABSOLUTE=ROOT) is not on find_package's
# search path outside Windows: the user names it.
if(ABSOLUTE STREQUAL "ROOT")
  list(APPEND _find -Djitterbug_DIR=${_cmakedir})
endif()
if(TOOLCHAIN)
  list(APPEND _find -DCMAKE_FIND_ROOT_PATH=${PREFIX})
endif()
consume(find_package ${WORK}/find-package ${_find})

# pkg-config, as a Makefile would use it (not for a cross build):
# jitterbug.pc for consumer.c, and jitterbug_vk.pc (which brings
# jitterbug.pc) for consumer_vk.c.
if(NOT TOOLCHAIN)
  find_program(_pkgconfig NAMES pkg-config pkgconf REQUIRED)
  set(ENV{PKG_CONFIG_PATH} ${_pcdir})
  function(pkgconfig out module)
    execute_process(COMMAND ${_pkgconfig} ${ARGN} ${module} RESULT_VARIABLE _rc
      OUTPUT_VARIABLE _o OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT _rc EQUAL 0)
      message(FATAL_ERROR "pkg-config ${ARGN} ${module} failed")
    endif()
    set(${out} "${_o}" PARENT_SCOPE)
  endfunction()
  set(_modules jitterbug)
  if(VULKAN)
    list(APPEND _modules jitterbug_vk)
  endif()
  foreach(_module ${_modules})
    pkgconfig(_version ${_module} --modversion)
    if(NOT _version STREQUAL _v)
      message(FATAL_ERROR "pkg-config says ${_module} is ${_version}, the header ${_v}")
    endif()
  endforeach()
  pkgconfig(_libdir jitterbug --variable=libdir)
  # A static library is linked with --static, which adds Libs.private.
  if(SHARED)
    set(_way --libs)
  else()
    set(_way --static)
  endif()
  set(_rpath)
  if(SHARED)
    set(_rpath -Wl,-rpath,${_libdir})
  endif()
  foreach(_module ${_modules})
    if(_module STREQUAL "jitterbug")
      set(_src consumer)
    else()
      set(_src consumer_vk)
    endif()
    if(_way STREQUAL "--static")
      pkgconfig(_flags ${_module} --cflags --libs --static)
      if(NOT CMAKE_HOST_APPLE AND NOT _flags MATCHES "-lm")
        message(FATAL_ERROR "pkg-config --static ${_module} gives no -lm: ${_flags}")
      endif()
    else()
      pkgconfig(_flags ${_module} --cflags --libs)
    endif()
    separate_arguments(_flags UNIX_COMMAND "${_flags}")
    set(_exe ${WORK}/pkg-config${_way}/${_src})
    file(MAKE_DIRECTORY ${WORK}/pkg-config${_way})
    run(${CC} -std=c99 -pedantic-errors -o ${_exe} ${_here}/${_src}.c ${_flags} ${_rpath})
    if(_src STREQUAL "consumer")
      run_consumer("pkg-config ${_way}" ${_exe})
    else()
      run_consumer_vk("pkg-config ${_way} jitterbug_vk" ${_exe})
    endif()
  endforeach()
endif()

# A companion install that is broken (the Vulkan backend's libraries gone,
# its CMake files left): the core alone is still found and works, and only
# a lookup asking for the component fails.
if(VULKAN AND NOT TOOLCHAIN)
  set(_broken ${WORK}/broken-companion)
  # Writable (the Nix store's are not).
  file(COPY ${PREFIX}/ DESTINATION ${_broken} NO_SOURCE_PERMISSIONS
    DIRECTORY_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE
      WORLD_READ WORLD_EXECUTE)
  file(GLOB_RECURSE _gone ${_broken}/*jitterbug_vk.*)
  list(FILTER _gone EXCLUDE REGEX "\\.(h|pc)$")
  if(NOT _gone)
    message(FATAL_ERROR "${_broken}: no jitterbug_vk library to remove")
  endif()
  file(REMOVE ${_gone})
  set(_bfind -DCMAKE_PREFIX_PATH=${_broken})
  if(ABSOLUTE STREQUAL "ROOT")
    string(REPLACE "${PREFIX}" "${_broken}" _bdir "${_cmakedir}")
    list(APPEND _bfind -Djitterbug_DIR=${_bdir})
  endif()
  # consume, with no Vulkan consumer to expect (VULKAN is the function's).
  function(consume_core)
    set(VULKAN OFF)
    consume(${ARGN})
  endfunction()
  consume_core("core only, the companion broken" ${WORK}/core-only ${_bfind}
    -DJB_CONSUMER_CORE_ONLY=ON)
  execute_process(COMMAND ${CMAKE_COMMAND} -S ${_here} -B ${WORK}/broken-vulkan ${_gen}
      -DJB_CONSUMER_VERSION=${_v} -DJB_CONSUMER_VULKAN=ON ${_bfind} RESULT_VARIABLE _rc OUTPUT_QUIET ERROR_QUIET)
  if(_rc EQUAL 0)
    message(FATAL_ERROR "find_package(jitterbug COMPONENTS vulkan) took a broken install")
  endif()
endif()

# add_subdirectory of the source tree, as FetchContent does.
if(SOURCE)
  consume(add_subdirectory ${WORK}/add-subdirectory -DJB_SOURCE_DIR=${SOURCE}
    -DBUILD_SHARED_LIBS=${SHARED} -DJB_VULKAN=${VULKAN})
endif()

message(STATUS "package: all consumers ran")
