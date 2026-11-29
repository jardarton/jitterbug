/*
 * jb-bench's backend choice (backend.c), in builds with the Vulkan backend
 * (JB_BENCH_VK). C99.
 */
#ifndef JB_BENCH_BACKEND_H
#define JB_BENCH_BACKEND_H

#include <jitterbug.h>

/* Nonzero: every context from here on is made on Vulkan (never falling
   back to software); zero: jb_create's own, the software backend. */
void jb_bench_use_vk(int vk);
/* The Vulkan device a context runs on, or NULL if it is not on Vulkan. */
const char *jb_bench_device(jb_context *jb);
/* Primitives a context on Vulkan left undrawn (none, unless the backend
   lacks something: a run with any is not a fair timing). */
long jb_bench_undrawn(jb_context *jb);

#endif
