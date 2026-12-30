#include "pad_proto.h"

#define PUSH_SPEED 0x0C

void pad_frame(uint8_t out[PAD_FRAME_LEN], uint8_t cmd, uint8_t value)
{
    out[0] = 0xF7;
    out[1] = 0xA2;
    out[2] = cmd;
    out[3] = value;
    out[4] = (uint8_t)(0xA2 + cmd + value);
    out[5] = 0xFD;
}

static int int3(const uint8_t *d) { return (d[0] << 16) | (d[1] << 8) | d[2]; }

// Value size of each push key, 0 if unknown. Key 0x09 (belt state) is left out on purpose so that
// it shows up in the log.
static size_t push_value_size(uint8_t key)
{
    switch (key) {
    case 0x02: return 2;        // distance
    case 0x0A: return 2;        // steps
    case 0x0B: return 3;        // probably calories
    case PUSH_SPEED: return 1;
    case 0x0D: return 2;        // time
    case 0x0E: return 1;        // probably cadence
    default:   return 0;
    }
}

// Uses the speed from a push so the display follows the belt between polls. Belt state changes are
// left to the full status: a push only counts while the belt is known to be running, never as a stop.
static int on_push(pad_proto_t *p, const uint8_t *d, size_t len, pad_status_t *out)
{
    size_t end = len > 2 ? 3u + d[2] : 0;       // index of the checksum
    if (end <= 3 || end + 1 >= len || d[end + 1] != 0xFD) return PAD_RX_ODD;
    uint8_t sum = 0;
    for (size_t i = 1; i < end; i++) sum = (uint8_t)(sum + d[i]);
    if (sum != d[end]) return PAD_RX_ODD;

    int flags = 0, speed = 0;
    for (size_t i = 3; i < end;) {
        size_t size = push_value_size(d[i]);
        if (size == 0 || i + size >= end) { flags = PAD_RX_ODD; break; }
        if (d[i] == PUSH_SPEED) speed = d[i + 1];
        i += 1 + size;
    }
    if (speed == 0 || !p->have_last || p->last.belt != PAD_BELT_RUNNING) return flags;
    p->last.speed = speed;
    *out = p->last;
    return flags | PAD_RX_STATUS;
}

int pad_proto_rx(pad_proto_t *p, const uint8_t *d, size_t len, pad_status_t *out)
{
    if (len >= 2 && d[0] == 0xF8 && d[1] == 0xB2) return on_push(p, d, len, out);
    if (len < 14 || d[0] != 0xF8 || d[1] != 0xA2) return PAD_RX_ODD;

    int state = d[2], speed = d[3], mode = d[4];
    pad_status_t s = {
        .belt = speed > 0 || state == 1                 ? PAD_BELT_RUNNING
              : state == 5 || mode == PAD_MODE_STANDBY  ? PAD_BELT_STANDBY
              : state == 0                              ? PAD_BELT_IDLE
                                                        : PAD_BELT_STARTING,  // countdown
        .speed      = speed,
        .mode       = mode,
        .time_s     = int3(d + 5),
        .distance_m = int3(d + 8) * 10,
        .steps      = int3(d + 11),
    };
    p->last = s;
    p->have_last = true;
    *out = s;
    return PAD_RX_STATUS;
}
