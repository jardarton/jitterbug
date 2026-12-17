/*
 * A library named as the Vulkan loader is (libvulkan.so.1,
 * libvulkan.1.dylib) that is not one: no vkGetInstanceProcAddr. Put first
 * on the library path (api_backend_not_a_loader, tests/CMakeLists.txt), it
 * is what the backend's search for the loader opens first, and must pass
 * over for the real loader after it (src/vk/loader.c).
 */
int jb_not_a_vulkan_loader(void);

int jb_not_a_vulkan_loader(void)
{
    return 0;
}
