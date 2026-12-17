#ifndef AFTERGLOW_H
#define AFTERGLOW_H

#include <stdint.h>

enum {
    DITHER = 1,
    FOG = 2,
    PERSPECTIVE = 4,
    SUBDIVIDE = 8,
    PRECISE = 16,
    CACHE_OFF = 32,
    DEBUG_IDS = 64,
    GUIDED = 128,
    WIDE = 256
};
enum { FPS = 30, LENGTH = 74 * FPS };

/* Seekable, single player. RGBA8, 320*scale by 240*scale (Guided always outputs 960 by 720), valid
   until the next render or shutdown. Out-of-range frames and scales return NULL. */
const uint8_t *render(int frame, int flags, int scale);
/* Optional upfront preparation of the live 6x lens context. */
void afterglow_prepare(void);
uint64_t afterglow_hash(const uint8_t *pixels, int output_scale);
int afterglow_records(void);
int afterglow_primitives(void);
/* Last opaque writer in the final pass. Bench IDs follow the surround scale. */
const uint32_t *afterglow_ids(void);
void afterglow_shutdown(void);
/* Worker threads of every context created from now on (jb_config.threads);
   0, the default, keeps the player's own (2 at 1x, 8 above). Call before
   the first render or after afterglow_shutdown. */
void afterglow_set_threads(int threads);

#endif
