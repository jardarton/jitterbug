// The public header compiles as C++ and links against the C library; its
// helper macros are constant expressions there too. The Vulkan backend's
// header compiles as C++ as well (it is only declared here: this program
// does not link jitterbug_vk, as the package's consumer_vk.cpp does).
#include <jitterbug.h>
#include <jitterbug_vk.h>

#include <type_traits>

static const uint32_t words[] = {
    JB_GP1_DISPLAY_ENABLE(1),
    JB_GP1_DISPLAY_AREA(0, 240),
    JB_GP1_DISPLAY_MODE(320, 240),
    JB_GP0_DRAW_MODE(640, 0, JB_BLEND_ADD, JB_TEX_8BIT, 1),
    JB_GP0_TEXTURE_WINDOW(1, 2, 3, 4),
    JB_GP0_DRAW_AREA_TOP_LEFT(0, 0),
    JB_GP0_DRAW_AREA_BOTTOM_RIGHT(319, 239),
    JB_GP0_DRAW_OFFSET(-1, 2),
    JB_GP0_MASK(1, 0),
    JB_GP0_XY(3, 4),
    JB_GP0_CLEAR_CACHE,
    JB_RGB_TO_15(JB_NEUTRAL),
    JB_RGB15(1, 2, 3) | JB_TEXEL_SEMI,
};

// jb_config.backend takes a backend's entry point by its type.
static_assert(std::is_same<decltype(&jb_vulkan), jb_backend_fn>::value,
              "jb_vulkan is a jb_backend_fn");
static_assert(std::is_same<decltype(&jb_vulkan_devices),
                           int (JB_CALL *)(jb_vulkan_device *, int, jb_result *)>::value,
              "jb_vulkan_devices");
static_assert(std::is_same<decltype(&jb_vulkan_context_device),
                           jb_result (JB_CALL *)(const jb_context *, jb_vulkan_device *)>::value,
              "jb_vulkan_context_device");
static_assert(sizeof(jb_vulkan_device().name) == 256 && sizeof(jb_vulkan_device().id) == 33,
              "jb_vulkan_device holds a name and an id");
static_assert(std::is_same<decltype(jb_config().backend_device), const char *>::value,
              "jb_config.backend_device");

int main()
{
    if (jb_version() != static_cast<unsigned>(JB_VERSION))
        return 1;
    if (jb_backend(nullptr) != -1)
        return 1;
    return words[0] == 0x03000000u && words[12] == 0x8c41u ? 0 : 1;
}
