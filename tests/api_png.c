/*
 * api_png: PNG files (jb_frame_save_png, jb_png_write) through
 * <jitterbug.h>, read back with the vendored stb_image (third_party/stb),
 * on the backend jb_create gives: registered as it is (the software
 * backend) and with jb_create forced onto Vulkan (vk_force.c). Files go
 * to the working directory (api_png_*.png) and are removed.
 *
 *   round trip   images of many sizes and contents through jb_png_write,
 *                RGB and RGBA, decoded to the same pixels: one pixel,
 *                odd sizes, noise, flat colour, rows wider than deflate's
 *                window, more rows than one IDAT holds
 *   frame        jb_frame_save_png decodes to jb_frame's pixels, RGB in
 *                the opaque mode and RGBA in the mask mode (IHDR's colour
 *                type), at 1x and 3x and 1 and 4 threads
 *   bytes        the same pixels make the same bytes: twice over, from
 *                both calls, and a synthetic image and a 2D frame whose
 *                files' hashes are stored here, so a platform, compiler or
 *                backend that wrote other bytes fails (the frame's is a
 *                drawing's too: a deliberate change of those pixels
 *                changes it)
 *   size         a flat frame, and a drawn one, far smaller than raw
 *   errors       NULL arguments, sizes out of range, a path that cannot be
 *                opened, /dev/full (Linux), no memory: each with its
 *                result and detail, latched
 */
#include "api_test.h"

#include "stb_image.h"

/* ------------------------------------------------------------------------ */
/* Files */

static unsigned char *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    unsigned char *b;
    long n;

    *size = 0;
    if (f == NULL)
        return NULL;
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    b = (unsigned char *)must_alloc((size_t)n + 1);
    if (fread(b, 1, (size_t)n, f) != (size_t)n) {
        fclose(f);
        free(b);
        return NULL;
    }
    fclose(f);
    *size = (size_t)n;
    return b;
}

static uint64_t fnv(const unsigned char *b, size_t n)
{
    uint64_t h = 0xcbf29ce484222325ull;
    size_t i;

    for (i = 0; i < n; ++i)
        h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

static int file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");

    if (f == NULL)
        return 0;
    fclose(f);
    return 1;
}

/* CRC-32 bit by bit, apart from the library's table. */
static uint32_t crc32_of(const unsigned char *b, size_t n)
{
    uint32_t c = 0xffffffffu;
    size_t i;
    int k;

    for (i = 0; i < n; ++i) {
        c ^= b[i];
        for (k = 0; k < 8; ++k)
            c = c & 1u ? 0xedb88320u ^ (c >> 1) : c >> 1;
    }
    return c ^ 0xffffffffu;
}

static uint32_t be32(const unsigned char *b)
{
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

/* The container, which stb_image does not check: the signature, chunks
   IHDR, IDAT..., IEND in that order and nothing else, each chunk's
   CRC-32, the zlib header, and the Adler-32 at the stream's end against
   the stream the pixels make (each row filter 0, then its bytes). */
static void check_container(const char *what, const unsigned char *f, size_t n,
                            const uint8_t *rgba, int w, int h, int alpha)
{
    static const unsigned char sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    size_t at = 8, idat = 0, last_idat_end = 0;
    int chunks = 0, ok = n >= 8 && memcmp(f, sig, 8) == 0, iend = 0;
    uint32_t a = 1, b = 0, want;
    int x, y, k, c = alpha ? 4 : 3;

    while (ok && at + 12 <= n && !iend) {
        uint32_t len = be32(f + at);
        const unsigned char *type = f + at + 4;

        if (at + 12 + len > n) {
            ok = 0;
            break;
        }
        ok = ok && crc32_of(type, (size_t)len + 4) == be32(f + at + 8 + len);
        if (chunks == 0)
            ok = ok && memcmp(type, "IHDR", 4) == 0 && len == 13;
        else if (memcmp(type, "IDAT", 4) == 0) {
            ok = ok && (idat == 0 || last_idat_end == at); /* consecutive */
            if (idat == 0)
                ok = ok && len >= 2 && type[4] == 0x78 && type[5] == 0x01;
            idat += len;
            last_idat_end = at + 12 + len;
        } else if (memcmp(type, "IEND", 4) == 0)
            iend = 1, ok = ok && len == 0 && idat > 0;
        else
            ok = 0;
        ++chunks;
        at += 12 + len;
    }
    ok = ok && iend && at == n && last_idat_end >= 16;
    if (!check(what, ok, 1)) {
        printf("  (%s: the container)\n", what);
        return;
    }
    /* Adler-32 of the stream, against the last 4 bytes of the last IDAT. */
    for (y = 0; y < h; ++y) {
        b = (b + a) % 65521u; /* the filter byte, 0 */
        for (x = 0; x < w; ++x)
            for (k = 0; k < c; ++k) {
                a = (a + rgba[((size_t)y * (size_t)w + (size_t)x) * 4 + (size_t)k]) % 65521u;
                b = (b + a) % 65521u;
            }
    }
    want = be32(f + last_idat_end - 8);
    if (!check(what, (long long)want, (long long)(b << 16 | a)))
        printf("  (%s: Adler-32)\n", what);
}

/* The PNG at path decoded and compared with rgba (w x h, 4 bytes a pixel;
   A compared when alpha, else it must decode as 3 channels), its
   container checked; the file's size in *size and hash in *hash (either
   may be NULL). */
static int same_pixels(const char *what, const char *path, const uint8_t *rgba, int w, int h,
                       int alpha, size_t *size, uint64_t *hash)
{
    size_t n = 0, i, bad = 0;
    unsigned char *file = read_file(path, &n);
    unsigned char *px;
    int dw = 0, dh = 0, ch = 0, c = alpha ? 4 : 3;

    if (!check(what, file != NULL, 1))
        return 0;
    if (size != NULL)
        *size = n;
    if (hash != NULL)
        *hash = fnv(file, n);
    check(what, n > 26 && file[25] == (alpha ? 6 : 2), 1); /* IHDR's colour type */
    check_container(what, file, n, rgba, w, h, alpha);
    px = stbi_load_from_memory(file, (int)n, &dw, &dh, &ch, c);
    free(file);
    if (!check(what, px != NULL, 1)) {
        printf("  (%s: stb_image: %s)\n", what, stbi_failure_reason());
        return 0;
    }
    check(what, dw == w && dh == h && ch == c, 1);
    for (i = 0; dw == w && dh == h && i < (size_t)w * (size_t)h; ++i) {
        int k;

        for (k = 0; k < c; ++k)
            bad += px[i * (size_t)c + (size_t)k] != rgba[i * 4 + (size_t)k];
    }
    stbi_image_free(px);
    return check(what, (long long)bad, 0);
}

/* ------------------------------------------------------------------------ */

static uint32_t rng = 12345u;

static uint32_t next_random(void)
{
    rng = rng * 1664525u + 1013904223u;
    return rng >> 8;
}

/* An image of kind 0 noise, 1 flat, 2 bands and blocks (runs, repeated
   rows), 3 gradient. */
static uint8_t *image(int w, int h, int kind)
{
    uint8_t *p = (uint8_t *)must_alloc((size_t)w * (size_t)h * 4);
    int x, y, k;

    for (y = 0; y < h; ++y)
        for (x = 0; x < w; ++x) {
            uint8_t *o = p + ((size_t)y * (size_t)w + (size_t)x) * 4;

            for (k = 0; k < 4; ++k)
                o[k] = kind == 0   ? (uint8_t)next_random()
                       : kind == 1 ? (uint8_t)(40 + 50 * k)
                       : kind == 2 ? (uint8_t)(((x / 7) ^ (y / 5)) * 37 + k * 11)
                                   : (uint8_t)(x + y * 3 + k * 64);
        }
    return p;
}

static void round_trip(void)
{
    static const struct {
        int w, h, kind;
    } cases[] = {{1, 1, 0},     {1, 1, 1},   {3, 2, 0},   {17, 5, 2},   {64, 48, 3},
                 {320, 240, 1}, {320, 240, 2}, {640, 480, 0}, {8200, 3, 2}, {8200, 3, 0},
                 {100, 900, 0}};
    char what[96];
    size_t i;
    int alpha;

    for (i = 0; i < sizeof cases / sizeof cases[0]; ++i)
        for (alpha = 0; alpha < 2; ++alpha) {
            uint8_t *p = image(cases[i].w, cases[i].h, cases[i].kind);

            snprintf(what, sizeof what, "round trip %d x %d kind %d alpha %d", cases[i].w,
                     cases[i].h, cases[i].kind, alpha);
            check(what, jb_png_write("api_png_trip.png", p, cases[i].w, cases[i].h, alpha * 5),
                  JB_OK);
            same_pixels(what, "api_png_trip.png", p, cases[i].w, cases[i].h, alpha, NULL, NULL);
            free(p);
        }
    remove("api_png_trip.png");
}

/* A 2D frame: a clear, rectangles, a Gouraud triangle (dithered), text. */
static void draw_frame(jb_context *jb)
{
    jb_rect r;
    jb_poly p;

    jb_set_dither(jb, 1);
    jb_begin_frame(jb, JB_RGB(16, 24, 48));
    memset(&r, 0, sizeof r);
    r.x = 20;
    r.y = 30;
    r.w = 100;
    r.h = 60;
    r.color = JB_RGB(200, 40, 40);
    jb_draw_rect(jb, &r);
    memset(&p, 0, sizeof p);
    p.vertices = 3;
    p.gouraud = 1;
    p.v[0].x = 160, p.v[0].y = 20, p.v[0].color = JB_RGB(255, 0, 0);
    p.v[1].x = 300, p.v[1].y = 200, p.v[1].color = JB_RGB(0, 255, 0);
    p.v[2].x = 140, p.v[2].y = 220, p.v[2].color = JB_RGB(0, 0, 255);
    jb_draw_poly(jb, &p);
    jb_draw_text(jb, 8, 8, JB_RGB(255, 255, 255), "jitterbug PNG");
    check("frame: end", jb_end_frame(jb), JB_OK);
}

static jb_context *make(int scale, int threads)
{
    jb_config c;

    memset(&c, 0, sizeof c);
    c.scale = scale;
    c.threads = threads;
    return must_create(&c);
}

/* The 2D frame's file at 1x: its hash, stored (FNV-1a 64 of the bytes). */
#define FRAME_HASH 0xdb2d291a5ef3f936ull
/* The synthetic image's (64 x 48, kind 2, RGBA). */
#define IMAGE_HASH 0xedac3d401c295125ull

static void frame(int scale, int threads)
{
    jb_context *jb = make(scale, threads);
    const uint8_t *f;
    uint8_t *copy;
    int w = 0, h = 0;
    size_t size = 0, raw;
    uint64_t hash = 0, hash2 = 0;
    char what[96];

    draw_frame(jb);
    f = jb_frame(jb, &w, &h);
    check("frame: pixels", f != NULL && w == 320 * scale && h == 240 * scale, 1);
    if (f == NULL)
        return;
    copy = (uint8_t *)must_alloc((size_t)w * (size_t)h * 4);
    memcpy(copy, f, (size_t)w * (size_t)h * 4);
    snprintf(what, sizeof what, "frame RGB at %dx, %d threads", scale, threads);
    check(what, jb_frame_save_png(jb, "api_png_frame.png"), JB_OK);
    same_pixels(what, "api_png_frame.png", copy, w, h, 0, &size, &hash);
    raw = (size_t)w * (size_t)h * 3;
    if (!check("frame: compressed", size * 4 < raw, 1))
        printf("  (%lu bytes of %lu raw)\n", (unsigned long)size, (unsigned long)raw);
    if (scale == 1 && !check("frame: stored hash", (long long)hash, (long long)FRAME_HASH))
        printf("  (frame hash 0x%016llxull)\n", (unsigned long long)hash);
    /* The same bytes again, and from jb_png_write of the same pixels. */
    check("frame: again", jb_frame_save_png(jb, "api_png_frame.png"), JB_OK);
    same_pixels("frame: again", "api_png_frame.png", copy, w, h, 0, NULL, &hash2);
    check("frame: the same bytes", hash2 == hash, 1);
    check("frame: jb_png_write", jb_png_write("api_png_frame2.png", copy, w, h, 0), JB_OK);
    same_pixels("frame: jb_png_write", "api_png_frame2.png", copy, w, h, 0, NULL, &hash2);
    check("frame: jb_png_write's bytes", hash2 == hash, 1);
    /* The mask mode: RGBA, A from the mask bit (0 everywhere but where the
       mask was set: nothing here). */
    jb_set_frame_alpha(jb, JB_FRAME_ALPHA_MASK);
    f = jb_frame(jb, &w, &h);
    memcpy(copy, f, (size_t)w * (size_t)h * 4);
    snprintf(what, sizeof what, "frame RGBA at %dx, %d threads", scale, threads);
    check(what, jb_frame_save_png(jb, "api_png_frame.png"), JB_OK);
    same_pixels(what, "api_png_frame.png", copy, w, h, 1, NULL, NULL);
    check("frame: nothing latched", jb_check(jb, NULL), JB_OK);
    free(copy);
    remove("api_png_frame.png");
    remove("api_png_frame2.png");
    jb_destroy(jb);
}

static void bytes(void)
{
    uint8_t *p;
    size_t size = 0;
    uint64_t hash = 0;
    jb_context *jb = make(1, 1);
    const uint8_t *f;
    int w = 0, h = 0;

    rng = 777u;
    p = image(64, 48, 2);
    check("bytes: write", jb_png_write("api_png_bytes.png", p, 64, 48, 1), JB_OK);
    same_pixels("bytes", "api_png_bytes.png", p, 64, 48, 1, &size, &hash);
    if (!check("bytes: stored hash", (long long)hash, (long long)IMAGE_HASH))
        printf("  (image hash 0x%016llxull)\n", (unsigned long long)hash);
    free(p);
    /* A flat frame: deflate's fixed codes reach about 1 : 159 (13 bits for
       258 bytes), so under 1.3% of the raw bytes. */
    jb_begin_frame(jb, JB_RGB(0, 128, 255));
    jb_end_frame(jb);
    f = jb_frame(jb, &w, &h);
    check("flat: pixels", f != NULL, 1);
    check("flat: save", jb_frame_save_png(jb, "api_png_bytes.png"), JB_OK);
    if (f != NULL)
        same_pixels("flat", "api_png_bytes.png", f, w, h, 0, &size, NULL);
    if (!check("flat: small", size < 3000, 1))
        printf("  (%lu bytes)\n", (unsigned long)size);
    /* And at 8x, rows of 7681 bytes. */
    check("flat 8x: scale", jb_set_scale(jb, 8), JB_OK);
    f = jb_frame(jb, &w, &h);
    check("flat 8x: save", jb_frame_save_png(jb, "api_png_bytes.png"), JB_OK);
    if (f != NULL)
        same_pixels("flat 8x", "api_png_bytes.png", f, w, h, 0, &size, NULL);
    if (!check("flat 8x: small", size < 160000, 1))
        printf("  (%lu bytes)\n", (unsigned long)size);
    remove("api_png_bytes.png");
    jb_destroy(jb);
}

/* The context's allocator: failing while fail_alloc is set, or once
   allow_allocs more have been made while allow_allocs is at least 0;
   live counts what is not freed. */
static int fail_alloc, allow_allocs = -1, live;

static void *test_alloc(void *user, size_t size)
{
    void *p;

    (void)user;
    if (fail_alloc || allow_allocs == 0)
        return NULL;
    if (allow_allocs > 0)
        --allow_allocs;
    p = malloc(size);
    live += p != NULL;
    return p;
}

static void test_free(void *user, void *p)
{
    (void)user;
    live -= p != NULL;
    free(p);
}

static void errors(void)
{
    jb_context *jb = make(1, 1);
    jb_config c;
    uint8_t px[4] = {1, 2, 3, 4};
    const char *detail = NULL;

    draw_frame(jb);
    check("NULL context", jb_frame_save_png(NULL, "x.png"), JB_ERROR_INVALID_ARGUMENT);
    check("NULL path", jb_frame_save_png(jb, NULL), JB_ERROR_INVALID_ARGUMENT);
    check("NULL path: latched", jb_check(jb, &detail), JB_ERROR_INVALID_ARGUMENT);
    check_str("NULL path: detail", detail, "jb_frame_save_png: path is NULL");
    check("no directory", jb_frame_save_png(jb, "api_png_no_such_dir/x.png"),
          JB_ERROR_INVALID_ARGUMENT);
    check("no directory: latched", jb_check(jb, &detail), JB_ERROR_INVALID_ARGUMENT);
    check_str("no directory: detail", detail,
              "jb_frame_save_png: cannot open \"api_png_no_such_dir/x.png\" for writing");
    check("a directory", jb_frame_save_png(jb, "."), JB_ERROR_INVALID_ARGUMENT);
    jb_check(jb, NULL);
#ifdef __linux__
    if (file_exists("/dev/full")) {
        check("/dev/full", jb_frame_save_png(jb, "/dev/full"), JB_ERROR_INVALID_ARGUMENT);
        check("/dev/full: latched", jb_check(jb, &detail), JB_ERROR_INVALID_ARGUMENT);
        check("/dev/full: detail",
              strcmp(detail, "jb_frame_save_png: cannot write \"/dev/full\"") == 0 ||
                  strcmp(detail, "jb_frame_save_png: cannot close \"/dev/full\"") == 0,
              1);
        check("/dev/full: jb_png_write", jb_png_write("/dev/full", px, 1, 1, 1),
              JB_ERROR_INVALID_ARGUMENT);
    }
#endif
    check("write: NULL path", jb_png_write(NULL, px, 1, 1, 0), JB_ERROR_INVALID_ARGUMENT);
    check("write: NULL pixels", jb_png_write("api_png_x.png", NULL, 1, 1, 0),
          JB_ERROR_INVALID_ARGUMENT);
    check("write: width 0", jb_png_write("api_png_x.png", px, 0, 1, 0),
          JB_ERROR_INVALID_ARGUMENT);
    check("write: height 0", jb_png_write("api_png_x.png", px, 1, 0, 0),
          JB_ERROR_INVALID_ARGUMENT);
    check("write: width 65536", jb_png_write("api_png_x.png", px, 65536, 1, 0),
          JB_ERROR_INVALID_ARGUMENT);
    check("write: nothing made", file_exists("api_png_x.png"), 0);
    check("write: no directory", jb_png_write("api_png_no_such_dir/x.png", px, 1, 1, 0),
          JB_ERROR_INVALID_ARGUMENT);
    jb_destroy(jb);

    /* No memory for the encoder: no file. */
    memset(&c, 0, sizeof c);
    c.alloc = test_alloc;
    c.free = test_free;
    jb = must_create(&c);
    draw_frame(jb);
    /* No memory for the frame itself: named for the call. */
    jb_set_scale(jb, 2);
    fail_alloc = 1;
    check("memory: frame", jb_frame_save_png(jb, "api_png_mem.png"), JB_ERROR_OUT_OF_MEMORY);
    fail_alloc = 0;
    check("memory: frame latched", jb_check(jb, &detail), JB_ERROR_OUT_OF_MEMORY);
    check_str("memory: frame detail", detail,
              "jb_frame_save_png: no memory for a 640 x 480 frame");
    jb_set_scale(jb, 1);
    check("memory: frame first", jb_frame(jb, NULL, NULL) != NULL, 1);
    remove("api_png_mem.png");
    fail_alloc = 1;
    check("memory: save", jb_frame_save_png(jb, "api_png_mem.png"), JB_ERROR_OUT_OF_MEMORY);
    fail_alloc = 0;
    check("memory: latched", jb_check(jb, &detail), JB_ERROR_OUT_OF_MEMORY);
    check_str("memory: detail", detail, "jb_frame_save_png: no memory to encode a 320 x 240 frame");
    check("memory: no file", file_exists("api_png_mem.png"), 0);
    /* The encoder's second allocation failing: the first freed, no file. */
    {
        int before = live;

        allow_allocs = 1;
        check("memory: second", jb_frame_save_png(jb, "api_png_mem.png"), JB_ERROR_OUT_OF_MEMORY);
        allow_allocs = -1;
        check("memory: second latched", jb_check(jb, NULL), JB_ERROR_OUT_OF_MEMORY);
        check("memory: second freed", live, before);
        check("memory: second no file", file_exists("api_png_mem.png"), 0);
    }
    check("memory: then saved", jb_frame_save_png(jb, "api_png_mem.png"), JB_OK);
    check("memory: file", file_exists("api_png_mem.png"), 1);
    remove("api_png_mem.png");
    jb_destroy(jb);
}

int main(int argc, char **argv)
{
    int short_run = argc > 1 && strcmp(argv[1], "--short") == 0;

    if (!short_run)
        round_trip();
    frame(1, 1);
    frame(3, short_run ? 1 : 4);
    bytes();
    errors();
    return finish("api_png");
}
