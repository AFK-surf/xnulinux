/* SPDX-License-Identifier: GPL-2.0-only */
/* xnu-vt's output through the GPU (xnu-vt-vk.c). Every failure ends the program with what failed. */
#ifndef XNU_VT_VK_H
#define XNU_VT_VK_H
#include <stddef.h>
#include <stdint.h>

#define VKP_SOURCES 8

/* `width` x `height` BGRA pixels at `offset` of source `source`, rows `row_pixels` apart, shown `out_width` x `out_height`
 * large at (x, y). arrow: rows of 'X' outline, '.' body and ' ', ended by NULL, in dots of `cell` output pixels. */
struct vkp_view {
    unsigned source;
    uint64_t offset;
    uint32_t row_pixels, width, height;
    int32_t x, y;
    uint32_t out_width, out_height;
    const char *const *arrow;
    int32_t arrow_x, arrow_y;
    uint32_t cell;
};

void vkp_init(int drm_fd, uint32_t connector, uint32_t width, uint32_t height, uint32_t mhz);
/* Whether the device takes the hosted pages as a dma-buf (no VK_EXT_external_memory_host: Honeykrisp) */
int vkp_dmabuf(void);
/* `base` page aligned, whole pages, and the same pages as a dma-buf (`fd`, kept by the caller) where vkp_dmabuf();
 * NULL drops the slot */
void vkp_source(unsigned slot, void *base, int fd, size_t size);
/* acquire: on the VT, with master (the display and its swapchain the first time, kept after); release: off it, the GPU
 * idle, before master is dropped */
void vkp_acquire(void);
void vkp_release(void);
/* begin waits for a free image (vertical sync); copy returns when the GPU has copied, and may be repeated; end queues. */
void vkp_frame_begin(void);
void vkp_frame_copy(const struct vkp_view *v);
void vkp_frame_end(const struct vkp_view *v);

#endif
