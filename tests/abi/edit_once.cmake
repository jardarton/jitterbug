# edit_once(<text variable> <regex> <to> <what>): in the variable's text,
# what the regex matches becomes <to>. It must match exactly once, so that
# a test which plants a change in a header stops when the header no longer
# has what it means to change. A prototype's regex must leave room between
# its return type and its name, for a calling convention.
function(edit_once var regex to what)
  set(_text "${${var}}")
  string(REGEX MATCH "${regex}" _found "${_text}")
  if(_found STREQUAL "")
    message(FATAL_ERROR "${what}: nothing matches \"${regex}\"")
  endif()
  string(FIND "${_text}" "${_found}" _at)
  string(LENGTH "${_found}" _length)
  string(SUBSTRING "${_text}" 0 ${_at} _before)
  math(EXPR _at "${_at} + ${_length}")
  string(SUBSTRING "${_text}" ${_at} -1 _after)
  if(_after MATCHES "${regex}")
    message(FATAL_ERROR "${what}: \"${regex}\" matches more than once")
  endif()
  set(${var} "${_before}${to}${_after}" PARENT_SCOPE)
endfunction()
