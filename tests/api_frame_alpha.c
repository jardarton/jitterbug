/*
 * api_frame_alpha: jb_frame's A bytes by the frame alpha mode
 * (jb_set_frame_alpha, jb_config.frame_alpha), through <jitterbug.h>
 * alone, on the backend jb_create gives: registered as it is (the
 * software backend) and with jb_create forced onto Vulkan (vk_force.c).
 *
 *   errors      jb_config.frame_alpha's and jb_set_frame_alpha's range,
 *               jb NULL; a refused mode changes nothing
 *   console     at 1x, a scene of every way a pixel gets or loses its mask
 *               bit (fills, loads with and without it, primitives drawn
 *               with jb_set_mask's set and without, the mask check, 15-bit
 *               and 4-bit texels with and without bit 15 and the
 *               transparent texel, copies with the set and without):
 *               opaque, A 255 everywhere; mask, A 255 exactly where the
 *               VRAM read back has bit 15, and R, G, B the opaque frame's;
 *               24-bit mode, 255; a disabled display, black with A 0
 *               (255 opaque); the mode kept through GP1(00h) and
 *               jb_set_scale
 *   scaled      at 2x, 3x, 4x and 8x the same scene (but its line, which
 *               is drawn N scaled pixels thick, not in blocks): the mask
 *               frame's A is a 1x context's, each pixel N x N times, but
 *               about the triangle, whose sloped edges the scaled picture
 *               draws finer, where A is 255 exactly on the scaled
 *               triangle's own pixels; its R, G, B the opaque frame's at
 *               that scale
 *   no allocation  the mode switched between frames: the same pointer,
 *               nothing allocated
 *   friendly    the intended use, at 1x, 2x, 3x and 8x: frames cleared
 *               (jb_begin_frame, mask bit 0) and drawn with
 *               jb_set_mask(jb, 1, 0), two in a row (both buffers): A 255
 *               exactly on the pixels drawn (in colours unlike the clear
 *               colour's) and 0 elsewhere, and 255 everywhere once
 *               switched to opaque; and a sprite drawn without the mask
 *               setting, whose texels with bit 15 alone give A 255, the
 *               transparent texel (0x0000) and texels without the bit 0;
 *               the setting turned off before jb_end_frame, A 0 everywhere
 *               (the records are drawn then); text drawn with
 *               jb_draw_text_blended without the setting, A 255 on its
 *               pixels (its palette entry has bit 15); at 1x and 3x a
 *               16:9 frame 427 wide, whose last columns jb_begin_frame
 *               clears with flat rectangles, three frames in a row with a
 *               masked rectangle over them in the first and away from them
 *               in the third (the same buffer): A 0 there again
 */
#include "api_test.h"

static jb_context *make(int scale, int mode, jb_alloc_fn alloc, jb_free_fn free_fn)
{
    jb_config c;

    memset(&c, 0, sizeof c);
    c.scale = scale;
    c.frame_alpha = mode;
    c.alloc = alloc;
    c.free = free_fn;
    return must_create(&c);
}

/* A of a 15-bit pixel in the mask mode. */
static int alpha_of(unsigned p)
{
    return (p & 0x8000u) ? 255 : 0;
}

/* The frame's bytes, copied (jb_frame's pointer lasts until the next
   call), with its size in *w x *h. */
static uint8_t *frame_copy(jb_context *jb, int *w, int *h)
{
    const uint8_t *f = jb_frame(jb, w, h);
    uint8_t *copy;

    check("jb_frame", f != NULL, 1);
    if (f == NULL)
        exit(2);
    copy = must_alloc((size_t)*w * *h * 4);
    memcpy(copy, f, (size_t)*w * *h * 4);
    return copy;
}

/* Every pixel of the frame has A a (and, black, R, G, B 0). */
static int all_alpha(const uint8_t *f, int w, int h, int a, int black)
{
    int i;

    for (i = 0; i < w * h; ++i)
        if (f[4 * i + 3] != a || (black && (f[4 * i] | f[4 * i + 1] | f[4 * i + 2]) != 0))
            return 0;
    return 1;
}

/* The R, G, B bytes of two frames of w x h pixels differ somewhere. */
static int rgb_differs(const uint8_t *a, const uint8_t *b, int w, int h)
{
    int i;

    for (i = 0; i < w * h; ++i)
        if (a[4 * i] != b[4 * i] || a[4 * i + 1] != b[4 * i + 1] || a[4 * i + 2] != b[4 * i + 2])
            return 1;
    return 0;
}

/* ------------------------------------------------------------------------ */

static void errors(void)
{
    jb_config c;
    jb_result r = JB_OK;
    jb_context *jb;
    const uint8_t *f;
    int w, h;

    memset(&c, 0, sizeof c);
    c.frame_alpha = 2;
    check("jb_config.frame_alpha 2", jb_create(&c, &r) == NULL && r == JB_ERROR_INVALID_ARGUMENT,
          1);
    c.frame_alpha = -1;
    check("jb_config.frame_alpha -1", jb_create(&c, &r) == NULL && r == JB_ERROR_INVALID_ARGUMENT,
          1);
    c.frame_alpha = JB_FRAME_ALPHA_MASK;
    jb = must_create(&c);
    check("jb_set_frame_alpha NULL", jb_set_frame_alpha(NULL, JB_FRAME_ALPHA_MASK),
          JB_ERROR_INVALID_ARGUMENT);
    check("mode 2", jb_set_frame_alpha(jb, 2), JB_ERROR_INVALID_ARGUMENT);
    check("mode 2's detail names the call",
          strstr(jb_error_string(jb), "jb_set_frame_alpha: mode 2") != NULL, 1);
    check("mode -1", jb_set_frame_alpha(jb, -1), JB_ERROR_INVALID_ARGUMENT);
    /* Still the mask mode from jb_config: the new context's display is
       disabled, which gives A 0 in it. */
    f = jb_frame(jb, &w, &h);
    check("a refused mode keeps the mask mode", f != NULL && all_alpha(f, w, h, 0, 1), 1);
    check("opaque", jb_set_frame_alpha(jb, JB_FRAME_ALPHA_OPAQUE), JB_OK);
    f = jb_frame(jb, &w, &h);
    check("opaque: a disabled display black, A 255", f != NULL && all_alpha(f, w, h, 255, 1), 1);
    check("mask", jb_set_frame_alpha(jb, JB_FRAME_ALPHA_MASK), JB_OK);
    jb_destroy(jb);
}

/* ------------------------------------------------------------------------ */
/* The console level */

static jb_rect solid(int x, int y, int w, int h, uint32_t color)
{
    jb_rect r;

    memset(&r, 0, sizeof r);
    r.x = x;
    r.y = y;
    r.w = w;
    r.h = h;
    r.color = color;
    return r;
}

/* The scene's triangle's bounding box, which nothing else of it reaches
   but the fill. */
enum { TRI_X0 = 150, TRI_Y0 = 10, TRI_X1 = 210, TRI_Y1 = 70 };

/* The fill's level, each channel: grey, unlike every colour of the
   triangle, whose channels add up to about 255. */
#define FILL_LEVEL 40

/* Every way a pixel of the 320 x 240 display at (0, 0) gets or loses its
   mask bit, the line (which does not scale in blocks) only with line. */
static void scene(jb_context *jb, int line)
{
    static uint16_t pix[64 * 32], tex15[16 * 16], tex4[16 * 16 / 4], clut[16];
    jb_texture t15, t4;
    jb_rect r;
    jb_poly p;
    int i;

    /* The display area: a fill, the bit 0. */
    check("fill", jb_vram_fill(jb, 0, 0, 320, 240, JB_RGB(FILL_LEVEL, FILL_LEVEL, FILL_LEVEL)),
          JB_OK);
    /* A load, the bit in every third pixel. */
    for (i = 0; i < 64 * 32; ++i)
        pix[i] = (uint16_t)(((unsigned)i * 0x1234u & 0x7fffu) | (i % 3 == 0 ? 0x8000u : 0));
    check("load", jb_vram_load(jb, 8, 8, 64, 32, pix), JB_OK);
    /* 15-bit texels at (512, 0): transparent, with the bit, without it,
       black with it. */
    for (i = 0; i < 16 * 16; ++i) {
        static const uint16_t kinds[4] = {0x0000, 0x801f, 0x03e0, 0x8000};
        tex15[i] = kinds[(i + i / 16) % 4];
    }
    check("15-bit texels", jb_vram_load(jb, 512, 0, 16, 16, tex15), JB_OK);
    /* 4-bit texels at (576, 0), a palette at (0, 480) whose odd entries
       have the bit, entry 0 transparent. */
    for (i = 0; i < 16; ++i)
        clut[i] = (uint16_t)(i == 0 ? 0 : (i * 0x0842u & 0x7fffu) | (i & 1 ? 0x8000u : 0));
    for (i = 0; i < 16 * 16 / 4; ++i)
        tex4[i] = (uint16_t)((unsigned)i * 0x1357u);
    check("4-bit texels", jb_vram_load(jb, 576, 0, 4, 16, tex4), JB_OK);
    check("palette", jb_vram_load(jb, 0, 480, 16, 1, clut), JB_OK);

    jb_set_draw_area(jb, 0, 0, 319, 239);
    jb_set_draw_offset(jb, 0, 0);
    /* Drawn with the set on. */
    check("mask set", jb_set_mask(jb, 1, 0), JB_OK);
    r = solid(100, 8, 40, 20, JB_RGB(200, 30, 30));
    check("rect, set", jb_prim_rect(jb, &r), JB_OK);
    memset(&p, 0, sizeof p);
    p.vertices = 3;
    p.gouraud = 1;
    p.v[0].x = TRI_X0, p.v[0].y = TRI_Y0, p.v[0].color = JB_RGB(255, 0, 0);
    p.v[1].x = TRI_X1, p.v[1].y = 14, p.v[1].color = JB_RGB(0, 255, 0);
    p.v[2].x = 160, p.v[2].y = TRI_Y1, p.v[2].color = JB_RGB(0, 0, 255);
    check("triangle, set", jb_prim_poly(jb, &p), JB_OK);
    r = solid(120, 150, 30, 30, JB_RGB(250, 250, 250));
    r.blend = JB_BLEND_ADD;
    check("blended rect, set", jb_prim_rect(jb, &r), JB_OK);
    if (line) {
        jb_line l;

        memset(&l, 0, sizeof l);
        l.v[0].x = 10, l.v[0].y = 100, l.v[0].color = JB_RGB(255, 255, 0);
        l.v[1].x = 200, l.v[1].y = 140;
        check("line, set", jb_prim_line(jb, &l), JB_OK);
    }
    /* A copy with the set: every pixel copied gets the bit. */
    check("copy, set", jb_vram_copy(jb, 8, 8, 260, 100, 32, 16), JB_OK);
    /* Without the set: drawn pixels lose the bit, copied ones keep their
       own, textured ones take their texel's. */
    check("mask off", jb_set_mask(jb, 0, 0), JB_OK);
    r = solid(100, 40, 30, 20, JB_RGB(30, 200, 30));
    check("rect, no set", jb_prim_rect(jb, &r), JB_OK);
    r = solid(40, 20, 20, 10, JB_RGB(30, 30, 200)); /* over part of the load */
    check("rect over the load", jb_prim_rect(jb, &r), JB_OK);
    check("copy, no set", jb_vram_copy(jb, 8, 8, 260, 140, 32, 16), JB_OK);
    memset(&t15, 0, sizeof t15);
    t15.page_x = 512;
    t15.depth = JB_TEX_15BIT;
    r = solid(220, 8, 16, 16, JB_NEUTRAL);
    r.texture = &t15;
    check("15-bit sprite", jb_prim_rect(jb, &r), JB_OK);
    r.blend = JB_BLEND_HALF;
    r.y = 30;
    check("blended 15-bit sprite", jb_prim_rect(jb, &r), JB_OK);
    memset(&t4, 0, sizeof t4);
    t4.page_x = 576;
    t4.depth = JB_TEX_4BIT;
    t4.clut_x = 0;
    t4.clut_y = 480;
    r = solid(240, 40, 16, 16, JB_NEUTRAL);
    r.texture = &t4;
    check("4-bit sprite", jb_prim_rect(jb, &r), JB_OK);
    /* The check: pixels with the bit are not drawn over, keeping it. */
    check("mask check", jb_set_mask(jb, 0, 1), JB_OK);
    r = solid(0, 0, 80, 40, JB_RGB(90, 90, 90));
    check("rect over the load, checked", jb_prim_rect(jb, &r), JB_OK);
    check("mask off again", jb_set_mask(jb, 0, 0), JB_OK);
}

static void console(void)
{
    jb_context *jb = make(1, JB_FRAME_ALPHA_OPAQUE, NULL, NULL);
    uint16_t *area = must_alloc(320 * 240 * 2);
    uint8_t *opaque, *mask, *f;
    int w, h, i, bad = 0, set = 0;

    scene(jb, 1);
    gp1(jb, 0x03000000u); /* the display on, 320 x 240 at (0, 0) */
    read_rect(jb, 0, 0, 320, 240, area);
    opaque = frame_copy(jb, &w, &h);
    check("1x frame size", w * 10000 + h, 320 * 10000 + 240);
    check("opaque: A 255 everywhere", all_alpha(opaque, w, h, 255, 0), 1);
    check("mask", jb_set_frame_alpha(jb, JB_FRAME_ALPHA_MASK), JB_OK);
    mask = frame_copy(jb, &w, &h);
    for (i = 0; i < 320 * 240; ++i) {
        bad += mask[4 * i + 3] != alpha_of(area[i]);
        set += (area[i] & 0x8000u) != 0;
    }
    check("mask: A unlike the mask bit read back", bad, 0);
    check("mask: some pixels with the bit", set > 1000, 1);
    check("mask: some without it", 320 * 240 - set > 1000, 1);
    check("mask: R, G, B unlike the opaque frame's", rgb_differs(opaque, mask, w, h), 0);
    /* Spot checks of what the scene says. */
    check("a fill: 0", mask[(200 * 320 + 300) * 4 + 3], 0);
    check("a rect drawn with the set: 255", mask[(10 * 320 + 110) * 4 + 3], 255);
    check("a rect drawn without it: 0", mask[(45 * 320 + 110) * 4 + 3], 0);
    check("a blended rect with the set: 255", mask[(160 * 320 + 130) * 4 + 3], 255);
    check("a copy with the set: 255", mask[(101 * 320 + 261) * 4 + 3], 255);
    check("a 15-bit texel with bit 15: 255", mask[(8 * 320 + 221) * 4 + 3], 255);
    check("a 15-bit texel without: 0", mask[(8 * 320 + 222) * 4 + 3], 0);
    check("the transparent texel: the fill under it, 0", mask[(8 * 320 + 220) * 4 + 3], 0);
    check("a blended texel with bit 15: 255", mask[(30 * 320 + 221) * 4 + 3], 255);

    /* 24-bit mode: VRAM's bytes, no mask bit, A 255. */
    gp1(jb, 0x08000011u);
    f = frame_copy(jb, &w, &h);
    check("24-bit: A 255", all_alpha(f, w, h, 255, 0), 1);
    free(f);
    gp1(jb, 0x08000001u);
    /* A disabled display: black, A 0. */
    gp1(jb, 0x03000001u);
    f = frame_copy(jb, &w, &h);
    check("disabled: black, A 0", all_alpha(f, w, h, 0, 1), 1);
    free(f);
    /* GP1(00h) keeps the mode: the display disabled again, A 0; enabled,
       the bits again. */
    gp1(jb, 0x03000000u);
    gp1(jb, 0x00000000u);
    f = frame_copy(jb, &w, &h);
    check("GP1(00h) keeps the mask mode", all_alpha(f, w, h, 0, 1), 1);
    free(f);
    gp1(jb, 0x03000000u);
    f = frame_copy(jb, &w, &h);
    check("after GP1(00h): the frame of before", w == 320 && h == 240 &&
                                                     memcmp(f, mask, (size_t)w * h * 4) == 0,
          1);
    free(f);
    /* jb_set_scale keeps it: at 2x (the scaled picture made from the 1x
       VRAM) each pixel's A twice in each direction. */
    check("2x", jb_set_scale(jb, 2), JB_OK);
    f = frame_copy(jb, &w, &h);
    bad = w != 640 || h != 480;
    for (i = 0; !bad && i < 640 * 480; ++i)
        bad += f[4 * i + 3] != alpha_of(area[(i / 640 / 2) * 320 + (i % 640) / 2]);
    check("jb_set_scale keeps the mask mode", bad, 0);
    free(f);
    free(opaque);
    free(mask);
    free(area);
    jb_destroy(jb);
}

/*
 * At scale n, the mask frame's A is a 1x context's of the same scene, each
 * pixel n x n times, but in the triangle's box, whose sloped edges the
 * scaled picture draws finer: there A is 255 exactly on the scaled
 * triangle's pixels (those not the fill's colour). R, G, B are the opaque
 * frame's. The rest repeats 1x because of how this scene is made, not as
 * a rule (include/jitterbug.h, jb_frame): its loads and fills write whole
 * blocks, its textures come from such loads, one texel a pixel, and its
 * copies and mask check meet only whole blocks.
 */
static void scaled(int n)
{
    jb_context *one = make(1, JB_FRAME_ALPHA_MASK, NULL, NULL);
    jb_context *jb = make(n, JB_FRAME_ALPHA_OPAQUE, NULL, NULL);
    uint8_t *base, *opaque, *mask, fill[3];
    int w1, h1, w, h, i, bad = 0, finer = 0, in_box = 0;
    char what[96];

    fill[0] = fill[1] = fill[2] = (uint8_t)widen5(FILL_LEVEL >> 3);
    scene(one, 0);
    scene(jb, 0);
    gp1(one, 0x03000000u);
    gp1(jb, 0x03000000u);
    base = frame_copy(one, &w1, &h1);
    opaque = frame_copy(jb, &w, &h);
    snprintf(what, sizeof what, "%dx: frame size", n);
    check(what, w * 10000 + h, w1 * n * 10000 + h1 * n);
    check("mask", jb_set_frame_alpha(jb, JB_FRAME_ALPHA_MASK), JB_OK);
    mask = frame_copy(jb, &w, &h);
    snprintf(what, sizeof what, "%dx: opaque A 255", n);
    check(what, all_alpha(opaque, w, h, 255, 0), 1);
    for (i = 0; i < w * h; ++i) {
        int x = i % w, y = i / w, a = mask[4 * i + 3];
        int a1 = base[4 * ((y / n) * w1 + x / n) + 3];

        if (x >= TRI_X0 * n && x <= TRI_X1 * n && y >= TRI_Y0 * n && y <= TRI_Y1 * n) {
            int drawn = mask[4 * i] != fill[0] || mask[4 * i + 1] != fill[1] ||
                        mask[4 * i + 2] != fill[2];

            ++in_box;
            bad += a != (drawn ? 255 : 0);
            finer += a != a1;
        } else {
            bad += a != a1;
        }
    }
    snprintf(what, sizeof what,
             "%dx: A unlike 1x's each pixel %d x %d times, or the scaled triangle's", n, n, n);
    check(what, bad, 0);
    /* The box holds pixels where the scaled triangle and 1x's differ:
       the scaled edges are finer, and A follows them. */
    snprintf(what, sizeof what, "%dx: the triangle's edges finer than 1x's", n);
    check(what, finer > 0 && finer < in_box / 4, 1);
    snprintf(what, sizeof what, "%dx: R, G, B unlike the opaque frame's", n);
    check(what, rgb_differs(opaque, mask, w, h), 0);
    free(base);
    free(opaque);
    free(mask);
    jb_destroy(one);
    jb_destroy(jb);
}

/* ------------------------------------------------------------------------ */
/* No allocation */

static long allocations;

static void *count_alloc(void *user, size_t size)
{
    (void)user;
    ++allocations;
    return malloc(size);
}

static void count_free(void *user, void *ptr)
{
    (void)user;
    free(ptr);
}

static void no_allocation(void)
{
    jb_context *jb = make(2, JB_FRAME_ALPHA_OPAQUE, count_alloc, count_free);
    const uint8_t *first, *f;
    jb_rect r = solid(10, 10, 50, 50, JB_RGB(255, 128, 0));
    int k, w, h;
    long before;

    jb_set_draw_area(jb, 0, 0, 319, 239);
    gp1(jb, 0x03000000u);
    first = jb_frame(jb, &w, &h);
    before = allocations;
    for (k = 0; k < 20; ++k) {
        check("switch", jb_set_frame_alpha(jb, k & 1 ? JB_FRAME_ALPHA_OPAQUE : JB_FRAME_ALPHA_MASK),
              JB_OK);
        jb_set_mask(jb, k & 2 ? 1 : 0, 0);
        r.x = 10 + k;
        jb_prim_rect(jb, &r);
        f = jb_frame(jb, &w, &h);
        check("the same frame pointer across switches", f == first, 1);
        check("A by the mode", f[(20 * w + 2 * r.x + 1) * 4 + 3], k & 1 || k & 2 ? 255 : 0);
    }
    check("allocations while switching", allocations - before, 0);
    jb_destroy(jb);
}

/* ------------------------------------------------------------------------ */
/* The friendly level */

#define CLEAR JB_RGB(0, 0, 48)

/* The foreground, every colour's red at least 128, so no pixel drawn is
   the clear colour. */
static void foreground(jb_context *jb, int k)
{
    jb_rect r = solid(20 + k, 20, 60, 40, JB_RGB(255, 200, 0));
    jb_poly p;
    jb_line l;

    check("rect", jb_draw_rect(jb, &r), JB_OK);
    memset(&p, 0, sizeof p);
    p.vertices = 4;
    p.gouraud = 1;
    p.v[0].x = 120, p.v[0].y = 30 + k, p.v[0].color = JB_RGB(255, 0, 0);
    p.v[1].x = 220, p.v[1].y = 50, p.v[1].color = JB_RGB(128, 255, 0);
    p.v[2].x = 100, p.v[2].y = 150, p.v[2].color = JB_RGB(200, 0, 255);
    p.v[3].x = 260, p.v[3].y = 190, p.v[3].color = JB_RGB(255, 255, 255);
    check("quad", jb_draw_poly(jb, &p), JB_OK);
    r = solid(150, 120, 80, 60, JB_RGB(128, 64, 64));
    r.blend = JB_BLEND_ADD;
    check("blended rect", jb_draw_rect(jb, &r), JB_OK);
    memset(&l, 0, sizeof l);
    l.v[0].x = -20, l.v[0].y = 230, l.v[0].color = JB_RGB(255, 128, 128);
    l.v[1].x = 340, l.v[1].y = 200 - k;
    check("line", jb_draw_line(jb, &l), JB_OK);
    check("text", jb_draw_text(jb, 8, 200, JB_RGB(255, 255, 255), "MASK"), JB_OK);
}

static void friendly(int scale)
{
    jb_context *jb = make(scale, JB_FRAME_ALPHA_MASK, NULL, NULL);
    uint8_t clear[3];
    const uint8_t *f;
    int w, h, i, k, bad, drawn;
    char what[96];

    clear[0] = (uint8_t)widen5((CLEAR & 0xff) >> 3);
    clear[1] = (uint8_t)widen5((CLEAR >> 8 & 0xff) >> 3);
    clear[2] = (uint8_t)widen5((CLEAR >> 16 & 0xff) >> 3);
    /* Every pixel the frame draws gets the bit; jb_begin_frame's clear
       never does. */
    check("jb_set_mask(jb, 1, 0)", jb_set_mask(jb, 1, 0), JB_OK);
    for (k = 0; k < 2; ++k) {
        check("jb_begin_frame", jb_begin_frame(jb, CLEAR), JB_OK);
        foreground(jb, k);
        check("jb_end_frame", jb_end_frame(jb), JB_OK);
        f = jb_frame(jb, &w, &h);
        snprintf(what, sizeof what, "%dx, frame %d: size", scale, k);
        check(what, f != NULL && w == 320 * scale && h == 240 * scale, 1);
        if (f == NULL)
            break;
        bad = drawn = 0;
        for (i = 0; i < w * h; ++i) {
            int is_clear = f[4 * i] == clear[0] && f[4 * i + 1] == clear[1] &&
                           f[4 * i + 2] == clear[2];

            drawn += !is_clear;
            bad += f[4 * i + 3] != (is_clear ? 0 : 255);
        }
        snprintf(what, sizeof what, "%dx, frame %d: A not 255 exactly where drawn", scale, k);
        check(what, bad, 0);
        snprintf(what, sizeof what, "%dx, frame %d: something drawn, not all", scale, k);
        check(what, drawn > 10000 * scale * scale && drawn < w * h / 2, 1);
    }
    /* The setting turned off before jb_end_frame: the records are drawn
       then, with the state of that moment, so without the bit. */
    check("jb_begin_frame", jb_begin_frame(jb, CLEAR), JB_OK);
    foreground(jb, 2);
    check("jb_set_mask(jb, 0, 0) before the end", jb_set_mask(jb, 0, 0), JB_OK);
    check("jb_end_frame", jb_end_frame(jb), JB_OK);
    f = jb_frame(jb, &w, &h);
    snprintf(what, sizeof what, "%dx: the setting off at jb_end_frame: A 0 everywhere", scale);
    check(what, f != NULL && all_alpha(f, w, h, 0, 0), 1);
    check("opaque", jb_set_frame_alpha(jb, JB_FRAME_ALPHA_OPAQUE), JB_OK);
    f = jb_frame(jb, &w, &h);
    snprintf(what, sizeof what, "%dx: opaque, A 255 everywhere", scale);
    check(what, f != NULL && all_alpha(f, w, h, 255, 0), 1);
    jb_destroy(jb);
}

/*
 * Widescreen at 427 pixels (not a multiple of 16): jb_begin_frame clears
 * the columns past the last 16-pixel boundary with flat rectangles, the
 * mask settings off for them. A masked rectangle over the last columns in
 * the first frame; the third, on the same buffer again, draws it far from
 * them, and they are cleared to A 0.
 */
static void friendly_widescreen(int scale)
{
    static const int xs[3] = {400, 200, 10};
    jb_config c;
    jb_context *jb;
    const uint8_t *f;
    uint8_t clear[3];
    int w, h, k, x, y, bad;
    char what[96];

    memset(&c, 0, sizeof c);
    c.scale = scale;
    c.widescreen = 1;
    c.frame_alpha = JB_FRAME_ALPHA_MASK;
    jb = must_create(&c);
    clear[0] = (uint8_t)widen5((CLEAR & 0xff) >> 3);
    clear[1] = (uint8_t)widen5((CLEAR >> 8 & 0xff) >> 3);
    clear[2] = (uint8_t)widen5((CLEAR >> 16 & 0xff) >> 3);
    check("jb_set_mask(jb, 1, 0)", jb_set_mask(jb, 1, 0), JB_OK);
    for (k = 0; k < 3; ++k) {
        jb_rect r = solid(xs[k], 20, 27, 40, JB_RGB(255, 128, 0));

        check("jb_begin_frame", jb_begin_frame(jb, CLEAR), JB_OK);
        check("rect", jb_draw_rect(jb, &r), JB_OK);
        check("jb_end_frame", jb_end_frame(jb), JB_OK);
        f = jb_frame(jb, &w, &h);
        snprintf(what, sizeof what, "%dx widescreen, frame %d: size", scale, k);
        check(what, f != NULL && w == 427 * scale && h == 240 * scale, 1);
        if (f == NULL || w != 427 * scale)
            break;
        bad = 0;
        for (y = 0; y < h; ++y)
            for (x = 0; x < w; ++x) {
                const uint8_t *q = f + ((size_t)y * w + x) * 4;
                int in = x >= xs[k] * scale && x < (xs[k] + 27) * scale && y >= 20 * scale &&
                         y < 60 * scale;
                int is_clear = q[0] == clear[0] && q[1] == clear[1] && q[2] == clear[2];

                bad += q[3] != (in ? 255 : 0) || is_clear == in;
            }
        snprintf(what, sizeof what,
                 "%dx widescreen, frame %d: A 255 and the rect's colour exactly on the rect", scale,
                 k);
        check(what, bad, 0);
    }
    jb_destroy(jb);
}

/* Text drawn with jb_draw_text_blended, the mask setting off: its palette
   entry has bit 15, so its pixels have A 255 all the same. */
static void friendly_text_blended(int scale)
{
    jb_context *jb = make(scale, JB_FRAME_ALPHA_MASK, NULL, NULL);
    const uint8_t *f;
    uint8_t clear[3];
    int w, h, i, bad = 0, drawn = 0;
    char what[96];

    clear[0] = (uint8_t)widen5((CLEAR & 0xff) >> 3);
    clear[1] = (uint8_t)widen5((CLEAR >> 8 & 0xff) >> 3);
    clear[2] = (uint8_t)widen5((CLEAR >> 16 & 0xff) >> 3);
    check("jb_begin_frame", jb_begin_frame(jb, CLEAR), JB_OK);
    check("jb_draw_text_blended",
          jb_draw_text_blended(jb, 20, 20, JB_RGB(255, 255, 255), JB_BLEND_ADD, "BLEND"), JB_OK);
    check("jb_end_frame", jb_end_frame(jb), JB_OK);
    f = jb_frame(jb, &w, &h);
    check("frame", f != NULL, 1);
    for (i = 0; f != NULL && i < w * h; ++i) {
        int is_clear = f[4 * i] == clear[0] && f[4 * i + 1] == clear[1] &&
                       f[4 * i + 2] == clear[2];

        drawn += !is_clear;
        bad += f[4 * i + 3] != (is_clear ? 0 : 255);
    }
    snprintf(what, sizeof what, "%dx: blended text, A 255 exactly on its pixels", scale);
    check(what, bad == 0 && drawn > 0, 1);
    jb_destroy(jb);
}

/* Without the mask setting, a sprite's texels with bit 15 alone. */
static void friendly_texels(int scale)
{
    static const uint16_t kinds[4] = {0x0000, 0x801f, 0x7c00, JB_TEXEL_BLACK};
    jb_context *jb = make(scale, JB_FRAME_ALPHA_MASK, NULL, NULL);
    uint16_t texels[32 * 32];
    jb_texture_desc d;
    jb_texture t;
    jb_sprite s;
    const uint8_t *f;
    int w, h, i, x, y, bad = 0;
    char what[96];

    for (i = 0; i < 32 * 32; ++i)
        texels[i] = kinds[(i % 32 / 8 + i / 32 / 8) % 4];
    memset(&d, 0, sizeof d);
    d.width = d.height = 32;
    d.depth = JB_TEX_15BIT;
    d.texels = texels;
    check("jb_texture_create", jb_texture_create(jb, &d, &t), JB_OK);
    check("jb_begin_frame", jb_begin_frame(jb, CLEAR), JB_OK);
    memset(&s, 0, sizeof s);
    s.texture = &t;
    s.x = 40;
    s.y = 50;
    check("jb_draw_sprite", jb_draw_sprite(jb, &s), JB_OK);
    check("jb_end_frame", jb_end_frame(jb), JB_OK);
    f = jb_frame(jb, &w, &h);
    check("frame", f != NULL, 1);
    for (y = 0; f != NULL && y < h; ++y)
        for (x = 0; x < w; ++x) {
            int u = x / scale - 40, v = y / scale - 50, want = 0;

            if (u >= 0 && u < 32 && v >= 0 && v < 32)
                want = alpha_of(texels[v * 32 + u]);
            bad += f[((size_t)y * w + x) * 4 + 3] != want;
        }
    snprintf(what, sizeof what, "%dx: A 255 exactly on texels with bit 15", scale);
    check(what, bad, 0);
    jb_destroy(jb);
}

int main(void)
{
    static const int scales[] = {2, 3, 4, 8};
    size_t i;

    errors();
    console();
    for (i = 0; i < sizeof scales / sizeof scales[0]; ++i)
        scaled(scales[i]);
    no_allocation();
    friendly(1);
    friendly(2);
    friendly(3);
    friendly(8);
    friendly_texels(1);
    friendly_texels(3);
    friendly_widescreen(1);
    friendly_widescreen(3);
    friendly_text_blended(1);
    friendly_text_blended(2);
    return finish("api_frame_alpha");
}
