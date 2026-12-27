/*
 * The Vulkan backend's compute pipelines, from SPIR-V compiled at build
 * time by glslang (the .comp files in src/vk/shaders; CMakeLists.txt) and
 * embedded here as read-only data: nothing is loaded from files at run
 * time.
 */
#include <string.h>

#include "vk/vk_state.h"

/* draw.comp's modules (JB_SCALED, JB_PERSP, JB_DEPTH_EXPORT).
   The narrow pipelines specialise the ordinary perspective modules. */
static const uint32_t spv_draw_1x[] = {
#include "draw_1x.spv.inc"
};
static const uint32_t spv_draw_1x_persp[] = {
#include "draw_1x_persp.spv.inc"
};
static const uint32_t spv_draw_scaled[] = {
#include "draw_scaled.spv.inc"
};
static const uint32_t spv_draw_scaled_persp[] = {
#include "draw_scaled_persp.spv.inc"
};
static const uint32_t spv_draw_1x_z[] = {
#include "draw_1x_z.spv.inc"
};
static const uint32_t spv_draw_1x_persp_z[] = {
#include "draw_1x_persp_z.spv.inc"
};
static const uint32_t spv_draw_scaled_z[] = {
#include "draw_scaled_z.spv.inc"
};
static const uint32_t spv_draw_scaled_persp_z[] = {
#include "draw_scaled_persp_z.spv.inc"
};
static const uint32_t spv_draw_opaque[] = {
#include "draw_opaque.spv.inc"
};
static const uint32_t spv_draw_opaque_1x[] = {
#include "draw_opaque_1x.spv.inc"
};
static const uint32_t spv_load[] = {
#include "load.spv.inc"
};
static const uint32_t spv_copy[] = {
#include "copy.spv.inc"
};
static const uint32_t spv_copy_rows[] = {
#include "copy_rows.spv.inc"
};
static const uint32_t spv_replicate[] = {
#include "replicate.spv.inc"
};
static const uint32_t spv_average[] = {
#include "average.spv.inc"
};
static const uint32_t spv_snapshot[] = {
#include "snapshot.spv.inc"
};
static const uint32_t spv_scanout[] = {
#include "scanout.spv.inc"
};

/* draw.comp's specialisation constants (its constant_ids 0 to 5). */
typedef struct {
    VkBool32 force_wide, px_shared, depth_share, word_texels, short_steps, narrow;
} draw_spec;

/*
 * The pipeline of one shader. draw.comp's specialisation constants are
 * *spec when spec is not NULL (every other shader has none): FORCE_WIDE,
 * set for jbi_vk_options.force_wide alone; PX_SHARED, where its pixels
 * are kept: in workgroup memory, but on a CPU device (lavapipe), where
 * that measured slower than the invocation's own arrays (up to a sixth of
 * a frame at 3x), unless jbi_vk_options.px_shared asks for it; and
 * DEPTH_SHARE, whether a DEPTH pipeline may take a triangle's depths from
 * its W plane: always, but in the 1x pass on a CPU device, where
 * lavapipe's LLVM miscompiled that pipeline with it for some x86 CPUs
 * (draw.comp). WORD_TEXELS enables direct word addressing for texture
 * fetches on GPUs (texture.glsl). SHORT_SPAN enables Q24 steps
 * (persp.glsl). NARROW skips wide perspective math and serial draws
 * in tiled passes which need neither. Vulkan ignores map entries for IDs
 * absent from the module. On failure, *call names the failed Vulkan call.
 */
static VkResult pipeline(jbi_vk_device *dev, VkPipelineLayout layout, const uint32_t *code,
                         size_t bytes, const draw_spec *spec, VkPipeline *out, const char **call)
{
    VkShaderModuleCreateInfo module;
    VkComputePipelineCreateInfo info;
    enum { CONSTANTS = sizeof(draw_spec) / sizeof(VkBool32) };
    VkSpecializationMapEntry entries[CONSTANTS];
    VkSpecializationInfo special;
    VkShaderModule m;
    VkResult r;

    memset(&module, 0, sizeof module);
    module.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    module.codeSize = bytes;
    module.pCode = code;
    *call = "vkCreateShaderModule";
    r = JBI_VK_TRY(dev, CreateShaderModule, dev->device, &module, NULL, &m);
    if (r != VK_SUCCESS)
        return r;
    *call = "vkCreateComputePipelines";
    memset(&info, 0, sizeof info);
    info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = m;
    info.stage.pName = "main";
    if (spec != NULL) {
        for (uint32_t i = 0; i < CONSTANTS; ++i) {
            entries[i].constantID = i;
            entries[i].offset = i * (uint32_t)sizeof(VkBool32);
            entries[i].size = sizeof(VkBool32);
        }
        special.mapEntryCount = CONSTANTS;
        special.pMapEntries = entries;
        special.dataSize = sizeof *spec;
        special.pData = spec;
        info.stage.pSpecializationInfo = &special;
    }
    info.layout = layout;
    r = JBI_VK_TRY(dev, CreateComputePipelines, dev->device, VK_NULL_HANDLE, 1, &info, NULL, out);
    if (r != VK_SUCCESS)
        *out = VK_NULL_HANDLE;
    dev->vk.DestroyShaderModule(dev->device, m, NULL);
    return r;
}

static int scaled_draw(int i)
{
    if (i >= JBI_VK_PIPE_DRAW_1X && i <= JBI_VK_PIPE_DRAW_SCALED_PERSP_Z)
        return ((i - JBI_VK_PIPE_DRAW_1X) & 2) != 0;
    return i == JBI_VK_PIPE_OPAQUE || i == JBI_VK_PIPE_NARROW_SCALED;
}

/* Pipeline i, if it is not made yet: JBI_VK_OK or why not (logged). */
static int make_on(jbi_vk_device *dev, VkPipelineLayout layout, int force_wide, int px_shared,
                   int short_steps, int i, VkPipeline *out)
{
    /* On the stack: a static table of pointers (or a switch the compiler
       makes one of) would be relocated data, which the library keeps
       none of (tests/exports.cmake). */
    const struct {
        const uint32_t *code;
        size_t bytes;
    } shaders[JBI_VK_PIPES] = {
        [JBI_VK_PIPE_DRAW_1X] = {spv_draw_1x, sizeof spv_draw_1x},
        [JBI_VK_PIPE_DRAW_1X_PERSP] = {spv_draw_1x_persp, sizeof spv_draw_1x_persp},
        [JBI_VK_PIPE_DRAW_SCALED] = {spv_draw_scaled, sizeof spv_draw_scaled},
        [JBI_VK_PIPE_DRAW_SCALED_PERSP] = {spv_draw_scaled_persp, sizeof spv_draw_scaled_persp},
        [JBI_VK_PIPE_DRAW_1X_Z] = {spv_draw_1x_z, sizeof spv_draw_1x_z},
        [JBI_VK_PIPE_DRAW_1X_PERSP_Z] = {spv_draw_1x_persp_z, sizeof spv_draw_1x_persp_z},
        [JBI_VK_PIPE_DRAW_SCALED_Z] = {spv_draw_scaled_z, sizeof spv_draw_scaled_z},
        [JBI_VK_PIPE_DRAW_SCALED_PERSP_Z] = {spv_draw_scaled_persp_z,
                                             sizeof spv_draw_scaled_persp_z},
        [JBI_VK_PIPE_OPAQUE] = {spv_draw_opaque, sizeof spv_draw_opaque},
        [JBI_VK_PIPE_OPAQUE_1X] = {spv_draw_opaque_1x, sizeof spv_draw_opaque_1x},
        [JBI_VK_PIPE_NARROW_1X] = {spv_draw_1x_persp, sizeof spv_draw_1x_persp},
        [JBI_VK_PIPE_NARROW_SCALED] = {spv_draw_scaled_persp, sizeof spv_draw_scaled_persp},
        [JBI_VK_PIPE_LOAD] = {spv_load, sizeof spv_load},
        [JBI_VK_PIPE_COPY] = {spv_copy, sizeof spv_copy},
        [JBI_VK_PIPE_COPY_ROWS] = {spv_copy_rows, sizeof spv_copy_rows},
        [JBI_VK_PIPE_REPLICATE] = {spv_replicate, sizeof spv_replicate},
        [JBI_VK_PIPE_AVERAGE] = {spv_average, sizeof spv_average},
        [JBI_VK_PIPE_SNAPSHOT] = {spv_snapshot, sizeof spv_snapshot},
        [JBI_VK_PIPE_SCANOUT] = {spv_scanout, sizeof spv_scanout},
    };
    int draw = i - JBI_VK_PIPE_DRAW_1X;
    const char *call = "";
    draw_spec spec;
    VkResult r;

    if (*out != VK_NULL_HANDLE)
        return JBI_VK_OK;
    spec.narrow = i == JBI_VK_PIPE_NARROW_1X || i == JBI_VK_PIPE_NARROW_SCALED;
    spec.short_steps = short_steps ? VK_TRUE : VK_FALSE;
    spec.force_wide = force_wide ? VK_TRUE : VK_FALSE;
    spec.px_shared = jbi_vk_px_shared(dev, px_shared) ? VK_TRUE : VK_FALSE;
    spec.depth_share = jbi_vk_can_share_depth(dev, scaled_draw(i)) ? VK_TRUE : VK_FALSE;
    spec.word_texels = dev->props.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU ? VK_TRUE : VK_FALSE;
    r = pipeline(dev, layout, shaders[i].code, shaders[i].bytes,
                 draw >= 0 ? &spec : NULL, out, &call);
    if (r == VK_SUCCESS)
        return JBI_VK_OK;
    jbi_vk_log(dev, "jitterbug: %s failed for a Vulkan compute pipeline (%d)", call, (int)r);
    return jbi_vk_result(r);
}

static int short_span(const jbi_vk *s, int i)
{
    if (i == JBI_VK_PIPE_DRAW_SCALED_PERSP || i == JBI_VK_PIPE_DRAW_SCALED_PERSP_Z ||
        i == JBI_VK_PIPE_OPAQUE || i == JBI_VK_PIPE_NARROW_SCALED)
        return s->persp_span <= 8;
    return s->persp_span_1x <= 4 &&
           (i == JBI_VK_PIPE_DRAW_1X_PERSP || i == JBI_VK_PIPE_DRAW_1X_PERSP_Z ||
            i == JBI_VK_PIPE_OPAQUE_1X || i == JBI_VK_PIPE_NARROW_1X);
}

static int make(jbi_vk *s, int i)
{
    return make_on(&s->dev, s->layout, s->force_wide, s->px_shared, short_span(s, i), i,
                   &s->pipes[i]);
}

/*
 * When each pipeline is made. draw.comp's are large (50 to 135 KB of
 * SPIR-V each), and take a driver 0.02 to 0.3 s apiece on the integrated
 * Radeon (radv, its shader cache cold; a few milliseconds from the cache)
 * and on lavapipe. Separate modules for scale, perspective and depth
 * halve compilation time as a driver translates the whole module before
 * dropping what constants rule out. The narrow pipelines reuse the two
 * perspective modules without depth. All a scale can draw with are made before
 * anything draws at it, so that no draw waits for one (a stall a game
 * would see mid-frame) and none can fail once a context is made at its
 * scale: creation makes the small shaders and the 1x pipelines, and above
 * 1x the scaled pass's pipelines too (jbi_vk_pipelines_create: a failure is
 * jb_create's, out of memory or unsupported, as for any of creation's
 * calls), and a change of scale makes the scaled pipelines if they are
 * not made yet, before it changes anything (jbi_vk_pipelines_scaled, from
 * scaled.c: a failure is a scale refused, the old scale and picture kept,
 * as for its plane). Each is kept until the backend goes (at 1x again
 * too), with its FORCE_WIDE where the options ask (tests).
 */
int jbi_vk_pipelines_create(jbi_vk *s, int scaled)
{
    if (s->shared != NULL)
        return JBI_VK_OK; /* lazily compiled into s->shared on first dispatch */
    for (int i = 0; i < JBI_VK_PIPES; ++i) {
        int r;

        if (i >= JBI_VK_PIPE_OPAQUE && !jbi_vk_specialized_draws(s))
            continue;
        if (!scaled && scaled_draw(i))
            continue; /* by a change of scale, if one comes */
        if (i >= JBI_VK_PIPE_DRAW_1X_Z && i <= JBI_VK_PIPE_DRAW_SCALED_PERSP_Z)
            continue; /* by depth export, if it is turned on */
        r = make(s, i);
        if (r != JBI_VK_OK)
            return r;
    }
    return JBI_VK_OK;
}

int jbi_vk_pipelines_scaled(jbi_vk *s)
{
    int r;

    if (s->shared != NULL)
        return JBI_VK_OK;
    r = make(s, JBI_VK_PIPE_DRAW_SCALED);
    r = r == JBI_VK_OK ? make(s, JBI_VK_PIPE_DRAW_SCALED_PERSP) : r;
    if (r == JBI_VK_OK && jbi_vk_specialized_draws(s)) {
        r = make(s, JBI_VK_PIPE_OPAQUE);
        if (r == JBI_VK_OK)
            r = make(s, JBI_VK_PIPE_NARROW_SCALED);
    }
    /* with depth export on, its pipelines of the scaled pass too */
    return r == JBI_VK_OK && s->zwin > 0 ? jbi_vk_pipelines_depth(s, 1) : r;
}

int jbi_vk_pipelines_depth(jbi_vk *s, int scaled)
{
    int r;

    if (s->shared != NULL)
        return JBI_VK_OK;
    r = make(s, JBI_VK_PIPE_DRAW_1X_Z);
    r = r == JBI_VK_OK ? make(s, JBI_VK_PIPE_DRAW_1X_PERSP_Z) : r;
    r = r == JBI_VK_OK && scaled ? make(s, JBI_VK_PIPE_DRAW_SCALED_Z) : r;
    return r == JBI_VK_OK && scaled ? make(s, JBI_VK_PIPE_DRAW_SCALED_PERSP_Z) : r;
}

VkPipeline jbi_vk_pipeline_get(jbi_vk *s, int pipe)
{
    int variant;
    VkPipeline *slot, p;

    if (s->pipes[pipe] != VK_NULL_HANDLE)
        return s->pipes[pipe];
    if (s->shared == NULL)
        return VK_NULL_HANDLE;
    variant = (s->force_wide ? 1 : 0) | (s->px_shared ? 2 : 0) | (short_span(s, pipe) ? 4 : 0);
    jbi_vk_shared_lock(s->shared);
    slot = jbi_vk_shared_pipe_slot(s->shared, variant, pipe);
    if (*slot == VK_NULL_HANDLE)
        (void)make_on(jbi_vk_shared_device(s->shared), jbi_vk_shared_layout(s->shared),
                      s->force_wide, s->px_shared, short_span(s, pipe), pipe, slot);
    p = *slot;
    jbi_vk_shared_unlock(s->shared);
    if (p == VK_NULL_HANDLE)
        jbi_vk_fail(s, "vkCreateComputePipelines", VK_ERROR_OUT_OF_HOST_MEMORY);
    else
        s->pipes[pipe] = p;
    return p;
}

void jbi_vk_pipelines_destroy(jbi_vk *s)
{
    for (int i = 0; i < JBI_VK_PIPES; ++i) {
        if (s->shared == NULL)
            s->dev.vk.DestroyPipeline(s->dev.device, s->pipes[i], NULL);
        s->pipes[i] = VK_NULL_HANDLE;
    }
}
