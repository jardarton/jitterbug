/*
 * api_inflight: frames in flight (jb_frame_submit, jb_frame_get,
 * jb_frame_pending, jb_frame_ready) through <jitterbug.h> alone, on the
 * backend jb_create gives: registered as it is (the software backend) and
 * with jb_create forced onto Vulkan (vk_force.c). Self-checking, no
 * stored hashes: every frame taken in flight is compared with what the
 * synchronous calls give on a twin context.
 *
 *   misuse      jb NULL, out NULL, flags outside JB_SUBMIT_*, a get with
 *               none pending (out all zero), a third submit with two
 *               pending: JB_ERROR_INVALID_ARGUMENT, latched, nothing
 *               submitted or taken; pending and ready counts throughout
 *   twins       two contexts given the same calls at 1x, 2x, 3x and 8x
 *               (--short: 1x and 3x), 1 and 4 threads: one takes each
 *               frame with jb_frame, jb_frame_depth or jb_frame_ids,
 *               jb_frame_stats and jb_frame_projection, the other with
 *               jb_frame_submit, two in flight, taking each one frame
 *               later; between the submit and the get come a load over
 *               the frame shown, the frame alpha mode, widescreen, a
 *               change of scale and back, jb_frame, jb_frame_depth and
 *               jb_frame_ids called, depth export off and on, debug IDs
 *               on and off, a 24-bit display, a display moved and
 *               disabled, GP1(00h), and a submit during a frame; every
 *               result (pixels, size, depths, IDs, stats, projection,
 *               number, device_lost) equal byte for byte to the twin's
 *   held        the memory of the frame jb_frame_get returned last is not
 *               written by the submits after it (two pending) until the
 *               next jb_frame_get
 *   one         one in flight, taken at once (submit, get): the same
 *   console     a console-level program (GP0, no friendly frame): the
 *               same, stats all of no frame
 *   teardown    jb_destroy with 0, 1 and 2 frames pending (the sanitizer
 *               builds see leaks)
 *   memory      the context's allocator failing each allocation of a
 *               submit in turn: JB_ERROR_OUT_OF_MEMORY, nothing pending,
 *               then the same submit taking the frame as ever
 */
#include "api_test.h"

enum { FRAMES = 20, MAXQ = 4 };

static jb_context *make_cfg(int scale, int threads, const jb_config *base)
{
    jb_config c;

    if (base != NULL)
        c = *base;
    else
        memset(&c, 0, sizeof c);
    c.scale = scale;
    c.threads = threads;
    c.widescreen = 1;
    return must_create(&c);
}

/* ------------------------------------------------------------------------ */
/* A friendly frame, moving with t */

static const jb_gte_vec quad_pos[4] = {
    {-200, -200, 0}, {200, -200, 0}, {200, 200, 0}, {-200, 200, 0}};
static const jb_mesh_face quad_face[1] = {{{0, 1, 2, 3}, 4, 0}};

static void quad(jb_context *jb, float x, float z, float size, uint32_t color, int blend)
{
    jb_mat4 t = jb_mat4_translate(x, 0.0f, z), s = jb_mat4_scale(size, size, 1.0f);
    jb_mat4 model = jb_mat4_mul(&t, &s);
    jb_material m;
    jb_mesh mesh;

    memset(&m, 0, sizeof m);
    m.color = color;
    m.blend = blend;
    m.unlit = 1;
    m.double_sided = 1;
    memset(&mesh, 0, sizeof mesh);
    mesh.vertex_count = 4;
    mesh.positions = quad_pos;
    mesh.face_count = 1;
    mesh.faces = quad_face;
    mesh.material_count = 1;
    mesh.materials = &m;
    jb_draw_mesh(jb, &mesh, &model);
}

static void scene(jb_context *jb, int t)
{
    jb_rect r;
    jb_line3d ln;
    jb_camera cam;

    memset(&cam, 0, sizeof cam);
    cam.eye.x = (float)(t % 7) * 15.0f;
    cam.target.x = cam.eye.x;
    cam.target.z = -1.0f;
    check("camera", jb_set_camera(jb, &cam), JB_OK);
    jb_begin_frame(jb, JB_RGB(10 + t, 20, 30));
    memset(&r, 0, sizeof r);
    jb_set_layer(jb, JB_LAYER_BACKGROUND);
    r.x = 5 * t;
    r.w = 40;
    r.h = 40;
    r.color = JB_RGB(0, 200, 0);
    jb_draw_rect(jb, &r);
    jb_set_layer(jb, JB_LAYER_OVERLAY);
    quad(jb, (float)(t * 13 % 200) - 100.0f, -1000.0f, 0.5f, JB_RGB(200, 100, 50),
         JB_BLEND_NONE);
    quad(jb, -60.0f, -600.0f - (float)t * 10.0f, 0.1f, JB_RGB(50, 100, 250), JB_BLEND_HALF);
    memset(&ln, 0, sizeof ln);
    ln.a.x = -300.0f;
    ln.a.y = -100.0f + (float)t;
    ln.a.z = -500.0f;
    ln.b.x = 300.0f;
    ln.b.y = -100.0f;
    ln.b.z = -1500.0f;
    ln.color_a = ln.color_b = JB_RGB(255, 255, 0);
    jb_draw_line3d(jb, &ln);
    r.y = 200 - t;
    r.x = 300 - 3 * t;
    r.w = 30;
    r.h = 30;
    r.color = JB_RGB(255, 0, 255);
    jb_draw_rect(jb, &r);
    jb_end_frame(jb);
}

/* ------------------------------------------------------------------------ */
/* What the synchronous calls give, kept for comparison */

typedef struct {
    uint8_t *rgba;
    int w, h;
    uint32_t *plane; /* depth bits or IDs */
    int zw, zh, kind; /* 0 none, 1 depth, 2 IDs */
    jb_stats stats;
    jb_projection proj;
    int proj_ok;
    uint32_t number;
} expect;

typedef struct {
    jb_context *sync, *fly;
    expect q[MAXQ];
    int head, count;
    uint32_t number;
    const char *where;
} twins;

static void expect_free(expect *e)
{
    free(e->rgba);
    free(e->plane);
    memset(e, 0, sizeof *e);
}

/* The frame now: the synchronous twin's taken and kept, the other's
   submitted. */
static void take(twins *tw, unsigned flags)
{
    expect *e = &tw->q[(tw->head + tw->count) % MAXQ];
    const uint8_t *f;
    const void *z = NULL;

    f = jb_frame(tw->sync, &e->w, &e->h);
    e->rgba = must_alloc((size_t)e->w * e->h * 4);
    if (f != NULL)
        memcpy(e->rgba, f, (size_t)e->w * e->h * 4);
    e->kind = 0;
    if (flags & JB_SUBMIT_DEPTH) {
        z = jb_frame_depth(tw->sync, &e->zw, &e->zh);
        e->kind = z != NULL ? 1 : 0;
    }
    if (z == NULL && (flags & JB_SUBMIT_IDS)) {
        z = jb_frame_ids(tw->sync, &e->zw, &e->zh);
        e->kind = z != NULL ? 2 : 0;
    }
    if (z != NULL) {
        e->plane = must_alloc((size_t)e->zw * e->zh * 4);
        memcpy(e->plane, z, (size_t)e->zw * e->zh * 4);
    }
    memset(&e->stats, 0, sizeof e->stats);
    jb_frame_stats(tw->sync, &e->stats);
    memset(&e->proj, 0, sizeof e->proj);
    e->proj_ok = jb_frame_projection(tw->sync, &e->proj) == JB_OK;
    e->number = ++tw->number;
    ++tw->count;
    if (!check("jb_frame_submit", jb_frame_submit(tw->fly, flags), JB_OK)) {
        printf("  (%s: %s)\n", tw->where, jb_error_string(tw->fly));
        --tw->count;
        --tw->number;
        expect_free(e);
    }
}

/* The oldest frame in flight, compared with its twin's; *got its result. */
static void get(twins *tw, jb_frame_result *got)
{
    expect *e = &tw->q[tw->head];
    jb_frame_result r;
    int before = api_t.failures;

    if (!check("jb_frame_get", jb_frame_get(tw->fly, &r), JB_OK) || tw->count == 0)
        return;
    check("get: width", r.width, e->w);
    check("get: height", r.height, e->h);
    check("get: pixels",
          r.rgba != NULL && r.width == e->w && r.height == e->h &&
              memcmp(r.rgba, e->rgba, (size_t)e->w * e->h * 4) == 0,
          1);
    check("get: depth", r.depth != NULL, e->kind == 1);
    check("get: ids", r.ids != NULL, e->kind == 2);
    if (e->kind != 0) {
        const void *z = e->kind == 1 ? (const void *)r.depth : (const void *)r.ids;

        check("get: plane", z != NULL && memcmp(z, e->plane, (size_t)e->zw * e->zh * 4) == 0, 1);
    }
    check("get: stats", r.stats != NULL && memcmp(r.stats, &e->stats, sizeof e->stats) == 0, 1);
    check("get: projection", r.projection != NULL, e->proj_ok);
    if (e->proj_ok && r.projection != NULL)
        check("get: projection's fields",
              memcmp(r.projection, &e->proj, sizeof e->proj) == 0, 1);
    check("get: number", (long long)r.number, (long long)e->number);
    check("get: device_lost", r.device_lost, 0);
    if (api_t.failures > before)
        printf("  (%s: frame %u)\n", tw->where, (unsigned)e->number);
    expect_free(e);
    tw->head = (tw->head + 1) % MAXQ;
    --tw->count;
    if (got != NULL)
        *got = r;
}

/* ------------------------------------------------------------------------ */
/* Calls made on both twins */

static void both_gp1(twins *tw, uint32_t w)
{
    jb_gp1(tw->sync, w);
    jb_gp1(tw->fly, w);
}

static void both_load(twins *tw, int x, int y, int w, int h, uint16_t v)
{
    uint16_t *px = must_alloc((size_t)w * h * 2);
    int i;

    for (i = 0; i < w * h; ++i)
        px[i] = (uint16_t)(v + i * 7);
    jb_vram_load(tw->sync, x, y, w, h, px);
    jb_vram_load(tw->fly, x, y, w, h, px);
    free(px);
}

/* What comes between frame t's submit and the get of the frame before:
   none of it may change a frame in flight. */
static void between(twins *tw, int t, int scale)
{
    int w, h;

    switch (t) {
    case 2: /* over the frame shown, and everywhere else */
        both_load(tw, 0, 0, 512, 256, 0x1234);
        both_load(tw, 0, 240, 427, 240, 0x4321);
        break;
    case 3:
        jb_set_frame_alpha(tw->sync, JB_FRAME_ALPHA_MASK);
        jb_set_frame_alpha(tw->fly, JB_FRAME_ALPHA_MASK);
        break;
    case 4:
        jb_set_widescreen(tw->sync, 1);
        jb_set_widescreen(tw->fly, 1);
        break;
    case 5:
        check("scale", jb_set_scale(tw->sync, scale == 1 ? 2 : 1), JB_OK);
        check("scale", jb_set_scale(tw->fly, scale == 1 ? 2 : 1), JB_OK);
        break;
    case 6: /* the synchronous calls on the twin in flight: no change */
        jb_frame(tw->fly, &w, &h);
        jb_frame_depth(tw->fly, &w, &h);
        jb_frame_ids(tw->fly, &w, &h);
        check("scale back", jb_set_scale(tw->sync, scale), JB_OK);
        check("scale back", jb_set_scale(tw->fly, scale), JB_OK);
        break;
    case 7:
        jb_set_depth_export(tw->sync, 0);
        jb_set_depth_export(tw->fly, 0);
        break;
    case 8:
        jb_set_debug_ids(tw->sync, 1);
        jb_set_debug_ids(tw->fly, 1);
        break;
    case 9:
        jb_set_depth_export(tw->sync, 1);
        jb_set_depth_export(tw->fly, 1);
        break;
    case 10:
        jb_set_debug_ids(tw->sync, 0);
        jb_set_debug_ids(tw->fly, 0);
        jb_set_widescreen(tw->sync, 0);
        jb_set_widescreen(tw->fly, 0);
        break;
    case 11:
        both_gp1(tw, 0x08000011u); /* 320 x 240, 24-bit */
        break;
    case 12:
        both_gp1(tw, 0x08000001u);
        both_gp1(tw, 0x05000000u | 64u | 100u << 10); /* moved */
        break;
    case 13:
        both_gp1(tw, 0x03000001u); /* disabled */
        break;
    case 14:
        both_gp1(tw, 0x00000000u); /* reset: disabled, 256 x 240 */
        jb_set_frame_alpha(tw->sync, JB_FRAME_ALPHA_OPAQUE);
        jb_set_frame_alpha(tw->fly, JB_FRAME_ALPHA_OPAQUE);
        break;
    case 15:
        both_gp1(tw, 0x03000000u);
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------------ */

static void misuse(void)
{
    jb_context *jb = make_cfg(1, 1, NULL);
    jb_frame_result r;
    int i;

    memset(&r, 0xff, sizeof r);
    check("submit NULL", jb_frame_submit(NULL, 0), JB_ERROR_INVALID_ARGUMENT);
    check("get NULL", jb_frame_get(NULL, &r), JB_ERROR_INVALID_ARGUMENT);
    check("get NULL: zeroed", r.rgba == NULL && r.width == 0 && r.stats == NULL, 1);
    check("pending NULL", jb_frame_pending(NULL), 0);
    check("ready NULL", jb_frame_ready(NULL), 0);
    check("get out NULL", jb_frame_get(jb, NULL), JB_ERROR_INVALID_ARGUMENT);
    check("latched", jb_check(jb, NULL), JB_ERROR_INVALID_ARGUMENT);
    memset(&r, 0xff, sizeof r);
    check("get none", jb_frame_get(jb, &r), JB_ERROR_INVALID_ARGUMENT);
    check("get none: zeroed", r.rgba == NULL && r.width == 0 && r.number == 0, 1);
    check("get none: latched", jb_check(jb, NULL), JB_ERROR_INVALID_ARGUMENT);
    check("pending 0", jb_frame_pending(jb), 0);
    check("ready 0", jb_frame_ready(jb), 0);
    check("flags", jb_frame_submit(jb, 4), JB_ERROR_INVALID_ARGUMENT);
    check("flags: latched", jb_check(jb, NULL), JB_ERROR_INVALID_ARGUMENT);
    check("flags: nothing pending", jb_frame_pending(jb), 0);
    scene(jb, 0);
    check("submit 1", jb_frame_submit(jb, 0), JB_OK);
    check("pending 1", jb_frame_pending(jb), 1);
    check("submit 2", jb_frame_submit(jb, JB_SUBMIT_DEPTH | JB_SUBMIT_IDS), JB_OK);
    check("pending 2", jb_frame_pending(jb), JB_FRAMES_IN_FLIGHT);
    check("submit 3", jb_frame_submit(jb, 0), JB_ERROR_INVALID_ARGUMENT);
    check("submit 3: latched", jb_check(jb, NULL), JB_ERROR_INVALID_ARGUMENT);
    check("submit 3: still 2", jb_frame_pending(jb), 2);
    for (i = 0; i < 1000000 && !jb_frame_ready(jb); ++i)
        ;
    for (i = 1; i <= 2; ++i) {
        int w = 0, h = 0;

        check("get", jb_frame_get(jb, &r), JB_OK);
        check("get: number", (long long)r.number, i);
        jb_frame(jb, &w, &h);
        check("get: jb_frame's size", r.width == w && r.height == h && w > 0, 1);
        check("get: no depth (off)", r.depth == NULL && r.ids == NULL, 1);
        check("get: stats", r.stats != NULL && r.stats->frame == 1, 1);
        check("get: projection", r.projection != NULL && r.projection->frame_width == w, 1);
        check("get: drawn", r.device_lost, 0);
    }
    check("pending 0 again", jb_frame_pending(jb), 0);
    check("no error", jb_check(jb, NULL), JB_OK);
    jb_destroy(jb);
}

/* The frame jb_frame_get returned last and a copy of its pixels: no
   submit after it may write them (the header's promise). */
typedef struct {
    jb_frame_result r;
    uint8_t *copy;
    size_t bytes;
} held;

static void held_check(const held *h)
{
    if (h->copy != NULL)
        check("held: unchanged by the submits after it", memcmp(h->r.rgba, h->copy, h->bytes),
              0);
}

/* The oldest frame in flight taken when the loop takes it: with two
   pending, or at once with one in flight. */
static void maybe_get(twins *tw, held *h, int one)
{
    if (tw->count < 2 && !(one && tw->count > 0))
        return;
    get(tw, &h->r);
    free(h->copy);
    h->copy = NULL;
    if (h->r.rgba != NULL) {
        h->bytes = (size_t)h->r.width * h->r.height * 4;
        h->copy = must_alloc(h->bytes);
        memcpy(h->copy, h->r.rgba, h->bytes);
    }
}

/* The twins at scale, the frames taken as the loop in the header takes
   them (two in flight), or one at a time (one). */
static void twins_run(int scale, int threads, int one)
{
    twins tw;
    held hd;
    char where[96];
    int t;

    memset(&tw, 0, sizeof tw);
    memset(&hd, 0, sizeof hd);
    snprintf(where, sizeof where, "%dx, %d threads, %s", scale, threads,
             one ? "one in flight" : "two in flight");
    tw.where = where;
    tw.sync = make_cfg(scale, threads, NULL);
    tw.fly = make_cfg(scale, threads, NULL);
    jb_set_widescreen(tw.sync, 0);
    jb_set_widescreen(tw.fly, 0);
    check("depth on", jb_set_depth_export(tw.sync, 1), JB_OK);
    check("depth on", jb_set_depth_export(tw.fly, 1), JB_OK);
    for (t = 0; t < FRAMES; ++t) {
        scene(tw.sync, t);
        scene(tw.fly, t);
        if (t == 16) {
            /* a submit during a frame: the display as it is (the frame
               before), as jb_frame gives it then */
            jb_begin_frame(tw.sync, JB_RGB(1, 2, 3));
            jb_begin_frame(tw.fly, JB_RGB(1, 2, 3));
            take(&tw, JB_SUBMIT_DEPTH);
            held_check(&hd);
            jb_end_frame(tw.sync);
            jb_end_frame(tw.fly);
            maybe_get(&tw, &hd, one);
        }
        take(&tw, JB_SUBMIT_DEPTH);
        held_check(&hd);
        between(&tw, t, scale);
        maybe_get(&tw, &hd, one);
        /* depths and IDs asked for together, as debug IDs come and go */
        if (t >= 8 && t <= 10) {
            scene(tw.sync, 100 + t);
            scene(tw.fly, 100 + t);
            take(&tw, JB_SUBMIT_DEPTH | JB_SUBMIT_IDS);
            held_check(&hd);
            maybe_get(&tw, &hd, one);
        }
    }
    while (tw.count > 0)
        get(&tw, NULL);
    check("pending none", jb_frame_pending(tw.fly), 0);
    check("no error (sync)", jb_check(tw.sync, NULL), JB_OK);
    check("no error (in flight)", jb_check(tw.fly, NULL), JB_OK);
    free(hd.copy);
    jb_destroy(tw.sync);
    jb_destroy(tw.fly);
}

/* A console-level program: GP0 alone, no friendly frame. */
static void console(int scale)
{
    twins tw;
    int t;

    memset(&tw, 0, sizeof tw);
    tw.where = "console";
    tw.sync = make_cfg(scale, 1, NULL);
    tw.fly = make_cfg(scale, 1, NULL);
    both_gp1(&tw, 0x03000000u);
    both_gp1(&tw, 0x08000001u);
    for (t = 0; t < 6; ++t) {
        uint32_t w[4];

        w[0] = 0x02000000u | (uint32_t)(t * 40) << 8; /* fill */
        w[1] = xy(16 * t, 8 * t);
        w[2] = xy(160, 120);
        jb_gp0(tw.sync, w, 3);
        jb_gp0(tw.fly, w, 3);
        w[0] = 0x20ff8000u | (uint32_t)t; /* flat triangle */
        w[1] = xy(10 + t, 10);
        w[2] = xy(300, 50 + t * 20);
        w[3] = xy(40, 230);
        jb_gp0(tw.sync, w, 4);
        jb_gp0(tw.fly, w, 4);
        take(&tw, JB_SUBMIT_DEPTH | JB_SUBMIT_IDS);
        if (tw.count == 2)
            get(&tw, NULL);
    }
    while (tw.count > 0)
        get(&tw, NULL);
    jb_destroy(tw.sync);
    jb_destroy(tw.fly);
}

static void teardown(void)
{
    int n;

    for (n = 0; n <= 2; ++n) {
        jb_context *jb = make_cfg(2, 1, NULL);
        int i;

        jb_set_depth_export(jb, 1);
        for (i = 0; i < n; ++i) {
            scene(jb, i);
            check("teardown: submit", jb_frame_submit(jb, JB_SUBMIT_DEPTH), JB_OK);
        }
        check("teardown: pending", jb_frame_pending(jb), n);
        jb_destroy(jb);
    }
}

/* An allocator whose n-th allocation from now fails (0: none). */
typedef struct {
    long count, fail_at;
} failing;

static void *failing_alloc(void *user, size_t size)
{
    failing *f = user;

    if (f->fail_at > 0 && ++f->count == f->fail_at)
        return NULL;
    return malloc(size);
}

static void failing_free(void *user, void *ptr)
{
    (void)user;
    free(ptr);
}

static void out_of_memory(int scale)
{
    failing f = {0, 0};
    jb_config c;
    twins tw;
    int k, r = JB_ERROR_OUT_OF_MEMORY, i;

    memset(&c, 0, sizeof c);
    c.alloc = failing_alloc;
    c.free = failing_free;
    c.alloc_user = &f;
    memset(&tw, 0, sizeof tw);
    tw.where = "memory";
    tw.sync = make_cfg(scale, 1, NULL);
    tw.fly = make_cfg(scale, 1, &c);
    jb_set_widescreen(tw.sync, 0);
    jb_set_widescreen(tw.fly, 0);
    jb_set_depth_export(tw.sync, 1);
    jb_set_depth_export(tw.fly, 1);
    for (i = 0; i < 3; ++i) {
        scene(tw.sync, i);
        scene(tw.fly, i);
        /* each allocation of the submit failing in turn: nothing taken */
        for (k = 1; k < 16; ++k) {
            f.count = 0, f.fail_at = k;
            r = jb_frame_submit(tw.fly, JB_SUBMIT_DEPTH);
            f.fail_at = 0;
            if (r == JB_OK)
                break;
            check("submit without memory", r, JB_ERROR_OUT_OF_MEMORY);
            check("submit without memory: latched", jb_check(tw.fly, NULL),
                  JB_ERROR_OUT_OF_MEMORY);
            check("submit without memory: nothing pending", jb_frame_pending(tw.fly),
                  tw.count);
        }
        if (!check("submit with memory", r, JB_OK))
            break;
        {
            /* the submit above took it: its twin's now, and the get */
            expect *e = &tw.q[(tw.head + tw.count) % MAXQ];
            const uint8_t *fr = jb_frame(tw.sync, &e->w, &e->h);
            const float *z = jb_frame_depth(tw.sync, &e->zw, &e->zh);

            e->rgba = must_alloc((size_t)e->w * e->h * 4);
            memcpy(e->rgba, fr, (size_t)e->w * e->h * 4);
            e->plane = must_alloc((size_t)e->zw * e->zh * 4);
            memcpy(e->plane, z, (size_t)e->zw * e->zh * 4);
            e->kind = 1;
            jb_frame_stats(tw.sync, &e->stats);
            e->proj_ok = jb_frame_projection(tw.sync, &e->proj) == JB_OK;
            e->number = ++tw.number;
            ++tw.count;
            get(&tw, NULL);
        }
    }
    check("memory: no error left", jb_check(tw.fly, NULL), JB_OK);
    jb_destroy(tw.sync);
    jb_destroy(tw.fly);
}

int main(int argc, char **argv)
{
    static const int scales[] = {1, 3, 2, 8};
    int ns = argc > 1 && strcmp(argv[1], "--short") == 0 ? 2 : 4;
    int si, t;

    misuse();
    for (si = 0; si < ns; ++si)
        for (t = 1; t <= 4; t += 3)
            twins_run(scales[si], t, 0);
    twins_run(1, 1, 1);
    twins_run(3, 4, 1);
    for (si = 0; si < ns; ++si)
        console(scales[si]);
    teardown();
    out_of_memory(1);
    out_of_memory(3);
    return finish("api_inflight");
}
