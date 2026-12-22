# abi_layout fails a header that breaks programs already compiled (cmake -P):
#   -DBITE=<name, below> -DSOURCE=<the repository> -DWORK=<scratch directory>
#   -DCC=<C or C++ compiler> -DUNIT=<abi_layout.c or abi_layout_cxx.cpp>
# The headers are copied to WORK, where the test must compile; then the
# bite is made in the copy, and the compiler must refuse the test with the
# message of the check meant to catch it.
file(REMOVE_RECURSE "${WORK}")
file(COPY "${SOURCE}/include" DESTINATION "${WORK}")
file(GLOB _core "${SOURCE}/src/core/*.h")
file(COPY ${_core} DESTINATION "${WORK}/src/core")

set(_std -std=c11)
if(UNIT MATCHES "\\.cpp$")
  set(_std -std=c++11)
endif()
function(compile rc out)
  execute_process(COMMAND ${CMAKE_COMMAND} -E env LC_ALL=C "${CC}" ${_std} -fsyntax-only
      -Werror=missing-field-initializers -Werror=switch "-I${WORK}/include" "-I${WORK}/src"
      "${SOURCE}/tests/${UNIT}"
    RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _out)
  set(${rc} "${_rc}" PARENT_SCOPE)
  set(${out} "${_out}" PARENT_SCOPE)
endfunction()
include("${CMAKE_CURRENT_LIST_DIR}/edit_once.cmake")
# edit(<header> <regex> <to>): the one match in WORK's copy becomes to.
function(edit header regex to)
  file(READ "${WORK}/${header}" _text)
  edit_once(_text "${regex}" "${to}" "${BITE}, ${header}")
  file(WRITE "${WORK}/${header}" "${_text}")
endfunction()

compile(_rc _out)
if(NOT _rc EQUAL 0)
  message(FATAL_ERROR "${UNIT} does not compile against the headers as they are:\n${_out}")
endif()

if(BITE STREQUAL "tail_field")
  # Fits jb_mesh_draw's 4 bytes of tail padding on 64-bit targets: no size
  # and no offset changes, and only the full initialiser sees it.
  edit(include/jitterbug.h "    int subdivision;\n} jb_mesh_draw;"
    "    int subdivision;\n    int later;\n} jb_mesh_draw;")
  # Clang; GCC for C; GCC for C++.
  set(_expect "missing (field 'later' initializer|initializer for field 'later'|initializer for member 'jb_mesh_draw::later')")
elseif(BITE STREQUAL "field_type")
  edit(include/jitterbug.h "    uint32_t tint;\n    int subdivision;"
    "    int tint;\n    int subdivision;")
  set(_expect "the type of jb_mesh_draw\\.tint")
elseif(BITE STREQUAL "blend_values")
  edit(include/jitterbug.h "JB_BLEND_HALF = 1," "JB_BLEND_HALF = 2,")
  edit(include/jitterbug.h "JB_BLEND_ADD = 2," "JB_BLEND_ADD = 1,")
  set(_expect "the value of JB_BLEND_HALF")
elseif(BITE STREQUAL "sixth_result")
  edit(include/jitterbug.h "JB_ERROR_DEVICE_LOST = 4 " "JB_ERROR_DEVICE_LOST = 4, JB_ERROR_LATER = 5 ")
  set(_expect "enumeration value '?JB_ERROR_LATER'? not handled in switch")
elseif(BITE STREQUAL "signature")
  edit(include/jitterbug.h "jb_draw_mesh_ex\\(jb_context \\*jb,[ \n]+const jb_mesh_draw \\*draw\\)"
    "jb_draw_mesh_ex(jb_context *jb, jb_mesh_draw *draw)")
  set(_expect "the signature of jb_draw_mesh_ex")
elseif(BITE STREQUAL "handshake")
  edit(src/core/config.h "struct jb_backend_request {" "struct jb_backend_request {\n    int first;")
  set(_expect "the offset of request\\.version")
else()
  message(FATAL_ERROR "no bite ${BITE}")
endif()
compile(_rc _out)
if(_rc EQUAL 0)
  message(FATAL_ERROR "${BITE}: ${UNIT} compiled, and should not have")
endif()
if(NOT _out MATCHES "${_expect}")
  message(FATAL_ERROR "${BITE}: refused, but not with \"${_expect}\":\n${_out}")
endif()
message(STATUS "${BITE}: refused with \"${CMAKE_MATCH_0}\"")
