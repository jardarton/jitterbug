/*
 * The old program of checks.old-binary (docs/testing.md, "ABI checks"): it
 * is built against the baseline release and then run, unchanged, with a
 * later build's shared libraries (tests/abi/old_binary.sh). Strict C99,
 * and C++11 through consumer.cpp.
 *
 *   consumer software|vulkan|fallback|skew --core FILE --vk FILE
 *            --built VERSION --running VERSION --backend VERSION
 *            --files DIR [--print]
 *
 *   software  every scene on the software backend
 *   vulkan    the same on Vulkan, on the device jb_vulkan_devices prefers,
 *             chosen by its id
 *   fallback  no Vulkan to be had (the caller sees to it): how that is
 *             reported, and that backend_fallback gives a context on the
 *             software backend instead (made and destroyed: it draws
 *             nothing)
 *   skew      Vulkan is there, but libjitterbug_vk is of another release
 *             than libjitterbug: the pair must be refused for that reason
 *   --core, --vk   the libjitterbug and libjitterbug_vk this process must
 *             have loaded, as /proc/self/maps names them, and no other
 *   --built, --running, --backend   the versions of the header it was
 *             built with, and of the libjitterbug and the libjitterbug_vk
 *             it runs with
 *   --files   tests/files/expected
 *   --print   print the hashes, as consumer_hashes.h has them
 *
 * Exit status: 0; 1 a check failed; 2 it could not run; 3 other libraries
 * than those named were loaded.
 *
 * What makes it an old program, not only a program:
 *   - Every struct it passes is first filled with 0xA5, then given every
 *     field the baseline's header has, then its padding is filled again,
 *     and 0xA5 follows it in memory. So a field a later library reads,
 *     from padding or past the end, holds garbage, as it may in a real
 *     program that knows nothing of it. (Vertices, matrices and a mesh's
 *     arrays, which have no padding, are only set; the GTE's lamps, an
 *     array, have it between them and not after.)
 *   - Every struct the library fills has 0xA5 after it, which must stay.
 *   - What the library draws and returns is compared with known hashes.
 *
 * The poison relies on a contract newer than the baseline's: that no
 * struct ever gains a field, in its padding or at its end (frozen from
 * 1.0). The 0.9 headers let jb_config and jb_mesh_draw grow, and tell a
 * program to zero them whole; this one does not, on purpose. Otherwise it
 * keeps to the documented contract: its callbacks call nothing of the
 * library, and it uses no pointer after its lifetime.
 */
#include <jitterbug.h>
#include <jitterbug_vk.h>

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------------ */
/* Checks */

static struct {
    const char *where; /* the backend and scene being run */
    int checks, failures, print;
} t;

static int check(const char *what, long long got, long long want)
{
    ++t.checks;
    if (got == want)
        return 1;
    ++t.failures;
    printf("FAIL %s: %s: got %lld, want %lld\n", t.where, what, got, want);
    return 0;
}

/* A call on jb that must return JB_OK; its error's detail when not. */
static int ok(const jb_context *jb, const char *what, jb_result r)
{
    ++t.checks;
    if (r == JB_OK)
        return 1;
    ++t.failures;
    printf("FAIL %s: %s: %s (%s)\n", t.where, what, jb_result_string(r), jb_error_string(jb));
    return 0;
}

static int check_str(const char *what, const char *got, const char *want)
{
    ++t.checks;
    if (got != NULL && strcmp(got, want) == 0)
        return 1;
    ++t.failures;
    printf("FAIL %s: %s: got \"%s\", want \"%s\"\n", t.where, what, got ? got : "(null)", want);
    return 0;
}

static void *need(void *p)
{
    if (p == NULL) {
        printf("%s: out of memory\n", t.where);
        exit(2);
    }
    return p;
}

/* ------------------------------------------------------------------------ */
/* Poison */

enum { POISON = 0xA5, AFTER = 64 };

/* A struct of the library's with poison in it and after it: name.s. */
#define POISONED(type, name)     \
    struct {                     \
        type s;                  \
        unsigned char after[AFTER]; \
    } name;                      \
    memset(&name, POISON, sizeof name)

/* The padding of v (a type) from the end of field to next, or to the end
   of the struct: poisoned again once the fields are set, since a compiler
   may write what it likes there when it stores them. */
#define END_OF(type, v, field) (offsetof(type, field) + sizeof(v).field)
#define PAD(type, v, field, next) \
    memset((char *)&(v) + END_OF(type, v, field), POISON, \
           offsetof(type, next) - END_OF(type, v, field))
#define TAIL(type, v, field) \
    memset((char *)&(v) + END_OF(type, v, field), POISON, sizeof(v) - END_OF(type, v, field))

static void untouched(const char *what, const unsigned char *after)
{
    int i, n = 0;

    for (i = 0; i < AFTER; ++i)
        n += after[i] != POISON;
    check(what, n, 0);
}

/* A pointer the library filled in: neither NULL nor still poison. */
static int points(const char *what, const void *p)
{
    void *poison;

    memset(&poison, POISON, sizeof poison);
    return check(what, p != NULL && p != poison, 1);
}

/* A string the library wrote into an array of n characters: it ends there. */
static int ends(const char *what, const char *s, size_t n)
{
    return check(what, memchr(s, '\0', n) != NULL, 1);
}

/* ------------------------------------------------------------------------ */
/* Hashes: 64-bit FNV-1a */

static uint64_t fnv(uint64_t h, const void *data, size_t n)
{
    const unsigned char *p = (const unsigned char *)data;
    size_t i;

    for (i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

#define FNV_START 14695981039346656037ULL

/* What the baseline draws and returns, from --print: the same on both
   backends. A name listed twice may have either hash: a later release's
   pixels, changed on purpose, beside the baseline's. */
static const struct {
    const char *name;
    uint64_t hash;
} known[] = {
#include "consumer_hashes.h"
};

enum { KNOWN = (int)(sizeof known / sizeof *known) };
static int seen[KNOWN];

static void hash_is(const char *scene, const char *what, uint64_t hash)
{
    char name[64];
    int i, matches = 0;

    snprintf(name, sizeof name, "%s %s", scene, what);
    if (t.print) {
        printf("{\"%s\", 0x%016llxULL},\n", name, (unsigned long long)hash);
        return;
    }
    ++t.checks;
    for (i = 0; i < KNOWN; ++i)
        if (strcmp(known[i].name, name) == 0) {
            seen[i] = 1;
            matches += known[i].hash == hash;
        }
    if (matches > 0)
        return;
    ++t.failures;
    printf("FAIL %s: hash \"%s\": 0x%016llx is not the known one\n", t.where, name,
           (unsigned long long)hash);
}

/* ------------------------------------------------------------------------ */
/* The libraries this process has loaded */

static int loaded(const char *core, const char *vk)
{
    char line[4096];
    int cores = 0, vks = 0, others = 0;
    FILE *f = fopen("/proc/self/maps", "r");

    if (f == NULL) {
        printf("cannot read /proc/self/maps\n");
        return 0;
    }
    while (fgets(line, sizeof line, f) != NULL) {
        char *path = strchr(line, '/'), *name;

        if (path == NULL)
            continue;
        path[strcspn(path, "\n")] = '\0';
        name = strrchr(path, '/') + 1;
        if (strncmp(name, "libjitterbug", 12) != 0)
            continue;
        if (strcmp(path, core) == 0)
            ++cores;
        else if (strcmp(path, vk) == 0)
            ++vks;
        else if (++others)
            printf("loaded: %s\n", path);
    }
    fclose(f);
    if (cores > 0 && vks > 0 && others == 0)
        return 1;
    printf("the wrong libraries are loaded: not %s and %s alone\n", core, vk);
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Callbacks */

typedef struct calls {
    unsigned magic;
    long allocs, frees, live, logs;
    char last[256]; /* the last message, copied: it is the callback's alone */
    const char *versions[2]; /* messages that have both are counted */
    long named;
} calls;

enum { MAGIC = 0x4a42 };

static int bad_user; /* a callback given another pointer than its own */

static void *on_alloc(void *user, size_t size)
{
    calls *c = (calls *)user;
    size_t *p;

    if (c == NULL || c->magic != MAGIC || size == 0) {
        ++bad_user;
        return NULL;
    }
    /* 32 bytes before the block, to know it again. */
    p = (size_t *)malloc(size + 32);
    if (p == NULL)
        return NULL;
    memset(p, POISON, size + 32);
    p[0] = MAGIC;
    ++c->allocs;
    ++c->live;
    return p + 32 / sizeof *p;
}

static void on_free(void *user, void *ptr)
{
    calls *c = (calls *)user;
    size_t *p = (size_t *)ptr;

    if (c == NULL || c->magic != MAGIC || ptr == NULL || p[-(int)(32 / sizeof *p)] != MAGIC) {
        ++bad_user;
        return;
    }
    p -= 32 / sizeof *p;
    p[0] = 0;
    free(p);
    ++c->frees;
    --c->live;
}

static void on_log(void *user, const char *message)
{
    calls *c = (calls *)user;

    if (c == NULL || c->magic != MAGIC || message == NULL) {
        ++bad_user;
        return;
    }
    ++c->logs;
    if (c->versions[0] != NULL)
        c->named += strstr(message, c->versions[0]) != NULL &&
                    strstr(message, c->versions[1]) != NULL;
    snprintf(c->last, sizeof c->last, "%s", message);
}

/* ------------------------------------------------------------------------ */
/* Contexts */

typedef struct run {
    const char *name;
    int scale, width, height, threads, precise, perspective, widescreen;
    int max_primitives, ot_size, geometry, clut_cache_off, frame_alpha, subdivision;
    int frame_width; /* what jb_frame_size gives */
} run;

/* The console's look; and every option away from its default. */
static const run runs[] = {
    {"1x", 1, 320, 240, 1, 0, 0, 0, 0, 0, JB_GEOMETRY_GTE, 0, JB_FRAME_ALPHA_OPAQUE, 0, 320},
    {"2x", 2, 256, 224, 3, 1, 1, 1, 5000, 512, JB_GEOMETRY_FLOAT, 1, JB_FRAME_ALPHA_MASK, 24,
     398},
};

/* Every field of the baseline's jb_config, poison in the padding. */
static void configure(jb_config *cfg, const run *r, calls *c, jb_backend_fn backend, int fallback,
                      const char *device)
{
    memset(c, 0, sizeof *c);
    c->magic = MAGIC;
    memset(cfg, POISON, sizeof *cfg);
    cfg->scale = r->scale;
    cfg->width = r->width;
    cfg->height = r->height;
    cfg->threads = r->threads;
    cfg->precise_vertices = r->precise;
    cfg->perspective_correct = r->perspective;
    cfg->log = on_log;
    cfg->log_user = c;
    cfg->alloc = on_alloc;
    cfg->free = on_free;
    cfg->alloc_user = c;
    cfg->widescreen = r->widescreen;
    cfg->max_primitives = r->max_primitives;
    cfg->ot_size = r->ot_size;
    cfg->geometry = r->geometry;
    cfg->clut_cache_off = r->clut_cache_off;
    cfg->backend = backend;
    cfg->backend_fallback = fallback;
    cfg->backend_device = device;
    cfg->frame_alpha = r->frame_alpha;
    cfg->subdivision = r->subdivision;
    PAD(jb_config, *cfg, clut_cache_off, backend);
    PAD(jb_config, *cfg, backend_fallback, backend_device);
    TAIL(jb_config, *cfg, subdivision);
}

static void destroy(jb_context *jb, const calls *c)
{
    jb_destroy(jb);
    check("allocations not freed", c->live, 0);
    check("allocations made", c->allocs > 0, 1);
    check("callbacks with the wrong pointer", bad_user, 0);
}

/* ------------------------------------------------------------------------ */
/* What is drawn */

enum { SCENE_X = 640, SCENE_W = 256, SCENE_H = 128 };

typedef struct assets {
    jb_texture soft; /* 32 x 32, 15 bits, half its texels semi-transparent */
    jb_texture tile; /* 16 x 16, 4 bits, repeating */
    jb_gte_vec pos[8];
    uint32_t color[8];
    uint8_t uv[16];
    jb_mesh_face face[6];
} assets;

/* 0 when a texture could not be made: there is then nothing to draw with. */
static int make_assets(jb_context *jb, assets *a)
{
    static const int corner[6][4] = {{0, 1, 3, 2}, {5, 4, 6, 7}, {1, 5, 7, 3},
                                     {4, 0, 2, 6}, {2, 3, 7, 6}, {4, 5, 1, 0}};
    static uint16_t soft[32 * 32], palette[16];
    static uint8_t tile[16 * 16];
    int i, k;

    /* The console scene's place in VRAM, kept clear of textures. */
    ok(jb, "jb_vram_reserve", jb_vram_reserve(jb, SCENE_X, 0, SCENE_W, SCENE_H));
    for (i = 0; i < 32 * 32; ++i)
        soft[i] = (uint16_t)(JB_RGB15(4 + i % 27, 4 + i / 32 % 27, 20) |
                             ((i / 4 + i / 128) % 2 ? JB_TEXEL_SEMI : 0));
    for (i = 0; i < 16; ++i)
        palette[i] = (uint16_t)(JB_RGB15(31 - i, 8 + i, 2 * i) | (i % 2 ? JB_TEXEL_SEMI : 0));
    for (i = 0; i < 16 * 16; ++i)
        tile[i] = (uint8_t)((i % 16 + i / 16) % 16);
    {
        POISONED(jb_texture_desc, d);
        POISONED(jb_texture, out);

        d.s.width = d.s.height = 32;
        d.s.depth = JB_TEX_15BIT;
        d.s.texels = soft;
        d.s.palette = NULL;
        d.s.repeat = 0;
        PAD(jb_texture_desc, d.s, depth, texels);
        TAIL(jb_texture_desc, d.s, repeat);
        if (!ok(jb, "jb_texture_create at 15 bits", jb_texture_create(jb, &d.s, &out.s)))
            return 0;
        untouched("after jb_texture", out.after);
        a->soft = out.s;
        check("jb_texture.owner", a->soft.owner == jb, 1);
        check("jb_texture.width", a->soft.width, 32);
        check("jb_texture.height", a->soft.height, 32);
    }
    {
        POISONED(jb_texture_desc, d);
        POISONED(jb_texture, out);

        d.s.width = d.s.height = 16;
        d.s.depth = JB_TEX_4BIT;
        d.s.texels = tile;
        d.s.palette = palette;
        d.s.repeat = 1;
        PAD(jb_texture_desc, d.s, depth, texels);
        TAIL(jb_texture_desc, d.s, repeat);
        if (!ok(jb, "jb_texture_create at 4 bits", jb_texture_create(jb, &d.s, &out.s)))
            return 0;
        untouched("after jb_texture", out.after);
        a->tile = out.s;
        check("jb_texture.repeat", a->tile.repeat != 0, 1);
    }
    /* A cube: an array of each struct a mesh points to. */
    for (i = 0; i < 8; ++i) {
        a->pos[i].x = (int16_t)(i & 1 ? 60 : -60);
        a->pos[i].y = (int16_t)(i & 2 ? 60 : -60);
        a->pos[i].z = (int16_t)(i & 4 ? -60 : 60);
        a->color[i] = JB_RGB(60 + 20 * i, 230 - 20 * i, 90 + 10 * i);
        a->uv[2 * i] = (uint8_t)(i & 1 ? 31 : 0);
        a->uv[2 * i + 1] = (uint8_t)(i & 2 ? 0 : 31);
    }
    for (i = 0; i < 6; ++i) {
        for (k = 0; k < 4; ++k)
            a->face[i].v[k] = (uint16_t)corner[i][k];
        a->face[i].vertices = 4;
        a->face[i].material = (uint16_t)(i % 2);
    }
    return 1;
}

static void set_vertex(jb_vertex *v, int x, int y, uint32_t color, int u, int w)
{
    v->x = x;
    v->y = y;
    v->color = color;
    v->u = u;
    v->v = w;
}

/* One quad, its four vertices of four colours. */
static void set_quad(jb_poly *p, int x, int y, int blend, const jb_texture *texture)
{
    int i;

    p->vertices = 4;
    p->gouraud = 1;
    p->blend = blend;
    p->texture = texture;
    p->raw = 0;
    for (i = 0; i < 4; ++i)
        set_vertex(&p->v[i], x + (i & 1 ? 57 : 0), y + (i & 2 ? 41 : 3 * i),
                   i == 0 ? JB_RGB(200, 90, 30) : i == 1 ? JB_RGB(40, 220, 80)
                   : i == 2 ? JB_RGB(70, 60, 240) : JB_RGB(130, 130, 130),
                   (texture ? texture->u : 0) + (i & 1 ? 31 : 0),
                   (texture ? texture->v : 0) + (i & 2 ? 31 : 0));
    PAD(jb_poly, *p, blend, texture);
    PAD(jb_poly, *p, raw, v);
    TAIL(jb_poly, *p, v);
}

static void set_rect(jb_rect *r, int x, int y, int blend, const jb_texture *texture)
{
    r->x = x;
    r->y = y;
    r->w = texture ? 30 : 40;
    r->h = 24;
    r->color = JB_RGB(90, 140, 110);
    r->blend = blend;
    r->texture = texture;
    r->raw = 0;
    r->u = texture ? texture->u : 0;
    r->v = texture ? texture->v + 31 : 0; /* mirrored: from its last row up */
    r->flip_x = 0;
    r->flip_y = texture != NULL;
    PAD(jb_rect, *r, blend, texture);
    TAIL(jb_rect, *r, flip_y);
}

/* The console level: every kind of primitive in one blend mode, over a
   backdrop, read back from the 1x VRAM. */
static void console_scene(jb_context *jb, const run *r, const assets *a, int blend)
{
    static uint16_t pixels[SCENE_W * SCENE_H];
    char name[32];
    int i, x = SCENE_X, y = 16;

    for (i = 0; i < 8; ++i)
        ok(jb, "jb_vram_fill",
           jb_vram_fill(jb, x, i * 16, SCENE_W, 16, JB_RGB(30 * i, 250 - 25 * i, 100 + 15 * i)));
    ok(jb, "jb_set_draw_area", jb_set_draw_area(jb, x, 0, x + SCENE_W - 1, SCENE_H - 1));
    ok(jb, "jb_set_draw_offset", jb_set_draw_offset(jb, x, 0));
    {
        POISONED(jb_poly, p);
        set_quad(&p.s, 4, y, blend, NULL);
        ok(jb, "jb_prim_poly", jb_prim_poly(jb, &p.s));
    }
    {
        POISONED(jb_poly, p);
        set_quad(&p.s, 68, y, blend, &a->soft);
        ok(jb, "jb_prim_poly with a texture", jb_prim_poly(jb, &p.s));
    }
    {
        POISONED(jb_rect, q);
        set_rect(&q.s, 132, y, blend, NULL);
        ok(jb, "jb_prim_rect", jb_prim_rect(jb, &q.s));
    }
    {
        POISONED(jb_rect, q);
        /* The texture as made by hand: of no context. */
        POISONED(jb_texture, hand);
        hand.s.page_x = a->soft.page_x;
        hand.s.page_y = a->soft.page_y;
        hand.s.depth = a->soft.depth;
        hand.s.clut_x = hand.s.clut_y = 0;
        hand.s.u = a->soft.u;
        hand.s.v = a->soft.v;
        hand.s.width = a->soft.width;
        hand.s.height = a->soft.height;
        hand.s.repeat = 0;
        hand.s.id = 0;
        hand.s.owner = NULL;
        PAD(jb_texture, hand.s, id, owner);
        set_rect(&q.s, 180, y, blend, &hand.s);
        ok(jb, "jb_prim_rect with a texture", jb_prim_rect(jb, &q.s));
    }
    {
        POISONED(jb_line, l);
        l.s.gouraud = 1;
        l.s.blend = blend;
        set_vertex(&l.s.v[0], 4, 70, JB_RGB(255, 200, 0), 0, 0);
        set_vertex(&l.s.v[1], 120, 90, JB_RGB(0, 120, 255), 0, 0);
        ok(jb, "jb_prim_line", jb_prim_line(jb, &l.s));
    }
    {
        POISONED(jb_polyline, l);
        jb_vertex v[4];
        for (i = 0; i < 4; ++i)
            set_vertex(&v[i], 130 + 30 * i, 70 + 20 * (i % 2), JB_RGB(80 * i, 200, 90), 0, 0);
        l.s.gouraud = 0;
        l.s.blend = blend;
        l.s.count = 4;
        l.s.v = v;
        ok(jb, "jb_prim_polyline", jb_prim_polyline(jb, &l.s));
    }
    {
        /* The ordering table: copies of the structs, drawn later. */
        jb_result made = JB_ERROR_UNSUPPORTED;
        jb_ot *ot = jb_ot_create(jb, 16, 8, &made);

        if (ok(jb, "jb_ot_create", made) && ot != NULL) {
            {
                POISONED(jb_poly, p);
                set_quad(&p.s, 20, 80, blend, &a->soft);
                ok(jb, "jb_ot_add_poly", jb_ot_add_poly(ot, 3, &p.s));
            }
            {
                POISONED(jb_rect, q);
                set_rect(&q.s, 40, 90, blend, NULL);
                ok(jb, "jb_ot_add_rect", jb_ot_add_rect(ot, 9, &q.s));
            }
            ok(jb, "jb_ot_draw", jb_ot_draw(jb, ot));
        }
        jb_ot_destroy(ot);
    }
    if (!ok(jb, "jb_vram_read", jb_vram_read(jb, x, 0, SCENE_W, SCENE_H, pixels)))
        return;
    snprintf(name, sizeof name, "console blend %d", blend);
    hash_is(r->name, name, fnv(FNV_START, pixels, sizeof pixels));
}

static void set_vec(jb_vec3 *v, float x, float y, float z)
{
    v->x = x;
    v->y = y;
    v->z = z;
}

static jb_vec3 vec(float x, float y, float z)
{
    jb_vec3 v;

    set_vec(&v, x, y, z);
    return v;
}

static void set_scene(jb_context *jb)
{
    POISONED(jb_camera, cam);
    POISONED(jb_light, light);

    set_vec(&cam.s.eye, 40.0f, 90.0f, 330.0f);
    set_vec(&cam.s.target, 0.0f, 0.0f, 0.0f);
    set_vec(&cam.s.up, 0.0f, 1.0f, 0.0f);
    cam.s.fov_y = 55.0f;
    cam.s.z_near = 20.0f;
    cam.s.z_far = 2000.0f;
    cam.s.projection = 0.0f;
    TAIL(jb_camera, cam.s, projection);
    ok(jb, "jb_set_camera", jb_set_camera(jb, &cam.s));
    set_vec(&light.s.direction, -0.4f, -1.0f, -0.6f);
    light.s.color = JB_RGB(255, 235, 200);
    light.s.intensity = 1.0f;
    TAIL(jb_light, light.s, intensity);
    ok(jb, "jb_set_light", jb_set_light(jb, 0, &light.s));
    ok(jb, "jb_set_ambient", jb_set_ambient(jb, JB_RGB(60, 60, 80)));
    ok(jb, "jb_set_fog", jb_set_fog(jb, JB_RGB(30, 40, 70), 200.0f, 1200.0f));
}

/* The friendly level: every kind of draw in one blend mode. */
static void frame_scene(jb_context *jb, const assets *a, int blend)
{
    int i;

    ok(jb, "jb_begin_frame", jb_begin_frame(jb, JB_RGB(60, 90, 130)));
    ok(jb, "jb_debug_label", jb_debug_label(jb, "backdrop"));
    ok(jb, "jb_set_layer", jb_set_layer(jb, JB_LAYER_BACKGROUND));
    {
        POISONED(jb_poly, p);
        set_quad(&p.s, 10, 60, JB_BLEND_NONE, NULL);
        p.s.v[1].x = p.s.v[3].x = 240;
        p.s.v[2].y = p.s.v[3].y = 200;
        ok(jb, "jb_draw_poly", jb_draw_poly(jb, &p.s));
    }
    ok(jb, "jb_set_layer", jb_set_layer(jb, JB_LAYER_OVERLAY));
    ok(jb, "jb_debug_label", jb_debug_label(jb, "cube"));
    {
        struct {
            jb_material m[2];
            unsigned char after[AFTER];
        } mat;
        POISONED(jb_mesh, mesh);
        POISONED(jb_mesh_draw, draw);
        jb_mat4 model = jb_mat4_trs(vec(-30.0f, 10.0f, 0.0f),
                                    vec(0.3f, 0.7f + 0.2f * (float)blend, 0.1f),
                                    vec(1.0f, 1.25f, 1.0f));

        memset(&mat, POISON, sizeof mat);
        for (i = 0; i < 2; ++i) {
            mat.m[i].texture = i ? &a->soft : NULL;
            mat.m[i].color = JB_RGB(150, 100 + 60 * i, 90);
            mat.m[i].blend = blend;
            mat.m[i].unlit = i;
            mat.m[i].raw = 0;
            mat.m[i].double_sided = 1;
            TAIL(jb_material, mat.m[i], double_sided);
        }
        mesh.s.vertex_count = 8;
        mesh.s.positions = a->pos;
        mesh.s.normals = NULL;
        mesh.s.colors = a->color;
        mesh.s.uv = a->uv;
        mesh.s.face_count = 6;
        mesh.s.faces = a->face;
        mesh.s.material_count = 2;
        mesh.s.materials = mat.m;
        PAD(jb_mesh, mesh.s, vertex_count, positions);
        PAD(jb_mesh, mesh.s, face_count, faces);
        PAD(jb_mesh, mesh.s, material_count, materials);
        draw.s.mesh = &mesh.s;
        draw.s.model = &model;
        draw.s.depth_bias = 4.0f;
        draw.s.tint = JB_RGB(128, 120, 140);
        draw.s.subdivision = 32;
        TAIL(jb_mesh_draw, draw.s, subdivision);
        ok(jb, "jb_draw_mesh_ex", jb_draw_mesh_ex(jb, &draw.s));
        model = jb_mat4_translate(90.0f, -20.0f, -60.0f);
        ok(jb, "jb_draw_mesh", jb_draw_mesh(jb, &mesh.s, &model));
    }
    ok(jb, "jb_debug_label", jb_debug_label(jb, NULL));
    {
        POISONED(jb_billboard, b);
        POISONED(jb_vec3, sort);
        b.s.texture = &a->soft;
        set_vec(&b.s.position, 60.0f, 50.0f, 40.0f);
        b.s.width = 70.0f;
        b.s.height = 50.0f;
        b.s.u = 4;
        b.s.v = 2;
        b.s.tw = 20;
        b.s.th = 24;
        b.s.tint = JB_RGB(120, 128, 150);
        b.s.blend = blend;
        b.s.raw = 0;
        b.s.depth_bias = 1.0f;
        set_vec(&sort.s, 60.0f, 0.0f, 80.0f);
        b.s.sort_point = &sort.s;
        PAD(jb_billboard, b.s, depth_bias, sort_point);
        ok(jb, "jb_draw_billboard", jb_draw_billboard(jb, &b.s));
    }
    {
        POISONED(jb_line3d, l);
        set_vec(&l.s.a, -120.0f, -40.0f, 60.0f);
        set_vec(&l.s.b, 130.0f, 80.0f, -90.0f);
        l.s.color_a = JB_RGB(250, 60, 60);
        l.s.color_b = JB_RGB(60, 250, 60);
        l.s.blend = blend;
        l.s.depth_bias = -2.0f;
        TAIL(jb_line3d, l.s, depth_bias);
        ok(jb, "jb_draw_line3d", jb_draw_line3d(jb, &l.s));
    }
    {
        POISONED(jb_sprite, s);
        s.s.texture = &a->tile;
        s.s.x = 12;
        s.s.y = 150;
        s.s.w = 90;
        s.s.h = 30;
        s.s.u = 3;
        s.s.v = 1;
        s.s.tint = JB_RGB(140, 128, 100);
        s.s.blend = blend;
        s.s.flip_x = 0;
        s.s.flip_y = 0;
        s.s.raw = 0;
        s.s.src_w = 0;
        s.s.src_h = 0;
        TAIL(jb_sprite, s.s, src_h);
        ok(jb, "jb_draw_sprite", jb_draw_sprite(jb, &s.s));
    }
    {
        POISONED(jb_rect, q);
        set_rect(&q.s, 150, 170, blend, NULL);
        ok(jb, "jb_draw_rect", jb_draw_rect(jb, &q.s));
    }
    {
        POISONED(jb_line, l);
        l.s.gouraud = 0;
        l.s.blend = blend;
        set_vertex(&l.s.v[0], 5, 5, JB_RGB(255, 255, 255), 0, 0);
        set_vertex(&l.s.v[1], 240, 25, JB_RGB(0, 0, 0), 0, 0);
        ok(jb, "jb_draw_line", jb_draw_line(jb, &l.s));
    }
    ok(jb, "jb_draw_text", jb_draw_text(jb, 8, 8, JB_RGB(255, 255, 0), "an old program"));
    ok(jb, "jb_draw_text_blended",
       jb_draw_text_blended(jb, 8, 24, JB_RGB(0, 200, 255), blend, "blended"));
}

/* ------------------------------------------------------------------------ */
/* What the library fills: every field, so one that moved shows. Fields are
   hashed one by one, never the padding between them. */

static uint64_t hash_int(uint64_t h, long long v)
{
    return fnv(h, &v, sizeof v);
}

/* The counts of the frame of frame_scene in JB_BLEND_ADD, with refusal in
   it. Exactly, where what a field means and the calls made settle it;
   within its meaning, where it depends on how the library cuts and sorts
   (how many records a shape takes, say), which a release may change. */
static void stats(const jb_stats *s, const run *r)
{
    const int records = r->max_primitives ? r->max_primitives : JB_DEFAULT_MAX_PRIMITIVES;
    const int buckets = r->ot_size ? r->ot_size : JB_DEFAULT_OT_SIZE;
    int i;

    check("jb_stats.frame", s->frame, JB_BLEND_ADD + 1);
    check("jb_stats.device_lost", s->device_lost, 0);
    /* Ten draws, each with something in view, and the refused one. */
    check("jb_stats.draws", s->draws, 11);
    check("jb_stats.draws_recorded", s->draws_recorded, 10);
    check("jb_stats.draws_refused", s->draws_refused, 1);
    check("jb_stats.console_draws", s->console_draws, 0);
    check("jb_stats.refused", s->refused, 1);
    for (i = 0; i < JB_STATS_RESULTS; ++i)
        check("jb_stats.refused_results", s->refused_results[i], i == JB_ERROR_INVALID_ARGUMENT);
    check("jb_stats.first_refused_result", s->first_refused_result, JB_ERROR_INVALID_ARGUMENT);
    if (ends("jb_stats.first_refused_function", s->first_refused_function,
             sizeof s->first_refused_function))
        check_str("jb_stats.first_refused_function", s->first_refused_function,
                  "jb_draw_sprite");
    if (ends("jb_stats.first_refused_detail", s->first_refused_detail,
             sizeof s->first_refused_detail))
        check("jb_stats.first_refused_detail", s->first_refused_detail[0] != '\0', 1);
    /* Two cubes, double-sided and wholly in view. */
    check("jb_stats.faces", s->faces, 12);
    check("jb_stats.culled_back", s->culled_back, 0);
    check("jb_stats.culled_near", s->culled_near, 0);
    check("jb_stats.culled_far", s->culled_far, 0);
    check("jb_stats.culled_outside", s->culled_outside, 0);
    check("jb_stats.dropped_full", s->dropped_full, 0);
    check("jb_stats.empty", s->empty >= 0, 1);
    check("jb_stats.faces_recorded and empty", (long long)s->faces_recorded + s->empty, s->faces);
    check("jb_stats.faces_clipped", s->faces_clipped, 0);
    /* Edges far longer than the thresholds. */
    check("jb_stats.faces_subdivided",
          s->faces_subdivided > 0 && s->faces_subdivided <= s->faces_recorded, 1);
    /* Wholly in view too. */
    check("jb_stats.billboards_clipped", s->billboards_clipped, 0);
    check("jb_stats.lines3d_clipped", s->lines3d_clipped, 0);
    check("jb_stats.records_limit", s->records_limit, records);
    check("jb_stats.records", s->records <= s->records_limit, 1);
    check("jb_stats.records, by layer",
          (long long)s->records_background + s->records_scene + s->records_overlay, s->records);
    /* At least one for each draw or face recorded. */
    check("jb_stats.records_background", s->records_background >= 1, 1);
    check("jb_stats.records_scene", s->records_scene >= (long long)s->faces_recorded + 2, 1);
    check("jb_stats.records_overlay", s->records_overlay >= 5, 1);
    check("jb_stats.buckets", s->buckets, buckets);
    /* The cubes are far apart in depth. */
    check("jb_stats.bucket_nearest and bucket_farthest",
          0 <= s->bucket_nearest && s->bucket_nearest < s->bucket_farthest &&
              s->bucket_farthest < s->buckets,
          1);
}

static uint64_t hash_projection(const jb_projection *p)
{
    const float f[] = {p->camera.eye.x, p->camera.eye.y, p->camera.eye.z, p->camera.target.x,
                       p->camera.target.y, p->camera.target.z, p->camera.up.x, p->camera.up.y,
                       p->camera.up.z, p->camera.fov_y, p->camera.z_near, p->camera.z_far,
                       p->camera.projection};
    const int v[] = {p->geometry, p->width, p->height, p->scale, p->frame_width, p->frame_height,
                     p->subpixel};
    const double d[] = {p->h, p->center_x, p->center_y, p->pixel_offset, p->clip_near,
                        p->clip_far, p->gte_scale};
    uint64_t h = fnv(FNV_START, p->view.m, sizeof p->view.m);

    h = fnv(h, p->proj.m, sizeof p->proj.m);
    h = fnv(h, p->proj_zo.m, sizeof p->proj_zo.m);
    h = fnv(h, f, sizeof f);
    h = fnv(h, v, sizeof v);
    return fnv(h, d, sizeof d);
}

/* A refused call: its result, detail, message and place in the counts. */
static void refusal(jb_context *jb, const calls *c)
{
    long logs = c->logs;
    const char *detail = NULL;

    check("jb_draw_sprite with NULL", jb_draw_sprite(jb, NULL), JB_ERROR_INVALID_ARGUMENT);
    check("messages for it", c->logs - logs, 1);
    check_str("the message", c->last, jb_error_string(jb));
    check("it names the call", strncmp(c->last, "jb_draw_sprite", 14), 0);
    check("jb_check", jb_check(jb, &detail), JB_ERROR_INVALID_ARGUMENT);
    check("jb_check's detail", detail != NULL && detail[0] != '\0', 1);
    check("jb_check again", jb_check(jb, NULL), JB_OK);
}

/* What the debug records of a frame say of it, for its jb_stats. */
typedef struct tally {
    long long faces, clipped, subdivided, lines_clipped, records, scene_records;
    int nearest, farthest, split; /* split: a face in more than one bucket */
} tally;

static void described(jb_context *jb, const run *r, tally *sum)
{
    uint64_t h = FNV_START;
    uint32_t id, count = jb_debug_record_count(jb);
    int labelled = 0;

    memset(sum, 0, sizeof *sum);
    sum->nearest = sum->farthest = -1;
    for (id = 1; id <= count; ++id) {
        POISONED(jb_debug_draw, d);

        if (!ok(jb, "jb_debug_record", jb_debug_record(jb, id, &d.s)))
            return;
        untouched("after jb_debug_draw", d.after);
        check("jb_debug_draw.id", d.s.id, id);
        if (d.s.label != NULL && !points("jb_debug_draw.label", d.s.label))
            return;
        if (d.s.label != NULL) {
            labelled += strcmp(d.s.label, "cube") == 0;
            h = fnv(h, d.s.label, strlen(d.s.label));
        }
        h = hash_int(h, d.s.kind);
        h = hash_int(h, d.s.bucket);
        h = hash_int(h, d.s.otz);
        h = fnv(h, &d.s.depth_bias, sizeof d.s.depth_bias);
        h = hash_int(h, d.s.face);
        h = hash_int(h, d.s.flags);
        h = hash_int(h, d.s.layer);
        check("jb_debug_draw.records", d.s.records >= 1, 1); /* as jb_stats' */
        sum->records += d.s.records;
        if (d.s.kind == JB_DEBUG_MESH_FACE) {
            ++sum->faces;
            sum->clipped += (d.s.flags & JB_DEBUG_CLIPPED) != 0;
            sum->subdivided += (d.s.flags & JB_DEBUG_SUBDIVIDED) != 0;
            sum->split |= (d.s.flags & JB_DEBUG_BUCKETS) != 0;
        }
        if (d.s.kind == JB_DEBUG_LINE3D)
            sum->lines_clipped += (d.s.flags & JB_DEBUG_CLIPPED) != 0;
        if (d.s.layer == -1) {
            sum->scene_records += d.s.records;
            if (sum->nearest < 0 || d.s.bucket < sum->nearest)
                sum->nearest = d.s.bucket;
            if (d.s.bucket > sum->farthest)
                sum->farthest = d.s.bucket;
        }
    }
    check("faces labelled \"cube\"", labelled, 12);
    hash_is(r->name, "debug records", h);
}

/* The counts of the frame described: what its debug records add up to,
   however many records a shape takes. */
static void stats_described(const jb_stats *s, const tally *sum)
{
    check("jb_stats.faces_recorded, described", s->faces_recorded, sum->faces);
    check("jb_stats.faces_clipped, described", s->faces_clipped, sum->clipped);
    check("jb_stats.faces_subdivided, described", s->faces_subdivided, sum->subdivided);
    check("jb_stats.lines3d_clipped, described", s->lines3d_clipped, sum->lines_clipped);
    check("jb_stats.records, described", s->records, sum->records);
    check("jb_stats.records_scene, described", s->records_scene, sum->scene_records);
    /* A face in more than one bucket is described by its first. */
    if (sum->split) {
        check("jb_stats.bucket_nearest, described", s->bucket_nearest <= sum->nearest, 1);
        check("jb_stats.bucket_farthest, described", s->bucket_farthest >= sum->farthest, 1);
    } else {
        check("jb_stats.bucket_nearest, described", s->bucket_nearest, sum->nearest);
        check("jb_stats.bucket_farthest, described", s->bucket_farthest, sum->farthest);
    }
}

/* frame_scene in each blend mode, taken through frames in flight, two at a
   time, with depths and then with IDs: the bytes jb_frame gave (frames). */
static void in_flight(jb_context *jb, const run *r, const assets *a, const uint64_t *frames)
{
    const int width = r->frame_width * r->scale, height = r->height * r->scale;
    const size_t n = (size_t)width * (size_t)height;
    int blend = JB_BLEND_NONE, taken = 0, pending = 0;
    tally sum;

    check("jb_frame_pending at first", jb_frame_pending(jb), 0);
    check("jb_frame_ready with none pending", jb_frame_ready(jb), 0);
    while (taken <= JB_BLEND_QUARTER) {
        POISONED(jb_frame_result, f);
        int ready;

        if (blend <= JB_BLEND_QUARTER && pending < JB_FRAMES_IN_FLIGHT) {
            if (blend == JB_BLEND_SUB)
                ok(jb, "jb_set_debug_ids", jb_set_debug_ids(jb, 1));
            frame_scene(jb, a, blend);
            ok(jb, "jb_end_frame", jb_end_frame(jb));
            if (blend == JB_BLEND_SUB)
                described(jb, r, &sum);
            if (!ok(jb, "jb_frame_submit", jb_frame_submit(jb, JB_SUBMIT_DEPTH | JB_SUBMIT_IDS)))
                return;
            ++blend;
            ++pending;
            check("jb_frame_pending after jb_frame_submit", jb_frame_pending(jb), pending);
            continue;
        }
        ready = jb_frame_ready(jb);
        check("jb_frame_ready", ready == 0 || ready == 1, 1);
        if (!ok(jb, "jb_frame_get", jb_frame_get(jb, &f.s)))
            return;
        --pending;
        check("jb_frame_pending after jb_frame_get", jb_frame_pending(jb), pending);
        untouched("after jb_frame_result", f.after);
        check("jb_frame_result.number", f.s.number, taken + 1);
        check("jb_frame_result.device_lost", f.s.device_lost, 0);
        if (!check("jb_frame_result.width", f.s.width, width) ||
            !check("jb_frame_result.height", f.s.height, height) ||
            !points("jb_frame_result.rgba", f.s.rgba) ||
            !points("jb_frame_result.stats", f.s.stats) ||
            !points("jb_frame_result.projection", f.s.projection))
            return;
        check("the frame in flight is jb_frame's",
              fnv(FNV_START, f.s.rgba, n * 4) == frames[taken], 1);
        check("jb_frame_result.stats", f.s.stats->frame, JB_BLEND_QUARTER + 2 + taken);
        if (taken == JB_BLEND_SUB)
            stats_described(f.s.stats, &sum);
        check("jb_frame_result.projection", f.s.projection->frame_width, width);
        if (taken < JB_BLEND_SUB) {
            points("jb_frame_result.depth", f.s.depth);
            check("jb_frame_result.ids", f.s.ids == NULL, 1);
        } else {
            check("jb_frame_result.depth", f.s.depth == NULL, 1);
            if (points("jb_frame_result.ids", f.s.ids) && taken == JB_BLEND_SUB)
                hash_is(r->name, "ids", fnv(FNV_START, f.s.ids, n * sizeof *f.s.ids));
        }
        ++taken;
    }
}

/* Every scene on jb: drawn, taken with jb_frame, and again through frames
   in flight. It ends at a call that fails to give what the rest needs. */
static void scenes(jb_context *jb, const run *r, const calls *c)
{
    static assets a;
    const int width = r->frame_width * r->scale, height = r->height * r->scale;
    const size_t n = (size_t)width * (size_t)height;
    uint64_t frames[JB_BLEND_QUARTER + 1];
    int blend, w = 0, h = 0;

    if (!make_assets(jb, &a))
        return;
    set_scene(jb);
    if (!ok(jb, "jb_frame_size", jb_frame_size(jb, &w, &h)))
        return;
    check("the frame's width", w, r->frame_width);
    check("the frame's height", h, r->height);
    for (blend = JB_BLEND_NONE; blend <= JB_BLEND_QUARTER; ++blend)
        console_scene(jb, r, &a, blend);

    ok(jb, "jb_set_depth_export", jb_set_depth_export(jb, 1));
    for (blend = JB_BLEND_NONE; blend <= JB_BLEND_QUARTER; ++blend) {
        const uint8_t *rgba;
        const float *depth;
        char name[32];

        frame_scene(jb, &a, blend);
        if (blend == JB_BLEND_ADD)
            refusal(jb, c);
        ok(jb, "jb_end_frame", jb_end_frame(jb));
        rgba = jb_frame(jb, &w, &h);
        if (!check("jb_frame", rgba != NULL && w == width && h == height, 1))
            return;
        frames[blend] = fnv(FNV_START, rgba, n * 4);
        snprintf(name, sizeof name, "frame blend %d", blend);
        hash_is(r->name, name, frames[blend]);
        depth = jb_frame_depth(jb, &w, &h);
        if (!check("jb_frame_depth", depth != NULL && w == width && h == height, 1))
            return;
        if (blend == JB_BLEND_NONE)
            hash_is(r->name, "depth", fnv(FNV_START, depth, n * sizeof *depth));
        if (blend == JB_BLEND_ADD) {
            POISONED(jb_stats, s);
            POISONED(jb_projection, p);

            if (!ok(jb, "jb_frame_stats", jb_frame_stats(jb, &s.s)))
                return;
            untouched("after jb_stats", s.after);
            stats(&s.s, r);
            if (!ok(jb, "jb_frame_projection", jb_frame_projection(jb, &p.s)))
                return;
            untouched("after jb_projection", p.after);
            check("jb_projection.scale", p.s.scale, r->scale);
            check("jb_projection.geometry", p.s.geometry, r->geometry);
            hash_is(r->name, "projection", hash_projection(&p.s));
        }
    }
    in_flight(jb, r, &a, frames);
}

/* ------------------------------------------------------------------------ */
/* Maths and the GTE: structs passed and returned by value, and arrays */

static void maths(jb_context *jb, const run *r)
{
    jb_vec3 cross = jb_vec3_cross(vec(1.0f, 0.0f, 0.0f), vec(0.0f, 1.0f, 0.0f));
    jb_mat4 view = jb_mat4_look_at(vec(3.0f, 4.0f, 9.0f), vec(0.0f, 1.0f, 0.0f),
                                   vec(0.0f, 1.0f, 0.0f));
    jb_mat4 model = jb_mat4_trs(vec(1.0f, 2.0f, 3.0f), vec(0.1f, 0.2f, 0.3f),
                                vec(2.0f, 3.0f, 4.0f));
    jb_mat4 both = jb_mat4_mul(&view, &model);
    jb_vec3 p = jb_mat4_transform_point(&both, vec(0.5f, -0.25f, 8.0f));
    jb_vec3 n = jb_vec3_normalize(p);
    float dot = jb_vec3_dot(vec(1.0f, 2.0f, 3.0f), vec(4.0f, 5.0f, 6.0f));
    uint64_t h = fnv(FNV_START, both.m, sizeof both.m);
    jb_gte_vec v[5];
    jb_gte_lamp lamps[2];
    uint32_t sxy[5], rgb[5], flag[2];
    uint16_t sz[5];
    int i;

    check("jb_vec3_cross", cross.x == 0.0f && cross.y == 0.0f && cross.z == 1.0f, 1);
    check("jb_vec3_dot", dot == 32.0f, 1);
    h = fnv(h, &p.x, sizeof p.x);
    h = fnv(h, &p.y, sizeof p.y);
    h = fnv(h, &p.z, sizeof p.z);
    h = fnv(h, &n.x, sizeof n.x);
    h = fnv(h, &n.y, sizeof n.y);
    h = fnv(h, &n.z, sizeof n.z);
    hash_is(r->name, "maths", h);

    for (i = 0; i < 5; ++i) {
        v[i].x = (int16_t)(700 * i - 1500);
        v[i].y = (int16_t)(900 - 400 * i);
        v[i].z = (int16_t)(300 * i);
    }
    memset(lamps, POISON, sizeof lamps);
    for (i = 0; i < 2; ++i) {
        lamps[i].x = (int16_t)(i ? -2896 : 0);
        lamps[i].y = (int16_t)(i ? 2896 : -4096);
        lamps[i].z = 0;
        lamps[i].color = i ? JB_RGB(40, 90, 200) : JB_RGB(250, 180, 90);
        PAD(jb_gte_lamp, lamps[i], z, color);
    }
    {
        POISONED(jb_gte_matrix, m);

        jb_gte_rotation_matrix(200, 500, 90, &m.s);
        untouched("after jb_gte_matrix", m.after);
        ok(jb, "jb_gte_set_matrix", jb_gte_set_matrix(jb, JB_GTE_ROTATION, &m.s));
    }
    ok(jb, "jb_gte_set_vector", jb_gte_set_vector(jb, JB_GTE_TRANSLATION, 10, -20, 6000));
    ok(jb, "jb_gte_write", jb_gte_write(jb, JB_GTE_H, 300));
    ok(jb, "jb_gte_write", jb_gte_write(jb, JB_GTE_OFX, 160u << 16));
    ok(jb, "jb_gte_write", jb_gte_write(jb, JB_GTE_OFY, 120u << 16));
    if (!ok(jb, "jb_gte_project", jb_gte_project(jb, v, 5, sxy, sz, &flag[0])))
        return;
    h = fnv(FNV_START, sxy, sizeof sxy);
    h = fnv(h, sz, sizeof sz);
    ok(jb, "jb_gte_set_lights", jb_gte_set_lights(jb, lamps, 2, JB_RGB(20, 20, 30)));
    if (!ok(jb, "jb_gte_light",
            jb_gte_light(jb, JB_GTE_LIGHT_NC, v, 5, JB_RGB(128, 128, 128), rgb, &flag[1])))
        return;
    h = fnv(h, rgb, sizeof rgb);
    h = fnv(h, flag, sizeof flag);
    hash_is(r->name, "gte", h);
}

/* ------------------------------------------------------------------------ */
/* The baseline's texture and mesh files */

static unsigned char *read_file(const char *dir, const char *name, size_t *size)
{
    char path[1024];
    unsigned char *data = (unsigned char *)need(malloc(1 << 20));
    FILE *f;

    snprintf(path, sizeof path, "%s/%s", dir, name);
    f = fopen(path, "rb");
    if (f == NULL) {
        printf("cannot read %s\n", path);
        exit(2);
    }
    *size = fread(data, 1, 1 << 20, f);
    fclose(f);
    return data;
}

/* The texture file parsed and loaded; 0 when either failed. */
static int texture_file(jb_context *jb, const unsigned char *data, size_t size, jb_texture *rocks)
{
    int palettes = -1;
    POISONED(jb_texture_desc, d);
    POISONED(jb_texture, out);

    if (!ok(jb, "jb_texture_parse", jb_texture_parse(jb, data, size, &d.s, &palettes)))
        return 0;
    untouched("after jb_texture_desc", d.after);
    check("jb_texture_desc.depth", d.s.depth, JB_TEX_8BIT);
    check("palettes", palettes, 1);
    if (!ok(jb, "jb_texture_load_mem", jb_texture_load_mem(jb, data, size, &out.s)))
        return 0;
    untouched("after jb_texture", out.after);
    check("the texture's size is its file's",
          out.s.width == d.s.width && out.s.height == d.s.height, 1);
    *rocks = out.s;
    return 1;
}

static void mesh_file(jb_context *jb, const run *r, const unsigned char *data, size_t size,
                      const jb_texture *rocks)
{
    const int width = r->frame_width * r->scale, height = r->height * r->scale;
    jb_mat4 model = jb_mat4_rotate_y(0.6f);
    const uint8_t *rgba;
    int w = 0, h = 0;
    POISONED(jb_mesh, box);

    if (!ok(jb, "jb_mesh_load_mem", jb_mesh_load_mem(jb, data, size, rocks, 1, &box.s)))
        return;
    untouched("after jb_mesh", box.after);
    check("jb_mesh.vertex_count", box.s.vertex_count, 29);
    check("jb_mesh.face_count", box.s.face_count, 9);
    check("jb_mesh.material_count", box.s.material_count, 2);
    ok(jb, "jb_begin_frame", jb_begin_frame(jb, JB_RGB(10, 20, 30)));
    ok(jb, "jb_draw_mesh of a file", jb_draw_mesh(jb, &box.s, &model));
    ok(jb, "jb_end_frame", jb_end_frame(jb));
    rgba = jb_frame(jb, &w, &h);
    if (check("jb_frame", rgba != NULL && w == width && h == height, 1))
        hash_is(r->name, "files", fnv(FNV_START, rgba, (size_t)w * (size_t)h * 4));
    ok(jb, "jb_mesh_destroy", jb_mesh_destroy(jb, &box.s));
}

static void files(jb_context *jb, const run *r, const char *dir)
{
    size_t texture_size, mesh_size;
    unsigned char *texture_data = read_file(dir, "rocks8.jbt", &texture_size);
    unsigned char *mesh_data = read_file(dir, "box.jbm", &mesh_size);
    jb_texture rocks;

    if (texture_file(jb, texture_data, texture_size, &rocks))
        mesh_file(jb, r, mesh_data, mesh_size, &rocks);
    free(texture_data);
    free(mesh_data);
}

/* ------------------------------------------------------------------------ */
/* Vulkan: finding it, choosing a device, and doing without */

enum { DEVICES = 8 };

typedef struct device_list {
    jb_vulkan_device d[DEVICES];
    unsigned char after[AFTER];
} device_list;

/* The devices there are, each field; the preferred one, or -1. */
static int devices(device_list *list)
{
    const unsigned char *bytes = (const unsigned char *)list;
    jb_result r = JB_ERROR_UNSUPPORTED;
    int i, n, preferred = -1;
    size_t k, dirty = 0;

    n = jb_vulkan_devices(NULL, 0, &r);
    if (!check("jb_vulkan_devices, counting", r, JB_OK) ||
        !check("devices", n >= 1 && n < DEVICES, 1))
        return -1;
    memset(list, POISON, sizeof *list);
    if (!check("jb_vulkan_devices", jb_vulkan_devices(list->d, DEVICES, &r), n) ||
        !check("jb_vulkan_devices' result", r, JB_OK))
        return -1;
    for (k = offsetof(device_list, d) + (size_t)n * sizeof(jb_vulkan_device); k < sizeof *list; ++k)
        dirty += bytes[k] != POISON;
    check("written past the last device", (long long)dirty, 0);
    for (i = 0; i < n; ++i) {
        const jb_vulkan_device *d = &list->d[i];

        if (!ends("jb_vulkan_device.name", d->name, sizeof d->name) ||
            !ends("jb_vulkan_device.id", d->id, sizeof d->id) ||
            !points("jb_vulkan_device.unusable", d->unusable))
            return -1;
        check("jb_vulkan_device.name", d->name[0] != '\0', 1);
        check("jb_vulkan_device.id", (long long)strlen(d->id), 32);
        check("jb_vulkan_device.index", d->index, i);
        check("jb_vulkan_device.type", d->type, JB_VULKAN_TYPE_CPU);
        check("jb_vulkan_device.vendor_id", d->vendor_id != 0 && d->vendor_id != 0xa5a5a5a5u, 1);
        check("jb_vulkan_device.usable", d->usable, 1);
        check_str("jb_vulkan_device.unusable", d->unusable, "");
        check("jb_vulkan_device.max_scale", d->max_scale, 8);
        check("jb_vulkan_device.preferred", d->preferred == 0 || d->preferred == 1, 1);
        if (d->preferred)
            preferred = i;
    }
    check("a preferred device", preferred >= 0, 1);
    return preferred;
}

static void on_device(const jb_context *jb, const jb_vulkan_device *want)
{
    POISONED(jb_vulkan_device, d);

    if (!ok(jb, "jb_vulkan_context_device", jb_vulkan_context_device(jb, &d.s)))
        return;
    untouched("after jb_vulkan_device", d.after);
    if (!ends("its name", d.s.name, sizeof d.s.name) || !ends("its id", d.s.id, sizeof d.s.id))
        return;
    check_str("its name", d.s.name, want->name);
    check_str("its id", d.s.id, want->id);
    check("its index", d.s.index, want->index);
    check("its type", d.s.type, want->type);
    check("its vendor_id", d.s.vendor_id, want->vendor_id);
    check("its device_id", d.s.device_id, want->device_id);
    check("its usable", d.s.usable, want->usable);
    check("its max_scale", d.s.max_scale, want->max_scale);
    check("its preferred", d.s.preferred, want->preferred);
    check("jb_backend_name", strstr(jb_backend_name(jb), want->name) != NULL, 1);
}

/* A Vulkan backend that cannot be had: refused, with the reason logged, or
   with backend_fallback a context on the software backend, which is not
   drawn with. device: the one to ask for, or NULL. backend and running:
   where the reason must be that the two libraries are of these two
   releases, which a message must name; else NULL. */
static void without_vulkan(const char *device, const char *backend, const char *running)
{
    const run *r = &runs[0];
    jb_result result = JB_OK;
    jb_context *jb;
    calls c;
    POISONED(jb_config, cfg);
    POISONED(jb_vulkan_device, d);

    configure(&cfg.s, r, &c, jb_vulkan, 0, device);
    c.versions[0] = backend;
    c.versions[1] = running;
    jb = jb_create(&cfg.s, &result);
    check(backend ? "a context on a backend of another release" : "a context on Vulkan",
          jb != NULL, 0);
    check("jb_create's result", result, JB_ERROR_UNSUPPORTED);
    check("the reason is logged", backend ? c.named > 0 : c.logs > 0, 1);
    jb_destroy(jb);
    check("allocations left", c.live, 0);

    configure(&cfg.s, r, &c, jb_vulkan, 1, device);
    c.versions[0] = backend;
    c.versions[1] = running;
    jb = jb_create(&cfg.s, &result);
    if (!check("jb_create's result with backend_fallback", result, JB_OK) ||
        !check("a context with backend_fallback", jb != NULL, 1))
        return;
    check("jb_backend", jb_backend(jb), JB_BACKEND_SOFTWARE);
    check_str("jb_backend_name", jb_backend_name(jb), "software");
    check("the reason is logged", backend ? c.named > 0 : c.logs > 0, 1);
    check("jb_vulkan_context_device", jb_vulkan_context_device(jb, &d.s), JB_ERROR_UNSUPPORTED);
    destroy(jb, &c);
}

/* ------------------------------------------------------------------------ */

/* The two runs, on software or on the device named. */
static void draw_all(const jb_vulkan_device *device, const char *dir)
{
    size_t i;

    for (i = 0; i < sizeof runs / sizeof *runs; ++i) {
        const run *r = &runs[i];
        jb_result result = JB_ERROR_UNSUPPORTED;
        jb_context *jb;
        calls c;
        POISONED(jb_config, cfg);

        configure(&cfg.s, r, &c, device ? jb_vulkan : NULL, 0, device ? device->id : NULL);
        jb = jb_create(&cfg.s, &result);
        if (!check("jb_create's result", result, JB_OK) ||
            !check("a context", jb != NULL, 1)) {
            printf("%s: no context at %s: %s\n", t.where, r->name, c.last);
            continue;
        }
        /* It is only read by jb_create. */
        memset(&cfg, POISON, sizeof cfg);
        check("jb_backend", jb_backend(jb), device ? JB_BACKEND_VULKAN : JB_BACKEND_SOFTWARE);
        if (device != NULL)
            on_device(jb, device);
        maths(jb, r);
        scenes(jb, r, &c);
        files(jb, r, dir);
        check("jb_check", jb_check(jb, NULL), JB_OK);
        destroy(jb, &c);
    }
    for (i = 0; !t.print && i < (size_t)KNOWN; ++i)
        if (!seen[i]) {
            ++t.failures;
            printf("FAIL %s: hash \"%s\" was never compared\n", t.where, known[i].name);
        }
}

static const char *option(int argc, char **argv, const char *name)
{
    int i;

    for (i = 2; i + 1 < argc; ++i)
        if (strcmp(argv[i], name) == 0)
            return argv[i + 1];
    printf("consumer: %s is needed (the top of tests/abi/consumer.c)\n", name);
    exit(2);
}

int main(int argc, char **argv)
{
    char built[32];
    const char *mode = argc > 1 ? argv[1] : "";
    const char *core = option(argc, argv, "--core"), *vk = option(argc, argv, "--vk");
    const char *dir = option(argc, argv, "--files");

    t.where = mode;
    t.print = strcmp(argv[argc - 1], "--print") == 0;
    if (!loaded(core, vk))
        return 3;
    snprintf(built, sizeof built, "%d.%d.%d", JB_VERSION_MAJOR, JB_VERSION_MINOR,
             JB_VERSION_PATCH);
    check_str("the header's version", built, option(argc, argv, "--built"));
    check_str("jb_version_string", jb_version_string(), option(argc, argv, "--running"));
    snprintf(built, sizeof built, "%u.%u.%u", jb_version() >> 16, jb_version() >> 8 & 0xffu,
             jb_version() & 0xffu);
    check_str("jb_version", built, option(argc, argv, "--running"));

    if (strcmp(mode, "software") == 0) {
        jb_result r = JB_ERROR_UNSUPPORTED;
        jb_context *jb = jb_create(NULL, &r);

        check("jb_create(NULL)", jb != NULL && r == JB_OK, 1);
        jb_destroy(jb);
        draw_all(NULL, dir);
    } else if (strcmp(mode, "vulkan") == 0) {
        static device_list list;
        int preferred = devices(&list);

        without_vulkan("no device has this name", NULL, NULL);
        if (preferred >= 0)
            draw_all(&list.d[preferred], dir);
    } else if (strcmp(mode, "fallback") == 0) {
        jb_result r = JB_OK;
        POISONED(jb_vulkan_device, d);

        check("jb_vulkan_devices", jb_vulkan_devices(&d.s, 1, &r), 0);
        check("jb_vulkan_devices' result", r, JB_ERROR_UNSUPPORTED);
        without_vulkan(NULL, NULL, NULL);
    } else if (strcmp(mode, "skew") == 0) {
        /* A usable device, so the refusal is not for want of Vulkan. */
        static device_list list;
        const char *backend = option(argc, argv, "--backend");
        const char *running = option(argc, argv, "--running");
        int preferred = devices(&list);

        check("the libraries are of two releases", strcmp(backend, running) != 0, 1);
        if (preferred >= 0)
            without_vulkan(list.d[preferred].id, backend, running);
    } else {
        printf("consumer: software, vulkan, fallback or skew, not \"%s\"\n", mode);
        return 2;
    }
    printf("%s %s: built with %s, running with %s: %d checks, %d failures\n", argv[0], mode,
           option(argc, argv, "--built"), jb_version_string(), t.checks, t.failures);
    return t.failures != 0;
}
