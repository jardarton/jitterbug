/*
 * The Vulkan backend's VRAM transfers and scanout (backend.h), with the
 * software backend's semantics (src/soft/transfer.c, scanout.c) at 1x:
 * fills queued through the queue policy, loads staged and drawn by
 * load.comp, copies by copy.comp or, where source and destination share
 * words, copy_rows.comp, stores and scanouts read back whole VRAM rows.
 */
#include <string.h>

#include "vk/vk_state.h"

/* ------------------------------------------------------------------------ */
/* Fills */

/* Queued like a primitive, as the policy's record (jbi_policy_fill); the
   sink keeps it (vk.c) and jbi_vk_fill_queue draws the queue. */
void jbi_vk_op_fill(jbi_backend *b, int x, int y, int w, int h, uint16_t color)
{
    jbi_policy_fill(&((jbi_vk *)b)->policy, x, y, w, h, color);
}

/* Record numbers a fill dispatch's tiles list at most: a full queue of
   whole-VRAM fills (8192 x 512 tiles) is drawn in several dispatches. */
enum { FILL_BINS = 65536 };

/* The tiles a fill covers, and how many. */
static uint32_t fill_tiles(const jbi_fill_rec *f, jbi_tiles *t)
{
    uint32_t n = 0;

    memset(t, 0, sizeof *t);
    jbi_tiles_mark(t, f->x, f->y, f->w, f->h);
    for (int r = 0; r < JBI_TILE_ROWS; ++r)
        n += (uint32_t)__builtin_popcount(t->row[r]);
    return n;
}

/*
 * The queue's fills in order (the policy's FLUSH or ALONE), binned into
 * the 32x32-pixel tiles they cover: per dispatch, the records, one header
 * per tile with records (the tile, and the range of its record numbers)
 * and the record numbers, tile by tile in queue order, all in staging.
 * fill.comp gives each tile a workgroup. A chunk of the queue that would
 * bin more than FILL_BINS goes in a dispatch of its own, after the one
 * before (the barrier between them keeps the order).
 */
void jbi_vk_fill_queue(jbi_vk *s)
{
    _Static_assert(sizeof(jbi_fill_rec) == 8 * sizeof(uint32_t), "fill.comp reads 8 words");
    enum { TILES = JBI_TILE_ROWS * JBI_TILE_COLS };
    int first = 0;

    while (first < s->nfills && !s->failed) {
        uint32_t count[TILES] = {0}, at[TILES], bins = 0, ntiles = 0, pos = 0, push[3], off;
        uint32_t *recs, *head, *index;
        jbi_tiles t;
        int end = first;

        while (end < s->nfills) {
            uint32_t n = fill_tiles(&s->fills[end], &t);

            if (end > first && bins + n > FILL_BINS)
                break;
            bins += n;
            for (int r = 0; r < JBI_TILE_ROWS; ++r)
                for (int c = 0; c < JBI_TILE_COLS; ++c)
                    if (t.row[r] & (1u << c))
                        ++count[r * JBI_TILE_COLS + c];
            ++end;
        }
        for (int i = 0; i < TILES; ++i)
            ntiles += count[i] != 0;
        if (!jbi_vk_reserve(s,
                            (size_t)(end - first) * sizeof *s->fills +
                                (ntiles * 3 + bins) * sizeof(uint32_t),
                            &off))
            return;
        recs = jbi_vk_staged(s, off);
        memcpy(recs, s->fills + first, (size_t)(end - first) * sizeof *s->fills);
        head = recs + (end - first) * 8;
        index = head + ntiles * 3;
        for (int i = 0; i < TILES; ++i) {
            if (count[i] == 0)
                continue;
            *head++ = (uint32_t)i; /* column | row << 5 */
            *head++ = pos;
            *head++ = count[i];
            at[i] = pos;
            pos += count[i];
        }
        for (int k = first; k < end; ++k) {
            (void)fill_tiles(&s->fills[k], &t);
            for (int r = 0; r < JBI_TILE_ROWS; ++r)
                for (int c = 0; c < JBI_TILE_COLS; ++c)
                    if (t.row[r] & (1u << c))
                        index[at[r * JBI_TILE_COLS + c]++] = (uint32_t)(k - first);
        }
        push[0] = off / 4;
        push[1] = off / 4 + (uint32_t)(end - first) * 8;
        push[2] = push[1] + ntiles * 3;
        jbi_vk_dispatch(s, JBI_VK_PIPE_FILL, push, sizeof push, ntiles, 1);
        first = end;
    }
}

/* ------------------------------------------------------------------------ */
/* Loads */

/*
 * The caller's pixels are copied into the open batch's staging before
 * this returns, packed two to a 32-bit word with rows an even number of
 * pixels apart, so that consecutive rows of one transfer are contiguous
 * and GP0's row-by-row loads (src/core/gp0.c, load_words) become one
 * dispatch (vk.c, "Loads"). Nothing waits for the device.
 */
static void stage_load(jbi_vk *s, int x, int y, int w, int h, const uint16_t *src, jbi_mask mask)
{
    jbi_vk_load *l = &s->load;
    uint32_t pitch = (uint32_t)(w + (w & 1)), off, *d;

    if (s->failed)
        return;
    if (!jbi_vk_reserve(s, (size_t)pitch * h * 2, &off))
        return;
    d = jbi_vk_staged(s, off);
    for (int j = 0; j < h; ++j, src += w, d += pitch / 2) {
        int i;

        for (i = 0; i + 1 < w; i += 2)
            d[i / 2] = src[i] | (uint32_t)src[i + 1] << 16;
        if (i < w)
            d[i / 2] = src[i];
    }
    if (l->active && l->x == (uint32_t)x && l->w == (uint32_t)w &&
        ((l->y + l->h) & (JBI_VRAM_H - 1)) == (uint32_t)y && l->h + (uint32_t)h <= JBI_VRAM_H &&
        l->src + l->pitch * l->h == off / 2 &&
        l->mask.check == mask.check && l->mask.set == mask.set) {
        /* The next rows of the same transfer: no row is written twice
           (at most 512 rows), so drawing them together is drawing them in
           turn. */
        l->h += (uint32_t)h;
        return;
    }
    jbi_vk_emit_load(s);
    l->active = 1;
    l->x = (uint32_t)x;
    l->y = (uint32_t)y;
    l->w = (uint32_t)w;
    l->h = (uint32_t)h;
    l->src = off / 2;
    l->pitch = pitch;
    l->mask = mask;
}

void jbi_vk_op_load(jbi_backend *b, int x, int y, int w, int h, const uint16_t *src,
                    jbi_mask mask)
{
    jbi_vk *s = (jbi_vk *)b;

    jbi_policy_load(&s->policy);
    stage_load(s, x, y, w, h, src, mask);
}

/* POKE (backend.h, write_raw): a load with no mask, recorded after the
   released work and before anything queued, which the policy does not
   hear of, so nothing queued is drawn first. */
void jbi_vk_write_raw(jbi_vk *s, int x, int y, int w, int h, const uint16_t *src)
{
    jbi_mask none;

    none.check = 0;
    none.set = 0;
    stage_load(s, x, y, w, h, src, none);
}

/* ------------------------------------------------------------------------ */
/* Reading VRAM back */

/*
 * VRAM rows y..y + h - 1 (wrapping) as the device has them once
 * everything recorded before has run, whole rows of 512 words from the
 * readback buffer's start; NULL once the device failed. Waits.
 */
static const uint32_t *read_rows(jbi_vk *s, int y, int h)
{
    const VkDeviceSize row = JBI_VRAM_W * 2;
    VkBufferCopy regions[2];
    VkMemoryBarrier host;
    VkCommandBuffer c;
    uint32_t n = 1, first = (uint32_t)(h < JBI_VRAM_H - y ? h : JBI_VRAM_H - y), off;

    if (!jbi_vk_reserve(s, 0, &off))
        return NULL;
    c = jbi_vk_cmd(s);
    if (c == VK_NULL_HANDLE)
        return NULL;
    regions[0].srcOffset = (VkDeviceSize)y * row;
    regions[0].dstOffset = 0;
    regions[0].size = first * row;
    if ((uint32_t)h > first) {
        regions[1].srcOffset = 0;
        regions[1].dstOffset = first * row;
        regions[1].size = ((uint32_t)h - first) * row;
        n = 2;
    }
    s->dev.vk.CmdCopyBuffer(c, s->vram.buf, s->readback.buf, n, regions);
    ++s->copies;
    /* The copy's writes, visible to the host once the wait below sees the
       batch finished. */
    memset(&host, 0, sizeof host);
    host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    s->dev.vk.CmdPipelineBarrier(c, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                                 1, &host, 0, NULL, 0, NULL);
    jbi_vk_finish(s);
    if (!s->failed) {
        VkResult r = jbi_vk_buffer_invalidate(&s->dev, &s->readback, 0, (VkDeviceSize)h * row);

        if (r != VK_SUCCESS)
            jbi_vk_fail(s, "vkInvalidateMappedMemoryRanges", r);
    }
    return s->failed ? NULL : s->readback.map;
}

static uint16_t pixel(const uint32_t *row, int x);

/* Tests (vk.h): n palette-pool entries from entry `at`, after the
   recorded work; the queue stays queued. */
int jbi_vk_read_pool(jbi_vk *s, int at, int n, uint16_t *dst)
{
    VkBufferCopy region;
    VkMemoryBarrier host;
    VkCommandBuffer c;
    uint32_t off;

    if (at < 0 || n < 1 || at + n > JBI_VK_POOL_ENTRIES || !jbi_vk_reserve(s, 0, &off))
        return 0;
    c = jbi_vk_cmd(s);
    if (c == VK_NULL_HANDLE)
        return 0;
    region.srcOffset = (VkDeviceSize)at * 2;
    region.dstOffset = 0;
    region.size = (VkDeviceSize)n * 2;
    s->dev.vk.CmdCopyBuffer(c, s->pool.buf, s->readback.buf, 1, &region);
    memset(&host, 0, sizeof host);
    host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    s->dev.vk.CmdPipelineBarrier(c, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0,
                                 1, &host, 0, NULL, 0, NULL);
    jbi_vk_finish(s);
    if (s->failed || jbi_vk_buffer_invalidate(&s->dev, &s->readback, 0, region.size) != VK_SUCCESS)
        return 0;
    /* Entry at + i was copied to byte 2i: the half i & 1 of word i / 2, as
       the device wrote it. */
    for (int i = 0; i < n; ++i)
        dst[i] = pixel(s->readback.map, i);
    return 1;
}

/* Pixel x of a row of words. */
static uint16_t pixel(const uint32_t *row, int x)
{
    return (uint16_t)(row[x >> 1] >> ((x & 1) * 16));
}

/* CAPTURE (backend.h, read_raw): the rectangle (inside VRAM) as the
   released work left it: what has been recorded runs, the queue stays
   queued. */
void jbi_vk_read_raw(jbi_vk *s, int x, int y, int w, int h, uint16_t *dst)
{
    const uint32_t *rows = read_rows(s, y, h);

    if (rows == NULL) {
        memset(dst, 0, (size_t)w * h * sizeof *dst);
        return;
    }
    for (int j = 0; j < h; ++j, rows += JBI_VK_WORDS_W)
        for (int i = 0; i < w; ++i)
            *dst++ = pixel(rows, x + i);
}

void jbi_vk_op_store(jbi_backend *b, int x, int y, int w, int h, uint16_t *dst)
{
    jbi_vk *s = (jbi_vk *)b;
    const uint32_t *rows;

    jbi_policy_store(&s->policy);
    rows = read_rows(s, y, h);
    if (rows == NULL) {
        memset(dst, 0, (size_t)w * h * sizeof *dst);
        return;
    }
    for (int j = 0; j < h; ++j, rows += JBI_VK_WORDS_W)
        for (int i = 0; i < w; ++i)
            *dst++ = pixel(rows, (x + i) & (JBI_VRAM_W - 1));
}

/* ------------------------------------------------------------------------ */
/* Copies */

/* Whether the cyclic ranges [a, a + na) and [b, b + nb) modulo m meet
   (1 <= na, nb <= m, m a power of two). */
static int ranges_meet(uint32_t a, uint32_t na, uint32_t b, uint32_t nb, uint32_t m)
{
    return ((b - a) & (m - 1)) < na || ((a - b) & (m - 1)) < nb;
}

static uint32_t words_of(int x, int w)
{
    uint32_t n = (uint32_t)(((x + w - 1) >> 1) - (x >> 1) + 1);

    return n > JBI_VK_WORDS_W ? JBI_VK_WORDS_W : n;
}

/*
 * Row by row, each row read completely before it is written, as
 * src/soft/transfer.c copies. When no word the copy reads is one it
 * writes (the source's rows or its words along a row miss the
 * destination's), that is every pixel at once (copy.comp); otherwise one
 * workgroup goes through the rows in order (copy_rows.comp). Words, not
 * pixels: an invocation rewrites the whole destination word it owns, so a
 * source pixel in it, even one not copied over, would race.
 */
void jbi_vk_op_copy(jbi_backend *b, int sx, int sy, int dx, int dy, int w, int h, jbi_mask mask)
{
    jbi_vk *s = (jbi_vk *)b;
    uint32_t push[9], sw = words_of(sx, w), dw = words_of(dx, w), off;
    int meet;

    jbi_policy_copy(&s->policy, sx, sy, dx, dy, w, h);
    if (s->failed)
        return;
    meet = ranges_meet((uint32_t)sy, (uint32_t)h, (uint32_t)dy, (uint32_t)h, JBI_VRAM_H) &&
           ranges_meet((uint32_t)sx >> 1, sw, (uint32_t)dx >> 1, dw, JBI_VK_WORDS_W);
    push[0] = (uint32_t)sx;
    push[1] = (uint32_t)sy;
    push[2] = (uint32_t)dx;
    push[3] = (uint32_t)dy;
    push[4] = (uint32_t)w;
    push[5] = (uint32_t)h;
    push[6] = mask.check != 0;
    push[7] = mask.set;
    push[8] = dw;
    if (!jbi_vk_reserve(s, 0, &off))
        return;
    if (meet)
        jbi_vk_dispatch(s, JBI_VK_PIPE_COPY_ROWS, push, sizeof push, 1, 1);
    else
        jbi_vk_dispatch(s, JBI_VK_PIPE_COPY, push, sizeof push, (dw + 127) / 128, (uint32_t)h);
}

/* ------------------------------------------------------------------------ */
/* Scanout */

/* As src/soft/scanout.c at 1x: the default area and limits shared with it
   (jbi_display_area), the rows the area covers read back, and the frame
   formatted from them on the CPU. */
int jbi_vk_op_scanout(jbi_backend *b, int x0, int y0, int w0, int h0, int rgb24_mode,
                      int enabled, void *pixels, int *width, int *height, int *stride_out)
{
    jbi_vk *s = (jbi_vk *)b;
    uint8_t *frame = pixels;
    const uint32_t *rows = NULL;
    int w, h, rgb24, stride, x = x0 & (JBI_VRAM_W - 1);

    jbi_display_area(w0, h0, rgb24_mode, &w, &h, &rgb24);
    stride = rgb24 ? w * 3 : w * 2;
    jbi_policy_scanout(&s->policy, x0, y0, w, h, rgb24, enabled);
    if (enabled)
        rows = read_rows(s, y0 & (JBI_VRAM_H - 1), h);
    if (rows == NULL) {
        memset(frame, 0, (size_t)stride * h); /* display off: black */
    } else {
        for (int row = 0; row < h; ++row, rows += JBI_VK_WORDS_W) {
            uint8_t *d = frame + (size_t)row * stride;

            if (rgb24) {
                /* The row's bytes as the display fetch sees them: each
                   pixel low byte first, from the byte address of x. */
                for (int i = 0; i < w * 3; ++i) {
                    int at = (x * 2 + i) & (JBI_VRAM_W * 2 - 1);

                    d[i] = (uint8_t)(pixel(rows, at >> 1) >> ((at & 1) * 8));
                }
            } else {
                for (int i = 0; i < w; ++i) {
                    uint16_t p = pixel(rows, (x + i) & (JBI_VRAM_W - 1));

                    d[2 * i] = (uint8_t)p;
                    d[2 * i + 1] = (uint8_t)(p >> 8);
                }
            }
        }
    }
    *width = w;
    *height = h;
    *stride_out = stride;
    return rgb24 ? JBI_SCANOUT_RGB24 : JBI_SCANOUT_BGR555;
}
