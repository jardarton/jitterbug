/*
 * stats_internal: the frame's statistics (jb_frame_stats) where the public
 * API cannot show what is checked. Built from the library's sources, as
 * backend_factory is, to read the context's internals.
 *
 *   full_stops   a mesh draw into a full frame does the geometry of the
 *                face that finds it full and nothing after: the scene's
 *                private GTE holds that face's projection afterwards, as
 *                after drawing that face alone, not the last face's; and
 *                its faces are all counted dropped
 *   saturate     counts and the frame number past INT_MAX stay at INT_MAX
 */
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "api/api.h"

static int failures, checks;

static int check(const char *what, long long got, long long want)
{
    ++checks;
    if (got == want)
        return 1;
    ++failures;
    printf("FAIL %s: got %lld, want %lld\n", what, got, want);
    return 0;
}

static jb_context *make(int max_primitives)
{
    jb_config c;
    jb_result r = JB_OK;
    jb_context *jb;

    memset(&c, 0, sizeof c);
    c.max_primitives = max_primitives;
    c.threads = 1;
    jb = jb_create(&c, &r);
    if (jb == NULL) {
        printf("FAIL jb_create: %s\n", jb_result_string(r));
        exit(2);
    }
    return jb;
}

/* Three quads apart on the screen, each its own projection. */
static const jb_gte_vec quads[12] = {
    {-300, -200, 0}, {-100, -200, 0}, {-100, 0, 0}, {-300, 0, 0},
    {100, -200, 0},  {300, -200, 0},  {300, 0, 0},  {100, 0, 0},
    {-100, 100, 0},  {100, 100, 0},   {100, 250, 0}, {-100, 250, 0}};
static const jb_mesh_face quad_faces[3] = {
    {{0, 1, 2, 3}, 4, 0}, {{4, 5, 6, 7}, 4, 0}, {{8, 9, 10, 11}, 4, 0}};

static void mesh_of(jb_mesh *mesh, jb_material *m, int faces)
{
    memset(m, 0, sizeof *m);
    m->color = JB_RGB(200, 100, 50);
    m->unlit = 1;
    m->double_sided = 1;
    memset(mesh, 0, sizeof *mesh);
    mesh->vertex_count = 12;
    mesh->positions = quads;
    mesh->face_count = faces;
    mesh->faces = quad_faces;
    mesh->material_count = 1;
    mesh->materials = m;
}

/* The scene GTE's screen positions after a frame drawing a rectangle and
   the mesh's first faces, in a frame of max_primitives (0: the default). */
static void gte_after(int max_primitives, int faces, uint32_t sxy[3], jb_stats *s)
{
    jb_context *jb = make(max_primitives);
    jb_mat4 model = jb_mat4_translate(0.0f, 0.0f, -1000.0f);
    jb_material m;
    jb_mesh mesh;
    jb_rect r;
    int k;

    mesh_of(&mesh, &m, faces);
    memset(&r, 0, sizeof r);
    r.w = r.h = 1;
    jb_begin_frame(jb, 0);
    jb_draw_rect(jb, &r);
    jb_draw_mesh(jb, &mesh, &model);
    for (k = 0; k < 3; ++k)
        sxy[k] = jbi_gte_read_data(&jb->api->scene.gte, JBI_GTE_SXY0 + k);
    jb_end_frame(jb);
    jb_frame_stats(jb, s);
    jb_destroy(jb);
}

static void full_stops(void)
{
    uint32_t full[3], first[3], all[3];
    jb_stats s, t;

    gte_after(1, 3, full, &s);
    gte_after(0, 1, first, &t);
    gte_after(0, 3, all, &t);
    check("full stops: the last face's projection differs", full[2] != all[2], 1);
    check("full stops: the first face's projection", memcmp(full, first, sizeof full), 0);
    check("full stops: faces", s.faces, 3);
    check("full stops: dropped", s.dropped_full, 3);
    check("full stops: refused once", s.refused, 1);
    check("full stops: records", s.records, 1);
}

static void saturate(void)
{
    jb_context *jb = make(0);
    jb_stats s;
    jb_rect r;

    memset(&r, 0, sizeof r);
    r.w = r.h = 1;
    jb->api->frames_ended = (uint64_t)INT_MAX + 7;
    jb_begin_frame(jb, 0);
    jb->api->counts.draws = (uint64_t)INT_MAX - 1;
    jb->api->counts.console_draws = 0xffffffffull;
    jb_draw_rect(jb, &r);
    jb_draw_rect(jb, &r);
    jb_prim_rect(jb, &r);
    jb_end_frame(jb);
    jb_frame_stats(jb, &s);
    check("saturate: frame", s.frame, INT_MAX);
    check("saturate: draws", s.draws, INT_MAX);
    check("saturate: console", s.console_draws, INT_MAX);
    check("saturate: recorded", s.draws_recorded, 2);
    jb_destroy(jb);
}

int main(void)
{
    full_stops();
    saturate();
    printf("stats_internal: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
