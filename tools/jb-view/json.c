/*
 * jb-view's JSON (cli.h): the pieces inspect --json writes, which show
 * writes too when it saves a view, so that the two give the same keys,
 * values and escaping. Each piece is one value, on one line but where a
 * separator is given.
 */
#include "cli.h"

#include <stdio.h>
#include <string.h>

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

int jv_utf8_valid(const char *str)
{
    const unsigned char *s = (const unsigned char *)str;

    while (*s) {
        int n = *s < 0x80 ? 1 : utf8_len(s);

        if (n == 0)
            return 0;
        s += n;
    }
    return 1;
}

void jv_json_str(FILE *f, const char *str)
{
    const unsigned char *s = (const unsigned char *)str;

    if (s == NULL) {
        fputs("null", f);
        return;
    }
    putc('"', f);
    while (*s) {
        int n;

        if (*s == '"' || *s == '\\') {
            fprintf(f, "\\%c", *s++);
        } else if (*s < 0x20 || *s == 0x7f) {
            fprintf(f, "\\u%04x", *s++);
        } else if (*s < 0x80) {
            putc(*s++, f);
        } else if ((n = utf8_len(s)) > 0) {
            fwrite(s, 1, (size_t)n, f);
            s += n;
        } else {
            fprintf(f, "\\u%04x", *s++);
        }
    }
    putc('"', f);
}

const char *jv_json_bool(int on)
{
    return on ? "true" : "false";
}

/* RRGGBB from JB_RGB's packing (red in the low byte). */
static unsigned long rrggbb(uint32_t c)
{
    return (unsigned long)((c & 0xff) << 16 | (c & 0xff00) | (c >> 16 & 0xff));
}

void jv_json_input(FILE *f, const jv_view *v, const char *path, int palette)
{
    int i;

    fputs("{\"path\": ", f);
    jv_json_str(f, path);
    if (v->assets->kind == JV_MESH) {
        fprintf(f,
                ", \"kind\": \"mesh\", \"vertices\": %d, \"faces\": %d, \"materials\": %d, "
                "\"blended_materials\": %d, \"slots\": [",
                v->mesh.vertex_count, v->mesh.face_count, v->mesh.material_count, v->blended);
        for (i = 0; i < v->assets->slots; ++i) {
            fprintf(f, "%s{\"texture\": ", i ? ", " : "");
            jv_json_str(f, i < v->assets->texture_count ? v->assets->textures[i].path : NULL);
            fprintf(f, ", \"width\": %d, \"height\": %d}", v->assets->slot_size[2 * i],
                    v->assets->slot_size[2 * i + 1]);
        }
        fprintf(f, "], \"checker_slots\": %d}", v->placeholders);
    } else {
        fprintf(f,
                ", \"kind\": \"texture\", \"width\": %d, \"height\": %d, \"depth\": %d, "
                "\"palettes\": %d, \"palette\": %d}",
                v->textures[0].width, v->textures[0].height, v->depth, v->palettes, palette);
    }
}

void jv_json_settings(FILE *f, const jv_view *v, uint32_t clear)
{
    fprintf(f,
            "{\"scale\": %d, \"geometry\": \"%s\", \"dither\": %s, \"precise\": %s, "
            "\"perspective\": %s, \"subdivision\": %d, \"widescreen\": %s, \"width\": %d, "
            "\"height\": %d, \"clear\": \"%06lx\"}",
            v->on.scale, v->on.geometry == JB_GEOMETRY_FLOAT ? "float" : "gte",
            jv_json_bool(v->on.dither), jv_json_bool(v->on.precise),
            jv_json_bool(v->on.perspective), v->on.subdivision, jv_json_bool(v->on.widescreen),
            v->setup.width, v->setup.height, rrggbb(clear));
}

void jv_json_probes(FILE *f, const jv_view *v, const jv_draw *d)
{
    int mesh = v->assets->kind == JV_MESH, only = mesh ? d->only_face : -1;
    int unblend = mesh ? d->unblend_face : -1;
    char a[16] = "null", b[16] = "null";

    if (only >= 0)
        snprintf(a, sizeof a, "%d", only);
    if (unblend >= 0)
        snprintf(b, sizeof b, "%d", unblend);
    fprintf(f, "{\"only_face\": %s, \"opaque\": %s, \"unblend_face\": %s}", a,
            jv_json_bool(mesh && d->opaque), b);
}

void jv_json_camera(FILE *f, const jv_camera *cam)
{
    const jb_camera *c = &cam->camera;

    fprintf(f,
            "{\"eye\": [%.2f, %.2f, %.2f], \"target\": [%.2f, %.2f, %.2f], "
            "\"fov\": %.2f, \"near\": %.2f, \"far\": %.2f, \"centre\": [%.2f, %.2f, %.2f], "
            "\"radius\": %.2f}",
            (double)c->eye.x, (double)c->eye.y, (double)c->eye.z, (double)c->target.x,
            (double)c->target.y, (double)c->target.z, (double)c->fov_y, (double)c->z_near,
            (double)c->z_far, (double)cam->centre.x, (double)cam->centre.y, (double)cam->centre.z,
            (double)cam->radius);
}

void jv_json_stats(FILE *f, const jb_stats *s, const char *sep)
{
    int i;

    fprintf(f,
            "{\"draws\": %d, \"draws_recorded\": %d, \"draws_refused\": %d, "
            "\"console_draws\": %d, \"refused\": %d, \"refused_results\": {",
            s->draws, s->draws_recorded, s->draws_refused, s->console_draws, s->refused);
    for (i = 1; i < JB_STATS_RESULTS; ++i) {
        fputs(i > 1 ? ", " : "", f);
        jv_json_str(f, jb_result_string((jb_result)i));
        fprintf(f, ": %d", s->refused_results[i]);
    }
    fputs("}, \"first_refused\": ", f);
    if (s->refused > 0) {
        fputs("{\"result\": ", f);
        jv_json_str(f, jb_result_string((jb_result)s->first_refused_result));
        fputs(", \"function\": ", f);
        jv_json_str(f, s->first_refused_function);
        fputs(", \"detail\": ", f);
        jv_json_str(f, s->first_refused_detail);
        fputs("}", f);
    } else {
        fputs("null", f);
    }
    fprintf(f,
            "%s\"culled_back\": %d, \"culled_near\": %d, \"culled_far\": %d, "
            "\"culled_outside\": %d, \"empty\": %d, \"dropped_full\": %d",
            sep, s->culled_back, s->culled_near, s->culled_far, s->culled_outside, s->empty,
            s->dropped_full);
    fprintf(f,
            "%s\"faces\": %d, \"faces_recorded\": %d, \"faces_clipped\": %d, "
            "\"faces_subdivided\": %d, \"billboards_clipped\": %d, \"lines3d_clipped\": %d",
            sep, s->faces, s->faces_recorded, s->faces_clipped, s->faces_subdivided,
            s->billboards_clipped, s->lines3d_clipped);
    fprintf(f,
            "%s\"records\": %d, \"records_limit\": %d, \"records_background\": %d, "
            "\"records_scene\": %d, \"records_overlay\": %d",
            sep, s->records, s->records_limit, s->records_background, s->records_scene,
            s->records_overlay);
    fprintf(f, "%s\"buckets\": %d, \"bucket_nearest\": %d, \"bucket_farthest\": %d}", sep,
            s->buckets, s->bucket_nearest, s->bucket_farthest);
}

void jv_json_pixels(FILE *f, unsigned long total, unsigned long none, unsigned long console,
                    unsigned long other, unsigned long visible)
{
    fprintf(f,
            "{\"total\": %lu, \"drawn\": %lu, \"no_id\": %lu, \"console\": %lu, "
            "\"earlier\": %lu, \"not_clear_colour\": %lu}",
            total, total - none - console - other, none, console, other, visible);
}

static void json_flags(FILE *f, const jv_view *v, const jb_debug_draw *d)
{
    char words[96], *w, *next;
    int first = 1;

    jv_draw_flags(v, d, words, sizeof words);
    fputs("[", f);
    for (w = words; *w; w = next) {
        while (*w == ' ')
            ++w;
        if (!*w)
            break;
        next = strchr(w, ' ');
        if (next == NULL)
            next = w + strlen(w);
        fprintf(f, "%s\"%.*s\"", first ? "" : ", ", (int)(next - w), w);
        first = 0;
    }
    fputs("]", f);
}

void jv_json_draw(FILE *f, const jv_view *v, const jv_capture *cap, uint32_t id,
                  unsigned long pixels, long probe)
{
    const jb_debug_draw *d = &cap->records[id];

    fprintf(f, "{\"id\": %lu, \"kind\": ", (unsigned long)id);
    jv_json_str(f, jv_kind_name(d->kind));
    fprintf(f,
            ", \"face\": %d, \"material\": %d, \"bucket\": %d, \"otz\": %ld, \"records\": %d, "
            "\"pixels\": %lu, \"flags\": ",
            d->face, jv_face_material(v, d->face), d->bucket, (long)d->otz, d->records, pixels);
    json_flags(f, v, d);
    if (probe >= 0)
        fprintf(f, ", \"pixels_unblended_in_place\": %ld", probe);
    else if (probe == -1 && pixels == 0 && jv_face_blends(v, d->face))
        fputs(", \"pixels_unblended_in_place\": null", f);
    fputs("}", f);
}

void jv_json_at(FILE *f, const jv_view *v, const jv_capture *cap, int x, int y,
                const unsigned long *pixels, const long *probe)
{
    fprintf(f, "{\"x\": %d, \"y\": %d", x, y);
    if (x >= 0 && y >= 0 && x < cap->width && y < cap->height && cap->ids != NULL) {
        size_t k = (size_t)y * (size_t)cap->width + (size_t)x;
        const uint8_t *p = cap->rgba + k * 4;
        uint32_t pid = cap->ids[k];

        fprintf(f, ", \"colour\": \"%02x%02x%02x\", \"id\": ", p[0], p[1], p[2]);
        if (pid == JB_DEBUG_ID_NONE) {
            fputs("0, \"what\": \"no id\"", f);
        } else if (pid == JB_DEBUG_ID_CONSOLE) {
            fputs("null, \"what\": \"console\"", f);
        } else if (pid > cap->count) {
            fputs("null, \"what\": \"earlier frame\"", f);
        } else {
            fprintf(f, "%lu, \"what\": \"draw\", \"draw\": ", (unsigned long)pid);
            jv_json_draw(f, v, cap, pid, pixels[pid], probe != NULL ? probe[pid] : -1);
        }
    } else {
        fputs(", \"what\": \"outside\"", f);
    }
    fputs("}", f);
}
