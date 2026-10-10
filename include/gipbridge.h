/*
 * Shared-memory contract between the macOS daemon (gipbridged) and the
 * XInput DLL that runs inside Wine.
 *
 * The daemon is the only writer of input fields; the DLL is the only writer
 * of the rumble fields. Both sides are little-endian 64-bit, so the layout is
 * plain C with fixed-width fields. Bump GIPB_VERSION on any layout change.
 */
#ifndef GIPBRIDGE_H
#define GIPBRIDGE_H

#include <stdint.h>

#define GIPB_MAGIC    0x42504947u /* "GIPB" */
#define GIPB_VERSION  1u
#define GIPB_MAX_PADS 4

#define GIPB_STATE_PATH_UNIX "/tmp/gip-bridge.state"
#define GIPB_STATE_PATH_WIN  L"Z:\\tmp\\gip-bridge.state"
#define GIPB_STATE_ENV       "GIPBRIDGE_STATE"

/* XInput button bits, stored verbatim in gipb_pad.buttons */
#define GIPB_DPAD_UP        0x0001
#define GIPB_DPAD_DOWN      0x0002
#define GIPB_DPAD_LEFT      0x0004
#define GIPB_DPAD_RIGHT     0x0008
#define GIPB_START          0x0010
#define GIPB_BACK           0x0020
#define GIPB_LEFT_THUMB     0x0040
#define GIPB_RIGHT_THUMB    0x0080
#define GIPB_LEFT_SHOULDER  0x0100
#define GIPB_RIGHT_SHOULDER 0x0200
#define GIPB_GUIDE          0x0400
#define GIPB_A              0x1000
#define GIPB_B              0x2000
#define GIPB_X              0x4000
#define GIPB_Y              0x8000

struct gipb_pad {
    uint32_t seq;           /* seqlock: odd while the daemon is writing */
    uint32_t connected;
    uint32_t packet;        /* bumped on every input change */
    uint16_t buttons;
    uint8_t  left_trigger;
    uint8_t  right_trigger;
    int16_t  lx, ly, rx, ry; /* XInput convention: +y is up */
    uint16_t vendor_id;
    uint16_t product_id;
    uint32_t rumble_seq;    /* bumped by the DLL after writing the motor speeds */
    uint16_t rumble_low;    /* left, low-frequency motor */
    uint16_t rumble_high;   /* right, high-frequency motor */
    uint32_t client_polls;  /* bumped by the DLL on every state read; the
                               daemon stops rumble when this stops moving */
    char     name[64];
};

struct gipb_shm {
    uint32_t magic;
    uint32_t version;
    uint32_t heartbeat;     /* bumped by the daemon every 100 ms while alive */
    uint32_t reserved;
    struct gipb_pad pads[GIPB_MAX_PADS];
};

static inline void gipb_write_begin(struct gipb_pad *p)
{
    __atomic_store_n(&p->seq, p->seq + 1, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
}

static inline void gipb_write_end(struct gipb_pad *p)
{
    __atomic_thread_fence(__ATOMIC_RELEASE);
    __atomic_store_n(&p->seq, p->seq + 1, __ATOMIC_RELAXED);
}

/* Copies a consistent snapshot of *src into *dst. */
static inline void gipb_read(const struct gipb_pad *src, struct gipb_pad *dst)
{
    uint32_t before, after;
    do {
        before = __atomic_load_n(&src->seq, __ATOMIC_ACQUIRE);
        *dst = *src;
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        after = __atomic_load_n(&src->seq, __ATOMIC_RELAXED);
    } while ((before & 1) || before != after);
}

#endif
