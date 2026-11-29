/*
 * vk_force_undrawn: tests/vk_force.c's guard against primitives left
 * undrawn on Vulkan. Linked with jb_vk_force, so both contexts made here at
 * 1x are on Vulkan, and run with JB_VK_FORCE_PHANTOM=1, so a rectangle is
 * counted as not drawn (vk_force.c: the backend draws everything, so only
 * that makes the count nonzero). One draws nothing; the other is set to 2x
 * (jb_set_scale) and draws one rectangle there. With --teardown both
 * contexts are destroyed before returning, without it they are left live;
 * either way the program returns 0, and the guard must make it exit with
 * status 1 and print "jb_vk_force: 1 primitive not drawn on Vulkan"
 * (tests/CMakeLists.txt).
 *
 *   test_vk_force_undrawn [--teardown]
 */
#include <stdio.h>
#include <string.h>

#include <jitterbug.h>

int main(int argc, char **argv)
{
    /* The drawing area all of VRAM (it starts empty, as after GP1(00h)),
       then GP0(60h): a flat 16 x 16 rectangle at (8, 8). */
    const uint32_t rect[5] = {0xe3000000u, 0xe4000000u | 1023u | 511u << 10, 0x60ff0000u,
                              8u | 8u << 16, 16u | 16u << 16};
    int teardown = argc == 2 && strcmp(argv[1], "--teardown") == 0;
    uint16_t px;
    jb_context *a, *b;

    if (argc > 1 && !teardown) {
        fprintf(stderr, "usage: test_vk_force_undrawn [--teardown]\n");
        return 2;
    }
    a = jb_create(NULL, NULL);
    b = jb_create(NULL, NULL);
    if (a == NULL || b == NULL || jb_set_scale(b, 2) != JB_OK) {
        printf("no contexts\n");
        return 2;
    }
    jb_gp0(a, rect, 2);
    jb_gp0(b, rect, 5);
    jb_vram_read(b, 8, 8, 1, 1, &px);
    if (teardown) {
        jb_destroy(a);
        jb_destroy(b);
    }
    printf("returning 0 with the contexts %s\n", teardown ? "destroyed" : "live");
    return 0;
}
