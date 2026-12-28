#ifndef DRIVERS_GPU_VIRTIO_GPU_H
#define DRIVERS_GPU_VIRTIO_GPU_H

#include "gui/compositor.h"
#include <stdint.h>

int virtio_gpu_init(uint32_t target_w, uint32_t target_h);
int virtio_gpu_is_active(void);
int virtio_gpu_set_mode(uint32_t width, uint32_t height);
uint32_t *virtio_gpu_backing_fb(void);
void virtio_gpu_get_mode(uint32_t *out_w, uint32_t *out_h);
struct capy_surface_slot;
void virtio_gpu_present_rects(const uint32_t *src, uint32_t src_stride_px,
                              const struct gui_rect *rects, uint32_t count);
int virtio_gpu_surface_status(struct capy_surface_slot *out);
void virtio_gpu_shutdown(void);

#endif /* DRIVERS_GPU_VIRTIO_GPU_H */
