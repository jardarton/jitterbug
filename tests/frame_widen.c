/*
 * frame_widen: jb_frame's widening of 15-bit pixels to R, G, B, A in place
 * (src/api/display.c, jbi_frame_rgba), whose vector path under
 * WebAssembly SIMD (JB_WASM_SIMD) and loop otherwise must give the same
 * bytes. Each run is checked against a pixel-by-pixel reference written
 * here:
 *   every value  all 65536 BGR555 values in one frame, in both alpha
 *                modes (opaque, mask)
 *   lengths      every length from 0 to 80 pixels and a few odd large
 *                ones, of seeded values, so that every split of the
 *                in-place halves and every tail after whole vector steps
 *                is reached
 *   starts       frames starting 1, 2 and 3 bytes past an aligned address
 *   disabled     a disabled display: black, A 0 in the mask mode and 255
 *                opaque, whatever the bytes were
 * Run in every build: the wasm check (SIMD), the no-SIMD wasm check and
 * native ones.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "api/api.h"
#include "core/backend.h"

static long long checks, failures;

static void check(int ok, const char *what, size_t n, int mode, size_t at)
{
    ++checks;
    if (!ok && ++failures <= 30)
        printf("FAIL %s: %zu pixels, mode %d, at byte %zu\n", what, n, mode, at);
}

static unsigned wide5(unsigned c)
{
    return (c << 3) | (c >> 2);
}

/* The reference: pixel i of the 2-byte pixels in src as 4 bytes. */
static void reference(const uint8_t *src, uint8_t *out, size_t n, int mode)
{
    size_t i;

    for (i = 0; i < n; ++i) {
        unsigned p = src[2 * i] | (unsigned)src[2 * i + 1] << 8;

        out[4 * i] = (uint8_t)wide5(p & 31);
        out[4 * i + 1] = (uint8_t)wide5((p >> 5) & 31);
        out[4 * i + 2] = (uint8_t)wide5((p >> 10) & 31);
        out[4 * i + 3] = (uint8_t)(mode == JB_FRAME_ALPHA_MASK ? ((p >> 15) ? 255 : 0) : 255);
    }
}

/* n pixels of src widened at offset off of a fresh buffer, against the
   reference; the bytes around the frame's 4 n untouched. */
static void run(const uint8_t *src, size_t n, size_t off, int mode, const char *what)
{
    size_t size = off + 4 * n + 16, i;
    uint8_t *buf = malloc(size), *want = malloc(4 * n + 1);

    if (buf == NULL || want == NULL) {
        printf("FAIL no memory\n");
        exit(1);
    }
    memset(buf, 0xa5, size);
    memcpy(buf + off, src, 2 * n);
    reference(src, want, n, mode);
    jbi_frame_rgba(buf + off, n, JBI_SCANOUT_BGR555, 1, mode);
    for (i = 0; i < 4 * n && buf[off + i] == want[i]; ++i)
        ;
    check(i == 4 * n, what, n, mode, i);
    for (i = 0; i < off; ++i)
        check(buf[i] == 0xa5, "a byte before the frame changed", n, mode, i);
    for (i = off + 4 * n; i < size; ++i)
        check(buf[i] == 0xa5, "a byte after the frame changed", n, mode, i);
    free(buf);
    free(want);
}

static uint32_t rng = 12345;

static uint8_t next_byte(void)
{
    rng = rng * 1664525u + 1013904223u;
    return (uint8_t)(rng >> 24);
}

int main(void)
{
    static uint8_t every[2 * 65536], seeded[2 * 4099];
    static const size_t large[] = {1023, 1024, 1025, 4095, 4099};
    int mode;
    size_t i, n, off;

    for (i = 0; i < 65536; ++i) {
        every[2 * i] = (uint8_t)i;
        every[2 * i + 1] = (uint8_t)(i >> 8);
    }
    for (i = 0; i < sizeof seeded; ++i)
        seeded[i] = next_byte();
    for (mode = JB_FRAME_ALPHA_OPAQUE; mode <= JB_FRAME_ALPHA_MASK; ++mode) {
        run(every, 65536, 0, mode, "every value");
        for (n = 0; n <= 80; ++n)
            for (off = 0; off < 4; ++off)
                run(seeded, n, off, mode, off ? "length, misaligned start" : "length");
        for (i = 0; i < sizeof large / sizeof large[0]; ++i)
            for (off = 0; off < 4; ++off)
                run(seeded, large[i], off, mode, "large length");
        /* A disabled display. */
        {
            uint8_t buf[4 * 37];

            memset(buf, 0x5a, sizeof buf);
            jbi_frame_rgba(buf, 37, JBI_SCANOUT_BGR555, 0, mode);
            for (i = 0; i < 37; ++i) {
                check(buf[4 * i] == 0 && buf[4 * i + 1] == 0 && buf[4 * i + 2] == 0,
                      "disabled: not black", 37, mode, 4 * i);
                check(buf[4 * i + 3] == (mode == JB_FRAME_ALPHA_MASK ? 0 : 255),
                      "disabled: A", 37, mode, 4 * i + 3);
            }
        }
    }
    printf("%lld checks, %lld failures\n", checks, failures);
    return failures != 0;
}
