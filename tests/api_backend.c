/*
 * api_backend: the Vulkan backend through the public API alone
 * (include/jitterbug.h, jb_config.backend and backend_fallback, jb_backend,
 * jb_backend_name; include/jitterbug_vk.h, jb_vulkan), linked as a program
 * links it (jitterbug and jitterbug_vk, shared or static). Strict C99.
 *
 *   test_api_backend unavailable TEXT [none|COUNT]
 *     Vulkan cannot be had here (the test's environment sees to that: a
 *     loader that is not there, a loader with no driver, a device asked for
 *     that is not there; or the build: the WebAssembly stub), and TEXT is
 *     part of what the backend logs about it. Forced (backend_fallback 0),
 *     at 1x and 2x, jb_create fails with JB_ERROR_UNSUPPORTED, saying TEXT
 *     and that the backend cannot run, with every allocation freed; with
 *     backend_fallback it gives a context on the software backend that
 *     says so (jb_backend, jb_backend_name, the log; and
 *     jb_vulkan_context_device, JB_ERROR_UNSUPPORTED), draws what a
 *     software context draws, and keeps its backend through jb_set_scale.
 *     With none, jb_vulkan_devices finds no Vulkan (0, JB_ERROR_UNSUPPORTED);
 *     with COUNT, that many devices (JB_OK); with lacks:WHAT, devices each
 *     listed as not usable for lacking WHAT (max_scale 0, not preferred).
 *
 *   test_api_backend fake SCENARIO
 *     tests/vk_fake_loader.c's devices (JB_FAKE_DEVICES): the ranking, the
 *     capacity, selection and its refusals, a list that grows while read,
 *     and a device the allocator cannot probe (fake, below).
 *
 *   test_api_backend devices DEVICE [env]
 *     Vulkan works here, on a device whose name contains DEVICE (or, where
 *     none has it, the first usable one). jb_vulkan_devices lists every
 *     device consistently (index, name, an id of 32 lowercase hexadecimal
 *     digits, a type, usable or what it lacks, max_scale 8, one preferred:
 *     the first usable of the best type), counts them with capacity 0 and
 *     fills only capacity entries. jb_config.backend_device names that
 *     device by id (in either case), by index and by name, and the context,
 *     forced and with the fallback, is on it, as jb_vulkan_context_device
 *     says; an id no device has (all digits too), an id with a digit more,
 *     an index and a name there are none of are JB_ERROR_UNSUPPORTED and,
 *     with the fallback, the software backend. NULL and "" name none: the
 *     preferred device (where JB_VULKAN_DEVICE is unset). Every host
 *     allocation of jb_create by id failing in turn is
 *     JB_ERROR_OUT_OF_MEMORY. With env, JB_VULKAN_DEVICE names a device
 *     that is not there: the field wins over it, and NULL or "" are
 *     JB_ERROR_UNSUPPORTED.
 *
 *   test_api_backend vulkan DEVICE [TEXT]
 *     Vulkan works here, on a device whose name contains DEVICE (and with
 *     TEXT, the first context's creation logs it: the loader is opened
 *     then, and stays loaded for the next). Forced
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
 *     why, and with the fallback 3x is the software backend; the devices
 *     listed, and the context's, say max_scale 2; a Vulkan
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
    /* Nothing jb_create asks for is near this; the fake loader's device
       with 2^28 queue families is (test_api_backend fake unrelated). */
    if (mem.left == 0 || size > ((size_t)256 << 20))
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

/* The device config() names (jb_config.backend_device), NULL for none. */
static const char *named;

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
    c.backend_device = named;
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

/* jb_vulkan_context_device and jb_vulkan_pipeline_cache where there is no
   Vulkan context: jb NULL, a software context (soft), and NULL outputs. */
static void no_context_device(const char *what, jb_context *soft)
{
    jb_vulkan_device d;
    size_t sz = 123;
    char name[160];

    snprintf(name, sizeof name, "%s: jb_vulkan_context_device(NULL): unsupported", what);
    check(name, jb_vulkan_context_device(NULL, &d), JB_ERROR_UNSUPPORTED);
    snprintf(name, sizeof name, "%s: jb_vulkan_context_device, software: unsupported", what);
    check(name, jb_vulkan_context_device(soft, &d), JB_ERROR_UNSUPPORTED);
    snprintf(name, sizeof name, "%s: jb_vulkan_context_device, device NULL: invalid", what);
    check(name, jb_vulkan_context_device(soft, NULL), JB_ERROR_INVALID_ARGUMENT);
    snprintf(name, sizeof name, "%s: jb_vulkan_pipeline_cache(NULL): unsupported", what);
    check(name, jb_vulkan_pipeline_cache(NULL, NULL, &sz) == JB_ERROR_UNSUPPORTED && sz == 0, 1);
    sz = 123;
    snprintf(name, sizeof name, "%s: jb_vulkan_pipeline_cache, software: unsupported", what);
    check(name, jb_vulkan_pipeline_cache(soft, NULL, &sz) == JB_ERROR_UNSUPPORTED && sz == 0, 1);
    snprintf(name, sizeof name, "%s: jb_vulkan_pipeline_cache, size NULL: invalid", what);
    check(name, jb_vulkan_pipeline_cache(soft, NULL, NULL), JB_ERROR_INVALID_ARGUMENT);
}

/* jb_vulkan_devices' arguments: capacity negative, or above 0 with
   devices NULL, are invalid; and result may be NULL. */
static void devices_arguments(void)
{
    jb_vulkan_device d[1];
    jb_result r = JB_OK;

    check("devices, capacity -1: none", jb_vulkan_devices(d, -1, &r), 0);
    check("devices, capacity -1: invalid", r, JB_ERROR_INVALID_ARGUMENT);
    check("devices, NULL with capacity 1: none", jb_vulkan_devices(NULL, 1, &r), 0);
    check("devices, NULL with capacity 1: invalid", r, JB_ERROR_INVALID_ARGUMENT);
    (void)jb_vulkan_devices(NULL, 0, NULL);
}

/*
 * Where Vulkan cannot be had, the list: "none" for no Vulkan at all (no
 * loader, no instance, the WebAssembly stub: 0 with JB_ERROR_UNSUPPORTED),
 * or a number, the devices there are (JB_OK).
 */
static void devices_unavailable(const char *want)
{
    jb_vulkan_device d[4];
    jb_result r = JB_OK;
    int n, none = strcmp(want, "none") == 0;

    if (strncmp(want, "lacks:", 6) == 0) {
        /* Every device there, listed as lacking that. */
        n = jb_vulkan_devices(d, 4, &r);
        check("devices listed: some", n >= 1 && r == JB_OK, 1);
        for (int i = 0; i < n && i < 4; ++i) {
            char what[200];

            snprintf(what, sizeof what, "device %d: not usable, lacking %s, no scale, not preferred",
                     i, want + 6);
            check(what,
                  !d[i].usable && strcmp(d[i].unusable, want + 6) == 0 && d[i].max_scale == 0 &&
                      !d[i].preferred,
                  1);
        }
        devices_arguments();
        return;
    }
    n = jb_vulkan_devices(NULL, 0, &r);
    check("devices counted", n, none ? 0 : atoi(want));
    check("devices counted: why", r, none ? JB_ERROR_UNSUPPORTED : JB_OK);
    n = jb_vulkan_devices(d, 4, &r);
    check("devices listed", n, none ? 0 : atoi(want));
    check("devices listed: why", r, none ? JB_ERROR_UNSUPPORTED : JB_OK);
    devices_arguments();
}

/* ------------------------------------------------------------------------ */

static void unavailable(const char *why, const char *devices)
{
    char what[120];
    int scales[2] = {1, 2};

    if (devices != NULL)
        devices_unavailable(devices);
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
        snprintf(what, sizeof what, "%dx fallback", s);
        no_context_device(what, jb);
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

static void pipeline_cache_and_extras(void)
{
    jb_config c = config(2, 1);
    jb_vulkan_options vo;
    jb_result r = JB_OK;
    jb_context *jb, *jb2, *soft;
    size_t sz = 0, got_sz = 0;
    unsigned char *blob = NULL;
    unsigned long long want = soft_scene(2, 0), h1, h2;

    /* Invalid options: pipeline_cache NULL with nonzero size -> unsupported. */
    memset(&vo, 0, sizeof vo);
    vo.pipeline_cache = NULL;
    vo.pipeline_cache_size = 16;
    jb = jb_create_ex(&c, &vo, &r);
    check("pipeline_cache NULL + size > 0: refused", jb == NULL && r == JB_ERROR_UNSUPPORTED, 1);
    c.backend_fallback = 1;
    jb = jb_create_ex(&c, &vo, &r);
    check("pipeline_cache NULL + size > 0 with fallback: software",
          jb != NULL && r == JB_OK && jb_backend(jb) == JB_BACKEND_SOFTWARE, 1);
    jb_destroy(jb);

    /* Create Vulkan context, query & save pipeline cache blob. */
    c = config(2, 1);
    jb = jb_create_ex(&c, NULL, &r);
    check("jb_create_ex(NULL opts): on Vulkan",
          jb != NULL && r == JB_OK && jb_backend(jb) == JB_BACKEND_VULKAN, 1);
    if (jb == NULL)
        return;
    h1 = scene(jb);
    check("jb_create_ex: software pixels", h1 != 0 && h1 == want, 1);
    check("jb_vulkan_pipeline_cache size NULL: invalid",
          jb_vulkan_pipeline_cache(jb, NULL, NULL), JB_ERROR_INVALID_ARGUMENT);
    check("jb_vulkan_pipeline_cache query size", jb_vulkan_pipeline_cache(jb, NULL, &sz), JB_OK);
    if (sz > 1) {
        unsigned char tiny[1];
        size_t small = 1;

        check("jb_vulkan_pipeline_cache too small: out of memory + required size",
              jb_vulkan_pipeline_cache(jb, tiny, &small) == JB_ERROR_OUT_OF_MEMORY && small == sz,
              1);
    }
    if (sz > 0) {
        blob = malloc(sz);
        got_sz = sz;
        check("jb_vulkan_pipeline_cache read",
              blob != NULL && jb_vulkan_pipeline_cache(jb, blob, &got_sz) == JB_OK && got_sz > 0,
              1);
    }
    jb_destroy(jb);

    /* Reuse saved cache blob in a new context, and test direct read after
       adding pipelines without a prior NULL-data size query (MoltenVK). */
    memset(&vo, 0, sizeof vo);
    vo.pipeline_cache = blob;
    vo.pipeline_cache_size = got_sz;
    jb2 = jb_create_ex(&c, &vo, &r);
    check("jb_create_ex with saved cache: on Vulkan",
          jb2 != NULL && r == JB_OK && jb_backend(jb2) == JB_BACKEND_VULKAN, 1);
    if (jb2 != NULL) {
        h2 = scene(jb2);
        check("jb_create_ex with saved cache: bit-exact pixels", h2 != 0 && h2 == want, 1);
        if (sz > 0) {
            size_t cap = sz * 2 + 4096;
            unsigned char *buf = malloc(cap);

            check("jb_vulkan_pipeline_cache direct read",
                  buf != NULL && jb_vulkan_pipeline_cache(jb2, buf, &cap) == JB_OK && cap > 0, 1);
            free(buf);
        }
        jb_destroy(jb2);
    }
    free(blob);

    /* exact_1x = 0 parity between software and Vulkan (2x and 3x). */
    for (int s = 2; s <= 3; ++s) {
        jb_config cs;
        char what[128];

        memset(&cs, 0, sizeof cs);
        cs.scale = s;
        soft = jb_create(&cs, NULL);
        c = config(s, 1);
        jb = jb_create(&c, &r);
        snprintf(what, sizeof what, "%dx exact_1x=0: both created", s);
        check(what, soft != NULL && jb != NULL && jb_backend(jb) == JB_BACKEND_VULKAN, 1);
        if (soft != NULL && jb != NULL) {
            check("soft exact_1x=0", jb_set_exact_1x(soft, 0), JB_OK);
            check("vk exact_1x=0", jb_set_exact_1x(jb, 0), JB_OK);
            h1 = scene(soft);
            h2 = scene(jb);
            snprintf(what, sizeof what, "%dx exact_1x=0: Vulkan matches software (frame + 1x VRAM)",
                     s);
            check(what, h1 != 0 && h1 == h2, 1);
        }
        jb_destroy(soft);
        jb_destroy(jb);
    }

    /* PAL 256 and 512 display heights parity between software and Vulkan. */
    {
        jb_config cs;
        const uint8_t *fs, *fv;
        int ws = 0, hs = 0, wv = 0, hv = 0;

        memset(&cs, 0, sizeof cs);
        cs.scale = 2;
        soft = jb_create(&cs, NULL);
        c = config(2, 1);
        jb = jb_create(&c, &r);
        if (soft != NULL && jb != NULL) {
            jb_vram_fill(soft, 0, 0, 320, 511, JB_RGB(40, 80, 120));
            jb_vram_fill(jb, 0, 0, 320, 511, JB_RGB(40, 80, 120));
            jb_vram_fill(soft, 16, 240, 64, 16, JB_RGB(255, 0, 0));
            jb_vram_fill(jb, 16, 240, 64, 16, JB_RGB(255, 0, 0));
            jb_gp1(soft, 0x03000000u);
            jb_gp1(jb, 0x03000000u);
            jb_gp1(soft, 0x08000009u);
            jb_gp1(jb, 0x08000009u);
            jb_gp1(soft, 0x07000000u | 0x23u | (0x123u << 10));
            jb_gp1(jb, 0x07000000u | 0x23u | (0x123u << 10));
            fs = jb_frame(soft, &ws, &hs);
            fv = jb_frame(jb, &wv, &hv);
            check("PAL 256 2x Vulkan == software",
                  fs != NULL && fv != NULL && ws == 640 && hs == 512 && wv == 640 && hv == 512 &&
                      memcmp(fs, fv, (size_t)ws * (size_t)hs * 4) == 0,
                  1);
            jb_gp1(soft, 0x0800002du);
            jb_gp1(jb, 0x0800002du);
            fs = jb_frame(soft, &ws, &hs);
            fv = jb_frame(jb, &wv, &hv);
            check("PAL 512 2x Vulkan == software",
                  fs != NULL && fv != NULL && ws == 640 && hs == 1024 && wv == 640 &&
                      hv == 1024 && memcmp(fs, fv, (size_t)ws * (size_t)hs * 4) == 0,
                  1);
        }
        jb_destroy(soft);
        jb_destroy(jb);
    }
}

static void alloc_in_turn(long made);

static void vulkan(const char *device, const char *said)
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
            if (said != NULL && s == 1 && forced) {
                snprintf(what, sizeof what, "%dx %s: said \"%s\"", s, mode, said);
                check(what, has(said), 1);
            }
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

    pipeline_cache_and_extras();
    alloc_in_turn(made);
}

/* Every host allocation of jb_create at 1x (made of them, with config()'s
   named device) failing in turn: out of memory, forced or not, until there
   is a Vulkan context; never a fallback, and every allocation freed. */
static void alloc_in_turn(long made)
{
    char what[400];

    printf("jb_create on Vulkan%s%s: %ld host allocations\n", named != NULL ? ", device " : "",
           named != NULL ? named : "", made);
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

/* ------------------------------------------------------------------------ */
/* Devices */

enum { MAX_DEVICES = 16 };

/* jb_vulkan's preference among types, lower first (jitterbug_vk.h). */
static int type_rank(int type)
{
    switch (type) {
    case JB_VULKAN_TYPE_DISCRETE: return 0;
    case JB_VULKAN_TYPE_INTEGRATED: return 1;
    case JB_VULKAN_TYPE_VIRTUAL: return 2;
    case JB_VULKAN_TYPE_CPU: return 3;
    default: return 4;
    }
}

static int same_device(const jb_vulkan_device *a, const jb_vulkan_device *b)
{
    return strcmp(a->name, b->name) == 0 && strcmp(a->id, b->id) == 0 && a->index == b->index &&
           a->type == b->type && a->vendor_id == b->vendor_id && a->device_id == b->device_id &&
           a->usable == b->usable && strcmp(a->unusable, b->unusable) == 0 &&
           a->max_scale == b->max_scale && a->preferred == b->preferred;
}

static int lowercase_hex(const char *s, size_t n)
{
    for (size_t i = 0; i < n; ++i)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f')))
            return 0;
    return s[n] == '\0';
}

/* The devices there are, all of them in list[], checked; their number. */
static int list_devices(jb_vulkan_device *list)
{
    jb_vulkan_device few[2];
    jb_result r = JB_OK;
    int n, m, preferred = -1, best = -1;

    n = jb_vulkan_devices(NULL, 0, &r);
    check("devices counted: JB_OK", r, JB_OK);
    check("devices counted: some", n >= 1, 1);
    if (n < 1)
        return 0;
    check("devices: no more than the test holds", n <= MAX_DEVICES, 1);
    memset(list, 0x55, sizeof *list * MAX_DEVICES);
    m = jb_vulkan_devices(list, MAX_DEVICES, &r);
    check("devices listed: JB_OK", r, JB_OK);
    check("devices listed: as many as counted", m, n);
    n = n < MAX_DEVICES ? n : MAX_DEVICES;
    for (int i = 0; i < n; ++i) {
        const jb_vulkan_device *d = &list[i];
        char what[400];

        printf("device %d: %s, id %s, type %d, %04x:%04x, %s%s%s, max scale %d%s\n", d->index,
               d->name, d->id, d->type, (unsigned)d->vendor_id, (unsigned)d->device_id,
               d->usable ? "usable" : "lacks ", d->unusable, "", d->max_scale,
               d->preferred ? ", preferred" : "");
        snprintf(what, sizeof what, "device %d: its index", i);
        check(what, d->index, i);
        snprintf(what, sizeof what, "device %d: named", i);
        check(what, d->name[0] != '\0' && memchr(d->name, '\0', sizeof d->name) != NULL, 1);
        snprintf(what, sizeof what, "device %d: a type", i);
        check(what, d->type >= JB_VULKAN_TYPE_OTHER && d->type <= JB_VULKAN_TYPE_CPU, 1);
        snprintf(what, sizeof what, "device %d: usable or why not", i);
        check(what, d->unusable != NULL && (d->usable != 0) == (d->unusable[0] == '\0'), 1);
        snprintf(what, sizeof what, "device %d: max_scale", i);
        check(what, d->max_scale, d->usable ? 8 : 0);
        snprintf(what, sizeof what, "device %d: an id of 32 lowercase hexadecimal digits", i);
        check(what, lowercase_hex(d->id, 32) || (!d->usable && d->id[0] == '\0'), 1);
        if (d->preferred) {
            snprintf(what, sizeof what, "device %d: preferred alone", i);
            check(what, preferred, -1);
            preferred = i;
        }
        if (d->usable && (best < 0 || type_rank(d->type) < type_rank(list[best].type)))
            best = i;
    }
    check("devices: the preferred one is the first usable of the best type", preferred, best);

    /* Fewer than there are: the first ones, the same, and the count. */
    memset(few, 0x55, sizeof few);
    m = jb_vulkan_devices(few, 1, &r);
    check("devices, capacity 1: all counted", m == n && r == JB_OK, 1);
    check("devices, capacity 1: the first", same_device(&few[0], &list[0]), 1);
    check("devices, capacity 1: no more written",
          few[1].index == 0x55555555 && few[1].max_scale == 0x55555555, 1);
    few[0].index = 0x12345;
    m = jb_vulkan_devices(few, 0, &r);
    check("devices, capacity 0: counted", m == n && r == JB_OK, 1);
    check("devices, capacity 0: nothing written", few[0].index, 0x12345);
    devices_arguments();
    return n;
}

/*
 * A context with config()'s named device, forced and with the fallback:
 * on Vulkan on device want (its index, and the description the list gave
 * it), or for want -1 none (JB_ERROR_UNSUPPORTED, saying that no device
 * matches; the software backend with the fallback). Every allocation
 * freed each time.
 */
/* What on_device wants the log to say when no context is on the device. */
static const char *refusal = "no suitable Vulkan device matches";

static void on_device(const char *how, const jb_vulkan_device *list, int want)
{
    char what[400];

    for (int forced = 1; forced >= 0; --forced) {
        jb_config c = config(1, forced);
        jb_result r = JB_OK;
        jb_context *jb;
        jb_vulkan_device got;
        const char *mode = forced ? "forced" : "fallback";

        logged[0] = '\0';
        jb = jb_create(&c, &r);
        if (want < 0) {
            snprintf(what, sizeof what, "%s, %s: %s", how, mode,
                     forced ? "unsupported" : "the software backend");
            check(what, forced ? jb == NULL && r == JB_ERROR_UNSUPPORTED
                               : jb != NULL && jb_backend(jb) == JB_BACKEND_SOFTWARE,
                  1);
            snprintf(what, sizeof what, "%s, %s: said why (%s)", how, mode, refusal);
            check(what, has(refusal), 1);
            if (jb != NULL) {
                snprintf(what, sizeof what, "%s, %s", how, mode);
                no_context_device(what, jb);
            }
        } else {
            snprintf(what, sizeof what, "%s, %s: on Vulkan", how, mode);
            check(what, jb != NULL && jb_backend(jb) == JB_BACKEND_VULKAN, 1);
            memset(&got, 0, sizeof got);
            snprintf(what, sizeof what, "%s, %s: its device said", how, mode);
            check(what, jb_vulkan_context_device(jb, &got), jb != NULL ? JB_OK
                                                                       : JB_ERROR_UNSUPPORTED);
            snprintf(what, sizeof what, "%s, %s: device %d (%s), as listed (got %d, %s)", how,
                     mode, want, list[want].name, got.index, got.id);
            check(what, same_device(&got, &list[want]), 1);
            snprintf(what, sizeof what, "%s, %s: device NULL", how, mode);
            check(what, jb_vulkan_context_device(jb, NULL), JB_ERROR_INVALID_ARGUMENT);
            snprintf(what, sizeof what, "%s, %s: named so", how, mode);
            check(what, jb != NULL && strstr(jb_backend_name(jb), list[want].name) != NULL, 1);
        }
        jb_destroy(jb);
        snprintf(what, sizeof what, "%s, %s: memory freed", how, mode);
        check(what, mem.live, 0);
    }
}

/* The first device whose name contains part, or -1 (the name rule). */
static int by_name(const jb_vulkan_device *list, int n, const char *part)
{
    for (int i = 0; i < n; ++i)
        if (strstr(list[i].name, part) != NULL)
            return i;
    return -1;
}

static int has_id(const jb_vulkan_device *list, int n, const char *id)
{
    for (int i = 0; i < n; ++i)
        if (strcmp(list[i].id, id) == 0)
            return 1;
    return 0;
}

/* The host allocations a forced jb_create at 1x with config()'s named
   device makes, the context destroyed again; 0 for no context. */
static long allocations(void)
{
    jb_config c = config(1, 1);
    jb_context *jb;
    long made;

    mem.made = 0;
    mem.left = -1;
    jb = jb_create(&c, NULL);
    made = jb != NULL ? mem.made : 0;
    jb_destroy(jb);
    return made;
}

/*
 * The devices on the tests' device (DEVICE, part of its name; or any,
 * when none has it): the list, and contexts on a device chosen by
 * jb_config.backend_device in every form it takes. With env, the test's
 * environment sets JB_VULKAN_DEVICE to a device that is not there, which
 * the field must win over.
 */
static void devices(const char *device, int env)
{
    static jb_vulkan_device list[MAX_DEVICES];
    const char *var = getenv("JB_VULKAN_DEVICE");
    char text[64], id_upper[33], id_long[40];
    int n = list_devices(list), target = -1, k, shared = 0;
    long made;

    if (n == 0)
        return;
    for (int i = 0; i < n && target < 0; ++i)
        if (list[i].usable && strstr(list[i].name, device) != NULL)
            target = i;
    for (int i = 0; i < n && target < 0; ++i)
        if (list[i].usable)
            target = i;
    check("devices: a usable one", target >= 0, 1);
    if (target < 0)
        return;
    printf("choosing device %d (%s)%s\n", target, list[target].name,
           env ? ", JB_VULKAN_DEVICE naming none" : "");

    /* By id, either case (ambiguous, so unsupported, where another row has
       the same id); by index; by name. */
    for (int i = 0; i < n; ++i)
        shared += list[target].id[0] != '\0' && strcmp(list[i].id, list[target].id) == 0;
    if (shared > 1) {
        printf("device %d's id is shared by %d devices: ambiguous\n", target, shared);
        refusal = "is ambiguous";
    }
    named = list[target].id;
    on_device("by id", list, shared > 1 ? -1 : target);
    for (k = 0; k < 32; ++k)
        id_upper[k] = list[target].id[k] >= 'a' ? (char)(list[target].id[k] - 'a' + 'A')
                                                : list[target].id[k];
    id_upper[32] = '\0';
    named = id_upper;
    on_device("by id in capitals", list, shared > 1 ? -1 : target);
    refusal = "no suitable Vulkan device matches";
    snprintf(text, sizeof text, "%d", target);
    named = text;
    on_device("by index", list, target);
    named = list[target].name;
    k = by_name(list, n, list[target].name);
    on_device("by name", list, list[k].usable ? k : -1);

    /* None of them: an id no device has (all digits, which is not an
       index), one digit more than an id (a part of a name), an index and
       a name there are none of. */
    named = "0123456789abcdef0123456789abcdef";
    if (!has_id(list, n, named))
        on_device("an id no device has", list, -1);
    named = "00000000000000000000000000000000";
    if (!has_id(list, n, named))
        on_device("an id of digits alone", list, -1);
    snprintf(id_long, sizeof id_long, "%s0", list[target].id);
    named = id_long;
    on_device("an id and a digit more", list, -1);
    named = "999";
    on_device("an index there is none at", list, -1);
    named = "no such device";
    on_device("a name no device has", list, -1);

    /* None named (NULL or ""): JB_VULKAN_DEVICE, then the preferred one. */
    for (k = 0; k < 2; ++k) {
        named = k == 0 ? NULL : "";
        snprintf(text, sizeof text, "none named (%s)", k == 0 ? "NULL" : "\"\"");
        if (env) {
            on_device(text, list, -1);
        } else if (var == NULL || var[0] == '\0') {
            int preferred = -1;

            for (int i = 0; i < n; ++i)
                if (list[i].preferred)
                    preferred = i;
            on_device(text, list, preferred);
        }
    }

    /* The allocator still has every allocation with a device named (by
       index, which no other row shares); and naming the device the
       automatic choice makes takes no more of it than that choice. */
    snprintf(text, sizeof text, "%d", target);
    named = text;
    made = allocations();
    check("by index: a context to count allocations of", made > 0, 1);
    if (!env && (var == NULL || var[0] == '\0') && list[target].preferred) {
        long automatic;

        named = NULL;
        automatic = allocations();
        printf("allocations: %ld by index, %ld automatic\n", made, automatic);
        check("named: no more allocations than the automatic choice of it",
              automatic > 0 && made <= automatic, 1);
        named = text;
    }
    alloc_in_turn(made);
    named = NULL;
}

/*
 * A context with config()'s named device, forced and with the fallback:
 * on Vulkan, on device index (named name), preferred or not; or, for
 * index -1, failing with want (JB_ERROR_OUT_OF_MEMORY: never a fallback).
 */
static void context_is(const char *how, int index, const char *name, int preferred,
                       jb_result want)
{
    char what[300];

    for (int forced = 1; forced >= 0; --forced) {
        jb_config c = config(1, forced);
        jb_result r = JB_OK;
        jb_vulkan_device got;
        jb_context *jb;
        const char *mode = forced ? "forced" : "fallback";

        logged[0] = '\0';
        memset(&got, 0, sizeof got);
        jb = jb_create(&c, &r);
        if (index < 0) {
            snprintf(what, sizeof what, "%s, %s: no context, %s", how, mode,
                     jb_result_string(want));
            check(what, jb == NULL && r == want, 1);
        } else {
            snprintf(what, sizeof what, "%s, %s: on Vulkan", how, mode);
            check(what, jb != NULL && jb_backend(jb) == JB_BACKEND_VULKAN, 1);
            snprintf(what, sizeof what, "%s, %s: on device %d (%s), preferred %d (got %d, %s, %d)",
                     how, mode, index, name, preferred, got.index, got.name, got.preferred);
            check(what,
                  jb_vulkan_context_device(jb, &got) == JB_OK && got.index == index &&
                      strcmp(got.name, name) == 0 && got.preferred == preferred && got.usable,
                  1);
        }
        jb_destroy(jb);
        snprintf(what, sizeof what, "%s, %s: memory freed", how, mode);
        check(what, mem.live, 0);
    }
}

static int all_byte(const char *id, const char *byte)
{
    for (int k = 0; k < 32; ++k)
        if (id[k] != byte[k % 2])
            return 0;
    return id[32] == '\0';
}

/*
 * The devices of tests/vk_fake_loader.c (JB_FAKE_DEVICES, set by the
 * test's environment for each scenario), all of them lavapipe underneath:
 *   rank        an integrated GPU listed before a discrete one: the
 *               discrete one is preferred, and chosen with none named
 *   tie         two CPU devices: the first in the loader's order
 *   capacity    the preferred device third: a list of two flags none
 *   unusable    the first device a name matches lacks shaderInt64: that
 *               name is unsupported, not the next device that matches
 *   dup         two devices with one id: the id is ambiguous
 *               (unsupported, the software backend with the fallback),
 *               the index still names each
 *   incomplete  the list grows between count and fill once an instance:
 *               read again, whole
 *   unsettled   it always grows: unsupported, never a short list
 *   unrelated   the first device takes 2^28 queue families to probe,
 *               which the allocator refuses: the second, named by index,
 *               id or name, is still made (not preferred: the ranking
 *               could not be told), a name nothing has is unsupported (so
 *               the fallback applies), and only the automatic choice and
 *               the first device itself are out of memory
 *   vanish      the count says two and the fill gives none (VK_SUCCESS):
 *               no devices, unsupported, and nothing kept (every
 *               allocation freed)
 *   no-destroy  the loader gives no vkDestroyInstance: unsupported, with
 *               no call through NULL
 */
static void fake(const char *scenario)
{
    static jb_vulkan_device list[MAX_DEVICES];
    jb_vulkan_device few[2];
    jb_result r = JB_OK;
    int n;

    named = NULL;
    if (strcmp(scenario, "rank") == 0) {
        n = list_devices(list);
        check("rank: two devices", n, 2);
        check("rank: integrated, then discrete",
              list[0].type == JB_VULKAN_TYPE_INTEGRATED && list[1].type == JB_VULKAN_TYPE_DISCRETE,
              1);
        check("rank: the discrete one preferred", !list[0].preferred && list[1].preferred, 1);
        check("rank: the fake's ids", all_byte(list[0].id, "a1") && all_byte(list[1].id, "a2"), 1);
        on_device("rank, none named", list, 1);
        named = "0";
        on_device("rank, the integrated one by index", list, 0);
    } else if (strcmp(scenario, "tie") == 0) {
        n = list_devices(list);
        check("tie: two devices", n, 2);
        check("tie: the first preferred", list[0].preferred && !list[1].preferred, 1);
        on_device("tie, none named", list, 0);
    } else if (strcmp(scenario, "capacity") == 0) {
        n = list_devices(list);
        check("capacity: three devices", n, 3);
        check("capacity: the third preferred", list[2].preferred, 1);
        memset(few, 0, sizeof few);
        check("capacity: two of three", jb_vulkan_devices(few, 2, &r), 3);
        check("capacity: neither of the two preferred", few[0].preferred || few[1].preferred, 0);
        on_device("capacity, none named", list, 2);
    } else if (strcmp(scenario, "unusable") == 0) {
        n = list_devices(list);
        check("unusable: two devices", n, 2);
        check("unusable: the first lacks shaderInt64",
              !list[0].usable && strcmp(list[0].unusable, "shaderInt64") == 0 &&
                  list[0].max_scale == 0 && !list[0].preferred,
              1);
        check("unusable: the second preferred", list[1].usable && list[1].preferred, 1);
        named = "Fake GPU"; /* both names have it */
        refusal = "lacks shaderInt64";
        on_device("unusable, the first name match", list, -1);
        refusal = "no suitable Vulkan device matches";
        on_device("unusable, the first name match: said", list, -1);
        named = "1";
        on_device("unusable, the second by index", list, 1);
        named = NULL;
        on_device("unusable, none named", list, 1);
    } else if (strcmp(scenario, "dup") == 0) {
        n = list_devices(list);
        check("dup: two devices", n, 2);
        check("dup: one id", strcmp(list[0].id, list[1].id) == 0 && all_byte(list[0].id, "e1"),
              1);
        named = list[0].id;
        refusal = "is ambiguous";
        on_device("dup, by the id", list, -1);
        refusal = "no suitable Vulkan device matches";
        named = "1";
        on_device("dup, the second by index", list, 1);
        named = NULL;
        on_device("dup, none named", list, 0);
    } else if (strcmp(scenario, "incomplete") == 0) {
        n = jb_vulkan_devices(list, MAX_DEVICES, &r);
        check("incomplete: the whole list", n == 2 && r == JB_OK, 1);
        check("incomplete: both rows",
              n == 2 && list[0].index == 0 && list[1].index == 1 && list[1].preferred, 1);
        check("incomplete: counted whole", jb_vulkan_devices(NULL, 0, &r) == 2 && r == JB_OK, 1);
        on_device("incomplete, none named", list, 1);
        named = "1";
        on_device("incomplete, by index", list, 1);
    } else if (strcmp(scenario, "unsettled") == 0) {
        check("unsettled: no list", jb_vulkan_devices(list, MAX_DEVICES, &r), 0);
        check("unsettled: unsupported", r, JB_ERROR_UNSUPPORTED);
        refusal = "kept changing";
        on_device("unsettled, none named", list, -1);
        named = "0";
        on_device("unsettled, by index", list, -1);
    } else if (strcmp(scenario, "unrelated") == 0) {
        named = "1";
        context_is("unrelated, the second by index", 1, "Fake Small", 0, JB_OK);
        named = "a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8a8";
        context_is("unrelated, the second by id", 1, "Fake Small", 0, JB_OK);
        named = "Small";
        context_is("unrelated, the second by name", 1, "Fake Small", 0, JB_OK);
        named = "no such device";
        on_device("unrelated, a name nothing has", list, -1);
        named = NULL;
        context_is("unrelated, none named", -1, "", 0, JB_ERROR_OUT_OF_MEMORY);
        named = "0";
        context_is("unrelated, the first by index", -1, "", 0, JB_ERROR_OUT_OF_MEMORY);
    } else if (strcmp(scenario, "vanish") == 0) {
        check("vanish: counted, none listed", jb_vulkan_devices(list, MAX_DEVICES, &r), 0);
        check("vanish: JB_OK", r, JB_OK);
        refusal = "jitterbug: no Vulkan device";
        on_device("vanish, none named", list, -1);
        named = "0";
        on_device("vanish, by index", list, -1);
    } else if (strcmp(scenario, "no-destroy") == 0) {
        check("no-destroy: no list", jb_vulkan_devices(list, MAX_DEVICES, &r), 0);
        check("no-destroy: unsupported", r, JB_ERROR_UNSUPPORTED);
        refusal = "has no vkDestroyInstance";
        on_device("no-destroy", list, -1);
        check("no-destroy: left, said", has("left as it is (leaked)"), 1);
    } else {
        check("a scenario of the fake loader's", 0, 1);
    }
    named = NULL;
    refusal = "no suitable Vulkan device matches";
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
    {
        jb_vulkan_device list[MAX_DEVICES], dev;
        int n = jb_vulkan_devices(list, MAX_DEVICES, NULL), all2 = n > 0;

        for (int i = 0; i < n && i < MAX_DEVICES; ++i)
            all2 &= !list[i].usable || list[i].max_scale == 2;
        check("listed: each usable device holds 2x at most", all2, 1);
        check("the context's device holds 2x at most",
              jb_vulkan_context_device(jb, &dev) == JB_OK && dev.max_scale == 2, 1);
    }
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
    if ((argc == 3 || argc == 4) && strcmp(argv[1], "unavailable") == 0) {
        unavailable(argv[2], argc == 4 ? argv[3] : NULL);
    } else if ((argc == 3 || argc == 4) && strcmp(argv[1], "vulkan") == 0) {
        vulkan(argv[2], argc == 4 ? argv[3] : NULL);
    } else if ((argc == 3 || (argc == 4 && strcmp(argv[3], "env") == 0)) &&
               strcmp(argv[1], "devices") == 0) {
        devices(argv[2], argc == 4);
    } else if (argc == 3 && strcmp(argv[1], "fake") == 0) {
        fake(argv[2]);
    } else {
        fprintf(stderr, "usage: test_api_backend unavailable TEXT [none|COUNT|lacks:WHAT] | "
                        "vulkan DEVICE [TEXT] | devices DEVICE [env] | fake SCENARIO | limit\n");
        return 2;
    }
    printf("api_backend %s: %d checks, %d failures\n", argv[1], checks, failures);
    return failures != 0;
}
