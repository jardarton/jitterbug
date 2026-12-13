# jb-view's tests (tools/jb-view/CMakeLists.txt, jb_view_show*): show
# --self-test run, then each view it saved checked again from outside: the
# png command it printed for it, run as a process, must write the saved
# file's bytes, and the inspect command it printed must report the pixel
# pinned as the save did (the readout's line, inspect --at's). With JSON, a
# python3, each saved view's JSON is read back and compared with inspect
# --json's (show_json_check.py).
#
#   cmake -DJV=<jb-view> [-DEMU=<emulator>] -DDIR=<directory> [-DOUTPUT=REGEX]
#         [-DJSON=<python3>] [-DLINK=<path> -DLINK_TARGET=<path>]
#         -P show_check.cmake -- ARGS...
#
# ARGS are show --self-test's after the verb (the files, -o DIR/... and
# any switches). DIR is emptied first. The commands' "jb-view" is JV,
# after EMU where there is one (Node). OUTPUT must match the self-test's
# output.
cmake_minimum_required(VERSION 3.24)

file(REMOVE_RECURSE "${DIR}")
file(MAKE_DIRECTORY "${DIR}")
# LINK: a symbolic link made first, to LINK_TARGET (the self-test looks for
# BASE-link.json).
if(DEFINED LINK)
  file(CREATE_LINK "${LINK_TARGET}" "${LINK}" SYMBOLIC)
endif()
set(_args)
set(_on 0)
math(EXPR _last "${CMAKE_ARGC} - 1")
foreach(_i RANGE ${_last})
  if(_on)
    list(APPEND _args "${CMAKE_ARGV${_i}}")
  elseif("${CMAKE_ARGV${_i}}" STREQUAL "--")
    set(_on 1)
  endif()
endforeach()

execute_process(COMMAND ${EMU} ${JV} show --self-test ${_args}
  RESULT_VARIABLE _rc OUTPUT_VARIABLE _out ERROR_VARIABLE _err)
message("show_check.cmake: show --self-test ${_args}\n${_out}${_err}")
if(NOT _rc EQUAL 0)
  message(FATAL_ERROR "show_check.cmake: show --self-test exited with ${_rc}")
endif()
if(DEFINED OUTPUT AND NOT "${_out}${_err}" MATCHES "${OUTPUT}")
  message(FATAL_ERROR "show_check.cmake: the self-test's output does not match: ${OUTPUT}")
endif()
file(WRITE "${DIR}/stdout.txt" "${_out}")
if(DEFINED JSON)
  execute_process(COMMAND "${JSON}" -I ${CMAKE_CURRENT_LIST_DIR}/show_json_check.py
      "${DIR}/stdout.txt" ${EMU} ${JV}
    RESULT_VARIABLE _rc OUTPUT_VARIABLE _o ERROR_VARIABLE _e)
  message("${_o}${_e}")
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "show_check.cmake: the saved views' JSON (show_json_check.py)")
  endif()
endif()

# Each save: "saved PATH: ...", then "at (X, Y): ..." for a pixel pinned,
# then the png and the inspect commands.
string(REPLACE ";" "\;" _out "${_out}")
string(REPLACE "\n" ";" _lines "${_out}")
set(_saved "")
set(_at "")
set(_count 0)
foreach(_line IN LISTS _lines)
  if(_line MATCHES "^saved (.*): [0-9]+ x [0-9]+, ")
    set(_saved "${CMAKE_MATCH_1}")
    set(_at "")
  elseif(_saved AND _line MATCHES "^at \\(")
    set(_at "${_line}")
  elseif(_saved AND _line MATCHES "^jb-view png (.*)$")
    set(_line1 "${CMAKE_MATCH_1}")
    separate_arguments(_cmd UNIX_COMMAND "${_line1}")
    # The saved file aside (the self-test's round trips put it there).
    string(REGEX REPLACE "\\.png$" ".saved.png" _kept "${_saved}")
    if(EXISTS "${_kept}")
      file(REMOVE "${_saved}")
    else()
      file(RENAME "${_saved}" "${_kept}")
    endif()
    execute_process(COMMAND ${EMU} ${JV} png ${_cmd} RESULT_VARIABLE _rc OUTPUT_VARIABLE _o
      ERROR_VARIABLE _e)
    if(NOT _rc EQUAL 0)
      message(FATAL_ERROR "show_check.cmake: jb-view png ${_line1}: status ${_rc}\n${_o}${_e}")
    endif()
    execute_process(COMMAND ${CMAKE_COMMAND} -E compare_files "${_saved}" "${_kept}"
      RESULT_VARIABLE _differ)
    if(NOT _differ EQUAL 0)
      message(FATAL_ERROR "show_check.cmake: jb-view png ${_line1}: not the bytes saved (${_kept})")
    endif()
    message("show_check.cmake: the same bytes: ${_saved}")
    math(EXPR _count "${_count} + 1")
  elseif(_saved AND _line MATCHES "^jb-view inspect (.*)$")
    separate_arguments(_cmd UNIX_COMMAND "${CMAKE_MATCH_1}")
    execute_process(COMMAND ${EMU} ${JV} inspect ${_cmd} RESULT_VARIABLE _rc OUTPUT_VARIABLE _o
      ERROR_VARIABLE _e)
    if(NOT _rc EQUAL 0)
      message(FATAL_ERROR "show_check.cmake: jb-view inspect ${CMAKE_MATCH_1}: status ${_rc}\n${_o}${_e}")
    endif()
    if(_at AND _line MATCHES " --at ")
      string(FIND "${_o}" "${_at}\n" _where)
      if(_where LESS 0)
        message(FATAL_ERROR "show_check.cmake: jb-view inspect ${CMAKE_MATCH_1} does not report \"${_at}\":\n${_o}")
      endif()
      message("show_check.cmake: inspect reports ${_at}")
    endif()
    set(_saved "")
  endif()
endforeach()
if(_count EQUAL 0)
  message(FATAL_ERROR "show_check.cmake: the self-test saved nothing")
endif()
message("show_check.cmake: ${_count} saved views drawn again from their commands")
