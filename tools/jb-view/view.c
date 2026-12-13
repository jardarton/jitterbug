/*
 * jb-view's core (view.h): files, the context, switches, camera and frames.
 */
#include "view.h"

#include <float.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* sqrt, the one C library maths function used: correctly rounded in IEEE
   arithmetic, so the same everywhere (the trigonometry is jb_sinf's). */
#include <math.h>

#ifdef JB_VIEW_VK
#include <jitterbug_vk.h>
#endif

#include "api/formats.h"

static void say(char *err, size_t n, const char *fmt, ...)
#if defined(__MINGW_PRINTF_FORMAT)
    __attribute__((format(__MINGW_PRINTF_FORMAT, 3, 4)))
#elif defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;

static void say(char *err, size_t n, const char *fmt, ...)
{
    va_list ap;

    if (err == NULL || n == 0)
        return;
    va_start(ap, fmt);
    vsnprintf(err, n, fmt, ap);
    va_end(ap);
}

/* ------------------------------------------------------------------------ */
/* Files */

static int read_file(jv_file *f, const char *path, char *err, size_t n)
{
    FILE *fp = fopen(path, "rb");
    unsigned char *data = NULL;
    size_t size = 0, cap = 0;

    f->path = path;
    f->data = NULL;
    f->size = 0;
    if (fp == NULL) {
        say(err, n, "%s: cannot open it", path);
        return 0;
    }
    for (;;) {
        size_t got;

        if (size == cap) {
            unsigned char *more;

            if (cap >= JBI_FILE_MAX) {
                say(err, n, "%s: larger than %lu MB", path, (unsigned long)(JBI_FILE_MAX >> 20));
                free(data);
                fclose(fp);
                return 0;
            }
            cap = cap ? cap * 2 : 65536;
            more = realloc(data, cap + 1);
            if (more == NULL) {
                say(err, n, "%s: no memory to read it", path);
                free(data);
                fclose(fp);
                return 0;
            }
            data = more;
        }
        got = fread(data + size, 1, cap - size, fp);
        size += got;
        if (got == 0)
            break;
    }
    if (ferror(fp)) {
        say(err, n, "%s: cannot read it", path);
        free(data);
        fclose(fp);
        return 0;
    }
    fclose(fp);
    if (data == NULL) {
        data = malloc(1);
        if (data == NULL) {
            say(err, n, "%s: no memory to read it", path);
            return 0;
        }
    }
    f->data = data;
    f->size = size;
    return 1;
}

static unsigned get_u32(const unsigned char *p)
{
    return (unsigned)p[0] | (unsigned)p[1] << 8 | (unsigned)p[2] << 16 | (unsigned)p[3] << 24;
}

static unsigned get_u16(const unsigned char *p)
{
    return (unsigned)p[0] | (unsigned)p[1] << 8;
}

int jv_assets_load(jv_assets *a, const char *path, const char *const *textures, int count,
                   char *err, size_t errlen)
{
    int i;

    memset(a, 0, sizeof *a);
    if (!read_file(&a->main, path, err, errlen))
        return 0;
    if (a->main.size >= 4 && memcmp(a->main.data, JBI_JBM_MAGIC, 4) == 0) {
        a->kind = JV_MESH;
    } else if (a->main.size >= 4 && memcmp(a->main.data, JBI_JBT_MAGIC, 4) == 0) {
        a->kind = JV_TEXTURE;
    } else {
        say(err, errlen, "%s: neither a .jbm mesh nor a .jbt texture", path);
        jv_assets_free(a);
        return 0;
    }
    if (a->kind == JV_TEXTURE && count > 0) {
        say(err, errlen, "%s: a texture has no slots for other textures", path);
        jv_assets_free(a);
        return 0;
    }
    if (a->kind == JV_MESH) {
        /* The slots' sizes, for a checker where no texture is given; the
           loader checks the rest of the file. */
        const unsigned char *d = a->main.data;
        unsigned slots, at;

        if (a->main.size < JBI_JBM_HEADER) {
            say(err, errlen, "%s: shorter than a .jbm header", path);
            jv_assets_free(a);
            return 0;
        }
        slots = get_u32(d + JBI_JBM_O_SLOTS);
        at = get_u32(d + JBI_JBM_O_SECTIONS + 4 * JBI_JBM_S_SLOTS);
        if (slots > JBI_JBM_MAX_SLOTS ||
            (slots > 0 && (at < JBI_JBM_HEADER || at > a->main.size ||
                           (a->main.size - at) / JBI_JBM_SLOT < slots))) {
            say(err, errlen, "%s: its texture slots lie outside the file", path);
            jv_assets_free(a);
            return 0;
        }
        a->slots = (int)slots;
        if (slots > 0) {
            a->slot_size = malloc(sizeof *a->slot_size * 2 * slots);
            if (a->slot_size == NULL) {
                say(err, errlen, "no memory");
                jv_assets_free(a);
                return 0;
            }
            for (i = 0; i < (int)slots; ++i) {
                int w = (int)get_u16(d + at + (unsigned)i * JBI_JBM_SLOT);
                int h = (int)get_u16(d + at + (unsigned)i * JBI_JBM_SLOT + 2);

                if (w < 1 || w > 256 || h < 1 || h > 256) {
                    say(err, errlen, "%s: texture slot %d is %d x %d, not 1..256 each way", path,
                        i, w, h);
                    jv_assets_free(a);
                    return 0;
                }
                a->slot_size[2 * i] = w;
                a->slot_size[2 * i + 1] = h;
            }
        }
        if (count > a->slots) {
            say(err, errlen, "%s has %d texture slot%s, but %d textures were given", path,
                a->slots, a->slots == 1 ? "" : "s", count);
            jv_assets_free(a);
            return 0;
        }
    }
    if (count > 0) {
        a->textures = calloc((size_t)count, sizeof *a->textures);
        if (a->textures == NULL) {
            say(err, errlen, "no memory");
            jv_assets_free(a);
            return 0;
        }
        for (i = 0; i < count; ++i) {
            if (!read_file(&a->textures[i], textures[i], err, errlen)) {
                jv_assets_free(a);
                return 0;
            }
            a->texture_count = i + 1;
        }
    }
    return 1;
}

void jv_assets_free(jv_assets *a)
{
    int i;

    free(a->main.data);
    for (i = 0; i < a->texture_count; ++i)
        free(a->textures[i].data);
    free(a->textures);
    free(a->slot_size);
    memset(a, 0, sizeof *a);
}

/* ------------------------------------------------------------------------ */
/* Settings */

void jv_switches_default(jv_switches *s)
{
    memset(s, 0, sizeof *s);
    s->scale = 1;
    s->geometry = JB_GEOMETRY_GTE;
}

void jv_setup_default(jv_setup *s)
{
    memset(s, 0, sizeof *s);
    s->width = 320;
    s->height = 240;
    s->backend = JV_BACKEND_SOFTWARE;
}

void jv_scene_default(jv_scene *s)
{
    memset(s, 0, sizeof *s);
    s->clear = JB_RGB(32, 40, 56);
    s->lights = 1;
    s->orbit.yaw = 35.0f;
    s->orbit.pitch = 25.0f;
}

void jv_switches_label(const jv_switches *s, char *out, size_t size)
{
    char sub[24] = "";

    if (s->subdivision > 0)
        snprintf(sub, sizeof sub, " subdiv %d", s->subdivision);
    snprintf(out, size, "%dx %s%s%s%s%s%s", s->scale,
             s->geometry == JB_GEOMETRY_FLOAT ? "float" : "gte", s->dither ? " dither" : "",
             s->precise ? " precise" : "", s->perspective ? " persp" : "", sub,
             s->widescreen ? " 16:9" : "");
}

/* ------------------------------------------------------------------------ */
/* The view */

/* A checker of the slot's size, for a slot given no texture: 4-bit, two
   colours, repeating where the sizes allow (a mesh may tile it). */
static jb_result placeholder(jb_context *jb, int w, int h, jb_texture *out)
{
    static const uint16_t palette[16] = {0x8000u | JB_RGB15(22, 8, 22), JB_RGB15(28, 28, 28)};
    jb_texture_desc desc;
    uint8_t *texels;
    int x, y, c = (w < h ? w : h) / 8;
    jb_result r;

    if (c < 1)
        c = 1;
    texels = malloc((size_t)w * (size_t)h);
    if (texels == NULL)
        return JB_ERROR_OUT_OF_MEMORY;
    for (y = 0; y < h; ++y)
        for (x = 0; x < w; ++x)
            texels[y * w + x] = (uint8_t)((x / c + y / c) & 1);
    memset(&desc, 0, sizeof desc);
    desc.width = w;
    desc.height = h;
    desc.depth = JB_TEX_4BIT;
    desc.texels = texels;
    desc.palette = palette;
    desc.repeat = w >= 8 && w <= 256 && (w & (w - 1)) == 0 && h >= 8 && h <= 256 &&
                  (h & (h - 1)) == 0;
    r = jb_texture_create(jb, &desc, out);
    free(texels);
    return r;
}

int jv_view_open(jv_view *v, const jv_assets *a, const jv_setup *setup, const jv_switches *sw,
                 char *err, size_t errlen)
{
    jb_config c;
    jb_result r;
    int i;

    memset(v, 0, sizeof *v);
    v->assets = a;
    v->setup = *setup;
    memset(&c, 0, sizeof c);
    c.scale = sw->scale;
    c.width = setup->width;
    c.height = setup->height;
    c.threads = sw->threads;
    c.precise_vertices = sw->precise;
    c.perspective_correct = sw->perspective;
    c.widescreen = setup->reserve_widescreen || sw->widescreen;
    c.max_primitives = setup->max_primitives;
    c.ot_size = setup->ot_size;
    c.geometry = sw->geometry;
    c.subdivision = sw->subdivision;
    c.log = setup->log;
    c.log_user = setup->log_user;
    if (setup->backend == JV_BACKEND_VULKAN) {
#ifdef JB_VIEW_VK
        c.backend = jb_vulkan;
        c.backend_fallback = !setup->require_backend;
#else
        if (setup->require_backend) {
            say(err, errlen, "this build has no Vulkan backend (jitterbug_vk)");
            return 0;
        }
        if (setup->log != NULL)
            setup->log(setup->log_user, "this build has no Vulkan backend (jitterbug_vk); "
                                        "drawing on the software backend");
#endif
    }
    v->jb = jb_create(&c, &r);
    if (v->jb == NULL) {
        say(err, errlen, "cannot make a context: %s%s", jb_result_string(r),
            setup->backend == JV_BACKEND_VULKAN ? " (on Vulkan)" : "");
        return 0;
    }
#ifdef JB_VIEW_VK
    if (setup->backend == JV_BACKEND_VULKAN && jb_backend(v->jb) != JB_BACKEND_VULKAN)
        if (setup->log != NULL)
            setup->log(setup->log_user, "no Vulkan device here; drawing on the software backend");
#endif
    v->on = *sw;
    if (jb_set_dither(v->jb, sw->dither) != JB_OK ||
        (c.widescreen && jb_set_widescreen(v->jb, sw->widescreen) != JB_OK)) {
        say(err, errlen, "%s", jb_error_string(v->jb));
        jv_view_close(v);
        return 0;
    }
    if (a->kind == JV_TEXTURE) {
        jb_texture_desc desc;

        v->textures = calloc(1, sizeof *v->textures);
        if (v->textures == NULL) {
            say(err, errlen, "no memory");
            jv_view_close(v);
            return 0;
        }
        if (jb_texture_parse(v->jb, a->main.data, a->main.size, &desc, &v->palettes) != JB_OK ||
            jb_texture_load_mem(v->jb, a->main.data, a->main.size, v->textures) != JB_OK) {
            say(err, errlen, "%s: %s", a->main.path, jb_error_string(v->jb));
            jv_view_close(v);
            return 0;
        }
        v->texture_count = 1;
        v->depth = desc.depth == JB_TEX_4BIT ? 4 : desc.depth == JB_TEX_8BIT ? 8 : 15;
        v->palette_data = desc.palette;
        return 1;
    }
    if (a->slots > 0) {
        v->textures = calloc((size_t)a->slots, sizeof *v->textures);
        if (v->textures == NULL) {
            say(err, errlen, "no memory");
            jv_view_close(v);
            return 0;
        }
    }
    for (i = 0; i < a->slots; ++i) {
        if (i < a->texture_count) {
            if (jb_texture_load_mem(v->jb, a->textures[i].data, a->textures[i].size,
                                    &v->textures[i]) != JB_OK) {
                say(err, errlen, "%s: %s", a->textures[i].path, jb_error_string(v->jb));
                jv_view_close(v);
                return 0;
            }
        } else {
            r = placeholder(v->jb, a->slot_size[2 * i], a->slot_size[2 * i + 1], &v->textures[i]);
            if (r != JB_OK) {
                say(err, errlen, "slot %d's checker: %s", i,
                    r == JB_ERROR_OUT_OF_MEMORY && jb_error_string(v->jb)[0] == '\0'
                        ? "no memory"
                        : jb_error_string(v->jb));
                jv_view_close(v);
                return 0;
            }
            ++v->placeholders;
        }
        v->texture_count = i + 1;
    }
    if (jb_mesh_load_mem(v->jb, a->main.data, a->main.size, v->textures, a->slots, &v->mesh) !=
        JB_OK) {
        say(err, errlen, "%s: %s", a->main.path, jb_error_string(v->jb));
        jv_view_close(v);
        return 0;
    }
    v->lo.x = v->lo.y = v->lo.z = 32767.0f;
    v->hi.x = v->hi.y = v->hi.z = -32768.0f;
    for (i = 0; i < v->mesh.vertex_count; ++i) {
        const jb_gte_vec *p = &v->mesh.positions[i];

        v->lo.x = (float)p->x < v->lo.x ? (float)p->x : v->lo.x;
        v->lo.y = (float)p->y < v->lo.y ? (float)p->y : v->lo.y;
        v->lo.z = (float)p->z < v->lo.z ? (float)p->z : v->lo.z;
        v->hi.x = (float)p->x > v->hi.x ? (float)p->x : v->hi.x;
        v->hi.y = (float)p->y > v->hi.y ? (float)p->y : v->hi.y;
        v->hi.z = (float)p->z > v->hi.z ? (float)p->z : v->hi.z;
    }
    if (v->mesh.material_count > 0) {
        v->opaque = malloc(sizeof *v->opaque * (size_t)v->mesh.material_count);
        if (v->opaque == NULL) {
            say(err, errlen, "no memory");
            jv_view_close(v);
            return 0;
        }
        for (i = 0; i < v->mesh.material_count; ++i) {
            v->opaque[i] = v->mesh.materials[i];
            if (v->opaque[i].blend != JB_BLEND_NONE)
                ++v->blended;
            v->opaque[i].blend = JB_BLEND_NONE;
        }
    }
    v->probe_slot = -1;
    if (v->blended > 0) {
        /* For a probe of one face with its blending off (jv_draw): a
           material of its own, one past the last (a mesh holds up to
           65536), or at that many one that no face uses. */
        v->probe_faces = malloc(sizeof *v->probe_faces * (size_t)v->mesh.face_count + 1);
        v->probe_materials =
            malloc(sizeof *v->probe_materials * ((size_t)v->mesh.material_count + 1));
        if (v->probe_faces == NULL || v->probe_materials == NULL) {
            say(err, errlen, "no memory");
            jv_view_close(v);
            return 0;
        }
        memcpy(v->probe_faces, v->mesh.faces, sizeof *v->probe_faces * (size_t)v->mesh.face_count);
        memcpy(v->probe_materials, v->mesh.materials,
               sizeof *v->probe_materials * (size_t)v->mesh.material_count);
        if (v->mesh.material_count < JBI_JBM_MAX_MATERIALS) {
            v->probe_slot = v->mesh.material_count;
        } else {
            unsigned char *used = calloc((size_t)v->mesh.material_count, 1);

            if (used == NULL) {
                say(err, errlen, "no memory");
                jv_view_close(v);
                return 0;
            }
            for (i = 0; i < v->mesh.face_count; ++i)
                used[v->mesh.faces[i].material] = 1;
            for (i = 0; i < v->mesh.material_count && v->probe_slot < 0; ++i)
                if (!used[i])
                    v->probe_slot = i;
            free(used);
        }
    }
    return 1;
}

void jv_view_close(jv_view *v)
{
    jb_destroy(v->jb);
    free(v->textures);
    free(v->opaque);
    free(v->probe_faces);
    free(v->probe_materials);
    memset(v, 0, sizeof *v);
}

int jv_view_apply(jv_view *v, const jv_switches *sw, char *err, size_t errlen)
{
    jb_context *jb = v->jb;

    jv_switches *on = &v->on;

    /* Each switch as it takes, so that on a failure v->on is what the
       context has (a failing jb_set_* changes nothing). */
    jb_check(jb, NULL);
#define JV_SET(call, field)                                                                    \
    do {                                                                                       \
        if ((call) != JB_OK) {                                                                 \
            say(err, errlen, "%s", jb_error_string(jb));                                       \
            jb_check(jb, NULL);                                                                \
            return 0;                                                                          \
        }                                                                                      \
        on->field = sw->field;                                                                 \
    } while (0)
    JV_SET(jb_set_scale(jb, sw->scale), scale);
    JV_SET(jb_set_threads(jb, sw->threads), threads);
    JV_SET(jb_set_precise_vertices(jb, sw->precise), precise);
    JV_SET(jb_set_perspective_correct(jb, sw->perspective), perspective);
    JV_SET(jb_set_dither(jb, sw->dither), dither);
    JV_SET(jb_set_widescreen(jb, sw->widescreen), widescreen);
    JV_SET(jb_set_geometry(jb, sw->geometry), geometry);
    JV_SET(jb_set_subdivision(jb, sw->subdivision), subdivision);
#undef JV_SET
    return 1;
}

int jv_view_ids(jv_view *v, int on, char *err, size_t errlen)
{
    if (jb_set_debug_ids(v->jb, on) != JB_OK) {
        say(err, errlen, "%s", jb_error_string(v->jb));
        jb_check(v->jb, NULL);
        return 0;
    }
    v->ids = on;
    return 1;
}

static jb_vec3 vec(float x, float y, float z)
{
    jb_vec3 r;

    r.x = x;
    r.y = y;
    r.z = z;
    return r;
}

/* Finite in float: what jb_set_camera takes. */
static int float_ok(double x)
{
    return x >= -FLT_MAX && x <= FLT_MAX;
}

/* What the orbit options were, for a message. */
static void orbit_options(const jv_orbit *o, char *out, size_t size)
{
    char t[96] = "", d[48] = "", f[40] = "";

    if (o->has_target)
        snprintf(t, sizeof t, " --target %g,%g,%g", (double)o->target.x, (double)o->target.y,
                 (double)o->target.z);
    if (o->distance > 0.0f)
        snprintf(d, sizeof d, " --distance %g", (double)o->distance);
    if (o->fov > 0.0f)
        snprintf(f, sizeof f, " --fov %g", (double)o->fov);
    snprintf(out, size, "%s%s%s", t, d, f);
    if (out[0] == '\0')
        snprintf(out, size, " the framing of a mesh this size");
}

int jv_view_camera(const jv_view *v, const jv_orbit *o, jv_camera *out, char *err,
                   size_t errlen)
{
    const float rad = 3.14159265f / 180.0f;
    float fov = o->fov > 0.0f ? o->fov : 60.0f, t, pitch, cp, sp, cy, sy;
    double cx, cyy, cz, hx, hy, hz, radius, tm, s, d, tx, ty, tz, ex, ey, ez, ox, oy, oz;
    double extent, near, far, aspect = (double)v->setup.width / (double)v->setup.height;
    jb_vec3 fwd, right, up, back;
    jb_mat4 turn, shift;
    char opts[200];

    memset(out, 0, sizeof *out);
    orbit_options(o, opts, sizeof opts);
    cx = ((double)v->lo.x + v->hi.x) * 0.5;
    cyy = ((double)v->lo.y + v->hi.y) * 0.5;
    cz = ((double)v->lo.z + v->hi.z) * 0.5;
    hx = ((double)v->hi.x - v->lo.x) * 0.5;
    hy = ((double)v->hi.y - v->lo.y) * 0.5;
    hz = ((double)v->hi.z - v->lo.z) * 0.5;
    radius = sqrt(hx * hx + hy * hy + hz * hz);
    if (radius < 1.0)
        radius = 1.0;
    out->centre = vec((float)cx, (float)cyy, (float)cz);
    out->radius = (float)radius;
    /* jb_set_camera and the draws take the tangent of half the field of
       view in float. */
    t = jb_tanf(fov * 0.5f * rad);
    if (!(t > 0.0f) || !float_ok(t)) {
        say(err, errlen, "--fov %g: so narrow that its tangent is 0 in float", (double)fov);
        return 0;
    }
    /* Framed: the bounding sphere within the narrower half angle (the 4:3
       one, so that widescreen shows more beside it, not a nearer view). */
    tm = (double)t * aspect < (double)t ? (double)t * aspect : (double)t;
    s = tm / sqrt(1.0 + tm * tm);
    d = o->distance > 0.0f ? (double)o->distance : radius / s * 1.08;
    if (!float_ok(d)) {
        say(err, errlen, "%s: the camera's distance from its target, %g, is not finite in float%s",
            opts + 1, d, o->distance > 0.0f ? "" : " (give --distance)");
        return 0;
    }
    out->distance = (float)d;
    tx = o->has_target ? (double)o->target.x : cx;
    ty = o->has_target ? (double)o->target.y : cyy;
    tz = o->has_target ? (double)o->target.z : cz;
    pitch = o->pitch > 89.0f ? 89.0f : o->pitch < -89.0f ? -89.0f : o->pitch;
    cp = jb_cosf(pitch * rad);
    sp = jb_sinf(pitch * rad);
    cy = jb_cosf(o->yaw * rad);
    sy = jb_sinf(o->yaw * rad);
    ex = tx + d * cp * sy;
    ey = ty + d * sp;
    ez = tz + d * cp * cy;
    ox = cx - tx;
    oy = cyy - ty;
    oz = cz - tz;
    extent = sqrt(ox * ox + oy * oy + oz * oz) + radius * 1.25;
    far = d + extent;
    near = d - extent;
    if (near < far / 512.0)
        near = far / 512.0;
    if (!float_ok(ex) || !float_ok(ey) || !float_ok(ez) || !float_ok(far)) {
        say(err, errlen, "%s: the eye (%g, %g, %g) or the far plane (%g) is not finite in float",
            opts + 1, ex, ey, ez, far);
        return 0;
    }
    out->camera.eye = vec((float)ex, (float)ey, (float)ez);
    out->camera.target = vec((float)tx, (float)ty, (float)tz);
    if (out->camera.eye.x == out->camera.target.x && out->camera.eye.y == out->camera.target.y &&
        out->camera.eye.z == out->camera.target.z) {
        say(err, errlen, "%s: the eye is the target in float (a distance too small for a "
                         "target that far from the origin)",
            opts + 1);
        return 0;
    }
    out->camera.up = vec(0.0f, 1.0f, 0.0f);
    out->camera.fov_y = fov;
    out->camera.z_near = (float)near;
    out->camera.z_far = (float)far;
    if (!(out->camera.z_near > 0.0f && out->camera.z_near < out->camera.z_far)) {
        say(err, errlen, "%s: the near and far planes (%g, %g) are not apart in float", opts + 1,
            near, far);
        return 0;
    }
    /* Turned about the bounds' centre: x, then y, then z. */
    turn = jb_mat4_trs(out->centre, vec(o->rotate.x * rad, o->rotate.y * rad, o->rotate.z * rad),
                       vec(1.0f, 1.0f, 1.0f));
    shift = jb_mat4_translate(-out->centre.x, -out->centre.y, -out->centre.z);
    out->model = jb_mat4_mul(&turn, &shift);
    /* The light travels from the viewer's upper left, over the shoulder. */
    fwd = jb_vec3_normalize(vec((float)(tx - ex), (float)(ty - ey), (float)(tz - ez)));
    right = jb_vec3_normalize(jb_vec3_cross(fwd, out->camera.up));
    up = jb_vec3_cross(right, fwd);
    back = vec(-fwd.x, -fwd.y, -fwd.z);
    out->light = jb_vec3_normalize(vec(right.x * 0.35f - up.x * 0.6f - back.x * 0.72f,
                                       right.y * 0.35f - up.y * 0.6f - back.y * 0.72f,
                                       right.z * 0.35f - up.z * 0.6f - back.z * 0.72f));
    return 1;
}

int jv_view_camera_check(jv_view *v, const jv_orbit *o, char *err, size_t errlen)
{
    jv_camera cam;
    char opts[200];

    if (!jv_view_camera(v, o, &cam, err, errlen))
        return 0;
    /* As the renderer will see it, in float: jb_set_camera's own checks (an
       up direction that rounding made parallel to the view, a view matrix
       not finite). The draws set it again. */
    if (jb_set_camera(v->jb, &cam.camera) != JB_OK) {
        orbit_options(o, opts, sizeof opts);
        say(err, errlen, "%s --yaw %g --pitch %g: the camera they give is refused: %s", opts + 1,
            (double)o->yaw, (double)o->pitch, jb_error_string(v->jb));
        jb_check(v->jb, NULL);
        return 0;
    }
    return 1;
}

int jv_view_can_probe(const jv_view *v)
{
    return v->probe_faces != NULL && v->probe_slot >= 0;
}

void jv_draw_default(jv_draw *d)
{
    d->only_face = -1;
    d->opaque = 0;
    d->unblend_face = -1;
}

int jv_draw_label(const jv_draw *d, char *out, size_t size)
{
    char face[32] = "", unblend[40] = "";

    if (d->only_face >= 0)
        snprintf(face, sizeof face, ", face %d alone", d->only_face);
    if (d->unblend_face >= 0)
        snprintf(unblend, sizeof unblend, ", face %d unblended", d->unblend_face);
    snprintf(out, size, "%s%s%s", face, d->opaque ? ", opaque" : "", unblend);
    if (out[0] == '\0') {
        snprintf(out, size, "none");
        return 0;
    }
    memmove(out, out + 2, strlen(out + 2) + 1);
    return 1;
}

/* The largest whole zoom at which a w x h texture fits nine tenths of the
   frame, at least 1. */
static int fit_zoom(int fw, int fh, int w, int h)
{
    int zx = fw * 9 / 10 / w, zy = fh * 9 / 10 / h, z = zx < zy ? zx : zy;

    return z < 1 ? 1 : z;
}

jb_result jv_view_draw(jv_view *v, const jv_scene *sc, const jv_draw *d, jb_result *before)
{
    jb_context *jb = v->jb;
    jb_result r;

    jb_check(jb, NULL);
    *before = JB_OK;
    if (v->assets->kind == JV_TEXTURE) {
        int entries = v->depth == 4 ? 16 : 256;

        if (v->palettes > 1 && sc->palette != v->shown_palette && sc->palette >= 0 &&
            sc->palette < v->palettes) {
            r = jb_palette_write(jb, v->textures, 0, entries,
                                 v->palette_data + (size_t)sc->palette * (size_t)entries);
            if (r != JB_OK) {
                *before = r;
                return r;
            }
            v->shown_palette = sc->palette;
        }
    } else {
        jv_camera cam;
        jb_light light;

        if (!jv_view_camera(v, &sc->orbit, &cam, NULL, 0)) {
            *before = JB_ERROR_INVALID_ARGUMENT;
            return JB_ERROR_INVALID_ARGUMENT;
        }
        memset(&light, 0, sizeof light);
        light.direction = cam.light;
        light.color = JB_RGB(184, 184, 184);
        if ((r = jb_set_camera(jb, &cam.camera)) != JB_OK ||
            (r = jb_set_ambient(jb, sc->lights ? JB_RGB(72, 72, 72) : JB_RGB(255, 255, 255))) !=
                JB_OK ||
            (r = jb_set_light(jb, 0, sc->lights ? &light : NULL)) != JB_OK) {
            *before = r;
            return r;
        }
    }
    if ((r = jb_begin_frame(jb, sc->clear)) != JB_OK) {
        *before = r;
        return r;
    }
    if (v->assets->kind == JV_TEXTURE) {
        const jb_texture *t = v->textures;
        jb_sprite s;
        int fw = 0, fh = 0, z;

        jb_frame_size(jb, &fw, &fh);
        z = sc->zoom > 0 ? sc->zoom : fit_zoom(fw, fh, t->width, t->height);
        /* At a zoom above 1 a scaled sprite: a quad whose corners carry the
           first and last texels, which the GPU steps between unevenly, so
           the texels are not all z x z pixels. A quad whose u and v run to
           one past the last texel is no better: the GPU rounds to the
           nearest texel, which shifts every texel by half and shows one
           texel past the texture at the end. */
        memset(&s, 0, sizeof s);
        s.texture = t;
        s.x = (fw - t->width * z) / 2;
        s.y = (fh - t->height * z) / 2;
        s.w = z > 1 ? t->width * z : 0;
        s.h = z > 1 ? t->height * z : 0;
        s.raw = 1;
        jb_draw_sprite(jb, &s);
    } else {
        jv_camera cam;
        jb_mesh m = v->mesh;
        /* Every material opaque already has that face's blending off: the
           probe would put back the others' blending. */
        int probe = d != NULL && d->unblend_face >= 0 && d->unblend_face < m.face_count &&
                    !(d->opaque && v->opaque != NULL) && jv_view_can_probe(v);

        jv_view_camera(v, &sc->orbit, &cam, NULL, 0);
        if (d != NULL && d->opaque && v->opaque != NULL)
            m.materials = v->opaque;
        if (probe) {
            /* That face alone with a material of its own, its blending off. */
            int f = d->unblend_face, slot = v->probe_slot;

            v->probe_materials[slot] = v->mesh.materials[v->mesh.faces[f].material];
            v->probe_materials[slot].blend = JB_BLEND_NONE;
            v->probe_faces[f].material = (uint16_t)slot;
            m.faces = v->probe_faces;
            m.materials = v->probe_materials;
            if (slot >= m.material_count)
                m.material_count = slot + 1;
        }
        if (d != NULL && d->only_face >= 0 && d->only_face < m.face_count) {
            m.faces += d->only_face;
            m.face_count = 1;
        }
        jb_draw_mesh(jb, &m, &cam.model);
        if (probe)
            v->probe_faces[d->unblend_face].material = v->mesh.faces[d->unblend_face].material;
    }
    return jb_end_frame(jb);
}

void jv_capture_free(jv_capture *cap)
{
    free(cap->rgba);
    free(cap->ids);
    free(cap->records);
    memset(cap, 0, sizeof *cap);
}

int jv_view_capture(jv_view *v, const jv_scene *sc, const jv_draw *d, jv_capture *cap, char *err,
                    size_t errlen)
{
    jb_result before;
    const uint8_t *rgba;
    const uint32_t *ids;
    size_t pixels;
    uint32_t id;
    int w = 0, h = 0;

    memset(cap, 0, sizeof *cap);
    cap->end = jv_view_draw(v, sc, d, &before);
    if (before != JB_OK) {
        say(err, errlen, "no frame: %s", jb_error_string(v->jb));
        jb_check(v->jb, NULL);
        return 0;
    }
    jb_frame_stats(v->jb, &cap->stats);
    if (cap->stats.device_lost) {
        say(err, errlen, "the backend's device failed: nothing was drawn");
        return 0;
    }
    rgba = jb_frame(v->jb, &w, &h);
    if (rgba == NULL) {
        say(err, errlen, "no frame: %s", jb_error_string(v->jb));
        return 0;
    }
    pixels = (size_t)w * (size_t)h;
    cap->width = w;
    cap->height = h;
    cap->rgba = malloc(pixels * 4);
    if (cap->rgba == NULL) {
        say(err, errlen, "no memory for a %d x %d frame", w, h);
        return 0;
    }
    memcpy(cap->rgba, rgba, pixels * 4);
    if (!v->ids)
        return 1;
    ids = jb_frame_ids(v->jb, &w, &h);
    if (ids == NULL || (size_t)w * (size_t)h != pixels) {
        say(err, errlen, "no debug IDs: %s", jb_error_string(v->jb));
        jv_capture_free(cap);
        return 0;
    }
    cap->ids = malloc(pixels * sizeof *cap->ids);
    cap->count = jb_debug_record_count(v->jb);
    cap->records = calloc((size_t)cap->count + 1, sizeof *cap->records);
    if (cap->ids == NULL || cap->records == NULL) {
        say(err, errlen, "no memory for the frame's debug IDs");
        jv_capture_free(cap);
        return 0;
    }
    memcpy(cap->ids, ids, pixels * sizeof *cap->ids);
    for (id = 1; id <= cap->count; ++id) {
        jb_debug_draw *r = &cap->records[id];

        if (jb_debug_record(v->jb, id, r) != JB_OK) {
            say(err, errlen, "draw %lu: %s", (unsigned long)id, jb_error_string(v->jb));
            jv_capture_free(cap);
            return 0;
        }
        r->label = NULL;
        /* A face drawn alone was the first of a mesh of one. */
        if (d != NULL && d->only_face >= 0 && d->only_face < v->mesh.face_count &&
            r->kind == JB_DEBUG_MESH_FACE && r->face == 0)
            r->face = d->only_face;
    }
    return 1;
}

int jv_view_zoom(const jv_view *v, const jv_scene *sc)
{
    int fw = 0, fh = 0;

    if (v->assets->kind != JV_TEXTURE)
        return 0;
    if (sc->zoom > 0)
        return sc->zoom;
    jb_frame_size(v->jb, &fw, &fh);
    return fit_zoom(fw, fh, v->textures[0].width, v->textures[0].height);
}

/* ------------------------------------------------------------------------ */
/* What the IDs say */

const char *jv_kind_name(int kind)
{
    return kind == JB_DEBUG_MESH_FACE   ? "mesh face"
           : kind == JB_DEBUG_BILLBOARD ? "billboard"
           : kind == JB_DEBUG_LINE3D    ? "3D line"
                                        : "2D";
}

int jv_face_material(const jv_view *v, int face)
{
    return v->assets->kind == JV_MESH && face >= 0 && face < v->mesh.face_count
               ? v->mesh.faces[face].material
               : -1;
}

int jv_face_blends(const jv_view *v, int face)
{
    int m = jv_face_material(v, face);

    return m >= 0 && v->mesh.materials[m].blend != JB_BLEND_NONE;
}

void jv_draw_flags(const jv_view *v, const jb_debug_draw *d, char *out, size_t size)
{
    snprintf(out, size, "%s%s%s%s%s", d->flags & JB_DEBUG_CLIPPED ? " clipped" : "",
             d->flags & JB_DEBUG_SUBDIVIDED ? " subdivided" : "",
             d->flags & JB_DEBUG_SORT_POINT ? " sort-point" : "",
             d->flags & JB_DEBUG_BUCKETS ? " buckets" : "",
             jv_face_blends(v, d->face) ? " blended" : "");
}

void jv_pixel_text(const jv_view *v, const jv_capture *cap, int x, int y, char *out, size_t size)
{
    const uint8_t *p;
    size_t k;
    uint32_t id;
    int n;

    if (x < 0 || y < 0 || x >= cap->width || y >= cap->height || cap->ids == NULL) {
        snprintf(out, size, "outside the %d x %d frame", cap->width, cap->height);
        return;
    }
    k = (size_t)y * (size_t)cap->width + (size_t)x;
    p = cap->rgba + k * 4;
    id = cap->ids[k];
    n = snprintf(out, size, "colour %02x%02x%02x, ", p[0], p[1], p[2]);
    if (n < 0 || (size_t)n >= size)
        return;
    out += n;
    size -= (size_t)n;
    if (id == JB_DEBUG_ID_NONE) {
        snprintf(out, size, "no ID (the clear, or only blended writes)");
    } else if (id == JB_DEBUG_ID_CONSOLE) {
        snprintf(out, size, "the console level");
    } else if (id > cap->count) {
        snprintf(out, size, "a draw of an earlier frame");
    } else {
        const jb_debug_draw *d = &cap->records[id];
        char flags[96], face[48] = "";

        jv_draw_flags(v, d, flags, sizeof flags);
        if (d->face >= 0)
            snprintf(face, sizeof face, " %d (material %d)", d->face, jv_face_material(v, d->face));
        snprintf(out, size, "id %lu, %s%s, bucket %d, otz %ld, records %d, flags%s",
                 (unsigned long)id, jv_kind_name(d->kind), face, d->bucket, (long)d->otz,
                 d->records, flags[0] ? flags : " none");
    }
}

void jv_at_line(const jv_view *v, const jv_capture *cap, int x, int y, char *out, size_t size)
{
    char text[400];

    jv_pixel_text(v, cap, x, y, text, sizeof text);
    snprintf(out, size, "at (%d, %d): %s", x, y, text);
}

void jv_capture_pixels(const jv_capture *cap, unsigned long *pixels, unsigned long *none,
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
