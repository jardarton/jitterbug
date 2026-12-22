/*
 * PNG files (png.h says what the encoder writes): jb_png_write, any RGBA
 * image, and jb_frame_save_png, jb_frame's (include/jitterbug.h, Output).
 */
#include <stdio.h>
#include <string.h>

#include "api/api.h"
#include "api/png.h"

enum {
    WINDOW = 32768,  /* deflate's farthest match */
    MIN_MATCH = 3,
    MAX_MATCH = 258,
    HASH_BITS = 15,
    HASH_SIZE = 1 << HASH_BITS,
    IDAT_MAX = 65536 /* bytes of image data a chunk */
};

/* Deflate's length and distance codes (RFC 1951, 3.2.5): the first value
   of each and its extra bits. */
static const uint16_t len_base[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                      31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t len_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                      2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t dist_base[30] = {1,    2,    3,    4,    5,    7,     9,     13,    17,  25,
                                       33,   49,   65,   97,   129,  193,   257,   385,   513, 769,
                                       1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t dist_extra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                       6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

struct jbi_png {
    int width; /* the widest image it takes */
    /* Tables: CRC-32's, and the fixed literal/length codes (RFC 1951,
       3.2.6) bit-reversed, as they are sent least significant bit first. */
    uint32_t crc_table[256];
    uint16_t lit_code[288];
    uint8_t lit_bits[288];
    /* Output: the sink, a failure of it, the IDAT being filled, the bits
       not yet a whole byte, and Adler-32 so far. */
    jbi_png_sink sink;
    void *user;
    int failed;
    uint8_t idat[IDAT_MAX];
    size_t idat_n;
    uint32_t bitbuf;
    int nbits;
    uint32_t adler_a, adler_b;
    /* The stream compressed (a filter byte and a row's bytes, row after
       row): win holds len bytes from stream position base, the 32768
       before pos at least; pos is where compression is. head: for each
       hash of three bytes, the last position with it, plus 1 (0: none). */
    uint8_t *win;
    size_t cap, len;
    int64_t base, pos;
    int64_t head[HASH_SIZE];
};

struct jbi_png *jbi_png_new(const jbi_allocator *al, int width)
{
    struct jbi_png *p;
    uint32_t k;
    int s, i;

    if (width < 1 || width > JBI_PNG_MAX)
        return NULL;
    p = (struct jbi_png *)jbi_calloc(al, 1, sizeof *p);
    if (p == NULL)
        return NULL;
    p->width = width;
    /* The window and what is not compressed yet (MAX_MATCH), the window
       again so that it moves once in a while rather than at every row,
       and a row. */
    p->cap = 2 * (size_t)WINDOW + MAX_MATCH + 1 + (size_t)width * 4;
    p->win = (uint8_t *)jbi_calloc(al, p->cap, 1);
    if (p->win == NULL) {
        jbi_free(al, p);
        return NULL;
    }
    for (k = 0; k < 256; ++k) {
        uint32_t c = k;

        for (i = 0; i < 8; ++i)
            c = c & 1u ? 0xedb88320u ^ (c >> 1) : c >> 1;
        p->crc_table[k] = c;
    }
    for (s = 0; s < 288; ++s) {
        uint32_t code = s < 144 ? 0x30u + (uint32_t)s
                        : s < 256 ? 0x190u + (uint32_t)(s - 144)
                        : s < 280 ? (uint32_t)(s - 256)
                                  : 0xc0u + (uint32_t)(s - 280);
        int n = s < 144 ? 8 : s < 256 ? 9 : s < 280 ? 7 : 8;
        uint32_t r = 0;

        for (i = 0; i < n; ++i)
            r = r << 1 | (code >> i & 1u);
        p->lit_code[s] = (uint16_t)r;
        p->lit_bits[s] = (uint8_t)n;
    }
    return p;
}

void jbi_png_free(const jbi_allocator *al, struct jbi_png *p)
{
    if (p == NULL)
        return;
    jbi_free(al, p->win);
    jbi_free(al, p);
}

/* ------------------------------------------------------------------------ */
/* Bytes, chunks and bits */

static void emit(struct jbi_png *p, const void *data, size_t n)
{
    if (!p->failed && n > 0 && !p->sink(p->user, data, n))
        p->failed = 1;
}

static uint32_t crc(const struct jbi_png *p, uint32_t c, const uint8_t *d, size_t n)
{
    while (n-- > 0)
        c = p->crc_table[(c ^ *d++) & 0xffu] ^ (c >> 8);
    return c;
}

static void be32(uint8_t *o, uint32_t v)
{
    o[0] = (uint8_t)(v >> 24);
    o[1] = (uint8_t)(v >> 16);
    o[2] = (uint8_t)(v >> 8);
    o[3] = (uint8_t)v;
}

static void chunk(struct jbi_png *p, const char *type, const uint8_t *data, size_t n)
{
    uint8_t head[8], tail[4];
    uint32_t c;

    be32(head, (uint32_t)n);
    memcpy(head + 4, type, 4);
    c = crc(p, 0xffffffffu, head + 4, 4);
    c = crc(p, c, data, n);
    be32(tail, c ^ 0xffffffffu);
    emit(p, head, 8);
    emit(p, data, n);
    emit(p, tail, 4);
}

static void put_byte(struct jbi_png *p, uint8_t b)
{
    p->idat[p->idat_n++] = b;
    if (p->idat_n == IDAT_MAX) {
        chunk(p, "IDAT", p->idat, p->idat_n);
        p->idat_n = 0;
    }
}

/* The n low bits of v (n <= 16), least significant first. */
static void put_bits(struct jbi_png *p, uint32_t v, int n)
{
    p->bitbuf |= v << p->nbits;
    p->nbits += n;
    while (p->nbits >= 8) {
        put_byte(p, (uint8_t)(p->bitbuf & 0xffu));
        p->bitbuf >>= 8;
        p->nbits -= 8;
    }
}

static void put_symbol(struct jbi_png *p, int s)
{
    put_bits(p, p->lit_code[s], p->lit_bits[s]);
}

/* A match: its length code and extra bits, then its distance's (the five
   bits of a fixed distance code, reversed). */
static void put_match(struct jbi_png *p, int len, int dist)
{
    int i = 28, j = 29;
    uint32_t r = 0;
    int b;

    while (len_base[i] > len)
        --i;
    put_symbol(p, 257 + i);
    if (len_extra[i] != 0)
        put_bits(p, (uint32_t)(len - len_base[i]), len_extra[i]);
    while (dist_base[j] > dist)
        --j;
    for (b = 0; b < 5; ++b)
        r = r << 1 | ((uint32_t)j >> b & 1u);
    put_bits(p, r, 5);
    if (dist_extra[j] != 0)
        put_bits(p, (uint32_t)(dist - dist_base[j]), dist_extra[j]);
}

static void adler(struct jbi_png *p, const uint8_t *d, size_t n)
{
    uint32_t a = p->adler_a, b = p->adler_b;

    while (n > 0) {
        size_t k = n < 5552 ? n : 5552; /* the most before b can overflow */

        n -= k;
        while (k-- > 0) {
            a += *d++;
            b += a;
        }
        a %= 65521u;
        b %= 65521u;
    }
    p->adler_a = a;
    p->adler_b = b;
}

/* ------------------------------------------------------------------------ */
/* Compression */

static uint32_t hash3(const uint8_t *q)
{
    uint32_t v = (uint32_t)q[0] | (uint32_t)q[1] << 8 | (uint32_t)q[2] << 16;

    return (v * 2654435761u) >> (32 - HASH_BITS);
}

/* The stream from pos up to until, as literals and matches; matches may
   reach to the end of what win holds. Candidates: bpp back (a pixel), row
   back (a row's stream bytes), and the hash table's. */
static void compress(struct jbi_png *p, int64_t until, int64_t bpp, int64_t row)
{
    int64_t end = p->base + (int64_t)p->len;

    while (p->pos < until) {
        int64_t cand[3], pos = p->pos;
        const uint8_t *at = p->win + (size_t)(pos - p->base);
        int most = end - pos > MAX_MATCH ? MAX_MATCH : (int)(end - pos);
        int best = 0, k, step;
        int64_t best_d = 0;

        if (most >= MIN_MATCH) {
            cand[0] = pos - bpp;
            cand[1] = pos - row;
            cand[2] = p->head[hash3(at)] - 1;
            for (k = 0; k < 3; ++k) {
                int64_t d = pos - cand[k];
                const uint8_t *from;
                int n = 0;

                if (cand[k] < p->base || d < 1 || d > WINDOW)
                    continue;
                from = at - d;
                while (n < most && from[n] == at[n])
                    ++n;
                if (n > best || (n == best && d < best_d)) {
                    best = n;
                    best_d = d;
                }
            }
        }
        if (best >= MIN_MATCH) {
            put_match(p, best, (int)best_d);
            step = best;
        } else {
            put_symbol(p, at[0]);
            step = 1;
        }
        /* Every position passed over into the table, where it has three
           bytes. */
        for (k = 0; k < step; ++k)
            if (pos + k + 2 < end)
                p->head[hash3(at + k)] = pos + k + 1;
        p->pos = pos + step;
    }
}

/* Row y's stream bytes (filter 0, then R G B or R G B A a pixel) onto the
   end of win, the window moved first if they do not fit. */
static void add_row(struct jbi_png *p, const uint8_t *rgba, int width, int alpha)
{
    size_t stride = 1 + (size_t)width * (alpha ? 4u : 3u);
    uint8_t *o;
    int x;

    if (p->len + stride > p->cap) {
        int64_t keep = p->pos - WINDOW > p->base ? p->pos - WINDOW : p->base;
        size_t drop = (size_t)(keep - p->base);

        memmove(p->win, p->win + drop, p->len - drop);
        p->len -= drop;
        p->base = keep;
    }
    o = p->win + p->len;
    o[0] = 0;
    if (alpha) {
        memcpy(o + 1, rgba, (size_t)width * 4);
    } else {
        for (x = 0; x < width; ++x) {
            o[1 + 3 * x] = rgba[4 * x];
            o[2 + 3 * x] = rgba[4 * x + 1];
            o[3 + 3 * x] = rgba[4 * x + 2];
        }
    }
    adler(p, o, stride);
    p->len += stride;
}

/* Whether width x height pixels of 4 bytes are addressable (a 32-bit
   size_t, as on wasm32, holds fewer than 65535 x 65535 x 4 bytes). */
static int size_fits(int width, int height)
{
    return (size_t)width <= (size_t)-1 / 4 / (size_t)height;
}

int jbi_png_encode(struct jbi_png *p, const uint8_t *rgba, int width, int height, int alpha,
                   jbi_png_sink sink, void *user)
{
    static const uint8_t signature[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    uint8_t ihdr[13], sum[4];
    int64_t bpp = alpha ? 4 : 3, row = 1 + (int64_t)width * bpp;
    int y, k;

    if (width < 1 || width > p->width || height < 1 || height > JBI_PNG_MAX ||
        !size_fits(width, height))
        return 0;
    p->sink = sink;
    p->user = user;
    p->failed = 0;
    p->idat_n = 0;
    p->bitbuf = 0;
    p->nbits = 0;
    p->adler_a = 1;
    p->adler_b = 0;
    p->len = 0;
    p->base = p->pos = 0;
    memset(p->head, 0, sizeof p->head);

    emit(p, signature, sizeof signature);
    be32(ihdr, (uint32_t)width);
    be32(ihdr + 4, (uint32_t)height);
    ihdr[8] = 8;              /* bits a channel */
    ihdr[9] = alpha ? 6 : 2;  /* RGBA, RGB */
    ihdr[10] = ihdr[11] = ihdr[12] = 0; /* deflate, filters of method 0, no interlace */
    chunk(p, "IHDR", ihdr, sizeof ihdr);
    /* zlib: deflate with a 32 KB window, no dictionary, (78h 01h) % 31 = 0;
       one final block of fixed codes (BFINAL 1, BTYPE 01). */
    put_byte(p, 0x78);
    put_byte(p, 0x01);
    put_bits(p, 1, 1);
    put_bits(p, 1, 2);
    for (y = 0; y < height && !p->failed; ++y) {
        add_row(p, rgba + (size_t)y * (size_t)width * 4, width, alpha);
        /* what can no longer gain from more bytes after it */
        compress(p, p->base + (int64_t)p->len - (y + 1 < height ? MAX_MATCH : 0), bpp, row);
    }
    put_symbol(p, 256); /* the block's end */
    if (p->nbits > 0)
        put_bits(p, 0, 8 - p->nbits);
    be32(sum, p->adler_b << 16 | p->adler_a);
    for (k = 0; k < 4; ++k)
        put_byte(p, sum[k]);
    if (p->idat_n > 0)
        chunk(p, "IDAT", p->idat, p->idat_n);
    chunk(p, "IEND", NULL, 0);
    return !p->failed;
}

/* ------------------------------------------------------------------------ */
/* Files */

static int file_sink(void *user, const void *data, size_t n)
{
    return fwrite(data, 1, n, (FILE *)user) == n;
}

enum { SAVED, NO_MEMORY, NOT_OPENED, NOT_WRITTEN, NOT_CLOSED };

/* The PNG at path, its encoder's memory from al: SAVED, or which step
   failed. Without memory no file is made. */
static int save(const jbi_allocator *al, const char *path, const uint8_t *rgba, int width,
                int height, int alpha)
{
    struct jbi_png *p = jbi_png_new(al, width);
    FILE *f;
    int written, closed;

    if (p == NULL)
        return NO_MEMORY;
    f = fopen(path, "wb");
    if (f == NULL) {
        jbi_png_free(al, p);
        return NOT_OPENED;
    }
    written = jbi_png_encode(p, rgba, width, height, alpha, file_sink, f);
    jbi_png_free(al, p);
    /* What the C library still holds is written by fflush and fclose,
       either of which can fail then (a full disk). */
    written = written && fflush(f) == 0 && !ferror(f);
    closed = fclose(f) == 0;
    return !written ? NOT_WRITTEN : !closed ? NOT_CLOSED : SAVED;
}

jb_result JB_CALL jb_png_write(const char *path, const uint8_t *rgba, int width, int height,
                               int alpha)
{
    if (path == NULL || rgba == NULL || width < 1 || width > JBI_PNG_MAX || height < 1 ||
        height > JBI_PNG_MAX || !size_fits(width, height))
        return JB_ERROR_INVALID_ARGUMENT;
    switch (save(NULL, path, rgba, width, height, alpha != 0)) {
    case SAVED:
        return JB_OK;
    case NO_MEMORY:
        return JB_ERROR_OUT_OF_MEMORY;
    default:
        return JB_ERROR_INVALID_ARGUMENT;
    }
}

jb_result JB_CALL jb_frame_save_png(jb_context *jb, const char *path)
{
    static const char fn[] = "jb_frame_save_png";
    const uint8_t *f;
    int w = 0, h = 0;

    if (jb == NULL)
        return JB_ERROR_INVALID_ARGUMENT;
    if (path == NULL)
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "%s: path is NULL", fn);
    f = jbi_frame_pixels(jb, fn, &w, &h);
    if (f == NULL)
        return JB_ERROR_OUT_OF_MEMORY; /* said why, in this call's name */
    switch (save(&jb->alloc, path, f, w, h, jb->api->frame_alpha == JB_FRAME_ALPHA_MASK)) {
    case SAVED:
        return JB_OK;
    case NO_MEMORY:
        return jbi_api_fail(jb, JB_ERROR_OUT_OF_MEMORY, "%s: no memory to encode a %d x %d frame",
                            fn, w, h);
    case NOT_OPENED:
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "%s: cannot open \"%s\" for writing",
                            fn, path);
    case NOT_WRITTEN:
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "%s: cannot write \"%s\"", fn, path);
    default:
        return jbi_api_fail(jb, JB_ERROR_INVALID_ARGUMENT, "%s: cannot close \"%s\"", fn, path);
    }
}
