/*
 * Roll back immediate and queued drawing, transfers, and 1x resolves.
 * Check that configuration changes are rejected during a checkpoint.
 * On the backend JB_TEST_BACKEND names (backend_select.h); the raw 1x VRAM
 * is read through its test-only operations. Each case runs at 1x on one
 * thread (drawn at once) and on four (queued), and at 3x on one.
 *
 *   test_checkpoint [--1x]
 *
 * --1x: the 1x cases only, for a backend without the scaled pass; the
 * reconfiguration after rollback then changes the threads, not the scale.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backend_select.h"
#include "core/context.h"

enum { RED = 0x001f, GREEN = 0x03e0, BLUE = 0x7c00 };

static void check(int scale, const char *label, int got, int want)
{
    if (got == want)
        return;
    fprintf(stderr, "%dx %s: got %d, want %d\n", scale, label, got, want);
    exit(1);
}

static uint16_t pixel(jb_context *ctx, int x, int y)
{
    uint16_t value;

    jbi_store(ctx, x, y, 1, 1, &value);
    return value;
}

/* A 1x pixel as the released work left it (backend.h, read_raw): queued
   primitives not drawn, stale tiles not filled in. */
static uint16_t raw_1x(jb_context *ctx, int x, int y)
{
    uint16_t value;

    jbt_ops(ctx)->read_raw(jbi_context_backend(ctx), JBI_PLANE_1X, x, y, 1, 1, &value);
    return value;
}

static void run(int scale, int threads, int only_1x)
{
    const uint32_t original[] = {0xe3000000u, 0xe407ffffu, 0xe5000001u,
                                 0x68ff0000u, 96u | 96u << 16};
    const uint32_t temporary[] = {0xe5000004u, 0x6800ff00u, 32u | 32u << 16};
    const uint16_t upload[] = {GREEN, BLUE};
    jbi_config cfg;
    jb_context *ctx;
    uint16_t resolved;

    jbi_config_default(&cfg);
    cfg.scale = scale;
    cfg.threads = threads;
    ctx = jbt_create(&cfg);
    jbi_fill(ctx, 32, 32, 16, 1, 0xffu);
    jbi_gp0(ctx, original, sizeof original / sizeof original[0]);
    check(scale, "begin", jbi_checkpoint_begin(ctx), JBI_CHECKPOINT_OK);
    check(scale, "nested begin", jbi_checkpoint_begin(ctx), JBI_CHECKPOINT_ACTIVE);
    check(scale, "scale guard", jbi_configure(ctx, scale + 1, 0, 2), scale);
    check(scale, "thread guard", jbi_set_threads(ctx, 2), 0);
    jbi_set_clut_cache(ctx, 0);
    check(scale, "palette mode guard", jbi_clut_cache(ctx), 1);
    jbi_set_texture_mapping(ctx, 1);
    check(scale, "texture mapping guard", jbi_texture_mapping(ctx), 0);
    jbi_set_exact_1x(ctx, 1);

    jbi_gp0(ctx, temporary, sizeof temporary / sizeof temporary[0]);
    check(scale, "temporary draw", pixel(ctx, 36, 32), GREEN);
    check(scale, "1x rasterization guard", raw_1x(ctx, 36, 32),
          scale > 1 ? RED : GREEN);
    jbi_store_1x(ctx, 97, 96, 1, 1, &resolved);
    check(scale, "earlier draw pending when checkpoint began", resolved, BLUE);
    jbi_fill(ctx, 64, 64, 16, 1, 0xffu);
    jbi_load(ctx, JBI_VRAM_W - 1, 511, 2, 1, upload);
    jbi_copy(ctx, JBI_VRAM_W - 1, 511, 120, 120, 2, 1);
    check(scale, "temporary fill", pixel(ctx, 64, 64), RED);
    check(scale, "temporary wrapped upload", pixel(ctx, 0, 511), BLUE);
    check(scale, "temporary copy", pixel(ctx, 121, 120), BLUE);

    jbi_checkpoint_rollback(ctx);
    check(scale, "drawing offset restored", ctx->draw.off_x, 1);
    check(scale, "original pixel restored", pixel(ctx, 36, 32), RED);
    check(scale, "fill restored", pixel(ctx, 64, 64), 0);
    check(scale, "wrapped upload restored", pixel(ctx, 0, 511), 0);
    check(scale, "copy restored", pixel(ctx, 121, 120), 0);
    check(scale, "raw 1x before resolve", raw_1x(ctx, 97, 96), scale > 1 ? 0 : BLUE);
    jbi_store_1x(ctx, 97, 96, 1, 1, &resolved);
    check(scale, "stale tile restored", resolved, BLUE);

    if (only_1x) {
        int other = threads == 1 ? 4 : 1;

        check(scale, "thread change after rollback", jbi_set_threads(ctx, other) != 0, 1);
        check(scale, "begin after thread change", jbi_checkpoint_begin(ctx), JBI_CHECKPOINT_OK);
    } else {
        check(scale, "scale change after rollback", jbi_configure(ctx, scale + 1, 0, 1),
              scale + 1);
        check(scale, "begin after scale change", jbi_checkpoint_begin(ctx), JBI_CHECKPOINT_OK);
    }
    jbi_checkpoint_rollback(ctx);
    jbt_destroy(ctx);
}

int main(int argc, char **argv)
{
    int only_1x = argc == 2 && strcmp(argv[1], "--1x") == 0;

    /* Unbuffered, so that a run stopped from outside leaves its output
       (Windows' runtime has no line buffering). */
    setvbuf(stdout, NULL, _IONBF, 0);

    if (argc > 1 && !only_1x) {
        fprintf(stderr, "usage: test_checkpoint [--1x]\n");
        return 2;
    }
    run(1, 1, only_1x);
    run(1, 4, only_1x);
    if (!only_1x)
        run(3, 1, 0);
    return 0;
}
