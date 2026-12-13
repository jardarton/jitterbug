/*
 * jb-view's core: the files it shows, the context it draws them with, the
 * runtime switches and the camera, and one frame drawn and kept. Nothing
 * here knows of the command line or of how a frame is shown, so a window
 * front end (an interactive viewer) can sit on it beside the headless
 * verbs: it would make the same jv_view, change a jv_switches or a
 * jv_orbit on a key press, call jv_view_apply and jv_view_capture (or draw
 * the frame itself with jv_view_draw) and present the pixels.
 *
 * C99 against <jitterbug.h> alone (and src/api/formats.h for the .jbm
 * header's texture slots).
 */
#ifndef JB_VIEW_VIEW_H
#define JB_VIEW_VIEW_H

#include <stddef.h>
#include <stdint.h>

#include <jitterbug.h>

/* ------------------------------------------------------------------------ */
/* Files */

enum { JV_MESH = 1, JV_TEXTURE = 2 };

typedef struct jv_file {
    const char *path; /* as given (not copied) */
    unsigned char *data;
    size_t size;
} jv_file;

/* The input and the textures for its slots, read whole into memory, so
   that any number of contexts can load them (jv_view_open). */
typedef struct jv_assets {
    int kind;               /* JV_MESH or JV_TEXTURE, from the magic */
    jv_file main;           /* the .jbm or .jbt */
    int slots;              /* a mesh's texture slots */
    int *slot_size;         /* slots x (width, height) */
    jv_file *textures;      /* the .jbt files given, one a slot in order */
    int texture_count;
} jv_assets;

/* Reads path and the texture files (a mesh's slots in order; none for a
   texture). 1, or 0 with a message in err. */
int jv_assets_load(jv_assets *a, const char *path, const char *const *textures, int count,
                   char *err, size_t errlen);
void jv_assets_free(jv_assets *a);

/* ------------------------------------------------------------------------ */
/* Settings */

/* The runtime switches: what jb_set_* changes on a live context. */
typedef struct jv_switches {
    int scale;       /* 1..8 */
    int dither;      /* jb_set_dither */
    int precise;     /* jb_set_precise_vertices */
    int perspective; /* jb_set_perspective_correct */
    int widescreen;  /* jb_set_widescreen */
    int subdivision; /* 0, or 8..1023 */
    int geometry;    /* JB_GEOMETRY_GTE or JB_GEOMETRY_FLOAT */
    int threads;     /* 0: one per CPU (up to 16), else 1..64 */
} jv_switches;

/* The console's: everything off, 1x, the GTE path. */
void jv_switches_default(jv_switches *s);

enum { JV_BACKEND_SOFTWARE = 0, JV_BACKEND_VULKAN = 1 };

/* What is fixed when a context is made (jv_view_open). */
typedef struct jv_setup {
    int width, height;      /* the display in 1x pixels (jb_config) */
    int backend;            /* JV_BACKEND_* asked for */
    int require_backend;    /* not 0: no fallback to software */
    int reserve_widescreen; /* jb_config.widescreen: 16:9 can be switched on */
    int max_primitives;     /* jb_config's; 0 the default */
    int ot_size;
    jb_log_fn log;          /* the library's messages (jb_config.log); NULL
                               drops them */
    void *log_user;
} jv_setup;

void jv_setup_default(jv_setup *s);

/* What is drawn and from where. */
typedef struct jv_orbit {
    float yaw, pitch;        /* degrees round the target: 0, 0 looks down -z */
    float distance;          /* world units from the target; 0: framed */
    int has_target;
    jb_vec3 target;          /* default: the mesh's bounds' centre */
    float fov;               /* vertical, degrees; 0: 60 */
    jb_vec3 rotate;          /* the model turned about its centre, degrees */
} jv_orbit;

typedef struct jv_scene {
    uint32_t clear; /* JB_RGB */
    int lights;     /* not 0: an ambient and a light from the viewer's upper
                       left; 0: the context's defaults (full ambient) */
    int palette;    /* a texture's palette shown (0..palettes-1) */
    int zoom;       /* a texture's size on the frame; 0 the largest whole
                       multiple that fits */
    jv_orbit orbit;
} jv_scene;

void jv_scene_default(jv_scene *s);

/* The camera a frame is drawn with, from a jv_orbit and the mesh. */
typedef struct jv_camera {
    jb_camera camera;
    jb_mat4 model;
    jb_vec3 centre;   /* the bounds' */
    float radius;     /* the bounds' half diagonal */
    float distance;   /* eye to target */
    jb_vec3 light;    /* the way the light travels, world space */
} jv_camera;

/* ------------------------------------------------------------------------ */
/* The view: a context with the files loaded */

typedef struct jv_view {
    jb_context *jb;
    const jv_assets *assets;
    jv_setup setup;
    jv_switches on;         /* as last applied */
    int ids;                /* debug IDs on */
    jb_texture *textures;   /* one a slot, or the texture */
    int texture_count;
    int placeholders;       /* slots given a checker for want of a file */
    jb_mesh mesh;           /* JV_MESH */
    jb_material *opaque;    /* the mesh's materials with blending off */
    int blended;            /* materials that blend */
    jb_mesh_face *probe_faces;    /* the faces, one changed for a probe */
    jb_material *probe_materials; /* the materials and one more */
    int probe_slot;         /* the material a probed face takes: one past the
                               last, or at 65536 materials one no face uses;
                               -1 none (a probe cannot be made) */
    int palettes;           /* JV_TEXTURE: its palettes (0 at 15 bits) */
    int depth;              /* JV_TEXTURE: 4, 8 or 15 */
    const uint16_t *palette_data; /* its palettes, in the file's bytes */
    int shown_palette;      /* the one written to VRAM */
    jb_vec3 lo, hi;         /* JV_MESH: the positions' bounds */
} jv_view;

/* A context made by setup and switches, with the assets loaded in it. 1, or
   0 with a message in err (the context, if made, destroyed). The library's
   messages, and the view's own (Vulkan asked for and the software backend
   drawing instead), go to setup->log. */
int jv_view_open(jv_view *v, const jv_assets *a, const jv_setup *setup, const jv_switches *sw,
                 char *err, size_t errlen);
void jv_view_close(jv_view *v);

/* The runtime switches, onto the live context, one by one. 1, or 0 with
   err: then v->on holds the switches that did take, which is the
   context's state (the one that failed and those after it as before). */
int jv_view_apply(jv_view *v, const jv_switches *sw, char *err, size_t errlen);

/* Debug draw IDs on or off (between frames). 1, or 0 with err. */
int jv_view_ids(jv_view *v, int on, char *err, size_t errlen);

/* The camera the scene's orbit gives for this mesh, worked out in double
   and given in float. 1, or 0 with err naming the options that make it
   one jitterbug cannot take (not finite in float, the eye on the target,
   a field of view too narrow). */
int jv_view_camera(const jv_view *v, const jv_orbit *o, jv_camera *out, char *err,
                   size_t errlen);

/* jv_view_camera, and the camera then given to the context as a frame
   would give it (jb_set_camera), so that what the renderer refuses after
   rounding to float is found before drawing. 1, or 0 with err naming the
   orbit options. */
int jv_view_camera_check(jv_view *v, const jv_orbit *o, char *err, size_t errlen);

/* How a frame is drawn: everything, or one face of the mesh alone; the
   mesh's materials as they are or with their blending off; and one face
   drawn with its blending off, every other face as it is (with opaque,
   every face is: opaque wins). */
typedef struct jv_draw {
    int only_face;    /* -1: all */
    int opaque;       /* every material's blending off */
    int unblend_face; /* -1: none */
} jv_draw;

/* What jv_draw gives for a frame as the file has it. */
void jv_draw_default(jv_draw *d);

/* The probes as text ("face 3 alone, opaque, face 5 unblended"): 1, or 0
   (and "none") for a frame as the file has it. */
int jv_draw_label(const jv_draw *d, char *out, size_t size);

/* Whether a frame with one face's blending off (jv_draw.unblend_face) can
   be drawn: a mesh with blended materials and a material slot for it. */
int jv_view_can_probe(const jv_view *v);

/* One frame, begun, drawn and ended. *before gets the result of what
   comes before the draws (the palette, camera and lights, jb_begin_frame):
   anything but JB_OK means no frame was drawn, and jb_error_string says
   why. Returns jb_end_frame's result: the frame's first failure, which
   jb_frame_stats tells about (the frame is drawn all the same). */
jb_result jv_view_draw(jv_view *v, const jv_scene *sc, const jv_draw *d, jb_result *before);

/* One frame drawn and kept. */
typedef struct jv_capture {
    int width, height;      /* jb_frame's, at the scale */
    uint8_t *rgba;          /* width x height x 4 */
    uint32_t *ids;          /* with IDs on, else NULL */
    uint32_t count;         /* the frame's draw IDs */
    jb_debug_draw *records; /* [count + 1], label NULL; [0] unused */
    jb_stats stats;
    jb_result end;          /* jb_end_frame's */
} jv_capture;

/* Draws a frame (jv_view_draw) and keeps its pixels, IDs and descriptions
   (with IDs on) and statistics. 1, or 0 with err (no memory, a frame that
   could not begin, a failed device). A face drawn alone (jv_draw.only_face)
   is described by its own index in the mesh. */
int jv_view_capture(jv_view *v, const jv_scene *sc, const jv_draw *d, jv_capture *cap, char *err,
                    size_t errlen);
void jv_capture_free(jv_capture *cap);

/* The zoom a texture is drawn at with sc (its --zoom, or the largest
   whole one that fits nine tenths of the frame); 0 for a mesh. */
int jv_view_zoom(const jv_view *v, const jv_scene *sc);

/* ------------------------------------------------------------------------ */
/* What a frame's debug IDs say: inspect's report and a viewer's readout */

/* "mesh face", "billboard", "3D line" or "2D". */
const char *jv_kind_name(int kind);

/* A mesh face's material, -1 for none (a texture, a face out of range);
   whether that material blends, as the file has it. */
int jv_face_material(const jv_view *v, int face);
int jv_face_blends(const jv_view *v, int face);

/* A draw's flags as words, each after a space (" clipped buckets
   blended"), "" for none. */
void jv_draw_flags(const jv_view *v, const jb_debug_draw *d, char *out, size_t size);

/* The pixel at (x, y) of a frame kept with IDs (at the scale), as inspect
   --at reports it after "at (X, Y): ": its colour and the draw that wrote
   it ("colour 3a4b5c, id 7, mesh face 3 (material 1), bucket 412, otz
   1650, records 2, flags blended"), or that it is outside the frame. */
void jv_pixel_text(const jv_view *v, const jv_capture *cap, int x, int y, char *out, size_t size);

/* The same after "at (X, Y): ", the line inspect --at prints and show's
   readout gives. */
void jv_at_line(const jv_view *v, const jv_capture *cap, int x, int y, char *out, size_t size);

/* The frame's pixels by ID: pixels[id] (count + 1 of them, zeroed by the
   caller) for each draw's, and those of no ID, the console level and
   earlier frames' draws. */
void jv_capture_pixels(const jv_capture *cap, unsigned long *pixels, unsigned long *none,
                       unsigned long *console, unsigned long *other);

/* The settings as text, as the sheet labels a cell: "2x gte dither". */
void jv_switches_label(const jv_switches *s, char *out, size_t size);

#endif
