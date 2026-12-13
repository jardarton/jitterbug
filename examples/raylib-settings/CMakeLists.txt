# examples/raylib-settings: first-light's scene in a raylib window, with a
# settings menu drawn by raygui (README.md here).
#   raylib-settings      the window; --self-test tests the settings layer
#                        without one (selftest.c), as the test
#                        raylib_settings does; --gl-test the composite's
#                        pixels in a hidden window (raylib_settings_gl)
# Built when raylib 6 (its CMake package) and raygui.h 5.0 or later are
# found (cmake/raylib.cmake) and jitterbug_vk is built (the menu lists its
# devices); not for emscripten.
# The scene is first-light's own (first_light_scene), not a copy.
# Everything but raygui's implementation is strict C99.

if(EMSCRIPTEN)
  return()
endif()
if(NOT TARGET jitterbug_vk)
  message(STATUS "jitterbug_vk not built: not building raylib-settings")
  return()
endif()
include(${PROJECT_SOURCE_DIR}/cmake/raylib.cmake)
jb_find_raylib(_rs_raylib)
if(NOT _rs_raylib)
  message(STATUS "${_rs_raylib_WHY}: not building raylib-settings")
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

add_executable(raylib-settings main.c settings.c selftest.c composite.c)
target_link_libraries(raylib-settings PRIVATE first_light_scene jitterbug_vk jb_raygui)
jb_raylib_c99(raylib-settings)

# The settings layer, without a window: on lavapipe with validation where
# the tests have it (the environment of the other Vulkan tests), where at
# least one frame must be compared on Vulkan (--require-vulkan); otherwise
# on whatever Vulkan there is, or none (the fallback's paths).
if(JB_TESTS)
  if(COMMAND jb_vk_force_tests)
    add_test(NAME raylib_settings COMMAND raylib-settings --self-test --require-vulkan)
  else()
    add_test(NAME raylib_settings COMMAND raylib-settings --self-test)
  endif()
  set_tests_properties(raylib_settings PROPERTIES
    FAIL_REGULAR_EXPRESSION "Vulkan validation error")
  # The composite drawn by OpenGL and its pixels checked, in a hidden
  # window: skipped where no window opens (no display), as in nix develop
  # without one; the flake's package runs it under Xvfb.
  add_test(NAME raylib_settings_gl COMMAND raylib-settings --gl-test)
  set_tests_properties(raylib_settings_gl PROPERTIES SKIP_RETURN_CODE 77)
  if(COMMAND jb_vk_force_tests)
    get_property(_rs_env GLOBAL PROPERTY JB_VK_TEST_ENV)
    get_property(_rs_mod GLOBAL PROPERTY JB_VK_TEST_ENV_MOD)
    set_tests_properties(raylib_settings PROPERTIES LABELS vk ENVIRONMENT "${_rs_env}")
    if(_rs_mod)
      set_tests_properties(raylib_settings PROPERTIES ENVIRONMENT_MODIFICATION "${_rs_mod}")
    endif()
  endif()
endif()
