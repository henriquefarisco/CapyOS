/* CAPYOS USB XHCI Controller Driver
 * Implements eXtensible Host Controller Interface for USB 3.0/2.0/1.1
 */
#ifndef XHCI_H
#define XHCI_H

#include <stdint.h>

struct usb_setup_packet;
struct usb_endpoint_info;
struct xhci_iso_queue;

/* PCI class/subclass for USB XHCI controller */
#define PCI_CLASS_SERIAL_BUS 0x0C
#define PCI_SUBCLASS_USB 0x03
#define PCI_PROGIF_XHCI 0x30

/* XHCI Capability Registers (offset from MMIO base) */
#define XHCI_CAPLENGTH 0x00  /* 1 byte */
#define XHCI_HCIVERSION 0x02 /* 2 bytes */
#define XHCI_HCSPARAMS1 0x04 /* 4 bytes - Structural Params 1 */
#define XHCI_HCSPARAMS2 0x08 /* 4 bytes - Structural Params 2 */
#define XHCI_HCSPARAMS3 0x0C /* 4 bytes - Structural Params 3 */
#define XHCI_HCCPARAMS1 0x10 /* 4 bytes - Capability Params 1 */
#define XHCI_DBOFF 0x14      /* 4 bytes - Doorbell Offset */
#define XHCI_RTSOFF 0x18     /* 4 bytes - Runtime Regs Offset */
#define XHCI_HCCPARAMS2 0x1C /* 4 bytes - Capability Params 2 */

/* XHCI Operational Registers (offset from MMIO base + CAPLENGTH) */
#define XHCI_USBCMD 0x00   /* USB Command */
#define XHCI_USBSTS 0x04   /* USB Status */
#define XHCI_PAGESIZE 0x08 /* Page Size */
#define XHCI_DNCTRL 0x14   /* Device Notification Control */
#define XHCI_CRCR 0x18     /* Command Ring Control */
#define XHCI_DCBAAP 0x30   /* Device Context Base Addr Array Ptr */
#define XHCI_CONFIG 0x38   /* Configure */

/* USBCMD bits */
#define XHCI_CMD_RS (1 << 0)    /* Run/Stop */
#define XHCI_CMD_HCRST (1 << 1) /* Host Controller Reset */
#define XHCI_CMD_INTE (1 << 2)  /* Interrupter Enable */
#define XHCI_CMD_HSEE (1 << 3)  /* Host System Error Enable */

/* USBSTS bits */
#define XHCI_STS_HCH (1 << 0)  /* HC Halted */
#define XHCI_STS_HSE (1 << 2)  /* Host System Error */
#define XHCI_STS_EINT (1 << 3) /* Event Interrupt */
#define XHCI_STS_PCD (1 << 4)  /* Port Change Detect */
#define XHCI_STS_CNR (1 << 11) /* Controller Not Ready */

/* Port Status and Control Register bits */
#define XHCI_PORTSC_CCS (1 << 0)        /* Current Connect Status */
#define XHCI_PORTSC_PED (1 << 1)        /* Port Enabled/Disabled */
#define XHCI_PORTSC_PR (1 << 4)         /* Port Reset */
#define XHCI_PORTSC_PLS_MASK (0xF << 5) /* Port Link State */
#define XHCI_PORTSC_PP (1 << 9)         /* Port Power */
#define XHCI_PORTSC_SPEED_SHIFT 10
#define XHCI_PORTSC_SPEED_MASK (0xF << XHCI_PORTSC_SPEED_SHIFT)
#define XHCI_PORTSC_CSC (1 << 17)       /* Connect Status Change */
#define XHCI_PORTSC_PEC (1 << 18)       /* Port Enabled/Disabled Change */
#define XHCI_PORTSC_WRC (1 << 19)       /* Warm Port Reset Change */
#define XHCI_PORTSC_OCC (1 << 20)       /* Over-current Change */
#define XHCI_PORTSC_PRC (1 << 21)       /* Port Reset Change */
#define XHCI_PORTSC_PLC (1 << 22)       /* Port Link State Change */
#define XHCI_PORTSC_CEC (1 << 23)       /* Port Config Error Change */
#define XHCI_PORTSC_CHANGE_BITS                                                \
  (XHCI_PORTSC_CSC | XHCI_PORTSC_PEC | XHCI_PORTSC_WRC | XHCI_PORTSC_OCC |     \
   XHCI_PORTSC_PRC | XHCI_PORTSC_PLC | XHCI_PORTSC_CEC)

/* TRB Types */
#define TRB_TYPE_NORMAL 1
#define TRB_TYPE_SETUP 2
#define TRB_TYPE_DATA 3
#define TRB_TYPE_STATUS 4
#define TRB_TYPE_LINK 6
#define TRB_TYPE_NOOP 8
#define TRB_TYPE_ENABLE_SLOT 9
#define TRB_TYPE_DISABLE_SLOT 10
#define TRB_TYPE_ADDRESS_DEV 11
#define TRB_TYPE_CONFIG_EP 12
#define TRB_TYPE_EVALUATE_CONTEXT 13
#define TRB_TYPE_TRANSFER 32
#define TRB_TYPE_CMD_COMPLETE 33
#define TRB_TYPE_PORT_STATUS 34

/* Ring sizes. Each ring is allocated as a single segment of TRBs.
 * cmd_ring has a Link TRB at the last index that toggles cycle.
 * evt_ring has no Link TRB (event ring uses ERST). */
#define XHCI_CMD_RING_TRBS 256
#define XHCI_EVT_RING_TRBS 256
#define XHCI_MAX_DEVICE_SLOTS 256

#define XHCI_IR0_ERSTSZ 0x28
#define XHCI_IR0_ERSTBA 0x30
#define XHCI_IR0_ERDP 0x38
#define XHCI_ERDP_EHB (1ull << 3)

#define XHCI_TRB_CC_SUCCESS 1

/* Transfer Request Block (TRB) - 16 bytes */
struct xhci_trb {
  uint64_t param;
  uint32_t status;
  uint32_t control;
} __attribute__((packed));

struct xhci_erst_entry {
  uint64_t ring_segment_base;
  uint32_t ring_segment_size;
  uint32_t reserved;
} __attribute__((packed));

/* Latched event-ring completion. Populated by `xhci_event_pump` when it
 * routes a Transfer Event or Command Completion Event to its owner.
 * The owner consumes by clearing `valid`. */
struct xhci_pending_event {
  uint8_t valid;      /* 1 when populated; cleared by consumer.       */
  uint8_t slot;       /* Slot ID from the event TRB (CMD_COMPLETE).   */
  uint32_t cc;        /* Completion code (CC) from TRB.status[31:24]. */
  uint32_t residual;  /* TRB.status[23:0] for transfer events.        */
  uint64_t command_pointer;
};

/* XHCI Controller State */
struct xhci_controller {
  /* PCI location */
  uint8_t bus;
  uint8_t dev;
  uint8_t func;

  /* MMIO base addresses */
  volatile uint8_t *mmio_base;
  volatile uint8_t *op_base; /* Operational registers */
  volatile uint8_t *rt_base; /* Runtime registers */
  volatile uint8_t *db_base; /* Doorbell registers */

  /* Controller parameters */
  uint8_t max_slots;  /* Max device slots */
  uint8_t max_ports;  /* Max root hub ports */
  uint16_t max_intrs; /* Max interrupters */
  uint32_t page_size; /* Controller page size */

  /* Memory structures */
  uint64_t *dcbaa;           /* Device Context Base Addr Array */
  struct xhci_trb *cmd_ring; /* Command Ring */
  struct xhci_trb *evt_ring; /* Event Ring */
  struct xhci_erst_entry *erst;
  uint32_t cmd_ring_idx;     /* Current command ring index */
  uint32_t evt_ring_idx;     /* Current event ring index */
  int cmd_ring_cycle;        /* Command ring cycle bit */
  int evt_ring_cycle;
  uint32_t context_size;
  void *device_contexts[XHCI_MAX_DEVICE_SLOTS];
  struct xhci_trb *ep0_rings[XHCI_MAX_DEVICE_SLOTS];
  uint8_t *ep0_buffers[XHCI_MAX_DEVICE_SLOTS];
  uint32_t ep0_busy[XHCI_MAX_DEVICE_SLOTS];
  uint8_t ep0_failed[XHCI_MAX_DEVICE_SLOTS];
  uint32_t ep0_ring_idx[XHCI_MAX_DEVICE_SLOTS];
  int ep0_ring_cycle[XHCI_MAX_DEVICE_SLOTS];
  struct xhci_trb *intr_rings[XHCI_MAX_DEVICE_SLOTS];
  uint8_t *intr_buffers[XHCI_MAX_DEVICE_SLOTS];
  uint16_t intr_buffer_len[XHCI_MAX_DEVICE_SLOTS];
  uint8_t intr_ep_addr[XHCI_MAX_DEVICE_SLOTS];
  uint8_t intr_ep_dci[XHCI_MAX_DEVICE_SLOTS];
  uint32_t intr_ring_idx[XHCI_MAX_DEVICE_SLOTS];
  int intr_ring_cycle[XHCI_MAX_DEVICE_SLOTS];

  /* Event dispatcher state (Etapa 3 — Slice 3D hardening).
   * The event ring is drained by `xhci_event_pump`, which routes each
   * Transfer Event to the endpoint owner via `ep0_pending[]` or
   * `intr_pending[]`, and each Command Completion to `cmd_pending`.
   * Strays (events with no live owner) are advanced past and counted
   * in `event_stray_count` for forensic visibility. */
  struct xhci_pending_event cmd_pending;
  struct xhci_pending_event ep0_pending[XHCI_MAX_DEVICE_SLOTS];
  struct xhci_pending_event intr_pending[XHCI_MAX_DEVICE_SLOTS];
  uint32_t event_stray_count;
  uint32_t event_lock;
  struct xhci_iso_queue *iso_queue;
  uint8_t iso_slot, iso_dci;

  /* State */
  int initialized;
  int running;
};

/* USB Device Slot */
struct usb_device {
  uint8_t slot_id;
  uint8_t port;
  uint8_t address;
  uint16_t vendor_id;
  uint16_t product_id;
  uint8_t class_code;
  uint8_t subclass;
  uint8_t protocol;
  int is_keyboard;
};

/* Function prototypes */
struct pci_device;
int xhci_attach(struct xhci_controller *xhci, const struct pci_device *device);
int xhci_find(struct xhci_controller *xhci);
int xhci_init(struct xhci_controller *xhci);
int xhci_reset(struct xhci_controller *xhci);
int xhci_start(struct xhci_controller *xhci);
int xhci_stop(struct xhci_controller *xhci);

/* Port operations */
int xhci_port_reset(struct xhci_controller *xhci, int port);
int xhci_port_get_status(struct xhci_controller *xhci, int port);
/* Clear Connect Status Change (CSC) for a port. xHCI 1.2 §5.4.8
 * marks PORTSC change bits as RW1C; this helper preserves the other
 * change bits and the RWS bits while ack'ing CSC, so that subsequent
 * polls do not re-fire on the same event. Returns 0 on success. */
int xhci_port_ack_csc(struct xhci_controller *xhci, int port);

/* Device operations */
int xhci_enable_slot(struct xhci_controller *xhci, uint8_t *slot_id);
int xhci_address_device(struct xhci_controller *xhci, uint8_t slot_id,
                        int port);
/* Tear down a slot after device disconnection or port-cycle. Issues
 * Disable Slot, frees EP0/interrupt rings and buffers, clears DCBAA
 * entry and pending event latches. See §14.3 follow-up. */
int xhci_release_slot(struct xhci_controller *xhci, uint8_t slot_id);
int xhci_control_transfer(struct xhci_controller *xhci, uint8_t slot_id,
                          const struct usb_setup_packet *setup, void *buf,
                          uint16_t len, int dir_in);
/* Task context, serialized with other controller commands by the USB owner.
 * descriptor_size is USB bMaxPacketSize0 (exponent 9 for SuperSpeed). */
int xhci_update_ep0_packet_size(struct xhci_controller *xhci, uint8_t slot_id,
                                uint8_t descriptor_size);
int xhci_configure_interrupt_endpoint(struct xhci_controller *xhci,
                                      uint8_t slot_id,
                                      const struct usb_endpoint_info *ep,
                                      uint16_t report_len);
int xhci_poll_interrupt(struct xhci_controller *xhci, uint8_t slot_id,
                        uint8_t ep_addr, void *out, uint16_t out_len);

/* Drain currently-valid event TRBs from the consumer position until the
 * cycle bit stops matching (no more events) or a reserved type-0 TRB is
 * observed (uninitialised memory). Routes each event to its owning
 * pending slot. Safe to call repeatedly; idempotent on an empty ring.
 * Exposed for direct unit testing of the dispatcher contract. */
void xhci_event_pump(struct xhci_controller *xhci);
/* Nonblocking shared DMA/event gate; IRQ callers skip a busy controller.
 * A caller holding the gate may drain and update its isoch queue atomically. */
int xhci_event_try_lock(struct xhci_controller *xhci);
void xhci_event_unlock(struct xhci_controller *xhci);
void xhci_event_pump_locked(struct xhci_controller *xhci);
uint8_t xhci_endpoint_dci(uint8_t ep_addr);
uint8_t xhci_port_speed_from_status(uint32_t portsc);
uint16_t xhci_ep0_max_packet_size_for_speed(uint8_t port_speed);
int xhci_build_address_device_input_context(void *input_ctx,
                                            uint32_t context_size, int port,
                                            uint8_t port_speed,
                                            struct xhci_trb *ep0_ring);
int xhci_build_configure_endpoint_input_context(
    void *input_ctx, uint32_t context_size, uint8_t ep_addr,
    uint16_t max_packet_size, uint8_t interval, struct xhci_trb *transfer_ring);
int xhci_build_normal_trb(struct xhci_trb *trb, void *buf, uint16_t len);

/* Keyboard interface */
int xhci_find_keyboard(struct xhci_controller *xhci, struct usb_device *kbd);
int xhci_keyboard_poll(struct xhci_controller *xhci, struct usb_device *kbd,
                       uint8_t *key);

#endif /* XHCI_H */
