/*
 * The Vulkan backend's VRAM transfers and scanout (backend.h), with the
 * software backend's semantics (src/soft/transfer.c, scanout.c): fills
 * queued through the queue policy (and drawn with the other primitives,
 * draw.c, into both planes above 1x), loads staged and drawn by load.comp
 * into both planes, copies in each plane by copy.comp or, where source and
 * destination share words, copy_rows.comp, stores and scanouts read back
 * whole plane rows (a store above 1x, averaged on the device: scaled.c).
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

void jbi_vk_op_load(jbi_backend *b, int x, int y, int w, int h, const uint16_t *src,
                    jbi_mask mask)
{
    jbi_vk *s = (jbi_vk *)b;

    jbi_policy_load(&s->policy);
    stage_loads(s, JBI_VK_LOAD_PLANES, x, y, w, h, src, mask);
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

    none.check = 0;
    none.set = 0;
    for (int j = 0; j < h; j += band) {
        int rows = h - j < band ? h - j : band;

        stage_loads(s, target, x, y + j, w, rows, src + (size_t)j * w, none);
    }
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
 * of its own after the copy, the count of readbacks so far, at
 * JBI_VK_READBACK_MARK in the marks buffer (vkCmdFillBuffer, a transfer
 * write the host barrier covers like the copy's); a readback whose word
 * is not there after the wait did not run, and the backend fails as lost
 * (VK_ERROR_DEVICE_LOST) before anything reads its pixels. Both are
 * invalidated (where the memory is not coherent) only after the wait for
 * everything submitted, the batch marks checked (batch.c, jbi_vk_finish):
 * the readback buffer's pixels for the bytes read, the mark for its own
 * slot.
 */
int jbi_vk_readback(jbi_vk *s, VkBuffer from, uint32_t n, const VkBufferCopy *regions,
                    VkDeviceSize bytes)
{
    VkMemoryBarrier host;
    VkCommandBuffer c;
    uint32_t off, mark;
    VkResult r;

    /* work: a unit a pixel copied (draw.c, "Work"), at most a megabyte */
    if (!jbi_vk_reserve_work(s, 0, bytes / 2 * JBI_VK_WORK_MOVE, &off))
        return 0;
    c = jbi_vk_cmd(s);
    if (c == VK_NULL_HANDLE)
        return 0;
    mark = ++s->readbacks;
    s->batches[s->open].reads_back = 1;
    if (!s->drop_readbacks) {
        s->dev.vk.CmdCopyBuffer(c, from, s->readback.buf, n, regions);
        s->dev.vk.CmdFillBuffer(c, s->marks.buf, JBI_VK_READBACK_MARK, 4, mark);
    }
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
    if (s->failed)
        return 0;
    r = jbi_vk_buffer_invalidate(&s->dev, &s->marks, JBI_VK_READBACK_MARK, 4);
    if (r == VK_SUCCESS)
        r = jbi_vk_buffer_invalidate(&s->dev, &s->readback, 0, bytes);
    if (r != VK_SUCCESS)
        jbi_vk_fail(s, "vkInvalidateMappedMemoryRanges", r);
    else if (((const uint32_t *)s->marks.map)[JBI_VK_READBACK_MARK / 4] != mark)
        jbi_vk_fail(s, "a readback (its submission did not run: the device was lost)",
                    VK_ERROR_DEVICE_LOST);
    return !s->failed;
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
static const uint32_t *read_rows(jbi_vk *s, int plane, uint32_t y, uint32_t h)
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

static uint16_t pixel(const uint32_t *row, uint32_t x);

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
    /* Entry at + i was copied to byte 2i: the half i & 1 of word i / 2, as
       the device wrote it. */
    for (int i = 0; i < n; ++i)
        dst[i] = pixel(s->readback.map, (uint32_t)i);
    return 1;
}

/* Pixel x of a row of words. */
static uint16_t pixel(const uint32_t *row, uint32_t x)
{
    return (uint16_t)(row[x >> 1] >> ((x & 1) * 16));
}

/* CAPTURE (backend.h, read_raw): the rectangle (inside the plane) as the
   released work left it: what has been recorded runs, the queue stays
   queued. In bands of rows the readback buffer holds. */
void jbi_vk_read_raw(jbi_vk *s, int plane, int x, int y, int w, int h, uint16_t *dst)
{
    uint32_t n = plane_scale(s, plane), band = rows_fit(n), wpr = JBI_VK_WORDS_W * n;

    for (int j = 0; j < h; j += (int)band) {
        uint32_t rows = (uint32_t)(h - j) < band ? (uint32_t)(h - j) : band;
        const uint32_t *got = read_rows(s, plane, (uint32_t)(y + j), rows);

        if (got == NULL) {
            memset(dst, 0, (size_t)w * (h - j) * sizeof *dst);
            return;
        }
        for (uint32_t r = 0; r < rows; ++r, got += wpr)
            for (int i = 0; i < w; ++i)
                *dst++ = pixel(got, (uint32_t)(x + i));
    }
}

/* The 1x plane's w x h pixels from (x, y), wrapping, into dst. */
static void store_1x_rows(jbi_vk *s, int x, int y, int w, int h, uint16_t *dst)
{
    const uint32_t *rows = read_rows(s, JBI_PLANE_1X, (uint32_t)y, (uint32_t)h);

    if (rows == NULL) {
        memset(dst, 0, (size_t)w * h * sizeof *dst);
        return;
    }
    for (int j = 0; j < h; ++j, rows += JBI_VK_WORDS_W)
        for (int i = 0; i < w; ++i)
            *dst++ = pixel(rows, (uint32_t)(x + i) & (JBI_VRAM_W - 1));
}

/* Above 1x, the scaled plane averaged (scaled.c), as soft's store. */
void jbi_vk_op_store(jbi_backend *b, int x, int y, int w, int h, uint16_t *dst)
{
    jbi_vk *s = (jbi_vk *)b;

    jbi_policy_store(&s->policy);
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
    uint32_t push[12], wpr = JBI_VK_WORDS_W * n, ph = JBI_VRAM_H * n, off;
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
    if (!jbi_vk_reserve(s, 0, &off))
        return;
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

/* A 15-bit frame above 1x, from the scaled plane: output row r is scaled
   row (y N + r) mod 512N, its w N pixels from x N, wrapping. Only those
   pixels are copied, each row's to its place in the frame (two regions
   where it wraps at the plane's right edge), in bands of the rows the
   readback buffer holds (at most BAND_ROWS), so the readback buffer
   holds the band's part of the frame as it is: a pixel's two bytes, low
   first, as the device keeps them, which is the frame's own layout. At
   8x, with a 320-pixel display, that is ten round trips of a megabyte
   rather than thirty of whole 16 KiB rows. */
enum { BAND_ROWS = 256 };

static int scanout_scaled(jbi_vk *s, int x, int y, int w, int h, uint8_t *frame)
{
    VkBufferCopy regions[2 * BAND_ROWS];
    uint32_t n = (uint32_t)s->scale, pw = JBI_VRAM_W * n, ph = JBI_VRAM_H * n;
    uint32_t rows = (uint32_t)h * n, start = (uint32_t)x * n, width = (uint32_t)w * n;
    uint32_t stride = width * 2, band = JBI_VK_VRAM_BYTES / stride;
    uint32_t first = pw - start < width ? pw - start : width; /* before the wrap */
    VkDeviceSize row = (VkDeviceSize)pw * 2;

    if (band > BAND_ROWS)
        band = BAND_ROWS;
    for (uint32_t r = 0; r < rows; r += band) {
        uint32_t count = rows - r < band ? rows - r : band, nr = 0;

        for (uint32_t k = 0; k < count; ++k) {
            VkDeviceSize src = (VkDeviceSize)(((uint32_t)y * n + r + k) % ph) * row;

            regions[nr].srcOffset = src + (VkDeviceSize)start * 2;
            regions[nr].dstOffset = (VkDeviceSize)k * stride;
            regions[nr].size = (VkDeviceSize)first * 2;
            ++nr;
            if (first < width) {
                regions[nr].srcOffset = src;
                regions[nr].dstOffset = (VkDeviceSize)k * stride + (VkDeviceSize)first * 2;
                regions[nr].size = (VkDeviceSize)(width - first) * 2;
                ++nr;
            }
        }
        if (!jbi_vk_readback(s, s->hvram.buf, nr, regions, (VkDeviceSize)count * stride))
            return 0;
        memcpy(frame + (size_t)r * stride, s->readback.map, (size_t)count * stride);
    }
    return 1;
}

/* As src/soft/scanout.c: the default area and limits shared with it
   (jbi_display_area); a 15-bit frame from the scaled plane above 1x, a
   24-bit one (and any at 1x) from the 1x rows the area covers, each pixel
   repeated N x N; the frame formatted on the CPU. */
int jbi_vk_op_scanout(jbi_backend *b, int x0, int y0, int w0, int h0, int rgb24_mode,
                      int enabled, void *pixels, int *width, int *height, int *stride_out)
{
    jbi_vk *s = (jbi_vk *)b;
    uint8_t *frame = pixels;
    const uint32_t *rows = NULL;
    int w, h, rgb24, stride, n = s->scale, x = x0 & (JBI_VRAM_W - 1), y = y0 & (JBI_VRAM_H - 1);
    int ok = 0;

    jbi_display_area(w0, h0, rgb24_mode, &w, &h, &rgb24);
    stride = (rgb24 ? w * 3 : w * 2) * n;
    jbi_policy_scanout(&s->policy, x0, y0, w, h, rgb24, enabled);
    if (enabled && n > 1 && !rgb24) {
        ok = scanout_scaled(s, x, y, w, h, frame);
    } else if (enabled) {
        rows = read_rows(s, JBI_PLANE_1X, (uint32_t)y, (uint32_t)h);
        ok = rows != NULL;
    }
    if (!ok) {
        memset(frame, 0, (size_t)stride * h * n); /* display off: black */
    } else if (rows != NULL) {
        for (int row = 0; row < h; ++row, rows += JBI_VK_WORDS_W) {
            uint8_t *d = frame + (size_t)row * n * stride;

            if (rgb24) {
                /* The row's bytes as the display fetch sees them: each
                   pixel low byte first, from the byte address of x; above
                   1x each display pixel's three bytes N times. */
                for (int i = 0; i < w * 3; ++i) {
                    uint32_t at = (uint32_t)(x * 2 + i) & (JBI_VRAM_W * 2 - 1);
                    uint8_t c = (uint8_t)(pixel(rows, at >> 1) >> ((at & 1) * 8));

                    for (int k = 0; k < n; ++k)
                        d[(i / 3 * n + k) * 3 + i % 3] = c;
                }
            } else {
                for (int i = 0; i < w; ++i) {
                    uint16_t p = pixel(rows, (uint32_t)(x + i) & (JBI_VRAM_W - 1));

                    d[2 * i] = (uint8_t)p;
                    d[2 * i + 1] = (uint8_t)(p >> 8);
                }
            }
            for (int k = 1; k < n; ++k)
                memcpy(d + (size_t)k * stride, d, (size_t)stride);
        }
    }
    *width = w * n;
    *height = h * n;
    *stride_out = stride;
    return rgb24 ? JBI_SCANOUT_RGB24 : JBI_SCANOUT_BGR555;
}
