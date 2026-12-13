# jb-view's tests (tools/jb-view/CMakeLists.txt): commands run in turn, then
# what they wrote compared.
#
#   cmake -DDIR=<directory> [-DSTATUS=N|N...] [-DOUTPUT=REGEX] [-DOUTPUT_K=REGEX]
#         [-DSAME=A|B|...] [-DSAME_TEXT=A|B|...] [-DIGNORE=REGEX] [-DJSON=PYTHON]
#         [-DSTDOUT_FILE=FILE] -P check.cmake -- COMMAND... [--then COMMAND...]...
#
# DIR is emptied first, so that nothing a run before left there can pass
# for this run's output: the commands write their outputs into it. Each
# COMMAND (with CMAKE_CROSSCOMPILING_EMULATOR first where there is one, as
# the caller gives it) runs in turn, and its stdout is kept in
# DIR/stdout-K.txt, K counting from 0 (or, with STDOUT_FILE, written there
# instead, such as /dev/full). STATUS is the exit status each must give,
# in order, "|" separated (one for all; default 0). OUTPUT must match the
# output of every command (stdout and stderr together), OUTPUT_K that of
# command K. SAME names pairs of files, "|" separated, that must be byte
# for byte the same; SAME_TEXT pairs of text files that must be the same
# but for the lines IGNORE matches (a report's backend). JSON, a python3,
# checks that each command's stdout is valid JSON (python3 -I -m
# json.tool).
cmake_minimum_required(VERSION 3.24)

if(NOT DEFINED DIR)
  message(FATAL_ERROR "check.cmake: -DDIR is required")
endif()
file(REMOVE_RECURSE "${DIR}")
file(MAKE_DIRECTORY "${DIR}")
if(NOT DEFINED STATUS)
  set(STATUS 0)
endif()
string(REPLACE "|" ";" _status "${STATUS}")

# The commands after "--", split at "--then".
set(_cmds 0)
set(_cmd_0)
set(_on 0)
math(EXPR _last "${CMAKE_ARGC} - 1")
foreach(_i RANGE ${_last})
  if(_on)
    if("${CMAKE_ARGV${_i}}" STREQUAL "--then")
      math(EXPR _cmds "${_cmds} + 1")
      set(_cmd_${_cmds})
    else()
      string(REPLACE ";" "\\;" _arg "${CMAKE_ARGV${_i}}")
      list(APPEND _cmd_${_cmds} "${_arg}")
    endif()
  elseif("${CMAKE_ARGV${_i}}" STREQUAL "--")
    set(_on 1)
  endif()
endforeach()
if(NOT _cmd_0)
  message(FATAL_ERROR "check.cmake: no command after --")
endif()

foreach(_k RANGE ${_cmds})
  list(LENGTH _status _n)
  if(_k LESS _n)
    list(GET _status ${_k} _want)
  else()
    list(GET _status -1 _want)
  endif()
  if(DEFINED STDOUT_FILE)
    execute_process(COMMAND ${_cmd_${_k}} RESULT_VARIABLE _rc OUTPUT_FILE "${STDOUT_FILE}"
                    ERROR_VARIABLE _err)
    set(_out "")
  else()
    execute_process(COMMAND ${_cmd_${_k}} RESULT_VARIABLE _rc OUTPUT_VARIABLE _out
                    ERROR_VARIABLE _err)
  endif()
  file(WRITE "${DIR}/stdout-${_k}.txt" "${_out}")
  message("check.cmake: command ${_k}: ${_cmd_${_k}}\n${_out}${_err}")
  if(NOT "${_rc}" STREQUAL "${_want}")
    message(FATAL_ERROR "check.cmake: command ${_k} exited with ${_rc}, and ${_want} is required")
  endif()
  if(DEFINED OUTPUT AND NOT "${_out}${_err}" MATCHES "${OUTPUT}")
    message(FATAL_ERROR "check.cmake: command ${_k}'s output does not match: ${OUTPUT}")
  endif()
  if(DEFINED OUTPUT_${_k} AND NOT "${_out}${_err}" MATCHES "${OUTPUT_${_k}}")
    message(FATAL_ERROR "check.cmake: command ${_k}'s output does not match: ${OUTPUT_${_k}}")
  endif()
  if(DEFINED JSON)
    execute_process(COMMAND "${JSON}" -I -m json.tool "${DIR}/stdout-${_k}.txt"
                    RESULT_VARIABLE _rc OUTPUT_QUIET ERROR_VARIABLE _jerr)
    if(NOT _rc EQUAL 0)
      message(FATAL_ERROR "check.cmake: command ${_k}'s output is not valid JSON: ${_jerr}")
    endif()
  endif()
endforeach()

if(DEFINED SAME)
  string(REPLACE "|" ";" _same "${SAME}")
  list(LENGTH _same _n)
  math(EXPR _odd "${_n} % 2")
  if(_n EQUAL 0 OR _odd)
    message(FATAL_ERROR "check.cmake: SAME needs pairs of files")
  endif()
  math(EXPR _pairs "${_n} / 2 - 1")
  foreach(_p RANGE ${_pairs})
    math(EXPR _a "${_p} * 2")
    math(EXPR _b "${_p} * 2 + 1")
    list(GET _same ${_a} _fa)
    list(GET _same ${_b} _fb)
    if(NOT EXISTS "${_fa}" OR NOT EXISTS "${_fb}")
      message(FATAL_ERROR "check.cmake: ${_fa} or ${_fb} was not written")
    endif()
    execute_process(COMMAND ${CMAKE_COMMAND} -E compare_files "${_fa}" "${_fb}"
                    RESULT_VARIABLE _differ)
    file(SHA256 "${_fa}" _ha)
    file(SHA256 "${_fb}" _hb)
    if(NOT _differ EQUAL 0)
      message(FATAL_ERROR "check.cmake: ${_fa} (SHA-256 ${_ha}) and ${_fb} (${_hb}) differ")
    endif()
    message("check.cmake: ${_fa} and ${_fb} are the same, SHA-256 ${_ha}")
  endforeach()
endif()

if(DEFINED SAME_TEXT)
  string(REPLACE "|" ";" _same "${SAME_TEXT}")
  list(LENGTH _same _n)
  math(EXPR _odd "${_n} % 2")
  if(_n EQUAL 0 OR _odd)
    message(FATAL_ERROR "check.cmake: SAME_TEXT needs pairs of files")
  endif()
  math(EXPR _pairs "${_n} / 2 - 1")
  foreach(_p RANGE ${_pairs})
    math(EXPR _a "${_p} * 2")
    math(EXPR _b "${_p} * 2 + 1")
    list(GET _same ${_a} _fa)
    list(GET _same ${_b} _fb)
    file(READ "${_fa}" _ta)
    file(READ "${_fb}" _tb)
    if(DEFINED IGNORE)
      string(REGEX REPLACE "[^\n]*${IGNORE}[^\n]*\n" "" _ta "${_ta}")
      string(REGEX REPLACE "[^\n]*${IGNORE}[^\n]*\n" "" _tb "${_tb}")
    endif()
    if(_ta STREQUAL "")
      message(FATAL_ERROR "check.cmake: ${_fa} is empty")
    endif()
    if(NOT _ta STREQUAL _tb)
      message(FATAL_ERROR "check.cmake: ${_fa} and ${_fb} differ (but for lines matching ${IGNORE})")
    endif()
    message("check.cmake: ${_fa} and ${_fb} are the same but for lines matching ${IGNORE}")
  endforeach()
endif()
