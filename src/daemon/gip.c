#include "gip.h"

#include <math.h>
#include <string.h>

#include "gipbridge.h"

/*
 * Packets sent after opening a controller, in order. Most controllers only
 * need the power-on command; vendors that need more go below it. If your
 * controller stays dark or sends no input, this table is where a fix goes.
 */
const struct gip_init_packet gip_init_packets[] = {
    /* Power on: tells the controller a host is ready for input */
    { 0x0000, 0x0000, 5, { GIP_CMD_POWER, GIP_FLAG_INTERNAL, 0, 0x01, 0x00 } },

    /* Xbox button LED on. Microsoft pads light it themselves; many
     * third-party pads stay dark until the host asks. */
    { 0x0000, 0x0000, 7, { GIP_CMD_LED, GIP_FLAG_INTERNAL, 0, 0x03, 0x00, 0x01, 0x14 } },

    /* Microsoft Xbox One S / Elite 2: switch to full input reports */
    { 0x045e, 0x02ea, 5, { GIP_CMD_POWER, GIP_FLAG_INTERNAL, 0, 0x0f, 0x06 } },
    { 0x045e, 0x0b00, 5, { GIP_CMD_POWER, GIP_FLAG_INTERNAL, 0, 0x0f, 0x06 } },

    /* PDP, and a PowerA-branded PDP pad: the authentication-done message */
    { 0x0e6f, 0x0000, 6, { GIP_CMD_AUTH, GIP_FLAG_INTERNAL, 0, 0x02, 0x01, 0x00 } },
    { 0x20d6, 0xa01a, 6, { GIP_CMD_AUTH, GIP_FLAG_INTERNAL, 0, 0x02, 0x01, 0x00 } },
};

const size_t gip_init_packet_count = sizeof(gip_init_packets) / sizeof(gip_init_packets[0]);

static int16_t read_s16(const uint8_t *p)
{
    return (int16_t)(p[0] | (p[1] << 8));
}

static uint8_t read_trigger(const uint8_t *p)
{
    return (uint8_t)((p[0] | (p[1] << 8)) >> 2); /* 10-bit -> 8-bit */
}

static uint16_t map_buttons(uint8_t b0, uint8_t b1)
{
    static const struct { uint8_t byte, mask; uint16_t xinput; } map[] = {
        { 0, 0x04, GIPB_START },         { 0, 0x08, GIPB_BACK },
        { 0, 0x10, GIPB_A },             { 0, 0x20, GIPB_B },
        { 0, 0x40, GIPB_X },             { 0, 0x80, GIPB_Y },
        { 1, 0x01, GIPB_DPAD_UP },       { 1, 0x02, GIPB_DPAD_DOWN },
        { 1, 0x04, GIPB_DPAD_LEFT },     { 1, 0x08, GIPB_DPAD_RIGHT },
        { 1, 0x10, GIPB_LEFT_SHOULDER }, { 1, 0x20, GIPB_RIGHT_SHOULDER },
        { 1, 0x40, GIPB_LEFT_THUMB },    { 1, 0x80, GIPB_RIGHT_THUMB },
    };
    uint16_t out = 0;
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        if ((map[i].byte ? b1 : b0) & map[i].mask)
            out |= map[i].xinput;
    }
    return out;
}

enum gip_result gip_handle_packet(const uint8_t *pkt, size_t len,
                                  struct gip_state *state,
                                  uint8_t *ack, size_t *ack_len)
{
    *ack_len = 0;
    if (len < 4)
        return GIP_IGNORED;

    if (pkt[1] & GIP_FLAG_ACK_NEEDED) {
        const uint8_t reply[] = {
            GIP_CMD_ACK, GIP_FLAG_INTERNAL, pkt[2], 0x09,
            0x00, pkt[0], pkt[1] & GIP_FLAG_INTERNAL, pkt[3], 0x00, 0x00, 0x00, 0x00, 0x00,
        };
        memcpy(ack, reply, sizeof(reply));
        *ack_len = sizeof(reply);
    }

    struct gip_state next = *state;
    switch (pkt[0]) {
    case GIP_CMD_ANNOUNCE:
        return GIP_ANNOUNCED;

    case GIP_CMD_VIRTUAL_KEY: /* Xbox (guide) button */
        if (len < 5)
            return GIP_IGNORED;
        next.buttons = (state->buttons & ~GIPB_GUIDE) | ((pkt[4] & 0x01) ? GIPB_GUIDE : 0);
        break;

    case GIP_CMD_INPUT:
        if (len < 18)
            return GIP_IGNORED;
        next.buttons = (state->buttons & GIPB_GUIDE) | map_buttons(pkt[4], pkt[5]);
        next.left_trigger = read_trigger(pkt + 6);
        next.right_trigger = read_trigger(pkt + 8);
        next.lx = read_s16(pkt + 10);
        next.ly = read_s16(pkt + 12);
        next.rx = read_s16(pkt + 14);
        next.ry = read_s16(pkt + 16);
        break;

    default:
        return GIP_IGNORED;
    }

    if (memcmp(&next, state, sizeof(next)) == 0)
        return GIP_IGNORED;
    *state = next;
    return GIP_STATE_CHANGED;
}

size_t gip_rumble_packet(uint8_t seq, uint16_t low, uint16_t high, uint8_t *out)
{
    /* GIP motor strength is 0-127; XInput is 0-65535 */
    const uint8_t pkt[] = {
        GIP_CMD_RUMBLE, 0x00, seq, 0x09,
        0x00,
        0x0f,                 /* enable all four motors */
        0x00, 0x00,           /* left / right trigger motors */
        (uint8_t)(low >> 9),
        (uint8_t)(high >> 9),
        0xff,                 /* duration */
        0x00,                 /* delay */
        0xff,                 /* repeat */
    };
    memcpy(out, pkt, sizeof(pkt));
    return sizeof(pkt);
}

/* Treats a trigger as released below the deadzone and rescales the rest, so
 * worn triggers that never return to zero do not hold the input down. */
static uint8_t trigger_with_deadzone(uint8_t value, unsigned percent)
{
    unsigned dead = percent * 255 / 100;
    if (value <= dead)
        return 0;
    return (uint8_t)((value - dead) * 255 / (255 - dead));
}

static int16_t clamp_axis(float value)
{
    if (value > 32767)
        return 32767;
    return value < -32768 ? -32768 : (int16_t)value;
}

/* The same for a stick, measured by distance from the centre so that the
 * direction is kept. Worn sticks do not return to the centre when let go. */
static void stick_with_deadzone(int16_t *x, int16_t *y, unsigned percent)
{
    if (!percent)
        return;
    const float full = 32767;
    float dead = percent * full / 100;
    float distance = hypotf(*x, *y);
    if (distance <= dead) {
        *x = *y = 0;
        return;
    }
    float scale = (distance - dead) / (full - dead) * full / distance;
    *x = clamp_axis(*x * scale);
    *y = clamp_axis(*y * scale);
}

/* What counts as a pressed trigger: XINPUT_GAMEPAD_TRIGGER_THRESHOLD */
#define TRIGGER_PRESSED 30

static void swap_bumper_and_trigger(struct gip_state *state, uint16_t bumper, uint8_t *trigger)
{
    int bumper_down = (state->buttons & bumper) != 0;
    if (*trigger >= TRIGGER_PRESSED)
        state->buttons |= bumper;
    else
        state->buttons &= (uint16_t)~bumper;
    *trigger = bumper_down ? 255 : 0;
}

void gip_apply_options(struct gip_state *state, const struct gip_options *options)
{
    state->left_trigger = trigger_with_deadzone(state->left_trigger, options->trigger_deadzone[0]);
    state->right_trigger = trigger_with_deadzone(state->right_trigger, options->trigger_deadzone[1]);
    stick_with_deadzone(&state->lx, &state->ly, options->stick_deadzone);
    stick_with_deadzone(&state->rx, &state->ry, options->stick_deadzone);
    if (options->bumpers_as_triggers) {
        swap_bumper_and_trigger(state, GIPB_LEFT_SHOULDER, &state->left_trigger);
        swap_bumper_and_trigger(state, GIPB_RIGHT_SHOULDER, &state->right_trigger);
    }
}
