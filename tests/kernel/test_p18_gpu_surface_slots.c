/* P18c-3b host test (ASan/UBSan+LSan): exercises real virtio_gpu.c and
 * vmware_svga.c surface-slot lifecycle, damage clamping/union, stride bounds,
 * resize-while-DISPLAYING refusal, clean resize reset, and CPU blit fallback,
 * plus SYS_AUDIO_STREAM (69) versioned syscall contract via audio_stream_syscall.c. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drivers/gpu/virtio_gpu.h"
#include "drivers/gpu/vmware_svga.h"
#include "kernel/container.h"
#include "kernel/media_stream_abi.h"
#include "kernel/process.h"
#include "kernel/syscall.h"
#include "kernel/syscall_native_abi.h"
#include "memory/pmm.h"
#include "memory/vmm.h"

/* Minimal freestanding stubs for virtio_gpu.c / vmware_svga.c */
uint32_t pci_config_read32(uint8_t b, uint8_t d, uint8_t f, uint8_t o) {
  (void)b; (void)d; (void)f; (void)o; return 0xFFFFFFFFu;
}
uint16_t pci_config_read16(uint8_t b, uint8_t d, uint8_t f, uint8_t o) {
  (void)b; (void)d; (void)f; (void)o; return 0u;
}
uint8_t pci_config_read8(uint8_t b, uint8_t d, uint8_t f, uint8_t o) {
  (void)b; (void)d; (void)f; (void)o; return 0u;
}
void pci_config_write16(uint8_t b, uint8_t d, uint8_t f, uint8_t o, uint16_t v) {
  (void)b; (void)d; (void)f; (void)o; (void)v;
}
uint64_t pci_read_bar64(uint8_t b, uint8_t d, uint8_t f, int idx) {
  (void)b; (void)d; (void)f; (void)idx; return 0u;
}
uint64_t x64_timebase_now_us(void) {
  static uint64_t t = 0u;
  t += 100000u; /* triggers timeout cleanly if controlq ever polled */
  return t;
}
void klog(int lvl, const char *msg) { (void)lvl; (void)msg; }
void kmemzero(void *dst, size_t len) { memset(dst, 0, len); }
void *kmemcpy(void *dst, const void *src, size_t len) { return memcpy(dst, src, len); }
int pmm_tier_has_headroom(uint32_t tier, uint64_t pages) { (void)tier; (void)pages; return 1; }
uint64_t pmm_alloc_pages(size_t count) { (void)count; return 0u; }
void pmm_free_pages(uint64_t phys, size_t count) { (void)phys; (void)count; }
void *vmm_map_device(uint64_t phys, size_t bytes) { (void)phys; (void)bytes; return NULL; }

/* Test hooks inside virtio_gpu.c and vmware_svga.c (#ifdef UNIT_TEST) */
extern int virtio_gpu_surface_status(struct capy_surface_slot *out);
extern void virtio_gpu_test_bind(uint32_t *backing, uint32_t w, uint32_t h);
extern void virtio_gpu_test_set_state(uint32_t st);
extern int vmware_svga_surface_status(struct capy_surface_slot *out);
extern int vmware_svga_blit_rects_cpu(const uint32_t *src, uint32_t src_stride_px,
                                      const struct gui_rect *rects, uint32_t count);
extern void vmware_svga_test_bind(uint8_t *fb_map, size_t fb_bytes,
                                  uint32_t w, uint32_t h, uint32_t pitch);
extern void vmware_svga_test_set_state(uint32_t st);

/* Minimal process/container/syscall stubs for audio_stream_syscall.c */
static struct process g_proc;
static uint32_t g_tier = 2u;
struct process *process_current(void) { return &g_proc; }
enum capy_qos_tier container_get_tier(uint32_t cid) {
  (void)cid;
  return (enum capy_qos_tier)g_tier;
}
void syscall_register(uint32_t num, syscall_handler_fn h) { (void)num; (void)h; }

int main(void) {
  int f = 0;
  struct capy_surface_slot st;
  enum { W = 64, H = 32 };
  uint32_t *vbacking = (uint32_t *)calloc(W * H, sizeof(uint32_t));
  uint32_t *src = (uint32_t *)calloc(W * H, sizeof(uint32_t));
  uint32_t *svga_fb = (uint32_t *)calloc((W + 16) * H, sizeof(uint32_t));
  if (!vbacking || !src || !svga_fb) return 1;

  for (uint32_t i = 0u; i < W * H; ++i) src[i] = 0xFF000000u | (i * 31u);

  /* 1. VirtIO-GPU surface slot: damage clamp, safe CPU copy, timeout release,
   *    refuse overwrite/resize while DISPLAYING, bad stride guard. */
  virtio_gpu_test_bind(vbacking, W, H);
  {
    struct gui_rect r[2] = {{-4, 2, 12, 8}, {50, 28, 30, 10}};
    virtio_gpu_present_rects(src, W, r, 2u);
    if (virtio_gpu_surface_status(&st) != 0 || st.state != CAPY_SURF_FREE ||
        st.frames_presented != 1u || st.damage_x != 0u || st.damage_y != 2u ||
        st.damage_w != W || st.damage_h != 30u) f++;
    if (vbacking[2 * W + 0] != src[2 * W + 0]) f++;
    if (vbacking[31 * W + 63] != src[31 * W + 63]) f++;
    /* Bad stride must fail closed without touching backing or wedging slot. */
    vbacking[0] = 0xDEADBEEFu;
    struct gui_rect full = {0, 0, W, H};
    virtio_gpu_present_rects(src, 4u, &full, 1u);
    if (vbacking[0] != 0xDEADBEEFu) f++;
    if (virtio_gpu_surface_status(&st) != 0 || st.state != CAPY_SURF_FREE) f++;
    /* Refuse set_mode & present while DISPLAYING. */
    virtio_gpu_test_set_state(CAPY_SURF_DISPLAYING);
    if (virtio_gpu_set_mode(800u, 600u) == 0) f++;
    vbacking[1] = 0xCAFEBABEu;
    virtio_gpu_present_rects(src, W, &full, 1u);
    if (vbacking[1] != 0xCAFEBABEu) f++;
    virtio_gpu_shutdown();
  }

  /* 2. VMware SVGA surface slot: padded pitch CPU blit fallback, damage union,
   *    refuse resize/present while DISPLAYING, bad stride rejection. */
  {
    uint32_t pitch = (W + 16u) * 4u;
    vmware_svga_test_bind((uint8_t *)svga_fb, (size_t)pitch * H, W, H, pitch);
    struct gui_rect r[2] = {{4, 4, 10, 6}, {20, 10, 8, 12}};
    if (vmware_svga_blit_rects_cpu(src, W, r, 2u) != 0) f++;
    if (vmware_svga_surface_status(&st) != 0 || st.state != CAPY_SURF_FREE ||
        st.frames_presented != 1u || st.damage_x != 4u || st.damage_y != 4u ||
        st.damage_w != 24u || st.damage_h != 18u) f++;
    if (svga_fb[4 * (W + 16) + 4] != src[4 * W + 4]) f++;
    if (svga_fb[21 * (W + 16) + 27] != src[21 * W + 27]) f++;
    if (vmware_svga_blit_rects_cpu(src, 8u, r, 1u) != -1) f++;
    vmware_svga_test_set_state(CAPY_SURF_DISPLAYING);
    if (vmware_svga_set_mode(800u, 600u) == 0) f++;
    if (vmware_svga_blit_rects_cpu(src, W, r, 1u) != -1) f++;
    vmware_svga_test_set_state(CAPY_SURF_FREE);
    vmware_svga_present_rects(r, 2u);
    if (vmware_svga_surface_status(&st) != 0 || st.state != CAPY_SURF_FREE ||
        st.frames_presented != 2u) f++;
  }

  /* 3. SYS_AUDIO_STREAM (69): versioned ABI validation + > 2 MiB continuous write. */
  {
    struct capy_audio_stream_req req;
    struct capy_audio_stream_status ast;
    struct syscall_frame sf;
    int16_t chunk[2048u * 2u];
    int16_t drain[2048u * 2u];
    int64_t sid;
    uint64_t total_frames = 48000ULL * 15ULL; /* 15 s = ~2.88 MiB > 2 MiB cap */
    uint64_t done = 0u;
    memset(&g_proc, 0, sizeof(g_proc));
    memset(&sf, 0, sizeof(sf));
    g_proc.pid = 77u;
    g_proc.container_id = 7u;
    g_tier = 2u;
    capy_astream_init();
    for (uint32_t i = 0u; i < 2048u; ++i) {
      chunk[i * 2u] = 1234;
      chunk[i * 2u + 1u] = -1234;
    }
    memset(&req, 0, sizeof(req));
    req.abi_version = CAPY_AUDIO_STREAM_ABI_VERSION;
    req.struct_size = (uint32_t)sizeof(req) - 4u;
    req.op = CAPY_AUDIO_STREAM_OP_OPEN;
    sf.rdi = (uint64_t)(uintptr_t)&req;
    if (sys_audio_stream(&sf) != CAPY_ERR_BADSIZE) f++;
    req.struct_size = (uint32_t)sizeof(req);
    req.abi_version = 99u;
    if (sys_audio_stream(&sf) != CAPY_ERR_NOSYS) f++;
    req.abi_version = CAPY_AUDIO_STREAM_ABI_VERSION;
    req.flags = 0x10u;
    if (sys_audio_stream(&sf) != CAPY_ERR_FLAGS) f++;
    req.flags = 0u;
    req.sample_rate = 48000u;
    req.channels = 2u;
    sid = sys_audio_stream(&sf);
    if (sid < 0) { f++; goto out; }
    while (done < total_frames) {
      uint32_t n = (uint32_t)((total_frames - done) > 2048u ? 2048u : (total_frames - done));
      req.op = CAPY_AUDIO_STREAM_OP_WRITE;
      req.stream_id = (int32_t)sid;
      req.channels = 2u;
      req.frames = n;
      req.pcm_ptr = (uint64_t)(uintptr_t)chunk;
      if (sys_audio_stream(&sf) != (int64_t)n) { f++; break; }
      if (capy_astream_read_mix((int)sid, drain, n) != (int)n || drain[0] != 1234) { f++; break; }
      done += n;
    }
    req.op = CAPY_AUDIO_STREAM_OP_STATUS;
    req.status_ptr = (uint64_t)(uintptr_t)&ast;
    if (sys_audio_stream(&sf) != 0 || ast.frames_written != total_frames) f++;
    /* Cross-PID OP_STATUS must return CAPY_ERR_ACCESS and never overwrite out. */
    memset(&ast, 0x5A, sizeof(ast));
    g_proc.pid = 88u;
    if (sys_audio_stream(&sf) != CAPY_ERR_ACCESS) f++;
    for (size_t i = 0u; i < sizeof(ast); ++i) {
      if (((const uint8_t *)&ast)[i] != 0x5Au) { f++; break; }
    }
    g_proc.pid = 77u;
    req.op = CAPY_AUDIO_STREAM_OP_CLOSE;
    if (sys_audio_stream(&sf) != 0) f++;
    /* Closed stream OP_STATUS must also return CAPY_ERR_ACCESS. */
    req.op = CAPY_AUDIO_STREAM_OP_STATUS;
    if (sys_audio_stream(&sf) != CAPY_ERR_ACCESS) f++;
  }

  /* 4. Wave 13: 440 Hz stereo S16_LE sine waveform round-trip through
   *    sys_audio_stream(OPEN->WRITE->STATUS->CLOSE) + mix_all_additive. */
  {
    enum { WF_FRAMES = 4800, WF_CHUNK = 1024 };
    static const double PI = 3.14159265358979323846;
    int16_t ref[WF_FRAMES * 2];
    int16_t mixed[WF_FRAMES * 2];
    struct capy_audio_stream_req req;
    struct capy_audio_stream_status ast;
    struct syscall_frame sf;
    int64_t sid;
    int max_diff = 0;
    uint32_t zc = 0u;
    double est_hz = 0.0;

    for (int i = 0; i < WF_FRAMES; ++i) {
      double ph = (2.0 * PI * 440.0 * (double)i) / 48000.0;
      double t;
      double x;
      int s;
      /* Wrap phase into [-pi, pi] without -lm. */
      while (ph > PI) ph -= 2.0 * PI;
      x = ph;
      if (x > PI * 0.5) x = PI - x;
      else if (x < -PI * 0.5) x = -PI - x;
      t = x * x;
      s = (int)(16000.0 * x *
                (1.0 - t / 6.0 + (t * t) / 120.0 - (t * t * t) / 5040.0));
      ref[i * 2] = (int16_t)s;
      ref[i * 2 + 1] = (int16_t)(-s);
    }
    memset(mixed, 0, sizeof(mixed));
    memset(&g_proc, 0, sizeof(g_proc));
    memset(&sf, 0, sizeof(sf));
    memset(&req, 0, sizeof(req));
    g_proc.pid = 111u;
    g_proc.container_id = 11u;
    g_tier = 2u;
    capy_astream_init();
    req.abi_version = CAPY_AUDIO_STREAM_ABI_VERSION;
    req.struct_size = (uint32_t)sizeof(req);
    req.op = CAPY_AUDIO_STREAM_OP_OPEN;
    req.sample_rate = 48000u;
    req.channels = 2u;
    sf.rdi = (uint64_t)(uintptr_t)&req;
    sid = sys_audio_stream(&sf);
    if (sid < 0) { f++; goto out; }
    for (int off = 0; off < WF_FRAMES; off += WF_CHUNK) {
      uint32_t n = (uint32_t)((WF_FRAMES - off) > WF_CHUNK ? WF_CHUNK : (WF_FRAMES - off));
      req.op = CAPY_AUDIO_STREAM_OP_WRITE;
      req.stream_id = (int32_t)sid;
      req.channels = 2u;
      req.frames = n;
      req.pcm_ptr = (uint64_t)(uintptr_t)&ref[off * 2];
      if (sys_audio_stream(&sf) != (int64_t)n) { f++; break; }
    }
    req.op = CAPY_AUDIO_STREAM_OP_STATUS;
    req.status_ptr = (uint64_t)(uintptr_t)&ast;
    if (sys_audio_stream(&sf) != 0 || ast.frames_written != WF_FRAMES ||
        ast.buffered_frames != WF_FRAMES || ast.underruns != 0u ||
        ast.overruns != 0u) f++;
    /* Cross-PID query must fail with CAPY_ERR_ACCESS and leave sentinel intact. */
    memset(&ast, 0xCC, sizeof(ast));
    g_proc.pid = 222u;
    if (sys_audio_stream(&sf) != CAPY_ERR_ACCESS) f++;
    for (size_t i = 0u; i < sizeof(ast); ++i) {
      if (((const uint8_t *)&ast)[i] != 0xCCu) { f++; break; }
    }
    g_proc.pid = 111u;
    if (capy_astream_mix_all_additive(mixed, WF_FRAMES) != 1) f++;
    for (int i = 0; i < WF_FRAMES * 2; ++i) {
      int d = (int)mixed[i] - (int)ref[i];
      if (d < 0) d = -d;
      if (d > max_diff) max_diff = d;
    }
    int first_zc = -1, last_zc = -1;
    for (int i = 1; i < WF_FRAMES; ++i) {
      if (mixed[(i - 1) * 2] < 0 && mixed[i * 2] >= 0) {
        if (first_zc < 0) first_zc = i;
        last_zc = i;
        zc++;
      }
    }
    est_hz = (zc > 1u && last_zc > first_zc)
                 ? (((double)(zc - 1u) * 48000.0) / (double)(last_zc - first_zc))
                 : 0.0;
    if (max_diff != 0 || est_hz < 438.0 || est_hz > 442.0) f++;
    if (sys_audio_stream(&sf) != 0 || ast.frames_read != WF_FRAMES ||
        ast.buffered_frames != 0u || ast.underruns != 0u || ast.overruns != 0u) f++;
    req.op = CAPY_AUDIO_STREAM_OP_CLOSE;
    if (sys_audio_stream(&sf) != 0 || capy_astream_active_count() != 0u) f++;
    printf("[audio_waveform_440hz] frames=%d max_diff=%d zc=%u est_hz=%.1f\n",
           WF_FRAMES, max_diff, zc, est_hz);
  }

out:
  free(vbacking);
  free(src);
  free(svga_fb);
  printf("[test_p18_gpu_surface_slots] failures=%d\n", f);
  return f ? 1 : 0;
}
