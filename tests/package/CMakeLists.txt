# A project that uses jitterbug (check.cmake), as a user's would:
#   JB_CONSUMER_VERSION=<x.y.z>  find_package(jitterbug x.y), by default,
#                                from CMAKE_PREFIX_PATH: x.y.z is what the
#                                installed header says
#   JB_SOURCE_DIR=<source tree>  through add_subdirectory instead
# It builds consumer.c as C99, and as C++ when there is a C++ compiler.
# JB_CONSUMER_VULKAN=ON: consumer_vk.c too, on the Vulkan backend
# (jitterbug::vulkan: the package's component "vulkan", or the subproject's
# target), which must be there; OFF: it must not be (the component is not
# found, the target not made), and the rest works without it.
# JB_CONSUMER_CORE_ONLY=ON: find_package(jitterbug x.y REQUIRED) alone and
# consumer.c, which must work whatever state the Vulkan backend's files
# are in (check.cmake breaks them), its targets not read.
cmake_minimum_required(VERSION 3.24)
project(jb_consumer LANGUAGES C)

set(JB_SOURCE_DIR "" CACHE PATH "jitterbug's source tree, for add_subdirectory")
option(JB_CONSUMER_VULKAN "Build consumer_vk against jitterbug::vulkan" OFF)
option(JB_CONSUMER_CORE_ONLY "Look up the core alone" OFF)
set(JB_CONSUMER_VERSION "" CACHE STRING "The installed jitterbug's version, for find_package")
if(JB_CONSUMER_VERSION MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)$")
  set(_major ${CMAKE_MATCH_1})
  set(_minor ${CMAKE_MATCH_2})
  set(_patch ${CMAKE_MATCH_3})
  set(_request ${_major}.${_minor})
elseif(NOT JB_SOURCE_DIR)
  message(FATAL_ERROR "JB_CONSUMER_VERSION is \"${JB_CONSUMER_VERSION}\", not x.y.z")
endif()
if(JB_CONSUMER_CORE_ONLY)
  find_package(jitterbug ${_request} REQUIRED)
  if(TARGET jitterbug::vulkan)
    message(FATAL_ERROR "find_package(jitterbug) without the component read its targets")
  endif()
  set(JB_CONSUMER_VULKAN OFF)
elseif(JB_SOURCE_DIR)
  add_subdirectory(${JB_SOURCE_DIR} jitterbug)
  # A subproject builds the libraries alone, and installs nothing.
  foreach(_t test_version jb-tex jb-mesh jb-bench first-light-headless demo-headless
      jb_vk_internal jitterbug_vk_faults)
    if(TARGET ${_t})
      message(FATAL_ERROR "jitterbug as a subproject builds ${_t}")
    endif()
  endforeach()
  if(JB_INSTALL)
    message(FATAL_ERROR "jitterbug as a subproject has JB_INSTALL on")
  endif()
else()
  # The versions a program may ask this one for, and those it may not
  # (CMakeLists.txt, "SameMinorVersion"). Before 1.0 only its own minor
  # version's; from 1.0 every one of its major version up to itself.
  math(EXPR _next_major "${_major} + 1")
  math(EXPR _next_minor "${_minor} + 1")
  math(EXPR _next_patch "${_patch} + 1")
  set(_accepted ${_request} ${_request}.${_patch})
  set(_refused ${_request}.${_next_patch} ${_major}.${_next_minor} ${_next_major}.0)
  if(_major EQUAL 0)
    if(_minor GREATER 0)
      math(EXPR _last_minor "${_minor} - 1")
      list(APPEND _refused 0.${_last_minor})
    endif()
  else()
    math(EXPR _last_major "${_major} - 1")
    list(APPEND _accepted ${_major}.0)
    list(APPEND _refused ${_last_major}.99)
  endif()
  # A refused version resets jitterbug_DIR, so one given is put back before
  # every lookup.
  set(_jb_dir "${jitterbug_DIR}")
  macro(_jb_restore_dir)
    if(_jb_dir)
      set(jitterbug_DIR "${_jb_dir}" CACHE PATH "" FORCE)
    endif()
  endmacro()
  foreach(_v ${_refused})
    _jb_restore_dir()
    find_package(jitterbug ${_v} QUIET)
    if(jitterbug_FOUND)
      message(FATAL_ERROR "find_package(jitterbug ${_v}) accepted ${jitterbug_VERSION}")
    endif()
  endforeach()
  foreach(_v ${_accepted})
    _jb_restore_dir()
    find_package(jitterbug ${_v} QUIET)
    if(NOT jitterbug_FOUND)
      message(FATAL_ERROR "find_package(jitterbug ${_v}) refused ${JB_CONSUMER_VERSION}")
    elseif(NOT jitterbug_VERSION STREQUAL JB_CONSUMER_VERSION)
      message(FATAL_ERROR
        "the package says it is ${jitterbug_VERSION}, its header ${JB_CONSUMER_VERSION}")
    endif()
  endforeach()
  message(STATUS "find_package(jitterbug) accepted ${_accepted} and refused ${_refused}")
  # A component there is no such thing as is refused.
  _jb_restore_dir()
  find_package(jitterbug ${_request} QUIET COMPONENTS no_such_component)
  if(jitterbug_FOUND)
    message(FATAL_ERROR "find_package(jitterbug COMPONENTS no_such_component) succeeded")
  endif()
  _jb_restore_dir()
  if(JB_CONSUMER_VULKAN)
    find_package(jitterbug ${_request} REQUIRED COMPONENTS vulkan)
  else()
    # Without the backend: the component is not found, and asked for as
    # optional it is simply absent.
    find_package(jitterbug ${_request} QUIET COMPONENTS vulkan)
    if(jitterbug_FOUND OR jitterbug_vulkan_FOUND)
      message(FATAL_ERROR "find_package(jitterbug COMPONENTS vulkan) found the backend")
    endif()
    _jb_restore_dir()
    find_package(jitterbug ${_request} REQUIRED OPTIONAL_COMPONENTS vulkan)
  endif()
  message(STATUS "jitterbug ${jitterbug_VERSION} from ${jitterbug_DIR}")
endif()
if(JB_CONSUMER_CORE_ONLY)
elseif(JB_CONSUMER_VULKAN AND NOT TARGET jitterbug::vulkan)
  message(FATAL_ERROR "no jitterbug::vulkan")
elseif(NOT JB_CONSUMER_VULKAN AND TARGET jitterbug::vulkan)
  message(FATAL_ERROR "jitterbug::vulkan, though jitterbug was built without it")
endif()

include(CheckLanguage)
check_language(CXX)
if(CMAKE_CXX_COMPILER)
  enable_language(CXX)
endif()

add_executable(consumer consumer.c)
target_link_libraries(consumer PRIVATE jitterbug::jitterbug)
set_target_properties(consumer PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(CMAKE_CXX_COMPILER)
  add_executable(consumer_cxx consumer.cpp)
  target_link_libraries(consumer_cxx PRIVATE jitterbug::jitterbug)
  set_target_properties(consumer_cxx PROPERTIES
    CXX_STANDARD 11 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
endif()

if(JB_CONSUMER_VULKAN)
  add_executable(consumer_vk consumer_vk.c)
  target_link_libraries(consumer_vk PRIVATE jitterbug::vulkan)
  set_target_properties(consumer_vk PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
  if(CMAKE_CXX_COMPILER)
    add_executable(consumer_vk_cxx consumer_vk.cpp)
    target_link_libraries(consumer_vk_cxx PRIVATE jitterbug::vulkan)
    set_target_properties(consumer_vk_cxx PROPERTIES
      CXX_STANDARD 11 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF)
  endif()
endif()
