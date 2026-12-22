/* A program that uses an installed jitterbug (tests/package/check.cmake):
 * a context, a fill, one pixel read back, and a frame in flight. Strict
 * C99, and C++ through consumer.cpp. */
#include <jitterbug.h>
#include <stdio.h>

int main(void)
{
    jb_result r = JB_OK;
    jb_context *jb = jb_create(NULL, &r);
    uint16_t pixel = 0;
    if (!jb) {
        printf("jb_create: %s\n", jb_result_string(r));
        return 1;
    }
    /* What <jitterbug.h> says of a library that fits it. */
#if JB_VERSION_MAJOR == 0
    if (jb_version() >> 8 != JB_VERSION >> 8) {
#else
    if (jb_version() >> 16 != JB_VERSION_MAJOR || jb_version() < JB_VERSION) {
#endif
        printf("library %s, header %u.%u.%u\n", jb_version_string(), JB_VERSION_MAJOR,
               JB_VERSION_MINOR, JB_VERSION_PATCH);
        jb_destroy(jb);
        return 1;
    }
    if (jb_vram_fill(jb, 0, 0, 16, 1, JB_RGB(255, 0, 0)) != JB_OK ||
        jb_vram_read(jb, 3, 0, 1, 1, &pixel) != JB_OK || pixel != 0x001f) {
        printf("pixel 0x%04x, expected 0x001f: %s\n", (unsigned)pixel, jb_error_string(jb));
        jb_destroy(jb);
        return 1;
    }
    {
        jb_frame_result f;

        if (jb_frame_submit(jb, 0) != JB_OK || jb_frame_pending(jb) != 1 ||
            jb_frame_get(jb, &f) != JB_OK || f.rgba == NULL || f.number != 1 ||
            f.stats == NULL) {
            printf("frame in flight: %s\n", jb_error_string(jb));
            jb_destroy(jb);
            return 1;
        }
    }
    jb_destroy(jb);
    printf("jitterbug %s: ok\n", jb_version_string());
    return 0;
}
