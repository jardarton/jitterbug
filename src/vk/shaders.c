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

/*
 * The pipeline of one shader. A shader's specialization constant 0 (a
 * VkBool32) is spec when spec is not NULL, else its default: draw.comp's
 * FORCE_WIDE, set for jbi_vk_options.force_wide alone.
 */
static VkResult pipeline(jbi_vk *s, const uint32_t *code, size_t bytes, const VkBool32 *spec,
                         VkPipeline *out)
{
    VkShaderModuleCreateInfo module;
    VkComputePipelineCreateInfo info;
    VkSpecializationMapEntry entry;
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
        entry.constantID = 0;
        entry.offset = 0;
        entry.size = sizeof *spec;
        special.mapEntryCount = 1;
        special.pMapEntries = &entry;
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

int jbi_vk_pipelines_create(jbi_vk *s)
{
    /* On the stack: a static table of pointers would be relocated data,
       which the library keeps none of (tests/exports.cmake). */
    const struct {
        const uint32_t *code;
        size_t bytes;
    } shaders[JBI_VK_PIPES] = {
        [JBI_VK_PIPE_DRAW] = {spv_draw, sizeof spv_draw},
        [JBI_VK_PIPE_LOAD] = {spv_load, sizeof spv_load},
        [JBI_VK_PIPE_COPY] = {spv_copy, sizeof spv_copy},
        [JBI_VK_PIPE_COPY_ROWS] = {spv_copy_rows, sizeof spv_copy_rows},
        [JBI_VK_PIPE_REPLICATE] = {spv_replicate, sizeof spv_replicate},
        [JBI_VK_PIPE_AVERAGE] = {spv_average, sizeof spv_average},
    };

    const VkBool32 force_wide = VK_TRUE;

    for (int i = 0; i < JBI_VK_PIPES; ++i) {
        VkResult r = pipeline(s, shaders[i].code, shaders[i].bytes,
                              i == JBI_VK_PIPE_DRAW && s->force_wide ? &force_wide : NULL,
                              &s->pipes[i]);

        if (r != VK_SUCCESS) {
            jbi_vk_log(&s->dev, "jitterbug: a Vulkan compute pipeline failed (%d)", (int)r);
            return jbi_vk_result(r);
        }
    }
    return JBI_VK_OK;
}

void jbi_vk_pipelines_destroy(jbi_vk *s)
{
    for (int i = 0; i < JBI_VK_PIPES; ++i) {
        s->dev.vk.DestroyPipeline(s->dev.device, s->pipes[i], NULL);
        s->pipes[i] = VK_NULL_HANDLE;
    }
}
