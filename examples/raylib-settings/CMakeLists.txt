# examples/raylib-settings: first-light's scene in a raylib window, with a
# settings menu drawn by raygui (README.md here).
#   raylib-settings      the window; --self-test goes through every menu
#                        path without one (selftest.c), as the test
#                        raylib_settings does
# Built when raylib 6 (its CMake package) and raygui.h are found and
# jitterbug_vk is built (the menu lists its devices); not for emscripten.
# The scene is first-light's own (first_light_scene), not a copy.
# Everything but raygui's implementation is strict C99.

if(EMSCRIPTEN)
  return()
endif()
if(NOT TARGET jitterbug_vk)
  message(STATUS "jitterbug_vk not built: not building raylib-settings")
  return()
endif()
find_package(raylib 6 CONFIG QUIET)
find_path(RAYGUI_INCLUDE_DIR raygui.h)
if(NOT raylib_FOUND OR NOT RAYGUI_INCLUDE_DIR)
  message(STATUS "raylib 6 or raygui.h not found: not building raylib-settings")
  return()
endif()

function(jb_raylib_c99 target)
  set_target_properties(${target} PROPERTIES
    C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  target_link_libraries(${target} PRIVATE jb_build_flags)
  if(NOT MSVC)
    target_compile_options(${target} PRIVATE -pedantic-errors)
  endif()
endfunction()

# raygui's implementation (header-only, RAYGUI_IMPLEMENTATION), without the
# project's warning flags.
add_library(raylib_settings_gui STATIC raygui.c)
target_include_directories(raylib_settings_gui SYSTEM PUBLIC ${RAYGUI_INCLUDE_DIR})
target_link_libraries(raylib_settings_gui PUBLIC raylib)
set_target_properties(raylib_settings_gui PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON)

add_executable(raylib-settings main.c settings.c selftest.c)
target_link_libraries(raylib-settings PRIVATE first_light_scene jitterbug_vk raylib_settings_gui)
jb_raylib_c99(raylib-settings)

# Every menu path, without a window: on lavapipe with validation where the
# tests have it (the environment of the other Vulkan tests), otherwise on
# whatever Vulkan there is, or none (the fallback's paths).
if(JB_TESTS)
  add_test(NAME raylib_settings COMMAND raylib-settings --self-test)
  set_tests_properties(raylib_settings PROPERTIES
    FAIL_REGULAR_EXPRESSION "Vulkan validation error")
  if(COMMAND jb_vk_force_tests)
    get_property(_rs_env GLOBAL PROPERTY JB_VK_TEST_ENV)
    get_property(_rs_mod GLOBAL PROPERTY JB_VK_TEST_ENV_MOD)
    set_tests_properties(raylib_settings PROPERTIES LABELS vk ENVIRONMENT "${_rs_env}")
    if(_rs_mod)
      set_tests_properties(raylib_settings PROPERTIES ENVIRONMENT_MODIFICATION "${_rs_mod}")
    endif()
  endif()
endif()
