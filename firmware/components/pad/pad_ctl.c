#include "pad_ctl.h"

#include <string.h>

#define POLL_MS           1000
#define POLL_GAP_MS       350      // the pad drops commands that arrive too fast
#define GAP_MS            500
#define MODE_GAP_MS       1000
#define START_WINDOW_MS   20000
#define START_REPEAT_MS   5000     // a second start in this time could be taken as a pause
#define STOP_CHECK_MS     3500
#define STOP_RETRY_MS     50
#define STOP_ON_LINK_MS   15000
#define FRESH_MS          2000
#define START_FRESH_MS    3000
#define STOP_IGNORED_MS   6000
#define STEADY_MS         3000
#define SETTLE_MS         4000
#define SILENT_MS         8000

static int clamp(int v) { return v < PAD_SPEED_MIN ? PAD_SPEED_MIN : v > PAD_SPEED_MAX ? PAD_SPEED_MAX : v; }
static int64_t max64(int64_t a, int64_t b) { return a > b ? a : b; }

static void enqueue(pad_ctl_t *c, pad_tx_t tx)
{
    if (c->queued < PAD_QUEUE_LEN) c->queue[c->queued++] = tx;
}

// Forgets everything still to be sent. Anything queued before a Stop could restart the belt after it.
static void clear_pending(pad_ctl_t *c)
{
    c->queued = 0;
    c->pending_speed = -1;
    c->apply_target_until = 0;
    c->speed_retries = 0;
    c->stop_now_at = 0;
    c->stop_check_at = 0;
    c->start_at = 0;
}

void pad_ctl_init(pad_ctl_t *c, int target)
{
    memset(c, 0, sizeof(*c));
    c->pending_speed = -1;
    c->steady_speed = -1;
    c->target = clamp(target);
}

void pad_ctl_link_up(pad_ctl_t *c, int64_t now)
{
    clear_pending(c);
    c->linked = true;
    c->linked_at = now;
    c->have_status = false;
    c->proto.have_last = false;
    c->status_at = 0;
    c->next_tx_at = 0;
    c->last_poll_at = 0;
    c->steady_speed = -1;
    c->stopping_since = 0;
    if (c->stop_on_link_until >= now) pad_ctl_stop(c, now);
    c->stop_on_link_until = 0;
}

void pad_ctl_link_down(pad_ctl_t *c, int64_t now)
{
    if (!c->linked) return;
    // The stop may not have reached the pad, so ask again if the link comes back soon.
    if (c->stopping_since) c->stop_on_link_until = now + STOP_ON_LINK_MS;
    // Without a status nothing new is known, so an earlier warning stays.
    if (c->have_status) c->lost_moving = pad_ctl_active(c);
    clear_pending(c);
    c->linked = false;
    c->have_status = false;
    c->stopping_since = 0;
}

bool pad_ctl_can_start(const pad_ctl_t *c, int64_t now)
{
    return c->linked && c->have_status && now - c->status_at <= START_FRESH_MS &&
           (c->st.belt == PAD_BELT_IDLE || c->st.belt == PAD_BELT_STANDBY) &&
           !c->stopping_since && !(c->start_at && now - c->start_at < START_REPEAT_MS);
}

bool pad_ctl_start(pad_ctl_t *c, int64_t now)
{
    if (!pad_ctl_can_start(c, now)) return false;
    clear_pending(c);
    // The belt only obeys speed commands in manual mode, and ignores "start" while in standby.
    if (c->st.mode != PAD_MODE_MANUAL) enqueue(c, PAD_TX_MODE);
    enqueue(c, PAD_TX_START);
    c->start_at = now;
    c->apply_target_until = now + START_WINDOW_MS;
    c->speed_retries = 1;
    return true;
}

void pad_ctl_stop(pad_ctl_t *c, int64_t now)
{
    clear_pending(c);
    if (!c->linked) {
        c->stop_on_link_until = now + STOP_ON_LINK_MS;
        return;
    }
    c->stopping_since = now;
    c->stop_check_at = now + STOP_CHECK_MS;
    c->speed_at_stop = c->have_status ? c->st.speed : 0;
    c->stop_in_countdown = c->have_status && c->st.belt == PAD_BELT_STARTING;
    c->stop_now_at = now;
    // Sent this soon after another command it could be dropped, so send it again after the gap.
    if (now < c->next_tx_at) enqueue(c, PAD_TX_STOP);
}

void pad_ctl_set_target(pad_ctl_t *c, int tenths, int64_t now)
{
    c->target = clamp(tenths);
    // While the belt is slowing after Stop, a speed command could set it going again.
    if (c->linked && !c->stopping_since && c->have_status && c->st.belt == PAD_BELT_RUNNING) {
        c->pending_speed = c->target;
        c->last_speed_cmd_at = now;
        c->speed_retries = 1;
    }
}

bool pad_ctl_stopping(const pad_ctl_t *c) { return c->stopping_since != 0; }

bool pad_ctl_starting(const pad_ctl_t *c)
{
    return !c->stopping_since && (c->apply_target_until != 0 || (c->have_status && c->st.belt == PAD_BELT_STARTING));
}

bool pad_ctl_active(const pad_ctl_t *c)
{
    return c->stopping_since || c->apply_target_until ||
           (c->have_status && (c->st.belt == PAD_BELT_RUNNING || c->st.belt == PAD_BELT_STARTING));
}

bool pad_ctl_silent(const pad_ctl_t *c, int64_t now)
{
    return c->linked && now - max64(c->status_at, c->linked_at) >= SILENT_MS;
}

bool pad_ctl_stop_waiting(const pad_ctl_t *c, int64_t now)
{
    return !c->linked && c->stop_on_link_until >= now;
}

static void on_status(pad_ctl_t *c, int64_t now)
{
    int speed = c->st.speed;
    bool running = c->st.belt == PAD_BELT_RUNNING;
    c->have_status = true;
    c->status_at = now;
    c->lost_moving = false;
    if (speed != c->steady_speed) {
        c->steady_speed = speed;
        c->steady_since = now;
    }

    if (c->stopping_since) {
        if (c->st.belt == PAD_BELT_STARTING) {
            c->stop_in_countdown = true;
        } else if (running && c->stop_in_countdown) {
            // The countdown went on regardless of the stop, so stop the belt now that it moves.
            pad_ctl_stop(c, now);
            return;
        }
        // Done once the belt has stopped, or if it holds its speed because the stop was ignored.
        bool stopped = speed == 0 && c->st.belt != PAD_BELT_STARTING;
        bool ignored = speed > 0 && now - max64(c->steady_since, c->stopping_since) >= STOP_IGNORED_MS;
        if (stopped || ignored) c->stopping_since = 0;
    }

    if (speed == c->target) c->speed_retries = 0;

    if (c->apply_target_until) {
        // Start was pressed: as soon as the belt is moving, bring it to the target.
        bool still = c->st.belt == PAD_BELT_IDLE || c->st.belt == PAD_BELT_STANDBY;
        if (now > c->apply_target_until || (still && now - c->start_at >= START_REPEAT_MS)) {
            c->apply_target_until = 0;      // the pad did not start
        } else if (running) {
            c->apply_target_until = 0;
            if (speed != c->target) {
                c->pending_speed = c->target;
                c->last_speed_cmd_at = now;
            }
        }
    } else if (running && !c->stopping_since && c->pending_speed < 0 && speed != c->target &&
               now - c->steady_since >= STEADY_MS && now - c->last_speed_cmd_at >= SETTLE_MS) {
        // The belt has settled on a speed we did not ask for.
        if (c->speed_retries > 0) {
            c->speed_retries--;             // our command was probably dropped; ask once more
            c->pending_speed = c->target;
            c->last_speed_cmd_at = now;
        } else if (speed >= PAD_SPEED_MIN && speed <= PAD_SPEED_MAX) {
            c->target = speed;              // changed on the remote, or capped by the pad
        }
    }
}

int pad_ctl_rx(pad_ctl_t *c, const uint8_t *data, size_t len, int64_t now)
{
    if (!c->linked) return 0;
    int r = pad_proto_rx(&c->proto, data, len, &c->st);
    if (r & PAD_RX_STATUS) on_status(c, now);
    return r;
}

// "Pause" is the start command, a toggle, so on a stopped belt it would start it. It is only used
// when a fresh status shows the belt moving and not slowing after a Stop.
static void check_stop(pad_ctl_t *c, int64_t now)
{
    if (!c->stop_check_at || now < c->stop_check_at) return;
    c->stop_check_at = 0;
    int at_least = c->speed_at_stop > 1 ? c->speed_at_stop : 1;
    if (c->have_status && now - c->status_at <= FRESH_MS && c->st.speed >= at_least) enqueue(c, PAD_TX_PAUSE);
}

pad_tx_t pad_ctl_next(pad_ctl_t *c, int64_t now, uint8_t out[PAD_FRAME_LEN])
{
    if (!c->linked) return PAD_TX_NONE;
    check_stop(c, now);

    pad_tx_t tx = PAD_TX_NONE;
    if (c->stop_now_at && now >= c->stop_now_at) {
        c->stop_now_at = 0;
        tx = PAD_TX_STOP;
    } else if (now < c->next_tx_at) {
        return PAD_TX_NONE;
    } else if (c->queued > 0) {
        tx = c->queue[0];
        c->queued--;
        memmove(c->queue, c->queue + 1, sizeof(c->queue[0]) * (size_t)c->queued);
    } else if (c->pending_speed >= 0) {
        tx = PAD_TX_SPEED;
    } else if (c->last_poll_at == 0 || now - c->last_poll_at >= POLL_MS) {
        tx = PAD_TX_POLL;
    }

    int gap = GAP_MS;
    switch (tx) {
    case PAD_TX_NONE:  return PAD_TX_NONE;
    case PAD_TX_POLL:  pad_frame(out, PAD_CMD_STATUS, 0); c->last_poll_at = now; gap = POLL_GAP_MS; break;
    case PAD_TX_MODE:  pad_frame(out, PAD_CMD_MODE, PAD_MODE_MANUAL); gap = MODE_GAP_MS; break;
    case PAD_TX_START:
    case PAD_TX_PAUSE: pad_frame(out, PAD_CMD_START, 1); break;
    case PAD_TX_STOP:  pad_frame(out, PAD_CMD_SPEED, 0); break;
    case PAD_TX_SPEED:
        pad_frame(out, PAD_CMD_SPEED, (uint8_t)c->pending_speed);
        c->pending_speed = -1;
        c->last_speed_cmd_at = now;
        break;
    }
    c->next_tx_at = now + gap;
    c->last_tx = tx;
    return tx;
}

void pad_ctl_tx_failed(pad_ctl_t *c, int64_t now)
{
    if (c->last_tx == PAD_TX_STOP) {
        c->stop_now_at = now + STOP_RETRY_MS;
    } else if (c->last_tx == PAD_TX_SPEED && c->pending_speed < 0 && !c->stopping_since) {
        c->pending_speed = c->target;
    } else if (c->last_tx == PAD_TX_MODE || c->last_tx == PAD_TX_START) {
        clear_pending(c);                   // not started; the user can try again
    }
}
