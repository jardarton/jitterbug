/*
 * jb-view's image helpers (image.c), checked pixel by pixel: rescaling
 * takes the source pixel under each pixel's centre, or averages whole
 * blocks, and an image too large for the platform's size_t is refused
 * before its byte count is multiplied (tools/jb-view/CMakeLists.txt,
 * jb_view_image).
 */
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "cli.h"

static int failures;

void jv_error(const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

static void expect(int ok, const char *what)
{
    if (!ok) {
        printf("FAIL: %s\n", what);
        ++failures;
    }
}

/* A w x h image whose pixel (x, y) is (x, y, 7, 255). */
static void ramp(uint8_t *p, int w, int h)
{
    int x, y;

    for (y = 0; y < h; ++y)
        for (x = 0; x < w; ++x) {
            uint8_t *q = p + (y * w + x) * 4;

            q[0] = (uint8_t)x;
            q[1] = (uint8_t)y;
            q[2] = 7;
            q[3] = 255;
        }
}

int main(void)
{
    uint8_t src[6 * 6 * 4];
    jv_image im;

    /* 3x to 2x: of each 3 source pixels, the ones under the centres of the
       2 new ones, 0 and 2 (not 0 and 1). */
    ramp(src, 3, 3);
    expect(jv_image_rescale(&im, src, 3, 3, 3, 2), "rescale 3 to 2");
    expect(im.width == 2 && im.height == 2, "3 to 2: 2 x 2");
    expect(im.rgba[0] == 0 && im.rgba[1] == 0, "3 to 2: pixel 0 from source 0");
    expect(im.rgba[4] == 2 && im.rgba[5] == 0, "3 to 2: pixel 1 from source 2");
    expect(im.rgba[(1 * 2 + 1) * 4] == 2 && im.rgba[(1 * 2 + 1) * 4 + 1] == 2,
           "3 to 2: pixel (1, 1) from source (2, 2)");
    jv_image_free(&im);

    /* 1x to 3x: each pixel repeated 3 x 3. */
    ramp(src, 2, 2);
    expect(jv_image_rescale(&im, src, 2, 2, 1, 3), "rescale 1 to 3");
    expect(im.width == 6 && im.rgba[2 * 4] == 0 && im.rgba[3 * 4] == 1,
           "1 to 3: columns 0..2 from 0, 3..5 from 1");
    jv_image_free(&im);

    /* 2x to 1x: 2 x 2 blocks averaged, rounded to the nearest. */
    ramp(src, 4, 2);
    expect(jv_image_rescale(&im, src, 4, 2, 2, 1), "rescale 2 to 1");
    expect(im.width == 2 && im.height == 1, "2 to 1: 2 x 1");
    expect(im.rgba[0] == 1 && im.rgba[1] == 1 && im.rgba[4] == 3, "2 to 1: averages");
    jv_image_free(&im);

    /* 65535 x 65535 x 4 bytes passes a 32-bit size_t: refused there before
       anything is allocated (on 64 bits it would be 16 GiB, which the
       sheet's own budget refuses first: not tried here). */
    if (sizeof(size_t) <= 4)
        expect(!jv_image_alloc(&im, 65535, 65535, 0) && im.rgba == NULL,
               "65535 x 65535 refused with a 32-bit size_t");
    expect(!jv_image_alloc(&im, 0, 5, 0) && im.rgba == NULL, "0 x 5 refused");
    expect(jv_image_alloc(&im, 3, 2, 0x112233u) && im.rgba[0] == 0x33 && im.rgba[2] == 0x11 &&
               im.rgba[3] == 255,
           "3 x 2 filled");
    jv_image_free(&im);

    printf("%s (%d failure%s; size_t of %d bytes)\n", failures ? "FAILED" : "passed", failures,
           failures == 1 ? "" : "s", (int)sizeof(size_t));
    return failures != 0;
}
