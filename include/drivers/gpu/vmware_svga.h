#ifndef DRIVERS_GPU_VMWARE_SVGA_H
#define DRIVERS_GPU_VMWARE_SVGA_H

#include "gui/compositor.h"
#include <stdint.h>

int vmware_svga_probe(void);
int vmware_svga_is_available(void);
int vmware_svga_is_active(void);
int vmware_svga_set_mode(uint32_t width, uint32_t height);
struct capy_surface_slot;
void vmware_svga_present_rects(const struct gui_rect *rects, uint32_t count);
int vmware_svga_blit_rects_cpu(const uint32_t *src, uint32_t src_stride_px,
                               const struct gui_rect *rects, uint32_t count);
int vmware_svga_surface_status(struct capy_surface_slot *out);
uint32_t *vmware_svga_fb(void);
uint32_t vmware_svga_pitch(void);
void vmware_svga_get_limits(uint32_t *out_max_w, uint32_t *out_max_h);

#endif /* DRIVERS_GPU_VMWARE_SVGA_H */
