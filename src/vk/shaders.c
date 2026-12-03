/*
 * The Vulkan backend's compute pipelines, from SPIR-V compiled at build
 * time by glslang (the .comp files in src/vk/shaders; CMakeLists.txt) and
 * embedded here as read-only data: nothing is loaded from files at run
 * time.
 */
#include <string.h>

#include "vk/vk_state.h"

static const uint32_t spv_draw[] = {
#include "draw.spv.inc"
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

/* draw.comp's specialisation constants (its constant_ids 0 to 2). */
typedef struct {
    VkBool32 force_wide, persp, scaled;
} draw_spec;

/*
 * The pipeline of one shader. draw.comp's specialisation constants are
 * *spec when spec is not NULL (every other shader has none): FORCE_WIDE,
 * set for jbi_vk_options.force_wide alone, PERSP and SCALED, its variant
 * (draw.comp).
 */
static VkResult pipeline(jbi_vk *s, const uint32_t *code, size_t bytes, const draw_spec *spec,
                         VkPipeline *out)
{
    VkShaderModuleCreateInfo module;
    VkComputePipelineCreateInfo info;
    VkSpecializationMapEntry entries[3];
    VkSpecializationInfo special;
    VkShaderModule m;
    VkResult r;

    memset(&module, 0, sizeof module);
    module.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    module.codeSize = bytes;
    module.pCode = code;
    r = JBI_VK_TRY(&s->dev, CreateShaderModule, s->dev.device, &module, NULL, &m);
    if (r != VK_SUCCESS)
        return r;
    memset(&info, 0, sizeof info);
    info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    info.stage.module = m;
    info.stage.pName = "main";
    if (spec != NULL) {
        for (uint32_t i = 0; i < 3; ++i) {
            entries[i].constantID = i;
            entries[i].offset = i * (uint32_t)sizeof(VkBool32);
            entries[i].size = sizeof(VkBool32);
        }
        special.mapEntryCount = 3;
        special.pMapEntries = entries;
        special.dataSize = sizeof *spec;
        special.pData = spec;
        info.stage.pSpecializationInfo = &special;
    }
    info.layout = s->layout;
    r = JBI_VK_TRY(&s->dev, CreateComputePipelines, s->dev.device, VK_NULL_HANDLE, 1, &info, NULL,
                   out);
    if (r != VK_SUCCESS)
        *out = VK_NULL_HANDLE;
    s->dev.vk.DestroyShaderModule(s->dev.device, m, NULL);
    return r;
}

static VkResult make(jbi_vk *s, int i)
{
    /* On the stack: a static table of pointers (or a switch the compiler
       makes one of) would be relocated data, which the library keeps
       none of (tests/exports.cmake). */
    const struct {
        const uint32_t *code;
        size_t bytes;
    } shaders[JBI_VK_PIPES] = {
        [JBI_VK_PIPE_DRAW_1X] = {spv_draw, sizeof spv_draw},
        [JBI_VK_PIPE_DRAW_1X_PERSP] = {spv_draw, sizeof spv_draw},
        [JBI_VK_PIPE_DRAW_SCALED] = {spv_draw, sizeof spv_draw},
        [JBI_VK_PIPE_DRAW_SCALED_PERSP] = {spv_draw, sizeof spv_draw},
        [JBI_VK_PIPE_LOAD] = {spv_load, sizeof spv_load},
        [JBI_VK_PIPE_COPY] = {spv_copy, sizeof spv_copy},
        [JBI_VK_PIPE_COPY_ROWS] = {spv_copy_rows, sizeof spv_copy_rows},
        [JBI_VK_PIPE_REPLICATE] = {spv_replicate, sizeof spv_replicate},
        [JBI_VK_PIPE_AVERAGE] = {spv_average, sizeof spv_average},
    };
    int draw = i - JBI_VK_PIPE_DRAW_1X;
    draw_spec spec;

    spec.force_wide = s->force_wide ? VK_TRUE : VK_FALSE;
    spec.persp = (draw & 1) ? VK_TRUE : VK_FALSE;
    spec.scaled = (draw & 2) ? VK_TRUE : VK_FALSE;
    return pipeline(s, shaders[i].code, shaders[i].bytes, draw >= 0 && draw < 4 ? &spec : NULL,
                    &s->pipes[i]);
}

/*
 * When each pipeline is made. draw.comp is one large module (some 400 KB
 * of SPIR-V), and a driver turns all of it into its own code for each
 * variant before it drops what the variant's constants rule out: about
 * 0.2 s a variant on the integrated Radeon (radv, its shader cache cold;
 * a few milliseconds from the cache) and 0.1 s on lavapipe, against 0.6
 * and 0.35 s for the one pipeline of both passes and every kind there was
 * before. So creation makes every pipeline but three of draw.comp's: the
 * 1x pass's without perspective, the one every configuration draws with
 * (fills, at every scale), and the small shaders, so that a device that
 * cannot compile draw.comp fails jb_create (JBI_VK_UNSUPPORTED, or
 * JBI_VK_NO_MEMORY, which backend_fallback can act on) as before. The 1x
 * pass's with perspective (used only at 1x, pass_1x) and the scaled
 * pass's two (above 1x) are made by the first dispatch that needs them
 * (jbi_vk_pipeline), the same SPIR-V with other constants; should that
 * fail, the backend stops as at any failed call while drawing
 * (jbi_vk_fail: JB_ERROR_DEVICE_LOST from jb_check, the call and its
 * result in the log), and what it would have drawn is not drawn.
 */
int jbi_vk_pipelines_create(jbi_vk *s)
{
    for (int i = 0; i < JBI_VK_PIPES; ++i) {
        VkResult r;

        if (i == JBI_VK_PIPE_DRAW_1X_PERSP || i == JBI_VK_PIPE_DRAW_SCALED ||
            i == JBI_VK_PIPE_DRAW_SCALED_PERSP)
            continue; /* when first used */
        r = make(s, i);
        if (r != VK_SUCCESS) {
            jbi_vk_log(&s->dev, "jitterbug: a Vulkan compute pipeline failed (%d)", (int)r);
            return jbi_vk_result(r);
        }
    }
    return JBI_VK_OK;
}

VkPipeline jbi_vk_pipeline(jbi_vk *s, int i)
{
    VkResult r;

    if (s->pipes[i] != VK_NULL_HANDLE || s->failed)
        return s->pipes[i];
    r = make(s, i);
    if (r != VK_SUCCESS)
        jbi_vk_fail(s, "vkCreateComputePipelines", r);
    return s->pipes[i];
}

void jbi_vk_pipelines_destroy(jbi_vk *s)
{
    for (int i = 0; i < JBI_VK_PIPES; ++i) {
        s->dev.vk.DestroyPipeline(s->dev.device, s->pipes[i], NULL);
        s->pipes[i] = VK_NULL_HANDLE;
    }
}
