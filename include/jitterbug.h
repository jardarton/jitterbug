/*
 * jitterbug: a renderer that draws like the PlayStation GPU.
 *
 * The public API. C99, and it also compiles as C++. Every name starts with
 * jb_ or JB_. There is no global state.
 *
 * Three levels, each built on the one before:
 *
 *   - The console level: a context is one GPU with its 1024 x 512 VRAM of
 *     16-bit pixels, driven by the words a console program writes to the
 *     GPU's two ports (GP0 for drawing and VRAM transfers, GP1 for the
 *     display), read back through GPUREAD and GPUSTAT, and shown with
 *     jb_frame. Commands, their words and their limits are the console's,
 *     as the public hardware documentation (psx-spx, "GPU") describes
 *     them. The same commands can also be given as calls (VRAM, Drawing),
 *     kept in an ordering table (The ordering table), and a context has
 *     the console's geometry coprocessor, the GTE (Geometry). Calls here
 *     act at once and refuse what the console's words cannot carry.
 *   - Helpers for the console level: colour constants and the words of
 *     common commands, which spell out the console's model rather than
 *     hide it.
 *   - The friendly level: a frame that double-buffers in VRAM and draws
 *     what is recorded into it when it ends, in layers and an ordering
 *     table of its own, and 2D drawing that clips what the console would
 *     refuse.
 *
 * Sections, in order: Results, Contexts (with the backend that draws a
 * context, and the options that can change at run time); the console
 * level: The GPU's ports, VRAM, Drawing
 * (with the structs the friendly level's 2D drawing takes too), The
 * ordering table, Geometry (the GTE, its helpers and fixed-point maths),
 * Output (the display as shown), Helpers; then the friendly level, where
 * a program that draws frames can start reading: The frame, Textures
 * (placing textures and palettes in VRAM, for any call that takes a
 * texture; texture files), 2D drawing, Sprites and text, Scene geometry
 * (float maths, camera, lights, fog, meshes), 3D drawing (with mesh
 * files), to look into what a frame did, Debug draw IDs and Frame
 * statistics, and Frames in flight.
 *
 * Backends: a context draws with the software backend, on the CPU, unless
 * it is made with another (jb_config.backend), such as the Vulkan one of
 * the separate library jitterbug_vk (jitterbug_vk.h). Every backend draws
 * the same pixels, and everything below holds for each. A later release
 * may add an option that only some backends have; the others refuse it
 * with JB_ERROR_UNSUPPORTED.
 *
 * Threads: a context is used from one thread at a time. It may move to
 * another thread, as long as no two calls on it overlap (a program hands
 * it over as it does any memory, with a lock or a queue); calls on its
 * ordering tables count as calls on it. Different contexts are independent
 * and may be used from different threads at once. A context may run worker
 * threads of its own while a call is inside it; callbacks (log, allocator)
 * are called on the thread that made that call (Callbacks, below). A child
 * process made by fork cannot use its parent's contexts, nor destroy them:
 * the worker threads are not in it.
 *
 * Errors: most calls that can fail return a jb_result; the others say how
 * they show a failure (jb_frame returns NULL). Nothing aborts, and nothing
 * is printed, except Vulkan validation messages that were asked for with
 * no log to take them (JB_VULKAN_VALIDATION, jitterbug_vk.h); the log
 * callback, when set, receives every error message and a few warnings.
 * jb_error_string gives the detail of the last failed call on a context,
 * and the context also keeps the first failure until it is taken
 * (jb_check, jb_end_frame), so a program can check once a frame instead of
 * after every call. A call that takes the context const does neither.
 *
 * Pointers: a call reads what its arguments point to before it returns,
 * and keeps no pointer to it, unless its description says otherwise
 * (jb_config's callbacks and their user pointers; jb_texture_parse, whose
 * desc points into data). Memory the library returns is the library's: a
 * program only reads it, for as long as its description says, and never
 * frees it itself (a loaded mesh goes with jb_mesh_destroy). Constant
 * texts (jb_version_string, jb_result_string) last as long as their
 * library is loaded, and neither this library nor a backend library may be
 * unloaded while a context exists.
 *
 * Text: strings end with a 0 byte, and the library's own words are ASCII.
 * What it was given it repeats byte for byte, in the encoding it came in:
 * a path or a label as it was passed (for paths on Windows, the ANSI code
 * page: jb_frame_save_png), a Vulkan device's name as its driver gives it
 * (UTF-8, by Vulkan's rules). Details and log messages are cut to fit,
 * perhaps inside a UTF-8 character, so not every string is valid UTF-8.
 *
 * Later releases: before 1.0 any minor release may change the API and the
 * ABI. From 1.0 until 2.0 every function's signature, struct's layout and
 * constant's value stays as it is, but for the version numbers and for
 * limits, which may rise, never fall. What is new comes as new calls and
 * structs, not as new fields, and a value, flag or size one release
 * refuses may be accepted by a later one. A later release may also
 * return a kind, a backend number or a flag bit this header does not have:
 * ignore flag bits you do not know, and take an unknown kind for
 * "something else". jb_result is the exception: it gains no value.
 */
#ifndef JITTERBUG_H
#define JITTERBUG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The version. The build reads it from here. No ABI promise before 1.0. */
#define JB_VERSION_MAJOR 0
#define JB_VERSION_MINOR 100
#define JB_VERSION_PATCH 0

#define JB_VERSION_NUMBER(major, minor, patch) (((major) << 16) | ((minor) << 8) | (patch))
#define JB_VERSION JB_VERSION_NUMBER(JB_VERSION_MAJOR, JB_VERSION_MINOR, JB_VERSION_PATCH)

/* JB_API marks what a shared library exports. Define JB_SHARED when using
 * jitterbug as a DLL on Windows. */
#if defined(_WIN32) && defined(JB_BUILD_SHARED)
#define JB_API __declspec(dllexport)
#elif defined(_WIN32) && defined(JB_SHARED)
#define JB_API __declspec(dllimport)
#elif defined(__GNUC__)
#define JB_API __attribute__((visibility("default")))
#else
#define JB_API
#endif

/* JB_CALL is the calling convention of every function here and of the
 * callbacks a program passes in. It matters only to a Windows program built
 * with a default other than __cdecl (MSVC's /Gv or /Gz), which must put
 * JB_CALL on its own callbacks, and in its own types of pointers to these
 * functions (as for GetProcAddress):
 *     static void JB_CALL on_log(void *user, const char *message)
 *     jb_vec3 (JB_CALL *cross)(jb_vec3 a, jb_vec3 b) = jb_vec3_cross; */
#ifdef _WIN32
#define JB_CALL __cdecl
#else
#define JB_CALL
#endif

/* The version of the library in use, as JB_VERSION_NUMBER packs it. The
 * library fits this header when its major and minor version are the same:
 *     jb_version() >> 8 == JB_VERSION >> 8
 * From 1.0, when its major version is the same and it is not older:
 *     jb_version() >> 16 == JB_VERSION_MAJOR && jb_version() >= JB_VERSION */
JB_API unsigned JB_CALL jb_version(void);

/* The same as text, "major.minor.patch". */
JB_API const char *JB_CALL jb_version_string(void);

/* ------------------------------------------------------------------------ */
/* Results */

/* What a call returns: these five in every release up to 2.0. A new kind of
 * failure takes the one that fits best, and jb_error_string says more. */
typedef enum jb_result {
    JB_OK = 0,
    JB_ERROR_INVALID_ARGUMENT = 1, /* a bad argument or file, or a call at a wrong time */
    JB_ERROR_OUT_OF_MEMORY = 2,    /* no memory, or no room (VRAM, or a full frame, which
                                      keeps what a draw had recorded: Capacity) */
    JB_ERROR_UNSUPPORTED = 3,      /* a valid request this build can't do */
    JB_ERROR_DEVICE_LOST = 4       /* the backend's device failed (jb_check) */
} jb_result;

/* A short constant description of a result code ("out of memory"), or
 * "unknown result" for a value that isn't one. Never NULL. */
JB_API const char *JB_CALL jb_result_string(jb_result result);

/* jb_context, below. */
typedef struct jb_context jb_context;

/*
 * The sticky error. Every call that fails on a context returns its result
 * and sets jb_error_string as always; the context also latches the first
 * such failure, its result and its detail, and keeps it (later failures do
 * not replace it) until it is taken. (Not so a call that takes the context
 * const, such as jb_frame_projection: it only returns its result, and
 * leaves jb_error_string as it was.)
 * jb_check takes it: it returns that result, or JB_OK if no call has
 * failed since it was last taken, and clears it. *detail (when detail is
 * not NULL) gets its detail, "" with JB_OK; the text belongs to the
 * context and stays valid until the next failing call or the next jb_check
 * or jb_end_frame (which takes it too).
 * Calls that fail for jb NULL have no context to latch into.
 *
 * So code can make calls unchecked and look once:
 *     jb_gte_write(jb, ...); jb_prim_poly(jb, ...); ...
 *     if (jb_check(jb, &why) != JB_OK) report(why);
 *
 * For jb NULL it returns JB_ERROR_INVALID_ARGUMENT with *detail
 * "no context".
 *
 * A backend's device that fails after the context is made (on Vulkan: the
 * device lost, as when a driver resets a GPU that ran too long, or out of
 * memory in a submission) is latched too: from then on, whenever nothing
 * else is latched, jb_check and a valid jb_end_frame return
 * JB_ERROR_DEVICE_LOST, which stays as the failure does. The context draws
 * nothing more; every other call still returns as before and is harmless
 * (reads give zeros, jb_frame a black frame), jb_set_scale,
 * jb_set_depth_export and a change of jb_set_debug_ids fail with
 * JB_ERROR_DEVICE_LOST, and jb_destroy frees it. A program that wants to
 * go on drawing makes a new context (on the same backend, or with
 * jb_config.backend NULL on the software one). The software backend never
 * fails this way.
 */
JB_API jb_result JB_CALL jb_check(jb_context *jb, const char **detail);

/* ------------------------------------------------------------------------ */
/* Contexts */

/*
 * Callbacks: the functions a program gives a context in jb_config (log,
 * alloc and free), each called with its user pointer.
 *   - They, and what their user pointers point to, must stay valid until
 *     jb_destroy returns, or until jb_create returns NULL. jb_destroy
 *     itself calls free, and may call log.
 *   - They are called only during a call into the library, on the thread
 *     that made that call, never on the library's worker threads. Contexts
 *     used on several threads may call theirs at the same time, so what
 *     those share must allow it.
 *   - A callback must not call this library or a backend library, for any
 *     context, except jb_version, jb_version_string and jb_result_string.
 *   - A callback must return normally: no longjmp and no C++ exception may
 *     leave it.
 *   - While any of them runs, worker threads may still be reading what the
 *     call was given (a mesh, say), so a callback must not change, move or
 *     free that.
 *   - They are JB_CALL functions (above), which matters in a Windows
 *     program built with /Gv or /Gz.
 */

/* A message from the library, which adds no newline at its end: text for
 * people, whose wording may change in any release. It is valid only until the
 * callback returns: copy it to keep it. */
typedef void (JB_CALL *jb_log_fn)(void *user, const char *message);

/* Memory for the library: size bytes (never 0) aligned for any object, as
 * malloc gives, or NULL. free gets only what alloc returned with the same
 * user pointer, once each, and never NULL. */
typedef void *(JB_CALL *jb_alloc_fn)(void *user, size_t size);
typedef void (JB_CALL *jb_free_fn)(void *user, void *ptr);

/*
 * A backend library's entry point, which jb_create calls to make the
 * backend a context draws with: jb_vulkan, in jitterbug_vk (the header
 * jitterbug_vk.h, the library jitterbug_vk, CMake's jitterbug::vulkan,
 * pkg-config's jitterbug_vk). jb_backend_request is the library's own and
 * is not defined here: a program passes such a function in
 * jb_config.backend and never calls it, and there is no way to write one.
 * A backend library and this one must be the same release: shared
 * libraries of two releases are told apart, and the backend refuses with
 * JB_ERROR_UNSUPPORTED; static archives of two releases linked into one
 * program cannot be, so link both from one release.
 */
typedef struct jb_backend_request jb_backend_request;
typedef void (JB_CALL *jb_backend_fn)(jb_backend_request *request);

/*
 * How a context is made. All zero means every default, so
 * jb_create(&(jb_config){ .scale = 2 }, NULL) in C99 changes one thing.
 * Zero the whole struct ({0}, a designated initialiser, or memset) before
 * setting fields: a field left indeterminate (backend, a function pointer,
 * above all) is undefined behaviour when jb_create reads it. Its layout is
 * fixed from 1.0: later releases add calls, not fields.
 */
typedef struct jb_config {
    /*
     * Internal resolution: 0 or 1 draws at the console's 1x; 2 to 8 draws
     * every primitive again at that multiple, and jb_frame shows that
     * picture. By default the 1x VRAM is drawn at any scale by the same
     * integer path a 1x context uses, so everything read back (GPUREAD)
     * and every 4- and 8-bit texture and palette is what a 1x context
     * would hold (docs/conformance.md says how far that path is checked
     * against a console). See jb_set_exact_1x for the option to skip
     * that pass above 1x and average scaled pixels on demand. Negative is
     * JB_ERROR_INVALID_ARGUMENT; above 8 is JB_ERROR_UNSUPPORTED.
     */
    int scale;
    /*
     * The display size in 1x pixels, shown by jb_frame until a GP1(08h)
     * display mode sets one of the console's sizes: 1 to 1024 wide, 1 to
     * 512 high, any rectangle (a 427 x 240 display is a 16:9 one). 0 means
     * 320 wide, or 240 high. Out of range is JB_ERROR_INVALID_ARGUMENT.
     */
    int width;
    int height;
    /* Worker threads, 1 to 64 (including the calling thread); 0 for one
     * per CPU, up to 16. Used for software rasterisation, and on both
     * backends for large mesh draws and eligible jb_frame widening. For
     * identical inputs and successful allocations in the supported
     * floating-point environment, results do not depend on it. Out of
     * range is JB_ERROR_INVALID_ARGUMENT. A single-threaded build (CMake
     * JB_THREADS=OFF, the Emscripten default when JB_WASM_THREADS=OFF;
     * -DJB_WASM_THREADS=ON enables threads) runs on the calling thread
     * alone: 0 means 1, and more than 1 is not an error but is clamped
     * to 1 (logged on the software backend, as when its threads will not
     * start; Vulkan's lazy worker pool falls back silently; see
     * jb_set_threads). */
    int threads;
    /*
     * Precise vertices, for scales above 1x. Not 0: the context's GTE
     * (jb_gte_command) remembers the unrounded screen position of every
     * vertex RTPS and RTPT project, and a polygon or line vertex at the
     * same integer position as one of those projections is drawn at its
     * sub-pixel position in the scaled picture, so geometry no longer snaps
     * to the 1x pixel grid (no vertex jitter). The match is by position
     * alone: a vertex the program placed itself on such a pixel moves by
     * up to a pixel too. Rectangles keep their integer positions; at 1x
     * nothing changes. Above 1x the separate exact 1x pass ignores this
     * option. With jb_set_exact_1x(jb, 0), read-back can reflect it.
     * Call jb_gte_begin_frame before each frame's projections. 0 (the
     * default) is the console.
     */
    int precise_vertices;
    /*
     * Perspective-correct textures. Not 0: a textured triangle whose three
     * vertices are at the positions of recent GTE projections (as for
     * precise_vertices, which need not be on) is textured with their
     * depths, perspective-correctly, rather than affinely as the console
     * does (no texture wobble); a quad is its two triangles. Other textured
     * triangles stay affine. Above 1x the separate exact 1x pass stays
     * affine. With jb_set_exact_1x(jb, 0), read-back can reflect the
     * scaled picture's perspective correction. At 1x this option changes
     * the 1x VRAM directly. 0 (the default) is the console.
     *
     * These two options are the only console-level drawing that uses
     * floating point, and only to record the GTE's unrounded projections
     * (done the same way on every platform); rasterising itself is
     * integer arithmetic only, and with both options off it is integer
     * arithmetic throughout.
     *
     * The friendly level (The frame) does not match by position: what it
     * records carries each vertex's sub-pixel position and depth itself,
     * so with these options its geometry draws precisely and
     * perspective-correctly without the GTE's memory, and its 2D draws'
     * own vertices are never moved, nor drawn perspective-correctly (2D
     * vertices have no depth), even at positions where a jb_prim_* call
     * would find GTE depths. The new vertices where a 2D draw beyond the
     * console's limits is cut (2D drawing) lie between pixels and keep
     * their sub-pixel positions: with precise vertices the scaled picture
     * draws them there, so its edges near a cut can differ from the
     * picture without.
     */
    int perspective_correct;
    /* Where messages go; NULL drops them. */
    jb_log_fn log;
    void *log_user;
    /* Where every allocation made for the context goes (thread stacks and
     * the thread library's own memory excepted, and on the Vulkan backend
     * the Vulkan loader's and driver's). Both set, or both NULL for
     * malloc and free; one without the other is
     * JB_ERROR_INVALID_ARGUMENT. */
    jb_alloc_fn alloc;
    jb_free_fn free;
    void *alloc_user;
    /* The fields below came after the ones above, so that a positional
       initialiser of the earlier fields kept its meaning ({2, 320, 240, 0,
       0, 0, log, user} still sets the log). */
    /*
     * Widescreen. Not 0: the frame's buffers (jb_begin_frame) are reserved
     * for a 16:9 display as well, round(height x 16 / 9) pixels wide (427
     * for 240), and the display starts at that width; jb_set_widescreen
     * switches between it and width. 0 (the default): buffers of width,
     * and jb_set_widescreen cannot turn it on. Textures
     * (jb_texture_create) are kept out of the buffers, which serve both
     * widths.
     */
    int widescreen;
    /*
     * The frame's capacity: records a frame holds (one for each triangle,
     * quad, line segment and rectangle the GPU is to draw, so a clipped
     * primitive can take several; a polygon cut where a vertex lies more
     * than a pixel from its whole-pixel position takes a second set of
     * pieces for the precise-vertices pass, at any scale, since the
     * switches may change before the frame ends), 0 for
     * JB_DEFAULT_MAX_PRIMITIVES (8192),
     * up to JB_LIMIT_MAX_PRIMITIVES; and the buckets of the frame's scene
     * ordering table, 0 for JB_DEFAULT_OT_SIZE (1024), up to
     * JB_LIMIT_OT_SIZE. Negative or above the limit is
     * JB_ERROR_INVALID_ARGUMENT. The memory (about 250 bytes a record and
     * 8 a bucket) is allocated by the first jb_begin_frame, never later,
     * so a context that draws no frames does not pay for it.
     */
    int max_primitives;
    int ot_size;
    /* The geometry path of the friendly level's 3D drawing, as
       jb_set_geometry: JB_GEOMETRY_GTE (0, the default) or
       JB_GEOMETRY_FLOAT; anything else is JB_ERROR_INVALID_ARGUMENT. */
    int geometry;
    /* Not 0: the CLUT cache off from the start (jb_set_clut_cache). 0, the
       default, is the console: the cache on. */
    int clut_cache_off;
    /*
     * The backend the context draws with: NULL (the default) for the
     * software one, on the CPU, which this library has in itself; or a
     * backend library's entry point (jb_backend_fn), such as jb_vulkan
     * from jitterbug_vk, for its backend. Every backend draws the same
     * pixels, at every scale and with every option it has, and every call
     * behaves the same on each; every option in this header works on both.
     * jb_backend says which one a context has.
     * This library never loads a backend library itself: a program that
     * names one links it.
     *
     * A backend that cannot run here (for Vulkan: no Vulkan loader, no
     * device with what the backend needs, or a jb_config.scale whose
     * VRAM the device cannot hold) makes jb_create fail with
     * JB_ERROR_UNSUPPORTED, and one that runs out of memory (the host's
     * or the device's) with JB_ERROR_OUT_OF_MEMORY; it never falls back
     * to another backend, unless backend_fallback asks for that.
     */
    jb_backend_fn backend;
    /*
     * Not 0, with backend set: where that backend cannot run here
     * (JB_ERROR_UNSUPPORTED, above), the context is made on the software
     * backend instead, with the same configuration, and the reason goes
     * to the log. Running out of memory is still JB_ERROR_OUT_OF_MEMORY:
     * the software backend is not tried. 0 (the default): no fallback.
     */
    int backend_fallback;
    /*
     * For a backend with several devices, which one: NULL or "" (the
     * default) for the backend's own choice, which on Vulkan is
     * JB_VULKAN_DEVICE where that is set and not empty, and the automatic
     * ranking only without it. For Vulkan (jitterbug_vk.h, "Choosing the
     * device"): a device's id from jb_vulkan_devices (a saved preference,
     * at best), or its index or a part of its name, as JB_VULKAN_DEVICE
     * takes them; it wins over JB_VULKAN_DEVICE. A device
     * it names that is not there, an id two devices share, or a device
     * that lacks what the backend needs, makes jb_create fail with
     * JB_ERROR_UNSUPPORTED, so backend_fallback applies. The software
     * backend ignores it. Read only during jb_create: the string need not
     * outlive the call.
     */
    const char *backend_device;
    /* What jb_frame's A bytes say, as jb_set_frame_alpha:
       JB_FRAME_ALPHA_OPAQUE (0, the default: 255 everywhere) or
       JB_FRAME_ALPHA_MASK; anything else is JB_ERROR_INVALID_ARGUMENT. */
    int frame_alpha;
    /* Subdivision of the friendly level's mesh faces, as
       jb_set_subdivision: 0 (the default, the console's look) for none, or
       8 to 1023, the longest edge in 1x pixels a face keeps before it is
       cut; anything else is JB_ERROR_INVALID_ARGUMENT. */
    int subdivision;
} jb_config;

/* jb_config's capacities: the defaults (for 0) and the largest values. */
enum {
    JB_DEFAULT_MAX_PRIMITIVES = 8192,
    JB_LIMIT_MAX_PRIMITIVES = 1 << 22,
    JB_DEFAULT_OT_SIZE = 1024,
    JB_LIMIT_OT_SIZE = 1 << 16
};

/* The friendly level's geometry paths (jb_set_geometry). */
enum { JB_GEOMETRY_GTE = 0, JB_GEOMETRY_FLOAT = 1 };

/* What jb_frame's A bytes say (jb_set_frame_alpha; Output says how).
   Later releases may add modes after these; this one refuses any
   other value. */
enum { JB_FRAME_ALPHA_OPAQUE = 0, JB_FRAME_ALPHA_MASK = 1 };

/* jb_mesh_draw.subdivision: no subdivision for that draw, whatever the
   context's (jb_set_subdivision). */
enum { JB_SUBDIVISION_OFF = -1 };

/*
 * A new context, or NULL. config NULL means all defaults. *result (when
 * result isn't NULL) gets JB_OK, or why there is no context:
 * JB_ERROR_INVALID_ARGUMENT or JB_ERROR_UNSUPPORTED for a config field
 * (see jb_config), JB_ERROR_UNSUPPORTED for a backend that cannot run
 * here (jb_config.backend), JB_ERROR_OUT_OF_MEMORY. The detail of a
 * failure goes to config->log.
 *
 * The context starts as the console's GPU does after GP1(00h) (see
 * jb_gp1): VRAM all zero, drawing state reset, display disabled (send
 * GP1(03h) with 0 to show it), display area at (0, 0) and of the
 * configured size, every GTE register 0. Its memory: 1 MB for the VRAM
 * and 1 MB for a buffer VRAM-to-CPU reads are copied into, 256 KB for the
 * GTE's table of projected vertices (precise_vertices), 128 KB for the
 * palettes the CLUT cache keeps (see jb_vram_load), about 1.69 MiB on
 * 64-bit hosts for the software queue on several threads or above 1x.
 * Above 1x allow another 1.85 MiB for the second bank and saved palettes
 * plus 1 MiB x scale x scale for the scaled VRAM. Allow 245 KB for the
 * table of textures and where they lie in VRAM (jb_texture_create),
 * from the first jb_frame the frame (4 bytes a pixel plus 63 bytes for
 * alignment), and from the first jb_begin_frame its records
 * (jb_config.max_primitives).
 *
 * On the Vulkan backend (jb_config.backend) both VRAMs and the palettes
 * reside in device memory. The host holds the backend's own queue and
 * bins (about 9.2 MiB, 10.4 MiB with depth, on 64-bit hosts) and,
 * in memory the device can see, a buffer to read VRAM
 * back (1 MB at first — enough for 1x and 24-bit frames, which read the
 * 1x plane — grown on demand to hold a scaled 15-bit frame, rounded up to
 * whole MB up to 64 MB at 8x, for normally one read-back a frame; if
 * growth is refused, the old buffer stays and the frame is read in bands
 * without retrying that rounded size or larger until a scale change
 * succeeds; a scale drop attempts to replace a grown buffer with a 1 MB
 * one and keeps the grown buffer if that allocation fails; a failed
 * device leaves the buffer alone) and 12 MiB of buffers that commands are
 * staged in. An integrated GPU can also keep a cached, mapped RGBA
 * buffer for large jb_frame images (4 bytes per scaled pixel, rounded up
 * to whole MiB, at most 128 MiB). It grows on demand and stays until
 * destruction. The ordinary host frame remains available if a read fails.
 */
JB_API jb_context *JB_CALL jb_create(const jb_config *config, jb_result *result);

/*
 * Like jb_create, with an optional pointer to backend-specific creation
 * options passed through to config->backend (NULL is identical to
 * jb_create). Ignored by the software backend, including when
 * config->backend_fallback falls back to software. For the Vulkan backend
 * (jitterbug_vk.h), pass a pointer to jb_vulkan_options (read only during
 * jb_create_ex).
 */
JB_API jb_context *JB_CALL jb_create_ex(const jb_config *config, const void *backend_options,
                                        jb_result *result);

/* The backends (jb_config.backend), as jb_backend gives them. */
enum { JB_BACKEND_SOFTWARE = 0, JB_BACKEND_VULKAN = 1 };

/*
 * The backend the context draws with: JB_BACKEND_SOFTWARE or
 * JB_BACKEND_VULKAN, which is how a context made with
 * jb_config.backend_fallback tells which one it got. -1 for jb NULL. It
 * never changes during the context's life.
 */
JB_API int JB_CALL jb_backend(const jb_context *jb);

/*
 * The backend as text, for a log or a bug report: "software", or
 * "Vulkan: " and the device's name as its driver gives it (such as
 * "Vulkan: AMD Radeon 610M (RADV GFX1036)"). Compare jb_backend, not this.
 * The text belongs to the context and stays valid until jb_destroy. For
 * NULL, "no context".
 */
JB_API const char *JB_CALL jb_backend_name(const jb_context *jb);

/* Frees the context and everything it holds, after joining its worker
 * threads. Every pointer it returned becomes invalid: frames, depths, IDs,
 * jb_frame_get's, loaded meshes' arrays, labels, its name and its error
 * texts. Ordering tables are not freed with it: destroy them first
 * (jb_ot_destroy). NULL is ignored. */
JB_API void JB_CALL jb_destroy(jb_context *jb);

/*
 * The detail of the most recent call that failed on this context (but for
 * calls that take it const, which leave this alone: jb_check), such as
 * "jb_gp0: words is NULL but count is 3"; "" if none has. Calls that
 * succeed leave it as it was. The text belongs to the context and stays
 * valid until its next failing call or jb_destroy. A long detail is cut to
 * fit, and its wording may change in any release: compare the jb_result,
 * not this. For NULL, "no context".
 */
JB_API const char *JB_CALL jb_error_string(const jb_context *jb);

/*
 * jb_config's options, changed at run time (say, on a key press). Each
 * applies to what is sent after the call; what is already drawn stays.
 * jb NULL is JB_ERROR_INVALID_ARGUMENT for each.
 *
 * jb_set_scale: jb_config.scale, with its range and errors. The 1x VRAM is
 * kept; the scaled picture is made again from it, so what was drawn at
 * the old scale shows with 1x detail until it is drawn again, and
 * jb_frame's size becomes the display size times the new scale. The same
 * scale as now does nothing (but fails on a failed device, as below).
 * Without memory for the new scale it is JB_ERROR_OUT_OF_MEMORY and
 * nothing changes: the context goes on at its old scale with its picture
 * as it was. The same, but
 * JB_ERROR_UNSUPPORTED, when the backend's device cannot hold the new
 * scale's VRAM for another reason (on Vulkan, a limit of the device or the
 * driver refusing it; the log says which), and JB_ERROR_DEVICE_LOST once
 * the device has failed (jb_check). With depth export on, the new scale's
 * depth plane counts too (jb_set_depth_export).
 *
 * jb_set_threads: jb_config.threads, with its range; for identical inputs
 * and successful allocations in the supported floating-point environment,
 * results do not depend on it, and nothing drawn changes. The same value
 * as now does nothing. On the software backend, fewer threads than asked
 * for (without memory for them, or threads that will not start) is logged,
 * and drawing goes on with those there are; no memory for the queue of
 * primitives that more than one thread at 1x needs is
 * JB_ERROR_OUT_OF_MEMORY, the old threads kept. On Vulkan, the context's
 * lazy worker pool grows on demand and handles a creation or startup
 * shortfall silently (using whichever workers started, or the calling
 * thread alone if fewer than two slots are available). In a
 * single-threaded build every request is met with the calling thread
 * alone: more than 1 returns JB_OK (and logs on the software backend that
 * fewer were started).
 *
 * jb_set_precise_vertices, jb_set_perspective_correct: the two options of
 * that name, on for any value but 0. A primitive takes them as they are
 * when it is sent; a frame's records (The frame) as they are when the
 * frame ends. Neither fails but for jb NULL.
 *
 * jb_set_clut_cache: the CLUT cache (see jb_vram_load), on for any value
 * but 0; on is the console and the default (jb_config.clut_cache_off).
 * Off, every 4- and 8-bit primitive reads its palette from VRAM as it is
 * drawn, so a palette rewritten in place draws at once with no GP0(01h).
 * It applies to primitives sent after it; turning it on starts with an
 * empty cache. Fails only for jb NULL.
 *
 * jb_set_exact_1x: whether scales above 1x also rasterise every primitive
 * into the 1x VRAM by the console's integer path, on for any value but 0;
 * on (1) is the default. With it off (0), primitives other than fills
 * (GP0(02h)) are drawn into the scaled VRAM alone above 1x, skipping the
 * 1x rasterisation pass and marking the 1x tiles they cover stale; any
 * later read of a stale 1x tile (a 4- or 8-bit texture or CLUT, GPUREAD /
 * jb_vram_read, a 24-bit display area, jb_set_scale, or turning exact_1x
 * back on) resolves those tiles by averaging each scale x scale block of
 * the scaled VRAM (matching across backends). At 1x it has no effect. It
 * is no part of the console's state: jb_set_scale and GP1(00h) leave it as
 * it is. Changing it flushes queued work and resolves any stale 1x tiles;
 * the same value as now does nothing. Fails only for jb NULL.
 *
 * jb_set_widescreen: on for any value but 0, the 16:9 display (see
 * jb_config.widescreen) at round(height x 16 / 9) pixels wide; off,
 * jb_config.width. It takes effect with the next frame: frames are drawn
 * at the new width from the next jb_begin_frame, and the display (its
 * size, and what GP1(00h) returns it to) takes the new width at that
 * frame's jb_end_frame, as it shows the buffer drawn at that width; until
 * then the frame already shown stays as it is, at its own width. Before
 * the context's first frame nothing is shown yet, and the display width
 * changes at once. A display mode the program set with GP1(08h) since the
 * last GP1(00h) takes precedence: the display keeps that mode's size and
 * pixel format, and the new width is only what GP1(00h) returns the
 * display to. JB_ERROR_UNSUPPORTED, with nothing changed, to turn it on
 * in a context made without jb_config.widescreen: its buffers have no
 * room for the wider display. Turning it off there does nothing.
 *
 * jb_set_geometry: how the friendly level's 3D drawing transforms
 * vertices: JB_GEOMETRY_GTE (the default) through the context's own GTE
 * arithmetic, exactly as console code would; JB_GEOMETRY_FLOAT in single
 * precision floating point, rounded to the same screen formats. Anything
 * else is JB_ERROR_INVALID_ARGUMENT. It does not affect the console level.
 *
 * jb_set_frame_alpha: what jb_frame's A bytes say (Output):
 * JB_FRAME_ALPHA_OPAQUE (the default, jb_config.frame_alpha) 255 for
 * every pixel; JB_FRAME_ALPHA_MASK each pixel's mask bit, so that a frame
 * can be laid over another picture with only what was drawn with the bit
 * covering it (Output says how to). Anything else is
 * JB_ERROR_INVALID_ARGUMENT, which leaves the mode unchanged and, like
 * any failing call, is latched as the sticky error (jb_check). It applies
 * from the next jb_frame, at any scale and on every backend alike,
 * changes no pixel in VRAM and nothing else jb_frame returns (the R, G
 * and B bytes are the same in each mode), and never allocates. It is no
 * part of the console's state: jb_set_scale and GP1(00h) leave it as it
 * is.
 *
 * jb_set_subdivision: whether the friendly level's mesh draws (jb_draw_mesh,
 * jb_draw_mesh_ex) cut a face that is large on the screen into smaller
 * pieces, as console games did to keep affine texturing from wobbling: 0
 * (the default, jb_config.subdivision) for none, or a threshold of 8 to
 * 1023, the length in 1x pixels on the screen above which a face's edges
 * are cut (within the limits Subdivided gives: a depth cap, and on the GTE
 * path a smallest span, can leave an edge longer). Anything else is JB_ERROR_INVALID_ARGUMENT, with the threshold
 * left as it was. A mesh draw takes it as it is when the draw is called,
 * unless its jb_mesh_draw.subdivision sets its own; 3D drawing ("What a
 * face becomes", Subdivided) says what it does. It applies at every scale
 * and on every backend, with every other option, and does not affect the
 * console level, 2D draws, billboards or 3D lines. It is no part of the
 * console's state: jb_set_scale and GP1(00h) leave it as it is.
 *
 * What each drawing switch changes, by scale, with exact 1x on (the
 * default). With it off above 1x, changes to the scaled picture can also
 * affect later reads of the 1x VRAM (jb_set_exact_1x above).
 *   option               at 1x                        above 1x
 *   precise vertices     nothing                      the scaled picture:
 *                                                     polygons and lines
 *                                                     off the 1x grid
 *   perspective-correct  the 1x VRAM (no longer the   the scaled picture
 *                        console's)                   only
 *   dithering            the 1x VRAM                  the 1x VRAM; the
 *   (jb_set_dither)                                   scaled picture's own
 *                                                     drawing is never
 *                                                     dithered, but the 1x
 *                                                     VRAM it samples (4-
 *                                                     and 8-bit texels,
 *                                                     palettes) may have
 *                                                     been drawn dithered
 *   CLUT cache           both, the same way           both
 *   widescreen           the display's width          the same
 *   subdivision          the 1x VRAM (mesh draws'     both, the same way
 *                        large faces drawn as pieces)
 * Rectangles keep their integer positions with every option.
 */
JB_API jb_result JB_CALL jb_set_scale(jb_context *jb, int scale);
JB_API jb_result JB_CALL jb_set_threads(jb_context *jb, int threads);
JB_API jb_result JB_CALL jb_set_precise_vertices(jb_context *jb, int on);
JB_API jb_result JB_CALL jb_set_perspective_correct(jb_context *jb, int on);
JB_API jb_result JB_CALL jb_set_clut_cache(jb_context *jb, int on);
JB_API jb_result JB_CALL jb_set_exact_1x(jb_context *jb, int on);
JB_API jb_result JB_CALL jb_set_widescreen(jb_context *jb, int on);
JB_API jb_result JB_CALL jb_set_geometry(jb_context *jb, int geometry);
JB_API jb_result JB_CALL jb_set_frame_alpha(jb_context *jb, int mode);
JB_API jb_result JB_CALL jb_set_subdivision(jb_context *jb, int threshold);

/* ------------------------------------------------------------------------ */
/* The GPU's ports */

/*
 * GP0: count command words, as a console program would write them to the
 * GP0 port, in order. The stream may be cut anywhere: a command that is
 * not complete at the end of one call continues with the next, so any
 * split of the same words gives the same result. Lengths follow the
 * command: polygons, rectangles, lines, fills (02h), copies (80h) have
 * fixed lengths; a polyline (48h-4Fh, 58h-5Fh) ends with a word w where
 * (w & 0xF000F000) == 0x50005000 in the place of its third or a later
 * vertex; a CPU-to-VRAM transfer (A0h) is followed by its pixels, two per
 * word (the first in the low half, the last word padded), and writes each
 * row as it arrives; a VRAM-to-CPU transfer (C0h) makes the rectangle
 * readable through jb_gpuread. Unknown commands take one word and do
 * nothing. GP1(01h) or GP1(00h) drops a partial command. GP0(01h) clears
 * the CLUT cache (see jb_vram_load) and does nothing else here.
 *
 * Primitives may be drawn later than the call (on worker threads); every
 * call that reads pixels waits for them, so this ordering is never seen.
 *
 * Not as on the console: GP0(E1h) bit 10, which allows or forbids drawing
 * into the displayed area, is kept and reported by jb_gpustat but changes
 * nothing. Drawing there is always allowed.
 *
 * Errors: JB_ERROR_INVALID_ARGUMENT for jb NULL, or words NULL with count
 * above 0 (count 0 does nothing). Nothing else fails: no allocation
 * happens here.
 */
JB_API jb_result JB_CALL jb_gp0(jb_context *jb, const uint32_t *words, size_t count);

/*
 * GP1: one display-control word (the command in bits 24-31, as on the
 * console; commands 40h-FFh are 00h-3Fh again):
 *   00h  reset: as 01h and 02h, display disabled, DMA direction 0,
 *        display area start (0, 0), the display ranges to the console's
 *        reset values, display mode 0, the drawing state of GP0(E1h-E6h)
 *        to 0; the display size goes back to jb_config's, not mode 0's.
 *        VRAM is kept.
 *   01h  reset the command buffer: drops a partial GP0 command, the rest
 *        of a CPU-to-VRAM transfer and any unread VRAM-to-CPU data, and
 *        clears the CLUT cache (see jb_vram_load)
 *   02h  acknowledge the interrupt: clears GPUSTAT bit 24, set by GP0(1Fh)
 *   03h  display enable: bit 0 clear shows the display, set blanks it
 *   04h  DMA direction, bits 0-1: kept for GPUSTAT; nothing transfers
 *   05h  display area start: x in bits 0-9, y in bits 10-18
 *   06h  horizontal display range: kept, but jb_frame always shows the
 *        whole display width
 *   07h  vertical display range: Y1 in bits 0-9 and Y2 in bits 10-19
 *        (reset value Y1 = 16, Y2 = 256, 240 lines). Once GP1(08h) has
 *        set the display mode, sets the displayed height to Y2 - Y1 lines
 *        (doubled when GP1(08h) bits 2 and 5 are both set, clamped to
 *        512; e.g. PAL's 256 or 512 lines when Y2 - Y1 = 256); before
 *        GP1(08h), the configured jb_config height stays in effect until
 *        GP1(08h) is sent. When Y2 <= Y1, falls back to 240 or 480.
 *   08h  display mode: the display width becomes the mode's, 256, 320,
 *        368, 512 or 640, and the display height follows GP1(07h) (240 at
 *        reset, or 480 with bits 2 and 5, vertical resolution and
 *        interlace, both set; 256 or 512 when GP1(07h) spans 256 lines);
 *        bit 4 shows the area as 24-bit pixels. Video mode, interlace and
 *        bit 7 only show in GPUSTAT.
 *   09h  bit 0 allows GP0(E1h) bit 11 to be written (psx-spx: "Set VRAM
 *        size (v2)"; ps1-tests calls it "allow texture disable"). Each
 *        GP0(E1h) sent through jb_gp0, and each textured polygon's page,
 *        writes the stored bit, which reads as GPUSTAT bit 15: while the
 *        gate is set it stores the word's bit 11; while it is clear it
 *        stores 0, whatever the word's bit 11. Clearing the gate keeps the
 *        stored bit until the next such write, and 00h does not change it
 *        (as on the console, ps1-tests' gp0-e1). Stored and reported only:
 *        the bit changes no drawing here. On a retail console it makes
 *        textures vanish (psx-spx: the VRAM chip select it selects is not
 *        wired), which no hardware dump shows, so it is not modelled.
 *        The helpers: a textured jb_prim_poly sends its page with bit 11
 *        clear, so it stores 0 with the gate set or clear, as that page
 *        sent through jb_gp0 would. The GP0(E1h) that jb_prim_rect and the
 *        blending jb_prim_* calls send is a helper-only update of the draw
 *        mode, not the raw command's semantics: its word has bit 11 clear,
 *        and the stored bit is put back after it, so GPUSTAT bit 15 stays
 *        as it was with the gate set or clear ("the draw mode as it is").
 *        The same word through jb_gp0 would store 0. jb_set_dither sends
 *        no GP0(E1h) and leaves the bit too.
 *   10h-1Fh  latch an internal register into GPUREAD, by bits 0-3: 2 the
 *        texture window (GP0(E2h) as sent, 20 bits), 3 and 4 the drawing
 *        area corners (E3h, E4h, 20 bits), 5 the drawing offset (E5h, 22
 *        bits), 7 the GPU version (2), 8 zero; the others leave GPUREAD as
 *        it was.
 * Everything else is ignored, as the console ignores it.
 *
 * jb_frame's pixels stay valid across every command except 00h.
 * Errors: JB_ERROR_INVALID_ARGUMENT for jb NULL.
 */
JB_API jb_result JB_CALL jb_gp1(jb_context *jb, uint32_t word);

/*
 * GPUREAD. After a GP0(C0h) command, each call returns the next word of
 * its rectangle: two 16-bit VRAM pixels, the first in the low half, rows
 * in order; the last word of an odd count has 0 in its high half. The
 * pixels are those of the 1x VRAM (the console's at any scale, or averaged
 * from the scaled plane where jb_set_exact_1x(jb, 0) was active) when the
 * C0h command completed, with the console's sizes (0 means 1024 wide or
 * 512 high) and wrapping at the VRAM edges. A new C0h replaces unread
 * data. Otherwise it returns the last value latched: the last word read
 * or GP1(10h)'s answer, and 0 at first. GP0 commands sent while data
 * remains are carried out, and change only later reads. 0 for jb NULL.
 */
JB_API uint32_t JB_CALL jb_gpuread(jb_context *jb);

/*
 * GPUSTAT, from the drawing and display state as psx-spx lays it out:
 * bits 0-10 the draw mode (GP0(E1h), and a textured polygon's page),
 * 11-12 the mask settings (E6h), 14 and 16-22 the display mode (GP1(08h)),
 * 23 display disabled (GP1(03h)), 24 the interrupt flag (GP0(1Fh), cleared
 * by GP1(02h)), 29-30 the DMA direction (GP1(04h)). There is no timing:
 * the GPU is always ready for commands and DMA (bits 26 and 28 set), bit
 * 27 is set while VRAM-to-CPU data remains, bit 25 follows bits 29-30, and
 * the interlace bits read 13 set and 31 clear. Bit 15 is GP0(E1h) bit 11
 * as stored under GP1(09h) (see jb_gp1). After a reset it reads 0x14802000
 * (bit 15 clear, since the reset writes GP0(E1h) with 0). 0 for jb NULL.
 */
JB_API uint32_t JB_CALL jb_gpustat(const jb_context *jb);

/* ------------------------------------------------------------------------ */
/*
 * VRAM
 *
 * VRAM transfers as calls, each doing exactly what its GP0 command does. A
 * rectangle is given by its top-left corner, x 0..1023 and y 0..511, and
 * its size; one that runs past the right or bottom edge of VRAM wraps
 * round to the left or top, as on the console. Pixels are VRAM's 16-bit
 * ones: red in bits 0-4, green 5-9, blue 10-14, the mask bit 15.
 *
 * The range rule, for these calls and for every console-level drawing call
 * below (Drawing, The ordering table; the friendly level clips instead): each
 * argument must lie in the range given for it, which is what its field in
 * the command's words can carry, and anything else is
 * JB_ERROR_INVALID_ARGUMENT with nothing drawn or changed. (The console
 * keeps the low bits of each field instead; jb_gp0 does too.) A field the
 * command does not use is ignored and not checked.
 *
 * These calls and the drawing calls are each a whole command of their
 * own, not part of jb_gp0's word stream: a command jb_gp0 has received
 * only part of stays pending and continues with the next jb_gp0 words.
 * None of them allocates.
 */

/*
 * GP0(A0h), CPU to VRAM: w x h pixels (w 1..1024, h 1..512), rows top to
 * bottom with no padding, into the rectangle at (x, y), with the mask
 * settings of GP0(E6h) (jb_set_mask): with check on, a pixel whose mask
 * bit is set in VRAM is left as it is; with set on, every pixel written
 * gets the mask bit. Above 1x each pixel also becomes a scale x scale
 * block of the scaled picture.
 *
 * Palettes and the CLUT cache. The GPU keeps the last palette (CLUT) a 4-
 * or 8-bit primitive drew with, and reads a CLUT from VRAM again only when
 * a primitive names a different one, an 8-bit primitive follows a 4-bit
 * one with the same CLUT, or after GP0(01h), GP1(01h) or GP1(00h)
 * (psx-spx, and ps1-tests' clut-cache dump; jitterbug's model of it is
 * that a 4-bit primitive loads only 16 entries: docs/conformance.md,
 * "Assumptions beyond the evidence").
 * Nothing that writes VRAM clears it here: not this call, a fill, a copy,
 * nor a primitive drawn over the CLUT (the console's dump shows it for a
 * fill, and for a sprite drawn over its own CLUT while it draws; for
 * transfers, copies and the primitives after one drawn over the CLUT it
 * is jitterbug's assumption). So a program that rewrites a palette in
 * place (say, to animate it every frame) with a fill and draws with that
 * CLUT alone goes on drawing with the old colours, as the console's dump
 * shows. To have the new ones, send GP0(01h), "clear cache", after
 * rewriting it:
 *     uint32_t clear = 0x01000000;  jb_gp0(jb, &clear, 1);
 * or draw with another CLUT in between. The primitives keep the palette
 * in force when they were sent, at any scale and thread count.
 * Errors: jb or pixels NULL, an argument out of range.
 */
JB_API jb_result JB_CALL jb_vram_load(jb_context *jb, int x, int y, int w, int h,
                                      const uint16_t *pixels);

/*
 * GP0(C0h) and its GPUREAD words in one call: the w x h pixels (w 1..1024,
 * h 1..512) of the rectangle at (x, y) into pixels, rows top to bottom
 * with no padding, once everything sent before is drawn. They are the 1x
 * VRAM's, including pixels averaged from the scaled picture where
 * jb_set_exact_1x(jb, 0) was active. What jb_gpuread returns, and GPUSTAT,
 * are not affected.
 * Errors: jb or pixels NULL, an argument out of range.
 */
JB_API jb_result JB_CALL jb_vram_read(jb_context *jb, int x, int y, int w, int h,
                                      uint16_t *pixels);

/*
 * GP0(02h), fill: the rectangle at (x, y) in color (JB_RGB, 0..0xFFFFFF;
 * each channel keeps its top 5 bits) with the mask bit 0, ignoring the
 * drawing area, the drawing offset and the mask settings. As on the
 * console x is rounded down and w up to a multiple of 16, and w 0..1023
 * and h 0..511 are the command's fields: 0 fills nothing, and one fill
 * covers at most 1024 x 511.
 * Errors: jb NULL, an argument out of range.
 */
JB_API jb_result JB_CALL jb_vram_fill(jb_context *jb, int x, int y, int w, int h, uint32_t color);

/*
 * GP0(80h), VRAM to VRAM: the w x h rectangle (w 1..1024, h 1..512) at
 * (src_x, src_y) to (dst_x, dst_y), with the mask settings as for
 * jb_vram_load. Rows are copied top to bottom, each read whole before it
 * is written. Above 1x the scaled picture is copied too, with its detail.
 * Errors: jb NULL, an argument out of range.
 */
JB_API jb_result JB_CALL jb_vram_copy(jb_context *jb, int src_x, int src_y, int dst_x, int dst_y,
                                      int w, int h);

/* ------------------------------------------------------------------------ */
/*
 * Drawing
 *
 * The console's primitives as calls. Each builds the GP0 words described
 * with it and has them carried out as jb_gp0 carries them out, so it draws
 * exactly the pixels those words draw; the range rule and the stream rule
 * of VRAM above apply. The console's model holds throughout:
 *   - Positions are in 1x pixels, x and y -1024..1023 each. The drawing
 *     offset (jb_set_draw_offset) is added to them, and pixels outside the
 *     drawing area (jb_set_draw_area) are not drawn. After a reset the
 *     area is the one pixel (0, 0), so set it before drawing.
 *   - A polygon or line with two vertices more than 1023 pixels apart in x
 *     or 511 in y is not drawn.
 *   - Colours are JB_RGB values, 0..0xFFFFFF. A textured primitive
 *     multiplies each texel by its colour / 128 (so 128 leaves it as it
 *     is), unless raw: then its colours are not used and not checked.
 *   - The blend mode (JB_BLEND_*) is the console's semi-transparency: B
 *     the pixel in VRAM, F the primitive's. A textured primitive blends only
 *     its texels with bit 15 set, and never draws texel 0x0000.
 *   - Dithering follows the draw mode (jb_set_dither). It applies to
 *     Gouraud untextured polygons (even with equal colours), to modulated
 *     textured polygons, flat or Gouraud, and to every line, flat ones
 *     too; never to flat untextured polygons, raw textured polygons or
 *     rectangles. The scaled picture above 1x is not dithered.
 *   - Colours and texture coordinates are interpolated as the console's
 *     GPU interpolates them (fitted to its VRAM dumps): over a triangle,
 *     or along a line, from the first vertex, with steps of 12 fractional
 *     bits and half a unit added, so a texture coordinate is rounded to
 *     the nearest texel rather than truncated.
 */

/* A colour for primitives and fills: r, g, b 0..255 each, as 0x00BBGGRR,
   the layout of the GP0 colour field and of the GTE's colour registers. */
#define JB_RGB(r, g, b) ((uint32_t)(r) | (uint32_t)(g) << 8 | (uint32_t)(b) << 16)

/* Blend modes: the console's semi-transparency modes 0 to 3, plus none. */
enum {
    JB_BLEND_NONE = 0,   /* opaque */
    JB_BLEND_HALF = 1,   /* B / 2 + F / 2 (mode 0) */
    JB_BLEND_ADD = 2,    /* B + F (mode 1) */
    JB_BLEND_SUB = 3,    /* B - F (mode 2) */
    JB_BLEND_QUARTER = 4 /* B + F / 4 (mode 3) */
};

/* Texture colour depths: bits per texel. */
enum { JB_TEX_4BIT = 4, JB_TEX_8BIT = 8, JB_TEX_15BIT = 15 };

/*
 * A texture, named the console's way: the texture page its texels are in
 * and, for 4- and 8-bit texels, the colour lookup table (CLUT) that turns
 * them into 16-bit pixels: 16 or 256 VRAM pixels in a row (read through
 * the CLUT cache: see jb_vram_load). A page is 256 x
 * 256 texels from (page_x, page_y), 64, 128 or 256 VRAM pixels wide at 4,
 * 8 or 15 bits. A primitive's u and v (0..255 each) are texel coordinates
 * in the page, as the texture window (jb_set_texture_window) changes them.
 *
 * The fields after clut_y belong to the friendly level: jb_texture_create
 * fills them in (see Textures), and the console-level calls (jb_prim_* and
 * the rest above) ignore them and do not check them, so a struct made by
 * hand may leave them 0. id and owner say which texture of which context
 * it is (jb_texture_destroy). (Name the fields, {.page_x = 64, .depth =
 * JB_TEX_8BIT}: an initialiser that lists only the first five leaves the
 * rest 0 too, but compilers warn about it with -Wextra.)
 */
typedef struct jb_texture {
    int page_x; /* a multiple of 64, 0..960 */
    int page_y; /* 0 or 256 */
    int depth;  /* JB_TEX_4BIT, JB_TEX_8BIT or JB_TEX_15BIT */
    int clut_x; /* a multiple of 16, 0..1008; not used or checked at 15 bits */
    int clut_y; /* 0..511; likewise */
    int u, v;          /* the texture's top-left texel in its page, 0..255 each */
    int width, height; /* its size in texels, 1..256 each */
    int repeat;        /* not 0: it repeats (jb_texture_desc.repeat) */
    uint32_t id;       /* jb_texture_create's; 0 in a struct made by hand */
    const jb_context *owner; /* the context that made it; NULL by hand */
} jb_texture;

/* A vertex of a polygon or line. */
typedef struct jb_vertex {
    int x, y;       /* -1024..1023 each, before the drawing offset */
    uint32_t color; /* JB_RGB; each primitive says which vertices' it uses */
    int u, v;       /* texel coordinates, 0..255 each, when textured */
} jb_vertex;

/*
 * A polygon, GP0(20h-3Fh): a triangle (vertices 3) or a quad (4), drawn as
 * the triangles v[0] v[1] v[2] and v[1] v[2] v[3], so a quad's vertices go
 * in a Z (top left, top right, bottom left, bottom right). Flat (gouraud
 * 0) draws all of it in v[0]'s colour; Gouraud shades between its
 * vertices' colours. Textured when texture is not NULL.
 *
 * Words: the command, 20h + 10h Gouraud + 08h quad + 04h textured + 02h
 * blended + 01h raw, with v[0]'s colour; then each vertex's colour (from
 * the second, Gouraud only), position, and when textured its u and v with
 * in the high half the CLUT (the first vertex) or the texture page, blend
 * mode and depth (the second). As on the console, a textured polygon makes
 * its page and depth the draw mode's, and its blend mode when it blends
 * (one that does not keeps the draw mode's). An untextured polygon that
 * blends takes the mode from the draw mode, so it first sends GP0(E1h):
 * the draw mode as it is, with that blend mode (and GPUSTAT bit 15 kept:
 * jb_gp1, 09h).
 *
 * Errors: jb or poly NULL, an argument out of range (vertices, blend, the
 * texture, and each used position, colour and texel coordinate).
 */
typedef struct jb_poly {
    int vertices;              /* 3 or 4 */
    int gouraud;               /* 0 flat, else Gouraud */
    int blend;                 /* JB_BLEND_* */
    const jb_texture *texture; /* NULL for none */
    int raw;                   /* textured: texels not multiplied by the colour */
    jb_vertex v[4];
} jb_poly;

JB_API jb_result JB_CALL jb_prim_poly(jb_context *jb, const jb_poly *poly);

/*
 * A line from v[0] to v[1], GP0(40h-5Fh, without 08h): flat in v[0]'s
 * colour, or Gouraud; u and v are not used. Words: the command, 40h + 10h
 * Gouraud + 02h blended, with v[0]'s colour; v[0]'s position; v[1]'s
 * colour (Gouraud); v[1]'s position. One that blends first sends GP0(E1h)
 * with its mode, as an untextured polygon does.
 * Errors: jb or line NULL, an argument out of range.
 */
typedef struct jb_line {
    int gouraud; /* 0 flat, else Gouraud */
    int blend;   /* JB_BLEND_* */
    jb_vertex v[2];
} jb_line;

JB_API jb_result JB_CALL jb_prim_line(jb_context *jb, const jb_line *line);

/*
 * A polyline through count vertices (2 or more), GP0(48h-5Fh, with 08h):
 * sent as the line command from each vertex to the next, as jb_line
 * describes, which draws exactly what the polyline command and its
 * terminator draw (jb_gp0 also draws a polyline that way).
 * Errors: jb, line or line->v NULL, an argument out of range.
 */
typedef struct jb_polyline {
    int gouraud;        /* 0 flat (v[0]'s colour), else Gouraud */
    int blend;          /* JB_BLEND_* */
    size_t count;       /* vertices in v */
    const jb_vertex *v;
} jb_polyline;

JB_API jb_result JB_CALL jb_prim_polyline(jb_context *jb, const jb_polyline *line);

/*
 * A rectangle or sprite, GP0(60h-7Fh): w x h pixels from (x, y) at its top
 * left, in one colour, and textured from texel (u, v) at its top left, one
 * texel a pixel, mirrored by flip_x and flip_y. Mirrored in x, as on the
 * console, the top-left pixel takes texel u + 1 and each next pixel the one
 * before (with u 0, texels 1, 0, 255, ...); mirrored in y it starts at v.
 * It is drawn in whole 1x pixels: precise_vertices does not move it.
 *
 * Words: the command, 60h + 04h textured + 02h blended + 01h raw, plus
 * the size: 08h for 1 x 1, 10h for 8 x 8, 18h for 16 x 16 (used whenever
 * w and h are one of those; the pixels are the same as with a size word),
 * and otherwise 00h; with color; then the position; when textured u and v
 * with the CLUT in the high half; and the size word for 00h.
 *
 * A rectangle takes its texture page and depth, its blend mode and the
 * flips from the draw mode. So a textured one first sends GP0(E1h): the
 * draw mode as it is with the texture's page and depth, its blend mode
 * when it blends, and flip_x and flip_y (GPUSTAT bit 15 kept: jb_gp1,
 * 09h); an untextured one that blends
 * sends GP0(E1h) with its mode, as an untextured polygon does.
 *
 * Errors: jb or rect NULL, an argument out of range.
 */
typedef struct jb_rect {
    int x, y;                  /* -1024..1023 each, before the drawing offset */
    int w, h;                  /* 0..1023 and 0..511; 0 draws nothing */
    uint32_t color;            /* JB_RGB */
    int blend;                 /* JB_BLEND_* */
    const jb_texture *texture; /* NULL for none */
    int raw;                   /* textured: texels not multiplied by the colour */
    int u, v;                  /* textured: the top-left texel, 0..255 each */
    int flip_x, flip_y;        /* textured: mirrored, any value but 0 */
} jb_rect;

JB_API jb_result JB_CALL jb_prim_rect(jb_context *jb, const jb_rect *rect);

/*
 * The drawing state the console keeps, GP0(E1h-E6h). After jb_create and
 * GP1(00h) all of it is 0. jb_gpustat reports the draw mode and mask
 * settings, and GP1(10h) latches the area, offset and texture window.
 *
 * jb_set_draw_area: GP0(E3h) and GP0(E4h). Primitives draw only inside
 *   the rectangle from (left, top) to (right, bottom), both corners
 *   included: left and right 0..1023, top and bottom 0..511. With right
 *   less than left, or bottom than top, they draw nothing. Fills and
 *   transfers ignore it.
 * jb_set_draw_offset: GP0(E5h). x and y, -1024..1023 each, are added to
 *   every primitive's positions (not to fills or transfers).
 * jb_set_texture_window: GP0(E2h). mask_x, mask_y, offset_x and offset_y,
 *   0..31 each, in units of 8 texels: a texel coordinate u becomes
 *   (u & ~(mask_x * 8)) | ((offset_x & mask_x) * 8), and v likewise, so a
 *   texture repeats inside a window. All 0 is no window.
 * jb_set_mask: GP0(E6h). With set, every pixel drawn (by primitives,
 *   jb_vram_load and jb_vram_copy) gets the mask bit; with check, pixels
 *   whose mask bit is set are not drawn over. Any value but 0 is on.
 * jb_set_dither: dithering, GP0(E1h)'s bit 9 as the state keeps it (and
 *   GPUSTAT bit 9 reports it), on for any value but 0. Only that bit
 *   changes: no GP0(E1h) is sent, so the rest of the draw mode, the flips
 *   and GPUSTAT bit 15 (GP1(09h)) stay as they are.
 *
 * Errors: jb NULL, an argument out of range.
 */
JB_API jb_result JB_CALL jb_set_draw_area(jb_context *jb, int left, int top, int right,
                                          int bottom);
JB_API jb_result JB_CALL jb_set_draw_offset(jb_context *jb, int x, int y);
JB_API jb_result JB_CALL jb_set_texture_window(jb_context *jb, int mask_x, int mask_y,
                                               int offset_x, int offset_y);
JB_API jb_result JB_CALL jb_set_mask(jb_context *jb, int set, int check);
JB_API jb_result JB_CALL jb_set_dither(jb_context *jb, int on);

/* ------------------------------------------------------------------------ */
/*
 * The ordering table
 *
 * Primitives kept in buckets to be drawn later in one call, as console
 * programs sort a frame's primitives by depth. A table has buckets
 * numbered 0 to buckets - 1 and room for max_records records, all
 * allocated when it is made, so adding never allocates. jb_ot_draw draws
 * bucket buckets - 1 first and 0 last, so with the depth as the bucket the
 * farthest come first. Within a bucket records are drawn in the order
 * they were added: first in, first out. (The console's addPrim links each
 * primitive in front of its bucket, so its order is the reverse; this
 * table keeps the order of the calls on purpose.)
 *
 * Each add copies its struct, and the texture it points to, so neither
 * need outlive the call. It checks the struct as the jb_prim_* call of
 * that kind does (the same range rule and errors, with the add's name in
 * the detail), and a record that is added draws, at jb_ot_draw, exactly
 * the pixels that jb_prim_* call would draw if it were made then: with the
 * drawing state, the options and the precise-vertex matching as they are
 * at the draw. A polyline is kept as a record for each segment (count - 1
 * records), and draws what jb_prim_polyline draws.
 *
 * A table belongs to the context it was made with: it is drawn only on
 * that one, and must be destroyed before it: jb_destroy does not free it.
 * Calls on it count as calls on the context (Threads, at the top).
 *
 * jb_ot_create: a table, or NULL with *result (when result is not NULL)
 *   saying why: JB_ERROR_INVALID_ARGUMENT for jb NULL, buckets outside
 *   1..1048576 or max_records outside 1..16777216;
 *   JB_ERROR_OUT_OF_MEMORY. JB_OK with the table.
 * jb_ot_destroy: frees it; NULL is ignored.
 * jb_ot_clear: empties every bucket. Errors: ot NULL.
 * jb_ot_add_poly, jb_ot_add_line, jb_ot_add_polyline, jb_ot_add_rect: adds
 *   the primitive at the end of bucket (0..buckets - 1). Errors (nothing
 *   added): JB_ERROR_INVALID_ARGUMENT for ot or the struct NULL, the
 *   struct out of range, bucket out of range; JB_ERROR_OUT_OF_MEMORY when
 *   the table has no room (for a polyline, for all its segments).
 * jb_ot_draw: draws every record into jb, as above; the table is kept.
 *   Errors: jb or ot NULL, or ot made with another context.
 */
typedef struct jb_ot jb_ot;

JB_API jb_ot *JB_CALL jb_ot_create(jb_context *jb, int buckets, int max_records,
                                   jb_result *result);
JB_API void JB_CALL jb_ot_destroy(jb_ot *ot);
JB_API jb_result JB_CALL jb_ot_clear(jb_ot *ot);
JB_API jb_result JB_CALL jb_ot_add_poly(jb_ot *ot, int bucket, const jb_poly *poly);
JB_API jb_result JB_CALL jb_ot_add_line(jb_ot *ot, int bucket, const jb_line *line);
JB_API jb_result JB_CALL jb_ot_add_polyline(jb_ot *ot, int bucket, const jb_polyline *line);
JB_API jb_result JB_CALL jb_ot_add_rect(jb_ot *ot, int bucket, const jb_rect *rect);
JB_API jb_result JB_CALL jb_ot_draw(jb_context *jb, const jb_ot *ot);

/* ------------------------------------------------------------------------ */
/*
 * Geometry
 *
 * The GTE, the console's geometry coprocessor (COP2): one per context, and
 * independent of every other context's. It transforms, projects and
 * lights vertices in fixed point with the console's precision (psx-spx,
 * "Geometry Transformation Engine (GTE)"). A program writes inputs into
 * its registers, runs commands and reads the results, as console code
 * does with mtc2/ctc2, cop2 and mfc2/cfc2, and puts the results (SXY, RGB)
 * into primitives itself. jb_create clears every register; GP1(00h) does
 * not touch the GTE. Nothing here allocates.
 *
 * Registers are numbered as psx-spx numbers them: the data registers 0-31
 * (cop2r0-31) and the control registers 32-63 (cop2r32-63). What they keep
 * of what is written:
 *   - VZ0-2, IR0-3 and the 16-bit control registers RT33, L33, LB3, H,
 *     DQA, ZSF3 and ZSF4 keep 16 bits and read back sign-extended (H too,
 *     although the projection uses it unsigned).
 *   - OTZ and SZ0-3 keep 16 bits and read back zero-extended.
 *   - Writing SXYP pushes the screen XY FIFO (SXY0 takes SXY1, SXY1 takes
 *     SXY2, SXY2 the value); reading it reads SXY2.
 *   - Writing IRGB sets IR1-3 from a 5:5:5 colour; reading IRGB or ORGB
 *     gives IR1-3 as one (each IR >> 7, saturated to 0..31).
 *   - Writing LZCS sets LZCR to the count of its leading bits equal to bit
 *     31. ORGB and LZCR ignore writes.
 *   - FLAG keeps bits 12-30 of what is written, and bit 31 is the OR of
 *     bits 13-18 and 23-30.
 *   - The others keep all 32 bits. Vectors and matrices hold two signed
 *     16-bit values a register, the first in the low half (JB_GTE_PAIR).
 */
enum {
    /* Data registers. */
    JB_GTE_VXY0 = 0, JB_GTE_VZ0 = 1, JB_GTE_VXY1 = 2, JB_GTE_VZ1 = 3,
    JB_GTE_VXY2 = 4, JB_GTE_VZ2 = 5,
    JB_GTE_RGBC = 6, JB_GTE_OTZ = 7,
    JB_GTE_IR0 = 8, JB_GTE_IR1 = 9, JB_GTE_IR2 = 10, JB_GTE_IR3 = 11,
    JB_GTE_SXY0 = 12, JB_GTE_SXY1 = 13, JB_GTE_SXY2 = 14, JB_GTE_SXYP = 15,
    JB_GTE_SZ0 = 16, JB_GTE_SZ1 = 17, JB_GTE_SZ2 = 18, JB_GTE_SZ3 = 19,
    JB_GTE_RGB0 = 20, JB_GTE_RGB1 = 21, JB_GTE_RGB2 = 22, JB_GTE_RES1 = 23,
    JB_GTE_MAC0 = 24, JB_GTE_MAC1 = 25, JB_GTE_MAC2 = 26, JB_GTE_MAC3 = 27,
    JB_GTE_IRGB = 28, JB_GTE_ORGB = 29, JB_GTE_LZCS = 30, JB_GTE_LZCR = 31,
    /* Control registers. */
    JB_GTE_RT11RT12 = 32, JB_GTE_RT13RT21 = 33, JB_GTE_RT22RT23 = 34,
    JB_GTE_RT31RT32 = 35, JB_GTE_RT33 = 36,
    JB_GTE_TRX = 37, JB_GTE_TRY = 38, JB_GTE_TRZ = 39,
    JB_GTE_L11L12 = 40, JB_GTE_L13L21 = 41, JB_GTE_L22L23 = 42,
    JB_GTE_L31L32 = 43, JB_GTE_L33 = 44,
    JB_GTE_RBK = 45, JB_GTE_GBK = 46, JB_GTE_BBK = 47,
    JB_GTE_LR1LR2 = 48, JB_GTE_LR3LG1 = 49, JB_GTE_LG2LG3 = 50,
    JB_GTE_LB1LB2 = 51, JB_GTE_LB3 = 52,
    JB_GTE_RFC = 53, JB_GTE_GFC = 54, JB_GTE_BFC = 55,
    JB_GTE_OFX = 56, JB_GTE_OFY = 57, JB_GTE_H = 58, JB_GTE_DQA = 59,
    JB_GTE_DQB = 60, JB_GTE_ZSF3 = 61, JB_GTE_ZSF4 = 62,
    JB_GTE_FLAG = 63
};

/* Two signed 16-bit values as one register, lo in the low half: a
   vector's X and Y, or two matrix elements. */
#define JB_GTE_PAIR(lo, hi) (((uint32_t)(lo) & 0xffffu) | ((uint32_t)(hi) & 0xffffu) << 16)
/* The signed X (low half) and Y (high half) of an SXY value. */
#define JB_GTE_SX(sxy) ((int)(((uint32_t)(sxy) & 0xffffu) ^ 0x8000u) - 0x8000)
#define JB_GTE_SY(sxy) ((int)((((uint32_t)(sxy) >> 16) & 0xffffu) ^ 0x8000u) - 0x8000)

/*
 * Commands: the 25-bit immediate of the cop2 instruction, laid out as
 * psx-spx gives it. Bits 0-5 choose the command; sf (bit 19) shifts
 * results right by 12 bits (fractions in IR); lm (bit 10) saturates IR1-3
 * to 0..0x7FFF rather than -0x8000..0x7FFF; MVMVA also takes its matrix,
 * vector and translation from bits 13-18. Bits 20-24 and 6-9, 11-12 are
 * ignored, as by the console. The constants are psx-spx's words, so sf
 * and lm are set as it lists them: sf in all but NCLIP, OP, MVMVA, SQR,
 * GPF and GPL; lm in NCS, NCT, NCCS, NCCT, NCDS, NCDT, CC, CDP and SQR.
 * OR bits in, or clear them, to change them:
 *   JB_GTE_RTPS & ~JB_GTE_SF
 *   JB_GTE_MVMVA | JB_GTE_SF | JB_GTE_MX_LLM | JB_GTE_V_V0 | JB_GTE_CV_NONE
 */
#define JB_GTE_RTPS 0x0180001u  /* perspective transformation, V0 */
#define JB_GTE_RTPT 0x0280030u  /* perspective transformation, V0, V1, V2 */
#define JB_GTE_NCLIP 0x1400006u /* normal clipping: MAC0 = SXY winding */
#define JB_GTE_OP 0x170000Cu    /* outer product of IR and RT's diagonal */
#define JB_GTE_DPCS 0x0780010u  /* depth cueing, RGBC */
#define JB_GTE_INTPL 0x0980011u /* interpolation of IR and the far colour */
#define JB_GTE_MVMVA 0x0400012u /* matrix x vector + vector */
#define JB_GTE_NCDS 0x0E80413u  /* normal colour depth cue, V0 */
#define JB_GTE_CDP 0x1280414u   /* colour depth cue */
#define JB_GTE_NCDT 0x0F80416u  /* normal colour depth cue, V0, V1, V2 */
#define JB_GTE_NCCS 0x108041Bu  /* normal colour colour, V0 */
#define JB_GTE_CC 0x138041Cu    /* colour colour */
#define JB_GTE_NCS 0x0C8041Eu   /* normal colour, V0 */
#define JB_GTE_NCT 0x0D80420u   /* normal colour, V0, V1, V2 */
#define JB_GTE_SQR 0x0A00428u   /* square of IR */
#define JB_GTE_DCPL 0x0680029u  /* depth cue colour light */
#define JB_GTE_DPCT 0x0F8002Au  /* depth cueing, RGB0 three times */
#define JB_GTE_AVSZ3 0x158002Du /* OTZ = ZSF3 x (SZ1 + SZ2 + SZ3) */
#define JB_GTE_AVSZ4 0x168002Eu /* OTZ = ZSF4 x (SZ0 + SZ1 + SZ2 + SZ3) */
#define JB_GTE_GPF 0x190003Du   /* general purpose interpolation */
#define JB_GTE_GPL 0x1A0003Eu   /* general purpose interpolation with base */
#define JB_GTE_NCCT 0x118043Fu  /* normal colour colour, V0, V1, V2 */

/* Command fields. */
#define JB_GTE_SF (1u << 19)
#define JB_GTE_LM (1u << 10)
#define JB_GTE_MX_RT (0u << 17)  /* MVMVA matrix: rotation */
#define JB_GTE_MX_LLM (1u << 17) /* light */
#define JB_GTE_MX_LCM (2u << 17) /* light colour */
#define JB_GTE_V_V0 (0u << 15)   /* MVMVA vector: V0, V1, V2, or IR1-3 */
#define JB_GTE_V_V1 (1u << 15)
#define JB_GTE_V_V2 (2u << 15)
#define JB_GTE_V_IR (3u << 15)
#define JB_GTE_CV_TR (0u << 13)   /* MVMVA translation: TR, BK, FC, none */
#define JB_GTE_CV_BK (1u << 13)
#define JB_GTE_CV_FC (2u << 13)   /* the console's bugged FC form */
#define JB_GTE_CV_NONE (3u << 13)

/* FLAG bits, set by the command that overflowed or saturated. */
#define JB_GTE_FLAG_ERROR (1u << 31)   /* any of bits 13-18 and 23-30 */
#define JB_GTE_FLAG_MAC1_POS (1u << 30) /* MAC1-3 overflowed 44 bits */
#define JB_GTE_FLAG_MAC2_POS (1u << 29)
#define JB_GTE_FLAG_MAC3_POS (1u << 28)
#define JB_GTE_FLAG_MAC1_NEG (1u << 27)
#define JB_GTE_FLAG_MAC2_NEG (1u << 26)
#define JB_GTE_FLAG_MAC3_NEG (1u << 25)
#define JB_GTE_FLAG_IR1 (1u << 24)      /* IR1-3 saturated */
#define JB_GTE_FLAG_IR2 (1u << 23)
#define JB_GTE_FLAG_IR3 (1u << 22)
#define JB_GTE_FLAG_COLOR_R (1u << 21)  /* a colour FIFO channel saturated */
#define JB_GTE_FLAG_COLOR_G (1u << 20)
#define JB_GTE_FLAG_COLOR_B (1u << 19)
#define JB_GTE_FLAG_SZ_OTZ (1u << 18)   /* SZ3 or OTZ saturated */
#define JB_GTE_FLAG_DIVIDE (1u << 17)   /* the projection's divide overflowed */
#define JB_GTE_FLAG_MAC0_POS (1u << 16) /* MAC0 overflowed 32 bits */
#define JB_GTE_FLAG_MAC0_NEG (1u << 15)
#define JB_GTE_FLAG_SX2 (1u << 14)      /* SX2 or SY2 saturated to -0x400..0x3FF */
#define JB_GTE_FLAG_SY2 (1u << 13)
#define JB_GTE_FLAG_IR0 (1u << 12)      /* IR0 saturated */

/*
 * jb_gte_write: writes value into register reg (0..63), keeping what that
 * register keeps (above). Errors: jb NULL, reg out of range.
 *
 * jb_gte_read: register reg (0..63) as mfc2 or cfc2 reads it. 0 for jb
 * NULL or reg out of range (which is also recorded for jb_error_string).
 */
JB_API jb_result JB_CALL jb_gte_write(jb_context *jb, int reg, uint32_t value);
JB_API uint32_t JB_CALL jb_gte_read(jb_context *jb, int reg);

/*
 * Runs the command (JB_GTE_*, 0..0x1FFFFFF) as the console's GTE does:
 * FLAG is cleared first and then holds what the command overflowed or
 * saturated; read it as register JB_GTE_FLAG. With precise_vertices,
 * perspective_correct or depth export (jb_set_depth_export) on, RTPS and
 * RTPT also remember each vertex they project (jb_config), which changes
 * no register.
 * Errors: jb NULL; JB_ERROR_INVALID_ARGUMENT for a value above 25 bits
 * (pass the immediate, not the whole cop2 instruction);
 * JB_ERROR_UNSUPPORTED, with nothing changed, for a command number (bits
 * 0-5) the console has no documented command for.
 */
JB_API jb_result JB_CALL jb_gte_command(jb_context *jb, uint32_t command);

/*
 * Forgets the projections the GTE has remembered for precise_vertices,
 * perspective_correct and depth export. Call it once a frame, before that
 * frame's RTPS and RTPT: a primitive is matched with projections made
 * since the last call, by its vertices' positions, so last frame's could
 * otherwise move this frame's vertices that land on the same pixels.
 * Projections are remembered only while one of the three options is on;
 * turning all off stops that without forgetting what is there, and this
 * call forgets it whether or not an option is on. The memory is a fixed
 * size, and a busy frame can lose older projections before it is full. A
 * vertex with no remembered projection at its position is drawn the normal
 * way, as with the options off. jb_begin_frame calls it (The frame); a
 * program that draws at the console level without frames calls it itself,
 * as the display commands do not mark a frame.
 * Errors: jb NULL.
 */
JB_API jb_result JB_CALL jb_gte_begin_frame(jb_context *jb);

/*
 * GTE helpers
 *
 * Calls that do the register packing, the loops and the FIFO reads that
 * console code writes by hand. Each one is exactly the sequence of
 * jb_gte_write, jb_gte_command and jb_gte_read calls given with it, on the
 * context's GTE: the registers end as that sequence leaves them, so these
 * mix freely with a program's own register work, and with
 * precise_vertices, perspective_correct or depth export on
 * jb_gte_project's projections are remembered as jb_gte_command's are. A
 * failing call writes nothing. None of them allocates.
 *
 * Fixed point: a matrix element, a unit vector's component and a light
 * level are 4.12, so JB_GTE_ONE (4096) is 1.0.
 */
#define JB_GTE_ONE 4096

/* A 3 x 3 matrix, m[row][column], 4.12. A struct rather than an array, so
   that a const one can be passed from non-const data in C. */
typedef struct jb_gte_matrix {
    int16_t m[3][3];
} jb_gte_matrix;

/* A vector as V0-V2 hold one: a model-space vertex, or a normal (4.12). */
typedef struct jb_gte_vec {
    int16_t x, y, z;
} jb_gte_vec;

/* Matrix and vector registers, for jb_gte_set_matrix and jb_gte_set_vector. */
enum {
    JB_GTE_ROTATION = 0x01,    /* RT11-RT33, control registers 32-36 */
    JB_GTE_LIGHT = 0x02,       /* L11-L33: a light's direction a row (40-44) */
    JB_GTE_LIGHT_COLOR = 0x04, /* LR1-LB3: a light's colour a column (48-52) */
    JB_GTE_TRANSLATION = 0x08, /* TRX, TRY, TRZ (37-39) */
    JB_GTE_BACKGROUND = 0x10,  /* RBK, GBK, BBK: the ambient light (45-47) */
    JB_GTE_FAR_COLOR = 0x20    /* RFC, GFC, BFC: the depth-cue colour (53-55) */
};

/*
 * jb_gte_set_matrix: m into each matrix that which names (JB_GTE_ROTATION,
 * JB_GTE_LIGHT, JB_GTE_LIGHT_COLOR, ORed together), as five writes from
 * its first register (JB_GTE_RT11RT12, JB_GTE_L11L12 or JB_GTE_LR1LR2):
 *     JB_GTE_PAIR(m[0][0], m[0][1]), JB_GTE_PAIR(m[0][2], m[1][0]),
 *     JB_GTE_PAIR(m[1][1], m[1][2]), JB_GTE_PAIR(m[2][0], m[2][1]), m[2][2]
 * So m[r][c] is RT(r+1)(c+1) and L(r+1)(c+1); in the light colour matrix
 * it is channel r (red, green, blue) of light c+1: LR1 is m[0][0], LG1
 * m[1][0], LR2 m[0][1].
 *
 * jb_gte_set_vector: x, y and z into each vector that which names
 * (JB_GTE_TRANSLATION, JB_GTE_BACKGROUND, JB_GTE_FAR_COLOR, ORed), three
 * writes each, in that order. The background and far colours are 4.12 a
 * channel (JB_GTE_ONE is a light level of 1.0 for the background, and a
 * far colour channel c is c * 16 in the units of the depth cue).
 *
 * Errors: jb or m NULL; which 0 or with a bit that is not one of the
 * call's three.
 */
JB_API jb_result JB_CALL jb_gte_set_matrix(jb_context *jb, int which, const jb_gte_matrix *m);
JB_API jb_result JB_CALL jb_gte_set_vector(jb_context *jb, int which, int32_t x, int32_t y,
                                           int32_t z);

/*
 * Projects n model-space vertices with the GTE's registers as they are
 * (rotation, translation, H, OFX, OFY, DQA, DQB). For each three, from v[i]:
 *     VXY0, VZ0, VXY1, VZ1, VXY2, VZ2 written; JB_GTE_RTPT;
 *     sxy[i..i+2] = SXY0, SXY1, SXY2 and sz[i..i+2] = SZ1, SZ2, SZ3 read
 * (after RTPT the depths are in SZ1-3, one place behind the positions),
 * then for each of the one or two left: VXY0, VZ0; JB_GTE_RTPS; SXY2 and
 * SZ3. An SXY is the packed register (JB_GTE_SX, JB_GTE_SY take it
 * apart; x and y are saturated to -1024..1023, as the GTE does). sxy and sz
 * may each be NULL. *flag, when flag is not NULL, is the OR of FLAG after
 * every command, so it reports a saturation anywhere (JB_GTE_FLAG_SX2,
 * JB_GTE_FLAG_DIVIDE, ...), where FLAG itself holds only the last
 * command's. IR0 is left as the last command makes it: the depth cue of
 * the last vertex.
 * Errors: jb NULL; v NULL with n above 0 (n 0 does nothing).
 */
JB_API jb_result JB_CALL jb_gte_project(jb_context *jb, const jb_gte_vec *v, size_t n,
                                        uint32_t *sxy, uint16_t *sz, uint32_t *flag);

/* What jb_gte_light computes for a normal N, as psx-spx gives it (each
   step truncated and saturated as the GTE does; light levels 4.12):
   L = BK + LCM x max(0, LLM x N), each channel saturated to 0..7.999. */
enum {
    JB_GTE_LIGHT_NC = 1,  /* NCT, NCS: the light alone, L x 256 (1.0 is 255) */
    JB_GTE_LIGHT_NCC = 2, /* NCCT, NCCS: color x L (1.0 leaves it unchanged) */
    JB_GTE_LIGHT_NCD = 3  /* NCDT, NCDS: color x L moved towards the far
                             colour by IR0 / 4096 (the depth cue) */
};

/*
 * Lights n normals (4.12, in the light matrix's space) with the light
 * matrix, light colour matrix and background colour as they are, in one of
 * the three ways above (kind). First RGBC is written with color (JB_RGB,
 * and command byte 0), then for each three from normals[i]: VXY0 ... VZ2
 * written; JB_GTE_NCT, JB_GTE_NCCT or JB_GTE_NCDT; rgb[i..i+2] = RGB0,
 * RGB1, RGB2 read, each & 0xFFFFFF (the colour without the command byte,
 * ready for a primitive); and for each one left: VXY0, VZ0; JB_GTE_NCS,
 * JB_GTE_NCCS or JB_GTE_NCDS; RGB2. The results are saturated to 0..255 a
 * channel (FLAG's colour bits say so). With JB_GTE_LIGHT_NCD every normal
 * takes the same IR0, which these commands do not change: write it (or
 * leave the one jb_gte_project left) before the call. rgb may be NULL;
 * *flag (flag not NULL) is the OR of FLAG after every command.
 * Errors: jb NULL; kind not one of the three; color above 0xFFFFFF;
 * normals NULL with n above 0.
 */
JB_API jb_result JB_CALL jb_gte_light(jb_context *jb, int kind, const jb_gte_vec *normals,
                                      size_t n, uint32_t color, uint32_t *rgb, uint32_t *flag);

/* A directional light, for jb_gte_set_lights: its direction, the way its
   light travels (as jb_light's: a lamp shining down is (0, -4096, 0) in
   y-up space), as a unit vector in 4.12 in the space of the normals it will
   light, and its colour (JB_RGB). The light matrix's rows are the opposite
   direction, towards the lamp, which is what NC* multiply normals by. */
typedef struct jb_gte_lamp {
    int16_t x, y, z;
    uint32_t color;
} jb_gte_lamp;

/*
 * jb_gte_set_lights: the lighting registers from n lamps (0 to 3) and an
 * ambient colour (JB_RGB): row i of the light matrix is minus lamp i's
 * direction (towards the lamp; -(-32768) saturating to 32767), column i of
 * the light colour matrix its colour, the rows and columns of absent lamps
 * 0, and the background colour the ambient. A
 * colour channel c becomes the level (c * 4096 + 127) / 255, so 255 is
 * 1.0 (JB_GTE_ONE): a normal facing one white lamp, with no ambient, is lit
 * to 1.0, and JB_GTE_LIGHT_NCC then gives its colour unchanged
 * (JB_RGB(128, 128, 128), a texel unchanged, stays so). Lamps and ambient
 * together may light to more than 1.0, brightening. The writes are those
 * of jb_gte_set_matrix(JB_GTE_LIGHT), jb_gte_set_matrix(JB_GTE_LIGHT_COLOR)
 * and jb_gte_set_vector(JB_GTE_BACKGROUND) with those values.
 *
 * jb_gte_set_light_directions: the light matrix alone, as
 * jb_gte_set_matrix(JB_GTE_LIGHT) of D x rotation (jb_gte_mul_matrix),
 * where row i of D is minus lamp i's direction, as above (0 for absent
 * lamps); the colours
 * are not used. rotation NULL is the identity, so the directions are taken
 * as they are. Lighting needs the directions in the normals' space, which
 * is an object's own (its model space): with directions in world space and
 * rotation the object's rotation from model to world space, D x rotation
 * is the light matrix for that object's normals, since a light direction l
 * and a normal n turned into world space by R meet as l . (R n) =
 * (l R) . n. Call it for each object whose rotation differs.
 *
 * Errors: jb NULL; n outside 0..3; lamps NULL with n above 0; a colour
 * above 0xFFFFFF (jb_gte_set_lights).
 */
JB_API jb_result JB_CALL jb_gte_set_lights(jb_context *jb, const jb_gte_lamp *lamps, int n,
                                           uint32_t ambient);
JB_API jb_result JB_CALL jb_gte_set_light_directions(jb_context *jb, const jb_gte_lamp *lamps,
                                                     int n, const jb_gte_matrix *rotation);

/*
 * The arithmetic of three commands as pure functions, with no context: the
 * same results as the commands give from the same register values, for
 * every input, so a program can cull and sort vertices it projected once
 * without writing them back into the registers.
 *
 * jb_gte_nclip: MAC0 as NCLIP leaves it with SXY0-2 = sxy0, sxy1, sxy2
 * (packed SXY values, each half signed): x0 y1 + x1 y2 + x2 y0 - x0 y2 -
 * x1 y0 - x2 y1, kept to its low 32 bits. Positive when the three go
 * clockwise on the screen (y down), negative anticlockwise, 0 for a line,
 * as long as the full sum fits 32 bits, which it always does for
 * positions the GTE projected (-1024..1023 each); for others whose sum
 * overflows (FLAG's MAC0 bits say so) the sign is the wrapped value's, as
 * the command's is, and says nothing about the winding.
 *
 * jb_gte_avsz3, jb_gte_avsz4: OTZ as AVSZ3 and AVSZ4 make it from ZSF3 or
 * ZSF4 (zsf, signed) and the depths SZ1-3 or SZ0-3: (zsf * the sum of the
 * depths) >> 12, saturated to 0..0xFFFF.
 *
 * *flag, when flag is not NULL, gets FLAG as the command leaves it:
 * JB_GTE_FLAG_MAC0_POS or JB_GTE_FLAG_MAC0_NEG when the full sum does not
 * fit 32 bits, JB_GTE_FLAG_SZ_OTZ when OTZ saturated, and
 * JB_GTE_FLAG_ERROR with any of those; else 0. None of them fails.
 */
JB_API int32_t JB_CALL jb_gte_nclip(uint32_t sxy0, uint32_t sxy1, uint32_t sxy2, uint32_t *flag);
JB_API uint32_t JB_CALL jb_gte_avsz3(int16_t zsf3, uint16_t sz1, uint16_t sz2, uint16_t sz3,
                                     uint32_t *flag);
JB_API uint32_t JB_CALL jb_gte_avsz4(int16_t zsf4, uint16_t sz0, uint16_t sz1, uint16_t sz2,
                                     uint16_t sz3, uint32_t *flag);

/*
 * Fixed-point maths in the GTE's conventions, in integer arithmetic only,
 * so every machine gives the same results. Angles are in 4096ths of a
 * turn (1024 is 90 degrees); any int is taken modulo 4096, negative ones
 * too. A NULL pointer argument makes a call write nothing.
 *
 * jb_isin, jb_icos: round(4096 x sin(2 pi angle / 4096)), and the cosine
 * likewise, exactly: 4.12 values from -4096 to 4096, from a table of the
 * quarter turn (every one of the 1025 values the nearest integer).
 *
 * jb_gte_rotation_matrix: the rotation by x about the x axis, then y about
 * the y axis, then z about the z axis, for column vectors (v' = R v):
 * R = Rz x (Ry x Rx), the products by jb_gte_mul_matrix, with
 *     Rx = [1 0 0; 0 c -s; 0 s c]   Ry = [c 0 s; 0 1 0; -s 0 c]
 *     Rz = [c -s 0; s c 0; 0 0 1]
 * (c and s the jb_icos and jb_isin of that axis's angle, 1 is 4096): a
 * positive angle turns y towards z, z towards x, and x towards y. On the
 * console's y-down screen, with z going into it, a positive z angle turns
 * clockwise.
 *
 * jb_gte_mul_matrix: out = a x b, each element (r, c) the sum over k of
 * a[r][k] x b[k][c], shifted right by 12 (rounding down, as the GTE does)
 * and saturated to -32768..32767: what MVMVA with sf, a as its matrix,
 * column c of b as its vector and no translation leaves in IR1-3. out may
 * be a or b.
 *
 * jb_gte_mul_vector: out = m x v the same way: MVMVA's IR1-3 for v. out
 * may be v.
 */
JB_API int JB_CALL jb_isin(int angle);
JB_API int JB_CALL jb_icos(int angle);
JB_API void JB_CALL jb_gte_rotation_matrix(int x, int y, int z, jb_gte_matrix *out);
JB_API void JB_CALL jb_gte_mul_matrix(const jb_gte_matrix *a, const jb_gte_matrix *b,
                                      jb_gte_matrix *out);
JB_API void JB_CALL jb_gte_mul_vector(const jb_gte_matrix *m, const jb_gte_vec *v,
                                      jb_gte_vec *out);

/* ------------------------------------------------------------------------ */
/* Output */

/*
 * The display area as the console shows it: width x height pixels at the
 * context's scale (the display size times jb_config.scale), each 4 bytes
 * R, G, B, A, rows top to bottom with no padding (width x 4 bytes
 * apart). The area starts where GP1(05h) put it and wraps at the VRAM
 * edges. 15-bit pixels widen by repeating their top bits
 * (c << 3 | c >> 2); in 24-bit mode (GP1(08h) bit 4) the VRAM bytes are
 * the R, G, B bytes. A disabled display gives a black frame of the same
 * size.
 *
 * A by the frame alpha mode (jb_set_frame_alpha), the R, G and B bytes
 * the same in each:
 *   - JB_FRAME_ALPHA_OPAQUE (the default): 255.
 *   - JB_FRAME_ALPHA_MASK: 255 where the pixel shown has its mask bit
 *     (bit 15, jb_set_mask) set, 0 where it is clear. A pixel drawn with
 *     jb_set_mask's set on, or by a textured primitive from a texel with
 *     bit 15 (Helpers, Colours: a 15-bit texel, or the palette entry a 4-
 *     or 8-bit texel names), or loaded or copied with the bit, is 255;
 *     one cleared or filled (jb_begin_frame, jb_vram_fill) and not drawn
 *     over so is 0. Above 1x it is the bit of each scaled pixel shown, as
 *     the drawing left it there, so A follows the scaled picture's own
 *     edges (a sloped edge's finer steps among them) and need not be the
 *     same across the N x N pixels of one 1x pixel: a copy across an edge
 *     drawn at that scale, a 15-bit texture whose scaled texels differ, or
 *     the mask check keeping part of a block can each leave it mixed. A
 *     block is one A throughout only where what made it writes the whole
 *     block alike, as a fill and a CPU-to-VRAM load without the mask
 *     check do. In 24-bit mode, which shows VRAM's bytes and has no mask
 *     bit, A is 255; a disabled display, which shows nothing, gives A 0.
 * A is coverage, 255 or 0, never a blend's opacity: a semi-transparent
 * pixel has been blended already with what jitterbug's own VRAM held
 * under it, and its A is its mask bit like any other pixel's.
 *
 * To lay the friendly level's frames over a host's picture: frames clear
 * with the mask bit 0 (jb_begin_frame), so call jb_set_mask(jb, 1, 0)
 * and leave it on, and JB_FRAME_ALPHA_MASK gives A 255 exactly on what
 * the frame drew. The setting must be on when jb_end_frame runs, as the
 * frame's draws are recorded and drawn then with the state of that
 * moment (The frame): turning it on, drawing and turning it off again
 * before jb_end_frame draws those pixels without the bit, A 0. Pixels
 * get the bit from their texels too, with the setting off: a
 * semi-transparent texel (bit 15) of a sprite or a mesh, or text drawn
 * with jb_draw_text_blended, whose palette entry has bit 15, shows with
 * A 255.
 *
 * The pixels belong to the context and stay valid until the next jb_frame
 * or jb_frame_save_png, GP1(00h) or jb_destroy on it. The buffer grows
 * only when it is too small for this frame, or for the frame's reserved
 * size at the current scale (jb_config.width and height, and the 16:9
 * width with jb_config.widescreen), whichever is larger. So once jb_frame
 * has succeeded at a scale, switching widescreen needs no new buffer;
 * nor does switching the frame alpha mode, which keeps the frame's size. A
 * large frame may also allocate a little for the worker threads that share
 * it, such as the first one after jb_set_threads raised their number;
 * without that memory it is made on the calling thread, which is no error.
 *
 * Returns NULL, with *width and *height 0, for jb NULL or without memory
 * (JB_ERROR_OUT_OF_MEMORY, see jb_error_string). width and height may be
 * NULL.
 *
 * To build the next frame while the backend finishes this one, take it in
 * two halves instead: Frames in flight (jb_frame_submit, jb_frame_get),
 * which give these same bytes later.
 */
JB_API const uint8_t *JB_CALL jb_frame(jb_context *jb, int *width, int *height);

/*
 * Depth export: a depth for every pixel jb_frame shows, so that a host
 * renderer can draw its own geometry depth-tested against jitterbug's
 * picture. It is export only: nothing reads it while drawing, so the
 * order things are drawn in, VRAM and every pixel jb_frame returns are
 * the same with it on or off.
 *
 * jb_set_depth_export: on for any value but 0; off (the default) keeps no
 * depth, allocates nothing and changes nothing. A primitive takes it as
 * it is when it is sent, a frame's records as it is when jb_end_frame
 * draws them (The frame), as the drawing switches do (jb_set_scale).
 * Turning it on finishes what is queued and makes the depth plane, every
 * depth +INFINITY; turning it off frees the plane and jb_frame_depth's
 * floats (its pointer becomes invalid). The same value as now does
 * nothing (but fails on a failed device, as below). While debug draw IDs
 * are on (Debug draw IDs) the plane is theirs, and the setting alone
 * changes, to hold once they are off. It is no part of the console's
 * state: GP1(00h) and jb_set_scale leave it on or off, and GP1(00h) keeps
 * the depths as it keeps VRAM. Errors, with it left as it was but for the
 * last: jb NULL (JB_ERROR_INVALID_ARGUMENT); no memory for the plane
 * (JB_ERROR_OUT_OF_MEMORY); a backend's device that cannot hold it (on
 * Vulkan, past maxStorageBufferRange: the log says which;
 * JB_ERROR_UNSUPPORTED); a failed device (JB_ERROR_DEVICE_LOST), also
 * when it fails during the call, where a plane already made or dropped
 * leaves it switched and the error's detail (jb_error_string) says on or
 * off. Turning it off fails only on Vulkan,
 * whose palette buffer is made again without the plane: with no memory
 * for that buffer or the driver refusing it, as above, it stays on.
 *
 * The plane covers a fixed window of VRAM: the columns the frame's
 * buffers cover (jb_config.width and height; The frame: width w, or 2w
 * for buffers side by side, with the 16:9 width when jb_config.widescreen
 * reserves it), all 512 rows, at the context's scale; 4 bytes a pixel,
 * so w x 512 x 4 x scale x scale bytes (640 KB for 320 wide at 1x, 40 MB
 * at 8x; on Vulkan in the device's memory, in the palette pool's buffer).
 * Both buffers are inside it, so it follows double buffering by itself,
 * and so are a console program's buffers stacked in those columns (such
 * as (0, 0) and (0, 256)). What is drawn outside it has no depth, and
 * jb_frame_depth gives +INFINITY for a pixel shown from outside it: a
 * console program whose buffers lie elsewhere makes its context with a
 * jb_config.width and height that cover them. With it on, jb_set_scale
 * needs the plane at the new scale too, and fails as for the scaled VRAM
 * without it, keeping everything as it was; after a change of scale every
 * depth is +INFINITY until drawn again. A widescreen switch changes
 * nothing (the window holds both widths).
 *
 * The values. Linear depth in view space, positive in front of the
 * camera, so that the host converts it with its own projection:
 *   - the friendly level's 3D drawing (meshes, billboards, 3D lines):
 *     world units, on both geometry paths (jb_set_geometry). On the GTE
 *     path a vertex's depth is its SZ, whole GTE units (the camera's z_far
 *     / 16384 world units or finer: what the console's GTE gives), so
 *     depths between are interpolated from whole units; the float path
 *     keeps 1/256 of one;
 *   - the console level: GTE units (SZ) for a polygon whose vertices are at
 *     the positions of recent GTE projections (matched as
 *     perspective_correct matches them, jb_config: all three of a
 *     triangle, a quad as its two; jb_gte_begin_frame), with or without
 *     either option on;
 *   - 0.0f, in front of everything, for every other drawing primitive:
 *     the friendly level's 2D draws in the overlay (jb_draw_*, sprites,
 *     text) and the console level's rectangles, lines and polygons
 *     without such depths, so that under a host's depth test a HUD stays
 *     on top;
 *   - +INFINITY where nothing with a depth is shown: what the clear of
 *     jb_begin_frame, fills (GP0(02h), jb_vram_fill), loads (GP0(A0h))
 *     and copies (GP0(80h)) leave (content put in place without a depth,
 *     such as a backdrop, which the host's geometry is in front of), and
 *     the friendly level's 2D draws in the background layer.
 * A pixel holds the depth of the last thing that drew it, in the order
 * things are drawn (as its colour). A pixel left as it was writes no
 * depth: one the mask bit keeps (jb_set_mask), a transparent texel
 * (0x0000), and a semi-transparent pixel (blended: the depth beneath
 * stays, as for a transparent pass); a semi-transparent primitive's
 * opaque texels (bit 15 clear) write theirs. Depth is perspective-correct
 * whatever jb_set_perspective_correct says (1/z interpolated in screen
 * space): exact every 8 scaled pixels along a row above 1x and every 4 at
 * 1x, from the row's first pixel, and linear between (as
 * perspective-correct textures are); exact at every pixel of a line;
 * the same on every backend, at every scale and thread count, computed
 * with integers alone and given as the float nearest to the exact value
 * of that computation. Above 1x it follows the scaled picture, which is
 * what jb_frame shows, its own sub-pixel edges included.
 *
 * jb_frame_depth: the depth of each pixel of the display area as jb_frame
 * shows it at that moment: width x height floats, the same size, rows
 * (top to bottom, width apart) and wrapping as jb_frame's frame. It
 * finishes what is drawn first and reads the plane when it is called, not
 * when jb_frame was: called right after jb_frame, it is that frame's
 * depth. A disabled display (as before the first jb_end_frame, and after
 * GP1(00h)) gives +INFINITY everywhere, nothing being shown; a 24-bit
 * display (GP1(08h) bit 4) 0.0f everywhere, its picture covering, as its
 * A is 255; a failed device +INFINITY. The floats belong to the context
 * and stay valid until the next jb_frame_depth, GP1(00h),
 * jb_set_depth_export(jb, 0) or jb_destroy; they are allocated only when
 * their buffer must grow, as jb_frame's. With depth export off, or debug
 * draw IDs on, it returns NULL, with *width and *height 0, and that is no
 * error: nothing is latched. Without memory it returns the same, and
 * JB_ERROR_OUT_OF_MEMORY is latched (jb_check). width and height may be
 * NULL.
 */
JB_API jb_result JB_CALL jb_set_depth_export(jb_context *jb, int on);
JB_API const float *JB_CALL jb_frame_depth(jb_context *jb, int *width, int *height);

/*
 * PNG files, for looking at a frame without a window (a person, a test or
 * a program that reads images), written by the library itself: no other
 * library, and no allocator but the one named below.
 *
 * jb_frame_save_png: writes what jb_frame returns now to a PNG file at
 *   path (created, or replaced), width x height pixels at the context's
 *   scale: RGB (8 bits a channel) in the frame alpha mode
 *   JB_FRAME_ALPHA_OPAQUE, where every A is 255 and so says nothing, and
 *   RGBA with JB_FRAME_ALPHA_MASK, A as jb_frame gives it
 *   (jb_set_frame_alpha). It calls jb_frame, with all that does (it
 *   finishes what is drawn, and a pointer an earlier jb_frame returned is
 *   no longer valid), so call it right after jb_end_frame for that frame.
 *   The encoder's working memory (about 400 KB, and 4 bytes more for each
 *   pixel of the width) comes from the context's allocator for the call
 *   and is freed before it returns.
 *   Errors, each latched (jb_check) with its detail (jb_error_string):
 *   jb NULL, path NULL, and the file not opened, not written or not
 *   closed (on a full disk the bytes the C library still held fail when
 *   it is closed) (JB_ERROR_INVALID_ARGUMENT, as for the files read:
 *   jb_texture_load); no memory for the frame (as jb_frame, the detail
 *   naming jb_frame_save_png) or the encoder (JB_ERROR_OUT_OF_MEMORY, no
 *   file made). A file not written or
 *   not closed is left as it is, incomplete: it is not removed.
 *
 * jb_png_write: the same for any image, with no context: width x height
 *   pixels of 4 bytes each, R, G, B, A, rows top to bottom with no
 *   padding (jb_frame's layout), written as RGBA for alpha not 0, else as
 *   RGB (A not read). For images of the program's own, such as several
 *   frames side by side or jb_frame_ids in false colour. Its working
 *   memory comes from the C library (calloc and free). Errors, with no
 *   detail (there is no context): path or rgba NULL, width or height
 *   outside 1..65535, or width x height x 4 bytes more than a size_t
 *   holds (a 32-bit platform such as wasm32), each before any file is
 *   opened or memory taken, and the file not opened, written or closed
 *   (JB_ERROR_INVALID_ARGUMENT); no memory (JB_ERROR_OUT_OF_MEMORY, no
 *   file made).
 *
 * Paths go to the C library's fopen as they are: on Windows that takes
 * the process's narrow (ANSI) code page, not UTF-8 or wide paths, so a
 * path it cannot spell fails to open; under Emscripten the file system
 * must be mounted where the path points (NODERAWFS under Node, or MEMFS or
 * IDBFS in a browser, whose files the page then reads itself).
 *
 * The file is the signature, IHDR, IDAT chunks (64 KB of image data
 * each) and IEND, nothing else (no time or text chunk): every row filter
 * 0, the data one zlib stream of one deflate block with the fixed
 * Huffman codes and matches found among a pixel back, a row back and the
 * last place with the same three bytes. Its bytes depend on the pixels,
 * the size and the channels alone: the same on every platform, compiler,
 * backend, scale's drawing and thread count for the same pixels. Flat
 * areas and repeated rows compress to a few bytes each; noise to about
 * its raw size (fixed codes cost 8 or 9 bits a byte).
 */
JB_API jb_result JB_CALL jb_frame_save_png(jb_context *jb, const char *path);
JB_API jb_result JB_CALL jb_png_write(const char *path, const uint8_t *rgba, int width,
                                      int height, int alpha);

/* ------------------------------------------------------------------------ */
/*
 * Helpers
 *
 * Constants and word builders for the console level. Each is a macro that
 * gives the value the comment says, so they work in constant expressions;
 * an argument outside its range keeps only the bits the field has, as the
 * console would. Being macros, some evaluate an argument more than once:
 * JB_RGB_TO_15 its rgb (three times), JB_GP1_DISPLAY_MODE its w and h,
 * JB_GP0_DRAW_MODE its blend and depth. Give them no argument with side
 * effects (not JB_RGB_TO_15(*src++)); convert in a loop with the
 * increment apart.
 */

/*
 * Colours. JB_RGB (Drawing) is a primitive's colour, 8 bits a channel.
 * VRAM, textures and palettes hold 16-bit pixels: red in bits 0-4, green
 * 5-9, blue 10-14, and bit 15, which means two things:
 *   - in VRAM it is the mask bit (jb_set_mask);
 *   - in a texel (a 15-bit texture's, or a palette entry a 4- or 8-bit
 *     texel names) it makes the texel semi-transparent when the primitive
 *     blends, and changes nothing when it does not.
 * The texel 0x0000 is never drawn: it is the transparent texel. So black
 * that should draw is 0x8000 (JB_TEXEL_BLACK), which a blending primitive
 * blends as black (adding nothing in JB_BLEND_ADD).
 *
 * JB_RGB15: a 16-bit pixel from 5-bit channels, r, g, b 0..31, bit 15 0.
 * JB_RGB_TO_15: the same from a JB_RGB colour, each channel's top 5 bits,
 *   as a fill and a flat rectangle keep them.
 * JB_NEUTRAL: the primitive colour that draws texels as they are (a
 *   texel is multiplied by colour / 128, each channel).
 * JB_TINT_BLACK: black, for the friendly fields in which 0 stands for
 *   JB_NEUTRAL (jb_material.color, and the tint of jb_mesh_draw,
 *   jb_billboard and jb_sprite), so that a fade to black can end at black
 *   rather than jump back to JB_NEUTRAL at 0. Only those fields take it;
 *   every other colour is a JB_RGB value, and where it is checked (not,
 *   say, in a raw primitive) refuses it as above 0xFFFFFF.
 */
#define JB_RGB15(r, g, b)                                                                     \
    ((uint16_t)(((uint32_t)(r) & 31u) | ((uint32_t)(g) & 31u) << 5 | ((uint32_t)(b) & 31u) << 10))
#define JB_RGB_TO_15(rgb)                                                                     \
    ((uint16_t)(((uint32_t)(rgb) >> 3 & 31u) | ((uint32_t)(rgb) >> 11 & 31u) << 5 |           \
                ((uint32_t)(rgb) >> 19 & 31u) << 10))
#define JB_NEUTRAL JB_RGB(128, 128, 128)
#define JB_TINT_BLACK 0xFF000000u
#define JB_TEXEL_TRANSPARENT ((uint16_t)0x0000u) /* never drawn */
#define JB_TEXEL_BLACK ((uint16_t)0x8000u)       /* opaque black (blended when blending) */
#define JB_TEXEL_SEMI ((uint16_t)0x8000u)        /* OR in: semi-transparent texel */
#define JB_MASK_BIT ((uint16_t)0x8000u)          /* the same bit in VRAM: the mask bit */

/*
 * GP1 words (jb_gp1 describes each command).
 * JB_GP1_DISPLAY_ENABLE(on): 03h, the display shown for on not 0, blanked
 *   for 0 (the console's bit is "disable": this takes care of it).
 * JB_GP1_DISPLAY_AREA(x, y): 05h, the display area's top-left at x
 *   0..1023, y 0..511 of VRAM.
 * JB_GP1_DISPLAY_MODE(w, h): 08h for one of the console's sizes: w 256,
 *   320, 368, 512 or 640 (any other w gives 256's code), h 240 or 480
 *   (480 sets the vertical resolution and interlace bits, any other h
 *   clears them). The actual height follows GP1(07h). For a 256-line
 *   range use h 240 for 256 lines or 480 for 512 lines. OR in
 *   JB_GP1_MODE_24BIT for 24-bit pixels.
 */
#define JB_GP1_RESET 0x00000000u
#define JB_GP1_RESET_COMMANDS 0x01000000u
#define JB_GP1_ACK_IRQ 0x02000000u
#define JB_GP1_DISPLAY_ENABLE(on) (0x03000000u | ((on) ? 0u : 1u))
#define JB_GP1_DMA(direction) (0x04000000u | ((uint32_t)(direction) & 3u))
#define JB_GP1_DISPLAY_AREA(x, y)                                                             \
    (0x05000000u | ((uint32_t)(x) & 0x3ffu) | ((uint32_t)(y) & 0x1ffu) << 10)
#define JB_GP1_DISPLAY_MODE(w, h)                                                             \
    (0x08000000u |                                                                            \
     ((w) == 320 ? 1u : (w) == 512 ? 2u : (w) == 640 ? 3u : (w) == 368 ? 0x40u : 0u) |       \
     ((h) == 480 ? 0x24u : 0u))
#define JB_GP1_MODE_24BIT 0x10u

/*
 * GP0 words for the state commands (jb_set_* in Drawing are the same as
 * calls) and the one-word commands.
 * JB_GP0_XY(x, y): a position or size word, x in the low half.
 * JB_GP0_DRAW_MODE(page_x, page_y, blend, depth, dither): E1h with the
 *   texture page at (page_x, page_y) (VRAM pixels, multiples of 64 and
 *   256), the semi-transparency mode of blend (JB_BLEND_*; NONE gives mode
 *   0, B / 2 + F / 2), depth JB_TEX_*, dithering for dither not 0; flips
 *   and bits 10-11 clear.
 * JB_GP0_TEXTURE_WINDOW(mask_x, mask_y, offset_x, offset_y): E2h, as
 *   jb_set_texture_window.
 * JB_GP0_DRAW_AREA_TOP_LEFT(x, y), JB_GP0_DRAW_AREA_BOTTOM_RIGHT(x, y):
 *   E3h and E4h, as jb_set_draw_area.
 * JB_GP0_DRAW_OFFSET(x, y): E5h, as jb_set_draw_offset (x, y signed).
 * JB_GP0_MASK(set, check): E6h, as jb_set_mask.
 * JB_GP0_CLEAR_CACHE: 01h, which empties the CLUT cache (jb_vram_load).
 * JB_GP0_IRQ: 1Fh, which sets GPUSTAT bit 24.
 */
#define JB_GP0_XY(x, y) (((uint32_t)(x) & 0xffffu) | ((uint32_t)(y) & 0xffffu) << 16)
#define JB_GP0_DRAW_MODE(page_x, page_y, blend, depth, dither)                                \
    (0xe1000000u | ((uint32_t)(page_x) / 64u & 15u) | ((uint32_t)(page_y) / 256u & 1u) << 4 | \
     (((blend) > 0 ? (uint32_t)(blend) - 1u : 0u) & 3u) << 5 |                                \
     ((depth) == 4 ? 0u : (depth) == 8 ? 1u : 2u) << 7 | ((dither) ? 1u : 0u) << 9)
#define JB_GP0_TEXTURE_WINDOW(mask_x, mask_y, offset_x, offset_y)                             \
    (0xe2000000u | ((uint32_t)(mask_x) & 31u) | ((uint32_t)(mask_y) & 31u) << 5 |             \
     ((uint32_t)(offset_x) & 31u) << 10 | ((uint32_t)(offset_y) & 31u) << 15)
#define JB_GP0_DRAW_AREA_TOP_LEFT(x, y)                                                       \
    (0xe3000000u | ((uint32_t)(x) & 0x3ffu) | ((uint32_t)(y) & 0x1ffu) << 10)
#define JB_GP0_DRAW_AREA_BOTTOM_RIGHT(x, y)                                                   \
    (0xe4000000u | ((uint32_t)(x) & 0x3ffu) | ((uint32_t)(y) & 0x1ffu) << 10)
#define JB_GP0_DRAW_OFFSET(x, y)                                                              \
    (0xe5000000u | ((uint32_t)(x) & 0x7ffu) | ((uint32_t)(y) & 0x7ffu) << 11)
#define JB_GP0_MASK(set, check) (0xe6000000u | ((set) ? 1u : 0u) | ((check) ? 2u : 0u))
#define JB_GP0_CLEAR_CACHE 0x01000000u
#define JB_GP0_IRQ 0x1f000000u

/* ------------------------------------------------------------------------ */
/*
 * The frame
 *
 * The friendly level draws a frame at a time:
 *     if (jb_begin_frame(jb, JB_RGB(16, 24, 48)) != JB_OK) goto failed;
 *     ... jb_draw_* and the rest of the friendly level ...
 *     if (jb_end_frame(jb) != JB_OK) report(jb_error_string(jb));
 *     if ((rgba = jb_frame(jb, &w, &h)) != NULL) present(rgba, w, h);
 * Check jb_begin_frame itself. When it fails with no frame open, none is
 * begun: jb_end_frame then returns JB_ERROR_INVALID_ARGUMENT for that, and
 * leaves the sticky error to jb_check. Called while a frame is open it
 * fails, and that frame stays open. In a frame the draws need no checks:
 * jb_end_frame returns the first failure since the sticky error was last
 * taken (jb_check).
 *
 * What the friendly level also uses from before it: the structs of
 * Drawing (jb_poly, jb_line, jb_polyline, jb_rect, jb_texture) and its
 * JB_RGB and JB_BLEND_*, jb_frame (Output), and the colour constants of
 * Helpers. Colours come in three scales, all the console's: JB_RGB with
 * 255 full for fills, untextured primitives, text, lights, ambient and
 * fog; JB_RGB with 128 leaving texels as they are (JB_NEUTRAL) for the
 * colour a textured draw multiplies its texels by (material colours,
 * tints); and 15-bit VRAM colours (JB_RGB15) for texels and palettes,
 * which jb_palette_from_rgba makes from RGBA. Dithering, the console's
 * most visible pattern at 1x, starts off, as GP1(00h) leaves it:
 * jb_set_dither(jb, 1) (Drawing) turns it on, and a frame's records take
 * it as it is at jb_end_frame.
 *
 * Buffers. The frame double-buffers inside VRAM, as console games did: it
 * draws into the back buffer while the other is shown. The buffers are
 * fixed when the context is made, from the reserved display size (w x h:
 * jb_config.width and height, w the larger of width and the 16:9 width
 * with jb_config.widescreen): two at (0, 0) and (0, h) when 2h <= 512;
 * else two side by side at (0, 0) and (w, 0) when 2w <= 1024; else one at
 * (0, 0), drawn while it is shown (as 640 x 480 games did). The rest of
 * VRAM is free for textures and palettes. The frame draws, and clears,
 * at jb_frame_size: the configured height h and the width each
 * jb_begin_frame takes (jb_config.width, or the 16:9 width while
 * widescreen is on), whatever display mode the program sets with
 * GP1(08h): such a mode changes only what jb_frame shows, which for a
 * mode wider or taller than the frame includes VRAM beyond the buffer
 * (the other buffer, textures).
 *
 * jb_begin_frame: starts a frame. It chooses the back buffer (in turn,
 *   the first frame the first buffer), sets the drawing area to it and the
 *   drawing offset to its corner (GP0(E3h-E5h)), so that positions are
 *   pixels of the frame, clears it to clear_color (JB_RGB) with the mask
 *   bit 0, empties the frame's records, makes the 2D layer the overlay,
 *   and forgets the GTE's remembered projections (jb_gte_begin_frame).
 *   The clear writes the buffer's pixels and nothing else: fills
 *   (GP0(02h)) where its columns lie on 16-pixel boundaries, and opaque
 *   flat rectangles, with the mask settings off for them and restored, at
 *   the ends. The first call allocates the records (jb_config).
 *   Errors, with nothing done: jb NULL, a frame already begun or
 *   clear_color above 0xFFFFFF (JB_ERROR_INVALID_ARGUMENT); no memory for
 *   the records (JB_ERROR_OUT_OF_MEMORY).
 *
 * During a frame the friendly level records what it is asked to draw:
 * nothing reaches VRAM until jb_end_frame, but for the font: the first
 * text that shows, once its first character has a record, places the
 * font in VRAM at once (outside the display buffers, so nothing drawn
 * changes; Sprites and text). Console-level calls (jb_gp0,
 * jb_prim_*, jb_vram_*, ...) still act at once, so they land over the
 * clear and under everything recorded. So do the texture calls
 * (jb_texture_create, jb_texture_write, jb_palette_write,
 * jb_texture_destroy): records keep where a texture is, not its texels,
 * so every draw of the frame shows the texels and palette as they are at
 * jb_end_frame. A palette rewritten between two draws shows its last
 * colours in both (make palette variants textures of their own), and a
 * texture destroyed and its place reused during a frame shows the new
 * texels in the draws recorded before. A call that would change the
 * drawing area or offset changes them for the console-level calls after
 * it; jb_end_frame sets them back to the buffer before it draws.
 *
 * jb_end_frame: draws the frame's records into the back buffer, in this
 *   order: the background layer, in the order of the calls; the scene
 *   (the friendly 3D drawing), from its farthest bucket to its nearest,
 *   each bucket in the order of the calls; the overlay layer, in the
 *   order of the calls. Then it shows the buffer (GP1(05h)), and after the
 *   first frame enables the display (GP1(03h), so nothing need be sent
 *   to see it; a display disabled later stays disabled). Records draw with
 *   the console's rules and the context's state when jb_end_frame runs:
 *   the dithering (jb_set_dither), the mask settings, the CLUT cache and
 *   the options as they are then (in a frame more than 511 pixels high
 *   the pieces of a clipped polygon are drawn with the drawing area set to
 *   the half of the buffer they belong to, GP0(E3h) and GP0(E4h), and
 *   back to the whole buffer after); a textured record sets the draw mode's
 *   page as a textured primitive does, and the texture window it needs,
 *   which is put back as it was afterwards. Afterwards the drawing area
 *   and offset are the buffer's.
 *   Returns the sticky error (see jb_check), taking it: the first failure
 *   on the context since it was last taken, JB_OK if none; when it is a
 *   failure, jb_error_string gives that failure's detail afterwards (so
 *   the detail and the result returned always match). Errors of its own: jb NULL, no frame begun
 *   (JB_ERROR_INVALID_ARGUMENT, and latched).
 *
 * Capacity: a frame holds jb_config.max_primitives records; a draw that
 * needs more than are left keeps those it got (some segments of a
 * polyline, faces of a mesh, characters of a text, or none), drops the
 * rest and fails with JB_ERROR_OUT_OF_MEMORY, whose detail names
 * jb_config.max_primitives.
 *
 * Layers: jb_set_layer chooses where the 2D draws after it go,
 * JB_LAYER_OVERLAY (in front of the scene, the default, and again at each
 * jb_begin_frame) or JB_LAYER_BACKGROUND (behind it). 3D drawing always
 * goes into the scene. Errors: jb NULL, any other layer.
 */
enum { JB_LAYER_OVERLAY = 0, JB_LAYER_BACKGROUND = 1 };

JB_API jb_result JB_CALL jb_begin_frame(jb_context *jb, uint32_t clear_color);
JB_API jb_result JB_CALL jb_end_frame(jb_context *jb);
JB_API jb_result JB_CALL jb_set_layer(jb_context *jb, int layer);

/*
 * The size frames are drawn at, in 1x pixels: the frame's width and
 * height, for laying out 2D draws (positions are pixels of the frame). In
 * a frame, the size it is drawn at: a widescreen change made during it
 * applies from the next frame, as jb_set_widescreen says. Outside a frame,
 * the size the next jb_begin_frame will draw at, so a widescreen change
 * shows here at once, although the display takes it only at that frame's
 * jb_end_frame. The width is jb_config.width, or the 16:9 width while
 * widescreen is on; the height is jb_config.height. It is not the size
 * jb_frame shows, which is at the context's scale and follows a display
 * mode the program sets (GP1(08h)). width and height may be NULL. Errors:
 * jb NULL (JB_ERROR_INVALID_ARGUMENT, *width and *height 0).
 */
JB_API jb_result JB_CALL jb_frame_size(const jb_context *jb, int *width, int *height);

/* ------------------------------------------------------------------------ */
/*
 * Textures
 *
 * The friendly level's textures: the context finds room in VRAM for a
 * texture's texels and its palette, uploads them and gives back a
 * jb_texture naming where they are, ready for any call that takes one.
 *
 * Where things go (the placer). VRAM holds the display buffers, the
 * textures and their palettes, and nothing is placed over another:
 *   - The display buffers jb_begin_frame draws into are never used, whether
 *     or not the program draws frames: exactly the frame's (The frame),
 *     for the reserved size w x h (w the larger of jb_config.width and,
 *     with jb_config.widescreen, the 16:9 width), two buffers at (0, 0)
 *     and (0, h) when 2h <= 512, else at (0, 0) and (w, 0) when 2w <= 1024,
 *     else one at (0, 0). The rest of VRAM is free for textures.
 *   - Nor are the regions given to jb_vram_reserve.
 *   - A texture's texels lie within one texture page (a 4-bit texture in
 *     64 VRAM pixels from its page_x, 8-bit 128, 15-bit 256) and within
 *     rows 0..255 or 256..511, so that a primitive can reach every texel
 *     from its page: a 4-bit texture w texels wide takes (w + 3) / 4 VRAM
 *     pixels a row, 8-bit (w + 1) / 2, 15-bit w. Its u is then a multiple
 *     of 4 at 4 bits and of 2 at 8 bits.
 *   - A repeat texture's width and height are powers of two, 8 to 256,
 *     and its u and v multiples of them, which the texture window
 *     (jb_set_texture_window) needs to wrap texel coordinates within it:
 *     mask (256 - width) / 8 and offset u / 8 in x, the same in y.
 *   - A palette is one row of 16 (4-bit) or 256 (8-bit) VRAM pixels with x
 *     a multiple of 16, as a CLUT must be.
 * The search is first fit: texels top-down (row 0 downwards, each row
 * left to right), palettes column by column (x 0 rightwards in steps of
 * 16, each column from row 511 upwards). With the display buffers at the
 * left, the texels fill the page columns to their right and the palettes
 * the space below or beside the buffers, before they take the bottom of a
 * page column a 256-row texture would need. When the palette finds no
 * room around the texels' first place (they may sit on its only places),
 * every pair is tried: the palette's places in its order, each with the
 * texels' first place around it, the first pair that fits winning; so a
 * texture is refused only when no texels and palette fit together. All of
 * it depends only on the calls made: the same calls in the same order give
 * the same places on every platform. A texture freed gives its space back
 * to the textures after it.
 *
 * Texels and palettes are written with jb_vram_load's transfers, but with
 * the mask settings (GP0(E6h), jb_set_mask) off, so that each texel and
 * entry is written exactly as given: GP0(E6h) is sent with both off before
 * and with the program's settings after, when either was on (the set bit
 * would add bit 15 to whole VRAM pixels, which at 4 and 8 bits are packed
 * texels, and the check bit would keep old pixels). Texel indices are
 * packed as the GPU reads them: at 4 bits four to a VRAM pixel, the
 * leftmost in the low 4 bits; at 8 bits two, the leftmost in the low byte;
 * a row's last pixel is padded with index 0.
 *
 * Colours in VRAM (palette entries and 15-bit texels) are 15-bit: red in
 * bits 0-4, green 5-9, blue 10-14, and bit 15 the semi-transparency bit.
 * A texel or entry of 0x0000 is never drawn (transparent); one with bit 15
 * set blends when the primitive blends, and is drawn like any other when
 * it does not. So black that should show is 0x8000 (or a near black such
 * as 0x0421 when it must stay opaque under blending).
 *
 * The library's text font is a 4-bit texture placed like any other, at
 * first use. It is an original 8 x 8 bitmap font made for jitterbug, not
 * taken from any other font, under the library's licence.
 *
 * None of these calls allocates but jb_texture_load, which reads its file
 * into memory for the call: a context has room for 1024 textures (the
 * font among them, once used) from jb_create. Textures can also come from
 * .jbt files (below, after jb_palette_from_rgba).
 */

/*
 * A texture to make. texels holds width x height texels, rows top to
 * bottom with no padding: one byte a texel at 4 bits (palette indices
 * 0..15) and 8 bits (0..255), and one uint16_t at 15 bits (the 15-bit
 * colour itself); NULL makes every texel 0: at 15 bits the transparent
 * 0x0000, at 4 and 8 bits index 0, which shows palette entry 0 (transparent
 * only when that entry is 0x0000, as with a NULL palette). palette holds the
 * 16 (4-bit) or 256 (8-bit) palette entries, or is NULL for all 0x0000 (set
 * it later with jb_palette_write); 15-bit textures have none, and it is
 * ignored. repeat asks for a texture that repeats under the texture window
 * (see above); its width and height must then be powers of two, 8..256.
 * From an RGBA image (a decoded PNG): jb_palette_from_rgba turns its
 * pixels into 15-bit texels, or a palette's RGBA into entries.
 */
typedef struct jb_texture_desc {
    int width, height;        /* texels, 1..256 each */
    int depth;                /* JB_TEX_4BIT, JB_TEX_8BIT or JB_TEX_15BIT */
    const void *texels;       /* uint8_t or uint16_t, as above; NULL for 0 */
    const uint16_t *palette;  /* 16 or 256 entries; NULL for 0x0000 */
    int repeat;               /* not 0: placed so that it can repeat */
} jb_texture_desc;

/*
 * Places a texture in VRAM (see Where things go), writes its texels and
 * palette there, and fills *out: page_x, page_y, depth, clut_x and clut_y
 * (0 at 15 bits) as the console-level calls name it, u, v, width and
 * height where it lies in its page, repeat (1 or 0), id, the count of
 * textures the context has made (1 for the first, so the same calls give
 * the same ids), and owner, the context (jb_texture_destroy). Primitives
 * drawn with it from then on show it; a primitive's u from out->u to
 * out->u + width - 1 (and v likewise) covers it. A 4- or 8-bit texture is
 * followed by GP0(01h), clear cache, so that its palette is drawn even
 * where the CLUT cache held one read from the same pixels before (a
 * destroyed texture's, say).
 *
 * Errors, each with nothing placed or written and *out unchanged:
 * JB_ERROR_INVALID_ARGUMENT for jb, desc or out NULL, a size outside
 * 1..256, a depth not 4, 8 or 15, a repeat texture whose sizes are not
 * powers of two 8..256, or a 4-bit texel above 15 (the detail names its
 * position); JB_ERROR_OUT_OF_MEMORY when there is no room in VRAM for
 * the texels or the palette ("no room in VRAM for a 64 x 64 8-bit
 * texture"), when the context already holds 1024 textures, or when it has
 * made 4294967295 (every id there is).
 */
JB_API jb_result JB_CALL jb_texture_create(jb_context *jb, const jb_texture_desc *desc,
                                           jb_texture *out);

/*
 * Frees what jb_texture_create placed for texture, for later textures; the
 * pixels in VRAM stay as they are until something is written over them.
 * Draws do not check that a texture still exists: one made with a
 * destroyed texture, or a mesh that names it, draws whatever its place in
 * VRAM holds.
 * texture must be equal, field for field, to one jb_texture_create returned
 * on this context that has not been destroyed (a copy is fine). id and
 * owner tell them apart: the id is new for every texture the context
 * makes, so a copy of a destroyed texture's handle does not name a texture
 * made later in the same place; owner is the context's address, so another
 * live context's texture is never taken for one of this context's. A
 * handle names a texture only while its context lives: a context made
 * after jb_destroy at the same address, with the same calls, would take
 * the old context's handles for its own. (Ids are the same from run to
 * run; owner is not.)
 * Errors: JB_ERROR_INVALID_ARGUMENT for jb or texture NULL, or a texture
 * that is not such a one (made by hand, destroyed already, from another
 * context, or the library's font).
 */
JB_API jb_result JB_CALL jb_texture_destroy(jb_context *jb, const jb_texture *texture);

/*
 * Writes count palette entries of texture (4- or 8-bit, one
 * jb_texture_create returned, as jb_texture_destroy takes it) from entry
 * first (with the mask settings off, as jb_texture_create writes them),
 * and then sends GP0(01h), clear
 * cache. The clear is needed for the new colours to show: the GPU keeps the
 * palette it last drew with in its CLUT cache, and a primitive with the
 * same CLUT would go on drawing with the cached, old colours (see
 * jb_vram_load). first 0..entries-1 and count 0..entries-first, entries
 * 16 or 256; count 0 does nothing.
 * Errors: JB_ERROR_INVALID_ARGUMENT for jb or texture NULL, colors NULL
 * with count above 0, a texture that is not one of the context's (or the
 * library's font), a 15-bit one, or first or count out of range.
 */
JB_API jb_result JB_CALL jb_palette_write(jb_context *jb, const jb_texture *texture, int first,
                                          int count, const uint16_t *colors);

/*
 * Writes the w x h texels at (x, y) within texture (one jb_texture_create
 * returned, as jb_texture_destroy takes it), in jb_texture_desc's texel
 * format, rows top to bottom with no padding; x 0..width-1, w
 * 1..width-x, and y, h likewise. Texels that share a VRAM pixel with the
 * rectangle but lie outside it keep their values (the pixel is read back
 * first). Written with the mask settings off, as jb_texture_create writes
 * them.
 * Errors: JB_ERROR_INVALID_ARGUMENT for jb, texture or texels NULL, a
 * texture that is not one of the context's (or the library's font), the
 * rectangle out of range, or a 4-bit texel above 15.
 */
JB_API jb_result JB_CALL jb_texture_write(jb_context *jb, const jb_texture *texture, int x, int y,
                                          int w, int h, const void *texels);

/*
 * Keeps the placer out of the rectangle at (x, y), w x h VRAM pixels, for
 * the rest of the context's life: for VRAM the program manages itself
 * (its own textures loaded with jb_vram_load, a render target). x
 * 0..1023, y 0..511, w 1..1024-x, h 1..512-y (it does not wrap). It may
 * overlap the display buffers and other reserved regions. It writes no
 * pixel.
 * Errors: JB_ERROR_INVALID_ARGUMENT for jb NULL, an argument out of range,
 * or a rectangle that overlaps a texture's texels or palette already
 * placed (the detail names it); nothing is reserved then.
 */
JB_API jb_result JB_CALL jb_vram_reserve(jb_context *jb, int x, int y, int w, int h);

/*
 * 15-bit colours from count RGBA colours (4 bytes each, R, G, B, A, 0..255),
 * for a palette or for 15-bit texels; rgba and out may not overlap. Each
 * channel keeps its top 5 bits (c >> 3), as a fill does. Alpha:
 *   0         0x0000, transparent (whatever the colour)
 *   1..127    the colour with bit 15: it blends when the primitive blends
 *   128..255  the colour without bit 15: opaque; but a colour that is 0 in
 *             15 bits (black) becomes 0x8000, since 0x0000 would be
 *             transparent (0x8000 blends when the primitive blends)
 * Needs no context. Errors: JB_ERROR_INVALID_ARGUMENT for rgba or out NULL
 * with count above 0.
 */
JB_API jb_result JB_CALL jb_palette_from_rgba(const uint8_t *rgba, size_t count, uint16_t *out);

/*
 * Texture files: .jbt, as tools/jb-tex writes them from a PNG, one texture
 * as jb_texture_desc takes it (its size, depth, texels and repeat flag)
 * with one or more palettes at 4 and 8 bits; docs/formats.md gives the
 * format byte for byte. The loaders read untrusted input: a file that is
 * not exactly a valid .jbt (truncated, longer than its header says, sizes
 * or offsets that do not fit the file, overlapping sections, a field out
 * of range, a 4-bit texel above 15, a version other than 1) is refused
 * with JB_ERROR_INVALID_ARGUMENT and a detail (jb_error_string), with
 * nothing placed or written and *out (or *desc) unchanged.
 *
 * jb_texture_parse: checks the size bytes at data as a .jbt and fills
 *   *desc for jb_texture_create, its texels and palette pointing into data
 *   (which must then stay as it is while desc is used), and *palettes
 *   (palettes not NULL) with the file's count of palettes: 0 at 15 bits,
 *   else 1 or more, one after another, so palette k (k from 0) is the
 *   entries (16 or 256) from desc->palette + k * entries; desc->palette is
 *   the first. The other palettes are for jb_palette_write, as frames of
 *   palette animation. It places nothing and needs no memory. data must be
 *   aligned to 2 bytes (as memory from malloc is), since desc points into
 *   it as uint16_t; jb_texture_load_mem takes data at any address.
 *   Errors: as above, and jb NULL, desc NULL, data NULL or not aligned to
 *   2 bytes.
 * jb_texture_load_mem: the same check, then jb_texture_create with the
 *   file's texels, its first palette and its repeat flag: the same places,
 *   VRAM, *out and errors as jb_texture_create would give for the desc that
 *   jb_texture_parse fills (its errors named jb_texture_load_mem). It
 *   allocates nothing. Errors: as above and as jb_texture_create's, and
 *   out NULL.
 * jb_texture_load: jb_texture_load_mem on the file at path, read whole
 *   into memory from the context's allocator first (freed before it
 *   returns). Errors: as jb_texture_load_mem's (named jb_texture_load); a
 *   path NULL, or a file that cannot be opened or read or is larger than
 *   64 MB, is JB_ERROR_INVALID_ARGUMENT, and no memory to read it into
 *   JB_ERROR_OUT_OF_MEMORY.
 */
JB_API jb_result JB_CALL jb_texture_parse(jb_context *jb, const void *data, size_t size,
                                          jb_texture_desc *desc, int *palettes);
JB_API jb_result JB_CALL jb_texture_load_mem(jb_context *jb, const void *data, size_t size,
                                             jb_texture *out);
JB_API jb_result JB_CALL jb_texture_load(jb_context *jb, const char *path, jb_texture *out);

/* ------------------------------------------------------------------------ */
/*
 * 2D drawing
 *
 * The structs of Drawing, recorded into the frame's current layer and
 * drawn at jb_end_frame, with their meaning there: so a quad's vertices go
 * in the console's Z (jb_poly: top left, top right, bottom left, bottom
 * right), not round it as a mesh face's do (jb_mesh_face); a textured
 * one's u and v are texels of the page, as the console's are, so for a
 * texture from jb_texture_create add its u and v (jb_sprite counts from
 * the texture's corner itself); and colours are the console's, so 0 is
 * black, and JB_NEUTRAL (or raw) shows texels as they are. Positions are
 * pixels of the frame, (0, 0) its top-left, and any int: what the console
 * would refuse or not draw is clipped instead.
 *   - A primitive within the console's limits (positions -1024..1023, a
 *     polygon's triangles and a line no more than 1023 x 511 pixels across)
 *     is recorded as it is, and draws exactly the pixels the jb_prim_*
 *     call would draw in the buffer, at any scale and thread count, with
 *     three exceptions, all from the friendly level's vertices being its
 *     own rather than matched with the GTE's projections
 *     (jb_config.perspective_correct): precise vertices never move it; it
 *     is never drawn perspective-correctly, as 2D vertices have no depth,
 *     even where the jb_prim_* call at the same positions finds GTE
 *     depths for them; and a textured one draws with its texture's window
 *     (below), not the window the console level set
 *     (jb_set_texture_window), which jb_end_frame puts back afterwards.
 *   - A polygon that can draw no pixel of the frame (judged exactly, by
 *     its triangles, at 1x and in the scaled picture), or that has no
 *     area, is dropped, with JB_OK, and takes no record; so is a line
 *     whose pixels' bounds miss the frame (its ends' pixels at 1x, a pixel
 *     beyond its ends' positions in the scaled picture: a diagonal line
 *     whose bounds meet the frame, though none of its pixels does, still
 *     takes one).
 *   - One beyond the limits is clipped and cut into pieces the console
 *     draws. A rectangle is clipped to the frame exactly: the pixels drawn
 *     and their texels are those of the whole rectangle. A line is
 *     clipped to the frame (and a few pixels around it), and is always one
 *     piece. A polygon (a quad as its two triangles, v0 v1 v2 and v1 v2
 *     v3, unless both fit) is clipped to a rectangle around the frame as
 *     large as the console's limits allow (1023 x 511, the frame in its
 *     middle; around each half of a frame more than 511 pixels high, each
 *     half then drawn with the drawing area set to it), and drawn as
 *     triangles of what is left: new vertices lie only on that
 *     rectangle's edges, outside the frame where there is room. An edge
 *     within the console's limits is drawn whole, exactly as the console
 *     draws it, even where it leaves the rectangle. Colours and texture
 *     coordinates are interpolated linearly in screen space at the new
 *     vertices, so a clipped polygon looks as the console would draw it
 *     up to rounding: at 1x an edge beyond the limits can move by up to
 *     half a pixel near where it leaves the rectangle, and colours and
 *     texels step a little differently; texture coordinates are whole
 *     texels, so a texture stretched over many pixels shows its rounding
 *     (by up to half a texel). (Where depths are known, as for 3D
 *     drawing, new vertices also carry their attributes interpolated
 *     perspective-correctly, which the scaled picture uses when
 *     perspective_correct is on at jb_end_frame. The separate exact 1x
 *     pass uses the linear ones.) No pixel of one primitive is drawn
 *     twice, unless its own triangles overlap: a crossed or concave quad
 *     whose two triangles overlap draws twice where they do, as
 *     jb_prim_poly draws it. Pieces leave no gaps, also where separate
 *     draws share an edge exactly (one of them cut, the other not, or
 *     both): an edge within the limits is drawn whole by both, and one
 *     beyond them is cut at the same points by both. Where a polygon is
 *     less than about a pixel wide where it leaves the rectangle, rounding
 *     can leave some of its pixels out, or draw a few of its neighbour's.
 *     In a frame 1024 pixels wide no polygon reaches the last column: the
 *     console's positions end at 1023 and its fill rule leaves a polygon's
 *     right edge undrawn (lines and rectangles reach it).
 * Everything else is as jb_prim_* says (blend modes, textures, raw,
 * dithering), and so are the errors, without the range rule for positions:
 * JB_ERROR_INVALID_ARGUMENT for jb or the struct NULL, no frame begun, a
 * value no primitive can have (vertices not 3 or 4, a blend mode, a
 * texture field, a colour above 0xFFFFFF, a texel coordinate outside
 * 0..255, a rectangle's w or h below 0, a polyline's v NULL or count below
 * 2), with nothing recorded; JB_ERROR_OUT_OF_MEMORY with the frame full
 * (Capacity).
 * Each call copies the struct and its texture. The texture window: a
 * textured primitive is drawn with no texture window, whatever the
 * console level set, except with a repeat texture (jb_texture_create):
 * then with the window that tiles it (Textures), so that texel
 * coordinates anywhere in 0..255 repeat the texture, the tile from the
 * page's (0, 0). A rectangle's flips apply only when it is textured.
 */
JB_API jb_result JB_CALL jb_draw_poly(jb_context *jb, const jb_poly *poly);
JB_API jb_result JB_CALL jb_draw_line(jb_context *jb, const jb_line *line);
JB_API jb_result JB_CALL jb_draw_polyline(jb_context *jb, const jb_polyline *line);
JB_API jb_result JB_CALL jb_draw_rect(jb_context *jb, const jb_rect *rect);

/* ------------------------------------------------------------------------ */
/*
 * Sprites and text
 *
 * 2D draws of textures and of the library's font, recorded into the
 * frame's current layer (jb_set_layer) as the 2D drawing calls are, with
 * their positions in pixels of the frame (any int), clipped the same way,
 * and drawn at jb_end_frame. Errors outside a frame and the frame being
 * full are as for 2D drawing, and every failure is latched (jb_check).
 */

/*
 * A sprite: the source, src_w x src_h texels at (u, v) within texture,
 * shown w x h pixels at (x, y) of the frame.
 *   - Sizes: src_w, src_h 0 are the rest of the texture from (u, v) (as
 *     jb_billboard's tw, th), and w, h 0 the source's size, 1:1. So
 *     {texture, x, y} draws the whole texture 1:1; w, h alone scale it;
 *     src_w, src_h alone pick a frame of a sheet 1:1; all four scale that
 *     frame. A size of 0 is never empty: a sprite shrinking to nothing
 *     must not be drawn at 0.
 *   - The source lies within the texture: u 0..width-1, src_w
 *     0..width-u, and v, src_h likewise. For a repeat texture it may run on
 *     past the texture's edge to the page's last texel, src_w up to 256 -
 *     u and src_h up to 256 - v: the texture repeats.
 *   - The texture's own u, v are 0..255 and its width and height 0..256,
 *     the rectangle within its page; a texture made by hand with width or
 *     height 0 is taken as its page from its u, v. A repeat texture, made
 *     by hand too, needs power-of-two sizes 8..256 with u and v multiples of
 *     them, as jb_texture_create makes it (the texture window can wrap no
 *     other).
 *   - tint is the primitive colour (JB_RGB), 0 for JB_NEUTRAL, the texels
 *     as they are, and JB_TINT_BLACK for black; raw ignores it. blend is
 *     JB_BLEND_*: texels with bit 15 blend, as on the console (opaque ones
 *     never do: jb_palette_from_rgba gives bit 15 to alpha 1..127). flip_x, flip_y (any value but 0) mirror it.
 * 1:1 it is drawn as a textured rectangle: exactly what jb_prim_rect draws
 * with the same texture, colour, blend mode, raw and flips at (x, y), w x
 * h, u = texture->u + u and v = texture->v + v (with flip_x, u + src_w - 2,
 * and with flip_y, v + src_h - 1: a mirrored rectangle starts from texel
 * u + 1 in x and from v in y, so the sprite shows the same texels
 * mirrored); not dithered.
 * Scaled, it is a textured quad from (x, y) to (x + w, y + h), its corners
 * carrying the source's first and last texels (u and u + src_w - 1, and
 * v likewise; swapped when flipped), so that no pixel takes a texel past
 * the source; the GPU steps between them as it does over any quad, with
 * its uneven steps, and dithers it when it is modulated and dithering is
 * on.
 * Errors (JB_ERROR_INVALID_ARGUMENT, nothing recorded): jb, sprite or
 * texture NULL, no frame begun, a texture field out of range, a
 * texture whose u, v and size leave its page, a repeat texture the window
 * cannot wrap (above), u or v outside the texture,
 * a source size outside its range, w or h negative, tint above 0xFFFFFF
 * but JB_TINT_BLACK (unless raw), a blend mode not JB_BLEND_*. The frame full:
 * JB_ERROR_OUT_OF_MEMORY.
 */
typedef struct jb_sprite {
    const jb_texture *texture; /* copied when recorded */
    int x, y;                  /* the top-left pixel, any int */
    int w, h;                  /* pixels; 0 the source's size */
    int u, v;                  /* the source's top-left texel within the texture */
    uint32_t tint;             /* JB_RGB; 0 for JB_NEUTRAL; or JB_TINT_BLACK */
    int blend;                 /* JB_BLEND_* */
    int flip_x, flip_y;        /* mirrored, any value but 0 */
    int raw;                   /* texels as they are, without tint */
    int src_w, src_h;          /* texels shown; 0 the rest of the texture */
} jb_sprite;

JB_API jb_result JB_CALL jb_draw_sprite(jb_context *jb, const jb_sprite *sprite);

/*
 * Text in the library's font (Textures: an original 8 x 8 bitmap font),
 * its first character's cell's top-left at (x, y). Each character takes an
 * 8 x 8 cell and moves on 8 pixels; the glyphs leave the cell's right
 * column empty, so characters never touch, but lines are 8 pixels apart
 * and the cell's rows are all used (capitals from the top row, descenders
 * to the bottom one), so a descender can touch a capital on the line
 * below. '\n' starts a new line at x, 8 pixels down. A space draws
 * nothing. Every other byte outside 32..126 (other control characters,
 * and bytes 127-255, so UTF-8 beyond ASCII) is drawn as '?'.
 * color (JB_RGB) is the colour the text shows: each channel's top 5 bits,
 * as a fill of that colour gives (a glyph's texels are 16 in each 5-bit
 * channel, drawn modulated by the colour: 16 x c / 128 is c >> 3), on a
 * cell that is otherwise transparent. Each character that shows is one 8 x 8 textured
 * rectangle,
 * not dithered, clipped exactly at the frame's edges.
 * jb_draw_text draws it opaque. jb_draw_text_blended blends it with blend
 * (JB_BLEND_*: JB_BLEND_NONE is jb_draw_text), the glyphs' texels having
 * the semi-transparency bit (the font's second palette).
 * A character shows when a set texel of its glyph lands in the frame; one
 * that does not (a space, a cell off the frame, or one whose part in the
 * frame is blank) records nothing. The first character a context draws
 * that shows places the font in VRAM for the rest of its life: a 128 x 48 4-bit texture and two 16-entry palettes (side by side
 * when they fit, else apart), written at once, outside the display
 * buffers. Text that shows nothing places nothing.
 * Errors: JB_ERROR_INVALID_ARGUMENT for jb or text NULL, no frame begun,
 * color above 0xFFFFFF, a blend mode not JB_BLEND_*, with nothing
 * recorded; JB_ERROR_OUT_OF_MEMORY, with nothing recorded and the font not
 * placed, when the font finds no room in VRAM, or no place in the table of
 * textures (jb_texture_create's limits: 1024 textures held at once, and
 * the count of ids), or when the frame is full before its first character
 * shows; and JB_ERROR_OUT_OF_MEMORY when the frame fills later (the
 * characters that did not fit are dropped).
 */
JB_API jb_result JB_CALL jb_draw_text(jb_context *jb, int x, int y, uint32_t color,
                                      const char *text);
JB_API jb_result JB_CALL jb_draw_text_blended(jb_context *jb, int x, int y, uint32_t color,
                                              int blend, const char *text);

/*
 * The size text takes when drawn (above), in pixels: width 8 x the longest
 * line's characters, height 8 x the lines (one more than the '\n's; a text
 * ending in '\n' has an empty last line), 0 x 0 for "". Needs no context.
 * width and height may be NULL. JB_ERROR_INVALID_ARGUMENT, with both sizes
 * 0, for text NULL, or a text whose width or height (asked for or not)
 * would pass the largest int.
 */
JB_API jb_result JB_CALL jb_text_size(const char *text, int *width, int *height);

/* ------------------------------------------------------------------------ */
/*
 * Scene geometry
 *
 * The friendly level's 3D maths and its scene state: float vectors and
 * matrices, a camera, lights and fog, and the mesh a frame draws.
 *
 * The world is right-handed with y up (glTF's convention), and in view
 * space the camera looks down -z with y up; the library turns that into
 * the console's screen, y down. Distances are in world units, the units of
 * a model's positions after its model matrix.
 *
 * Determinism: the float maths here, and the float geometry path, give the
 * same bits on every machine and compiler the library is checked on. They
 * use only + - x / and sqrtf (each correctly rounded in IEEE arithmetic),
 * the library is built with no contraction into fused multiply-adds
 * (-ffp-contract=off) and refuses to build where float expressions are
 * evaluated at a wider precision (FLT_EVAL_METHOD not 0) or float and
 * double are not IEEE binary32 and binary64, and nothing calls the C
 * library's sin, cos or tan, whose results differ between platforms. The
 * guarantee assumes the floating-point environment a C program starts
 * with: rounding to nearest, ties to even, and subnormal numbers kept (not
 * flushed to zero). A program that changes the rounding mode (fesetround)
 * or turns on flush-to-zero while it calls the library gets results that
 * may differ in the last bit. It covers the results the calls document;
 * the one NaN they return is the canonical one (below).
 */

/* A point or direction. */
typedef struct jb_vec3 {
    float x, y, z;
} jb_vec3;

/*
 * A 4 x 4 matrix, column-major as in OpenGL and glTF: element (row r,
 * column c) is m[c * 4 + r]. Points are column vectors, p' = M p, so the
 * translation is m[12], m[13], m[14], and jb_mat4_mul(a, b) applies b
 * first, then a.
 */
typedef struct jb_mat4 {
    float m[16];
} jb_mat4;

/*
 * jb_sinf, jb_cosf, jb_tanf: of x in radians, within one unit in the last
 * place (nearly always the correctly rounded float) for every finite x: x
 * is reduced by multiples of pi/2 (with a three-part constant below 2^23,
 * and exactly from the bits of 2/pi above), then a polynomial is evaluated
 * in double precision. Infinite or NaN x gives NaN, always the same one
 * (bits 0x7FC00000: quiet, positive, payload 0), whatever the hardware
 * would make.
 */
JB_API float JB_CALL jb_sinf(float x);
JB_API float JB_CALL jb_cosf(float x);
JB_API float JB_CALL jb_tanf(float x);

/*
 * jb_vec3_dot, jb_vec3_cross: the dot and cross products (right-handed:
 * x cross y is z). jb_vec3_normalize: v scaled to length 1 (divided by
 * sqrtf of the dot product; first by its largest component when the dot
 * product would overflow or underflow, so very long and very short
 * vectors work too); a zero vector, or one with an infinite or NaN
 * component, comes back as it was.
 */
JB_API float JB_CALL jb_vec3_dot(jb_vec3 a, jb_vec3 b);
JB_API jb_vec3 JB_CALL jb_vec3_cross(jb_vec3 a, jb_vec3 b);
JB_API jb_vec3 JB_CALL jb_vec3_normalize(jb_vec3 v);

/*
 * Matrices. Angles are in radians; a positive one turns anticlockwise
 * looking from the positive axis towards the origin (the right-hand rule).
 *
 * jb_mat4_identity, jb_mat4_translate, jb_mat4_scale, jb_mat4_rotate_x,
 * jb_mat4_rotate_y, jb_mat4_rotate_z: those transforms.
 * jb_mat4_mul: a x b; NULL stands for the identity.
 * jb_mat4_trs: translate(t) x rotate_z(r.z) x rotate_y(r.y) x rotate_x(r.x)
 *   x scale(s): scaled, turned about x, then y, then z, then moved by t.
 * jb_mat4_look_at: the view matrix of a camera at eye looking at target
 *   with up as its up direction: world to view space, where the camera is
 *   at the origin looking down -z, y up. eye equal to target, a
 *   difference target - eye that overflows, or up parallel to the view
 *   direction (judged in double from the values given, so exactly parallel
 *   directions are found so: an angle below about 1e-6 radians), gives the
 *   identity.
 * jb_mat4_transform_point: m x (p, 1), the w row ignored. m NULL is the
 *   identity.
 */
JB_API jb_mat4 JB_CALL jb_mat4_identity(void);
JB_API jb_mat4 JB_CALL jb_mat4_translate(float x, float y, float z);
JB_API jb_mat4 JB_CALL jb_mat4_scale(float x, float y, float z);
JB_API jb_mat4 JB_CALL jb_mat4_rotate_x(float radians);
JB_API jb_mat4 JB_CALL jb_mat4_rotate_y(float radians);
JB_API jb_mat4 JB_CALL jb_mat4_rotate_z(float radians);
JB_API jb_mat4 JB_CALL jb_mat4_mul(const jb_mat4 *a, const jb_mat4 *b);
JB_API jb_mat4 JB_CALL jb_mat4_trs(jb_vec3 t, jb_vec3 r, jb_vec3 s);
JB_API jb_mat4 JB_CALL jb_mat4_look_at(jb_vec3 eye, jb_vec3 target, jb_vec3 up);
JB_API jb_vec3 JB_CALL jb_mat4_transform_point(const jb_mat4 *m, jb_vec3 p);

/*
 * The camera: where it is (eye), what it looks at (target; with eye, both
 * all zero is the default view, from the origin down -z) and which way
 * is up (up; all zero is +y), its vertical field of view in degrees (fov_y,
 * more than 0 and less than 180; 0 is 60), and the distances of its near
 * and far planes in world units (z_near and z_far, 0 < z_near < z_far; 0
 * for either is its default, 32 and 4096). Nothing nearer than z_near or
 * farther than z_far is drawn; faces that cross those planes are cut at
 * them (at the planes' exact depths, not rounded). projection, when not 0,
 * is the distance of the projection plane in pixels (the GTE's H, as
 * console code sets it: 256 is a common choice for a 240-line display) and
 * takes the place of fov_y. The horizontal extent follows from the
 * display's size, with square pixels. So a camera all zero is the default
 * one, and {.projection = 256} that camera with H 256. The defaults suit
 * the console's own units, objects tens to hundreds of units across (a
 * mesh's int16 positions, as first-light's 256-unit cube); a scene in
 * metres needs a model matrix that scales it up, or z_near and z_far of
 * its own. Settings that apply
 * from the next 3D draw on.
 */
typedef struct jb_camera {
    jb_vec3 eye, target, up;
    float fov_y;
    float z_near, z_far;
    float projection;
} jb_camera;

/*
 * Sets the camera (NULL: the default, which is also a new context's: at
 * the origin looking down -z, y up, 60 degrees, near 32, far 4096).
 * Errors: jb NULL; a value that is not finite; fov_y outside 0..180 (or
 * 180 itself); projection negative; z_near negative, z_far negative, or
 * z_far not more than z_near once the defaults are applied; eye equal to
 * target (but for both all zero, the default view), or so far from it
 * that the difference is not finite; up
 * parallel to the view direction (judged from the values given; any
 * length of up works); a view matrix that is not finite in float (an eye
 * too far from the origin). Nothing changes on an error. A field of view
 * so narrow that its tangent is 0 in float (below about 1e-37 degrees) is
 * refused by the 3D draws, as is, in the GTE path, one whose H is outside
 * 1..65535.
 *
 * In the GTE geometry path (jb_set_geometry) depths are the GTE's own: the
 * camera's view space is scaled by a power of two, the largest that puts
 * z_far at 32767 GTE units or less (4 for the default 4096), and since
 * the GTE's divide overflows at a depth of H / 2 or less (H, the distance
 * of the projection plane in pixels, is 208 for a 240-line display at 60
 * degrees), the near plane there is at depth H / 2 + 1 when z_near would
 * be nearer. For the default camera that is 105 GTE units, 26.25 world
 * units, nearer than its z_near of 32, so z_near holds; a z_near of 10
 * would draw from 26.25 on. The GTE path draws while its near plane is
 * nearer than the far one by any amount (planes within one integer GTE
 * depth draw at that depth); a z_far at H / 2 + 1 GTE units or nearer
 * leaves it none, and its 3D draws are refused. The float path clips at
 * z_near as given, but whenever the GTE path can draw, both paths sort
 * over the same depths (from the GTE path's near plane to the far one,
 * however close), so switching paths within a frame keeps the order.
 */
JB_API jb_result JB_CALL jb_set_camera(jb_context *jb, const jb_camera *camera);

/*
 * Lights for 3D drawing: an ambient light and up to three directional
 * ones, in world space, kept by the context until changed. The lit
 * colour of a vertex is its material colour times the light reaching it:
 * the ambient plus, for each light, its colour times the cosine of the
 * angle between the vertex normal and the direction the light comes from
 * (none from behind). Light colours are JB_RGB values in which 255 is a
 * level of 1.0, and a level of 1.0 leaves a colour unchanged, so a
 * material colour of JB_RGB(128, 128, 128) lit by a white light straight
 * on, with no ambient, draws its texels unchanged; brighter light (up to
 * the console's 2x, more saturating) brightens them. A new context has
 * ambient JB_RGB(255, 255, 255) and no light on, so lit meshes show their
 * colours unchanged until lights are set; lower the ambient when turning
 * lights on, or they add to its full level.
 *
 * jb_set_ambient: the ambient light's colour. Errors: jb NULL, color above
 *   0xFFFFFF.
 * jb_set_light: light index (0, 1 or 2): direction is the way its light
 *   travels in world space (so a light with direction (0, -1, 0) shines
 *   down from above; jb_gte_lamp takes the same convention), any length
 *   but 0. intensity scales its colour: 0 is 1.0, and up to 7.99 (the
 *   GTE's largest light level for a channel of 255), so a light can be
 *   brighter than white, as console lights often were (1.6 times full with
 *   a material of JB_RGB(128, 128, 128) shows texels 1.6 times as bright).
 *   light NULL, or its color 0, turns the light off (so a light fades out
 *   by its colour: an intensity falling to 0 is 1.0 there). Errors: jb
 *   NULL; index
 *   outside 0..2; color above 0xFFFFFF; for a light that is on, a direction
 *   that is 0 or not finite, or intensity not finite or outside 0..7.99.
 *
 * The GTE path lights with the GTE's NC* commands and its own light matrix
 * for each object (jb_gte_set_light_directions); an object's model matrix
 * is taken as a rotation and a scale, and its normals are turned by the
 * rotation alone, so a non-uniform scale does not bend them.
 */
typedef struct jb_light {
    jb_vec3 direction;
    uint32_t color;
    float intensity;
} jb_light;

JB_API jb_result JB_CALL jb_set_ambient(jb_context *jb, uint32_t color);
JB_API jb_result JB_CALL jb_set_light(jb_context *jb, int index, const jb_light *light);

/*
 * Fog, the console's depth cue: from distance start in front of the camera
 * (world units, along its view direction) the colour of 3D draws moves
 * towards color (JB_RGB), and it is color from distance end on. The amount
 * is linear in 1 / depth, as the GTE's depth cue is: (1/start - 1/z) /
 * (1/start - 1/end). end 0 turns fog off (the default), whatever start and
 * color. Errors: jb NULL; color above 0xFFFFFF; for fog on, start and end
 * not finite or not 0 < start < end. In the GTE path the depth cue's
 * registers limit how sharp fog can be. With zn and zf the start and end
 * in GTE units (world units times the camera's scale) and H the
 * projection distance the GTE is given: DQA = -256 zn zf / ((zf - zn) H)
 * must round into 16 bits, so zn zf / (zf - zn) at most about 128 H, and
 * DQB = 2^24 zf / (zf - zn) into 32 bits, so zf / (zf - zn) below 128 (end
 * at least about 1.008 x start). Fog beyond either is refused, with a
 * detail naming DQA and DQB, by the 3D draws when they make the registers.
 * For the default camera (scale 4, H 208), fog ending at the far plane,
 * 4096, can start up to about 2500.
 */
JB_API jb_result JB_CALL jb_set_fog(jb_context *jb, uint32_t color, float start, float end);

/*
 * The 3D geometry path, for every 3D draw from the next on:
 *   JB_GEOMETRY_GTE (the default): the model and view matrices are
 *     multiplied in float and turned into the GTE's registers (a 4.12
 *     rotation with the scale folded in, a 32-bit translation, H from the
 *     field of view and the display height, the screen centre, the
 *     ordering-table scale, the light matrix in the object's space, the
 *     depth cue), and every vertex goes through the GTE's own arithmetic
 *     (RTPT and RTPS, NCLIP, AVSZ3 and AVSZ4, the NC* lighting), on a GTE
 *     inside the context kept for this alone: the registers jb_gte_* use
 *     are never touched. A face that needs no clipping gives exactly the
 *     screen positions, colours and depth order that console code would
 *     get from those registers. The console's look, its jitter and its
 *     limits included.
 *   JB_GEOMETRY_FLOAT: the same matrices, with projection, lighting and
 *     depth in float, rounded to the same screen formats at the end.
 * Errors: jb NULL; mode not one of the two.
 * jb_set_geometry is declared with the other options, under Contexts.
 */

/*
 * The projection of 3D drawing, for a host that draws geometry of its own
 * to meet jitterbug's (such as depth-tested against jb_frame_depth): the
 * ideal projection the 3D draws use, where they put a world point on the
 * frame jb_frame shows and at what depth before their vertices are
 * rounded (below), so that the host need not copy these rules. It is the
 * friendly level's; console code that projects with the GTE itself has
 * its own registers' H, OFX and OFY.
 *
 * jb_frame_projection fills *out for the 3D draws as the context would
 * make them at the call:
 *   view: world to view space, jb_mat4_look_at of the camera (x right, y
 *     up, looking down -z): a point's view depth d is -z, positive in
 *     front.
 *   camera: the camera as jb_set_camera keeps it, every default applied.
 *   geometry: the path, JB_GEOMETRY_GTE or JB_GEOMETRY_FLOAT
 *     (jb_set_geometry).
 *   width, height: the frame in 1x pixels, as jb_frame_size gives them.
 *   scale: the context's (jb_set_scale). frame_width, frame_height:
 *     width x scale and height x scale, the size jb_frame shows the frame
 *     at.
 *   subpixel: 1 when that frame draws vertices at sub-pixel positions
 *     (precise_vertices on and scale above 1), else 0 (below).
 *   h: the projection distance in 1x pixels that the path projects with:
 *     the camera's projection, or height / 2 / tan(fov_y / 2) (in float
 *     with jb_tanf, and in double where that overflows float); on the GTE
 *     path rounded to a whole number, halves away from zero (the GTE's H
 *     register).
 *   center_x, center_y: the centre of the screen, width / 2 and height /
 *     2 (the GTE's OFX and OFY). A point at view-space (x, y, -d) is at
 *     the 1x position
 *         px = center_x + h x / d,    py = center_y - h y / d
 *     from the frame's top-left corner, y down, where the GPU samples 1x
 *     pixel (X, Y) at (X, Y) and, at scale N, frame pixel (X, Y) at (X / N,
 *     Y / N): a pixel is drawn where its sample is inside a polygon.
 *   pixel_offset: 0.5, the half pixel between those samples and a host's
 *     pixel centres (OpenGL, Vulkan, Direct3D 10 on and Metal sample frame
 *     pixel (X, Y) at (X + 0.5, Y + 0.5)): a point at 1x position (px, py)
 *     has the window position (scale px + pixel_offset, scale py +
 *     pixel_offset) in jb_frame's pixels, y down, and so lies on the
 *     host's pixel centres where it lies on jitterbug's samples.
 *   clip_near, clip_far: the planes the path clips at, in world units:
 *     the far one z_far; the near one on the float path z_near x
 *     gte_scale as float has it (rounded, which changes it only where
 *     that product is subnormal) divided by gte_scale, and on the GTE path
 *     max(z_near, (floor(h / 2) + 1) / gte_scale), where the GTE's divide
 *     no longer overflows (jb_set_camera).
 *   gte_scale: GTE units a world unit, a power of two (jb_set_camera): the
 *     unit of the depths 3D drawing sorts by, and on the GTE path of its
 *     vertices' depths (SZ).
 *   proj, proj_zo: view to clip space, as jb_mat4 (column-major, p' = M
 *     p), so that proj x view takes a world point to clip space, x right
 *     and y up (the frame's top row at NDC y 1), w the view depth d:
 *         proj (NDC z -1..1, OpenGL)     proj_zo (NDC z 0..1)
 *         m[0]  = 2 h / width            the same
 *         m[5]  = 2 h / height           the same
 *         m[8]  = -1 / frame_width       the same
 *         m[9]  = 1 / frame_height       the same
 *         m[10] = -(f + n) / (f - n)     -f / (f - n)
 *         m[11] = -1                     -1
 *         m[14] = -2 f n / (f - n)       -f n / (f - n)
 *     the rest 0, n and f clip_near and clip_far (each element computed
 *     in double, then rounded to float). m[8] and m[9] are the half pixel:
 *     with a viewport of the whole frame_width x frame_height frame, a
 *     point lands at the window position above, its top row the frame's
 *     top row (in OpenGL the image is then shown with row 0 of jb_frame at
 *     the top, as jitterbug's frame is; in Vulkan, whose NDC y points
 *     down, give the viewport a negative height, or negate m[1], m[5],
 *     m[9] and m[13]). A host that wants other planes puts its own n and
 *     f into m[10] and m[14].
 *
 * Depths. Clip w is the view depth d in world units, the units
 * jb_frame_depth gives the friendly level's 3D drawing in. To depth-test
 * its geometry against the frame, a host writes for each jb_frame_depth
 * value d the window depth (depth range 0..1) its own geometry would have
 * at d through the same matrix, from that matrix's float m[10] and m[14]
 * (the coefficients the host's geometry is projected with, so that equal
 * depths meet in exact arithmetic; a GPU's own arithmetic and its depth
 * buffer's rounding can still turn near ties either way):
 *   - d +INFINITY (nothing with a depth there) or beyond the far plane: 1;
 *   - d 0.0f (in front of everything: the overlay's 2D draws, a HUD): 0;
 *   - else, through proj, 0.5 (m[14] / d - m[10]) + 0.5; through proj_zo,
 *     m[14] / d - m[10] (both f (d - n) / ((f - n) d) but for rounding),
 *     held to 0..1.
 * Under a LEQUAL depth test a host fragment whose stored depth is 0 (at
 * the near plane, or rounded or held to 0 by the GPU) draws over the
 * HUD's 0; use LESS where the HUD must win every tie. The matrices map
 * clip_near to window depth 0 and clip_far to 1 within 1/4096 once
 * rounded to float, and their x and y scales are within 1/256 of a frame
 * pixel of the exact ones across the frame (else the call fails, below).
 *
 * The projection is ideal; jitterbug's vertices are rounded (3D drawing
 * has the details), so a host's point lands on the same pixel centres as
 * jitterbug's vertex only to within that rounding. A vertex of a mesh's
 * face or a 3D line (its own, or where clipping cut it):
 *   - With subpixel 1, it is drawn at its projected 1x position rounded
 *     to 1/256 of a pixel (halves away from zero on the float path, up on
 *     the GTE path): on the float path its view position (transformed in
 *     float) projected as above in double; on the GTE path the projection
 *     with this h of the vertex as the GTE's registers carry it (the view
 *     matrix times the model matrix, view x model, times gte_scale, as a
 *     4.12 rotation and a whole-unit translation, the mesh's coordinates
 *     times a power of two), or the GTE's own result (to 1/256 of its
 *     16.16 sum) where that is more than a pixel away or the GTE
 *     saturated.
 *   - With subpixel 0 (and in the separate exact 1x pass), at whole 1x pixels:
 *     on the float path the floor of that rounded position, so geometry
 *     lies from 1/512 of a 1x pixel right of and below the projection to
 *     one 1x pixel (scale frame pixels) left of and above it; on the GTE
 *     path the GTE's own result, RTPS's: IR and SZ (d x gte_scale) the
 *     vertex's GTE coordinates rounded down, its divide of h by SZ, the
 *     sum with OFX rounded down. Besides the floor, SZ rounded down moves
 *     a vertex away from the centre by up to |px - center_x| / SZ pixels
 *     in x (and so in y), IR rounded down left and up by up to h / SZ
 *     (under 2, SZ being more than h / 2), and the divide's quotient,
 *     rounded and at times just below h / SZ, can take it a pixel further
 *     left or up even from inputs nothing truncated (h 60, IR1 and SZ 101,
 *     OFX 160: 219, not the ideal 220). These are not a bound; for the
 *     GTE's whole-pixel positions themselves, a host projects with the
 *     GTE (jb_gte_project) with h in H and center_x, center_y x 65536 in
 *     OFX, OFY.
 * A billboard is placed by its centre's projection and sized by h over
 * its depth (on the GTE path its SZ, rounded down): a quad's corners are
 * rounded to the nearest 1/256 pixel with subpixel 1 and to the nearest
 * whole pixel with 0, and one drawn as a rectangle is at whole pixels
 * with either (jb_billboard). A depth jb_frame_depth gives is that of
 * jitterbug's own vertices, interpolated between them as depth export
 * says: on the GTE path each vertex's a whole SZ (1 / gte_scale world
 * units), on the float path to 1/256 of a GTE unit, where the surface
 * lies as the rounding above put it. Where a host's geometry must meet
 * jitterbug's within less, draw it with jitterbug.
 *
 * Where the frame is. The positions above are the frame's, which jb_frame
 * shows from its top-left corner when the friendly level shows it as it
 * does (jb_end_frame points the display at the buffer, GP1(05h), and the
 * display is the frame's size). A program that moves the display area
 * itself (GP1(05h)) or sets a display mode of another size (GP1(08h))
 * moves or crops the image, which this does not follow.
 *
 * When it holds. Every field is the context's state at the call, as a 3D
 * draw made then would take it: the camera and path as jb_set_camera and
 * jb_set_geometry left them (a draw takes them when it is made, so a
 * frame drawn with two cameras has a projection for each); the width as
 * jb_frame_size has it, in a frame the frame's own, outside one the next
 * jb_begin_frame's (a widescreen change made during a frame shows here
 * only once it ends, and then describes the next frame, not the one
 * jb_frame shows); the scale and subpixel as they are now, while a frame's
 * records are drawn with the scale and precise vertices in force at its
 * jb_end_frame, so that jb_set_scale or jb_set_precise_vertices between
 * the call and then change scale, frame_width, frame_height, subpixel,
 * proj and proj_zo (in their half pixel) for that frame; nothing else
 * depends on them. So take it in a frame once the camera of its 3D draws
 * is set, and use it with that frame's jb_frame and jb_frame_depth after
 * jb_end_frame; or right after jb_end_frame, when nothing above has
 * changed since the frame's draws. Before the first frame it describes
 * the first. It holds with depth export on or off, on every backend, at
 * every thread count, and does not depend on perspective-correct
 * texturing, subdivision, dithering, a draw's model matrix or depth bias,
 * lights or fog. On a failed device (jb_check) it still gives the
 * configured projection, with JB_OK, though nothing more is drawn. It
 * changes nothing, never allocates and never logs.
 *
 * Errors, each with *out all zero when out is not NULL:
 *   - JB_ERROR_INVALID_ARGUMENT for jb or out NULL, and for a camera the
 *     path's 3D draws refuse (jb_set_camera: a field of view whose tangent
 *     is 0 in float; on the GTE path an h outside 1..65535, or a near
 *     plane not nearer than the far one);
 *   - JB_ERROR_UNSUPPORTED for a camera the draws take whose projection
 *     float matrices cannot hold: an element of proj or proj_zo not
 *     finite in float; m[0] or m[5] 0, or so far from 2 h / width or 2 h
 *     / height (subnormal in float) that a point would move by more than
 *     1/256 of a frame pixel across the frame; or clip_near or clip_far
 *     more than 1/4096 from window depth 0 or 1 through either matrix
 *     (a field of view so narrow, or an h so small, that 2 h / width
 *     overflows or underflows; planes so close together that the depth
 *     terms overflow or cancel; a near plane that is 0 in the GTE units
 *     of a far one vastly farther).
 * The context being const, a failure is not latched (jb_check) and leaves
 * jb_error_string as it was; a 3D draw with a camera it refuses gives the
 * detail.
 *
 * The struct is the library's to fill. Its layout is fixed from 1.0: a
 * later release that has more to say adds another call, not fields.
 */
typedef struct jb_projection {
    jb_mat4 view;                  /* world to view space */
    jb_mat4 proj;                  /* view to clip space, NDC z -1..1 */
    jb_mat4 proj_zo;               /* view to clip space, NDC z 0..1 */
    jb_camera camera;              /* the defaults applied */
    int geometry;                  /* JB_GEOMETRY_* */
    int width, height;             /* the frame, 1x pixels */
    int scale;
    int frame_width, frame_height; /* width x scale, height x scale */
    int subpixel;                  /* vertices at 1/256 pixel, not whole */
    double h;                      /* projection distance, 1x pixels */
    double center_x, center_y;     /* 1x pixels from the top-left */
    double pixel_offset;           /* 0.5 */
    double clip_near, clip_far;    /* world units */
    double gte_scale;              /* GTE units a world unit */
} jb_projection;

JB_API jb_result JB_CALL jb_frame_projection(const jb_context *jb, jb_projection *out);

/*
 * A material, for a mesh's faces.
 *   texture: NULL for an untextured face; otherwise its texture, copied
 *     when the face is drawn, with u and v (each vertex's) within it.
 *   color: JB_RGB, the colour a face's vertices have without vertex
 *     colours (0 means JB_NEUTRAL, JB_RGB(128, 128, 128), which leaves
 *     texels as they are; JB_TINT_BLACK is black). Any other value above
 *     0xFFFFFF is refused by jb_draw_mesh.
 *   blend: JB_BLEND_*.
 *   unlit: not 0 to take the colour as it is, without the lights.
 *   raw: textured faces only: texels not multiplied by the colour.
 *   double_sided: not 0 to draw a face seen from behind too; otherwise it
 *     is culled.
 */
typedef struct jb_material {
    const jb_texture *texture;
    uint32_t color;
    int blend;
    int unlit;
    int raw;
    int double_sided;
} jb_material;

/* A face: 3 or 4 (vertices) indices into the mesh's vertices, going round
   the face anticlockwise as seen from its front (outside), as mesh files
   keep them, and its material (an index into the mesh's materials). A
   quad should be flat and convex; it becomes the console's quad (its
   vertices in the order v[0] v[1] v[3] v[2]), so the GPU draws it as the
   triangles v[0] v[1] v[3] and v[1] v[3] v[2]. (A 2D quad, jb_poly, is
   given in that Z order itself, not round the face.) */
typedef struct jb_mesh_face {
    uint16_t v[4];
    uint16_t vertices;
    uint16_t material;
} jb_mesh_face;

/*
 * A mesh in memory, as jb_draw_mesh (3D drawing) takes it. Per vertex, each
 * array vertex_count long (1..65536): positions in the console's model
 * space (int16, the model matrix places them in the world); optionally
 * normals (4.12, length 4096; NULL to light each face by its own flat
 * normal, from its edges or, for a quad, its diagonals, their cross
 * product exact however thin the face), colours (JB_RGB,
 * used in place of the material colour; NULL for none) and texel
 * coordinates (uv: u then v, 0..255 each, texels of the material's
 * texture, within its width and height but for a repeat texture's, which
 * may run on to the page's 255 and repeat it; NULL for 0, 0). Then
 * face_count faces (0 or more) and, when there are faces, material_count
 * materials (1..65536). The mesh is read
 * when it is drawn and may change between draws. In the GTE path a mesh's
 * coordinates are multiplied by a power of two before the GTE when the
 * model and view matrices (in GTE units) are too large for the GTE's 4.12
 * rotation, whose elements stay below 8, and the rotation is divided by it; a
 * mesh whose largest coordinate times that would pass 32767 is refused by
 * jb_draw_mesh, with a detail, as is a face whose u, v lie outside its
 * material's texture.
 */
typedef struct jb_mesh {
    int vertex_count;
    const jb_gte_vec *positions;
    const jb_gte_vec *normals;
    const uint32_t *colors;
    const uint8_t *uv;
    int face_count;
    const jb_mesh_face *faces;
    int material_count;
    const jb_material *materials;
} jb_mesh;

/* ------------------------------------------------------------------------ */
/*
 * 3D drawing
 *
 * Meshes, billboards and lines in the world, with the scene's camera,
 * lights and fog as they are at the call (Scene geometry), recorded into
 * the frame's scene and drawn at jb_end_frame from its farthest bucket to
 * its nearest (The frame), each bucket in the order of the calls. The
 * scene has jb_config.ot_size buckets over the camera's near to far
 * distance; a face, billboard or line goes in the bucket of the average of
 * its vertices' depths (a billboard's centre's, or its sort point's:
 * jb_billboard says how billboards standing on a face sort with it), each
 * a whole number of
 * the GTE's depth units rounded down (SZ on the GTE path, the same
 * rounding of the unrounded depth on the float path), one scale for all of
 * them in both paths: a deeper average never sorts nearer, also where the
 * path changes within a frame, and equal ones share a bucket. A draw's
 * depth bias is added on the float path to each depth before it is
 * rounded down (so a bias of any size orders the draw as if it were that
 * much nearer or farther; a biased depth nearer than the eye counts in
 * the average as it is, negative), and on the GTE path to OTZ on its
 * scale, rounded to the nearest (halves away from zero), as console code
 * adds an offset (so there a bias under half an OTZ step does nothing,
 * and one that moves OTZ need not change the bucket). (ZSF3 and ZSF4 in the ratio 4 : 3, so
 * AVSZ3 and AVSZ4 give one OTZ scale, OTZ = 12 k x average / 4096, and
 * OTZ is mapped linearly onto
 * the buckets between the near and far planes' OTZ.) Depth is sorted, not
 * tested, as on the console: within a bucket, and between faces that
 * cross, the later call is drawn over the earlier.
 *
 * What a face becomes:
 *   - Culled when it faces away (unless its material is double-sided) or
 *     lies wholly nearer than the near plane, beyond the far plane, or off
 *     the frame. Facing is NCLIP's sign for its first three vertices (the
 *     GPU's first triangle), or for a quad whose first triangle has no area
 *     on the screen, its second's, judged in both paths on the positions
 *     each output draws: for the 1x VRAM (and the scaled frame without
 *     precise vertices) on the whole-pixel positions, as the console
 *     culls; for the scaled frame with precise vertices on the sub-pixel
 *     positions it rasterises. So a face seen almost edge on is drawn or
 *     culled in each output by where its corners land there, not by its
 *     exact orientation, a neighbour turned the other way by a hair does
 *     not leave a gap between them, and such a face may be drawn in one
 *     output and not the other. (A clipped face's triangles are judged
 *     otherwise: below.)
 *   - Exact (GTE path): a face with every vertex between the near and far
 *     planes and within the GTE's -1024..1023 pixels of the frame's corner
 *     each way (by the exact projection), and nothing the GTE saturated,
 *     is the console's own triangle
 *     or quad (a quad in the GPU's order, v[0] v[1] v[3] v[2]) with the
 *     GTE's screen positions, colours and ordering, so it draws exactly
 *     the pixels console code would draw from the same registers with
 *     jb_prim_poly and an ordering table, at 1x and at every scale with
 *     each option. When it spans more than the GPU draws (1023 x 511
 *     pixels), it is cut as the 2D draws cut a polygon.
 *   - Clipped: any other face is cut as its GPU triangles (a quad's two,
 *     v[0] v[1] v[3] and v[1] v[2] v[3], so the diagonal the GPU draws
 *     along stays where it is), each culled by its own orientation in view
 *     space (its corners are not all on the screen to judge by) and cut at
 *     the near and far planes and at a band around the screen past which
 *     the GTE cannot reach. Colours, normals and u, v are interpolated along a cut
 *     edge in view space at the near and far planes (where the cut is a
 *     real point of the surface) and along the screen at the band (which
 *     stands for cutting the screen, so the affine look is kept); the new
 *     vertices are then lit and projected as its own vertices are (a
 *     vertex cut at the band lies on its edge on the screen exactly; one
 *     more than 32767 GTE units off the axis, which only a great depth
 *     near the frame's edge reaches, is projected with IR saturated, as
 *     the GTE saturates it, and drawn where the GTE puts it), and the
 *     pieces cut to the frame. Neighbouring faces cut at the same edge
 *     get the same points, and a face's own vertices keep their
 *     projection, cut or not, so a mesh shows no cracks and draws no
 *     pixel of a shared edge twice. A face that covers the frame's edge
 *     draws its every pixel there, but in a frame 1024 wide the last
 *     column, x 1023, which no polygon reaches (The frame: the console's
 *     positions end at 1023), and, on the GTE path, the column before it
 *     where the face's own edge lies on the band's right edge at x 1023:
 *     the GTE projects such a vertex to 1022 (its divide and whole IR),
 *     and a clipped face keeps that so as to meet an exact neighbour on
 *     their shared edge (a known limit).
 *   - Subdivided (off unless asked for: jb_set_subdivision, or
 *     jb_mesh_draw.subdivision): with a threshold of N pixels, a face with
 *     an edge longer than N on the screen is cut into smaller triangles and
 *     quads in model space, as console games cut large polygons, and those
 *     pieces are drawn in its place, so that each is textured affinely over
 *     a shorter span: the console's texture wobble grows with a polygon's
 *     size and with how much its depth changes across it. A face with no
 *     edge longer than N is drawn exactly as without subdivision.
 *     The length of an edge is found from its two ends alone, and is the
 *     same whichever comes first: with both ends at the near plane or
 *     beyond (the plane itself, at its exact depth), its length on the
 *     screen, from the exact projection of its ends (on the GTE path from
 *     the GTE's exact sums, in integers, each end's coordinates rounded
 *     towards zero to 1/256 pixel, so a length within sqrt(2)/128 pixel of
 *     N can come out either side of it); with an end nearer than the near
 *     plane or behind the camera, where it has no length on the screen, H
 *     times its length in view space over the near plane's depth, the
 *     length it would have lying across the view at the near plane (on the
 *     GTE path in integers, the length to within a few 1/4096 GTE units
 *     and the depth rounded up to 1/4096 GTE unit). An edge longer
 *     than N is cut at its middle, and each half again while it is longer
 *     than N, at most 4 times deep, so an edge of the mesh becomes at most
 *     16 pieces, and every face that has it cuts it at the same points. On
 *     the GTE path an edge is cut only where its ends' GTE inputs (the
 *     model coordinates times the mesh's power of two) differ by 32 or
 *     more on some axis: the GTE takes whole numbers, so a new vertex
 *     moves by up to half of one on each axis from where it belongs, which
 *     on fewer could turn a piece over or bend the outline by pixels (a
 *     mesh of small coordinates magnified by its model matrix); with 32,
 *     no more than 1/32 of each half's span. That bounds the move against
 *     the edge, not against the face: each new vertex is still rounded by
 *     up to half a GTE input unit on each axis, whatever the face's shape
 *     (and the projection, with a model matrix that magnifies, can make
 *     that pixels). So a face thin across a cut edge can have a new vertex
 *     rounded across it, a piece turned over and the pieces round it
 *     overlapping, and any face's outline can move by that rounding: the
 *     triangle (0, 0, 0) (101, 1, 0) (100, 1, 0) at shift 0, 0.01 units
 *     thick, has its first edge's middle rounded to (51, 1, 0), 0.495
 *     units off that edge. The float path's new vertices are exact and it
 *     has no such limit. Inside the face the cuts are
 *     joined: a triangle cut on one edge becomes two triangles (from the
 *     middle to the opposite corner), on two a triangle and a quad (the
 *     corner between them cut off), on three four triangles; a quad cut on
 *     two opposite edges becomes two quads, on all four four quads
 *     (through the average of its corners), and otherwise triangles (each
 *     cut corner cut off, and on three edges the triangle of the three
 *     middles) and one quad. Each step makes at most four pieces of one,
 *     and the new edges inside a face have one step fewer left than the
 *     most any edge cut there had, so a face is cut at most 4 steps deep,
 *     into at most 256 pieces.
 *     A new vertex is the exact average of its edge's ends (a quad's
 *     centre of its corners): position, colour before lighting, u, v and
 *     normal, the normal brought back to length 4096 where the ends'
 *     normals differ (an average of unit normals is shorter, and would
 *     light the middle darker). It is then rounded to what a mesh's vertex
 *     holds: the position to the GTE's integers (after the power of two
 *     the mesh is multiplied by, Scene geometry) on the GTE path and
 *     exactly on the float path, colours and u, v to whole numbers, the
 *     normal to 4.12; every rounding to the nearest, halves away from
 *     zero, so the same from either end.
 *     Each piece is then drawn as a face is, by everything above: projected,
 *     lit and fogged at its own vertices by the GTE's commands or the float
 *     path's, exact or clipped, culled by its own corners in each output
 *     (each of a quad's two GPU triangles on its own: where rounding has
 *     turned one over, the quad is drawn as the triangle that faces the
 *     eye), and cut to the frame. The face is never culled whole: a face
 *     seen almost edge on, which its corners would cull, can have pieces
 *     that face the eye where nothing else covers. The face's bucket is
 *     every piece's (the face's own as if double-sided; for a face the near
 *     or far plane or the band cut into two polygons, the bucket of the
 *     average depth of all their vertices; for one they cut away whole,
 *     whose pieces can still reach inside them where a new vertex is
 *     rounded across the near plane, the bucket of its corners' depths,
 *     each held within the planes'), in the order the pieces are made, so a
 *     face's pieces are never sorted apart. A piece that lies wholly
 *     outside what the frame can show, by more than its pieces' rounding
 *     can move them, is left out.
 *     So an exact piece draws exactly what console code would, projecting
 *     that piece's vertices through the GTE's registers, culling it by
 *     NCLIP (each triangle of a quad by its own, the quad drawn whole
 *     where both face the eye) and drawing it with jb_prim_poly into the
 *     face's bucket (with the limits for faces below: precise vertices and
 *     perspective-correct texturing). An output that draws only one of a
 *     quad's triangles (the scaled picture with precise vertices judging
 *     by its sub-pixel corners, which console code cannot) draws that
 *     triangle alone, flat where its three colours are equal.
 *     Faces of one draw meet along the same cuts, so a subdivided mesh has
 *     no cracks. So do faces of draws with the same threshold, camera and
 *     model matrix that share vertices exactly (a terrain drawn in pieces);
 *     but two draws whose faces meet with different thresholds, or one
 *     subdivided and one not, can cut their shared edges differently, and
 *     a vertex of one in the middle of the other's edge (a T-junction) can
 *     leave a crack of a pixel or so between them: draw meshes that meet
 *     with one threshold. Rounding has one more effect: at whole-pixel
 *     positions (the 1x VRAM, and the scaled picture without precise
 *     vertices) it can turn over a piece less than about two pixels thick
 *     on the screen (a face seen almost edge on, or far away at a grazing
 *     angle, cut along its length), and the pieces around it then overlap
 *     by a pixel there, drawing those pixels twice, as console code
 *     drawing the same pieces would. The scaled picture's 1/256-pixel
 *     positions with precise vertices leave only far thinner pieces open
 *     to it.
 *     Costs and differences: every piece drawn is at least one record (The
 *     frame) and counts against jb_config.max_primitives (a frame that
 *     fills up returns JB_ERROR_OUT_OF_MEMORY, the pieces recorded before
 *     kept), and every piece in view is projected and lit on its own, back
 *     faces' too (their pieces are culled one by one). The new vertices are
 *     rounded to the GTE's inputs (above) and to the screen as every vertex
 *     is (whole pixels, and with precise vertices 1/256 pixel), so a face's
 *     outline runs through them and can move from the whole face's
 *     straight edges by that rounding. Colours are lit and fogged at the
 *     new vertices, so shading follows the surface more closely than the
 *     whole face's did. Colours and u, v inside a quad change too, whatever
 *     the texturing: the GPU interpolates a quad as its two triangles,
 *     along the diagonal v[1] v[3], while a quad's pieces take their
 *     values from all four corners (the centre is their average), so a
 *     quad whose corners' u, v or colours do not lie on a plane (u 0, 0,
 *     128, 0 round it: 0 along the diagonal, 32 at the centre) shows them
 *     differently. With perspective-correct texturing the texture is
 *     already right without subdivision: then subdivision only moves texels
 *     by the rounding of the new vertices' u, v to whole texels and by
 *     that change of a quad's interpolation, changes the shading as above,
 *     and costs records.
 *   - Flat (one colour) when all its vertices' colours are equal,
 *     Gouraud otherwise; this matters only for dithering (Drawing).
 *   - Textured with its material's texture, the vertices' u, v counted
 *     from the texture's corner (u, v of the jb_texture; a coordinate past
 *     the page's 255 is 255), or for a repeat texture as they are, with the
 *     texture window that wraps them within the texture set for it (and
 *     put back after the frame).
 * The records carry the vertices' sub-pixel positions and depths, so
 * precise vertices (above 1x) and perspective-correct texturing work for
 * them with no GTE table: for exact faces the same positions and depths
 * the GTE's own records give console code (jb_config.precise_vertices),
 * wherever its table gives each vertex its own record. The table is found
 * by integer screen position alone (a primitive's words carry nothing
 * else), so it cannot always: where two of a face's vertices land on one
 * integer position, whatever their depths, console code gets one record
 * for both (records there within 1/16 in depth are merged into one, and
 * of separate ones the lookup takes the same for both); and a vertex whose
 * record was evicted from a crowded frame's table, or seems another
 * object's, gets none, or no depth. Console code then draws the vertex
 * with another vertex's sub-pixel position and depth, or without them,
 * while the friendly record keeps each vertex its own. So such a face can
 * differ from console code, in which pixels it covers above 1x with
 * precise vertices (the positions), and in its texels and shading at
 * every scale, 1x included, with perspective-correct texturing (the
 * depths). At 1x with affine texturing it never differs.
 * Where the band around the screen cut a face, its new vertices carry both
 * the affine colours and texel coordinates (along the screen, as the
 * console's rasteriser interpolates) and the perspective-correct ones (in
 * view space), so each option draws them its own way.
 *
 * Errors, each latched (jb_check): JB_ERROR_INVALID_ARGUMENT, with nothing
 * recorded, for jb or the struct NULL, no frame begun, a
 * value out of range (below, and the mesh's, Scene geometry), a texture
 * with a field no primitive can have or a friendly field (u, v, width,
 * height, repeat) out of range for its page, or (GTE path) a model matrix,
 * mesh or fog beyond what the GTE's registers hold (the detail says
 * which; billboards and lines use no rotation or translation register,
 * so a camera far from the origin or a tiny depth range does not refuse
 * them);
 * JB_ERROR_OUT_OF_MEMORY when the frame is full, with what was recorded
 * before kept (Capacity). Drawing nothing (all of it
 * culled) is JB_OK.
 */

/* A mesh, placed in the world by model (NULL: the identity, the mesh's
   coordinates are world ones): jb_draw_mesh_ex with those and the rest 0. */
JB_API jb_result JB_CALL jb_draw_mesh(jb_context *jb, const jb_mesh *mesh, const jb_mat4 *model);

/*
 * A mesh with per-draw settings. Zero the whole struct before setting
 * fields, as for jb_config: 0 in a field is its default. Its layout is
 * fixed from 1.0: later releases add calls, not fields.
 *   mesh, model: as jb_draw_mesh's.
 *   depth_bias: world units added to the depth each of its faces is sorted
 *     by (its bucket), negative for nearer; its geometry, clipping and fog
 *     are unchanged. A shadow or decal lying on a surface, biased towards
 *     the camera by a little more than the depths the two can differ by,
 *     is drawn after the surface. The same units in both geometry paths:
 *     on the float path added to each depth before it is rounded down (3D
 *     drawing), on the GTE path added to OTZ on its scale, rounded to the
 *     nearest.
 *   tint: JB_RGB multiplying the colour of each vertex (the material's or
 *     its vertex colour) by tint / 128 a channel, saturated at 255, before
 *     lighting; 0 (or JB_NEUTRAL) for none, JB_TINT_BLACK for black.
 *   subdivision: 0 for the context's threshold (jb_set_subdivision),
 *     JB_SUBDIVISION_OFF for no subdivision in this draw, or 8 to 1023,
 *     this draw's own threshold in 1x pixels (3D drawing, Subdivided).
 * Errors: as jb_draw_mesh's (with this call's name), and draw NULL,
 * depth_bias not finite, tint above 0xFFFFFF (but JB_TINT_BLACK),
 * subdivision not one of those values.
 */
typedef struct jb_mesh_draw {
    const jb_mesh *mesh;
    const jb_mat4 *model;
    float depth_bias;
    uint32_t tint;
    int subdivision;
} jb_mesh_draw;

JB_API jb_result JB_CALL jb_draw_mesh_ex(jb_context *jb, const jb_mesh_draw *draw);

/*
 * Mesh files: .jbm, as tools/jb-mesh writes them from OBJ or glTF, one
 * jb_mesh (positions, optional normals, vertex colours and texel u, v,
 * faces and materials) with numbered texture slots; docs/formats.md gives
 * the format byte for byte. A file holds no texture: each material names a
 * slot or none, and the program binds a texture to each slot when it loads
 * the mesh. Each slot records the size of the texture its u, v were made
 * for (jb-mesh maps u, v to texels of that size), and the bound texture
 * must be that size.
 *
 * jb_mesh_load_mem: checks the size bytes at data (any address) as a .jbm
 *   and makes *out, a jb_mesh with its arrays in memory of its own from
 *   the context's allocator (one allocation, kept until jb_mesh_destroy or
 *   jb_destroy), for jb_draw_mesh. textures holds texture_count textures,
 *   one for each slot in order (texture_count must be the mesh's count of
 *   slots; textures may be NULL when it is 0), each copied: a material
 *   with slot k draws with the copy of textures[k] (the texture itself
 *   must stay live to look as it should, as for any material:
 *   jb_texture_destroy). The mesh is checked as
 *   jb_draw_mesh checks one, so a loaded mesh is never refused for its
 *   indices, colours or u, v (a draw can still refuse it for the GTE's
 *   limits). The file is not needed after the call.
 * jb_mesh_load: the same for the file at path, read whole into memory
 *   from the context's allocator first (freed before it returns).
 * Errors, each with nothing allocated (no memory kept) and *out unchanged:
 *   JB_ERROR_INVALID_ARGUMENT for jb or out NULL, path NULL (jb_mesh_load),
 *   data NULL, texture_count negative, textures NULL with texture_count
 *   above 0, texture_count not the mesh's count of slots, a bound
 *   texture's width or height not its slot's; and for a file that is not
 *   exactly a valid .jbm: truncated or longer than its header says, sizes
 *   or offsets that do not fit the file, overlapping sections, a count out
 *   of range (vertices 1..65536, faces up to 1048576, materials up to
 *   65536), a face that is not 3 or 4 vertices or indexes a vertex or
 *   material that does not exist, a material with a blend mode not
 *   JB_BLEND_*, a colour above 0xFFFFFF, a slot that does not exist, a
 *   normal component outside -4096..4096, u, v outside the bound texture
 *   (but for a repeat texture), a reserved bit or field not 0, a version
 *   other than 1; jb_mesh_load also for a file that cannot be opened or
 *   read or is larger than 64 MB. Each has a detail (jb_error_string).
 *   JB_ERROR_OUT_OF_MEMORY when the allocator gives no memory.
 * jb_mesh_destroy: frees the memory of a mesh jb_mesh_load(_mem) made on
 *   this context (mesh equal to its *out, or a copy with the same
 *   positions pointer). Errors: JB_ERROR_INVALID_ARGUMENT for jb or mesh
 *   NULL, or a mesh that is not such a one (made by hand, from another
 *   context, destroyed already). jb_destroy frees those not destroyed.
 */
JB_API jb_result JB_CALL jb_mesh_load_mem(jb_context *jb, const void *data, size_t size,
                                          const jb_texture *textures, int texture_count,
                                          jb_mesh *out);
JB_API jb_result JB_CALL jb_mesh_load(jb_context *jb, const char *path,
                                      const jb_texture *textures, int texture_count,
                                      jb_mesh *out);
JB_API jb_result JB_CALL jb_mesh_destroy(jb_context *jb, const jb_mesh *mesh);

/*
 * A billboard: a rectangle facing the camera (parallel to the screen)
 * centred at position in the world, width x height world units (height 0:
 * width x th / tw, the texels' own shape), showing the texture's texels
 * from (u, v), tw x th of them (0: to the texture's edge; within its
 * width and height, or for a hand-made jb_texture with width 0 within the
 * page). texture NULL draws a flat rectangle of tint. tint (0 for
 * JB_NEUTRAL, which leaves texels as they are; JB_TINT_BLACK for black)
 * multiplies the texels unless raw, and is fogged at the billboard's depth. When it would show its
 * texels one to a pixel (its size on screen rounds to tw x th pixels) it is
 * a rectangle (GP0(60h-7Fh)): whole pixels, crisp, and precise vertices do
 * not move it; otherwise a textured quad whose corners have sub-pixel
 * positions and the texel coordinates u .. u + tw - 1 and v .. v + th - 1
 * (the GPU rounds an interpolated coordinate to the nearest texel, so this
 * samples the crop and nothing beside it, the first and last texels taking
 * half the width of the others), clipped to the frame first, so a
 * billboard of any size shows the part of it in view, each texel where
 * it would be uncut (the cut is moved out to a whole texel, or for a
 * texel more than 16 pixels across made at the texels' boundaries, a quad
 * for each texel in view). Its texture's
 * friendly fields (u, v, width, height, repeat) must be as
 * jb_texture_create makes them, or 0 for a hand-made texture. Sorted by
 * the depth of its centre plus depth_bias (world units, as
 * jb_mesh_draw's), or with sort_point not NULL by the depth of that world
 * point plus depth_bias (added as for a centre on each path), computed as
 * a mesh drawn in world coordinates (model NULL) computes its vertex's: on
 * the GTE path, for whole-number coordinates within -32767..32767 that
 * such a mesh's registers can hold, by the GTE's own sum with those
 * registers, its SZ exactly the vertex's (else in double, as a centre's);
 * on the float path in float, as a vertex's (in double where float
 * overflows). So a sort point at a corner of a face drawn in world
 * coordinates sorts by exactly that corner's depth (a face with a model
 * matrix of its own: within the rounding of it), and the centre given as
 * sort_point can sort a rounding apart from NULL. Only the bucket moves:
 * it is drawn, culled, sized, fogged and given its depth for depth export
 * by its centre whatever sort_point says. A sort point nearer than the
 * near plane (behind the eye too) or beyond the far one counts as on that
 * plane, where a face's corner there is cut, and where it lies on the
 * screen plays no part (a face's corner far off the screen is cut at a
 * band around it, 3D drawing, which moves the face's average; a sort
 * point is never moved so), so it never culls the billboard. Culled when
 * its centre is nearer than the near plane, beyond the far one, or far
 * off the screen. Errors (above): position, width, height, depth_bias or
 * sort_point's coordinates not finite, width not above 0, height
 * negative, tint above 0xFFFFFF (but JB_TINT_BLACK), a blend mode, the
 * texels outside the texture (checked so that no size overflows), a
 * texture's friendly field out of range.
 *
 * Billboards standing on the ground: a face goes in the bucket of its
 * corners' average depth and a billboard in its centre's, so a tuft of
 * grass standing in the far half of a large ground face (its centre
 * farther than the face's average) sorts behind the face it stands on and
 * is hidden by it; near a tie, the whole units and buckets the depths are
 * rounded to make it come and go as the camera moves. Where that face
 * faces the eye, give it as sort_point the face's corner nearest the eye
 * (by view depth): no deeper than the face's average, it sorts no farther
 * than the face (into the same bucket at worst, where the later call
 * draws over: draw the ground first). That holds for the corner nearest
 * in the depths the renderer rounds (SZ, or float): corners within a
 * rounding of each other in view depth can pick one a step farther,
 * sorting behind the face, which a small negative depth_bias covers. But
 * it then also sorts in front of every face whose average is farther than
 * that corner, which is wrong where its face is seen edge on or from
 * behind: a tuft on a slope turning away just behind a bank would draw
 * its base over the bank (its own face or a neighbour) that should hide
 * it. So move the sort point
 * back towards the centre as the face turns away: with k = smoothstep(0.04,
 * 0.14, dot(n, normalize(eye - base))), n the face's unit normal and base
 * the point the tuft stands on, sort_point = centre + k (corner - centre)
 * (examples/sort-debug does this). A face sorted into a nearer bucket
 * than the sort point's still hides it.
 */
typedef struct jb_billboard {
    const jb_texture *texture; /* NULL: untextured */
    jb_vec3 position;          /* its centre, world space */
    float width, height;       /* world units */
    int u, v, tw, th;          /* the texels shown, within the texture */
    uint32_t tint;             /* JB_RGB; 0 is JB_NEUTRAL; or JB_TINT_BLACK */
    int blend;                 /* JB_BLEND_* */
    int raw;                   /* textured: texels not multiplied by tint */
    float depth_bias;          /* world units added to its sorting depth */
    const jb_vec3 *sort_point; /* NULL: its centre; else the world point its
                                  sorting depth is taken from */
} jb_billboard;

JB_API jb_result JB_CALL jb_draw_billboard(jb_context *jb, const jb_billboard *billboard);

/*
 * A line in the world from a to b, Gouraud from color_a to color_b
 * (JB_RGB), blended by blend (JB_BLEND_*), each end fogged at its depth:
 * cut at the near and far planes (the colour interpolated there) and to
 * the frame, and drawn as the console draws a line (lines are always
 * dithered when dithering is on). Its bucket is that of its two ends'
 * average depth plus depth_bias (world units, as jb_mesh_draw's). Ends
 * any distance away work, up to the largest floats, on either side and
 * unequally far: the line is kept as its direction and moment (a x b),
 * exact products of the given floats, so its visible part is found to
 * the view's own precision, and a cut point is placed on the plane it
 * lies on exactly. Errors
 * (above): a position or depth_bias not finite, a colour above 0xFFFFFF,
 * a blend mode.
 */
typedef struct jb_line3d {
    jb_vec3 a, b;
    uint32_t color_a, color_b;
    int blend;
    float depth_bias; /* world units added to its sorting depth */
} jb_line3d;

JB_API jb_result JB_CALL jb_draw_line3d(jb_context *jb, const jb_line3d *line);

/* ------------------------------------------------------------------------ */
/*
 * Debug draw IDs
 *
 * Which friendly draw painted each pixel of a frame, and how it was
 * sorted: for finding out why one thing is drawn over another (3D drawing:
 * depth is sorted, not tested). A debugging aid; it changes no pixel.
 *
 * jb_set_debug_ids: on for any value but 0; off (the default) keeps
 *   nothing, allocates nothing and changes nothing. With them on, depth
 *   export's plane (jb_set_depth_export: its window of VRAM, its size and
 *   memory, jb_set_scale's need of it, and its rule of which pixels write)
 *   holds each pixel's ID in place of its depth. Turning them on makes the
 *   plane, every pixel JB_DEBUG_ID_NONE (made again if depth export has it
 *   already); turning them off drops it, or with depth export on makes it
 *   again for that, every depth +INFINITY until drawn again. Depth export's
 *   own setting is kept meanwhile: jb_set_depth_export changes the setting
 *   and leaves the plane to them, jb_frame_depth gives NULL, and the
 *   setting is what holds once they are off. They change only between
 *   frames, IDs being given as draws are recorded: during a frame every
 *   call is refused, the same value too; between frames the same value as
 *   now does nothing (also on a failed device). Errors, with them left as they were: jb NULL, or a frame
 *   begun and not ended (JB_ERROR_INVALID_ARGUMENT); no memory
 *   (JB_ERROR_OUT_OF_MEMORY), a device that cannot hold the plane
 *   (JB_ERROR_UNSUPPORTED) or a failed device (JB_ERROR_DEVICE_LOST), as
 *   for jb_set_depth_export; a device that fails during the call after
 *   the plane was made or dropped leaves them switched, and the error's
 *   detail (jb_error_string) says on or off.
 *
 * IDs. Every friendly draw of a frame that records something is given the
 * next ID, 1, 2, ... in the order of the calls: a jb_draw_poly,
 * jb_draw_line, jb_draw_polyline, jb_draw_rect, jb_draw_sprite,
 * jb_draw_text or jb_draw_text_blended call, a billboard, a 3D line, and
 * each face of a mesh draw in face order, all of the face's pieces and
 * polygons sharing its ID. A draw that records nothing (culled whole, or
 * dropped by a full frame) has none. With IDs on, a draw about to make its
 * first record (text: before it places the font) makes room for its
 * description, and without memory for it fails (JB_ERROR_OUT_OF_MEMORY,
 * latched as a draw's failures are) with nothing of it recorded and VRAM
 * untouched, a mesh draw stopping at that face; a draw that records
 * nothing never needs it. A frame records at most
 * jb_config.max_primitives records, each draw one or more, so IDs never
 * pass 2^22. Every primitive of a draw writes its ID, exactly (the plane's
 * binary32 holds every integer below 2^24), on every backend, at every
 * scale and thread count. Besides those:
 *   JB_DEBUG_ID_NONE (0): no drawing primitive wrote there: where depth
 *     export gives +INFINITY (what the clear of jb_begin_frame, fills,
 *     loads and copies leave, and a pixel shown from outside the plane);
 *   JB_DEBUG_ID_CONSOLE (0xFFFFFFFF): a drawing primitive of no friendly
 *     draw: the console level (jb_gp0, jb_prim_*, jb_ot_draw), also
 *     during a frame, whatever depth export would give it;
 *   JB_DEBUG_ID_OTHER (0xFFFFFFFE): a friendly draw of an earlier frame:
 *     a pixel shown from outside the VRAM rectangle the frame jb_end_frame
 *     ended last was drawn in (its buffer at the width it was drawn at),
 *     such as the other buffer under a display mode taller than the frame
 *     (GP1(08h)), whose numbers are not this frame's.
 * A pixel holds the ID of the last primitive that wrote it, in the order
 * things are drawn, as its colour does, by depth export's rule: a pixel
 * left as it was (the mask bit kept it, or a transparent texel) writes
 * none, nor does a semi-transparent pixel (blended): the ID beneath stays,
 * so a blended billboard over a face shows the face's ID there, and its
 * opaque texels (bit 15 clear) their own.
 *
 * jb_frame_ids: the ID of each pixel of the display area as jb_frame shows
 *   it at that moment, width x height values with the same size, rows and
 *   wrapping as jb_frame's frame, finishing what is drawn first, from the
 *   plane as jb_frame_depth reads it: right after jb_end_frame and
 *   jb_frame, that frame's. A disabled display, and a failed device, give
 *   JB_DEBUG_ID_NONE everywhere, a 24-bit display (GP1(08h) bit 4)
 *   JB_DEBUG_ID_CONSOLE. The values belong to the context and stay valid
 *   until the next jb_frame_ids, GP1(00h), jb_set_debug_ids(jb, 0) or
 *   jb_destroy; they are allocated only when their buffer must grow, as
 *   jb_frame's. The values outlive
 *   the descriptions: jb_debug_record describes the frame jb_end_frame
 *   ended last, so look IDs up before the next jb_end_frame; after it an
 *   old ID may name another draw, with JB_OK. NULL, with *width and
 *   *height 0, with debug IDs off, which is no error and latches nothing,
 *   or without memory, with JB_ERROR_OUT_OF_MEMORY latched (jb_check).
 *   width and height may be NULL.
 *
 * jb_debug_label: label (copied) names the friendly draws recorded after
 *   it in this frame, until the next call (NULL: none); each frame starts
 *   with none. With debug IDs off it does nothing and returns JB_OK, so
 *   labels may stay in a program. Errors: jb NULL; with debug IDs on, no
 *   frame begun (JB_ERROR_INVALID_ARGUMENT); no memory for the copy
 *   (JB_ERROR_OUT_OF_MEMORY), the label before it then staying.
 *
 * jb_debug_record: *out describes draw id of the frame jb_end_frame ended
 *   last (the one jb_frame shows after it, in whichever buffer):
 *     id: id itself.
 *     kind: JB_DEBUG_MESH_FACE, JB_DEBUG_BILLBOARD, JB_DEBUG_LINE3D or
 *       JB_DEBUG_2D (later releases may add kinds, and flags below).
 *     label: jb_debug_label's at the draw, or NULL.
 *     bucket: the scene's bucket it was sorted into (0..jb_config.ot_size
 *       - 1, larger farther; 3D drawing); -1 for a 2D draw.
 *     otz: the OTZ the bucket came from, before it was mapped onto the
 *       buckets (on both paths the AVSZ3 / AVSZ4 scale of 3D drawing, the
 *       depth bias included: on the float path in the depths, on the GTE
 *       path added to it); 0 for a 2D draw.
 *     depth_bias: the draw's; 0 for a 2D draw.
 *     face: the face's index in its mesh; -1 for other draws.
 *     flags: JB_DEBUG_CLIPPED, a face (or a piece of one) drawn as 3D
 *       drawing's Clipped (cut at the near or far plane or the band, or on
 *       the GTE path past what the GTE holds), or a 3D line cut at the near
 *       or far plane or the band, or cut to the frame for spanning more than
 *       the GPU draws (a line within the GPU's limits that only crosses the
 *       frame's edge is not cut: the drawing area clips its pixels, as for
 *       an exact face); JB_DEBUG_SUBDIVIDED, a face
 *       subdivision cut into pieces; JB_DEBUG_SORT_POINT, a billboard
 *       sorted by its sort_point; JB_DEBUG_BUCKETS, a face whose polygons
 *       went into more than one bucket (a clipped quad's two triangles,
 *       each by its own vertices' average), bucket and otz then its first
 *       polygon's.
 *     layer: a 2D draw's layer (JB_LAYER_*); -1 for a 3D draw.
 *     records: the frame's records it took (The frame, Capacity).
 *   The label's characters stay valid until the next jb_end_frame,
 *   jb_set_debug_ids(jb, 0) or jb_destroy. Errors, with *out all 0 (when
 *   out is not NULL): jb or out NULL; debug IDs off; id not one of that
 *   frame's (0, JB_DEBUG_ID_CONSOLE, JB_DEBUG_ID_OTHER, above
 *   jb_debug_record_count)
 *   (JB_ERROR_INVALID_ARGUMENT).
 * jb_debug_record_count: the IDs of the frame jb_end_frame ended last (its
 *   last ID); 0 before the first jb_end_frame with them on, with them off,
 *   or for jb NULL.
 */
#define JB_DEBUG_ID_NONE 0u
#define JB_DEBUG_ID_CONSOLE 0xFFFFFFFFu
#define JB_DEBUG_ID_OTHER 0xFFFFFFFEu

enum {
    JB_DEBUG_MESH_FACE = 1,
    JB_DEBUG_BILLBOARD = 2,
    JB_DEBUG_LINE3D = 3,
    JB_DEBUG_2D = 4
};

enum {
    JB_DEBUG_CLIPPED = 1,
    JB_DEBUG_SUBDIVIDED = 2,
    JB_DEBUG_SORT_POINT = 4,
    JB_DEBUG_BUCKETS = 8
};

typedef struct jb_debug_draw {
    uint32_t id;
    int kind;          /* JB_DEBUG_MESH_FACE ... */
    const char *label; /* NULL: none */
    int bucket;        /* -1 for 2D */
    int32_t otz;
    float depth_bias;
    int face;          /* -1 but for a mesh face */
    unsigned flags;    /* JB_DEBUG_CLIPPED ... */
    int layer;         /* JB_LAYER_*, -1 for 3D */
    int records;
} jb_debug_draw;

JB_API jb_result JB_CALL jb_set_debug_ids(jb_context *jb, int on);
JB_API const uint32_t *JB_CALL jb_frame_ids(jb_context *jb, int *width, int *height);
JB_API jb_result JB_CALL jb_debug_label(jb_context *jb, const char *label);
JB_API jb_result JB_CALL jb_debug_record(jb_context *jb, uint32_t id, jb_debug_draw *out);
JB_API uint32_t JB_CALL jb_debug_record_count(const jb_context *jb);

/* ------------------------------------------------------------------------ */
/*
 * Frame statistics
 *
 * What the friendly level did with a frame's calls, counted as they are
 * made: for finding out why something is not on screen without watching
 * it (refused, culled, off the frame, empty, or dropped by a full frame),
 * with debug draw IDs off or on. Counting is always on, allocates nothing
 * and changes no pixel. The counts come from the calls and their geometry
 * alone, so the same calls give the same counts on every backend, at
 * every scale and thread count, and with precise vertices,
 * perspective-correct texturing, dithering, the CLUT cache, the frame
 * alpha mode, depth export and debug draw IDs on or off. Settings that
 * change the geometry change them as they change what is drawn
 * (widescreen's frame width, the geometry path, subdivision, the camera),
 * and so does a setting that makes a call refused.
 *
 * When they are counted: only in a frame. jb_begin_frame (one that
 * succeeds) sets every count to 0, the calls from then on count, and
 * jb_end_frame keeps them as the ended frame's. Calls outside a frame (between frames, and every
 * call of a context that never begins one, the console level's too)
 * count nowhere. Each count saturates at INT_MAX (frame too): it stays
 * there rather than wrapping, however many calls a frame makes or frames
 * a context ends. jb_frame_stats fills
 * *out with the counts of the frame jb_end_frame ended last (in a frame,
 * still the one before it, not the frame being drawn); before the first
 * jb_end_frame, every count 0 (frame 0), bucket_nearest and
 * bucket_farthest -1, and records_limit and buckets the context's. A
 * failed device changes none of this: the calls are counted as ever, and
 * device_lost says nothing they recorded was drawn. Errors: jb NULL, out
 * NULL (JB_ERROR_INVALID_ARGUMENT; *out, when out is not NULL, all 0).
 *
 * Draws. A friendly draw call is a jb_draw_poly, jb_draw_line,
 * jb_draw_polyline, jb_draw_rect, jb_draw_sprite, jb_draw_text,
 * jb_draw_text_blended, jb_draw_mesh, jb_draw_mesh_ex, jb_draw_billboard
 * or jb_draw_line3d call with a context. Each 2D draw, billboard and 3D
 * line call is one item, and so is each face of a mesh draw (a mesh draw
 * refused before its faces, or with none, has no items). An item that
 * records at least one primitive (The frame, Capacity) is recorded; one
 * that records none counts once, under one of:
 *   culled_back      a mesh face facing away (3D drawing: NCLIP's sign, or
 *                    a clipped face's triangles' orientation in view
 *                    space; a subdivided face's pieces each by its own),
 *                    also one facing the eye in one output only (whole
 *                    pixels or sub-pixel positions) that records nothing
 *                    in that output;
 *   culled_near      wholly nearer than the camera's near plane (behind
 *                    the eye too): a face cut away there, a billboard's
 *                    centre, a 3D line;
 *   culled_far       wholly beyond the far plane, likewise;
 *   culled_outside   wholly outside the frame: a 2D draw with no pixel in
 *                    it (2D drawing: judged exactly), a text whose
 *                    characters with ink all lie off it, and 3D drawing
 *                    beyond the band around the screen the GTE reaches or
 *                    cut to the frame with nothing left (also 3D drawing
 *                    whose coordinates are not finite once transformed);
 *   empty            nothing to draw: a polygon with no area, a rectangle
 *                    of width or height 0, a text with no character that
 *                    has ink (empty, spaces and newlines), or a polygon in
 *                    the frame that its clipping (2D drawing) leaves out:
 *                    a sliver thinner than a pixel where it is cut, a piece
 *                    whose rounding leaves it no area, or the smaller of a
 *                    primitive's two polygons where they overlap;
 *   dropped_full     the frame was full (jb_config.max_primitives) when it
 *                    was to record its first primitive;
 * or, failing for any other reason (refused, or without memory for a
 * debug description or the font), under none of them. A face with more
 * than one reason (a quad, whose two triangles are judged apart, or a
 * subdivided face, whose pieces are, or one drawn in two outputs, each
 * judged on its own positions) counts under the first of culled_back,
 * culled_near, culled_far, culled_outside, empty.
 * A draw that finds the frame full stops there (The frame, Capacity); an
 * item that had recorded something by then counts as recorded. A mesh
 * draw stopped so counts its faces after that one as dropped_full too,
 * without looking at them (so some of them may be faces that would have
 * been culled); a mesh draw stopped by any other failure counts its faces
 * after that one nowhere.
 *
 * jb_stats is the library's to fill. Its layout is fixed from 1.0: a later
 * release that has more to say adds another call, not fields. Its fields
 * (ints and strings):
 *   frame             the number of frames ended on the context up to and
 *                     including this one: 1 for the first; 0 for none.
 *   device_lost       1 when the backend's device had failed (jb_check)
 *                     by the end of jb_end_frame: nothing was drawn.
 *   draws             friendly draw calls made;
 *   draws_recorded    of those, the ones that recorded at least one
 *                     primitive;
 *   draws_refused     of those, the ones that returned a failure (also in
 *                     refused; a draw cut short by a full frame can be in
 *                     both).
 *   console_draws     drawing primitives at the console level in the
 *                     frame: each jb_prim_* call that succeeded, each
 *                     polygon, line, polyline and rectangle command jb_gp0
 *                     is given (a fixed-length one once its last word has
 *                     come, a polyline at its first), and each record
 *                     jb_ot_draw draws (a polyline added to a table is one
 *                     a segment).
 *   refused           new failures: calls on the context that failed in
 *                     the frame, every one (not only the first, which
 *                     jb_check keeps), each once. A failure reported again
 *                     is not new: jb_check and jb_end_frame returning the
 *                     latched failure, or a failed device's
 *                     JB_ERROR_DEVICE_LOST (device_lost says that), count
 *                     nothing; a call that itself fails with
 *                     JB_ERROR_DEVICE_LOST (jb_set_scale) counts;
 *   refused_results   the same by result: refused_results[r] for each
 *                     jb_result r, JB_STATS_RESULTS of them (the last
 *                     result, JB_ERROR_DEVICE_LOST, + 1); [JB_OK] is 0;
 *   first_refused_result    the first failure's result (JB_OK for none),
 *   first_refused_function  the name of the call that failed
 *                     ("jb_draw_mesh"), and
 *   first_refused_detail    its detail (jb_error_string), each "" for
 *                     none, cut to fit.
 *   culled_back, culled_near, culled_far, culled_outside, empty,
 *   dropped_full      the items that recorded nothing, by reason (above).
 *   faces             mesh faces given (each face of each mesh draw that
 *                     got as far as its faces, up to a failure other than
 *                     a full frame);
 *   faces_recorded    of those, the ones that recorded something;
 *   faces_clipped     of those, the ones drawn through 3D drawing's
 *                     clipped path (JB_DEBUG_CLIPPED);
 *   faces_subdivided  of those, the ones subdivision cut into pieces
 *                     (JB_DEBUG_SUBDIVIDED).
 *   billboards_clipped  billboards recorded whose quad was cut to the
 *                     frame (one drawn as a rectangle never is).
 *   lines3d_clipped   3D lines recorded that were cut (JB_DEBUG_CLIPPED).
 *   records           primitive records the frame holds (The frame,
 *                     Capacity), of
 *   records_limit     jb_config.max_primitives;
 *   records_background, records_scene, records_overlay
 *                     where the records went: the 2D layers and the 3D
 *                     scene (they add up to records).
 *   buckets           the scene's ordering-table buckets (jb_config.ot_size);
 *   bucket_nearest, bucket_farthest
 *                     the smallest and largest bucket a scene record went
 *                     into (0 nearest), -1 with none.
 */
enum { JB_STATS_RESULTS = JB_ERROR_DEVICE_LOST + 1 }; /* one for each jb_result */

typedef struct jb_stats {
    int frame;
    int device_lost;
    int draws, draws_recorded, draws_refused;
    int console_draws;
    int refused;
    int refused_results[JB_STATS_RESULTS]; /* by jb_result */
    int first_refused_result;              /* a jb_result */
    char first_refused_function[48];
    char first_refused_detail[200];
    int culled_back, culled_near, culled_far, culled_outside, empty, dropped_full;
    int faces, faces_recorded, faces_clipped, faces_subdivided;
    int billboards_clipped;
    int lines3d_clipped;
    int records, records_limit;
    int records_background, records_scene, records_overlay;
    int buckets, bucket_nearest, bucket_farthest;
} jb_stats;

JB_API jb_result JB_CALL jb_frame_stats(jb_context *jb, jb_stats *out);

/* ------------------------------------------------------------------------ */
/*
 * Frames in flight
 *
 * jb_frame in two halves, so that a program can build the next frame
 * while the backend draws and reads back the one before. On Vulkan,
 * jb_frame waits for the device to draw the frame and read it back, and
 * the device then has nothing to do while the program builds the next
 * one; with a frame in flight the two run at once. Opt-in, and nothing
 * else changes: jb_frame, jb_frame_depth, jb_frame_ids and jb_frame_stats
 * keep working as they do, with frames in flight or not.
 *
 *     jb_end_frame(jb);                          (frame n)
 *     jb_frame_submit(jb, 0);                    (check != JB_OK)
 *     if (jb_frame_pending(jb) == JB_FRAMES_IN_FLIGHT &&
 *         jb_frame_get(jb, &f) == JB_OK && !f.device_lost)
 *         present(f.rgba, f.width, f.height);    (frame n - 1)
 * and where the loop stops (or pauses), jb_frame_get until
 * jb_frame_pending is 0. The one-frame delay is that loop's choice; a
 * lone pending frame can be collected at once.
 *
 * jb_frame_submit: takes the frame jb_frame would return if it were
 *   called now: the display area, the display mode and the frame alpha
 *   mode (Output) as they are at the call, from VRAM as everything sent
 *   before the call leaves it; with JB_SUBMIT_DEPTH, the depths
 *   jb_frame_depth would return now (none, and no error, with depth
 *   export off or debug IDs on); with JB_SUBMIT_IDS, the IDs jb_frame_ids
 *   would return now (none, and no error, with debug IDs off); and what
 *   jb_frame_stats and jb_frame_projection would give for settings at the
 *   call. While the backend stays healthy, nothing called after it
 *   changes what it took: drawing, VRAM writes, a new frame, jb_set_scale
 *   or any other setting (a later detected failure overrides pending
 *   pixels and any captured plane). On Vulkan it returns once the device
 *   has the work, without waiting for it to be done (it may wait, as any
 *   call that gives the device work may, for earlier batches when the
 *   ring is full; a frame it cannot hold in flight — for want of device
 *   memory or storage-buffer range, or with the display off — it takes at
 *   once, as jb_frame does); the software backend completes capture
 *   during the call using its usual CPU rasterisation and worker threads,
 *   and jb_frame_get then does not wait on a device. At most
 *   JB_FRAMES_IN_FLIGHT frames are pending. Memory for them (pixels, and
 *   the depths or IDs asked for) belongs to the context and is made by
 *   this call, as jb_frame's is: only when a buffer must grow, in each of
 *   JB_FRAMES_IN_FLIGHT + 1 sets that frames take in turn, and now and
 *   then a little for the worker threads (jb_frame). Errors, with
 *   nothing submitted: jb NULL, flags other than JB_SUBMIT_DEPTH and
 *   JB_SUBMIT_IDS, or JB_FRAMES_IN_FLIGHT frames already pending
 *   (JB_ERROR_INVALID_ARGUMENT); no memory (JB_ERROR_OUT_OF_MEMORY). On a
 *   failed device, a valid call with queue room and host memory still
 *   enqueues a failed (black) frame and returns JB_OK (jb_check or a
 *   valid jb_end_frame reports JB_ERROR_DEVICE_LOST once any earlier
 *   sticky error is consumed).
 *
 * jb_frame_get: the oldest pending frame, waiting for it if the backend
 *   has not finished it, into *out:
 *     rgba, width, height: as jb_frame returns them (Output): byte for
 *       byte what jb_frame called at the submit would have returned while
 *       the backend stays healthy;
 *     depth: as jb_frame_depth's at the submit (while healthy), the same
 *       size, or NULL;
 *     ids: as jb_frame_ids's at the submit (while healthy), or NULL
 *       (jb_debug_record describes the draws of the frame jb_end_frame
 *       ended last, which by now may be a later one: collect and look up
 *       descriptions before the next jb_end_frame or turning IDs off, or
 *       copy them — including labels — while current; jb_frame_ids is the
 *       synchronous alternative);
 *     stats: jb_frame_stats's *out at the submit;
 *     projection: jb_frame_projection's *out for settings at the submit,
 *       or NULL where it failed then;
 *     number: frames submitted on the context up to and including this
 *       one, 1 for the first (wrapping uint32_t);
 *     device_lost: 1 when the backend's device had failed by the time the
 *       frame was taken: rgba black (A as jb_frame gives it in the
 *       frame's display and alpha mode), and depth +INFINITY or ids
 *       JB_DEBUG_ID_NONE only for whichever plane was captured (NULL
 *       otherwise). Every frame still pending once the device has failed
 *       comes back so, even one already finished or host-captured before
 *       (a lost device's memory may hold anything; captured stats,
 *       projection and number remain), and jb_frame_get then does not
 *       wait for the device; 0 otherwise.
 *   The pointers belong to the context and stay valid until the next
 *   jb_frame_get or jb_destroy: no jb_frame_submit writes the memory of
 *   the frame jb_frame_get returned last. It never allocates. Errors,
 *   with *out all zero (when out is not NULL): jb or out NULL, or no frame
 *   pending (JB_ERROR_INVALID_ARGUMENT).
 *
 * jb_frame_pending: the frames submitted and not yet taken by
 *   jb_frame_get, 0 to JB_FRAMES_IN_FLIGHT; 0 for jb NULL.
 * jb_frame_ready: 0 for jb NULL or no frame pending; with a frame
 *   pending, 1 when jb_frame_get would not wait on a device (host-
 *   captured — including software and synchronous fallbacks — or device
 *   work finished, or device failed), and 0 otherwise (including when
 *   device progress cannot be read). It never waits.
 *
 * What drains pending work, on Vulkan: on a healthy device, actual
 * synchronous device read-backs (jb_frame and jb_frame_save_png with the
 * display on; jb_frame_depth and jb_frame_ids with an active plane on a
 * shown 15-bit display; jb_vram_read; a completed GP0(C0h) command, whose
 * transfer reads VRAM when given, jb_gpuread then only handing out its
 * words; and partial-word paletted jb_texture_write calls) and switches
 * that rebuild device buffers (jb_set_scale when it reaches buffer
 * replacement; jb_set_depth_export and jb_set_debug_ids when they
 * allocate, replace or drop the device plane — not same-value calls,
 * early refusals, or jb_set_depth_export while debug IDs own the plane)
 * drain everything the device has been given, pending frames' work
 * included, leaving no GPU execution left for jb_frame_get to wait on
 * (calls that skip a device copy do not guarantee a full drain, though
 * submitting GPU work can still wait on batch-ring backpressure). None of
 * them takes, changes or drops a pending frame, and each gives what it
 * gives at its own call, as ever. jb_destroy waits for the device and
 * frees pending frames.
 */
enum { JB_FRAMES_IN_FLIGHT = 2 };
enum { JB_SUBMIT_DEPTH = 1, JB_SUBMIT_IDS = 2 };

typedef struct jb_frame_result {
    const uint8_t *rgba;              /* width x height x 4, as jb_frame */
    int width, height;
    const float *depth;               /* as jb_frame_depth, or NULL */
    const uint32_t *ids;              /* as jb_frame_ids, or NULL */
    const jb_stats *stats;            /* as jb_frame_stats at the submit */
    const jb_projection *projection;  /* as jb_frame_projection, or NULL */
    uint32_t number;                  /* 1 for the first submitted */
    int device_lost;
} jb_frame_result;

JB_API jb_result JB_CALL jb_frame_submit(jb_context *jb, unsigned flags);
JB_API jb_result JB_CALL jb_frame_get(jb_context *jb, jb_frame_result *out);
JB_API int JB_CALL jb_frame_pending(const jb_context *jb);
JB_API int JB_CALL jb_frame_ready(jb_context *jb);

#ifdef __cplusplus
}
#endif

#endif /* JITTERBUG_H */
