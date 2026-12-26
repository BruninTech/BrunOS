#ifndef BRUNOS_DRIVERS_USB_XHCI_H
#define BRUNOS_DRIVERS_USB_XHCI_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define XHCI_MAX_CONTROLLERS 2
#define XHCI_MAX_SLOTS       32
#define XHCI_MAX_DCIS        32

/* xHCI Port Speed values */
#define XHCI_SPEED_FS 1u
#define XHCI_SPEED_LS 2u
#define XHCI_SPEED_HS 3u
#define XHCI_SPEED_SS 4u

/* xHCI TRB Completion Codes */
#define XHCI_CC_SUCCESS      1u
#define XHCI_CC_STALL        6u
#define XHCI_CC_SHORT_PACKET 13u

/* xHCI Endpoint Types (DW1 bits 5:3) */
#define XHCI_EP_ISO_OUT  1u
#define XHCI_EP_BULK_OUT 2u
#define XHCI_EP_INTR_OUT 3u
#define XHCI_EP_CTRL     4u
#define XHCI_EP_ISO_IN   5u
#define XHCI_EP_BULK_IN  6u
#define XHCI_EP_INTR_IN  7u

struct xhci_trb {
    uint64_t param;
    uint32_t status;
    uint32_t control;
} __attribute__((packed));

struct xhci_usb_setup {
    uint8_t  bmRequestType;
    uint8_t  bRequest;
    uint16_t wValue;
    uint16_t wIndex;
    uint16_t wLength;
} __attribute__((packed));

typedef void (*xhci_intr_cb_t)(void *ctx, uint32_t cc, uint32_t remaining);

struct xhci_ep_state {
    bool           configured;
    uint8_t        ep_type;
    uint16_t       max_pkt;
    uint8_t        interval;
    uint64_t       ring_phys;
    struct xhci_trb *ring_va;
    uint32_t       enq;
    uint8_t        cycle;
    /* Completion tracking */
    volatile bool  done;
    volatile uint32_t cc;
    volatile uint32_t remaining;
    /* Optional interrupt callback */
    xhci_intr_cb_t intr_cb;
    void          *intr_ctx;
    uint64_t       intr_buf_phys;
    uint16_t       intr_len;
};

struct xhci_slot {
    bool                 active;
    uint8_t              root_port; /* 1-based */
    uint8_t              speed;
    uint32_t             route_string;
    uint8_t              tt_hub_slot;
    uint8_t              tt_port;
    uint64_t             dev_ctx_phys;
    uint8_t             *dev_ctx_va;
    uint64_t             in_ctx_phys;
    uint8_t             *in_ctx_va;
    struct xhci_ep_state eps[XHCI_MAX_DCIS];
};

struct xhci_controller {
    bool              present;
    uint8_t           bus, slot, func;
    uint16_t          vendor_id, device_id;
    uint8_t          *cap_base;
    uint8_t          *op_base;
    uint8_t          *rt_base;
    uint32_t         *db_base;
    uint8_t           max_slots;
    uint8_t           max_ports;
    uint8_t           ctx_size; /* 32 or 64 */
    bool              csz64;

    uint64_t          dcbaa_phys;
    uint64_t         *dcbaa_va;
    uint64_t          sp_arr_phys;
    uint64_t         *sp_buf_phys;
    uint32_t          sp_count;

    uint64_t          cmd_ring_phys;
    struct xhci_trb  *cmd_ring_va;
    uint32_t          cmd_enq;
    uint8_t           cmd_cycle;

    uint64_t          ev_ring_phys;
    struct xhci_trb  *ev_ring_va;
    uint64_t          erst_phys;
    uint32_t          ev_deq;
    uint8_t           ev_cycle;

    volatile bool     cmd_done;
    volatile uint32_t cmd_cc;
    volatile uint8_t  cmd_slot_id;
    volatile uint64_t cmd_expected_phys;

    volatile uint32_t port_csc_mask;

    struct xhci_slot  slots[XHCI_MAX_SLOTS + 1];
};

/* Controller lifecycle */
void xhci_init(void);
int  xhci_controller_count(void);
struct xhci_controller *xhci_get_controller(int idx);

/* Port helpers (port is 1-based) */
uint32_t xhci_read_portsc(struct xhci_controller *hc, uint8_t port);
void     xhci_write_portsc(struct xhci_controller *hc, uint8_t port, uint32_t val);
bool     xhci_reset_root_port(struct xhci_controller *hc, uint8_t port, uint8_t *out_speed);
void     xhci_clear_port_changes(struct xhci_controller *hc, uint8_t port);

/* Event ring pump */
void xhci_poll_events(struct xhci_controller *hc);

/* Slot & Endpoint management */
uint8_t xhci_enable_slot(struct xhci_controller *hc);
bool    xhci_address_device(struct xhci_controller *hc, uint8_t slot_id,
                            uint8_t root_port, uint32_t route_string,
                            uint8_t speed, uint8_t tt_hub_slot, uint8_t tt_port);
bool    xhci_evaluate_ep0_mps(struct xhci_controller *hc, uint8_t slot_id, uint16_t mps);
bool    xhci_configure_hub_slot(struct xhci_controller *hc, uint8_t slot_id,
                                uint8_t num_ports, uint8_t ttt, bool mtt);
bool    xhci_configure_endpoint(struct xhci_controller *hc, uint8_t slot_id,
                                uint8_t dci, uint8_t ep_type, uint16_t max_pkt,
                                uint8_t interval, uint32_t avg_trb_len);
bool    xhci_reset_endpoint(struct xhci_controller *hc, uint8_t slot_id, uint8_t dci);
void    xhci_disable_slot(struct xhci_controller *hc, uint8_t slot_id);

/* Transfers */
bool xhci_control_transfer(struct xhci_controller *hc, uint8_t slot_id,
                           const struct xhci_usb_setup *setup,
                           void *data, uint16_t len, bool dir_in,
                           uint32_t timeout_ms);
bool xhci_bulk_transfer(struct xhci_controller *hc, uint8_t slot_id, uint8_t dci,
                        void *buf, uint32_t len, bool dir_in,
                        uint32_t timeout_ms, uint32_t *out_actual, uint32_t *out_cc);
bool xhci_set_intr_handler(struct xhci_controller *hc, uint8_t slot_id, uint8_t dci,
                           xhci_intr_cb_t cb, void *ctx,
                           uint64_t dma_buf_phys, uint16_t len);
bool xhci_queue_intr_in(struct xhci_controller *hc, uint8_t slot_id, uint8_t dci);

#endif
