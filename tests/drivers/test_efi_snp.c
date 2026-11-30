#include <assert.h>
#include <string.h>

/* Exercise the real EFIABI callbacks with a firmware-owned transmit buffer. */
#include "../../src/drivers/net/efi_snp.c"

void system_runtime_platform_get(struct system_runtime_platform *out) {
  memset(out, 0, sizeof(*out));
  out->boot_services_active = 1;
}

uint64_t g_efi_system_table;
void klog(int level, const char *msg) { (void)level; (void)msg; }
void klog_hex(int level, const char *msg, uint64_t value) {
  (void)level; (void)msg; (void)value;
}

static unsigned filter_calls;
static int filter_error;
static EFI_STATUS_K EFIAPI set_filters(EFI_SIMPLE_NETWORK_PROTOCOL_K *nic,
    uint32_t enable, uint32_t disable, uint8_t reset, uint64_t count,
    EFI_MAC_ADDRESS_K *addresses) {
  ++filter_calls;
  assert(enable == (EFI_SNP_RECEIVE_UNICAST | EFI_SNP_RECEIVE_BROADCAST));
  assert(!disable && !reset && !count && !addresses);
  if (filter_error) return EFI_ERROR_BIT_K | 2u;
  nic->Mode->ReceiveFilterSetting |= enable;
  return 0;
}

static EFI_STATUS_K EFIAPI start(EFI_SIMPLE_NETWORK_PROTOCOL_K *nic) {
  (void)nic; return 0;
}

static EFI_STATUS_K EFIAPI initialize(EFI_SIMPLE_NETWORK_PROTOCOL_K *nic,
    uint64_t rx, uint64_t tx) {
  (void)nic; (void)rx; (void)tx; return 0;
}

static EFI_STATUS_K EFIAPI receive(EFI_SIMPLE_NETWORK_PROTOCOL_K *nic,
    uint64_t *header, uint64_t *size, void *buf, EFI_MAC_ADDRESS_K *src,
    EFI_MAC_ADDRESS_K *dst, uint16_t *protocol) {
  (void)nic; (void)header; (void)size; (void)buf;
  (void)src; (void)dst; (void)protocol; return EFI_NOT_READY_K;
}

static void *queued;
static void *completion;
static unsigned submissions;

static EFI_STATUS_K EFIAPI transmit(EFI_SIMPLE_NETWORK_PROTOCOL_K *nic,
    uint64_t header, uint64_t length, void *frame, EFI_MAC_ADDRESS_K *src,
    EFI_MAC_ADDRESS_K *dst, uint16_t *protocol) {
  (void)nic; (void)header; (void)src; (void)dst; (void)protocol;
  assert(length == 60);
  assert(((uint8_t *)frame)[59] == 0);
  queued = frame;
  ++submissions;
  return 0;
}

static EFI_STATUS_K EFIAPI get_status(EFI_SIMPLE_NETWORK_PROTOCOL_K *nic,
    uint32_t *interrupt, void **recycled) {
  (void)nic; (void)interrupt;
  *recycled = completion;
  completion = NULL;
  return 0;
}

int main(void) {
  EFI_SIMPLE_NETWORK_MODE_K mode = { .State = EFI_SNP_STATE_INITIALIZED,
                                     .ReceiveFilterMask = 0x1fu };
  EFI_SIMPLE_NETWORK_PROTOCOL_K snp = {
    .Start = start, .Initialize = initialize, .Receive = receive,
    .ReceiveFilters = set_filters, .Mode = &mode, .Transmit = transmit, .GetStatus = get_status,
  };
  uint8_t first[14] = {1}, second[14] = {2};
  g_snp = &snp;
  filter_error = 1;
  assert(efi_snp_init(NULL, NULL) != 0 && !efi_snp_ready());
  filter_error = 0;
  assert(efi_snp_init(NULL, NULL) == 0 && efi_snp_ready());
  assert(filter_calls == 2);
  assert(efi_snp_init(NULL, NULL) == 0 && filter_calls == 2);
  assert(efi_snp_send_frame(first, sizeof(first)) == 0);
  assert(efi_snp_send_frame(second, sizeof(second)) < 0);
  completion = &snp;
  assert(efi_snp_send_frame(second, sizeof(second)) < 0);
  assert(submissions == 1 && memcmp(queued, first, sizeof(first)) == 0);
  completion = queued;
  assert(efi_snp_send_frame(second, sizeof(second)) == 0);
  assert(submissions == 2 && memcmp(queued, second, sizeof(second)) == 0);
  return 0;
}
