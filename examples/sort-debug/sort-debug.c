/*
 * sort-debug: grass tufts (billboards) standing on rolling terrain (a mesh
 * of 40-unit quads), drawn once, headless, to show how the scene's depth
 * sorting treats them and what debug draw IDs say about it
 * (include/jitterbug.h, jb_billboard's sort_point and Debug draw IDs).
 *
 *   sort-debug [--sort-point] [--float] [--scale N] [--ids FILE.png]
 *              [--buckets FILE.png] [--at X,Y]...
 *
 *   --sort-point  sort each tuft by the corner of its ground quad nearest
 *                 the eye where the quad faces the eye, moving towards its
 *                 centre as the quad turns edge on or away (the recipe in
 *                 jb_billboard's comment): tufts in the far half of their
 *                 quad then stop hiding behind it
 *   --float       the float geometry path (default: the GTE path)
 *   --scale N     draw at N x (1..8; default 1)
 *   --ids F       the frame's draw IDs in false colour: a colour of its
 *                 own for each draw, black for none, white for the
 *                 console level
 *   --buckets F   each pixel's bucket: the nearest in use red through the
 *                 farthest blue, black for no 3D draw
 *   --at X,Y      the draw at pixel (X, Y) of the frame (at the scale):
 *                 its ID, kind, label, bucket, OTZ, bias, face and flags
 *
 * It writes the PNGs, then prints how many tuft pixels show and the
 * draws asked for with --at, and exits with status 1 (printing nothing)
 * when it cannot. Strict C99 on <jitterbug.h>;
 * the PNGs come from the vendored stb_image_write (png.c).
 */
#include <jitterbug.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stb_image_write.h"

enum { NX = 16, NZ = 24, CELL = 40, TUFTS = 400 };

static jb_gte_vec pos[(NX + 1) * (NZ + 1)];
static uint32_t col[(NX + 1) * (NZ + 1)];
static jb_mesh_face faces[NX * NZ];

/* The ground's height at grid point (i, j): gentle waves and a crest
   across the middle, in whole units. */
static int height(int i, int j)
{
    float x = (float)(i * CELL - NX * CELL / 2), z = (float)(-40 - j * CELL);
    float crest = (z + 520.0f) / 120.0f, h;

    h = 18.0f * jb_sinf(x / 90.0f) * jb_cosf(z / 130.0f);
    if (crest > -1.0f && crest < 1.0f)
        h += 70.0f * (1.0f - crest * crest);
    return (int)(h >= 0.0f ? h + 0.5f : h - 0.5f);
}

static void terrain(jb_mesh *m, jb_material *mat)
{
    int i, j;

    for (j = 0; j <= NZ; ++j)
        for (i = 0; i <= NX; ++i) {
            int k = j * (NX + 1) + i, h = height(i, j), g = 90 + h;

            pos[k].x = (int16_t)(i * CELL - NX * CELL / 2);
            pos[k].y = (int16_t)h;
            pos[k].z = (int16_t)(-40 - j * CELL);
            col[k] = JB_RGB(60, g < 40 ? 40 : g > 200 ? 200 : g, 50);
        }
    /* Each quad anticlockwise seen from above. */
    for (j = 0; j < NZ; ++j)
        for (i = 0; i < NX; ++i) {
            jb_mesh_face *f = &faces[j * NX + i];
            int k = j * (NX + 1) + i;

            f->v[0] = (uint16_t)k;
            f->v[1] = (uint16_t)(k + 1);
            f->v[2] = (uint16_t)(k + NX + 2);
            f->v[3] = (uint16_t)(k + NX + 1);
            f->vertices = 4;
            f->material = 0;
        }
    memset(mat, 0, sizeof *mat);
    mat->unlit = 1;
    memset(m, 0, sizeof *m);
    m->vertex_count = (NX + 1) * (NZ + 1);
    m->positions = pos;
    m->colors = col;
    m->face_count = NX * NZ;
    m->faces = faces;
    m->material_count = 1;
    m->materials = mat;
}

static uint32_t rng = 12345u;

static float unit(void)
{
    rng = rng * 1664525u + 1013904223u;
    return (float)(rng >> 8) / 16777216.0f;
}

static const jb_vec3 eye = {0.0f, 140.0f, 60.0f}, target = {0.0f, 0.0f, -500.0f};

/* A point's depth along the view direction (unnormalised: only compared). */
static float view_depth(jb_vec3 p)
{
    jb_vec3 d = {target.x - eye.x, target.y - eye.y, target.z - eye.z};

    return (p.x - eye.x) * d.x + (p.y - eye.y) * d.y + (p.z - eye.z) * d.z;
}

static jb_vec3 grid_point(int i, int j)
{
    const jb_gte_vec *p = &pos[j * (NX + 1) + i];
    jb_vec3 v;

    v.x = (float)p->x;
    v.y = (float)p->y;
    v.z = (float)p->z;
    return v;
}

static jb_vec3 sub(jb_vec3 p, jb_vec3 q)
{
    jb_vec3 r;

    r.x = p.x - q.x;
    r.y = p.y - q.y;
    r.z = p.z - q.z;
    return r;
}

static float smoothstep(float e0, float e1, float x)
{
    float t = (x - e0) / (e1 - e0);

    t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
    return t * t * (3.0f - 2.0f * t);
}

static void draw_tufts(jb_context *jb, int sort_point)
{
    static jb_vec3 corner[TUFTS];
    int t, c;

    jb_debug_label(jb, "tufts");
    for (t = 0; t < TUFTS; ++t) {
        int i = (int)(unit() * NX), j = (int)(unit() * NZ);
        float fx = unit(), fz = unit(), y;
        jb_vec3 a = grid_point(i, j), b = grid_point(i + 1, j), d = grid_point(i, j + 1),
                e = grid_point(i + 1, j + 1);
        jb_billboard bb;

        /* On the quad's surface, as its two corners' heights blend. */
        y = (a.y * (1.0f - fx) + b.y * fx) * (1.0f - fz) + (d.y * (1.0f - fx) + e.y * fx) * fz;
        memset(&bb, 0, sizeof bb);
        bb.position.x = a.x + fx * CELL;
        bb.position.y = y + 7.0f;
        bb.position.z = a.z - fz * CELL;
        bb.width = 10.0f;
        bb.height = 14.0f;
        bb.tint = JB_RGB(230, 220, 60);
        if (sort_point) {
            /* The corner of its quad nearest the eye, where the quad faces
               the eye; towards the tuft's centre as the quad turns edge on
               or away (k from the cosine between the quad's normal and the
               way to the eye), where a bank in front of it, its own quad or
               a neighbour, must still hide it. */
            jb_vec3 cs[4], n, to, base;
            float k;

            cs[0] = a, cs[1] = b, cs[2] = d, cs[3] = e;
            corner[t] = cs[0];
            for (c = 1; c < 4; ++c)
                if (view_depth(cs[c]) < view_depth(corner[t]))
                    corner[t] = cs[c];
            n = jb_vec3_normalize(jb_vec3_cross(sub(e, a), sub(d, b)));
            base = bb.position;
            base.y = y;
            to = jb_vec3_normalize(sub(eye, base));
            k = smoothstep(0.04f, 0.14f, jb_vec3_dot(n, to));
            if (k < 1.0f) {
                corner[t].x = bb.position.x + k * (corner[t].x - bb.position.x);
                corner[t].y = bb.position.y + k * (corner[t].y - bb.position.y);
                corner[t].z = bb.position.z + k * (corner[t].z - bb.position.z);
            }
            bb.sort_point = &corner[t];
        }
        jb_draw_billboard(jb, &bb);
    }
    jb_debug_label(jb, NULL);
}

static const char *kind_name(int kind)
{
    return kind == JB_DEBUG_MESH_FACE  ? "mesh face"
           : kind == JB_DEBUG_BILLBOARD ? "billboard"
           : kind == JB_DEBUG_LINE3D    ? "3D line"
                                        : "2D";
}

/* A colour of its own for each ID (a hash), black none, white console. */
static void id_colour(uint32_t id, uint8_t *p)
{
    uint32_t h = id * 2654435761u;

    if (id == JB_DEBUG_ID_NONE || id == JB_DEBUG_ID_CONSOLE) {
        p[0] = p[1] = p[2] = id == JB_DEBUG_ID_NONE ? 0 : 255;
    } else {
        p[0] = (uint8_t)(64 + (h >> 24) % 192);
        p[1] = (uint8_t)(64 + (h >> 16) % 192);
        p[2] = (uint8_t)(64 + (h >> 8) % 192);
    }
}

/* stb_image_write's output into a file, every write checked (its own
   file writer ignores fwrite's and fclose's failures). */
typedef struct sink {
    FILE *f;
    int ok;
} sink;

static void sink_write(void *user, void *data, int size)
{
    sink *s = user;

    if (s->ok && size > 0 && fwrite(data, 1, (size_t)size, s->f) != (size_t)size)
        s->ok = 0;
}

static int write_file(const char *path, int w, int h, const uint8_t *rgb)
{
    sink s;

    s.f = fopen(path, "wb");
    if (s.f == NULL)
        return 0;
    s.ok = 1;
    if (!stbi_write_png_to_func(sink_write, &s, w, h, 3, rgb, w * 3))
        s.ok = 0;
    if (fclose(s.f) != 0)
        s.ok = 0;
    return s.ok;
}

static int write_png(const char *path, const uint32_t *ids, int w, int h, jb_context *jb,
                     int buckets)
{
    uint8_t *rgb = malloc((size_t)w * h * 3);
    int i, ok, lo = 1 << 30, hi = -1;
    jb_debug_draw d;
    uint32_t id;

    if (rgb == NULL)
        return 0;
    /* the buckets in use, for the colours' range */
    for (id = 1; buckets && id <= jb_debug_record_count(jb); ++id)
        if (jb_debug_record(jb, id, &d) == JB_OK && d.bucket >= 0) {
            lo = d.bucket < lo ? d.bucket : lo;
            hi = d.bucket > hi ? d.bucket : hi;
        }
    for (i = 0; i < w * h; ++i) {
        uint8_t *p = rgb + 3 * i;

        if (!buckets) {
            id_colour(ids[i], p);
        } else if (ids[i] != JB_DEBUG_ID_NONE && ids[i] != JB_DEBUG_ID_CONSOLE &&
                   jb_debug_record(jb, ids[i], &d) == JB_OK && d.bucket >= 0) {
            /* near red, far blue, over the buckets in use */
            int b = hi > lo ? (d.bucket - lo) * 255 / (hi - lo) : 0;

            p[0] = (uint8_t)(255 - b);
            p[1] = (uint8_t)(b < 128 ? 2 * b : 2 * (255 - b));
            p[2] = (uint8_t)b;
        } else {
            p[0] = p[1] = p[2] = 0;
        }
    }
    ok = write_file(path, w, h, rgb);
    free(rgb);
    return ok;
}

static void usage(void)
{
    fprintf(stderr, "usage: sort-debug [--sort-point] [--float] [--scale N] [--ids FILE.png] "
                    "[--buckets FILE.png] [--at X,Y]...\n");
}

int main(int argc, char **argv)
{
    const char *ids_png = NULL, *buckets_png = NULL;
    int sort_point = 0, geometry = JB_GEOMETRY_GTE, scale = 1, nat = 0, i, w = 0, h = 0;
    int at[16][2];
    long tuft_pixels = 0;
    jb_config cfg;
    jb_camera cam;
    jb_context *jb;
    jb_mesh mesh;
    jb_material mat;
    jb_result r;
    const uint32_t *ids;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--sort-point") == 0) {
            sort_point = 1;
        } else if (strcmp(argv[i], "--float") == 0) {
            geometry = JB_GEOMETRY_FLOAT;
        } else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            scale = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--ids") == 0 && i + 1 < argc) {
            ids_png = argv[++i];
        } else if (strcmp(argv[i], "--buckets") == 0 && i + 1 < argc) {
            buckets_png = argv[++i];
        } else if (strcmp(argv[i], "--at") == 0 && i + 1 < argc && nat < 16 &&
                   sscanf(argv[i + 1], "%d,%d", &at[nat][0], &at[nat][1]) == 2) {
            ++nat;
            ++i;
        } else {
            usage();
            return 2;
        }
    }
    if (scale < 1 || scale > 8) {
        usage();
        return 2;
    }
    memset(&cfg, 0, sizeof cfg);
    cfg.scale = scale;
    cfg.ot_size = 4096;
    cfg.geometry = geometry;
    jb = jb_create(&cfg, &r);
    if (jb == NULL) {
        fprintf(stderr, "sort-debug: jb_create: %s\n", jb_result_string(r));
        return 1;
    }
    memset(&cam, 0, sizeof cam);
    cam.eye = eye;
    cam.target = target;
    cam.z_near = 16.0f;
    cam.z_far = 6400.0f;
    terrain(&mesh, &mat);
    if (jb_set_camera(jb, &cam) != JB_OK || jb_set_debug_ids(jb, 1) != JB_OK ||
        jb_begin_frame(jb, JB_RGB(120, 160, 220)) != JB_OK) {
        fprintf(stderr, "sort-debug: %s\n", jb_error_string(jb));
        jb_destroy(jb);
        return 1;
    }
    jb_debug_label(jb, "terrain");
    jb_draw_mesh(jb, &mesh, NULL);
    draw_tufts(jb, sort_point);
    if (jb_end_frame(jb) != JB_OK || (ids = jb_frame_ids(jb, &w, &h)) == NULL) {
        fprintf(stderr, "sort-debug: %s\n", jb_error_string(jb));
        jb_destroy(jb);
        return 1;
    }
    /* The PNGs first: what is printed after says they were written. */
    if ((ids_png != NULL && !write_png(ids_png, ids, w, h, jb, 0)) ||
        (buckets_png != NULL && !write_png(buckets_png, ids, w, h, jb, 1))) {
        fprintf(stderr, "sort-debug: cannot write a PNG\n");
        jb_destroy(jb);
        return 1;
    }
    for (i = 0; i < w * h; ++i) {
        jb_debug_draw d;

        if (ids[i] != JB_DEBUG_ID_NONE && ids[i] != JB_DEBUG_ID_CONSOLE &&
            jb_debug_record(jb, ids[i], &d) == JB_OK && d.kind == JB_DEBUG_BILLBOARD)
            ++tuft_pixels;
    }
    printf("%s path, %dx, tufts sorted by %s: %lu draws, %ld tuft pixels\n",
           geometry == JB_GEOMETRY_GTE ? "GTE" : "float", scale,
           sort_point ? "sort points (the facing ground quad's nearest corner)" : "their centres",
           (unsigned long)jb_debug_record_count(jb), tuft_pixels);
    for (i = 0; i < nat; ++i) {
        int x = at[i][0], y = at[i][1];
        uint32_t id;
        jb_debug_draw d;

        if (x < 0 || y < 0 || x >= w || y >= h) {
            printf("(%d, %d): outside the %d x %d frame\n", x, y, w, h);
            continue;
        }
        id = ids[(size_t)y * w + x];
        if (id == JB_DEBUG_ID_NONE) {
            printf("(%d, %d): no draw\n", x, y);
        } else if (id == JB_DEBUG_ID_CONSOLE) {
            printf("(%d, %d): the console level\n", x, y);
        } else if (jb_debug_record(jb, id, &d) == JB_OK) {
            printf("(%d, %d): id %lu, %s \"%s\", bucket %d, otz %ld, bias %g, face %d, "
                   "flags%s%s%s%s%s\n",
                   x, y, (unsigned long)d.id, kind_name(d.kind), d.label ? d.label : "",
                   d.bucket, (long)d.otz, (double)d.depth_bias, d.face,
                   d.flags & JB_DEBUG_CLIPPED ? " clipped" : "",
                   d.flags & JB_DEBUG_SUBDIVIDED ? " subdivided" : "",
                   d.flags & JB_DEBUG_SORT_POINT ? " sort-point" : "",
                   d.flags & JB_DEBUG_BUCKETS ? " buckets" : "", d.flags ? "" : " none");
        }
    }
    jb_destroy(jb);
    return 0;
}
