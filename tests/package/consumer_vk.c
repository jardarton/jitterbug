/* A program that uses an installed jitterbug's Vulkan backend
 * (tests/package/check.cmake): a context asked for on Vulkan with the
 * fallback, which must be on the backend named on the command line
 * ("vulkan" or "software": what the environment allows), and one forced
 * on Vulkan, which must be made exactly when Vulkan can be had; the
 * devices listed (jb_vulkan_devices: some, one preferred, or none with
 * JB_ERROR_UNSUPPORTED) and the context's (jb_vulkan_context_device: the
 * one it is on, or JB_ERROR_UNSUPPORTED on the software backend); then a
 * fill and one pixel read back on the first. Strict C99, and C++ through
 * consumer_vk.cpp.
 *
 *   consumer_vk vulkan|software */
#include <jitterbug.h>
#include <jitterbug_vk.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    jb_config cfg;
    jb_result r = JB_OK, forced_r = JB_OK;
    jb_context *jb, *forced;
    int want;
    uint16_t pixel = 0;

    if (argc != 2 || (strcmp(argv[1], "vulkan") != 0 && strcmp(argv[1], "software") != 0)) {
        printf("usage: consumer_vk vulkan|software\n");
        return 2;
    }
    want = strcmp(argv[1], "vulkan") == 0 ? JB_BACKEND_VULKAN : JB_BACKEND_SOFTWARE;
    memset(&cfg, 0, sizeof cfg);
    cfg.backend = jb_vulkan;
    forced = jb_create(&cfg, &forced_r);
    cfg.backend_fallback = 1;
    jb = jb_create(&cfg, &r);
    if (!jb) {
        printf("jb_create: %s\n", jb_result_string(r));
        jb_destroy(forced);
        return 1;
    }
    if (jb_backend(jb) != want) {
        printf("on %s, expected %s\n", jb_backend_name(jb), argv[1]);
        jb_destroy(jb);
        jb_destroy(forced);
        return 1;
    }
    if (want == JB_BACKEND_VULKAN ? !forced || jb_backend(forced) != JB_BACKEND_VULKAN
                                  : forced || forced_r != JB_ERROR_UNSUPPORTED) {
        printf("forced onto Vulkan: %s\n", forced ? jb_backend_name(forced)
                                                  : jb_result_string(forced_r));
        jb_destroy(jb);
        jb_destroy(forced);
        return 1;
    }
    jb_destroy(forced);
    /* The devices, and the context's: some (one preferred) and the one it
       is on with Vulkan; none and none without (no loader, or the
       WebAssembly stub). */
    {
        jb_vulkan_device list[8], dev;
        jb_result lr = JB_OK, cr;
        int n = jb_vulkan_devices(list, 8, &lr), preferred = 0, i;

        for (i = 0; i < n && i < 8; ++i)
            preferred += list[i].preferred != 0;
        cr = jb_vulkan_context_device(jb, &dev);
        if (want == JB_BACKEND_VULKAN
                ? lr != JB_OK || n < 1 || preferred != 1 || cr != JB_OK ||
                      strstr(jb_backend_name(jb), dev.name) == NULL
                : lr != JB_ERROR_UNSUPPORTED || n != 0 || cr != JB_ERROR_UNSUPPORTED) {
            printf("devices: %d (%s), %d preferred; the context's: %s\n", n,
                   jb_result_string(lr), preferred, jb_result_string(cr));
            jb_destroy(jb);
            return 1;
        }
    }
    if (jb_vram_fill(jb, 0, 0, 16, 1, JB_RGB(255, 0, 0)) != JB_OK ||
        jb_vram_read(jb, 3, 0, 1, 1, &pixel) != JB_OK || pixel != 0x001f) {
        printf("pixel 0x%04x, expected 0x001f: %s\n", (unsigned)pixel, jb_error_string(jb));
        jb_destroy(jb);
        return 1;
    }
    printf("jitterbug %s: ok (%s)\n", jb_version_string(), jb_backend_name(jb));
    jb_destroy(jb);
    return 0;
}
