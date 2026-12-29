/*
 * api_draw3d: the friendly 3D draws (include/jitterbug.h, 3D drawing).
 *
 *   - Equivalence: a lit, textured mesh with every face exact (checked
 *     through the pipeline first) drawn by jb_draw_mesh, and the same faces
 *     drawn by hand-written console code into the next frame of the same
 *     context: the quantised registers (jbi_geom_begin) written with
 *     jb_gte_write, each face through RTPT/RTPS, NCLIP, AVSZ and NCCS/NCDS
 *     with jb_gte_command, the results into jb_poly and a jb_ot by
 *     bucket, drawn with jb_ot_draw. The frames must be identical: at 1x,
 *     2x and 3x, 2x with precise vertices (the hand-written code's
 *     vertices then come from the GTE's own precise table), 2x and 1x with
 *     perspective-correct textures, with fog and without, on 1 and 4
 *     threads.
 *   - A walk through a floor of quads and a wall, the camera crossing
 *     both: drawn additively in one flat colour, every pixel whose ray
 *     meets the geometry (computed in double, the pixels within two of an
 *     outline left out) must be drawn exactly once: no holes, no pixel
 *     drawn twice. Both paths.
 *   - Culling: a closed cube from outside covers its outline once; from
 *     inside nothing is drawn. Ordering: a near face drawn before a far
 *     one still covers it. Double-sided materials.
 *   - Billboards (one texel a pixel: the texture exactly, as a rectangle;
 *     scaled: a quad; behind the camera: nothing), 3D lines (through the
 *     near plane, behind the camera), fog on a billboard.
 *   - Every error, latched as the sticky error; the frame full.
 *   - Three fixed cases of the seam fix (seam_fix_cases): it leaves 1x
 *     and non-precise frames as they were; the precise pass culls on the
 *     positions it draws.
 *   - Subdivision (subdivision_cases): the equivalence above with faces
 *     cut into pieces, each piece drawn by console code into its face's
 *     bucket (affine, 1x to 3x, precise vertices, fog); the walk and a
 *     closed box with no hole, at 1x and above, with precise vertices and
 *     without, and no pixel drawn twice but, at whole-pixel positions, on
 *     a piece less than two pixels thick (which rounding can turn over);
 *     and a grazing floor's mean texel error against the perspective-
 *     correct floor falling with the threshold.
 */
#include "api_test.h"

#include <math.h>

#include "api/frame.h"
#include "geom/pipeline.h"

static int iabs(int v)
{
    return v < 0 ? -v : v;
}

static jb_context *make(int scale, int threads, int precise, int persp)
{
    jb_config c;

    memset(&c, 0, sizeof c);
    c.scale = scale;
    c.threads = threads;
    c.precise_vertices = precise;
    c.perspective_correct = persp;
    return must_create(&c);
}

static uint8_t *copy_frame(jb_context *jb, int *w, int *h)
{
    const uint8_t *px = jb_frame(jb, w, h);
    uint8_t *out = must_alloc((size_t)*w * (size_t)*h * 4);

    memcpy(out, px, (size_t)*w * (size_t)*h * 4);
    return out;
}

/* ------------------------------------------------------------------------ */
/* A test mesh: a box of 6 quads and a fan of triangles. */

enum { BOX_V = 24, BOX_F = 6 };

typedef struct mesh_data {
    jb_gte_vec pos[64], nrm[64];
    uint32_t col[64];
    uint8_t uv[128];
    jb_mesh_face faces[64];
    jb_material mats[4];
    jb_mesh mesh;
} mesh_data;

/* A box from -s to s, its faces anticlockwise from outside, normals out,
   u, v over each face. */
static void box(mesh_data *m, int s, const jb_texture *tex)
{
    static const int corner[6][4][3] = {
        {{-1, -1, 1}, {1, -1, 1}, {1, 1, 1}, {-1, 1, 1}},     /* +z */
        {{1, -1, -1}, {-1, -1, -1}, {-1, 1, -1}, {1, 1, -1}}, /* -z */
        {{1, -1, 1}, {1, -1, -1}, {1, 1, -1}, {1, 1, 1}},     /* +x */
        {{-1, -1, -1}, {-1, -1, 1}, {-1, 1, 1}, {-1, 1, -1}}, /* -x */
        {{-1, 1, 1}, {1, 1, 1}, {1, 1, -1}, {-1, 1, -1}},     /* +y */
        {{-1, -1, -1}, {1, -1, -1}, {1, -1, 1}, {-1, -1, 1}}, /* -y */
    };
    static const int normal[6][3] = {{0, 0, 1}, {0, 0, -1}, {1, 0, 0},
                                     {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}};
    static const int uv[4][2] = {{0, 15}, {15, 15}, {15, 0}, {0, 0}};
    int f, k;

    memset(m, 0, sizeof *m);
    for (f = 0; f < 6; f++) {
        for (k = 0; k < 4; k++) {
            int i = f * 4 + k;

            m->pos[i].x = (int16_t)(corner[f][k][0] * s);
            m->pos[i].y = (int16_t)(corner[f][k][1] * s);
            m->pos[i].z = (int16_t)(corner[f][k][2] * s);
            m->nrm[i].x = (int16_t)(normal[f][0] * 4096);
            m->nrm[i].y = (int16_t)(normal[f][1] * 4096);
            m->nrm[i].z = (int16_t)(normal[f][2] * 4096);
            m->uv[2 * i] = (uint8_t)uv[k][0];
            m->uv[2 * i + 1] = (uint8_t)uv[k][1];
            m->col[i] = JB_RGB(100 + 20 * f, 128, 200 - 10 * k);
            m->faces[f].v[k] = (uint16_t)i;
        }
        m->faces[f].vertices = 4;
        m->faces[f].material = (uint16_t)(f % 2);
    }
    m->mats[0].texture = tex;
    m->mats[0].color = 0;
    m->mats[1].color = JB_RGB(90, 160, 110);
    m->mats[1].blend = JB_BLEND_NONE;
    m->mesh.vertex_count = BOX_V;
    m->mesh.positions = m->pos;
    m->mesh.normals = m->nrm;
    m->mesh.colors = NULL;
    m->mesh.uv = m->uv;
    m->mesh.face_count = BOX_F;
    m->mesh.faces = m->faces;
    m->mesh.material_count = 2;
    m->mesh.materials = m->mats;
}

static void make_texture(jb_context *jb, jb_texture *t)
{
    uint16_t texels[16 * 16];
    jb_texture_desc d;
    int i;

    for (i = 0; i < 256; i++)
        texels[i] = (uint16_t)(JB_RGB15((i * 7) & 31, (i >> 4) * 2, (i & 15) * 2) | 0x0421);
    memset(&d, 0, sizeof d);
    d.width = d.height = 16;
    d.depth = JB_TEX_15BIT;
    d.texels = texels;
    check("texture", jb_texture_create(jb, &d, t), JB_OK);
}

/* ------------------------------------------------------------------------ */
/* Hand-written console code */

static void hand_matrix(jb_context *jb, int first, const jb_gte_matrix *a)
{
    jb_gte_write(jb, first + 0, JB_GTE_PAIR(a->m[0][0], a->m[0][1]));
    jb_gte_write(jb, first + 1, JB_GTE_PAIR(a->m[0][2], a->m[1][0]));
    jb_gte_write(jb, first + 2, JB_GTE_PAIR(a->m[1][1], a->m[1][2]));
    jb_gte_write(jb, first + 3, JB_GTE_PAIR(a->m[2][0], a->m[2][1]));
    jb_gte_write(jb, first + 4, (uint32_t)(int32_t)a->m[2][2]);
}

static void hand_load(jb_context *jb, const jbi_geom_draw *d)
{
    int i;

    hand_matrix(jb, JB_GTE_RT11RT12, &d->r.rt);
    hand_matrix(jb, JB_GTE_L11L12, &d->r.llm);
    hand_matrix(jb, JB_GTE_LR1LR2, &d->r.lcm);
    for (i = 0; i < 3; i++) {
        jb_gte_write(jb, JB_GTE_TRX + i, (uint32_t)d->r.tr[i]);
        jb_gte_write(jb, JB_GTE_RBK + i, (uint32_t)d->r.bk[i]);
        jb_gte_write(jb, JB_GTE_RFC + i, (uint32_t)d->r.fc[i]);
    }
    jb_gte_write(jb, JB_GTE_OFX, (uint32_t)d->r.ofx);
    jb_gte_write(jb, JB_GTE_OFY, (uint32_t)d->r.ofy);
    jb_gte_write(jb, JB_GTE_H, (uint32_t)d->r.h);
    jb_gte_write(jb, JB_GTE_DQA, (uint32_t)(int32_t)d->r.dqa);
    jb_gte_write(jb, JB_GTE_DQB, (uint32_t)d->r.dqb);
    jb_gte_write(jb, JB_GTE_ZSF3, (uint32_t)(int32_t)d->r.zsf3);
    jb_gte_write(jb, JB_GTE_ZSF4, (uint32_t)(int32_t)d->r.zsf4);
}

static void hand_vertex(jb_context *jb, int n, int x, int y, int z)
{
    jb_gte_write(jb, JB_GTE_VXY0 + 2 * n, JB_GTE_PAIR(x, y));
    jb_gte_write(jb, JB_GTE_VZ0 + 2 * n, (uint32_t)z);
}

/* One face as console code builds it, added to ot; 0 when culled. */
static int hand_face(jb_context *jb, jb_ot *ot, const jbi_geom_draw *d, const jb_mesh *m, int fi)
{
    static const int zorder[4] = {0, 1, 3, 2};
    const jb_mesh_face *f = &m->faces[fi];
    const jb_material *mat = &m->materials[f->material];
    int n = f->vertices, k, sh = d->shift, idx[4], bucket, gouraud = 0;
    uint32_t sxy[4], otz;
    int32_t ir0[4], mac0;
    jb_poly poly;
    int64_t b;

    for (k = 0; k < n; k++)
        idx[k] = f->v[n == 4 ? zorder[k] : k];
#define P(k) m->positions[idx[k]].x *(1 << sh), m->positions[idx[k]].y *(1 << sh), \
             m->positions[idx[k]].z *(1 << sh)
    if (d->fog) {
        for (k = 0; k < 3; k++) {
            hand_vertex(jb, 0, P(k));
            jb_gte_command(jb, JB_GTE_RTPS);
            sxy[k] = jb_gte_read(jb, JB_GTE_SXY2);
            ir0[k] = (int32_t)jb_gte_read(jb, JB_GTE_IR0);
        }
    } else {
        for (k = 0; k < 3; k++)
            hand_vertex(jb, k, P(k));
        jb_gte_command(jb, JB_GTE_RTPT);
        for (k = 0; k < 3; k++) {
            sxy[k] = jb_gte_read(jb, JB_GTE_SXY0 + k);
            ir0[k] = 0;
        }
    }
    jb_gte_command(jb, JB_GTE_NCLIP);
    mac0 = (int32_t)jb_gte_read(jb, JB_GTE_MAC0);
    if (n == 4) {
        hand_vertex(jb, 0, P(3));
        jb_gte_command(jb, JB_GTE_RTPS);
        sxy[3] = jb_gte_read(jb, JB_GTE_SXY2);
        ir0[3] = (int32_t)jb_gte_read(jb, JB_GTE_IR0);
    }
#undef P
    jb_gte_command(jb, n == 4 ? JB_GTE_AVSZ4 : JB_GTE_AVSZ3);
    otz = jb_gte_read(jb, JB_GTE_OTZ);
    if (mac0 == 0 && n == 4) /* the first triangle has no area: the second's */
        mac0 = jb_gte_nclip(sxy[1], sxy[3], sxy[2], NULL);
    if (mac0 >= 0 && !mat->double_sided)
        return 0;
    b = ((int64_t)otz - d->otz_near) * d->ot_size;
    b = b <= 0 ? 0 : b / ((int64_t)d->otz_far - d->otz_near + 1);
    bucket = (int)(b > d->ot_size - 1 ? d->ot_size - 1 : b);
    memset(&poly, 0, sizeof poly);
    poly.vertices = n;
    poly.blend = mat->blend;
    poly.texture = mat->texture;
    poly.raw = mat->texture != NULL && mat->raw;
    for (k = 0; k < n; k++) {
        uint32_t c = m->colors ? m->colors[idx[k]] : mat->color ? mat->color : JB_NEUTRAL;
        if (!mat->unlit) {
            const jb_gte_vec *nv = &m->normals[idx[k]];

            jb_gte_write(jb, JB_GTE_RGBC, c);
            hand_vertex(jb, 0, nv->x, nv->y, nv->z);
            if (d->fog) {
                jb_gte_write(jb, JB_GTE_IR0, (uint32_t)ir0[k]);
                jb_gte_command(jb, JB_GTE_NCDS);
            } else {
                jb_gte_command(jb, JB_GTE_NCCS);
            }
            c = jb_gte_read(jb, JB_GTE_RGB2) & 0xffffff;
        } else if (d->fog) {
            jb_gte_write(jb, JB_GTE_RGBC, c);
            jb_gte_write(jb, JB_GTE_IR0, (uint32_t)ir0[k]);
            jb_gte_command(jb, JB_GTE_DPCS);
            c = jb_gte_read(jb, JB_GTE_RGB2) & 0xffffff;
        }
        poly.v[k].x = JB_GTE_SX(sxy[k]);
        poly.v[k].y = JB_GTE_SY(sxy[k]);
        poly.v[k].color = c;
        if (mat->texture != NULL) {
            poly.v[k].u = mat->texture->u + m->uv[2 * idx[k]];
            poly.v[k].v = mat->texture->v + m->uv[2 * idx[k] + 1];
        }
        gouraud |= c != poly.v[0].color;
    }
    poly.gouraud = gouraud;
    check("hand-written face added", jb_ot_add_poly(ot, bucket, &poly), JB_OK);
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Equivalence */

static void scene_lights(jb_context *jb, int fog)
{
    jb_light l;

    memset(&l, 0, sizeof l);
    l.direction.x = -0.4f;
    l.direction.y = -1.0f;
    l.direction.z = -0.6f;
    l.color = JB_RGB(255, 230, 200);
    jb_set_light(jb, 0, &l);
    l.direction.x = 1.0f;
    l.direction.y = 0.2f;
    l.direction.z = 0.0f;
    l.color = JB_RGB(40, 60, 160);
    jb_set_light(jb, 1, &l);
    jb_set_ambient(jb, JB_RGB(60, 60, 70));
    if (fog)
        jb_set_fog(jb, JB_RGB(90, 100, 120), 300.0f, 1600.0f);
}

static void equivalence(int scale, int threads, int precise, int persp, int fog)
{
    jb_context *jb = make(scale, threads, precise, persp);
    jb_texture tex;
    static mesh_data md;
    jbi_geom_draw d;
    jb_camera cam;
    jb_ot *ot;
    jb_result r;
    uint8_t *a, *b;
    int w, h, step, faces = 0, exact = 0, differ = 0, i;
    char what[120], detail[200];

    snprintf(what, sizeof what, "equivalence %dx, %d threads%s%s%s", scale, threads,
             precise ? ", precise" : "", persp ? ", perspective" : "", fog ? ", fog" : "");
    make_texture(jb, &tex);
    box(&md, 60, &tex);
    memset(&cam, 0, sizeof cam);
    cam.eye.x = 40.0f;
    cam.eye.y = 90.0f;
    cam.eye.z = 260.0f;
    cam.fov_y = 55.0f;
    check(what, jb_set_camera(jb, &cam), JB_OK);
    scene_lights(jb, fog);
    ot = jb_ot_create(jb, jbi_frame_ot_size(jb), 64, &r);
    for (step = 0; step < 24; step++) {
        jb_vec3 t = {(float)(step * 7 - 80), (float)(step * 3 - 30), (float)(-step * 11)};
        jb_vec3 rot = {0.13f * (float)step, 0.29f * (float)step, 0.07f * (float)step};
        jb_vec3 sc = {1.0f, 0.8f + 0.02f * (float)step, 1.1f};
        jb_mat4 model = jb_mat4_trs(t, rot, sc);
        int extent;
        jbi_geom_poly p[2];

        /* Only faces that need no clipping are equal to console code: check
           the pipeline says so, so the comparison means something. */
        jbi_geom_check_mesh(&md.mesh, "t", &extent, detail, sizeof detail);
        jbi_frame_size(jb, &w, &h);
        check(what, jbi_geom_begin(&d, &jb->api->scene, &model, w, h, jbi_frame_ot_size(jb),
                                   extent, "t", detail, sizeof detail),
              JB_OK);
        jbi_geom_load(&jb->api->scene.gte, &d);
        for (i = 0; i < BOX_F; i++)
            if (jbi_geom_face(&jb->api->scene.gte, &d, &md.mesh, i, p) == 1) {
                faces++;
                exact += p[0].exact;
            }

        check(what, jb_begin_frame(jb, JB_RGB(10, 20, 30)), JB_OK);
        check(what, jb_draw_mesh(jb, &md.mesh, &model), JB_OK);
        check(what, jb_end_frame(jb), JB_OK);
        a = copy_frame(jb, &w, &h);

        check(what, jb_begin_frame(jb, JB_RGB(10, 20, 30)), JB_OK);
        jb_ot_clear(ot);
        hand_load(jb, &d);
        for (i = 0; i < BOX_F; i++)
            hand_face(jb, ot, &d, &md.mesh, i);
        check(what, jb_ot_draw(jb, ot), JB_OK);
        check(what, jb_end_frame(jb), JB_OK);
        b = copy_frame(jb, &w, &h);
        if (memcmp(a, b, (size_t)w * (size_t)h * 4) != 0) {
            int k, n = 0;

            int x0 = w, y0 = h, x1 = -1, y1 = -1;

            for (k = 0; k < w * h; k++)
                if (memcmp(a + 4 * k, b + 4 * k, 4) != 0) {
                    n++;
                    x0 = k % w < x0 ? k % w : x0;
                    x1 = k % w > x1 ? k % w : x1;
                    y0 = k / w < y0 ? k / w : y0;
                    y1 = k / w > y1 ? k / w : y1;
                }
            if (getenv("JB_DEBUG"))
                printf("  box %d,%d..%d,%d\n", x0, y0, x1, y1);
            if (differ++ < 3)
                printf("  %s step %d: %d pixels differ\n", what, step, n);
        }
        free(a);
        free(b);
    }
    check(what, differ, 0);
    check(what, faces > 50 && exact == faces, 1);
    printf("%s: 24 frames equal, %d faces\n", what, faces);
    jb_ot_destroy(ot);
    jb_destroy(jb);
}

/* ------------------------------------------------------------------------ */
/* Coverage: no holes and no pixel drawn twice */

enum { GRID = 10, CELL = 160 };

/* A floor of GRID x GRID quads at y = 0 around the origin, and a wall of
   4 x 2 quads at z = -400 facing +z, x -320..320, y 0..320. */
typedef struct big_mesh {
    jb_gte_vec pos[(GRID + 1) * (GRID + 1) + 15];
    jb_mesh_face faces[GRID * GRID + 8];
    jb_material mat;
    jb_mesh mesh;
} big_mesh;

static void make_floor(big_mesh *m)
{
    int i, j, nv = 0, nf = 0, base;

    memset(m, 0, sizeof *m);
    for (j = 0; j <= GRID; j++)
        for (i = 0; i <= GRID; i++) {
            m->pos[nv].x = (int16_t)((i - GRID / 2) * CELL);
            m->pos[nv].y = 0;
            m->pos[nv].z = (int16_t)((j - GRID / 2) * CELL);
            nv++;
        }
    for (j = 0; j < GRID; j++)
        for (i = 0; i < GRID; i++) {
            jb_mesh_face *f = &m->faces[nf++];
            int a = j * (GRID + 1) + i;

            /* Anticlockwise seen from above (+y): -x,+z  +x,+z  +x,-z  -x,-z. */
            f->vertices = 4;
            f->v[0] = (uint16_t)(a + GRID + 1);
            f->v[1] = (uint16_t)(a + GRID + 2);
            f->v[2] = (uint16_t)(a + 1);
            f->v[3] = (uint16_t)a;
        }
    base = nv;
    for (j = 0; j <= 2; j++)
        for (i = 0; i <= 4; i++) {
            m->pos[nv].x = (int16_t)(-320 + i * 160);
            m->pos[nv].y = (int16_t)(j * 160);
            m->pos[nv].z = -400;
            nv++;
        }
    for (j = 0; j < 2; j++)
        for (i = 0; i < 4; i++) {
            jb_mesh_face *f = &m->faces[nf++];
            int a = base + j * 5 + i;

            f->vertices = 4;
            f->v[0] = (uint16_t)a;
            f->v[1] = (uint16_t)(a + 1);
            f->v[2] = (uint16_t)(a + 6);
            f->v[3] = (uint16_t)(a + 5);
        }
    m->mat.unlit = 1;
    m->mat.color = JB_RGB(64, 64, 64);
    m->mat.blend = JB_BLEND_ADD;
    m->mesh.vertex_count = nv;
    m->mesh.positions = m->pos;
    m->mesh.face_count = nf;
    m->mesh.faces = m->faces;
    m->mesh.material_count = 1;
    m->mesh.materials = &m->mat;
}

/* How many of the floor and the wall the ray through screen point (sx, sy)
   meets, in double, the camera at (0, ey, ez) looking down -z, H the
   projection distance, between the near and far planes. */
static int ray_at(double sx, double sy, int w, int hgt, double hh, double ey, double ez,
                  double zn, double zf)
{
    double dx = (sx - w * 0.5) / hh, dy = -(sy - hgt * 0.5) / hh;
    double half = GRID * CELL / 2.0;
    int hits = 0;

    if (dy < 0.0) { /* the floor, y = 0, at depth t */
        double t = -ey / dy, x = dx * t, z = ez - t;

        hits += x > -half && x < half && z > -half && z < half && t > zn && t < zf;
    }
    {
        double t = ez + 400.0, x = dx * t, y = ey + dy * t;

        hits += t > zn && t < zf && x > -320 && x < 320 && y > 0 && y < 320;
    }
    return hits;
}

/* The same for a pixel, or -1 when an outline passes within two pixels
   of its centre (rounding decides there). */
static int ray(int px, int py, int w, int hgt, double hh, double ey, double ez, double zn,
               double zf)
{
    double cx = px + 0.5, cy = py + 0.5;
    int want = ray_at(cx, cy, w, hgt, hh, ey, ez, zn, zf), i, j;

    for (j = -1; j <= 1; j++)
        for (i = -1; i <= 1; i++)
            if (ray_at(cx + 2.0 * i, cy + 2.0 * j, w, hgt, hh, ey, ez, zn, zf) != want)
                return -1;
    return want;
}

static void coverage(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    static big_mesh m;
    jb_camera cam;
    int step, w, h, holes = 0, doubles = 0, checked = 0, x, y;
    const char *name = mode == JB_GEOMETRY_GTE ? "GTE" : "float";

    make_floor(&m);
    jb_set_geometry(jb, mode);
    jb_set_dither(jb, 0);
    for (step = 0; step < 40; step++) {
        double ez = 700.0 - step * 30.0, ey = 60.0;
        const uint8_t *px;
        double hh, zn, zf;
        jbi_geom_draw d;
        char detail[200];

        memset(&cam, 0, sizeof cam);
        cam.eye.x = 0.0f;
        cam.eye.y = (float)ey;
        cam.eye.z = (float)ez;
        cam.target.x = 0.0f;
        cam.target.y = (float)ey;
        cam.target.z = (float)ez - 100.0f;
        cam.z_near = 40.0f;
        cam.z_far = 3000.0f;
        check("walk camera", jb_set_camera(jb, &cam), JB_OK);
        check("walk frame", jb_begin_frame(jb, 0), JB_OK);
        check("walk mesh", jb_draw_mesh(jb, &m.mesh, NULL), JB_OK);
        check("walk end", jb_end_frame(jb), JB_OK);
        px = jb_frame(jb, &w, &h);
        jbi_geom_begin(&d, &jb->api->scene, NULL, w, h, 16, 0, "t", detail, sizeof detail);
        if (mode == JB_GEOMETRY_GTE) {
            hh = (double)d.r.h;
            zn = (double)d.near_z / d.scale;
        } else {
            hh = (double)d.fh;
            zn = 40.0;
        }
        zf = 3000.0;
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                int want = ray(x, y, w, h, hh, ey, ez, zn, zf);
                int layers = (px[4 * (y * w + x)] + 33) / 66; /* 64 a layer: 66 in the frame */

                if (want < 0)
                    continue;
                checked++;
                if (getenv("JB_DEBUG") && layers != want && holes + doubles < 60)
                    printf("cov %s step %d (%d, %d) want %d got %d\n", name, step, x, y, want,
                           layers);
                holes += layers < want;
                doubles += layers > want;
            }
    }
    printf("walk (%s): %d pixels checked over 40 frames, %d holes, %d drawn twice\n", name,
           checked, holes, doubles);
    check(name, holes, 0);
    check(name, doubles, 0);
    jb_destroy(jb);
}

/* ------------------------------------------------------------------------ */
/* Culling, ordering */

static int count_pixels(jb_context *jb, int *twice)
{
    int w, h, i, n = 0;
    const uint8_t *px = jb_frame(jb, &w, &h);

    *twice = 0;
    for (i = 0; i < w * h; i++) {
        n += px[4 * i] != 0;
        *twice += px[4 * i] > 100;
    }
    return n;
}

static void culling(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    static mesh_data md;
    jb_camera cam;
    jb_mat4 model = jb_mat4_trs((jb_vec3){0, 0, -400}, (jb_vec3){0.5f, 0.7f, 0.1f},
                                (jb_vec3){1, 1, 1});
    int n, twice, i;

    jb_set_geometry(jb, mode);
    jb_set_dither(jb, 0);
    box(&md, 80, NULL);
    for (i = 0; i < 2; i++) {
        md.mats[i].unlit = 1;
        md.mats[i].color = JB_RGB(64, 64, 64);
        md.mats[i].blend = JB_BLEND_ADD;
    }
    jb_begin_frame(jb, 0);
    jb_draw_mesh(jb, &md.mesh, &model);
    check("cube end", jb_end_frame(jb), JB_OK);
    n = count_pixels(jb, &twice);
    check("cube from outside: drawn", n > 2000, 1);
    check("cube from outside: no pixel twice", twice, 0);
    /* Double-sided: the back faces too, so most pixels twice. */
    md.mats[0].double_sided = md.mats[1].double_sided = 1;
    jb_begin_frame(jb, 0);
    jb_draw_mesh(jb, &md.mesh, &model);
    jb_end_frame(jb);
    count_pixels(jb, &twice);
    check("double-sided: pixels twice", twice > n / 2, 1);
    md.mats[0].double_sided = md.mats[1].double_sided = 0;
    /* From inside the cube (scaled up around the camera): nothing. */
    model = jb_mat4_scale(10, 10, 10);
    memset(&cam, 0, sizeof cam);
    cam.target.z = -1.0f;
    cam.z_near = 10.0f;
    jb_set_camera(jb, &cam);
    jb_begin_frame(jb, 0);
    check("inside", jb_draw_mesh(jb, &md.mesh, &model), JB_OK);
    jb_end_frame(jb);
    check("cube from inside: nothing", count_pixels(jb, &twice), 0);
    jb_destroy(jb);
}

static void ordering(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_gte_vec pos[8] = {{-50, -50, 0}, {50, -50, 0}, {50, 50, 0}, {-50, 50, 0},
                         {-50, -50, 0}, {50, -50, 0}, {50, 50, 0}, {-50, 50, 0}};
    jb_mesh_face f = {{0, 1, 2, 3}, 4, 0};
    jb_material mat;
    jb_mesh m;
    jb_mat4 near = jb_mat4_translate(0, 0, -300), far = jb_mat4_translate(20, 10, -900);
    int w, h;
    const uint8_t *px;

    jb_set_geometry(jb, mode);
    memset(&mat, 0, sizeof mat);
    memset(&m, 0, sizeof m);
    mat.unlit = 1;
    m.vertex_count = 4;
    m.positions = pos;
    m.face_count = 1;
    m.faces = &f;
    m.material_count = 1;
    m.materials = &mat;
    jb_begin_frame(jb, 0);
    mat.color = JB_RGB(255, 0, 0);
    jb_draw_mesh(jb, &m, &near); /* the near one first */
    mat.color = JB_RGB(0, 0, 255);
    jb_draw_mesh(jb, &m, &far);
    check("ordering end", jb_end_frame(jb), JB_OK);
    px = jb_frame(jb, &w, &h);
    check("near face over the far one", px[4 * (h / 2 * w + w / 2)] > 200 &&
                                            px[4 * (h / 2 * w + w / 2) + 2] == 0,
          1);
    jb_destroy(jb);
}

/* Through the frame: a quad at depth 2000 drawn first and
   a triangle behind it at 2001; the triangle must not sort nearer (it used
   to, its AVSZ3 scale being steeper than the quad's AVSZ4). */
static void tri_behind_quad(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_gte_vec quad[4] = {{-400, -400, 0}, {400, -400, 0}, {400, 400, 0}, {-400, 400, 0}};
    jb_gte_vec tri[3] = {{-400, -400, 0}, {400, -400, 0}, {0, 400, 0}};
    jb_mesh_face fq = {{0, 1, 2, 3}, 4, 0}, ft = {{0, 1, 2, 0}, 3, 0};
    jb_material mat;
    jb_mesh mq, mt;
    jb_mat4 at_q = jb_mat4_translate(0, 0, -2000), at_t = jb_mat4_translate(0, 0, -2001);
    const uint8_t *px;
    int w, h;
    char what[128];

    jb_set_geometry(jb, mode);
    memset(&mat, 0, sizeof mat);
    mat.unlit = 1;
    memset(&mq, 0, sizeof mq);
    mq.vertex_count = 4;
    mq.positions = quad;
    mq.face_count = 1;
    mq.faces = &fq;
    mq.material_count = 1;
    mq.materials = &mat;
    mt = mq;
    mt.vertex_count = 3;
    mt.positions = tri;
    mt.faces = &ft;
    jb_begin_frame(jb, 0);
    mat.color = JB_RGB(255, 0, 0);
    jb_draw_mesh(jb, &mq, &at_q);
    mat.color = JB_RGB(0, 0, 255);
    jb_draw_mesh(jb, &mt, &at_t);
    jb_end_frame(jb);
    px = jb_frame(jb, &w, &h);
    snprintf(what, sizeof what, "tri behind quad: (%s): the nearer quad over the farther triangle",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float");
    check(what, px[4 * (h / 2 * w + w / 2)] > 200 && px[4 * (h / 2 * w + w / 2) + 2] == 0, 1);
    jb_destroy(jb);
}

/* ------------------------------------------------------------------------ */
/* Billboards and lines */

static void billboards(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_texture tex;
    jb_billboard b;
    uint16_t texels[256];
    int w, h, x, y, found = 0, i, j;
    const uint8_t *px;

    jb_set_geometry(jb, mode);
    make_texture(jb, &tex);
    jb_vram_read(jb, tex.page_x, tex.page_y, 16, 16, texels);
    memset(&b, 0, sizeof b);
    b.texture = &tex;
    /* At 208 world units from the default camera a world unit is a pixel
       (H 208): 16 units wide shows the 16 texels one to a pixel. */
    b.position.z = -208.0f;
    b.width = 16.0f;
    jb_begin_frame(jb, 0);
    check("billboard 1:1", jb_draw_billboard(jb, &b), JB_OK);
    jb_end_frame(jb);
    px = jb_frame(jb, &w, &h);
    for (y = 0; y + 16 <= h && !found; y++)
        for (x = 0; x + 16 <= w && !found; x++) {
            int same = 1;

            for (j = 0; j < 16 && same; j++)
                for (i = 0; i < 16 && same; i++) {
                    const uint8_t *p = px + 4 * ((y + j) * w + x + i);
                    unsigned t = texels[j * 16 + i];

                    same = p[0] == widen5(t & 31) && p[1] == widen5((t >> 5) & 31) &&
                           p[2] == widen5((t >> 10) & 31);
                }
            if (same) {
                found = 1;
                check("billboard 1:1 centred", iabs(x + 8 - w / 2) <= 1 && iabs(y + 8 - h / 2) <= 1,
                      1);
            }
        }
    check("billboard 1:1: the texture exactly", found, 1);
    /* Twice as wide: a quad, drawn over about 32 x 32 pixels. */
    b.width = 32.0f;
    jb_begin_frame(jb, 0);
    check("billboard scaled", jb_draw_billboard(jb, &b), JB_OK);
    jb_end_frame(jb);
    {
        int n, twice;

        n = count_pixels(jb, &twice);
        check("billboard scaled: about 32 x 32", n >= 30 * 30 && n <= 34 * 34, 1);
    }
    b.position.z = 100.0f;
    jb_begin_frame(jb, 0);
    check("billboard behind", jb_draw_billboard(jb, &b), JB_OK);
    jb_end_frame(jb);
    {
        int twice;

        check("billboard behind: nothing", count_pixels(jb, &twice), 0);
    }
    /* Untextured and fogged: the tint moves to the fog colour. */
    /* So wide its size on screen overflows: drawn or not, with no
       conversion of an infinity to an integer (which the sanitizer build
       reports). */
    b.position.z = -300.0f;
    b.width = 3e38f;
    jb_begin_frame(jb, 0);
    check("billboard wider than the float range", jb_draw_billboard(jb, &b), JB_OK);
    jb_end_frame(jb);
    b.texture = NULL;
    b.position.z = -2000.0f;
    b.width = 200.0f;
    b.tint = JB_RGB(255, 0, 0);
    jb_set_fog(jb, JB_RGB(0, 0, 255), 100.0f, 1000.0f);
    jb_begin_frame(jb, 0);
    check("billboard fogged", jb_draw_billboard(jb, &b), JB_OK);
    jb_end_frame(jb);
    px = jb_frame(jb, &w, &h);
    check("billboard fogged: the fog colour",
          px[4 * (h / 2 * w + w / 2)] < 16 && px[4 * (h / 2 * w + w / 2) + 2] > 200, 1);
    jb_destroy(jb);
}

static void lines(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_line3d l;
    int twice;

    jb_set_geometry(jb, mode);
    memset(&l, 0, sizeof l);
    l.a.x = -100.0f;
    l.a.y = -20.0f;
    l.a.z = -500.0f;
    l.b.x = 30.0f;
    l.b.y = -20.0f;
    l.b.z = 200.0f; /* behind the camera */
    l.color_a = JB_RGB(255, 255, 255);
    l.color_b = JB_RGB(255, 0, 0);
    jb_begin_frame(jb, 0);
    check("line3d through the near plane", jb_draw_line3d(jb, &l), JB_OK);
    jb_end_frame(jb);
    check("line3d: drawn", count_pixels(jb, &twice) > 20, 1);
    l.a.z = 50.0f;
    jb_begin_frame(jb, 0);
    check("line3d behind", jb_draw_line3d(jb, &l), JB_OK);
    jb_end_frame(jb);
    check("line3d behind: nothing", count_pixels(jb, &twice), 0);
    jb_destroy(jb);
}

/* ------------------------------------------------------------------------ */
/* Errors */

static void errors(void)
{
    jb_context *jb = make(1, 1, 0, 0);
    static mesh_data md;
    jb_billboard b;
    jb_line3d l;
    jb_texture bad;
    jb_mat4 huge = jb_mat4_scale(1e6f, 1e6f, 1e6f), inf;
    const char *detail;
    jb_config c;
    jb_context *small;

    box(&md, 60, NULL);
    memset(&b, 0, sizeof b);
    b.width = 10.0f;
    b.position.z = -300.0f;
    memset(&l, 0, sizeof l);
    l.a.z = -100.0f;
    l.b.z = -200.0f;

    check("mesh NULL jb", jb_draw_mesh(NULL, &md.mesh, NULL), JB_ERROR_INVALID_ARGUMENT);
    check("billboard NULL jb", jb_draw_billboard(NULL, &b), JB_ERROR_INVALID_ARGUMENT);
    check("line3d NULL jb", jb_draw_line3d(NULL, &l), JB_ERROR_INVALID_ARGUMENT);
    check("mesh outside a frame", jb_draw_mesh(jb, &md.mesh, NULL), JB_ERROR_INVALID_ARGUMENT);
    check_str("mesh outside a frame: detail", jb_error_string(jb),
              "jb_draw_mesh: no frame begun (call jb_begin_frame first)");
    check("outside a frame: latched", jb_check(jb, &detail), JB_ERROR_INVALID_ARGUMENT);
    check_str("latched detail", detail, "jb_draw_mesh: no frame begun (call jb_begin_frame first)");
    check("billboard outside a frame", jb_draw_billboard(jb, &b), JB_ERROR_INVALID_ARGUMENT);
    check("line3d outside a frame", jb_draw_line3d(jb, &l), JB_ERROR_INVALID_ARGUMENT);
    jb_check(jb, NULL);

    jb_begin_frame(jb, 0);
    check("mesh NULL", jb_draw_mesh(jb, NULL, NULL), JB_ERROR_INVALID_ARGUMENT);
    check_str("mesh NULL: detail", jb_error_string(jb), "jb_draw_mesh: mesh is NULL");
    md.faces[2].v[1] = 99;
    check("mesh bad index", jb_draw_mesh(jb, &md.mesh, NULL), JB_ERROR_INVALID_ARGUMENT);
    check_str("mesh bad index: detail", jb_error_string(jb),
              "jb_draw_mesh: faces[2].v[1] is 99, but there are 24 vertices");
    md.faces[2].v[1] = 9;
    memset(&bad, 0, sizeof bad);
    bad.page_x = 30;
    bad.depth = JB_TEX_15BIT;
    md.mats[0].texture = &bad;
    check("mesh bad texture", jb_draw_mesh(jb, &md.mesh, NULL), JB_ERROR_INVALID_ARGUMENT);
    md.mats[0].texture = NULL;
    md.mats[1].blend = 7;
    check("mesh bad blend", jb_draw_mesh(jb, &md.mesh, NULL), JB_ERROR_INVALID_ARGUMENT);
    md.mats[1].blend = 0;
    check("mesh too large for the GTE", jb_draw_mesh(jb, &md.mesh, &huge),
          JB_ERROR_INVALID_ARGUMENT);
    inf = jb_mat4_identity();
    inf.m[12] = 1e30f * 1e30f;
    check("mesh not finite", jb_draw_mesh(jb, &md.mesh, &inf), JB_ERROR_INVALID_ARGUMENT);
    check_str("mesh not finite: detail", jb_error_string(jb),
              "jb_draw_mesh: model x view is not finite (or too large)");
    check("billboard NULL", jb_draw_billboard(jb, NULL), JB_ERROR_INVALID_ARGUMENT);
    b.width = 0.0f;
    check("billboard width 0", jb_draw_billboard(jb, &b), JB_ERROR_INVALID_ARGUMENT);
    b.width = 10.0f;
    b.height = -1.0f;
    check("billboard height negative", jb_draw_billboard(jb, &b), JB_ERROR_INVALID_ARGUMENT);
    b.height = 0.0f;
    b.tint = 0x1000000u;
    check("billboard tint", jb_draw_billboard(jb, &b), JB_ERROR_INVALID_ARGUMENT);
    b.tint = 0;
    b.blend = -1;
    check("billboard blend", jb_draw_billboard(jb, &b), JB_ERROR_INVALID_ARGUMENT);
    b.blend = 0;
    {
        jb_texture t;

        make_texture(jb, &t);
        b.texture = &t;
        b.u = 10;
        b.tw = 7;
        check("billboard texels outside", jb_draw_billboard(jb, &b), JB_ERROR_INVALID_ARGUMENT);
        check_str("billboard texels: detail", jb_error_string(jb),
                  "jb_draw_billboard: texels (10, 0) 7 x 0 are not within the texture's 16 x 16");
        b.texture = NULL;
        b.u = b.tw = 0;
    }
    check("line3d NULL", jb_draw_line3d(jb, NULL), JB_ERROR_INVALID_ARGUMENT);
    l.color_b = 0x1000000u;
    check("line3d colour", jb_draw_line3d(jb, &l), JB_ERROR_INVALID_ARGUMENT);
    l.color_b = 0;
    l.blend = 5;
    check("line3d blend", jb_draw_line3d(jb, &l), JB_ERROR_INVALID_ARGUMENT);
    l.blend = 0;
    l.a.x = 1e30f * 1e30f;
    check("line3d not finite", jb_draw_line3d(jb, &l), JB_ERROR_INVALID_ARGUMENT);
    l.a.x = 0.0f;
    check("good draws still fine", jb_draw_mesh(jb, &md.mesh, NULL) | jb_draw_billboard(jb, &b) |
                                       jb_draw_line3d(jb, &l),
          JB_OK);
    check("end returns the first failure", jb_end_frame(jb), JB_ERROR_INVALID_ARGUMENT);

    /* The camera below needs vertices multiplied by four. A preceding
       small mesh, or a line which needs no quantisation, must not let a
       larger mesh through. Changing path or camera must take effect on
       the very next draw, even in the same frame. */
    {
        jb_camera cam = {0};

        cam.z_far = 1024.0f;
        check("world camera", jb_set_camera(jb, &cam), JB_OK);
        check("world frame", jb_begin_frame(jb, 0), JB_OK);
        check("world line", jb_draw_line3d(jb, &l), JB_OK);
        check("world small", jb_draw_mesh(jb, &md.mesh, NULL), JB_OK);
        md.pos[0].x = 8192;
        check("world extent", jb_draw_mesh(jb, &md.mesh, NULL), JB_ERROR_INVALID_ARGUMENT);
        check_str("world extent detail", jb_error_string(jb),
                  "jb_draw_mesh: the mesh (coordinates up to 8192) is too large for the GTE "
                  "with this model matrix and camera: model x view needs its vertices x 4, "
                  "beyond 16 bits");
        check("world float", jb_set_geometry(jb, JB_GEOMETRY_FLOAT), JB_OK);
        check("world float extent", jb_draw_mesh(jb, &md.mesh, NULL), JB_OK);
        check("world GTE", jb_set_geometry(jb, JB_GEOMETRY_GTE), JB_OK);
        check("world GTE extent", jb_draw_mesh(jb, &md.mesh, NULL), JB_ERROR_INVALID_ARGUMENT);
        check("world reset", jb_set_camera(jb, NULL), JB_OK);
        check("world default extent", jb_draw_mesh(jb, &md.mesh, NULL), JB_OK);
        check("world end", jb_end_frame(jb), JB_ERROR_INVALID_ARGUMENT);
        box(&md, 60, NULL);
    }
    jb_destroy(jb);

    /* A full frame. */
    memset(&c, 0, sizeof c);
    c.max_primitives = 1;
    small = must_create(&c);
    {
        jb_mat4 model = jb_mat4_trs((jb_vec3){0, 0, -400}, (jb_vec3){0.5f, 0.7f, 0.1f},
                                    (jb_vec3){1, 1, 1});

        jb_begin_frame(small, 0);
        check("frame full", jb_draw_mesh(small, &md.mesh, &model), JB_ERROR_OUT_OF_MEMORY);
        check("frame full: end", jb_end_frame(small), JB_ERROR_OUT_OF_MEMORY);
    }
    jb_destroy(small);
}

/* ------------------------------------------------------------------------ */
/* Edge cases through the public API, each of which failed before its
   fix, and the per-draw depth bias. */

static jb_mesh one_tri(jb_gte_vec *pos, jb_mesh_face *f, jb_material *mat, uint32_t color)
{
    jb_mesh m;

    memset(&m, 0, sizeof m);
    memset(mat, 0, sizeof *mat);
    mat->unlit = 1;
    mat->double_sided = 1;
    mat->color = color;
    f->v[0] = 0;
    f->v[1] = 1;
    f->v[2] = 2;
    f->v[3] = 0;
    f->vertices = 3;
    f->material = 0;
    m.vertex_count = 3;
    m.positions = pos;
    m.face_count = 1;
    m.faces = f;
    m.material_count = 1;
    m.materials = mat;
    return m;
}

/* A pixel of a frame read back once (jb_frame converts the whole frame
   at each call, so loops over pixels read it once and use this). */
static const uint8_t *frame_px(const uint8_t *px, int w, int x, int y)
{
    return px + 4 * (y * w + x);
}

static const uint8_t *pixel(jb_context *jb, int x, int y)
{
    int w, h;
    const uint8_t *px = jb_frame(jb, &w, &h);

    return px + 4 * (y * w + x);
}

static int is_red(const uint8_t *p)
{
    return p[0] > 200 && p[2] < 40;
}

static int is_blue(const uint8_t *p)
{
    return p[2] > 200 && p[0] < 40;
}

static void billboard_field_limits(void)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_texture tex, hand;
    jb_billboard b;
    static mesh_data md;

    make_texture(jb, &tex);
    memset(&b, 0, sizeof b);
    b.texture = &tex;
    b.position.z = -300.0f;
    b.width = 10.0f;
    jb_begin_frame(jb, 0);
    b.u = 1;
    b.tw = 2147483647;
    check("billboard field limits: tw INT_MAX refused", jb_draw_billboard(jb, &b),
          JB_ERROR_INVALID_ARGUMENT);
    b.tw = 0;
    b.v = 1;
    b.th = 2147483647;
    check("billboard field limits: th INT_MAX refused", jb_draw_billboard(jb, &b),
          JB_ERROR_INVALID_ARGUMENT);
    b.v = b.th = b.u = 0;
    /* Friendly texture fields a hand-made texture could get wrong. */
    memset(&hand, 0, sizeof hand);
    hand.page_x = 64;
    hand.depth = JB_TEX_15BIT;
    hand.u = -2147483647 - 1;
    b.texture = &hand;
    check("billboard field limits: u INT_MIN refused", jb_draw_billboard(jb, &b),
          JB_ERROR_INVALID_ARGUMENT);
    hand.u = -1;
    check("billboard field limits: u -1 refused", jb_draw_billboard(jb, &b),
          JB_ERROR_INVALID_ARGUMENT);
    hand.u = 200;
    hand.width = 100;
    check("billboard field limits: past the page's edge refused", jb_draw_billboard(jb, &b),
          JB_ERROR_INVALID_ARGUMENT);
    hand.u = 0;
    hand.width = 24;
    hand.repeat = 1;
    check("billboard field limits: repeat not a power of two refused", jb_draw_billboard(jb, &b),
          JB_ERROR_INVALID_ARGUMENT);
    hand.width = 0;
    hand.repeat = 0;
    check("billboard field limits: hand-made zeros accepted", jb_draw_billboard(jb, &b), JB_OK);
    box(&md, 60, &hand);
    hand.u = 2147483647;
    check("billboard field limits: mesh texture u INT_MAX refused",
          jb_draw_mesh(jb, &md.mesh, NULL),
          JB_ERROR_INVALID_ARGUMENT);
    jb_end_frame(jb);
    jb_destroy(jb);
}

static void billboard_depth_order(void)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_billboard b;
    jb_line3d l;
    jb_gte_vec pos[3] = {{-10, -10, 0}, {10, -10, 0}, {0, 10, 0}};
    jb_mesh_face f;
    jb_material mat;
    jb_mesh m = one_tri(pos, &f, &mat, JB_RGB(0, 0, 255));
    jb_mat4 at = jb_mat4_translate(0.0f, 0.0f, -35.95f);

    /* Float path: a blue triangle at depth 35.95, then a red billboard
       just in front at 35.9. Both have the same integer depth (143 GTE
       units), so call order decides and the billboard, drawn later, shows;
       it must not sort farther than the triangle (its depth used to be
       rounded up, to 144, past the triangle's 143). */
    jb_set_geometry(jb, JB_GEOMETRY_FLOAT);
    memset(&b, 0, sizeof b);
    b.position.z = -35.9f;
    b.width = 4.0f;
    b.tint = JB_RGB(255, 0, 0);
    jb_begin_frame(jb, 0);
    jb_draw_mesh(jb, &m, &at);
    jb_draw_billboard(jb, &b);
    jb_end_frame(jb);
    check("billboard depth order: the nearer billboard over the farther triangle",
          is_red(pixel(jb, 160, 120)),
          1);
    /* The same for a line with both ends at 35.9. */
    memset(&l, 0, sizeof l);
    l.a.x = -2.0f;
    l.a.z = -35.9f;
    l.b.x = 2.0f;
    l.b.z = -35.9f;
    l.color_a = l.color_b = JB_RGB(255, 0, 0);
    jb_begin_frame(jb, 0);
    jb_draw_mesh(jb, &m, &at);
    jb_draw_line3d(jb, &l);
    jb_end_frame(jb);
    check("billboard depth order: the nearer line over the farther triangle",
          is_red(pixel(jb, 160, 120)), 1);
    jb_destroy(jb);
}

static void wide_line_both_sides(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_line3d l;
    char what[128];

    jb_set_geometry(jb, mode);
    memset(&l, 0, sizeof l);
    l.a.x = -1e20f;
    l.a.z = -100.0f;
    l.b.x = 1e20f;
    l.b.z = -100.0f;
    l.color_a = l.color_b = JB_RGB(255, 0, 0);
    jb_begin_frame(jb, 0);
    jb_draw_line3d(jb, &l);
    jb_end_frame(jb);
    snprintf(what, sizeof what,
             "wide line both sides: (%s): a wide line drawn left and right of the centre",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float");
    check(what, is_red(pixel(jb, 80, 120)) && is_red(pixel(jb, 240, 120)), 1);
    jb_destroy(jb);
}

static void huge_billboard_and_crop(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_billboard b;
    jb_texture tex;
    jb_texture_desc d;
    uint16_t texels[64];
    int i, red = 1;
    char what[128];
    static const int at[4][2] = {{157, 117}, {160, 117}, {157, 120}, {160, 120}};

    jb_set_geometry(jb, mode);
    /* A billboard far larger than the screen still shows its middle. */
    memset(&b, 0, sizeof b);
    b.position.z = -100.0f;
    b.width = 1e6f;
    b.tint = JB_RGB(255, 0, 0);
    jb_begin_frame(jb, 0);
    check("huge billboard and crop: huge billboard", jb_draw_billboard(jb, &b), JB_OK);
    jb_end_frame(jb);
    snprintf(what, sizeof what, "huge billboard and crop: (%s): a huge billboard covers the screen",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float");
    check(what, is_red(pixel(jb, 160, 120)) && is_red(pixel(jb, 5, 5)), 1);
    /* An 8 x 8 green texture with a red texel at (3, 3), cropped to that
       texel and magnified: red throughout, never the green beside it. */
    for (i = 0; i < 64; i++)
        texels[i] = i == 3 * 8 + 3 ? JB_RGB15(31, 0, 0) : JB_RGB15(0, 31, 0);
    memset(&d, 0, sizeof d);
    d.width = d.height = 8;
    d.depth = JB_TEX_15BIT;
    d.texels = texels;
    jb_texture_create(jb, &d, &tex);
    memset(&b, 0, sizeof b);
    b.texture = &tex;
    b.raw = 1;
    b.position.z = -100.0f;
    b.width = b.height = 8.0f / 2.08f;
    b.u = b.v = 3;
    b.tw = b.th = 1;
    jb_begin_frame(jb, 0);
    jb_draw_billboard(jb, &b);
    jb_end_frame(jb);
    for (i = 0; i < 4; i++)
        red &= is_red(pixel(jb, at[i][0], at[i][1]));
    snprintf(what, sizeof what,
             "huge billboard and crop: (%s): a one-texel crop samples only that texel",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float");
    check(what, red, 1);
    jb_destroy(jb);
}

static void near_plane_one(void)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_camera c;
    jb_gte_vec pos[3] = {{-10, -10, 0}, {10, -10, 0}, {0, 10, 0}};
    jb_mesh_face f1, f2;
    jb_material blue, red;
    jb_mesh mb = one_tri(pos, &f1, &blue, JB_RGB(0, 0, 255));
    jb_mesh mr = one_tri(pos, &f2, &red, JB_RGB(255, 0, 0));
    jb_mat4 far = jb_mat4_translate(0, 0, -40.0f), near = jb_mat4_translate(0, 0, -35.0f);

    /* z_near 1: the GTE path clips nearer than H / 2 + 1 anyway; both
       paths order over the same depths, so switching between them within
       a frame keeps the nearer (red, float path) over the farther (blue,
       GTE path). */
    memset(&c, 0, sizeof c);
    c.target.z = -1.0f;
    c.z_near = 1.0f;
    jb_set_camera(jb, &c);
    jb_begin_frame(jb, 0);
    jb_set_geometry(jb, JB_GEOMETRY_GTE);
    jb_draw_mesh(jb, &mb, &far);
    jb_set_geometry(jb, JB_GEOMETRY_FLOAT);
    jb_draw_mesh(jb, &mr, &near);
    jb_end_frame(jb);
    check("near plane one: paths switched in a frame keep the order", is_red(pixel(jb, 160, 120)),
          1);
    jb_destroy(jb);
}

static void tiny_field_of_view(void)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_camera c;
    jb_gte_vec pos[3] = {{-10, -10, -100}, {10, -10, -100}, {0, 10, -100}};
    jb_mesh_face f;
    jb_material mat;
    jb_mesh m = one_tri(pos, &f, &mat, JB_RGB(255, 0, 0));
    jb_mat4 s = jb_mat4_scale(1e-36f / 1024.0f, 1e-36f / 1024.0f, 1.0f);

    jb_set_geometry(jb, JB_GEOMETRY_FLOAT);
    memset(&c, 0, sizeof c);
    c.target.z = -1.0f;
    c.fov_y = 1e-36f;
    check("tiny field of view: narrow camera", jb_set_camera(jb, &c), JB_OK);
    jb_begin_frame(jb, 0);
    check("tiny field of view: draw", jb_draw_mesh(jb, &m, &s), JB_OK);
    jb_end_frame(jb);
    check("tiny field of view: a 1e-36 degree camera draws", is_red(pixel(jb, 160, 120)), 1);
    jb_destroy(jb);
}

static void depth_bias(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_gte_vec pos[3] = {{-40, -40, 0}, {40, -40, 0}, {0, 40, 0}};
    jb_mesh_face f1, f2;
    jb_material floor_mat, decal_mat;
    jb_mesh floor_m = one_tri(pos, &f1, &floor_mat, JB_RGB(255, 0, 0));
    jb_mesh decal = one_tri(pos, &f2, &decal_mat, JB_RGB(0, 0, 255));
    jb_mat4 at = jb_mat4_translate(0, 0, -500.0f);
    jb_mesh_draw d;
    char what[128];

    /* A decal at the same depth as the surface it lies on, drawn first:
       without a bias it shares the surface's bucket and the surface, drawn
       after it, covers it; biased nearer it sorts after and shows. */
    jb_set_geometry(jb, mode);
    memset(&d, 0, sizeof d);
    d.mesh = &decal;
    d.model = &at;
    jb_begin_frame(jb, 0);
    check("depth bias 0", jb_draw_mesh_ex(jb, &d), JB_OK);
    jb_draw_mesh(jb, &floor_m, &at);
    jb_end_frame(jb);
    snprintf(what, sizeof what, "no bias: the surface over the decal (%s)",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float");
    check(what, is_red(pixel(jb, 160, 120)), 1);
    d.depth_bias = -10.0f;
    jb_begin_frame(jb, 0);
    check("depth bias -10", jb_draw_mesh_ex(jb, &d), JB_OK);
    jb_draw_mesh(jb, &floor_m, &at);
    jb_end_frame(jb);
    snprintf(what, sizeof what, "biased nearer: the decal over the surface (%s)",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float");
    check(what, is_blue(pixel(jb, 160, 120)), 1);
    /* Errors. */
    jb_begin_frame(jb, 0);
    check("mesh_ex NULL", jb_draw_mesh_ex(jb, NULL), JB_ERROR_INVALID_ARGUMENT);
    check_str("mesh_ex NULL: detail", jb_error_string(jb), "jb_draw_mesh_ex: draw is NULL");
    d.depth_bias = 1e30f * 1e30f;
    check("mesh_ex bias not finite", jb_draw_mesh_ex(jb, &d), JB_ERROR_INVALID_ARGUMENT);
    d.depth_bias = 0.0f;
    d.tint = 0x1000000u;
    check("mesh_ex tint", jb_draw_mesh_ex(jb, &d), JB_ERROR_INVALID_ARGUMENT);
    d.tint = 0;
    d.mesh = NULL;
    check("mesh_ex mesh NULL", jb_draw_mesh_ex(jb, &d), JB_ERROR_INVALID_ARGUMENT);
    check_str("mesh_ex mesh NULL: detail", jb_error_string(jb), "jb_draw_mesh_ex: mesh is NULL");
    jb_end_frame(jb);
    jb_destroy(jb);
}

/* Through the frame: a triangle the guard band cuts,
   (-2000, 0, -100) u 0 to (0, 0, -1000) u 255, textured from a 256 x 1
   strip that is red below u 210 and blue from it. At the frame's left
   edge (0, 122) the affine u is about 245 (blue) and the
   perspective-correct one about 182 (red): each option must show its
   own, so both attribute sets reach the splitter. */
static void guard_cut_options(int mode)
{
    uint16_t strip[256];
    jb_texture_desc td;
    jb_gte_vec pos[3] = {{-2000, 0, -100}, {0, 0, -1000}, {0, -200, -1000}};
    uint8_t uv[6] = {0, 0, 255, 0, 255, 0};
    jb_mesh_face f;
    jb_material mat;
    jb_mesh m;
    int k, i;

    for (i = 0; i < 256; i++)
        strip[i] = i < 210 ? JB_RGB15(31, 0, 0) : JB_RGB15(0, 0, 31);
    for (k = 0; k < 2; k++) {
        jb_context *jb = make(1, 1, 0, k);
        jb_texture tex;
        char what[96];

        jb_set_geometry(jb, mode);
        memset(&td, 0, sizeof td);
        td.width = 256;
        td.height = 1;
        td.depth = JB_TEX_15BIT;
        td.texels = strip;
        check("guard cut options: strip", jb_texture_create(jb, &td, &tex), JB_OK);
        m = one_tri(pos, &f, &mat, 0);
        mat.texture = &tex;
        mat.raw = 1;
        m.uv = uv;
        jb_begin_frame(jb, 0);
        check("guard cut options: draw", jb_draw_mesh(jb, &m, NULL), JB_OK);
        jb_end_frame(jb);
        snprintf(what, sizeof what,
                 "guard cut options: (%s, %s): the option's own u at the guard cut",
                 mode == JB_GEOMETRY_GTE ? "GTE" : "float", k ? "perspective" : "affine");
        if (!check(what, k ? is_red(pixel(jb, 0, 122)) : is_blue(pixel(jb, 0, 122)), 1)) {
            const uint8_t *p = pixel(jb, 0, 122);

            printf("  %d %d %d\n", p[0], p[1], p[2]);
        }
        jb_destroy(jb);
    }
}

/* JB_TINT_BLACK: black where 0 is JB_NEUTRAL, in a material's colour, a
   mesh draw's tint and a billboard's tint. */
static int is_black(const uint8_t *p)
{
    return p[0] == 0 && p[1] == 0 && p[2] == 0;
}

static void tint_black(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_gte_vec pos[3] = {{-40, -40, 0}, {40, -40, 0}, {0, 40, 0}};
    jb_mat4 at = jb_mat4_translate(0, 0, -500.0f);
    const uint32_t grey = JB_RGB(200, 200, 200);
    jb_mesh_face f;
    jb_material mat;
    jb_mesh m = one_tri(pos, &f, &mat, JB_TINT_BLACK);
    jb_mesh_draw d;
    jb_billboard b;
    jb_texture tex;
    const char *name = mode == JB_GEOMETRY_GTE ? "GTE" : "float";
    char what[80];

    jb_set_geometry(jb, mode);
    make_texture(jb, &tex);
    jb_begin_frame(jb, grey);
    check("tint black: material", jb_draw_mesh(jb, &m, &at), JB_OK);
    jb_end_frame(jb);
    snprintf(what, sizeof what, "tint black: a material of JB_TINT_BLACK is black (%s)", name);
    check(what, is_black(pixel(jb, 160, 120)), 1);
    mat.color = JB_RGB(255, 0, 0);
    memset(&d, 0, sizeof d);
    d.mesh = &m;
    d.model = &at;
    d.tint = JB_TINT_BLACK;
    jb_begin_frame(jb, grey);
    check("tint black: mesh tint", jb_draw_mesh_ex(jb, &d), JB_OK);
    jb_end_frame(jb);
    snprintf(what, sizeof what, "tint black: a mesh tinted JB_TINT_BLACK is black (%s)", name);
    check(what, is_black(pixel(jb, 160, 120)), 1);
    d.tint = 0;
    jb_begin_frame(jb, grey);
    jb_draw_mesh_ex(jb, &d);
    jb_end_frame(jb);
    snprintf(what, sizeof what, "tint black: tint 0 leaves it red (%s)", name);
    check(what, is_red(pixel(jb, 160, 120)), 1);
    memset(&b, 0, sizeof b);
    b.texture = &tex;
    b.position.z = -208.0f;
    b.width = 16.0f;
    b.tint = JB_TINT_BLACK;
    jb_begin_frame(jb, grey);
    check("tint black: billboard", jb_draw_billboard(jb, &b), JB_OK);
    jb_end_frame(jb);
    snprintf(what, sizeof what, "tint black: a billboard tinted JB_TINT_BLACK is black (%s)",
             name);
    check(what, is_black(pixel(jb, 160, 120)), 1);
    check("tint black: the clear around it", is_black(pixel(jb, 100, 120)), 0);
    check("tint black: no error", jb_check(jb, NULL), JB_OK);
    jb_destroy(jb);
}

/* A mesh's u, v outside a (non-repeat) texture would sample whatever lies
   beside it in VRAM: refused, naming the face. */
static void mesh_uv_range(void)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_gte_vec pos[3] = {{-40, -40, 0}, {40, -40, 0}, {0, 40, 0}};
    uint8_t uv[6] = {0, 0, 15, 0, 0, 15};
    jb_mat4 at = jb_mat4_translate(0, 0, -500.0f);
    jb_mesh_face f;
    jb_material mat;
    jb_mesh m = one_tri(pos, &f, &mat, 0);
    jb_texture tex;

    make_texture(jb, &tex);
    mat.texture = &tex;
    m.uv = uv;
    jb_begin_frame(jb, 0);
    check("mesh uv: the texture's last texel", jb_draw_mesh(jb, &m, &at), JB_OK);
    uv[2] = 16;
    check("mesh uv: past the texture", jb_draw_mesh(jb, &m, &at), JB_ERROR_INVALID_ARGUMENT);
    check_str("mesh uv: detail", jb_error_string(jb),
              "jb_draw_mesh: faces[0].v[1] (vertex 1) has u, v (16, 0), outside its 16 x 16 "
              "texture");
    uv[2] = 15;
    uv[5] = 16;
    check("mesh uv: v past the texture", jb_draw_mesh(jb, &m, &at), JB_ERROR_INVALID_ARGUMENT);
    jb_end_frame(jb);
    jb_destroy(jb);
}

static void api_edge_cases(void)
{
    mesh_uv_range();
    tint_black(JB_GEOMETRY_GTE);
    tint_black(JB_GEOMETRY_FLOAT);
    billboard_field_limits();
    billboard_depth_order();
    wide_line_both_sides(JB_GEOMETRY_GTE);
    wide_line_both_sides(JB_GEOMETRY_FLOAT);
    huge_billboard_and_crop(JB_GEOMETRY_GTE);
    huge_billboard_and_crop(JB_GEOMETRY_FLOAT);
    near_plane_one();
    tiny_field_of_view();
    guard_cut_options(JB_GEOMETRY_GTE);
    guard_cut_options(JB_GEOMETRY_FLOAT);
    depth_bias(JB_GEOMETRY_GTE);
    depth_bias(JB_GEOMETRY_FLOAT);
}

/* ------------------------------------------------------------------------ */
/* Distant lines, wide billboards, shared buckets and covered frame edges. */

/* Red within a pixel of (x, y). */
static int red_near(jb_context *jb, int x, int y)
{
    int dx, dy, w, h;

    jb_frame_size(jb, &w, &h);
    for (dy = -1; dy <= 1; dy++)
        for (dx = -1; dx <= 1; dx++)
            if (x + dx >= 0 && x + dx < w && y + dy >= 0 && y + dy < h &&
                is_red(pixel(jb, x + dx, y + dy)))
                return 1;
    return 0;
}

static void distant_line(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_line3d l;
    char what[96];
    const char *name = mode == JB_GEOMETRY_GTE ? "GTE" : "float";

    jb_set_geometry(jb, mode);
    /* A diagonal through the view from ends 1e20 away: the same pixels as
       the same line with ends at +-100, (80, 199) and (240, 39) among
       them. */
    memset(&l, 0, sizeof l);
    l.a.x = l.a.y = -1e20f;
    l.a.z = -100.0f;
    l.b.x = l.b.y = 1e20f;
    l.b.z = -100.0f;
    l.color_a = l.color_b = JB_RGB(255, 0, 0);
    jb_begin_frame(jb, 0);
    check("distant line: diagonal", jb_draw_line3d(jb, &l), JB_OK);
    jb_end_frame(jb);
    snprintf(what, sizeof what, "distant line: (%s): a diagonal from ends 1e20 away", name);
    check(what, red_near(jb, 80, 199) && red_near(jb, 240, 39), 1);
    /* Ends at the largest floats, beyond the float range once scaled. */
    memset(&l, 0, sizeof l);
    l.a.x = -3.4028234e38f;
    l.a.z = -100.0f;
    l.b.x = 3.4028234e38f;
    l.b.z = -100.0f;
    l.color_a = l.color_b = JB_RGB(255, 0, 0);
    jb_begin_frame(jb, 0);
    check("distant line: FLT_MAX line", jb_draw_line3d(jb, &l), JB_OK);
    jb_end_frame(jb);
    snprintf(what, sizeof what, "distant line: (%s): a line from ends at FLT_MAX", name);
    check(what, red_near(jb, 80, 120) && red_near(jb, 240, 120), 1);
    jb_destroy(jb);
}

static void wide_billboard_texels(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    uint16_t two[2] = {JB_RGB15(31, 0, 0), JB_RGB15(0, 0, 31)};
    jb_texture_desc td;
    jb_texture tex;
    jb_billboard b;
    int x, all = 1;
    char what[96];

    /* Two texels, red then blue, across a billboard 10000 wide centred at
       x 80: its middle, where blue starts, lies off screen at about x 326,
       so every visible pixel is red, also after clipping. */
    jb_set_geometry(jb, mode);
    memset(&td, 0, sizeof td);
    td.width = 2;
    td.height = 1;
    td.depth = JB_TEX_15BIT;
    td.texels = two;
    jb_texture_create(jb, &td, &tex);
    memset(&b, 0, sizeof b);
    b.texture = &tex;
    b.raw = 1;
    b.position.x = 80.0f;
    b.position.z = -100.0f;
    b.width = 10000.0f;
    b.height = 100.0f;
    jb_begin_frame(jb, 0);
    check("wide billboard texels: billboard", jb_draw_billboard(jb, &b), JB_OK);
    jb_end_frame(jb);
    {
        int fw, fh;
        const uint8_t *fp = jb_frame(jb, &fw, &fh);

        for (x = 0; x < 320; x++)
            all &= is_red(frame_px(fp, fw, x, 120));
    }
    snprintf(what, sizeof what,
             "wide billboard texels: (%s): clipping keeps the texel boundary off screen",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float");
    check(what, all, 1);
    jb_destroy(jb);
}

static void bucket_across_paths(void)
{
    jb_config c;
    jb_context *jb;
    jb_billboard b;

    /* 65536 buckets: a blue billboard at depth 100.24 in the GTE path,
       then a red one at 100.2 in the float path. Both paths order by the
       same integer depth (400 GTE units here), so the farther one is never
       sorted after the nearer: red shows. */
    memset(&c, 0, sizeof c);
    c.ot_size = 65536;
    jb = must_create(&c);
    memset(&b, 0, sizeof b);
    b.width = 10.0f;
    jb_begin_frame(jb, 0);
    jb_set_geometry(jb, JB_GEOMETRY_GTE);
    b.position.z = -100.24f;
    b.tint = JB_RGB(0, 0, 255);
    jb_draw_billboard(jb, &b);
    jb_set_geometry(jb, JB_GEOMETRY_FLOAT);
    b.position.z = -100.2f;
    b.tint = JB_RGB(255, 0, 0);
    jb_draw_billboard(jb, &b);
    jb_end_frame(jb);
    check("bucket across paths: mixed paths order by one depth", is_red(pixel(jb, 160, 120)), 1);
    jb_destroy(jb);
}

/* Every pixel at every edge of the frame is drawn by geometry that
   covers it, in frames of several sizes, both paths: a wall in front of
   the camera reaching far past the screen on every side, and a floor
   from behind the camera to far ahead (cut by the near plane). The one
   exception is the console's: column 1023 of a frame 1024 wide, which no
   polygon reaches (its vertices end at x 1023 and its right edge is not
   drawn). */
static void frame_edges_covered(void)
{
    static const int sizes[][2] = {{320, 240}, {427, 240}, {640, 480}, {256, 512},
                                   {1024, 240}, {1024, 512}, {1, 1},     {17, 300}};
    jb_gte_vec wall[4] = {{-1000, -1000, 0}, {1000, -1000, 0}, {1000, 1000, 0}, {-1000, 1000, 0}};
    jb_gte_vec floor_pos[4] = {{-1000, 0, 100}, {1000, 0, 100}, {1000, 0, -1000},
                               {-1000, 0, -1000}};
    jb_mesh_face quad = {{0, 1, 2, 3}, 4, 0};
    jb_material mat;
    jb_mesh m;
    size_t si;
    int k, x, y;

    memset(&mat, 0, sizeof mat);
    mat.unlit = 1;
    mat.double_sided = 1;
    mat.color = JB_RGB(255, 0, 0);
    memset(&m, 0, sizeof m);
    m.vertex_count = 4;
    m.face_count = 1;
    m.faces = &quad;
    m.material_count = 1;
    m.materials = &mat;
    for (si = 0; si < sizeof sizes / sizeof sizes[0]; si++)
        for (k = 0; k < 4; k++) {
            int w = sizes[si][0], h = sizes[si][1], mode = k & 1, which = k >> 1, missing = 0;
            jb_config c;
            jb_context *jb;
            jb_mat4 at;
            char what[128];

            memset(&c, 0, sizeof c);
            c.width = w;
            c.height = h;
            jb = must_create(&c);
            jb_set_geometry(jb, mode);
            jb_set_dither(jb, 0);
            if (which == 0) {
                jb_mat4 s = jb_mat4_scale(10.0f, 10.0f, 1.0f), t = jb_mat4_translate(0, 0, -100);

                at = jb_mat4_mul(&t, &s);
                m.positions = wall;
            } else {
                jb_mat4 s = jb_mat4_scale(10.0f, 1.0f, 3.0f), t = jb_mat4_translate(0, -50, 0);

                at = jb_mat4_mul(&t, &s);
                m.positions = floor_pos;
            }
            jb_begin_frame(jb, 0);
            check("frame edges covered: draw", jb_draw_mesh(jb, &m, &at), JB_OK);
            jb_end_frame(jb);
            /* The wall: all four edges. The floor: the bottom row, and the
               left and right columns below the horizon (with a margin for
               where it fades into the distance at the horizon). */
            {
                int fw, fh;
                const uint8_t *fp = jb_frame(jb, &fw, &fh);

                for (y = 0; y < h; y++)
                    for (x = 0; x < w; x++) {
                        int edge = x == 0 || y == 0 || x == w - 1 || y == h - 1;

                        if (!edge || (w == 1024 && x == 1023))
                            continue;
                        if (which == 1 && y < h / 2 + 16)
                            continue;
                        missing += !is_red(frame_px(fp, fw, x, y));
                    }
            }
            snprintf(what, sizeof what,
                     "frame edges covered: %s, %s, %d x %d: every edge pixel drawn",
                     which ? "floor through the near plane" : "wall past the screen",
                     mode == JB_GEOMETRY_GTE ? "GTE" : "float", w, h);
            if (!check(what, missing, 0))
                printf("  %d missing\n", missing);
            if (w == 1024 && which == 0)
                check("frame edges covered: column 1022 of a 1024-wide frame drawn",
                      is_red(pixel(jb, 1022, h / 2)), 1);
            jb_destroy(jb);
        }
}

/* What the header promises of this case: a quad
   two of whose vertices land on one integer position (160, 120) with
   depths within 1/16 (SZ 1600 and 1696), so the console's precise-vertex
   table keeps one record for both. With affine texturing at 1x the
   friendly draw and console code (jb_gte_* and an ordering table) are
   equal; perspective-correct, the table's depth is the other vertex's and
   they may differ (documented: not checked here). Returns the pixels that
   differ. */
static int shared_position_quad(int persp)
{
    jb_gte_vec pos[4] = {{-10, -100, -160}, {0, 0, -400}, {1, 0, -424}, {50, -100, -1600}};
    uint8_t uv[8] = {255, 0, 0, 0, 0, 0, 255, 0};
    static uint16_t strip[256];
    jb_mesh_face f = {{0, 1, 2, 3}, 4, 0};
    jb_material mat;
    jb_mesh m;
    jb_texture_desc td;
    jb_texture tex;
    jbi_geom_draw d;
    jbi_geom_poly p[2];
    jb_context *jb = make(1, 1, 0, persp);
    jb_ot *ot;
    jb_result r;
    uint8_t *a, *b;
    int w, h, i, extent, n = 0;
    char detail[200];

    for (i = 0; i < 256; i++)
        strip[i] = (uint16_t)JB_RGB15(i & 31, (i >> 3) & 31, 31 - (i & 31));
    memset(&td, 0, sizeof td);
    td.width = 256;
    td.height = 1;
    td.depth = JB_TEX_15BIT;
    td.texels = strip;
    check("shared position quad: texture", jb_texture_create(jb, &td, &tex), JB_OK);
    memset(&mat, 0, sizeof mat);
    mat.unlit = 1;
    mat.double_sided = 1;
    mat.raw = 1;
    mat.texture = &tex;
    memset(&m, 0, sizeof m);
    m.vertex_count = 4;
    m.positions = pos;
    m.uv = uv;
    m.face_count = 1;
    m.faces = &f;
    m.material_count = 1;
    m.materials = &mat;
    jbi_geom_check_mesh(&m, "t", &extent, detail, sizeof detail);
    jbi_frame_size(jb, &w, &h);
    check("shared position quad: begin",
          jbi_geom_begin(&d, &jb->api->scene, NULL, w, h, jbi_frame_ot_size(jb),
                                         extent, "t", detail, sizeof detail),
          JB_OK);
    jbi_geom_load(&jb->api->scene.gte, &d);
    check("shared position quad: the quad is exact",
          jbi_geom_face(&jb->api->scene.gte, &d, &m, 0, p) == 1 && p[0].exact, 1);
    jb_begin_frame(jb, 0);
    check("shared position quad: draw", jb_draw_mesh(jb, &m, NULL), JB_OK);
    jb_end_frame(jb);
    a = copy_frame(jb, &w, &h);
    ot = jb_ot_create(jb, jbi_frame_ot_size(jb), 4, &r);
    jb_begin_frame(jb, 0);
    hand_load(jb, &d);
    check("shared position quad: console face", hand_face(jb, ot, &d, &m, 0), 1);
    jb_ot_draw(jb, ot);
    jb_end_frame(jb);
    b = copy_frame(jb, &w, &h);
    for (i = 0; i < w * h; i++)
        n += memcmp(a + 4 * i, b + 4 * i, 4) != 0;
    free(a);
    free(b);
    jb_ot_destroy(ot);
    jb_destroy(jb);
    return n;
}

/* A triangle reaching past the right edge of a
   frame 1024 wide, cut by the guard band's right plane. Its row 120 is red
   from x 1000 through 1022 (its whole 1x pixel at 4x) in both paths, at 1x
   and at 4x with precise vertices. (The GTE path stopped at 1021: the cut
   vertex, projected, truncated to 1022, and a polygon's right edge is not
   drawn.) Column 1023 is the console's limit (frame_edges_covered). */
static void right_plane_triangle(int mode, int scale)
{
    jb_gte_vec pos[3] = {{230, -50, -100}, {280, 0, -100}, {230, 50, -100}};
    jb_mesh_face f;
    jb_material mat;
    jb_mesh m = one_tri(pos, &f, &mat, JB_RGB(255, 0, 0));
    jb_config c;
    jb_context *jb;
    char what[128];
    int x, first = -1;

    memset(&c, 0, sizeof c);
    c.width = 1024;
    c.height = 240;
    c.scale = scale;
    c.precise_vertices = scale > 1;
    jb = must_create(&c);
    jb_set_geometry(jb, mode);
    jb_set_dither(jb, 0);
    jb_begin_frame(jb, 0);
    check("right plane triangle: triangle", jb_draw_mesh(jb, &m, NULL), JB_OK);
    jb_end_frame(jb);
    {
        int fw, fh;
        const uint8_t *fp = jb_frame(jb, &fw, &fh);

        for (x = 1023 * scale - 1; x >= 1000 * scale; x--)
            if (!is_red(frame_px(fp, fw, x, 120 * scale)))
                first = x;
    }
    snprintf(what, sizeof what,
             "right plane triangle: (%s, %dx): row 120 red from x 1000 through 1022",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float", scale);
    if (!check(what, first, -1))
        printf("  first gap at x %d\n", first);
    jb_destroy(jb);
}

static void clip_and_cover_cases(void)
{
    distant_line(JB_GEOMETRY_GTE);
    distant_line(JB_GEOMETRY_FLOAT);
    wide_billboard_texels(JB_GEOMETRY_GTE);
    wide_billboard_texels(JB_GEOMETRY_FLOAT);
    bucket_across_paths();
    check("clip and cover cases: one position, two depths: equal to console code at 1x, affine",
          shared_position_quad(0), 0);
    printf("perspective-correct, %d pixels differ (documented)\n", shared_position_quad(1));
    frame_edges_covered();
    right_plane_triangle(JB_GEOMETRY_GTE, 1);
    right_plane_triangle(JB_GEOMETRY_FLOAT, 1);
    right_plane_triangle(JB_GEOMETRY_GTE, 4);
    right_plane_triangle(JB_GEOMETRY_FLOAT, 4);
}

/* ------------------------------------------------------------------------ */
/* Small depth biases and planes within one depth. */

/* In the float path a depth bias is added to the depth before it
   is rounded, so a bias smaller than a step of OTZ still moves a draw
   across a bucket boundary its biased depth crosses. Red first, biased
   by bias, then blue at the same place unbiased, at depth 36.005 (GTE
   depth 144.02 with the default camera's scale of 4; 65536 buckets, one
   for each OTZ): biased by -0.01 (GTE -0.04) red's depth is 143.98, a
   whole depth nearer than blue's, and red shows; unbiased, blue (drawn
   later in the same bucket). The rounded bias alone was 0. kind: 0 a
   mesh, 1 a billboard, 2 a line. */
static int bias_red(int kind, float bias)
{
    jb_config c;
    jb_context *jb;
    int k, red;

    memset(&c, 0, sizeof c);
    c.ot_size = 65536;
    jb = must_create(&c);
    jb_set_geometry(jb, JB_GEOMETRY_FLOAT);
    jb_set_dither(jb, 0);
    jb_begin_frame(jb, 0);
    for (k = 0; k < 2; k++) {
        uint32_t color = k == 0 ? JB_RGB(255, 0, 0) : JB_RGB(0, 0, 255);
        float b = k == 0 ? bias : 0.0f;

        if (kind == 0) {
            jb_gte_vec pos[3] = {{-5, -5, 0}, {5, -5, 0}, {0, 5, 0}};
            jb_mesh_face f;
            jb_material mat;
            jb_mesh m = one_tri(pos, &f, &mat, color);
            jb_mat4 at = jb_mat4_translate(0.0f, 0.0f, -36.005f);
            jb_mesh_draw md;

            memset(&md, 0, sizeof md);
            md.mesh = &m;
            md.model = &at;
            md.depth_bias = b;
            check("bias red: mesh", jb_draw_mesh_ex(jb, &md), JB_OK);
        } else if (kind == 1) {
            jb_billboard bb;

            memset(&bb, 0, sizeof bb);
            bb.position.z = -36.005f;
            bb.width = 4.0f;
            bb.tint = color;
            bb.depth_bias = b;
            check("bias red: billboard", jb_draw_billboard(jb, &bb), JB_OK);
        } else {
            jb_line3d l;

            memset(&l, 0, sizeof l);
            l.a.x = -5.0f;
            l.a.z = l.b.z = -36.005f;
            l.b.x = 5.0f;
            l.color_a = l.color_b = color;
            l.depth_bias = b;
            check("bias red: line", jb_draw_line3d(jb, &l), JB_OK);
        }
    }
    jb_end_frame(jb);
    red = is_red(pixel(jb, 160, 120));
    jb_destroy(jb);
    return red;
}

static void small_bias(void)
{
    static const char *const names[3] = {"mesh", "billboard", "line"};
    char what[96];
    int kind;

    for (kind = 0; kind < 3; kind++) {
        snprintf(what, sizeof what, "small bias: (%s): unbiased, the later draw shows",
                 names[kind]);
        check(what, bias_red(kind, 0.0f), 0);
        snprintf(what, sizeof what, "small bias: (%s): a bias of -0.01 across a boundary shows",
                 names[kind]);
        check(what, bias_red(kind, -0.01f), 1);
    }
}

/* GTE planes within one integer depth draw. With the default
   camera (H 208, scale 256 for z_far 100.003) z_near 100.001 and z_far
   100.003 are GTE depths 25600.256 and 25600.768: ceil and floor cross,
   but a billboard at 100.002 (25600.512) is between the planes, at SZ
   25600. It was refused as an invalid depth range. */
static void close_planes(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_camera cam;
    jb_billboard bb;
    char what[96];
    const char *name = mode == JB_GEOMETRY_GTE ? "GTE" : "float";

    jb_set_geometry(jb, mode);
    memset(&cam, 0, sizeof cam);
    cam.target.z = -1.0f;
    cam.z_near = 100.001f;
    cam.z_far = 100.003f;
    check("close planes: camera", jb_set_camera(jb, &cam), JB_OK);
    memset(&bb, 0, sizeof bb);
    bb.position.z = -100.002f;
    bb.width = 10.0f;
    bb.tint = JB_RGB(255, 0, 0);
    jb_begin_frame(jb, 0);
    snprintf(what, sizeof what, "close planes: (%s): planes within one depth accepted", name);
    check(what, jb_draw_billboard(jb, &bb), JB_OK);
    jb_end_frame(jb);
    snprintf(what, sizeof what, "close planes: (%s): the billboard between them drawn", name);
    check(what, is_red(pixel(jb, 160, 120)), 1);
    jb_destroy(jb);
}

static void bias_and_plane_cases(void)
{
    small_bias();
    close_planes(JB_GEOMETRY_GTE);
    close_planes(JB_GEOMETRY_FLOAT);
}

/* ------------------------------------------------------------------------ */
/* Fixed cases through the public API, and properties over the classes
   they belong to. */

static uint32_t prop_rng = 5555;

static int rand_below(int n)
{
    prop_rng = prop_rng * 1103515245u + 12345u;
    return (int)((prop_rng >> 8) % (uint32_t)n);
}

static double rand_unit(void)
{
    return (double)rand_below(1 << 20) / (double)(1 << 20);
}

/* An asymmetric distant diagonal: the same visible line as ends at
   -+100 (red at (80, 199) and (240, 39)). */
static void asymmetric_diagonal(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_line3d l;
    char what[96];

    jb_set_geometry(jb, mode);
    memset(&l, 0, sizeof l);
    l.a.x = l.a.y = -1e20f;
    l.a.z = -100.0f;
    l.b.x = l.b.y = 2e20f;
    l.b.z = -100.0f;
    l.color_a = l.color_b = JB_RGB(255, 0, 0);
    jb_begin_frame(jb, 0);
    check("asymmetric diagonal: line", jb_draw_line3d(jb, &l), JB_OK);
    jb_end_frame(jb);
    snprintf(what, sizeof what,
             "asymmetric diagonal: (%s): an asymmetric diagonal from ends 1e20 and 2e20 away",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float");
    check(what, red_near(jb, 80, 199) && red_near(jb, 240, 39) && !red_near(jb, 80, 120), 1);
    jb_destroy(jb);
}

/*
 * A clipped billboard keeps every texel where the whole billboard
 * puts it, whatever its size. Random widths from a few pixels to 1e30
 * world units, centres across the screen, crops of 2..8 texels of a strip
 * of distinct colours, both paths: along the centre row, each pixel
 * shows the texel the unclipped billboard maps it to (its coordinate at
 * the pixel's centre, u0 at the left edge to u0 + tw - 1 at the right,
 * rounded to the nearest), but within two pixels of a texel boundary
 * (at 1x the GPU draws from whole-pixel vertices and samples at a pixel's
 * corner).
 */
static void billboard_texels_property(int mode)
{
    static uint16_t strip[8];
    jb_context *jb = make(1, 1, 0, 0);
    jb_texture_desc td;
    jb_texture tex;
    char what[96];
    int n, i, bad = 0, compared = 0;

    for (i = 0; i < 8; i++)
        strip[i] = (uint16_t)JB_RGB15(2 + 4 * i, 31 - 4 * i, 3 * i);
    memset(&td, 0, sizeof td);
    td.width = 8;
    td.height = 1;
    td.depth = JB_TEX_15BIT;
    td.texels = strip;
    check("billboard texels property: texture", jb_texture_create(jb, &td, &tex), JB_OK);
    jb_set_geometry(jb, mode);
    jb_set_dither(jb, 0);
    for (n = 0; n < 300; n++) {
        jb_billboard b;
        jbi_geom_draw d;
        jbi_geom_vertex c;
        double k, pw, cx, step, tm;
        int u0 = rand_below(7), tw = 2 + rand_below(7 - u0), x, w, h, fw, fh;
        const uint8_t *fp;
        char detail[200];

        if (tw > 8 - u0)
            tw = 8 - u0;
        memset(&b, 0, sizeof b);
        b.texture = &tex;
        b.raw = 1;
        b.u = u0;
        b.tw = tw;
        b.position.x = (float)(rand_unit() * 120.0 - 60.0);
        b.position.z = -100.0f;
        b.width = (float)pow(10.0, rand_unit() * 31.0 - 1.0);
        b.height = 30.0f;
        /* The unclipped billboard's numbers, as the draw takes them. */
        jbi_frame_size(jb, &w, &h);
        jbi_geom_begin(&d, &jb->api->scene, NULL, w, h, jbi_frame_ot_size(jb), JBI_GEOM_NO_MESH,
                       "t", detail, sizeof detail);
        if (!jbi_geom_point(&d, b.position, &c))
            continue;
        k = (mode == JB_GEOMETRY_GTE ? (double)d.r.h : d.fh) * (double)d.scale /
            (mode == JB_GEOMETRY_GTE ? (double)c.z : c.zf);
        pw = (double)b.width * k;
        if (pw < 1e6 && floor(pw + 0.5) == tw)
            continue; /* drawn as a rectangle, one texel a pixel */
        cx = (double)c.sx / 256.0;
        step = pw / (double)(tw - 1);
        tm = u0 + (tw - 1) * 0.5;
        jb_begin_frame(jb, 0);
        check("billboard texels property: billboard", jb_draw_billboard(jb, &b), JB_OK);
        jb_end_frame(jb);
        fp = jb_frame(jb, &fw, &fh);
        for (x = 0; x < w; x++) {
            /* The texel whose span of offsets from the centre holds the
               pixel's, (t - 0.5 - tm) step .. (t + 0.5 - tm) step (offsets,
               not coordinates: a huge step rounds a coordinate near the
               centre onto a boundary). */
            double off = (double)x + 0.5 - cx, edge = 1e300;
            int want = -1, got = -1, t;
            const uint8_t *p = frame_px(fp, fw, x, 120);

            if (fabs(off) > pw * 0.5 - 2.0)
                continue; /* outside, or at its edge */
            for (t = u0; t < u0 + tw; t++) {
                double lo = t == u0 ? -1e300 : ((double)t - 0.5 - tm) * step;
                double hi = t == u0 + tw - 1 ? 1e300 : ((double)t + 0.5 - tm) * step;

                if (off >= lo && off < hi)
                    want = t;
                if (t > u0)
                    edge = fabs(off - lo) < edge ? fabs(off - lo) : edge;
            }
            if (edge < 2.0)
                continue; /* at a texel boundary (vertices in whole pixels at 1x) */
            for (t = 0; t < 8; t++)
                if (p[0] >> 3 == 2 + 4 * t && p[1] >> 3 == 31 - 4 * t)
                    got = t;
            compared++;
            if (got != want) {
                if (bad++ < 3)
                    printf("  (%s): width %g, x %d shows texel %d, not %d\n",
                           mode == JB_GEOMETRY_GTE ? "GTE" : "float", (double)b.width, x, got,
                           want);
            }
        }
    }
    snprintf(what, sizeof what,
             "billboard texels property: (%s): every texel where the whole billboard puts it",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float");
    check(what, bad, 0);
    check("billboard texels property: many pixels compared", compared > 20000, 1);
    jb_destroy(jb);
}

/* Two texels red and blue across a billboard
   1e20 wide centred at x 80: every visible pixel red. */
static void huge_billboard_texel(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    uint16_t two[2] = {JB_RGB15(31, 0, 0), JB_RGB15(0, 0, 31)};
    jb_texture_desc td;
    jb_texture tex;
    jb_billboard b;
    int x, all = 1;
    char what[96];

    jb_set_geometry(jb, mode);
    memset(&td, 0, sizeof td);
    td.width = 2;
    td.height = 1;
    td.depth = JB_TEX_15BIT;
    td.texels = two;
    jb_texture_create(jb, &td, &tex);
    memset(&b, 0, sizeof b);
    b.texture = &tex;
    b.raw = 1;
    b.position.x = 80.0f;
    b.position.z = -100.0f;
    b.width = 1e20f;
    b.height = 100.0f;
    jb_begin_frame(jb, 0);
    check("huge billboard texel: billboard", jb_draw_billboard(jb, &b), JB_OK);
    jb_end_frame(jb);
    {
        int fw, fh;
        const uint8_t *fp = jb_frame(jb, &fw, &fh);

        for (x = 0; x < 320; x++)
            all &= is_red(frame_px(fp, fw, x, 120));
    }
    snprintf(what, sizeof what,
             "huge billboard texel: (%s): a billboard 1e20 wide keeps its texel boundary",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float");
    check(what, all, 1);
    jb_destroy(jb);
}

/* The GTE path's near plane raised to H / 2 + 1 (32766, H 65530)
   within one integer depth of the far plane (32766.75): blue at 32766.5
   in the GTE path, then red at 32766.25 in the float path. Both have key
   32766, so they share a bucket and the later draw, red, shows. */
static void raised_near_plane(void)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_camera cam;
    jb_billboard b;

    memset(&cam, 0, sizeof cam);
    cam.target.z = -1.0f;
    cam.projection = 65530.0f;
    cam.z_near = 1.0f;
    cam.z_far = 32766.75f;
    check("raised near plane: camera", jb_set_camera(jb, &cam), JB_OK);
    memset(&b, 0, sizeof b);
    b.width = 10.0f;
    jb_begin_frame(jb, 0);
    jb_set_geometry(jb, JB_GEOMETRY_GTE);
    b.position.z = -32766.5f;
    b.tint = JB_RGB(0, 0, 255);
    check("raised near plane: blue", jb_draw_billboard(jb, &b), JB_OK);
    jb_set_geometry(jb, JB_GEOMETRY_FLOAT);
    b.position.z = -32766.25f;
    b.tint = JB_RGB(255, 0, 0);
    check("raised near plane: red", jb_draw_billboard(jb, &b), JB_OK);
    jb_end_frame(jb);
    check("raised near plane: one key, one bucket in both paths (thin GTE range)",
          is_red(pixel(jb, 160, 120)), 1);
    jb_destroy(jb);
}

/*
 * A clipped face whose own vertices lie on the guard band's right
 * plane draws up to it. In a frame 1024 wide with H 511 (x = 1023 where
 * the view's x equals its depth), random triangles with two vertices on
 * that plane (x = |z|) and a third far to the left (past the left plane,
 * so the face is clipped), the float path at 1x and 4x and the GTE path at
 * 4x with precise vertices: every row between the two plane vertices (a
 * row's margin either way) has column 1022 drawn (its whole 1x pixel at
 * 4x).
 */
static void right_plane_property(int mode, int scale)
{
    jb_config cfg;
    jb_context *jb;
    jb_camera cam;
    char what[128];
    int n, bad = 0, rows = 0;

    memset(&cfg, 0, sizeof cfg);
    cfg.width = 1024;
    cfg.height = 240;
    cfg.scale = scale;
    cfg.precise_vertices = scale > 1;
    jb = must_create(&cfg);
    jb_set_geometry(jb, mode);
    jb_set_dither(jb, 0);
    memset(&cam, 0, sizeof cam);
    cam.target.z = -1.0f;
    cam.projection = 511.0f;
    jb_set_camera(jb, &cam);
    for (n = 0; n < 60; n++) {
        /* Depths beyond the GTE path's near plane, H / 2 + 1 = 256 GTE
           units (64 world units at the scale of 4). */
        int z = 70 + rand_below(930), y1 = -(z / 50 + rand_below(z / 5)), y2 = z / 50 + rand_below(z / 5);
        int z3 = z + rand_below(200) - 100, y, x, fw, fh;
        const uint8_t *fp;
        jb_gte_vec pos[3];
        jb_mesh_face f;
        jb_material mat;
        jb_mesh m;
        /* World y is up, the screen's down: y2 is the higher row. */
        double sy1 = 120.0 - 511.0 * y2 / z, sy2 = 120.0 - 511.0 * y1 / z;

        pos[0].x = (int16_t)z, pos[0].y = (int16_t)y1, pos[0].z = (int16_t)-z;
        pos[1].x = (int16_t)z, pos[1].y = (int16_t)y2, pos[1].z = (int16_t)-z;
        z3 = z3 < 70 ? 70 : z3;
        pos[2].x = (int16_t)-(4 * z3 + rand_below(4 * z3)), pos[2].y = (int16_t)(rand_below(z3 / 3));
        pos[2].z = (int16_t)-z3;
        m = one_tri(pos, &f, &mat, JB_RGB(255, 0, 0));
        jb_begin_frame(jb, 0);
        check("right plane property: draw", jb_draw_mesh(jb, &m, NULL), JB_OK);
        jb_end_frame(jb);
        fp = jb_frame(jb, &fw, &fh);
        for (y = (int)ceil(sy1) + 1; y <= (int)floor(sy2) - 2; y++) {
            if (y < 0 || y >= 240)
                continue;
            rows++;
            for (x = 1022 * scale; x < 1023 * scale; x++)
                if (!is_red(frame_px(fp, fw, x, y * scale + scale / 2))) {
                    if (bad++ < 3)
                        printf("  (%s, %dx): (%d %d %d) (%d %d %d) (%d %d %d), row %d, x "
                               "%d not drawn\n",
                               mode == JB_GEOMETRY_GTE ? "GTE" : "float", scale, pos[0].x,
                               pos[0].y, pos[0].z, pos[1].x, pos[1].y, pos[1].z, pos[2].x,
                               pos[2].y, pos[2].z, y, x);
                    break;
                }
        }
    }
    snprintf(what, sizeof what,
             "(%s, %dx): faces with vertices on the right plane reach column 1022",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float", scale);
    check(what, bad, 0);
    check("right plane property: rows compared", rows > 300, 1);
    jb_destroy(jb);
}

/* A lit face without normals, so thin that float products of its
   edges round its direction away: lit as given the exact normal. */
static void thin_face_light(void)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_gte_vec pos[3] = {{-30000, -29999, -100}, {0, 0, -100}, {1, 1, -100}};
    jb_mesh_face f;
    jb_material mat;
    jb_mesh m = one_tri(pos, &f, &mat, JB_RGB(255, 0, 0));
    jb_light l;
    jb_mat4 model = jb_mat4_identity();

    jb_set_geometry(jb, JB_GEOMETRY_FLOAT);
    jb_set_dither(jb, 0);
    mat.unlit = 0;
    jb_set_ambient(jb, 0);
    memset(&l, 0, sizeof l);
    l.direction.z = -1.0f;
    l.color = JB_RGB(255, 255, 255);
    jb_set_light(jb, 0, &l);
    /* x' = 1000000 (x - y), y' = 20 y, z' = z (column-major). */
    model.m[0] = 1000000.0f;
    model.m[4] = -1000000.0f;
    model.m[5] = 20.0f;
    jb_begin_frame(jb, 0);
    check("thin face light: draw", jb_draw_mesh(jb, &m, &model), JB_OK);
    jb_end_frame(jb);
    check("thin face light: a thin face without normals lit by its direction",
          is_red(pixel(jb, 130, 100)), 1);
    jb_destroy(jb);
}

/* A face biased nearer than the eye for one vertex (-1100) keeps
   that in its average (about 233 world units), so it sorts nearer than a
   billboard at 400 drawn after it. */
static void biased_face_order(void)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_gte_vec pos[3] = {{0, 60, -100}, {-500, -500, -2100}, {500, -500, -2100}};
    jb_mesh_face f;
    jb_material mat;
    jb_mesh m = one_tri(pos, &f, &mat, JB_RGB(255, 0, 0));
    jb_mesh_draw md;
    jb_billboard b;

    jb_set_geometry(jb, JB_GEOMETRY_FLOAT);
    memset(&md, 0, sizeof md);
    md.mesh = &m;
    md.depth_bias = -1200.0f;
    memset(&b, 0, sizeof b);
    b.position.z = -400.0f;
    b.width = 60.0f;
    b.tint = JB_RGB(0, 0, 255);
    jb_begin_frame(jb, 0);
    check("biased face order: mesh", jb_draw_mesh_ex(jb, &md), JB_OK);
    check("biased face order: billboard", jb_draw_billboard(jb, &b), JB_OK);
    jb_end_frame(jb);
    check("biased face order: a negative biased depth kept in the average",
          is_red(pixel(jb, 160, 120)), 1);
    jb_destroy(jb);
}

/* Draws m with model through jb_draw_mesh and as console code does
   (jb_gte_* and an ordering table); returns the pixels that differ, or
   -1 when the face is not exact or two of its vertices share an integer
   position (the documented exception). */
static int console_diff(jb_context *jb, const jb_mesh *m, const jb_mat4 *model)
{
    jbi_geom_draw d;
    jbi_geom_poly p[2];
    jb_ot *ot;
    jb_result r;
    uint8_t *a, *b;
    int w, h, i, extent, n = 0;
    char detail[200];

    jbi_geom_check_mesh(m, "t", &extent, detail, sizeof detail);
    jbi_frame_size(jb, &w, &h);
    if (jbi_geom_begin(&d, &jb->api->scene, model, w, h, jbi_frame_ot_size(jb), extent, "t",
                       detail, sizeof detail) != JB_OK)
        return -1;
    jbi_geom_load(&jb->api->scene.gte, &d);
    if (jbi_geom_face(&jb->api->scene.gte, &d, m, 0, p) != 1 || !p[0].exact)
        return -1;
    for (i = 0; i < p[0].n; i++) {
        int j;

        for (j = 0; j < i; j++)
            if (p[0].v[i].x == p[0].v[j].x && p[0].v[i].y == p[0].v[j].y)
                return -1;
    }
    jb_begin_frame(jb, 0);
    check("console diff: friendly draw", jb_draw_mesh(jb, m, model), JB_OK);
    jb_end_frame(jb);
    a = copy_frame(jb, &w, &h);
    ot = jb_ot_create(jb, jbi_frame_ot_size(jb), 4, &r);
    jb_begin_frame(jb, 0);
    hand_load(jb, &d);
    check("console diff: console face", hand_face(jb, ot, &d, m, 0), 1);
    jb_ot_draw(jb, ot);
    jb_end_frame(jb);
    b = copy_frame(jb, &w, &h);
    for (i = 0; i < w * h; i++)
        n += memcmp(a + 4 * i, b + 4 * i, 4) != 0;
    free(a);
    free(b);
    jb_ot_destroy(ot);
    return n;
}

static int same_texture(const jb_texture *a, const jb_texture *b)
{
    return a->page_x == b->page_x && a->page_y == b->page_y && a->depth == b->depth &&
           a->clut_x == b->clut_x && a->clut_y == b->clut_y && a->u == b->u && a->v == b->v &&
           a->width == b->width && a->height == b->height && a->repeat == b->repeat &&
           a->id == b->id && a->owner == b->owner;
}

/* Whether one of quad p's GPU triangles (cyclic 0 1 3 and 1 3 2) is past the
   GPU's extent limits, 1023 x 511. */
static int quad_past_limits(const jbi_geom_poly *p)
{
    int t, i, j;

    for (t = 0; t < 2; t++)
        for (i = 0; i < 3; i++)
            for (j = 0; j < i; j++) {
                static const int tris[2][3] = {{0, 1, 3}, {1, 3, 2}};
                const jbi_geom_vertex *a = &p->v[tris[t][i]], *b = &p->v[tris[t][j]];

                if (iabs(a->x - b->x) > 1023 || iabs(a->y - b->y) > 511)
                    return 1;
            }
    return 0;
}

/* Whether two records of the frame draw the same: every field but the
   place in the bucket, the ID and the flags told of the draw. */
static int same_record(const jbi_record *a, const jbi_record *b)
{
    int i, same = a->kind == b->kind && a->sub == b->sub && a->window == b->window &&
                  a->textured == b->textured && a->passes == b->passes && a->area == b->area &&
                  a->zclass == b->zclass && a->zexp == b->zexp && a->otz == b->otz &&
                  a->tw == b->tw && a->e3 == b->e3 && a->e4 == b->e4 &&
                  same_texture(&a->tex, &b->tex) &&
                  a->sp.known == b->sp.known && a->sp.positions == b->sp.positions &&
                  a->sp.has_pattr == b->sp.has_pattr && a->sp.skip == b->sp.skip &&
                  memcmp(a->sp.v, b->sp.v, sizeof a->sp.v) == 0 &&
                  memcmp(a->sp.zq, b->sp.zq, sizeof a->sp.zq) == 0 &&
                  memcmp(a->sp.pattr, b->sp.pattr, sizeof a->sp.pattr) == 0 &&
                  a->u.poly.vertices == b->u.poly.vertices &&
                  a->u.poly.gouraud == b->u.poly.gouraud && a->u.poly.blend == b->u.poly.blend &&
                  a->u.poly.texture == b->u.poly.texture && a->u.poly.raw == b->u.poly.raw;

    for (i = 0; i < 4; i++)
        same = same && memcmp(&a->u.poly.v[i], &b->u.poly.v[i], sizeof a->u.poly.v[i]) == 0;
    return same;
}

/*
 * What a mesh draw does with an exact face without the splitter is what
 * the splitter would do: a face in the frame recorded at once (add_plain
 * in draw3d.c) against the same polygon given as one not exact, which
 * always goes through the splitter; and a face beyond the frame, which
 * jbi_geom_draw.frame_only leaves out with its reason noted, against the
 * polygon it is without, which must record nothing for the same reasons.
 * Random faces in and around the frame, thin, flat and turned away too, and
 * faces that end within a pixel or two of each side of it, at half pixels.
 */
static void plain_faces(int mode)
{
    enum { V = 60, F = 4000 };
    static jb_gte_vec pos[V];
    static uint32_t col[V];
    static uint8_t uv[2 * V];
    static jb_mesh_face face[F];
    jb_material mat[4];
    jb_texture tex[2];
    jb_config cfg;
    jb_context *jb;
    jb_mesh m;
    jbi_geom_draw d;
    char detail[200];
    uint32_t seed = 777;
    int i, k, extent, w, h, bad = 0, plain = 0, beyond = 0, one_pass = 0, empty = 0, past = 0;

#define NEXT(n) ((int)((seed = seed * 1103515245u + 12345u) >> 16) % (n))
    memset(&cfg, 0, sizeof cfg);
    cfg.width = 320;
    cfg.height = 240;
    cfg.geometry = mode;
    cfg.scale = 2; /* the splitter goes by the precise positions too */
    cfg.precise_vertices = 1;
    cfg.max_primitives = 3 * F;
    jb = must_create(&cfg);
    make_texture(jb, &tex[0]);
    tex[1] = tex[0];
    tex[1].repeat = 1;
    for (i = 0; i < V; i++) {
        memset(&pos[i], 0, sizeof pos[i]);
        pos[i].x = (int16_t)(NEXT(900) - 450);
        pos[i].y = (int16_t)(NEXT(700) - 350);
        pos[i].z = (int16_t)(i % 3 == 0 ? 0 : NEXT(200) - 100);
        if (i % 5 == 4) /* close to the one before: thin faces */
            pos[i] = pos[i - 1], pos[i].x = (int16_t)(pos[i].x + 1);
        col[i] = (uint32_t)NEXT(0x7fff) * 511u & 0xffffffu;
        uv[2 * i] = (uint8_t)NEXT(16);
        uv[2 * i + 1] = (uint8_t)NEXT(16);
    }
    memset(face, 0, sizeof face);
    for (i = 0; i < F; i++) {
        face[i].vertices = (uint8_t)(3 + (i & 1));
        face[i].material = (uint16_t)NEXT(4);
        face[i].v[0] = (uint16_t)NEXT(V);
        for (k = 1; k < 4; k++) /* often neighbours, so thin or flat */
            face[i].v[k] = (uint16_t)(i % 4 < 2 ? NEXT(V) : (face[i].v[k - 1] + NEXT(3)) % V);
    }
    memset(mat, 0, sizeof mat);
    mat[1].texture = &tex[0];
    mat[1].blend = JB_BLEND_ADD;
    mat[2].texture = &tex[1];
    mat[2].raw = 1;
    mat[2].double_sided = 1;
    mat[3].unlit = 1;
    mat[3].color = JB_RGB(9, 99, 199);
    memset(&m, 0, sizeof m);
    m.vertex_count = V;
    m.positions = pos;
    m.uv = uv;
    m.face_count = F;
    m.faces = face;
    m.material_count = 4;
    m.materials = mat;
    for (k = 0; k < 3; k++) {
        jb_mat4 model = jb_mat4_translate(0.0f, 0.0f, k == 0 ? -300.0f : k == 1 ? -700.0f : -512.0f);

        if (k == 2) { /* a unit is half a pixel: vertices 0 to 1.5 pixels from a side */
            jb_camera cam;

            memset(&cam, 0, sizeof cam);
            cam.target.z = -1.0f;
            cam.projection = 256.0f;
            check("plain faces: camera", jb_set_camera(jb, &cam), JB_OK);
            for (i = 0; i < V; i++) {
                int side = i % 4, off = NEXT(7) - 3, along = NEXT(400) - 200;

                pos[i].x = (int16_t)(side == 0 ? off - 320 : side == 1 ? off + 320 : along);
                pos[i].y = (int16_t)(side == 2 ? off - 240 : side == 3 ? off + 240 : along);
                pos[i].z = 0;
            }
            for (i = 0; i < F; i++) {
                int side = NEXT(4), j;

                for (j = 0; j < 4; j++)
                    face[i].v[j] = (uint16_t)(4 * NEXT(V / 4) + side);
            }
        }
        m.colors = k ? col : NULL;
        check("plain faces: mesh", jbi_geom_check_mesh(&m, "t", &extent, detail, sizeof detail),
              JB_OK);
        jbi_frame_size(jb, &w, &h);
        check("plain faces: draw",
              jbi_geom_begin(&d, &jb->api->scene, &model, w, h, jbi_frame_ot_size(jb), extent, "t",
                             detail, sizeof detail),
              JB_OK);
        jbi_geom_load(&jb->api->scene.gte, &d);
        jb_begin_frame(jb, 0);
        for (i = 0; i < F; i++) {
            const jb_ot *ot = jb->api->frame_ot;
            jbi_geom_poly p[2], q[2];
            unsigned notes[2] = {0, 0}, why;
            int n, only, before, one;

            d.notes = &notes[0];
            d.frame_only = 0;
            n = jbi_geom_face(&jb->api->scene.gte, &d, &m, i, p);
            d.notes = &notes[1];
            d.frame_only = 1;
            only = jbi_geom_face(&jb->api->scene.gte, &d, &m, i, q);
            if (n != 1 || !p[0].exact) {
                bad += only != n || notes[0] != notes[1];
                continue;
            }
            before = ot->count;
            memset(&ot->rec[before], 0xaa, 2 * sizeof ot->rec[0]); /* a field left unset shows */
            jb->api->item_bits = 0;
            jbi_draw3d_add_face(jb, "t", p, 1);
            one = ot->count - before;
            why = jb->api->item_bits & ((1u << JBI_ITEM_FLAGS) - 1u);
            p[0].exact = 0;
            jb->api->item_bits = 0;
            jbi_draw3d_add_face(jb, "t", p, 1);
            if (ot->count - before != 2 * one) {
                /* A quad past the GPU's limits is two triangles only as an
                   exact one: nothing to compare. */
                bad += p[0].n != 4 || !quad_past_limits(&p[0]);
                past++;
                continue;
            }
            if (one == 1) {
                bad += !same_record(&ot->rec[before], &ot->rec[before + 1]);
                bad += only != 1;
                plain++;
                one_pass += p[0].passes != 0;
            }
            if (only == 0) {
                bad += one != 0 || (notes[0] | why) != notes[1];
                beyond++;
                empty += (notes[1] & JBI_GEOM_NOTE_EMPTY) != 0;
            } else {
                bad += notes[0] != notes[1];
            }
        }
        jb_end_frame(jb);
    }
#undef NEXT
    check("plain faces: as the splitter", bad, 0);
    check("plain faces: most compared", past < plain / 10, 1);
    check("plain faces: some recorded", plain > 500, 1);
    check("plain faces: some in one output", one_pass > 0, 1);
    check("plain faces: some beyond the frame", beyond > 100, 1);
    check("plain faces: some of those empty", empty > 0, 1);
    jb_destroy(jb);
}

static jb_context *wide_context(int scale)
{
    jb_config cfg;

    memset(&cfg, 0, sizeof cfg);
    cfg.width = 1024;
    cfg.height = 240;
    cfg.scale = scale;
    cfg.precise_vertices = scale > 1;
    return must_create(&cfg);
}

/*
 * A mesh draws the same wherever its vertices are in its arrays: the draw
 * keeps the vertices it has placed (JBI_GEOM_CACHE of them, by index), and
 * here a face's are all in one place, or in places far apart. 600 random
 * triangles and quads on 40 vertices, among them faces cut by the near plane
 * and the frame, with normals and colours, lit and not: the frame, the
 * debug IDs and the statistics compared, whole and with the frame's records
 * running out.
 */
static void vertex_places(int mode, int scale, int threads, int records)
{
    enum { V = 40, F = 600, SPREAD = JBI_GEOM_CACHE };
    static jb_gte_vec pos[2][V * SPREAD], nrm[2][V * SPREAD];
    static uint32_t col[2][V * SPREAD];
    static jb_mesh_face face[2][F];
    uint8_t *px[2];
    const uint32_t *ids;
    uint32_t *kept = NULL;
    jb_stats st[2];
    char what[96];
    uint32_t seed = 12345;
    int i, k, way, w = 0, h = 0, iw = 0, ih = 0;

#define NEXT(n) ((int)((seed = seed * 1103515245u + 12345u) >> 16) % (n))
    for (i = 0; i < V; i++) {
        jb_gte_vec p, n;

        memset(&p, 0, sizeof p);
        memset(&n, 0, sizeof n);
        p.x = (int16_t)(NEXT(700) - 350);
        p.y = (int16_t)(NEXT(500) - 250);
        p.z = (int16_t)(NEXT(700) - 600);
        n.x = (int16_t)(NEXT(4096) - 2048);
        n.y = (int16_t)(NEXT(4096) - 2048);
        n.z = (int16_t)(NEXT(4096) - 2048);
        for (way = 0; way < 2; way++) {
            int at = way ? i * SPREAD : i;

            pos[way][at] = p;
            nrm[way][at] = n;
            col[way][at] = JB_RGB(40 + 5 * i, 255 - 5 * i, 128);
        }
    }
    for (i = 0; i < F; i++) {
        memset(&face[0][i], 0, sizeof face[0][i]);
        face[0][i].vertices = 3 + (i & 1);
        face[0][i].material = i % 3 == 0;
        for (k = 0; k < face[0][i].vertices; k++)
            face[0][i].v[k] = NEXT(V);
        face[1][i] = face[0][i];
        for (k = 0; k < face[0][i].vertices; k++)
            face[1][i].v[k] *= SPREAD;
    }
#undef NEXT
    memset(st, 0, sizeof st);
    for (way = 0; way < 2; way++) {
        jb_material mat[2];
        jb_config cfg;
        jb_context *jb;
        jb_mesh m;

        memset(mat, 0, sizeof mat);
        mat[0].color = JB_RGB(255, 255, 255);
        mat[0].double_sided = 1;
        mat[1].color = JB_RGB(200, 100, 50);
        mat[1].double_sided = mat[1].unlit = 1;
        memset(&m, 0, sizeof m);
        m.positions = pos[way];
        m.normals = nrm[way];
        m.colors = col[way];
        m.vertex_count = V * SPREAD;
        m.faces = face[way];
        m.face_count = F;
        m.materials = mat;
        m.material_count = 2;
        memset(&cfg, 0, sizeof cfg);
        cfg.geometry = mode;
        cfg.scale = scale;
        cfg.precise_vertices = scale > 1;
        cfg.threads = threads;
        cfg.max_primitives = records;
        jb = must_create(&cfg);
        jb_set_debug_ids(jb, 1);
        jb_begin_frame(jb, 0);
        jb_draw_mesh(jb, &m, NULL);
        jb_end_frame(jb);
        px[way] = copy_frame(jb, &w, &h);
        ids = jb_frame_ids(jb, &iw, &ih);
        jb_frame_stats(jb, &st[way]);
        if (way == 0) {
            kept = must_alloc((size_t)iw * (size_t)ih * sizeof *kept);
            memcpy(kept, ids, (size_t)iw * (size_t)ih * sizeof *kept);
        } else {
            snprintf(what, sizeof what, "vertex places: %s, %dx, %d threads, %d records",
                     mode == JB_GEOMETRY_GTE ? "gte" : "float", scale, threads, records);
            check(what, memcmp(px[0], px[1], (size_t)w * (size_t)h * 4), 0);
            check("vertex places: IDs", memcmp(kept, ids, (size_t)iw * (size_t)ih * sizeof *kept), 0);
            check("vertex places: statistics", memcmp(&st[0], &st[1], sizeof st[0]), 0);
            check("vertex places: faces drawn", records > 0 || st[0].faces_recorded > 50, 1);
        }
        jb_destroy(jb);
    }
    free(px[0]);
    free(px[1]);
    free(kept);
}

/* An exact face whose first two vertices
   project just inside the right plane, the GTE's record past 1023: at 4x
   with precise vertices it draws (4092, 480) and (4093, 480) as console
   code does. */
static void right_plane_exact_face(void)
{
    jb_context *jb = wide_context(4);
    jb_gte_vec pos[3] = {{293, 401, -803}, {293, -131, -803}, {270, 0, -803}};
    jb_mesh_face f;
    jb_material mat;
    jb_mesh m = one_tri(pos, &f, &mat, JB_RGB(255, 0, 0));
    jb_mat4 model = jb_mat4_scale(0.25f, 0.0625f, 0.125f);
    jb_camera cam;

    memset(&cam, 0, sizeof cam);
    cam.target.z = -1.0f;
    cam.projection = 700.0f;
    jb_set_camera(jb, &cam);
    jb_set_dither(jb, 0);
    check("right plane exact face: equal to console code at the right edge",
          console_diff(jb, &m, &model), 0);
    jb_begin_frame(jb, 0);
    jb_draw_mesh(jb, &m, &model);
    jb_end_frame(jb);
    check("right plane exact face: the GTE's sub-pixel coverage past 1023",
          is_red(pixel(jb, 4092, 480)) && is_red(pixel(jb, 4093, 480)), 1);
    jb_destroy(jb);
}

/*
 * The class: exact faces at the right edge of a frame 1024 wide
 * draw what console code draws. Random projection distances, depths and
 * model scales (so the view's coordinates have fractions, which the
 * GTE's integer IR and SZ and its divide turn into a record past 1023 for
 * a vertex whose exact projection is just inside, the more so the nearer
 * it is: depths just past the near plane), triangles with two
 * vertices aimed within the last two columns and one further in, 1x and
 * 4x with precise vertices: every exact one (no two vertices on one
 * integer position) gives the same pixels as console code.
 */
static void right_plane_exact_property(int scale)
{
    jb_context *jb = wide_context(scale);
    char what[96];
    int n, compared = 0, bad = 0;

    jb_set_dither(jb, 0);
    for (n = 0; n < 120; n++) {
        jb_camera cam;
        jb_gte_vec pos[3];
        jb_mesh_face f;
        jb_material mat;
        jb_mesh m;
        /* View depths just past the near plane (H / 2 + 1), where the
           GTE's whole SZ moves a vertex at the edge furthest (about 511 /
           SZ pixels a unit): z is world units, a quarter of the view's. */
        double hh = 300.0 + rand_below(600), z = (hh / 2.0 + 2.0 + rand_below(300)) / 4.0;
        float ms[3];
        jb_mat4 model;
        int i, diff;

        for (i = 0; i < 3; i++)
            ms[i] = (float)(1 + rand_below(16)) / 16.0f;
        model = jb_mat4_scale(ms[0], ms[1], ms[2]);

        memset(&cam, 0, sizeof cam);
        cam.target.z = -1.0f;
        cam.projection = (float)hh;
        jb_set_camera(jb, &cam);
        for (i = 0; i < 3; i++) {
            double sx = i < 2 ? 1022.2 + rand_unit() * 0.79 : 900.0 + rand_unit() * 90.0;
            double sy = i == 0 ? rand_unit() * 100.0 : i == 1 ? 140.0 + rand_unit() * 99.0
                                                              : 60.0 + rand_unit() * 120.0;
            double wz = z / ms[2];

            /* The default far plane's scale is 4 (view = 4 x world), the
               model's scale on top. */
            pos[i].x = (int16_t)floor((sx - 512.0) * z / hh / ms[0] + 0.5);
            pos[i].y = (int16_t)floor(-(sy - 120.0) * z / hh / ms[1] + 0.5);
            pos[i].z = (int16_t)-(wz > 32767.0 ? 32767.0 : wz);
        }
        m = one_tri(pos, &f, &mat, JB_RGB(255, 0, 0));
        diff = console_diff(jb, &m, &model);
        if (diff < 0)
            continue;
        compared++;
        if (diff != 0 && bad++ < 3)
            printf("  (%dx): H %g z %g: %d pixels differ from console code\n", scale, hh, z,
                   diff);
    }
    snprintf(what, sizeof what,
             "right plane exact property: (%dx): exact faces at the right edge equal console code",
             scale);
    check(what, bad, 0);
    check("right plane exact property: faces compared", compared > 30, 1);
    jb_destroy(jb);
}

/*
 * A billboard or line draws in the GTE path wherever it does in the
 * float path, the mesh registers' limits notwithstanding (points and
 * segments never use them). Random cameras far from the origin (x up to
 * 1e9) and depth ranges from wide to a thousandth of their distance, a
 * billboard between the planes and a line across it: both paths accept
 * both draws, and both draw the centre pixel.
 */
static void far_points_property(void)
{
    jb_context *jb = make(1, 1, 0, 0);
    int n, bad = 0, compared = 0;

    jb_set_dither(jb, 0);
    for (n = 0; n < 200; n++) {
        jb_camera cam;
        jb_billboard b;
        jb_line3d l;
        double near = pow(10.0, rand_unit() * 5.0 - 3.0);
        double far = near * (1.0 + pow(10.0, rand_unit() * 6.0 - 3.0));
        int mode, ok[2], drawn[2];

        memset(&cam, 0, sizeof cam);
        cam.eye.x = (float)floor(pow(10.0, rand_unit() * 9.0));
        cam.eye.y = (float)(rand_below(2001) - 1000);
        cam.target = cam.eye;
        cam.target.z = -1.0f;
        cam.z_near = (float)near;
        cam.z_far = (float)far;
        if (jb_set_camera(jb, &cam) != JB_OK || !(cam.z_near < cam.z_far))
            continue;
        memset(&b, 0, sizeof b);
        b.position = cam.eye;
        b.position.z = (float)-((near + far) * 0.5);
        if (!((double)-b.position.z > near && (double)-b.position.z < far))
            continue;
        b.width = (float)((near + far) * 0.1);
        b.tint = JB_RGB(255, 0, 0);
        memset(&l, 0, sizeof l);
        l.a = l.b = b.position;
        l.a.y -= b.width;
        l.b.y += b.width;
        l.color_a = l.color_b = JB_RGB(255, 0, 0);
        for (mode = 0; mode < 2; mode++) {
            jb_set_geometry(jb, mode);
            jb_begin_frame(jb, 0);
            ok[mode] = jb_draw_billboard(jb, &b) == JB_OK;
            jb_end_frame(jb);
            drawn[mode] = is_red(pixel(jb, 160, 120));
            jb_begin_frame(jb, 0);
            ok[mode] += 2 * (jb_draw_line3d(jb, &l) == JB_OK);
            jb_end_frame(jb);
            drawn[mode] += 2 * is_red(pixel(jb, 160, 120));
        }
        jb_check(jb, NULL);
        compared++;
        if (ok[0] != 3 || ok[1] != 3 || drawn[0] != drawn[1] || drawn[0] != 3) {
            if (bad++ < 3)
                printf("  eye x %g, near %g, far %g: accepted %d %d, drawn %d %d\n",
                       (double)cam.eye.x, near, far, ok[0], ok[1], drawn[0], drawn[1]);
        }
    }
    check("far points property: billboards and lines draw in the GTE path where they do in float",
          bad, 0);
    check("far points property: cameras compared", compared > 100, 1);
    jb_destroy(jb);
}

/* Billboards and lines far from the origin or in a tiny depth range. */
static void far_points(void)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_camera cam;
    jb_billboard b;
    jb_line3d l;

    jb_set_geometry(jb, JB_GEOMETRY_GTE);
    memset(&cam, 0, sizeof cam);
    cam.eye.x = 1e9f;
    cam.target.x = 1e9f;
    cam.target.z = -1.0f;
    jb_set_camera(jb, &cam);
    memset(&b, 0, sizeof b);
    b.position.x = 1e9f;
    b.position.z = -100.0f;
    b.width = 20.0f;
    b.tint = JB_RGB(255, 0, 0);
    memset(&l, 0, sizeof l);
    l.a = l.b = b.position;
    l.a.y = -50.0f;
    l.b.y = 50.0f;
    l.color_a = l.color_b = JB_RGB(255, 0, 0);
    jb_begin_frame(jb, 0);
    check("far points: a billboard far from the origin (GTE)", jb_draw_billboard(jb, &b), JB_OK);
    check("far points: a line far from the origin (GTE)", jb_draw_line3d(jb, &l), JB_OK);
    jb_end_frame(jb);
    check("far points: drawn", is_red(pixel(jb, 160, 120)), 1);
    memset(&cam, 0, sizeof cam);
    cam.target.z = -1.0f;
    cam.z_near = 0.001f;
    cam.z_far = 0.05f;
    jb_set_camera(jb, &cam);
    b.position.x = 0.0f;
    b.position.z = -0.02f;
    b.width = 0.004f;
    jb_begin_frame(jb, 0);
    check("far points: a billboard with a tiny depth range (GTE)", jb_draw_billboard(jb, &b),
          JB_OK);
    jb_end_frame(jb);
    check("far points: drawn (tiny range)", is_red(pixel(jb, 160, 120)), 1);
    jb_destroy(jb);
}

/* A line lying on the near plane (z_near 100: both ends at view
   depth 400 exactly) draws, as it does just beyond it. */
static void line_on_near_plane(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    jb_camera cam;
    jb_line3d l;
    char what[96];
    int fw, fh, x, y, red = 0;
    const uint8_t *fp;

    jb_set_geometry(jb, mode);
    memset(&cam, 0, sizeof cam);
    cam.target.z = -1.0f;
    cam.z_near = 100.0f;
    jb_set_camera(jb, &cam);
    memset(&l, 0, sizeof l);
    l.a.x = -40.0f;
    l.a.y = -1.0f;
    l.a.z = -100.0f;
    l.b.x = 8.0f;
    l.b.y = -0.01f;
    l.b.z = -100.0f;
    l.color_a = l.color_b = JB_RGB(255, 0, 0);
    jb_begin_frame(jb, 0);
    check("line on near plane: line", jb_draw_line3d(jb, &l), JB_OK);
    jb_end_frame(jb);
    fp = jb_frame(jb, &fw, &fh);
    for (y = 0; y < fh; y++)
        for (x = 0; x < fw; x++)
            red += is_red(frame_px(fp, fw, x, y));
    snprintf(what, sizeof what, "line on near plane: (%s): a line on the near plane drawn",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float");
    if (!check(what, red > 50, 1))
        printf("  %d red pixels\n", red);
    jb_destroy(jb);
}

/* Two additive triangles sharing edge AB, one clipped (ABC, past
   the left plane) and one exact (ADB), with A on the right plane of a
   frame 1024 wide (H 511): the shared edge is drawn once, so no pixel
   gets the red twice (64 each: about 66 once, 132 twice). */
static void shared_clipped_edge(int mode)
{
    jb_context *jb = wide_context(1);
    jb_gte_vec pos[4] = {{100, 15, -100}, {80, -15, -100}, {-400, 0, -100}, {100, -15, -100}};
    jb_mesh_face f[2] = {{{0, 1, 2, 0}, 3, 0}, {{0, 3, 1, 0}, 3, 0}};
    jb_material mat;
    jb_mesh m;
    jb_camera cam;
    char what[96];
    int fw, fh, x, y, twice = 0, drawn = 0;
    const uint8_t *fp;

    jb_set_geometry(jb, mode);
    jb_set_dither(jb, 0);
    memset(&cam, 0, sizeof cam);
    cam.target.z = -1.0f;
    cam.projection = 511.0f;
    jb_set_camera(jb, &cam);
    memset(&mat, 0, sizeof mat);
    mat.unlit = 1;
    mat.double_sided = 1;
    mat.blend = JB_BLEND_ADD;
    mat.color = JB_RGB(64, 0, 0);
    memset(&m, 0, sizeof m);
    m.vertex_count = 4;
    m.positions = pos;
    m.face_count = 2;
    m.faces = f;
    m.material_count = 1;
    m.materials = &mat;
    jb_begin_frame(jb, 0);
    check("shared clipped edge: draw", jb_draw_mesh(jb, &m, NULL), JB_OK);
    jb_end_frame(jb);
    fp = jb_frame(jb, &fw, &fh);
    for (y = 0; y < fh; y++)
        for (x = 0; x < fw; x++) {
            int r = frame_px(fp, fw, x, y)[0];

            drawn += r > 0;
            twice += r > 100;
        }
    snprintf(what, sizeof what,
             "shared clipped edge: (%s): a clipped and an exact face share an edge once",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float");
    if (!check(what, twice == 0 && drawn > 1000, 1))
        printf("  %d pixels drawn, %d of them twice\n", drawn, twice);
    jb_destroy(jb);
}

static void property_cases(void)
{
    asymmetric_diagonal(JB_GEOMETRY_GTE);
    asymmetric_diagonal(JB_GEOMETRY_FLOAT);
    huge_billboard_texel(JB_GEOMETRY_GTE);
    huge_billboard_texel(JB_GEOMETRY_FLOAT);
    billboard_texels_property(JB_GEOMETRY_GTE);
    billboard_texels_property(JB_GEOMETRY_FLOAT);
    raised_near_plane();
    /* Not the GTE path at 1x: there the face's own vertex keeps the GTE's
       1022 so as to meet an exact neighbour (the header's known
       limit), and its edge stops a column short. */
    right_plane_property(JB_GEOMETRY_FLOAT, 1);
    right_plane_property(JB_GEOMETRY_GTE, 4);
    right_plane_property(JB_GEOMETRY_FLOAT, 4);
    thin_face_light();
    biased_face_order();
    right_plane_exact_face();
    right_plane_exact_property(1);
    right_plane_exact_property(4);
    far_points();
    far_points_property();
    line_on_near_plane(JB_GEOMETRY_GTE);
    line_on_near_plane(JB_GEOMETRY_FLOAT);
    shared_clipped_edge(JB_GEOMETRY_GTE);
    shared_clipped_edge(JB_GEOMETRY_FLOAT);
}

/*
 * The seam fix (a cut polygon's precise vertex drawn where a passed-through
 * one draws it) and the precise pass's culling: three fixed cases, each drawn on the GTE path with
 * the default camera, a model scale of 0.731 and a small translation, the
 * frame's RGBA hashed (FNV-1a 64).
 *   - 1: an unlit, double-sided, textured Gouraud triangle the splitter
 *     cuts: its 1x and non-precise 2x frames must be those from before
 *     the seam fix (hashes from the build just before it): the fix is the
 *     precise pass's alone.
 *   - 2: a 3D line clipped at the view: likewise.
 *   - 0: an exact triangle whose raw sub-pixel corners face away but whose
 *     drawn ones face the eye (a corner's sub-pixel position is beyond the
 *     decoder's slack, so the precise pass draws it at its whole pixel): at
 *     4x with precise vertices it must draw single-sided what it draws
 *     double-sided (it drew nothing).
 */
static uint64_t seam_frame(int fixture, int scale, int precise, int sided, int *count)
{
    static const jb_gte_vec a[3] = {{-79, 192, -331}, {-193, -161, -355}, {-123, 58, -340}};
    static const jb_gte_vec b[3] = {{360, -916, -1392}, {-172, 528, -487}, {29, 520, -217}};
    static const uint32_t colors[3] = {JB_RGB(0, 255, 0), JB_RGB(120, 135, 92), JB_RGB(240, 15, 184)};
    static const uint8_t uv[6] = {0, 0, 114, 0, 228, 0};
    static uint16_t words[256];
    jb_config c;
    jb_context *jb;
    jb_mat4 m;
    jb_texture t;
    jb_texture_desc d;
    jb_mesh_face f;
    jb_material mat;
    jb_mesh mesh;
    const uint8_t *px;
    uint64_t hash = 1469598103934665603ull; /* FNV-1a 64's offset basis */
    int w, h, i, k;

    memset(&c, 0, sizeof c);
    memset(&d, 0, sizeof d);
    memset(&f, 0, sizeof f);
    memset(&mat, 0, sizeof mat);
    f.vertices = 3, f.v[0] = 0, f.v[1] = 1, f.v[2] = 2;
    mesh.vertex_count = 3, mesh.positions = fixture ? b : a, mesh.normals = NULL, mesh.colors = colors;
    mesh.uv = fixture ? uv : NULL, mesh.face_count = 1, mesh.faces = &f, mesh.material_count = 1;
    mesh.materials = &mat;
    c.scale = scale, c.precise_vertices = precise, c.threads = 1;
    jb = must_create(&c);
    mat.unlit = 1, mat.double_sided = sided;
    m = jb_mat4_translate(fixture ? 0.4375f : 0.125f, 0.1875f, 0);
    m.m[0] = m.m[5] = m.m[10] = 0.731f;
    if (fixture == 1) {
        for (i = 0; i < 256; i++)
            words[i] = i & 1 ? JB_RGB15(31, 3, 29) : JB_RGB15(5, 30, 4);
        d.width = 256, d.height = 1, d.depth = JB_TEX_15BIT, d.texels = words;
        check("seam frame: texture", jb_texture_create(jb, &d, &t), JB_OK);
        mat.texture = &t;
    }
    check("seam frame: begin", jb_begin_frame(jb, 0), JB_OK);
    if (fixture == 2) {
        jb_line3d l;
        memset(&l, 0, sizeof l);
        l.a.x = -1116.875f, l.a.y = 523, l.a.z = -191.25f;
        l.b.x = -107.625f, l.b.y = 351.625f, l.b.z = -865;
        l.color_a = JB_RGB(255, 16, 16), l.color_b = JB_RGB(0, 255, 180);
        check("seam frame: line", jb_draw_line3d(jb, &l), JB_OK);
    } else {
        check("seam frame: draw", jb_draw_mesh(jb, &mesh, &m), JB_OK);
    }
    check("seam frame: end", jb_end_frame(jb), JB_OK);
    px = jb_frame(jb, &w, &h);
    *count = 0;
    for (i = 0; i < w * h; i++) {
        *count += px[4 * i] || px[4 * i + 1] || px[4 * i + 2];
        for (k = 0; k < 4; k++)
            hash = (hash ^ px[4 * i + k]) * 1099511628211ull;
    }
    jb_destroy(jb);
    return hash;
}

static void seam_fix_cases(void)
{
    int n, n2;
    uint64_t one, two;

    check("seam fix cases: a cut textured triangle at 1x as before the seam fix",
          (long long)seam_frame(1, 1, 0, 1, &n), (long long)0xd8c0da89dc81d592ull);
    check("seam fix cases: and at 2x without precise vertices",
          (long long)seam_frame(1, 2, 0, 1, &n),
          (long long)0x10815916653d8796ull);
    check("seam fix cases: a clipped 3D line at 1x as before the seam fix",
          (long long)seam_frame(2, 1, 0, 1, &n),
          (long long)0x2304d1c52e967847ull);
    check("seam fix cases: and at 2x without precise vertices",
          (long long)seam_frame(2, 2, 0, 1, &n),
          (long long)0x830e37ab52f8469full);
    one = seam_frame(0, 4, 1, 0, &n);
    two = seam_frame(0, 4, 1, 1, &n2);
    check("seam fix cases: the face drawn single-sided at 4x precise", n > 0, 1);
    check("seam fix cases: as it is drawn double-sided", (long long)one, (long long)two);
}

/* ------------------------------------------------------------------------ */
/* Subdivision (jb_set_subdivision) */

/* Console code for one piece of a face (jbi_geom_subdivide): its vertices
   through RTPT (RTPS each with fog) and RTPS, each GPU triangle culled by
   NCLIP (a quad's second by NCLIP of cyclic 1 2 3), lit by NCCS, NCDS or
   DPCS, into ot at the face's bucket: the quad whole when both its
   triangles face the eye, else the triangle that does, as the header says
   an exact piece draws. */
static void hand_piece(jb_context *jb, jb_ot *ot, const jbi_geom_draw *d, const jb_material *mat,
                       const jbi_geom_piece *pc, int bucket)
{
    static const int zorder[4] = {0, 1, 3, 2};
    const jbi_geom_pvert *v[4];
    int n = pc->n, k, gouraud = 0, front[2];
    uint32_t sxy[4];
    int32_t ir0[4];
    jb_poly poly;

    for (k = 0; k < n; k++)
        v[k] = &pc->v[n == 4 ? zorder[k] : k];
    if (d->fog) {
        for (k = 0; k < 3; k++) {
            hand_vertex(jb, 0, v[k]->gv[0], v[k]->gv[1], v[k]->gv[2]);
            jb_gte_command(jb, JB_GTE_RTPS);
            sxy[k] = jb_gte_read(jb, JB_GTE_SXY2);
            ir0[k] = (int32_t)jb_gte_read(jb, JB_GTE_IR0);
        }
    } else {
        for (k = 0; k < 3; k++)
            hand_vertex(jb, k, v[k]->gv[0], v[k]->gv[1], v[k]->gv[2]);
        jb_gte_command(jb, JB_GTE_RTPT);
        for (k = 0; k < 3; k++) {
            sxy[k] = jb_gte_read(jb, JB_GTE_SXY0 + k);
            ir0[k] = 0;
        }
    }
    jb_gte_command(jb, JB_GTE_NCLIP);
    front[0] = mat->double_sided || (int32_t)jb_gte_read(jb, JB_GTE_MAC0) < 0;
    front[1] = front[0];
    if (n == 4) {
        hand_vertex(jb, 0, v[3]->gv[0], v[3]->gv[1], v[3]->gv[2]);
        jb_gte_command(jb, JB_GTE_RTPS);
        sxy[3] = jb_gte_read(jb, JB_GTE_SXY2);
        ir0[3] = (int32_t)jb_gte_read(jb, JB_GTE_IR0);
        front[1] = mat->double_sided || jb_gte_nclip(sxy[1], sxy[3], sxy[2], NULL) < 0;
    }
    if (!front[0] && !front[1])
        return;
    memset(&poly, 0, sizeof poly);
    poly.vertices = n;
    poly.blend = mat->blend;
    poly.texture = mat->texture;
    poly.raw = mat->texture != NULL && mat->raw;
    for (k = 0; k < n; k++) {
        uint32_t c = v[k]->color;

        if (!mat->unlit) {
            jb_gte_write(jb, JB_GTE_RGBC, c);
            hand_vertex(jb, 0, v[k]->normal.x, v[k]->normal.y, v[k]->normal.z);
            if (d->fog) {
                jb_gte_write(jb, JB_GTE_IR0, (uint32_t)ir0[k]);
                jb_gte_command(jb, JB_GTE_NCDS);
            } else {
                jb_gte_command(jb, JB_GTE_NCCS);
            }
            c = jb_gte_read(jb, JB_GTE_RGB2) & 0xffffff;
        } else if (d->fog) {
            jb_gte_write(jb, JB_GTE_RGBC, c);
            jb_gte_write(jb, JB_GTE_IR0, (uint32_t)ir0[k]);
            jb_gte_command(jb, JB_GTE_DPCS);
            c = jb_gte_read(jb, JB_GTE_RGB2) & 0xffffff;
        }
        poly.v[k].x = JB_GTE_SX(sxy[k]);
        poly.v[k].y = JB_GTE_SY(sxy[k]);
        poly.v[k].color = c;
        if (mat->texture != NULL) {
            poly.v[k].u = mat->texture->u + v[k]->u;
            poly.v[k].v = mat->texture->v + v[k]->v;
        }
        gouraud |= c != poly.v[0].color;
    }
    poly.gouraud = gouraud;
    if (n == 4 && front[0] != front[1]) {
        /* The triangle that faces the eye: Z order 0 1 2, or 1 3 2. */
        jb_vertex keep[3];

        keep[0] = poly.v[front[0] ? 0 : 1];
        keep[1] = poly.v[front[0] ? 1 : 3];
        keep[2] = poly.v[2];
        poly.vertices = 3;
        memcpy(poly.v, keep, sizeof keep);
        poly.gouraud = keep[0].color != keep[1].color || keep[0].color != keep[2].color;
    }
    check("hand-written piece added", jb_ot_add_poly(ot, bucket, &poly), JB_OK);
}

/* The face's bucket as console code finds it (the first part of
   hand_face), for its every piece: AVSZ's OTZ on the buckets. No face is
   culled whole: each piece is culled on its own (hand_piece). */
static void hand_face_order(jb_context *jb, const jbi_geom_draw *d, const jb_mesh *m, int fi,
                            int *bucket)
{
    static const int zorder[4] = {0, 1, 3, 2};
    const jb_mesh_face *f = &m->faces[fi];
    int n = f->vertices, k, sh = d->shift, idx[4];
    uint32_t otz;
    int64_t bk;

    for (k = 0; k < n; k++)
        idx[k] = f->v[n == 4 ? zorder[k] : k];
    for (k = 0; k < 3; k++)
        hand_vertex(jb, k, m->positions[idx[k]].x * (1 << sh), m->positions[idx[k]].y * (1 << sh),
                    m->positions[idx[k]].z * (1 << sh));
    jb_gte_command(jb, JB_GTE_RTPT);
    if (n == 4) {
        hand_vertex(jb, 0, m->positions[idx[3]].x * (1 << sh),
                    m->positions[idx[3]].y * (1 << sh), m->positions[idx[3]].z * (1 << sh));
        jb_gte_command(jb, JB_GTE_RTPS);
    }
    jb_gte_command(jb, n == 4 ? JB_GTE_AVSZ4 : JB_GTE_AVSZ3);
    otz = jb_gte_read(jb, JB_GTE_OTZ);
    bk = ((int64_t)otz - d->otz_near) * d->ot_size;
    bk = bk <= 0 ? 0 : bk / ((int64_t)d->otz_far - d->otz_near + 1);
    *bucket = (int)(bk > d->ot_size - 1 ? d->ot_size - 1 : bk);
}

typedef struct hand_pieces {
    jb_context *jb;
    jb_ot *ot;
    const jbi_geom_draw *d;
    const jb_material *mat;
    int bucket, pieces;
} hand_pieces;

static int hand_piece_fn(void *user, const jbi_geom_piece *pc)
{
    hand_pieces *hp = (hand_pieces *)user;

    hand_piece(hp->jb, hp->ot, hp->d, hp->mat, pc, hp->bucket);
    hp->pieces++;
    return 0;
}

/* Counts the pipeline's polygons for a face, how many are exact, how
   many are drawn by one output only (passes not 0), and the pieces given
   as two exact polygons (a quad's triangles, or the quad and a triangle):
   split, and shared, those whose two share an output, which must then
   have been given the quad there (a GPU quad and its triangles differ in
   their shading: Gouraud or flat, which dithering shows). */
typedef struct exact_count {
    int polys, exact, one_output, split, shared;
} exact_count;

static int pass_mask(int passes)
{
    return passes == 0 ? 3 : passes;
}

static int count_exact(void *user, const jbi_geom_poly *p, int count)
{
    exact_count *e = (exact_count *)user;
    int k;

    for (k = 0; k < count; k++) {
        e->polys++;
        e->exact += p[k].exact;
        e->one_output += p[k].passes != 0;
    }
    if (count == 2 && p[0].exact && p[1].exact) {
        e->split++;
        e->shared += (pass_mask(p[0].passes) & pass_mask(p[1].passes)) != 0;
    }
    return 0;
}

/* The 1x VRAM of the frame on show (its display area), newly allocated. */
static uint16_t *shown_1x(jb_context *jb)
{
    int w, h;
    uint16_t *px;

    jbi_frame_size(jb, &w, &h);
    px = must_alloc((size_t)w * (size_t)h * 2);
    check("shown 1x", jb_vram_read(jb, jb->api->disp_x, jb->api->disp_y, w, h, px), JB_OK);
    return px;
}

/*
 * Equivalence, subdivided: the lit, textured box of equivalence() with
 * faces cut into pieces (every piece exact, checked through the
 * pipeline), drawn by jb_draw_mesh, and by console code drawing each
 * piece's vertices (jbi_geom_subdivide, the GTE's inputs) with the same
 * registers into the face's bucket, each piece culled by NCLIP (each
 * triangle of a quad), with dithering on: the same 1x VRAM every frame,
 * and the same frames but where a piece is drawn by one output only.
 */
static void equivalence_sub(int scale, int threads, int precise, int persp, int fog, int threshold)
{
    jb_context *jb = make(scale, threads, precise, persp);
    jb_texture tex;
    static mesh_data md;
    jbi_geom_draw d;
    jb_camera cam;
    jb_ot *ot;
    jb_result r;
    uint8_t *a, *b;
    uint16_t *a1, *b1;
    int w, h, step, pieces = 0, faces = 0, differ = 0, i, extent, skipped = 0, differ_1x = 0;
    exact_count ec;
    char what[140];

    snprintf(what, sizeof what, "subdivided equivalence %dx, %d threads%s%s%s, threshold %d",
             scale, threads, precise ? ", precise" : "", persp ? ", perspective" : "",
             fog ? ", fog" : "", threshold);
    make_texture(jb, &tex);
    box(&md, 60, &tex);
    md.mesh.colors = md.col; /* each corner its own: Gouraud quads */
    memset(&cam, 0, sizeof cam);
    cam.eye.x = 40.0f;
    cam.eye.y = 90.0f;
    cam.eye.z = 260.0f;
    cam.fov_y = 55.0f;
    check(what, jb_set_camera(jb, &cam), JB_OK);
    scene_lights(jb, fog);
    check(what, jb_set_subdivision(jb, threshold), JB_OK);
    jb_set_dither(jb, 1); /* a quad drawn as triangles can change from Gouraud to flat */
    ot = jb_ot_create(jb, jbi_frame_ot_size(jb), 4096, &r);
    memset(&ec, 0, sizeof ec);
    for (step = 0; step < 16; step++) {
        jb_vec3 t = {(float)(step * 7 - 80), (float)(step * 3 - 30), (float)(-step * 9)};
        jb_vec3 rot = {0.13f * (float)step, 0.29f * (float)step, 0.07f * (float)step};
        jb_vec3 sc = {1.0f, 0.8f + 0.02f * (float)step, 1.1f};
        jb_mat4 model = jb_mat4_trs(t, rot, sc);
        int before;

        jbi_geom_check_mesh(&md.mesh, "t", &extent, what, sizeof what);
        jbi_frame_size(jb, &w, &h);
        check(what, jbi_geom_begin(&d, &jb->api->scene, &model, w, h, jbi_frame_ot_size(jb),
                                   extent, "t", what, sizeof what),
              JB_OK);
        jbi_geom_load(&jb->api->scene.gte, &d);
        d.subdivision = threshold;
        before = ec.one_output;
        for (i = 0; i < BOX_F; i++)
            jbi_geom_mesh_face(&jb->api->scene.gte, &d, &md.mesh, i, count_exact, &ec);

        check(what, jb_begin_frame(jb, JB_RGB(10, 20, 30)), JB_OK);
        check(what, jb_draw_mesh(jb, &md.mesh, &model), JB_OK);
        check(what, jb_end_frame(jb), JB_OK);
        a = copy_frame(jb, &w, &h);
        a1 = shown_1x(jb);

        check(what, jb_begin_frame(jb, JB_RGB(10, 20, 30)), JB_OK);
        jb_ot_clear(ot);
        hand_load(jb, &d);
        for (i = 0; i < BOX_F; i++) {
            hand_pieces hp;

            memset(&hp, 0, sizeof hp);
            hp.jb = jb, hp.ot = ot, hp.d = &d;
            hp.mat = &md.mesh.materials[md.mesh.faces[i].material];
            hand_face_order(jb, &d, &md.mesh, i, &hp.bucket);
            jbi_geom_subdivide(&d, &md.mesh, i, hand_piece_fn, &hp, NULL);
            faces++;
            pieces += hp.pieces;
        }
        check(what, jb_ot_draw(jb, ot), JB_OK);
        check(what, jb_end_frame(jb), JB_OK);
        b = copy_frame(jb, &w, &h);
        b1 = shown_1x(jb);
        {
            int w1, h1;

            jbi_frame_size(jb, &w1, &h1);
            if (memcmp(a1, b1, (size_t)w1 * (size_t)h1 * 2) != 0 && differ_1x++ < 3)
                printf("  %s step %d: the 1x VRAM differs\n", what, step);
        }
        free(a1);
        free(b1);
        if (precise && scale > 1 && ec.one_output > before) {
            /* A piece seen almost edge on, drawn by one output and not the
               other (each judges by what it rasterises: the header, 3D
               drawing), which console code cannot do: not compared. */
            skipped++;
        } else if (memcmp(a, b, (size_t)w * (size_t)h * 4) != 0) {
            int k, n = 0;

            for (k = 0; k < w * h; k++)
                n += memcmp(a + 4 * k, b + 4 * k, 4) != 0;
            if (differ++ < 3)
                printf("  %s step %d: %d pixels differ\n", what, step, n);
        }
        free(a);
        free(b);
    }
    check(what, differ, 0);
    check(what, differ_1x, 0);
    check(what, ec.shared, 0);
    check(what, ec.polys > 0 && ec.exact == ec.polys, 1);
    check(what, pieces > 3 * faces, 1);
    check(what, skipped <= 2, 1);
    printf("%s: %d frames equal (%d not compared), %d faces as %d pieces, %d split by output\n",
           what, 16 - skipped, skipped, faces, pieces, ec.split);
    jb_ot_destroy(ot);
    jb_destroy(jb);
}

/*
 * The walk through the floor and the wall (coverage) with subdivision, at
 * a scale, with precise vertices or without: every pixel whose ray meets
 * the geometry drawn exactly once. At scale s a pixel's centre is at
 * ((x + 0.5) / s, (y + 0.5) / s) on the 1x screen, and pixels within two
 * 1x pixels of an outline are left out as before.
 */
static int ray_s(double cx, double cy, int w, int hgt, double hh, double ey, double ez, double zn,
                 double zf)
{
    int want = ray_at(cx, cy, w, hgt, hh, ey, ez, zn, zf), i, j;

    for (j = -1; j <= 1; j++)
        for (i = -1; i <= 1; i++)
            if (ray_at(cx + 2.0 * i, cy + 2.0 * j, w, hgt, hh, ey, ez, zn, zf) != want)
                return -1;
    return want;
}

/*
 * Where a piece is thin on the screen: rounded to whole pixels, a piece
 * less than about a pixel thick can turn over and overlap its neighbours
 * by a pixel (as console code drawing the same pieces would). The map
 * (w x h, 1x pixels) marks the bounds, a pixel wider, of every polygon of
 * mesh (drawn with model and the context's scene at threshold) whose
 * sub-pixel positions make it less than 2 pixels thick (twice its area
 * over its longest edge).
 */
typedef struct sliver_map {
    uint8_t *map;
    int w, h, slivers;
} sliver_map;

static int mark_slivers(void *user, const jbi_geom_poly *p, int count)
{
    sliver_map *sm = (sliver_map *)user;
    int k, i;

    for (k = 0; k < count; k++) {
        double area = 0.0, longest = 0.0;
        int x0 = 1 << 20, x1 = -(1 << 20), y0 = 1 << 20, y1 = -(1 << 20), x, y;

        for (i = 0; i < p[k].n; i++) {
            const jbi_geom_vertex *a = &p[k].v[i], *b = &p[k].v[(i + 1) % p[k].n];
            double ex = (b->sx - a->sx) / 256.0, ey = (b->sy - a->sy) / 256.0;
            double len = sqrt(ex * ex + ey * ey);

            area += (a->sx / 256.0) * (b->sy / 256.0) - (b->sx / 256.0) * (a->sy / 256.0);
            longest = len > longest ? len : longest;
            x0 = a->x < x0 ? a->x : x0;
            x1 = a->x > x1 ? a->x : x1;
            y0 = a->y < y0 ? a->y : y0;
            y1 = a->y > y1 ? a->y : y1;
        }
        if (!(fabs(area) < 4.0 * longest)) /* area: twice the area */
            continue;
        sm->slivers++;
        for (y = y0 - 1; y <= y1 + 1; y++)
            for (x = x0 - 1; x <= x1 + 1; x++)
                if (x >= 0 && x < sm->w && y >= 0 && y < sm->h)
                    sm->map[y * sm->w + x] = 1;
    }
    return 0;
}

static void slivers(jb_context *jb, const jb_mesh *mesh, const jb_mat4 *model, int threshold,
                    sliver_map *sm)
{
    jbi_geom_draw d;
    char detail[200];
    int extent, fi;

    jbi_frame_size(jb, &sm->w, &sm->h);
    sm->map = must_alloc((size_t)sm->w * (size_t)sm->h);
    sm->slivers = 0;
    jbi_geom_check_mesh(mesh, "t", &extent, detail, sizeof detail);
    check("slivers", jbi_geom_begin(&d, &jb->api->scene, model, sm->w, sm->h,
                                    jbi_frame_ot_size(jb), extent, "t", detail, sizeof detail),
          JB_OK);
    jbi_geom_load(&jb->api->scene.gte, &d);
    d.subdivision = threshold;
    for (fi = 0; fi < mesh->face_count; fi++)
        jbi_geom_mesh_face(&jb->api->scene.gte, &d, mesh, fi, mark_slivers, sm);
}

/*
 * The walk through the floor and the wall (coverage) with subdivision, at
 * a scale, with precise vertices or without: no hole anywhere. With
 * precise vertices above 1x (sub-pixel positions) no pixel drawn twice
 * either; at whole-pixel positions a pixel drawn twice only on a piece
 * less than 2 pixels thick (sliver_map), where rounding can turn it over.
 */
static void coverage_sub(int mode, int scale, int precise, int threshold)
{
    jb_context *jb = make(scale, 1, precise, 0);
    static big_mesh m;
    jb_camera cam;
    int step, w, h, w1, h1, holes = 0, doubles = 0, on_slivers = 0, checked = 0, x, y;
    int records = 0, sub_pixel = scale > 1 && precise;
    char name[96];

    snprintf(name, sizeof name, "subdivided walk (%s, %dx%s, threshold %d)",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float", scale, precise ? ", precise" : "",
             threshold);
    make_floor(&m);
    jb_set_geometry(jb, mode);
    jb_set_dither(jb, 0);
    jb_set_subdivision(jb, threshold);
    for (step = 0; step < 40; step += 3) {
        double ez = 700.0 - step * 30.0, ey = 60.0;
        const uint8_t *px;
        double hh, zn, zf;
        jbi_geom_draw d;
        sliver_map sm;
        char detail[200];

        memset(&cam, 0, sizeof cam);
        cam.eye.y = (float)ey;
        cam.eye.z = (float)ez;
        cam.target.y = (float)ey;
        cam.target.z = (float)ez - 100.0f;
        cam.z_near = 40.0f;
        cam.z_far = 3000.0f;
        check(name, jb_set_camera(jb, &cam), JB_OK);
        check(name, jb_begin_frame(jb, 0), JB_OK);
        check(name, jb_draw_mesh(jb, &m.mesh, NULL), JB_OK);
        records += jb->api->frame_ot->count;
        check(name, jb_end_frame(jb), JB_OK);
        px = jb_frame(jb, &w, &h);
        jbi_frame_size(jb, &w1, &h1);
        jbi_geom_begin(&d, &jb->api->scene, NULL, w1, h1, 16, 0, "t", detail, sizeof detail);
        if (mode == JB_GEOMETRY_GTE) {
            hh = (double)d.r.h;
            zn = (double)d.near_z / d.scale;
        } else {
            hh = (double)d.fh;
            zn = 40.0;
        }
        zf = 3000.0;
        slivers(jb, &m.mesh, NULL, threshold, &sm);
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                int want = ray_s((x + 0.5) / scale, (y + 0.5) / scale, w1, h1, hh, ey, ez, zn, zf);
                int layers = (px[4 * (y * w + x)] + 33) / 66;

                if (want < 0)
                    continue;
                checked++;
                holes += layers < want;
                if (layers > want && !sub_pixel && sm.map[(y / scale) * w1 + x / scale])
                    on_slivers++;
                else if (layers > want)
                    doubles++;
            }
        free(sm.map);
    }
    printf("%s: %d pixels checked over 14 frames (%d records), %d holes, %d drawn twice (and "
           "%d on slivers)\n",
           name, checked, records, holes, doubles, on_slivers);
    check(name, holes, 0);
    check(name, doubles, 0);
    jb_destroy(jb);
}

/* A closed box from outside, its faces cut into pieces: no hole inside
   its outline (two 1x pixels in from the whole box's), and no pixel drawn
   twice but as coverage_sub allows. */
static void closed_sub(int mode, int scale, int precise, int threshold)
{
    jb_context *jb = make(scale, 1, precise, 0);
    static mesh_data md;
    jb_mat4 model;
    uint8_t *whole;
    const uint8_t *px;
    int w, h, x, y, i, step, inner = 0, holes = 0, twice = 0, on_slivers = 0, whole_twice = 0;
    int sub_pixel = scale > 1 && precise;
    char name[96];

    snprintf(name, sizeof name, "subdivided closed box (%s, %dx%s, threshold %d)",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float", scale, precise ? ", precise" : "",
             threshold);
    jb_set_geometry(jb, mode);
    jb_set_dither(jb, 0);
    box(&md, 80, NULL);
    for (i = 0; i < 2; i++) {
        md.mats[i].unlit = 1;
        md.mats[i].color = JB_RGB(64, 64, 64);
        md.mats[i].blend = JB_BLEND_ADD;
    }
    for (step = 0; step < 8; step++) {
        sliver_map sm;

        model = jb_mat4_trs((jb_vec3){20.0f * step - 60.0f, 10.0f, -260.0f - 25.0f * step},
                            (jb_vec3){0.5f + 0.31f * step, 0.7f + 0.17f * step, 0.1f * step},
                            (jb_vec3){1, 1, 1});
        jb_set_subdivision(jb, 0);
        jb_begin_frame(jb, 0);
        jb_draw_mesh(jb, &md.mesh, &model);
        jb_end_frame(jb);
        whole = copy_frame(jb, &w, &h);
        jb_set_subdivision(jb, threshold);
        jb_begin_frame(jb, 0);
        jb_draw_mesh(jb, &md.mesh, &model);
        check(name, jb_end_frame(jb), JB_OK);
        px = jb_frame(jb, &w, &h);
        slivers(jb, &md.mesh, &model, threshold, &sm);
        for (y = 2 * scale; y < h - 2 * scale; y++)
            for (x = 2 * scale; x < w - 2 * scale; x++) {
                int k = 4 * (y * w + x), dx, dy, in = 1;

                whole_twice += whole[k] > 100;
                if (px[k] > 100 && !sub_pixel && sm.map[(y / scale) * sm.w + x / scale])
                    on_slivers++;
                else
                    twice += px[k] > 100;
                for (dy = -2 * scale; dy <= 2 * scale && in; dy += scale)
                    for (dx = -2 * scale; dx <= 2 * scale && in; dx += scale)
                        in = whole[4 * ((y + dy) * w + x + dx)] != 0;
                if (!in)
                    continue;
                inner++;
                holes += px[k] == 0;
            }
        free(sm.map);
        free(whole);
    }
    printf("%s: %d pixels inside, %d holes, %d drawn twice (and %d on slivers; %d whole)\n",
           name, inner, holes, twice, on_slivers, whole_twice);
    check(name, inner > 10000, 1);
    check(name, holes, 0);
    check(name, twice, 0);
    check(name, whole_twice, 0);
    jb_destroy(jb);
}

/*
 * Less wobble: a large floor seen at a grazing angle, textured with a
 * texture whose every texel's colour says where it is (u and v in its
 * channels), drawn affinely without subdivision and at falling
 * thresholds: the mean distance, in texels, between the texel each pixel
 * shows and the one the same floor drawn perspective-correctly shows
 * there falls as the threshold does.
 */
static void texel_at_px(const uint8_t *p, int *u, int *v)
{
    int r = p[0] >> 3, g = p[1] >> 3, b = p[2] >> 3;

    *u = r * 2 + (b >> 1);
    *v = g * 2 + (b & 1);
}

static double wobble_error(int mode, int threshold, uint8_t **ref, int *records)
{
    jb_config c;
    jb_context *jb;
    static mesh_data md;
    uint16_t texels[64 * 64];
    jb_texture_desc td;
    jb_texture tex;
    jb_camera cam;
    jb_mesh_draw draw;
    const uint8_t *px;
    int w, h, i, n = 0, persp = threshold < 0;
    double sum = 0.0;

    memset(&c, 0, sizeof c);
    c.perspective_correct = persp;
    jb = must_create(&c);
    jb_set_geometry(jb, mode);
    jb_set_dither(jb, 0);
    for (i = 0; i < 64 * 64; i++) {
        int u = i % 64, v = i / 64;

        texels[i] = (uint16_t)JB_RGB15(u >> 1, v >> 1, ((u & 1) << 1) | (v & 1));
    }
    memset(&td, 0, sizeof td);
    td.width = td.height = 64;
    td.depth = JB_TEX_15BIT;
    td.texels = texels;
    check("wobble texture", jb_texture_create(jb, &td, &tex), JB_OK);
    memset(&md, 0, sizeof md);
    /* One quad, 1200 x 2400, from under the camera to far ahead. */
    md.pos[0].x = -600, md.pos[0].y = 0, md.pos[0].z = 200;
    md.pos[1].x = 600, md.pos[1].y = 0, md.pos[1].z = 200;
    md.pos[2].x = 600, md.pos[2].y = 0, md.pos[2].z = -2200;
    md.pos[3].x = -600, md.pos[3].y = 0, md.pos[3].z = -2200;
    md.uv[0] = 0, md.uv[1] = 63, md.uv[2] = 63, md.uv[3] = 63;
    md.uv[4] = 63, md.uv[5] = 0, md.uv[6] = 0, md.uv[7] = 0;
    md.faces[0].vertices = 4;
    md.faces[0].v[0] = 0, md.faces[0].v[1] = 1, md.faces[0].v[2] = 2, md.faces[0].v[3] = 3;
    md.mats[0].texture = &tex;
    md.mats[0].unlit = 1;
    md.mesh.vertex_count = 4;
    md.mesh.positions = md.pos;
    md.mesh.uv = md.uv;
    md.mesh.face_count = 1;
    md.mesh.faces = md.faces;
    md.mesh.material_count = 1;
    md.mesh.materials = md.mats;
    memset(&cam, 0, sizeof cam);
    cam.eye.x = 37.0f, cam.eye.y = 70.0f, cam.eye.z = 260.0f;
    cam.target.x = 80.0f, cam.target.y = 20.0f, cam.target.z = -400.0f;
    cam.z_near = 20.0f;
    jb_set_camera(jb, &cam);
    memset(&draw, 0, sizeof draw);
    draw.mesh = &md.mesh;
    draw.subdivision = threshold > 0 ? threshold : JB_SUBDIVISION_OFF;
    jb_begin_frame(jb, JB_RGB(0, 0, 255)); /* blue 31: no texel's (at most 3) */
    check("wobble draw", jb_draw_mesh_ex(jb, &draw), JB_OK);
    *records = jb->api->frame_ot->count;
    jb_end_frame(jb);
    px = jb_frame(jb, &w, &h);
    if (persp) {
        *ref = must_alloc((size_t)w * (size_t)h * 4);
        memcpy(*ref, px, (size_t)w * (size_t)h * 4);
    } else {
        for (i = 0; i < w * h; i++) {
            int u0, v0, u1, v1;

            if (px[4 * i + 2] >> 3 > 3 || (*ref)[4 * i + 2] >> 3 > 3)
                continue; /* the clear colour in either */
            texel_at_px(px + 4 * i, &u0, &v0);
            texel_at_px(*ref + 4 * i, &u1, &v1);
            sum += (double)(abs(u0 - u1) + abs(v0 - v1));
            n++;
        }
    }
    jb_destroy(jb);
    return n > 0 ? sum / n : 0.0;
}

static void less_wobble(int mode)
{
    static const int thresholds[] = {0, 256, 128, 64, 32, 16, 8};
    const char *name = mode == JB_GEOMETRY_GTE ? "GTE" : "float";
    uint8_t *ref = NULL;
    double prev = 1e30, e[7];
    int i, records[7], r;
    char what[96];

    wobble_error(mode, -1, &ref, &r);
    printf("less wobble (%s): mean texel error against perspective-correct (records):", name);
    for (i = 0; i < 7; i++) {
        e[i] = wobble_error(mode, thresholds[i], &ref, &records[i]);
        printf(" %s%d %.3f (%d)", thresholds[i] ? "" : "off", thresholds[i], e[i], records[i]);
    }
    printf("\n");
    /* Each threshold down to 16 no worse than the one above it, the
       first halvings far better, and at 8 a twentieth of none's or less
       (by 16 the depth cap, 16 pieces an edge, is what limits it, and 8
       is within 2% of 16: what is left is mostly the new vertices' u, v
       rounded to whole texels). */
    snprintf(what, sizeof what, "less wobble (%s): 8 as 16", name);
    check(what, e[6] <= e[5] * 1.02, 1);
    for (i = 0; i < 6; i++) {
        snprintf(what, sizeof what, "less wobble (%s): threshold %d no worse than the one before",
                 name, thresholds[i]);
        check(what, e[i] <= prev, 1);
        prev = e[i];
    }
    snprintf(what, sizeof what, "less wobble (%s): 256, 128, 64 and 32 each better", name);
    check(what, e[1] < e[0] && e[2] < e[1] && e[3] < e[2] && e[4] < e[3], 1);
    snprintf(what, sizeof what, "less wobble (%s): at 8 a twentieth of none's or less", name);
    check(what, e[6] * 20 <= e[0], 1);
    free(ref);
}

typedef struct saved_pieces {
    int count;
    jbi_geom_piece p[JBI_GEOM_PIECES_MAX];
} saved_pieces;

static int save_piece(void *user, const jbi_geom_piece *p)
{
    saved_pieces *sp = (saved_pieces *)user;

    if (sp->count < JBI_GEOM_PIECES_MAX)
        sp->p[sp->count++] = *p;
    return 0;
}

/* The pieces as one mesh of their own (shift 0: the GTE's inputs are the
   model positions), drawn with no subdivision. */
static void draw_pieces(jb_context *jb, const saved_pieces *sp, const jb_material *mat, int shift,
                        const jb_mat4 *model)
{
    static jb_gte_vec pos[4 * JBI_GEOM_PIECES_MAX];
    static jb_mesh_face faces[JBI_GEOM_PIECES_MAX];
    jb_mesh m;
    jb_mesh_draw md;
    int i, k, nv = 0;

    check("pieces: shift 0", shift, 0);
    for (i = 0; i < sp->count; i++) {
        faces[i].vertices = (uint16_t)sp->p[i].n;
        faces[i].material = 0;
        for (k = 0; k < sp->p[i].n; k++) {
            pos[nv].x = (int16_t)sp->p[i].v[k].gv[0];
            pos[nv].y = (int16_t)sp->p[i].v[k].gv[1];
            pos[nv].z = (int16_t)sp->p[i].v[k].gv[2];
            faces[i].v[k] = (uint16_t)nv++;
        }
    }
    memset(&m, 0, sizeof m);
    m.vertex_count = nv, m.positions = pos, m.face_count = sp->count, m.faces = faces;
    m.material_count = 1, m.materials = mat;
    memset(&md, 0, sizeof md);
    md.mesh = &m, md.model = model, md.subdivision = JB_SUBDIVISION_OFF;
    check("pieces: draw", jb_draw_mesh_ex(jb, &md), JB_OK);
}

static int count_lit(const uint8_t *px, int w, int h)
{
    int i, n = 0;

    for (i = 0; i < w * h; i++)
        n += px[4 * i] != 0 || px[4 * i + 1] != 0 || px[4 * i + 2] != 0;
    return n;
}

/* A one-triangle case for leaves_frame: double-sided, unlit, one colour. */
typedef struct leaf_case {
    const char *name;
    int scale, precise;
    jb_gte_vec pos[3];
    jb_camera cam;
    jb_mat4 model;
} leaf_case;

/*
 * The case's frame (a copy, *w x *h), drawn subdivided at threshold
 * (JB_SUBDIVISION_OFF for none), or with leaves its pieces (every one,
 * none left out: jbi_geom_subdivide) drawn one by one as a mesh of their
 * own with no subdivision (shift 0, so the GTE's inputs are the model's
 * positions).
 */
static uint8_t *leaves_frame(const leaf_case *lc, int threshold, int leaves, int *w, int *h)
{
    jb_context *jb = make(lc->scale, 1, lc->precise, 0);
    jb_mesh_face f = {{0, 1, 2, 0}, 3, 0};
    jb_material mat;
    jb_mesh m;
    jb_mesh_draw md;
    uint8_t *out;

    memset(&mat, 0, sizeof mat);
    mat.unlit = 1, mat.double_sided = 1, mat.color = JB_RGB(200, 100, 50);
    memset(&m, 0, sizeof m);
    m.vertex_count = 3, m.positions = lc->pos, m.face_count = 1, m.faces = &f;
    m.material_count = 1, m.materials = &mat;
    check(lc->name, jb_set_camera(jb, &lc->cam), JB_OK);
    jb_set_dither(jb, 0);
    jb_begin_frame(jb, 0);
    if (leaves) {
        jbi_geom_draw d;
        char detail[200];
        int fw, fh, extent;
        static saved_pieces sp;

        jbi_geom_check_mesh(&m, "t", &extent, detail, sizeof detail);
        jbi_frame_size(jb, &fw, &fh);
        check(lc->name, jbi_geom_begin(&d, &jb->api->scene, &lc->model, fw, fh,
                                       jbi_frame_ot_size(jb), extent, "t", detail, sizeof detail),
              JB_OK);
        d.subdivision = threshold;
        sp.count = 0;
        jbi_geom_subdivide(&d, &m, 0, save_piece, &sp, NULL);
        draw_pieces(jb, &sp, &mat, d.shift, &lc->model);
    } else {
        memset(&md, 0, sizeof md);
        md.mesh = &m, md.model = &lc->model, md.subdivision = threshold;
        check(lc->name, jb_draw_mesh_ex(jb, &md), JB_OK);
    }
    check(lc->name, jb_end_frame(jb), JB_OK);
    out = copy_frame(jb, w, h);
    jb_destroy(jb);
    return out;
}

/* The case subdivided at each threshold against its pieces drawn one by
   one: the same frame, pixel for pixel, and drawn (some of it). */
static void leaves_cases(const leaf_case *lc, int t0, int t1)
{
    int t, w, h, whole;
    uint8_t *a = leaves_frame(lc, JB_SUBDIVISION_OFF, 0, &w, &h);
    char what[160];

    whole = count_lit(a, w, h);
    free(a);
    for (t = t0; t <= t1; t *= 2) {
        uint8_t *sub = leaves_frame(lc, t, 0, &w, &h), *lv = leaves_frame(lc, t, 1, &w, &h);
        int n = count_lit(sub, w, h);

        printf("%s at %d: %d pixels (unsubdivided %d, its pieces one by one %d)\n", lc->name, t, n,
               whole, count_lit(lv, w, h));
        snprintf(what, sizeof what, "%s at %d: the frame its pieces draw", lc->name, t);
        check(what, memcmp(sub, lv, (size_t)w * (size_t)h * 4) == 0, 1);
        snprintf(what, sizeof what, "%s at %d: drawn", lc->name, t);
        check(what, n > 100, 1);
        free(sub);
        free(lv);
    }
}

/*
 * Pieces where the shortcut and the face's bucket must not decide:
 *   - IR saturation: a double-sided triangle whose view x is beyond the
 *     GTE's IR range draws where the saturated IR puts it, far from its
 *     exact projection; leaving out pieces by their exact projection
 *     dropped every piece of it (750 pixels whole, none at threshold 8).
 *   - A face wholly at depth 60, nearer than the near plane (60.5), whose
 *     new vertex rounded to (51, 51, ...) lands at depth 61: the face
 *     itself clips away, its pieces do not (none were drawn at 2x with
 *     precise vertices, 5618 pixels by its pieces one by one).
 */
static void leaf_shortcut_cases(void)
{
    static leaf_case sat, nearer;

    memset(&sat, 0, sizeof sat);
    sat.name = "saturated triangle";
    sat.scale = 1;
    sat.pos[0].y = -3000, sat.pos[0].z = -20000;
    sat.pos[1].y = 3000, sat.pos[1].z = -20000;
    sat.pos[2].z = -30000;
    sat.cam.target.z = -1.0f, sat.cam.projection = 100.0f, sat.cam.z_far = 32000.0f;
    sat.model = jb_mat4_translate(60000.0f, 0.0f, 0.0f);
    leaves_cases(&sat, 8, 64);

    memset(&nearer, 0, sizeof nearer);
    nearer.name = "triangle at the near plane";
    nearer.scale = 2, nearer.precise = 1;
    nearer.pos[0].x = 0, nearer.pos[0].y = 101, nearer.pos[0].z = -20;
    nearer.pos[1].x = 101, nearer.pos[1].y = 0, nearer.pos[1].z = -20;
    nearer.pos[2].x = 0, nearer.pos[2].y = 101, nearer.pos[2].z = 20;
    nearer.cam.target.z = -1.0f, nearer.cam.projection = 100.0f;
    nearer.cam.z_near = 60.5f, nearer.cam.z_far = 32000.0f;
    /* GTE view (x - 50, -z, x + y - 41) at scale 1: world x = x - 50,
       y = z, z = 41 - x - y (the camera looks down -z, y up). */
    nearer.model = jb_mat4_identity();
    nearer.model.m[0] = 1.0f, nearer.model.m[1] = 0.0f, nearer.model.m[2] = -1.0f; /* column x */
    nearer.model.m[4] = 0.0f, nearer.model.m[5] = 0.0f, nearer.model.m[6] = -1.0f; /* column y */
    nearer.model.m[8] = 0.0f, nearer.model.m[9] = 1.0f, nearer.model.m[10] = 0.0f; /* column z */
    nearer.model.m[12] = -50.0f, nearer.model.m[13] = 0.0f, nearer.model.m[14] = 41.0f;
    leaves_cases(&nearer, 32, 32);
}

/*
 * A small triangle magnified: its model coordinates are few (times k),
 * and the GTE's inputs are whole numbers of them, so a new vertex rounded
 * to one moves by up to half a unit, which here is 6 pixels (k 1); before
 * the GTE path cut only edges spanning JBI_GEOM_SUBDIV_SPAN units, a
 * piece 6 pixels thick turned over at threshold 38, 254 pixels drawn
 * twice at 2x with precise vertices. Its pixels drawn, and drawn twice
 * (additive).
 */
static int magnified_twice(int threshold, int k, int *drawn)
{
    jb_gte_vec pos[3] = {{8, -2, 0}, {0, 2, 0}, {-5, 0, 0}};
    jb_context *jb = make(2, 1, 1, 0);
    jb_mesh_face f = {{0, 1, 2, 0}, 3, 0};
    jb_material mat;
    jb_mesh m;
    jb_camera cam;
    jb_mat4 sc = jb_mat4_scale(7.5f / (float)k, 7.5f / (float)k, 1.0f);
    jb_mat4 tr = jb_mat4_translate(0.0f, 0.0f, -60.0f);
    jb_mat4 model = jb_mat4_mul(&tr, &sc);
    jb_mesh_draw md;
    const uint8_t *px;
    int w, h, i, twice = 0;

    for (i = 0; i < 3; i++) {
        pos[i].x = (int16_t)(pos[i].x * k);
        pos[i].y = (int16_t)(pos[i].y * k);
    }

    memset(&mat, 0, sizeof mat);
    mat.unlit = 1, mat.double_sided = 1, mat.color = JB_RGB(64, 64, 64), mat.blend = JB_BLEND_ADD;
    memset(&m, 0, sizeof m);
    m.vertex_count = 3, m.positions = pos, m.face_count = 1, m.faces = &f;
    m.material_count = 1, m.materials = &mat;
    memset(&cam, 0, sizeof cam);
    cam.target.z = -1.0f, cam.projection = 100.0f, cam.z_far = 32000.0f;
    check("magnified: camera", jb_set_camera(jb, &cam), JB_OK);
    jb_set_dither(jb, 0);
    jb_begin_frame(jb, 0);
    memset(&md, 0, sizeof md);
    md.mesh = &m, md.model = &model;
    md.subdivision = threshold > 0 ? threshold : JB_SUBDIVISION_OFF;
    check("magnified: draw", jb_draw_mesh_ex(jb, &md), JB_OK);
    check("magnified: end", jb_end_frame(jb), JB_OK);
    px = jb_frame(jb, &w, &h);
    *drawn = 0;
    for (i = 0; i < w * h; i++) {
        *drawn += px[4 * i] != 0;
        twice += px[4 * i] > 100;
    }
    jb_destroy(jb);
    return twice;
}

static void magnified_cases(void)
{
    static const int ks[] = {1, 4, 16, 64};
    int t, drawn, whole, twice, i, most = 0;
    char what[96];

    for (i = 0; i < 4; i++) {
        twice = magnified_twice(0, ks[i], &whole);
        check("magnified triangle: unsubdivided, none twice", twice, 0);
        for (t = 8; t <= 64; t += 6) {
            twice = magnified_twice(t, ks[i], &drawn);
            snprintf(what, sizeof what, "magnified triangle x %d at %d: none twice", ks[i], t);
            check(what, twice, 0);
            /* The outline moves by the rounding (5% of a half edge at most). */
            snprintf(what, sizeof what, "magnified triangle x %d at %d: its pixels", ks[i], t);
            check(what, drawn > whole * 95 / 100 && drawn < whole * 105 / 100, 1);
            most = abs(drawn - whole) > most ? abs(drawn - whole) : most;
        }
        printf("magnified triangle x %d: %d pixels unsubdivided, subdivided within %d\n", ks[i],
               whole, most);
    }
}

/*
 * A quad piece whose two outputs differ (the quad in one, a triangle in
 * the other) given to the frame as one primitive: the splitter, seeing
 * both before the outputs are applied, could leave out the triangle for
 * overlapping the quad, which that output does not draw (a quad beyond
 * the GPU's limits, 14 pixels at 1x where the outputs given apart cover
 * 16). Float path, H 1000, threshold 740. The frame at 1x, and at 2x
 * with precise vertices (where the precise pass draws the other polygon),
 * against the polygons given to the frame one by one.
 */
typedef struct poly_list {
    int n, count[16];
    jbi_geom_poly p[32];
} poly_list;

static int keep_polys(void *user, const jbi_geom_poly *p, int count)
{
    poly_list *pl = (poly_list *)user;
    int k;

    pl->count[pl->n / 2 < 16 ? pl->n / 2 : 15] = count;
    for (k = 0; k < count && pl->n < 32; k++)
        pl->p[pl->n++] = p[k];
    return 0;
}

static void disjoint_outputs_at(int scale, int precise)
{
    static const jb_gte_vec pos[4] = {
        {-41, 811, -997}, {-36, 633, -1000}, {3, -787, -1004}, {4, -728, -1004}};
    jb_mesh_face f = {{0, 1, 2, 3}, 4, 0};
    jb_material mat;
    jb_mesh m;
    jb_camera cam;
    jb_mat4 model = jb_mat4_identity();
    int pass, lit[2], w, h, k;
    uint8_t *frames[2];
    char what[96];

    memset(&mat, 0, sizeof mat);
    mat.unlit = 1, mat.color = JB_RGB(200, 100, 50);
    memset(&m, 0, sizeof m);
    m.vertex_count = 4, m.positions = pos, m.face_count = 1, m.faces = &f;
    m.material_count = 1, m.materials = &mat;
    memset(&cam, 0, sizeof cam);
    cam.target.z = -1.0f, cam.projection = 1000.0f;
    model.m[0] = 0.145f, model.m[4] = -0.25f, model.m[12] = -1.18f; /* x row */
    for (pass = 0; pass < 2; pass++) {
        jb_context *jb = make(scale, 1, precise, 0);
        jb_mesh_draw md;

        jb_set_geometry(jb, JB_GEOMETRY_FLOAT);
        jb_set_dither(jb, 0);
        check("disjoint outputs: camera", jb_set_camera(jb, &cam), JB_OK);
        jb_begin_frame(jb, 0);
        if (pass == 0) {
            memset(&md, 0, sizeof md);
            md.mesh = &m, md.model = &model, md.subdivision = 740;
            check("disjoint outputs: draw", jb_draw_mesh_ex(jb, &md), JB_OK);
        } else {
            /* The pipeline's polygons, each given to the frame alone. */
            static poly_list pl;
            jbi_geom_draw d;
            char detail[200];
            int extent;

            jbi_geom_check_mesh(&m, "t", &extent, detail, sizeof detail);
            jbi_frame_size(jb, &w, &h);
            check("disjoint outputs: set-up",
                  jbi_geom_begin(&d, &jb->api->scene, &model, w, h, jbi_frame_ot_size(jb), extent,
                                 "t", detail, sizeof detail),
                  JB_OK);
            d.subdivision = 740;
            memset(&pl, 0, sizeof pl);
            jbi_geom_mesh_face(&jb->api->scene.gte, &d, &m, 0, keep_polys, &pl);
            for (k = 0; k < pl.n; k++)
                check("disjoint outputs: alone", jbi_draw3d_add_face(jb, "t", &pl.p[k], 1),
                      JB_OK);
        }
        check("disjoint outputs: end", jb_end_frame(jb), JB_OK);
        frames[pass] = copy_frame(jb, &w, &h);
        lit[pass] = count_lit(frames[pass], w, h);
        jb_destroy(jb);
    }
    printf("disjoint outputs at %dx%s: %d pixels, given one by one %d\n", scale,
           precise ? " precise" : "", lit[0], lit[1]);
    snprintf(what, sizeof what, "disjoint outputs at %dx%s: the frame of its polygons given apart",
             scale, precise ? " precise" : "");
    check(what, memcmp(frames[0], frames[1], (size_t)w * (size_t)h * 4) == 0, 1);
    check("disjoint outputs: drawn", lit[0] > 0, 1);
    free(frames[0]);
    free(frames[1]);
}

/*
 * What JBI_GEOM_SUBDIV_SPAN does not prevent: it bounds a new vertex's
 * rounding by its edge's span, not by the face's thickness across it. A
 * sliver (-48, 0) (48, 3) (36, 3), less than half a GTE input unit thick
 * across its long edge, magnified 7.5 times in y: that edge's middle
 * (0, 1.5) rounds to (0, 2), across the sliver, and a piece turns over.
 * Additive, at 2x with precise vertices, threshold 155: pixels drawn
 * twice, none unsubdivided, and at most what this release draws (184).
 */
static int sliver_twice(int threshold, int *drawn)
{
    static const jb_gte_vec pos[3] = {{-48, 0, 0}, {48, 3, 0}, {36, 3, 0}};
    jb_context *jb = make(2, 1, 1, 0);
    jb_mesh_face f = {{0, 1, 2, 0}, 3, 0};
    jb_material mat;
    jb_mesh m;
    jb_camera cam;
    jb_mat4 sc = jb_mat4_scale(1.0f, 7.5f, 1.0f), tr = jb_mat4_translate(0.0f, 0.0f, -60.0f);
    jb_mat4 model = jb_mat4_mul(&tr, &sc);
    jb_mesh_draw md;
    const uint8_t *px;
    int w, h, i, twice = 0;

    memset(&mat, 0, sizeof mat);
    mat.unlit = 1, mat.double_sided = 1, mat.color = JB_RGB(64, 64, 64), mat.blend = JB_BLEND_ADD;
    memset(&m, 0, sizeof m);
    m.vertex_count = 3, m.positions = pos, m.face_count = 1, m.faces = &f;
    m.material_count = 1, m.materials = &mat;
    memset(&cam, 0, sizeof cam);
    cam.target.z = -1.0f, cam.projection = 100.0f, cam.z_far = 32000.0f;
    check("sliver: camera", jb_set_camera(jb, &cam), JB_OK);
    jb_set_dither(jb, 0);
    jb_begin_frame(jb, 0);
    memset(&md, 0, sizeof md);
    md.mesh = &m, md.model = &model;
    md.subdivision = threshold > 0 ? threshold : JB_SUBDIVISION_OFF;
    check("sliver: draw", jb_draw_mesh_ex(jb, &md), JB_OK);
    check("sliver: end", jb_end_frame(jb), JB_OK);
    px = jb_frame(jb, &w, &h);
    *drawn = 0;
    for (i = 0; i < w * h; i++) {
        *drawn += px[4 * i] != 0;
        twice += px[4 * i] > 100;
    }
    jb_destroy(jb);
    return twice;
}

static void sliver_cases(void)
{
    int whole, drawn, twice_whole = sliver_twice(0, &whole), twice = sliver_twice(155, &drawn);

    printf("sliver: %d pixels, %d twice, unsubdivided %d, %d twice\n", drawn, twice, whole,
           twice_whole);
    check("sliver: none twice unsubdivided", twice_whole, 0);
    check("sliver: turned over at 155, as the header says", twice > 0 && twice <= 184, 1);
    /* The rounded middle moves the long edge across most of the sliver,
       which changes its outline too: bounded, as drawn now (1162 of 1580). */
    check("sliver: its outline moved, within bounds", drawn >= 1162 && drawn <= whole, 1);
}

/*
 * A quad piece whose triangles both face the eye at whole pixels but one
 * of them not at its sub-pixel corners: the 1x pass must draw the quad,
 * Gouraud as console code draws it, not its triangles, of which one, its
 * three colours equal, is flat and so not dithered. A wide quad facing
 * the camera a pixel a model unit (H 100, depth 100, model units of 1/16),
 * its third corner close to its second and a hair from the line from its
 * second to its fourth, cut along its two long edges into two quads: the
 * right one's second triangle (v1 v2 m2) is a sliver, its first (m0 v1
 * m2) is not and has three equal colours (A at v0 and v1, A + D and A - D
 * at v2 and v3). Over hairs and sub-pixel places of v1 and v2, those
 * where the pipeline gives the sliver's piece a polygon for the 1x pass
 * alone (the quad, the triangle going to the precise pass) are drawn at
 * 2x with precise
 * vertices and dithering, and the 1x VRAM compared with console code
 * drawing the same pieces (each culled by NCLIP, a quad whole where both
 * its triangles face the eye).
 */
typedef struct quad_for_1x {
    int found;
} quad_for_1x;

static int find_quad_for_1x(void *user, const jbi_geom_poly *p, int count)
{
    quad_for_1x *q = (quad_for_1x *)user;

    /* Found by the outputs alone, whatever polygons carry them: a piece
       given as two, one of them for the 1x pass alone. */
    if (count == 2 && (p[0].passes == JBI_GEOM_PASS_1X || p[1].passes == JBI_GEOM_PASS_1X))
        q->found++;
    return 0;
}

static void dither_split_cases(void)
{
    static const uint32_t col[4] = {JB_RGB(100, 90, 80), JB_RGB(100, 90, 80),
                                    JB_RGB(160, 150, 140), JB_RGB(40, 30, 20)};
    jb_gte_vec pos[4];
    jb_mesh_face f = {{0, 1, 2, 3}, 4, 0};
    jb_material mat;
    jb_mesh m;
    jb_context *jb = make(2, 1, 1, 0);
    jb_camera cam;
    jb_mat4 model = jb_mat4_scale(1.0f / 16.0f, 1.0f / 16.0f, 1.0f / 16.0f);
    jb_ot *ot;
    jb_result r;
    int hair, a, b, side, differ = 0, cases = 0;

    memset(&mat, 0, sizeof mat);
    mat.unlit = 1;
    memset(&m, 0, sizeof m);
    m.vertex_count = 4, m.positions = pos, m.colors = col, m.face_count = 1, m.faces = &f;
    m.material_count = 1, m.materials = &mat;
    memset(&cam, 0, sizeof cam);
    cam.target.z = -1.0f, cam.projection = 100.0f;
    check("dither split: camera", jb_set_camera(jb, &cam), JB_OK);
    jb_set_dither(jb, 1);
    check("dither split: threshold", jb_set_subdivision(jb, 100), JB_OK);
    ot = jb_ot_create(jb, jbi_frame_ot_size(jb), 4096, &r);
    for (side = 0; side < 2 && cases < 8; side++)
        for (hair = -12; hair <= 12 && cases < 8; hair++)
            for (a = 0; a < 16 && cases < 8; a += 3)
                for (b = 0; b < 16 && cases < 8; b += 3) {
                    jbi_geom_draw d;
                    char detail[200];
                    uint16_t *a1, *b1;
                    int w, h, extent, k;
                    quad_for_1x q;
                    hand_pieces hp;

                    /* x16: (-100, -15) (100 + a/16, -15 + b/16) v2 (-100, 15), v2
                       10 pixels from v1 towards v3 and hair/16 off that line;
                       depth 100; one way round or the other. */
                    pos[0].x = -1600, pos[0].y = -240;
                    pos[1].x = (int16_t)(1600 + a), pos[1].y = (int16_t)(-240 + b);
                    pos[3].x = -1600, pos[3].y = 240;
                    pos[2].x = (int16_t)(pos[1].x - 158 + (hair * 3) / 10);
                    pos[2].y = (int16_t)(pos[1].y + (24 * (240 - pos[1].y)) / 480 + hair);
                    for (k = 0; k < 4; k++) {
                        pos[k].z = -1600;
                        f.v[k] = (uint16_t)(side ? 3 - k : k);
                    }
                    jbi_geom_check_mesh(&m, "t", &extent, detail, sizeof detail);
                    jbi_frame_size(jb, &w, &h);
                    check("dither split: set-up",
                          jbi_geom_begin(&d, &jb->api->scene, &model, w, h, jbi_frame_ot_size(jb),
                                         extent, "t", detail, sizeof detail),
                          JB_OK);
                    jbi_geom_load(&jb->api->scene.gte, &d);
                    d.subdivision = 100;
                    q.found = 0;
                    jbi_geom_mesh_face(&jb->api->scene.gte, &d, &m, 0, find_quad_for_1x, &q);
                    if (q.found == 0)
                        continue;
                    cases++;

                    jb_begin_frame(jb, 0);
                    check("dither split: draw", jb_draw_mesh(jb, &m, &model), JB_OK);
                    jb_end_frame(jb);
                    a1 = shown_1x(jb);
                    jb_begin_frame(jb, 0);
                    jb_ot_clear(ot);
                    hand_load(jb, &d);
                    memset(&hp, 0, sizeof hp);
                    hp.jb = jb, hp.ot = ot, hp.d = &d, hp.mat = &mat;
                    hand_face_order(jb, &d, &m, 0, &hp.bucket);
                    jbi_geom_subdivide(&d, &m, 0, hand_piece_fn, &hp, NULL);
                    check("dither split: console code", jb_ot_draw(jb, ot), JB_OK);
                    jb_end_frame(jb);
                    b1 = shown_1x(jb);
                    differ += memcmp(a1, b1, (size_t)w * (size_t)h * 2) != 0;
                    free(a1);
                    free(b1);
                }
    printf("dither split: %d pieces given with a polygon for the 1x pass alone, %d 1x frames "
           "differ\n",
           cases, differ);
    check("dither split: some pieces with a polygon for the 1x pass alone", cases > 0, 1);
    check("dither split: the 1x VRAM as console code's", differ, 0);
    jb_ot_destroy(ot);
    jb_destroy(jb);
}

/*
 * The bucket of a face the planes cut away whole (its pieces decide): its
 * corners' depths, each from the depth row alone. Float path, H 4e-33, a
 * double-sided quad (-1, -1) (1, -1) (1, 1) (-2, 1) scaled 2e38 in x and y
 * at depth 10000, only its last corner's x beyond float's range (so the
 * face has no polygon of its own), drawn subdivided after a nearer red
 * quad at depth 8500: its pieces at depth 10000 must sort behind the red
 * quad (they took the near plane's depth for the corner, bucket 59 for
 * 79, in front of the red quad's 67, and covered it).
 */
static void overflow_bucket(void)
{
    static const jb_gte_vec pos[4] = {{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-2, 1, 0}};
    static const jb_gte_vec near_pos[4] = {{-1, -1, 0}, {1, -1, 0}, {1, 1, 0}, {-1, 1, 0}};
    jb_mesh_face f = {{0, 1, 2, 3}, 4, 0};
    jb_material far_mat, near_mat;
    jb_mesh far_m, near_m;
    jb_camera cam;
    jb_mat4 sc = jb_mat4_scale(2e38f, 2e38f, 1.0f);
    jb_mat4 far_tr = jb_mat4_translate(0.0f, 0.0f, -10000.0f);
    jb_mat4 near_tr = jb_mat4_translate(0.0f, 0.0f, -8500.0f);
    jb_mat4 far_model = jb_mat4_mul(&far_tr, &sc), near_model = jb_mat4_mul(&near_tr, &sc);
    jb_mesh_draw md;
    jb_context *jb = make(1, 1, 0, 0);
    const uint8_t *px;
    int w, h, red, blue, far_alone, near_alone, i;

    memset(&far_mat, 0, sizeof far_mat);
    far_mat.unlit = 1, far_mat.double_sided = 1, far_mat.color = JB_RGB(0, 0, 200);
    near_mat = far_mat;
    near_mat.color = JB_RGB(200, 0, 0);
    memset(&far_m, 0, sizeof far_m);
    far_m.vertex_count = 4, far_m.positions = pos, far_m.face_count = 1, far_m.faces = &f;
    far_m.material_count = 1, far_m.materials = &far_mat;
    near_m = far_m;
    near_m.positions = near_pos, near_m.materials = &near_mat;
    memset(&cam, 0, sizeof cam);
    cam.target.z = -1.0f, cam.projection = 4e-33f, cam.z_near = 1.0f, cam.z_far = 32000.0f;
    check("overflow bucket: camera", jb_set_camera(jb, &cam), JB_OK);
    jb_set_geometry(jb, JB_GEOMETRY_FLOAT);
    jb_set_dither(jb, 0);
    /* The far quad alone: some of it drawn (its pieces decide). */
    jb_begin_frame(jb, 0);
    memset(&md, 0, sizeof md);
    md.mesh = &far_m, md.model = &far_model, md.subdivision = 100;
    check("overflow bucket: the far quad", jb_draw_mesh_ex(jb, &md), JB_OK);
    jb_end_frame(jb);
    px = jb_frame(jb, &w, &h);
    far_alone = count_lit(px, w, h);
    /* The near quad alone: its pixels. */
    jb_begin_frame(jb, 0);
    md.mesh = &near_m, md.model = &near_model, md.subdivision = JB_SUBDIVISION_OFF;
    check("overflow bucket: the near quad alone", jb_draw_mesh_ex(jb, &md), JB_OK);
    jb_end_frame(jb);
    px = jb_frame(jb, &w, &h);
    near_alone = count_lit(px, w, h);
    /* The near quad first, then the far one: none of the far one over it. */
    jb_begin_frame(jb, 0);
    md.mesh = &near_m, md.model = &near_model, md.subdivision = JB_SUBDIVISION_OFF;
    check("overflow bucket: the near quad", jb_draw_mesh_ex(jb, &md), JB_OK);
    md.mesh = &far_m, md.model = &far_model, md.subdivision = 100;
    check("overflow bucket: the far quad after it", jb_draw_mesh_ex(jb, &md), JB_OK);
    jb_end_frame(jb);
    px = jb_frame(jb, &w, &h);
    red = blue = 0;
    for (i = 0; i < w * h; i++) {
        red += px[4 * i] > 100;
        blue += px[4 * i + 2] > 100;
    }
    printf("overflow bucket: the far quad alone %d pixels, the near %d; together %d red, %d blue\n",
           far_alone, near_alone, red, blue);
    check("overflow bucket: the far quad drawn", far_alone > 1000, 1);
    check("overflow bucket: the near quad over the far one, whole", red, near_alone);
    jb_destroy(jb);
}

static void subdivision_cases(void)
{
    /* Affine only, and precise vertices with pieces of 24 pixels and more:
       an exact face (and so a piece) can differ from console code in its
       sub-pixel positions and depths where two vertices share an integer
       position (the header, 3D drawing: the GTE's table then has one
       record for both), and many small pieces make that common; at 1x
       with affine texturing it never differs, at any threshold. */
    equivalence_sub(1, 1, 0, 0, 0, 24);
    equivalence_sub(1, 1, 0, 0, 1, 16);
    equivalence_sub(2, 4, 1, 0, 0, 24);
    equivalence_sub(2, 1, 1, 0, 1, 24);
    equivalence_sub(1, 1, 0, 0, 0, 8);
    equivalence_sub(3, 1, 1, 0, 0, 40);
    coverage_sub(JB_GEOMETRY_GTE, 1, 0, 16);
    coverage_sub(JB_GEOMETRY_FLOAT, 1, 0, 16);
    coverage_sub(JB_GEOMETRY_GTE, 1, 0, 8);
    coverage_sub(JB_GEOMETRY_GTE, 2, 0, 32);
    coverage_sub(JB_GEOMETRY_GTE, 2, 1, 24);
    coverage_sub(JB_GEOMETRY_FLOAT, 2, 1, 12);
    closed_sub(JB_GEOMETRY_GTE, 1, 0, 16);
    closed_sub(JB_GEOMETRY_FLOAT, 1, 0, 8);
    closed_sub(JB_GEOMETRY_GTE, 2, 1, 12);
    closed_sub(JB_GEOMETRY_FLOAT, 3, 1, 24);
    closed_sub(JB_GEOMETRY_GTE, 2, 0, 8);
    less_wobble(JB_GEOMETRY_GTE);
    less_wobble(JB_GEOMETRY_FLOAT);
    leaf_shortcut_cases();
    disjoint_outputs_at(1, 0);
    disjoint_outputs_at(2, 1);
    sliver_cases();
    overflow_bucket();
    dither_split_cases();
    magnified_cases();
}

/* ------------------------------------------------------------------------ */
/* Billboard sort points (jb_billboard.sort_point) */

/* A quad face of one flat colour, its corners c[0..3] anticlockwise from
   its front. */
typedef struct quad_mesh {
    jb_gte_vec pos[4];
    jb_mesh_face face;
    jb_material mat;
    jb_mesh mesh;
} quad_mesh;

static void quad(quad_mesh *q, const int c[4][3], uint32_t color, int double_sided)
{
    int i;

    memset(q, 0, sizeof *q);
    for (i = 0; i < 4; i++) {
        q->pos[i].x = (int16_t)c[i][0];
        q->pos[i].y = (int16_t)c[i][1];
        q->pos[i].z = (int16_t)c[i][2];
        q->face.v[i] = (uint16_t)i;
    }
    q->face.vertices = 4;
    q->mat.unlit = 1;
    q->mat.double_sided = double_sided;
    q->mat.color = color;
    q->mesh.vertex_count = 4;
    q->mesh.positions = q->pos;
    q->mesh.face_count = 1;
    q->mesh.faces = &q->face;
    q->mesh.material_count = 1;
    q->mesh.materials = &q->mat;
}

static int count_red(jb_context *jb)
{
    int w, h, i, n = 0;
    const uint8_t *px = jb_frame(jb, &w, &h);

    for (i = 0; i < w * h; i++)
        n += is_red(px + 4 * i);
    return n;
}

/* The camera looking down at the ground (y 0) from 300 above. */
static void ground_camera(jb_context *jb)
{
    jb_camera cam;

    memset(&cam, 0, sizeof cam);
    cam.eye.y = 300.0f;
    cam.target.z = -700.0f;
    jb_set_camera(jb, &cam);
}

/* A red tuft standing on the ground at z, 60 x 60, its sort point sp
   (NULL for its centre), drawn after the ground faces given. */
static int tuft_frame(jb_context *jb, const quad_mesh *const *faces, int nf, float z,
                      const jb_vec3 *sp)
{
    jb_billboard b;
    int i;

    memset(&b, 0, sizeof b);
    b.position.y = 30.0f;
    b.position.z = z;
    b.width = 60.0f;
    b.tint = JB_RGB(255, 0, 0);
    b.sort_point = sp;
    jb_begin_frame(jb, 0);
    for (i = 0; i < nf; i++)
        jb_draw_mesh(jb, &faces[i]->mesh, NULL);
    jb_draw_billboard(jb, &b);
    if (jb_end_frame(jb) != JB_OK)
        return -1;
    return count_red(jb);
}

static void sort_point_cases(int mode, int scale, int precise)
{
    static const int ground[4][3] = {
        {-200, 0, -400}, {200, 0, -400}, {200, 0, -1200}, {-200, 0, -1200}};
    /* The ground face the tuft stands on, 40 deep, and a wall in front of
       it facing the camera: a crest hiding it. */
    static const int small[4][3] = {
        {-200, 0, -860}, {200, 0, -860}, {200, 0, -900}, {-200, 0, -900}};
    static const int wall[4][3] = {
        {-100, 0, -700}, {100, 0, -700}, {100, 200, -700}, {-100, 200, -700}};
    static quad_mesh g, s, wl;
    const quad_mesh *list[2];
    jb_context *jb = make(scale, 1, precise, 0);
    jb_vec3 corner = {-200.0f, 0.0f, -400.0f}, centre = {0.0f, 30.0f, -880.0f};
    jb_vec3 behind = {0.0f, 0.0f, 1e6f}, before_near = {0.0f, 299.0f, -1.0f};
    jb_vec3 far_away = {0.0f, 0.0f, -1e30f}, bad = {0.0f, 0.0f, 0.0f};
    const char *path = mode == JB_GEOMETRY_GTE ? "GTE" : "float";
    char what[160];
    uint8_t *ref, *got;
    int alone, n, w, h, w2, h2;

    jb_set_geometry(jb, mode);
    ground_camera(jb);
    quad(&g, ground, JB_RGB(0, 255, 0), 1);
    quad(&s, small, JB_RGB(0, 255, 0), 1);
    quad(&wl, wall, JB_RGB(0, 0, 255), 0);
    list[0] = &g;
    alone = tuft_frame(jb, list, 0, -880.0f, NULL);
    snprintf(what, sizeof what, "sort point %s %dx: the tuft alone shows", path, scale);
    check(what, alone > 100, 1);
    /* Its centre (depth about 915) is farther than the ground face's
       average (about 853): sorted behind the face it stands on. */
    n = tuft_frame(jb, list, 1, -880.0f, NULL);
    snprintf(what, sizeof what, "sort point %s %dx: by its centre, behind its own face (%d of %d)",
             path, scale, n, alone);
    check(what, n < alone / 2, 1);
    printf("sort point (%s, %dx%s): the tuft %d pixels alone, %d on the ground by its centre\n",
           path, scale, precise ? ", precise" : "", alone, n);
    /* The face's nearest corner (about 486): in front of it, whole. */
    n = tuft_frame(jb, list, 1, -880.0f, &corner);
    snprintf(what, sizeof what, "sort point %s %dx: by the nearest corner, in front (%d of %d)",
             path, scale, n, alone);
    check(what, n, alone);
    /* The sort point at the centre itself: the same pixels as none. */
    n = tuft_frame(jb, list, 1, -880.0f, NULL);
    ref = copy_frame(jb, &w, &h);
    check("sort point: the centre as its sort point", tuft_frame(jb, list, 1, -880.0f, &centre),
          n);
    got = copy_frame(jb, &w2, &h2);
    snprintf(what, sizeof what, "sort point %s %dx: centre the same frame as NULL", path, scale);
    check(what, w == w2 && h == h2 && memcmp(ref, got, (size_t)w * (size_t)h * 4) == 0, 1);
    free(got);
    /* A crest: the tuft on a small face (nearest corner about 909) behind a
       wall (average about 722) still hidden by the wall. */
    list[0] = &s;
    list[1] = &wl;
    n = tuft_frame(jb, list, 2, -880.0f, &(jb_vec3){-200.0f, 0.0f, -860.0f});
    snprintf(what, sizeof what, "sort point %s %dx: a crest in front still hides it (%d)", path,
             scale, n);
    check(what, n, 0);
    n = tuft_frame(jb, list, 1, -880.0f, &(jb_vec3){-200.0f, 0.0f, -860.0f});
    snprintf(what, sizeof what, "sort point %s %dx: on its small face, in front (%d of %d)", path,
             scale, n, alone);
    check(what, n, alone);
    /* Behind the eye, nearer than the near plane: the near plane, drawn
       last (over the wall too), never culled; the two the same. Beyond the
       far plane: the far one, behind the ground. */
    list[0] = &g;
    list[1] = &wl;
    n = tuft_frame(jb, list, 2, -880.0f, &behind);
    snprintf(what, sizeof what, "sort point %s %dx: behind the eye, in front of all (%d of %d)",
             path, scale, n, alone);
    check(what, n, alone);
    memcpy(ref, jb_frame(jb, &w, &h), (size_t)w * (size_t)h * 4);
    tuft_frame(jb, list, 2, -880.0f, &before_near);
    snprintf(what, sizeof what, "sort point %s %dx: behind the eye and before the near plane alike",
             path, scale);
    check(what, memcmp(ref, jb_frame(jb, &w, &h), (size_t)w * (size_t)h * 4) == 0, 1);
    tuft_frame(jb, list, 2, -880.0f, &behind);
    snprintf(what, sizeof what, "sort point %s %dx: behind the eye, the same again", path, scale);
    check(what, memcmp(ref, jb_frame(jb, &w, &h), (size_t)w * (size_t)h * 4) == 0, 1);
    n = tuft_frame(jb, list, 1, -880.0f, &far_away);
    snprintf(what, sizeof what, "sort point %s %dx: beyond the far plane, behind the ground (%d)",
             path, scale, n);
    check(what, n < alone / 2, 1);
    free(ref);
    /* Errors: not finite, with nothing drawn. */
    {
        jb_billboard b;

        memset(&b, 0, sizeof b);
        b.position.z = -300.0f;
        b.width = 10.0f;
        b.sort_point = &bad;
        jb_begin_frame(jb, 0);
        bad.y = 1e30f * 1e30f;
        check("sort point: infinity refused", jb_draw_billboard(jb, &b),
              JB_ERROR_INVALID_ARGUMENT);
        check_str("sort point: infinity's detail", jb_error_string(jb),
                  "jb_draw_billboard: sort_point is not finite");
        bad.y = 0.0f;
        bad.z = bad.y * (1e30f * 1e30f);
        check("sort point: NaN refused", jb_draw_billboard(jb, &b), JB_ERROR_INVALID_ARGUMENT);
        bad.z = 0.0f;
        check("sort point: at the eye accepted", jb_draw_billboard(jb, &b), JB_OK);
        jb_end_frame(jb);
    }
    jb_destroy(jb);
}

/* A sort point at a face's corner sorts by the corner's own depth: for
   faces of a world-space mesh that need no clipping, at many cameras, on
   both paths, the sort point's bucket and OTZ are a billboard's whose
   centre has that corner's depth (the GTE path's SZ from the mesh's own
   registers; the float path's depth in float), exactly. */
static void sort_point_corners(int mode)
{
    jb_context *jb = make(1, 1, 0, 0);
    struct jbi_api *a = jb->api;
    int i, j, k, compared = 0, differ = 0;
    char what[96];

    for (i = 0; i < 200; i++) {
        jb_camera cam;
        jbi_geom_draw d, dp;
        char det[200];

        memset(&cam, 0, sizeof cam);
        cam.eye.x = (float)((i * 37) % 200 - 100);
        cam.eye.y = 20.0f + (float)((i * 13) % 300);
        cam.eye.z = (float)((i * 71) % 500);
        cam.target.x = cam.eye.x * 0.5f;
        cam.target.z = cam.eye.z - 600.0f;
        cam.fov_y = 40.0f + (float)(i % 50);
        jb_set_camera(jb, &cam);
        jb_set_geometry(jb, mode);
        if (jbi_geom_begin(&dp, &a->scene, NULL, 320, 240, 4096, JBI_GEOM_NO_MESH, "t", det,
                           sizeof det) != JB_OK)
            continue;
        for (j = 0; j < 30; j++) {
            int x0 = -400 + j * 27 % 800, z0 = -100 - (j * 53 % 900), y0 = (j * 7) % 60 - 30;
            jb_gte_vec pos[4] = {{(int16_t)x0, (int16_t)y0, (int16_t)z0},
                                 {(int16_t)(x0 + 40), (int16_t)y0, (int16_t)z0},
                                 {(int16_t)(x0 + 40), (int16_t)(y0 + 9), (int16_t)(z0 - 40)},
                                 {(int16_t)x0, (int16_t)(y0 + 9), (int16_t)(z0 - 40)}};
            jb_mesh_face f = {{0, 1, 2, 3}, 4, 0};
            jb_material mat;
            jb_mesh m;
            jbi_geom_poly p[2];

            memset(&mat, 0, sizeof mat);
            mat.unlit = 1;
            mat.double_sided = 1;
            memset(&m, 0, sizeof m);
            m.vertex_count = 4;
            m.positions = pos;
            m.face_count = 1;
            m.faces = &f;
            m.material_count = 1;
            m.materials = &mat;
            if (jbi_geom_begin(&d, &a->scene, NULL, 320, 240, 4096, 500, "t", det, sizeof det) !=
                JB_OK)
                continue;
            jbi_geom_load(&a->scene.gte, &d);
            if (jbi_geom_face(&a->scene.gte, &d, &m, 0, p) != 1 || !p[0].exact)
                continue;
            for (k = 0; k < 4; k++) {
                /* p[0].v in the face's cyclic order */
                jb_vec3 w;
                int32_t o1 = 0, o2 = 0;
                int b1, b2;

                w.x = (float)pos[k].x;
                w.y = (float)pos[k].y;
                w.z = (float)pos[k].z;
                b1 = jbi_geom_sort_bucket(&dp, w, &o1);
                b2 = jbi_geom_bucket(&dp, &p[0].v[k], &o2);
                differ += b1 != b2 || o1 != o2;
                compared++;
            }
        }
    }
    snprintf(what, sizeof what, "sort point corners (%s): compared",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float");
    check(what, compared > 1000, 1);
    snprintf(what, sizeof what, "sort point corners (%s): the corner's own depth",
             mode == JB_GEOMETRY_GTE ? "GTE" : "float");
    check(what, differ, 0);
    printf("sort point corners (%s): %d corners, %d differ\n",
           mode == JB_GEOMETRY_GTE ? "GTE" : "float", compared, differ);
    jb_destroy(jb);
}

/* The float path far from the origin: a quad facing the camera, its
   corners all at one depth, and a billboard drawn after it with a corner
   as its sort point shows whole at 65536 buckets (the sort point's depth
   in double sorted it a few OTZ behind the quad's float corners). */
static void sort_point_far_float(void)
{
    static const int corners[4][3] = {{-17683, -200, -23675},
                                      {-17707, -200, -23651},
                                      {-17707, 200, -23651},
                                      {-17683, 200, -23675}};
    static quad_mesh q;
    jb_config c;
    jb_context *jb;
    jb_camera cam;
    jb_billboard b;
    jb_vec3 corner = {-17683.0f, -200.0f, -23675.0f};
    int alone, shown;

    memset(&c, 0, sizeof c);
    c.ot_size = 65536;
    jb = must_create(&c);
    jb_set_geometry(jb, JB_GEOMETRY_FLOAT);
    memset(&cam, 0, sizeof cam);
    cam.eye.x = -17000.0f;
    cam.eye.z = -23000.0f;
    cam.target.x = -17001.0f;
    cam.target.z = -23001.0f;
    jb_set_camera(jb, &cam);
    quad(&q, corners, JB_RGB(0, 0, 255), 1);
    memset(&b, 0, sizeof b);
    b.position.x = -17695.0f;
    b.position.z = -23663.0f;
    b.width = 20.0f; /* within the quad on the screen */
    b.height = 200.0f;
    b.tint = JB_RGB(255, 0, 0);
    jb_begin_frame(jb, 0);
    jb_draw_billboard(jb, &b);
    jb_end_frame(jb);
    alone = count_red(jb);
    b.sort_point = &corner;
    jb_begin_frame(jb, 0);
    jb_draw_mesh(jb, &q.mesh, NULL);
    jb_draw_billboard(jb, &b);
    check("sort point far float: frame", jb_end_frame(jb), JB_OK);
    shown = count_red(jb);
    check("sort point far float: the billboard alone shows", alone > 50, 1);
    if (!check("sort point far float: shown whole in front of its quad", shown, alone))
        printf("  (%d of %d)\n", shown, alone);
    jb_destroy(jb);
}

int main(void)
{
    sort_point_cases(JB_GEOMETRY_GTE, 1, 0);
    sort_point_cases(JB_GEOMETRY_FLOAT, 1, 0);
    sort_point_cases(JB_GEOMETRY_GTE, 2, 1);
    sort_point_cases(JB_GEOMETRY_FLOAT, 3, 1);
    sort_point_corners(JB_GEOMETRY_GTE);
    sort_point_corners(JB_GEOMETRY_FLOAT);
    sort_point_far_float();
    equivalence(1, 1, 0, 0, 0);
    equivalence(1, 1, 0, 0, 1);
    equivalence(2, 1, 1, 0, 0);
    equivalence(2, 4, 1, 1, 1);
    equivalence(1, 1, 0, 1, 0);
    equivalence(3, 1, 1, 0, 0);
    coverage(JB_GEOMETRY_GTE);
    coverage(JB_GEOMETRY_FLOAT);
    culling(JB_GEOMETRY_GTE);
    culling(JB_GEOMETRY_FLOAT);
    ordering(JB_GEOMETRY_GTE);
    ordering(JB_GEOMETRY_FLOAT);
    tri_behind_quad(JB_GEOMETRY_GTE);
    tri_behind_quad(JB_GEOMETRY_FLOAT);
    billboards(JB_GEOMETRY_GTE);
    billboards(JB_GEOMETRY_FLOAT);
    lines(JB_GEOMETRY_GTE);
    lines(JB_GEOMETRY_FLOAT);
    for (int mode = JB_GEOMETRY_GTE; mode <= JB_GEOMETRY_FLOAT; mode++) {
        plain_faces(mode);
        vertex_places(mode, 1, 1, 0);
        vertex_places(mode, 2, 4, 0);
        vertex_places(mode, 1, 4, 80);
    }
    errors();
    api_edge_cases();
    clip_and_cover_cases();
    bias_and_plane_cases();
    property_cases();
    seam_fix_cases();
    subdivision_cases();
    return finish("api_draw3d");
}
