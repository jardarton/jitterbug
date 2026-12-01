# What the built library shows the world (cmake -P):
#   -DLIB=<library file> -DTYPE=SHARED_LIBRARY|STATIC_LIBRARY -DNM=<nm>
#   -DHEADER=<include/jitterbug.h> [-DMACRO=JB_API] [-DMIN=10]
#   [-DABSENT=<symbol>;...]   symbols it must not define
#   [-DSANITIZED=ON]          the sanitizer build (below)
# and for the Vulkan backend's library, jitterbug_vk:
#   -DHEADER=<include/jitterbug_vk.h> -DMACRO=JB_VK_API -DMIN=1
#
# The functions the header declares with MACRO (JB_API) are the API, at
# least MIN of them. A shared library must export exactly those (its
# dynamic symbol table defines nothing else); a static one must define
# every one of them and hold no writable data (no D, d, B or b symbols:
# the library keeps no global state). In the sanitizer build,
# AddressSanitizer's own globals are not the library's, nor are the
# copies of local initialisers it makes the compiler keep in read-only
# data (__const.<function>.<variable>, in .data.rel.ro when they hold
# pointers), which other builds build on the stack.
if(NOT MACRO)
  set(MACRO JB_API)
endif()
if(NOT MIN)
  set(MIN 10)
endif()

file(READ "${HEADER}" _header)
string(REGEX MATCHALL "${MACRO}[^;(]*[ *]jb_[a-z0-9_]+\\(" _decls "${_header}")
set(_api "")
foreach(_d ${_decls})
  string(REGEX MATCH "jb_[a-z0-9_]+\\($" _name "${_d}")
  string(REGEX REPLACE "\\($" "" _name "${_name}")
  list(APPEND _api ${_name})
endforeach()
list(SORT _api)
list(LENGTH _api _count)
if(_count LESS MIN)
  message(FATAL_ERROR "found only ${_count} ${MACRO} declarations in ${HEADER}: ${_api}")
endif()

if(TYPE STREQUAL "SHARED_LIBRARY")
  execute_process(COMMAND "${NM}" -D --defined-only "${LIB}"
    OUTPUT_VARIABLE _out RESULT_VARIABLE _rc)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "${NM} -D failed on ${LIB}")
  endif()
  string(REPLACE "\n" ";" _lines "${_out}")
  set(_exported "")
  foreach(_l ${_lines})
    if(_l MATCHES "^[0-9a-fA-F]* *[A-Za-z] ([^ ]+)$")
      list(APPEND _exported ${CMAKE_MATCH_1})
    endif()
  endforeach()
  list(SORT _exported)
  if(NOT _exported STREQUAL _api)
    message(FATAL_ERROR "${LIB} exports\n  ${_exported}\nbut the header declares\n  ${_api}")
  endif()
  message(STATUS "exports: the shared library exports exactly the ${_count} jb_ functions "
                 "the header declares")
else()
  execute_process(COMMAND "${NM}" --defined-only "${LIB}"
    OUTPUT_VARIABLE _out RESULT_VARIABLE _rc)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "${NM} failed on ${LIB}")
  endif()
  string(REPLACE "\n" ";" _lines "${_out}")
  set(_data "")
  set(_text "")
  foreach(_l ${_lines})
    if(_l MATCHES "^[0-9a-fA-F]+ [BbDd] (.+)$")
      set(_sym "${CMAKE_MATCH_1}")
      if(NOT (_sym MATCHES "^\\.(bss|data)$"
              OR _sym MATCHES "^_+(odr_)?asan"
              OR (SANITIZED AND _sym MATCHES "^__const\\.")))
        list(APPEND _data "${_sym}")
      endif()
    elseif(_l MATCHES "^[0-9a-fA-F]+ T (jb_.+)$")
      list(APPEND _text ${CMAKE_MATCH_1})
    endif()
  endforeach()
  if(_data)
    message(FATAL_ERROR "${LIB} holds writable data: ${_data}")
  endif()
  foreach(_name ${_api})
    if(NOT _name IN_LIST _text)
      message(FATAL_ERROR "${LIB} does not define ${_name}")
    endif()
  endforeach()
  message(STATUS "exports: the static library defines the ${_count} jb_ functions and holds "
                 "no writable data")
endif()
# Symbols it must not define, hidden or not (the symbol table of a shared
# library that is not stripped).
if(ABSENT)
  execute_process(COMMAND "${NM}" --defined-only "${LIB}" OUTPUT_VARIABLE _out RESULT_VARIABLE _rc)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "${NM} failed on ${LIB}")
  endif()
endif()
foreach(_sym ${ABSENT})
  if(_out MATCHES "[0-9a-fA-F]+ [A-Za-z] ${_sym}\n")
    message(FATAL_ERROR "${LIB} defines ${_sym}, which it must not")
  endif()
endforeach()
