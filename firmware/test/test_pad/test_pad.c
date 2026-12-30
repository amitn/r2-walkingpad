// Host tests for the protocol and the control logic: `just test`.
#include <stdio.h>
#include <string.h>
#include <unity.h>

#include "pad_proto.c"
#include "pad_ctl.c"

void setUp(void) {}
void tearDown(void) {}

static size_t hex(const char *text, uint8_t *out)
{
    size_t n = 0;
    unsigned v;
    int used;
    while (sscanf(text, " %2x%n", &v, &used) == 1) {
        out[n++] = (uint8_t)v;
        text += used;
    }
    return n;
}

// ---- protocol. The packets were captured from a KS-SC-BLR2C. ----

#define RUNNING   "f8 a2 01 28 01 00 01 f0 00 00 55 00 02 36 28 00 00 00 72 fd"
#define IDLE      "f8 a2 00 00 01 00 01 e6 00 00 54 00 02 2a 00 00 00 00 0a fd"
#define COUNTDOWN "f8 a2 09 00 01 00 01 e6 00 00 54 00 02 2a 00 00 00 00 13 fd"

static pad_proto_t  proto;
static pad_status_t st;

static int rx(const char *text)
{
    uint8_t buf[64];
    size_t n = hex(text, buf);
    return pad_proto_rx(&proto, buf, n, &st);
}

static void check_frame(const char *want, uint8_t cmd, uint8_t value)
{
    uint8_t w[8], f[PAD_FRAME_LEN];
    TEST_ASSERT_EQUAL_UINT(PAD_FRAME_LEN, hex(want, w));
    pad_frame(f, cmd, value);
    TEST_ASSERT_EQUAL_HEX8_ARRAY(w, f, PAD_FRAME_LEN);
}

static void test_frames_match_the_app(void)
{
    check_frame("f7 a2 00 00 a2 fd", PAD_CMD_STATUS, 0);
    check_frame("f7 a2 04 01 a7 fd", PAD_CMD_START, 1);
    check_frame("f7 a2 02 01 a5 fd", PAD_CMD_MODE, PAD_MODE_MANUAL);
    check_frame("f7 a2 01 00 a3 fd", PAD_CMD_SPEED, 0);
    check_frame("f7 a2 01 1e c1 fd", PAD_CMD_SPEED, 30);
    check_frame("f7 a2 01 78 1b fd", PAD_CMD_SPEED, 120);   // the checksum wraps
}

static void test_parses_captured_status(void)
{
    memset(&proto, 0, sizeof(proto));
    TEST_ASSERT_EQUAL(PAD_RX_STATUS, rx(RUNNING));
    TEST_ASSERT_EQUAL(PAD_BELT_RUNNING, st.belt);
    TEST_ASSERT_EQUAL(40, st.speed);
    TEST_ASSERT_EQUAL(PAD_MODE_MANUAL, st.mode);
    TEST_ASSERT_EQUAL(496, st.time_s);
    TEST_ASSERT_EQUAL(850, st.distance_m);
    TEST_ASSERT_EQUAL(566, st.steps);
    rx(IDLE);
    TEST_ASSERT_EQUAL(PAD_BELT_IDLE, st.belt);
    rx(COUNTDOWN);
    TEST_ASSERT_EQUAL(PAD_BELT_STARTING, st.belt);
    rx("f8 a2 05 00 02 00 00 00 00 00 00 00 00 00 00 00 00 00 00 fd");
    TEST_ASSERT_EQUAL(PAD_BELT_STANDBY, st.belt);
}

static void test_push_updates_only_the_speed_of_a_running_belt(void)
{
    memset(&proto, 0, sizeof(proto));
    TEST_ASSERT_EQUAL(0, rx("f8 b2 02 0c 08 c8 fd"));       // nothing known yet
    rx(COUNTDOWN);
    TEST_ASSERT_EQUAL(0, rx("f8 b2 02 0c 08 c8 fd"));
    rx(RUNNING);
    TEST_ASSERT_EQUAL(PAD_RX_STATUS, rx("f8 b2 02 0c 27 e7 fd"));
    TEST_ASSERT_EQUAL(39, st.speed);
    TEST_ASSERT_EQUAL(566, st.steps);
    TEST_ASSERT_EQUAL(0, rx("f8 b2 02 0c 00 c0 fd"));       // never a stop
    // A status reply cut off by the push before it.
    TEST_ASSERT_EQUAL(PAD_RX_STATUS, rx("f8 b2 02 0c 1e de fd f8 a2 01 1e 01 00 01 e7 00 00 54 00 02"));
    TEST_ASSERT_EQUAL(30, st.speed);
}

static void test_routine_and_odd_messages(void)
{
    memset(&proto, 0, sizeof(proto));
    rx(RUNNING);
    TEST_ASSERT_EQUAL(0, rx("f8 b2 03 0d 01 e8 ab fd"));
    TEST_ASSERT_EQUAL(0, rx("f8 b2 08 0d 01 f2 0a 02 3a 0e 48 56 fd"));
    TEST_ASSERT_EQUAL(0, rx("f8 b2 07 02 00 55 0b 00 15 87 b7 fd f8 b2 05 0a 02 32 0e 33"));
    const char *odd[] = { "f8 b2 04 09 01 0c 04 d0 fd", "f8 b2 02 0c 27 e8 fd", "f8 b2 02 0c", "f8 b2",
                          "f8 b2 00 b2 fd", "f8 b2 ff 0c 27", "f8 a7 00 00 fd", "f8", "" };
    for (size_t i = 0; i < sizeof(odd) / sizeof(odd[0]); i++) TEST_ASSERT_EQUAL_MESSAGE(PAD_RX_ODD, rx(odd[i]), odd[i]);
}

// ---- controller, against a simulated pad ----

static struct {
    int     state;              // 0 idle, 5 standby, 6..9 countdown, 1 running
    int     mode, speed, want;
    int     cap;                // highest speed it accepts, 0 = no limit
    bool    deaf_to_stop;       // ignores speed 0, but not the pause toggle
    bool    stop_ignored_in_countdown;
    bool    mute;               // sends nothing
    int     drop_speed;         // how many speed commands to lose
    int64_t next_step;
    int     toggles;            // start/pause commands received
    int     max_speed;
} pad;

static pad_ctl_t c;
static int64_t   now;
static int       sent[8];       // by pad_tx_t
static bool      fail_writes;

static void pad_receive(const uint8_t *f)
{
    if (f[2] == PAD_CMD_MODE) { pad.mode = f[3]; if (pad.state == 5) pad.state = 0; }
    if (f[2] == PAD_CMD_START && pad.mode == PAD_MODE_MANUAL) {
        pad.toggles++;
        if (pad.state == 0)      { pad.state = 9; pad.next_step = now + 1000; }
        else if (pad.state == 1) pad.want = 0;
    }
    if (f[2] == PAD_CMD_SPEED) {
        if (f[3] == 0) {
            if (pad.deaf_to_stop) return;
            if (pad.state >= 6) { if (!pad.stop_ignored_in_countdown) pad.state = 0; return; }
            pad.want = 0;
        } else if (pad.state == 1) {
            if (pad.drop_speed > 0) { pad.drop_speed--; return; }
            pad.want = pad.cap && f[3] > pad.cap ? pad.cap : f[3];
        }
    }
    if (f[2] == PAD_CMD_STATUS && !pad.mute) {
        uint8_t r[20] = { 0xf8, 0xa2, (uint8_t)pad.state, (uint8_t)pad.speed, (uint8_t)pad.mode };
        r[19] = 0xfd;
        pad_ctl_rx(&c, r, sizeof(r), now);
    }
}

static void pad_step(void)
{
    if (pad.state >= 6 && now >= pad.next_step) {
        pad.next_step = now + 1000;
        if (pad.state == 6) { pad.state = 1; pad.speed = 8; pad.want = 20; }
        else pad.state--;
    } else if (pad.state == 1 && now >= pad.next_step) {
        pad.next_step = now + 100;
        if (pad.speed < pad.want) pad.speed++;
        if (pad.speed > pad.want) pad.speed--;
        if (pad.speed == 0) pad.state = 0;
    }
    if (pad.speed > pad.max_speed) pad.max_speed = pad.speed;
}

static void run(int64_t ms)
{
    for (int64_t end = now + ms; now < end; now += 10) {
        pad_step();
        uint8_t f[PAD_FRAME_LEN];
        pad_tx_t tx = pad_ctl_next(&c, now, f);
        if (tx == PAD_TX_NONE) continue;
        if (fail_writes) { pad_ctl_tx_failed(&c, now); continue; }
        sent[tx]++;
        pad_receive(f);
    }
}

static void setup_link(int target)
{
    memset(&pad, 0, sizeof(pad));
    memset(sent, 0, sizeof(sent));
    fail_writes = false;
    pad.mode = PAD_MODE_MANUAL;
    now = 1000;
    pad_ctl_init(&c, target);
    pad_ctl_link_up(&c, now);
    run(1500);
}

static void start_and_settle(int target)
{
    setup_link(target);
    TEST_ASSERT_TRUE(pad_ctl_start(&c, now));
    run(15000);
    TEST_ASSERT_EQUAL(target, pad.speed);
    TEST_ASSERT_EQUAL(1, pad.toggles);
}

static void test_start_brings_the_belt_to_the_target(void)
{
    start_and_settle(35);
    TEST_ASSERT_TRUE(pad_ctl_active(&c));
    TEST_ASSERT_FALSE(pad_ctl_starting(&c));
    TEST_ASSERT_EQUAL(1, sent[PAD_TX_SPEED]);
}

static void test_start_from_standby_switches_to_manual(void)
{
    setup_link(20);
    pad.state = 5;
    pad.mode = PAD_MODE_STANDBY;
    run(1500);
    TEST_ASSERT_TRUE(pad_ctl_start(&c, now));
    run(12000);
    TEST_ASSERT_EQUAL(1, sent[PAD_TX_MODE]);
    TEST_ASSERT_EQUAL(20, pad.speed);
}

static void test_start_is_refused_when_it_could_pause_or_surprise(void)
{
    setup_link(20);
    TEST_ASSERT_TRUE(pad_ctl_start(&c, now));
    TEST_ASSERT_FALSE(pad_ctl_start(&c, now + 100));        // double press
    run(12000);
    TEST_ASSERT_FALSE(pad_ctl_start(&c, now));              // already running
    pad_ctl_stop(&c, now);
    run(500);
    TEST_ASSERT_FALSE(pad_ctl_start(&c, now));              // still slowing
    TEST_ASSERT_EQUAL(1, pad.toggles);

    setup_link(20);
    pad.mute = true;
    run(4000);
    TEST_ASSERT_FALSE(pad_ctl_start(&c, now));              // status too old
    pad_ctl_link_down(&c, now);
    TEST_ASSERT_FALSE(pad_ctl_start(&c, now));
}

static void test_stop_goes_out_at_once(void)
{
    start_and_settle(40);
    pad_ctl_set_target(&c, 60, now);
    run(10);                                                // the speed command has just gone out
    TEST_ASSERT_EQUAL(2, sent[PAD_TX_SPEED]);
    pad_ctl_set_target(&c, 80, now);                        // still waiting for the gap
    pad_ctl_stop(&c, now);
    run(10);
    TEST_ASSERT_EQUAL(1, sent[PAD_TX_STOP]);
    run(12000);
    TEST_ASSERT_EQUAL(0, pad.speed);
    TEST_ASSERT_EQUAL(2, sent[PAD_TX_STOP]);                // repeated after the gap
    TEST_ASSERT_EQUAL(2, sent[PAD_TX_SPEED]);               // the waiting one was dropped
    TEST_ASSERT_EQUAL(0, sent[PAD_TX_PAUSE]);
    TEST_ASSERT_FALSE(pad_ctl_active(&c));
    TEST_ASSERT_TRUE(pad_ctl_can_start(&c, now));
}

static void test_turning_the_knob_while_stopping_sends_nothing(void)
{
    start_and_settle(60);
    pad_ctl_stop(&c, now);
    for (int i = 0; i < 20; i++) { pad_ctl_set_target(&c, c.target + 1, now); run(100); }
    run(10000);
    TEST_ASSERT_EQUAL(0, pad.speed);
    TEST_ASSERT_EQUAL(0, pad.state);
    TEST_ASSERT_EQUAL(1, sent[PAD_TX_SPEED]);
    TEST_ASSERT_EQUAL(80, c.target);
}

static void test_pause_is_used_if_the_stop_is_ignored(void)
{
    start_and_settle(40);
    pad.deaf_to_stop = true;
    pad_ctl_stop(&c, now);
    run(12000);
    TEST_ASSERT_EQUAL(1, sent[PAD_TX_PAUSE]);
    TEST_ASSERT_EQUAL(0, pad.speed);
    TEST_ASSERT_EQUAL(0, pad.state);
}

static void test_pause_is_not_used_without_a_fresh_status(void)
{
    start_and_settle(40);
    pad_ctl_stop(&c, now);
    pad.mute = true;
    run(12000);
    TEST_ASSERT_EQUAL(0, sent[PAD_TX_PAUSE]);
    TEST_ASSERT_EQUAL(0, pad.state);
}

static void test_stop_during_the_countdown(void)
{
    setup_link(50);
    pad_ctl_start(&c, now);
    run(2000);
    TEST_ASSERT_TRUE(pad.state >= 6);
    pad_ctl_stop(&c, now);
    run(15000);
    TEST_ASSERT_EQUAL(0, pad.state);
    TEST_ASSERT_EQUAL(0, pad.max_speed);

    setup_link(50);
    pad.stop_ignored_in_countdown = true;
    pad_ctl_start(&c, now);
    run(2000);
    pad_ctl_stop(&c, now);
    run(15000);
    TEST_ASSERT_EQUAL(0, pad.state);
    TEST_ASSERT_TRUE(pad.max_speed > 0 && pad.max_speed <= 20);     // never went to the target
    TEST_ASSERT_EQUAL(0, sent[PAD_TX_SPEED]);
}

static void test_stop_pressed_while_the_link_is_down(void)
{
    start_and_settle(40);
    pad_ctl_link_down(&c, now);
    TEST_ASSERT_TRUE(c.lost_moving);
    pad_ctl_stop(&c, now);
    TEST_ASSERT_TRUE(pad_ctl_stop_waiting(&c, now));
    run(4000);
    TEST_ASSERT_EQUAL(40, pad.speed);
    pad_ctl_link_up(&c, now);
    run(12000);
    TEST_ASSERT_EQUAL(0, pad.speed);
    TEST_ASSERT_FALSE(c.lost_moving);

    start_and_settle(40);                                   // too long ago: leave the belt alone
    pad_ctl_link_down(&c, now);
    pad_ctl_stop(&c, now);
    run(16000);
    pad_ctl_link_up(&c, now);
    run(5000);
    TEST_ASSERT_EQUAL(40, pad.speed);
}

static void test_link_lost_right_after_stop_sends_it_again(void)
{
    start_and_settle(40);
    fail_writes = true;
    pad_ctl_stop(&c, now);
    run(100);
    TEST_ASSERT_EQUAL(0, sent[PAD_TX_STOP]);
    pad_ctl_link_down(&c, now);
    run(3000);
    fail_writes = false;
    pad_ctl_link_up(&c, now);
    run(12000);
    TEST_ASSERT_EQUAL(0, pad.speed);
}

static void test_failed_writes_are_retried(void)
{
    start_and_settle(40);
    fail_writes = true;
    pad_ctl_set_target(&c, 50, now);
    run(1000);
    fail_writes = false;
    run(5000);
    TEST_ASSERT_EQUAL(50, pad.speed);
    fail_writes = true;
    pad_ctl_stop(&c, now);
    run(300);
    fail_writes = false;
    run(12000);
    TEST_ASSERT_EQUAL(0, pad.speed);

    setup_link(30);
    fail_writes = true;
    pad_ctl_start(&c, now);
    run(100);
    TEST_ASSERT_FALSE(pad_ctl_active(&c));                  // a start is not retried behind your back
    fail_writes = false;
    run(8000);
    TEST_ASSERT_EQUAL(0, pad.state);
}

static void test_reconnecting_never_restarts_the_belt(void)
{
    setup_link(40);
    pad_ctl_start(&c, now);
    pad_ctl_link_down(&c, now);
    run(500);
    pad_ctl_link_up(&c, now);
    run(10000);
    TEST_ASSERT_EQUAL(0, pad.toggles);
    TEST_ASSERT_EQUAL(0, pad.state);
}

static void test_fast_turns_become_few_commands(void)
{
    start_and_settle(20);
    for (int i = 0; i < 30; i++) { pad_ctl_set_target(&c, c.target + 1, now); run(20); }
    run(8000);
    TEST_ASSERT_EQUAL(50, pad.speed);
    TEST_ASSERT_LESS_OR_EQUAL(1 + 3, sent[PAD_TX_SPEED]);
}

static void test_dropped_speed_command_is_repeated_once(void)
{
    start_and_settle(20);
    pad.drop_speed = 1;
    pad_ctl_set_target(&c, 40, now);
    run(15000);
    TEST_ASSERT_EQUAL(40, pad.speed);
}

static void test_target_follows_the_remote_and_the_pads_limit(void)
{
    start_and_settle(30);
    pad.want = 45;                                          // changed with the remote
    run(12000);
    TEST_ASSERT_EQUAL(45, c.target);
    TEST_ASSERT_EQUAL(45, pad.speed);
    pad.cap = 60;
    pad_ctl_set_target(&c, 120, now);
    run(25000);
    TEST_ASSERT_EQUAL(60, c.target);
}

static void test_target_stays_in_range(void)
{
    setup_link(500);
    TEST_ASSERT_EQUAL(PAD_SPEED_MAX, c.target);
    pad_ctl_set_target(&c, -20, now);
    TEST_ASSERT_EQUAL(PAD_SPEED_MIN, c.target);
}

static void test_ignored_start_gives_up(void)
{
    setup_link(30);
    pad_ctl_start(&c, now);
    c.queued = 0;                                           // lost on the way
    run(7000);
    TEST_ASSERT_FALSE(pad_ctl_active(&c));
    TEST_ASSERT_TRUE(pad_ctl_can_start(&c, now));
}

static void test_silent_pad_is_noticed(void)
{
    setup_link(30);
    run(20000);
    TEST_ASSERT_FALSE(pad_ctl_silent(&c, now));
    pad.mute = true;
    run(9000);
    TEST_ASSERT_TRUE(pad_ctl_silent(&c, now));
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(test_frames_match_the_app);
    RUN_TEST(test_parses_captured_status);
    RUN_TEST(test_push_updates_only_the_speed_of_a_running_belt);
    RUN_TEST(test_routine_and_odd_messages);
    RUN_TEST(test_start_brings_the_belt_to_the_target);
    RUN_TEST(test_start_from_standby_switches_to_manual);
    RUN_TEST(test_start_is_refused_when_it_could_pause_or_surprise);
    RUN_TEST(test_stop_goes_out_at_once);
    RUN_TEST(test_turning_the_knob_while_stopping_sends_nothing);
    RUN_TEST(test_pause_is_used_if_the_stop_is_ignored);
    RUN_TEST(test_pause_is_not_used_without_a_fresh_status);
    RUN_TEST(test_stop_during_the_countdown);
    RUN_TEST(test_stop_pressed_while_the_link_is_down);
    RUN_TEST(test_link_lost_right_after_stop_sends_it_again);
    RUN_TEST(test_failed_writes_are_retried);
    RUN_TEST(test_reconnecting_never_restarts_the_belt);
    RUN_TEST(test_fast_turns_become_few_commands);
    RUN_TEST(test_dropped_speed_command_is_repeated_once);
    RUN_TEST(test_target_follows_the_remote_and_the_pads_limit);
    RUN_TEST(test_target_stays_in_range);
    RUN_TEST(test_ignored_start_gives_up);
    RUN_TEST(test_silent_pad_is_noticed);
    return UNITY_END();
}
