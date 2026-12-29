/*
 * GP1 (jb_gp1), GPUSTAT (jb_gpustat) and the frame (jb_frame, and its
 * alpha mode, jb_set_frame_alpha), from psx-spx's "GPU" chapter.
 *
 * GPUSTAT, bit by bit, and where each comes from here:
 *   0-3    texture page X base / 64       draw state (GP0(E1h) bits 0-3, or
 *   4      texture page Y base / 256        a textured polygon's page,
 *   5-6    semi-transparency mode           which the core keeps in the
 *   7-8    texture colour depth             same state)
 *   9      dither                         GP0(E1h) bit 9
 *   10     drawing to the display area    GP0(E1h) bit 10
 *   11     set the mask bit               GP0(E6h) bit 0
 *   12     do not draw to masked pixels   GP0(E6h) bit 1
 *   13     interlace field                fixed 1 (psx-spx: always 1 without
 *                                         interlace; with it the field
 *                                         alternates, which is timing)
 *   14     "reverse" (flip horizontally)  GP1(08h) bit 7, as sent
 *   15     texture page Y base 2          GP0(E1h) bit 11, or a textured
 *          ("texture disable")              polygon's page bit 11, as
 *                                           written while GP1(09h) bit 0
 *                                           was set; written as 0 while it
 *                                           was clear
 *   16     horizontal resolution 2 (368)  GP1(08h) bit 6
 *   17-18  horizontal resolution 1        GP1(08h) bits 0-1
 *   19     vertical resolution            GP1(08h) bit 2
 *   20     video mode (PAL)               GP1(08h) bit 3
 *   21     display colour depth (24-bit)  GP1(08h) bit 4
 *   22     vertical interlace             GP1(08h) bit 5
 *   23     display disabled               GP1(03h) bit 0
 *   24     interrupt request              set by GP0(1Fh), cleared by
 *                                         GP1(02h) and GP1(00h)
 *   25     DMA / data request             by the DMA direction: 0 for 0,
 *                                         1 for 1 (the FIFO is never full),
 *                                         bit 28 for 2, bit 27 for 3
 *   26     ready to receive a command     fixed 1 (no timing)
 *   27     ready to send VRAM to CPU      1 while GP0(C0h) data remains
 *                                         unread (jb_gpuread), else 0
 *   28     ready to receive a DMA block   fixed 1 (no timing)
 *   29-30  DMA direction                  GP1(04h) bits 0-1
 *   31     drawing even/odd lines         fixed 0 (psx-spx: 0 in vblank;
 *                                         it alternates per line or field,
 *                                         which is timing)
 * After GP1(00h) that is 0x14802000, the value psx-spx gives.
 */
#include <string.h>
#if defined(__x86_64__) && !defined(_MSC_VER) && !defined(JBI_NO_AVX512) && \
    ((defined(__clang__) && __clang_major__ >= 10) || __GNUC__ >= 9)
#include <immintrin.h>
#endif
#ifdef __wasm_simd128__
#include <wasm_simd128.h>
#endif

#include "api/api.h"
#include "soft/workers.h"
#include "raster/policy.h"
#include "core/alloc.h"

static void set_height(struct jbi_api *a)
{
    uint32_t y1 = a->vrange & 0x3ffu;
    uint32_t y2 = (a->vrange >> 10) & 0x3ffu;
    /* psx-spx: interlaced double-height (480 / 512) only with both vertical
       resolution (bit 2) and interlace (bit 5) set. Vertical display range
       GP1(07h) sets Y2 - Y1 lines per field (240 at reset; PAL commonly
       256), doubled when interlaced double-height is active, capped at
       VRAM height (512). */
    int interlace_2x = (a->mode & 0x04) && (a->mode & 0x20);
    int lines;

    if (y2 > y1) {
        lines = (int)(y2 - y1);
        if (interlace_2x)
            lines *= 2;
        if (lines > JBI_VRAM_H)
            lines = JBI_VRAM_H;
    } else {
        lines = interlace_2x ? 480 : 240;
    }
    a->disp_h = lines;
}

static void set_mode(struct jbi_api *a, uint32_t mode)
{
    static const int widths[4] = {256, 320, 512, 640};

    a->mode = mode & 0xff;
    a->disp_w = (mode & 0x40) ? 368 : widths[mode & 3];
    set_height(a);
    a->rgb24 = (mode & 0x10) != 0;
}

void jbi_api_reset(jb_context *jb)
{
    struct jbi_api *a = jb->api;

    jbi_api_reset_input(a);
    jbi_clear_cache(jb); /* as GP1(01h) */
    a->irq = 0;
    a->display_off = 1;
    a->dma = 0;
    a->disp_x = a->disp_y = 0;
    /* psx-spx's reset values: x1 200h, x2 200h + 256 * 10; y1 10h,
       y2 10h + 240. */
    a->hrange = 0x200u | (0x200u + 256u * 10u) << 12;
    a->vrange = 0x10u | (0x10u + 240u) << 10;
    a->mode = 0;
    a->mode_explicit = 0;
    a->disp_w = a->cfg_w;
    a->disp_h = a->cfg_h;
    a->rgb24 = 0;
    memset(a->env, 0, sizeof a->env);
    jbi_reset_state(jb); /* GP0(E1h-E6h) all 0 */
}

/* GP1(10h): v2 GPU registers by the index's low 4 bits. */
static void latch_info(struct jbi_api *a, uint32_t index)
{
    switch (index & 0xf) {
    case 2: a->latch = a->env[0]; break; /* E2h texture window */
    case 3: a->latch = a->env[1]; break; /* E3h drawing area top left */
    case 4: a->latch = a->env[2]; break; /* E4h drawing area bottom right */
    case 5: a->latch = a->env[3]; break; /* E5h drawing offset */
    case 7: a->latch = 2; break;         /* GPU version */
    case 8: a->latch = 0; break;
    default: break;                      /* GPUREAD unchanged */
    }
}

jb_result JB_CALL jb_gp1(jb_context *jb, uint32_t word)
{
    struct jbi_api *a;

    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    a = jb->api;
    switch ((word >> 24) & 0x3f) { /* 40h-FFh mirror 00h-3Fh */
    case 0x00: jbi_api_reset(jb); break;
    case 0x01: /* psx-spx: "Resets the command buffer and CLUT cache" */
        jbi_api_reset_input(a);
        jbi_clear_cache(jb);
        break;
    case 0x02: a->irq = 0; break;
    case 0x03: a->display_off = (int)(word & 1); break;
    case 0x04: a->dma = (int)(word & 3); break;
    case 0x05:
        a->disp_x = (int)(word & 0x3ff);
        a->disp_y = (int)((word >> 10) & 0x1ff);
        break;
    case 0x06: a->hrange = word & 0xffffffu; break;
    case 0x07:
        a->vrange = word & 0xfffffu;
        if (a->mode_explicit)
            set_height(a);
        break;
    case 0x08:
        set_mode(a, word);
        a->mode_explicit = 1; /* until GP1(00h): the frame leaves it (frame.c) */
        break;
    case 0x09: jb->draw.allow_tex_disable = (int)(word & 1); break;
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17:
    case 0x18: case 0x19: case 0x1a: case 0x1b: case 0x1c: case 0x1d: case 0x1e: case 0x1f:
        latch_info(a, word);
        break;
    default: break; /* the unused ones */
    }
    return JB_OK;
}

uint32_t JB_CALL jb_gpustat(const jb_context *jb)
{
    const jbi_draw_state *d;
    const struct jbi_api *a;
    uint32_t s, read_ready;

    if (jb == NULL)
        return 0;
    d = &jb->draw;
    a = jb->api;
    read_ready = a->rd_next < a->rd_count;
    s = (uint32_t)(d->tpage_x / 64) & 0xf;
    s |= (uint32_t)(d->tpage_y / 256 & 1) << 4;
    s |= (uint32_t)(d->semi_mode & 3) << 5;
    s |= (uint32_t)(d->tex_depth & 3) << 7;
    s |= (uint32_t)(d->dither & 1) << 9;
    s |= (uint32_t)(d->draw_display & 1) << 10;
    s |= (uint32_t)(d->set_mask != 0) << 11;
    s |= (uint32_t)(d->check_mask & 1) << 12;
    s |= 1u << 13;
    s |= ((a->mode >> 7) & 1) << 14;
    s |= (uint32_t)(d->tex_disable & 1) << 15;
    s |= ((a->mode >> 6) & 1) << 16;
    s |= (a->mode & 3) << 17;
    s |= ((a->mode >> 2) & 1) << 19;
    s |= ((a->mode >> 3) & 1) << 20;
    s |= ((a->mode >> 4) & 1) << 21;
    s |= ((a->mode >> 5) & 1) << 22;
    s |= (uint32_t)(a->display_off & 1) << 23;
    s |= (uint32_t)(a->irq & 1) << 24;
    switch (a->dma) {
    case 1: s |= 1u << 25; break;          /* write FIFO not full */
    case 2: s |= 1u << 25; break;          /* as bit 28 */
    case 3: s |= read_ready << 25; break;  /* as bit 27 */
    default: break;
    }
    s |= 1u << 26;
    s |= read_ready << 27;
    s |= 1u << 28;
    s |= (uint32_t)(a->dma & 3) << 29;
    return s;
}

/* 5 bits to 8 by repeating the top bits. */
static uint8_t widen5(unsigned c)
{
    return (uint8_t)(c << 3 | c >> 2);
}

/* On little-endian x86, put all three five-bit channels in the high
   bits of their output bytes, then copy their top three bits into the
   low bits together. memcpy accepts unaligned input and output. */
#if defined(__x86_64__) && !defined(_MSC_VER) && \
    ((defined(__clang__) && __clang_major__ >= 10) || __GNUC__ >= 9)
#define WIDEN_X86(N, ISA)                                                                      \
    static __attribute__((target(ISA))) size_t widen##N(const uint8_t *restrict src,           \
                                                         uint8_t *restrict dst, size_t n,      \
                                                         unsigned opaque)                      \
    {                                                                                          \
        typedef uint16_t packed __attribute__((vector_size(2 * (N))));                         \
        typedef uint32_t pixels __attribute__((vector_size(4 * (N))));                         \
        size_t i = 0;                                                                          \
                                                                                               \
        for (; i + (N) <= n; i += (N)) {                                                       \
            packed v;                                                                          \
            pixels p, rgb, rgba;                                                               \
                                                                                               \
            memcpy(&v, src + 2 * i, sizeof v);                                                 \
            p = __builtin_convertvector(v, pixels);                                            \
            rgb = (p & 31u) << 3 | (p & (31u << 5)) << 6 | (p & (31u << 10)) << 9;             \
            rgba = rgb | ((rgb >> 5) & 0x070707u);                                             \
            if (opaque)                                                                        \
                rgba |= 0xff000000u;                                                           \
            else                                                                               \
                rgba |= (0u - (p >> 15)) << 24;                                                \
            memcpy(dst + 4 * i, &rgba, sizeof rgba);                                           \
        }                                                                                      \
        return i;                                                                              \
    }

/* Each row at VRAM stride starts a new stream. Bring in only the
   displayed part, staying within the caller's band. */
static inline void prefetch_row(const uint8_t *from, size_t n)
{
    for (size_t x = 0; x < n; x += 32)
        __builtin_prefetch(from + 2 * x);
}

#ifndef JBI_NO_AVX512
WIDEN_X86(16, "avx512f,avx512bw")

/* For strided input, keep the lookup and the mask across the whole
   band. A single run can also have a tail for widen555 to finish.
   Each pixel becomes four bytes. Extract the low bits of R, G,
   B and the sign-extended mask. Both halves of the lookup are
   identical, so its six-bit indices use only five significant bits.
   The mask selects 0 or 31. */
static __attribute__((target("avx512f,avx512bw,avx512vbmi"))) size_t
widen_lookup(const uint8_t *restrict src, uint8_t *restrict dst, size_t n, unsigned opaque,
             size_t rows, size_t src_pitch, size_t dst_pitch)
{
    static const uint8_t expand[32] = {
        0, 8, 16, 24, 33, 41, 49, 57, 66, 74, 82, 90, 99, 107, 115, 123,
        132, 140, 148, 156, 165, 173, 181, 189, 198, 206, 214, 222, 231, 239, 247, 255};
    /* Bit offsets 0, 5, 10, 15 in each of two sign-extended pixels. */
    __m512i shifts = _mm512_set1_epi64(INT64_C(0x2f2a25200f0a0500));
    __m512i alpha = _mm512_set1_epi32(opaque ? -0x01000000 : 0);
    __m256i half;
    size_t whole = n & ~(size_t)15;

    memcpy(&half, expand, sizeof half);
    __m512i table = _mm512_broadcast_i64x4(half);

    for (size_t k = 0; k < rows; ++k) {
        const uint8_t *from = src + k * src_pitch;
        uint8_t *to = dst + k * dst_pitch;
        /* Spread the prefetches over the row. On the last two rows
           target our current loads so the address stays in the band. */
        const uint8_t *ahead = k + 2 < rows ? from + 2 * src_pitch : from;

        for (size_t i = 0; i < whole; i += 16) {
            __m256i v;

            __builtin_prefetch(ahead + 2 * i);
            memcpy(&v, from + 2 * i, sizeof v);
            __m512i p = _mm512_cvtepi16_epi32(v);
            __m512i idx = _mm512_multishift_epi64_epi8(shifts, p);
            __m512i rgba = _mm512_or_si512(_mm512_permutexvar_epi8(idx, table), alpha);
            _mm512_storeu_si512(to + 4 * i, rgba);
        }
    }
    return whole;
}
#endif
#ifndef JBI_NO_AVX2
WIDEN_X86(8, "avx2")
#endif
#endif

/* n 15-bit pixels (2 bytes each, low byte first) from src into R, G, B, A
   bytes at dst; the two do not overlap. A is opaque (255) or, with
   opaque 0, the mask bit's 255 or 0. Each mode has a copy of its own
   (widen555_opaque, widen555_mask) with opaque a constant. */
static inline void widen555(const uint8_t *restrict src, uint8_t *restrict dst, size_t n,
                            unsigned opaque)
{
    size_t i = 0;

#ifdef WIDEN_X86
#ifndef JBI_NO_AVX512
    if (n >= 16 && __builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512bw"))
        i = __builtin_cpu_supports("avx512vbmi")
                ? widen_lookup(src, dst, n, opaque, 1, 0, 0)
                : widen16(src, dst, n, opaque);
#endif
#ifndef JBI_NO_AVX2
    if (i == 0 && n >= 8 && __builtin_cpu_supports("avx2"))
        i = widen8(src, dst, n, opaque);
#endif
#endif
#ifdef __wasm_simd128__
    /* WebAssembly SIMD (JB_WASM_SIMD): eight pixels a step in 16-bit
       lanes, where the loop below vectorises byte by byte. Each channel
       is widened as widen5 does it; R | G << 8 and B | A << 8 are then
       interleaved into the pixels' four bytes. The same bytes as the loop
       (tests/frame_widen.c). */
    {
        const v128_t m31 = wasm_i16x8_splat(31);
        const v128_t a0 = wasm_u16x8_splat((uint16_t)(opaque << 8));

        for (; i + 8 <= n; i += 8) {
            v128_t p = wasm_v128_load(src + 2 * i);
            v128_t r = wasm_v128_and(p, m31);
            v128_t g = wasm_v128_and(wasm_u16x8_shr(p, 5), m31);
            v128_t b = wasm_v128_and(wasm_u16x8_shr(p, 10), m31);
            /* bit 15 to 0xff00 (an arithmetic shift), or'ed with A's
               opaque value in the high byte */
            v128_t a = wasm_v128_or(wasm_i16x8_shl(wasm_i16x8_shr(p, 15), 8), a0);
            v128_t rg, ba;

            r = wasm_v128_or(wasm_i16x8_shl(r, 3), wasm_u16x8_shr(r, 2));
            g = wasm_v128_or(wasm_i16x8_shl(g, 3), wasm_u16x8_shr(g, 2));
            b = wasm_v128_or(wasm_i16x8_shl(b, 3), wasm_u16x8_shr(b, 2));
            rg = wasm_v128_or(r, wasm_i16x8_shl(g, 8));
            ba = wasm_v128_or(b, a);
            wasm_v128_store(dst + 4 * i, wasm_i16x8_shuffle(rg, ba, 0, 8, 1, 9, 2, 10, 3, 11));
            wasm_v128_store(dst + 4 * i + 16,
                            wasm_i16x8_shuffle(rg, ba, 4, 12, 5, 13, 6, 14, 7, 15));
        }
    }
#endif
    for (; i < n; ++i) {
        unsigned p = (unsigned)src[2 * i] | (unsigned)src[2 * i + 1] << 8;
        dst[4 * i] = widen5(p & 31);
        dst[4 * i + 1] = widen5((p >> 5) & 31);
        dst[4 * i + 2] = widen5((p >> 10) & 31);
        dst[4 * i + 3] = (uint8_t)(opaque | (p >> 15) * 255u);
    }
}

static void widen555_opaque(const uint8_t *restrict src, uint8_t *restrict dst, size_t n)
{
    widen555(src, dst, n, 255u);
}

static void widen555_mask(const uint8_t *restrict src, uint8_t *restrict dst, size_t n)
{
    widen555(src, dst, n, 0u);
}

/* Rows of a frame to widen (jbi_widen_rows), and the pixels from which they
   are shared between workers. */
typedef struct widen_job {
    const uint8_t *src;
    uint8_t *dst;
    size_t src_pitch, dst_pitch, n, rows, step;
    unsigned opaque;
} widen_job;

/* Software rasterisation already has its workers, often still spinning
   after the flush. Leave small readbacks on the caller when the backend
   would instead need a separate pool (and wake it after a GPU wait). */
static int share_rows(const jb_context *jb, size_t rows, size_t n)
{
    size_t threshold = jb->backend->pool != NULL ? 1u << 16 : 1u << 20;

    return rows >= 2 && rows <= INT_MAX && rows * n >= threshold;
}

/* Independent bands write disjoint rows, including the short last band. */
static void widen_band(void *ctx, int index)
{
    const widen_job *j = (const widen_job *)ctx;
    size_t first = (size_t)index * j->step;
    const uint8_t *src = j->src + first * j->src_pitch;
    uint8_t *dst = j->dst + first * j->dst_pitch;
    size_t rows = j->rows - first, k;

    if (rows > j->step)
        rows = j->step;
    if (j->src_pitch == 2 * j->n && j->dst_pitch == 4 * j->n) {
        /* Rows end to end: one run. */
        rows *= j->n;
        if (j->opaque)
            widen555_opaque(src, dst, rows);
        else
            widen555_mask(src, dst, rows);
        return;
    }
#if defined(WIDEN_X86) && !defined(JBI_NO_AVX512)
    if ((j->n & 15u) == 0 && __builtin_cpu_supports("avx512f") &&
        __builtin_cpu_supports("avx512bw") && __builtin_cpu_supports("avx512vbmi")) {
        (void)widen_lookup(src, dst, j->n, j->opaque, rows, j->src_pitch, j->dst_pitch);
        return;
    }
#endif
    for (k = 0; k < rows; ++k) {
        const uint8_t *from = src + k * j->src_pitch;
        uint8_t *to = dst + k * j->dst_pitch;

#ifdef WIDEN_X86
        if (k + 2 < rows)
            prefetch_row(from + 2 * j->src_pitch, j->n);
#endif
        if (j->opaque)
            widen555_opaque(from, to, j->n);
        else
            widen555_mask(from, to, j->n);
    }
}

/* backend.h's jbi_widen_fn, for a backend that widens as it reads a frame
   out (scanout_rgba): the same bytes as jbi_frame_rgba's, the rows shared
   between the context's workers (src/api/pool.c) for a large enough
   run. user: the context. */
static void widen_on(jb_context *jb, int made, const uint8_t *src, size_t src_pitch,
                     uint8_t *dst, size_t dst_pitch, size_t rows, size_t n, unsigned opaque)
{
    widen_job j;
    int workers;

    j.src = src;
    j.dst = dst;
    j.src_pitch = src_pitch;
    j.dst_pitch = dst_pitch;
    j.n = n;
    j.opaque = opaque;
    j.rows = rows;
    j.step = rows;
    if (share_rows(jb, rows, n)) {
        jbi_pool *pool = made ? jbi_api_pool_made(jb, &workers) : jbi_api_pool(jb, &workers);

        if (pool != NULL) {
            /* Roughly two bands per worker. No merge, chunk marks,
               allocation or floating-point environment to copy. */
            j.step = 1 + (rows - 1) / (2 * (size_t)workers);
            jbi_pool_for(pool, workers, 1 + (int)((rows - 1) / j.step), widen_band, &j);
            return;
        }
    }
    widen_band(&j, 0);
}

void jbi_widen_prepare(jb_context *jb, size_t rows, size_t n)
{
    int workers;

    /* Only the workers themselves can need memory. */
    if (share_rows(jb, rows, n))
        (void)jbi_api_pool(jb, &workers);
}

void jbi_widen_rows(void *user, const uint8_t *src, size_t src_pitch, uint8_t *dst,
                    size_t dst_pitch, size_t rows, size_t n, unsigned opaque)
{
    widen_on((jb_context *)user, 0, src, src_pitch, dst, dst_pitch, rows, n, opaque);
}

void jbi_widen_rows_made(void *user, const uint8_t *src, size_t src_pitch, uint8_t *dst,
                         size_t dst_pitch, size_t rows, size_t n, unsigned opaque)
{
    widen_on((jb_context *)user, 1, src, src_pitch, dst, dst_pitch, rows, n, opaque);
}

void jbi_frame_rgba(uint8_t *f, size_t n, int format, int enabled, int mode)
{
    unsigned opaque = mode == JB_FRAME_ALPHA_MASK ? 0u : 255u;
    size_t i;

    if (!enabled) {
        /* Black; A 0 in the mask mode, where nothing is shown. */
        for (i = 0; i < n; ++i) {
            f[4 * i] = f[4 * i + 1] = f[4 * i + 2] = 0;
            f[4 * i + 3] = (uint8_t)opaque;
        }
    } else if (format == JBI_SCANOUT_RGB24) {
        /* No mask bit: opaque in every mode. From the last pixel back, so
           no byte is written before it is read. */
        for (i = n; i-- > 0;) {
            uint8_t r = f[3 * i], g = f[3 * i + 1], b = f[3 * i + 2];
            f[4 * i] = r;
            f[4 * i + 1] = g;
            f[4 * i + 2] = b;
            f[4 * i + 3] = 255;
        }
    } else {
        /* From the back in halves: pixels lo..hi-1 with lo = ceil(hi / 2)
           read bytes 2 lo..2 hi and write 4 lo..4 hi, which do not
           overlap, so each half is one loop over separate buffers that
           the compiler can vectorise. The last few go one by one. */
        size_t hi = n;

        while (hi > 16) {
            size_t lo = (hi + 1) / 2;
            if (opaque)
                widen555_opaque(f + 2 * lo, f + 4 * lo, hi - lo);
            else
                widen555_mask(f + 2 * lo, f + 4 * lo, hi - lo);
            hi = lo;
        }
        for (i = hi; i-- > 0;) {
            unsigned p = (unsigned)f[2 * i] | (unsigned)f[2 * i + 1] << 8;
            f[4 * i] = widen5(p & 31);
            f[4 * i + 1] = widen5((p >> 5) & 31);
            f[4 * i + 2] = widen5((p >> 10) & 31);
            f[4 * i + 3] = (uint8_t)(opaque | (p >> 15) * 255u);
        }
    }
}

uint8_t *jbi_frame_room(jb_context *jb, const char *fn, uint8_t **buf, size_t *bytes)
{
    enum { PAD = 63 };
    struct jbi_api *a = jb->api;
    size_t need, reserved;
    int scale = jbi_scale(jb);

    need = (size_t)a->disp_w * scale * (size_t)a->disp_h * scale * 4;
    /* The frame's reserved size at this scale too (frame.c: both widths
       when widescreen is reserved), checked on every call, so that a
       change of scale since the buffer was made is caught here and not at
       a later widescreen switch. */
    reserved = (size_t)a->res_w * scale * (size_t)a->res_h * scale * 4;
    if (need > *bytes || reserved > *bytes) {
        /* The old buffer is given up only once there is a bigger one, so a
           failure here leaves every smaller frame still available. It is
           made large enough for the frame's reserved size too (frame.c:
           both widths when widescreen is reserved), so that switching
           widescreen does not allocate again. */
        size_t size = need > reserved ? need : reserved;
        /* Align the output for full cache-line stores when widening.
           Even the largest 8192 by 4096 frame leaves room for padding
           in a 32-bit size_t. Keep the allocator's pointer in *buf. */
        uint8_t *bigger = jbi_calloc(&jb->alloc, size + PAD, 1);

        if (bigger == NULL) {
            jbi_api_fail(jb, JB_ERROR_OUT_OF_MEMORY, "%s: no memory for a %d x %d frame", fn,
                         a->disp_w * scale, a->disp_h * scale);
            return NULL;
        }
        jbi_free(&jb->alloc, *buf);
        *buf = bigger;
        *bytes = size;
    }
    return *buf + ((0u - (uintptr_t)*buf) & PAD);
}

const uint8_t *jbi_frame_into(jb_context *jb, const char *fn, uint8_t **buf, size_t *bytes,
                              int *width, int *height)
{
    struct jbi_api *a = jb->api;
    int fw = 0, fh = 0, stride = 0, format;
    unsigned opaque = a->frame_alpha == JB_FRAME_ALPHA_MASK ? 0u : 255u;
    uint8_t *f;

    if (width != NULL)
        *width = 0;
    if (height != NULL)
        *height = 0;
    f = jbi_frame_room(jb, fn, buf, bytes);
    if (f == NULL)
        return NULL;
    /* The synchronous frame alone may borrow a backend view. Keep our
       own buffer ready even then: a wait can fail while the device may
       still be writing that view. A pending frame always owns its bytes. */
    if (buf == &a->frame && a->frame_view != NULL && !a->display_off && !a->rgb24) {
        const uint8_t *view = a->frame_view(jb->backend, a->disp_x, a->disp_y, a->disp_w,
                                            a->disp_h, opaque);

        if (view != NULL) {
            if (width != NULL)
                *width = a->disp_w * jbi_scale(jb);
            if (height != NULL)
                *height = a->disp_h * jbi_scale(jb);
            return view;
        }
    }
    /* The backend writes 2 (15-bit) or 3 (24-bit) bytes a pixel into the
       start of the buffer (backend.h, scanout), widened here in place
       (jbi_frame_rgba), with A by the frame alpha mode; or, shown and
       15-bit, widens them itself as it reads them out where it can
       (scanout_rgba: no copy of the 15-bit frame first). */
    if (a->display_off ||
        !jbi_scanout_rgba(jb, a->disp_x, a->disp_y, a->disp_w, a->disp_h, a->rgb24,
                          jbi_widen_rows, jb, opaque, f, &fw, &fh)) {
        format = jbi_scanout(jb, a->disp_x, a->disp_y, a->disp_w, a->disp_h, a->rgb24,
                             !a->display_off, f, &fw, &fh, &stride);
        jbi_frame_rgba(f, (size_t)fw * (size_t)fh, format, !a->display_off, a->frame_alpha);
        (void)stride; /* fw x 2 or x 3: the rows are not padded */
    }
    if (width != NULL)
        *width = fw;
    if (height != NULL)
        *height = fh;
    return f;
}

const uint8_t *jbi_frame_pixels(jb_context *jb, const char *fn, int *width, int *height)
{
    struct jbi_api *a = jb->api;

    return jbi_frame_into(jb, fn, &a->frame, &a->frame_bytes, width, height);
}

const uint8_t *JB_CALL jb_frame(jb_context *jb, int *width, int *height)
{
    if (jb == NULL) {
        if (width != NULL)
            *width = 0;
        if (height != NULL)
            *height = 0;
        return NULL;
    }
    return jbi_frame_pixels(jb, "jb_frame", width, height);
}

/* Read by the next jb_frame alone: no pixel, buffer or backend state
   changes, so a switch between frames never allocates. */
jb_result JB_CALL jb_set_frame_alpha(jb_context *jb, int mode)
{
    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    if (mode != JB_FRAME_ALPHA_OPAQUE && mode != JB_FRAME_ALPHA_MASK)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT,
                            "jb_set_frame_alpha: mode %d is neither JB_FRAME_ALPHA_OPAQUE (0) "
                            "nor JB_FRAME_ALPHA_MASK (1)",
                            mode);
    jb->api->frame_alpha = mode;
    return JB_OK;
}

/* ------------------------------------------------------------------------ */
/* Depth export (include/jitterbug.h, jb_set_depth_export, jb_frame_depth) */

/* The depth window: the VRAM columns the frame's buffers cover, all 512
   rows (core/layout.h). */
static int depth_window(const struct jbi_api *a)
{
    int i, w = 0;

    for (i = 0; i < a->nbuffers; ++i)
        if (a->buffer[i].x + a->buffer[i].w > w)
            w = a->buffer[i].x + a->buffer[i].w;
    return w < 1 ? 1 : w > JBI_VRAM_W ? JBI_VRAM_W : w;
}

/* Why the depth plane could not be made or dropped (status, a
   jbi_create_status), as a failure of fn's; what stays is said by what. */
static jb_result plane_fail(jb_context *jb, const char *fn, int status, int on, const char *what)
{
    if (status == JBI_CREATE_UNSUPPORTED && on)
        return jbi_api_fail(jb, JB_ERROR_UNSUPPORTED,
                            "%s: the device cannot hold the depth plane at %dx (the log says "
                            "why); %s",
                            fn, jbi_scale(jb), what);
    if (status == JBI_CREATE_UNSUPPORTED)
        return jbi_api_fail(jb, JB_ERROR_UNSUPPORTED,
                            "%s: the device refused the buffer without the depth plane (the log "
                            "says why); %s",
                            fn, what);
    if (on)
        return jbi_api_fail(jb, JB_ERROR_OUT_OF_MEMORY,
                            "%s: no memory for the depth plane at %dx; %s", fn, jbi_scale(jb),
                            what);
    return jbi_api_fail(jb, JB_ERROR_OUT_OF_MEMORY,
                        "%s: no memory for the buffer without the depth plane; %s", fn, what);
}

jb_result JB_CALL jb_set_depth_export(jb_context *jb, int on)
{
    struct jbi_api *a;
    int status;

    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    a = jb->api;
    on = on != 0;
    if (jbi_context_backend(jb)->lost)
        return jbi_api_fail(jb, JB_ERROR_DEVICE_LOST,
                            "jb_set_depth_export: the backend's device failed");
    if (on == a->depth_export)
        return JB_OK;
    /* With debug IDs on the plane is theirs: the setting alone changes,
       and holds once they are off (jbi_set_debug_plane). */
    status = a->debug_ids ? JBI_CREATE_OK : jbi_set_depth(jb, on ? depth_window(a) : 0);
    if (status == JBI_CREATE_OK) {
        a->depth_export = on;
        if (!on) {
            jbi_free(&jb->alloc, a->zframe);
            a->zframe = NULL;
            a->zframe_bytes = 0;
        }
        jbi_api_apply_options(jb);
    }
    /* A device that failed while changing (the plane's buffer made, and
       the wait for its fill failed) is that failure, whatever the backend
       says of the plane (jb_set_scale). */
    if (jbi_context_backend(jb)->lost)
        return jbi_api_fail(jb, JB_ERROR_DEVICE_LOST,
                            "jb_set_depth_export: the backend's device failed; depth export "
                            "is %s",
                            a->depth_export ? "on" : "off");
    /* Otherwise a failure leaves it as it was: off when turning it on, on
       when turning it off (on Vulkan, the palette pool's buffer made
       again without the plane: src/vk/vk.c, "Depth"). */
    if (status != JBI_CREATE_OK)
        return plane_fail(jb, "jb_set_depth_export", status, on,
                          on ? "depth export stays off" : "depth export stays on");
    return JB_OK;
}

jb_result jbi_set_debug_plane(jb_context *jb, int on, int *made)
{
    struct jbi_api *a = jb->api;
    int status;

    *made = 0;
    if (jbi_context_backend(jb)->lost)
        return jbi_api_fail(jb, JB_ERROR_DEVICE_LOST,
                            "jb_set_debug_ids: the backend's device failed");
    /* Depth export's plane made again either way (every pixel +INFINITY:
       no depth read as an ID, no ID as a depth); else made or dropped. */
    status = a->depth_export ? jbi_reset_depth(jb) : jbi_set_depth(jb, on ? depth_window(a) : 0);
    *made = status == JBI_CREATE_OK;
    /* A device that failed during the change is that failure, the switch
       made or not as the plane was (the caller makes it when *made). */
    if (jbi_context_backend(jb)->lost)
        return jbi_api_fail(jb, JB_ERROR_DEVICE_LOST,
                            "jb_set_debug_ids: the backend's device failed; debug IDs are %s",
                            *made == on ? "on" : "off");
    if (status != JBI_CREATE_OK)
        return plane_fail(jb, "jb_set_debug_ids", status, on || a->depth_export,
                          on ? "debug IDs stay off" : "debug IDs stay on");
    return JB_OK;
}

int jbi_plane_room(jb_context *jb, const char *fn, const char *what, void **buf, size_t *bytes)
{
    struct jbi_api *a = jb->api;
    size_t need, reserved;
    int scale = jbi_scale(jb), w, h, rgb24;

    /* The display area as jb_frame shows it (its default and limits). */
    jbi_display_area(a->disp_w, a->disp_h, a->rgb24, &w, &h, &rgb24);
    need = (size_t)w * scale * (size_t)h * scale * 4;
    reserved = (size_t)a->res_w * scale * (size_t)a->res_h * scale * 4;
    if (need > *bytes || reserved > *bytes) {
        size_t size = need > reserved ? need : reserved;
        void *bigger = jbi_calloc(&jb->alloc, size, 1);

        if (bigger == NULL) {
            jbi_api_fail(jb, JB_ERROR_OUT_OF_MEMORY, "%s: no memory for a %d x %d %s frame", fn,
                         w * scale, h * scale, what);
            return 0;
        }
        jbi_free(&jb->alloc, *buf);
        *buf = bigger;
        *bytes = size;
    }
    return 1;
}

size_t jbi_plane_frame(jb_context *jb, const char *fn, const char *what, void **buf,
                       size_t *bytes, int *wout, int *hout)
{
    struct jbi_api *a = jb->api;
    size_t n, i;
    int scale = jbi_scale(jb), w, h, rgb24;
    uint32_t fillv = 0;

    if (!jbi_plane_room(jb, fn, what, buf, bytes))
        return 0;
    jbi_display_area(a->disp_w, a->disp_h, a->rgb24, &w, &h, &rgb24);
    n = (size_t)w * scale * (size_t)h * scale;
    /* What is drawn finished first, whatever is shown, so that a device
       that fails on it is seen below (a depth scanout finishes it too). */
    jbi_flush(jb);
    /* Nothing shown (a disabled display, a failed device): +INFINITY; a
       24-bit picture, as its A is 255: in front. Else the plane. */
    if (a->display_off || jbi_context_backend(jb)->lost)
        fillv = 0x7f800000u;
    else if (rgb24)
        fillv = 0;
    else
        fillv = 1;
    if (fillv == 1) {
        jbi_depth_scanout(jb, a->disp_x, a->disp_y, w, h, (uint32_t *)*buf);
    } else {
        uint32_t *z = (uint32_t *)*buf;

        for (i = 0; i < n; ++i)
            z[i] = fillv;
    }
    *wout = w * scale;
    *hout = h * scale;
    return n;
}

void jbi_depth_floats(void *buf, size_t n)
{
    float *z = (float *)buf;
    size_t i;

    /* The bits stored as floats, so that the buffer's values are floats
       (C's effective type rules), not integers read as floats. */
    for (i = 0; i < n; ++i) {
        uint32_t bits;
        float f;

        memcpy(&bits, &z[i], sizeof bits);
        memcpy(&f, &bits, sizeof f);
        z[i] = f;
    }
}

const float *JB_CALL jb_frame_depth(jb_context *jb, int *width, int *height)
{
    struct jbi_api *a;
    void *buf;
    size_t n;
    int w, h;

    if (width != NULL)
        *width = 0;
    if (height != NULL)
        *height = 0;
    if (jb == NULL)
        return NULL;
    a = jb->api;
    if (!a->depth_export || a->debug_ids)
        return NULL;
    buf = a->zframe;
    n = jbi_plane_frame(jb, "jb_frame_depth", "depth", &buf, &a->zframe_bytes, &w, &h);
    a->zframe = (float *)buf;
    if (n == 0)
        return NULL;
    jbi_depth_floats(a->zframe, n);
    if (width != NULL)
        *width = w;
    if (height != NULL)
        *height = h;
    return a->zframe;
}

const uint32_t *JB_CALL jb_frame_ids(jb_context *jb, int *width, int *height)
{
    struct jbi_api *a;
    void *buf;
    size_t n;
    int w, h;

    if (width != NULL)
        *width = 0;
    if (height != NULL)
        *height = 0;
    if (jb == NULL)
        return NULL;
    a = jb->api;
    if (!a->debug_ids)
        return NULL;
    buf = a->idframe;
    n = jbi_plane_frame(jb, "jb_frame_ids", "ID", &buf, &a->idframe_bytes, &w, &h);
    a->idframe = (uint32_t *)buf;
    if (n == 0)
        return NULL;
    jbi_debug_ids(jb, a->idframe, w, h);
    if (width != NULL)
        *width = w;
    if (height != NULL)
        *height = h;
    return a->idframe;
}
