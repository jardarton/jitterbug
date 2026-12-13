/*
 * jb-view's png and inspect verbs (cli.h): one frame, written as PNGs and
 * reported on from its statistics (jb_frame_stats) and debug draw IDs
 * (jb_frame_ids, jb_debug_record).
 */
#include "cli.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The PNGs asked for, from the frame kept. 1, or 0 when one failed. */
static int write_outputs(const jv_cli *cli, const jv_capture *cap)
{
    jv_image im;
    int ok = 1;

    if (cli->out != NULL) {
        im.width = cap->width;
        im.height = cap->height;
        im.rgba = cap->rgba;
        ok = jv_write_png(cli->out, &im) && ok;
    }
    if (cli->ids != NULL && ok) {
        if (!jv_ids_image(&im, cap))
            return 0;
        ok = jv_write_png(cli->ids, &im);
        jv_image_free(&im);
    }
    if (cli->buckets != NULL && ok) {
        if (!jv_buckets_image(&im, cap))
            return 0;
        ok = jv_write_png(cli->buckets, &im);
        jv_image_free(&im);
    }
    return ok;
}

static int palette_ok(const jv_cli *cli, const jv_view *v)
{
    int n = v->palettes > 0 ? v->palettes : 1;

    if (v->assets->kind == JV_TEXTURE && cli->scene.palette >= n) {
        jv_error("--palette %d: %s has %d palette%s (0..%d)", cli->scene.palette, cli->input,
                 v->palettes, v->palettes == 1 ? "" : "s", n - 1);
        return 0;
    }
    return 1;
}

int jv_png(const jv_cli *cli)
{
    jv_assets a;
    jv_view v;
    jv_capture cap;
    char err[512];
    int status = jv_open(cli, &a, &v, cli->sw.widescreen);

    if (status != JV_EXIT_OK)
        return status;
    if (!palette_ok(cli, &v)) {
        status = JV_EXIT_FAIL;
    } else if ((cli->ids != NULL || cli->buckets != NULL || cli->strict) &&
               !jv_view_ids(&v, 1, err, sizeof err)) {
        jv_error("%s", err);
        status = JV_EXIT_FAIL;
    } else if (!jv_view_capture(&v, &cli->scene, NULL, &cap, err, sizeof err)) {
        jv_error("%s", err);
        status = JV_EXIT_FAIL;
    } else {
        if (!write_outputs(cli, &cap)) {
            status = JV_EXIT_FAIL;
        } else {
            if (cli->out != NULL)
                printf("%s: %d x %d\n", cli->out, cap.width, cap.height);
            if (cli->ids != NULL)
                printf("%s: %d x %d (draw IDs)\n", cli->ids, cap.width, cap.height);
            if (cli->buckets != NULL)
                printf("%s: %d x %d (first-bucket map)\n", cli->buckets, cap.width, cap.height);
            if (jv_report_refused(&cap.stats, NULL))
                status = JV_EXIT_REFUSED;
            else if (cli->strict && jv_strict_fails(cli, &v, &cap, NULL))
                status = JV_EXIT_STRICT;
        }
        jv_capture_free(&cap);
    }
    jv_view_close(&v);
    jv_assets_free(&a);
    return status;
}

/* ------------------------------------------------------------------------ */
/* inspect */

/* What a draw left undrawn was found to be, drawn alone. */
enum { WHY_UNKNOWN = 0, WHY_HIDDEN, WHY_NO_PIXELS };

enum { CLASSIFY_MAX = 256 }; /* draws drawn alone at most */
enum { PROBE_MAX = 256 };    /* blended faces probed at most */

typedef struct report {
    const jv_cli *cli;
    const jv_view *v;
    const jv_capture *cap;
    jv_camera cam;
    unsigned long *pixels;  /* [count + 1]: pixels showing each ID */
    long *probe;            /* [count + 1]: a blended face showing no ID: its
                               pixels with its own blending off, every other
                               face as it is; -1 not probed (or not such) */
    unsigned long none, console, other, total, visible;
    uint32_t *undrawn;      /* IDs */
    int *why;
    uint32_t undrawn_count, drawn_count, unprobed, unprobable;
    int status;
} report;

static const char *kind_name(int kind)
{
    return kind == JB_DEBUG_MESH_FACE   ? "mesh face"
           : kind == JB_DEBUG_BILLBOARD ? "billboard"
           : kind == JB_DEBUG_LINE3D    ? "3D line"
                                        : "2D";
}

static const char *why_name(int why)
{
    return why == WHY_HIDDEN      ? "hidden"
           : why == WHY_NO_PIXELS ? "no pixels"
                                  : "not drawn alone";
}

static int face_blends(const report *r, int face)
{
    const jb_mesh *m = &r->v->mesh;

    return r->v->assets->kind == JV_MESH && face >= 0 && face < m->face_count &&
           m->materials[m->faces[face].material].blend != JB_BLEND_NONE;
}

static int face_material(const report *r, int face)
{
    const jb_mesh *m = &r->v->mesh;

    return r->v->assets->kind == JV_MESH && face >= 0 && face < m->face_count
               ? m->faces[face].material
               : -1;
}

/* Flags as words, space separated, "" for none. */
static void flag_words(const report *r, const jb_debug_draw *d, char *out, size_t size)
{
    snprintf(out, size, "%s%s%s%s%s", d->flags & JB_DEBUG_CLIPPED ? " clipped" : "",
             d->flags & JB_DEBUG_SUBDIVIDED ? " subdivided" : "",
             d->flags & JB_DEBUG_SORT_POINT ? " sort-point" : "",
             d->flags & JB_DEBUG_BUCKETS ? " buckets" : "",
             face_blends(r, d->face) ? " blended" : "");
}

/* "12.3%" of the frame, from integers. */
static void percent(unsigned long n, unsigned long total, char *out, size_t size)
{
    unsigned pm = total && n <= total
                      ? (unsigned)(((unsigned long long)n * 1000u + total / 2) / total)
                      : 0;

    snprintf(out, size, "%u.%u%%", pm / 10 % 1000, pm % 10);
}

static void count_ids(const jv_capture *cap, unsigned long *pixels, unsigned long *none,
                      unsigned long *console, unsigned long *other)
{
    size_t i, n = (size_t)cap->width * (size_t)cap->height;

    for (i = 0; i < n; ++i) {
        uint32_t id = cap->ids[i];

        if (id == JB_DEBUG_ID_NONE)
            ++*none;
        else if (id == JB_DEBUG_ID_CONSOLE)
            ++*console;
        else if (id <= cap->count)
            ++pixels[id];
        else
            ++*other;
    }
}

/* ---- text ---- */

static void text_at(const report *r)
{
    const jv_capture *cap = r->cap;
    int i;

    for (i = 0; i < r->cli->at_count; ++i) {
        int x = r->cli->at[i][0], y = r->cli->at[i][1];
        const uint8_t *p;
        uint32_t id;

        if (x < 0 || y < 0 || x >= cap->width || y >= cap->height) {
            printf("at (%d, %d): outside the %d x %d frame\n", x, y, cap->width, cap->height);
            continue;
        }
        p = cap->rgba + ((size_t)y * (size_t)cap->width + (size_t)x) * 4;
        id = cap->ids[(size_t)y * (size_t)cap->width + (size_t)x];
        printf("at (%d, %d): colour %02x%02x%02x, ", x, y, p[0], p[1], p[2]);
        if (id == JB_DEBUG_ID_NONE) {
            printf("no ID (the clear, or only blended writes)\n");
        } else if (id == JB_DEBUG_ID_CONSOLE) {
            printf("the console level\n");
        } else if (id > cap->count) {
            printf("a draw of an earlier frame\n");
        } else {
            const jb_debug_draw *d = &cap->records[id];
            char flags[96];

            flag_words(r, d, flags, sizeof flags);
            printf("id %lu, %s", (unsigned long)id, kind_name(d->kind));
            if (d->face >= 0)
                printf(" %d (material %d)", d->face, face_material(r, d->face));
            printf(", bucket %d, otz %ld, records %d, flags%s\n", d->bucket, (long)d->otz,
                   d->records, flags[0] ? flags : " none");
        }
    }
}

static void text_report(const report *r)
{
    const jv_cli *cli = r->cli;
    const jv_view *v = r->v;
    const jv_capture *cap = r->cap;
    const jb_stats *s = &cap->stats;
    char label[128], pc[16], flags[96];
    uint32_t id, shown;
    int i, limit = cli->limit;
    char sep;

    printf("jb-view inspect %s (jitterbug %s)\n", cli->input, jb_version_string());
    if (v->assets->kind == JV_MESH) {
        printf("input:    mesh, %d vertices, %d faces, %d materials (%d blended), %d texture "
               "slot%s\n",
               v->mesh.vertex_count, v->mesh.face_count, v->mesh.material_count, v->blended,
               v->assets->slots, v->assets->slots == 1 ? "" : "s");
        for (i = 0; i < v->assets->slots; ++i)
            printf("  slot %d: %s, %d x %d\n", i,
                   i < v->assets->texture_count ? v->assets->textures[i].path
                                                : "(none given: a checker)",
                   v->assets->slot_size[2 * i], v->assets->slot_size[2 * i + 1]);
    } else {
        printf("input:    texture, %d x %d, %d-bit, %d palette%s (showing %d)\n",
               v->textures[0].width, v->textures[0].height, v->depth, v->palettes,
               v->palettes == 1 ? "" : "s", cli->scene.palette);
    }
    jv_switches_label(&v->on, label, sizeof label);
    printf("settings: %s\n", label);
    printf("frame:    %d x %d, clear %06lx\n", cap->width, cap->height,
           (unsigned long)((cli->scene.clear & 0xff) << 16 | (cli->scene.clear & 0xff00) |
                           (cli->scene.clear >> 16 & 0xff)));
    printf("backend:  %s\n", jb_backend_name(v->jb));
    if (v->assets->kind == JV_MESH) {
        const jb_camera *c = &r->cam.camera;

        printf("camera:   eye (%.2f, %.2f, %.2f), target (%.2f, %.2f, %.2f), fov %.2f, near "
               "%.2f, far %.2f\n",
               (double)c->eye.x, (double)c->eye.y, (double)c->eye.z, (double)c->target.x,
               (double)c->target.y, (double)c->target.z, (double)c->fov_y, (double)c->z_near,
               (double)c->z_far);
        printf("model:    centre (%.2f, %.2f, %.2f), radius %.2f, turned (%.2f, %.2f, %.2f)\n",
               (double)r->cam.centre.x, (double)r->cam.centre.y, (double)r->cam.centre.z,
               (double)r->cam.radius, (double)cli->scene.orbit.rotate.x,
               (double)cli->scene.orbit.rotate.y, (double)cli->scene.orbit.rotate.z);
    }
    printf("calls:    %d draw call%s, %d recorded, %d refused; %d console primitives\n", s->draws,
           s->draws == 1 ? "" : "s", s->draws_recorded, s->draws_refused, s->console_draws);
    printf("refused:  %d call%s", s->refused, s->refused == 1 ? "" : "s");
    for (i = 1, sep = ':'; i < JB_STATS_RESULTS; ++i)
        if (s->refused_results[i] > 0) {
            printf("%c %s %d", sep, jb_result_string((jb_result)i), s->refused_results[i]);
            sep = ',';
        }
    printf("\n");
    if (s->refused > 0) {
        char first[300];

        jv_first_refused(s, first, sizeof first);
        printf("  first:  %s\n", first);
    }
    if (v->assets->kind == JV_MESH)
        printf("faces:    %d given, %d recorded, %d clipped, %d subdivided\n", s->faces,
               s->faces_recorded, s->faces_clipped, s->faces_subdivided);
    printf("unrecorded: %d culled back, %d culled near, %d culled far, %d outside, %d empty, %d "
           "dropped (frame full)\n",
           s->culled_back, s->culled_near, s->culled_far, s->culled_outside, s->empty,
           s->dropped_full);
    if (s->dropped_full > 0)
        printf("  dropped: the frame was full; a mesh's faces after the one that found it so "
               "were not examined (some may have been culled)\n");
    printf("records:  %d of %d: %d background, %d scene, %d overlay\n", s->records,
           s->records_limit, s->records_background, s->records_scene, s->records_overlay);
    printf("buckets:  %d, nearest used %d, farthest used %d\n", s->buckets, s->bucket_nearest,
           s->bucket_farthest);
    percent(r->total - r->none - r->console - r->other, r->total, pc, sizeof pc);
    printf("pixels:   %lu: %lu (%s) with a draw's ID, %lu console", r->total,
           r->total - r->none - r->console - r->other, pc, r->console);
    if (r->other)
        printf(", %lu earlier frames", r->other);
    printf(", %lu no ID (the clear, or only blended writes); %lu not the clear colour\n",
           r->none, r->visible);
    printf("draws:    %lu with an ID%s\n", (unsigned long)cap->count,
           cap->count ? " (id, kind, face, material, bucket, otz, records, pixels, flags)" : "");
    shown = limit > 0 && (uint32_t)limit < cap->count ? (uint32_t)limit : cap->count;
    for (id = 1; id <= shown; ++id) {
        const jb_debug_draw *d = &cap->records[id];

        flag_words(r, d, flags, sizeof flags);
        percent(r->pixels[id], r->total, pc, sizeof pc);
        printf("  %6lu %-9s %5d %4d %6d %7ld %4d %8lu %6s%s", (unsigned long)id,
               kind_name(d->kind), d->face, face_material(r, d->face), d->bucket, (long)d->otz,
               d->records, r->pixels[id], pc, flags);
        if (r->probe[id] >= 0)
            printf(" (%ld with its blending off)", r->probe[id]);
        else if (r->pixels[id] == 0 && face_blends(r, d->face))
            printf(" (not probed)");
        printf("\n");
    }
    if (shown < cap->count)
        printf("  ... %lu more (--limit 0 lists them all)\n",
               (unsigned long)(cap->count - shown));
    printf("undrawn:  %lu draw%s recorded primitives but show no pixel\n",
           (unsigned long)r->undrawn_count, r->undrawn_count == 1 ? "" : "s");
    if (r->unprobed > 0)
        printf("  %lu blended draw%s with no ID past the first %d probed: not counted\n",
               (unsigned long)r->unprobed, r->unprobed == 1 ? "" : "s", PROBE_MAX);
    if (r->unprobable > 0)
        printf("  %lu blended draw%s with no ID not probed (no material slot free for a "
               "probe: the mesh's 65536 all used): not known, not counted\n",
               (unsigned long)r->unprobable, r->unprobable == 1 ? "" : "s");
    shown = limit > 0 && (uint32_t)limit < r->undrawn_count ? (uint32_t)limit : r->undrawn_count;
    for (id = 0; id < shown; ++id) {
        const jb_debug_draw *d = &cap->records[r->undrawn[id]];

        printf("  %6lu %-9s %5d %4d %6d: %s\n", (unsigned long)d->id, kind_name(d->kind), d->face,
               face_material(r, d->face), d->bucket, why_name(r->why[id]));
    }
    if (shown < r->undrawn_count)
        printf("  ... %lu more\n", (unsigned long)(r->undrawn_count - shown));
    text_at(r);
    printf("status:   %d%s\n", r->status,
           r->status == JV_EXIT_REFUSED   ? " (calls refused)"
           : r->status == JV_EXIT_STRICT  ? " (strict: a checker slot or nothing drawn)"
           : r->status == JV_EXIT_UNDRAWN ? " (draws left undrawn)"
                                          : "");
}

/* ---- JSON ---- */

/* The length of the valid UTF-8 sequence at p (2..4), or 0: no overlong
   forms, no surrogates, nothing past U+10FFFF. */
static int utf8_len(const unsigned char *p)
{
    unsigned c = p[0];
    int n, i;
    unsigned long cp;

    if (c >= 0xc2 && c <= 0xdf)
        n = 2, cp = c & 0x1f;
    else if (c >= 0xe0 && c <= 0xef)
        n = 3, cp = c & 0x0f;
    else if (c >= 0xf0 && c <= 0xf4)
        n = 4, cp = c & 0x07;
    else
        return 0;
    for (i = 1; i < n; ++i) {
        if ((p[i] & 0xc0) != 0x80)
            return 0;
        cp = cp << 6 | (p[i] & 0x3f);
    }
    if ((n == 3 && cp < 0x800) || (n == 4 && (cp < 0x10000 || cp > 0x10ffff)) ||
        (cp >= 0xd800 && cp <= 0xdfff))
        return 0;
    return n;
}

/* A JSON string: valid UTF-8 as it is; '"' and '\\' escaped, and control
   characters (below 0x20, and 0x7f) as \\u00XX; and each byte that is not
   part of valid UTF-8 (a path's bytes on a system that does not use it)
   as \\u00XX too, its value, so such a byte reads back as the character
   U+00XX (jb-view --help, inspect). */
static void json_str(const char *str)
{
    const unsigned char *s = (const unsigned char *)str;

    putchar('"');
    while (s != NULL && *s) {
        int n;

        if (*s == '"' || *s == '\\') {
            printf("\\%c", *s++);
        } else if (*s < 0x20 || *s == 0x7f) {
            printf("\\u%04x", *s++);
        } else if (*s < 0x80) {
            putchar(*s++);
        } else if ((n = utf8_len(s)) > 0) {
            fwrite(s, 1, (size_t)n, stdout);
            s += n;
        } else {
            printf("\\u%04x", *s++);
        }
    }
    putchar('"');
}

static const char *yes(int on)
{
    return on ? "true" : "false";
}

static void json_flags(const report *r, const jb_debug_draw *d)
{
    char words[96], *w, *next;
    int first = 1;

    flag_words(r, d, words, sizeof words);
    printf("[");
    for (w = words; *w; w = next) {
        while (*w == ' ')
            ++w;
        if (!*w)
            break;
        next = strchr(w, ' ');
        if (next == NULL)
            next = w + strlen(w);
        printf("%s\"%.*s\"", first ? "" : ", ", (int)(next - w), w);
        first = 0;
    }
    printf("]");
}

static void json_draw(const report *r, uint32_t id)
{
    const jb_debug_draw *d = &r->cap->records[id];

    printf("{\"id\": %lu, \"kind\": ", (unsigned long)id);
    json_str(kind_name(d->kind));
    printf(", \"face\": %d, \"material\": %d, \"bucket\": %d, \"otz\": %ld, \"records\": %d, "
           "\"pixels\": %lu, \"flags\": ",
           d->face, face_material(r, d->face), d->bucket, (long)d->otz, d->records,
           r->pixels[id]);
    json_flags(r, d);
    if (r->probe[id] >= 0)
        printf(", \"pixels_unblended_in_place\": %ld", r->probe[id]);
    else if (r->pixels[id] == 0 && face_blends(r, d->face))
        printf(", \"pixels_unblended_in_place\": null");
    printf("}");
}

static void json_report(const report *r)
{
    const jv_cli *cli = r->cli;
    const jv_view *v = r->v;
    const jv_capture *cap = r->cap;
    const jb_stats *s = &cap->stats;
    uint32_t id;
    int i;

    printf("{\n  \"tool\": \"jb-view\",\n  \"version\": ");
    json_str(jb_version_string());
    printf(",\n  \"input\": {\"path\": ");
    json_str(cli->input);
    if (v->assets->kind == JV_MESH) {
        printf(", \"kind\": \"mesh\", \"vertices\": %d, \"faces\": %d, \"materials\": %d, "
               "\"blended_materials\": %d, \"slots\": [",
               v->mesh.vertex_count, v->mesh.face_count, v->mesh.material_count, v->blended);
        for (i = 0; i < v->assets->slots; ++i) {
            printf("%s{\"texture\": ", i ? ", " : "");
            if (i < v->assets->texture_count)
                json_str(v->assets->textures[i].path);
            else
                printf("null");
            printf(", \"width\": %d, \"height\": %d}", v->assets->slot_size[2 * i],
                   v->assets->slot_size[2 * i + 1]);
        }
        printf("], \"checker_slots\": %d},\n", v->placeholders);
    } else {
        printf(", \"kind\": \"texture\", \"width\": %d, \"height\": %d, \"depth\": %d, "
               "\"palettes\": %d, \"palette\": %d},\n",
               v->textures[0].width, v->textures[0].height, v->depth, v->palettes,
               cli->scene.palette);
    }
    printf("  \"settings\": {\"scale\": %d, \"geometry\": \"%s\", \"dither\": %s, \"precise\": %s, "
           "\"perspective\": %s, \"subdivision\": %d, \"widescreen\": %s, \"width\": %d, "
           "\"height\": %d, \"clear\": \"%06lx\"},\n",
           v->on.scale, v->on.geometry == JB_GEOMETRY_FLOAT ? "float" : "gte", yes(v->on.dither),
           yes(v->on.precise), yes(v->on.perspective), v->on.subdivision, yes(v->on.widescreen),
           v->setup.width, v->setup.height,
           (unsigned long)((cli->scene.clear & 0xff) << 16 | (cli->scene.clear & 0xff00) |
                           (cli->scene.clear >> 16 & 0xff)));
    printf("  \"backend\": ");
    json_str(jb_backend_name(v->jb));
    printf(",\n  \"frame\": {\"width\": %d, \"height\": %d},\n", cap->width, cap->height);
    if (v->assets->kind == JV_MESH) {
        const jb_camera *c = &r->cam.camera;

        printf("  \"camera\": {\"eye\": [%.2f, %.2f, %.2f], \"target\": [%.2f, %.2f, %.2f], "
               "\"fov\": %.2f, \"near\": %.2f, \"far\": %.2f, \"centre\": [%.2f, %.2f, %.2f], "
               "\"radius\": %.2f},\n",
               (double)c->eye.x, (double)c->eye.y, (double)c->eye.z, (double)c->target.x,
               (double)c->target.y, (double)c->target.z, (double)c->fov_y, (double)c->z_near,
               (double)c->z_far, (double)r->cam.centre.x, (double)r->cam.centre.y,
               (double)r->cam.centre.z, (double)r->cam.radius);
    }
    printf("  \"stats\": {\"draws\": %d, \"draws_recorded\": %d, \"draws_refused\": %d, "
           "\"console_draws\": %d, \"refused\": %d, \"refused_results\": {",
           s->draws, s->draws_recorded, s->draws_refused, s->console_draws, s->refused);
    for (i = 1; i < JB_STATS_RESULTS; ++i) {
        printf("%s", i > 1 ? ", " : "");
        json_str(jb_result_string((jb_result)i));
        printf(": %d", s->refused_results[i]);
    }
    printf("}, \"first_refused\": ");
    if (s->refused > 0) {
        printf("{\"result\": ");
        json_str(jb_result_string((jb_result)s->first_refused_result));
        printf(", \"function\": ");
        json_str(s->first_refused_function);
        printf(", \"detail\": ");
        json_str(s->first_refused_detail);
        printf("}");
    } else {
        printf("null");
    }
    printf(",\n    \"culled_back\": %d, \"culled_near\": %d, \"culled_far\": %d, "
           "\"culled_outside\": %d, \"empty\": %d, \"dropped_full\": %d,\n",
           s->culled_back, s->culled_near, s->culled_far, s->culled_outside, s->empty,
           s->dropped_full);
    printf("    \"faces\": %d, \"faces_recorded\": %d, \"faces_clipped\": %d, "
           "\"faces_subdivided\": %d, \"billboards_clipped\": %d, \"lines3d_clipped\": %d,\n",
           s->faces, s->faces_recorded, s->faces_clipped, s->faces_subdivided,
           s->billboards_clipped, s->lines3d_clipped);
    printf("    \"records\": %d, \"records_limit\": %d, \"records_background\": %d, "
           "\"records_scene\": %d, \"records_overlay\": %d,\n",
           s->records, s->records_limit, s->records_background, s->records_scene,
           s->records_overlay);
    printf("    \"buckets\": %d, \"bucket_nearest\": %d, \"bucket_farthest\": %d},\n", s->buckets,
           s->bucket_nearest, s->bucket_farthest);
    printf("  \"pixels\": {\"total\": %lu, \"drawn\": %lu, \"no_id\": %lu, \"console\": %lu, "
           "\"earlier\": %lu, \"not_clear_colour\": %lu},\n",
           r->total, r->total - r->none - r->console - r->other, r->none, r->console, r->other,
           r->visible);
    printf("  \"draws\": [");
    for (id = 1; id <= cap->count; ++id) {
        printf("%s\n    ", id > 1 ? "," : "");
        json_draw(r, id);
    }
    printf("%s],\n  \"undrawn\": [", cap->count ? "\n  " : "");
    for (id = 0; id < r->undrawn_count; ++id) {
        const jb_debug_draw *d = &cap->records[r->undrawn[id]];

        printf("%s\n    {\"id\": %lu, \"kind\": ", id ? "," : "", (unsigned long)d->id);
        json_str(kind_name(d->kind));
        printf(", \"face\": %d, \"bucket\": %d, \"reason\": ", d->face, d->bucket);
        json_str(why_name(r->why[id]));
        printf("}");
    }
    printf("%s],\n  \"undrawn_not_probed\": %lu,\n  \"undrawn_unknown\": %lu,\n  \"at\": [",
           r->undrawn_count ? "\n  " : "", (unsigned long)r->unprobed,
           (unsigned long)r->unprobable);
    for (i = 0; i < cli->at_count; ++i) {
        int x = cli->at[i][0], y = cli->at[i][1];

        printf("%s\n    {\"x\": %d, \"y\": %d", i ? "," : "", x, y);
        if (x >= 0 && y >= 0 && x < cap->width && y < cap->height) {
            size_t k = (size_t)y * (size_t)cap->width + (size_t)x;
            const uint8_t *p = cap->rgba + k * 4;
            uint32_t pid = cap->ids[k];

            printf(", \"colour\": \"%02x%02x%02x\", \"id\": ", p[0], p[1], p[2]);
            if (pid == JB_DEBUG_ID_NONE)
                printf("0, \"what\": \"no id\"");
            else if (pid == JB_DEBUG_ID_CONSOLE)
                printf("null, \"what\": \"console\"");
            else if (pid > cap->count)
                printf("null, \"what\": \"earlier frame\"");
            else {
                printf("%lu, \"what\": \"draw\", \"draw\": ", (unsigned long)pid);
                json_draw(r, pid);
            }
        } else {
            printf(", \"what\": \"outside\"");
        }
        printf("}");
    }
    printf("%s],\n  \"status\": %d\n}\n", cli->at_count ? "\n  " : "", r->status);
}

/* Each draw left undrawn, drawn alone with blending off: some pixels
   (hidden: overdrawn or sorted behind) or none (too small or thin for a
   pixel, or only transparent texels). */
static int classify(report *r, jv_view *v, const jv_scene *sc)
{
    uint32_t k;
    char err[512];

    for (k = 0; k < r->undrawn_count; ++k) {
        const jb_debug_draw *d = &r->cap->records[r->undrawn[k]];
        jv_capture solo;
        jv_draw dr;
        size_t i, n;
        unsigned long seen = 0;

        if (k >= CLASSIFY_MAX)
            break;
        if (v->assets->kind == JV_TEXTURE) {
            r->why[k] = WHY_NO_PIXELS; /* the frame's only draw */
            continue;
        }
        if (d->kind != JB_DEBUG_MESH_FACE)
            continue;
        jv_draw_default(&dr);
        dr.only_face = d->face;
        dr.opaque = 1;
        if (!jv_view_capture(v, sc, &dr, &solo, err, sizeof err)) {
            jv_error("%s", err);
            return 0;
        }
        n = (size_t)solo.width * (size_t)solo.height;
        for (i = 0; i < n; ++i)
            seen += solo.ids[i] == 1;
        r->why[k] = seen ? WHY_HIDDEN : WHY_NO_PIXELS;
        jv_capture_free(&solo);
    }
    return 1;
}

/* The pixels showing face's ID in cap. */
static unsigned long face_pixels(const jv_capture *cap, int face)
{
    unsigned long n = 0;
    size_t i, count = (size_t)cap->width * (size_t)cap->height;
    uint32_t id, want = 0;

    for (id = 1; id <= cap->count; ++id)
        if (cap->records[id].kind == JB_DEBUG_MESH_FACE && cap->records[id].face == face) {
            want = id;
            break;
        }
    if (want == 0)
        return 0;
    for (i = 0; i < count; ++i)
        n += cap->ids[i] == want;
    return n;
}

/* Which draws show and which are left undrawn. Semi-transparent pixels
   write no ID, so a blended face showing no ID is drawn again with its own
   blending off, every other face as it is (a translucent face in front
   stays translucent): it shows if its ID then does. */
static int find_undrawn(report *r, jv_view *v, const jv_scene *sc)
{
    const jv_capture *cap = r->cap;
    uint32_t id, probes = 0;
    char err[512];

    for (id = 1; id <= cap->count; ++id) {
        const jb_debug_draw *d = &cap->records[id];

        r->probe[id] = -1;
        if (r->pixels[id] > 0) {
            ++r->drawn_count;
            continue;
        }
        if (d->kind == JB_DEBUG_MESH_FACE && face_blends(r, d->face)) {
            jv_capture pc;
            jv_draw dr;

            if (!jv_view_can_probe(v)) {
                ++r->unprobable; /* not known: no material slot for it */
                continue;
            }
            if (probes == PROBE_MAX) {
                ++r->unprobed;
                continue;
            }
            ++probes;
            jv_draw_default(&dr);
            dr.unblend_face = d->face;
            if (!jv_view_capture(v, sc, &dr, &pc, err, sizeof err)) {
                jv_error("%s", err);
                return 0;
            }
            r->probe[id] = (long)face_pixels(&pc, d->face);
            jv_capture_free(&pc);
            if (r->probe[id] > 0) {
                ++r->drawn_count;
                continue;
            }
        }
        r->undrawn[r->undrawn_count++] = id;
    }
    return 1;
}

int jv_inspect(const jv_cli *cli)
{
    jv_assets a;
    jv_view v;
    jv_capture cap;
    report r;
    char err[512];
    int ok = 0, status;

    memset(&r, 0, sizeof r);
    memset(&cap, 0, sizeof cap);
    status = jv_open(cli, &a, &v, cli->sw.widescreen);
    if (status != JV_EXIT_OK)
        return status;
    if (!palette_ok(cli, &v))
        goto done;
    if (!jv_view_ids(&v, 1, err, sizeof err) ||
        !jv_view_capture(&v, &cli->scene, NULL, &cap, err, sizeof err)) {
        jv_error("%s", err);
        goto done;
    }
    r.cli = cli;
    r.v = &v;
    r.cap = &cap;
    if (a.kind == JV_MESH)
        jv_view_camera(&v, &cli->scene.orbit, &r.cam, NULL, 0);
    r.total = (unsigned long)cap.width * (unsigned long)cap.height;
    r.pixels = calloc((size_t)cap.count + 1, sizeof *r.pixels);
    r.probe = calloc((size_t)cap.count + 1, sizeof *r.probe);
    r.undrawn = malloc(((size_t)cap.count + 1) * sizeof *r.undrawn);
    r.why = calloc((size_t)cap.count + 1, sizeof *r.why);
    if (r.pixels == NULL || r.probe == NULL || r.undrawn == NULL || r.why == NULL) {
        jv_error("no memory");
        goto done;
    }
    count_ids(&cap, r.pixels, &r.none, &r.console, &r.other);
    r.visible = jv_coloured_pixels(cli, &cap);
    if (!find_undrawn(&r, &v, &cli->scene) || !classify(&r, &v, &cli->scene))
        goto done;
    if (!write_outputs(cli, &cap))
        goto done;
    r.status = cap.stats.refused > 0                                ? JV_EXIT_REFUSED
               : cli->strict && jv_strict_fails(cli, &v, &cap, NULL) ? JV_EXIT_STRICT
               : cli->fail_undrawn && r.undrawn_count > 0           ? JV_EXIT_UNDRAWN
                                                                    : JV_EXIT_OK;
    if (cli->json)
        json_report(&r);
    else
        text_report(&r);
    if (fflush(stdout) != 0 || ferror(stdout))
        goto done; /* main says so */
    jv_report_refused(&cap.stats, NULL);
    ok = 1;
done:
    free(r.pixels);
    free(r.probe);
    free(r.undrawn);
    free(r.why);
    jv_capture_free(&cap);
    jv_view_close(&v);
    jv_assets_free(&a);
    return ok ? r.status : JV_EXIT_FAIL;
}
