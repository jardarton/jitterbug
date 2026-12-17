# What a built or installed library needs from elsewhere (cmake -P):
#   -DLIB=<library file> -DTYPE=SHARED_LIBRARY|STATIC_LIBRARY -DNM=<nm>
#   -DROLE=core|vk [-DREADELF=<readelf>] [-DOTOOL=<otool>]
# It shows that jitterbug never depends on Vulkan and that the Vulkan
# backend only opens it (include/jitterbug_vk.h):
#   core, libjitterbug no Vulkan function, nothing of jitterbug_vk
#                      (jb_vulkan, jbi_vk_*) and no dlopen among its
#                      undefined symbols; shared, no libvulkan nor
#                      libjitterbug_vk among the libraries it needs
#                      (readelf's NEEDED)
#   vk, libjitterbug_vk  no Vulkan function among its undefined symbols (it
#                      calls them through tables it fills from the loader
#                      it opens); shared, no libvulkan among what it needs
# For ELF libraries: NEEDED is read where readelf is given; for Mach-O
# (macOS) the libraries a dylib loads (otool -l's LC_*_DYLIB but its own
# LC_ID_DYLIB), for which otool is required, and the undefined symbols
# without their leading underscore (nm lists them as " U _name" with no
# flags).
if(NOT LIB OR NOT TYPE OR NOT NM OR NOT ROLE MATCHES "^(core|vk)$")
  message(FATAL_ERROR "set LIB, TYPE, NM and ROLE (core or vk)")
endif()
if(CMAKE_HOST_APPLE AND TYPE STREQUAL "SHARED_LIBRARY" AND NOT OTOOL)
  message(FATAL_ERROR "set OTOOL (otool or llvm-otool) to read what ${LIB} loads")
endif()
get_filename_component(_name "${LIB}" NAME)
set(_vk OFF)
if(ROLE STREQUAL "vk")
  set(_vk ON)
endif()

set(_nm_flags --undefined-only)
if(CMAKE_HOST_APPLE)
  set(_nm_flags "")
elseif(TYPE STREQUAL "SHARED_LIBRARY")
  set(_nm_flags -D --undefined-only)
endif()
execute_process(COMMAND "${NM}" ${_nm_flags} "${LIB}" OUTPUT_VARIABLE _out RESULT_VARIABLE _rc)
if(NOT _rc EQUAL 0)
  message(FATAL_ERROR "${NM} ${_nm_flags} failed on ${LIB}")
endif()
string(REPLACE "\n" ";" _lines "${_out}")
set(_bad "")
foreach(_l ${_lines})
  if(CMAKE_HOST_APPLE)
    if(NOT _l MATCHES " U _([^ ]+)$")
      continue()
    endif()
  elseif(NOT _l MATCHES " U ([^ @]+)")
    continue()
  endif()
  set(_sym "${CMAKE_MATCH_1}")
  if(_sym MATCHES "^vk[A-Z]")
    list(APPEND _bad "${_sym}")
  elseif(NOT _vk AND _sym MATCHES "^(jb_vulkan|jbi_vk_.*|dlopen|dlsym)$")
    list(APPEND _bad "${_sym}")
  endif()
endforeach()
list(REMOVE_DUPLICATES _bad)
if(_bad)
  message(FATAL_ERROR "${LIB} refers to ${_bad}")
endif()

set(_needed "")
if(TYPE STREQUAL "SHARED_LIBRARY" AND READELF)
  execute_process(COMMAND "${READELF}" -d "${LIB}" OUTPUT_VARIABLE _out RESULT_VARIABLE _rc)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "${READELF} -d failed on ${LIB}")
  endif()
  string(REGEX MATCHALL "\\(NEEDED\\)[^\n]*\\[[^]\n]+\\]" _entries "${_out}")
  foreach(_e ${_entries})
    string(REGEX REPLACE ".*\\[([^]]+)\\]" "\\1" _lib "${_e}")
    list(APPEND _needed "${_lib}")
    if(_lib MATCHES "vulkan" OR (NOT _vk AND _lib MATCHES "jitterbug_vk"))
      message(FATAL_ERROR "${LIB} needs ${_lib}")
    endif()
  endforeach()
endif()
if(TYPE STREQUAL "SHARED_LIBRARY" AND OTOOL)
  execute_process(COMMAND "${OTOOL}" -l "${LIB}" OUTPUT_VARIABLE _out RESULT_VARIABLE _rc)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "${OTOOL} -l failed on ${LIB}")
  endif()
  string(REGEX MATCHALL
    "cmd LC_(LOAD_DYLIB|LOAD_WEAK_DYLIB|REEXPORT_DYLIB|LAZY_LOAD_DYLIB|LOAD_UPWARD_DYLIB)\n[^\n]*\n *name [^\n]+ \\(offset"
    _entries "${_out}")
  foreach(_e ${_entries})
    string(REGEX REPLACE ".*name ([^\n]+) \\(offset$" "\\1" _lib "${_e}")
    list(APPEND _needed "${_lib}")
    if(_lib MATCHES "vulkan|MoltenVK" OR (NOT _vk AND _lib MATCHES "jitterbug_vk"))
      message(FATAL_ERROR "${LIB} needs ${_lib}")
    endif()
  endforeach()
endif()
list(JOIN _needed ", " _needed)
if(_needed STREQUAL "")
  set(_needed "not read")
endif()
message(STATUS "libdeps: ${_name} refers to no Vulkan function; needs: ${_needed}")
