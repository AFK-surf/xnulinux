// SPDX-License-Identifier: GPL-2.0-only
/* xnu-vt's output through the GPU: the output is a Vulkan display taken from the DRM file, the hosted frame's memory is
 * imported where it lies and copied on the GPU into the swapchain's image. */
#include "xnu-vt-vk.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <vulkan/vulkan.h>

#define CHECK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) vdie(#call ": %d", (int)r_); } while (0)

static void vdie(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fputs("xnu-vt: vulkan: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
    exit(1);
}

static VkInstance inst;
static VkPhysicalDevice pd;
static VkDevice dev;
static VkQueue queue;
static uint32_t qfam;
static VkCommandBuffer cmd;
static VkFence fence;
static VkSemaphore sem_acquired, sem_drawn;
static VkDisplayKHR display;
static VkSurfaceKHR surface;
static VkSwapchainKHR swapchain;
static VkImage images[8];
static uint32_t nimages, out_w, out_h, refresh_mhz;
static int drm_fd;
static VkPhysicalDeviceMemoryProperties memory;
static struct { VkBuffer buffer; VkDeviceMemory mem; void *base; int fd; } sources[VKP_SOURCES];
static int use_dmabuf;
static VkImage mid, palette;
static VkDeviceMemory mid_mem, palette_mem;
static uint32_t mid_w, mid_h;
static VkResult (*acquire_drm_display)(VkPhysicalDevice, int32_t, VkDisplayKHR);
static VkResult (*release_display)(VkPhysicalDevice, VkDisplayKHR);
static VkResult (*fd_properties)(VkDevice, VkExternalMemoryHandleTypeFlagBits, int, VkMemoryFdPropertiesKHR *);
static VkResult (*host_pointer_properties)(VkDevice, VkExternalMemoryHandleTypeFlagBits, const void *, VkMemoryHostPointerPropertiesEXT *);

#ifdef __aarch64__
/* Clean dirty CPU cache lines to PoC for non-coherent dma-buf importers (e.g. msm_gem_import MSM_BO_WC). */
static void clean_dcache_poc(const void *addr, size_t len)
{
    uint64_t ctr;
    __asm__ volatile("mrs %0, ctr_el0" : "=r"(ctr));
    size_t step = (size_t)4u << ((ctr >> 16) & 0xfu);
    uintptr_t p = (uintptr_t)addr & ~(step - 1);
    uintptr_t end = (uintptr_t)addr + len;
    for (; p < end; p += step)
        __asm__ volatile("dc cvac, %0" :: "r"(p) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}
#endif

static uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags flags)
{
    for (uint32_t i = 0; i < memory.memoryTypeCount; i++)
        if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & flags) == flags)
            return i;
    vdie("no memory type of %#x with %#x", bits, flags);
    return 0;
}

static void image_create(uint32_t w, uint32_t h, VkImage *image, VkDeviceMemory *mem)
{
    VkImageCreateInfo ci = {.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_B8G8R8A8_UNORM,
        .extent = {w, h, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT};
    CHECK(vkCreateImage(dev, &ci, NULL, image));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(dev, *image, &req);
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size,
        .memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
    CHECK(vkAllocateMemory(dev, &ai, NULL, mem));
    CHECK(vkBindImageMemory(dev, *image, *mem, 0));
}

static void layout(VkImage image, VkImageLayout from, VkImageLayout to)
{
    VkImageMemoryBarrier b = {.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .oldLayout = from, .newLayout = to,
        .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
        .dstAccessMask = to == VK_IMAGE_LAYOUT_PRESENT_SRC_KHR ? 0 : VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = image,
        .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

static void run(void)
{
    CHECK(vkEndCommandBuffer(cmd));
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd};
    CHECK(vkQueueSubmit(queue, 1, &si, fence));
    CHECK(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX));
    CHECK(vkResetFences(dev, 1, &fence));
}

static void begin(void)
{
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CHECK(vkBeginCommandBuffer(cmd, &bi));
}

void vkp_init(int drm, uint32_t connector, uint32_t width, uint32_t height, uint32_t mhz)
{
    for (unsigned i = 0; i < VKP_SOURCES; i++)
        sources[i].fd = -1;
    drm_fd = drm;
    out_w = width;
    out_h = height;
    refresh_mhz = mhz;
    static const char *const iext[] = {"VK_KHR_surface", "VK_KHR_display", "VK_EXT_direct_mode_display", "VK_EXT_acquire_drm_display"};
    VkApplicationInfo app = {.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO, .pApplicationName = "xnu-vt", .apiVersion = VK_API_VERSION_1_2};
    VkInstanceCreateInfo ici = {.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, .pApplicationInfo = &app, .enabledExtensionCount = 4,
        .ppEnabledExtensionNames = iext};
    CHECK(vkCreateInstance(&ici, NULL, &inst));
    VkResult (*get_drm_display)(VkPhysicalDevice, int32_t, uint32_t, VkDisplayKHR *) = (void *)vkGetInstanceProcAddr(inst, "vkGetDrmDisplayEXT");
    acquire_drm_display = (void *)vkGetInstanceProcAddr(inst, "vkAcquireDrmDisplayEXT");
    release_display = (void *)vkGetInstanceProcAddr(inst, "vkReleaseDisplayEXT");
    if (!get_drm_display || !acquire_drm_display || !release_display)
        vdie("no VK_EXT_acquire_drm_display");
    VkPhysicalDevice pds[8];
    uint32_t n = 8;
    VkResult r = vkEnumeratePhysicalDevices(inst, &n, pds);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE)
        vdie("vkEnumeratePhysicalDevices: %d", (int)r);
    for (uint32_t i = 0; i < n && !pd; i++)
        if (get_drm_display(pds[i], drm_fd, connector, &display) == VK_SUCCESS)
            pd = pds[i];
    if (!pd)
        vdie("no Vulkan device drives connector %u", connector);
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(pd, &props);
    vkGetPhysicalDeviceMemoryProperties(pd, &memory);
    VkQueueFamilyProperties qf[16];
    uint32_t nq = 16;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &nq, qf);
    for (qfam = 0; qfam < nq && !(qf[qfam].queueFlags & VK_QUEUE_GRAPHICS_BIT); qfam++)
        ;
    if (qfam == nq)
        vdie("no graphics queue");
    uint32_t next = 0;
    CHECK(vkEnumerateDeviceExtensionProperties(pd, NULL, &next, NULL));
    VkExtensionProperties *exts = calloc(next ? next : 1, sizeof *exts);
    if (!exts)
        vdie("out of memory");
    if (next)
        CHECK(vkEnumerateDeviceExtensionProperties(pd, NULL, &next, exts));
    int has_fd = 0, has_dmabuf = 0, has_host = 0;
    for (uint32_t i = 0; i < next; i++) {
        has_fd |= !strcmp(exts[i].extensionName, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
        has_dmabuf |= !strcmp(exts[i].extensionName, VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME);
        has_host |= !strcmp(exts[i].extensionName, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
    }
    free(exts);
    const char *dext[4];
    uint32_t ndext = 0;
    dext[ndext++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    if (has_fd && has_dmabuf) {
        use_dmabuf = 1;
        dext[ndext++] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
        dext[ndext++] = VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME;
    } else if (has_host) {
        dext[ndext++] = VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME;
    } else {
        vdie("no VK_EXT_external_memory_dma_buf or VK_EXT_external_memory_host");
    }
    float priority = 1;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam, .queueCount = 1,
        .pQueuePriorities = &priority};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci,
        .enabledExtensionCount = ndext, .ppEnabledExtensionNames = dext};
    CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
    vkGetDeviceQueue(dev, qfam, 0, &queue);
    if (use_dmabuf) {
        fd_properties = (void *)vkGetDeviceProcAddr(dev, "vkGetMemoryFdPropertiesKHR");
        if (!fd_properties)
            vdie("no VK_KHR_external_memory_fd");
    } else {
        host_pointer_properties = (void *)vkGetDeviceProcAddr(dev, "vkGetMemoryHostPointerPropertiesEXT");
        if (!host_pointer_properties)
            vdie("no VK_EXT_external_memory_host");
    }
    VkCommandPool pool;
    VkCommandPoolCreateInfo pci = {.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, .queueFamilyIndex = qfam};
    CHECK(vkCreateCommandPool(dev, &pci, NULL, &pool));
    VkCommandBufferAllocateInfo cai = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, .commandPool = pool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY, .commandBufferCount = 1};
    CHECK(vkAllocateCommandBuffers(dev, &cai, &cmd));
    VkFenceCreateInfo fci = {.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    CHECK(vkCreateFence(dev, &fci, NULL, &fence));
    VkSemaphoreCreateInfo sci = {.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    CHECK(vkCreateSemaphore(dev, &sci, NULL, &sem_acquired));
    CHECK(vkCreateSemaphore(dev, &sci, NULL, &sem_drawn));

    image_create(2, 1, &palette, &palette_mem);
    begin();
    layout(palette, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkClearColorValue black = {.float32 = {0, 0, 0, 1}};
    VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, palette, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
    layout(palette, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    run();
    VkBuffer white;
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = 4, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    CHECK(vkCreateBuffer(dev, &bci, NULL, &white));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev, white, &req);
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex =
        memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    VkDeviceMemory white_mem;
    CHECK(vkAllocateMemory(dev, &ai, NULL, &white_mem));
    CHECK(vkBindBufferMemory(dev, white, white_mem, 0));
    void *p;
    CHECK(vkMapMemory(dev, white_mem, 0, 4, 0, &p));
    memset(p, 0xff, 4);
    vkUnmapMemory(dev, white_mem);
    begin();
    layout(palette, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy one = {.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageOffset = {1, 0, 0}, .imageExtent = {1, 1, 1}};
    vkCmdCopyBufferToImage(cmd, white, palette, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &one);
    layout(palette, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
    run();
    vkDestroyBuffer(dev, white, NULL);
    vkFreeMemory(dev, white_mem, NULL);
    fprintf(stderr, "xnu-vt: vulkan: %s (%s)\n", props.deviceName, use_dmabuf ? "dma-buf" : "host-ptr");
}

void vkp_source(unsigned slot, void *base, int fd, size_t size)
{
    if (sources[slot].buffer) {
        CHECK(vkDeviceWaitIdle(dev));
        vkDestroyBuffer(dev, sources[slot].buffer, NULL);
        vkFreeMemory(dev, sources[slot].mem, NULL);
        sources[slot].buffer = VK_NULL_HANDLE;
        sources[slot].mem = VK_NULL_HANDLE;
    }
    if (sources[slot].fd >= 0) {
        close(sources[slot].fd);
        sources[slot].fd = -1;
    }
    sources[slot].base = NULL;
    if (!base && fd < 0)
        return;
    if (use_dmabuf) {
        if (fd < 0)
            vdie("dma-buf import without fd");
        VkExternalMemoryBufferCreateInfo ext = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
            .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT};
        VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &ext, .size = size,
            .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
        CHECK(vkCreateBuffer(dev, &bci, NULL, &sources[slot].buffer));
        VkMemoryRequirements req;
        vkGetBufferMemoryRequirements(dev, sources[slot].buffer, &req);
        VkMemoryFdPropertiesKHR fdp = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
        CHECK(fd_properties(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd, &fdp));
        int import_fd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
        int sync_fd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
        if (import_fd < 0 || sync_fd < 0)
            vdie("dup dma-buf fd: %s", strerror(errno));
        VkImportMemoryFdInfoKHR import = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
            .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, .fd = import_fd};
        VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &import,
            .allocationSize = req.size > size ? req.size : size,
            .memoryTypeIndex = memory_type(req.memoryTypeBits & fdp.memoryTypeBits, 0)};
        CHECK(vkAllocateMemory(dev, &ai, NULL, &sources[slot].mem));
        CHECK(vkBindBufferMemory(dev, sources[slot].buffer, sources[slot].mem, 0));
        sources[slot].fd = sync_fd;
        sources[slot].base = base;
        return;
    }
    if (!base)
        vdie("host-pointer import without mapping");
    VkExternalMemoryBufferCreateInfo ext = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT};
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &ext, .size = size,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    CHECK(vkCreateBuffer(dev, &bci, NULL, &sources[slot].buffer));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev, sources[slot].buffer, &req);
    VkMemoryHostPointerPropertiesEXT host = {.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    CHECK(host_pointer_properties(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, base, &host));
    VkImportMemoryHostPointerInfoEXT import = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, .pHostPointer = base};
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &import, .allocationSize = size,
        .memoryTypeIndex = memory_type(req.memoryTypeBits & host.memoryTypeBits, 0)};
    CHECK(vkAllocateMemory(dev, &ai, NULL, &sources[slot].mem));
    CHECK(vkBindBufferMemory(dev, sources[slot].buffer, sources[slot].mem, 0));
    sources[slot].base = base;
}

void vkp_acquire(void)
{
    CHECK(acquire_drm_display(pd, drm_fd, display));
    VkDisplayModePropertiesKHR modes[128];
    uint32_t n = 128, best = UINT32_MAX;
    VkResult r = vkGetDisplayModePropertiesKHR(pd, display, &n, modes);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE)
        vdie("vkGetDisplayModePropertiesKHR: %d", (int)r);
    for (uint32_t i = 0; i < n; i++) {
        const VkDisplayModeParametersKHR *m = &modes[i].parameters;
        if (m->visibleRegion.width != out_w || m->visibleRegion.height != out_h)
            continue;
        uint32_t off = m->refreshRate > refresh_mhz ? m->refreshRate - refresh_mhz : refresh_mhz - m->refreshRate;
        uint32_t best_off = best == UINT32_MAX ? UINT32_MAX : modes[best].parameters.refreshRate > refresh_mhz ?
            modes[best].parameters.refreshRate - refresh_mhz : refresh_mhz - modes[best].parameters.refreshRate;
        if (off < best_off)
            best = i;
    }
    if (best == UINT32_MAX)
        vdie("the display has no %ux%u mode", out_w, out_h);
    VkDisplayPlanePropertiesKHR planes[16];
    uint32_t np = 16, plane = UINT32_MAX;
    r = vkGetPhysicalDeviceDisplayPlanePropertiesKHR(pd, &np, planes);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE)
        vdie("vkGetPhysicalDeviceDisplayPlanePropertiesKHR: %d", (int)r);
    for (uint32_t i = 0; i < np && plane == UINT32_MAX; i++) {
        VkDisplayKHR on[8];
        uint32_t nd = 8;
        if (planes[i].currentDisplay && planes[i].currentDisplay != display)
            continue;
        r = vkGetDisplayPlaneSupportedDisplaysKHR(pd, i, &nd, on);
        for (uint32_t d = 0; (r == VK_SUCCESS || r == VK_INCOMPLETE) && d < nd; d++)
            if (on[d] == display)
                plane = i;
    }
    if (plane == UINT32_MAX)
        vdie("no plane for the display");
    VkDisplaySurfaceCreateInfoKHR sci = {.sType = VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR, .displayMode = modes[best].displayMode,
        .planeIndex = plane, .planeStackIndex = planes[plane].currentStackIndex, .transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR,
        .globalAlpha = 1, .alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR, .imageExtent = {out_w, out_h}};
    CHECK(vkCreateDisplayPlaneSurfaceKHR(inst, &sci, NULL, &surface));
    VkBool32 ok = VK_FALSE;
    CHECK(vkGetPhysicalDeviceSurfaceSupportKHR(pd, qfam, surface, &ok));
    VkSurfaceCapabilitiesKHR caps;
    CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surface, &caps));
    if (!ok || !(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        vdie("the display's surface takes no copies (usage %#x)", caps.supportedUsageFlags);
    VkSurfaceFormatKHR formats[64];
    uint32_t nf = 64, f = UINT32_MAX;
    r = vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surface, &nf, formats);
    for (uint32_t i = 0; (r == VK_SUCCESS || r == VK_INCOMPLETE) && i < nf && f == UINT32_MAX; i++)
        if (formats[i].format == VK_FORMAT_B8G8R8A8_UNORM)
            f = i;
    if (f == UINT32_MAX)
        vdie("the display's surface has no B8G8R8A8_UNORM format");
    uint32_t img_count = caps.minImageCount < 2 ? 2 : caps.minImageCount;
    if (caps.maxImageCount && img_count > caps.maxImageCount)
        img_count = caps.maxImageCount;
    VkSwapchainCreateInfoKHR ci = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surface,
        .minImageCount = img_count, .imageFormat = formats[f].format,
        .imageColorSpace = formats[f].colorSpace, .imageExtent = {out_w, out_h}, .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE};
    CHECK(vkCreateSwapchainKHR(dev, &ci, NULL, &swapchain));
    nimages = 8;
    r = vkGetSwapchainImagesKHR(dev, swapchain, &nimages, images);
    if (r != VK_SUCCESS)
        vdie("vkGetSwapchainImagesKHR: %d (%u images)", (int)r, nimages);
    fprintf(stderr, "xnu-vt: vulkan: display mode %ux%u at %u.%03u Hz, %u images\n", out_w, out_h, modes[best].parameters.refreshRate / 1000,
            modes[best].parameters.refreshRate % 1000, nimages);
}

void vkp_release(void)
{
    CHECK(vkDeviceWaitIdle(dev));
    vkDestroySwapchainKHR(dev, swapchain, NULL);
    vkDestroySurfaceKHR(inst, surface, NULL);
    swapchain = VK_NULL_HANDLE;
    surface = VK_NULL_HANDLE;
    CHECK(release_display(pd, display));
}

static void fill(VkImage image, int colour, int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    VkImageBlit b = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{colour, 0, 0}, {colour + 1, 1, 1}},
        .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffsets = {{x0, y0, 0}, {x1, y1, 1}}};
    vkCmdBlitImage(cmd, palette, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
}

static uint32_t current;
static int copies;

void vkp_frame_begin(void)
{
    VkResult r = vkAcquireNextImageKHR(dev, swapchain, UINT64_MAX, sem_acquired, VK_NULL_HANDLE, &current);
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
        vdie("vkAcquireNextImageKHR: %d", (int)r);
    copies = 0;
}

void vkp_frame_copy(const struct vkp_view *v)
{
    VkImage image = images[current];
    VkImageSubresourceRange all = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    int32_t x1 = v->x + v->width * v->scale, y1 = v->y + v->height * v->scale;
    begin();
    layout(image, copies ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (v->x || v->y || (uint32_t)x1 != out_w || (uint32_t)y1 != out_h) {
        VkClearColorValue black = {.float32 = {0, 0, 0, 1}};
        vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
    }
    if (v->width && v->height && use_dmabuf) {
        struct dma_buf_sync sync = {.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE};
        while (ioctl(sources[v->source].fd, DMA_BUF_IOCTL_SYNC, &sync) < 0 && errno == EINTR)
            ;
#ifdef __aarch64__
        if (sources[v->source].base) {
            size_t bytes = (size_t)(v->height - 1) * v->row_pixels * 4 + (size_t)v->width * 4;
            clean_dcache_poc((const uint8_t *)sources[v->source].base + v->offset, bytes);
        }
#endif
    }
    VkBufferImageCopy copy = {.bufferOffset = v->offset, .bufferRowLength = v->row_pixels, .bufferImageHeight = v->height,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {v->width, v->height, 1}};
    if (!v->width) {
    } else if (v->scale == 1) {
        copy.imageOffset = (VkOffset3D){v->x, v->y, 0};
        vkCmdCopyBufferToImage(cmd, sources[v->source].buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    } else {
        if (mid_w != v->width || mid_h != v->height) {
            if (mid) {
                vkDestroyImage(dev, mid, NULL);
                vkFreeMemory(dev, mid_mem, NULL);
            }
            image_create(mid_w = v->width, mid_h = v->height, &mid, &mid_mem);
        }
        layout(mid, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
        vkCmdCopyBufferToImage(cmd, sources[v->source].buffer, mid, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        layout(mid, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkImageBlit b = {.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .srcOffsets = {{0, 0, 0}, {v->width, v->height, 1}},
            .dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .dstOffsets = {{v->x, v->y, 0}, {x1, y1, 1}}};
        vkCmdBlitImage(cmd, mid, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, VK_FILTER_NEAREST);
    }
    CHECK(vkEndCommandBuffer(cmd));
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .waitSemaphoreCount = copies ? 0 : 1, .pWaitSemaphores = &sem_acquired,
        .pWaitDstStageMask = &stage, .commandBufferCount = 1, .pCommandBuffers = &cmd};
    CHECK(vkQueueSubmit(queue, 1, &si, fence));
    CHECK(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX));
    CHECK(vkResetFences(dev, 1, &fence));
    copies++;
}

void vkp_frame_end(const struct vkp_view *v)
{
    VkImage image = images[current];
    int32_t x1 = v->x + v->width * v->scale, y1 = v->y + v->height * v->scale;
    begin();
    for (int row = 0; v->arrow && v->arrow[row]; row++) {
        const char *line = v->arrow[row];
        int32_t top = v->arrow_y + row * (int32_t)v->cell, bottom = top + v->cell;
        if (top >= y1)
            break;
        bottom = bottom > y1 ? y1 : bottom;
        for (int a = 0; line[a];) {
            int e = a;
            while (line[e] == line[a])
                e++;
            int32_t left = v->arrow_x + a * (int32_t)v->cell, right = v->arrow_x + e * (int32_t)v->cell;
            right = right > x1 ? x1 : right;
            if (line[a] != ' ' && left < right)
                fill(image, line[a] != 'X', left, top, right, bottom);
            a = e;
        }
    }
    layout(image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    CHECK(vkEndCommandBuffer(cmd));
    VkSubmitInfo si = {.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO, .commandBufferCount = 1, .pCommandBuffers = &cmd, .signalSemaphoreCount = 1,
        .pSignalSemaphores = &sem_drawn};
    CHECK(vkQueueSubmit(queue, 1, &si, fence));
    VkPresentInfoKHR pi = {.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, .waitSemaphoreCount = 1, .pWaitSemaphores = &sem_drawn,
        .swapchainCount = 1, .pSwapchains = &swapchain, .pImageIndices = &current};
    VkResult r = vkQueuePresentKHR(queue, &pi);
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
        vdie("vkQueuePresentKHR: %d", (int)r);
    CHECK(vkWaitForFences(dev, 1, &fence, VK_TRUE, UINT64_MAX));
    CHECK(vkResetFences(dev, 1, &fence));
}
