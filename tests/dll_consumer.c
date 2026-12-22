/*
 * dll_consumer: a program that uses jitterbug.dll and jitterbug_vk.dll as
 * any Windows program would, through dllimport declarations and the import
 * libraries (tests/CMakeLists.txt; checks.windows-dll runs it under Wine):
 *   - structs passed and returned by value (jb_vec3, jb_mat4), which only
 *     work if both sides agree on the calling convention, and the maths
 *     and GTE helpers, defined in the library's internals;
 *   - callbacks the DLL calls back in the program (the allocator, whose
 *     memory must all come back);
 *   - a backend from one DLL handed to the other: a context asked for on
 *     Vulkan, with the fallback, on whichever of the two there is;
 *   - a fill read back, and a frame with its statistics.
 * Strict C99.
 */
#include <jitterbug.h>
#include <jitterbug_vk.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check(int ok, const char *what)
{
    if (!ok) {
        printf("dll_consumer: %s\n", what);
        ++failures;
    }
}

static void *count_alloc(void *user, size_t size)
{
    void *p = malloc(size);

    if (p != NULL)
        ++*(int *)user;
    return p;
}

static void count_free(void *user, void *ptr)
{
    --*(int *)user;
    free(ptr);
}

static void maths(void)
{
    const jb_vec3 one = {1.0f, 2.0f, 3.0f};
    const jb_mat4 move = jb_mat4_translate(10.0f, 20.0f, 30.0f);
    const jb_mat4 twice = jb_mat4_mul(&move, &move);
    const jb_vec3 p = jb_mat4_transform_point(&twice, one);
    const jb_vec3 x = {1.0f, 0.0f, 0.0f}, y = {0.0f, 1.0f, 0.0f};
    const jb_vec3 z = jb_vec3_cross(x, y);

    check(p.x == 21.0f && p.y == 42.0f && p.z == 63.0f, "jb_mat4_mul, jb_mat4_transform_point");
    check(z.x == 0.0f && z.y == 0.0f && z.z == 1.0f, "jb_vec3_cross");
    check(jb_sinf(0.0f) == 0.0f && jb_cosf(0.0f) == 1.0f, "jb_sinf, jb_cosf");
    check(jb_icos(0) == JB_GTE_ONE, "jb_icos");
}

int main(void)
{
    jb_config cfg;
    jb_result r = JB_OK;
    jb_context *jb;
    jb_vulkan_device device;
    jb_frame_result f;
    uint16_t pixel = 0;
    int live = 0, on_vulkan;

    check(jb_version() == JB_VERSION, "jb_version");
    maths();
    memset(&cfg, 0, sizeof cfg);
    cfg.alloc = count_alloc;
    cfg.free = count_free;
    cfg.alloc_user = &live;
    cfg.backend = jb_vulkan;
    cfg.backend_fallback = 1;
    jb = jb_create(&cfg, &r);
    if (jb == NULL) {
        printf("dll_consumer: jb_create: %s\n", jb_result_string(r));
        return 1;
    }
    check(live > 0, "the allocator was not called");
    on_vulkan = jb_backend(jb) == JB_BACKEND_VULKAN;
    check(jb_vulkan_context_device(jb, &device) == (on_vulkan ? JB_OK : JB_ERROR_UNSUPPORTED),
          "jb_vulkan_context_device");
    check(jb_vram_fill(jb, 0, 0, 16, 1, JB_RGB(255, 0, 0)) == JB_OK &&
              jb_vram_read(jb, 3, 0, 1, 1, &pixel) == JB_OK && pixel == 0x001f,
          "a fill read back");
    check(jb_frame_submit(jb, 0) == JB_OK && jb_frame_get(jb, &f) == JB_OK && f.rgba != NULL &&
              f.number == 1 && f.stats != NULL,
          "a frame");
    printf("dll_consumer: jitterbug %s on %s\n", jb_version_string(), jb_backend_name(jb));
    jb_destroy(jb);
    check(live == 0, "memory was not given back");
    return failures != 0;
}
