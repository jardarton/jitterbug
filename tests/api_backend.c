/*
 * api_backend: the Vulkan backend through the public API alone
 * (include/jitterbug.h, jb_config.backend and backend_fallback, jb_backend,
 * jb_backend_name; include/jitterbug_vk.h, jb_vulkan), linked as a program
 * links it (jitterbug and jitterbug_vk, shared or static). Strict C99.
 *
 *   test_api_backend unavailable TEXT
 *     Vulkan cannot be had here (the test's environment sees to that: a
 *     loader that is not there, a loader with no driver, a device asked for
 *     that is not there), and TEXT is part of what the backend logs about
 *     it. Forced (backend_fallback 0), at 1x and 2x, jb_create fails with
 *     JB_ERROR_UNSUPPORTED, saying TEXT and that the backend cannot run,
 *     with every allocation freed; with backend_fallback it gives a
 *     context on the software backend that says so (jb_backend,
 *     jb_backend_name, the log), draws what a software context draws, and
 *     keeps its backend through jb_set_scale.
 *
 *   test_api_backend vulkan DEVICE
 *     Vulkan works here, on a device whose name contains DEVICE. Forced
 *     and with backend_fallback, at 1x and 3x, the context is on Vulkan
 *     (jb_backend, and jb_backend_name with the device), and a scene drawn
 *     through the friendly and console levels gives the frame and the 1x
 *     VRAM a software context gives, byte for byte, and again after
 *     jb_set_scale to the other scale (which keeps the backend). Every host allocation of
 *     jb_create failing in turn (jb_config.alloc) is JB_ERROR_OUT_OF_MEMORY,
 *     forced or not: never unsupported, and never a fallback to the
 *     software backend; every allocation is freed each time.
 *
 *   test_api_backend limit
 *     Vulkan works here, but the device's storage buffers hold 5 MB (the
 *     test's environment sees to that: tests/vk_fake_loader.c as
 *     JB_VULKAN_LOADER, with JB_FAKE_VULKAN=storage=5242880): forced, 1x
 *     and 2x are made on Vulkan and 3x is JB_ERROR_UNSUPPORTED, saying
 *     why, and with the fallback 3x is the software backend; a Vulkan
 *     context at 2x asked for 3x or 4x is refused with JB_ERROR_UNSUPPORTED
 *     and keeps its scale, its frame and its VRAM as they were (still the
 *     software backend's at 2x), and is then set to 1x.
 *
 * Every log message is printed ("log: "), so that the test fails on a
 * validation error (JB_VULKAN_VALIDATION=1, tests/CMakeLists.txt). Exit
 * status 0 when every check passes.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jitterbug.h>
#include <jitterbug_vk.h>

static int failures, checks;
static int quiet; /* not printing the log */

static void check(const char *what, long got, long want)
{
    ++checks;
    if (got != want) {
        ++failures;
        printf("FAIL %s: got %ld, want %ld\n", what, got, want);
    }
}

/* The log since it was last emptied. */
static char logged[8192];

static void log_fn(void *user, const char *message)
{
    size_t n = strlen(logged);

    (void)user;
    if (!quiet)
        printf("log: %s\n", message);
    snprintf(logged + n, sizeof logged - n, "%s\n", message);
}

/* The host allocations: live ones, all made, and how many may still be
   made (-1 any). */
static struct {
    long live, made, left;
} mem;

static void *budget_alloc(void *user, size_t size)
{
    void *p;

    (void)user;
    if (mem.left == 0)
        return NULL;
    if (mem.left > 0)
        --mem.left;
    p = malloc(size);
    if (p != NULL) {
        ++mem.live;
        ++mem.made;
    }
    return p;
}

static void budget_free(void *user, void *p)
{
    (void)user;
    --mem.live;
    free(p);
}

static jb_config config(int scale, int forced)
{
    jb_config c;

    memset(&c, 0, sizeof c);
    c.scale = scale;
    c.log = log_fn;
    c.alloc = budget_alloc;
    c.free = budget_free;
    c.backend = jb_vulkan;
    c.backend_fallback = !forced;
    return c;
}

static unsigned long long fnv(const void *data, size_t n, unsigned long long h)
{
    const unsigned char *p = data;

    for (size_t i = 0; i < n; ++i)
        h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

/* What a context shows and holds: the frame's bytes and the whole 1x VRAM,
   hashed together (0 when a call failed). */
static unsigned long long observe(jb_context *jb)
{
    static uint16_t vram[1024 * 512];
    const uint8_t *frame;
    int w = 0, h = 0, ok = 1;
    unsigned long long hash = 0xcbf29ce484222325ull;

    frame = jb_frame(jb, &w, &h);
    ok &= frame != NULL;
    if (frame != NULL)
        hash = fnv(frame, (size_t)w * (size_t)h * 4, hash);
    ok &= jb_vram_read(jb, 0, 0, 1024, 512, vram) == JB_OK;
    hash = fnv(vram, sizeof vram, hash);
    ok &= jb_check(jb, NULL) == JB_OK;
    return ok ? hash : 0;
}

/*
 * A scene through both levels, then what it left: the frame's bytes and
 * the whole 1x VRAM, hashed together (0 when a call failed). Dithered
 * Gouraud, a 4-bit texture as a 1:1 sprite (a rectangle) and scaled (a
 * quad), semi-transparency, a line, text, and a console-level copy and
 * fill.
 */
static unsigned long long scene(jb_context *jb)
{
    static uint8_t texels[16 * 16];
    uint16_t palette[16];
    jb_texture_desc desc;
    jb_texture tex;
    jb_poly quad;
    jb_line line;
    jb_sprite sprite;
    int ok = 1;
    unsigned long long hash;

    for (int i = 0; i < 16 * 16; ++i)
        texels[i] = (uint8_t)((i % 16 + i / 16) % 16);
    for (int i = 0; i < 16; ++i)
        palette[i] = (uint16_t)(i == 0 ? 0 : JB_RGB15(i * 2, 31 - i, i) | (i == 5 ? 0x8000 : 0));
    memset(&desc, 0, sizeof desc);
    desc.width = desc.height = 16;
    desc.depth = JB_TEX_4BIT;
    desc.texels = texels;
    desc.palette = palette;
    ok &= jb_texture_create(jb, &desc, &tex) == JB_OK;
    ok &= jb_set_dither(jb, 1) == JB_OK;
    ok &= jb_begin_frame(jb, JB_RGB(20, 30, 60)) == JB_OK;

    memset(&quad, 0, sizeof quad);
    quad.vertices = 4;
    quad.gouraud = 1;
    quad.v[0].x = 10, quad.v[0].y = 12, quad.v[0].color = JB_RGB(255, 40, 0);
    quad.v[1].x = 300, quad.v[1].y = 20, quad.v[1].color = JB_RGB(0, 200, 90);
    quad.v[2].x = 30, quad.v[2].y = 220, quad.v[2].color = JB_RGB(30, 60, 255);
    quad.v[3].x = 290, quad.v[3].y = 200, quad.v[3].color = JB_RGB(250, 250, 250);
    ok &= jb_draw_poly(jb, &quad) == JB_OK;

    memset(&sprite, 0, sizeof sprite);
    sprite.texture = &tex;
    sprite.x = 40, sprite.y = 40;
    ok &= jb_draw_sprite(jb, &sprite) == JB_OK;
    sprite.x = 120, sprite.y = 60, sprite.w = 90, sprite.h = 70;
    sprite.blend = JB_BLEND_ADD;
    sprite.tint = JB_RGB(200, 128, 90);
    ok &= jb_draw_sprite(jb, &sprite) == JB_OK;

    memset(&line, 0, sizeof line);
    line.gouraud = 1;
    line.blend = JB_BLEND_HALF;
    line.v[0].x = 5, line.v[0].y = 230, line.v[0].color = JB_RGB(255, 255, 0);
    line.v[1].x = 315, line.v[1].y = 3, line.v[1].color = JB_RGB(0, 255, 255);
    ok &= jb_draw_line(jb, &line) == JB_OK;
    ok &= jb_draw_text(jb, 16, 200, JB_RGB(255, 255, 255), "jitterbug\non Vulkan") == JB_OK;
    ok &= jb_end_frame(jb) == JB_OK;

    ok &= jb_vram_copy(jb, 0, 0, 700, 300, 64, 48) == JB_OK;
    ok &= jb_vram_fill(jb, 720, 320, 32, 16, JB_RGB(9, 99, 199)) == JB_OK;
    ok &= jb_texture_destroy(jb, &tex) == JB_OK;
    hash = observe(jb);
    return ok ? hash : 0;
}

/* The scene on a software context at the scale, made apart; and again
   after jb_set_scale to then (0: not). */
static unsigned long long soft_scene(int scale, int then)
{
    jb_config c;
    jb_context *jb;
    unsigned long long hash;

    memset(&c, 0, sizeof c);
    c.scale = scale;
    jb = jb_create(&c, NULL);
    if (jb == NULL)
        return 0;
    hash = scene(jb);
    if (then != 0)
        hash = jb_set_scale(jb, then) == JB_OK ? scene(jb) : 0;
    jb_destroy(jb);
    return hash;
}

static int has(const char *text)
{
    return strstr(logged, text) != NULL;
}

/* ------------------------------------------------------------------------ */

static void unavailable(const char *why)
{
    char what[120];
    int scales[2] = {1, 2};

    for (int i = 0; i < 2; ++i) {
        int s = scales[i];
        jb_config c = config(s, 1);
        jb_result r = JB_OK;
        jb_context *jb;
        unsigned long long want = soft_scene(s, 0), got;

        logged[0] = '\0';
        mem.left = -1;
        jb = jb_create(&c, &r);
        snprintf(what, sizeof what, "%dx forced: no context", s);
        check(what, jb == NULL, 1);
        snprintf(what, sizeof what, "%dx forced: JB_ERROR_UNSUPPORTED", s);
        check(what, r, JB_ERROR_UNSUPPORTED);
        snprintf(what, sizeof what, "%dx forced: the backend says why", s);
        check(what, has(why), 1);
        snprintf(what, sizeof what, "%dx forced: jb_create says it cannot run", s);
        check(what, has("cannot run on this system"), 1);
        snprintf(what, sizeof what, "%dx forced: memory freed", s);
        check(what, mem.live, 0);
        jb_destroy(jb);

        c = config(s, 0);
        logged[0] = '\0';
        jb = jb_create(&c, &r);
        snprintf(what, sizeof what, "%dx fallback: context", s);
        check(what, jb != NULL && r == JB_OK, 1);
        if (jb == NULL)
            continue;
        snprintf(what, sizeof what, "%dx fallback: the backend says why", s);
        check(what, has(why), 1);
        snprintf(what, sizeof what, "%dx fallback: said", s);
        check(what, has("software backend instead"), 1);
        snprintf(what, sizeof what, "%dx fallback: software", s);
        check(what, jb_backend(jb), JB_BACKEND_SOFTWARE);
        snprintf(what, sizeof what, "%dx fallback: named", s);
        check(what, strcmp(jb_backend_name(jb), "software"), 0);
        got = scene(jb);
        snprintf(what, sizeof what, "%dx fallback: the software backend's pixels", s);
        check(what, got != 0 && got == want, 1);
        snprintf(what, sizeof what, "%dx fallback: set to 3x", s);
        check(what, jb_set_scale(jb, 3), JB_OK);
        snprintf(what, sizeof what, "%dx fallback: still software at 3x", s);
        check(what, jb_backend(jb), JB_BACKEND_SOFTWARE);
        jb_destroy(jb);
        snprintf(what, sizeof what, "%dx fallback: memory freed", s);
        check(what, mem.live, 0);
    }
}

static void vulkan(const char *device)
{
    char what[400];
    int scales[2] = {1, 3};
    long made = 0;

    for (int i = 0; i < 2; ++i) {
        int s = scales[i], t = s == 1 ? 3 : 1;
        unsigned long long want = soft_scene(s, 0), want_t = soft_scene(s, t), got;

        for (int forced = 1; forced >= 0; --forced) {
            jb_config c = config(s, forced);
            jb_result r = JB_OK;
            jb_context *jb;
            const char *mode = forced ? "forced" : "fallback";

            logged[0] = '\0';
            mem.left = -1;
            mem.made = 0;
            jb = jb_create(&c, &r);
            snprintf(what, sizeof what, "%dx %s: context", s, mode);
            check(what, jb != NULL && r == JB_OK, 1);
            if (jb == NULL)
                continue;
            if (s == 1 && forced)
                made = mem.made;
            snprintf(what, sizeof what, "%dx %s: on Vulkan", s, mode);
            check(what, jb_backend(jb), JB_BACKEND_VULKAN);
            snprintf(what, sizeof what, "%dx %s: named with the device (%s)", s, mode,
                     jb_backend_name(jb));
            check(what,
                  strncmp(jb_backend_name(jb), "Vulkan: ", 8) == 0 &&
                      strstr(jb_backend_name(jb), device) != NULL,
                  1);
            snprintf(what, sizeof what, "%dx %s: no fallback said", s, mode);
            check(what, has("instead"), 0);
            got = scene(jb);
            snprintf(what, sizeof what, "%dx %s: the software backend's pixels", s, mode);
            check(what, got != 0 && got == want, 1);
            snprintf(what, sizeof what, "%dx %s: set to %dx", s, mode, t);
            check(what, jb_set_scale(jb, t), JB_OK);
            snprintf(what, sizeof what, "%dx %s: still on Vulkan at %dx", s, mode, t);
            check(what, jb_backend(jb), JB_BACKEND_VULKAN);
            got = scene(jb);
            snprintf(what, sizeof what, "%dx %s: the software backend's pixels at %dx", s, mode,
                     t);
            check(what, got != 0 && got == want_t, 1);
            jb_destroy(jb);
            snprintf(what, sizeof what, "%dx %s: memory freed", s, mode);
            check(what, mem.live, 0);
        }
    }

    /* Every host allocation failing in turn: out of memory, forced or
       not, until there is a Vulkan context. */
    printf("jb_create on Vulkan: %ld host allocations\n", made);
    check("allocations counted", made > 0, 1);
    quiet = 1;
    for (int forced = 1; forced >= 0; --forced) {
        long k;

        for (k = 0; k <= made; ++k) {
            jb_config c = config(1, forced);
            jb_result r = JB_OK;
            jb_context *jb;
            int before = failures;

            logged[0] = '\0';
            mem.left = k;
            jb = jb_create(&c, &r);
            mem.left = -1;
            if (jb != NULL) {
                snprintf(what, sizeof what, "%s, %ld allocations: on Vulkan",
                         forced ? "forced" : "fallback", k);
                check(what, jb_backend(jb), JB_BACKEND_VULKAN);
                jb_destroy(jb);
                break;
            }
            snprintf(what, sizeof what, "%s, allocation %ld failing: JB_ERROR_OUT_OF_MEMORY",
                     forced ? "forced" : "fallback", k);
            check(what, r, JB_ERROR_OUT_OF_MEMORY);
            snprintf(what, sizeof what, "%s, allocation %ld failing: no fallback",
                     forced ? "forced" : "fallback", k);
            check(what, has("instead"), 0);
            snprintf(what, sizeof what, "%s, allocation %ld failing: memory freed",
                     forced ? "forced" : "fallback", k);
            check(what, mem.live, 0);
            /* What was said, for a failure, and a validation error (the
               test fails on it) said again. */
            if (failures != before || strstr(logged, "Vulkan validation error") != NULL)
                printf("%s", logged);
        }
        snprintf(what, sizeof what, "%s: a context once every allocation is had",
                 forced ? "forced" : "fallback");
        check(what, k, made);
    }
    quiet = 0;
}

static void limit(void)
{
    char what[120];
    jb_result r = JB_OK;
    jb_context *jb;
    unsigned long long before, want = soft_scene(2, 0);
    int w = 0, h = 0;

    for (int s = 1; s <= 3; ++s) {
        jb_config c = config(s, 1);

        logged[0] = '\0';
        jb = jb_create(&c, &r);
        snprintf(what, sizeof what, "forced at %dx: %s", s, s < 3 ? "on Vulkan" : "unsupported");
        check(what, s < 3 ? jb != NULL && jb_backend(jb) == JB_BACKEND_VULKAN
                          : jb == NULL && r == JB_ERROR_UNSUPPORTED,
              1);
        jb_destroy(jb);
    }
    check("3x: the limit said", has("more than the device's storage buffers hold"), 1);
    {
        jb_config c = config(3, 0);

        jb = jb_create(&c, &r);
        check("3x with the fallback: software", jb_backend(jb), JB_BACKEND_SOFTWARE);
        jb_destroy(jb);
    }

    {
        jb_config c = config(2, 1);

        jb = jb_create(&c, &r);
    }
    check("2x: on Vulkan", jb != NULL && jb_backend(jb) == JB_BACKEND_VULKAN, 1);
    if (jb == NULL)
        return;
    before = scene(jb);
    check("2x: the software backend's pixels", before != 0 && before == want, 1);
    for (int s = 3; s <= 4; ++s) {
        logged[0] = '\0';
        snprintf(what, sizeof what, "2x set to %dx: unsupported", s);
        check(what, jb_set_scale(jb, s), JB_ERROR_UNSUPPORTED);
        snprintf(what, sizeof what, "2x set to %dx: the limit said", s);
        check(what, has("more than the device's storage buffers hold"), 1);
        jb_check(jb, NULL); /* the refusal, latched */
        jb_frame(jb, &w, &h);
        snprintf(what, sizeof what, "2x set to %dx: still 2x", s);
        check(what, w == 640 && h == 480, 1);
        snprintf(what, sizeof what, "2x set to %dx: frame and VRAM as they were", s);
        check(what, observe(jb) == before, 1);
    }
    check("then to 1x", jb_set_scale(jb, 1), JB_OK);
    jb_frame(jb, &w, &h);
    check("at 1x", w == 320 && h == 240, 1);
    check("still on Vulkan", jb_backend(jb), JB_BACKEND_VULKAN);
    jb_destroy(jb);
    check("memory freed", mem.live, 0);
}

int main(int argc, char **argv)
{
    mem.left = -1;
    if (argc == 2 && strcmp(argv[1], "limit") == 0) {
        limit();
        printf("api_backend limit: %d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    if (argc == 3 && strcmp(argv[1], "unavailable") == 0) {
        unavailable(argv[2]);
    } else if (argc == 3 && strcmp(argv[1], "vulkan") == 0) {
        vulkan(argv[2]);
    } else {
        fprintf(stderr, "usage: test_api_backend unavailable TEXT | vulkan DEVICE | limit\n");
        return 2;
    }
    printf("api_backend %s: %d checks, %d failures\n", argv[1], checks, failures);
    return failures != 0;
}
