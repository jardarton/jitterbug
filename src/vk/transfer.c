/*
 * The Vulkan backend's VRAM transfers and scanout (backend.h), with the
 * software backend's semantics (src/soft/transfer.c, scanout.c): fills
 * queued through the queue policy (and drawn with the other primitives,
 * draw.c, into both planes above 1x), loads staged and drawn by load.comp
 * into both planes, copies in each plane by copy.comp or, where source and
 * destination share words, copy_rows.comp, stores read back whole plane
 * rows (a store above 1x, averaged on the device: scaled.c), and scanouts
 * packed on the device (scanout.comp) and read back at once.
 */
#include <string.h>

#include "vk/vk_state.h"

/* ------------------------------------------------------------------------ */
/* Fills */

/* Queued like a primitive, as the policy's record (jbi_policy_fill); the
   sink keeps it with the others (vk.c, "Drawing"; draw.c). */
void jbi_vk_op_fill(jbi_backend *b, int x, int y, int w, int h, uint16_t color)
{
    jbi_policy_fill(&((jbi_vk *)b)->policy, x, y, w, h, color);
}

/* ------------------------------------------------------------------------ */
/* Loads */

/* The rows of a load's target: VRAM's for a load and a raw 1x write, the
   scaled plane's for a raw write into it. */
static uint32_t target_rows(const jbi_vk *s, int target)
{
    return target == JBI_VK_LOAD_RAW_SCALED ? (uint32_t)(JBI_VRAM_H * s->scale) : JBI_VRAM_H;
}

/* The work of a load's row of w pixels (draw.c, "Work"): each pixel
   written once, and above 1x N x N times more in the scaled plane. */
static uint64_t load_row_work(const jbi_vk *s, int target, int w)
{
    uint64_t n = (uint64_t)s->scale;

    return (uint64_t)w * JBI_VK_WORK_MOVE * (target == JBI_VK_LOAD_PLANES && n > 1 ? 1 + n * n : 1);
}

/*
 * The caller's pixels are copied into the open batch's staging before
 * this returns, packed two to a 32-bit word with rows an even number of
 * pixels apart, so that consecutive rows of one transfer are contiguous
 * and GP0's row-by-row loads (src/core/gp0.c, load_words) become one
 * dispatch a plane (vk.c, "Loads"). Nothing waits for the device. h rows
 * of w pixels must fit the staging (JBI_VK_STAGING).
 */
static void stage_load(jbi_vk *s, int target, int x, int y, int w, int h, const uint16_t *src,
                       jbi_mask mask)
{
    jbi_vk_load *l = &s->load;
    uint32_t pitch = (uint32_t)(w + (w & 1)), off, *d, rows = target_rows(s, target);

    if (s->failed)
        return;
    if (!jbi_vk_reserve_work(s, (size_t)pitch * h * 2, load_row_work(s, target, w) * (uint64_t)h,
                             &off))
        return;
    d = jbi_vk_staged(s, off);
    for (int j = 0; j < h; ++j, src += w, d += pitch / 2) {
        int i;

        for (i = 0; i + 1 < w; i += 2)
            d[i / 2] = src[i] | (uint32_t)src[i + 1] << 16;
        if (i < w)
            d[i / 2] = src[i];
    }
    if (l->active && l->target == target && l->x == (uint32_t)x && l->w == (uint32_t)w &&
        (l->y + l->h) % rows == (uint32_t)y && l->h + (uint32_t)h <= rows &&
        l->src + l->pitch * l->h == off / 2 &&
        l->mask.check == mask.check && l->mask.set == mask.set) {
        /* The next rows of the same transfer: no row is written twice
           (at most the target's rows), so drawing them together is
           drawing them in turn. */
        l->h += (uint32_t)h;
        return;
    }
    jbi_vk_emit_load(s);
    l->active = 1;
    l->target = target;
    l->x = (uint32_t)x;
    l->y = (uint32_t)y;
    l->w = (uint32_t)w;
    l->h = (uint32_t)h;
    l->src = off / 2;
    l->pitch = pitch;
    l->mask = mask;
}

/* A load in bands of rows, each as much work as the open batch has room
   for (one row at least): the rows of a band staged together, which the
   next band's continue where no submission came between. */
static void stage_loads(jbi_vk *s, int target, int x, int y, int w, int h, const uint16_t *src,
                        jbi_mask mask)
{
    uint64_t row = load_row_work(s, target, w);
    uint32_t rows = target_rows(s, target);

    for (int j = 0; j < h;) {
        uint32_t n = jbi_vk_pieces(s, row, (uint32_t)(h - j));

        if (n == 0)
            return;
        stage_load(s, target, x, (int)(((uint32_t)y + (uint32_t)j) % rows), w, (int)n,
                   src + (size_t)j * w, mask);
        j += (int)n;
    }
}

/* A CPU upload can prove complete 32x32 tiles opaque without a
   readback. Require every word to be nonzero and its top bit
   clear: a replacement even when blending is enabled. Only set
   bits after a load into both planes, including every sub-texel.
   Partial tiles and masked or wrapping writes lose the proof. */
static void forget_area(jbi_vk *s, int x, int y, int w, int h)
{
    jbi_tiles t = {{0}};

    jbi_tiles_mark(&t, x, y, w, h);
    if (h == 1 && (unsigned)y < JBI_VRAM_H && x >= 0 && w > 0 && x <= JBI_VRAM_W - w) {
        /* A palette animation often rewrites half a tile row.
           Preserve proofs for its neighbours, even in the same tile. */
        uint64_t left = UINT64_MAX << (x / 16);
        uint64_t right = UINT64_MAX >> (63 - (x + w - 1) / 16);

        s->opaque.clut[y] &= ~(left & right);
        jbi_vk_forget_direct(s, &t);
    } else
        jbi_vk_forget_opacity(s, &t);
    jbi_vk_reuse_changed(s, &t, h == 1 ? y : -1);
}

static void loaded_tiles(jbi_vk *s, int x, int y, int w, int h, const uint16_t *src, jbi_mask mask)
{
    enum { TILE = 1 << JBI_TILE_SHIFT };

    forget_area(s, x, y, w, h);
    if (mask.check || mask.set || x < 0 || y < 0 || x > JBI_VRAM_W - w ||
        y > JBI_VRAM_H - h || s->failed)
        return;
    if (h == 1 && w >= 16) {
        /* For paletted draws with blending off only zero matters.
           A group is proved only by a complete upload. */
        for (int i = (x + 15) / 16; i < (x + w) / 16; ++i) {
            int bad = 0;

            for (int k = 0; k < 16; ++k)
                bad |= src[i * 16 - x + k] == 0;
            if (!bad) {
                s->opaque.clut[y] |= UINT64_C(1) << i;
                s->opaque.palettes.row[y >> JBI_TILE_SHIFT] |= 1u << (i / 2);
            }
        }
    }
    if (w < TILE || h < TILE)
        return;
    for (int j = (y + TILE - 1) / TILE; j < (y + h) / TILE; ++j) {
        for (int i = (x + TILE - 1) / TILE; i < (x + w) / TILE; ++i) {
            const uint16_t *p = src + (size_t)(j * TILE - y) * w + (i * TILE - x);
            unsigned bad = 0;

            for (int r = 0; r < TILE && !bad; ++r)
                for (int k = 0; k < TILE; ++k)
                    bad |= (unsigned)p[r * w + k] - 1u >= 0x7fffu;
            if (!bad)
                s->opaque.direct.row[j] |= 1u << i;
        }
    }
}

void jbi_vk_op_load(jbi_backend *b, int x, int y, int w, int h, const uint16_t *src,
                    jbi_mask mask)
{
    jbi_vk *s = (jbi_vk *)b;
    int ahead = 0;

    jbi_policy_load(&s->policy);
    jbi_vk_low_access(s, x, y, w, h, 1);

    /* At 1x a released run can span an unrelated upload. Stage
       these rows ahead of the run, even across a submission. Older
       palette snapshots still precede the load (jbi_vk_cmd). */
    if (s->released) {
        jbi_tiles dst = {{0}};

        jbi_tiles_mark(&dst, x, y, w, h);
        ahead = !jbi_tiles_meet(&dst, &s->queue_reads) && !jbi_tiles_meet(&dst, &s->queue_writes);
        if (ahead) {
            if (s->snaps.count)
                jbi_vk_emit_snapshots(s);
            s->released = 0;
        }
    }
    stage_loads(s, JBI_VK_LOAD_PLANES, x, y, w, h, src, mask);
    if (ahead)
        s->released = s->nrecs > 0;
    loaded_tiles(s, x, y, w, h, src, mask);
}

/* POKE (backend.h, write_raw): a load with no mask into one plane alone,
   in its own pixels, recorded after the released work and before
   anything queued, which the policy does not hear of, so nothing queued
   is drawn first. A scaled plane's rectangle may be more than one staging
   holds: it goes in bands of rows that fit. */
void jbi_vk_write_raw(jbi_vk *s, int plane, int x, int y, int w, int h, const uint16_t *src)
{
    int target = plane == JBI_PLANE_1X ? JBI_VK_LOAD_RAW_1X : JBI_VK_LOAD_RAW_SCALED;
    int band = JBI_VK_STAGING / ((w + (w & 1)) * 2);
    jbi_mask none;

    if (plane == JBI_PLANE_1X)
        jbi_vk_finish_low(s);
    else
        jbi_vk_finish_clear(s);
    none.check = 0;
    none.set = 0;
    for (int j = 0; j < h; j += band) {
        int rows = h - j < band ? h - j : band;

        stage_loads(s, target, x, y + j, w, rows, src + (size_t)j * w, none);
    }
    memset(&s->opaque, 0, sizeof s->opaque);
    memset(&s->reuse, 0, sizeof s->reuse);
}

/* ------------------------------------------------------------------------ */
/* Reading back */

/*
 * The mark. A device can be lost with every wait still succeeding: on
 * radv, when amdgpu stops a submission that ran too long, the timeline
 * semaphore reaches its value for that one and every later one of the
 * context (dropped, never run), vkWaitSemaphores, vkQueueWaitIdle and
 * vkDeviceWaitIdle return VK_SUCCESS, and only the next vkQueueSubmit
 * says VK_ERROR_DEVICE_LOST. A readback would then hand back whatever the
 * readback buffer held. So each readback's command buffer writes a word
 * of its own after what it writes into the readback buffer (a copy, or
 * the scanout's dispatches), the count of readbacks so far, at
 * JBI_VK_READBACK_MARK in the marks buffer (vkCmdFillBuffer, a transfer
 * write the host barrier covers like the copy's and the shader's); a
 * readback whose word is not there after the wait did not run, and the
 * backend fails as lost (VK_ERROR_DEVICE_LOST) before anything reads its
 * pixels. (A scanout's dispatches may span submissions, the work budget
 * cutting them: each earlier one's batch mark is checked by the same
 * wait.) Both are invalidated (where the memory is not coherent) only
 * after the wait for everything submitted, the batch marks checked
 * (batch.c, jbi_vk_finish): the readback buffer's pixels for the bytes
 * read, the mark for its own slot.
 */
static int readback_wait(jbi_vk *s, VkCommandBuffer c, const jbi_vk_buffer *out,
                         VkDeviceSize bytes)
{
    VkMemoryBarrier host;
    uint32_t mark = ++s->readbacks;
    VkResult r;

    s->batches[s->open].reads_back = 1;
    if (!s->drop_readbacks)
        s->dev.vk.CmdFillBuffer(c, s->marks.buf, JBI_VK_READBACK_MARK, 4, mark);
    /* The readback's writes, visible to the host once the wait below sees
       the batch finished. */
    memset(&host, 0, sizeof host);
    host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    s->dev.vk.CmdPipelineBarrier(c, VK_PIPELINE_STAGE_TRANSFER_BIT |
                                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);
    jbi_vk_finish(s);
    if (s->failed)
        return 0;
    r = jbi_vk_buffer_invalidate(&s->dev, &s->marks, JBI_VK_READBACK_MARK, 4);
    if (r == VK_SUCCESS)
        r = jbi_vk_buffer_invalidate(&s->dev, out, 0, bytes);
    if (r != VK_SUCCESS)
        jbi_vk_fail(s, "vkInvalidateMappedMemoryRanges", r);
    else if (((const uint32_t *)s->marks.map)[JBI_VK_READBACK_MARK / 4] != mark)
        jbi_vk_fail(s, "a readback (its submission did not run: the device was lost)",
                    VK_ERROR_DEVICE_LOST);
    return !s->failed;
}

int jbi_vk_readback(jbi_vk *s, VkBuffer from, uint32_t n, const VkBufferCopy *regions,
                    VkDeviceSize bytes)
{
    VkCommandBuffer c;
    uint32_t off;

    /* work: a unit a pixel copied (draw.c, "Work"), at most a megabyte */
    if (!jbi_vk_reserve_work(s, 0, bytes / 2 * JBI_VK_WORK_MOVE, &off))
        return 0;
    c = jbi_vk_cmd(s);
    if (c == VK_NULL_HANDLE)
        return 0;
    if (!s->drop_readbacks)
        s->dev.vk.CmdCopyBuffer(c, from, s->readback.buf, n, regions);
    ++s->copies;
    return readback_wait(s, c, &s->readback, bytes);
}

/* A plane's scale (1 for the 1x plane) and buffer. */
static uint32_t plane_scale(const jbi_vk *s, int plane)
{
    return plane == JBI_PLANE_1X ? 1u : (uint32_t)s->scale;
}

static VkBuffer plane_buffer(const jbi_vk *s, int plane)
{
    return plane == JBI_PLANE_1X ? s->vram.buf : s->hvram.buf;
}

/* How many rows of a plane at scale n the readback buffer holds: all 512
   of the 1x plane, 512 / n of the scaled plane's 512n. */
static uint32_t rows_fit(uint32_t n)
{
    return JBI_VK_VRAM_BYTES / (JBI_VRAM_W * 2 * n);
}

/*
 * The plane's rows y..y + h - 1 (wrapping at its height; h at most
 * rows_fit) as the device has them once everything recorded before has
 * run, whole rows from the readback buffer's start; NULL once the device
 * failed. Waits.
 */
static const uint8_t *read_rows(jbi_vk *s, int plane, uint32_t y, uint32_t h)
{
    uint32_t n = plane_scale(s, plane), ph = JBI_VRAM_H * n;
    VkDeviceSize row = (VkDeviceSize)JBI_VRAM_W * 2 * n;
    VkBufferCopy regions[2];
    uint32_t first = h < ph - y ? h : ph - y, count = 1;

    regions[0].srcOffset = (VkDeviceSize)y * row;
    regions[0].dstOffset = 0;
    regions[0].size = first * row;
    if (h > first) {
        regions[1].srcOffset = 0;
        regions[1].dstOffset = first * row;
        regions[1].size = (h - first) * row;
        count = 2;
    }
    return jbi_vk_readback(s, plane_buffer(s, plane), count, regions, (VkDeviceSize)h * row)
               ? s->readback.map
               : NULL;
}

/* Tests (vk.h): n palette-pool entries from entry `at`, after the
   recorded work; the queue stays queued. */
int jbi_vk_read_pool(jbi_vk *s, int at, int n, uint16_t *dst)
{
    VkBufferCopy region;

    if (at < 0 || n < 1 || at + n > JBI_VK_POOL_ENTRIES)
        return 0;
    region.srcOffset = (VkDeviceSize)at * 2;
    region.dstOffset = 0;
    region.size = (VkDeviceSize)n * 2;
    if (!jbi_vk_readback(s, s->pool.buf, 1, &region, region.size))
        return 0;
    memcpy(dst, s->readback.map, (size_t)n * sizeof *dst);
    return 1;
}

/* The low half of each packed word comes first on a little-endian
   host (core/assumptions.c). Read the bytes directly, including at
   odd columns. Split a row once if it crosses the right edge. */
static void unpack_rows(const uint8_t *rows, int stride, int x, int w, int h, uint16_t *dst)
{
    int first = stride - x < w ? stride - x : w;

    if (w == stride && x == 0) {
        memcpy(dst, rows, (size_t)w * h * sizeof *dst);
        return;
    }
    for (int j = 0; j < h; ++j) {
        const uint8_t *row = rows + (size_t)j * stride * 2;

        memcpy(dst, row + x * 2, (size_t)first * sizeof *dst);
        if (first < w)
            memcpy(dst + first, row, (size_t)(w - first) * sizeof *dst);
        dst += w;
    }
}

/* CAPTURE (backend.h, read_raw): the rectangle (inside the plane) as the
   released work left it: what has been recorded runs, the queue stays
   queued. In bands of rows the readback buffer holds. */
void jbi_vk_read_raw(jbi_vk *s, int plane, int x, int y, int w, int h, uint16_t *dst)
{
    uint32_t n = plane_scale(s, plane), band = rows_fit(n);

    if (plane == JBI_PLANE_1X)
        jbi_vk_finish_low(s);
    else
        jbi_vk_finish_clear(s);
    for (int j = 0; j < h; j += (int)band) {
        uint32_t rows = (uint32_t)(h - j) < band ? (uint32_t)(h - j) : band;
        const uint8_t *got = read_rows(s, plane, (uint32_t)(y + j), rows);

        if (got == NULL) {
            memset(dst, 0, (size_t)w * (h - j) * sizeof *dst);
            return;
        }
        unpack_rows(got, JBI_VRAM_W * (int)n, x, w, (int)rows, dst);
        dst += (size_t)rows * w;
    }
}

/* A cached plane on an integrated GPU, after every queued submission
   and its mark. record_mark makes the compute and transfer writes visible
   to the host. No command writes this mapping while we read it. */
static int finish_mapped(jbi_vk *s, const jbi_vk_buffer *src, VkDeviceSize at, VkDeviceSize bytes)
{
    VkResult r;

    jbi_vk_finish(s);
    if (s->failed)
        return 0;
    r = jbi_vk_buffer_invalidate(&s->dev, src, at, bytes);
    if (r != VK_SUCCESS)
        jbi_vk_fail(s, "vkInvalidateMappedMemoryRanges", r);
    return !s->failed;
}

/* The 1x plane's w x h pixels from (x, y), wrapping, into dst.
   A staged copy already joins vertically wrapped runs. On a shared
   mapping the two runs come straight from the ends of the plane. */
static void store_1x_rows(jbi_vk *s, int x, int y, int w, int h, uint16_t *dst)
{
    const uint8_t *rows;
    int first = h;

    if (s->vram.map && !s->drop_readbacks && !s->readback_fixed) {
        const VkDeviceSize stride = JBI_VRAM_W * 2;
        int wrap = y + h > JBI_VRAM_H;
        VkDeviceSize at = wrap ? 0 : y * stride;
        VkDeviceSize bytes = wrap ? JBI_VK_VRAM_BYTES : h * stride;

        rows = finish_mapped(s, &s->vram, at, bytes) ? (const uint8_t *)s->vram.map + y * stride
                                                    : NULL;
        if (wrap)
            first = JBI_VRAM_H - y;
    } else {
        rows = read_rows(s, JBI_PLANE_1X, (uint32_t)y, (uint32_t)h);
    }
    if (rows == NULL) {
        memset(dst, 0, (size_t)w * h * sizeof *dst);
        return;
    }
    unpack_rows(rows, JBI_VRAM_W, x, w, first, dst);
    if (first < h)
        unpack_rows(s->vram.map, JBI_VRAM_W, x, w, h - first, dst + first * w);
}

/* Above 1x, the scaled plane averaged (scaled.c), as soft's store. */
void jbi_vk_op_store(jbi_backend *b, int x, int y, int w, int h, uint16_t *dst)
{
    jbi_vk *s = (jbi_vk *)b;

    jbi_policy_store(&s->policy);
    jbi_vk_finish_low(s); /* the average can overwrite all of scratch */
    if (s->scale > 1)
        jbi_vk_scaled_store(s, x, y, w, h, dst);
    else
        store_1x_rows(s, x, y, w, h, dst);
}

/* The 1x plane, its stale tiles in the rectangle filled in first (the
   policy's RESOLVE): at 1x, store. */
void jbi_vk_op_store_1x(jbi_backend *b, int x, int y, int w, int h, uint16_t *dst)
{
    jbi_vk *s = (jbi_vk *)b;

    jbi_policy_store_1x(&s->policy, x, y, w, h);
    jbi_vk_low_access(s, x, y, w, h, 0);
    store_1x_rows(s, x, y, w, h, dst);
}

/* ------------------------------------------------------------------------ */
/* Copies */

/* Whether the cyclic ranges [a, a + na) and [b, b + nb) modulo m meet
   (1 <= na, nb <= m). */
static int ranges_meet(uint32_t a, uint32_t na, uint32_t b, uint32_t nb, uint32_t m)
{
    return (b + m - a) % m < na || (a + m - b) % m < nb;
}

/* The words a row of w pixels from x touches in a plane row of wpr
   words, at most all of them. */
static uint32_t words_of(uint32_t x, uint32_t w, uint32_t wpr)
{
    uint32_t n = ((x + w - 1) >> 1) - (x >> 1) + 1;

    return n > wpr ? wpr : n;
}

/*
 * One plane's copy, its coordinates and sizes in its own pixels. Row by
 * row, each row read completely before it is written, as
 * src/soft/transfer.c copies. When no word the copy reads is one it
 * writes (the source's rows or its words along a row miss the
 * destination's), that is every pixel at once (copy.comp); otherwise one
 * workgroup goes through the rows in order (copy_rows.comp). Words, not
 * pixels: an invocation rewrites the whole destination word it owns, so a
 * source pixel in it, even one not copied over, would race.
 *
 * Work (draw.c, "Work"): copy.comp a unit a pixel (JBI_VK_WORK_MOVE),
 * in dispatches of the rows a submission holds, each its own rows (they
 * neither read nor write another's words); copy_rows.comp, one workgroup
 * waiting on itself row by row, four a pixel (JBI_VK_WORK_MOVE_SERIAL;
 * 4 ns a pixel on the integrated Radeon, 0.13 s for a whole 8x plane),
 * and so it goes in dispatches of the rows a submission holds, in order:
 * rows j0.. of the copy are the copy from rows sy + j0 to dy + j0, after
 * the rows before them as in one dispatch.
 */
static void copy_plane(jbi_vk *s, int plane, uint32_t n, uint32_t sx, uint32_t sy, uint32_t dx,
                       uint32_t dy, uint32_t w, uint32_t h, jbi_mask mask)
{
    uint32_t push[13], wpr = JBI_VK_WORDS_W * n, ph = JBI_VRAM_H * n, off;
    uint32_t sw = words_of(sx, w, wpr), dw = words_of(dx, w, wpr);
    int meet = ranges_meet(sy, h, dy, h, ph) && ranges_meet(sx >> 1, sw, dx >> 1, dw, wpr);

    push[0] = sx;
    push[1] = sy;
    push[2] = dx;
    push[3] = dy;
    push[4] = w;
    push[5] = h;
    push[6] = mask.check != 0;
    push[7] = mask.set;
    push[8] = dw;
    push[9] = plane == JBI_PLANE_1X ? 0 : 1;
    push[10] = JBI_VRAM_W * n;
    push[11] = ph;
    /* depth export (vk.c, "Depth"): +INFINITY where the plane displayed
       is written */
    push[12] = jbi_vk_zwin(s) > 0 && (plane != JBI_PLANE_1X) == (s->scale > 1)
                   ? (uint32_t)jbi_vk_zwin(s) * n
                   : 0;
    for (uint32_t j = 0; j < h && !s->failed;) {
        uint64_t row = (uint64_t)w * (meet ? JBI_VK_WORK_MOVE_SERIAL : JBI_VK_WORK_MOVE);
        uint32_t rows = jbi_vk_pieces(s, row, h - j);

        if (rows == 0 || !jbi_vk_reserve_work(s, 0, rows * row, &off))
            return;
        push[1] = (sy + j) % ph;
        push[3] = (dy + j) % ph;
        push[5] = rows;
        if (meet)
            jbi_vk_dispatch(s, JBI_VK_PIPE_COPY_ROWS, push, sizeof push, 1, 1);
        else
            jbi_vk_dispatch(s, JBI_VK_PIPE_COPY, push, sizeof push, (dw + 127) / 128, rows);
        j += rows;
    }
}

/* In both planes above 1x: the scaled copy is the 1x one with every
   coordinate and size times N (copy.comp). */
void jbi_vk_op_copy(jbi_backend *b, int sx, int sy, int dx, int dy, int w, int h, jbi_mask mask)
{
    jbi_vk *s = (jbi_vk *)b;
    uint32_t n = (uint32_t)s->scale, off;

    jbi_policy_copy(&s->policy, sx, sy, dx, dy, w, h);
    jbi_vk_low_access(s, sx, sy, w, h, 0);
    jbi_vk_low_access(s, dx, dy, w, h, 1);
    if (!jbi_vk_reserve(s, 0, &off))
        return;
    forget_area(s, dx, dy, w, h);
    if (n > 1)
        copy_plane(s, JBI_PLANE_SCALED, n, (uint32_t)sx * n, (uint32_t)sy * n, (uint32_t)dx * n,
                   (uint32_t)dy * n, (uint32_t)w * n, (uint32_t)h * n, mask);
    if (s->failed)
        return;
    copy_plane(s, JBI_PLANE_1X, 1, (uint32_t)sx, (uint32_t)sy, (uint32_t)dx, (uint32_t)dy,
               (uint32_t)w, (uint32_t)h, mask);
}

/* ------------------------------------------------------------------------ */
/* Scanout */

/*
 * Scanout. A frame is packed on the device and read back at once: one
 * readback a frame, at any scale, in either mode, where the readback
 * buffer holds the frame. scanout.comp writes the displayed rectangle's
 * pixels into the readback buffer, row after row, each row `pitch` words
 * apart (its bytes rounded up to a word): a 15-bit row the w N pixels
 * from x N of plane row (y N + r) mod 512N, wrapping at the plane's
 * right edge (the scaled plane above 1x, the 1x plane at 1x), a pixel's
 * two bytes low first, which is the frame's own layout; a 24-bit row the
 * 3w bytes of 1x row (y + r) mod 512 from the byte address of x,
 * wrapping at the row's 2048 bytes, as the display fetch reads them. The
 * CPU copies the rows into the frame (one copy where no row was rounded
 * up), or for jb_frame widens 15-bit ones to RGBA8 straight from the
 * readback buffer (scanout_rgba: one pass over the frame, not a copy and
 * then another), and in 24-bit mode above 1x repeats each byte triple N
 * times and each row N times, as soft does.
 *
 * The readback buffer is 1 MiB at first, and grows to hold a frame the
 * first time one needs more (rounded up to whole MiB: a 320 x 240 one at
 * 8x is 9.4 MiB, the most, 1024 x 512 at 8x, 64 MiB). Without memory for
 * that (or with jbi_vk_options.readback_fixed) the old buffer stays, and
 * the frame goes in bands of the rows it holds, a readback each; a size
 * refused (rounded up) is not asked for again, nor any larger, until the
 * scale changes. When the scale drops, a grown buffer is replaced by one
 * of 1 MiB again (jbi_vk_readback_rescale, from scaled.c, where the
 * device has finished everything), which the next scanout that needs
 * more grows again. It changes only between readbacks, which each wait
 * for the device, so nothing in flight uses the old one or the scanout's
 * descriptor set that names it (vk_state.h, readback_set: the batches'
 * bindings with it in the staging's place), which is bound only for the
 * scanout's dispatches, each batch's own set bound again after them.
 * Once the device has failed it never changes: a failure may come while
 * an earlier submission that writes it still runs (one that failed to
 * submit, after one that did), and nothing is waited for then.
 *
 * Work (draw.c, "Work"): a unit a pixel written (a 24-bit row's bytes
 * counted as pixels, two bytes each), the rows in dispatches of as many as
 * the open batch has room for, one at least: a whole 8x frame is 2^25
 * units, two submissions' worth. Each dispatch writes its own rows; all of
 * them come before the one readback's mark and wait (readback_wait).
 */
enum { READBACK_USAGE = VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT };

/* The readback buffer made to hold bytes where it can be (above): 1 if it
   holds them. Never on a failed device. */
static int readback_hold(jbi_vk *s, VkDeviceSize bytes)
{
    VkDeviceSize size = (bytes + JBI_VK_VRAM_BYTES - 1) / JBI_VK_VRAM_BYTES * JBI_VK_VRAM_BYTES;
    jbi_vk_buffer fresh;

    if (bytes <= s->readback.size)
        return 1;
    if (s->failed || s->readback_fixed ||
        (s->readback_refused != 0 && size >= s->readback_refused))
        return 0;
    if (jbi_vk_buffer_create(&s->dev, &fresh, size, READBACK_USAGE,
                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                             VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != JBI_VK_OK) {
        s->readback_refused = size;
        return 0;
    }
    jbi_vk_buffer_destroy(&s->dev, &s->readback);
    s->readback = fresh;
    jbi_vk_readback_bind(s);
    return 1;
}

int jbi_vk_readback_create(jbi_vk *s)
{
    return jbi_vk_buffer_create(&s->dev, &s->readback, JBI_VK_READBACK_BYTES, READBACK_USAGE,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                                VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
}

void jbi_vk_readback_rescale(jbi_vk *s, int down)
{
    jbi_vk_buffer fresh;

    s->readback_refused = 0;
    s->view_refused = 0;
    if (!down || s->readback.size <= JBI_VK_READBACK_BYTES)
        return;
    memset(&fresh, 0, sizeof fresh);
    if (jbi_vk_buffer_create(&s->dev, &fresh, JBI_VK_READBACK_BYTES, READBACK_USAGE,
                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                             VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != JBI_VK_OK)
        return; /* the grown one kept */
    jbi_vk_buffer_destroy(&s->dev, &s->readback);
    s->readback = fresh;
}

/* A dispatch of scanout.comp, groups x by y, through descriptor set
   `set` (the scanout's, or a frame in flight's); the batch's own bound
   again after it. */
static void scanout_dispatch(jbi_vk *s, VkDescriptorSet set, const uint32_t *push,
                             uint32_t push_size, uint32_t gx, uint32_t gy)
{
    VkCommandBuffer c = jbi_vk_cmd(s);
    const jbi_vk_fns *vk = &s->dev.vk;

    if (c == VK_NULL_HANDLE)
        return;
    {
        VkPipeline p = jbi_vk_pipeline_get(s, JBI_VK_PIPE_SCANOUT);

        if (p == VK_NULL_HANDLE)
            return;
        if (set == s->readback_set)
            s->batches[s->open].reads_back = 1;
        vk->CmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, s->layout, 0, 1, &set, 0,
                                  NULL);
        vk->CmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    }
    vk->CmdPushConstants(c, s->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, push_size, push);
    /* Tests: as if dropped (jbi_vk_options.drop_readbacks), so its mark
       is missing too (readback_wait). */
    if (!s->drop_readbacks)
        vk->CmdDispatch(c, gx, gy, 1);
    vk->CmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, s->layout, 0, 1,
                              &s->batches[s->open].set, 0, NULL);
    ++s->dispatches;
}

/* ------------------------------------------------------------------------ */
/* Depth (vk.c, "Depth") */

/*
 * The depth plane's rows y..y + rows - 1 of the pass displayed (its own
 * rows, wrapping at its 512N), each the w pixels from column x (wrapping
 * at 1024N): the pixels inside the window copied from the pool's buffer
 * straight into the readback buffer from byte at, rows w pixels apart,
 * at their places (two runs a row at most, where the row wraps; runs that
 * follow on in both buffers, whole rows of a window the area's width,
 * one copy), the rest left for depth_out to fill; its rows copied in
 * pieces of as many as a submission's work holds (as pack's dispatches,
 * below: a unit for every two bytes copied, so 2^24 units are some 1,600
 * rows of an 8x frame 5,120 wide), each its own copy command. Leaves the
 * last command buffer recorded in *c. 0 once the device failed.
 */
static int depth_record(jbi_vk *s, VkBuffer to, uint32_t x, uint32_t y, uint32_t w,
                        uint32_t rows, VkDeviceSize at, VkCommandBuffer *c)
{
    enum { REGIONS = 256 };
    uint32_t n = (uint32_t)s->scale, pw = JBI_VRAM_W * n, ph = JBI_VRAM_H * n;
    uint32_t zw = (uint32_t)s->zwin * n;
    VkDeviceSize row = (VkDeviceSize)w * 4;
    /* work: a unit a pixel copied, two bytes each (draw.c, "Work") */
    uint64_t work = (uint64_t)w * 2 * JBI_VK_WORK_MOVE;
    VkBufferCopy regions[REGIONS];

    for (uint32_t j = 0; j < rows;) {
        uint32_t pieces = jbi_vk_pieces(s, work, rows - j), nr = 0, off;

        if (pieces == 0 || !jbi_vk_reserve_work(s, 0, (uint64_t)pieces * work, &off))
            return 0;
        *c = jbi_vk_cmd(s);
        if (*c == VK_NULL_HANDLE)
            return 0;
        if (to == s->readback.buf)
            s->batches[s->open].reads_back = 1;
        for (uint32_t k = j; k < j + pieces; ++k) {
            uint32_t pr = (y + k) % ph;
            /* the row's runs: [x, pw) then [0, ...) where it wraps */
            uint32_t first = w < pw - x ? w : pw - x;
            uint32_t run_x[2] = {x, 0}, run_c[2] = {0, first}, run_n[2] = {first, w - first};

            for (int q = 0; q < 2; ++q) {
                uint32_t len = run_n[q];
                VkDeviceSize src, dst;

                if (run_x[q] >= zw || len == 0)
                    continue;
                if (run_x[q] + len > zw)
                    len = zw - run_x[q];
                src = JBI_VK_DEPTH_AT + ((VkDeviceSize)pr * zw + run_x[q]) * 4;
                dst = at + (VkDeviceSize)k * row + (VkDeviceSize)run_c[q] * 4;
                if (nr > 0 && regions[nr - 1].srcOffset + regions[nr - 1].size == src &&
                    regions[nr - 1].dstOffset + regions[nr - 1].size == dst) {
                    regions[nr - 1].size += (VkDeviceSize)len * 4;
                    continue;
                }
                if (nr == REGIONS) {
                    if (!s->drop_readbacks)
                        s->dev.vk.CmdCopyBuffer(*c, s->pool.buf, to, nr, regions);
                    nr = 0;
                }
                regions[nr].srcOffset = src;
                regions[nr].dstOffset = dst;
                regions[nr].size = (VkDeviceSize)len * 4;
                ++nr;
            }
        }
        if (nr > 0 && !s->drop_readbacks)
            s->dev.vk.CmdCopyBuffer(*c, s->pool.buf, to, nr, regions);
        ++s->copies;
        j += pieces;
    }
    return 1;
}

/* depth_record's rows read back, from `from`, into dst (w apart): the
   runs' pixels inside the window as they are, the rest +INFINITY; n the
   scale and zwin the window's 1x columns when they were read. */
static void depth_out(uint32_t n, uint32_t zwin, uint32_t x, uint32_t w, uint32_t rows,
                      const uint32_t *from, uint32_t *dst)
{
    uint32_t pw = JBI_VRAM_W * n, zw = zwin * n;
    uint32_t first = w < pw - x ? w : pw - x;

    for (uint32_t k = 0; k < rows; ++k, from += w, dst += w)
        for (int q = 0; q < 2; ++q) {
            uint32_t px = q == 0 ? x : 0, at = q == 0 ? 0 : first;
            uint32_t len = q == 0 ? first : w - first;
            uint32_t in = px >= zw ? 0 : px + len <= zw ? len : zw - px;

            memcpy(dst + at, from + at, (size_t)in * sizeof *dst);
            for (uint32_t i = in; i < len; ++i)
                dst[at + i] = 0x7f800000u;
        }
}

/*
 * depth_record's rows read back into dst, in bands of the rows the
 * readback buffer holds (grown to the whole where it can be, as a
 * scanout's), a readback each. 0 once the device failed. Waits.
 */
static int depth_rows(jbi_vk *s, uint32_t x, uint32_t y, uint32_t w, uint32_t rows,
                      uint32_t *dst)
{
    uint32_t ph = JBI_VRAM_H * (uint32_t)s->scale, band;
    VkDeviceSize row = (VkDeviceSize)w * 4;

    jbi_vk_finish_clear(s);
    (void)readback_hold(s, row * rows);
    band = (uint32_t)(s->readback.size / row);
    for (uint32_t r = 0; r < rows; r += band) {
        uint32_t count = rows - r < band ? rows - r : band;
        VkCommandBuffer c = VK_NULL_HANDLE;

        if (!depth_record(s, s->readback.buf, x, (y + r) % ph, w, count, 0, &c) ||
            !readback_wait(s, c, &s->readback, row * count))
            return 0;
        depth_out((uint32_t)s->scale, (uint32_t)s->zwin, x, w, count, s->readback.map,
                  dst + (size_t)r * w);
    }
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Scanout's frames */

/* A frame's packed rows (above): `rows` of `pitch` words each, of `width`
   pixels (15-bit) or bytes (24-bit) from (x, y) in the plane, wrapping,
   each row `work` units. Calls out(user, r, count, from) for each pass's
   rows r..r + count - 1, which lie from `from`, as many as the readback
   buffer holds; 0 once the device failed. Waits. */
typedef void (*rows_out)(void *user, uint32_t r, uint32_t count, const uint8_t *from);

/* scanout.comp modes 0 and 1 give packed 15-bit pixels and 24-bit bytes.
   The RGBA modes widen four pixels per invocation where aligned,
   two otherwise. */
enum { PACK_MASK = 2, PACK_OPAQUE = 3 };

/* Rows y..y + count - 1 (wrapping) of a frame's packed rows (pack), of
   width pixels or bytes from column x of the plane, recorded into the
   buffer at binding 2 of set from its start, `pitch` words apart, in
   dispatches of as many rows as the open batch has room for: 0 once the
   device failed. */
static int pack_record(jbi_vk *s, VkDescriptorSet set, int bytes, int plane, uint32_t x,
                       uint32_t y, uint32_t width, uint32_t count, uint32_t pitch,
                       uint64_t work)
{
    uint32_t n = plane_scale(s, plane), ph = JBI_VRAM_H * n, push[10], off;
    uint32_t lanes = pitch;

    if (bytes >= PACK_MASK)
        lanes /= ((pitch | x) & 3) == 0 ? 4 : 2;
    if (plane == JBI_PLANE_SCALED)
        jbi_vk_finish_clear(s);
    push[0] = (uint32_t)bytes;
    push[1] = plane == JBI_PLANE_1X ? 0 : 1;
    push[2] = x;
    push[4] = width;
    push[7] = pitch;
    push[8] = JBI_VRAM_W * n;
    push[9] = ph;
    for (uint32_t j = 0; j < count;) {
        uint32_t k = jbi_vk_pieces(s, work, count - j);

        if (k == 0 || !jbi_vk_reserve_work(s, 0, k * work, &off))
            return 0;
        push[3] = (y + j) % ph;
        push[5] = k;
        push[6] = j * pitch;
        scanout_dispatch(s, set, push, sizeof push, (lanes + 63) / 64, k);
        j += k;
    }
    return !s->failed;
}

static int pack(jbi_vk *s, int bytes, int plane, uint32_t x, uint32_t y, uint32_t width,
                uint32_t rows, uint32_t pitch, uint64_t work, rows_out out, void *user)
{
    uint32_t n = plane_scale(s, plane), ph = JBI_VRAM_H * n, band;
    VkDeviceSize row = (VkDeviceSize)pitch * 4;

    if (s->failed)
        return 0;
    (void)readback_hold(s, row * rows);
    band = (uint32_t)(s->readback.size / row);
    for (uint32_t r = 0; r < rows; r += band) {
        uint32_t count = rows - r < band ? rows - r : band;

        if (!pack_record(s, s->readback_set, bytes, plane, x, (y + r) % ph, width, count, pitch,
                         work) ||
            !readback_wait(s, s->batches[s->open].cmd, &s->readback, row * count))
            return 0;
        out(user, r, count, s->readback.map);
    }
    return 1;
}

/* Where a pass's rows go in the frame. */
typedef struct {
    uint8_t *frame;
    size_t stride; /* the frame's row, in bytes */
    uint32_t pitch; /* source words per row, packed or at VRAM stride */
    uint32_t n, w;  /* the scale; 24-bit: the display pixels a row */
    jbi_widen_fn widen; /* scanout_rgba's, with its user and opaque */
    void *user;
    unsigned opaque;
} frame_rows;

/* 15-bit rows, as they are. */
static void out_15(void *user, uint32_t r, uint32_t count, const uint8_t *from)
{
    const frame_rows *f = user;
    uint8_t *d = f->frame + r * f->stride;

    if (f->pitch * 4 == f->stride) {
        memcpy(d, from, count * f->stride);
        return;
    }
    for (uint32_t k = 0; k < count; ++k, d += f->stride, from += f->pitch * 4)
        memcpy(d, from, f->stride);
}

/* 15-bit rows widened to RGBA8 as they are read (scanout_rgba): rows of
   f->stride bytes, w N pixels each, from rows of the readback buffer's
   pitch, all of the run in one call. */
static void out_rgba(void *user, uint32_t r, uint32_t count, const uint8_t *from)
{
    const frame_rows *f = user;
    size_t wn = (size_t)f->w * f->n;

    f->widen(f->user, from, (size_t)f->pitch * 4, f->frame + r * f->stride, f->stride, count, wn,
             f->opaque);
}

/* 24-bit 1x rows: above 1x each display pixel's three bytes N times, and
   each row N times. */
static void out_24(void *user, uint32_t r, uint32_t count, const uint8_t *from)
{
    const frame_rows *f = user;

    for (uint32_t k = 0; k < count; ++k, from += f->pitch * 4) {
        uint8_t *d = f->frame + (size_t)(r + k) * f->n * f->stride;

        if (f->n == 1) {
            memcpy(d, from, f->stride);
            continue;
        }
        for (uint32_t i = 0; i < f->w; ++i)
            for (uint32_t m = 0; m < f->n; ++m)
                memcpy(d + ((size_t)i * f->n + m) * 3, from + (size_t)i * 3, 3);
        for (uint32_t m = 1; m < f->n; ++m)
            memcpy(d + (size_t)m * f->stride, d, f->stride);
    }
}

/* A 15-bit frame of the display area w x h at 1x pixel (x, y) (wrapped)
   through out, from the scaled plane above 1x, the 1x plane at 1x. */
static int pack_15(jbi_vk *s, uint32_t x, uint32_t y, int w, int h, rows_out out, frame_rows *f)
{
    uint32_t n = (uint32_t)s->scale, wn = (uint32_t)w * n;
    const jbi_vk_buffer *src = n > 1 ? &s->hvram : &s->vram;

    /* For small display areas on an integrated GPU, reading the
       original rows at VRAM stride can save a dispatch and copy.
       Prefer packed rows above one MiB or beyond 2x.
       Wrapping, 24-bit and in-flight frames also keep the shader. */
    if (src->map && !s->drop_readbacks && !s->readback_fixed &&
        x + (uint32_t)w <= JBI_VRAM_W && y + (uint32_t)h <= JBI_VRAM_H &&
        wn * (uint32_t)h * n <= JBI_VK_READBACK_BYTES / 2) {
        uint32_t stride = JBI_VRAM_W * n, rows = (uint32_t)h * n;
        VkDeviceSize start = (y * n * stride + x * n) * 2;
        VkDeviceSize bytes = ((rows - 1) * stride + wn) * 2;

        if (n > 1)
            jbi_vk_finish_clear(s);
        if (!finish_mapped(s, src, start, bytes))
            return 0;
        f->pitch = stride / 2;
        out(f, 0, rows, (const uint8_t *)src->map + start);
        return 1;
    }
    f->pitch = (wn + 1) / 2;
    return pack(s, 0, n > 1 ? JBI_PLANE_SCALED : JBI_PLANE_1X, x * n, y * n, wn, (uint32_t)h * n,
                f->pitch, wn * JBI_VK_WORK_MOVE, out, f);
}

/* As src/soft/scanout.c: the default area and limits shared with it
   (jbi_display_area); a 15-bit frame from the scaled plane above 1x, a
   24-bit one (and any at 1x) from the 1x plane, packed on the device
   (above). */
int jbi_vk_op_scanout(jbi_backend *b, int x0, int y0, int w0, int h0, int rgb24_mode,
                      int enabled, void *pixels, int *width, int *height, int *stride_out)
{
    jbi_vk *s = (jbi_vk *)b;
    frame_rows f;
    int w, h, rgb24, stride, n = s->scale, ok = 0;
    uint32_t x = (uint32_t)x0 & (JBI_VRAM_W - 1), y = (uint32_t)y0 & (JBI_VRAM_H - 1);

    jbi_display_area(w0, h0, rgb24_mode, &w, &h, &rgb24);
    stride = (rgb24 ? w * 3 : w * 2) * n;
    jbi_policy_scanout(&s->policy, x0, y0, w, h, rgb24, enabled);
    if (enabled && rgb24)
        jbi_vk_low_access(s, x0, y0, (w * 3 + 1) / 2, h, 0);
    f.frame = pixels;
    f.stride = (size_t)stride;
    f.n = (uint32_t)n;
    f.w = (uint32_t)w;
    if (enabled && !rgb24) {
        ok = pack_15(s, x, y, w, h, out_15, &f);
    } else if (enabled) {
        uint32_t bytes = (uint32_t)w * 3;

        f.pitch = (bytes + 3) / 4;
        ok = pack(s, 1, JBI_PLANE_1X, x * 2, y, bytes, (uint32_t)h, f.pitch,
                  (bytes + 1) / 2 * JBI_VK_WORK_MOVE, out_24, &f);
    }
    if (!ok)
        memset(pixels, 0, (size_t)stride * h * n); /* display off: black */
    *width = w * n;
    *height = h * n;
    *stride_out = stride;
    return rgb24 ? JBI_SCANOUT_RGB24 : JBI_SCANOUT_BGR555;
}

/* backend.h's scanout_rgba: jbi_vk_op_scanout's 15-bit frame, shown,
   widened as its rows are read back (out_rgba), black (A opaque) where
   the device failed, as scanout's zeros widened. */
int jbi_vk_op_scanout_rgba(jbi_backend *b, int x0, int y0, int w0, int h0, int rgb24_mode,
                           jbi_widen_fn widen, void *user, unsigned opaque, uint8_t *rgba,
                           int *width, int *height)
{
    jbi_vk *s = (jbi_vk *)b;
    frame_rows f;
    int w, h, rgb24, n = s->scale;
    uint32_t x = (uint32_t)x0 & (JBI_VRAM_W - 1), y = (uint32_t)y0 & (JBI_VRAM_H - 1);

    jbi_display_area(w0, h0, rgb24_mode, &w, &h, &rgb24);
    if (rgb24)
        return 0;
    jbi_policy_scanout(&s->policy, x0, y0, w, h, 0, 1);
    f.frame = rgba;
    f.stride = (size_t)w * n * 4;
    f.n = (uint32_t)n;
    f.w = (uint32_t)w;
    f.widen = widen;
    f.user = user;
    f.opaque = opaque;
    if (!pack_15(s, x, y, w, h, out_rgba, &f))
        for (size_t i = 0; i < (size_t)w * n * h * n; ++i) {
            rgba[4 * i] = rgba[4 * i + 1] = rgba[4 * i + 2] = 0;
            rgba[4 * i + 3] = (uint8_t)opaque;
        }
    *width = w * n;
    *height = h * n;
    return 1;
}

/* ------------------------------------------------------------------------ */
/* Depth scanouts */

/* As soft's jbi_soft_depth_scanout: the display area's rows of 1x pixels,
   each N rows of the plane, and its columns each N of it, wrapping at the
   1x edges, which is the plane's rows and columns from N times its corner,
   wrapping at the plane's. */
void jbi_vk_op_depth_scanout(jbi_backend *b, int x0, int y0, int w, int h, uint32_t *dst)
{
    jbi_vk *s = (jbi_vk *)b;
    uint32_t n = (uint32_t)s->scale, wn = (uint32_t)w * n;
    uint32_t x = ((uint32_t)x0 & (JBI_VRAM_W - 1)) * n, y = ((uint32_t)y0 & (JBI_VRAM_H - 1)) * n;
    uint32_t rows = (uint32_t)h * n;
    size_t count = (size_t)wn * rows;

    jbi_policy_flush(&s->policy);
    jbi_vk_draw_queue(s);
    if (s->zwin <= 0 || !depth_rows(s, x, y, wn, rows, dst))
        for (size_t i = 0; i < count; ++i)
            dst[i] = 0x7f800000u;
}

/* The test-only read_depth (backend.h): the plane's rectangle, inside it,
   as the released work left it (nothing queued is drawn). */
void jbi_vk_read_depth(jbi_vk *s, int x, int y, int w, int h, uint32_t *dst)
{
    if (s->zwin <= 0 || !depth_rows(s, (uint32_t)x, (uint32_t)y, (uint32_t)w, (uint32_t)h, dst))
        memset(dst, 0, (size_t)w * h * sizeof *dst);
}

/* ------------------------------------------------------------------------ */
/* Frames in flight */

/*
 * Frames in flight (backend.h, frame_submit; include/jitterbug.h,
 * jb_frame_submit). A frame is read as a scanout is (above), its rows
 * packed by the same dispatches of scanout.comp, and with the depth plane
 * its rows copied as depth_rows copies them, but into the frame's own
 * readback buffer (jbi_vk_frame, one a slot: the rows, then the plane's
 * from byte zat), through its own descriptor set, and nothing waits: the
 * batch holding the reads is submitted, so that the device starts at
 * once, and its timeline value kept. Then the frame's mark is written
 * (JBI_VK_FRAME_MARKS, a counter value of the backend's), and a barrier
 * makes the writes visible to the host.
 *
 * What it reads: every command is recorded in the order the operations
 * came, each after a barrier over everything recorded before it, in its
 * batch and in batches submitted earlier (vk.c, "Synchronisation"). So
 * the reads see VRAM and the plane as all work before the submit leaves
 * them, and none after: the next frame's clear, loads, draws, copies and
 * checkpoint copies all come after the barrier before their first
 * command. No copy of VRAM is made.
 *
 * Collecting waits for the frame's timeline value and finds every batch
 * up to it run (jbi_vk_wait_value: batch.c, "Marks") and the frame's own
 * mark there, then invalidates its rows and plane for the host; only then
 * are its rows widened (15-bit) or copied out (24-bit) as scanout_rgba and
 * scanout do, and the plane's made as depth_rows makes them, with the
 * scale and window the frame was read at. A missing mark is a lost device
 * (jbi_vk_fail), and so is an invalidation that fails. Once the backend
 * has failed, from then on or before, nothing is waited for or read: a
 * lost device's memory may hold anything (Vulkan's "Lost Device"), so
 * every frame still in flight is what a failed device's scanout gives
 * (black, +INFINITY), as a jb_frame taken then would be, whether or not
 * its work had finished. frame_ready says whether collecting would wait:
 * not once the backend has failed, nor once a wait has reached the
 * frame's value or the timeline counter says it is there; a counter that
 * cannot be read says nothing, and the frame is not ready.
 *
 * A frame's buffer grows (whole MiB) to hold its rows and plane when it is
 * taken, and never shrinks; a buffer that cannot be had (no memory, a
 * size refused before, jbi_vk_options.readback_fixed), or rows more than
 * a storage buffer's binding reaches (maxStorageBufferRange), make
 * frame_submit decline, the caller then taking the frame at once as
 * jb_frame does. Its descriptor set is pointed at the rows alone (the
 * plane after them is only copied into), when it is taken: then no
 * submission that uses it is in flight (its last frame was collected,
 * which waited, and a change of scale waits for everything). The buffers
 * go with the backend, after the device is idle (vk.c, "Teardown").
 */

/* The frame's buffer made to hold bytes (above): 1 if it does. */
static int frame_hold(jbi_vk *s, jbi_vk_frame *f, VkDeviceSize bytes)
{
    VkDeviceSize size = (bytes + JBI_VK_VRAM_BYTES - 1) / JBI_VK_VRAM_BYTES * JBI_VK_VRAM_BYTES;
    int view = f == &s->frames[JBI_VK_DISPLAY_SLOT];
    VkDeviceSize *refused = view ? &s->view_refused : &s->readback_refused;
    VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    jbi_vk_buffer fresh;

    if (bytes <= f->buf.size)
        return 1;
    if (s->failed || s->readback_fixed || (*refused != 0 && size >= *refused))
        return 0;
    if (view)
        host |= VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    memset(&fresh, 0, sizeof fresh);
    if (jbi_vk_buffer_create(&s->dev, &fresh, size, READBACK_USAGE, host,
                             VK_MEMORY_PROPERTY_HOST_CACHED_BIT) != JBI_VK_OK) {
        *refused = size;
        return 0;
    }
    jbi_vk_buffer_destroy(&s->dev, &f->buf);
    f->buf = fresh;
    return 1;
}

/* Large jb_frame images on a shared-memory GPU. Write straight into
   cached host-visible memory, reading whole words of the scaled
   plane. As for a frame in flight, bind after growth and after any
   change of scale or depth plane. Unlike those frames we wait here,
   checking every mark before the caller may see this mapping. Nothing
   else writes or frees it, even when the scale changes. */
const uint8_t *jbi_vk_frame_view(jbi_backend *b, int x, int y, int w, int h, unsigned opaque)
{
    jbi_vk *s = (jbi_vk *)b;
    jbi_vk_frame *f = &s->frames[JBI_VK_DISPLAY_SLOT];
    uint32_t n = (uint32_t)s->scale, pitch = (uint32_t)w * n, rows = (uint32_t)h * n;
    VkDeviceSize bytes = (VkDeviceSize)pitch * rows * 4;

    if (s->dev.props.deviceType != VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ||
        n <= 1 || s->failed || s->drop_readbacks || s->readback_fixed ||
        (pitch & 1) || bytes <= 2 * JBI_VK_READBACK_BYTES ||
        bytes > s->dev.props.limits.maxStorageBufferRange || !frame_hold(s, f, bytes))
        return NULL;
    f->zat = bytes;
    jbi_vk_frame_bind(s, f);
    jbi_policy_scanout(&s->policy, x, y, w, h, 0, 1);
    if (!pack_record(s, f->set, opaque ? PACK_OPAQUE : PACK_MASK, JBI_PLANE_SCALED,
                     ((uint32_t)x & (JBI_VRAM_W - 1)) * n,
                     ((uint32_t)y & (JBI_VRAM_H - 1)) * n, pitch, rows, pitch,
                     2 * pitch * JBI_VK_WORK_MOVE) ||
        !readback_wait(s, s->batches[s->open].cmd, &f->buf, bytes))
        return NULL;
    return f->buf.map;
}

int jbi_vk_op_frame_submit(jbi_backend *b, int slot, int x0, int y0, int w0, int h0,
                           int rgb24_mode, int plane)
{
    jbi_vk *s = (jbi_vk *)b;
    jbi_vk_frame *f = &s->frames[slot];
    uint32_t n = (uint32_t)s->scale, x = (uint32_t)x0 & (JBI_VRAM_W - 1);
    uint32_t y = (uint32_t)y0 & (JBI_VRAM_H - 1), rows, wn;
    VkDeviceSize zrow = 0;
    VkCommandBuffer c;
    VkMemoryBarrier host;
    int w, h, rgb24, ok;

    if (s->failed || f->busy)
        return 0;
    jbi_display_area(w0, h0, rgb24_mode, &w, &h, &rgb24);
    wn = (uint32_t)w * n;
    f->rgb24 = rgb24;
    f->zplane = plane && !rgb24;
    f->zinf = f->zplane && s->zwin <= 0;
    f->w = (uint32_t)w;
    f->h = (uint32_t)h;
    f->n = n;
    f->zw = s->zwin > 0 ? (uint32_t)s->zwin : 0;
    f->zx = x * n;
    if (rgb24) {
        f->pitch = ((uint32_t)w * 3 + 3) / 4;
        rows = (uint32_t)h;
    } else {
        f->pitch = (wn + 1) / 2;
        rows = (uint32_t)h * n;
    }
    f->bytes = (VkDeviceSize)f->pitch * 4 * rows;
    f->zat = f->bytes;
    if (f->zplane && !f->zinf)
        zrow = (VkDeviceSize)wn * 4;
    /* The rows scanout.comp writes through binding 2, within its limit
       (above); the plane after them only copied into. */
    if (f->zat > s->dev.props.limits.maxStorageBufferRange ||
        !frame_hold(s, f, f->zat + zrow * rows))
        return 0;
    jbi_vk_frame_bind(s, f);
    /* As scanout_rgba and scanout: the queue drawn, and for a 24-bit area
       its stale 1x tiles filled in. */
    jbi_policy_scanout(&s->policy, x0, y0, w, h, rgb24, 1);
    if (rgb24)
        jbi_vk_low_access(s, x0, y0, (w * 3 + 1) / 2, h, 0);
    if (rgb24)
        ok = pack_record(s, f->set, 1, JBI_PLANE_1X, x * 2, y, (uint32_t)w * 3, rows, f->pitch,
                         ((uint32_t)w * 3 + 1) / 2 * JBI_VK_WORK_MOVE);
    else
        ok = pack_record(s, f->set, 0, n > 1 ? JBI_PLANE_SCALED : JBI_PLANE_1X, x * n, y * n,
                         wn, rows, f->pitch, wn * JBI_VK_WORK_MOVE);
    c = VK_NULL_HANDLE;
    if (ok && zrow != 0)
        ok = depth_record(s, f->buf.buf, f->zx, y * n, wn, rows, f->zat, &c);
    if (ok)
        c = jbi_vk_cmd(s);
    if (!ok || c == VK_NULL_HANDLE)
        return 0;
    f->mark = ++s->frame_marks;
    if (!s->drop_readbacks)
        s->dev.vk.CmdFillBuffer(c, s->marks.buf,
                                JBI_VK_FRAME_MARKS + JBI_VK_MARK_SLOT * (VkDeviceSize)slot, 4,
                                f->mark);
    memset(&host, 0, sizeof host);
    host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    s->dev.vk.CmdPipelineBarrier(c, VK_PIPELINE_STAGE_TRANSFER_BIT |
                                        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);
    /* Started now; nothing waits but the batches' usual backpressure. */
    jbi_vk_submit(s);
    if (s->failed)
        return 0;
    f->value = s->submitted;
    f->busy = 1;
    ++s->frames_taken;
    return 1;
}

/* The frame's bytes to read: its rows, and its plane after them. */
static VkDeviceSize frame_bytes(const jbi_vk_frame *f)
{
    return f->zat +
           (f->zplane && !f->zinf ? (VkDeviceSize)f->w * f->n * 4 * f->h * f->n : 0);
}

int jbi_vk_op_frame_ready(jbi_backend *b, int slot)
{
    jbi_vk *s = (jbi_vk *)b;
    const jbi_vk_frame *f = &s->frames[slot];
    uint64_t v = 0;

    if (s->failed || !f->busy || f->value <= s->waited)
        return 1; /* collecting waits for nothing (above) */
    if (JBI_VK_TRY(&s->dev, GetSemaphoreCounterValue, s->dev.device, s->timeline, &v) !=
        VK_SUCCESS)
        return 0; /* progress unknown */
    return v >= f->value;
}

/* Whether the frame can be read (above): waited for, every batch up to it
   and the frame itself found run, its bytes invalidated; else the backend
   fails, if it has not already. */
static int frame_run(jbi_vk *s, int slot)
{
    jbi_vk_frame *f = &s->frames[slot];
    VkDeviceSize at = JBI_VK_FRAME_MARKS + JBI_VK_MARK_SLOT * (VkDeviceSize)slot;
    VkResult r;

    if (s->failed || !jbi_vk_wait_value(s, f->value))
        return 0;
    r = jbi_vk_buffer_invalidate(&s->dev, &s->marks, at, 4);
    if (r == VK_SUCCESS && ((const uint32_t *)s->marks.map)[at / 4] != f->mark) {
        jbi_vk_fail(s, "a frame's readback (its submission did not run: the device was lost)",
                    VK_ERROR_DEVICE_LOST);
        return 0;
    }
    if (r == VK_SUCCESS)
        r = jbi_vk_buffer_invalidate(&s->dev, &f->buf, 0, frame_bytes(f));
    if (r != VK_SUCCESS) {
        jbi_vk_fail(s, "vkInvalidateMappedMemoryRanges", r);
        return 0;
    }
    return 1;
}

int jbi_vk_op_frame_collect(jbi_backend *b, int slot, jbi_widen_fn widen, void *user,
                            unsigned opaque, uint8_t *rgba, uint32_t *zbits, int *width,
                            int *height)
{
    jbi_vk *s = (jbi_vk *)b;
    jbi_vk_frame *f = &s->frames[slot];
    uint32_t n = f->n, wn = f->w * n, rows = f->h * n;
    size_t count = (size_t)wn * rows;
    int ran = f->busy && frame_run(s, slot);

    f->busy = 0;
    *width = (int)wn;
    *height = (int)rows;
    if (ran && f->rgb24) {
        frame_rows fr;

        fr.frame = rgba;
        fr.stride = (size_t)f->w * 3 * n;
        fr.pitch = f->pitch;
        fr.n = n;
        fr.w = f->w;
        out_24(&fr, 0, f->h, f->buf.map);
    } else if (ran) {
        widen(user, f->buf.map, (size_t)f->pitch * 4, rgba, (size_t)wn * 4, rows, wn, opaque);
    } else if (f->rgb24) {
        memset(rgba, 0, count * 3); /* as scanout's zeros, widened by the caller */
    } else {
        for (size_t i = 0; i < count; ++i) {
            rgba[4 * i] = rgba[4 * i + 1] = rgba[4 * i + 2] = 0;
            rgba[4 * i + 3] = (uint8_t)opaque;
        }
    }
    if (f->zplane && zbits != NULL) {
        if (ran && !f->zinf)
            depth_out(n, f->zw, f->zx, wn, rows,
                      (const uint32_t *)((const uint8_t *)f->buf.map + f->zat), zbits);
        else
            for (size_t i = 0; i < count; ++i)
                zbits[i] = 0x7f800000u;
    }
    return ran;
}
