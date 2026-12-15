/*
 * geom_parallel: a mesh draw's faces on worker threads (src/api/draw3d.c,
 * src/api/pool.c) give what one thread gives. Built from the library's
 * sources, as stats_internal is, for the knobs only tests have
 * (jbi_api_parallel_test).
 *
 * The same frames (large meshes of quads and triangles, near-plane cuts
 * and the splitter, fog, subdivision, debug draw IDs, depth export, the
 * float path, among billboards, 3D lines and 2D draws) are drawn on one
 * thread and then with every mesh draw on the workers: at 2, 4 and 16
 * threads, in chunks of 1, 3 or the default, with the GTE's data
 * registers poisoned between faces (which must change nothing, on the
 * calling thread as on the workers), with the workers' capture scratch cut
 * to a record or a few (so that faces that do not fit are done again on
 * the calling thread while other workers are still starting), with the
 * pool a backend without one gets from the context (a software backend
 * made to look like one) and its thread count changed between draws
 * (16, 2, 8, 1, 3, 4), with an allocation made during the mesh draws
 * failing (each of the first twenty-four in turn: the pool, the scratch, the
 * chunk marks), and into frames too small for what is drawn
 * (jb_config.max_primitives), so that a draw stops part of the way
 * through; at 1x, 2x and 4x, where jb_frame's widening is shared between
 * the workers too (display.c). A hash covers every call's
 * result, the error details, the frames' RGBA bytes, statistics
 * (jb_frame_stats), draw IDs and depths, and the 1x VRAM; every run must
 * match the one-thread run of its frames, and the runs with workers must
 * have used them.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "api/api.h"
#include "soft/soft.h"
#include "soft/workers.h"

static int failures, checks;

static void check(const char *what, long long got, long long want)
{
    ++checks;
    if (got != want && ++failures <= 30)
        printf("FAIL %s: got %lld, want %lld\n", what, got, want);
}

/* FNV-1a over bytes. */
static uint64_t hash_bytes(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    size_t i;

    for (i = 0; i < n; ++i)
        h = (h ^ b[i]) * 0x100000001b3ull;
    return h;
}

static uint64_t hash_int(uint64_t h, long long v)
{
    return hash_bytes(h, &v, sizeof v);
}

static uint64_t hash_str(uint64_t h, const char *s)
{
    return hash_bytes(h, s, s != NULL ? strlen(s) : 0);
}

enum { GRID = 20, GRID_FACES = (GRID - 1) * (GRID - 1), FRAMES = 4 };

static jb_gte_vec pos[GRID * GRID];
static uint32_t col[GRID * GRID];
static uint8_t uv[2 * GRID * GRID];
static jb_mesh_face face[GRID_FACES];
static jb_texture tex;
static jb_material mat[3];
static jb_mesh grid;

static void build(void)
{
    int i, j, n = 0;

    for (j = 0; j < GRID; ++j)
        for (i = 0; i < GRID; ++i) {
            int k = j * GRID + i;

            pos[k].x = (int16_t)((i - GRID / 2) * 48);
            pos[k].z = (int16_t)((j - GRID / 2) * 48);
            pos[k].y = (int16_t)(((i * 29 + j * 53) % 19 - 9) * 5);
            col[k] = JB_RGB(50 + (i * 11) % 200, 70 + (j * 17) % 180, 100 + (i * j) % 150);
            uv[2 * k] = (uint8_t)((i * 3) % 32);
            uv[2 * k + 1] = (uint8_t)((j * 5) % 32);
        }
    for (j = 0; j + 1 < GRID; ++j)
        for (i = 0; i + 1 < GRID; ++i) {
            jb_mesh_face *f = &face[n++];
            uint16_t a = (uint16_t)(j * GRID + i);

            f->v[0] = a;
            f->v[1] = (uint16_t)(a + 1);
            f->v[2] = (uint16_t)(a + 1 + GRID);
            f->v[3] = (uint16_t)(a + GRID);
            f->vertices = (uint16_t)((i * 2 + j) % 7 == 0 ? 3 : 4);
            f->material = (uint16_t)((i + j * 2) % 3);
        }
    tex.page_x = 576;
    tex.page_y = 256;
    tex.depth = JB_TEX_8BIT;
    tex.clut_x = 512;
    tex.clut_y = 480;
    tex.width = 32;
    tex.height = 32;
    mat[0].color = JB_RGB(180, 200, 160);
    mat[1].texture = &tex;
    mat[1].color = JB_RGB(128, 128, 128);
    mat[2].color = JB_RGB(220, 120, 90);
    mat[2].blend = JB_BLEND_ADD;
    mat[2].double_sided = 1;
    grid.vertex_count = GRID * GRID;
    grid.positions = pos;
    grid.colors = col;
    grid.uv = uv;
    grid.face_count = GRID_FACES;
    grid.faces = face;
    grid.material_count = 3;
    grid.materials = mat;
}

/* A software backend without its pool hook, so that the context makes
   its own pool, as it does for Vulkan. */
static jbi_backend *poolless(const jbi_config *cfg, void *user, int *scale,
                             jbi_create_status *status)
{
    jbi_backend *b = jbi_soft_factory(cfg, user, scale, status);

    if (b != NULL)
        b->pool = NULL;
    return b;
}

typedef struct {
    const char *name;
    int threads, min_faces, chunk, poison, poolless;
    int rec_max; /* the capture scratch's records a worker (0: the default) */
    int cycle;   /* change the thread count between draws */
    int fail_at; /* fail this allocation made during mesh draws (0: none) */
} config;

/* An allocator that fails one chosen allocation made while armed (around
   the mesh draws of frames without debug draw IDs, whose descriptions
   failing would be the frame's own failure). */
static struct {
    int armed, count, fail_at, failed;
} oom;

static void *oom_alloc(void *user, size_t size)
{
    (void)user;
    if (oom.armed && ++oom.count == oom.fail_at) {
        oom.failed = 1;
        return NULL;
    }
    return malloc(size);
}

static void oom_free(void *user, void *p)
{
    (void)user;
    free(p);
}

static const int cycle[] = {16, 2, 8, 1, 3, 4};

/* A mesh draw, with the allocator armed and the thread count cycled as
   the run asks. */
static jb_result mesh_draw(jb_context *jb, const config *cf, const jb_mesh_draw *d, int frame,
                           int *at)
{
    jb_result r;

    oom.armed = cf->fail_at > 0 && frame != 1;
    r = jb_draw_mesh_ex(jb, d);
    oom.armed = 0;
    if (cf->cycle) {
        check("jb_set_threads", jb_set_threads(jb, cycle[*at % 6]), JB_OK);
        ++*at;
    }
    return r;
}

static uint64_t run(const config *cf, int scale, int options, int full, int *used)
{
    static uint16_t texels[16 * 32], clut[256];
    jb_config c;
    jb_result res = JB_ERROR_UNSUPPORTED;
    jb_context *jb;
    uint64_t h = 0xcbf29ce484222325ull;
    int f, i, w, hgt, at = 0;
    const uint8_t *px;
    uint16_t *vram;

    memset(&c, 0, sizeof c);
    c.scale = scale;
    c.threads = cf->threads;
    c.precise_vertices = options;
    c.perspective_correct = options;
    c.max_primitives = full ? 300 : 0;
    if (cf->fail_at > 0) {
        c.alloc = oom_alloc;
        c.free = oom_free;
        oom.count = 0;
        oom.fail_at = cf->fail_at;
        oom.failed = 0;
    }
    jb = jbi_api_create(&c, cf->poolless ? poolless : NULL, NULL, &res);
    if (jb == NULL) {
        printf("FAIL jb_create (%s): %s\n", cf->name, jb_result_string(res));
        exit(2);
    }
    jbi_api_parallel_test(jb, cf->min_faces, cf->chunk, cf->poison, cf->rec_max);
    for (i = 0; i < 16 * 32; ++i)
        texels[i] = (uint16_t)(i * 40503u >> 3);
    for (i = 0; i < 256; ++i)
        clut[i] = (uint16_t)(i | (255 - i) << 7 | 0x8000);
    h = hash_int(h, jb_vram_load(jb, 576, 256, 16, 32, texels));
    h = hash_int(h, jb_vram_load(jb, 512, 480, 256, 1, clut));
    for (f = 0; f < FRAMES; ++f) {
        jb_camera cam;
        jb_light light;
        jb_mesh_draw d;
        jb_billboard b;
        jb_line3d l;
        jb_rect r;
        jb_mat4 m[3];
        jb_stats st;

        memset(&cam, 0, sizeof cam);
        cam.eye.x = (float)(f * 35 - 50);
        cam.eye.y = 220.0f;
        cam.eye.z = -560.0f + (float)(f * 30);
        cam.up.y = 1.0f;
        cam.fov_y = 70.0f;
        cam.z_near = 24.0f;
        cam.z_far = 3000.0f;
        h = hash_int(h, jb_set_camera(jb, &cam));
        memset(&light, 0, sizeof light);
        light.direction.x = -0.3f;
        light.direction.y = -1.0f;
        light.direction.z = 0.5f;
        light.color = JB_RGB(250, 230, 210);
        light.intensity = 1.0f;
        h = hash_int(h, jb_set_light(jb, 0, &light));
        h = hash_int(h, jb_set_ambient(jb, JB_RGB(30, 40, 50)));
        h = hash_int(h, jb_set_fog(jb, JB_RGB(100, 80, 120), 250.0f, f == 1 ? 2000.0f : 0.0f));
        h = hash_int(h, jb_set_debug_ids(jb, f == 1));
        h = hash_int(h, jb_set_depth_export(jb, f == 2));
        h = hash_int(h, jb_set_geometry(jb, f == 3 ? JB_GEOMETRY_FLOAT : JB_GEOMETRY_GTE));
        h = hash_int(h, jb_begin_frame(jb, JB_RGB(20, 30, 40)));
        m[0] = jb_mat4_translate(0.0f, -30.0f, 250.0f);
        m[1] = jb_mat4_trs((jb_vec3){cam.eye.x - 10.0f, cam.eye.y - 30.0f, cam.eye.z + 120.0f},
                           (jb_vec3){0.2f, 0.15f * (float)f, 0.05f}, (jb_vec3){1.0f, 1.0f, 1.0f});
        m[2] = jb_mat4_trs((jb_vec3){150.0f, -60.0f, 1100.0f}, (jb_vec3){0.0f, 0.5f, 0.0f},
                           (jb_vec3){3.0f, 1.0f, 3.0f});
        memset(&d, 0, sizeof d);
        d.mesh = &grid;
        d.model = &m[0];
        d.subdivision = f == 2 ? 12 : 0;
        h = hash_int(h, mesh_draw(jb, cf, &d, f, &at));
        memset(&b, 0, sizeof b);
        b.texture = &tex;
        b.position = (jb_vec3){-60.0f, 100.0f, 300.0f};
        b.width = 70.0f;
        h = hash_int(h, jb_draw_billboard(jb, &b));
        d.model = &m[1];
        h = hash_int(h, mesh_draw(jb, cf, &d, f, &at));
        memset(&l, 0, sizeof l);
        l.a = (jb_vec3){-300.0f, 10.0f, -500.0f};
        l.b = (jb_vec3){500.0f, 80.0f, 1800.0f};
        l.color_a = JB_RGB(255, 0, 0);
        l.color_b = JB_RGB(0, 0, 255);
        h = hash_int(h, jb_draw_line3d(jb, &l));
        d.model = &m[2];
        d.depth_bias = f == 3 ? -40.0f : 0.0f;
        d.tint = f == 0 ? JB_RGB(255, 128, 64) : 0;
        h = hash_int(h, mesh_draw(jb, cf, &d, f, &at));
        memset(&r, 0, sizeof r);
        r.x = 4, r.y = 4, r.w = 60, r.h = 20, r.color = JB_RGB(200, 200, 0);
        h = hash_int(h, jb_draw_rect(jb, &r));
        h = hash_int(h, jb_end_frame(jb));
        h = hash_str(h, jb_error_string(jb));
        px = jb_frame(jb, &w, &hgt);
        h = hash_bytes(h, px, (size_t)w * (size_t)hgt * 4);
        h = hash_int(h, jb_frame_stats(jb, &st));
        h = hash_bytes(h, &st.frame, (size_t)((const char *)&st.first_refused_function -
                                               (const char *)&st.frame));
        h = hash_str(h, st.first_refused_function);
        h = hash_str(h, st.first_refused_detail);
        h = hash_bytes(h, &st.culled_back,
                       (size_t)((const char *)(&st.bucket_farthest + 1) -
                                (const char *)&st.culled_back));
        if (f == 1) {
            const uint32_t *ids = jb_frame_ids(jb, &w, &hgt);

            h = ids != NULL ? hash_bytes(h, ids, (size_t)w * (size_t)hgt * 4) : hash_int(h, -1);
        }
        if (f == 2) {
            const float *z = jb_frame_depth(jb, &w, &hgt);

            h = z != NULL ? hash_bytes(h, z, (size_t)w * (size_t)hgt * 4) : hash_int(h, -1);
        }
    }
    vram = malloc(1024 * 512 * 2);
    if (vram == NULL)
        exit(2);
    h = hash_int(h, jb_vram_read(jb, 0, 0, 1024, 512, vram));
    h = hash_bytes(h, vram, 1024 * 512 * 2);
    free(vram);
    *used = jb->api->par != NULL;
    jb_destroy(jb);
    return h;
}

int main(void)
{
    static const config one = {"one thread", 1, 0, 0, 0, 0, 0, 0, 0};
    static const config runs[] = {
        {"one thread, poisoned", 1, 1, 1, 1, 0, 0, 0, 0},
        {"2 threads, chunks of 1", 2, 1, 1, 0, 0, 0, 0, 0},
        {"4 threads, chunks of 3", 4, 1, 3, 0, 0, 0, 0, 0},
        {"16 threads, default chunks", 16, 1, 0, 0, 0, 0, 0, 0},
        {"4 threads, poisoned", 4, 1, 2, 1, 0, 0, 0, 0},
        {"4 threads, default threshold", 4, 0, 0, 0, 0, 0, 0, 0},
        {"4 threads, captures of 3 records", 4, 1, 1, 0, 0, 3, 0, 0},
        {"16 threads, captures of 1 record, poisoned", 16, 1, 2, 1, 0, 1, 0, 0},
        {"context's pool, 3 threads", 3, 1, 1, 0, 1, 0, 0, 0},
        {"context's pool, 16 threads, poisoned", 16, 1, 0, 1, 1, 0, 0, 0},
        {"context's pool, 8 threads, captures of 2 records", 8, 1, 1, 0, 1, 2, 0, 0},
        {"context's pool, threads changing", 4, 1, 1, 0, 1, 0, 1, 0},
        {"threads changing, poisoned", 4, 1, 2, 1, 0, 0, 1, 0},
    };
    int scale, options, full, k, used, failed_allocs = 0;
    int can = jbi_pool_can_grow();

    build();
    for (full = 0; full <= 1; ++full)
        for (scale = 1; scale <= 4; scale *= 2)
            for (options = 0; options <= 1; ++options) {
                uint64_t want = run(&one, scale, options, full, &used);

                check("one thread uses no workers", used, 0);
                for (k = 0; k < (int)(sizeof runs / sizeof runs[0]); ++k) {
                    char what[160];
                    uint64_t got = run(&runs[k], scale, options, full, &used);

                    snprintf(what, sizeof what, "%s at %dx, options %d%s: hash", runs[k].name,
                             scale, options, full ? ", frames too small" : "");
                    if (got != want) {
                        check(what, 1, 0);
                        printf("    got %016llx, want %016llx\n", (unsigned long long)got,
                               (unsigned long long)want);
                    } else {
                        ++checks;
                    }
                    snprintf(what, sizeof what, "%s at %dx, options %d%s: workers used",
                             runs[k].name, scale, options, full ? ", frames too small" : "");
                    check(what, used, can && runs[k].threads > 1);
                }
                /* An allocation during the mesh draws failing, each of the
                   first twenty-four in turn, with the backend's pool and the
                   context's: everything still drawn as on one thread. */
                for (k = 1; scale == 1 && k <= 24; ++k) {
                    int pl;

                    for (pl = 0; pl <= 1; ++pl) {
                        config cf = {"allocation failing", 8, 1, 1, 0, 0, 0, 0, 0};
                        char what[160];
                        uint64_t got;

                        cf.poolless = pl;
                        cf.fail_at = k;
                        got = run(&cf, scale, options, full, &used);
                        snprintf(what, sizeof what,
                                 "allocation %d failing (%s pool), options %d%s: hash", k,
                                 pl ? "context's" : "backend's", options,
                                 full ? ", frames too small" : "");
                        if (got != want) {
                            check(what, 1, 0);
                            printf("    got %016llx, want %016llx\n", (unsigned long long)got,
                                   (unsigned long long)want);
                        } else {
                            ++checks;
                        }
                        if (oom.failed)
                            ++failed_allocs;
                    }
                }
            }
    /* The failing allocations must have happened (with threads, the
       scratch and pools are made during the draws). */
    if (can)
        check("allocations failed during draws", failed_allocs > 0, 1);
    printf("geom_parallel: %d checks, %d failures, %d runs with an allocation failing during "
           "the draws%s\n",
           checks, failures, failed_allocs,
           can ? "" : " (no threads in this build: every run on one thread)");
    return failures != 0;
}
