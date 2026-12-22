# What the built library shows the world (cmake -P):
#   -DLIB=<library file> -DTYPE=SHARED_LIBRARY|STATIC_LIBRARY -DNM=<nm>
#   -DHEADER=<include/jitterbug.h> [-DMACRO=JB_API] [-DMIN=10]
#   [-DABSENT=<symbol>;...]   symbols it must not define
#   [-DSANITIZED=ON]          the sanitizer build (below)
#   [-DSYMBOLS=<file>]        the functions the ABI has, a name a line
#   [-DIMPORTS=<file>]        what it takes from libjitterbug, the same
#   [-DOBJDUMP=<objdump>]     required for a Windows DLL
# and for the Vulkan backend's library, jitterbug_vk:
#   -DHEADER=<include/jitterbug_vk.h> -DMACRO=JB_VK_API -DMIN=3
#
# SYMBOLS (tests/abi/*.symbols) is checked in, so that the API cannot
# change unnoticed: the header must declare exactly its functions. A name
# leaves it only with an ABI break; a new function is added to it.
# IMPORTS (tests/abi/jitterbug_vk.imports) is every jb_ or jbi_ symbol a
# shared library may leave undefined, exactly: the backend's handshake with
# another release's core only refuses it politely while the backend needs
# nothing that core might lack. A static library's are not checked: it
# takes the core's internals from libjitterbug.a.
#
# The functions the header declares with MACRO (JB_API) are the API, at
# least MIN of them. A shared library must export exactly those (its
# dynamic symbol table defines nothing else); a static one must define
# every one of them and hold no writable data (no D, d, B or b symbols:
# the library keeps no global state). In the sanitizer build,
# AddressSanitizer's own globals are not the library's, nor are the
# copies of local initialisers it makes the compiler keep in read-only
# data (__const.<function>.<variable>, a name C cannot spell, in
# .data.rel.ro or __DATA,__const when they hold pointers), which other
# builds build on the stack (or on macOS keep under a label of the
# compiler's own: jb_nm); nor, on macOS, are the source locations of
# UndefinedBehaviorSanitizer's checks (which it writes as it reports;
# jb_nm). Every other build has no writable data at all. The section
# symbols are not data either: ELF's .bss and .data.
#
# On macOS (Mach-O) nm's lines are made like ELF's, and the compilers'
# own labels left out (jb_nm, below). A Windows DLL's exports and imports
# are read from its PE tables with objdump -p, not from its symbol table,
# which the loader does not use.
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

# The checked-in list against the header, in every build.
if(SYMBOLS)
  file(STRINGS "${SYMBOLS}" _listed)
  list(SORT _listed)
  set(_gone ${_listed})
  list(REMOVE_ITEM _gone ${_api})
  if(_gone)
    message(FATAL_ERROR "${HEADER} no longer declares ${_gone}, listed in ${SYMBOLS}")
  endif()
  set(_new ${_api})
  list(REMOVE_ITEM _new ${_listed})
  if(_new)
    message(FATAL_ERROR "${HEADER} declares ${_new}, not listed in ${SYMBOLS}")
  endif()
endif()

set(_dll OFF)
if(LIB MATCHES "\\.dll$")
  set(_dll ON)
  if(NOT OBJDUMP)
    message(FATAL_ERROR "set OBJDUMP to read ${LIB}")
  endif()
  execute_process(COMMAND "${OBJDUMP}" -p "${LIB}" OUTPUT_VARIABLE _pe RESULT_VARIABLE _rc)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "${OBJDUMP} -p failed on ${LIB}")
  endif()
  # Brackets would keep CMake from splitting the lines into a list.
  string(REGEX REPLACE "[][;]" " " _pe "${_pe}")
endif()

# jb_exports(<out>): the names a shared library exports. A DLL's are the
# rows of its export name table, "\t[ 0] +base[ 1]  0000 jb_vulkan"; the
# address table's, "[ 0] +base[ 1] 00012a20 Export RVA", have no hint, and
# an export by ordinal alone has no row but is counted, so the two tables
# must be as long as each other.
function(jb_exports out)
  set(_names "")
  if(_dll)
    set(_a 0)
    string(REPLACE "\n" ";" _lines "${_pe}")
    foreach(_l ${_lines})
      if(_l MATCHES "^\t *[0-9]+ +\\+base *[0-9]+ +[0-9a-f]+ (.*[^ \r])")
        if(CMAKE_MATCH_1 STREQUAL "Export RVA")
          math(EXPR _a "${_a} + 1")
        else()
          list(APPEND _names "${CMAKE_MATCH_1}")
        endif()
      endif()
    endforeach()
    list(LENGTH _names _n)
    if(NOT _a EQUAL _n)
      message(FATAL_ERROR "${LIB} exports ${_a} addresses under ${_n} names: ${_names}")
    endif()
  else()
    jb_nm(_out ON)
    string(REPLACE "\n" ";" _lines "${_out}")
    foreach(_l ${_lines})
      if(_l MATCHES "^[0-9a-fA-F]* *[A-Za-z] ([^ ]+)$")
        list(APPEND _names ${CMAKE_MATCH_1})
      endif()
    endforeach()
  endif()
  list(SORT _names)
  set(${out} "${_names}" PARENT_SCOPE)
endfunction()

# jb_imports(<out>): the jb_ and jbi_ names a shared library leaves for
# another to define; a DLL's, everything it imports from libjitterbug.dll
# (or jitterbug.dll), "\t00094490  <none>  0000  jb_backend" under its
# "DLL Name:". One by number, "\t00006050     85  <none> <none>", is
# "ordinal-85", which no list has: only names are kept between releases.
function(jb_imports out)
  set(_names "")
  if(_dll)
    string(REPLACE "\n" ";" _lines "${_pe}")
    set(_from "")
    foreach(_l ${_lines})
      if(_l MATCHES "DLL Name: *([^ \r]+)")
        set(_from "${CMAKE_MATCH_1}")
      elseif(_from MATCHES "^(lib)?jitterbug[^_]*\\.dll$"
             AND _l MATCHES "^\t[0-9a-f]+ +[^ ]+ +[0-9a-f]+ +([^ \r]+)")
        list(APPEND _names "${CMAKE_MATCH_1}")
      elseif(_from MATCHES "^(lib)?jitterbug[^_]*\\.dll$"
             AND _l MATCHES "^\t[0-9a-f]+ +([0-9]+) +<none>")
        list(APPEND _names "ordinal-${CMAKE_MATCH_1}")
      endif()
    endforeach()
  else()
    set(_flags -D --undefined-only)
    if(CMAKE_HOST_APPLE)
      set(_flags -u)
    endif()
    execute_process(COMMAND "${NM}" ${_flags} "${LIB}" OUTPUT_VARIABLE _out RESULT_VARIABLE _rc)
    if(NOT _rc EQUAL 0)
      message(FATAL_ERROR "${NM} ${_flags} failed on ${LIB}")
    endif()
    string(REPLACE "\n" ";" _lines "${_out}")
    foreach(_l ${_lines})
      if(_l MATCHES "^(.* )?${_c}(jbi?_[^ @]+)")
        list(APPEND _names "${CMAKE_MATCH_2}")
      endif()
    endforeach()
  endif()
  list(SORT _names)
  set(${out} "${_names}" PARENT_SCOPE)
endfunction()

# jb_nm(<out> <dynamic>): LIB's defined symbols as nm gives them on ELF,
# "<address> <type> <name>" lines; with <dynamic> ON those of the dynamic
# symbol table alone (nm -D), what a shared library exports. On macOS
# (Mach-O) they are made from nm -m, which names each symbol's segment and
# section (or absolute, common) and says whether it is external
# (exported): type D for any data (__DATA: __data, __bss, __common and
# __const, the last the counterpart of ELF's .data.rel.ro; and common
# symbols), T for code (__TEXT,__text), A for absolute, R for anything
# else; lower case when not external, and only external ones for
# <dynamic>. Names are kept as Mach-O spells them: a C name with its
# leading underscore (_c below), so an assembler's name without it is
# never taken for one. Left out are the labels the compilers make, which
# ELF keeps out of its symbol table, each only as they make it (no
# underscore, not external, in its section): ltmp<n> (clang's at the start
# of each section), the copies of local initialisers kept in
# __DATA,__const in every build (clang's l___const.<function>.<variable>,
# GCC's lC<n>) and, in the sanitizer build, the unnamed source locations
# of UndefinedBehaviorSanitizer's checks (l___unnamed_<n> in __DATA, or
# __MergedGlobals, where LLVM 22 at -O3 merges them).
function(jb_nm out dynamic)
  if(NOT CMAKE_HOST_APPLE)
    set(_flags --defined-only)
    if(dynamic)
      set(_flags -D --defined-only)
    endif()
    execute_process(COMMAND "${NM}" ${_flags} "${LIB}" OUTPUT_VARIABLE _out RESULT_VARIABLE _rc)
    if(NOT _rc EQUAL 0)
      message(FATAL_ERROR "${NM} ${_flags} failed on ${LIB}")
    endif()
    set(${out} "${_out}" PARENT_SCOPE)
    return()
  endif()
  execute_process(COMMAND "${NM}" -m -U "${LIB}" OUTPUT_VARIABLE _out RESULT_VARIABLE _rc)
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "${NM} -m -U failed on ${LIB}")
  endif()
  string(REPLACE "\n" ";" _lines "${_out}")
  set(_made "")
  foreach(_l ${_lines})
    # An archive's member names ("f.o:") and blank lines.
    if(NOT _l MATCHES "^([0-9a-fA-F]+) \\(([^)]+)\\) (.+)$")
      continue()
    endif()
    set(_addr "${CMAKE_MATCH_1}")
    set(_where "${CMAKE_MATCH_2}")
    set(_rest "${CMAKE_MATCH_3}")
    if(NOT _rest MATCHES "^(.* )?([^ ]+)$")
      message(FATAL_ERROR "${NM} -m: cannot read \"${_l}\"")
    endif()
    set(_how "${CMAKE_MATCH_1}")
    set(_name "${CMAKE_MATCH_2}")
    if(_how STREQUAL "non-external "
        AND (_name MATCHES "^ltmp[0-9]+$"
             OR (_where STREQUAL "__DATA,__const" AND _name MATCHES "^(l___const\\..+|lC[0-9]+)$")
             OR (SANITIZED AND _where MATCHES "^__DATA,"
                 AND _name MATCHES "^(l___unnamed_[0-9]+|__MergedGlobals(\\.[0-9]+)?)$")))
      continue()
    endif()
    if(_where MATCHES "^__DATA" OR _where STREQUAL "common")
      set(_type D)
    elseif(_where STREQUAL "__TEXT,__text")
      set(_type T)
    elseif(_where STREQUAL "absolute")
      set(_type A)
    else()
      set(_type R)
    endif()
    if(NOT _how MATCHES "(^| )external ")
      if(dynamic)
        continue()
      endif()
      string(TOLOWER "${_type}" _type)
    endif()
    string(APPEND _made "${_addr} ${_type} ${_name}\n")
  endforeach()
  set(${out} "${_made}" PARENT_SCOPE)
endfunction()

# A C name as the symbol table spells it: with Mach-O's leading underscore.
set(_c "")
if(CMAKE_HOST_APPLE)
  set(_c "_")
endif()
set(_want "")
foreach(_name ${_api})
  list(APPEND _want "${_c}${_name}")
endforeach()

if(TYPE STREQUAL "SHARED_LIBRARY")
  jb_exports(_exported)
  if(NOT _exported STREQUAL _want)
    message(FATAL_ERROR "${LIB} exports\n  ${_exported}\nbut the header declares\n  ${_want}")
  endif()
  message(STATUS "exports: the shared library exports exactly the ${_count} jb_ functions "
                 "the header declares")
  if(IMPORTS)
    file(STRINGS "${IMPORTS}" _allowed)
    list(SORT _allowed)
    jb_imports(_imported)
    set(_new ${_imported})
    list(REMOVE_ITEM _new ${_allowed})
    if(_new)
      message(FATAL_ERROR "${LIB} imports ${_new} from the core, not listed in ${IMPORTS}")
    endif()
    set(_gone ${_allowed})
    list(REMOVE_ITEM _gone "" ${_imported}) # "": there may be none
    if(_gone)
      message(FATAL_ERROR "${LIB} no longer imports ${_gone} from the core, listed in ${IMPORTS}")
    endif()
    message(STATUS "exports: it imports ${_imported} from the core and nothing else")
  endif()
else()
  jb_nm(_out OFF)
  string(REPLACE "\n" ";" _lines "${_out}")
  set(_data "")
  set(_text "")
  foreach(_l ${_lines})
    if(_l MATCHES "^[0-9a-fA-F]+ [BbDd] (.+)$")
      set(_sym "${CMAKE_MATCH_1}")
      if(NOT ((NOT CMAKE_HOST_APPLE AND _sym MATCHES "^\\.(bss|data)$")
              OR _sym MATCHES "^${_c}_+(odr_)?asan"
              OR (SANITIZED AND _sym MATCHES "^${_c}__const\\.")))
        list(APPEND _data "${_sym}")
      endif()
    elseif(_l MATCHES "^[0-9a-fA-F]+ T (${_c}jb_.+)$")
      list(APPEND _text ${CMAKE_MATCH_1})
    endif()
  endforeach()
  if(_data)
    message(FATAL_ERROR "${LIB} holds writable data: ${_data}")
  endif()
  foreach(_name ${_want})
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
  jb_nm(_out OFF)
endif()
foreach(_sym ${ABSENT})
  if(_out MATCHES "[0-9a-fA-F]+ [A-Za-z] ${_c}${_sym}\n")
    message(FATAL_ERROR "${LIB} defines ${_sym}, which it must not")
  endif()
endforeach()
