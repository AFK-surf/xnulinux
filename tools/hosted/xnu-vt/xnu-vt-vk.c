// SPDX-License-Identifier: GPL-2.0-only
/* xnu-vt's output through the GPU: the output is a Vulkan display taken from the DRM file, the hosted frame's memory is
 * imported where it lies (as a host allocation, or as fki's dma-buf of the pages where the driver has no such import)
 * and copied on the GPU into the swapchain's image. */
#include "xnu-vt-vk.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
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
static struct { VkBuffer buffer; VkDeviceMemory mem; } sources[VKP_SOURCES];
static VkImage mid;
static VkDeviceMemory mid_mem;
static VkRenderPass pass;
static VkFramebuffer framebuffers[8];
static uint32_t mid_w, mid_h;
static VkResult (*acquire_drm_display)(VkPhysicalDevice, int32_t, VkDisplayKHR);
static VkResult (*host_pointer_properties)(VkDevice, VkExternalMemoryHandleTypeFlagBits, const void *, VkMemoryHostPointerPropertiesEXT *);
static VkResult (*fd_properties)(VkDevice, VkExternalMemoryHandleTypeFlagBits, int, VkMemoryFdPropertiesKHR *);
static int dmabuf;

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

static void begin(void)
{
    VkCommandBufferBeginInfo bi = {.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT};
    CHECK(vkBeginCommandBuffer(cmd, &bi));
}

void vkp_init(int drm, uint32_t connector, uint32_t width, uint32_t height, uint32_t mhz)
{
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
    if (!get_drm_display || !acquire_drm_display)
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
    /* the hosted pages as a host allocation where the driver imports one, else as a dma-buf */
    VkExtensionProperties have[512];
    uint32_t nhave = 512, host = 0, fd = 0, dma = 0;
    r = vkEnumerateDeviceExtensionProperties(pd, NULL, &nhave, have);
    if (r != VK_SUCCESS && r != VK_INCOMPLETE)
        vdie("vkEnumerateDeviceExtensionProperties: %d", (int)r);
    for (uint32_t i = 0; i < nhave; i++) {
        host |= !strcmp(have[i].extensionName, "VK_EXT_external_memory_host");
        fd |= !strcmp(have[i].extensionName, "VK_KHR_external_memory_fd");
        dma |= !strcmp(have[i].extensionName, "VK_EXT_external_memory_dma_buf");
    }
    if (!host && !(fd && dma))
        vdie("%s imports neither a host allocation nor a dma-buf", props.deviceName);
    dmabuf = !host;
    const char *dext[] = {"VK_KHR_swapchain", "VK_EXT_external_memory_host", NULL};
    if (dmabuf) {
        dext[1] = "VK_KHR_external_memory_fd";
        dext[2] = "VK_EXT_external_memory_dma_buf";
    }
    float priority = 1;
    VkDeviceQueueCreateInfo qci = {.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, .queueFamilyIndex = qfam, .queueCount = 1,
        .pQueuePriorities = &priority};
    VkDeviceCreateInfo dci = {.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qci,
        .enabledExtensionCount = dmabuf ? 3 : 2, .ppEnabledExtensionNames = dext};
    CHECK(vkCreateDevice(pd, &dci, NULL, &dev));
    vkGetDeviceQueue(dev, qfam, 0, &queue);
    if (dmabuf)
        fd_properties = (void *)vkGetDeviceProcAddr(dev, "vkGetMemoryFdPropertiesKHR");
    else
        host_pointer_properties = (void *)vkGetDeviceProcAddr(dev, "vkGetMemoryHostPointerPropertiesEXT");
    if (dmabuf ? !fd_properties : !host_pointer_properties)
        vdie("no entry point for importing the hosted pages");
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

    /* the arrow: rectangles cleared in a pass over the copied frame, which also leaves it ready to present */
    VkAttachmentDescription att = {.format = VK_FORMAT_B8G8R8A8_UNORM, .samples = VK_SAMPLE_COUNT_1_BIT,
        .loadOp = VK_ATTACHMENT_LOAD_OP_LOAD, .storeOp = VK_ATTACHMENT_STORE_OP_STORE, .stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE, .initialLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        .finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR};
    VkAttachmentReference ref = {0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub = {.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS, .colorAttachmentCount = 1, .pColorAttachments = &ref};
    VkSubpassDependency deps[2] = {
        {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0},
        {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
         VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, 0}};
    VkRenderPassCreateInfo rpi = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO, .attachmentCount = 1, .pAttachments = &att,
        .subpassCount = 1, .pSubpasses = &sub, .dependencyCount = 2, .pDependencies = deps};
    CHECK(vkCreateRenderPass(dev, &rpi, NULL, &pass));
    fprintf(stderr, "xnu-vt: vulkan: %s, the hosted pages as %s\n", props.deviceName, dmabuf ? "a dma-buf" : "a host allocation");
}

int vkp_dmabuf(void)
{
    return dmabuf;
}

void vkp_source(unsigned slot, void *base, int fd, size_t size)
{
    if (sources[slot].buffer) {
        CHECK(vkDeviceWaitIdle(dev));
        vkDestroyBuffer(dev, sources[slot].buffer, NULL);
        vkFreeMemory(dev, sources[slot].mem, NULL);
        sources[slot].buffer = VK_NULL_HANDLE;
    }
    if (!base)
        return;
    VkExternalMemoryHandleTypeFlagBits type = dmabuf ? VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT :
        VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT;
    VkExternalMemoryBufferCreateInfo ext = {.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO, .handleTypes = type};
    VkBufferCreateInfo bci = {.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .pNext = &ext, .size = size,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
    CHECK(vkCreateBuffer(dev, &bci, NULL, &sources[slot].buffer));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(dev, sources[slot].buffer, &req);
    if (dmabuf) {
        VkMemoryFdPropertiesKHR props = {.sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
        CHECK(fd_properties(dev, type, fd, &props));
        int own = dup(fd);   /* the driver keeps the file it imports */
        if (own < 0)
            vdie("dup of the hosted pages' dma-buf failed");
        VkImportMemoryFdInfoKHR import = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR, .handleType = type, .fd = own};
        VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &import, .allocationSize = size,
            .memoryTypeIndex = memory_type(req.memoryTypeBits & props.memoryTypeBits, 0)};
        CHECK(vkAllocateMemory(dev, &ai, NULL, &sources[slot].mem));
        CHECK(vkBindBufferMemory(dev, sources[slot].buffer, sources[slot].mem, 0));
        return;
    }
    VkMemoryHostPointerPropertiesEXT host = {.sType = VK_STRUCTURE_TYPE_MEMORY_HOST_POINTER_PROPERTIES_EXT};
    CHECK(host_pointer_properties(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, base, &host));
    VkImportMemoryHostPointerInfoEXT import = {.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_HOST_ALLOCATION_BIT_EXT, .pHostPointer = base};
    VkMemoryAllocateInfo ai = {.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .pNext = &import, .allocationSize = size,
        .memoryTypeIndex = memory_type(req.memoryTypeBits & host.memoryTypeBits, 0)};
    CHECK(vkAllocateMemory(dev, &ai, NULL, &sources[slot].mem));
    CHECK(vkBindBufferMemory(dev, sources[slot].buffer, sources[slot].mem, 0));
}

void vkp_acquire(void)
{
    /* Once: the display and the swapchain are kept while the VT is left. Released and acquired again after another
     * VT had the display (the desktop, a text console), the acquire never returned and held the VT switch with it;
     * kept, Mesa sets the mode again at the first present after master is back. */
    if (swapchain)
        return;
    /* Mesa's display code keeps the file it is given: give it a copy (the same open file, master with xnu-vt's), so
     * xnu-vt's own drops master when the VT is left */
    int display_fd = dup(drm_fd);
    if (display_fd < 0)
        vdie("dup of the DRM file failed");
    CHECK(acquire_drm_display(pd, display_fd, display));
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
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (!ok || (caps.supportedUsageFlags & usage) != usage)
        vdie("the display's surface takes no copies or drawing (usage %#x)", caps.supportedUsageFlags);
    VkSurfaceFormatKHR formats[64];
    uint32_t nf = 64, f = UINT32_MAX;
    r = vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surface, &nf, formats);
    for (uint32_t i = 0; (r == VK_SUCCESS || r == VK_INCOMPLETE) && i < nf && f == UINT32_MAX; i++)
        if (formats[i].format == VK_FORMAT_B8G8R8A8_UNORM)
            f = i;
    if (f == UINT32_MAX)
        vdie("the display's surface has no B8G8R8A8_UNORM format");
    /* three: with two, a frame whose copy and present outlast a refresh waited for the flip of the one before (4 of
     * 13 ms a frame on an M2 Pro, at 65 to 88 frames a second) */
    uint32_t want = caps.minImageCount > 3 ? caps.minImageCount : 3;
    if (caps.maxImageCount && want > caps.maxImageCount)
        want = caps.maxImageCount;
    VkSwapchainCreateInfoKHR ci = {.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, .surface = surface,
        .minImageCount = want, .imageFormat = formats[f].format,
        .imageColorSpace = formats[f].colorSpace, .imageExtent = {out_w, out_h}, .imageArrayLayers = 1,
        .imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, .imageSharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .preTransform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, .compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR,
        .presentMode = VK_PRESENT_MODE_FIFO_KHR, .clipped = VK_TRUE};
    CHECK(vkCreateSwapchainKHR(dev, &ci, NULL, &swapchain));
    nimages = 8;
    r = vkGetSwapchainImagesKHR(dev, swapchain, &nimages, images);
    if (r != VK_SUCCESS)
        vdie("vkGetSwapchainImagesKHR: %d (%u images)", (int)r, nimages);
    for (uint32_t i = 0; i < nimages; i++) {
        VkImageViewCreateInfo vi = {.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, .image = images[i], .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format = formats[f].format, .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VkImageView view;
        CHECK(vkCreateImageView(dev, &vi, NULL, &view));
        VkFramebufferCreateInfo fi = {.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO, .renderPass = pass, .attachmentCount = 1,
            .pAttachments = &view, .width = out_w, .height = out_h, .layers = 1};
        CHECK(vkCreateFramebuffer(dev, &fi, NULL, &framebuffers[i]));
    }
    fprintf(stderr, "xnu-vt: vulkan: display mode %ux%u at %u.%03u Hz, %u images\n", out_w, out_h, modes[best].parameters.refreshRate / 1000,
            modes[best].parameters.refreshRate % 1000, nimages);
}

void vkp_release(void)
{
    CHECK(vkDeviceWaitIdle(dev));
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
    int32_t x1 = v->x + v->out_width, y1 = v->y + v->out_height;
    begin();
    layout(image, copies ? VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    if (v->x || v->y || (uint32_t)x1 != out_w || (uint32_t)y1 != out_h) {
        VkClearColorValue black = {.float32 = {0, 0, 0, 1}};
        vkCmdClearColorImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &all);
    }
    VkBufferImageCopy copy = {.bufferOffset = v->offset, .bufferRowLength = v->row_pixels, .bufferImageHeight = v->height,
        .imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, .imageExtent = {v->width, v->height, 1}};
    if (!v->width) {
    } else if (v->out_width == v->width && v->out_height == v->height) {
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
        VkFilter filter = v->out_width % v->width || v->out_height % v->height ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
        vkCmdBlitImage(cmd, mid, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &b, filter);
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
    /* the arrow's runs of a colour, as rectangles: two clears in one pass, where a blit each took 3 to 4 ms a frame */
    VkClearRect rects[2][4 * 32];
    uint32_t count[2] = {0, 0};
    int32_t x1 = v->x + v->out_width, y1 = v->y + v->out_height;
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
            int c = line[a] != 'X';
            if (line[a] != ' ' && left < right) {
                if (count[c] == sizeof rects[0] / sizeof rects[0][0])
                    vdie("the arrow has more than %u runs of a colour", count[c]);
                rects[c][count[c]++] = (VkClearRect){{{left, top}, {(uint32_t)(right - left), (uint32_t)(bottom - top)}}, 0, 1};
            }
            a = e;
        }
    }
    begin();
    VkRenderPassBeginInfo rb = {.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO, .renderPass = pass, .framebuffer = framebuffers[current],
        .renderArea = {{0, 0}, {out_w, out_h}}};
    vkCmdBeginRenderPass(cmd, &rb, VK_SUBPASS_CONTENTS_INLINE);
    for (int c = 0; c < 2; c++) {
        VkClearAttachment ca = {.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT, .colorAttachment = 0,
            .clearValue.color.float32 = {c, c, c, 1}};
        if (count[c])
            vkCmdClearAttachments(cmd, 1, &ca, count[c], rects[c]);
    }
    vkCmdEndRenderPass(cmd);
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
