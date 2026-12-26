/* SPDX-License-Identifier: GPL-2.0-only */
/* xnu-vt's output through the GPU (xnu-vt-vk.c). Every failure ends the program with what failed. */
#ifndef XNU_VT_VK_H
#define XNU_VT_VK_H
#include <stddef.h>
#include <stdint.h>

#define VKP_SOURCES 8

/* `width` x `height` BGRA pixels at `offset` of source `source`, rows `row_pixels` apart, shown `scale` times as large at
 * (x, y). arrow: rows of 'X' outline, '.' body and ' ', ended by NULL, in dots of `cell` output pixels. */
struct vkp_view {
    unsigned source;
    uint64_t offset;
    uint32_t row_pixels, width, height, scale;
    int32_t x, y;
    const char *const *arrow;
    int32_t arrow_x, arrow_y;
    uint32_t cell;
};

void vkp_init(int drm_fd, uint32_t connector, uint32_t width, uint32_t height, uint32_t mhz);
/* `base` page aligned, whole pages; `fd` a dma-buf of those pages (or < 0); NULL and < 0 drops the slot */
void vkp_source(unsigned slot, void *base, int fd, size_t size);
void vkp_acquire(void);
void vkp_release(void);
/* begin waits for a free image (vertical sync); copy returns when the GPU has copied, and may be repeated; end queues. */
void vkp_frame_begin(void);
void vkp_frame_copy(const struct vkp_view *v);
void vkp_frame_end(const struct vkp_view *v);

#endif
