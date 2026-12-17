/* Afterglow. A midnight repair shop in shared PS1 VRAM. */
/* AFTERGLOW_MAIN: the art tool's own command line at the end (build.sh). */
#ifdef AFTERGLOW_MAIN
#define _POSIX_C_SOURCE 200809L
#include <time.h>
#endif
#include "afterglow.h"
#include <inttypes.h>
#include <jitterbug.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned int Color; /* art direction uses RRGGBB throughout */

static jb_context *gpu;
static int blend, scale, parity;
enum {
    WINDOW = 120,
    WALL_MOVE = 450,
    BENCH = 750,
    SERVICE = 1020,
    SILVER_SET = 1260,
    THROUGH = 1560,
    STATIC_START = 1740,
    ISLANDS = STATIC_START + 14,
    PULL = 1860,
    RETURN = 2070,
    RETUNE = 559,
    RETUNE_END = RETUNE + 8,
    FIRST_STRIKE = 15,
    STRIKE_INTERVAL = 15,
    BURNING = FIRST_STRIKE + 6 * STRIKE_INTERVAL,
    GLASS_Z = 1710,
    SWITCH_OFF = 2100,
    TITLE = 2148,
    W = 320,
    H = 240
};
/* At 2x magnification the 104-pixel lens covers 52 source pixels.
   Six samples per source pixel land directly on the 3x output grid. */
enum { LX = 160, LY = 120, LR = 52, LENS_SCALE = 6, LENS_SIZE = LR * LENS_SCALE };
static int tick, switches;
static float enter; /* Alignment with the glass during the final approach. */
static int peak_records, peak_frame, peak_output, peak_total, total_records;
static const char *peak_pass;
static int total_primitives;

int afterglow_records(void) { return total_records; }
int afterglow_primitives(void) { return total_primitives; }
const uint32_t *afterglow_ids(void) { return jb_frame_ids(gpu, NULL, NULL); }

enum { SUNSET, SNOW, SEA, BARS, STATIC, DIAGNOSTIC };

enum {
    HISS,
    RIBBON,
    CAUSTIC,
    NEON,
    HALO,
    RAIN,
    GLINT,
    WET,
    CONTROL,
    VENTS,
    TRIM,
    GRAIN,
    BRUSH,
    WALL,
    ROAD,
    BRICK,
    POWDER,
    BARK,
    WATER,
    RIDGE,
    FIR,
    TRACK,
    LOGS,
    PANE,
    TILE,
    MOON,
    SUN,
    TOWER,
    SAND,
    KELP,
    FISH,
    ARM,
    JOINT,
    CORD,
    REFLECTION,
    FIR_LEAN,
    FIR_WIDE,
    CRAG,
    VINYL,
    PATTERNS
};

/* Keep the two sides independent when comparing frames. */
typedef struct {
    jb_context *context;
    jb_texture feeds[6], neon, materials[PATTERNS];
    int next;
} CameraBuffer;
static CameraBuffer main_view, enhanced_view, magnified, *active;
static jb_texture *channel, *pattern;

static unsigned seed;
static const float tau = 6.28318530718f;
#define ADD JB_BLEND_ADD
#define HALF JB_BLEND_HALF
#define QTR JB_BLEND_QUARTER
#define DARK 0x0a1016
#define TEAL 0x122028
#define BLUE 0x1d3038
#define ICE 0xbfe8ff
#define AMBER 0xffb060
#define RED 0xff3a5c

/* A failed call ends the program, with the detail of the context it was
   made on. */
static void check_on(const jb_context *context, jb_result r)
{
    if (r != JB_OK) {
        fprintf(stderr, "%s - %s\n", jb_result_string(r), jb_error_string(context));
        exit(1);
    }
}

static void check(jb_result r) { check_on(gpu, r); }

static float rnd(void)
{
    seed = seed * 1664525u + 1013904223u;
    return (float)(seed >> 8) / 16777216.f;
}

static float clamp(float v) { return fmaxf(0, fminf(1, v)); }

static float ease(float t)
{
    t = clamp(t);
    return t * t * (3 - 2 * t);
}

static float square(float x) { return x * x; }

static float sixth(float x) { return square(x * x * x); }

static float length2(float x, float y) { return sqrtf(x * x + y * y); }

static Color mix(Color a, Color b, float f)
{
    f = clamp(f);
    Color c = 0;
    for (int i = 0; i < 24; i += 8)
        c |= (int)((float)((a >> i) & 255) * (1 - f) + (float)((b >> i) & 255) * f + .5f) << i;
    return c;
}

static Color dim(Color c, float f) { return mix(0, c, f); }

static Color rgb(Color c) { return JB_RGB(c >> 16, c >> 8 & 255, c & 255); }

static uint16_t word(Color c) { return JB_RGB_TO_15(rgb(c)); }

enum { BANK_X = 400, BANK_Y = 176, PHASES = 32 };

/* A zero palette word cuts out the silhouette on the crossed cards. */
static const Color paint[PATTERNS][16] = {
    [FIR] = {0, 0x080d21, 0x10182f, 0x102140, 0x163050, 0x203e58, 0x2b4968, 0x203361, 0x304678,
             0x3b5681, 0x526c98, 0x6789ae, 0x84a5c3, 0xaccce3, 0x301e32, 0x513644},
    [TRACK] = {0, 0x283974, 0x344677, 0x475997, 0x556daf, 0x738fc2, 0x94b6dc, 0x586fa2},
    [LOGS] = {0x20152a, 0x322033, 0x45263a, 0x562d3c, 0x67343f, 0x7a3d40, 0x905048, 0xb36c4c,
              0x161429, 0x322339, 0x563340, 0x79464a, 0xa8634c, 0xec9747, 0xffbf6a, 0xb4d3f1},
    [PANE] = {0x28172b, 0x491d28, 0x763025, 0xca5b24, 0xef7a23, 0xff9935, 0xffac48, 0xffc55b,
              0xffd575, 0xffef9c, 0xfff9be, 0xfff5ec, 0x642338, 0x465584, 0x86acd8, 0xddf4ff},
    [TOWER] = {0x261733, 0x521938, 0x982a34, 0xcf4241, 0xe05642, 0x673e4b, 0x976860, 0xd59879,
               0xffd198, 0xffedbc, 0xffed6b, 0xffffff},
    [KELP] = {0, 0x051830, 0x082437, 0x093440, 0x094247, 0x0b5250, 0x116958, 0x188069, 0x29a580,
              0x49b999, 0x6bcaa3},
    [FISH] = {0, 0x051840, 0x06274d, 0x104071, 0x156288, 0x2392a5, 0x71c6bf, 0xffca67, 0xf87738,
              0xfff0c3, 0x080e26},
    [REFLECTION] = {0, 0x182030, 0x203040, 0x303850, 0x384858, 0x543825, 0x894a28}};

static void palette_bank(void)
{
    check(jb_vram_reserve(gpu, BANK_X, BANK_Y, 16 * PATTERNS, PHASES));
    for (int phase = 0; phase < PHASES; phase++) {
        uint16_t pal[16];
        for (int k = 0; k < PATTERNS; k++) {
            for (int i = 0; i < 16; i++) {
                float f = (float)i / 15.f,
                      s = .5f + .5f * jb_sinf(tau * ((float)i + (float)phase * .5f) / 16.f);
                switch (k) {
                case FIR:
                case TRACK:
                case LOGS:
                case PANE:
                case TOWER:
                case KELP:
                case FISH:
                case REFLECTION:
                    pal[i] = word(paint[k][i]);
                    if (k == REFLECTION && i)
                        pal[i] |= JB_TEXEL_SEMI;
                    break;
                case FIR_LEAN:
                case FIR_WIDE:
                    pal[i] = word(paint[FIR][i]);
                    break;
                case CRAG: {
                    Color c = i < 8 ? mix(0x363450, 0x787088, (float)i / 7.f)
                                    : mix(0x9b9cc2, 0xd1d9ed, (float)(i - 8) / 7.f);
                    pal[i] = word(mix(c, 0x808080, (float)phase / ((float)PHASES - 1.f)));
                    break;
                }
                case RIDGE:
                    /* Share the rock page between all haze levels. Vertex
                       fog targets the sky, so the last CLUT is neutral grey. */
                    pal[i] =
                        word(mix(mix(0x444456, 0xb1bacd, f), 0x808080,
                                 (float)phase / ((float)PHASES - 1.f)));
                    break;
                case VINYL:
                    pal[i] = word(i ? mix(0x485861, 0xc1bfaa, f) : 0x31363b);
                    break;
                case BARK:
                case TILE:
                case SAND:
                    pal[i] = word(mix(0x454859, 0xa3a8af, f));
                    break;
                case MOON:
                case SUN:
                    pal[i] = i ? word(mix(k == MOON ? 0xbec6ea : 0xffbc57, 0xfff8d9, f)) : 0;
                    break;
                case ARM:
                case JOINT:
                    pal[i] = i ? word(mix(0x0d1118, 0xe4e8ed, f)) : 0;
                    break;
                case CORD:
                    pal[i] = word(mix(0x080910, 0x666a78, f));
                    break;
                case WATER: {
                    float crest = 1 - (float)((i + phase) % 16) / 16.f;
                    pal[i] = word(mix(0x646278, 0xc6b398, crest * crest * crest));
                    break;
                }
                case HALO:
                    pal[i] = i ? JB_TEXEL_SEMI | word(dim(0x808080, f)) : 0;
                    break;
                default:
                    pal[i] = word(mix(0x707070, 0x8f8f8f, f));
                    break;
                case HISS:
                    pal[i] = word(mix(0x506878, 0xd3ecfc, (float)((i * 7 + phase * 5) % 16) / 15.f));
                    break;
                case RIBBON:
                    pal[i] = 0x8000 | word(mix(0x4c7897, 0x8cd6ae, s));
                    break;
                case CAUSTIC:
                    pal[i] = 0x8000 | word(mix(0x091722, 0x2d726e, square(square(square(s)))));
                    break;

                case NEON: {
                    const Color pink[] = {0x3d0c1b, 0x500e20, 0x4d0b25, 0x71102a,
                                          0xb81938, 0xed1c45, 0xff4062, 0xffb5a8};
                    pal[i] = JB_TEXEL_SEMI | word(dim(pink[i % 8],
                                      phase % 3 == 0 && i > 10 ? (phase == 3 ? .21f : .67f) : 1));
                    break;
                }
                case GLINT:
                case RAIN:
                    pal[i] = i ? JB_TEXEL_SEMI | word(dim(0x9bc1d2, f)) : 0;
                    break;
                case WET:
                    pal[i] = JB_TEXEL_SEMI | word(mix(0x707070, 0x8f8f8f, f));
                    break;
                case CONTROL:
                case VENTS:
                case TRIM: {
                    const Color enamel[] = {0x050910, 0x0b1015, 0x121921, 0x19222a,
                                            0x243038, 0x314149, 0x405259, 0x52676c,
                                            0x677e84, 0x82959b, 0x95adac, 0xb0c6bb,
                                            0xe4d4ab, RED,      0xf09962, 0xffffcc};
                    pal[i] = word(enamel[i]);
                    break;
                }
                }
            }
            check(jb_vram_load(gpu, BANK_X + 16 * k, BANK_Y + phase, 16, 1, pal));
        }
    }
}

/* A failing starter. Short strikes, one long dropout, then a clean burn. */
static int neon_phase(void)
{

    int t = tick >= RETURN ? tick - RETURN + 22 : tick % 137;
    return (t == 13 || (t >= 26 && t < 30) || t == 32 || (t >= 36 && t < 43) || t == 80 ||
            t == 83 || (t >= 119 && t < 122))
               ? 3
               : 1;
}

static void colors(int phase)
{
    uint16_t pal[PATTERNS * 16];
    check(jb_vram_read(gpu, BANK_X, BANK_Y + phase, 16 * PATTERNS, 1, pal));
    for (int k = 0; k < PATTERNS; k++) {
        if (phase && k != HISS && k != RIBBON && k != CAUSTIC && k != NEON && k != WATER)
            continue;
        check(jb_palette_write(gpu, &pattern[k], 0, 16, pal + 16 * k));
    }
}

/* Six 21x32 cells, two CLUT ramps. Only the I uses the dimming ramp. */
static int lettering(int x, int y)
{
    const char *paths[] = {"AQAAIAKCKEIHAH IHKQ", "KAAAAQKQ AHIH", "AQAAIAKCKFIHAH",
                           "AQEAGAKQ CHIH",       "FAFQ",          "AQAAIAKCKEIHAH IHKQ"};
    int i = (x / 21) % 3 + 3 * (y / 32);
    float u = (float)(x % 21), v = (float)(y % 32), d = 30, a = 0, b = 0;
    int pen = 0;
    for (const char *p = paths[i]; *p;) {
        if (*p == ' ') {
            p++;
            pen = 0;
            continue;
        }
        float r = (float)(4 + 1.2 * (p[0] - 'A')), t = (float)(5 + 1.34 * (p[1] - 'A'));
        if (pen) {
            float dx = r - a, dy = t - b,
                  f = clamp(((u - a) * dx + (v - b) * dy) / (dx * dx + dy * dy));
            d = fminf(d, length2(u - a - dx * f, v - b - dy * f));
        }
        a = r;
        b = t;
        p += 2;
        pen = 1;
    }
    return (i == 4 ? 8 : 0) + (d < .56   ? 7
                               : d < 1.4 ? 6
                               : d < 1.9 ? 5
                               : d < 2.6 ? 4
                               : d < 3.5 ? 3
                               : d < 5   ? 2
                               : d < 7   ? 1
                                         : 0);
}

static int knob(float x, float y, int flip)
{
    float r = fmaxf(fmaxf(fabsf(x), fabsf(y)), (float)(.7071 * (fabsf(x) + fabsf(y))));
    if (r > 1.16)
        return 2;
    if (r > 1.02)
        return 0;
    if (r > .83)
        return y < .1 ? 9 : 4;
    if (fabsf(x + (flip ? -1 : 1) * y * .61f) < .11 && y < -.28)
        return 11;
    return (int)(2 + 3 * clamp((float)(1 - r - y * .3)));
}

static int detail_texel(int k, int x, int y)
{
    if (k == CONTROL) {
        if (y < 34)
            return knob((float)(x - 31) / 23.f, (float)((y % 17) - 8) / 6.4f, y >= 17);
        if (y == 35 && x > 9 && x < 15)
            return 13;
        if (y > 38 && y < 55 && x > 6 && x < 58)
            return y % 2 ? 1 : 6;
        if (y >= 57 && y <= 60 && x > 6 && x < 57 && x % 17 > 4)
            return y == 57 ? 9 : 6;
        return x == 1 || y == 0 ? 7 : 2;
    }
    if (k == TRIM) {
        if (x > 49)
            return knob((float)((x - 50) % 7 - 3) / 2.4f, (float)(y - 31) / 21.f, 0);
        if (x == 48 && y > 27 && y < 37)
            return 13;
        if (x < 21 && x % 5 < 4 && y > 22 && y < 40)
            return y < 25 ? 6 : 1;
        if (x > 21 && x < 47 && y > 13 && y < 51)
            return x % 2 ? 2 : 5;
        return 4;
    }
    if (x > 8 && x < 50 && y >= 9 && y < 26)
        return y % 3 ? 1 : 5;
    return 6 + (x + y) % 2;
}

/* A bough is a dark skirt of needles under a broken ridge of snow.
   Layer fresh snow on each successive branch down the trunk. */
static int fir_texel(int x, int y, int variant)
{
    if (variant == 1)
        x += (55 - y) / 10;
    int u = abs(x - 32);
    int ink = u < 3 && y > 34 ? (x == 30 ? 15 : x == 34 ? 1 : 14) : 0;
    int tiers = variant == 1 ? 10 : variant == 2 ? 7 : 8;
    for (int j = 0; j <= tiers; j++) {
        float base = (float)j * 40.f / (float)tiers, side = x < 32 ? 1 : 4;
        float length = (4 + base * .64f) * (.94f + .07f * jb_sinf((float)(j * 4) + side));
        if (variant)
            length *= .91f + .18f * jb_sinf((float)(j * 7) + side * (float)variant);
        float t = (float)u / length;
        if (t > 1 || (float)y < base)
            continue;
        float tip =
            .54f * jb_sinf((float)x * 1.8f + (float)j) + .54f * jb_cosf((float)x * .61f - (float)j);
        float dy = (float)y - base - (4 + (float)j * .67f - (float)variant) * t - tip;
        if (dy < 0 || dy > (8 + tip * 1.6f) * (1 - t * t) + 1)
            continue;
        int light = x < 32 ? 2 : 0;
        ink = 1 + light + (int)(rnd() * 2) + (dy < 5);
        float cap = (variant == 2 ? 3.4f
                     : variant    ? 1.25f
                                  : 2.1f) +
                    1.2f * jb_sinf(.47f * (float)x + (float)(j * 7)) + .7f * tip;
        if (dy < cap && dy < 4)
            ink = 7 + light + (dy < 1.2f ? 2 : 0) + (rnd() > .7f) + (j < 3);
    }
    if (y <= 6) {
        if (u > 1 + y / 2)
            return 0;
        return y < 2 || (x < 32 && y == 4) ? 10 : y < 5 ? 5 : 3;
    }
    return ink;
}

static int cabin_texel(int k, int x, int y)
{
    if (k == PANE) {
        if (y >= 56)
            return y >= 61 ? 13 : y >= 59 ? 14 : 15;
        if (x < 5 || x > 58 || y < 5 || y > 53)
            return y < 3 || x < 3 ? 0 : 2;
        if (abs(x - 31) < 3 || abs(y - 26) < 3)
            return x == 33 || y == 28 ? 3 : 12;
        return 4 + y / 10 + (abs(31 - x) < 19) - (x % 16 < 3);
    }
    int row = y % 6;
    int c = row == 0 ? 0 : row == 1 ? 6 : 5 - row / 2 + (int)(rnd() * 2);
    if (x < 4 || x > 59)
        c = row < 2 ? 1 : 6;
    if (x >= 23 && x < 41 && y >= 17) {
        c = x == 23 || x == 40 || y <= 18 ? 8 : 9 + (x % 4 != 0);
        if (x >= 27 && x <= 36 && y >= 22 && y <= 33)
            c = x == 31 || y == 27 ? 11 : 13 + (y > 27);
        if (x >= 36 && x <= 37 && y >= 42 && y <= 44)
            c = 14;
        if (y > 60)
            c = 15;
    }
    return c;
}

static int marine_texel(int k, int x, int y)
{
    if (k == TOWER) {
        int u = x % 16;
        if (y > 3 && y < 58 && u >= 6 && u < 10 && y % 16 < 6)
            return u == 6 ? 5 : 0;
        return y < 4 || y > 60 ? 1 : (y / 15 % 2 ? 2 : 7) + (u > 0) + (rnd() > .85f);
    }
    if (k == KELP) {
        int u = x - 32 - (int)(4 * jb_sinf(.18f * (float)y));
        int ink = abs(u) < 2 + y / 18 ? 3 + (u < 0) : 0;
        for (int j = 0; j < 10; j++) {
            float t = (float)((j % 2 ? 1 : -1) * u) / (14.f + (float)j);
            float d = (float)(y - 13 - 5 * j) + 13 * t + 2 * jb_sinf(t * 6 + (float)j);
            float w = 4 * jb_sinf(t * 3.14f);
            if (t >= 0 && t < 1 && fabsf(d) < w)
                ink = 2 + j % 3 + (d < 0 ? 2 : 0) + (fabsf(d) < 1 ? 3 : 0) + (t > .85f);
        }
        return ink;
    }
    float u = (float)(x - 37) / 26.f, v = (float)(y - 32) / 17.f;
    if (u * u + v * v < 1) {
        if (abs(x - 53) <= 2 && abs(y - 28) <= 3)
            return x == 52 ? 9 : 10;
        if (x < 46 && (x + y / 4) % 10 < 3)
            return 1;
        return y < 22 ? 6 : y < 27 ? 4 : y < 38 ? 2 : y < 45 ? 3 : 5;
    }
    if (x < 19 && abs(y - 32) < 21 - x && abs(y - 32) > 6 - x)
        return x < 5 ? 7 : 8;
    return x > 18 && x < 42 && abs(y - 32) < 32 - (x - 18) / 2 ? 8 : 0;
}

static int workshop_texel(int k, int x, int y)
{
    if (k == REFLECTION) {
        int u = x - y / 9, v = y - x / 12;
        if (u > 3 && u < 25 && v > 2 && v < 34 && abs(u - 14) > 1 && abs(v - 16) > 1)
            return 1 + (v < 12) + (u < 7) + (v < 6);
        if (abs(x - 50) < 3 + y - 17 && y >= 17 && y < 22)
            return y == 21 ? 6 : 5;
        return 0;
    }
    if (k == JOINT) {
        float d = length2((float)(x - 32), (float)(y - 32));
        return d > 31                ? 0
               : d > 28              ? 2
               : d > 24              ? (x + y < 60 ? 14 : 5)
               : d > 14              ? 4 + (64 - y) / 11
               : d > 11              ? 2
               : abs(x + y - 64) < 3 ? 4
                                     : 13;
    }
    if (k == CORD)
        return y < 4 || y > 53 ? 0 : y < 28 ? 11 + (x / 12 % 2) : y < 37 ? 5 : y < 46 ? 2 : 1;
    if (x < 6 || x > 57)
        return x == 5 || x == 58 ? 14 : 3;
    if (y < 9 || y > 55)
        return 2;
    return y < 18 ? 14 : y < 25 ? 10 : y < 43 ? 6 + (x / 8 + y) % 2 : 4;
}

static void textures(void)
{
    seed = 82;
    palette_bank();
    /* Leave the page ends clear so the channel pages stay together. */
    check(jb_vram_reserve(gpu, 992, 0, 32, 512));
    for (int i = 0; i < 6; i++) {
        jb_texture_desc d = {.width = 224, .height = i == 5 ? 112 : 168, .depth = 15};
        check(jb_texture_create(gpu, &d, &channel[i]));
    }
    for (int k = 0; k < PATTERNS; k++) {
        uint8_t tex[64 * 64];
        for (int y = 0; y < 64; y++)
            for (int x = 0; x < 64; x++) {
                float a = (float)x * tau / 64, b = (float)y * tau / 64;
                int index = 0;
                switch (k) {
                case HALO:
                    index = (int)(15 * square(clamp(1 - length2((float)x - 31.5f, (float)y - 31.5f) / 32)) +
                                  .5f);
                    break;
                case VINYL: {
                    /* Four squares per edge, worn lips and a few heel scuffs. */
                    int u = x % 16, v = y % 16;
                    int wear = (int)(rnd() * 2.6f) - 1;
                    if ((x + 3 * y) % 47 == 0 && u > 4 && v > 6)
                        wear -= 3;
                    index = !u || !v ? 0 : (((x ^ y) & 16) ? 12 : 6) + wear +
                                               (u == 1 || v == 1 ? 2 : 0);
                    break;
                }
                case GRAIN:
                    index = (int)(7 + 5 * jb_sinf((float)(5 * b + 1.6 * jb_sinf(a + b))) +
                            2 * jb_sinf(15 * b + jb_sinf(3 * a)) + 2 * rnd());
                    if (y == 0 || y == 32)
                        index = 0;
                    if (y == 1 || y == 33)
                        index = 15;
                    break;
                case BRUSH:
                    index = (int)(6 + 4 * jb_sinf((float)(9 * b + .4 * jb_sinf(2 * a))) + 5 * rnd());
                    break;
                case WALL:
                    index = (int)(x % 16 < 2 ? (x % 16 ? 15 : 0)
                                             : 5 + 4 * jb_sinf(2 * a + jb_sinf(3 * b)) + 6 * rnd());
                    break;
                case ROAD:
                    index = (int)(5 + 3 * jb_sinf(a + 3 * jb_sinf(7 * b)) + 8 * rnd());
                    break;
                case BRICK:
                    index = (int)(y % 8 == 0 || (x + 8 * (y / 8)) % 16 == 0 ? 0
                                  : y % 8 == 1
                                      ? 15
                                      : 4 + 4 * jb_sinf((float)(y / 8 + (x + 8 * (y / 8)) / 16)) +
                                            7 * rnd());
                    break;
                case POWDER: {
                    /* A 32-texel repeat, with broken lips on wind-carved drifts. */
                    float drift =
                        jb_sinf(4 * b + 1.4f * jb_sinf(2 * a + 2 * b) + .5f * jb_sinf(6 * a));
                    index = (int)(6 + 3 * drift + 2 * jb_sinf(2 * a + 6 * b) + 3 * rnd());
                    if (drift > .83f)
                        index += 3;
                    if (rnd() < .026f)
                        index = 15;
                    break;
                }
                case BARK:
                    index = (int)(5 + 4 * jb_sinf(12 * a + jb_sinf(2 * b)) + 5 * rnd());
                    break;
                case WATER:
                    index = (int)(8 + 3.7f * (jb_sinf(2 * a + b) + .7f * jb_sinf(a - 3 * b + 1.25f) -
                                        .4f * jb_sinf(3 * a + 2 * b)));
                    break;
                case RIDGE: {
                    float gully =
                        jb_sinf(4 * a + 2 * b + jb_sinf(3 * b) + .7f * jb_sinf(7 * b + a)) +
                        .6f * jb_sinf(9 * a + 4 * b);
                    index = (int)(7 + 3 * gully + 3 * rnd() + ((float)y < 23 + 10 * gully ? 4 : -2));
                    if (gully < -.8f && (y + x / 3) % 7 < 4)
                        index -= 3;
                    break;
                }
                case FIR:
                case FIR_LEAN:
                case FIR_WIDE:
                    index = fir_texel(x, y, k == FIR ? 0 : k == FIR_LEAN ? 1 : 2);
                    break;
                case CRAG: {
                    /* Broken snow shelves, with deep gullies running down the face. */
                    float rib = 3 * a - b + .56f * jb_sinf(5 * b + a) + .15f * jb_sinf(13 * b);
                    float line =
                        26 + 11 * jb_sinf(rib) + 7 * jb_cosf(2 * rib + b) + 4 * jb_sinf(a + 9 * b);
                    int talus = (int)(3 * rnd() + 2 * jb_sinf(3 * rib + b));
                    index = ((float)y < line || (jb_sinf(rib) > .7f && y < 51) ? 11 : 3) + talus;
                    break;
                }
                case TRACK: {
                    float u = ((float)(x - 32) + (float)(y - 32) * .17f) / 23;
                    float d = length2(u, (float)(y - 23) / 22.f);
                    d = fminf(d, length2(u * 1.2f, (float)(y - 49) / 13.f));
                    index = d > 1.14f ? 0 : d > 1 ? 7 : d > .8f ? 3 : 3 + y / 23;
                    break;
                }
                case LOGS:
                case PANE:
                    index = cabin_texel(k, x, y);
                    break;
                case TILE:
                    index = (int)(8 + 2 * jb_sinf(2 * a + b) + 4 * rnd());
                    if ((float)y > 47 + 6 * jb_sinf(3 * a) + 3 * jb_sinf(11 * a))
                        index = y > 60 ? 14 : 3 + (x % 9 != 0) * 2;
                    break;
                case SUN:
                case MOON: {
                    float d = length2((float)(x - 32), (float)(y - 32));
                    index = d > 31 || (k == MOON && length2((float)(x - 45), (float)(y - 22)) < 29) ? 0
                            : d > 28                                              ? 5
                                                                                  : 15 - y / 12;
                    break;
                }
                case SAND:
                    index = (int)(6 + 3 * jb_sinf(6 * b + 2 * jb_sinf(a + b)) + 6 * rnd());
                    break;
                case TOWER:
                case KELP:
                case FISH:
                    index = marine_texel(k, x, y);
                    break;
                case ARM:
                case CORD:
                case JOINT:
                case REFLECTION:
                    index = workshop_texel(k, x, y);
                    break;
                case HISS:
                    index = (int)(16 * rnd());
                    break;
                case RIBBON:
                    index =
                        (int)(32 + 3 * jb_sinf(2 * a + .4f * jb_sinf(b)) + 2 * jb_sinf(13 * a) + rnd());
                    break;
                case CAUSTIC:
                    index = (int)(32 + 6 * jb_sinf(2 * a + 1.4f * jb_sinf(b * 2)) +
                            5 * jb_sinf(2 * b + jb_sinf(2 * a)));
                    break;
                case NEON:
                    index = lettering(x, y);
                    break;
                case TRIM:
                case VENTS:
                case CONTROL:
                    index = detail_texel(k, x, y);
                    break;
                case WET:
                    index = (int)(5 + 4 * jb_sinf(9 * b + 2 * jb_sinf(a)) + 6 * rnd());
                    break;
                case GLINT: {
                    float d = length2((float)(x - 19), (float)(y - 18));
                    index = d < 17 && x + y < 23 ? (d > 15 ? 15 : 0) : 0;
                    break;
                }
                case RAIN:
                    index = fabsf((float)(x - 48) + .53f * (float)y) < 6 ? 2 + y / 5 : 0;
                    break;
                }
                if (k >= GRAIN || k == WET)
                    index = index < 0 ? 0 : index > 15 ? 15 : index;
                tex[y * 64 + x] = index & 15;
            }
        jb_texture_desc d = {64, 64, 4, tex, NULL, 0};
        check(jb_texture_create(gpu, &d, &pattern[k]));
    }

    jb_texture_desc d = {.width = 64, .height = 64, .depth = 15};
    check(jb_texture_create(gpu, &d, &active->neon));
    colors(0);
}

typedef jb_vec3 V;

static V v(float x, float y, float z) { return (V){x, y, z}; }

static V add(V a, V b) { return v(a.x + b.x, a.y + b.y, a.z + b.z); }

static V mul(V a, float s) { return v(a.x * s, a.y * s, a.z * s); }

static V sub(V a, V b) { return add(a, mul(b, -1)); }

static V lerp(V a, V b, float t) { return add(a, mul(sub(b, a), t)); }

static V delta(V a, float x, float y, float z) { return add(a, v(x, y, z)); }

/* One rail in shop coordinates, mm. Both tracks use the same time knots.
   The two coincident projection planes at the ends of the broadcasts are
   connected by a hidden leg while the camera is inside the sets. */
typedef struct {
    int t;
    V eye, aim;
    float focal;
} Key;
static const Key rail[] = {{0, {2110, 787, 9140}, {-1210, 1285, 1500}, 332},
                           {120, {1760, 843, 8040}, {-1030, 1490, 1500}, 330},
                           {250, {986, 945, 6110}, {-540, 1825, 1370}, 323},
                           {322, {338, 1110, 3880}, {-307, 1420, 680}, 279},
                           {390, {-132, 1275, 2020}, {-140, 1290, 0}, 235},
                           {450, {104, 1310, 1390}, {75, 1270, 0}, 213},
                           {516, {706, 1300, 1155}, {265, 1264, 0}, 211},
                           {549, {902, 1100, 1060}, {30, 1080, 0}, 204},
                           {608, {695, 385, 1160}, {-595, 18, 85}, 185},
                           {657, {-94, 330, 1130}, {-1400, 12, 152}, 183},
                           {698, {-865, 567, 1175}, {-1850, 426, 238}, 199},
                           {750, {-1815, 1370, 1390}, {-2080, 996, 338}, 253},
                           {804, {-2315, 1356, 1429}, {-2318, 970, 412}, 270},
                           {973, {-2324, 1352, 1420}, {-2321, 968, 408}, 270},
                           {1020, {-2140, 1435, 1265}, {-2040, 1120, 205}, 271},
                           {1075, {-1860, 1403, 703}, {-1820, 1345, 40}, 271},
                           {1110, {-1829, 1374, 552}, {-1820, 1364, 40}, 271},
                           {1252, {-1810, 1360, 540}, {-1817, 1363, 40}, 271},
                           {1302, {-1628, 1352, 1135}, {-1598, 1330, 47}, 256},
                           {1360, {-811, 1305, 1320}, {-270, 1190, 0}, 233},
                           {1418, {308, 1140, 1320}, {604, 1012, 0}, 257},
                           {1480, {794, 1010, 1065}, {681, 965, 0}, 302},
                           {1559, {638, 947, 703}, {638, 947, 0}, 311},
                           {1860, {-277, 947, 522}, {-277, 947, 0}, 311},
                           {1911, {-417, 990, 863}, {-260, 980, 0}, 278},
                           {1963, {-253, 1210, 1480}, {-219, 1180, 0}, 223},
                           {2014, {116, 1190, 3050}, {-310, 1280, 390}, 260},
                           {2070, {847, 997, 6520}, {-561, 1840, 1130}, 329},
                           {2142, {1160, 924, 7740}, {-760, 1700, 1350}, 334},
                           {2220, {1530, 830, 8850}, {-1000, 1460, 1500}, 336}};

static float distance(V a, V b)
{
    V d = sub(a, b);
    return sqrtf(jb_vec3_dot(d, d));
}
static V cubic(V a, V b, V da, V db, float t)
{
    return add(lerp(a, b, ease(t)), mul(sub(mul(da, 1 - t), mul(db, t)), t * (1 - t)));
}
enum { KEYS = sizeof rail / sizeof *rail, SAMPLES = 96 };
typedef struct {
    V point, dir;
    float length, speed, arc[SAMPLES + 1];
} Knot;
static Knot tracks[2][KEYS];

static void prepare_track(Knot *k, int aim)
{
    for (int i = 0; i < KEYS; i++)
        k[i].point = aim ? rail[i].aim : rail[i].eye;
    for (int i = 0; i < KEYS; i++) {
        V a = i ? sub(k[i].point, k[i - 1].point) : sub(k[1].point, k[0].point);
        V b = i + 1 < KEYS ? sub(k[i + 1].point, k[i].point) : a;
        k[i].dir = jb_vec3_normalize(add(jb_vec3_normalize(a), jb_vec3_normalize(b)));
        k[i].length = distance(b, v(0, 0, 0));
    }
    float prev = 0;
    for (int i = 0; i < KEYS - 1; i++) {
        Knot *p = k + i;
        V last = p->point;
        for (int j = 1; j <= SAMPLES; j++) {
            V q = cubic(p->point, p[1].point, mul(p->dir, p->length), mul(p[1].dir, p->length),
                        (float)j / (float)SAMPLES);
            p->arc[j] = p->arc[j - 1] + distance(q, last);
            last = q;
        }
        float speed = p->arc[SAMPLES] / (float)(rail[i + 1].t - rail[i].t);
        p->speed = i ? 2 * prev * speed / (prev + speed) : speed * .6f;
        prev = speed;
    }
    k[KEYS - 1].speed = prev;
}

static V follow(const Knot *p, float t, int dt)
{
    float d = p->arc[SAMPLES] * ease(t) + (float)dt * t * (1 - t) * ((1 - t) * p->speed - t * p[1].speed);
    int j = 1;
    while (j < SAMPLES && p->arc[j] < d)
        j++;
    float u = ((float)(j - 1) + (d - p->arc[j - 1]) / (p->arc[j] - p->arc[j - 1])) / (float)SAMPLES;
    return cubic(p->point, p[1].point, mul(p->dir, p->length), mul(p[1].dir, p->length), u);
}

static Key pose(int f)
{
    if (!(_Bool)tracks[0][0].length) {
        prepare_track(tracks[0], 0);
        prepare_track(tracks[1], 1);
    }
    int i = 0;
    while (f > rail[i + 1].t)
        i++;
    int dt = rail[i + 1].t - rail[i].t;
    float t = (float)(f - rail[i].t) / (float)dt;
    return (Key){f, follow(tracks[0] + i, t, dt), follow(tracks[1] + i, t, dt),
                 rail[i].focal + (rail[i + 1].focal - rail[i].focal) * ease(t)};
}

static jb_camera cam;
static V forward, right, up;
static float bias;
/* Like a billboard sort point for a stack of mesh decals. Keep the
   layer offsets relative to one point even at a grazing angle. */
static const V *anchor;
static int cull;

enum { PLAIN = -1 };

static void fog(Color c, int start, int finish)
{
    check(jb_set_fog(gpu, rgb(c), (float)start, (float)(switches & FOG ? finish : 0)));
}

static void begin(void)
{
    check(jb_begin_frame(gpu, rgb(DARK)));
    seed = 903;
    bias = 0;
    blend = 0;
    cull = 0;
    check(jb_set_fog(gpu, 0, 0, 0));
}

static void look(V eye, V at, int h, int far)
{
    cam = (jb_camera){
        .eye = eye, .target = at, .projection = (float)h, .z_near = 60, .z_far = (float)far};
    forward = jb_vec3_normalize(sub(at, eye));
    right = jb_vec3_normalize(jb_vec3_cross(forward, v(0, 1, 0)));
    up = jb_vec3_cross(right, forward);
    check(jb_set_camera(gpu, &cam));
    jb_light key = {{.55f, -.85f, -.7f}, rgb(0x675e57), 1};
    jb_light fill = {{-.8f, -.32f, .15f}, rgb(0x26394a), 1};
    check(jb_set_ambient(gpu, rgb(0xbcc2cf)));
    check(jb_set_light(gpu, 0, &key));
    check(jb_set_light(gpu, 1, &fill));
}

static int end(const char *name)
{
    jb_result r = jb_end_frame(gpu);
    jb_stats st;
    check(jb_frame_stats(gpu, &st));
    if (st.refused)
        fprintf(stderr, "%s: %s\n", st.first_refused_function, st.first_refused_detail);
    check(r);
    if (st.refused || st.dropped_full || st.culled_near) {
        fprintf(stderr, "%s frame %d: refused %d dropped %d near %d\n", name, tick, st.refused,
                st.dropped_full, st.culled_near);
        exit(1);
    }
    int y = parity * H;
    parity ^= 1;
    total_records += st.records;
    total_primitives += st.records + st.console_draws;
    if (peak_records < st.records) {
        peak_records = st.records;
        peak_frame = tick;
        peak_pass = name;
    }
    if (total_records > peak_total)
        peak_total = total_records;
    return y;
}

/* Coordinates in millimetres in the shop. Author quads TL, TR, BR, BL
   for the texture, reverse the indices for the outward GTE normal. */
static void patch(V a, V b, V c, V d, Color ca, Color cb, Color cc, Color cd, const jb_texture *tex,
                  int u, int t, int r, int bot, int n, int lit)
{
    V p[] = {a, b, c, d};
    /* Cull whole faces behind the eye and outside the view before
       submitting to the GTE. Leave intersecting edges to its clipper. */
    int wide_floor = tex == &pattern[VINYL] && (switches & WIDE);
    int lens = active == &magnified;
    int outside = lens ? 991 : wide_floor ? 63 : 31;
    int hw = active == &magnified ? LR / 2 + 3 : 164;
    /* The large floor faces can straddle the eye while entirely below
       the last scanline. Reject them at the actual bottom of the view. */
    int hh = active == &magnified ? LR / 2 + 3 : tex == &pattern[VINYL] ? H / 2 : 124;
    for (int i = 0; i < n && outside; i++) {
        V to = sub(p[i], cam.eye);
        float z = jb_vec3_dot(to, forward), x = jb_vec3_dot(to, right) * cam.projection,
              y = jb_vec3_dot(to, up) * cam.projection;
        /* Four more separating planes bound the circular mask.
           41 = ceil(sqrt(2) * 26) plus four pixels of GTE margin. */
        int corners = 0;
        if (lens)
            corners = ((x + y > 41 * z) << 6) | ((x - y > 41 * z) << 7) |
                      ((y - x > 41 * z) << 8) | ((-x - y > 41 * z) << 9);
        outside &= corners | (z < cam.projection * .5f + 3) | ((x > (float)hw * z) << 1) |
                   ((x < (float)(-hw) * z) << 2) |
                   ((y > (float)hh * z) << 3) | ((y < (float)(-hh) * z) << 4) |
                   /* The 16:9 crop ends 90 pixels below centre. A tile
                      straddling the eye can miss the bottom-right corner
                      without being entirely below or right of the view. */
                   ((x - y * .15f > (164 + 94 * .15f) * z) << 5);
    }
    if (outside)
        return;
    jb_gte_vec pos[4];
    for (int i = 0; i < 4; i++)
        pos[i] = (jb_gte_vec){(int16_t)lroundf(p[i].x), (int16_t)lroundf(p[i].y),
                              (int16_t)lroundf(p[i].z)};
    uint32_t cols[] = {rgb(ca), rgb(cb), rgb(cc), rgb(cd)};
    uint8_t uv[] = {(uint8_t)u, (uint8_t)t,   (uint8_t)r, (uint8_t)t,
                    (uint8_t)r, (uint8_t)bot, (uint8_t)u, (uint8_t)bot};
    jb_mesh_face face = {{2, 1, 0, 3}, (uint16_t)n, 0};
    jb_material mat = {.texture = tex, .blend = blend, .unlit = !lit, .double_sided = !cull};
    jb_mesh mesh = {4, pos, NULL, cols, uv, 1, &face, 1, &mat};
    jb_mesh_draw draw = {.mesh = &mesh, .depth_bias = bias};
    if (anchor) {
        V middle = mul(add(add(a, b), add(c, d)), .25f);
        draw.depth_bias += jb_vec3_dot(forward, sub(*anchor, middle));
    }
    jb_draw_mesh_ex(gpu, &draw);
}

static void quad(int m, V a, V b, V c, V d, Color x, Color y, Color z, Color w)
{
    patch(a, b, c, d, x, y, z, w, m < 0 ? NULL : &pattern[m], 0, 0,
          (m == GRAIN || m == BRUSH || m == ROAD || m == WALL) ? 31 : 63,
          (m == GRAIN || m == BRUSH || m == ROAD || m == WALL) ? 31 : 63, 4,
          m >= GRAIN && m <= BRICK);
}

static void tri(int m, V a, V b, V c, Color x, Color y, Color z)
{
    patch(a, b, c, c, x, y, z, z, m < 0 ? NULL : &pattern[m], 0, 0, 63, 63, 3,
          m >= GRAIN && m <= BRICK);
}

static void grad(int m, V a, V b, V c, V d, Color x, Color y) { quad(m, a, b, c, d, x, x, y, y); }

static void front(int m, V p, float w, float h, Color a, Color b)
{
    grad(m, delta(p, 0, h, 0), delta(p, w, h, 0), delta(p, w, 0, 0), p, a, b);
}

static void ground(int m, V p, float w, float depth, Color a, Color b)
{
    grad(m, delta(p, 0, 0, -depth), delta(p, w, 0, -depth), delta(p, w, 0, 0), p, a, b);
}

/* Origin at bottom left on the front face. */
static void box(int m, V p, float w, float h, float d, Color a, Color b, int lid)
{
    V r = delta(p, w, 0, 0), u = delta(p, 0, h, 0), q = delta(r, 0, h, 0);
    V back = v(0, 0, -d);
    cull = 1;
    front(m, p, w, h, a, b);
    grad(m, add(q, back), add(u, back), add(p, back), add(r, back), a, b);
    grad(m, q, add(q, back), add(r, back), r, dim(a, .68f), dim(b, .62f));
    grad(m, add(u, back), u, p, add(p, back), dim(a, .77f), dim(b, .7f));
    if (lid)
        ground(m, u, w, d, dim(a, .7f), a);
    grad(m, p, r, add(r, back), add(p, back), dim(b, .4f), DARK);
    cull = 0;
}

static void block(int m, V p, float w, float h, float d, Color a, Color b)
{
    box(m, p, w, h, d, a, b, 1);
}

static void line(V a, V b, Color x, Color y)
{
    jb_line3d l = {a, b, rgb(x), rgb(y), blend, bias};
    jb_draw_line3d(gpu, &l);
}

static void strip(V a, V b, float width, Color x, Color y)
{
    V t = mul(jb_vec3_normalize(jb_vec3_cross(forward, sub(b, a))), width * .5f);
    quad(PLAIN, add(a, t), add(b, t), sub(b, t), sub(a, t), x, y, y, x);
}

static void glow(V p, float w, float h, Color tint, float offset)
{
    if (jb_vec3_dot(forward, sub(p, cam.eye)) < cam.projection * .5f + 4 || !tint)
        return; /* A zero billboard tint means neutral. */
    jb_billboard b = {.texture = &pattern[HALO],
                      .position = p,
                      .width = w,
                      .height = h,
                      .tint = rgb(tint),
                      .blend = ADD,
                      .sort_point = anchor,
                      .depth_bias = bias + offset};
    jb_draw_billboard(gpu, &b);
}

static V circle(V p, V u, V w, float a)
{
    return add(p, add(mul(u, jb_cosf(a)), mul(w, jb_sinf(a))));
}

static void disc(V p, V u, V w, Color c, Color rim, int n)
{
    for (int i = 0; i < n; i++)
        tri(PLAIN, p, circle(p, u, w, (float)i * tau / (float)n),
            circle(p, u, w, (float)(i + 1) * tau / (float)n), c, rim, rim);
}

static void rod(V a, V b, float radius, int n, Color c)
{
    V axis = jb_vec3_normalize(sub(b, a));
    V u = mul(jb_vec3_normalize(jb_vec3_cross(axis, fabsf(axis.z) > .9 ? v(0, 1, 0) : v(0, 0, 1))),
              radius);
    V t = jb_vec3_cross(axis, u);
    for (int i = 0; i < n; i++) {
        float f = tau * (float)i / (float)n, g = tau * (float)(i + 1) / (float)n;
        grad(BRUSH, circle(b, u, t, f), circle(b, u, t, g), circle(a, u, t, g), circle(a, u, t, f),
             c, dim(c, .68f));
    }
}

static float pool(float x, float z, float w, float d)
{
    return clamp(1 - x * x / (w * w) - z * z / (d * d));
}

/* Broadcasts use a centred 224x168 crop at 70% projection. */
static void sky(Color top, Color horizon, Color bottom)
{
    front(PLAIN, v(-11000, 9700, -12800), 22000, 4000, top, top);
    front(PLAIN, v(-11000, 1700, -12800), 22000, 8000, top, horizon);
    front(PLAIN, v(-11000, -1900, -12800), 22000, 3600, horizon, bottom);
}

static void aurora(void)
{
    sky(0x050b29, 0x384f93, 0xff9cb8);
    for (int i = 0; i < 30; i++) {
        float y = 1250 + 6450 * rnd();
        V p = v((float)(14600 * (rnd() - .5)), y, -11000);
        float r = 42 + 24 * rnd();
        jb_billboard star = {
            .position = p, .width = r, .height = r, .tint = rgb(mix(0x7b99c3, ICE, rnd()))};
        jb_draw_billboard(gpu, &star);
    }
    jb_billboard moon = {
        .texture = &pattern[MOON], .position = v(-4430, 2710, -9700), .width = 975, .height = 975};
    jb_draw_billboard(gpu, &moon);
    blend = ADD;
    for (int j = 0; j < 2; j++) {
        V prev[4];
        Color col[4];
        for (int i = 0; i <= 48; i++) {
            float t = (float)i / 48.f, a = t * tau;
            float z = -8200 + 970 * jb_sinf((float)(2 * a + .1)) + (float)(j * 700);
            float x = (float)(12800 * (t - .5) + 350 * jb_sinf((float)(a * 2 + 1.4)));
            float y = 2960 - 730 * jb_sinf(a + 1) - 395 * jb_sinf((float)(2 * a + .4)) -
                      155 * jb_sinf(3 * a) - (float)(j * 800);
            float h = 2300 + 480 * jb_sinf(a + 1) + 260 * jb_sinf(a * 3) + 180 * jb_sinf(19 * a);
            float k = (float)((.53 + .44 * jb_cosf((float)(2 * a + 1.4)) + .05 * jb_sinf(17 * a)) *
                              (j ? .42 : 1));
            V b = v(x, y, z);
            V edge[] = {delta(b, -780, (float)(h * 1.5), -530), delta(b, -310, (float)(h * .4), -200), b,
                        delta(b, 70, -225, 25)};
            Color shade[] = {0, dim(0x0a6356, k), dim(0x38cd79, k), 0};
            if (i)
                for (int m = 0; m < 3; m++)
                    patch(prev[m], edge[m], edge[m + 1], prev[m + 1], col[m], shade[m],
                          shade[m + 1], col[m + 1], &pattern[RIBBON], ((i - 1) % 16) * 4, m * 20,
                          ((i - 1) % 16) * 4 + 3, (m + 1) * 20, 4, 0);
            memcpy(prev, edge, sizeof edge);
            memcpy(col, shade, sizeof shade);
        }
    }
    blend = 0;
}

static void peak(V p, float radius, float h, Color snow, Color shadow, int material)
{
    /* As in the archipelago demo, distance reduces contrast in the
       palette as well as moving the vertex colours towards the haze. */
    jb_texture rock = pattern[material];
    float haze = material == CRAG ? clamp((-p.z - 4350) / 3050) : clamp((-p.z - 2900) / 5600);
    rock.clut_x = BANK_X + 16 * material;
    rock.clut_y = BANK_Y + (switches & FOG ? (int)(haze * (PHASES - 1)) : 0);
    V summit = delta(p, radius * .28f * jb_sinf(p.x), h, 0);
    V last = delta(p, -radius, 0, 0), shoulder = lerp(last, summit, .52f);
    for (int i = 1; i <= 6; i++) {
        float a = (float)i * tau / 12;
        V next = delta(p, -radius * jb_cosf(a), 0, (float)(radius * .55 * jb_sinf(a)));
        V edge = lerp(next, summit, .45f + .15f * jb_sinf((float)(i * 7) + p.x));
        edge.x += radius * .1f * jb_sinf((float)(i * 4) + p.z);
        Color sun = mix(snow, shadow, (float)(i <= 3 ? .05 : .57));
        Color fold = mix(sun, shadow, .33f + .23f * jb_sinf((float)(4 * i) + p.x));
        int u = material == CRAG ? (i * 11 + (int)fabsf(p.x)) % 34 : 0;
        patch(shoulder, edge, summit, summit, fold, fold, sun, sun, &rock, u, 29, u + 30, 0, 3, 0);
        patch(shoulder, edge, next, last, fold, fold, shadow, dim(shadow, .9f), &rock, u, 29, u + 30,
              63, 4, 0);
        last = next;
        shoulder = edge;
    }
}

static void pine(V p, float h, int near)
{
    int choice = (int)fabsf(p.x * 17 + p.z * 13) % 6;
    int fir = (int[]){FIR, FIR_LEAN, FIR_WIDE}[choice % 3];
    float r = h * (fir == FIR ? .236f : fir == FIR_LEAN ? .182f : .282f);
    V t = delta(p, 0, h, 0);
    V across = jb_vec3_normalize(v(-p.z, 0, -p.x));
    V along = v(-across.z, 0, across.x);
    for (int i = 0; i < 2; i++) {
        float a = -.48f + (float)i * tau / 4;
        V w = mul(add(mul(across, jb_cosf(a)), mul(along, jb_sinf(a))), r);
        Color light = near ? 0x8690a0 : 0x505e76;
        Color top = i ? dim(light, .77f) : light, foot = dim(light, .66f);
        V crown = mul(w, .73f);
        int u = (choice >= 3) ^ i ? 63 : 0;
        /* Both crossed cards share a centre. Resolve the one-unit
           rounding differences in their average GTE depths consistently. */
        if (i)
            bias -= 12;
        patch(sub(t, crown), add(t, crown), add(p, w), sub(p, w), top, top, foot, foot,
              &pattern[fir], u, 0, 63 - u, 63, 4, 0);
        if (i)
            bias += 12;
    }
}

static V chalet_point(V p, float s, float x, float y, float z)
{
    return delta(p, (float)((x * .82 - z * .57) * s), y * s, (float)((z * .82 + x * .57) * s));
}

static void cabin(V p, float s)
{
#define C(x, y, z) chalet_point(p, s, x, y, z)
    bias = 110 * s;
    grad(LOGS, C(-165, 220, 170), C(165, 220, 170), C(165, 0, 170), C(-165, 0, 170), 0x82727a,
         0x695462);
    patch(C(165, 220, 170), C(165, 220, -170), C(165, 0, -170), C(165, 0, 170), 0x604c62, 0x604c62,
          0x423453, 0x423453, &pattern[LOGS], 0, 0, 22, 63, 4, 0);
    bias = -48 * s;
    patch(C(-165, 210, 170), C(165, 210, 170), C(0, 360, 170), p, 0x786570, 0x786570, 0x403054, 0,
          &pattern[LOGS], 4, 35, 22, 0, 3, 0);
    for (int j = 0; j < 2; j++)
        for (int i = 0; i < 2; i++) {
            V q = j ? C(168, 43, (float)(96 - 192 * i)) : C((float)(96 - 192 * i), 43, 173);
            V dx = mul(j ? v(.57f, 0, -.82f) : v(.82f, 0, .57f), s * 48);
            V dy = v(0, s * 117, 0);
            bias = -32 * s;
            grad(PANE, add(sub(q, dx), dy), add(add(q, dx), dy), add(q, dx), sub(q, dx), 0x988482,
                 0x888880);
            glow(add(q, mul(dy, .5)), 242 * s, 249 * s, 0xa33f0b, -12);
        }
    glow(C(0, 92, 190), 188 * s, 274 * s, 0xe36619, -93 * s);
    for (int i = -1; i <= 1; i += 2) {
        V a = C(0, 383, 205), b = C(0, 383, -205), c = C((float)(202 * i), 200, -205),
          d = C((float)(202 * i), 200, 205);
        bias = -55 * s;
        grad(TILE, a, b, c, d, 0xcfdefa, 0x87a2da);
        bias = -168 * s;
        grad(POWDER, a, d, delta(d, 0, -24 * s, 0), delta(a, 0, -24 * s, 0), 0xe8f4ff, 0x97b8e5);
        grad(BARK, d, c, delta(c, 0, -18 * s, 0), delta(d, 0, -18 * s, 0), 0x354672, 0x586ca3);
    }
    V chim = C(93, 272, -95);
    bias = -95 * s;
    block(BARK, chim, 45 * s, 140 * s, 42 * s, 0x3f3b64, 0x1b1538);
    block(POWDER, delta(chim, -9 * s, 131 * s, 6 * s), 64 * s, 15 * s, 62 * s, 0xfcfaff, ICE);
    bias = 0;
#undef C
}

static V drift(int i, int j, Color *c)
{
    float x = (float)(i * 410), z = (float)(-520 - j * 326);
    float ridge = clamp((fabsf(x) - 530) / 900);
    float y = ridge * (110 + 88 * jb_sinf((float)(x * .004 + z * .005))) +
              clamp((-z - 2240) / 850) * 74 * jb_sinf((float)(x * .004));
    float l = clamp((-z - 510) / 1550);
    *c = mix(0x3e559d, 0xc4dbff, (float)(l * .89 + ridge * .11));
    *c = mix(*c, 0xffdfdf, (float)(pool(x - 180, z + 1610, 505, 465) * .59));
    *c = dim(*c, .92f + .08f * jb_cosf((float)(x * .004 + z * .002)));
    return v(x, y, z);
}

static void snow(int small)
{
    /* Same eye, axis and animation on both sides of the handover. Scale the
       focal length by the broadcast crop (224 / 320). */
    float glide = ease((float)(tick - THROUGH - 2) / 185.f);
    float lift = ease((float)(tick - THROUGH - 14) / 173.f);
    float travel = 184 * ease((float)(tick - THROUGH + 34) / 123.f) + 160 * glide;
    V eye = v(0, 367 + 43 * lift, -travel);
    look(eye, delta(eye, 0, 306 + 49 * lift, -2000), small ? 165 : 236, 15400);
    aurora();
    seed = 522;
    fog(0x505699, 3100, 7040);
    for (int j = 0; j < 2; j++)
        for (int i = -6; i <= 6; i++) {
            float h = 830 + 920 * rnd() - (float)(j * 290);
            float z = (float)(-6650 + j * 1480) + 300 * rnd();
            peak(v((float)(i * 820) + 330 * rnd(), -180, z), 1000, h, 0xc8c5ed, 0x373760, CRAG);
        }
    fog(0x8089bf, 2320, 7060);
    for (int j = travel > 298 ? 1 : 0; j < 14; j++)
        for (int i = -10; i < 10; i++) {
            if (abs(i * 410) > 990 + 310 * j)
                continue;
            Color a, b, c, d;
            V A = drift(i, j + 1, &a), B = drift(i + 1, j + 1, &b), D = drift(i, j, &d),
              E = drift(i + 1, j, &c);
            /* Break near ties on the folded edge of each drift. */
            bias = (float)(220 + (i & 1) * 14);
            patch(A, B, E, D, a, b, c, d, &pattern[POWDER], (i & 1) * 32, (j & 1) * 32,
                  (i & 1) * 32 + 31, (j & 1) * 32 + 31, 4, 0);
        }
    bias = 0;
    for (int i = 0; i < 51; i++) {
        float x = (float)((rnd() - .5) * 5400), z = -3250 - 1350 * rnd();
        pine(v(x, 0, z), 220 + rnd() * 475, 0);
    }
    for (int i = 0; i < 14; i++) {
        float h = 245 + rnd() * 320;
        pine(v((float)(-730 + 109 * i), 0, -2590 - 360 * rnd()), h, 0);
    }
    cabin(v(-1280, 81, -3010), .76f);
    for (int i = 0; i < 12; i++) {
        float f = (float)i / 12.f, x = 188 - 440 * f + 93 * jb_sinf(f * 5) + (float)((i % 2) * 56);
        Color light = mix(0xa5a4a8, 0x454e67, f);
        ground(TRACK, v(x, 4, (float)(-1660 + 80 * i)), 43, 60, light, light);
    }
    blend = HALF;
    bias = 50;
    quad(PLAIN, v(251, 4, -2050), v(528, 4, -2030), v(950, 4, -1540), v(488, 4, -1430), 0x091236,
         0x091236, 0x698ac3, 0x465795);
    blend = 0;
    cabin(v(343, 0, -1980), 1.14f);
    pine(v(-1180, 0, -2110), 502, 1);
    pine(v(-1300, 0, -2200), 741, 1);
    pine(v(-1020, 0, -2020), 323, 1);
    pine(v(1070, 0, -2420), 481, 1);
    pine(v(1210, 0, -2380), 356, 1);
    pine(v(1430, 0, -2670), 524, 1);
    blend = HALF;
    bias = 36;
    tri(PLAIN, v(-390, 0, -1380), v(-271, 0, -1380), v(-540, 0, -754), 0x080f36, 0x080f36,
        0x51649a);
    bias = 0;
    blend = 0;
    pine(v(-330, 0, -1380), 849, 1);
    check(jb_set_fog(gpu, 0, 0, 0));
    /* A wrap is always above the top edge. Ease out at the snow line. */
    seed = 427;
    blend = ADD;
    for (int i = 0; i < 132; i++) {
        float z = -845 - 1970 * rnd(), x = -z * 1.54f * (rnd() - .5f);
        int period = 240 + (int)(rnd() * 205);
        float y = (380 - .81f * z) * (1 - ((float)((tick + i * 73) % period)) / (float)period);
        x += 71 * jb_sinf((float)i * 2.2f + (float)tick * .026f);
        Color c = dim(0xb6dbf9, (.42f + .37f * rnd()) * clamp(y / 150));
        front(PLAIN, v(x, y, z), 8, 10, c, dim(c, .63f));
    }
    blend = 0;
}

static void sunset(int small)
{
    float drift = tick < ISLANDS ? 0 : 52 * (1 - ease((float)(tick - ISLANDS) / 106.f));
    look(v(-drift, 290 + drift * .18f, drift), v(0, 260, -1000), small ? 157 : 224, 15500);
    sky(0x241c53, 0xe95b70, 0xffc562);
    jb_billboard sun = {
        .texture = &pattern[SUN], .position = v(940, 1020, -9300), .width = 1760, .height = 1760};
    jb_draw_billboard(gpu, &sun);
    glow(sun.position, 9400, 9400, 0xff6a27, -3);
    for (int i = 0; i < 28; i++) {
        float y = 900 + 3500 * rnd();
        V a = v(11000 * rnd() - 5500, y, -8100);
        blend = QTR;
        float h = 20 + 95 * rnd();
        front(PLAIN, a, 600 + 1800 * rnd(), h, 0xf25c62, 0xffb886);
    }
    blend = 0;
    fog(0xcb5874, 2200, 9600);
    for (int i = -6; i <= 6; i++) {
        float h = 215 + 730 * rnd();
        /* Stagger overlapping folds of the neighbouring islands. */
        bias = (i & 1) ? 34 : 0;
        peak(v((float)(880 * i), -50, -6800 + 900 * rnd()), 1120, h, 0x763252, 0x3b1a41, RIDGE);
    }
    /* Adjacent water tiles share wave heights and light. Along the
       sun path the pale ripple crests pick up more of the orange sky. */
    bias = 220;
    float depth[19] = {430};
    for (int j = 1; j <= 18; j++)
        depth[j] = depth[j - 1] * 1.175f;
    for (int j = 0; j < 18; j++)
        for (int i = -8; i < 8; i++) {
            V q[4];
            Color c[4];
            for (int k = 0; k < 4; k++) {
                float z = -depth[j + (k < 2)];
                float x = (float)(650 * (i + (k == 1 || k == 2)));
                float f = clamp((-z - 430) / 1720);
                float swell = jb_sinf(.007f * x + z * .023f) + .4f * jb_sinf(.016f * x - z * .03f);
                q[k] = v(x, 5 * swell, z);
                Color dusk = mix(0x312658, 0xeb6571, f);
                c[k] = mix(dusk, 0xffb073, .32f * f * pool(x + z * .1f, 0, 660, 1));
                c[k] = dim(c[k], .9f + .07f * swell);
            }
            quad(WATER, q[0], q[1], q[2], q[3], c[0], c[1], c[2], c[3]);
        }
    bias = 0;
    for (int i = 0; i < 190; i++) {
        float z = -580 - 2460 * rnd(), r = rnd();
        float x = (float)(-z * (.095 + .66 * r * r * r * (rnd() - .5)));
        blend = ADD;
        float d = 6 + 30 * rnd();
        ground(PLAIN, v(x, 5, z), 20 + 85 * rnd(), d, 0xffb45a, 0x8c4328);
    }
    blend = 0;
    for (int j = 0; j < 3; j++) {
        V p = j == 0 ? v(-730, 0, -1830) : j == 1 ? v(1220, 0, -2120) : v(-480, 0, -663);
        peak(p, j == 2 ? 395 : 547, j == 2 ? 144 : 234, 0x482340, 0x161331, RIDGE);
        if (j == 0) {
            V q = delta(p, -38, 96, 0);
            V foot = delta(q, 38, 0, -38), top = delta(foot, 0, 314, 0);
            for (int k = 0; k < 8; k++) {
                float a = (float)k * tau / 8, b = (float)(k + 1) * tau / 8;
                V l = v(jb_cosf(a), 0, jb_sinf(a)), r = v(jb_cosf(b), 0, jb_sinf(b));
                Color sunlit = mix(0x452f4a, 0xa79b87, .5f + .5f * jb_cosf(a));
                patch(add(top, mul(l, 45)), add(top, mul(r, 45)), add(foot, mul(r, 75)),
                      add(foot, mul(l, 75)), sunlit, sunlit, dim(sunlit, .65f), dim(sunlit, .65f),
                      &pattern[TOWER], 0, 0, 15, 63, 4, 0);
            }
            block(BRUSH, delta(q, -13, 300, 10), 103, 68, 102, 0xfffcba, AMBER);
            peak(delta(q, 32, 358, -38), 104, 61, 0x882532, 0x35183c, RIDGE);
            glow(delta(q, 34, 330, 20), 460, 460, 0xff852d, -60);
        }
    }
    for (int i = 0; i < 6; i++) {
        V p = v((float)(-1190 + 140 * i), 980 + rnd() * 260, -2800);
        line(delta(p, -53, 20, 20), p, 0x45223b, 0x200e25);
        line(p, delta(p, 55, 25, -16), 0x200e25, 0x45223b);
    }
}

static void fish(V p, float s, Color col)
{
    front(FISH, delta(p, (float)(-1.35 * s), (float)(-.5 * s), 0), (float)(2.36 * s), s, col,
          dim(col, .68f));
}

/* Bend a pair of crossed fronds in four sections. Both faces share
   each centre, with the most displacement at the free end. */
static void frond(V root, float h, float phase, float sway)
{
    V p = root;
    for (int j = 0; j < 4; j++) {
        float t = (float)(j + 1) * .25f;
        V q = delta(root, h * t * .11f * jb_sinf(phase + t * 6 + sway), t * h,
                    48 * t * jb_cosf(phase + t * 4 + sway));
        for (int i = 0; i < 2; i++) {
            float a = phase + (float)i * tau / 4;
            V w = v(jb_cosf(a) * h * .12f, 0, jb_sinf(a) * h * .12f);
            Color c = mix(0x354360, 0x7fa090, t);
            patch(sub(q, w), add(q, w), add(p, w), sub(p, w), c, c, dim(c, .8f), dim(c, .8f),
                  &pattern[KELP], 0, (3 - j) * 16, 63, (4 - j) * 16 - 1, 4, 0);
        }
        p = q;
    }
}

static void sea(float sway)
{
    look(v(0, 650, 0), v(0, 710, -1000), 162, 15500);
    front(PLAIN, v(-12400, -6100, -11400), 24800, 12800, 0x168fc4, 0x060f36);
    glow(v(-800, 5300, -9600), 13900, 10100, 0x58ffed, 0);
    for (int i = -5; i < 5; i++)
        for (int j = 0; j < 7; j++)
            ground(WATER, v((float)(i * 850), 2250, (float)(-800 - j * 780)), 850, 780, 0x0f719e,
                   0x2491aa);
    fog(0x084875, 1600, 6300);
    for (int i = -5; i < 5; i++)
        for (int j = 0; j < 6; j++) {
            V p = v((float)(i * 780), 0, (float)(-620 - j * 780));
            bias = 350;
            patch(delta(p, 0, 0, -780), delta(p, 780, 0, -780), delta(p, 780, 0, 0), p, 0x104667,
                  0x104667, 0x0b2545, 0x0b2545, &pattern[SAND], 0, 0, 31, 31, 4, 0);
            bias = 343;
            blend = ADD;
            ground(CAUSTIC, p, 780, 780, 0x1a4247, 0x153645);
            blend = 0;
        }
    bias = 0;
    for (int i = 0; i < 40; i++) {
        float z = -970 - 3300 * rnd(), x = (float)((i % 2 ? 1 : -1) * (-z) * (.29 + .49 * rnd()));
        float h = 640 + 1270 * rnd();
        frond(v(x, -10, z), h, (float)i * 2.3f, sway);
    }
    check(jb_set_fog(gpu, 0, 0, 0));
    blend = ADD;
    for (int i = 0; i < 9; i++) {
        float x = (float)(-950 + 365 * i), z = -1800 - rnd() * 1400;
        V p = v(x, 2550, z);
        float width = 72 + rnd() * 290;
        Color c = dim(0x36e8ef, .55f + .45f * rnd());
        quad(WET, p, delta(p, width, 0, 0), delta(p, width - 1110, -2600, 174),
             delta(p, -1430, -2600, 174), c, dim(c, .41f), 0, 0);
    }
    blend = 0;
    fish(v(-85 + 295 * jb_sinf(sway * .38f), 750 + 42 * jb_sinf(sway * 1.3f), -1630), 218,
         0x848e9a);
    fish(v(190, 551, -2030), 107, 0x638595);
    fish(v(-214, 482, -1940), 72, 0x6c7994);
    for (int i = 0; i < 82; i++) {
        float z = -1020 - 1350 * rnd(), y = 1600 * rnd();
        V p = v((float)(2140 * (rnd() - .5)), y, z);
        front(PLAIN, p, 9, 10, 0x7eedef, 0x155ea6);
    }
}

static void card(int noise)
{
    if (noise) {
        for (int i = 0; i < 4; i++)
            for (int j = 0; j < 3; j++) {
                jb_sprite sp = {.texture = &pattern[HISS],
                                .x = 48 + 56 * i,
                                .y = 36 + 56 * j,
                                .w = 56,
                                .h = 56,
                                .raw = 1};
                jb_draw_sprite(gpu, &sp);
            }
        return;
    }
    Color bars[] = {0xf5f2e6, 0xffcf40, 0x31e2e8, 0x51cf67, 0xe656be, 0xf0443a, 0x363ad9};
    for (int i = 0; i < 7; i++) {
        int x = 48 + 32 * i;
        jb_poly bar = {.vertices = 4,
                       .gouraud = 1,
                       .v = {{x, 36, rgb(bars[i]), 0, 0},
                             {x + 32, 36, rgb(bars[i]), 0, 0},
                             {x, 143, rgb(dim(bars[i], .6f)), 0, 0},
                             {x + 32, 143, rgb(dim(bars[i], .6f)), 0, 0}}};
        jb_draw_poly(gpu, &bar);
        jb_rect r = {.x = x, .y = 143, .w = 32, .h = 15, .color = rgb(i % 2 ? DARK : bars[6 - i])};
        jb_draw_rect(gpu, &r);
    }
    jb_poly ramp = {.vertices = 4,
                    .gouraud = 1,
                    .v = {{48, 158, 0, 0, 0},
                          {272, 158, 0xffffff, 0, 0},
                          {48, 184, 0, 0, 0},
                          {272, 184, 0xffffff, 0, 0}}};
    jb_draw_poly(gpu, &ramp);
    for (int i = 0; i < 8; i++) {
        jb_rect r = {
            .x = 48 + 28 * i, .y = 184, .w = 28, .h = 20, .color = rgb(mix(DARK, ICE, (float)i / 7.f))};
        jb_draw_rect(gpu, &r);
    }
}

/* Separate clocks. Static changes on every frame, including the retune. */
static int broadcast_phase(int ch)
{
    static const int cadence[] = {4, 6, 4, 1, 1};
    return (ch + 1 + tick / cadence[ch]) % PHASES;
}

static void select_palette(int material, int phase)
{
    uint16_t pal[16];
    check(jb_vram_read(gpu, BANK_X + material * 16, BANK_Y + phase, 16, 1, pal));
    check(jb_palette_write(gpu, &pattern[material], 0, 16, pal));
}

static void broadcast(int i)
{
    static const char *names[] = {"Sunset", "Aurora", "Kelp", "Test card", "Static"};
    static const int material[] = {WATER, RIBBON, CAUSTIC, NEON, HISS};
    begin();
    select_palette(material[i], i == BARS ? neon_phase() : broadcast_phase(i));
    /* Kelp shares the sunset's water surface. The two bench passes render
       just this feed, so neither can inherit the CLUT from a previous draw. */
    if (i == SEA)
        select_palette(WATER, broadcast_phase(SUNSET));
    switch (i) {
    case SUNSET:
        sunset(1);
        break;
    case SNOW:
        snow(1);
        break;
    case SEA:
        sea(tau * ((float)(i + 1) / (float)PHASES + (float)tick / 141.f));
        break;
    default:
        card(i == STATIC);
        /* Prime the font allocation outside the crop. A seek from
           the title then leaves the diagnostic VRAM image unchanged. */
        if (i == BARS)
            jb_draw_text_blended(gpu, 0, 0, rgb(ICE), ADD, "j");
    }
    int y = end(names[i]);
    jb_texture *t = &channel[i];
    check(jb_vram_copy(gpu, 48, y + 36, t->page_x + t->u, t->page_y + t->v, t->width, t->height));
}

static void broadcasts(void)
{
    for (int i = 0; i < 5; i++)
        broadcast(i);
}

enum { WALNUT, SILVER, PORTABLE, STUDIO };

static Color spill(int ch)
{
    Color c[] = {0xf4a58a, 0x87ccff, 0x56dbea, 0xb4c0bf, 0x8ca4b4, 0x97ceea};
    return c[ch];
}

static V glass(V center, float w, float h, float u, float t)
{
    float x = u * 2 - 1, y = 1 - t * 2;
    return delta(center, (float)(w * .5 * x * (1 - .114 * sixth(y))),
                 (float)(h * .5 * y * (1 - .1 * sixth(x))),
                 (float)(h * (.061 - .044 * (x * x + y * y))));
}

static void tube(int ch, V p, float w, float h, float lum, int detail)
{
    jb_texture *tex = &channel[ch];
    int hero = ch == (tick >= PULL ? SUNSET : SNOW) && (ch == SNOW || p.x < 0);
    /* The last shop view loses just the central walnut tube. Collapse
       its live raster against the dark recess before the phosphor dies. */
    if (tick >= SWITCH_OFF && ch == SUNSET && p.x < 0) {
        int f = tick - SWITCH_OFF;
        float line = ease((float)f / 10.f), dot = ease((float)(f - 12) / 7.f);
        h *= 1 - .95f * line;
        w *= 1 - .92f * dot;
        if (f >= 9) {
            if (f < 36) {
                bias -= 100;
                Color c = dim(0xdaffff, 1 - ease((float)(f - 30) / 6.f));
                front(PLAIN, delta(p, -w * .5f, -16, 31), w, 34, c, c);
                glow(delta(p, 0, 0, 40), w + 278, 295, dim(c, .92f), -30);
                bias += 100;
            }
            return;
        }
    }
    float steps[] = {0, .095f, .5, .905f, 1}, fine[] = {0, .06f, .22f, .5, .78f, .94f, 1};
    float *s = detail ? fine : steps;
    int n = detail ? 6 : 4;
    for (int i = 0; i < n; i++)
        for (int j = 0; j < n; j++) {
            V q[4];
            Color col[4];
            for (int k = 0; k < 4; k++) {
                float u = s[i + (k == 1 || k == 2)], t = s[j + (k >= 2)];
                q[k] = glass(p, w, h, u, t);
                col[k] = dim(0x838383, (float)(lum * (1 - .16 * (sixth(2 * u - 1) + sixth(2 * t - 1)))));
                if (hero && enter > 0) {
                    /* Ease the outer glass to the tangent plane. Its four
                       corners clear frame before we switch resolutions. */
                    V flat = delta(p, w * (u - .5f), w * .75f * (.5f - t), h * .061f);
                    q[k] = lerp(q[k], flat, enter);
                    col[k] = mix(col[k], 0x808080, enter);
                }
            }
            patch(q[0], q[1], q[2], q[3], col[0], col[1], col[2], col[3], tex,
                  (int)lroundf(s[i] * (float)(tex->width - 1)),
                  (int)lroundf(s[j] * (float)(tex->height - 1)),
                  (int)lroundf(s[i + 1] * (float)(tex->width - 1)),
                  (int)lroundf(s[j + 1] * (float)(tex->height - 1)), 4, 0);
        }
    float shine = hero ? 1 - enter : 1;
    if (!(_Bool)shine)
        return;
    bias -= 10;
    blend = QTR;
    grad(GLINT, glass(p, w, h, .01f, .01f), glass(p, w, h, .56f, .01f), glass(p, w, h, .56f, .57f),
         glass(p, w, h, .01f, .57f), dim(0x98b3bc, shine), dim(0x465269, shine));
    if (hero && detail) {
        blend = QTR;
        bias -= 10;
        grad(REFLECTION, glass(p, w, h, .02f, .03f), glass(p, w, h, .97f, .03f),
             glass(p, w, h, .97f, .68f), glass(p, w, h, .02f, .68f), dim(0x818181, shine),
             dim(0x494949, shine));
        bias += 10;
    }
    blend = 0;
    bias += 10;
}

static void tv(V p, float w, float h, int ch, int kind, float lum)
{
    int wood = kind == WALNUT, side = wood || kind == SILVER;
    int detail = w > 700 || kind == STUDIO;
    Color metal = wood               ? 0x764831
                  : kind == SILVER   ? 0x526870
                  : kind == PORTABLE ? 0x3b515b
                                     : 0x2b424c;
    Color rim = wood ? 0xb87a49 : kind == SILVER ? 0x97aeb7 : 0x657e88;
    int m = wood ? GRAIN : BRUSH;
    /* Give the entire cabinet one local sorting origin. At an
       oblique angle the nearer foot otherwise cuts into the glass. */
    V origin = delta(p, w * .5f, h * .5f, 0);
    const V *parent = anchor;
    if (!parent)
        anchor = &origin;
    float gap = (float)(.052 * h), d = (float)(h * .74), base = bias;
    bias = base + 54;
    for (int i = 0; i < 2; i++)
        block(BRUSH, delta(p, (float)(w * (.09 + .69 * i)), 0, -22), (float)(w * .12), gap + 6,
              (float)(d * .68), TEAL, DARK);
    bias = base + 78;
    p.y += gap;
    h -= gap;
    V r = delta(p, w, 0, 0), u = delta(p, 0, h, 0), q = delta(r, 0, h, 0), back = v(0, 0, -d);
    cull = 1;
    grad(VENTS, q, add(q, back), add(r, back), r, 0x586677, 0x18202a);
    grad(VENTS, add(u, back), u, p, add(p, back), 0x616974, 0x18202a);
    bias = base + 64;
    ground(m, u, w, d, dim(metal, .43f), metal);
    grad(m, p, r, add(r, back), add(p, back), TEAL, DARK);
    cull = 0;
    if (kind == PORTABLE) {
        bias = base + 26;
        V top = delta(u, (float)(.52 * w), 0, (float)(-d * .6));
        for (int i = -1; i <= 1; i += 2)
            rod(top,
                delta(top, (float)((float)i * w * .32), (float)(h * (i == 1 ? .51 : .34)),
                      (float)(-w * .13)),
                (float)(h * .008), 4, 0x9dc4d3);
        block(BRUSH, delta(top, -42, 0, 44), 84, 24, 80, 0x738692, TEAL);
    }
    float e = (float)(h * .023), x = (float)(h * .054), y = (float)(side ? h * .058 : h * .185);
    float sw = (float)(w - x - (side ? w * (wood ? .235 : .191) : x)), sh = h - y - x;
    V outside[] = {u, q, r, p},
      inner[] = {delta(u, e, -e, e), delta(q, -e, -e, e), delta(r, -e, e, e), delta(p, e, e, e)};
    V hole[] = {delta(p, x, y + sh, e), delta(p, x + sw, y + sh, e), delta(p, x + sw, y, e),
                delta(p, x, y, e)};
    V center = delta(p, (float)(x + sw * .5), (float)(y + sh * .5), -e);
    /* Recess, curved raster, glass, bevel and controls form a single
       faceplate. A long bevel must never win against half the raster. */
    for (int i = 0; i < 4; i++) {
        int j = (i + 1) % 4;
        bias = base - 36;
        grad(m, outside[i], outside[j], inner[j], inner[i], i == 0 ? rim : dim(metal, .45f),
             i == 0 ? metal : DARK);
        bias = base - 48;
        grad(m, inner[i], inner[j], hole[j], hole[i], i == 0 ? metal : dim(metal, .75),
             i == 2 ? mix(metal, spill(ch), .18f) : metal);
        V a = lerp(hole[i], center, .038f), b = lerp(hole[j], center, .038f);
        a.z = b.z = p.z - e;
        bias = base - 24;
        grad(BRUSH, hole[i], hole[j], b, a, i == 2 ? rim : DARK, DARK);
    }
    bias = base + 32;
    for (int i = 0; i < 4; i++)
        front(BRUSH, delta(p, x - 1 + (float)i * sw / 4, y - 1, -e - 12), sw / 4 + 2, sh + 2, 0x04080d,
              0x0c1218);
    bias = base;
    tube(ch, center, (float)(sw * .955), (float)(sh * .94), lum, detail);
    bias = (float)(base - w * .05);
    glow(delta(center, 0, (float)(-sh * .38), 40), (float)(sw * 1.36), (float)(h * .42),
         dim(spill(ch), (float)(.13 * lum * (1 - enter))), -20);
    bias = base - 64;
    if (side) {
        float a = x + sw + e, b = (float)(w - a - x * .77);
        V panel = delta(p, a, y, e + 2);
        front(CONTROL, panel, b, sh, wood ? 0xb07343 : 0x888888, wood ? 0x8b5430 : 0x707777);
    } else {
        front(TRIM, delta(p, x, (float)(h * .045), e + 5), sw, (float)(h * .105), 0x899293, 0x63707b);
    }
    anchor = parent;
    bias = base;
}

typedef struct {
    int x, y, z, w, h, ch, kind;
    float lum;
} Set;

static const Set sets[] = {{-1280, 1330, -55, 590, 518, BARS, SILVER, .76f},
                           {-634, 1330, -45, 725, 594, STATIC, PORTABLE, .57f},
                           {151, 1330, 0, 1000, 688, SEA, SILVER, 1},
                           {-1280, 590, -50, 654, 623, SEA, WALNUT, .86f},
                           {-585, 590, 0, 760, 676, SUNSET, WALNUT, 1},
                           {231, 590, 0, 963, 677, SNOW, SILVER, 1},
                           {-1230, 70, -239, 610, 384, STATIC, PORTABLE, .14f},
                           {-555, 70, -223, 619, 381, BARS, SILVER, .12f},
                           {237, 70, -237, 681, 401, SEA, WALNUT, .16f},
                           {1445, 590, -38, 684, 636, BARS, STUDIO, .78f},
                           {1470, 1330, -82, 599, 475, SUNSET, PORTABLE, .91f},
                           {2200, 590, -46, 751, 608, SEA, WALNUT, .87f},
                           {2150, 1330, -65, 815, 517, STATIC, SILVER, .49f}};

static Color plaster(float x, float y)
{
    float teal = pool(x - 560, y - 1620, 1320, 1150);
    float warm = pool(x + 2090, y - 1070, 1060, 852);
    return mix(mix(0x090f16, 0x365a68, (float)(teal * .75)), 0x8b4021, (float)(warm * .26));
}

static Color vinyl(float x, float z)
{
    Color c = mix(0x131a23, 0x54778a, pool(x - 300, z - 560, 2050, 1170));
    return mix(c, 0xb16c41, .66f * pool(x + 2020, z - 700, 1620, 1060));
}

static void rack(void)
{
    int along = cam.eye.z > 1720 || cam.eye.x > -1100;
    int bays = along ? 16 : 7;
    bias = 2400;
    for (int i = -19; i < (along ? 17 : 10); i++)
        for (int j = 0; j < 18; j++) {
            float x = (float)(250 * i), y = (float)(240 * j);
            quad(WALL, v(x, y + 240, -650), v(x + 250, y + 240, -650), v(x + 250, y, -650),
                 v(x, y, -650), plaster(x, y + 240), plaster(x + 250, y + 240), plaster(x + 250, y),
                 plaster(x, y));
        }
    /* The side wall meets the plaster behind the left upright. */
    for (int j = 0; j < 7; j++) {
        V p = v(-3820, (float)(620 * j), -650);
        grad(BRICK, delta(p, 0, 620, 2050), delta(p, 0, 620, 0), p, delta(p, 0, 0, 2050), TEAL,
             DARK);
    }
    /* One metre of vinyl per face. Preserve the single diagonal across
       sixteen tiles, particularly in the low pass along the aisle. */
    bias = 3100;
    for (int i = -4; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            float x = (float)(960 * i), z = (float)(960 * j);
            V a = v(x, 0, z - 960), b = delta(a, 960, 0, 0);
            quad(VINYL, a, b, delta(b, 0, 0, 960), delta(a, 0, 0, 960),
                 vinyl(x, z - 960), vinyl(x + 960, z - 960), vinyl(x + 960, z), vinyl(x, z));
        }
    /* Keep the front panels of each row ahead
       of all its side vents, even when looking down the aisle. The
       eye's row draws last, with a shelf between successive rows.
       At the bench the rack recedes behind the service monitor. */
    int row = cam.eye.y < 590 ? 0 : cam.eye.y < 1330 ? 1 : 2;
    V origin = v(cam.eye.x, cam.eye.y, 0);
    float back = 680 * ease((-cam.eye.x - 1250) / 350);
    anchor = &origin;
    for (int j = 0; j < 3; j++) {
        int h = j == 0 ? 70 : j == 1 ? 590 : 1330;
        float plank = back + 240 * fabsf((float)j - .5f - (float)row);
        for (int i = -7; i < bays; i++) {
            float x = (float)(i * 200);
            /* Continuous planks, with no internal end caps. Split the
               depth so the rear edge can't hide a set on the front. */
            Color wood = j ? 0x34241e : 0x100d11;
            /* A plank hides the row beyond it, never the one
               standing between it and the eye. */
            bias = plank;
            cull = 1;
            for (int k = 0; k < 3; k++) {
                V p = v(x, (float)(h - 59), (float)(-201 * k)), r = delta(p, 200, 0, 0);
                if (cam.eye.y > (float)h)
                    ground(GRAIN, delta(p, 0, 59, 0), 200, 201, dim(wood, .7f), wood);
                else if (cam.eye.y < (float)(h - 59))
                    grad(GRAIN, p, r, delta(r, 0, 0, -201), delta(p, 0, 0, -201), 0x080608, DARK);
            }
            cull = 0;
            Color a = j == 0 ? 0x1c1317 : mix(0x3a261f, 0x6e4f3e, pool(x, 0, 1770, 1));
            if (cam.eye.y > (float)h) {
                bias = plank - 12;
                ground(GRAIN, v(x, (float)h, 163), 200, 163, dim(a, .61f), a);
            }
            bias = back - 135;
            front(GRAIN, v(x, (float)(h - 59), 163), 200, 59, a, 0x241b1c);
            bias = back - 150;
            front(GRAIN, v(x, (float)(h - 13), 166), 200, 11, 0x946f50, 0x3f342b);
        }
    }
    bias = 0;
    for (int i = 0; i < (along ? (int)(sizeof sets / sizeof *sets) : 9); i++) {
        Set t = sets[i];
        if (i == 4)
            t.ch = tick < RETUNE ? BARS : tick < RETUNE_END ? STATIC : SUNSET;
        if (i == 4)
            t.lum += .38f * ease((float)(tick - 2010) / 60.f);
        if (i == 4 && tick >= SWITCH_OFF)
            t.lum *= 1 - ease((float)(tick - SWITCH_OFF - 8) / 7.f);
        int level = t.y == 70 ? 0 : t.y == 590 ? 1 : 2;
        bias = back + (float)(240 * abs(level - row));
        tv(v((float)t.x, (float)t.y, (float)t.z), (float)t.w, (float)t.h, t.ch, t.kind, t.lum);
        V glowpoint = v((float)(t.x + t.w * .45), (float)(t.y + 21), 113);
        glow(glowpoint, (float)(t.w * 1.37), 215,
             dim(spill(t.ch), (float)(t.lum * .52 * (1 - enter))), -486);
    }
    bias = back - 95;
    for (int i = 0; i < 2; i++)
        block(BRUSH, v(i ? 1340 : -1390, 0, 144), 51, 2630, 122, 0x32464e, DARK);
    anchor = NULL;
    bias = 0;
}

static void wall(float shift)
{
    look(v(1490 + shift, 1335, 1480), v((float)(389 + shift * .3), 1315, 0), 214, 7100);
    rack();
}

/* Each half of REPAIR shares one CLUT. During ignition, write a
   separate ramp per cell. Once lit, reuse the cached row across AIR. */
static float strike(int i)
{
    int t = tick - FIRST_STRIKE - i * STRIKE_INTERVAL;
    if (tick >= 2134)
        return 1 - ease((float)(tick - 2134 + i) / 10.f);
    if (t < 0)
        return 0;
    if (t == 2 || t == 3 || t == 6 || (i == 4 && t >= 10 && t < 17))
        return .12f;
    return 1;
}
static float neon_light(void)
{
    float light = 0;
    for (int i = 0; i < 6; i++)
        light += strike(i);
    return light / 6;
}
static void neon_strips(void)
{
    const jb_texture *src = &pattern[NEON], *dst = &active->neon;
    select_palette(NEON, neon_phase());
    int x = dst->page_x + dst->u, y = dst->page_y + dst->v;
    uint16_t pal[16];
    check(jb_vram_read(gpu, src->clut_x, src->clut_y, 16, 1, pal));
    check(jb_set_draw_area(gpu, x, y, x + 63, y + 63));
    check(jb_set_draw_offset(gpu, x, y));
    jb_rect row = {.w = 64, .h = 32, .texture = src, .raw = 1, .u = src->u, .v = src->v};
    if (tick < BURNING || tick >= 2134) {
        row.w = 21;
        for (int i = 0; i < 6; i++) {
            uint16_t ramp[16];
            for (int j = 0; j < 16; j++) {
                int p = pal[j], level = (int)lroundf(31 * strike(i));
                ramp[j] = (uint16_t)(JB_TEXEL_BLACK | (p & 31) * level / 31 |
                          (((p >> 5 & 31) * level / 31) << 5) |
                          (((p >> 10 & 31) * level / 31) << 10));
            }
            check(jb_palette_write(gpu, src, 0, 16, ramp));
            row.x = i % 3 * 21;
            row.y = i / 3 * 32;
            row.u = src->u + row.x;
            row.v = src->v + row.y;
            check(jb_prim_rect(gpu, &row));
        }
        return;
    }
    check(jb_prim_rect(gpu, &row));
    /* No GP0(01h) here. With the cache disabled AIR burns amber. */
    for (int i = 0; i < 16; i++)
        pal[i] = (uint16_t)(JB_TEXEL_SEMI | (pal[i] & 31) | ((pal[i] & 31) * 3 / 4 << 5) |
                            (pal[i] & 0x3e0) << 5);
    check(jb_vram_load(gpu, src->clut_x, src->clut_y, 16, 1, pal));
    row.y = 32;
    row.v += 32;
    check(jb_prim_rect(gpu, &row));
}

static void sign(void)
{
    neon_strips();
    bias = -525;
    block(BRICK, v(-1780, 2930, 1720), 2970, 576, 155, 0x381422, 0x170e19);
    bias = 0;
    glow(v(-300, 3150, 1750), 5830, 2550,
         dim(0x650419, neon_light() * ease((cam.eye.z - 2600) / 960)), -1560);
    for (int i = 0; i < 6; i++) {
        int u = i % 3 * 21, t = i / 3 * 32;
        V p = v((float)(-1650 + 460 * i), 2948, 1770);
        bias = -1420;
        patch(delta(p, 0, 546, 0), delta(p, 460, 546, 0), delta(p, 460, 0, 0), p, 0x808080,
              0x808080, 0x808080, 0x808080, &active->neon, u, t, u + 20, t + 31, 4, 0);
        /* The virtual image sits below the road. Add its light in
           front of the asphalt so dark texels still show the puddle.
           Adjacent letters share the same travelling wave. */
        blend = ADD;
        bias = -3100;
        for (int j = 0; j < 16; j++) {
            float dx = 37 * jb_sinf(2.43f * (float)j + (float)tick * .061f) +
                       14 * jb_sinf(4.1f * (float)j - (float)tick * .145f);
            V a = v(p.x + dx, (float)(-400 - j * 36), 1770);
            Color tint = dim(0x737373, .62f + .32f * jb_cosf(3.7f * (float)j + (float)tick * .103f));
            patch(a, delta(a, 460, 0, 0), delta(a, 460, -36, 0), delta(a, 0, -36, 0), tint, tint,
                  tint, tint, &active->neon, u, t + 31 - j * 2, u + 20,
                  t + (j == 15 ? 0 : 29 - j * 2), 4, 0);
        }
        blend = 0;
    }
    bias = 0;
}

/* Shop front, facing +z. The pavement is 125 mm above the road. */
static void storefront(void)
{
    bias = 220;
    for (int i = -5; i <= 2; i++) {
        front(BRICK, v((float)(i * 1024), 2310, 1500), 1024, 1860, 0x0b1520, i > -3 ? 0x55182b : TEAL);
        front(BRICK, v((float)(i * 1024), 0, 1500), 1024, 381, 0x2f1821, 0x0d1018);
    }
    bias = 0;
    block(BRICK, v(-5170, 0, 1530), 939, 2500, 540, 0x14202c, DARK);
    block(BRICK, v(1510, 0, 1550), 1550, 2500, 420, 0x2d1622, DARK);
    block(BRUSH, v(-4220, 0, 1560), 1240, 2420, 214, 0x25303a, 0x0e1923);
    bias = -400;
    front(WALL, v(-4070, 105, 1610), 919, 2070, 0x07121b, 0x28404a);
    front(BRUSH, v(-4055, 80, 1630), 890, 580, BLUE, TEAL);
    block(BRUSH, v(-3270, 730, 1690), 44, 299, 65, 0xb69c82, 0x4c3e3b);
    strip(v(-3910, 1030, 1650), v(-3650, 1270, 1650), 16, DARK, DARK);
    strip(v(-3390, 1030, 1650), v(-3650, 1270, 1650), 16, DARK, DARK);
    front(GRAIN, v(-3910, 895, 1660), 524, 146, 0x351c23, DARK);
    bias = 0;
    for (int i = 0; i < 4; i++) {
        float x = i == 0 ? -3000 : i == 1 ? -870 : i == 2 ? 493 : 1455;
        block(BRUSH, v(x, 310, 1640), i == 0 ? 152 : 87, 2090, 226, 0x873349, 0x171520);
    }
    bias = -560;
    for (int i = 0; i < 3; i++) {
        block(BRUSH, v((float)(-3020 + 1520 * i), 344, 1700), 1520, 86, 379, 0x684149, TEAL);
        block(BRUSH, v((float)(-3020 + 1520 * i), 2290, 1640), 1520, 121, 260, 0x60152c, DARK);
    }
    bias = -800;
    for (int i = 0; i < 26; i++) {
        V a = v((float)(-4460 + 243 * i), 2760, 1530), b = delta(a, 0, -515, 655);
        Color c = i % 2 ? 0x741a36 : 0x361424;
        grad(GRAIN, a, delta(a, 243, 0, 0), delta(b, 243, 0, 0), b, c, dim(c, .53f));
        front(BRUSH, delta(b, 0, -103, 0), 243, 103, dim(c, .52f), c);
        strip(delta(b, 0, -104, 4), delta(b, 243, -104, 4), 13, 0xba3654, 0x4c0e24);
    }
    bias = -360;
    for (int i = 0; i < 5; i++) {
        V a = v((float)(-4670 + i * 1520), 3850, 1530);
        block(BRUSH, a, 835, 1220, 181, 0x30404b, DARK);
        front(PLAIN, delta(a, 55, 50, 32), 723, 1120, 0x0a1620, 0x060d14);
    }
    bias = 0;
    if (cam.eye.z > 2600)
        sign();
    float transmission = ease((cam.eye.z - 2020) / 1920.f);
    blend = QTR;
    /* Stop the reflection at the actual mullions. */
    const int left[] = {-2848, -783, 580}, right_edge[] = {-870, 493, 1455};
    bias = -60;
    for (int i = 0; i < 3 && transmission > 0; i++)
        front(GLINT, v((float)left[i], 430, GLASS_Z), (float)(right_edge[i] - left[i]), 1720,
              dim(0x243f51, transmission), dim(0x192632, transmission));
    blend = 0;
    bias = 0;
    glow(v(-534, 1140, 1870), 4650, 2050, dim(0x1e3447, transmission), -685);
    glow(v(-150, 2260, 1890), 5500, 1270, dim(0x690c21, transmission * neon_light()), -640);
}

static void pavement(void)
{
    for (int i = -8; i <= 6; i++) {
        V p = v((float)(i * 802), 0, 2530);
        bias = 760;
        ground(ROAD, p, 802, 1090, 0x211e26, 0x35303a);
        bias = 0;
        front(BRUSH, delta(p, 0, -125, 0), 789, 125, 0x62525a, DARK);
    }
    bias = 680;
    for (int i = -10; i < 5; i++)
        for (int j = 0; j < 9; j++) {
            float x = (float)(850 * i), z = (float)(3000 + j * 478);
            if (z > cam.eye.z - 1100 || (i >= 3 && z > 3900))
                continue;
            Color a = mix(0x0e1b28, 0x34546c, pool(x + 3460, z - 2740, 2600, 2450));
            Color b = mix(0x0c131e, 0x66172c, pool(x - 300, z - 2900, 2100, 1750));
            ground(ROAD, v(x, -125, z), 850, 478, a, b);
        }
    bias = 0;
    blend = ADD;
    for (int i = -12; i < 12; i++)
        for (int j = 0; j < 11; j++) {
            float x = (float)(i * 340), z = (float)(2520 + j * 375);
            if (z > cam.eye.z - 1050 || (i >= 8 && z > 3900))
                continue;
            float pink = pool(x - 200, z - 3430, 2700, 2780);
            float blue = pool(x + 3700, z - 3650, 1690, 3300);
            Color a = mix(0, 0x64102a, (float)(pink * .61 * neon_light()));
            a = mix(a, 0x21445b, (float)(blue * .72));
            ground(PLAIN, v(x, -123, z), 340, 375, a, dim(a, .8f));
        }
    blend = HALF;
    bias = -275;
    for (int i = -3; i < 4; i++)
        for (int j = 0; j < 3; j++) {
            float x = (float)(i * 545), z = (float)(3400 + j * 588);
            ground(WET, v(x, -121, z), 545, 590, 0x2e1527, 0x1c182a);
        }
    blend = QTR;
    bias = -610;
    for (int i = 0; i < 460; i++) {
        float z = 2720 + 3560 * rnd();
        V p = v(-5300 + 8300 * rnd(), -115, z);
        float width = 38 + 178 * rnd();
        if (z < cam.eye.z - 920 && jb_vec3_dot(forward, sub(p, cam.eye)) > 265)
            line(p, delta(p, width, 0, -23), 0x020710, p.x < -1260 ? 0x5a9aba : 0x9d3b5a);
    }
    /* Sparse impacts catch the blue street light and the red sign.
       Use their own clock so the glass streaks keep their seed. */
    bias = -1180;
    for (int i = 0; i < 23; i++) {
        int period = 39 + i * 13 % 28;
        int age = tick + i * 37;
        int cycle = age / period;
        float t = (float)(age % period) / 22.f;
        if (t >= 1)
            continue;
        V p = v((float)(-4050 + (i * 1453 + cycle * 853) % 5400), -110,
                (float)(2830 + (i * 421 + cycle * 617) % 1970));
        if (p.z > cam.eye.z - 1000)
            continue;
        float r = 18 + 136 * t;
        Color c = dim(p.x < -1380 ? 0x9dcfeb : 0xff8293, 1 - ease(t));
        V x = v(r, 0, 0), z = v(0, 0, r), a = add(p, x);
        for (int j = 1; j <= 10; j++) {
            V b = circle(p, x, z, tau * (float)j / 10);
            line(a, b, c, c);
            a = b;
        }
    }
    bias = 0;
    blend = 0;
}

static void exterior(void)
{
    float fade = ease((cam.eye.z - 2060) / 1800.f);
    fog(0x213a50, 7600, 20300);
    for (int i = 0; i < 6; i++) {
        V p = v((float)(-6100 - i * 1730), 0, (float)(1270 - i * 1630));
        block(BRICK, p, 1360, (float)(2770 + 490 * i), 1430, 0x0e1b2b, 0x060d12);
        block(BRUSH, delta(p, 450, 0, 711), 95, 5760, 113, TEAL, DARK);
    }
    check(jb_set_fog(gpu, 0, 0, 0));
    storefront();
    if (cam.eye.z > 3450)
        pavement();
    glow(v(-4740, 990, 3070), 3380, 4040, dim(0x2a5266, fade), 0);
    glow(v(-920, 612, 2390), 3400, 831, dim(0x581022, fade * neon_light()), 0);
    blend = QTR;
    seed = 4091;
    for (int i = 0; i < 388; i++) {
        float z = 2160 + 4530 * rnd(), y = 30 + 4300 * rnd();
        float x = 7200 * rnd() - 4450;
        {
            int period = 26 + i % 17;
            float fall = ((float)((tick + (int)y) % period)) / (float)period;
            y = 4790 - 5080 * fall;
            x += 685 - 1370 * fall;
        }
        V p = v(x, y, z);
        jb_billboard b = {.texture = &pattern[RAIN],
                          .position = p,
                          .width = 84,
                          .height = 110 + 149 * rnd(),
                          .tint = rgb(0xb1ccdc),
                          .blend = QTR};
        float depth = jb_vec3_dot(forward, sub(p, cam.eye));
        if (depth > 570) {
            b.tint = rgb(dim(0xb1ccdc, .1f + .9f * ease((depth - 570) / 620)));
            jb_draw_billboard(gpu, &b);
        }
    }
    blend = 0;
}

static void window_light(void)
{
    float light = ease((cam.eye.z - 1910) / 1160.f);
    if (light > 0) {
        /* The neon catches only the upper edge of the pane. */
        blend = QTR;
        bias = -170;
        front(HALO, v(-797, 1660, 1710), 1250, 194, dim(0x951726, light), dim(0xb81e3d, light));
        front(HALO, v(-693, 1726, 1711), 924, 36, dim(0xe05a63, light), dim(0xff4a65, light));
        front(HALO, v(-166, 1510, 1710), 174, 174, dim(0xa27544, light), dim(0xf0a563, light));
        front(PLAIN, v(-86, 1589, 1712), 14, 16, dim(0xffe5a4, light), dim(0xffcc90, light));
        for (int i = 0; i < 159; i++) {
            float x = -1450 + 2860 * rnd();
            float y = 478 + 1680 * rnd() - .54f * (float)(tick < PULL ? tick - WINDOW : tick - PULL);
            if ((x > -918 && x < -783) || (x > 445 && x < 580) || y < 430)
                continue;
            front(RAIN, v(x, y, 1714), (float)(27 + i % 22), (float)(35 + i % 63), 0, dim(ICE, light));
        }
        bias = 0;
        blend = 0;
    }
}

/* Bench coordinates relative to the centre of the chassis. */
static float lens_x = LX, lens_y = LY;

static V desk(float x, float y, float z) { return v(x - 2320, 812 + y, z + 410); }

static void cable(V a, V b, V c, float radius, Color color)
{
    V p = a;
    for (int i = 1; i <= 12; i++) {
        float t = (float)i / 12.f;
        V q = lerp(lerp(a, b, t), lerp(b, c, t), t);
        strip(p, q, radius, color, color);
        p = q;
    }
}

/* Darken the wood beneath props with the same falloff map as the lamps. */
static void contact(V p, float w, float d, Color c)
{
    blend = JB_BLEND_SUB;
    bias = 117;
    ground(HALO, delta(p, (float)(-w * .5), 1, (float)(d * .5)), w, d, c, c);
    bias = 0;
    blend = 0;
}

static void mug(V p)
{
    contact(p, 257, 238, 0xcf7334);
    V x = v(51, 0, 0), z = v(0, 0, 51), a = delta(p, 0, 120, 0);
    for (int i = 0; i < 8; i++) {
        float t = tau * (float)i / 8, f = tau * (float)(i + 1) / 8;
        V q = circle(a, x, z, t), r = circle(a, x, z, f);
        Color c = mix(0x31201b, 0xe19b63, (float)(.5 + .5 * jb_cosf((float)(t + .2))));
        /* Only the outside of the opaque mug is visible. */
        if (jb_vec3_dot(sub(lerp(q, r, .5f), a), sub(cam.eye, q)) > 0)
            grad(BRUSH, q, r, circle(p, x, z, f), circle(p, x, z, t), c, dim(c, .45f));
        bias = -152;
        grad(PLAIN, q, r, lerp(r, a, .12f), lerp(q, a, .12f), AMBER, 0xffd698);
        bias = 0;
    }
    bias = -89;
    disc(a, mul(x, .88f), mul(z, .88f), 0x110b0b, 0x24120e, 8);
    bias = 0;
    cable(delta(p, -43, 93, 0), delta(p, -141, 62, 1), delta(p, -43, 19, 0), 17, 0x4d2316);
}

static void coil(V p)
{
    contact(p, 234, 192, 0x28323e);
    for (int j = 0; j < 4; j++) {
        V q = delta(p, (float)(3 * j), (float)(7 * j), (float)(3 * j));
        for (int i = 0; i < 15; i++) {
            V a = circle(q, v(87, 0, 0), v(0, 0, 72), tau * (float)i / 15);
            V b = circle(q, v(87, 0, 0), v(0, 0, 72), tau * (float)(i + 1) / 15);
            V u = mul(right, 5), w = mul(up, -5);
            V t = circle(v(0, 0, 0), u, w, tau * (float)i / 15);
            V s = circle(v(0, 0, 0), u, w, tau * (float)(i + 1) / 15);
            float gleam = .78f + .22f * jb_cosf(tau * (float)i / 15);
            Color c = dim(0x827f82, gleam);
            bias = (float)(-6 * j);
            grad(CORD, add(a, t), add(b, s), sub(b, s), sub(a, t), c, dim(c, .6f));
            bias = 0;
        }
    }
}

static void arm(V a, V b, float width, Color shade)
{
    V n = mul(jb_vec3_normalize(jb_vec3_cross(forward, sub(b, a))), width * .5f);
    if (jb_vec3_dot(n, up) < 0)
        n = mul(n, -1);
    grad(ARM, add(a, n), add(b, n), sub(b, n), sub(a, n), shade, dim(shade, .8f));
}

static void joint(V p, float size, Color shade)
{
    jb_billboard hinge = {.texture = &pattern[JOINT],
                          .position = p,
                          .width = size,
                          .height = size,
                          .tint = rgb(shade),
                          .depth_bias = -145};
    if (jb_vec3_dot(forward, sub(p, cam.eye)) > cam.projection * .5f + 4)
        jb_draw_billboard(gpu, &hinge);
}

static void lamp_light(V center)
{
    glow(delta(center, 0, -18, 32), 485, 424, 0xb7560f, -119);
    glow(delta(center, 73, -190, 34), 612, 544, 0x8c3c0c, -225);
}

static void lamp(void)
{
    V base = desk(-493, 0, -107), mid = desk(-549, 349, -45), top = desk(-348, 479, -22);
    contact(base, 387, 366, 0xc46025);
    rod(base, delta(base, 0, 19, 0), 104, 8, 0x654536);
    disc(delta(base, 0, 19, 0), v(102, 0, 0), v(0, 0, 102), 0x965934, 0x2a1513, 8);
    for (int i = 0; i < 2; i++) {
        V o = v((float)(i * 25), 0, 0);
        bias = (float)(-32 * i);
        arm(add(base, o), add(mid, o), 18, 0x966443);
        arm(add(mid, o), add(top, o), 21, 0xae734e);
    }
    bias = 0;
    rod(delta(mid, 12, 0, -19), delta(mid, 12, 0, 21), 28, 8, 0x825533);
    joint(delta(mid, 12, 0, 22), 57, 0x896348);
    V axis = v(.53f, -.82f, .23f), x = v(.84f, .54f, 0), z = jb_vec3_cross(x, axis);
    V center = add(top, mul(axis, 117));
    for (int i = 0; i < 8; i++) {
        float a = tau * (float)i / 8, b = tau * (float)(i + 1) / 8;
        V q = circle(center, mul(x, 104), mul(z, 104), a),
          r = circle(center, mul(x, 104), mul(z, 104), b);
        grad(BRUSH, circle(top, mul(x, 45), mul(z, 45), a), circle(top, mul(x, 45), mul(z, 45), b),
             r, q, 0x2e1911, 0xc66424);
        bias = -76;
        strip(q, r, 9, 0xffba62, 0xff8628);
        bias = 0;
    }
    bias = -10;
    disc(center, mul(x, 102), mul(z, 102), 0xffd580, 0xa95416, 8);
    bias = 0;
    lamp_light(center);
}

static void valve(V p, float radius, float h)
{
    V x = v(radius, 0, 0), z = v(0, 0, radius);
    V top = delta(p, 0, h, 0), neck = delta(top, 0, (float)(-radius * .46), 0);
    bias = 16;
    rod(p, delta(p, 0, 20, 0), (float)(radius * 1.18), 8, 0x412829);
    bias = 6;
    disc(delta(p, 0, 20, 0), mul(x, 1.17f), mul(z, 1.17f), 0x120d10, 0x593430, 8);
    bias = -10;
    for (int i = -1; i <= 1; i += 2) {
        V a = delta(p, (float)(i * .47 * radius), 18, 0), b = delta(a, 0, h - 37, 0);
        rod(a, b, 3, 6, 0xd69857);
    }
    bias = -20;
    for (int i = 0; i < 8; i++) {
        V q = delta(p, 0, 29 + (float)i * (h - 56) / 8, 3);
        strip(sub(q, mul(x, .55f)), add(q, mul(x, .55f)), 3, 0xf48c37, 0xffd581);
    }
    bias = -32;
    for (int i = 0; i < 3; i++) {
        V q = delta(p, (float)((float)(i - 1) * radius * .29), 19, 7);
        strip(q, delta(q, 0, h - 42, 0), 3, 0xff7717, 0xffd850);
    }
    bias = 0;
    glow(delta(p, 0, (float)(h * .49), radius), (float)(radius * 4.4), (float)(h * 1.4), 0xff740c, -20);
    glow(delta(p, 0, (float)(h * .49), radius), (float)(radius * 1.76), (float)(h * .94), 0xffb431, -24);
    for (int i = 0; i < 8; i++) {
        float a = tau * (float)i / 8, b = tau * (float)(i + 1) / 8;
        V q = circle(neck, x, z, a), r = circle(neck, x, z, b);
        V u = circle(top, mul(x, .48f), mul(z, .48f), a),
          t = circle(top, mul(x, .48f), mul(z, .48f), b);
        V bottom = circle(delta(p, 0, 20, 0), x, z, a);
        blend = QTR;
        bias = -36;
        grad(PLAIN, q, r, circle(delta(p, 0, 20, 0), x, z, b), bottom, 0xb06937, 0x522308);
        grad(PLAIN, u, t, r, q, 0xfbc158, 0x7d390b);
        tri(PLAIN, u, t, delta(top, 0, 3, 0), 0xffca65, 0xffb343, 0xffd68a);
        blend = 0;
        bias = -60;
        if (i == 0 || i == 4 || i == 3) {
            strip(bottom, q, 2.8f, 0xa46632, 0xffdb8f);
            strip(q, u, 3, 0xffea9f, AMBER);
        }
        if (i < 4)
            strip(q, r, 2.1f, 0xffc47a, 0xa45827);
        bias = 0;
    }
}

static void chassis(void)
{
    contact(desk(0, 0, 95), 883, 567, 0x6c4537);
    bias = 130;
    box(BRUSH, desk(-262, 6, 222), 524, 57, 405, 0x815139, 0x36211d, 0);
    ground(BRUSH, desk(-262, 63, 222), 524, 405, 0x5a3928, 0x815139);
    bias = 90;
    for (int i = 0; i < 4; i++) {
        V p = desk(-246, 63, (float)(208 - i * 95));
        bias = (float)(100 - i * 38);
        ground(BRUSH, p, 493, 95, mix(0x4a3026, 0x281917, (float)(i + 1) * .25f),
               mix(0x4a3026, 0x281917, (float)i * .25f));
    }
    bias = 0;
    for (int j = 0; j < 4; j++) {
        for (int i = 0; i < 4; i++) {
            V p = desk((float)(-215 + 104 * i), 65, (float)(183 - j * 41));
            strip(p, delta(p, 64, 0, -24), 5, 0xb87d4a, 0x815e47);
            rod(delta(p, 19, 5, -9), delta(p, 45, 5, -19), 6, 6, 0xa66836);
        }
    }
    front(TRIM, desk(-240, 11, 230), 280, 46, 0xd58c55, 0x843921);
    bias = -44;
    block(GRAIN, desk(-208, 65, -14), 83, 126, 120, 0xc08849, 0x452a21);
    bias = -66;
    front(VENTS, desk(-201, 73, -11), 70, 110, 0xb98142, 0x814524);
    bias = 0;
    for (int i = 0; i < 3; i++) {
        V p = desk((float)(139 + i * 32), 63, -62);
        rod(p, delta(p, 0, 79, 0), 14, 6, 0x5a5d57);
    }
    valve(desk(-64, 68, 6), 31, 122);
    valve(desk(49, 68, -29), 42, 153);
    valve(desk(166, 68, 62), 24, 80);
    cable(desk(-182, 65, 170), desk(-134, 183, 53), desk(-47, 65, 129), 8, 0x931c24);
    cable(desk(-55, 65, 190), desk(48, 162, 122), desk(128, 65, 126), 7, TEAL);
}

static void magnifier(void)
{
    const float dist = 702, r = (float)dist * (float)LR / 270.f;
    V axis = jb_vec3_normalize(v(0, -385, -1015)), across = v(1, 0, 0),
      vertical = jb_vec3_cross(across, axis);
    V center = add(desk(0, 542, 1015), mul(axis, dist));
    center = add(center, mul(across, (lens_x - (float)LX) * dist / 270));
    center = add(center, mul(vertical, ((float)LY - lens_y) * dist / 270));
    V edge = circle(center, mul(across, r), mul(vertical, r), .79f);
    V pivot = desk(317, 366, 175);
    V foot = desk(283, 0, 24);
    block(BRUSH, delta(foot, -32, 0, 22), 64, 17, 45, 0x476073, TEAL);
    arm(foot, pivot, 26, 0x456577);
    bias = -30;
    arm(pivot, edge, 22, 0x6d8a97);
    bias = 0;
    arm(delta(pivot, 0, -19, 0), delta(edge, 0, -19, 0), 11, 0x425767);
    joint(delta(pivot, 0, 0, 20), 65, 0x638193);
    bias = -60;
    for (int i = 0; i < 24; i++) {
        float a = (float)i * tau / 24, b = (float)(i + 1) * tau / 24;
        V x = circle(v(0, 0, 0), across, vertical, a), y = circle(v(0, 0, 0), across, vertical, b);
        V q = add(center, mul(x, r)), t = add(center, mul(y, r));
        V A = add(center, mul(x, r + 12)), B = add(center, mul(y, r + 12));
        Color rim = mix(0x405870, 0xe0934d, clamp(-jb_cosf(a)));
        grad(PLAIN, q, t, B, A, DARK, rim);
        grad(BRUSH, A, B, add(center, mul(y, r + 21)), add(center, mul(x, r + 21)), TEAL, DARK);
    }
    bias = 0;
}

static Color oak(float x, float z)
{
    float lamp = pool(x + 235, z - 32, 545, 513);
    Color a = mix(0x0b0d11, 0x9b4e24, lamp);
    return mix(a, 0x49768f, (float)(pool(x - 487, z + 132, 387, 350) * .72));
}

/* The monitor sits on a shelf above the iron. All cameras see this
   same layout, including the glass, the display buffers and the lens. */
static void bench(void)
{
    glow(desk(-275, 216, -840), 1620, 1450, 0x31180e, 0);
    glow(desk(491, 410, -826), 1230, 1170, 0x17415c, 0);
    if (active != &magnified) {
        /* The knee space and two drawer pedestals come into view from the aisle. */
        for (int side = 0; side < 2; side++) {
            float x = side ? 290 : -955;
            /* Recess the aisle pedestal and leave the top to the worktop.
               Each drawer and pull sorts from the cabinet face. */
            float z = side ? 263 : 408;
            V face = desk(x + 167, -447, z);
            bias = 380;
            box(GRAIN, desk(x, -812, z), 334, 730, side ? 502 : 780, 0x513828, DARK, 0);
            anchor = &face;
            for (int j = 0; j < 4; j++) {
                V p = desk(x + 9, (float)(-724 + 157 * j), z + 5);
                bias = 360;
                front(GRAIN, p, 316, 150, 0x50372a, 0x211920);
                bias = 340;
                front(BRUSH, delta(p, 107, 101, 5), 102, 19, 0x849494, 0x292429);
            }
            anchor = NULL;
        }
    }
    /* Close the exposed end of the worktop. From the floor its
       underside occludes the tools, from above the oak supports them. */
    int below = cam.eye.y < 812;
    bias = below ? -125 : 290;
    for (int i = -5; i < 4; i++)
        for (int j = -4; j <= 3; j++) {
            float x = (float)(i * 200), z = (float)(j * 154);

            if (i == 3 && cam.eye.x > -1520) {
                V p = desk(800, 0, z);
                grad(GRAIN, p, delta(p, 0, 0, -154), delta(p, 0, -84, -154),
                     delta(p, 0, -84, 0), 0x462e23, DARK);
            }
            if (cam.eye.y <= 728) {
                ground(GRAIN, desk(x, -84, z), 200, 154, 0x21191a, DARK);
                continue;
            }
            quad(GRAIN, desk(x, 0, z - 154), desk(x + 200, 0, z - 154), desk(x + 200, 0, z),
                 desk(x, 0, z), oak(x, z - 154), oak(x + 200, z - 154), oak(x + 200, z), oak(x, z));
        }
    bias = below ? -145 : 0;
    for (int i = -5; i < 4; i++)
        front(GRAIN, desk((float)(200 * i), -84, 462), 200, 84, 0x4a3124, DARK);
    bias = 0;
    if (active == &magnified) {
        /* The moving crop never reaches the lamp body, service shelf,
           iron or mug. Keep the lamp spill on the valves and the oak. */
        V center = add(desk(-348, 479, -22), mul(v(.53f, -.82f, .23f), 117));
        lamp_light(center);
        chassis();
        return;
    }
    lamp();
    chassis();
    /* The service shelf hides the bracket top. Keep its front strip
       in front of the support and the back strip behind the feet. */
    bias = 310;
    box(BRUSH, desk(788, 0, -340), 48, 269, 567, BLUE, DARK, 0);
    bias = cam.eye.y > 1127 ? 65 : -240;
    box(GRAIN, desk(175, 269, -292), 670, 46, 699, 0x523628, 0x25171a, 0);
    cull = 1;
    bias = 155;
    for (int i = 0; i < 3; i++)
        ground(GRAIN, desk(175, 315, (float)(-292 - 233 * i)), 670, 233, 0x38251c, 0x523628);
    cull = 0;
    /* When viewed from the street, keep the service set behind
       the upright at the end of the main rack. */
    bias = cam.eye.z > 1530 ? 185 : cam.eye.y > 1127 ? -110 : 100;
    tv(desk(212, 315, -370), 576, 399, DIAGNOSTIC, STUDIO, 1);
    bias = 0;
    glow(desk(475, 326, -280), 854, 161, 0x3d6a7e, -85);
    glow(desk(-210, 232, 245), 1240, 1190, dim(0x753217, ease((cam.eye.z - 1500) / 2000)), -240);
    mug(desk(-335, 0, 204));
    coil(desk(374, 0, 175));
    V a = desk(242, 15, 334), b = delta(a, -138, 0, 35);
    contact(lerp(a, b, .5), 340, 87, 0x3d382f);
    rod(a, b, 14, 7, 0x655657);
    rod(b, delta(b, -78, 0, 27), 5, 6, 0xc1a47d);
    rod(lerp(a, b, .93f), b, 16, 7, 0xb65f31);
    cable(a, delta(a, 307, 0, -51), delta(a, 114, 0, 234), 7, DARK);
    magnifier();
}

/* Additive black writes the centred 24-sided stencil without changing RGB. */
static void mark_lens(void)
{
    jb_rect clear = {.w = LR, .h = LR, .blend = ADD};
    check(jb_prim_rect(gpu, &clear));
    check(jb_set_mask(gpu, 1, 0));
    int cx = LR / 2, cy = LR / 2;
    V center = v((float)cx, (float)cy, 0), x = v(LR / 2, 0, 0), y = v(0, LR / 2, 0);
    for (int i = 0; i < 24; i++) {
        V a = circle(center, x, y, (float)i * tau / 24),
          b = circle(center, x, y, (float)(i + 1) * tau / 24);
        jb_poly q = {.vertices = 3,
                     .blend = ADD,
                     .v = {{cx, cy, 0, 0, 0},
                           {(int)lroundf(a.x), (int)lroundf(a.y), 0, 0, 0},
                           {(int)lroundf(b.x), (int)lroundf(b.y), 0, 0, 0}}};
        check(jb_prim_poly(gpu, &q));
    }
    check(jb_set_mask(gpu, 0, 0));
}

/* Diagnostic exception: the full address space does not fit on one
 * texture page. Read the 15-bit words before clearing either buffer.
 * Keep the packed indices as they appear in VRAM. The animation bank
 * is sampled again at higher magnification in the gap between channels. */
static void snapshot(void)
{
    static uint16_t ram[512][1024], thumb[112][224];
    jb_texture *t = &channel[DIAGNOSTIC];
    /* Clear the monitor's own page to avoid recursive frame history. */
    memset(thumb, 0, sizeof thumb);
    check(jb_vram_load(gpu, t->page_x + t->u, t->page_y + t->v, 224, 112, &thumb[0][0]));
    check(jb_vram_read(gpu, 0, 0, 1024, 512, &ram[0][0]));
    for (int y = 0; y < 112; y++)
        for (int x = 0; x < 224; x++) {
            int sx = x * 1024 / 224, sy = y * 512 / 112;
            if (x >= 76 && y >= 38 && y < 55) {
                /* Four live CLUTs, each enlarged to sixteen swatches.
                   Stack the current row over the next phases in its bank. */
                const int material[] = {HISS, NEON, RIBBON, WATER};
                int col = (x - 76) / 37, row = (y - 38) / 3;
                int m = material[col], u = (x - 76) % 37 * 16 / 37;
                int phase[] = {broadcast_phase(STATIC), neon_phase(), broadcast_phase(SNOW),
                               broadcast_phase(SUNSET)};
                sx = row ? BANK_X + m * 16 + u : pattern[m].clut_x + u;
                sy = row ? BANK_Y + (phase[col] + row * 2) % PHASES : pattern[m].clut_y;
            }
            uint16_t c = ram[sy][sx];
            thumb[y][x] = c ? c : JB_TEXEL_BLACK;
        }
    check(jb_vram_load(gpu, t->page_x + t->u, t->page_y + t->v, 224, 112, &thumb[0][0]));
}

#ifdef AFTERGLOW_MAIN
static void png(const char *name, int w, int h, const uint8_t *data)
{
    if (jb_png_write(name, data, w, h, 0) != JB_OK) {
        fprintf(stderr, "%s: not written\n", name);
        exit(1);
    }
}

#endif

static const uint8_t *frame(void)
{
    int w, h;
    const uint8_t *data = jb_frame(gpu, &w, &h);
    if (!data || w != W * scale || h != H * scale) {
        fprintf(stderr, "bad scanout\n");
        exit(1);
    }
    return data;
}

static const uint8_t *composite(const uint8_t *ordinary, const uint8_t *lens, int s)
{
    static uint32_t output[W * H * 8 * 8];
    float power = ease((float)(tick - 797) / 12.f) * ease((float)(983 - tick) / 13.f);
    if (scale == s) {
        memcpy(output, ordinary, W * H * s * s * 4);
    } else {
        for (int y = 0; y < s * H; y++) {
            uint32_t *row = output + y * W * s;
            if (y % s)
                memcpy(row, row - W * s, W * s * 4);
            else
                for (int x = 0; x < W * s; x++)
                    memcpy(row + x, ordinary + 4 * (y / s * W + x / s), 4);
        }
    }
    int coverage = 0;
    for (int y = 0; y < 2 * LR * s; y++) {
        int sy = (2 * y + 1) * LENS_SCALE / (4 * s);
        uint32_t *row = output + (lroundf((lens_y - (float)LR) * (float)s) + y) * W * s +
                        lroundf((lens_x - (float)LR) * (float)s);
        for (int x = 0; x < 2 * LR * s; x++) {
            int sx = (2 * x + 1) * LENS_SCALE / (4 * s);
            const uint8_t *p = lens + 4 * (sy * LENS_SIZE + sx);
            if (!p[3])
                continue;
            coverage++;
            if (power == 1)
                memcpy(row + x, p, 4);
            else {
                uint8_t *dst = (uint8_t *)(row + x);
                for (int k = 0; k < 3; k++)
                    dst[k] = (uint8_t)lroundf(dst[k] + power * (p[k] - dst[k]));
            }
        }
    }
    float expected = tau * .5f * (float)LR * (float)LR * (float)s * (float)s;
    if (fabsf((float)coverage - expected) > .035f * expected || lens[3]) {
        fprintf(stderr, "bad coverage %d\n", coverage);
        exit(1);
    }
    return (const uint8_t *)output;
}

/* Integration: every context's thread count, 0 for the player's own. */
static int forced_threads;
void afterglow_set_threads(int n) { forced_threads = n; }

static void setup(CameraBuffer *view, int s, int flags)
{
    if (active)
        active->next = parity;
    active = view;
    channel = active->feeds;
    pattern = active->materials;
    gpu = active->context;
    parity = active->next;
    if (!gpu) {
        jb_config cfg = {.width = view == &magnified ? LR : W,
                         .height = view == &magnified ? LR : H,
                         .scale = s,
                         .max_primitives = 8192,
                         .ot_size = 4096,
                         .threads = forced_threads ? forced_threads : s == 1 ? 2 : 8};
        jb_result r;
        gpu = active->context = jb_create(&cfg, &r);
        if (!gpu) {
            fprintf(stderr, "%s\n", jb_result_string(r));
            exit(1);
        }
        parity = 0;
        textures();
    }
    scale = s;
    switches = flags;
    check(jb_set_scale(gpu, scale));
    check(jb_set_dither(gpu, flags & DITHER));
    check(jb_set_clut_cache(gpu, !(flags & CACHE_OFF)));
    check(jb_set_debug_ids(gpu, flags & DEBUG_IDS));
    check(jb_set_precise_vertices(gpu, flags & PRECISE));
    check(jb_set_perspective_correct(gpu, flags & PERSPECTIVE));
    check(jb_set_subdivision(gpu, flags & SUBDIVIDE ? 48 : 0));
}

/* Four small nameplates in the same jitterbug font as the captions.
   At two output pixels per texel they leave room for the moving seam. */
static uint32_t labels[4][12][96];
static int have_labels;
static void prepare_labels(void)
{
    if (have_labels)
        return;
    jb_config cfg = {.width = 96, .height = 48, .threads = 1};
    jb_result r;
    jb_context *ctx = jb_create(&cfg, &r);
    check_on(ctx, r);
    check_on(ctx, jb_begin_frame(ctx, rgb(DARK)));
    const char *names[] = {"affine", "perspective", "1x", "enhanced"};
    for (int i = 0; i < 4; i++)
        check_on(ctx, jb_draw_text(ctx, 4, i * 12 + 2, rgb(0xe5f7ff), names[i]));
    check_on(ctx, jb_end_frame(ctx));
    int w, h;
    const uint8_t *data = jb_frame(ctx, &w, &h);
    if (!data || w != 96 || h != 48) {
        fprintf(stderr, "labels: no frame - %s\n", jb_error_string(ctx));
        exit(1);
    }
    memcpy(labels, data, sizeof labels);
    jb_destroy(ctx);
    have_labels = 1;
}

/* Allocate once. Each inspection frame looks through the current eye
   along the ray to the moving centre of the magnifier. */
void afterglow_prepare(void)
{
    prepare_labels();
    if (!magnified.context)
        setup(&magnified, LENS_SCALE, DITHER | FOG | PERSPECTIVE | PRECISE);
}

static const uint8_t *lens_view(Key k)
{
    setup(&magnified, LENS_SCALE, DITHER | FOG | PERSPECTIVE | PRECISE);
    V axis = jb_vec3_normalize(sub(k.aim, k.eye));
    V across = jb_vec3_normalize(jb_vec3_cross(axis, v(0, 1, 0)));
    V vertical = jb_vec3_cross(across, axis);
    V ray = add(mul(axis, k.focal),
                add(mul(across, lens_x - (float)LX), mul(vertical, (float)LY - lens_y)));
    begin();
    look(k.eye, add(k.eye, ray), (int)lroundf(k.focal), 5100);
    bench();
    end("Lens");
    mark_lens();
    check(jb_set_frame_alpha(gpu, JB_FRAME_ALPHA_MASK));
    int w, h;
    const uint8_t *data = jb_frame(gpu, &w, &h);
    if (!data || w != LENS_SIZE || h != LENS_SIZE) {
        fprintf(stderr, "bad lens scanout\n");
        exit(1);
    }
    return data;
}

void afterglow_shutdown(void)
{
    if (main_view.context)
        jb_destroy(main_view.context);
    if (enhanced_view.context)
        jb_destroy(enhanced_view.context);
    if (magnified.context)
        jb_destroy(magnified.context);
    main_view = enhanced_view = magnified = (CameraBuffer){0};
    active = NULL;
    gpu = NULL;
    tick = 0;
    enter = 0;
}

/* Populate both buffers even on a seek. The two views exchange places
   every half second. Sample VRAM before starting the monitor pass. */
static void diagnostic(void)
{
    const jb_texture *d = &channel[DIAGNOSTIC];
    static const uint16_t clear[224 * 112];
    check(jb_vram_load(gpu, d->page_x + d->u, d->page_y + d->v, 224, 112, clear));
    for (int i = 0; i < 2; i++) {
        begin();
        if (parity ^ ((tick / 15) & 1)) {
            wall(0);
            end("Wall feed");
        } else {
            look(desk(0, 542, 1015), desk(0, 157, 0), 270, 5100);
            bench();
            end("Bench feed");
        }
    }
}

static void caption(int x, int y, const char *text, float amount)
{
    if (amount <= 0)
        return;
    jb_rect bg = {.x = x - 4,
                  .y = y - 3,
                  .w = 8 * (int)strlen(text) + 7,
                  .h = 14,
                  .color = rgb(dim(0xa7a7a7, amount)),
                  .blend = JB_BLEND_SUB};
    jb_draw_rect(gpu, &bg);
    jb_draw_text_blended(gpu, x, y, rgb(dim(0xe5f7ff, amount)), ADD, text);
}

static float envelope(int a, int b)
{
    return ease((float)(tick - a) / 12.f) * ease((float)(b - tick) / 12.f);
}

enum { AFFINE_START = 567, AFFINE_END = 699, SPLIT_START = 1920, SPLIT_END = 2000 };
static int resolution(void)
{
    if (tick < 240 || tick >= 420)
        return 1;
    return tick < 300 || tick >= 360 ? 2 : 3;
}

static float split_position(int floor_split)
{
    int start = floor_split ? AFFINE_START : SPLIT_START;
    int end = floor_split ? AFFINE_END : SPLIT_END;
    float t = (float)(tick - start) / (float)(end - start);
    /* Linger in the middle, where both sides have room to read. */
    return 1020 - 1080 * (.44f * t + .28f * (ease(t * 6) + ease(t * 6 - 5)));
}

static void guide(void)
{
    char text[40];
    snprintf(text, sizeof text, "internal resolution  %dx", resolution());
    caption(15, 217, "1x  15-bit colour  4x4 dither", envelope(105, 239));
    caption(15, 217, text, envelope(239, 456));
    caption(15, 217, "5 live feeds rendered into VRAM", envelope(457, 558));
    caption(15, 217, "texture mapping", envelope(567, 716));
    caption(15, 217, "6x inside the lens, 1x outside", envelope(800, 983));
    float a = envelope(1101, 1258);
    caption(15, 217, "1024 x 512 VRAM, live", a);
    caption(38, 65, "buffer A", a);
    caption(38, 143, "buffer B", a);
    caption(134, 62, "live feeds", a);
    caption(185, 105, "CLUTs", a);
    caption(217, 155, "textures", a);
    caption(15, 217, "aurora: palette cycling only", envelope(1575, 1715));
    caption(15, 217, "1x console / 2x enhanced", envelope(1898, 2036));
    caption(15, 217, switches & CACHE_OFF ? "CLUT cache off" : "CLUT cache on",
            envelope(2045, 2135));
}

static void title(void)
{
    jb_rect black = {.w = W, .h = H};
    jb_draw_rect(gpu, &black);
    float a = ease((float)(tick - TITLE) / 9.f);
    jb_draw_text(gpu, 124, 88, rgb(dim(ICE, a)), "jitterbug");
    jb_draw_text(gpu, 68, 111, rgb(dim(0xd3d4d8, a)), "PS1 GPU renderer in C99");
    jb_draw_text(gpu, 84, 133, rgb(dim(0x8eafbd, a)), "same pixels on CPU,");
    jb_draw_text(gpu, 72, 144, rgb(dim(0x8eafbd, a)), "Vulkan and WebAssembly");
}

static int bench_visible(Key k)
{
    /* Allow the service screen to enter from the left before the
       eye reaches the walnut set. It remains in place behind the lens. */
    return k.eye.z > 1530 || (tick >= 480 && tick < 1460);
}

static void shop(Key k)
{
    float fov = (switches & WIDE) ? .75f + .25f * fmaxf(enter, envelope(750, 1020)) : 1;
    look(k.eye, k.aim, (int)lroundf(k.focal * fov), 22900);
    rack();
    if (bench_visible(k))
        bench();
    if (cam.eye.z > 1970)
        exterior();
    window_light();
    float light = fminf(ease((float)(tick - 5) / 40.f), 1 - ease((float)(tick - 2136) / 12.f));
    if (light < 1) {
        jb_rect black = {.w = W,
                         .h = H,
                         .color = rgb(dim(0xffffff, square(square(1 - light)))),
                         .blend = JB_BLEND_SUB};
        jb_draw_rect(gpu, &black);
    }
}

static const uint8_t *pass(int s, int flags)
{
    int lens = tick >= 798 && tick <= 982;
    int inside = tick >= THROUGH && tick < PULL;
    Key k = pose(tick);
    const uint8_t *detail = lens ? lens_view(k) : NULL;
    /* Only scanout resolution steps on the street. The same live
       224x168 programs go to each receiver at all three scales. */
    int street_step = (flags & GUIDED) && s > 1 && tick < WALL_MOVE;
    int surround = street_step || (lens && (flags & GUIDED)) ? 1 : s;
    setup(surround == 1 ? &main_view : &enhanced_view, surround, flags);
    /* The second side of the floor comparison changes just the shop's
       mapping. Reuse the five broadcasts drawn moments ago. */
    int reuse =
        tick >= AFFINE_START && tick < AFFINE_END && (flags & GUIDED) && (flags & PERSPECTIVE);
    if (!inside && tick >= 7 && tick < TITLE && !reuse) {
        if (tick >= 1524 && tick < THROUGH)
            broadcast(SNOW);
        else if (tick >= PULL && tick < 1880)
            broadcast(SUNSET);
        else {
            int monitor = bench_visible(k);
            /* Outside the inspection the monitor shows the actual last
               two feed buffers. Stage the wall/bench pair only as the
               camera rises to read them, saving two full scene passes. */
            int service = tick >= SERVICE && tick < 1460 && monitor;
            if (monitor && !service && parity) {
                begin();
                end("Align buffers");
            }
            broadcasts();
            if (monitor) {
                static const uint16_t blank[64 * 64];
                jb_texture *n = &active->neon;
                check(jb_vram_load(gpu, n->page_x + n->u, n->page_y + n->v, 64, 64, blank));
                if (service)
                    diagnostic();
                snapshot();
            }
        }
    }
    if (street_step) {
        jb_context *receiver = gpu;
        setup(&enhanced_view, s, flags);
        for (int i = 0; i < 6; i++) {
            static uint16_t pixels[224 * 168];
            jb_texture *t = &channel[i];
            int x = t->page_x + t->u, y = t->page_y + t->v;
            check(jb_vram_read(receiver, x, y, t->width, t->height, pixels));
            check(jb_vram_load(gpu, x, y, t->width, t->height, pixels));
        }
    }
    int feeds = total_records;
    begin();
    if (tick < 7) {
        jb_rect black = {.w = W, .h = H};
        jb_draw_rect(gpu, &black);
    } else if (tick >= TITLE)
        title();
    else if (!inside)
        shop(k);
    else if (tick < STATIC_START) {
        colors(broadcast_phase(SNOW));
        snow(0);
    } else if (tick < ISLANDS) {
        select_palette(HISS, broadcast_phase(STATIC));
        for (int y = 0; y < H; y += 60)
            for (int x = 0; x < W; x += 64) {
                jb_sprite sp = {
                    .texture = &pattern[HISS], .x = x, .y = y, .w = 64, .h = 60, .raw = 1};
                jb_draw_sprite(gpu, &sp);
            }
    } else {
        colors(broadcast_phase(SUNSET));
        sunset(0);
    }
    if (flags & GUIDED)
        guide();
    end(inside ? "Broadcast" : "Shop");
    if (total_records - feeds > peak_output)
        peak_output = total_records - feeds;
    return lens ? composite(frame(), detail, s) : frame();
}

/* Both sides include the same bitmap overlay. Copy the first scanout
   before reusing a context. The diagonal travels from right to left. */
static uint32_t guided[H * 3][W * 3];
static void copy_scanout(const uint8_t *pixels, int s, float split)
{

    for (int y = 0; y < H * 3; y++) {
        int start = (int)lroundf(split + (float)(360 - y) / 7.f);
        const uint8_t *row = pixels + 4 * (y * s / 3) * W * s;
        for (int x = start < 0 ? 0 : start; x < W * 3; x++)
            if (x < start + 4 && (y < 639 || y >= 681 || x > 756))
                guided[y][x] = x == start || x == start + 3 ? 0xff101016 : 0xfff5f5f5;
            else
                memcpy(&guided[y][x], row + 4 * (x * s / 3), 4);
    }
}

static void split_labels(int floor_split, float edge)
{
    prepare_labels();
    const int widths[] = {56, 96, 24, 72};
    for (int side = 0; side < 2; side++) {
        int id = (floor_split ? 0 : 2) + side;
        int w = widths[id] * 2;
        int offset = (int)(lroundf(edge) + 45 + (side ? 12 : -12 - w));
        if (offset < 4 || offset + w > 3 * W - 4)
            continue;
        for (int y = 0; y < 24; y++)
            for (int x = 0; x < w; x++)
                guided[34 + y][offset + x] = labels[id][y / 2][x / 2];
    }
}

const uint8_t *render(int f, int flags, int s)
{
    if (f < 0 || f >= LENGTH || s < 1 || s > 8)
        return NULL;
    tick = f;
    total_records = total_primitives = 0;
    enter = tick < PULL ? ease((float)(tick - 1510) / 47.f) : 1 - ease((float)(tick - PULL) / 36.f);
    float move = ease((float)(tick - 805) / 165.f);
    lens_x = 201 - 70 * move;
    lens_y = 136 - 8 * move - 13 * jb_sinf(move * tau * .5f);
    if (!(flags & GUIDED))
        return pass(s, flags);
    flags = GUIDED | FOG | DITHER;
    if (f >= 2075 && f < 2114)
        flags |= CACHE_OFF;
    if (f >= 798 && f <= 982)
        return pass(3, flags);
    int internal = resolution();
    copy_scanout(pass(internal, flags | (internal > 1 ? PRECISE : 0)), internal, -100);
    int floor_split = f >= AFFINE_START && f < AFFINE_END;
    if (floor_split || (f >= SPLIT_START && f < SPLIT_END)) {
        int scale2 = floor_split ? 1 : 2;
        float edge = split_position(floor_split);
        copy_scanout(pass(scale2, flags | PERSPECTIVE | (floor_split ? 0 : PRECISE)), scale2, edge);
        split_labels(floor_split, edge);
    }
    return (const uint8_t *)guided;
}
uint64_t afterglow_hash(const uint8_t *pixels, int s)
{
    uint64_t hash = UINT64_C(14695981039346656037);
    for (int i = 0; i < W * H * s * s * 4; i++)
        hash = (hash ^ pixels[i]) * UINT64_C(1099511628211);
    return hash;
}

#ifdef AFTERGLOW_MAIN
static int preset(int s) { return DITHER | FOG | (s > 1 ? PRECISE | PERSPECTIVE : 0); }

static int sequence(int guided, int s, const char *directory, int first, int step)
{
    if (first < SERVICE) {
        struct timespec start, stop;
        clock_gettime(CLOCK_MONOTONIC, &start);
        afterglow_prepare();
        clock_gettime(CLOCK_MONOTONIC, &stop);
        fprintf(stderr, "Lens preparation %.3f ms\n",
                1000. * (stop.tv_sec - start.tv_sec) + 1.e-6 * (stop.tv_nsec - start.tv_nsec));
    }
    double worst = 0;
    int slowest = 0;
    printf("# %s RGBA FNV-1a 64, frame hash\n", guided ? "Guided" : s == 1 ? "1x" : "3x");
    for (int t = first; t < LENGTH; t += step) {
        struct timespec start, stop;
        clock_gettime(CLOCK_MONOTONIC, &start);
        const uint8_t *pixels =
            render(t, guided ? GUIDED | DITHER | FOG : preset(s), guided ? 1 : s);
        clock_gettime(CLOCK_MONOTONIC, &stop);
        double ms = 1000. * (stop.tv_sec - start.tv_sec) + 1.e-6 * (stop.tv_nsec - start.tv_nsec);
        if (getenv("AFTERGLOW_TIMES"))
            fprintf(stderr, "%d %.6f\n", t, ms);
        if (ms > worst) {
            worst = ms;
            slowest = t;
        }
        uint64_t hash = afterglow_hash(pixels, s);
        printf("%03d %016" PRIx64 "\n", t, hash);
        if (strcmp(directory, "-")) {
            char name[1024];
            if (snprintf(name, sizeof name, "%s/%03d.png", directory, t) >= (int)sizeof name)
                return 1;
            png(name, W * s, H * s, pixels);
        }
    }
    fprintf(stderr,
            "%dx peak %d records (%s, frame %d), final pass %d, all passes "
            "together %d, "
            "refused 0, dropped 0, near culled 0\n",
            s, peak_records, peak_pass, peak_frame, peak_output, peak_total);
    fprintf(stderr, "%dx worst render %.3f ms, frame %d\n", s, worst, slowest);
    afterglow_shutdown();
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "cues")) {
        /* The audio renderer consumes exactly the palette and rail samples
           used by the film. Quantise controls to thousandths for embedding. */
        printf("{\"fps\":%d,\"frames\":%d,\"strike\":%d,\"interval\":%d,"
               "\"retune\":[%d,%d],\"static\":[%d,%d],\"through\":%d,\"pull\":%d,"
               "\"off\":%d,\"title\":%d,\"controls\":[",
               FPS, LENGTH, FIRST_STRIKE, STRIKE_INTERVAL, RETUNE, RETUNE_END, STATIC_START,
               ISLANDS, THROUGH, PULL, SWITCH_OFF, TITLE);
        for (tick = 0; tick < LENGTH; tick++) {
            Key k = pose(tick);
            float outside = ease(.5f + (k.eye.z - GLASS_Z) / 390);
            float letter = strike(4) * (neon_phase() == 3 ? .21f : 1);
            V axis = jb_vec3_normalize(sub(k.aim, k.eye));
            V across = jb_vec3_normalize(jb_vec3_cross(axis, v(0, 1, 0)));
            V sign = sub(v(420, 3220, 1770), k.eye);
            float x = k.focal * jb_vec3_dot(sign, across) / fmaxf(1, jb_vec3_dot(sign, axis));
            printf("%s[%ld,%ld,%ld,%ld]", tick ? "," : "", lroundf(outside * 1000),
                   lroundf(neon_light() * 1000), lroundf(letter * 1000),
                   lroundf((clamp(.5f + x / W) - .5f) * 700));
        }
        puts("]}");
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "camera")) {
        for (int i = 0; i < LENGTH; i++) {
            Key k = pose(i);
            printf("%d %.5f %.5f %.5f %.5f %.5f %.5f %.4f\n", i, k.eye.x, k.eye.y, k.eye.z, k.aim.x,
                   k.aim.y, k.aim.z, k.focal);
        }
        return 0;
    }
    int guided = argc > 1 && !strcmp(argv[1], "guided");
    if (argc >= 3 && argc <= 5 && (guided || !strcmp(argv[1], "1") || !strcmp(argv[1], "3"))) {
        int first = argc >= 4 ? atoi(argv[3]) : 0, step = argc >= 5 ? atoi(argv[4]) : 1;
        if (first >= 0 && first < LENGTH && step > 0 && step <= LENGTH)
            return sequence(guided, guided ? 3 : atoi(argv[1]), argv[2], first, step);
    }
    fprintf(stderr, "usage: afterglow camera | cues | [1|3|guided PNG_DIRECTORY|- [first [step]]]\n");
    return 2;
}
#endif
