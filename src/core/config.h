/*
 * The options a context is created with (context.h). Internal: the public
 * jb_config will be built on it.
 */
#ifndef JBI_CORE_CONFIG_H
#define JBI_CORE_CONFIG_H

#include <jitterbug.h>

#include "core/alloc.h"
#include "core/precise_source.h"

/* A message from the library. Called on the
   thread that made the call into the context. jb_config.log, a jb_log_fn,
   is passed on as one, so JB_CALL. */
typedef void (JB_CALL *jbi_log_fn)(void *user, const char *message);

/* Why a backend, and so a context, could not be made. The numbers are
   part of jb_backend_request's prefix (below), the same in every
   release: never renumbered. */
typedef enum jbi_create_status {
    JBI_CREATE_OK = 0,
    /* An allocation failed (host memory, or the device's for a GPU
       backend). */
    JBI_CREATE_NO_MEMORY = 1,
    /* The backend cannot run here at all: no loader, no suitable device,
       a required feature or limit missing. Not a reason to try again. */
    JBI_CREATE_UNSUPPORTED = 2,
} jbi_create_status;

struct jbi_backend;
struct jbi_config;

/*
 * A backend's constructor (backend.h), as the context calls it: a backend
 * configured from cfg (scale, dither, threads, exact_1x, persp_span,
 * persp_span_1x, log, alloc), with both VRAMs zero, *scale the scale in
 * effect. A backend without memory for the scale asked may fall back to a
 * lower one and say so in *scale, as the software backend does (jb_create
 * refuses that, as out of memory). A configuration the backend cannot draw
 * at all, such as a scale it does not implement, is not a fallback: it
 * fails with JBI_CREATE_UNSUPPORTED. On failure it returns NULL with the
 * reason in *status, having freed whatever it made; the context does not
 * try another backend. user is jbi_config.backend_user.
 */
typedef struct jbi_backend *(*jbi_backend_factory)(const struct jbi_config *cfg, void *user,
                                                   int *scale, jbi_create_status *status);

/* Optional jb_frame fast path for a shown 15-bit display. Returns the
   same RGBA bytes as scanout_rgba in memory owned by the backend, valid
   until the next call to this operation or destruction. NULL asks the
   caller to use its own buffer (also on device loss). */
typedef const uint8_t *(*jbi_frame_view_fn)(struct jbi_backend *b, int x, int y, int w, int h,
                                            unsigned opaque);

/*
 * jb_config.backend's request (include/jitterbug.h, jb_backend_fn): what
 * jb_create asks of a backend library's entry point (such as jb_vulkan,
 * src/vk/entry.c), and its answer. A backend library is built from the
 * same sources as the core, but a program may load it beside another
 * release's core (two shared libraries updated apart), so the first three
 * members are the same in every release: the entry point sets
 * backend_version, reads version before anything else, and refuses
 * another release's request with status JBI_CREATE_UNSUPPORTED, touching
 * nothing after them. The core fills in every member before the call.
 * The handshake only works between releases that have it: a 0.2 core has
 * no jb_config.backend at all, and static archives of two releases linked
 * into one program share every internal symbol, so they are never told
 * apart (link both from one release).
 */
struct jb_backend_request {
    /* The same in every release. */
    unsigned version;         /* in: the core's JB_VERSION */
    unsigned backend_version; /* out: the backend library's JB_VERSION */
    int status;               /* in: negative request size, out: jbi_create_status */
    /* This release's. */
    const struct jbi_config *config; /* in */
    struct jbi_backend *backend;     /* out: NULL on failure */
    int scale;                       /* out: as jbi_backend_factory's *scale */
    const void *backend_options;     /* in: jb_create_ex's backend_options, or NULL */
    /* Optional tail. Earlier cores of the same version pass a nonnegative
       status and provide no tail. Earlier backends leave it NULL. */
    jbi_frame_view_fn frame_view; /* out */
};

typedef struct jbi_config {
    /*
     * Internal resolution: 1..JBI_MAX_SCALE renders at that multiple of
     * the native resolution (clamped). Changeable later (jbi_configure).
     */
    int scale;
    /*
     * -1: the default (the console's dithering at 1x, none above); 0 off;
     * 1 on (scaled over 1x pixels above 1x).
     */
    int dither;
    /* Rasterising threads; 0 for one per CPU, up to 16. */
    int threads;
    /*
     * Above 1x, drawn pixels reach the 1x VRAM only from the scaled one,
     * smoothed, unless exact_1x keeps drawing them at 1x as the console
     * would, which costs a second rasterisation (src/soft/soft.c). 0 or 1.
     */
    int exact_1x;
    /*
     * 0 maps textures affinely, as the console (the default); 1
     * perspective-correct where every vertex has a precise record with a
     * depth, which needs an enabled precise source.
     */
    int texture_perspective;
    /*
     * Perspective-correct texturing computes exact values every
     * persp_span pixels along a row in the scaled pass, every
     * persp_span_1x pixels at 1x, and interpolates linearly in between;
     * 1 is every pixel. 1..64; out of range means the default (8 and 4).
     */
    int persp_span;
    int persp_span_1x;
    /* Sub-pixel vertex positions (precise_source.h): copied when the
       context is created; NULL for none. */
    const jbi_precise_source *precise;
    /* Messages (no memory for a scale, a worker thread that would not
       start); NULL drops them. */
    jbi_log_fn log;
    void *log_user;
    /* Where the context's memory comes from (alloc.h); all zero for the C
       library's. */
    jbi_allocator alloc;
    /*
     * The backend the context draws with: NULL for the software one
     * (src/soft, jbi_soft_factory), else a factory and the user data
     * passed to it. The public API's jb_config.backend comes here through
     * a factory of jb_create's (src/api/create.c); the tests pick a
     * backend with it too (tests/backend_select.h).
     */
    jbi_backend_factory backend;
    void *backend_user;
    /* jb_config.backend_device: for a backend with several devices, which
       one (src/vk/vk.h, "Choosing the device"); NULL or "" for its own
       choice. Read only while the backend is made; the software backend
       ignores it. */
    const char *backend_device;
} jbi_config;

/* The defaults: scale 1, dither -1, 1 thread, exact_1x 0, affine
   textures, spans 8 and 4, no precise source, no log, the C library's
   allocator, the software backend. */
void jbi_config_default(jbi_config *cfg);

enum { JBI_PERSP_SPAN = 8, JBI_PERSP_SPAN_1X = 4, JBI_PERSP_SPAN_MAX = 64 };

#endif
