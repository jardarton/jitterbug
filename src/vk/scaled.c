/*
 * The Vulkan backend's scaled plane (vk.c, "The scaled plane"): made and
 * remade at configure from the 1x plane, the stale 1x tiles filled in
 * from it, and stores above 1x averaged from it, as the software backend
 * (src/soft/soft.c) does with its scaled VRAM.
 */
#include <string.h>

#include "core/compiler.h"
#include "vk/vk_state.h"

VkDeviceSize jbi_vk_plane_bytes(int n)
{
    return (VkDeviceSize)JBI_VK_VRAM_BYTES * (VkDeviceSize)n * (VkDeviceSize)n;
}

int jbi_vk_plane_fits(const jbi_vk *s, int n)
{
    return n <= jbi_vk_max_scale(&s->dev.props.limits);
}

int jbi_vk_max_scale(const VkPhysicalDeviceLimits *limits)
{
    int n = JBI_MAX_SCALE;

    while (n > 1 && jbi_vk_plane_bytes(n) > limits->maxStorageBufferRange)
        --n;
    return n;
}

void jbi_vk_scaled_replicate(jbi_vk *s)
{
    uint32_t n = (uint32_t)s->scale, off, push[2];
    uint64_t row = (uint64_t)JBI_VRAM_W * n * JBI_VK_WORK_MOVE;

    /* work: a unit a pixel written (draw.c, "Work"), in bands of rows */
    if (n < 2)
        return;
    push[0] = n;
    for (uint32_t y = 0; y < JBI_VRAM_H * n && !s->failed;) {
        uint32_t rows = jbi_vk_pieces(s, row, JBI_VRAM_H * n - y);

        if (rows == 0 || !jbi_vk_reserve_work(s, 0, rows * row, &off))
            return;
        push[1] = y;
        jbi_vk_dispatch(s, JBI_VK_PIPE_REPLICATE, push, sizeof push,
                        (JBI_VK_WORDS_W * n + 127) / 128, rows);
        y += rows;
    }
}

/* Lets go of the checkpoint's scaled copy (a new one is made at the next
   checkpoint_begin) and, unless keep, of the scaled plane: only once
   nothing in flight may use them (after jbi_vk_finish). */
static void drop(jbi_vk *s, int keep)
{
    jbi_vk_buffer_destroy(&s->dev, &s->hsaved);
    if (!keep)
        jbi_vk_buffer_destroy(&s->dev, &s->hvram);
}

int jbi_vk_scaled_set(jbi_vk *s, int scale)
{
    const VkBufferUsageFlags usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                                     VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                     VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    jbi_vk_buffer fresh;
    int old = s->scale, r;

    scale = scale < 1 ? 1 : scale > JBI_MAX_SCALE ? JBI_MAX_SCALE : scale;
    if (scale == old) {
        /* The same plane, made again from the 1x one, as soft's new one
           is (recorded after the policy's resolves, in order). */
        jbi_vk_scaled_replicate(s);
        return scale;
    }
    if (scale > 1 && !jbi_vk_plane_fits(s, scale)) {
        s->base.refused = JBI_CREATE_UNSUPPORTED;
        jbi_vk_log(&s->dev,
                   "jitterbug: a %dx scaled VRAM is more than the device's storage buffers hold "
                   "(%u bytes); drawing at %dx",
                   scale, (unsigned)s->dev.props.limits.maxStorageBufferRange, old);
        return old;
    }
    /* The scaled pass's pipelines, made the first time a scale above 1x
       comes (shaders.c, "When each pipeline is made"), before anything
       changes: a driver that cannot make them refuses the scale as one
       without memory for its plane does, below. */
    r = scale > 1 ? jbi_vk_pipelines_scaled(s) : JBI_VK_OK;
    if (r != JBI_VK_OK) {
        s->base.refused = r == JBI_VK_NO_MEMORY ? JBI_CREATE_NO_MEMORY : JBI_CREATE_UNSUPPORTED;
        jbi_vk_log(&s->dev, "jitterbug: no %dx drawing pipelines (%s); drawing at %dx", scale,
                   r == JBI_VK_NO_MEMORY ? "no memory" : "the Vulkan driver refused them", old);
        return old;
    }
    /* Buffers in use by work in flight (the resolves just recorded, the
       checkpoint's copies) are let go, and the descriptor sets that name
       them rewritten, only once it has finished. On a device that has
       failed nothing can be shown finished, so nothing changes. */
    jbi_vk_finish(s);
    if (s->failed) {
        s->base.refused = JBI_CREATE_UNSUPPORTED;
        jbi_vk_log(&s->dev, "jitterbug: the Vulkan device failed; still at %dx", old);
        return old;
    }
    /* The checkpoint's copy goes first (it is at the old scale), so that
       the new plane does not need room beside it too; the new plane comes
       before the old one goes, so that without memory for it the old
       picture is still there, untouched, as in soft. */
    drop(s, 1);
    memset(&fresh, 0, sizeof fresh);
    r = scale > 1 ? jbi_vk_buffer_create(&s->dev, &fresh, jbi_vk_plane_bytes(scale), usage, 0,
                                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)
                  : JBI_VK_OK;
    if (r != JBI_VK_OK) {
        /* Out of memory is a fallback to the old scale, as in soft; any
           other refusal is the device's, which jb_create and jb_set_scale
           report as unsupported (backend.h, refused). */
        s->base.refused = r == JBI_VK_NO_MEMORY ? JBI_CREATE_NO_MEMORY : JBI_CREATE_UNSUPPORTED;
        jbi_vk_log(&s->dev, "jitterbug: %s for %dx internal resolution; drawing at %dx",
                   r == JBI_VK_NO_MEMORY ? "no memory" : "the Vulkan driver refused the plane",
                   scale, old);
        return old;
    }
    drop(s, 0);
    s->hvram = fresh;
    s->scale = scale;
    /* The readback buffer to its first size when the scale went down
       (transfer.c, "Scanout"), bound with the rest. */
    jbi_vk_readback_rescale(s, scale < old);
    jbi_vk_batches_bind(s);
    jbi_vk_scaled_replicate(s);
    return scale;
}

void jbi_vk_scaled_resolve(jbi_vk *s, const jbi_tiles *tiles)
{
    uint32_t list[JBI_TILE_ROWS * JBI_TILE_COLS], count = 0, push[8], off;
    /* work: a unit a scaled pixel read (draw.c, "Work"), in groups of the
       tiles a submission holds (each tile its own pixels) */
    uint64_t tile = ((uint64_t)1 << (2 * JBI_TILE_SHIFT)) * (uint64_t)s->scale * (uint64_t)s->scale *
                    JBI_VK_WORK_MOVE;

    for (int r = 0; r < JBI_TILE_ROWS; ++r)
        for (uint32_t m = tiles->row[r]; m != 0; m &= m - 1)
            list[count++] = (uint32_t)jbi_ctz32(m) | (uint32_t)r << 5;
    if (s->scale < 2)
        return;
    for (uint32_t i = 0; i < count && !s->failed;) {
        uint32_t n = jbi_vk_pieces(s, tile, count - i);

        if (n == 0 || !jbi_vk_reserve_work(s, n * 4, n * tile, &off))
            return;
        memcpy(jbi_vk_staged(s, off), list + i, n * 4);
        memset(push, 0, sizeof push);
        push[0] = (uint32_t)s->scale;
        push[1] = 0; /* tiles */
        push[2] = off / 4;
        jbi_vk_dispatch(s, JBI_VK_PIPE_AVERAGE, push, sizeof push, n, 1);
        i += n;
    }
}

void jbi_vk_scaled_store(jbi_vk *s, int x, int y, int w, int h, uint16_t *dst)
{
    uint32_t pitch = (uint32_t)(w + 1) / 2, push[8], off;
    /* work: a unit a scaled pixel read (draw.c, "Work"), in bands of rows */
    uint64_t row = (uint64_t)w * (uint64_t)s->scale * (uint64_t)s->scale * JBI_VK_WORK_MOVE;
    VkBufferCopy region;
    const uint32_t *got;

    push[0] = (uint32_t)s->scale;
    push[1] = 1; /* a rectangle */
    push[2] = 0;
    push[3] = (uint32_t)x;
    push[5] = (uint32_t)w;
    region.srcOffset = JBI_VK_SCRATCH_AT;
    region.dstOffset = 0;
    region.size = (VkDeviceSize)pitch * h * 4;
    for (uint32_t j = 0; j < (uint32_t)h;) {
        uint32_t rows = jbi_vk_pieces(s, row, (uint32_t)h - j);

        if (rows == 0 || !jbi_vk_reserve_work(s, 0, rows * row, &off)) {
            memset(dst, 0, (size_t)w * h * sizeof *dst);
            return;
        }
        push[4] = ((uint32_t)y + j) % JBI_VRAM_H;
        push[6] = rows;
        push[7] = j * pitch;
        jbi_vk_dispatch(s, JBI_VK_PIPE_AVERAGE, push, sizeof push, (pitch + 127) / 128, rows);
        j += rows;
    }
    if (!jbi_vk_readback(s, s->pool.buf, 1, &region, region.size)) {
        memset(dst, 0, (size_t)w * h * sizeof *dst);
        return;
    }
    got = s->readback.map;
    for (int j = 0; j < h; ++j, got += pitch)
        for (int i = 0; i < w; ++i)
            *dst++ = (uint16_t)(got[i >> 1] >> ((i & 1) * 16));
}
