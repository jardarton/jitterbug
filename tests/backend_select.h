/*
 * The backend a test runs on, and the test-only operations it reaches it
 * through (src/core/backend.h, jbi_backend_test), for the tests that run
 * on any backend: seed_replay, seed_multi, seed_rtt, seed_fixes, gpu_smoke,
 * checkpoint, and the parity runner (parity.c).
 *
 * The backend is named by the environment variable JB_TEST_BACKEND:
 *   soft              the software backend (also when unset or empty);
 *   vk                the Vulkan backend (src/vk), when the build has it
 *                     (JB_TEST_VK); otherwise the test fails, exit status
 *                     2, rather than run on soft;
 *   soft-broken-copy  the software backend with every VRAM-to-VRAM copy
 *                     changing its first destination pixel afterwards: a
 *                     backend known to be wrong, which shows a test (or the
 *                     parity runner) catches a backend's error and really
 *                     runs on the backend it was given;
 *   soft-drop-last-fill  the software backend losing the last fill of a
 *                     batch when the batch is finished by a flush
 *                     (backend_select.c): a backend that forgets queued
 *                     work, which only finishing the queue shows;
 *   soft-merged-loads  the software backend losing the first row of a load
 *                     that comes straight after another (backend_select.c):
 *                     a fault of batching, which a raw read between the two
 *                     loads hides;
 *   soft-phantom-undrawn  the software backend, drawing everything, that
 *                     reports one primitive it did not draw once it has
 *                     been given any (jbt_unsupported_draws): a backend
 *                     that does not support everything yet, whose pixels
 *                     agree;
 *   vk-phantom-undrawn  the Vulkan backend, drawing everything, that
 *                     counts every rectangle among the primitives it did
 *                     not draw (jbi_vk_options.phantom_rects): the same on
 *                     Vulkan's own count, which nothing else makes
 *                     nonzero;
 *   vk-wide           the Vulkan backend drawing every affine scaled
 *                     triangle by its 128-bit route
 *                     (jbi_vk_options.force_wide), the reference the
 *                     64-bit route (records not JBI_RM_WIDE) is compared
 *                     with on the device (parity_vk_wide_*), as
 *                     hires_wide compares soft's two;
 *   vk-px-shared      the Vulkan backend keeping draw.comp's pixels in
 *                     workgroup memory on any device
 *                     (jbi_vk_options.px_shared), as it does on a GPU, so
 *                     that a CPU device (lavapipe, which keeps them in
 *                     arrays of each invocation's own) tests that code
 *                     too (parity_px_shared_*_vk);
 *   vk-no-depth-share the Vulkan backend evaluating every triangle's depth
 *                     on its own, never from its perspective-correct W
 *                     plane (jbi_vk_options.no_depth_share), as for depths
 *                     not 2^k times the texture's, which the console's
 *                     never are (parity_no_depth_share_*_vk).
 * Any other name, or a backend that cannot be created (with why:
 * unsupported or out of memory), also fails with exit status 2.
 *
 * `JB_TEST_BACKEND=vk ctest -L backend` runs every test labelled
 * "backend" (tests/CMakeLists.txt) on the Vulkan backend.
 */
#ifndef JB_TEST_BACKEND_SELECT_H
#define JB_TEST_BACKEND_SELECT_H

#include <stdint.h>

#include "core/backend.h"
#include "core/config.h"
#include "core/context.h"

/* JB_TEST_BACKEND, or "soft". */
const char *jbt_backend_name(void);

/* The factory and user data for a backend name (above): 0, or -1 when no
   such backend is built into this test (*why says so). The software
   backend is factory NULL. */
int jbt_backend_lookup(const char *name, jbi_backend_factory *factory, void **user,
                       const char **why);

/* cfg's backend set to the one JB_TEST_BACKEND names; exits with status 2
   when there is none. */
void jbt_config(jbi_config *cfg);

/* jbi_context_create on JB_TEST_BACKEND's backend (cfg NULL: the
   defaults). Never NULL: when the context cannot be created the test
   exits with status 2, saying why. */
jb_context *jbt_create(const jbi_config *cfg);

/* The context's test-only operations; exits with status 2 for a backend
   without them. */
const jbi_backend_test *jbt_ops(jb_context *ctx);

/* Whether a plane (JBI_PLANE_1X, JBI_PLANE_SCALED) exists, and its size. */
int jbt_plane_size(jb_context *ctx, int plane, int *width, int *height);

/*
 * The whole raw plane (backend.h, read_raw: no flush, no resolve) into
 * *buf, which is grown to fit (*cap pixels; both may start 0 and NULL).
 * Returns *buf, or NULL when the plane does not exist. Exits with status 2
 * without memory.
 */
uint16_t *jbt_plane_read(jb_context *ctx, int plane, uint16_t **buf, size_t *cap, int *width,
                         int *height);

/* FNV-1a over a whole raw plane, each pixel low byte first
   (tests/seed/FORMAT.md, "Hash"), read in bands; 0 when it does not
   exist. */
uint64_t jbt_plane_hash(jb_context *ctx, int plane);

/* The primitives the context's backend was given and did not draw
   because it does not support them yet (the Vulkan backend before its
   later phases: jbi_vk_unsupported_draws; soft-phantom-undrawn's one);
   0 for the others. A test
   comparing such a backend's pixels must fail, not pass by luck. */
long jbt_unsupported_draws(jb_context *ctx);

/*
 * The context's undrawn primitives (jbt_unsupported_draws) counted for the
 * process, with a FAIL line saying how many when there are any; returns
 * them. Once any context has been counted with some, the process exits
 * with status 1 however main returns (an exit handler), so a run on a
 * backend that left primitives undrawn fails rather than passes by luck,
 * whatever its checks found. Thread-safe. jbt_destroy does it for a
 * context it destroys; a test destroying a context otherwise (jb_destroy)
 * calls it first.
 */
long jbt_note_undrawn(jb_context *ctx);

/* jbt_note_undrawn, then the context destroyed (jbi_context_destroy; one
   made through the public API is the test's to jb_destroy after
   jbt_note_undrawn). */
void jbt_destroy(jb_context *ctx);

/* What tests read from the software backend directly before, through the
   test-only operations, into *buf as jbt_plane_read does:
     jbt_vram: everything finished and every stale tile filled in, then
       the 1x plane (jbi_soft_vram);
     jbt_drawn: everything finished, then the scaled plane, or the 1x one
       at 1x (jbi_soft_hires_vram). */
uint16_t *jbt_vram(jb_context *ctx, uint16_t **buf, size_t *cap);
uint16_t *jbt_drawn(jb_context *ctx, uint16_t **buf, size_t *cap, int *width, int *height);

#endif
