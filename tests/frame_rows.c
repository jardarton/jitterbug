/*
 * frame_rows: jb_frame's RGBA8 bytes against a reference worked out here
 * from the VRAM uploaded, for runs on either side of each backend's
 * threshold for sharing rows between workers (src/api/display.c).
 * Uses the public API so the same program can run forced onto Vulkan
 * (frame_rows_vk, jb_vk_force).
 *
 * All of VRAM is uploaded with random pixels (mask bits included), which
 * a backend keeps exactly at every scale (each 1x pixel N x N in the
 * scaled plane), so a 15-bit frame is each pixel of the display area
 * (wrapping at x = 1024 and y = 512) widened to R, G, B (c << 3 | c >> 2)
 * and A (255, or the mask bit's 255 or 0 with JB_FRAME_ALPHA_MASK), N x N
 * times; and a 24-bit one (GP1(08h) bit 4, which the frame does not widen
 * from the plane) is three bytes a pixel read straight through the 1x
 * VRAM from the area's byte address, wrapping at 2048 bytes a row, A 255.
 * Cases: display areas that wrap at the right and bottom edges, an odd
 * width (427, from jb_config), 24-bit, scales 1 to 8, both alpha modes,
 * 1, 4 and 16 threads.
 */
#include "api_test.h"

static uint16_t vram[VRAM_PIXELS];

typedef struct {
    const char *name;
    int width, height; /* jb_config's display size */
    int scale;
    int x, y; /* GP1(05h) */
    int rgb24;
} frame_case;

/* The frame case c should give, w x h pixels, compared with got. */
static int compare(const frame_case *c, int mask, const uint8_t *got, int w, int h)
{
    int n = c->scale, X, Y, bad = 0;

    for (Y = 0; Y < h && bad == 0; ++Y) {
        const uint16_t *row = vram + (size_t)((c->y + Y / n) & (VRAM_H - 1)) * VRAM_W;

        for (X = 0; X < w; ++X) {
            const uint8_t *g = got + ((size_t)Y * w + X) * 4;
            uint8_t want[4];

            if (c->rgb24) {
                int k;

                for (k = 0; k < 3; ++k) {
                    unsigned at = ((unsigned)c->x * 2 + (unsigned)(X / n) * 3 + (unsigned)k) &
                                  (VRAM_W * 2 - 1);
                    want[k] = (uint8_t)(row[at >> 1] >> ((at & 1) * 8));
                }
                want[3] = 255;
            } else {
                unsigned p = row[(c->x + X / n) & (VRAM_W - 1)];

                want[0] = (uint8_t)widen5(p & 31);
                want[1] = (uint8_t)widen5((p >> 5) & 31);
                want[2] = (uint8_t)widen5((p >> 10) & 31);
                want[3] = (uint8_t)(mask ? (p >> 15) * 255u : 255u);
            }
            if (memcmp(g, want, 4) != 0) {
                printf("FAIL %s, %s: pixel (%d, %d) is %02x%02x%02x%02x, want "
                       "%02x%02x%02x%02x\n",
                       c->name, mask ? "mask alpha" : "opaque", X, Y, g[0], g[1], g[2], g[3],
                       want[0], want[1], want[2], want[3]);
                bad = 1;
                break;
            }
        }
    }
    return bad;
}

static void run(const frame_case *c, int threads)
{
    jb_config cfg;
    jb_context *jb;
    int mask;

    memset(&cfg, 0, sizeof cfg);
    cfg.width = c->width;
    cfg.height = c->height;
    cfg.scale = c->scale;
    cfg.threads = threads;
    jb = must_create(&cfg);
    check("upload", jb_vram_load(jb, 0, 0, VRAM_W, VRAM_H, vram), JB_OK);
    if (c->rgb24)
        check("GP1(08h)", jb_gp1(jb, 0x08000011u), JB_OK); /* 320 x 240, 24-bit */
    check("GP1(05h)",
          jb_gp1(jb, 0x05000000u | (uint32_t)c->x | (uint32_t)c->y << 10), JB_OK);
    check("GP1(03h)", jb_gp1(jb, 0x03000000u), JB_OK);
    for (mask = 0; mask <= 1; ++mask) {
        const uint8_t *f;
        int w = 0, h = 0;
        char what[160];

        check("jb_set_frame_alpha",
              jb_set_frame_alpha(jb, mask ? JB_FRAME_ALPHA_MASK : JB_FRAME_ALPHA_OPAQUE), JB_OK);
        f = jb_frame(jb, &w, &h);
        snprintf(what, sizeof what, "%s, %d threads: frame", c->name, threads);
        if (!check(what, f != NULL, 1))
            continue;
        snprintf(what, sizeof what, "%s, %d threads: size", c->name, threads);
        check(what, (long long)w << 32 | h,
              (long long)(c->width * c->scale) << 32 | (c->height * c->scale));
        snprintf(what, sizeof what, "%s, %d threads, %s: bytes", c->name, threads,
                 mask ? "mask alpha" : "opaque");
        check(what, compare(c, mask, f, w, h), 0);
    }
    jb_destroy(jb);
}

int main(void)
{
    static const frame_case cases[] = {
        {"below 65536 pixels", 256, 255, 1, 32, 0, 0},
        {"65536 pixels", 256, 256, 1, 32, 0, 0},
        {"odd row count, short final band", 320, 241, 1, 6, 0, 0},
        {"1048576 pixels at 4x", 256, 256, 4, 32, 0, 0},
        {"320x240 4x wrapping right and bottom", 320, 240, 4, 900, 400, 0},
        {"427x240 4x wrapping right and bottom", 427, 240, 4, 1001, 333, 0},
        {"427x240 5x wrapping right and bottom (odd scaled width)", 427, 240, 5, 1001, 333, 0},
        {"320x240 8x wrapping at the bottom", 320, 240, 8, 0, 300, 0},
        {"640x480 2x wrapping right", 640, 480, 2, 500, 20, 0},
        {"320x240 3x wrapping from an odd pixel", 320, 240, 3, 901, 390, 0},
        {"427x240 6x wrapping with one final pair", 427, 240, 6, 900, 390, 0},
        {"320x240 24-bit 4x wrapping", 320, 240, 4, 700, 450, 1},
        {"427x240 1x wrapping right and bottom", 427, 240, 1, 800, 400, 0},
        {"320x240 3x", 320, 240, 3, 16, 8, 0},
    };
    static const int threads[] = {1, 4, 16};
    uint32_t s = 0x2545f491u;
    size_t i;
    int k, t;

    for (i = 0; i < (size_t)VRAM_W * VRAM_H; ++i) {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        vram[i] = (uint16_t)s;
    }
    for (k = 0; k < (int)(sizeof cases / sizeof cases[0]); ++k)
        for (t = 0; t < (int)(sizeof threads / sizeof threads[0]); ++t)
            run(&cases[k], threads[t]);
    return finish("frame_rows");
}
