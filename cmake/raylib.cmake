# raylib 6 and raygui 5, for the programs with a window that use them
# (examples/raylib-settings, jb-view show): found once, by
#
#   jb_find_raylib(<result-var>)
#
# which sets <result-var> to TRUE when raylib 6 (its CMake package) and
# raygui.h 5.0 or later are found, and not for emscripten, and then makes
# the target jb_raygui: raygui's implementation (header-only,
# RAYGUI_IMPLEMENTATION, cmake/raygui.c), built without the project's
# warning flags, which carries raygui.h's directory and raylib to whatever
# links it. Otherwise FALSE, with <result-var>_WHY saying what is missing.
include_guard(GLOBAL)

function(jb_find_raylib out)
  set(${out} FALSE PARENT_SCOPE)
  if(EMSCRIPTEN)
    set(${out}_WHY "a WebAssembly build" PARENT_SCOPE)
    return()
  endif()
  if(TARGET jb_raygui)
    set(${out} TRUE PARENT_SCOPE)
    return()
  endif()
  find_package(raylib 6 CONFIG QUIET)
  find_path(RAYGUI_INCLUDE_DIR raygui.h)
  if(NOT raylib_FOUND OR NOT RAYGUI_INCLUDE_DIR)
    set(${out}_WHY "raylib 6 or raygui.h not found" PARENT_SCOPE)
    return()
  endif()
  # raygui 5.0's API (its text wrapping, scroll panel and control
  # results): an older raygui.h is passed over, not built against.
  file(STRINGS ${RAYGUI_INCLUDE_DIR}/raygui.h _major REGEX "^#define RAYGUI_VERSION_MAJOR +[0-9]+")
  string(REGEX REPLACE ".* ([0-9]+)$" "\\1" _major "${_major}")
  if(NOT _major MATCHES "^[0-9]+$" OR _major LESS 5)
    set(${out}_WHY "${RAYGUI_INCLUDE_DIR}/raygui.h is older than raygui 5.0" PARENT_SCOPE)
    return()
  endif()
  # Seen from every directory, as jb_raygui is, whichever found it first.
  get_target_property(_global raylib IMPORTED_GLOBAL)
  if(NOT _global)
    set_target_properties(raylib PROPERTIES IMPORTED_GLOBAL TRUE)
  endif()
  add_library(jb_raygui STATIC ${PROJECT_SOURCE_DIR}/cmake/raygui.c)
  target_include_directories(jb_raygui SYSTEM PUBLIC ${RAYGUI_INCLUDE_DIR})
  target_link_libraries(jb_raygui PUBLIC raylib)
  # raygui's title bar height, which raylib-settings lays its menu out by.
  target_compile_definitions(jb_raygui PUBLIC RAYGUI_WINDOWBOX_STATUSBAR_HEIGHT=24)
  set_target_properties(jb_raygui PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)
  set(${out} TRUE PARENT_SCOPE)
endfunction()
