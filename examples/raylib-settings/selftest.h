/* raylib-settings --self-test (selftest.c): the settings layer without a
   window; require_vulkan: fail unless a frame was compared on Vulkan. The
   exit status. */
#ifndef RAYLIB_SETTINGS_SELFTEST_H
#define RAYLIB_SETTINGS_SELFTEST_H

int rs_self_test(int require_vulkan);

#endif
