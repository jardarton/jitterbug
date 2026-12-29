/*
 * The Vulkan backend's batches (vk.c, "Batches" and "Synchronisation"):
 * command buffers, their staging and descriptor sets, the barriers
 * between commands, submission and waiting on the timeline semaphore.
 */
#include <string.h>

#include "vk/vk_state.h"

void jbi_vk_fail(jbi_vk *s, const char *what, VkResult r)
{
    if (!s->failed) {
        jbi_vk_log(&s->dev, "jitterbug: %s failed (Vulkan result %d); the Vulkan backend stops",
                   what, (int)r);
        s->fail_result = r;
    }
    s->failed = 1;
    s->base.lost = 1; /* for the core: the context reports it (jb_check) */
}

/* ------------------------------------------------------------------------ */
/* Creation */

VkResult jbi_vk_layouts_create(jbi_vk_device *dev, VkDescriptorSetLayout *set_layout,
                               VkPipelineLayout *layout)
{
    VkDescriptorSetLayoutBinding bindings[JBI_VK_BINDINGS];
    VkDescriptorSetLayoutCreateInfo info;
    VkPushConstantRange push;
    VkPipelineLayoutCreateInfo linfo;
    VkResult r;

    memset(bindings, 0, sizeof bindings);
    for (uint32_t i = 0; i < JBI_VK_BINDINGS; ++i) {
        /* VRAM, the palette pool (and scratch), the staging, the scaled
           plane (bindings.glsl) */
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    memset(&info, 0, sizeof info);
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    info.bindingCount = JBI_VK_BINDINGS;
    info.pBindings = bindings;
    r = JBI_VK_TRY(dev, CreateDescriptorSetLayout, dev->device, &info, NULL, set_layout);
    if (r != VK_SUCCESS) {
        *set_layout = VK_NULL_HANDLE;
        return r;
    }
    memset(&push, 0, sizeof push);
    push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    push.size = JBI_VK_PUSH_BYTES;
    memset(&linfo, 0, sizeof linfo);
    linfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    linfo.setLayoutCount = 1;
    linfo.pSetLayouts = set_layout;
    linfo.pushConstantRangeCount = 1;
    linfo.pPushConstantRanges = &push;
    r = JBI_VK_TRY(dev, CreatePipelineLayout, dev->device, &linfo, NULL, layout);
    if (r != VK_SUCCESS)
        *layout = VK_NULL_HANDLE;
    return r;
}

static VkResult set_layout(jbi_vk *s)
{
    if (s->shared != NULL) {
        s->set_layout = jbi_vk_shared_set_layout(s->shared);
        s->layout = jbi_vk_shared_layout(s->shared);
        return VK_SUCCESS;
    }
    return jbi_vk_layouts_create(&s->dev, &s->set_layout, &s->layout);
}

static VkResult descriptors(jbi_vk *s)
{
    VkDescriptorPoolSize size;
    VkDescriptorPoolCreateInfo info;
    VkResult r;

    /* A set for each batch, the scanout's and each frame buffer's. */
    size.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    size.descriptorCount = JBI_VK_BINDINGS * (JBI_VK_BATCHES + 1 + JBI_VK_OUTPUTS);
    memset(&info, 0, sizeof info);
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    info.maxSets = JBI_VK_BATCHES + 1 + JBI_VK_OUTPUTS;
    info.poolSizeCount = 1;
    info.pPoolSizes = &size;
    r = JBI_VK_TRY(&s->dev, CreateDescriptorPool, s->dev.device, &info, NULL, &s->descriptors);
    if (r != VK_SUCCESS)
        s->descriptors = VK_NULL_HANDLE;
    return r;
}

static VkResult batch_create(jbi_vk *s, jbi_vk_batch *b)
{
    VkCommandPoolCreateInfo pool;
    VkCommandBufferAllocateInfo cmd;
    VkDescriptorSetAllocateInfo set;
    VkResult r;
    int res;

    memset(&pool, 0, sizeof pool);
    pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pool.queueFamilyIndex = s->dev.family;
    r = JBI_VK_TRY(&s->dev, CreateCommandPool, s->dev.device, &pool, NULL, &b->pool);
    if (r != VK_SUCCESS) {
        b->pool = VK_NULL_HANDLE;
        return r;
    }
    memset(&cmd, 0, sizeof cmd);
    cmd.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cmd.commandPool = b->pool;
    cmd.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cmd.commandBufferCount = 1;
    r = JBI_VK_TRY(&s->dev, AllocateCommandBuffers, s->dev.device, &cmd, &b->cmd);
    if (r != VK_SUCCESS)
        return r;
    /* Written by the host, read by shaders; coherent where there is such
       memory, else flushed before each submission. */
    res = jbi_vk_buffer_create(&s->dev, &b->staging, JBI_VK_STAGING,
                               VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT,
                               VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (res != JBI_VK_OK)
        return res == JBI_VK_NO_MEMORY ? VK_ERROR_OUT_OF_DEVICE_MEMORY
                                       : VK_ERROR_INITIALIZATION_FAILED;
    memset(&set, 0, sizeof set);
    set.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    set.descriptorPool = s->descriptors;
    set.descriptorSetCount = 1;
    set.pSetLayouts = &s->set_layout;
    return JBI_VK_TRY(&s->dev, AllocateDescriptorSets, s->dev.device, &set, &b->set);
}

/* A descriptor set pointed at the buffers (bindings.glsl), with `third`
   at binding 2, its first `range` bytes (VK_WHOLE_SIZE: all): a batch's
   staging, for the scanout's set the readback buffer (transfer.c,
   "Scanout"), for a frame in flight's the rows of its readback buffer. */
static void bind_set(jbi_vk *s, VkDescriptorSet set, VkBuffer third, VkDeviceSize range)
{
    VkDescriptorBufferInfo bufs[JBI_VK_BINDINGS];
    VkWriteDescriptorSet write;

    bufs[0].buffer = s->vram.buf;
    bufs[1].buffer = s->pool.buf;
    bufs[2].buffer = third;
    /* At 1x no shader reaches the scaled plane's binding, which must
       still name a buffer: VRAM's again. */
    bufs[3].buffer = s->hvram.buf != VK_NULL_HANDLE ? s->hvram.buf : s->vram.buf;
    for (int i = 0; i < JBI_VK_BINDINGS; ++i) {
        bufs[i].offset = 0;
        bufs[i].range = VK_WHOLE_SIZE;
    }
    bufs[2].range = range;
    memset(&write, 0, sizeof write);
    write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    write.dstSet = set;
    write.dstBinding = 0;
    write.descriptorCount = JBI_VK_BINDINGS;
    write.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo = bufs;
    s->dev.vk.UpdateDescriptorSets(s->dev.device, 1, &write, 0, NULL);
}

void jbi_vk_frame_bind(jbi_vk *s, jbi_vk_frame *f)
{
    bind_set(s, f->set, f->buf.buf, f->zat);
}

void jbi_vk_readback_bind(jbi_vk *s)
{
    bind_set(s, s->readback_set, s->readback.buf, VK_WHOLE_SIZE);
}

void jbi_vk_batches_bind(jbi_vk *s)
{
    for (int k = 0; k < JBI_VK_BATCHES; ++k)
        bind_set(s, s->batches[k].set, s->batches[k].staging.buf, VK_WHOLE_SIZE);
    jbi_vk_readback_bind(s);
}

int jbi_vk_batches_create(jbi_vk *s)
{
    VkSemaphoreTypeCreateInfo type;
    VkSemaphoreCreateInfo sem;
    VkResult r;

    memset(&type, 0, sizeof type);
    type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    type.initialValue = 0;
    memset(&sem, 0, sizeof sem);
    sem.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    sem.pNext = &type;
    r = JBI_VK_TRY(&s->dev, CreateSemaphore, s->dev.device, &sem, NULL, &s->timeline);
    if (r != VK_SUCCESS) {
        s->timeline = VK_NULL_HANDLE;
        return jbi_vk_result(r);
    }
    r = set_layout(s);
    if (r == VK_SUCCESS)
        r = descriptors(s);
    for (int i = 0; i < JBI_VK_BATCHES && r == VK_SUCCESS; ++i)
        r = batch_create(s, &s->batches[i]);
    if (r == VK_SUCCESS) {
        VkDescriptorSetAllocateInfo set;

        memset(&set, 0, sizeof set);
        set.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        set.descriptorPool = s->descriptors;
        set.descriptorSetCount = 1;
        set.pSetLayouts = &s->set_layout;
        r = JBI_VK_TRY(&s->dev, AllocateDescriptorSets, s->dev.device, &set, &s->readback_set);
        /* Each frame's, pointed at its buffers when it is
           first taken (transfer.c, "Frames in flight"). */
        for (int i = 0; i < JBI_VK_OUTPUTS && r == VK_SUCCESS; ++i)
            r = JBI_VK_TRY(&s->dev, AllocateDescriptorSets, s->dev.device, &set,
                           &s->frames[i].set);
    }
    if (r != VK_SUCCESS) {
        jbi_vk_log(&s->dev, "jitterbug: no Vulkan command buffers or staging (%d)", (int)r);
        return jbi_vk_result(r);
    }
    jbi_vk_batches_bind(s);
    return JBI_VK_OK;
}

void jbi_vk_batches_destroy(jbi_vk *s)
{
    const jbi_vk_fns *vk = &s->dev.vk;
    VkDevice dev = s->dev.device;

    for (int i = 0; i < JBI_VK_BATCHES; ++i) {
        jbi_vk_batch *b = &s->batches[i];

        jbi_vk_buffer_destroy(&s->dev, &b->staging);
        vk->DestroyCommandPool(dev, b->pool, NULL); /* frees its command buffer */
        b->pool = VK_NULL_HANDLE;
    }
    for (int i = 0; i < JBI_VK_OUTPUTS; ++i) {
        jbi_vk_buffer_destroy(&s->dev, &s->frames[i].buf);
        s->frames[i].set = VK_NULL_HANDLE; /* freed with the pool below */
        s->frames[i].busy = 0;
    }
    vk->DestroyDescriptorPool(dev, s->descriptors, NULL); /* frees the sets */
    if (s->shared == NULL) {
        vk->DestroyPipelineLayout(dev, s->layout, NULL);
        vk->DestroyDescriptorSetLayout(dev, s->set_layout, NULL);
    }
    vk->DestroySemaphore(dev, s->timeline, NULL);
    s->descriptors = VK_NULL_HANDLE;
    s->layout = VK_NULL_HANDLE;
    s->set_layout = VK_NULL_HANDLE;
    s->timeline = VK_NULL_HANDLE;
}

/* ------------------------------------------------------------------------ */
/* Recording */

int jbi_vk_reserve(jbi_vk *s, size_t bytes, uint32_t *offset)
{
    return jbi_vk_reserve_work(s, bytes, 0, offset);
}

uint64_t jbi_vk_batch_work(const jbi_vk *s)
{
    return s->batches[s->open].work;
}

uint32_t jbi_vk_pieces(jbi_vk *s, uint64_t each, uint32_t count)
{
    for (;;) {
        uint64_t used, room;

        if (s->failed)
            return 0;
        used = jbi_vk_batch_work(s);
        room = used < s->batch_work ? (s->batch_work - used) / (each ? each : 1) : 0;
        if (room > 0 || used == 0)
            return room == 0 ? 1 : room < count ? (uint32_t)room : count;
        jbi_vk_submit(s);
    }
}

int jbi_vk_reserve_work(jbi_vk *s, size_t bytes, uint64_t work, uint32_t *offset)
{
    jbi_vk_batch *b = &s->batches[s->open];
    size_t at;

    *offset = 0;
    if (s->failed)
        return 0;
    if (s->released) {
        /* Released draws go first (vk.c, "Drawing"), and may take staging
           of their own or submit the batch. */
        jbi_vk_draw_queue(s);
        if (s->failed)
            return 0;
        b = &s->batches[s->open];
    }
    at = (b->used + 3) & ~(size_t)3;
    if (at + bytes > JBI_VK_STAGING || b->commands >= JBI_VK_BATCH_COMMANDS ||
        (work > 0 && b->work > 0 && b->work + work > s->batch_work)) {
        /* Out of staging or commands, or enough drawing for one
           submission (vk_state.h, JBI_VK_BATCH_WORK). Submitting opens
           the next batch only after waiting for what the device last did
           with it; if that (or the submission) failed, its staging may
           still be in use: no offset in it is handed out. */
        jbi_vk_submit(s);
        if (s->failed)
            return 0;
        b = &s->batches[s->open];
        at = 0;
    }
    b->used = at + bytes;
    b->work += work;
    s->work_peak = b->work > s->work_peak ? b->work : s->work_peak;
    s->staged += bytes;
    *offset = (uint32_t)at;
    return 1;
}

void *jbi_vk_staged(jbi_vk *s, uint32_t offset)
{
    return (uint8_t *)s->batches[s->open].staging.map + offset;
}

/* Everything any command may have written, available and visible to every
   later command's reads and writes: the one barrier the backend records
   (vk.c, "Synchronisation"). */
static void barrier(jbi_vk *s, VkCommandBuffer c)
{
    VkMemoryBarrier m;
    VkPipelineStageFlags stages = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                  VK_PIPELINE_STAGE_TRANSFER_BIT;

    memset(&m, 0, sizeof m);
    m.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    m.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    m.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT |
                      VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    s->dev.vk.CmdPipelineBarrier(c, stages, stages, 0, 1, &m, 0, NULL, 0, NULL);
}

/* The open batch's command buffer, begun if it was not, ready for one
   more command after the barrier it needs; what is held (the snapshots,
   the pending load) is not recorded first. NULL once the device failed. */
static VkCommandBuffer command(jbi_vk *s)
{
    jbi_vk_batch *b = &s->batches[s->open];

    if (s->failed)
        return VK_NULL_HANDLE;
    if (!b->recording) {
        VkCommandBufferBeginInfo begin;
        VkResult r;

        memset(&begin, 0, sizeof begin);
        begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        r = JBI_VK_TRY(&s->dev, BeginCommandBuffer, b->cmd, &begin);
        if (r != VK_SUCCESS) {
            jbi_vk_fail(s, "vkBeginCommandBuffer", r);
            return VK_NULL_HANDLE;
        }
        s->dev.vk.CmdBindDescriptorSets(b->cmd, VK_PIPELINE_BIND_POINT_COMPUTE, s->layout, 0, 1,
                                        &b->set, 0, NULL);
        b->recording = 1;
        /* Earlier batches' writes: a barrier's first scope reaches back
           through every command submitted before it on the queue. */
        s->barrier_due = s->submitted > 0;
    }
    if (s->barrier_due)
        barrier(s, b->cmd);
    s->barrier_due = 1; /* every command writes VRAM or the pool */
    ++b->commands;
    return b->cmd;
}

VkCommandBuffer jbi_vk_cmd(jbi_vk *s)
{
    if (s->failed)
        return VK_NULL_HANDLE;
    /* What is held, each itself a command, recorded first in the order it
       came: the snapshots, then the pending load, as a load held with
       snapshots always came after them (vk.c, "Palettes"). */
    if (s->snaps.count > 0)
        jbi_vk_emit_snapshots(s);
    if (s->load.active)
        jbi_vk_emit_load(s);
    return command(s);
}

void jbi_vk_dispatch(jbi_vk *s, int pipe, const void *push, uint32_t push_size, uint32_t gx,
                     uint32_t gy)
{
    VkCommandBuffer c = jbi_vk_cmd(s);
    VkPipeline p;

    if (c == VK_NULL_HANDLE || gx == 0 || gy == 0)
        return;
    p = jbi_vk_pipeline_get(s, pipe);
    if (p == VK_NULL_HANDLE)
        return;
    s->dev.vk.CmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    s->dev.vk.CmdPushConstants(c, s->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, push_size, push);
    s->dev.vk.CmdDispatch(c, gx, gy, 1);
    ++s->dispatches;
}

/*
 * The snapshots held (vk.c, "Palettes"), in one dispatch of snapshot.comp,
 * a workgroup each, their entries in the open batch's staging from word
 * snaps.at; their staging and work were reserved as each came. Recorded
 * by command, not jbi_vk_cmd: a pending load came after them, so it must
 * not be recorded first.
 */
void jbi_vk_emit_snapshots(jbi_vk *s)
{
    uint32_t push[2];
    VkCommandBuffer c;

    if (s->snaps.count == 0)
        return;
    push[0] = s->snaps.at;
    push[1] = (uint32_t)s->snaps.count;
    s->snaps.count = 0;
    c = command(s);
    if (c == VK_NULL_HANDLE)
        return;
    {
        VkPipeline p = jbi_vk_pipeline_get(s, JBI_VK_PIPE_SNAPSHOT);

        if (p == VK_NULL_HANDLE)
            return;
        s->dev.vk.CmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, p);
    }
    s->dev.vk.CmdPushConstants(c, s->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof push, push);
    s->dev.vk.CmdDispatch(c, push[1], 1, 1);
    ++s->dispatches;
    ++s->snapshot_dispatches;
}

/* The words a row of w pixels from x touches in a plane row of wpr
   words, at most all of them. */
static uint32_t row_words(uint32_t x, uint32_t w, uint32_t wpr)
{
    uint32_t n = ((x + w - 1) >> 1) - (x >> 1) + 1;

    return n > wpr ? wpr : n;
}

/* load.comp over one plane (0 or 1, at scale n), each staged pixel b x b
   of its pixels. */
static void load_plane(jbi_vk *s, const jbi_vk_load *l, uint32_t plane, uint32_t n, uint32_t b)
{
    uint32_t push[14];

    push[0] = l->x;
    push[1] = l->y;
    push[2] = l->w;
    push[3] = l->h;
    push[4] = l->src;
    push[5] = l->pitch;
    push[6] = l->mask.check != 0;
    push[7] = l->mask.set;
    push[8] = row_words(l->x * b, l->w * b, JBI_VK_WORDS_W * n);
    push[9] = plane;
    push[10] = b;
    push[11] = JBI_VRAM_W * n;
    push[12] = JBI_VRAM_H * n;
    /* Depth export (vk.c, "Depth"): a load into the plane displayed (not
       a raw write) puts +INFINITY on every pixel it writes there. */
    push[13] = jbi_vk_zwin(s) > 0 && l->target == JBI_VK_LOAD_PLANES &&
                       (plane == 1) == (s->scale > 1)
                   ? (uint32_t)jbi_vk_zwin(s) * n
                   : 0;
    jbi_vk_dispatch(s, JBI_VK_PIPE_LOAD, push, sizeof push, (push[8] + 127) / 128, l->h * b);
}

void jbi_vk_emit_load(jbi_vk *s)
{
    jbi_vk_load l = s->load;
    uint32_t n = (uint32_t)s->scale;

    if (!l.active)
        return;
    s->load.active = 0;
    if (l.target == JBI_VK_LOAD_RAW_SCALED) {
        load_plane(s, &l, 1, n, 1);
        return;
    }
    /* As the software backend loads (src/soft/transfer.c): every pixel
       into its N x N block of the scaled plane, checked there by each
       scaled pixel's own mask bit, and into the 1x plane by the 1x
       pixel's. The planes are apart, so the order does not matter. */
    if (l.target == JBI_VK_LOAD_PLANES && n > 1)
        load_plane(s, &l, 1, n, n);
    load_plane(s, &l, 0, 1, 1);
}

/* ------------------------------------------------------------------------ */
/* Submission */

/*
 * Marks. A submission the device dropped without running it still lets
 * its timeline value be reached: on radv, when amdgpu stops a submission
 * that ran too long, every later one of the context is dropped while
 * vkWaitSemaphores and the idle waits succeed (transfer.c, "the mark").
 * So each batch's command buffer ends with a word of its own written,
 * the low 32 bits of its timeline value, at JBI_VK_BATCH_MARKS +
 * JBI_VK_MARK_SLOT k in the marks buffer, a slot of its own (vkCmdFillBuffer after the barrier, then made
 * visible to the host). Once the wait for that value returns, the word
 * is read: before the batch is used again, and for every batch at
 * jbi_vk_finish, which is before anything reads results back. A word
 * without its value means the submission did not run, and the backend
 * fails as lost (VK_ERROR_DEVICE_LOST). The words are zeroed by the host
 * at creation, and a batch's values only grow, so a word holds its own
 * value only once its submission ran.
 */
static void record_mark(jbi_vk *s, int k, uint64_t value)
{
    jbi_vk_batch *b = &s->batches[k];
    VkCommandBuffer c = b->cmd;
    VkMemoryBarrier pre, host;
    /* A mapped display plane can be read once this submission completes,
       so its compute writes are made visible as a readback's are. */
    int host_shader = b->has_extra_mark || b->reads_back || s->vram.map || s->hvram.map;

    /* Order the mark writes after every compute and transfer write in the
       batch (using TRANSFER as the destination stage avoids a redundant
       compute-to-compute memory barrier before the mark fill). When a
       readback or frame-in-flight mark is pending on this batch, coalesce it
       with the batch mark and a single HOST barrier. */
    memset(&pre, 0, sizeof pre);
    pre.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    pre.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
    pre.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    s->dev.vk.CmdPipelineBarrier(c, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                        VK_PIPELINE_STAGE_TRANSFER_BIT,
                                 VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &pre, 0, NULL, 0, NULL);
    s->dev.vk.CmdFillBuffer(c, s->marks.buf, JBI_VK_BATCH_MARKS + JBI_VK_MARK_SLOT * (VkDeviceSize)k,
                            4, (uint32_t)value);
    if (b->has_extra_mark)
        s->dev.vk.CmdFillBuffer(c, s->marks.buf, b->extra_mark_at, 4, b->extra_mark_val);
    memset(&host, 0, sizeof host);
    host.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
    host.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT |
                         (host_shader ? VK_ACCESS_SHADER_WRITE_BIT : 0u);
    host.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    s->dev.vk.CmdPipelineBarrier(c, VK_PIPELINE_STAGE_TRANSFER_BIT |
                                        (host_shader ? VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT : 0u),
                                 VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &host, 0, NULL, 0, NULL);
    b->has_extra_mark = 0;
}

/*
 * Tests (jbi_vk_options.check_sync): each range flushed or invalidated
 * as Vulkan gets it (loader.c, mapped_range), which must begin at an atom
 * and end at one or at the memory's end, and meet nothing a submission
 * not yet waited for may write: its batch's mark slot, the readback mark
 * and the readback buffer for one that reads back, its staging (written
 * by the host, read by the device: a flush must not meet it either).
 */
static int meets(VkDeviceSize a0, VkDeviceSize a1, VkDeviceSize b0, VkDeviceSize b1)
{
    return a0 < b1 && b0 < a1;
}

void jbi_vk_sync_check(void *user, const jbi_vk_buffer *buf, VkDeviceSize offset,
                       VkDeviceSize size)
{
    jbi_vk *s = user;
    VkDeviceSize atom = s->dev.props.limits.nonCoherentAtomSize, end = offset + size;
    const char *why = NULL;

    atom = s->dev.atom_min > atom ? s->dev.atom_min : atom;
    ++s->sync_checks;
    /* A batch's mark invalidated while another batch has not been waited
       for: the case a shared atom would race in. */
    if (buf == &s->marks && offset >= JBI_VK_BATCH_MARKS)
        for (int k = 0; k < JBI_VK_BATCHES; ++k) {
            const jbi_vk_batch *b = &s->batches[k];
            VkDeviceSize slot = JBI_VK_BATCH_MARKS + JBI_VK_MARK_SLOT * (VkDeviceSize)k;

            if (b->value > s->waited && !meets(offset, end, slot, slot + JBI_VK_MARK_SLOT)) {
                ++s->sync_marks_live;
                break;
            }
        }
    if (offset % atom != 0 || (end % atom != 0 && end != buf->alloc) || end > buf->alloc)
        why = "not whole atoms of the memory";
    for (int k = 0; k < JBI_VK_BATCHES && why == NULL; ++k) {
        const jbi_vk_batch *b = &s->batches[k];
        VkDeviceSize slot = JBI_VK_BATCH_MARKS + JBI_VK_MARK_SLOT * (VkDeviceSize)k;

        if (b->value == 0 || b->value <= s->waited)
            continue; /* nothing of it running */
        if (buf == &s->marks && meets(offset, end, slot, slot + JBI_VK_MARK_SLOT))
            why = "a running submission's mark";
        else if (buf == &s->marks && b->reads_back &&
                 meets(offset, end, JBI_VK_READBACK_MARK, JBI_VK_READBACK_MARK + JBI_VK_MARK_SLOT))
            why = "a running readback's mark";
        else if ((buf == &s->readback || buf == &s->frames[JBI_VK_DISPLAY_SLOT].buf) &&
                 b->reads_back)
            why = "a running readback's pixels";
        else if (buf == &s->vram || buf == &s->hvram)
            why = "a running submission's display plane";
        else if (buf == &b->staging)
            why = "a running submission's staging";
    }
    for (int i = 0; i < JBI_FRAME_SLOTS && why == NULL; ++i) {
        const jbi_vk_frame *f = &s->frames[i];
        VkDeviceSize slot = JBI_VK_FRAME_MARKS + JBI_VK_MARK_SLOT * (VkDeviceSize)i;

        if (!f->busy || f->value <= s->waited)
            continue; /* nothing of it running */
        if (buf == &f->buf)
            why = "a running frame's pixels";
        else if (buf == &s->marks && meets(offset, end, slot, slot + JBI_VK_MARK_SLOT))
            why = "a running frame's mark";
    }
    if (why != NULL) {
        ++s->sync_faults;
        jbi_vk_log(&s->dev, "jitterbug: check_sync: [%llu, %llu) of a buffer of %llu: %s",
                   (unsigned long long)offset, (unsigned long long)end,
                   (unsigned long long)buf->alloc, why);
    }
}

/* Batch k's mark, once the wait for its value has returned. */
static void check_mark(jbi_vk *s, int k)
{
    jbi_vk_batch *b = &s->batches[k];
    VkResult r;

    if (s->failed || b->value == 0 || b->checked == b->value)
        return;
    /* Its own slot alone: other batches' may be being written. */
    r = jbi_vk_buffer_invalidate(&s->dev, &s->marks,
                                 JBI_VK_BATCH_MARKS + JBI_VK_MARK_SLOT * (VkDeviceSize)k, 4);
    if (r != VK_SUCCESS) {
        jbi_vk_fail(s, "vkInvalidateMappedMemoryRanges", r);
        return;
    }
    if (((const uint32_t *)s->marks.map)[(JBI_VK_BATCH_MARKS + JBI_VK_MARK_SLOT * k) / 4] !=
        (uint32_t)b->value) {
        jbi_vk_fail(s, "a submission (it did not run: the device was lost)", VK_ERROR_DEVICE_LOST);
        return;
    }
    b->checked = b->value;
}

static void wait_for(jbi_vk *s, uint64_t value)
{
    VkSemaphoreWaitInfo info;
    VkResult r;

    /* A successful wait on this timeline covers every lower value,
       including the last use of a batch about to be recycled. Only
       actual waits advance waited. The caller still checks the marks. */
    if (s->failed || value <= s->waited)
        return;
    memset(&info, 0, sizeof info);
    info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    info.semaphoreCount = 1;
    info.pSemaphores = &s->timeline;
    info.pValues = &value;
    r = JBI_VK_TRY(&s->dev, WaitSemaphores, s->dev.device, &info, UINT64_MAX);
    if (r != VK_SUCCESS)
        jbi_vk_fail(s, "vkWaitSemaphores", r);
    else
        s->waited = value;
}

void jbi_vk_submit(jbi_vk *s)
{
    jbi_vk_batch *b = &s->batches[s->open];
    VkTimelineSemaphoreSubmitInfo timeline;
    VkSubmitInfo info;
    uint64_t value;
    VkResult r;

    if (s->failed)
        return;
    if (s->released)
        jbi_vk_draw_queue(s); /* released draws (vk.c, "Drawing") */
    if (s->failed)
        return;
    b = &s->batches[s->open]; /* which drawing may have submitted */
    /* What is held, in its order (jbi_vk_cmd); either begins the batch if
       nothing else did. */
    jbi_vk_emit_snapshots(s);
    jbi_vk_emit_load(s);
    if (s->failed || !b->recording)
        return;
    b->recording = 0;
    value = s->submitted + 1;
    record_mark(s, s->open, value);
    r = JBI_VK_TRY(&s->dev, EndCommandBuffer, b->cmd);
    if (r == VK_SUCCESS)
        r = jbi_vk_buffer_flush(&s->dev, &b->staging, 0, b->used);
    if (r != VK_SUCCESS) {
        jbi_vk_fail(s, "vkEndCommandBuffer", r);
        return;
    }
    memset(&timeline, 0, sizeof timeline);
    timeline.sType = VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO;
    timeline.signalSemaphoreValueCount = 1;
    timeline.pSignalSemaphoreValues = &value;
    memset(&info, 0, sizeof info);
    info.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    info.pNext = &timeline;
    /* Tests: a submission dropped, its value signalled with nothing run
       (jbi_vk_options.drop_submission). */
    info.commandBufferCount = s->drop_at != 0 && s->submits + 1 == s->drop_at ? 0 : 1;
    info.pCommandBuffers = &b->cmd;
    info.signalSemaphoreCount = 1;
    info.pSignalSemaphores = &s->timeline;
    jbi_vk_shared_lock(s->shared);
    r = JBI_VK_TRY(&s->dev, QueueSubmit, s->dev.queue, 1, &info, VK_NULL_HANDLE);
    jbi_vk_shared_unlock(s->shared);
    if (r != VK_SUCCESS) {
        jbi_vk_fail(s, "vkQueueSubmit", r);
        return;
    }
    s->submitted = value;
    b->value = value;
    ++s->submits;

    /* The next batch, once the device is done with what it last held:
       its command buffer and staging are reused from here. */
    s->open = (s->open + 1) % JBI_VK_BATCHES;
    b = &s->batches[s->open];
    wait_for(s, b->value);
    check_mark(s, s->open);
    if (s->failed)
        return;
    r = JBI_VK_TRY(&s->dev, ResetCommandPool, s->dev.device, b->pool, 0);
    if (r != VK_SUCCESS)
        jbi_vk_fail(s, "vkResetCommandPool", r);
    b->used = 0;
    b->commands = 0;
    b->work = 0;
    b->reads_back = 0;
    b->has_extra_mark = 0;
}

int jbi_vk_wait_value(jbi_vk *s, uint64_t value)
{
    wait_for(s, value);
    for (int k = 0; k < JBI_VK_BATCHES; ++k)
        if (s->batches[k].value != 0 && s->batches[k].value <= value)
            check_mark(s, k);
    return !s->failed;
}

void jbi_vk_finish(jbi_vk *s)
{
    jbi_vk_submit(s);
    wait_for(s, s->submitted);
    for (int k = 0; k < JBI_VK_BATCHES; ++k)
        check_mark(s, k);
}
