// Decides what gets sent to the pad and when. Pure C with the time passed in, so it is tested on the
// host against a simulated pad. A port of the Android app's PadController.kt with three additions,
// all about stopping: Stop does not wait for the gap after the previous command, a Stop pressed while
// the link is down is sent when it returns, and a Stop during the countdown is repeated if the belt
// starts anyway.
//
// Not thread safe: one task owns it.
#pragma once

#include "pad_proto.h"

typedef enum { PAD_TX_NONE, PAD_TX_POLL, PAD_TX_MODE, PAD_TX_START, PAD_TX_STOP, PAD_TX_PAUSE, PAD_TX_SPEED } pad_tx_t;

#define PAD_QUEUE_LEN 4

typedef struct {
    // Read by the UI.
    bool         linked;
    bool         have_status;
    pad_status_t st;
    int          target;            // tenths of km/h
    bool         lost_moving;       // the link dropped while the belt was moving

    // Internal. Times are in ms; 0 means unarmed.
    pad_proto_t  proto;
    pad_tx_t     queue[PAD_QUEUE_LEN];
    int          queued;
    int          pending_speed;     // -1 if none
    pad_tx_t     last_tx;
    int64_t      linked_at, status_at, next_tx_at, last_poll_at;
    int64_t      stop_now_at;       // send Stop at this time, whatever the gap
    int64_t      stopping_since;    // Stop was pressed and the belt has not stopped yet
    int64_t      stop_check_at;
    int          speed_at_stop;
    bool         stop_in_countdown;
    int64_t      stop_on_link_until;
    int64_t      start_at, apply_target_until;
    int64_t      last_speed_cmd_at, steady_since;
    int          steady_speed, speed_retries;
} pad_ctl_t;

void pad_ctl_init(pad_ctl_t *c, int target);
void pad_ctl_link_up(pad_ctl_t *c, int64_t now);
void pad_ctl_link_down(pad_ctl_t *c, int64_t now);

// Feeds one notification. Returns the PAD_RX_* bits.
int  pad_ctl_rx(pad_ctl_t *c, const uint8_t *data, size_t len, int64_t now);

// Starts the belt and brings it to the target. False if it was refused: the start command is a
// start/pause toggle, so it is only sent when a recent status shows the belt standing still.
bool pad_ctl_start(pad_ctl_t *c, int64_t now);
bool pad_ctl_can_start(const pad_ctl_t *c, int64_t now);
void pad_ctl_stop(pad_ctl_t *c, int64_t now);
void pad_ctl_set_target(pad_ctl_t *c, int tenths, int64_t now);

// Belt moving, counting down, asked to start, or not yet stopped.
bool pad_ctl_active(const pad_ctl_t *c);
bool pad_ctl_stopping(const pad_ctl_t *c);
bool pad_ctl_starting(const pad_ctl_t *c);
// Linked, but the pad has not answered for a while: the link should be dropped and reopened.
bool pad_ctl_silent(const pad_ctl_t *c, int64_t now);
// A Stop is waiting for the link to come back.
bool pad_ctl_stop_waiting(const pad_ctl_t *c, int64_t now);

// Call often. Returns what to write now and fills in the frame, or PAD_TX_NONE.
pad_tx_t pad_ctl_next(pad_ctl_t *c, int64_t now, uint8_t out[PAD_FRAME_LEN]);
// The frame just returned could not be written.
void pad_ctl_tx_failed(pad_ctl_t *c, int64_t now);
