/*
 * GIP (Gaming Input Protocol) is the USB protocol spoken by Xbox One and
 * Xbox Series controllers, including third-party ones (PowerA, PDP, Hori...).
 * Every packet starts with a 4-byte header: command, flags, sequence, length.
 */
#ifndef GIP_H
#define GIP_H

#include <stddef.h>
#include <stdint.h>

#define GIP_MAX_PACKET 64

#define GIP_CMD_ACK         0x01
#define GIP_CMD_ANNOUNCE    0x02
#define GIP_CMD_STATUS      0x03
#define GIP_CMD_POWER       0x05
#define GIP_CMD_AUTH        0x06
#define GIP_CMD_VIRTUAL_KEY 0x07
#define GIP_CMD_RUMBLE      0x09
#define GIP_CMD_LED         0x0a
#define GIP_CMD_INPUT       0x20

#define GIP_FLAG_ACK_NEEDED 0x10
#define GIP_FLAG_INTERNAL   0x20

/* USB interface triple that identifies a GIP controller */
#define GIP_IF_CLASS    0xff
#define GIP_IF_SUBCLASS 0x47
#define GIP_IF_PROTOCOL 0xd0

struct gip_state {
    uint16_t buttons; /* GIPB_* / XInput bits */
    uint8_t  left_trigger, right_trigger;
    int16_t  lx, ly, rx, ry;
};

/* Changes to apply to what the controller reports, for worn hardware. */
struct gip_options {
    unsigned trigger_deadzone[2]; /* percent, left / right */
    unsigned stick_deadzone;      /* percent, both sticks */
    int bumpers_as_triggers;      /* swaps LB with LT and RB with RT */
};

/* A packet the host sends once after opening a controller. */
struct gip_init_packet {
    uint16_t vendor_id;  /* 0 matches any vendor */
    uint16_t product_id; /* 0 matches any product */
    uint8_t  len;
    uint8_t  data[16];   /* data[2] (sequence) is filled in when sent */
};

extern const struct gip_init_packet gip_init_packets[];
extern const size_t gip_init_packet_count;

enum gip_result {
    GIP_IGNORED,
    GIP_STATE_CHANGED,
    GIP_ANNOUNCED,
};

/*
 * Applies one packet from the controller to *state. When the controller asks
 * for an acknowledgement, writes it to ack[] and sets *ack_len (else 0).
 */
enum gip_result gip_handle_packet(const uint8_t *pkt, size_t len,
                                  struct gip_state *state,
                                  uint8_t *ack, size_t *ack_len);

/* Applies *options to *state. Trigger deadzones run before the swap, so they
 * stay attached to the physical trigger. */
void gip_apply_options(struct gip_state *state, const struct gip_options *options);

/* Builds a rumble packet from XInput motor speeds; returns its length. */
size_t gip_rumble_packet(uint8_t seq, uint16_t low, uint16_t high, uint8_t *out);

#endif
