#ifndef BRUNOS_USER_INPUT_DIAG_H
#define BRUNOS_USER_INPUT_DIAG_H

#include <stdint.h>

#define INPUT_DIAG_MAX_PKTS 24u

#define INPUT_PKT_ERR_OVERFLOW   0x01u
#define INPUT_PKT_ERR_RESYNC     0x02u
#define INPUT_PKT_ERR_STATUS     0x04u
#define INPUT_PKT_ERR_BAT        0x08u
#define INPUT_PKT_ERR_ACK        0x10u
#define INPUT_PKT_ERR_SANITY     0x20u
#define INPUT_PKT_ERR_USB        0x40u
#define INPUT_PKT_ERR_QUARANTINE 0x80u

#define INPUT_TP_UNKNOWN         0u
#define INPUT_TP_SYNAPTICS       1u
#define INPUT_TP_ELANTECH        2u
#define INPUT_TP_ALPS            3u
#define INPUT_TP_INTELLIMOUSE    4u

struct brunos_raw_pkt {
    uint64_t ts_ms;
    uint8_t  len;
    uint8_t  bytes[4];
    uint8_t  valid;
    uint8_t  err_flags;
    int16_t  dx;
    int16_t  dy;
};

struct brunos_input_diag {
    uint8_t  ps2_ctrl;
    uint8_t  ps2_kbd;
    uint8_t  ps2_mouse;
    uint8_t  pkt_size;
    uint8_t  cycle;
    uint8_t  buttons;
    uint8_t  mouse_id;
    uint8_t  touchpad_type;
    uint8_t  touchpad_info[3];
    uint8_t  reserved0;
    char     touchpad_name[32];
    int32_t  mouse_x;
    int32_t  mouse_y;

    uint64_t total_bytes;
    uint64_t total_packets;
    uint64_t usb_packets;
    uint64_t quarantine_drops;
    uint64_t resync_count;
    uint64_t overflow_count;
    uint64_t status_err_count;
    uint64_t non_aux_count;
    uint64_t bat_reset_count;
    uint64_t ack_discard_count;
    uint64_t queue_drop_count;

    uint32_t usb_kbd_count;
    uint32_t usb_mouse_count;
    uint32_t pkt_count;
    uint32_t reserved1;
    struct brunos_raw_pkt pkts[INPUT_DIAG_MAX_PKTS];
};

int64_t input_diag_get(struct brunos_input_diag *out, int reset);

#endif
