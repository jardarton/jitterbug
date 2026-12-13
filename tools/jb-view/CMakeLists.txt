# tools/jb-view: a .jbm mesh or a .jbt texture drawn without a window, and
# written as PNGs (png, sheet) or reported on (inspect); jb-view.c says what
# each file does and `jb-view --help` how to use it. Strict C99 against
# <jitterbug.h> and the .jbm header's layout (src/api/formats.h), with
# jitterbug_vk where the Vulkan backend is built (--backend vulkan). Built
# with JB_TOOLS, and with JB_TESTS for its tests; added after tests/ so that
# its Vulkan test can use jb_vk_force_tests.
add_executable(jb-view jb-view.c view.c inspect.c sheet.c image.c)
target_link_libraries(jb-view PRIVATE jb_tools)
set_target_properties(jb-view PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(NOT MSVC)
  target_compile_options(jb-view PRIVATE -pedantic-errors)
endif()
# sqrtf.
if(UNIX AND NOT APPLE)
  target_link_libraries(jb-view PRIVATE m)
endif()
if(TARGET jitterbug_vk)
  target_link_libraries(jb-view PRIVATE jitterbug_vk)
  target_compile_definitions(jb-view PRIVATE JB_VIEW_VK)
endif()
if(EMSCRIPTEN)
  # With JB_WASM_THREADS, the Workers of the programs run under Node.
  target_link_options(jb-view PRIVATE ${JB_WASM_NODE_POOL})
endif()
jb_install_tool(jb-view)

