// The binary protocol on service 0xFE00 (notify 0xFE01, write 0xFE02), as spoken by KS-SC-BLR2C.
// A C port of the Android app's ClassicProtocol.kt; keep the two in step.
//
// Commands are  f7 a2 <cmd> <value> <sum> fd, where sum is the low byte of a2 + cmd + value.
// Status replies are  f8 a2 <belt> <speed> <mode> <time:3> <dist:3> <steps:3> ..., big endian.
// The pad also pushes changes unasked:  f8 b2 <length> <key> <value> ... <sum> fd. A push can share
// a 20 byte notification with a status reply, and the pad then cuts the reply short.
//
// Speeds are tenths of km/h everywhere, the resolution the pad itself uses.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PAD_SPEED_MIN 5
#define PAD_SPEED_MAX 120
#define PAD_FRAME_LEN 6

typedef enum { PAD_BELT_STANDBY, PAD_BELT_IDLE, PAD_BELT_STARTING, PAD_BELT_RUNNING } pad_belt_t;

enum { PAD_CMD_STATUS = 0, PAD_CMD_SPEED = 1, PAD_CMD_MODE = 2, PAD_CMD_START = 4 };
enum { PAD_MODE_AUTO = 0, PAD_MODE_MANUAL = 1, PAD_MODE_STANDBY = 2 };

typedef struct {
    pad_belt_t belt;
    int        speed;       // tenths of km/h
    int        mode;        // PAD_MODE_*, or another value the pad sent
    int        time_s;
    int        distance_m;
    int        steps;
} pad_status_t;

typedef struct {
    bool         have_last;
    pad_status_t last;
} pad_proto_t;

// Result bits of pad_proto_rx().
#define PAD_RX_STATUS 1     // *out was filled in
#define PAD_RX_ODD    2     // unknown or damaged; worth logging

void pad_frame(uint8_t out[PAD_FRAME_LEN], uint8_t cmd, uint8_t value);
int  pad_proto_rx(pad_proto_t *p, const uint8_t *data, size_t len, pad_status_t *out);
