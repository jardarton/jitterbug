/*
 * The friendly 3D pipeline (pipeline.h): per-draw set-up, quantisation
 * into the GTE's registers, and faces through the GTE path or the float
 * path, with near, far and guard-band clipping, and their subdivision.
 *
 * Arithmetic: the GTE path's results for exact faces are the GTE's
 * (src/geom/gte.c), computed without its registers and flags where nothing
 * saturates (place_gte, lit_gte). Everything else is integer, or IEEE double and
 * float written one operation at a time (fmath.c says why that is the same
 * on every platform). Clipping works in double on the GTE's exact 44-bit
 * sums (GTE units x 4096, which double holds exactly), or on the float
 * path's view positions. Subdivision's cuts are integer on both paths
 * (exact 1/256 averages), and so is the GTE path's metric; the float
 * path's metric is double, and the test that leaves out pieces wholly
 * outside the frame works in double as clipping does.
 */
#include "geom/pipeline.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "core/compiler.h"
#include "core/printf.h"
#include "geom/divide.h"
#include "geom/fmath.h"

typedef int64_t s64;

static jb_result fail(char *detail, size_t n, const char *fn, const char *fmt, ...)
    JBI_PRINTF(4, 5)
    ;

static jb_result fail(char *detail, size_t n, const char *fn, const char *fmt, ...)
{
    char msg[200];
    va_list ap;

    if (detail == NULL || n == 0)
        return JB_ERROR_INVALID_ARGUMENT; /* nothing to format it into */
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    snprintf(detail, n, "%s: %s", fn, msg);
    return JB_ERROR_INVALID_ARGUMENT;
}

static int finite_d(double x)
{
    return x - x == 0.0;
}

/* x within +-2^62, so that converting it to an integer is defined: NaN
   is 0. Every conversion below goes through this, whatever its input. */
static double tame(double x)
{
    const double lim = 4611686018427387904.0; /* 2^62 */

    if (!(x == x))
        return 0.0;
    return x > lim ? lim : x < -lim ? -lim : x;
}

/* Nearest integer, halves away from zero (saturated at +-2^62). */
static s64 round_d(double x)
{
    x = tame(x);
    return x >= 0.0 ? (s64)(x + 0.5) : -(s64)(-x + 0.5);
}

/* Largest integer not above x (saturated at +-2^62). */
static s64 floor_d(double x)
{
    s64 i;

    x = tame(x);
    i = (s64)x;
    return (double)i > x ? i - 1 : i;
}

/* Nearest integer, halves up (as record_precise rounds); |x| below 2^62. */
static s64 round_up(double x)
{
    return floor_d(x + 0.5);
}

static s64 ceil_d(double x)
{
    s64 i;

    x = tame(x);
    i = (s64)x;

    return (double)i < x ? i + 1 : i;
}

static s64 clamp64(s64 v, s64 lo, s64 hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static int finite3(jb_vec3 v)
{
    return finite_d((double)v.x) && finite_d((double)v.y) && finite_d((double)v.z);
}

/* A colour channel 0..255 as a 4.12 light level, as jb_gte_set_lights. */
static int32_t level(uint32_t c)
{
    return (int32_t)((c * 4096u + 127u) / 255u);
}

#define M4(a, r, c) ((a).m[(c) * 4 + (r)])

/* ------------------------------------------------------------------------ */
/* Meshes */

jb_result jbi_geom_check_mesh(const jb_mesh *m, const char *fn, int *extent, char *detail,
                              size_t n)
{
    int i, k, e = 0;

    if (m == NULL)
        return fail(detail, n, fn, "mesh is NULL");
    if (m->vertex_count < 1 || m->vertex_count > 65536)
        return fail(detail, n, fn, "vertex_count %d is outside 1..65536", m->vertex_count);
    if (m->positions == NULL)
        return fail(detail, n, fn, "positions is NULL");
    if (m->face_count < 0)
        return fail(detail, n, fn, "face_count %d is negative", m->face_count);
    if (m->face_count > 0) {
        if (m->faces == NULL)
            return fail(detail, n, fn, "faces is NULL but face_count is %d", m->face_count);
        if (m->material_count < 1 || m->material_count > 65536)
            return fail(detail, n, fn, "material_count %d is outside 1..65536",
                        m->material_count);
        if (m->materials == NULL)
            return fail(detail, n, fn, "materials is NULL");
    }
    for (i = 0; m->face_count > 0 && i < m->material_count; i++) {
        const jb_material *t = &m->materials[i];

        if (t->color > 0xffffffu && t->color != JB_TINT_BLACK)
            return fail(detail, n, fn, "materials[%d].color 0x%lx is above 0xFFFFFF", i,
                        (unsigned long)t->color);
        if (t->blend < JB_BLEND_NONE || t->blend > JB_BLEND_QUARTER)
            return fail(detail, n, fn, "materials[%d].blend %d is not a JB_BLEND_* mode", i,
                        t->blend);
    }
    for (i = 0; i < m->face_count; i++) {
        const jb_mesh_face *f = &m->faces[i];

        if (f->vertices != 3 && f->vertices != 4)
            return fail(detail, n, fn, "faces[%d].vertices is %u, not 3 or 4", i,
                        (unsigned)f->vertices);
        for (k = 0; k < f->vertices; k++)
            if (f->v[k] >= m->vertex_count)
                return fail(detail, n, fn, "faces[%d].v[%d] is %u, but there are %d vertices",
                            i, k, (unsigned)f->v[k], m->vertex_count);
        if (f->material >= m->material_count)
            return fail(detail, n, fn, "faces[%d].material is %u, but there are %d materials", i,
                        (unsigned)f->material, m->material_count);
        {
            /* Texel coordinates within the texture (not past it into its
               neighbours in VRAM), but a repeat texture's, which the window
               wraps, and a hand-made one's without a size. */
            const jb_texture *t = m->materials[f->material].texture;

            for (k = 0; m->uv != NULL && t != NULL && !t->repeat && t->width > 0 &&
                        t->height > 0 && k < f->vertices;
                 k++) {
                int u = m->uv[2 * f->v[k]], v = m->uv[2 * f->v[k] + 1];

                if (u >= t->width || v >= t->height)
                    return fail(detail, n, fn,
                                "faces[%d].v[%d] (vertex %u) has u, v (%d, %d), outside its "
                                "%d x %d texture",
                                i, k, (unsigned)f->v[k], u, v, t->width, t->height);
            }
        }
    }
    for (i = 0; m->colors != NULL && i < m->vertex_count; i++)
        if (m->colors[i] > 0xffffffu)
            return fail(detail, n, fn, "colors[%d] 0x%lx is above 0xFFFFFF", i,
                        (unsigned long)m->colors[i]);
    for (i = 0; i < m->vertex_count; i++) {
        const jb_gte_vec *p = &m->positions[i];
        int c[3] = {p->x, p->y, p->z};

        for (k = 0; k < 3; k++) {
            int a = c[k] < 0 ? -c[k] : c[k];

            e = a > e ? a : e;
        }
    }
    if (extent != NULL)
        *extent = e;
    return JB_OK;
}

/* ------------------------------------------------------------------------ */
/* Set-up */

/* The GTE path's rotation and translation registers from d->g (GTE path
   only). */
static jb_result quantise(jbi_geom_draw *d, int extent, float sc, const char *fn, char *detail,
                          size_t n)
{
    double a[3][3];
    int r, c, j;

    for (r = 0; r < 3; r++)
        for (c = 0; c < 3; c++)
            a[r][c] = (double)d->g[r][c] * 4096.0;
    for (j = 0; j <= 15; j++) {
        double scale = 1.0 / (double)(1 << j);
        int fits = 1;

        for (r = 0; r < 3; r++)
            for (c = 0; c < 3; c++)
                fits &= a[r][c] * scale < 32767.5 && a[r][c] * scale > -32768.5;
        if (fits)
            break;
    }
    if (j > 15)
        return fail(detail, n, fn,
                    "model x view x %g (GTE units) has an element beyond the GTE's range even "
                    "with vertices x 32768",
                    (double)sc);
    if (((s64)extent << j) > 32767)
        return fail(detail, n, fn,
                    "the mesh (coordinates up to %d) is too large for the GTE with this model "
                    "matrix and camera: model x view needs its vertices x %d, beyond 16 bits",
                    extent, 1 << j);
    d->shift = j;
    for (r = 0; r < 3; r++)
        for (c = 0; c < 3; c++)
            d->r.rt.m[r][c] = (int16_t)clamp64(round_d(a[r][c] / (double)(1 << j)), -32768, 32767);
    for (r = 0; r < 3; r++) {
        double tv = (double)d->g[r][3];
        const double lim = 2147483648.0 - 1048576.0;

        if (!(tv <= lim && tv >= -lim))
            return fail(detail, n, fn,
                        "the model's origin is %g GTE units from the camera, beyond the GTE's "
                        "range",
                        tv);
        d->r.tr[r] = (int32_t)round_d(tv);
    }
    return JB_OK;
}

float jbi_geom_scale(float z_far)
{
    float sc = 1.0f;
    int k;

    /* The largest power of two with z_far x scale <= 32767. */
    for (k = 0; k < 160 && z_far * sc > 32767.0f; k++)
        sc = sc * 0.5f;
    for (k = 0; k < 160 && z_far * (sc * 2.0f) <= 32767.0f && sc < 0x1p100f; k++)
        sc = sc * 2.0f;
    return sc;
}

jb_result jbi_geom_view_setup(jbi_geom_view *v, const jbi_scene *s, int w, int h, const char *fn,
                              char *detail, size_t n)
{
    const jb_camera *cam = &s->camera;
    int gte = s->geometry == JB_GEOMETRY_GTE;
    float sc = jbi_geom_scale(cam->z_far), t, fov;
    s64 hh;

    memset(v, 0, sizeof *v);
    v->mode = s->geometry;
    v->scale = sc;
    /* The projection: the camera's projection distance, or from its field
       of view (in float, as before, and in double where that overflows: a
       field of view of 1e-36 degrees is accepted and must still draw). */
    if (cam->projection > 0.0f) {
        v->fh = (double)cam->projection;
    } else {
        float fh;

        fov = cam->fov_y * 0.017453292f;
        t = jb_tanf(fov * 0.5f);
        fh = (float)h * 0.5f / t;
        v->fh = finite_d((double)fh) ? (double)fh : (double)h * 0.5 / (double)t;
    }
    if (!(v->fh > 0.0 && v->fh < 1e300))
        return fail(detail, n, fn,
                    "the field of view of %g degrees is too narrow to project (its tangent is "
                    "0 in float)",
                    (double)cam->fov_y);
    v->fofx = (float)w * 0.5f;
    v->fofy = (float)h * 0.5f;
    v->fnear = cam->z_near * sc;
    v->ffar = cam->z_far * sc;
    hh = v->fh < 70000.0 ? round_d(v->fh) : 70000;
    if (gte && (hh < 1 || hh > 65535))
        return fail(detail, n, fn,
                    "the field of view of %g degrees (or the projection distance %g) makes H "
                    "%lld for a display %d high, outside the GTE's 1..65535",
                    (double)cam->fov_y, (double)cam->projection, (long long)hh, h);
    v->h = (int32_t)hh;
    /* The GTE path clips at the planes themselves, not rounded (near_f,
       far_f: a face just inside a fractional plane is drawn); its near one
       no nearer than H / 2 + 1, where the GTE's divide stops overflowing. */
    v->near_f = (double)cam->z_near * (double)sc;
    if (v->near_f < (double)(hh / 2 + 1))
        v->near_f = (double)(hh / 2 + 1);
    v->far_f = (double)cam->z_far * (double)sc;
    if (gte && !(v->near_f < v->far_f))
        return fail(detail, n, fn,
                    "the near plane is at GTE depth %g (at least H / 2 + 1, H %lld), not "
                    "nearer than the far plane at %g",
                    v->near_f, (long long)hh, v->far_f);
    return JB_OK;
}

static void place_set_up(jbi_geom_draw *d);

jb_result jbi_geom_begin(jbi_geom_draw *d, const jbi_scene *s, const jb_mat4 *model, int w,
                         int h, int ot_size, int extent, const char *fn, char *detail, size_t n)
{
    const jb_camera *cam = &s->camera;
    int gte = s->geometry == JB_GEOMETRY_GTE;
    jb_mat4 mv = jb_mat4_mul(&s->view, model), mm;
    jbi_geom_view pv;
    float sc;
    s64 hh, nz, fz, zk;
    int r, c, k;
    jb_result vr;

    memset(d, 0, sizeof *d);
    d->mode = s->geometry;
    d->width = w;
    d->height = h;
    d->ot_size = ot_size;

    /* The scale: the largest power of two with z_far x scale <= 32767. */
    sc = jbi_geom_scale(cam->z_far);
    d->scale = sc;

    /* Model to GTE units, in the GTE's axes: x right, y down, z forward. */
    for (r = 0; r < 3; r++)
        for (c = 0; c < 4; c++) {
            float v = sc * M4(mv, r, c);

            d->g[r][c] = r == 0 ? v : -v;
            if (!finite_d((double)d->g[r][c]))
                return fail(detail, n, fn, "model x view is not finite (or too large)");
        }

    /* The projection and the planes, as jb_frame_projection has them. */
    vr = jbi_geom_view_setup(&pv, s, w, h, fn, detail, n);
    if (vr != JB_OK)
        return vr;
    d->fh = pv.fh;
    d->fofx = pv.fofx;
    d->fofy = pv.fofy;
    d->fnear = pv.fnear;
    d->ffar = pv.ffar;
    d->near_f = pv.near_f;
    d->far_f = pv.far_f;
    hh = pv.h;
    d->r.h = (int32_t)hh;
    d->r.ofx = (int32_t)w * 32768;
    d->r.ofy = (int32_t)h * 32768;

    /* The depth range (jbi_geom_view_setup made the planes). The GTE path
       quantises depths only for its registers and records. Both paths
       order over the same depths, near_z..far_z, so switching paths
       within a frame keeps the order. The range is valid when the planes
       have room between them, however little: a range within one integer
       depth draws at that SZ. Its ordering bounds are quantised each on
       its own, the near one no farther than the far one. */
    nz = ceil_d(d->near_f);
    fz = floor_d(d->far_f);
    if (d->near_f < d->far_f) {
        /* The GTE path's planes have room (however little): both paths
           order over its bounds, so the same key gets the same bucket in
           either. Planes within one integer depth order at that depth. */
        if (nz > fz)
            nz = fz;
    } else {
        /* A float camera with no room for the GTE path (its near plane,
           at H / 2 + 1 at least, is not nearer than the far one): the
           float path orders from its own near plane; the GTE path cannot
           draw with this camera at all. */
        nz = ceil_d((double)d->fnear);
        if (nz > fz)
            nz = fz;
    }
    d->near_z = (int32_t)nz;
    d->far_z = (int32_t)fz;
    /* The ordering key. ZSF3 = 4k and ZSF4 = 3k, so AVSZ3 and AVSZ4 both
       give OTZ = floor(12 k x average depth / 4096), one scale for
       triangles and quads (and for clipped polygons, points and segments,
       computed the same way); k as large as keeps OTZ for the far plane
       within 16 bits and ZSF3 within 15. OTZ is then mapped linearly onto
       the buckets between the near and far planes' OTZ (bucket_otz()). */
    zk = fz > 0 ? (65535 * (s64)4096) / (12 * fz) : 8191;
    zk = zk > 8191 ? 8191 : zk < 1 ? 1 : zk;
    d->r.zsf3 = (int16_t)(4 * zk);
    d->r.zsf4 = (int16_t)(3 * zk);
    d->otz_near = (int32_t)((12 * zk * (nz > 0 ? nz : 0)) >> 12);
    d->otz_far = (int32_t)((12 * zk * (fz > 0 ? fz : 0)) >> 12);
    if (d->otz_far < d->otz_near)
        d->otz_far = d->otz_near;

    /* The rotation, 4.12, with the smallest vertex shift that fits it: an
       element fits when it rounds (halves away from zero) into
       -32768..32767, so when it lies in the open interval (-32768.5,
       32767.5) once divided by 2^shift (exact: a power of two). The float
       path has no registers: none of this is done for it. */
    if (gte && extent >= 0) {
        jb_result q = quantise(d, extent, sc, fn, detail, n);

        if (q != JB_OK)
            return q;
    }

    /* Lights, turned into model space by the model's rotation. */
    mm = model != NULL ? *model : jb_mat4_identity();
    {
        jb_vec3 col[3];

        for (c = 0; c < 3; c++) {
            col[c].x = M4(mm, 0, c);
            col[c].y = M4(mm, 1, c);
            col[c].z = M4(mm, 2, c);
            col[c] = jb_vec3_normalize(col[c]);
        }
        for (k = 0; k < JBI_LIGHTS; k++) {
            jb_vec3 l = s->light_to[k], o;
            uint32_t lc = s->light_color[k];

            if (lc == 0)
                continue;
            o.x = jb_vec3_dot(col[0], l);
            o.y = jb_vec3_dot(col[1], l);
            o.z = jb_vec3_dot(col[2], l);
            o = jb_vec3_normalize(o);
            if (!finite3(o))
                o = l; /* a model matrix that is not a rotation and scale */
            d->lto[k][0] = o.x;
            d->lto[k][1] = o.y;
            d->lto[k][2] = o.z;
            d->r.llm.m[k][0] = (int16_t)clamp64(round_d((double)o.x * 4096.0), -4096, 4096);
            d->r.llm.m[k][1] = (int16_t)clamp64(round_d((double)o.y * 4096.0), -4096, 4096);
            d->r.llm.m[k][2] = (int16_t)clamp64(round_d((double)o.z * 4096.0), -4096, 4096);
            for (c = 0; c < 3; c++) {
                uint32_t ch = (lc >> (8 * c)) & 0xffu;

                double lv = (double)level(ch) * (double)s->light_intensity[k];

                d->r.lcm.m[c][k] = (int16_t)clamp64(round_d(lv), 0, 32767);
                d->lcol[k][c] = (float)ch / 255.0f * s->light_intensity[k];
            }
        }
        for (c = 0; c < 3; c++) {
            uint32_t ch = (s->ambient >> (8 * c)) & 0xffu;

            d->r.bk[c] = level(ch);
            d->amb[c] = (float)ch / 255.0f;
        }
    }

    /* Fog: the depth cue. */
    d->fog = s->fog;
    if (s->fog) {
        /* In double from the start: the far end times the scale can pass
           the largest float. DQA divides by the H the GTE is given (its
           quotient is that H / SZ), not the ideal focal length. */
        double zn = (double)s->fog_start * (double)sc, zf = (double)s->fog_end * (double)sc;
        double qa = -256.0 * zn * zf / ((zf - zn) * (double)hh);
        double qb = 16777216.0 * zf / (zf - zn);

        if (gte && !(qa > -32768.5 && qa < 32767.5 && qb > -2147483648.5 && qb < 2147483647.5))
            return fail(detail, n, fn,
                        "fog from %g to %g is too sharp for the GTE's depth cue: DQA %g (16 "
                        "bits) or DQB %g (32 bits) is out of range",
                        (double)s->fog_start, (double)s->fog_end, qa, qb);
        d->r.dqa = (int16_t)clamp64(round_d(qa), -32768, 32767);
        d->r.dqb = (int32_t)clamp64(round_d(qb), -2147483647 - 1, 2147483647);
        d->fog_near = zn;
        d->fog_far = zf;
        for (c = 0; c < 3; c++) {
            uint32_t ch = (s->fog_color >> (8 * c)) & 0xffu;

            d->r.fc[c] = (int32_t)ch * 16;
            d->fog_color[c] = (float)ch;
        }
    }
    place_set_up(d);
    return JB_OK;
}

static void put_matrix(jbi_gte *g, int first, const jb_gte_matrix *a)
{
    const int16_t(*m)[3] = a->m;

    jbi_gte_write_ctrl(g, first + 0, JB_GTE_PAIR(m[0][0], m[0][1]));
    jbi_gte_write_ctrl(g, first + 1, JB_GTE_PAIR(m[0][2], m[1][0]));
    jbi_gte_write_ctrl(g, first + 2, JB_GTE_PAIR(m[1][1], m[1][2]));
    jbi_gte_write_ctrl(g, first + 3, JB_GTE_PAIR(m[2][0], m[2][1]));
    jbi_gte_write_ctrl(g, first + 4, (uint32_t)(int32_t)m[2][2]);
}

void jbi_geom_load(jbi_gte *g, const jbi_geom_draw *d)
{
    const jbi_gte_regs *r = &d->r;
    int i;

    if (d->mode != JB_GEOMETRY_GTE)
        return;
    put_matrix(g, JBI_GTE_R11R12, &r->rt);
    put_matrix(g, JBI_GTE_L11L12, &r->llm);
    put_matrix(g, JBI_GTE_LR1LR2, &r->lcm);
    for (i = 0; i < 3; i++) {
        jbi_gte_write_ctrl(g, JBI_GTE_TRX + i, (uint32_t)r->tr[i]);
        jbi_gte_write_ctrl(g, JBI_GTE_RBK + i, (uint32_t)r->bk[i]);
        jbi_gte_write_ctrl(g, JBI_GTE_RFC + i, (uint32_t)r->fc[i]);
    }
    jbi_gte_write_ctrl(g, JBI_GTE_OFX, (uint32_t)r->ofx);
    jbi_gte_write_ctrl(g, JBI_GTE_OFY, (uint32_t)r->ofy);
    jbi_gte_write_ctrl(g, JBI_GTE_H, (uint32_t)r->h);
    jbi_gte_write_ctrl(g, JBI_GTE_DQA, (uint32_t)(int32_t)r->dqa);
    jbi_gte_write_ctrl(g, JBI_GTE_DQB, (uint32_t)r->dqb);
    jbi_gte_write_ctrl(g, JBI_GTE_ZSF3, (uint32_t)(int32_t)r->zsf3);
    jbi_gte_write_ctrl(g, JBI_GTE_ZSF4, (uint32_t)(int32_t)r->zsf4);
}

/* ------------------------------------------------------------------------ */
/* Clipping, in GTE units (x 4096 in the GTE path) */

typedef struct cvert {
    double p[3];  /* x right, y down, z forward */
    double c[3];  /* colour channels, before lighting */
    double n[3];  /* the normal, 4.12 */
    double uv[2];
    /* The same attributes interpolated in view space at every cut (the
       perspective-correct set); c, n, uv are interpolated along the screen
       at the guard band's planes (the affine set). Equal at a face's own
       vertices and at near and far cuts. */
    double pc[3], pn[3], puv[2];
    /* The guard band's plane each screen axis lies on: 2..5 (planes()),
       or -1 for none. */
    int on[2];
} cvert;

enum { PLANES = 6 };

/* The guard band's right and bottom planes: the GTE's and the GPU's last
   coordinate, 1023, exactly (a vertex cut there has its sub-pixel position
   on 1023 too). Not one past it: a vertex at 1024 has no GPU position, and
   rounded back to 1023 while its sub-pixel position stays beyond, it is
   inconsistent with the range the splitter clips to. */
static double guard_hi(void)
{
    return (double)JBI_GEOM_GUARD_MAX;
}

/* The projection distance the planes and the screen positions use. */
static double focal(const jbi_geom_draw *d)
{
    return d->mode == JB_GEOMETRY_GTE ? (double)d->r.h : (double)d->fh;
}

/* The planes, a x + b y + c z + e >= 0 inside: near, far, then the guard
   band's left, right, top and bottom (screen x = ofx + h x / z within
   JBI_GEOM_GUARD_MIN..MAX). unit is 4096 for the GTE path's sums, 1 for
   the float path. */
static void planes(const jbi_geom_draw *d, double unit, double pl[PLANES][4])
{
    double h = focal(d), ox = (double)d->width * 0.5, oy = (double)d->height * 0.5;
    double lo = (double)JBI_GEOM_GUARD_MIN, hi = guard_hi();
    double nz, fz;

    if (d->mode == JB_GEOMETRY_GTE) {
        nz = d->near_f * unit;
        fz = d->far_f * unit;
    } else {
        nz = (double)d->fnear;
        fz = (double)d->ffar;
    }
    memset(pl, 0, sizeof(double) * PLANES * 4);
    pl[0][2] = 1.0;
    pl[0][3] = -nz;
    pl[1][2] = -1.0;
    pl[1][3] = fz;
    pl[2][0] = h;
    pl[2][2] = ox - lo;
    pl[3][0] = -h;
    pl[3][2] = hi - ox;
    pl[4][1] = h;
    pl[4][2] = oy - lo;
    pl[5][1] = -h;
    pl[5][2] = hi - oy;
}

static double side(const double pl[4], const double p[3])
{
    double s = pl[0] * p[0];

    s = s + pl[1] * p[1];
    s = s + pl[2] * p[2];
    return s + pl[3];
}

/* Whether a comes before b in a fixed order of the vertices (position,
   then the attributes). */
static int before(const cvert *a, const cvert *b)
{
    double ka[11], kb[11];
    int i;

    memcpy(ka, a->p, sizeof a->p);
    memcpy(ka + 3, a->c, sizeof a->c);
    memcpy(ka + 6, a->n, sizeof a->n);
    memcpy(ka + 9, a->uv, sizeof a->uv);
    memcpy(kb, b->p, sizeof b->p);
    memcpy(kb + 3, b->c, sizeof b->c);
    memcpy(kb + 6, b->n, sizeof b->n);
    memcpy(kb + 9, b->uv, sizeof b->uv);
    for (i = 0; i < 11; i++)
        if (ka[i] != kb[i])
            return ka[i] < kb[i];
    return 1;
}

/*
 * The point where the edge a b (fa and fb its sides of plane k, of
 * opposite signs, neither 0) meets plane k, into o. From the edge's ends in
 * one order whichever way the face goes round, so that two faces sharing
 * the edge get the same point, bit for bit.
 *
 * The position is the plane's intersection in view space. The attributes
 * (colour, normal, u, v) at the near and far planes are interpolated in
 * view space too (the vertex there is a real point of the surface, as one
 * of the model's own would be); at the guard band's planes, which stand
 * for cutting in screen space, they are interpolated by the fraction of
 * the way along the edge on the screen, as the console's affine
 * interpolation and the frame's splitter would have them, so the guard
 * band does not change what the face shows. (The near plane is first:
 * both ends are in front of the camera by then.)
 */
static void cut_point(const jbi_geom_draw *d, double pl[PLANES][4], int k, const cvert *a,
                      double fa, const cvert *b, double fb, cvert *o)
{
    const cvert *e0 = before(a, b) ? a : b, *e1 = e0 == a ? b : a;
    double f0 = e0 == a ? fa : fb, f1 = e0 == a ? fb : fa;
    double t = f0 / (f0 - f1), s = t;
    int c;

    for (c = 0; c < 3; c++)
        o->p[c] = e0->p[c] + (e1->p[c] - e0->p[c]) * t;
    /* A point between two on one plane is on it. */
    for (c = 0; c < 2; c++)
        o->on[c] = e0->on[c] == e1->on[c] ? e0->on[c] : -1;
    if (k < 2) {
        o->p[2] = -pl[k][3] / pl[k][2]; /* on the plane exactly */
    } else {
        int axis = k < 4 ? 0 : 1;
        double h = focal(d), half = axis == 0 ? d->width * 0.5 : d->height * 0.5;
        double target = k == 2 || k == 4 ? (double)JBI_GEOM_GUARD_MIN : guard_hi();
        double s0 = half + h * e0->p[axis] / e0->p[2], s1 = half + h * e1->p[axis] / e1->p[2];

        /* The constrained coordinate from the plane itself, not from the
           interpolation, which cancels catastrophically between ends far
           apart (a line from x -1e20 to 1e20 would land at 0). */
        o->p[axis] = (target - half) * o->p[2] / h;
        o->on[axis] = k;
        s = (target - s0) / (s1 - s0);
        s = s < 0.0 ? 0.0 : s > 1.0 ? 1.0 : s == s ? s : t;
    }
    for (c = 0; c < 3; c++) {
        o->c[c] = e0->c[c] + (e1->c[c] - e0->c[c]) * s;
        o->n[c] = e0->n[c] + (e1->n[c] - e0->n[c]) * s;
        o->pc[c] = e0->pc[c] + (e1->pc[c] - e0->pc[c]) * t;
        o->pn[c] = e0->pn[c] + (e1->pn[c] - e0->pn[c]) * t;
    }
    for (c = 0; c < 2; c++) {
        o->uv[c] = e0->uv[c] + (e1->uv[c] - e0->uv[c]) * s;
        o->puv[c] = e0->puv[c] + (e1->puv[c] - e0->puv[c]) * t;
    }
}

/* Sutherland-Hodgman against each plane; returns the vertices left (in
   v, which holds JBI_GEOM_POLY_MAX), and sets *cut if any plane cut, and
   *gone to the first plane that left fewer than 3 (untouched if none). A
   vertex on a plane is kept once: an edge from it gets no second point. */
static int clip(const jbi_geom_draw *d, cvert *v, int n, double pl[PLANES][4], int *cut,
                int *gone)
{
    cvert tmp[JBI_GEOM_POLY_MAX];
    int k, i, m;

    for (k = 0; k < PLANES && n > 0; k++) {
        m = 0;
        for (i = 0; i < n; i++) {
            const cvert *a = &v[i], *b = &v[(i + 1) % n];
            double fa = side(pl[k], a->p), fb = side(pl[k], b->p);

            /* A triangle gains at most one vertex a plane, so 3 + 6 fit;
               the bound only guards against what cannot happen. */
            /* A face's own vertex keeps its projection even on a guard
               plane (on is set only at a cut): an exact neighbour sharing
               it puts it where the GTE does, and the shared edge must
               be the same on both sides. */
            if (fa >= 0.0 && m < JBI_GEOM_POLY_MAX)
                tmp[m++] = *a;
            else if (fa < 0.0)
                *cut = 1;
            if (((fa > 0.0 && fb < 0.0) || (fa < 0.0 && fb > 0.0)) && m < JBI_GEOM_POLY_MAX) {
                cut_point(d, pl, k, a, fa, b, fb, &tmp[m++]);
                *cut = 1;
            }
        }
        memcpy(v, tmp, sizeof(cvert) * (size_t)m);
        if (m < 3 && n >= 3)
            *gone = k;
        n = m;
    }
    return n;
}

/* Bits for the draw's notes (jbi_geom_draw.notes), where it has them. */
static void note(const jbi_geom_draw *d, unsigned bits)
{
    if (d->notes != NULL)
        *d->notes |= bits;
}

/* The note for what plane k (planes(): near, far, then the guard band's,
   or sub_view's frame planes) leaves out. */
static unsigned plane_note(int k)
{
    return k == 0 ? JBI_GEOM_NOTE_NEAR : k == 1 ? JBI_GEOM_NOTE_FAR : JBI_GEOM_NOTE_OUTSIDE;
}

/* The first plane p is outside of, or -1 when inside every one. */
static int outside_plane(double pl[PLANES][4], const double p[3])
{
    int k;

    for (k = 0; k < PLANES; k++)
        if (!(side(pl[k], p) >= 0.0))
            return k;
    return -1;
}

/* ------------------------------------------------------------------------ */
/* Projection */

/*
 * A vertex at x, y, z (GTE units x 4096) the way RTPS projects it: IR1
 * and IR2 the sums >> 12 saturated to -32768..32767 as the GTE saturates
 * them (lm off), SZ the depth sum >> 12, the GTE's divide, SX = (IR1 q +
 * OFX) >> 16 (the guard band keeps it within range, but for the rounding
 * of a vertex very near the camera, which is saturated as SX is).
 */
static void project_gte(const jbi_geom_draw *d, double x, double y, double z,
                        jbi_geom_vertex *v)
{
    s64 sz = clamp64(floor_d(z / 4096.0), d->r.h / 2 + 1, d->far_z);
    s64 ix = floor_d(x / 4096.0), iy = floor_d(y / 4096.0);
    int overflow, saturated = ix < -32768 || ix > 32767 || iy < -32768 || iy > 32767;
    s64 q = jbi_gte_divide((uint32_t)d->r.h, (uint32_t)sz, &overflow);
    s64 X, Y, ownx, owny;
    /* The same expressions, in the same order, as the GTE's own record of
       a projection for precise vertices (src/geom/gte.c, record_precise),
       so a face drawn here and the same vertices projected by console code
       get the same sub-pixel positions. */
    double k = (double)d->r.h * 4096.0 * 256.0 / (z * 4096.0);
    double bx = (double)d->r.ofx / 256.0 + x * k, by = (double)d->r.ofy / 256.0 + y * k;

    ix = clamp64(ix, -32768, 32767);
    iy = clamp64(iy, -32768, 32767);
    X = ix * q + d->r.ofx;
    Y = iy * q + d->r.ofy;
    if (X >> 16 < -1024 || X >> 16 > 1023 || Y >> 16 < -1024 || Y >> 16 > 1023) {
        X = clamp64(X, (s64)-1024 * 65536, (s64)1024 * 65536 - 1);
        Y = clamp64(Y, (s64)-1024 * 65536, (s64)1024 * 65536 - 1);
        bx = (double)clamp64(round_up(bx), -1024 * 256, 1024 * 256 - 1);
        by = (double)clamp64(round_up(by), -1024 * 256, 1024 * 256 - 1);
    }
    ownx = X >> 8;
    owny = Y >> 8;
    v->x = (int)(X >> 16);
    v->y = (int)(Y >> 16);
    v->z = (int32_t)sz;
    /* The exact sums' projection, unless it strays a pixel from the GTE's
       or the GTE saturated IR (as its record does then: the hardware's
       position). */
    v->sx = (int32_t)ownx;
    v->sy = (int32_t)owny;
    v->zf = (double)sz;
    if (!saturated && q < 0x1ffff && bx >= (double)(ownx - 256) && bx <= (double)(ownx + 256) &&
        by >= (double)(owny - 256) && by <= (double)(owny + 256)) {
        v->sx = (int32_t)round_up(bx);
        v->sy = (int32_t)round_up(by);
    }
    /* The sub-pixel position is the GTE's record's, also its fraction
       past 1023 where the whole-pixel position is 1023 (the splitter takes
       a position up to its slack past the range: split.h), so an exact
       face draws the sub-pixel coverage console code draws there. */
}

/* The float path's projection of x, y, z (GTE units, inside the planes). */
static void project_float(const jbi_geom_draw *d, double x, double y, double z,
                          jbi_geom_vertex *v)
{
    double k = (double)d->fh / z;
    s64 sx = round_d(((double)d->fofx + x * k) * 256.0);
    s64 sy = round_d(((double)d->fofy + y * k) * 256.0);
    s64 iz = round_d(z);

    sx = clamp64(sx, -1024 * 256, 1023 * 256); /* as project_gte's */
    sy = clamp64(sy, -1024 * 256, 1023 * 256);
    v->sx = (int32_t)sx;
    v->sy = (int32_t)sy;
    v->x = (int)(sx >> 8);
    v->y = (int)(sy >> 8);
    v->z = (int32_t)clamp64(iz, 1, 0x7fffffff);
    v->zf = z;
}

/* The depth cue IR0 for a depth sz, as RTPS makes it. */
static int32_t gte_ir0(const jbi_geom_draw *d, s64 sz)
{
    int overflow;
    s64 q = jbi_gte_divide((uint32_t)d->r.h, (uint32_t)sz, &overflow);

    return (int32_t)clamp64(((s64)d->r.dqa * q + d->r.dqb) >> 12, 0, 4096);
}

/* The float path's fog amount, 0..1, at depth z (GTE units, > 0). */
static double fog_amount(const jbi_geom_draw *d, double z)
{
    double zn = d->fog_near, zf = d->fog_far;
    double f = zf * (z - zn) / (z * (zf - zn));

    return f < 0.0 ? 0.0 : f > 1.0 ? 1.0 : f == f ? f : 1.0;
}

/* Each channel rounded to the nearest byte, halves up, held to 0..255
   (NaN is 0). */
static uint32_t pack(const double c[3])
{
    uint32_t out = 0;
    int i;

    for (i = 0; i < 3; i++)
        out |= (c[i] >= 255.0 ? 255u : c[i] > 0.0 ? (uint32_t)(int)(c[i] + 0.5) : 0u) << (8 * i);
    return out;
}

static void unpack(uint32_t c, double out[3])
{
    out[0] = (double)(c & 0xffu);
    out[1] = (double)((c >> 8) & 0xffu);
    out[2] = (double)((c >> 16) & 0xffu);
}

/* OTZ (12 k x average depth / 4096: jbi_geom_begin) mapped linearly onto
   the buckets between the near and far planes' OTZ. Monotonic, so a
   deeper average never sorts nearer, whatever the vertex count. */
static int bucket_otz(const jbi_geom_draw *d, s64 otz, int32_t *otz_out)
{
    s64 range = (s64)d->otz_far - d->otz_near + 1, b;

    /* The GTE path's depth bias: added to OTZ on its scale, rounded, as
       console code would add an offset to OTZ. (The float path's is in
       its depths already: order_depth.) */
    if (d->bias != 0.0 && d->mode == JB_GEOMETRY_GTE)
        otz = otz + round_d(d->bias * (double)(3 * d->r.zsf3) / 4096.0);
    otz = clamp64(otz, -0x40000000, 0x40000000);
    if (otz_out != NULL)
        *otz_out = (int32_t)otz; /* for debug draw IDs (jb_debug_draw.otz) */
    b = (otz - d->otz_near) * d->ot_size;

    if (b <= 0)
        return 0;
    return (int)clamp64(b / range, 0, d->ot_size - 1);
}

/* The OTZ of n depths summing to sum, as AVSZ3 and AVSZ4 make it:
   floor(sum x ZSF3 x 3 / n / 4096), also for a negative sum (the float
   path's biased depths). */
static s64 otz_of(const jbi_geom_draw *d, s64 sum, int n)
{
    s64 p, q, r;

    /* AVSZ3's and AVSZ4's own arithmetic (ZSF3 = 4 k, ZSF4 = 3 k). */
    if (n == 3)
        return (sum * d->r.zsf3) >> 12;
    if (n == 4)
        return (sum * d->r.zsf4) >> 12;
    p = sum * 3 * d->r.zsf3;
    q = (s64)n * 4096;
    r = p / q;
    return r * q > p ? r - 1 : r;
}

/* The depth a vertex is ordered by, in both paths: its integer depth in
   GTE units, rounded down (the GTE path's SZ; the float path's unrounded
   depth rounded down the same way), so that the two paths' keys mean the
   same and an in-frame switch keeps the order. The float path adds the
   draw's depth bias (GTE units) to the depth before rounding it down, so
   that a bias of any size orders the draw as the same draw that much
   nearer or farther would be (a bias rounded on its own would be lost
   below a step of OTZ). */
static s64 order_depth(const jbi_geom_draw *d, const jbi_geom_vertex *v)
{
    if (d->mode == JB_GEOMETRY_GTE)
        return v->z;
    /* Negative where a bias brings it nearer than the eye: kept, so the
       average is the biased depths' (otz_of rounds it down, bucket_otz()
       limits the result). */
    return clamp64(floor_d(v->zf + d->bias), -0x40000000, 0x40000000);
}

/* ------------------------------------------------------------------------ */
/* The GTE's commands on the private GTE */

static void put_v(jbi_gte *g, int n, int x, int y, int z)
{
    jbi_gte_write_data(g, JBI_GTE_VXY0 + 2 * n, JB_GTE_PAIR(x, y));
    jbi_gte_write_data(g, JBI_GTE_VZ0 + 2 * n, (uint32_t)z);
}

static uint32_t gte_lit(jbi_gte *g, const jb_gte_vec *nrm, uint32_t color, int fog, int32_t ir0)
{
    jbi_gte_write_data(g, JBI_GTE_RGBC, color);
    put_v(g, 0, nrm->x, nrm->y, nrm->z);
    if (fog) {
        jbi_gte_write_data(g, JBI_GTE_IR0, (uint32_t)ir0);
        jbi_gte_command(g, JBI_GTE_CMD_NCDS);
    } else {
        jbi_gte_command(g, JBI_GTE_CMD_NCCS);
    }
    return jbi_gte_read_data(g, JBI_GTE_RGB2) & 0xffffffu;
}

static uint32_t gte_fogged(jbi_gte *g, uint32_t color, int32_t ir0)
{
    jbi_gte_write_data(g, JBI_GTE_RGBC, color);
    jbi_gte_write_data(g, JBI_GTE_IR0, (uint32_t)ir0);
    jbi_gte_command(g, JBI_GTE_CMD_DPCS);
    return jbi_gte_read_data(g, JBI_GTE_RGB2) & 0xffffffu;
}

/* ------------------------------------------------------------------------ */
/* Faces */

/* What a face's vertex brings, in the Z order: a mesh's own vertex, or a
   piece's (subdivision). */
typedef jbi_geom_pvert fvert;

/* The face's flat normal, 4.12, from its model positions (cyclic). */
static jb_gte_vec flat_normal(const jb_mesh *m, const jb_mesh_face *f)
{
    const jb_gte_vec *p = m->positions;
    s64 a[3], b[3], c[3];
    double len;
    jb_gte_vec out = {0, 0, 0};
    int i0 = f->v[0], i1 = f->v[1], i2 = f->v[2], i3 = f->vertices == 4 ? f->v[3] : f->v[0];
    int ea = f->vertices == 4 ? i2 : i1, sa = i0, eb = f->vertices == 4 ? i3 : i2;
    int sb = f->vertices == 4 ? i1 : i0;

    /* The edges (a quad's diagonals) and their cross product in integers,
       exactly (differences of int16 within 17 bits, products within 34,
       their differences within 35): a valid face's direction however
       thin, which a float product would round away. */
    a[0] = (s64)p[ea].x - p[sa].x;
    a[1] = (s64)p[ea].y - p[sa].y;
    a[2] = (s64)p[ea].z - p[sa].z;
    b[0] = (s64)p[eb].x - p[sb].x;
    b[1] = (s64)p[eb].y - p[sb].y;
    b[2] = (s64)p[eb].z - p[sb].z;
    c[0] = a[1] * b[2] - a[2] * b[1];
    c[1] = a[2] * b[0] - a[0] * b[2];
    c[2] = a[0] * b[1] - a[1] * b[0];
    len = (double)c[0] * (double)c[0] + (double)c[1] * (double)c[1];
    len = jbi_sqrt(len + (double)c[2] * (double)c[2]);
    if (len > 0.0) {
        out.x = (int16_t)round_d((double)c[0] / len * 4096.0);
        out.y = (int16_t)round_d((double)c[1] / len * 4096.0);
        out.z = (int16_t)round_d((double)c[2] / len * 4096.0);
    }
    return out;
}

/* colour x tint / 128 a channel, saturated (tint 0: colour; JB_TINT_BLACK,
   whose channels are 0: black). */
static uint32_t tinted(uint32_t color, uint32_t tint)
{
    uint32_t out = 0;
    int c;

    if (tint == 0)
        return color;
    for (c = 0; c < 3; c++) {
        uint32_t v = ((color >> (8 * c)) & 0xffu) * ((tint >> (8 * c)) & 0xffu) / 128u;

        out |= (v > 255u ? 255u : v) << (8 * c);
    }
    return out;
}

/* Zero selects neutral modulation, JB_TINT_BLACK has zero RGB. */
static inline uint32_t base_color(const jb_material *mat)
{
    return mat->color == 0 ? 0x808080u : mat->color & 0xffffffu;
}

/* Gathers the face's vertices in the Z order; returns their count. With
   placed not 0 without their positions (gv, fp), which are placed. */
static JBI_ALWAYS_INLINE int gather_any(const jbi_geom_draw *d, const jb_mesh *m,
                                        const jb_mesh_face *f, const jb_material *mat, fvert *v,
                                        const int placed)
{
    static const int zorder[4] = {0, 1, 3, 2};
    int n = f->vertices == 4 ? 4 : 3, k, normal_done = 0; /* checked: 3 or 4 */
    uint32_t base = base_color(mat);
    jb_gte_vec flat = {0, 0, 0};

    for (k = 0; k < n; k++) {
        int i = f->v[n == 4 ? zorder[k] : k];
        fvert *o = &v[k];

        if (!placed) {
            o->gv[0] = m->positions[i].x * (1 << d->shift);
            o->gv[1] = m->positions[i].y * (1 << d->shift);
            o->gv[2] = m->positions[i].z * (1 << d->shift);
            o->fp[0] = (float)m->positions[i].x;
            o->fp[1] = (float)m->positions[i].y;
            o->fp[2] = (float)m->positions[i].z;
        }
        if (m->normals != NULL) {
            o->normal = m->normals[i];
        } else {
            if (!normal_done && !mat->unlit) {
                flat = flat_normal(m, f);
                normal_done = 1;
            }
            o->normal = flat;
        }
        o->color = tinted(m->colors != NULL ? m->colors[i] : base, d->tint);
        o->u = m->uv != NULL ? m->uv[2 * i] : 0;
        o->v = m->uv != NULL ? m->uv[2 * i + 1] : 0;
    }
    return n;
}

static int gather(const jbi_geom_draw *d, const jb_mesh *m, const jb_mesh_face *f,
                  const jb_material *mat, fvert *v)
{
    return gather_any(d, m, f, mat, v, 0);
}

/* The Z-order index of each cyclic position. */
static int zpos(int n, int i)
{
    static const int cyc[4] = {0, 1, 3, 2};

    return n == 4 ? cyc[i & 3] : i;
}

/* The float path's light on a normal (4.12), saturating as NCCS does. */
static void light_float(const jbi_geom_draw *d, float nx, float ny, float nz, float out[3])
{
    float n[3], dots[JBI_LIGHTS];
    int c, k;

    n[0] = nx / 4096.0f;
    n[1] = ny / 4096.0f;
    n[2] = nz / 4096.0f;
    for (k = 0; k < JBI_LIGHTS; k++) {
        float t = d->lto[k][0] * n[0];

        t = t + d->lto[k][1] * n[1];
        t = t + d->lto[k][2] * n[2];
        dots[k] = t < 0.0f ? 0.0f : t > 7.9997f ? 7.9997f : t;
    }
    for (c = 0; c < 3; c++) {
        float l = d->amb[c];

        for (k = 0; k < JBI_LIGHTS; k++)
            l = l + d->lcol[k][c] * dots[k];
        out[c] = l < 0.0f ? 0.0f : l > 7.9997f ? 7.9997f : l;
    }
}

/* A vertex's colour on the float path: each channel times the light
   (light_float's, NULL unlit), unrounded and not yet saturated, so that
   fog at depth moves it as NCDS does and the byte is rounded once, at the
   end. */
static uint32_t color_float(const jbi_geom_draw *d, const double color[3], const float *light,
                            double depth)
{
    double c[3];
    int k;

    for (k = 0; k < 3; k++)
        c[k] = light != NULL ? (double)((float)color[k] * light[k]) : color[k];
    if (d->fog) {
        double f = fog_amount(d, depth);

        for (k = 0; k < 3; k++)
            c[k] = c[k] + ((double)d->fog_color[k] - c[k]) * f;
    }
    return pack(c);
}

/* One attribute set's colour at vertex v (projected already): lit and
   fogged on the GTE (rounded to bytes first, as RGBC takes them) or in
   float (fractional until the end, rounded once). */
static uint32_t shade(jbi_gte *g, const jbi_geom_draw *d, const double col[3],
                      const double nrm[3], double depth, const jbi_geom_vertex *v, int lit)
{
    float light[3];

    if (d->mode == JB_GEOMETRY_GTE) {
        uint32_t color = pack(col);
        jb_gte_vec n;

        n.x = (int16_t)clamp64(round_d(nrm[0]), -32768, 32767);
        n.y = (int16_t)clamp64(round_d(nrm[1]), -32768, 32767);
        n.z = (int16_t)clamp64(round_d(nrm[2]), -32768, 32767);
        if (lit)
            return gte_lit(g, &n, color, d->fog, d->fog ? gte_ir0(d, v->z) : 0);
        if (d->fog)
            return gte_fogged(g, color, gte_ir0(d, v->z));
        return color;
    }
    if (lit)
        light_float(d, (float)nrm[0], (float)nrm[1], (float)nrm[2], light);
    return color_float(d, col, lit ? light : NULL, depth);
}

/*
 * A projected vertex that lies on guard plane k (2..5) put on it on the
 * screen exactly: whole pixel and sub-pixel position alike at the plane's
 * coordinate, -1024 or 1023. Projected, it can land a fraction short (the
 * GTE path truncates 1022.99 to 1022), and a pixel short there the cut
 * face would stop a pixel short of the frame's right or bottom edge in a
 * frame 1024 wide or high. Clipped geometry only: the plane is the
 * pipeline's, not the console's.
 */
static void on_plane(jbi_geom_vertex *v, int k)
{
    int c = k == 2 || k == 4 ? JBI_GEOM_GUARD_MIN : JBI_GEOM_GUARD_MAX;

    if (k == 2 || k == 3) {
        v->x = c;
        v->sx = c * 256;
    } else if (k == 4 || k == 5) {
        v->y = c;
        v->sy = c * 256;
    }
}

/* A polygon's vertices, lit, projected and fogged, into out: both
   attribute sets (cvert), the perspective-correct one shaded again only
   where it differs. */
static void finish(jbi_gte *g, const jbi_geom_draw *d, cvert *cv, int n, int lit,
                   jbi_geom_poly *out)
{
    s64 sum = 0;
    int i;

    out->n = n;
    for (i = 0; i < n; i++) {
        jbi_geom_vertex *v = &out->v[i];
        const cvert *q = &cv[i];

        if (d->mode == JB_GEOMETRY_GTE)
            project_gte(d, q->p[0], q->p[1], q->p[2], v);
        else
            project_float(d, q->p[0], q->p[1], q->p[2], v);
        on_plane(v, q->on[0]);
        on_plane(v, q->on[1]);
        v->color = shade(g, d, q->c, q->n, q->p[2], v, lit);
        if (memcmp(q->c, q->pc, sizeof q->c) == 0 && memcmp(q->n, q->pn, sizeof q->n) == 0)
            v->pcolor = v->color;
        else
            v->pcolor = shade(g, d, q->pc, q->pn, q->p[2], v, lit);
        v->u = (int)clamp64(round_d(q->uv[0]), 0, 255);
        v->v = (int)clamp64(round_d(q->uv[1]), 0, 255);
        v->pu = (int)clamp64(round_d(q->puv[0]), 0, 255);
        v->pv = (int)clamp64(round_d(q->puv[1]), 0, 255);
        sum += order_depth(d, v);
    }
    out->bucket = bucket_otz(d, otz_of(d, sum, n), &out->otz);
}

/* The triple product of three points: the sign NCLIP gives in front of
   the camera (front faces negative), and right behind it too. */
static double triple(const double a[3], const double b[3], const double c[3])
{
    double x = b[1] * c[2] - b[2] * c[1];
    double y = b[2] * c[0] - b[0] * c[2];
    double z = b[0] * c[1] - b[1] * c[0];

    return a[0] * x + a[1] * y + a[2] * z;
}

static void to_cvert(cvert *o, const double p[3], const fvert *f)
{
    memcpy(o->p, p, sizeof o->p);
    unpack(f->color, o->c);
    o->n[0] = (double)f->normal.x;
    o->n[1] = (double)f->normal.y;
    o->n[2] = (double)f->normal.z;
    o->uv[0] = (double)f->u;
    o->uv[1] = (double)f->v;
    memcpy(o->pc, o->c, sizeof o->pc);
    memcpy(o->pn, o->n, sizeof o->pn);
    memcpy(o->puv, o->uv, sizeof o->puv);
    o->on[0] = o->on[1] = -1;
}

/* A piece's (subdivision): its face's bucket, which every piece of the
   face is sorted by. */
typedef struct inherit {
    int bucket;
    int32_t otz;
} inherit;

/*
 * The clipped path for both: the face as its console triangles (a quad's
 * two, cyclic 0 1 3 and 1 2 3, so its diagonal stays where the GPU puts
 * it), each culled by its own triple product, clipped and finished into
 * out (a piece's in its face's bucket, in). p are the vertices' view
 * positions in the Z order. Returns the polygons made (0..2).
 */
static int clipped(jbi_gte *g, const jbi_geom_draw *d, const jb_material *mat, const fvert *fv,
                   double p[4][3], int n, double unit, const inherit *in, jbi_geom_poly out[2])
{
    static const int tris[2][3] = {{0, 1, 2}, {1, 3, 2}}; /* Z order */
    double pl[PLANES][4];
    int t, count = 0;

    planes(d, unit, pl);
    for (t = 0; t < (n == 4 ? 2 : 1); t++) {
        cvert cv[JBI_GEOM_POLY_MAX];
        int i, m, cut = 0, gone = PLANES;

        if (!mat->double_sided && !(triple(p[tris[t][0]], p[tris[t][1]], p[tris[t][2]]) < 0.0)) {
            note(d, JBI_GEOM_NOTE_BACK);
            continue;
        }
        for (i = 0; i < 3; i++)
            to_cvert(&cv[i], p[tris[t][i]], &fv[tris[t][i]]);
        m = clip(d, cv, 3, pl, &cut, &gone);
        if (m < 3) {
            note(d, plane_note(gone));
            continue;
        }
        out[count].material = mat;
        out[count].exact = 0;
        out[count].passes = 0;
        finish(g, d, cv, m, !mat->unlit, &out[count]);
        if (in != NULL) {
            out[count].bucket = in->bucket;
            out[count].otz = in->otz;
        }
        count++;
    }
    return count;
}

static JBI_ALWAYS_INLINE int precise_too_far(s64 dx, s64 dy)
{
    const s64 slack = JBI_GEOM_SUBPIXEL + JBI_GEOM_SUBPIXEL / 8;

    return dx > slack || dx < -slack || dy > slack || dy < -slack;
}

/* A vertex where the precise scaled pass draws it, in 1/JBI_GEOM_SUBPIXEL
   pixels: its sub-pixel position, unless that is more than 1 1/8 pixels
   from its whole-pixel one in either coordinate, where the decoder ignores
   it and draws the whole-pixel one (src/core/gp0.c, PRECISE_SLACK). */
static void precise_at(const jbi_geom_vertex *v, s64 *x, s64 *y)
{
    const s64 one = JBI_GEOM_SUBPIXEL;
    s64 dx = (s64)v->sx - (s64)v->x * one, dy = (s64)v->sy - (s64)v->y * one;

    if (precise_too_far(dx, dy))
        *x = (s64)v->x * one, *y = (s64)v->y * one;
    else
        *x = v->sx, *y = v->sy;
}

/* The same rule on the positions the precise scaled pass draws a polygon
   at (precise_at): whether it faces away there. */
static int faces_away_precise(const jbi_geom_vertex *v, int n)
{
    s64 x[4] = {0, 0, 0, 0}, y[4] = {0, 0, 0, 0}, w; /* n is 3 or 4 */
    int k;

    for (k = 0; k < n; k++)
        precise_at(&v[k], &x[k], &y[k]);
    w = (x[1] - x[0]) * (y[n == 4 ? 3 : 2] - y[0]) - (x[n == 4 ? 3 : 2] - x[0]) * (y[1] - y[0]);
    if (w == 0 && n == 4)
        w = (x[2] - x[1]) * (y[3] - y[1]) - (x[3] - x[1]) * (y[2] - y[1]);
    return w >= 0;
}

/*
 * The outputs a whole face (its vertices round it, positioned) is drawn
 * by, as jbi_geom_poly.passes, or -1 for none: both (0) for a double-sided
 * face; else the 1x pass (and the scaled one without precise vertices)
 * unless away_1x (its whole-pixel corners face away), and the precise
 * scaled pass unless its sub-pixel corners face away. The two can differ
 * for a face seen almost edge on, and each output must judge by what it
 * rasterises, or it drops a face whose front it shows (a gap) or draws one
 * whose back it shows.
 */
static int facing(const jbi_geom_vertex *v, int n, int away_1x, int double_sided)
{
    int p;

    if (double_sided)
        return 0;
    p = (away_1x ? 0 : JBI_GEOM_PASS_1X) | (faces_away_precise(v, n) ? 0 : JBI_GEOM_PASS_PRECISE);
    return p == 0 ? -1 : p == (JBI_GEOM_PASS_1X | JBI_GEOM_PASS_PRECISE) ? 0 : p;
}

static int faces_away(const jbi_geom_vertex *v, int n);

/*
 * An exact piece's outputs (subdivision), out[0] lit and positioned: each
 * of its GPU triangles judged as a face is (facing), by its own corners in
 * each output, as console code culling each piece would; not by its
 * face's, which a face seen almost edge on can have turned away while
 * pieces of it face the eye (and dropping those opened gaps along a
 * subdivided ridge). A quad stays the console's quad in each output that
 * draws both its triangles; in one that draws only one of them (where
 * rounding has turned the other over: a sliver), that triangle alone,
 * cyclic 0 1 3 or 1 2 3, given with the quad. Returns the polygons
 * (0..2).
 */
static int piece_passes(jbi_geom_poly out[2], int double_sided);

/* Whether piece_passes would leave all of an exact piece out, from its
   positions alone (before it is lit). */
static int piece_culled(const jbi_geom_poly *p, int double_sided)
{
    jbi_geom_vertex tri[3];

    if (double_sided)
        return 0;
    if (p->n == 3)
        return facing(p->v, 3, faces_away(p->v, 3), 0) < 0;
    tri[0] = p->v[0], tri[1] = p->v[1], tri[2] = p->v[3]; /* cyclic 0 1 3 */
    if (facing(tri, 3, faces_away(tri, 3), 0) >= 0)
        return 0;
    tri[0] = p->v[1], tri[1] = p->v[2], tri[2] = p->v[3]; /* cyclic 1 2 3 */
    return facing(tri, 3, faces_away(tri, 3), 0) < 0;
}

static int piece_passes(jbi_geom_poly out[2], int double_sided)
{
    jbi_geom_poly q = out[0];
    jbi_geom_vertex tri[2][3];
    int mask[2], both, t, count = 0;

    if (double_sided) {
        out[0].passes = 0;
        return 1;
    }
    if (q.n == 3) {
        out[0].passes = facing(q.v, 3, faces_away(q.v, 3), 0);
        return out[0].passes >= 0;
    }
    tri[0][0] = q.v[0], tri[0][1] = q.v[1], tri[0][2] = q.v[3];
    tri[1][0] = q.v[1], tri[1][1] = q.v[2], tri[1][2] = q.v[3];
    /* As masks of the outputs (JBI_GEOM_PASS_*): the quad in every output
       that takes both triangles, each triangle alone only in one that
       takes it and not the other (so an output never gets a quad's
       triangles for the quad: their shading can differ, a triangle of
       three equal colours flat where the quad is Gouraud). At most two
       polygons: two outputs share none, or the quad has one. */
    for (t = 0; t < 2; t++) {
        int p = facing(tri[t], 3, faces_away(tri[t], 3), 0);

        mask[t] = p < 0 ? 0 : p == 0 ? 3 : p;
    }
    both = mask[0] & mask[1];
    if (both != 0) {
        out[count] = q;
        out[count].passes = both == 3 ? 0 : both;
        count++;
    }
    for (t = 0; t < 2; t++)
        if ((mask[t] & ~both) != 0) {
            out[count] = q;
            out[count].n = 3;
            memcpy(out[count].v, tri[t], sizeof tri[t]);
            out[count].passes = (mask[t] & ~both) == 3 ? 0 : mask[t] & ~both;
            count++;
        }
    return count;
}

/* piece_passes, noting a piece left out whole as facing away. */
static int piece_count(const jbi_geom_draw *d, jbi_geom_poly out[2], int double_sided)
{
    int count = piece_passes(out, double_sided);

    if (count == 0)
        note(d, JBI_GEOM_NOTE_BACK);
    return count;
}

/* A polygon's vertex as the GTE's packed SXY. */
static uint32_t packed_sxy(const jbi_geom_vertex *v)
{
    return (uint32_t)(uint16_t)v->x | (uint32_t)(uint16_t)v->y << 16;
}

/* Whether a polygon (its vertices round the face, at whole pixels) faces
   away as the GTE path judges it: NCLIP of the GPU's first triangle
   (v[0] v[1] v[3] of a quad) not below 0, or for a quad whose first
   triangle has no area, of its second (v[1] v[2] v[3]). */
static int faces_away(const jbi_geom_vertex *v, int n)
{
    int32_t mac0 = jb_gte_nclip(packed_sxy(&v[0]), packed_sxy(&v[1]), packed_sxy(&v[n == 4 ? 3 : 2]), NULL);

    if (mac0 == 0 && n == 4)
        mac0 = jb_gte_nclip(packed_sxy(&v[1]), packed_sxy(&v[2]), packed_sxy(&v[3]), NULL);
    return mac0 >= 0;
}

/* Model to GTE units in float, for the float path and for points; 0 when
   a coordinate is not finite (a model matrix too large for the point). */
static int float_view(const jbi_geom_draw *d, float x, float y, float z, double out[3])
{
    int r;

    for (r = 0; r < 3; r++) {
        float s = d->g[r][0] * x;

        s = s + d->g[r][1] * y;
        s = s + d->g[r][2] * z;
        s = s + d->g[r][3];
        out[r] = (double)s;
        if (!finite_d(out[r]))
            return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Placing a vertex */

static void place_set_up(jbi_geom_draw *d)
{
    int gte = d->mode == JB_GEOMETRY_GTE, r;
    double pl[PLANES][4];

    planes(d, gte ? 4096.0 : 1.0, pl);
    d->place_near = -pl[0][3];
    d->place_far = pl[1][3];
    d->place_h = pl[2][0];
    for (r = 0; r < 4; r++)
        d->guard[r] = pl[2 + r][2];
    for (r = 0; r < 3; r++)
        d->tr12[r] = (s64)d->r.tr[r] * 4096;
    d->h20 = (double)d->r.h * 4096.0 * 256.0;
    d->of8[0] = (double)d->r.ofx / 256.0;
    d->of8[1] = (double)d->r.ofy / 256.0;
}

/* Whether p is inside every plane of place_set_up, by side()'s sums. */
static JBI_ALWAYS_INLINE int place_inside(const jbi_geom_draw *d, const double p[3])
{
    double hx = d->place_h * p[0], hy = d->place_h * p[1], z = p[2];

    return z >= d->place_near && z <= d->place_far && hx + d->guard[0] * z >= 0.0 &&
           -hx + d->guard[1] * z >= 0.0 && hy + d->guard[2] * z >= 0.0 &&
           -hy + d->guard[3] * z >= 0.0;
}

/* round_up for |x| below 2^30. */
static JBI_ALWAYS_INLINE int32_t round_up32(double x)
{
    int32_t i = (int32_t)(x + 0.5);

    return (double)i > x + 0.5 ? i - 1 : i;
}

/*
 * RTPS of the vertex gv (its model position x 2^shift) with d's registers,
 * where nothing saturates: IR1 and IR2 the sums >> 12, SZ, the GTE's
 * divide, SX and SY, and with fog IR0. The sums (which the set-up keeps
 * from overflowing 44 bits) are exact in p, and the planes are tested on
 * them as the clipped path tests them, not on the truncated SZ, so a face
 * just beyond the far plane is not drawn, and two faces sharing an edge
 * that crosses a plane are both cut there (never one cut and its neighbour
 * exact: a T-junction). Inside them SZ is within H / 2 + 1..32767, so
 * neither it nor the divide can saturate; what else can (IR1, IR2, SX, SY,
 * and the depth cue's MAC0) is tested, and the vertex then not exact. The
 * sub-pixel position is project_gte's.
 */
static JBI_ALWAYS_INLINE void place_gte(const jbi_geom_draw *d, int gx, int gy, int gz,
                                        jbi_geom_placed *t)
{
    const int16_t(*m)[3] = d->r.rt.m;
    s64 x = d->tr12[0] + (s64)m[0][0] * gx + (s64)m[0][1] * gy + (s64)m[0][2] * gz;
    s64 y = d->tr12[1] + (s64)m[1][0] * gx + (s64)m[1][1] * gy + (s64)m[1][2] * gz;
    s64 z = d->tr12[2] + (s64)m[2][0] * gx + (s64)m[2][1] * gy + (s64)m[2][2] * gz;
    s64 ix = x >> 12, iy = y >> 12, sz = z >> 12, q, X, Y;
    int32_t sx, sy;
    double k, bx, by;

    t->p[0] = (double)x;
    t->p[1] = (double)y;
    t->p[2] = (double)z;
    t->finite = 1;
    t->exact = 0;
    if (!place_inside(d, t->p) || ix < -32768 || ix > 32767 || iy < -32768 || iy > 32767)
        return;
    q = jbi_gte_quotient((uint32_t)d->r.h, (uint32_t)sz);
    X = ix * q + d->r.ofx;
    Y = iy * q + d->r.ofy;
    if (X >> 16 < -1024 || X >> 16 > 1023 || Y >> 16 < -1024 || Y >> 16 > 1023)
        return;
    t->ir0 = 0;
    if (d->fog) {
        s64 dq = (s64)d->r.dqa * q + d->r.dqb;

        if (dq > 0x7fffffff || dq < -(s64)0x7fffffff - 1)
            return;
        t->ir0 = (int32_t)clamp64(dq >> 12, 0, 4096);
    }
    t->exact = 1;
    t->z = (int32_t)sz;
    t->zf = (double)sz;
    sx = (int32_t)(X >> 8);
    sy = (int32_t)(Y >> 8);
    k = d->h20 / (t->p[2] * 4096.0);
    bx = d->of8[0] + t->p[0] * k;
    by = d->of8[1] + t->p[1] * k;
    if (q < 0x1ffff && bx >= (double)(sx - 256) && bx <= (double)(sx + 256) &&
        by >= (double)(sy - 256) && by <= (double)(sy + 256)) {
        sx = round_up32(bx);
        sy = round_up32(by);
    }
    t->x = (int)(X >> 16);
    t->y = (int)(Y >> 16);
    t->sx = sx;
    t->sy = sy;
}

/* The float path's: exact inside every plane. */
static void place_float(const jbi_geom_draw *d, float x, float y, float z, jbi_geom_placed *t)
{
    jbi_geom_vertex v;

    t->exact = 0;
    t->ir0 = 0;
    t->finite = float_view(d, x, y, z, t->p);
    if (!t->finite || !place_inside(d, t->p))
        return;
    t->exact = 1;
    project_float(d, t->p[0], t->p[1], t->p[2], &v);
    t->x = v.x;
    t->y = v.y;
    t->sx = v.sx;
    t->sy = v.sy;
    t->z = v.z;
    t->zf = v.zf;
}

void jbi_geom_cache_clear(jbi_geom_cache *c)
{
    int i;

    for (i = 0; i < JBI_GEOM_CACHE; i++)
        c->index[i] = -1;
}

/* The mesh's vertex i placed, from the draw's cache or into it; into own
   without one, or where its place holds one of the face's vertices before
   it, t's first k. */
static JBI_ALWAYS_INLINE jbi_geom_placed *place_vertex(const jbi_geom_draw *d, const jb_mesh *m,
                                                         int i, jbi_geom_placed *const *t, int k,
                                                         jbi_geom_placed *own)
{
    const jb_gte_vec *p = &m->positions[i];

    if (d->cache != NULL) {
        int at = i % JBI_GEOM_CACHE, j;
        jbi_geom_placed *place = &d->cache->v[at];

        if (d->cache->index[at] == i)
            return place;
        for (j = 0; j < k && t[j] != place; j++)
            ;
        if (j == k) {
            d->cache->index[at] = i;
            own = place;
        }
    }
    own->color_key = 0;
    if (d->mode == JB_GEOMETRY_GTE)
        place_gte(d, p->x * (1 << d->shift), p->y * (1 << d->shift), p->z * (1 << d->shift), own);
    else
        place_float(d, (float)p->x, (float)p->y, (float)p->z, own);
    return own;
}

/* ------------------------------------------------------------------------ */
/* Exact faces */

/* The light on a normal, as NCCS and NCDS make it (IR1-3 after the colour
   matrix, which saturate to 0..0x7fff). */
static void light_gte(const jbi_geom_draw *d, const jb_gte_vec *n, int32_t out[3])
{
    int32_t l[3];
    int i;

    for (i = 0; i < 3; i++) {
        const int16_t *m = d->r.llm.m[i];
        int32_t v = ((int32_t)m[0] * n->x + (int32_t)m[1] * n->y + (int32_t)m[2] * n->z) >> 12;

        l[i] = v < 0 ? 0 : v > 0x7fff ? 0x7fff : v; /* |m| <= 4096: no overflow */
    }
    for (i = 0; i < 3; i++) {
        const int16_t *m = d->r.lcm.m[i];

        out[i] = (int32_t)clamp64(((s64)d->r.bk[i] * 4096 + (s64)m[0] * l[0] + (s64)m[1] * l[1] +
                                   (s64)m[2] * l[2]) >> 12,
                                  0, 0x7fff);
    }
}

/* A vertex's colour on the GTE path: NCCS's, NCDS's (fog) or DPCS's (fog,
   unlit). light is light_gte's, NULL unlit. */
static uint32_t color_gte(const jbi_geom_draw *d, uint32_t color, const int32_t *light,
                          int32_t ir0)
{
    uint32_t out = 0;
    int i;

    for (i = 0; i < 3; i++) {
        int32_t c = (int32_t)((color >> (8 * i)) & 0xffu);
        int32_t mac = light != NULL ? c * light[i] * 16 : c * 65536;

        if (d->fog) /* + (FC - it) x IR0; FC is at most 0xff0 */
            mac += (int32_t)clamp64((d->r.fc[i] * 4096 - mac) >> 12, -0x8000, 0x7fff) * ir0;
        mac >>= 16;
        out |= (uint32_t)(mac < 0 ? 0 : mac > 255 ? 255 : mac) << (8 * i);
    }
    return out;
}

typedef struct lighting {
    int32_t gte[3];
    float f[3];
} lighting;

static JBI_ALWAYS_INLINE void light_normal(const jbi_geom_draw *d, const jb_gte_vec *nrm,
                                           lighting *l)
{
    if (d->mode == JB_GEOMETRY_GTE)
        light_gte(d, nrm, l->gte);
    else
        light_float(d, (float)nrm->x, (float)nrm->y, (float)nrm->z, l->f);
}

static JBI_ALWAYS_INLINE uint32_t vertex_color(const jbi_geom_draw *d, uint32_t color,
                                               const lighting *l, const jbi_geom_placed *p)
{
    double c[3];

    if (l == NULL && !d->fog)
        return color;
    if (d->mode == JB_GEOMETRY_GTE)
        return color_gte(d, color, l != NULL ? l->gte : NULL, p->ir0);
    unpack(color, c);
    return color_float(d, c, l != NULL ? l->f : NULL, p->p[2]);
}

/* An exact mesh vertex with its own normal, or unlit. Its colour,
   normal, tint, lights and fog are fixed for the draw. The material
   can change the base colour (when the mesh has none) and lighting,
   so keep those with the result. Zero marks a newly placed vertex.
   Flat normals depend on the face and always take color_exact. */
static void color_cached(const jbi_geom_draw *d, const jb_material *mat, const jb_mesh *m,
                         const jb_mesh_face *f, jbi_geom_placed *const *t, int n,
                         jbi_geom_poly *out)
{
    uint32_t base = m->colors == NULL ? base_color(mat) : 0;
    uint32_t key = base | (mat->unlit ? 0x1000000u : 0x2000000u);
    int k;

    for (k = 0; k < n; k++) {
        int j = zpos(n, k), i = f->v[j];
        jbi_geom_vertex *v = &out->v[j];
        jbi_geom_placed *p = t[k];

        if (p->color_key != key) {
            uint32_t color = tinted(m->colors != NULL ? m->colors[i] : base, d->tint);
            lighting l;

            if (!mat->unlit)
                light_normal(d, &m->normals[i], &l);
            p->color = vertex_color(d, color, mat->unlit ? NULL : &l, p);
            p->color_key = key;
        }
        v->color = v->pcolor = p->color;
        v->u = v->pu = m->uv != NULL ? m->uv[2 * i] : 0;
        v->v = v->pv = m->uv != NULL ? m->uv[2 * i + 1] : 0;
    }
}

/* The remaining exact faces: fv in the Z order. Only work out the
   light again when the normal changes (a flat face has one). */
static void color_exact(const jbi_geom_draw *d, const jb_material *mat, const fvert *fv,
                        jbi_geom_placed *const *t, int n, jbi_geom_poly *out)
{
    lighting l = {0};
    int k;

    for (k = 0; k < n; k++) {
        jbi_geom_vertex *v = &out->v[zpos(n, k)];
        const jb_gte_vec *a = &fv[k].normal, *b = &fv[k > 0 ? k - 1 : 0].normal;

        if (!mat->unlit && (k == 0 || a->x != b->x || a->y != b->y || a->z != b->z))
            light_normal(d, a, &l);
        v->color = v->pcolor = vertex_color(d, fv[k].color, mat->unlit ? NULL : &l, t[k]);
        v->u = v->pu = fv[k].u;
        v->v = v->pv = fv[k].v;
    }
}

/* Test the placed corners directly in Z order. The whole-pixel position
   decides facing at 1x, precise_at's position in the precise pass. The
   off-screen test uses the original sub-pixel positions, even where
   precise_at falls back. All are within a pixel or two of -1024..1023,
   so differences fit in int, products in s64. */
enum { CORNER_WHOLE, CORNER_PRECISE, CORNER_RAW };

typedef struct corner {
    int x, y;
} corner;

static JBI_ALWAYS_INLINE corner placed_corner(const jbi_geom_placed *a, int kind)
{
    const int one = JBI_GEOM_SUBPIXEL;
    corner p = {a->sx, a->sy};

    if (kind == CORNER_WHOLE) {
        p.x = a->x;
        p.y = a->y;
    } else if (kind == CORNER_PRECISE && precise_too_far(p.x - a->x * one, p.y - a->y * one)) {
        p.x = a->x * one;
        p.y = a->y * one;
    }
    return p;
}

static JBI_ALWAYS_INLINE s64 corner_area(const jbi_geom_placed *a, const jbi_geom_placed *b,
                                         const jbi_geom_placed *c, int kind)
{
    corner p = placed_corner(a, kind), q = placed_corner(b, kind), r = placed_corner(c, kind);

    return (s64)(q.x - p.x) * (r.y - p.y) - (s64)(r.x - p.x) * (q.y - p.y);
}

/* Twice the signed area, front faces negative. For a quad whose first
   triangle is empty, cyclic 1 2 3 is 1 3 2 in the Z order. */
static JBI_ALWAYS_INLINE s64 face_area(jbi_geom_placed *const *t, int n, int kind)
{
    s64 a = corner_area(t[0], t[1], t[2], kind);

    return a != 0 || n == 3 ? a : corner_area(t[1], t[3], t[2], kind);
}

/* Stop as soon as no one side excludes all the vertices. */
static JBI_ALWAYS_INLINE int corners_beyond(jbi_geom_placed *const *t, int n, int kind,
                                            int w, int h)
{
    int sides = 15, k;

    for (k = 0; k < n; k++) {
        corner p = placed_corner(t[k], kind);

        sides &= (p.x <= 0) | (p.x >= w) << 1 | (p.y <= 0) << 2 | (p.y >= h) << 3;
        if (!sides)
            return 0;
    }
    return 1;
}

/*
 * An exact face's outputs, as facing gives them, from its placed corners t
 * (Z order); -1 with the notes made when it is left out: facing away in
 * both, or with d->frame_only beyond the frame in both outputs' positions
 * (the splitter would cull it and note the same, src/api/frame.c; a
 * polygon past the GPU's extent limits, which goes there as two triangles,
 * is left to it).
 */
static int face_outputs(const jbi_geom_draw *d, jbi_geom_placed *const *t, int n,
                        int double_sided)
{
    const int one = JBI_GEOM_SUBPIXEL;
    int k, passes = 0;

    if (!double_sided) {
        passes = (face_area(t, n, CORNER_WHOLE) < 0 ? JBI_GEOM_PASS_1X : 0) |
                 (face_area(t, n, CORNER_PRECISE) < 0 ? JBI_GEOM_PASS_PRECISE : 0);
        if (passes == 0) {
            note(d, JBI_GEOM_NOTE_BACK);
            return -1;
        }
        if (passes == (JBI_GEOM_PASS_1X | JBI_GEOM_PASS_PRECISE))
            passes = 0;
    }
    if (d->frame_only && corners_beyond(t, n, CORNER_WHOLE, d->width, d->height) &&
        corners_beyond(t, n, CORNER_RAW, d->width * one, d->height * one)) {
        unsigned why = passes != 0 ? JBI_GEOM_NOTE_BACK : 0;

        for (k = 1; k < n; k++)
            if (t[k]->x - t[0]->x > 511 || t[0]->x - t[k]->x > 511 ||
                t[k]->y - t[0]->y > 255 || t[0]->y - t[k]->y > 255)
                return passes;
        if (passes != JBI_GEOM_PASS_PRECISE)
            why |= face_area(t, n, CORNER_WHOLE) ? JBI_GEOM_NOTE_OUTSIDE : JBI_GEOM_NOTE_EMPTY;
        if (passes != JBI_GEOM_PASS_1X)
            why |= face_area(t, n, CORNER_RAW) ? JBI_GEOM_NOTE_OUTSIDE : JBI_GEOM_NOTE_EMPTY;
        note(d, why);
        return -1;
    }
    return passes;
}

/* Place a triangle (0, 1, 2) or quad (0, 1, 3, 2) in Z order.
   Each call has a fixed number of earlier corners whose cache slots
   it must preserve. Stop at the first non-finite vertex (-1). */
static JBI_ALWAYS_INLINE int place_face(const jbi_geom_draw *d, const jb_mesh *m,
                                         const jb_mesh_face *f, int n, jbi_geom_placed **t,
                                         jbi_geom_placed *own)
{
    int exact;

    t[0] = place_vertex(d, m, f->v[0], t, 0, &own[0]);
    if (!t[0]->finite)
        return -1;
    t[1] = place_vertex(d, m, f->v[1], t, 1, &own[1]);
    if (!t[1]->finite)
        return -1;
    t[2] = place_vertex(d, m, f->v[n - 1], t, 2, &own[2]);
    if (!t[2]->finite)
        return -1;
    exact = t[0]->exact & t[1]->exact & t[2]->exact;
    if (n == 4) {
        t[3] = place_vertex(d, m, f->v[2], t, 3, &own[3]);
        if (!t[3]->finite)
            return -1;
        exact &= t[3]->exact;
    }
    return exact;
}

/*
 * A polygon through d's path (jbi_geom_face): face f of mesh m, or with fv
 * n vertices of its own in the Z order (a piece's, with in; m and f
 * unused). A face's colours, normals and texel coordinates are gathered
 * only once it is known to be drawn. At each call site fv and in
 * are either known pointers or NULL. Specialise there so ordinary
 * faces do not branch on the subdivision paths for every vertex.
 */
static JBI_ALWAYS_INLINE int poly(jbi_gte *g, const jbi_geom_draw *d, const jb_mesh *m,
                                   const jb_mesh_face *f, const jb_material *mat, const fvert *fv,
                                   int n, const inherit *in, jbi_geom_poly out[2])
{
    int gte = d->mode == JB_GEOMETRY_GTE, exact = 1, k;
    jbi_geom_placed *t[4] = {NULL}; /* n is 3 or 4 */
    jbi_geom_placed own[4];
    fvert mine[4];
    s64 sum = 0;

    if (fv == NULL) {
        exact = place_face(d, m, f, n, t, own);
        if (exact < 0) {
            note(d, JBI_GEOM_NOTE_OUTSIDE);
            return 0;
        }
    } else {
        for (k = 0; k < n; k++) {
            t[k] = &own[k];
            if (gte)
                place_gte(d, fv[k].gv[0], fv[k].gv[1], fv[k].gv[2], &own[k]);
            else
                place_float(d, fv[k].fp[0], fv[k].fp[1], fv[k].fp[2], &own[k]);
            if (!t[k]->finite) {
                note(d, JBI_GEOM_NOTE_OUTSIDE);
                return 0;
            }
            exact &= t[k]->exact;
        }
    }
    if (!exact) {
        double p[4][3];

        for (k = 0; k < n; k++)
            memcpy(p[k], t[k]->p, sizeof p[k]);
        if (fv == NULL) {
            gather(d, m, f, mat, mine);
            fv = mine;
        }
        return clipped(g, d, mat, fv, p, n, gte ? 4096.0 : 1.0, in, out);
    }

    /* Wholly inside: the face itself, culled as console code culls, by
       NCLIP's sign for its corners as rounded to the screen (as the GPU
       draws them; a quad whose first triangle has no area is judged by its
       second, cyclic 1 2 3), not by its unrounded orientation: a face seen
       almost edge on can be turned away by a hair while its rounded corners
       face the eye, and dropping it left a pixel's gap on a silhouette.
       That is the 1x pass's decision; the precise scaled pass's is the same
       rule on the sub-pixel positions it draws (facing). */
    if (gte) /* the FIFO as the commands leave it (stats_internal reads it) */
        for (k = 0; k < 3; k++)
            g->data[JBI_GTE_SXY0 + k] = JB_GTE_PAIR(t[n - 3 + k]->x, t[n - 3 + k]->y);
    if (in == NULL && (out[0].passes = face_outputs(d, t, n, mat->double_sided)) < 0)
        return 0;
    for (k = 0; k < n; k++) {
        jbi_geom_vertex *v = &out[0].v[zpos(n, k)];

        v->x = t[k]->x;
        v->y = t[k]->y;
        v->sx = t[k]->sx;
        v->sy = t[k]->sy;
        v->z = t[k]->z;
        v->zf = t[k]->zf;
        sum += order_depth(d, v);
    }
    out[0].n = n;
    out[0].material = mat;
    out[0].exact = 1;
    if (in != NULL) {
        if (piece_culled(&out[0], mat->double_sided)) {
            note(d, JBI_GEOM_NOTE_BACK);
            return 0;
        }
        out[0].bucket = in->bucket;
        out[0].otz = in->otz;
    } else {
        out[0].bucket = bucket_otz(d, otz_of(d, sum, n), &out[0].otz);
    }
    if (fv == NULL) {
        if (mat->unlit || m->normals != NULL) {
            color_cached(d, mat, m, f, t, n, &out[0]);
            return 1;
        }
        gather_any(d, m, f, mat, mine, 1);
        fv = mine;
    }
    color_exact(d, mat, fv, t, n, &out[0]);
    return in != NULL ? piece_count(d, out, mat->double_sided) : 1;
}

int jbi_geom_face(jbi_gte *g, const jbi_geom_draw *d, const jb_mesh *mesh, int face,
                  jbi_geom_poly out[2])
{
    const jb_mesh_face *f = &mesh->faces[face];
    const jb_material *mat = &mesh->materials[f->material];
    int count = poly(g, d, mesh, f, mat, NULL, f->vertices == 4 ? 4 : 3, NULL, out), k;

    for (k = 0; k < count; k++)
        out[k].piece = 0;
    return count;
}

/* ------------------------------------------------------------------------ */
/* Subdivision (pipeline.h) */

/*
 * A piece's vertex: its values exactly, each x 256 (SUB_ONE), and what the
 * paths are given (f, rounded from them) with its view position for the
 * metric. Every new vertex is the average of two (an edge's middle) or of
 * four (a quad's centre) others, and a face is cut at most
 * JBI_GEOM_SUBDIV_LEVELS steps deep, each step at most a quad's centre (a
 * quarter) of the step before: 4^4 = 256 = SUB_ONE, so the values stay
 * whole numbers at every depth and are exact (avg2, avg4 round only what
 * cannot happen).
 */
enum { SUB_ONE = 256 };
typedef char jbi_sub_exact[SUB_ONE >= (1 << (2 * JBI_GEOM_SUBDIV_LEVELS)) ? 1 : -1];

typedef struct svert {
    int32_t p[3];  /* model position */
    int32_t n[3];  /* normal, 4.12 */
    int32_t c[3];  /* colour channels, before lighting */
    int32_t uv[2]; /* texel coordinates */
    int unit;      /* n is SUB_ONE x a normal given (the same at every end) */
    fvert f;
    s64 view[3];     /* GTE path: the GTE's exact sums for f.gv */
    double fview[3]; /* float path: f.fp in view space */
    int finite;      /* float path: fview is finite */
} svert;

/* The nearest integer to n / d (d > 0), halves away from zero. */
static s64 rdiv(s64 n, s64 d)
{
    return n >= 0 ? (n + d / 2) / d : -((-n + d / 2) / d);
}

static int32_t avg2(int32_t a, int32_t b)
{
    return (int32_t)rdiv((s64)a + b, 2);
}

static int32_t avg4(int32_t a, int32_t b, int32_t c, int32_t e)
{
    return (int32_t)rdiv((s64)a + b + c + e, 4);
}

/* The square root of x, rounded down. */
static uint64_t isqrt64(uint64_t x)
{
    uint64_t r = 0, bit = (uint64_t)1 << 62;

    while (bit > x)
        bit >>= 2;
    while (bit != 0) {
        if (x >= r + bit) {
            x -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return r;
}

/* What the paths are given, from the exact values, and the view position. */
static void sub_finish(const jbi_geom_draw *d, svert *s)
{
    int k;

    for (k = 0; k < 3; k++) {
        s->f.gv[k] = (int)rdiv((s64)s->p[k] * ((s64)1 << d->shift), SUB_ONE);
        s->f.fp[k] = (float)s->p[k] / (float)SUB_ONE; /* exact: within 24 bits */
    }
    if (s->unit) {
        s->f.normal.x = (int16_t)(s->n[0] / SUB_ONE);
        s->f.normal.y = (int16_t)(s->n[1] / SUB_ONE);
        s->f.normal.z = (int16_t)(s->n[2] / SUB_ONE);
    } else {
        /* Back to length 4096: each component within 2^23, so the squares'
           sum within 2^48. */
        uint64_t len = isqrt64((uint64_t)((s64)s->n[0] * s->n[0] + (s64)s->n[1] * s->n[1] +
                                          (s64)s->n[2] * s->n[2]));
        s64 q[3];

        for (k = 0; k < 3; k++)
            q[k] = len > 0 ? clamp64(rdiv((s64)s->n[k] * 4096, (s64)len), -32768, 32767) : 0;
        s->f.normal.x = (int16_t)q[0];
        s->f.normal.y = (int16_t)q[1];
        s->f.normal.z = (int16_t)q[2];
    }
    s->f.color = 0;
    for (k = 0; k < 3; k++)
        s->f.color |= (uint32_t)clamp64(rdiv(s->c[k], SUB_ONE), 0, 255) << (8 * k);
    s->f.u = (int)clamp64(rdiv(s->uv[0], SUB_ONE), 0, 255);
    s->f.v = (int)clamp64(rdiv(s->uv[1], SUB_ONE), 0, 255);
    if (d->mode == JB_GEOMETRY_GTE) {
        int r;

        for (r = 0; r < 3; r++)
            s->view[r] = (s64)d->r.tr[r] * 4096 + (s64)d->r.rt.m[r][0] * s->f.gv[0] +
                         (s64)d->r.rt.m[r][1] * s->f.gv[1] + (s64)d->r.rt.m[r][2] * s->f.gv[2];
    } else {
        s->finite = float_view(d, s->f.fp[0], s->f.fp[1], s->f.fp[2], s->fview);
    }
}

/* A face's own vertex as a piece's. */
static void sub_own(const jbi_geom_draw *d, const fvert *f, svert *s)
{
    int k;

    memset(s, 0, sizeof *s);
    for (k = 0; k < 3; k++) {
        s->p[k] = (int32_t)f->fp[k] * SUB_ONE;
        s->c[k] = (int32_t)((f->color >> (8 * k)) & 0xffu) * SUB_ONE;
    }
    s->n[0] = f->normal.x * SUB_ONE;
    s->n[1] = f->normal.y * SUB_ONE;
    s->n[2] = f->normal.z * SUB_ONE;
    s->uv[0] = f->u * SUB_ONE;
    s->uv[1] = f->v * SUB_ONE;
    s->unit = 1;
    sub_finish(d, s);
    s->f = *f; /* the same values, as gathered */
}

static int same_normal(const svert *a, const svert *b)
{
    return a->n[0] == b->n[0] && a->n[1] == b->n[1] && a->n[2] == b->n[2];
}

/* The middle of the edge a b: the same whichever end comes first. */
static void sub_middle(const jbi_geom_draw *d, const svert *a, const svert *b, svert *m)
{
    int k;

    memset(m, 0, sizeof *m);
    for (k = 0; k < 3; k++) {
        m->p[k] = avg2(a->p[k], b->p[k]);
        m->n[k] = avg2(a->n[k], b->n[k]);
        m->c[k] = avg2(a->c[k], b->c[k]);
    }
    m->uv[0] = avg2(a->uv[0], b->uv[0]);
    m->uv[1] = avg2(a->uv[1], b->uv[1]);
    m->unit = a->unit && b->unit && same_normal(a, b);
    sub_finish(d, m);
}

/* A quad's centre: the average of its corners. */
static void sub_centre(const jbi_geom_draw *d, const svert *const v[4], svert *m)
{
    int k;

    memset(m, 0, sizeof *m);
    for (k = 0; k < 3; k++) {
        m->p[k] = avg4(v[0]->p[k], v[1]->p[k], v[2]->p[k], v[3]->p[k]);
        m->n[k] = avg4(v[0]->n[k], v[1]->n[k], v[2]->n[k], v[3]->n[k]);
        m->c[k] = avg4(v[0]->c[k], v[1]->c[k], v[2]->c[k], v[3]->c[k]);
    }
    for (k = 0; k < 2; k++)
        m->uv[k] = avg4(v[0]->uv[k], v[1]->uv[k], v[2]->uv[k], v[3]->uv[k]);
    m->unit = v[0]->unit && v[1]->unit && v[2]->unit && v[3]->unit && same_normal(v[0], v[1]) &&
              same_normal(v[0], v[2]) && same_normal(v[0], v[3]);
    sub_finish(d, m);
}

/* The GTE path's screen x (or y) of a view position, from the screen's
   centre, in 1/256 pixels, rounded towards zero: h x 256 / z exactly, for
   z at the near plane or beyond (so |result| within 2^40). */
static s64 proj256(s64 h, s64 x, s64 z)
{
    s64 n = h * x;

    return n / z * 256 + n % z * 256 / z;
}

/*
 * The metric. An edge is longer than n pixels when:
 *   - both ends at the near plane or beyond: its length on the screen, by
 *     the exact projection of its ends (H x / z; on the GTE path from the
 *     GTE's exact sums, each end's coordinates rounded towards zero to 1/256
 *     pixel, so a length within sqrt(2)/128 pixel of n can be judged either
 *     way; in double on the float path);
 *   - an end nearer than the near plane (or behind the camera), where no
 *     length on the screen is defined: H x its length in view space / the
 *     near plane's depth, as if it lay across the view at the near plane
 *     (on the GTE path that length to within a few 1/4096 GTE units, from
 *     an integer square root, and the depth rounded up to 1/4096).
 * Every quantity is the same with the ends swapped. The GTE path's is in
 * integers (64 bits: the sums are within 2^44, H within 2^16).
 */
static int long_gte(const jbi_geom_draw *d, const s64 a[3], const s64 b[3], int n)
{
    /* The near plane itself (near_f, at least H / 2 + 1), not the integer
       depth ordering starts at: an edge just beyond it is measured on the
       screen. near_f x 4096 is exact; its ceiling an integer in 32 bits. */
    const s64 h = d->r.h, nz = ceil_d(d->near_f * 4096.0), big = (s64)1 << 26;

    if (a[2] >= nz && b[2] >= nz) {
        s64 dx = proj256(h, a[0], a[2]) - proj256(h, b[0], b[2]);
        s64 dy = proj256(h, a[1], a[2]) - proj256(h, b[1], b[2]);

        if (dx >= big || dx <= -big || dy >= big || dy <= -big)
            return 1; /* 2^18 pixels or more */
        return dx * dx + dy * dy > (s64)n * n * 65536;
    } else {
        uint64_t e[3], top = 0, sum = 0;
        int k, sh = 0;

        for (k = 0; k < 3; k++) {
            s64 t = a[k] - b[k];

            e[k] = (uint64_t)(t < 0 ? -t : t);
            top = e[k] > top ? e[k] : top;
        }
        while ((top >> sh) >= ((uint64_t)1 << 30))
            sh++;
        for (k = 0; k < 3; k++)
            sum += (e[k] >> sh) * (e[k] >> sh);
        return (uint64_t)h * (isqrt64(sum) << sh) > (uint64_t)n * (uint64_t)nz;
    }
}

static int long_float(const jbi_geom_draw *d, const double a[3], const double b[3], int n)
{
    double h = d->fh, nz = (double)d->fnear, nn = (double)n;

    if (a[2] >= nz && b[2] >= nz) {
        double dx = h * a[0] / a[2] - h * b[0] / b[2];
        double dy = h * a[1] / a[2] - h * b[1] / b[2];

        return dx * dx + dy * dy > nn * nn;
    } else {
        double ex = a[0] - b[0], ey = a[1] - b[1], ez = a[2] - b[2];
        double len = jbi_sqrt(ex * ex + ey * ey + ez * ez);

        return h * len > nn * nz;
    }
}

static int edge_long(const jbi_geom_draw *d, const svert *a, const svert *b, int n)
{
    if (d->mode == JB_GEOMETRY_GTE)
        return long_gte(d, a->view, b->view, n);
    return a->finite && b->finite && long_float(d, a->fview, b->fview, n);
}

/*
 * Whether an edge is cut (with levels left): longer than the threshold,
 * and on the GTE path spanning at least JBI_GEOM_SUBDIV_SPAN of the GTE's
 * input units on some axis. The GTE takes whole numbers, so a new vertex
 * moves by up to half a unit on each axis from where it belongs: the span
 * keeps that within 1/32 of each half's span (so pieces mostly keep their
 * shape, and the outline moves little), and leaves an edge the GTE's input
 * grid is too coarse to cut usefully whole. A new vertex still moves by
 * up to half a unit on each axis, whatever the face's own shape, so a
 * thin face can have a piece turned over and its outline moved by that
 * (the header says so). The float path's new vertices are exact. From the
 * ends alone, either first.
 */
static int edge_cut(const jbi_geom_draw *d, const svert *a, const svert *b)
{
    if (d->mode == JB_GEOMETRY_GTE) {
        int k, wide = 0;

        for (k = 0; k < 3; k++) {
            int t = a->f.gv[k] - b->f.gv[k];

            wide |= t >= JBI_GEOM_SUBDIV_SPAN || -t >= JBI_GEOM_SUBDIV_SPAN;
        }
        if (!wide)
            return 0;
    }
    return edge_long(d, a, b, d->subdivision);
}

int jbi_geom_edge_long(const jbi_geom_draw *d, const int32_t a[3], const int32_t b[3],
                       int threshold)
{
    svert s[2];
    int k;

    memset(s, 0, sizeof s);
    for (k = 0; k < 3; k++) {
        s[0].p[k] = a[k];
        s[1].p[k] = b[k];
    }
    s[0].unit = s[1].unit = 1;
    sub_finish(d, &s[0]);
    sub_finish(d, &s[1]);
    return edge_long(d, &s[0], &s[1], threshold);
}

typedef struct subdiv {
    const jbi_geom_draw *d;
    jbi_geom_piece_fn fn;
    void *user;
    int count, stop;
    int cull;              /* leave out what cannot show (sub_hidden) */
    double view[6][4];     /* the planes of the frame's view, for sub_hidden */
    double err[3];         /* how far a piece's view position can be from where
                              its vertices' views put it, each axis */
    double sat;            /* x and y from which the GTE saturates IR1, IR2 */
} subdiv;

/* Pixels around the frame a piece must lie beyond to be left out: more
   than any rounding moves a vertex. */
enum { SUB_MARGIN = 8 };

/* The planes a x + b y + c z + e >= 0 of what the frame shows, its
   pixels and SUB_MARGIN more each way, between the near and far planes, in
   the units of the views (pipeline: the GTE path's sums, x 4096); and the
   bounds sub_hidden needs, into c (sub_hidden says which). */
static void sub_view(const jbi_geom_draw *d, double pl[6][4], subdiv *c)
{
    int r, k;

    for (r = 0; r < 3; r++) {
        double e = 0.0;

        for (k = 0; k < 3; k++)
            e += d->mode == JB_GEOMETRY_GTE ? (double)(d->r.rt.m[r][k] < 0 ? -d->r.rt.m[r][k]
                                                                           : d->r.rt.m[r][k])
                                            : 32767.0 * (d->g[r][k] < 0 ? -(double)d->g[r][k]
                                                                        : (double)d->g[r][k]);
        if (d->mode != JB_GEOMETRY_GTE)
            e = (e + (d->g[r][3] < 0 ? -(double)d->g[r][3] : (double)d->g[r][3])) / 1048576.0;
        c->err[r] = e;
    }
    c->sat = d->mode == JB_GEOMETRY_GTE ? 32767.0 * 4096.0 : 1e300;
    if (d->mode != JB_GEOMETRY_GTE) {
        /* The float path's bound is relative to the values, which holds
           away from float's subnormals, whose rounding is a step of 2^-149
           whatever the value. With every matrix element 0 or at least
           2^-80, and positions on the 1/256 grid, the products and sums
           of the transform stay multiples of 2^-111, well above the
           subnormal range; with an element below that, nothing is left
           out. (The near plane enters no product of the transform.) */
        const double tiny = 0x1p-80;

        for (r = 0; r < 3; r++)
            for (k = 0; k < 4; k++)
                if (d->g[r][k] != 0.0f && (d->g[r][k] < 0 ? -(double)d->g[r][k]
                                                           : (double)d->g[r][k]) < tiny)
                    c->cull = 0;
    }
    double h = focal(d), ox = (double)d->width * 0.5, oy = (double)d->height * 0.5;
    double m = (double)SUB_MARGIN, unit = d->mode == JB_GEOMETRY_GTE ? 4096.0 : 1.0;

    planes(d, unit, pl); /* the near and far planes */
    pl[2][0] = h, pl[2][1] = 0.0, pl[2][2] = ox + m, pl[2][3] = 0.0;
    pl[3][0] = -h, pl[3][1] = 0.0, pl[3][2] = (double)d->width - 1.0 + m - ox, pl[3][3] = 0.0;
    pl[4][0] = 0.0, pl[4][1] = h, pl[4][2] = oy + m, pl[4][3] = 0.0;
    pl[5][0] = 0.0, pl[5][1] = -h, pl[5][2] = (double)d->height - 1.0 + m - oy, pl[5][3] = 0.0;
}

/*
 * Whether a piece (its n vertices) cannot show: every vertex beyond one of
 * the view's planes by more than anything the piece and the pieces cut
 * from it can be moved by, so none of their pixels or edges is in the
 * frame. Leaving it out (and not cutting it further) then changes nothing
 * that shows, also along an edge it shares. What moves them:
 *   - rounding: a vertex cut from the piece is in the hull of its corners'
 *     exact positions, then rounded to the GTE's integers (half a unit),
 *     and the corners' own views are of rounded positions (half a unit
 *     more): within a unit of the hull of the views, each model axis, so
 *     err[r] (the GTE path's |RT| row sums x 1; the float path's float
 *     arithmetic, bounded the same way, x 2^-20, which holds away from
 *     subnormals: sub_view turns the test off near them) on each view axis;
 *   - the GTE's saturation: with x or y (a vertex's, plus err) beyond what
 *     IR1 and IR2 hold, the GTE projects the saturated value, which can be
 *     anywhere on the screen: then only the near and far planes are tested;
 *   - the projection's own rounding and divide: within SUB_MARGIN.
 */
static int sub_hidden(const subdiv *c, const svert *const *v, int n)
{
    int k, i, sides = 1;
    double p[4][3];

    if (!c->cull)
        return 0;
    for (i = 0; i < n; i++) {
        if (c->d->mode == JB_GEOMETRY_GTE) {
            p[i][0] = (double)v[i]->view[0];
            p[i][1] = (double)v[i]->view[1];
            p[i][2] = (double)v[i]->view[2];
        } else {
            if (!v[i]->finite)
                return 0;
            memcpy(p[i], v[i]->fview, sizeof p[i]);
        }
        if (!(p[i][0] + c->err[0] < c->sat && -p[i][0] + c->err[0] < c->sat &&
              p[i][1] + c->err[1] < c->sat && -p[i][1] + c->err[1] < c->sat))
            sides = 0;
    }
    for (k = 0; k < (sides ? 6 : 2); k++) {
        const double *pl = c->view[k];
        double slack = (pl[0] < 0 ? -pl[0] : pl[0]) * c->err[0] +
                       (pl[1] < 0 ? -pl[1] : pl[1]) * c->err[1] +
                       (pl[2] < 0 ? -pl[2] : pl[2]) * c->err[2];

        for (i = 0; i < n; i++)
            if (!(side(pl, p[i]) < -slack))
                break;
        if (i == n) {
            note(c->d, plane_note(k));
            return 1;
        }
    }
    return 0;
}

/* Whether an edge with r levels left splits: by its ends alone. */
static int sub_splits(const subdiv *c, const svert *a, const svert *b, int r)
{
    return r > 0 && edge_cut(c->d, a, b);
}

static void sub_emit(subdiv *c, const svert *const *v, int n)
{
    jbi_geom_piece piece;
    int k;

    if (c->stop)
        return;
    piece.n = n;
    for (k = 0; k < n; k++)
        piece.v[k] = v[k]->f;
    c->count++;
    c->stop = c->fn(c->user, &piece);
}

static void sub_quad(subdiv *c, const svert *v0, const svert *v1, const svert *v2,
                     const svert *v3, int r0, int r1, int r2, int r3);

/* A triangle (cyclic), r its edges' levels left (edge k from v[k] to
   v[k + 1]). */
static void sub_tri(subdiv *c, const svert *v0, const svert *v1, const svert *v2, int r0, int r1,
                    int r2)
{
    const svert *v[3];
    int r[3], s[3], k, n = 0, top = 0, ri;
    svert m[3];

    v[0] = v0, v[1] = v1, v[2] = v2;
    r[0] = r0, r[1] = r1, r[2] = r2;
    if (c->stop || sub_hidden(c, v, 3))
        return;
    for (k = 0; k < 3; k++) {
        s[k] = sub_splits(c, v[k], v[(k + 1) % 3], r[k]);
        if (s[k]) {
            n++;
            top = r[k] > top ? r[k] : top;
            sub_middle(c->d, v[k], v[(k + 1) % 3], &m[k]);
        }
    }
    if (n == 0) {
        sub_emit(c, v, 3);
        return;
    }
    ri = top - 1; /* the levels of the edges this step adds */
    if (n == 3) {
        sub_tri(c, v[0], &m[0], &m[2], r[0] - 1, ri, r[2] - 1);
        sub_tri(c, &m[0], v[1], &m[1], r[0] - 1, r[1] - 1, ri);
        sub_tri(c, &m[2], &m[1], v[2], ri, r[1] - 1, r[2] - 1);
        sub_tri(c, &m[0], &m[1], &m[2], ri, ri, ri);
    } else if (n == 1) {
        int k1, k2;

        k = s[0] ? 0 : s[1] ? 1 : 2;
        k1 = (k + 1) % 3;
        k2 = (k + 2) % 3;
        sub_tri(c, v[k], &m[k], v[k2], r[k] - 1, ri, r[k2]);
        sub_tri(c, &m[k], v[k1], v[k2], r[k] - 1, r[k1], ri);
    } else {
        int k1, k2;

        k = !s[0] ? 0 : !s[1] ? 1 : 2; /* the edge not split */
        k1 = (k + 1) % 3;
        k2 = (k + 2) % 3;
        sub_tri(c, &m[k1], v[k2], &m[k2], r[k1] - 1, r[k2] - 1, ri);
        sub_quad(c, v[k], v[k1], &m[k1], &m[k2], r[k], r[k1] - 1, ri, r[k2] - 1);
    }
}

/* A quad (cyclic), likewise. */
static void sub_quad(subdiv *c, const svert *v0, const svert *v1, const svert *v2,
                     const svert *v3, int r0, int r1, int r2, int r3)
{
    const svert *v[4], *u[4], *um[4];
    int r[4], s[4], ru[4], k, o, n = 0, top = 0, ri;
    svert m[4], ce;

    v[0] = v0, v[1] = v1, v[2] = v2, v[3] = v3;
    r[0] = r0, r[1] = r1, r[2] = r2, r[3] = r3;
    if (c->stop || sub_hidden(c, v, 4))
        return;
    for (k = 0; k < 4; k++) {
        s[k] = sub_splits(c, v[k], v[(k + 1) & 3], r[k]);
        if (s[k]) {
            n++;
            top = r[k] > top ? r[k] : top;
            sub_middle(c->d, v[k], v[(k + 1) & 3], &m[k]);
        }
    }
    if (n == 0) {
        sub_emit(c, v, 4);
        return;
    }
    ri = top - 1;
    if (n == 4) {
        sub_centre(c->d, v, &ce);
        sub_quad(c, v[0], &m[0], &ce, &m[3], r[0] - 1, ri, ri, r[3] - 1);
        sub_quad(c, &m[0], v[1], &m[1], &ce, r[0] - 1, r[1] - 1, ri, ri);
        sub_quad(c, &ce, &m[1], v[2], &m[2], ri, r[1] - 1, r[2] - 1, ri);
        sub_quad(c, &m[3], &ce, &m[2], v[3], ri, ri, r[2] - 1, r[3] - 1);
        return;
    }
    if (n == 2 && s[0] && s[2]) {
        sub_quad(c, v[0], &m[0], &m[2], v[3], r[0] - 1, ri, r[2] - 1, r[3]);
        sub_quad(c, &m[0], v[1], v[2], &m[2], r[0] - 1, r[1], r[2] - 1, ri);
        return;
    }
    if (n == 2 && s[1] && s[3]) {
        sub_quad(c, v[0], v[1], &m[1], &m[3], r[0], r[1] - 1, ri, r[3] - 1);
        sub_quad(c, &m[3], &m[1], v[2], v[3], ri, r[1] - 1, r[2], r[3] - 1);
        return;
    }
    /* One edge split, two neighbours or three: turned so that the first
       of them (going round) is edge 0. */
    for (o = 0; o < 4; o++)
        if (s[o] && !s[(o + 3) & 3])
            break;
    for (k = 0; k < 4; k++) {
        u[k] = v[(o + k) & 3];
        um[k] = &m[(o + k) & 3];
        ru[k] = r[(o + k) & 3];
    }
    if (n == 1) {
        sub_tri(c, um[0], u[1], u[2], ru[0] - 1, ru[1], ri);
        sub_quad(c, u[0], um[0], u[2], u[3], ru[0] - 1, ri, ru[2], ru[3]);
    } else if (n == 2) {
        sub_tri(c, um[0], u[1], um[1], ru[0] - 1, ru[1] - 1, ri);
        sub_quad(c, u[0], um[0], um[1], u[3], ru[0] - 1, ri, ri, ru[3]);
        sub_tri(c, um[1], u[2], u[3], ru[1] - 1, ru[2], ri);
    } else {
        sub_tri(c, um[0], u[1], um[1], ru[0] - 1, ru[1] - 1, ri);
        sub_tri(c, um[1], u[2], um[2], ru[1] - 1, ru[2] - 1, ri);
        sub_tri(c, um[0], um[1], um[2], ri, ri, ri);
        sub_quad(c, u[0], um[0], um[2], u[3], ru[0] - 1, ri, ru[2] - 1, ru[3]);
    }
}

/* A face's own vertices as pieces' (cyclic order: v[i] is the face's
   v[i]), its vertex count and its material. */
static int sub_face(const jbi_geom_draw *d, const jb_mesh *mesh, int face, svert *sv,
                    const jb_material **mat)
{
    const jb_mesh_face *f = &mesh->faces[face];
    fvert fv[4];
    int n, i;

    *mat = &mesh->materials[f->material];
    n = gather(d, mesh, f, *mat, fv);
    for (i = 0; i < n; i++)
        sub_own(d, &fv[zpos(n, i)], &sv[i]);
    return n;
}

static void sub_run(subdiv *c, const svert *sv, int n)
{
    const int l = JBI_GEOM_SUBDIV_LEVELS;

    if (n == 4)
        sub_quad(c, &sv[0], &sv[1], &sv[2], &sv[3], l, l, l, l);
    else
        sub_tri(c, &sv[0], &sv[1], &sv[2], l, l, l);
}

int jbi_geom_subdivide(const jbi_geom_draw *d, const jb_mesh *mesh, int face,
                       jbi_geom_piece_fn fn, void *user, int *count)
{
    const jb_material *mat;
    svert sv[4];
    subdiv c;
    int n = sub_face(d, mesh, face, sv, &mat);

    c.d = d;
    c.fn = fn;
    c.user = user;
    c.count = 0;
    c.stop = 0;
    c.cull = 0; /* every piece */
    sub_run(&c, sv, n);
    if (count != NULL)
        *count = c.count;
    return c.stop;
}

/* For jbi_geom_mesh_face: each piece through the path. */
typedef struct mesh_pieces {
    jbi_gte *g;
    const jbi_geom_draw *d;
    const jb_material *mat;
    inherit in;
    jbi_geom_emit_fn emit;
    void *user;
} mesh_pieces;

static int mesh_piece(void *user, const jbi_geom_piece *piece)
{
    mesh_pieces *mp = (mesh_pieces *)user;
    jbi_geom_poly p[2];
    fvert fv[4];
    int i, count;

    for (i = 0; i < piece->n; i++)
        fv[zpos(piece->n, i)] = piece->v[i];
    count = poly(mp->g, mp->d, NULL, NULL, mp->mat, fv, piece->n, &mp->in, p);
    for (i = 0; i < count; i++)
        p[i].piece = 1;
    return count > 0 ? mp->emit(mp->user, p, count) : 0;
}

int jbi_geom_mesh_face(jbi_gte *g, const jbi_geom_draw *d, const jb_mesh *mesh, int face,
                       jbi_geom_emit_fn emit, void *user)
{
    jbi_geom_poly p[2];
    int count, n, k, i, any = 0;
    mesh_pieces mp;
    svert sv[4];
    subdiv c;

    if (d->subdivision > 0) {
        n = sub_face(d, mesh, face, sv, &mp.mat);
        for (k = 0; k < n && !any; k++)
            any = edge_cut(d, &sv[k], &sv[(k + 1) % n]);
    }
    if (!any) {
        count = jbi_geom_face(g, d, mesh, face, p);
        return count > 0 ? emit(user, p, count) : 0;
    }
    c.d = d;
    c.fn = mesh_piece;
    c.user = &mp;
    c.count = 0;
    c.stop = 0;
    c.cull = 1;
    sub_view(d, c.view, &c);
    {
        const svert *own[4];

        for (k = 0; k < n; k++)
            own[k] = &sv[k];
        if (sub_hidden(&c, own, n))
            return 0; /* none of it in the frame */
    }
    /* The face's bucket, its own as drawn double-sided, for every piece.
       No face is culled whole here: a face seen almost edge on, which its
       corners or even its exact orientation turn away, can have pieces
       whose rounded corners face the eye, and whose pixels no neighbour
       covers (its neighbours' shared edges are cut too); each piece is
       judged by its own corners (piece_passes, clipped). */
    {
        /* Not the face's own polygons: nothing noted of them (only its
           pieces decide what is drawn). */
        jb_material both = *mp.mat;
        jbi_geom_draw quiet = *d; /* and wherever it lies */
        fvert fv[4];

        both.double_sided = 1;
        quiet.notes = NULL;
        quiet.frame_only = 0;
        for (k = 0; k < n; k++)
            fv[zpos(n, k)] = sv[k].f;
        count = poly(g, &quiet, NULL, NULL, &both, fv, n, NULL, p);
    }
    if (count == 0) {
        /* Nothing of the face itself is inside the planes, but pieces cut
           from it can be (a new vertex rounded across the near plane):
           they decide, in the bucket of the face's corners' depths, each
           held within the planes' (near_z..far_z, as the GTE path's SZ;
           the float path's likewise). */
        s64 sum = 0;

        for (k = 0; k < n; k++) {
            jbi_geom_vertex v;

            memset(&v, 0, sizeof v);
            if (d->mode == JB_GEOMETRY_GTE) {
                v.z = (int32_t)clamp64(floor_d((double)sv[k].view[2] / 4096.0), d->near_z,
                                       d->far_z);
            } else {
                /* The depth row alone, as float_view computes it: an x or
                   y beyond float's range (which culls the face) says
                   nothing of the depth. Only a depth that is not finite
                   itself falls back, to the far plane beyond it, else the
                   near. */
                const float *mp3 = sv[k].f.fp;
                float s = d->g[2][0] * mp3[0];
                double z;

                s = s + d->g[2][1] * mp3[1];
                s = s + d->g[2][2] * mp3[2];
                s = s + d->g[2][3];
                z = (double)s;
                if (!finite_d(z))
                    z = z > 0.0 ? (double)d->ffar : (double)d->fnear;
                v.zf = z < (double)d->fnear ? (double)d->fnear : z > (double)d->ffar
                                                                     ? (double)d->ffar
                                                                     : z;
            }
            sum += order_depth(d, &v);
        }
        mp.in.bucket = bucket_otz(d, otz_of(d, sum, n), &mp.in.otz);
    } else {
        mp.in.bucket = p[0].bucket;
        mp.in.otz = p[0].otz;
    }
    if (count == 2) {
        s64 sum = 0;
        int nv = 0;

        for (k = 0; k < count; k++)
            for (i = 0; i < p[k].n; i++, nv++)
                sum += order_depth(d, &p[k].v[i]);
        mp.in.bucket = bucket_otz(d, otz_of(d, sum, nv), &mp.in.otz);
    }
    mp.g = g;
    mp.d = d;
    mp.emit = emit;
    mp.user = user;
    sub_run(&c, sv, n);
    return c.stop;
}

int jbi_geom_poly_prims(const jbi_geom_poly *p, jbi_geom_prim *out)
{
    int count = 0, i = 1;

    if (p->n == 3) {
        out[0].vertices = 3;
        memcpy(out[0].v, p->v, sizeof(jbi_geom_vertex) * 3);
        return 1;
    }
    /* Quads (0, i, i+1, i+2) in Z order 0, i, i+2, i+1, then a triangle. */
    while (i + 2 < p->n) {
        jbi_geom_prim *q = &out[count++];

        q->vertices = 4;
        q->v[0] = p->v[0];
        q->v[1] = p->v[i];
        q->v[2] = p->v[i + 2];
        q->v[3] = p->v[i + 1];
        i += 2;
    }
    if (i + 1 < p->n) {
        jbi_geom_prim *t = &out[count++];

        t->vertices = 3;
        t->v[0] = p->v[0];
        t->v[1] = p->v[i];
        t->v[2] = p->v[i + 1];
    }
    return count;
}

/* ------------------------------------------------------------------------ */
/* Points and segments */

static void project_any(const jbi_geom_draw *d, const double p[3], jbi_geom_vertex *v)
{
    if (d->mode == JB_GEOMETRY_GTE)
        project_gte(d, p[0] * 4096.0, p[1] * 4096.0, p[2] * 4096.0, v);
    else
        project_float(d, p[0], p[1], p[2], v);
}

/* Model to GTE units in double, for points and segments, whose
   coordinates (floats, any size) can pass the float range once scaled;
   0 when a coordinate is not finite even so. */
static int view_d(const jbi_geom_draw *d, jb_vec3 p, double out[3])
{
    int r;

    for (r = 0; r < 3; r++) {
        double s = (double)d->g[r][0] * (double)p.x;

        s = s + (double)d->g[r][1] * (double)p.y;
        s = s + (double)d->g[r][2] * (double)p.z;
        s = s + (double)d->g[r][3];
        out[r] = s;
        if (!finite_d(s))
            return 0;
    }
    return 1;
}

int jbi_geom_point(const jbi_geom_draw *d, jb_vec3 p, jbi_geom_vertex *out)
{
    double v[3], pl[PLANES][4];
    int k;

    if (!view_d(d, p, v)) {
        note(d, JBI_GEOM_NOTE_OUTSIDE); /* not finite */
        return 0;
    }
    planes(d, 1.0, pl);
    if ((k = outside_plane(pl, v)) >= 0) {
        note(d, plane_note(k));
        return 0;
    }
    memset(out, 0, sizeof *out);
    project_any(d, v, out);
    return 1;
}

/*
 * A segment's line in view space, kept so that its visible part is as
 * precise as the view itself, wherever its ends are: a line from ends
 * 1e20 away that crosses the view is found to within rounding of the
 * view's own size, not of 1e20. (A parameter along the segment cannot do
 * that: where the ends are far apart and unequally so, every plane's
 * crossing rounds to one parameter, and a point evaluated from an end,
 * or from their middle, cancels huge against huge.)
 *
 * The line is its direction D and moment M = a x b (Pluecker coordinates),
 * made from the model-space ends, which are floats, so a x b is exact
 * products less one rounding, and taken to view space as lines transform:
 * D' = G D and M' = cof(G) M + t x D' for the view x' = G x + t (cof(G)
 * the cofactor matrix: (G a) x (G b) = cof(G) (a x b)). Each has a
 * rounding error relative to its own size, which moves the line by about
 * that error times its distance from the eye, so ends of any size and a
 * camera far from the origin keep it in place. Then p0 = D' x M' / |D'|^2
 * is its point nearest the eye, and the line is p0 + t u, u = D' / |D'|:
 * where it crosses the view t is small, and so precise.
 */
typedef struct line3 {
    double p0[3], u[3];
    double ea[3], eb[3]; /* the ends in view space, exact enough when in view */
    double ta, tb;       /* their t, ta < tb */
} line3;

static void cross_d(const double a[3], const double b[3], double out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

static double dot_d(const double a[3], const double b[3])
{
    double s = a[0] * b[0];

    s = s + a[1] * b[1];
    return s + a[2] * b[2];
}

/* The line through model-space a and b (and their view-space ea, eb);
   0 when it has no direction there or is not finite. */
static int line_init(const jbi_geom_draw *d, jb_vec3 a, jb_vec3 b, const double ea[3],
                     const double eb[3], line3 *l)
{
    double A[3] = {(double)a.x, (double)a.y, (double)a.z};
    double B[3] = {(double)b.x, (double)b.y, (double)b.z};
    double dm[3], mm[3], gr[3][3], cof[3][3], dv[3], mv[3], tx[3], tr[3], q[3], dd, len;
    int r, c;

    for (c = 0; c < 3; c++)
        dm[c] = B[c] - A[c];
    cross_d(A, B, mm); /* float x float is exact in double: one rounding */
    for (r = 0; r < 3; r++) {
        for (c = 0; c < 3; c++)
            gr[r][c] = (double)d->g[r][c];
        tr[r] = (double)d->g[r][3];
    }
    for (r = 0; r < 3; r++)
        cross_d(gr[(r + 1) % 3], gr[(r + 2) % 3], cof[r]);
    for (r = 0; r < 3; r++) {
        dv[r] = dot_d(gr[r], dm);
        mv[r] = dot_d(cof[r], mm);
    }
    cross_d(tr, dv, tx);
    for (r = 0; r < 3; r++)
        mv[r] = mv[r] + tx[r];
    dd = dot_d(dv, dv);
    if (!(dd > 0.0) || !finite_d(dd))
        return 0;
    cross_d(dv, mv, q);
    len = jbi_sqrt(dd);
    for (c = 0; c < 3; c++) {
        l->p0[c] = q[c] / dd;
        l->u[c] = dv[c] / len;
        l->ea[c] = ea[c];
        l->eb[c] = eb[c];
        if (!finite_d(l->p0[c]) || !finite_d(l->u[c]))
            return 0;
    }
    {
        /* A coordinate constant along a segment of ordinary size (a line
           at one depth, as on the near plane): the ends' own value, not
           the reconstruction's, which can round it off the plane it lies
           on. Only where the ends are not much farther than the line's
           nearest point: farther, their rounding is the larger, and two
           ends can be equal in a coordinate only by rounding. */
        double far = 0.0, near = 0.0;

        for (c = 0; c < 3; c++) {
            double fa = ea[c] < 0 ? -ea[c] : ea[c], fb = eb[c] < 0 ? -eb[c] : eb[c];
            double fp = l->p0[c] < 0 ? -l->p0[c] : l->p0[c];

            far = fa > far ? fa : far;
            far = fb > far ? fb : far;
            near = fp > near ? fp : near;
        }
        for (c = 0; c < 3; c++)
            if (ea[c] == eb[c] && far <= 1024.0 * (near + 1.0)) {
                l->p0[c] = ea[c];
                l->u[c] = 0.0;
            }
    }
    for (c = 0; c < 3; c++) {
        dm[c] = ea[c] - l->p0[c];
        q[c] = eb[c] - l->p0[c];
    }
    l->ta = dot_d(dm, l->u);
    l->tb = dot_d(q, l->u);
    return l->ta < l->tb;
}

/* Clips [*t0, *t1] to planes k0..k1-1; returns 0 when nothing is left,
   with *rejected (rejected not NULL) the plane that left nothing (for
   saying why, src/api/stats.c). *which0 and *which1 get the plane that
   set each end (-1 for none). The plane's value along the line is
   side(p0) + t (n . u), both small where the line is in view. */
static int line_clip(const line3 *l, double pl[PLANES][4], int k0, int k1, double *t0, double *t1,
                     int *which0, int *which1, int *rejected)
{
    int k;

    for (k = k0; k < k1; k++) {
        double g = pl[k][0] * l->u[0], f = side(pl[k], l->p0), t;

        g = g + pl[k][1] * l->u[1];
        g = g + pl[k][2] * l->u[2];
        if (g == 0.0) {
            if (!(f >= 0.0)) {
                if (rejected != NULL)
                    *rejected = k;
                return 0; /* parallel and outside */
            }
            continue;
        }
        t = -f / g;
        if (g > 0.0 && t > *t0) {
            *t0 = t;
            *which0 = k;
        } else if (g < 0.0 && t < *t1) {
            *t1 = t;
            *which1 = k;
        }
        if (!(*t0 <= *t1)) {
            if (rejected != NULL)
                *rejected = k;
            return 0;
        }
    }
    return 1;
}

/* The fraction of the way from end a to end b at t, 0..1. */
static double line_frac(const line3 *l, double t)
{
    double f = (t - l->ta) / (l->tb - l->ta);

    return f < 0.0 ? 0.0 : f > 1.0 ? 1.0 : f == f ? f : 0.0;
}

/* The point at t, an end itself where t is an end's and no plane cut
   there, else put exactly on plane k (if k >= 0) across it. */
static void line_point(const jbi_geom_draw *d, const line3 *l, double pl[PLANES][4], double t,
                       int k, double out[3])
{
    int c;

    if (k < 0 && t == l->ta) {
        memcpy(out, l->ea, sizeof l->ea);
        return;
    }
    if (k < 0 && t == l->tb) {
        memcpy(out, l->eb, sizeof l->eb);
        return;
    }
    for (c = 0; c < 3; c++)
        out[c] = l->p0[c] + l->u[c] * t;
    if (k == 0 || k == 1) {
        out[2] = -pl[k][3] / pl[k][2];
    } else if (k >= 2) {
        int axis = k < 4 ? 0 : 1;
        double half = axis == 0 ? d->width * 0.5 : d->height * 0.5;
        double target = k == 2 || k == 4 ? (double)JBI_GEOM_GUARD_MIN : guard_hi();

        out[axis] = (target - half) * out[2] / focal(d);
    }
}

int jbi_geom_segment(jbi_gte *g, const jbi_geom_draw *d, jb_vec3 a, jb_vec3 b, uint32_t ca,
                     uint32_t cb, jbi_geom_vertex out[2], int *bucket_out, int32_t *otz_out)
{
    double pa[3], pb[3], pl[PLANES][4], c0[3], c1[3];
    double n0, n1, s[2], pn[2][3], cn[2][3];
    int wn0 = -1, wn1 = -1, w[2] = {-1, -1}, gone = 0, i, c;
    line3 l;

    if (!view_d(d, a, pa) || !view_d(d, b, pb)) {
        note(d, JBI_GEOM_NOTE_OUTSIDE); /* not finite */
        return 0;
    }
    unpack(ca, c0);
    unpack(cb, c1);
    planes(d, 1.0, pl);
    if (!line_init(d, a, b, pa, pb, &l)) {
        /* No direction (ends equal, or too close to tell apart): the point
           its ends are, if in view. */
        if ((i = outside_plane(pl, pa)) >= 0) {
            note(d, plane_note(i));
            return 0;
        }
        for (i = 0; i < 2; i++) {
            double zero[3] = {0.0, 0.0, 0.0};

            memset(&out[i], 0, sizeof out[i]);
            project_any(d, pa, &out[i]);
            out[i].color = out[i].pcolor = shade(g, d, i ? c1 : c0, zero, pa[2], &out[i], 0);
        }
        if (bucket_out != NULL)
            *bucket_out = bucket_otz(
                d, otz_of(d, (s64)order_depth(d, &out[0]) + order_depth(d, &out[1]), 2), otz_out);
        return 1;
    }
    n0 = l.ta;
    n1 = l.tb;
    /* The near and far planes first, in view space (colours there by the
       view-space fraction); then the guard band (colours by the fraction
       along the screen between the ends the near and far planes left). */
    if (!line_clip(&l, pl, 0, 2, &n0, &n1, &wn0, &wn1, &gone)) {
        note(d, plane_note(gone)); /* the near plane or the far one */
        return 0;
    }
    s[0] = n0;
    s[1] = n1;
    w[0] = wn0;
    w[1] = wn1;
    if (!line_clip(&l, pl, 2, PLANES, &s[0], &s[1], &w[0], &w[1], &gone)) {
        note(d, plane_note(gone)); /* a guard band's: off the screen */
        return 0;
    }
    if (w[0] >= 0 || w[1] >= 0)
        note(d, JBI_GEOM_NOTE_CUT);
    line_point(d, &l, pl, n0, wn0, pn[0]);
    line_point(d, &l, pl, n1, wn1, pn[1]);
    for (i = 0; i < 2; i++)
        for (c = 0; c < 3; c++)
            cn[i][c] = c0[c] + (c1[c] - c0[c]) * line_frac(&l, i ? n1 : n0);
    for (i = 0; i < 2; i++) {
        double p[3], col[3], pcol[3], zero[3] = {0.0, 0.0, 0.0}, t = line_frac(&l, s[i]);

        line_point(d, &l, pl, s[i], w[i], p);
        for (c = 0; c < 3; c++)
            pcol[c] = c0[c] + (c1[c] - c0[c]) * t;
        if (w[i] >= 2) {
            /* Along the screen, on the axis the ends are farthest apart. */
            double h = focal(d), f;
            double ax0 = h * pn[0][0] / pn[0][2], ax1 = h * pn[1][0] / pn[1][2];
            double ay0 = h * pn[0][1] / pn[0][2], ay1 = h * pn[1][1] / pn[1][2];
            int x = (ax1 - ax0 < 0 ? ax0 - ax1 : ax1 - ax0) >= (ay1 - ay0 < 0 ? ay0 - ay1 : ay1 - ay0);
            double sp = h * (x ? p[0] : p[1]) / p[2], s0v = x ? ax0 : ay0, s1v = x ? ax1 : ay1;

            f = s1v != s0v ? (sp - s0v) / (s1v - s0v) : 0.0;
            f = f < 0.0 ? 0.0 : f > 1.0 ? 1.0 : f == f ? f : 0.0;
            for (c = 0; c < 3; c++)
                col[c] = cn[0][c] + (cn[1][c] - cn[0][c]) * f;
        } else {
            memcpy(col, pcol, sizeof col);
        }
        memset(&out[i], 0, sizeof out[i]);
        project_any(d, p, &out[i]);
        on_plane(&out[i], w[i]);
        out[i].color = shade(g, d, col, zero, p[2], &out[i], 0);
        out[i].pcolor = memcmp(col, pcol, sizeof col) == 0
                            ? out[i].color
                            : shade(g, d, pcol, zero, p[2], &out[i], 0);
    }
    if (bucket_out != NULL)
        *bucket_out = bucket_otz(
            d, otz_of(d, (s64)order_depth(d, &out[0]) + order_depth(d, &out[1]), 2), otz_out);
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Single depths, for billboards */

int jbi_geom_bucket(const jbi_geom_draw *d, const jbi_geom_vertex *v, int32_t *otz)
{
    return bucket_otz(d, otz_of(d, order_depth(d, v), 1), otz);
}

/* A whole number a mesh's int16 position can hold (sort points). */
static int mesh_coord(float c)
{
    return c >= -32767.0f && c <= 32767.0f && (float)(int)c == c;
}

int jbi_geom_sort_bucket(const jbi_geom_draw *d, jb_vec3 p, int32_t *otz)
{
    jbi_geom_vertex v;
    double z, lo, hi, at[3] = {0.0, 0.0, 0.0};
    int done = 0;

    /* The depth row alone (an x or y says nothing of the depth), computed
       as a mesh drawn in world coordinates (model NULL) computes its
       vertex's, so that a sort point at a face's corner sorts with the
       corner's own depth: */
    if (d->mode == JB_GEOMETRY_GTE && mesh_coord(p.x) && mesh_coord(p.y) && mesh_coord(p.z)) {
        /* the GTE path, a point a mesh can hold: RTPS's depth sum with the
           registers such a mesh gets (quantise: the same g, so the same
           rotation, shift and translation), TRZ x 4096 + RT3 . (V << shift),
           whose >> 12 is the vertex's SZ (exact in a double, below 2^53) */
        jbi_geom_draw q = *d;
        char detail[8];
        int i, ext = 0, c[3];

        c[0] = (int)p.x, c[1] = (int)p.y, c[2] = (int)p.z;
        for (i = 0; i < 3; i++)
            ext = c[i] > ext ? c[i] : -c[i] > ext ? -c[i] : ext;
        if (quantise(&q, ext, q.scale, "", detail, sizeof detail) == JB_OK) {
            s64 sum = (s64)q.r.tr[2] * 4096;

            for (i = 0; i < 3; i++)
                sum += (s64)q.r.rt.m[2][i] * ((s64)c[i] * ((s64)1 << q.shift));
            z = (double)sum / 4096.0;
            done = 1;
        }
    } else if (d->mode != JB_GEOMETRY_GTE) {
        /* the float path: in float, as float_view does */
        float f = d->g[2][0] * p.x;

        f = f + d->g[2][1] * p.y;
        f = f + d->g[2][2] * p.z;
        f = f + d->g[2][3];
        z = (double)f;
        done = finite_d(z);
    }
    if (!done) {
        /* Otherwise (and where float overflows) in double, as view_d does
           for a billboard's centre. Finite floats through the finite float
           matrix cannot overflow a double, but a depth that is not finite
           would be held as a cut-away face's corner is
           (jbi_geom_mesh_face): at the far plane when positive, else the
           near (NaN too). */
        z = (double)d->g[2][0] * (double)p.x;
        z = z + (double)d->g[2][1] * (double)p.y;
        z = z + (double)d->g[2][2] * (double)p.z;
        z = z + (double)d->g[2][3];
    }
    if (d->mode == JB_GEOMETRY_GTE) {
        lo = d->near_f;
        hi = d->far_f;
    } else {
        lo = (double)d->fnear;
        hi = (double)d->ffar;
    }
    /* Held within the near and far planes, where a face's corner beyond
       them is cut (cut_point puts the new vertex on the plane exactly);
       behind the eye is nearer than the near plane. Within them, the depth
       is rounded as a vertex's: project_gte's SZ (floor), or the float
       path's unrounded depth. */
    at[2] = !(z >= lo) ? lo : z > hi ? hi : z;
    memset(&v, 0, sizeof v);
    project_any(d, at, &v);
    return jbi_geom_bucket(d, &v, otz);
}

uint32_t jbi_geom_fog(jbi_gte *g, const jbi_geom_draw *d, uint32_t color,
                      const jbi_geom_vertex *v)
{
    double c[3], n[3] = {0.0, 0.0, 0.0};

    if (!d->fog)
        return color;
    unpack(color, c);
    return shade(g, d, c, n, v->zf, v, 0);
}
