/*
 * geom_subdiv: subdivision of the friendly level's mesh faces
 * (include/jitterbug.h, jb_set_subdivision; src/geom/pipeline.h,
 * jbi_geom_subdivide), before any drawing but the last part's.
 *
 *   - Split counts against the threshold: a square and a right isosceles
 *     triangle facing the camera, whose edges' lengths on the screen are
 *     known, cut into the pieces the rule gives at each threshold, on both
 *     paths; and the depth cap: a face far longer than the threshold is cut
 *     into 4^4 pieces, 16 along each edge.
 *   - The metric (jbi_geom_edge_long): an edge's length on the screen
 *     against hand-computed projections, the near-plane estimate (H x the
 *     view-space length / the near plane's depth) for edges that cross the
 *     near plane or lie behind the camera, a far edge seen end on that is
 *     short on the screen, and the same answer with the ends swapped, over
 *     seeded edges of both kinds, on both paths.
 *   - No cracks: a floor grid at a grazing angle and a closed box, on both
 *     paths at several thresholds: every edge of the mesh cut at the same
 *     vertices (every value the paths are given, bit for bit) by the two
 *     faces that share it, though they go along it in opposite directions;
 *     at most 16 pieces along it; inside each face no piece's vertex on
 *     another piece's edge but at its ends (no T-junction); and the pieces'
 *     areas summing to the face's exactly.
 *   - Piece bounds over seeded faces: at most 256 pieces, at most 16 along
 *     each edge, every piece vertex inside its face.
 *   - jbi_geom_mesh_face: off (0) or a face shorter than the threshold
 *     gives jbi_geom_face's polygons unchanged; a subdivided face's pieces
 *     all take the face's bucket, each culled by its own corners (a face
 *     seen from behind gives none; one its corners turn away while some of
 *     its pieces face the eye gives those), and pieces wholly outside the
 *     frame are left out.
 *   - The API: jb_config.subdivision, jb_set_subdivision and
 *     jb_mesh_draw.subdivision, every refusal with its detail and nothing
 *     changed by it, and their precedence (the draw's own threshold over
 *     the context's, JB_SUBDIVISION_OFF over both, the context's taken at
 *     the call), by the frames they draw.
 */
#include "api_test.h"

#include <math.h>

#include "api/api.h"
#include "api/record.h"
#include "geom/pipeline.h"
#include "geom/scene.h"

static char detail[256];

/* ------------------------------------------------------------------------ */
/* A one-face mesh, and a draw for it */

typedef struct one_face {
    jbi_scene s;
    jbi_geom_draw d;
    jb_gte_vec pos[4], nrm[4];
    uint8_t uv[8];
    uint32_t col[4];
    jb_mesh_face f;
    jb_material mat;
    jb_mesh m;
} one_face;

static void one_face_init(one_face *o, int mode, int n)
{
    memset(o, 0, sizeof *o);
    jbi_scene_init(&o->s);
    o->s.geometry = mode;
    o->f.vertices = (uint16_t)n;
    o->f.v[0] = 0, o->f.v[1] = 1, o->f.v[2] = 2, o->f.v[3] = 3;
    o->m.vertex_count = n;
    o->m.positions = o->pos;
    o->m.face_count = 1;
    o->m.faces = &o->f;
    o->m.material_count = 1;
    o->m.materials = &o->mat;
}

static void one_face_begin(one_face *o, int threshold)
{
    check("one face: set-up",
          jbi_geom_begin(&o->d, &o->s, NULL, 320, 240, 256, 32767, "t", detail, sizeof detail),
          JB_OK);
    jbi_geom_load(&o->s.gte, &o->d);
    o->d.subdivision = threshold;
}

static int count_piece(void *user, const jbi_geom_piece *p)
{
    (void)user;
    (void)p;
    return 0;
}

static int pieces_of(const jbi_geom_draw *d, const jb_mesh *m, int face)
{
    int n = 0;

    check("subdivide", jbi_geom_subdivide(d, m, face, count_piece, NULL, &n), 0);
    return n;
}

/* ------------------------------------------------------------------------ */
/* Split counts */

static void split_counts(int mode)
{
    /* A square, 200 world units a side, facing the camera 400 in front:
       104 pixels a side on the screen (H 208, x 200 / 400). */
    static const struct {
        int threshold, pieces;
    } quad[] = {{1023, 1}, {200, 1}, {104, 1}, {103, 4}, {60, 4}, {52, 4}, {51, 16},
                {30, 16},  {25, 64}, {14, 64}, {12, 256}, {8, 256}};
    /* The GTE path cuts no edge spanning fewer than JBI_GEOM_SUBDIV_SPAN
       of its input units: the square's are 200, so its 25-unit pieces are
       cut no further there. */
    const int finest = mode == JB_GEOMETRY_GTE ? 64 : 256;
    /* A right isosceles triangle with legs of 104 pixels (hypotenuse 147):
       its hypotenuse alone splits (2 pieces), then all three edges (4 half
       size copies, the middle one turned), then their hypotenuses (8),
       and so on. */
    static const struct {
        int threshold, pieces;
    } tri[] = {{150, 1}, {120, 2}, {100, 4}, {60, 8}, {50, 16}, {40, 16}, {30, 32}, {25, 64}};
    const char *name = mode == JB_GEOMETRY_GTE ? "GTE" : "float";
    static one_face o;
    char what[120];
    size_t i;

    one_face_init(&o, mode, 4);
    o.pos[0].x = -100, o.pos[0].y = -100, o.pos[0].z = -400;
    o.pos[1].x = 100, o.pos[1].y = -100, o.pos[1].z = -400;
    o.pos[2].x = 100, o.pos[2].y = 100, o.pos[2].z = -400;
    o.pos[3].x = -100, o.pos[3].y = 100, o.pos[3].z = -400;
    for (i = 0; i < sizeof quad / sizeof quad[0]; i++) {
        one_face_begin(&o, quad[i].threshold);
        snprintf(what, sizeof what, "%s: a 104-pixel square at threshold %d", name,
                 quad[i].threshold);
        check(what, pieces_of(&o.d, &o.m, 0), quad[i].pieces < finest ? quad[i].pieces : finest);
    }
    /* The depth cap: 1040 pixels a side, threshold 8: 16 x 16 pieces. */
    for (i = 0; i < 4; i++) {
        o.pos[i].x = (int16_t)(o.pos[i].x * 10);
        o.pos[i].y = (int16_t)(o.pos[i].y * 10);
    }
    one_face_begin(&o, 8);
    snprintf(what, sizeof what, "%s: the depth cap, 4^4 pieces", name);
    check(what, pieces_of(&o.d, &o.m, 0), JBI_GEOM_PIECES_MAX);

    one_face_init(&o, mode, 3);
    o.pos[0].x = -100, o.pos[0].y = -100, o.pos[0].z = -400;
    o.pos[1].x = 100, o.pos[1].y = -100, o.pos[1].z = -400;
    o.pos[2].x = -100, o.pos[2].y = 100, o.pos[2].z = -400;
    for (i = 0; i < sizeof tri / sizeof tri[0]; i++) {
        one_face_begin(&o, tri[i].threshold);
        snprintf(what, sizeof what, "%s: a right triangle at threshold %d", name,
                 tri[i].threshold);
        check(what, pieces_of(&o.d, &o.m, 0), tri[i].pieces);
    }
    for (i = 0; i < 3; i++) {
        o.pos[i].x = (int16_t)(o.pos[i].x * 10);
        o.pos[i].y = (int16_t)(o.pos[i].y * 10);
    }
    one_face_begin(&o, 8);
    snprintf(what, sizeof what, "%s: the depth cap, a triangle", name);
    check(what, pieces_of(&o.d, &o.m, 0), JBI_GEOM_PIECES_MAX);
}

/* ------------------------------------------------------------------------ */
/* The metric */

static uint32_t rng = 20261207u;

static int rand_in(int lo, int hi)
{
    rng = rng * 1664525u + 1013904223u;
    return lo + (int)((rng >> 8) % (uint32_t)(hi - lo + 1));
}

static int edge_long(const jbi_geom_draw *d, int ax, int ay, int az, int bx, int by, int bz,
                     int n)
{
    int32_t a[3] = {ax * 256, ay * 256, az * 256}, b[3] = {bx * 256, by * 256, bz * 256};

    return jbi_geom_edge_long(d, a, b, n);
}

static void metric(int mode)
{
    const char *name = mode == JB_GEOMETRY_GTE ? "GTE" : "float";
    static one_face o;
    char what[160];
    double h, nz;
    int i, k, asym = 0, bad = 0;

    one_face_init(&o, mode, 3);
    one_face_begin(&o, 0);
    h = mode == JB_GEOMETRY_GTE ? (double)o.d.r.h : o.d.fh;
    nz = mode == JB_GEOMETRY_GTE ? (double)o.d.near_z : (double)o.d.fnear; /* GTE units */

    /* Across the view at depth 400: H x 4 x L / (4 x 400) pixels. */
    for (k = 20; k < 2000; k += 37) {
        double len = h * (double)k / 400.0;
        int n;

        for (n = 8; n <= 1023; n = n * 3 / 2) {
            if (len > n - 0.01 && len < n + 0.01)
                continue;
            bad += edge_long(&o.d, -k / 2, 30, -400, k - k / 2, 30, -400, n) != (len > n);
            bad += edge_long(&o.d, 50, -k / 2, -400, 50, k - k / 2, -400, n) != (len > n);
        }
    }
    snprintf(what, sizeof what, "%s: lengths across the view", name);
    check(what, bad, 0);

    /* Seen end on, far away: 160 world units from depth 2000 to 2160, 60
       below the eye: 0.46 pixels on the screen (H x 60 x (1/2000 -
       1/2160)), not long at any threshold, though H x its length / its
       nearer depth, 16.6, would be. */
    snprintf(what, sizeof what, "%s: a far edge seen end on is short", name);
    check(what, edge_long(&o.d, 0, -60, -2000, 0, -60, -2160, 8), 0);
    /* The same edge nearer: from depth 40 to 200: H x 60 x (1/40 - 1/200)
       = 250 pixels. */
    snprintf(what, sizeof what, "%s: a near edge seen end on", name);
    check(what, edge_long(&o.d, 0, -60, -40, 0, -60, -200, 240), 1);
    check(what, edge_long(&o.d, 0, -60, -40, 0, -60, -200, 260), 0);

    /* Across the near plane (32 world units, 128 GTE units) and behind the
       camera: H x the view-space length / the near plane's depth. */
    bad = 0;
    for (i = 0; i < 400; i++) {
        int ax = rand_in(-300, 300), ay = rand_in(-300, 300), az = rand_in(-30, 300);
        int bx = rand_in(-300, 300), by = rand_in(-300, 300), bz = rand_in(-300, -40);
        int n = rand_in(8, 1023);
        double ex = 4.0 * (bx - ax), ey = 4.0 * (by - ay), ez = 4.0 * (bz - az);
        double est = h * sqrt(ex * ex + ey * ey + ez * ez) / nz;

        if (est > n * 0.999 && est < n * 1.001)
            continue;
        bad += edge_long(&o.d, ax, ay, az, bx, by, bz, n) != (est > n);
    }
    snprintf(what, sizeof what, "%s: edges across the near plane", name);
    check(what, bad, 0);
    snprintf(what, sizeof what, "%s: an edge behind the camera", name);
    /* 100 world units across, 400 GTE units: 208 x 400 / 128 = 650 pixels
       (the float path's H, 207.8, gives 649.5). */
    check(what, edge_long(&o.d, -50, 0, 100, 50, 0, 100, 640), 1);
    check(what, edge_long(&o.d, -50, 0, 100, 50, 0, 100, 660), 0);

    /* Just beyond the near plane, between it and the integer depth
       ordering starts at: measured on the screen, not by the estimate.
       near_f 64.25 GTE units (z_near 16.0625 x scale 4), near_z 65, H 100;
       a model scaled by 1/8 puts model z -129 at depth 64.5: an edge on
       the axis from there to depth 80 is a point on the screen, though the
       estimate would make it 100 x 15.5 / 65 = 23.8 pixels. */
    if (mode == JB_GEOMETRY_GTE) {
        jbi_scene ns;
        jbi_geom_draw nd;
        jb_camera cam;
        jb_mat4 eighth = jb_mat4_scale(0.125f, 0.125f, 0.125f);
        int32_t a[3] = {0, 0, -129 * 256}, b[3] = {0, 0, -160 * 256};
        int32_t c2[3] = {-40 * 256, 0, -129 * 256}, d2[3] = {40 * 256, 0, -129 * 256};

        jbi_scene_init(&ns);
        memset(&cam, 0, sizeof cam);
        cam.target.z = -1.0f, cam.z_near = 16.0625f, cam.projection = 100.0f;
        check("near plane: camera", jbi_scene_set_camera(&ns, &cam, detail, sizeof detail), JB_OK);
        check("near plane: set-up", jbi_geom_begin(&nd, &ns, &eighth, 320, 240, 256, 200, "t",
                                                   detail, sizeof detail),
              JB_OK);
        check("near plane: near_f", nd.near_f == 64.25 && nd.near_z == 65 && nd.r.h == 100, 1);
        check("near plane: an edge along the axis just beyond it",
              jbi_geom_edge_long(&nd, a, b, 8), 0);
        check("near plane: either end first", jbi_geom_edge_long(&nd, b, a, 8), 0);
        /* 80 model units across at depth 64.5: 40 GTE units, 62.0 pixels. */
        check("near plane: across it, 62 pixels",
              jbi_geom_edge_long(&nd, c2, d2, 61) == 1 && jbi_geom_edge_long(&nd, c2, d2, 63) == 0,
              1);
    }

    /* Either end first, the same answer, over edges of every kind (in
       front, across the near plane, behind, far off to the side). */
    for (i = 0; i < 4000; i++) {
        int a[3], b[3], n = rand_in(8, 1023), x, y;

        for (k = 0; k < 3; k++) {
            a[k] = rand_in(-8000, 8000);
            b[k] = rand_in(-8000, 8000);
        }
        if (i % 4 == 0)
            b[2] = a[2]; /* across the view */
        x = edge_long(&o.d, a[0], a[1], a[2], b[0], b[1], b[2], n);
        y = edge_long(&o.d, b[0], b[1], b[2], a[0], a[1], a[2], n);
        asym += x != y;
    }
    snprintf(what, sizeof what, "%s: either end first", name);
    check(what, asym, 0);
}

/* ------------------------------------------------------------------------ */
/* No cracks */

enum { MAX_PV = 4 * JBI_GEOM_PIECES_MAX };

typedef struct face_pieces {
    int count;
    jbi_geom_piece p[JBI_GEOM_PIECES_MAX];
} face_pieces;

static int keep_piece(void *user, const jbi_geom_piece *p)
{
    face_pieces *fp = (face_pieces *)user;

    if (fp->count < JBI_GEOM_PIECES_MAX)
        fp->p[fp->count] = *p;
    fp->count++;
    return 0;
}

static int same_pvert(const jbi_geom_pvert *a, const jbi_geom_pvert *b)
{
    return a->gv[0] == b->gv[0] && a->gv[1] == b->gv[1] && a->gv[2] == b->gv[2] &&
           a->fp[0] == b->fp[0] && a->fp[1] == b->fp[1] && a->fp[2] == b->fp[2] &&
           a->normal.x == b->normal.x && a->normal.y == b->normal.y &&
           a->normal.z == b->normal.z && a->color == b->color && a->u == b->u && a->v == b->v;
}

/* Where p lies on the segment a b (model space, exact: the values are
   multiples of 1/256 within 2^15, so these products are exact in double):
   -1 off it, else the fraction of the way from a, times |b - a|^2. */
static double on_segment(const float *a, const float *b, const float *p)
{
    double e[3], q[3], c[3], t, ll;
    int k;

    for (k = 0; k < 3; k++) {
        e[k] = (double)b[k] - (double)a[k];
        q[k] = (double)p[k] - (double)a[k];
    }
    c[0] = e[1] * q[2] - e[2] * q[1];
    c[1] = e[2] * q[0] - e[0] * q[2];
    c[2] = e[0] * q[1] - e[1] * q[0];
    if (c[0] != 0.0 || c[1] != 0.0 || c[2] != 0.0)
        return -1.0;
    t = e[0] * q[0] + e[1] * q[1] + e[2] * q[2];
    ll = e[0] * e[0] + e[1] * e[1] + e[2] * e[2];
    return t >= 0.0 && t <= ll ? t : -1.0;
}

/* The distinct piece vertices on segment a b, ordered from a. */
static int on_edge(const face_pieces *fp, const float *a, const float *b, jbi_geom_pvert *out,
                   double *at)
{
    int n = 0, i, k, j;

    for (i = 0; i < fp->count; i++)
        for (k = 0; k < fp->p[i].n; k++) {
            const jbi_geom_pvert *v = &fp->p[i].v[k];
            double t = on_segment(a, b, v->fp);
            int dup = 0;

            if (t < 0.0)
                continue;
            for (j = 0; j < n && !dup; j++)
                dup = same_pvert(&out[j], v);
            if (dup || n >= 64)
                continue;
            for (j = n; j > 0 && at[j - 1] > t; j--) {
                out[j] = out[j - 1];
                at[j] = at[j - 1];
            }
            out[j] = *v;
            at[j] = t;
            n++;
        }
    return n;
}

/* Twice the signed area of a piece projected on the plane with normal
   nrm (exact in double). */
static double area2(const jbi_geom_piece *p, const double *nrm)
{
    double s = 0.0;
    int k;

    for (k = 0; k < p->n; k++) {
        const float *a = p->v[k].fp, *b = p->v[(k + 1) % p->n].fp;
        double c[3];

        c[0] = (double)a[1] * b[2] - (double)a[2] * b[1];
        c[1] = (double)a[2] * b[0] - (double)a[0] * b[2];
        c[2] = (double)a[0] * b[1] - (double)a[1] * b[0];
        s += c[0] * nrm[0] + c[1] * nrm[1] + c[2] * nrm[2];
    }
    return s;
}

/* No T-junctions inside a face: no piece vertex strictly inside another
   piece's edge; the pieces' areas sum to the face's; every piece goes
   round the face's way. Returns the faults. */
static int face_faults(const face_pieces *fp, const jb_mesh *m, int face)
{
    const jb_mesh_face *f = &m->faces[face];
    float c[4][3];
    double nrm[3], whole = 0.0, sum = 0.0, e1[3], e2[3];
    int i, k, j, l, faults = 0, n = f->vertices;

    for (k = 0; k < n; k++) {
        c[k][0] = m->positions[f->v[k]].x;
        c[k][1] = m->positions[f->v[k]].y;
        c[k][2] = m->positions[f->v[k]].z;
    }
    for (k = 0; k < 3; k++) {
        e1[k] = (double)c[1][k] - c[0][k];
        e2[k] = (double)c[2][k] - c[0][k];
    }
    nrm[0] = e1[1] * e2[2] - e1[2] * e2[1];
    nrm[1] = e1[2] * e2[0] - e1[0] * e2[2];
    nrm[2] = e1[0] * e2[1] - e1[1] * e2[0];
    {
        jbi_geom_piece whole_p;

        whole_p.n = n;
        for (k = 0; k < n; k++)
            memcpy(whole_p.v[k].fp, c[k], sizeof c[k]);
        whole = area2(&whole_p, nrm);
    }
    for (i = 0; i < fp->count; i++) {
        double a = area2(&fp->p[i], nrm);

        sum += a;
        faults += !(a > 0.0);
        if (!(a > 0.0) && getenv("JB_DEBUG"))
            printf("  piece %d of %d: area %g (n %d)\n", i, fp->count, a, fp->p[i].n);
        for (k = 0; k < fp->p[i].n; k++) {
            const float *ea = fp->p[i].v[k].fp, *eb = fp->p[i].v[(k + 1) % fp->p[i].n].fp;

            for (j = 0; j < fp->count; j++)
                for (l = 0; l < fp->p[j].n; l++) {
                    const float *q = fp->p[j].v[l].fp;
                    double t = on_segment(ea, eb, q);

                    if (t > 0.0 && !(q[0] == eb[0] && q[1] == eb[1] && q[2] == eb[2])) {
                        faults++;
                        if (getenv("JB_DEBUG"))
                            printf("  T-junction: piece %d's vertex on piece %d's edge %d\n",
                                   j, i, k);
                    }
                }
        }
    }
    /* Equal but for double's rounding of the sum (each piece's area is
       exact; their sum, up to 2^63 in units of 2^-16, is not). */
    faults += !(fabs(sum - whole) <= whole * 1e-12);
    if (!(fabs(sum - whole) <= whole * 1e-12) && getenv("JB_DEBUG"))
        printf("  areas: pieces %.17g, face %.17g\n", sum, whole);
    return faults;
}

typedef struct mesh_buf {
    jb_gte_vec pos[256];
    jb_gte_vec nrm[256];
    uint8_t uv[512];
    uint32_t col[256];
    jb_mesh_face faces[128];
    jb_material mat;
    jb_mesh m;
} mesh_buf;

/* A floor of 6 x 6 quads, 200 units each, its vertices' u, v, colours and
   normals all different; and a closed box of 6 quads split as 12
   triangles for the box's case. */
static void floor_mesh(mesh_buf *b)
{
    int i, j, n = 0, nf = 0;

    memset(b, 0, sizeof *b);
    for (j = 0; j <= 6; j++)
        for (i = 0; i <= 6; i++, n++) {
            b->pos[n].x = (int16_t)(-600 + 200 * i);
            b->pos[n].y = (int16_t)(-80 + 3 * ((i * 7 + j * 3) % 5));
            b->pos[n].z = (int16_t)(-1250 + 200 * j);
            b->nrm[n].x = (int16_t)(300 * ((i + j) % 3) - 300);
            b->nrm[n].y = (int16_t)(4000 - 100 * (i % 2));
            b->nrm[n].z = (int16_t)(200 * (j % 3));
            b->uv[2 * n] = (uint8_t)(i * 37 % 256);
            b->uv[2 * n + 1] = (uint8_t)(j * 41 % 256);
            b->col[n] = JB_RGB(40 * i, 30 * j, 200 - 10 * i);
        }
    for (j = 0; j < 6; j++)
        for (i = 0; i < 6; i++) {
            jb_mesh_face *f = &b->faces[nf++];
            int a = j * 7 + i;

            f->vertices = 4;
            f->v[0] = (uint16_t)(a + 7);
            f->v[1] = (uint16_t)(a + 8);
            f->v[2] = (uint16_t)(a + 1);
            f->v[3] = (uint16_t)a;
        }
    b->m.vertex_count = n;
    b->m.positions = b->pos;
    b->m.normals = b->nrm;
    b->m.colors = b->col;
    b->m.uv = b->uv;
    b->m.face_count = nf;
    b->m.faces = b->faces;
    b->m.material_count = 1;
    b->m.materials = &b->mat;
}

static void box_mesh(mesh_buf *b, int tris)
{
    static const int corner[8][3] = {{-1, -1, -1}, {1, -1, -1}, {1, 1, -1}, {-1, 1, -1},
                                     {-1, -1, 1},  {1, -1, 1},  {1, 1, 1},  {-1, 1, 1}};
    /* Anticlockwise from outside. */
    static const int quads[6][4] = {{4, 5, 6, 7}, {1, 0, 3, 2}, {5, 1, 2, 6},
                                    {0, 4, 7, 3}, {7, 6, 2, 3}, {0, 1, 5, 4}};
    int i, k, nf = 0;

    memset(b, 0, sizeof *b);
    for (i = 0; i < 8; i++) {
        b->pos[i].x = (int16_t)(corner[i][0] * 150 + 20);
        b->pos[i].y = (int16_t)(corner[i][1] * 150 - 30);
        b->pos[i].z = (int16_t)(corner[i][2] * 150 - 500);
        b->nrm[i].x = (int16_t)(corner[i][0] * 2365);
        b->nrm[i].y = (int16_t)(corner[i][1] * 2365);
        b->nrm[i].z = (int16_t)(corner[i][2] * 2365);
        b->uv[2 * i] = (uint8_t)(i * 30);
        b->uv[2 * i + 1] = (uint8_t)(255 - i * 25);
        b->col[i] = JB_RGB(30 * i, 255 - 30 * i, 128);
    }
    for (k = 0; k < 6; k++) {
        if (tris) {
            jb_mesh_face *f = &b->faces[nf++], *g = &b->faces[nf++];

            f->vertices = g->vertices = 3;
            f->v[0] = (uint16_t)quads[k][0], f->v[1] = (uint16_t)quads[k][1];
            f->v[2] = (uint16_t)quads[k][2];
            g->v[0] = (uint16_t)quads[k][0], g->v[1] = (uint16_t)quads[k][2];
            g->v[2] = (uint16_t)quads[k][3];
        } else {
            jb_mesh_face *f = &b->faces[nf++];

            f->vertices = 4;
            for (i = 0; i < 4; i++)
                f->v[i] = (uint16_t)quads[k][i];
        }
    }
    b->m.vertex_count = 8;
    b->m.positions = b->pos;
    b->m.normals = b->nrm;
    b->m.colors = b->col;
    b->m.uv = b->uv;
    b->m.face_count = nf;
    b->m.faces = b->faces;
    b->m.material_count = 1;
    b->m.materials = &b->mat;
}

static void no_cracks_mesh(const char *what0, const jbi_geom_draw *d, const jb_mesh *m)
{
    static face_pieces fp[128];
    static jbi_geom_pvert va[64], vb[64];
    static double ta[64], tb[64];
    char what[200];
    int f, g, i, k, l, shared = 0, faults = 0, interior = 0, total = 0, most = 0, split = 0;

    for (f = 0; f < m->face_count; f++) {
        fp[f].count = 0;
        check(what0, jbi_geom_subdivide(d, m, f, keep_piece, &fp[f], NULL), 0);
        check(what0, fp[f].count <= JBI_GEOM_PIECES_MAX, 1);
        total += fp[f].count;
        interior += face_faults(&fp[f], m, f);
    }
    for (f = 0; f < m->face_count; f++) {
        const jb_mesh_face *ff = &m->faces[f];

        for (k = 0; k < ff->vertices; k++) {
            int a = ff->v[k], b = ff->v[(k + 1) % ff->vertices];
            float pa[3], pb[3];
            int na, nb;

            pa[0] = m->positions[a].x, pa[1] = m->positions[a].y, pa[2] = m->positions[a].z;
            pb[0] = m->positions[b].x, pb[1] = m->positions[b].y, pb[2] = m->positions[b].z;
            na = on_edge(&fp[f], pa, pb, va, ta);
            most = na - 1 > most ? na - 1 : most;
            split += na > 2;
            /* The face that goes the other way along it. */
            for (g = 0; g < m->face_count; g++) {
                const jb_mesh_face *gg = &m->faces[g];

                if (g == f)
                    continue;
                for (l = 0; l < gg->vertices; l++)
                    if (gg->v[l] == b && gg->v[(l + 1) % gg->vertices] == a)
                        break;
                if (l == gg->vertices)
                    continue;
                shared++;
                nb = on_edge(&fp[g], pa, pb, vb, tb);
                if (na != nb) {
                    faults++;
                    continue;
                }
                for (i = 0; i < na; i++)
                    faults += !same_pvert(&va[i], &vb[i]) || ta[i] != tb[i];
            }
        }
    }
    snprintf(what, sizeof what, "%s: shared edges cut alike (%d edges, %d split, %d pieces)",
             what0, shared, split, total);
    check(what, faults, 0);
    snprintf(what, sizeof what, "%s: no T-junction inside a face, areas exact", what0);
    check(what, interior, 0);
    snprintf(what, sizeof what, "%s: at most 16 pieces along an edge", what0);
    check(what, most <= 1 << JBI_GEOM_SUBDIV_LEVELS, 1);
    snprintf(what, sizeof what, "%s: something split", what0);
    check(what, split > 0, 1);
}

static void no_cracks(int mode)
{
    static const int thresholds[] = {8, 13, 40, 150};
    static mesh_buf b;
    const char *name = mode == JB_GEOMETRY_GTE ? "GTE" : "float";
    jbi_scene s;
    jbi_geom_draw d;
    jb_camera cam;
    jb_mat4 model;
    char what[120];
    size_t t;
    int kind;

    jbi_scene_init(&s);
    s.geometry = mode;
    for (kind = 0; kind < 3; kind++) {
        memset(&cam, 0, sizeof cam);
        if (kind == 0) {
            /* A floor at a grazing angle, under and behind the camera too. */
            floor_mesh(&b);
            cam.eye.x = 30.0f, cam.eye.y = -40.0f, cam.eye.z = -150.0f;
            cam.target.x = 60.0f, cam.target.y = -60.0f, cam.target.z = -1000.0f;
        } else {
            box_mesh(&b, kind == 2);
            cam.eye.x = 200.0f, cam.eye.y = 160.0f, cam.eye.z = -80.0f;
            cam.target.x = 20.0f, cam.target.y = -30.0f, cam.target.z = -500.0f;
        }
        cam.z_near = 20.0f;
        check("camera", jbi_scene_set_camera(&s, &cam, detail, sizeof detail), JB_OK);
        model = jb_mat4_rotate_y(kind == 0 ? 0.0f : 0.3f);
        for (t = 0; t < sizeof thresholds / sizeof thresholds[0]; t++) {
            check("begin", jbi_geom_begin(&d, &s, &model, 320, 240, 256, 1300, "t", detail,
                                          sizeof detail),
                  JB_OK);
            d.subdivision = thresholds[t];
            snprintf(what, sizeof what, "%s %s, threshold %d", name,
                     kind == 0 ? "floor" : kind == 1 ? "box" : "box of triangles", thresholds[t]);
            no_cracks_mesh(what, &d, &b.m);
        }
    }
}

/* ------------------------------------------------------------------------ */
/* Piece bounds */

static void bounds(int mode)
{
    static one_face o;
    static face_pieces fp;
    static jbi_geom_pvert va[64];
    static double ta[64];
    const char *name = mode == JB_GEOMETRY_GTE ? "GTE" : "float";
    char what[120];
    int i, k, most = 0, edge_most = 0, faults = 0;

    for (i = 0; i < 300; i++) {
        int n = 3 + (i & 1);

        one_face_init(&o, mode, n);
        /* A random convex face: a triangle, or a quad with a fourth corner
           in the wedge beyond the first three's diagonal. */
        for (k = 0; k < 3; k++) {
            o.pos[k].x = (int16_t)rand_in(-1500, 1500);
            o.pos[k].y = (int16_t)rand_in(-1500, 1500);
            o.pos[k].z = (int16_t)rand_in(-3000, 200);
        }
        if (n == 4) {
            /* p3 = p0 + p2 - p1 (a parallelogram) */
            o.pos[3].x = (int16_t)(o.pos[0].x + o.pos[2].x - o.pos[1].x);
            o.pos[3].y = (int16_t)(o.pos[0].y + o.pos[2].y - o.pos[1].y);
            o.pos[3].z = (int16_t)(o.pos[0].z + o.pos[2].z - o.pos[1].z);
        }
        one_face_begin(&o, rand_in(8, 64));
        fp.count = 0;
        jbi_geom_subdivide(&o.d, &o.m, 0, keep_piece, &fp, NULL);
        most = fp.count > most ? fp.count : most;
        for (k = 0; k < n && fp.count <= JBI_GEOM_PIECES_MAX; k++) {
            float a[3], b[3];
            int c;

            a[0] = o.pos[k].x, a[1] = o.pos[k].y, a[2] = o.pos[k].z;
            b[0] = o.pos[(k + 1) % n].x, b[1] = o.pos[(k + 1) % n].y;
            b[2] = o.pos[(k + 1) % n].z;
            c = on_edge(&fp, a, b, va, ta) - 1;
            edge_most = c > edge_most ? c : edge_most;
        }
        if (fp.count <= JBI_GEOM_PIECES_MAX)
            faults += face_faults(&fp, &o.m, 0);
    }
    snprintf(what, sizeof what, "%s: at most 256 pieces a face (most %d)", name, most);
    check(what, most <= JBI_GEOM_PIECES_MAX && most > 64, 1);
    snprintf(what, sizeof what, "%s: at most 16 along an edge (most %d)", name, edge_most);
    check(what, edge_most, 1 << JBI_GEOM_SUBDIV_LEVELS);
    snprintf(what, sizeof what, "%s: random faces tiled exactly", name);
    check(what, faults, 0);
}

/* ------------------------------------------------------------------------ */
/* jbi_geom_mesh_face */

typedef struct polys {
    int calls, n;
    jbi_geom_poly p[512];
    int count[512];
} polys;

static int keep_polys(void *user, const jbi_geom_poly *p, int count)
{
    polys *ps = (polys *)user;
    int k;

    ps->count[ps->calls++] = count;
    for (k = 0; k < count && ps->n < 512; k++)
        ps->p[ps->n++] = p[k];
    return 0;
}

static int same_poly(const jbi_geom_poly *a, const jbi_geom_poly *b)
{
    int i, same = a->n == b->n && a->bucket == b->bucket && a->exact == b->exact &&
                  a->passes == b->passes && a->material == b->material;

    for (i = 0; i < a->n && same; i++) {
        const jbi_geom_vertex *x = &a->v[i], *y = &b->v[i];

        same = x->x == y->x && x->y == y->y && x->sx == y->sx && x->sy == y->sy &&
               x->z == y->z && x->zf == y->zf && x->color == y->color && x->u == y->u &&
               x->v == y->v && x->pcolor == y->pcolor && x->pu == y->pu && x->pv == y->pv;
    }
    return same;
}

static int stop_at(void *user, const jbi_geom_poly *p, int count)
{
    int *left = (int *)user;

    (void)p;
    (void)count;
    return --*left == 0 ? 7 : 0;
}

static void mesh_face(int mode)
{
    static one_face o;
    static polys ps;
    const char *name = mode == JB_GEOMETRY_GTE ? "GTE" : "float";
    jbi_geom_poly p[2];
    char what[120];
    int count, i, k, ok, left;

    one_face_init(&o, mode, 4);
    o.pos[0].x = -100, o.pos[0].y = -100, o.pos[0].z = -400;
    o.pos[1].x = 100, o.pos[1].y = -100, o.pos[1].z = -400;
    o.pos[2].x = 100, o.pos[2].y = 100, o.pos[2].z = -400;
    o.pos[3].x = -100, o.pos[3].y = 100, o.pos[3].z = -400;
    /* Off, and shorter than the threshold: the face itself. */
    for (i = 0; i < 2; i++) {
        one_face_begin(&o, i == 0 ? 0 : 200);
        count = jbi_geom_face(&o.s.gte, &o.d, &o.m, 0, p);
        memset(&ps, 0, sizeof ps);
        check("mesh face", jbi_geom_mesh_face(&o.s.gte, &o.d, &o.m, 0, keep_polys, &ps), 0);
        snprintf(what, sizeof what, "%s: %s, the face itself", name,
                 i == 0 ? "off" : "shorter than the threshold");
        check(what, ps.calls == 1 && ps.count[0] == count && count == 1 &&
                        same_poly(&ps.p[0], &p[0]),
              1);
    }
    /* Split: 16 pieces, each exact here, in the face's bucket, all facing
       the eye in both outputs. */
    one_face_begin(&o, 40);
    count = jbi_geom_face(&o.s.gte, &o.d, &o.m, 0, p);
    memset(&ps, 0, sizeof ps);
    jbi_geom_mesh_face(&o.s.gte, &o.d, &o.m, 0, keep_polys, &ps);
    ok = ps.calls == 16;
    for (k = 0; k < ps.n; k++)
        ok &= ps.p[k].bucket == p[0].bucket && ps.p[k].passes == p[0].passes &&
              ps.p[k].exact && ps.p[k].n == 4;
    snprintf(what, sizeof what, "%s: 16 exact pieces, the face's bucket, both outputs", name);
    check(what, ok && count == 1, 1);
    /* A face cut by the near plane into two: every piece in the bucket of
       the average of both polygons' depths, none culled. */
    o.pos[0].x = -300, o.pos[0].y = -60, o.pos[0].z = 100;
    o.pos[1].x = 300, o.pos[1].y = -60, o.pos[1].z = 100;
    o.pos[2].x = 300, o.pos[2].y = -60, o.pos[2].z = -900;
    o.pos[3].x = -300, o.pos[3].y = -60, o.pos[3].z = -900;
    one_face_begin(&o, 30);
    count = jbi_geom_face(&o.s.gte, &o.d, &o.m, 0, p);
    memset(&ps, 0, sizeof ps);
    jbi_geom_mesh_face(&o.s.gte, &o.d, &o.m, 0, keep_polys, &ps);
    ok = count == 2 && ps.calls > 16;
    for (k = 1; k < ps.n; k++)
        ok &= ps.p[k].bucket == ps.p[0].bucket && ps.p[k].passes == 0;
    {
        int b0 = p[0].bucket < p[1].bucket ? p[0].bucket : p[1].bucket;
        int b1 = p[0].bucket < p[1].bucket ? p[1].bucket : p[0].bucket;

        ok &= ps.p[0].bucket >= b0 && ps.p[0].bucket <= b1;
    }
    snprintf(what, sizeof what, "%s: a cut face's pieces, one bucket (%d)", name, ps.calls);
    check(what, ok, 1);
    /* Seen from below every piece is culled. */
    for (i = 0; i < 4; i++)
        o.pos[i].y = 60;
    one_face_begin(&o, 30);
    memset(&ps, 0, sizeof ps);
    jbi_geom_mesh_face(&o.s.gte, &o.d, &o.m, 0, keep_polys, &ps);
    snprintf(what, sizeof what, "%s: a culled face gives no pieces", name);
    check(what, ps.calls, 0);
    /* Faces seen almost edge on, which their corners turn away (searched
       for among quads whose plane passes within a few units of the eye):
       some have pieces whose own corners face the eye, which are drawn,
       all in the face's bucket. */
    {
        int found = 0, e, z, j, same = 1;

        for (z = 900; z <= 2400 && found < 3; z += 50)
            for (e = -12; e <= 12 && found < 3; e++) {
                /* Through (x, -60, -300) and (x, -60 z / 300 + e, -z): the
                   eye's plane when e is 0. */
                o.pos[0].x = -250, o.pos[0].y = -60, o.pos[0].z = -300;
                o.pos[1].x = 250, o.pos[1].y = -60, o.pos[1].z = -300;
                o.pos[2].x = 250, o.pos[2].y = (int16_t)(-60 * z / 300 + e);
                o.pos[2].z = (int16_t)-z;
                o.pos[3].x = -250, o.pos[3].y = o.pos[2].y, o.pos[3].z = (int16_t)-z;
                one_face_begin(&o, 8);
                count = jbi_geom_face(&o.s.gte, &o.d, &o.m, 0, p);
                memset(&ps, 0, sizeof ps);
                jbi_geom_mesh_face(&o.s.gte, &o.d, &o.m, 0, keep_polys, &ps);
                if (count == 0 && ps.n > 0) {
                    found++;
                    for (j = 1; j < ps.n; j++)
                        same &= ps.p[j].bucket == ps.p[0].bucket;
                }
            }
        snprintf(what, sizeof what,
                 "%s: faces their corners cull still draw pieces that face the eye", name);
        check(what, found > 0 && same, 1);
    }
    /* Off the frame: nothing (the splitter would have culled the face). */
    o.pos[0].x = 3000, o.pos[0].y = -100, o.pos[0].z = -400;
    o.pos[1].x = 3200, o.pos[1].y = -100, o.pos[1].z = -400;
    o.pos[2].x = 3200, o.pos[2].y = 100, o.pos[2].z = -400;
    o.pos[3].x = 3000, o.pos[3].y = 100, o.pos[3].z = -400;
    one_face_begin(&o, 8);
    memset(&ps, 0, sizeof ps);
    jbi_geom_mesh_face(&o.s.gte, &o.d, &o.m, 0, keep_polys, &ps);
    snprintf(what, sizeof what, "%s: a face off the frame gives no pieces", name);
    check(what, ps.calls, 0);
    if (mode == JB_GEOMETRY_FLOAT) {
        /* At subnormal scales (near 2^-149, view positions 2^-147 times the
           model's), where float rounding is a whole step whatever the
           value, nothing is left out by the frame's planes: the same face
           off the frame gives its pieces, for the splitter to cull. */
        jb_camera cam;
        jb_mat4 tiny = jb_mat4_identity();

        o.pos[0].x = 5, o.pos[0].y = 0, o.pos[0].z = 1;
        o.pos[1].x = 7, o.pos[1].y = 0, o.pos[1].z = 1;
        o.pos[2].x = 7, o.pos[2].y = 0, o.pos[2].z = -1;
        o.pos[3].x = 5, o.pos[3].y = 0, o.pos[3].z = -1;
        o.mat.double_sided = 1;
        memset(&cam, 0, sizeof cam);
        cam.target.z = -1.0f, cam.projection = 100.0f, cam.z_near = 0x1p-149f;
        check("tiny: camera", jbi_scene_set_camera(&o.s, &cam, detail, sizeof detail), JB_OK);
        tiny.m[0] = 0x1p-149f, tiny.m[5] = 0.0f, tiny.m[9] = 0x1p-149f, tiny.m[10] = 0.0f;
        tiny.m[14] = -0x1p-149f;
        check("tiny: set-up", jbi_geom_begin(&o.d, &o.s, &tiny, 320, 240, 256, 32767, "t", detail,
                                             sizeof detail),
              JB_OK);
        o.d.subdivision = 8;
        memset(&ps, 0, sizeof ps);
        jbi_geom_mesh_face(&o.s.gte, &o.d, &o.m, 0, keep_polys, &ps);
        check("float: at subnormal scales nothing is left out", ps.calls > 1, 1);
        o.mat.double_sided = 0;
        jbi_scene_init(&o.s);
        o.s.geometry = mode;
        one_face_begin(&o, 8);
    }
    /* emit's answer stops it. */
    o.pos[0].x = -300, o.pos[0].y = -60, o.pos[0].z = 100;
    o.pos[1].x = 300, o.pos[1].y = -60, o.pos[1].z = 100;
    o.pos[2].x = 300, o.pos[2].y = -60, o.pos[2].z = -900;
    o.pos[3].x = -300, o.pos[3].y = -60, o.pos[3].z = -900;
    left = 3;
    snprintf(what, sizeof what, "%s: emit stops it", name);
    check(what, jbi_geom_mesh_face(&o.s.gte, &o.d, &o.m, 0, stop_at, &left), 7);
    check(what, left, 0);
}

/* ------------------------------------------------------------------------ */
/* The API */

static jb_context *make(int scale, int subdivision)
{
    jb_config c;

    memset(&c, 0, sizeof c);
    c.scale = scale;
    c.subdivision = subdivision;
    return must_create(&c);
}

static void validation(void)
{
    static const int bad[] = {-1, 1, 7, 1024, 100000, -1023};
    static const int good[] = {0, 8, 9, 64, 1023};
    jb_config c;
    jb_result r;
    jb_context *jb;
    char want[160];
    size_t i;

    memset(&c, 0, sizeof c);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        c.subdivision = bad[i];
        check("jb_create: a bad threshold", jb_create(&c, &r) == NULL, 1);
        check("jb_create: a bad threshold's result", r, JB_ERROR_INVALID_ARGUMENT);
    }
    for (i = 0; i < sizeof good / sizeof good[0]; i++) {
        c.subdivision = good[i];
        jb = must_create(&c);
        check("jb_create: a threshold kept", jb->api->scene.subdivision, good[i]);
        jb_destroy(jb);
    }
    jb = make(1, 0);
    check("default: off", jb->api->scene.subdivision, 0);
    check("set 16", jb_set_subdivision(jb, 16), JB_OK);
    check("set 16: kept", jb->api->scene.subdivision, 16);
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        check("set: a bad threshold", jb_set_subdivision(jb, bad[i]), JB_ERROR_INVALID_ARGUMENT);
        snprintf(want, sizeof want,
                 "jb_set_subdivision: threshold %d is not 0 (off) or 8..1023 pixels", bad[i]);
        check_str("set: a bad threshold's detail", jb_error_string(jb), want);
        check("set: a refusal keeps the threshold", jb->api->scene.subdivision, 16);
    }
    check("set 0", jb_set_subdivision(jb, 0), JB_OK);
    check("set 0: off", jb->api->scene.subdivision, 0);
    check("set: jb NULL", jb_set_subdivision(NULL, 16), JB_ERROR_INVALID_ARGUMENT);
    jb_destroy(jb);
}

/* A textured quad floor seen from above at a slant, large on the screen. */
typedef struct floor_draw {
    jb_texture tex;
    jb_gte_vec pos[4];
    uint8_t uv[8];
    jb_mesh_face f;
    jb_material mat;
    jb_mesh m;
} floor_draw;

static void floor_draw_init(jb_context *jb, floor_draw *fd)
{
    uint16_t texels[32 * 32];
    jb_texture_desc td;
    jb_camera cam;
    int i;

    memset(fd, 0, sizeof *fd);
    for (i = 0; i < 32 * 32; i++)
        texels[i] = (uint16_t)((((i % 32) / 4 + (i / 32) / 4) & 1) ? JB_RGB15(31, 28, 8)
                                                                   : JB_RGB15(4, 8, 25));
    memset(&td, 0, sizeof td);
    td.width = td.height = 32;
    td.depth = JB_TEX_15BIT;
    td.texels = texels;
    check("floor texture", jb_texture_create(jb, &td, &fd->tex), JB_OK);
    fd->pos[0].x = -400, fd->pos[0].y = 0, fd->pos[0].z = 300;
    fd->pos[1].x = 400, fd->pos[1].y = 0, fd->pos[1].z = 300;
    fd->pos[2].x = 400, fd->pos[2].y = 0, fd->pos[2].z = -1500;
    fd->pos[3].x = -400, fd->pos[3].y = 0, fd->pos[3].z = -1500;
    fd->uv[0] = 0, fd->uv[1] = 31, fd->uv[2] = 31, fd->uv[3] = 31;
    fd->uv[4] = 31, fd->uv[5] = 0, fd->uv[6] = 0, fd->uv[7] = 0;
    fd->f.vertices = 4;
    fd->f.v[0] = 0, fd->f.v[1] = 1, fd->f.v[2] = 2, fd->f.v[3] = 3;
    fd->mat.texture = &fd->tex;
    fd->mat.unlit = 1;
    fd->m.vertex_count = 4;
    fd->m.positions = fd->pos;
    fd->m.uv = fd->uv;
    fd->m.face_count = 1;
    fd->m.faces = &fd->f;
    fd->m.material_count = 1;
    fd->m.materials = &fd->mat;
    memset(&cam, 0, sizeof cam);
    cam.eye.y = 120.0f, cam.eye.z = 200.0f;
    cam.target.y = 0.0f, cam.target.z = -400.0f;
    check("floor camera", jb_set_camera(jb, &cam), JB_OK);
}

/* A frame of two draws of the floor (the second moved), with per-draw
   thresholds s0 and s1, the context's set to c0 before the first and c1
   between them: its hash and records. */
static uint64_t two_draws(jb_context *jb, floor_draw *fd, int c0, int s0, int c1, int s1,
                          int *records)
{
    jb_mesh_draw md;
    jb_mat4 moved = jb_mat4_translate(100.0f, 20.0f, -200.0f);
    const uint8_t *px;
    uint64_t h = 1469598103934665603ull;
    int w, hh, i;

    check("two draws: begin", jb_begin_frame(jb, JB_RGB(10, 10, 10)), JB_OK);
    check("two draws: c0", jb_set_subdivision(jb, c0), JB_OK);
    memset(&md, 0, sizeof md);
    md.mesh = &fd->m;
    md.subdivision = s0;
    check("two draws: first", jb_draw_mesh_ex(jb, &md), JB_OK);
    check("two draws: c1", jb_set_subdivision(jb, c1), JB_OK);
    md.model = &moved;
    md.subdivision = s1;
    check("two draws: second", jb_draw_mesh_ex(jb, &md), JB_OK);
    *records = jb->api->frame_ot->count;
    check("two draws: end", jb_end_frame(jb), JB_OK);
    px = jb_frame(jb, &w, &hh);
    for (i = 0; i < w * hh * 4; i++) {
        h ^= px[i];
        h *= 1099511628211ull;
    }
    return h;
}

static void precedence(void)
{
    jb_context *jb = make(2, 0);
    static floor_draw fd;
    jb_mesh_draw md;
    uint64_t none, sub, h;
    int rn, rs, r;
    char want[160];
    static const int bad[] = {-2, 1, 7, 1024, 5000};
    size_t i;

    floor_draw_init(jb, &fd);
    none = two_draws(jb, &fd, 0, 0, 0, 0, &rn);
    sub = two_draws(jb, &fd, 24, 0, 24, 0, &rs);
    check("subdivided: a different frame", none != sub, 1);
    check("subdivided: more records", rs > 4 * rn, 1);
    printf("precedence: %d records unsubdivided, %d at 24 pixels\n", rn, rs);
    h = two_draws(jb, &fd, 0, 24, 0, 24, &r);
    check("the draw's own threshold, the context's off", h == sub && r == rs, 1);
    h = two_draws(jb, &fd, 16, 24, 300, 24, &r);
    check("the draw's own threshold over the context's", h == sub && r == rs, 1);
    h = two_draws(jb, &fd, 24, JB_SUBDIVISION_OFF, 24, JB_SUBDIVISION_OFF, &r);
    check("JB_SUBDIVISION_OFF over the context's", h == none && r == rn, 1);
    /* The context's as it is at each call: the first draw off, the second
       at 24, and the same frame from the draws' own thresholds. */
    h = two_draws(jb, &fd, 0, 0, 24, 0, &r);
    check("the context's at the call", h == two_draws(jb, &fd, 0, JB_SUBDIVISION_OFF, 0, 24, &rs),
          1);
    check("the context's at the call: records", r, rs);
    check("between: both", none != h && sub != h, 1);

    /* Refusals: nothing recorded, the failure latched. */
    jb_begin_frame(jb, 0);
    memset(&md, 0, sizeof md);
    md.mesh = &fd.m;
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        md.subdivision = bad[i];
        check("draw: a bad threshold", jb_draw_mesh_ex(jb, &md), JB_ERROR_INVALID_ARGUMENT);
        snprintf(want, sizeof want,
                 "jb_draw_mesh_ex: subdivision %d is not 0, JB_SUBDIVISION_OFF (-1) or 8..1023",
                 bad[i]);
        check_str("draw: a bad threshold's detail", jb_error_string(jb), want);
        check("draw: nothing recorded", jb->api->frame_ot->count, 0);
    }
    jb_end_frame(jb);
    jb_destroy(jb);
}

/* A frame full of pieces: JB_ERROR_OUT_OF_MEMORY, with what came before
   kept, as for any draw: a red rectangle drawn first, at the top left,
   which the floor never reaches, is still there when the frame shows, and
   so are pieces of the floor recorded before the frame filled. */
static void full_frame(void)
{
    jb_config c;
    jb_context *jb;
    static floor_draw fd;
    jb_mesh_draw md;
    jb_rect rect;
    const uint8_t *px;
    int w, h, x, y, red = 0, floor = 0;

    memset(&c, 0, sizeof c);
    c.max_primitives = 40;
    jb = must_create(&c);
    floor_draw_init(jb, &fd);
    jb_begin_frame(jb, 0);
    memset(&rect, 0, sizeof rect);
    rect.x = 2, rect.y = 2, rect.w = 6, rect.h = 4, rect.color = JB_RGB(255, 0, 0);
    check("full frame: the rectangle", jb_draw_rect(jb, &rect), JB_OK);
    memset(&md, 0, sizeof md);
    md.mesh = &fd.m;
    md.subdivision = 8;
    check("full frame", jb_draw_mesh_ex(jb, &md), JB_ERROR_OUT_OF_MEMORY);
    check("full frame: the records before kept", jb->api->frame_ot->count, 40);
    check("full frame: ends", jb_end_frame(jb), JB_ERROR_OUT_OF_MEMORY);
    px = jb_frame(jb, &w, &h);
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            const uint8_t *p = px + 4 * (y * w + x);

            if (p[0] > 240 && p[1] < 16 && p[2] < 16)
                red += x >= 2 && x < 8 && y >= 2 && y < 6;
            else
                floor += p[0] != 0 || p[1] != 0 || p[2] != 0;
        }
    check("full frame: the rectangle drawn before it shows", red, 24);
    check("full frame: the pieces recorded before it show", floor > 100, 1);
    jb_destroy(jb);
}

int main(void)
{
    split_counts(JB_GEOMETRY_GTE);
    split_counts(JB_GEOMETRY_FLOAT);
    metric(JB_GEOMETRY_GTE);
    metric(JB_GEOMETRY_FLOAT);
    no_cracks(JB_GEOMETRY_GTE);
    no_cracks(JB_GEOMETRY_FLOAT);
    bounds(JB_GEOMETRY_GTE);
    bounds(JB_GEOMETRY_FLOAT);
    mesh_face(JB_GEOMETRY_GTE);
    mesh_face(JB_GEOMETRY_FLOAT);
    validation();
    precedence();
    full_frame();
    return finish("geom_subdiv");
}
