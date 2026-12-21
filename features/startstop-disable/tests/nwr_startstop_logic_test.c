/*
 * nwr_startstop_logic_test — the Start-Stop watcher's decisions, on the host.
 * No D-Bus, no target.
 *
 *     cc -std=c11 -Wall -Wextra -O2 \
 *       features/startstop-disable/src/service/nwr_startstop_logic.c \
 *       features/startstop-disable/tests/nwr_startstop_logic_test.c \
 *       -o /tmp/nwr_startstop_logic_test && /tmp/nwr_startstop_logic_test
 */

#include "../src/service/nwr_startstop_logic.h"

#include <stdio.h>

static int failures = 0;
static int checks = 0;

static void check(bool condition, const char *what) {
    ++checks;
    if (!condition) {
        ++failures;
        printf("FAIL  %s\n", what);
    }
}

static NwrSttLogic armed(uint64_t now) {
    NwrSttLogic logic;
    nwr_stt_logic_init(&logic, 0, 0);
    nwr_stt_logic_set_enabled(&logic, true, now);
    return logic;
}

static void test_disabled_ignores_status(void) {
    NwrSttLogic logic;
    nwr_stt_logic_init(&logic, 1000, 500);
    check(!nwr_stt_logic_wants_connection(&logic, 2000),
          "disabled: does not want a connection");
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_ON, 2000);
    check(nwr_stt_logic_step(&logic, 2000) == NWR_STT_ACTION_NONE,
          "disabled: status ON does not press");
    check(nwr_stt_logic_step(&logic, 99999) == NWR_STT_ACTION_NONE,
          "disabled: never acts later");
    check(nwr_stt_logic_deadline_ms(&logic, 99999) == NWR_STT_NO_DEADLINE,
          "disabled: no deadline");
}

static void test_grace_period(void) {
    NwrSttLogic logic;
    nwr_stt_logic_init(&logic, 1000, 500);
    nwr_stt_logic_set_enabled(&logic, true, 1000);
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_ON, 1000);
    check(!nwr_stt_logic_wants_connection(&logic, 1499),
          "grace: no connection before it ends");
    check(nwr_stt_logic_step(&logic, 1499) == NWR_STT_ACTION_NONE,
          "grace: does not press before it ends");
    check(nwr_stt_logic_wants_connection(&logic, 1500),
          "grace: connection wanted when it ends");
    check(nwr_stt_logic_step(&logic, 1500) == NWR_STT_ACTION_PRESS,
          "grace: presses after it ends");
    check(nwr_stt_logic_deadline_ms(&logic, 1500) ==
              1500 + NWR_STT_PRESS_MS,
          "grace: release deadline is the press duration");
}

static void test_press_release_and_success(void) {
    NwrSttLogic logic = armed(0);
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_ON, 0);
    check(nwr_stt_logic_step(&logic, 0) == NWR_STT_ACTION_PRESS,
          "on: first step presses");
    check(nwr_stt_logic_step(&logic, 0) == NWR_STT_ACTION_NONE,
          "on: press is not repeated while held");
    check(nwr_stt_logic_step(&logic, NWR_STT_PRESS_MS - 1) ==
              NWR_STT_ACTION_NONE,
          "on: release waits for the hold duration");
    check(nwr_stt_logic_step(&logic, NWR_STT_PRESS_MS) ==
              NWR_STT_ACTION_RELEASE,
          "on: release after the hold duration");
    check(nwr_stt_logic_step(&logic, NWR_STT_PRESS_MS) ==
              NWR_STT_ACTION_NONE,
          "on: release is sent once");
    check(nwr_stt_logic_deadline_ms(&logic, NWR_STT_PRESS_MS) ==
              NWR_STT_PRESS_MS + NWR_STT_FEEDBACK_MS,
          "on: feedback deadline follows release");

    /* A duplicate ON notification while feedback is pending changes nothing. */
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_ON,
                             NWR_STT_PRESS_MS + 100);
    check(nwr_stt_logic_step(&logic, NWR_STT_PRESS_MS + 100) ==
              NWR_STT_ACTION_NONE,
          "on: duplicate ON during feedback is ignored");

    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_OFF,
                             NWR_STT_PRESS_MS + 200);
    check(nwr_stt_logic_step(&logic, NWR_STT_PRESS_MS + 200) ==
              NWR_STT_ACTION_NONE,
          "on: OFF feedback stops the loop");
    check(nwr_stt_logic_deadline_ms(&logic, NWR_STT_PRESS_MS + 200) ==
              NWR_STT_NO_DEADLINE,
          "on: no deadline after OFF feedback");

    /* A later user/vehicle re-enable is caught again. */
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_ON,
                             NWR_STT_PRESS_MS + 1000);
    check(nwr_stt_logic_step(&logic, NWR_STT_PRESS_MS + 1000) ==
              NWR_STT_ACTION_PRESS,
          "re-enable: a fresh ON presses again");
}

static void test_feedback_retry_and_backoff(void) {
    NwrSttLogic logic = armed(0);
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_ON, 0);

    check(nwr_stt_logic_step(&logic, 0) == NWR_STT_ACTION_PRESS,
          "retry: attempt 1 press");
    check(nwr_stt_logic_step(&logic, NWR_STT_PRESS_MS) ==
              NWR_STT_ACTION_RELEASE,
          "retry: attempt 1 release");

    uint64_t t = NWR_STT_PRESS_MS + NWR_STT_FEEDBACK_MS;
    check(nwr_stt_logic_step(&logic, t - 1) == NWR_STT_ACTION_NONE,
          "retry: waits for feedback timeout");
    check(nwr_stt_logic_step(&logic, t) == NWR_STT_ACTION_NONE,
          "retry: timeout starts the retry pause");
    check(nwr_stt_logic_deadline_ms(&logic, t) == t + NWR_STT_RETRY_MS,
          "retry: deadline is retry pause");
    t += NWR_STT_RETRY_MS;
    check(nwr_stt_logic_step(&logic, t) == NWR_STT_ACTION_PRESS,
          "retry: attempt 2 press");
    t += NWR_STT_PRESS_MS;
    check(nwr_stt_logic_step(&logic, t) == NWR_STT_ACTION_RELEASE,
          "retry: attempt 2 release");
    t += NWR_STT_FEEDBACK_MS;
    check(nwr_stt_logic_step(&logic, t) == NWR_STT_ACTION_NONE,
          "retry: attempt 2 feedback timeout");
    t += NWR_STT_RETRY_MS;
    check(nwr_stt_logic_step(&logic, t) == NWR_STT_ACTION_PRESS,
          "retry: attempt 3 press");
    t += NWR_STT_PRESS_MS;
    check(nwr_stt_logic_step(&logic, t) == NWR_STT_ACTION_RELEASE,
          "retry: attempt 3 release");
    t += NWR_STT_FEEDBACK_MS;
    check(nwr_stt_logic_step(&logic, t) == NWR_STT_ACTION_NONE,
          "retry: burst ends in backoff");
    check(nwr_stt_logic_deadline_ms(&logic, t) == t + NWR_STT_BACKOFF_MS,
          "retry: backoff deadline is long");
    check(nwr_stt_logic_step(&logic, t + NWR_STT_BACKOFF_MS - 1) ==
              NWR_STT_ACTION_NONE,
          "retry: nothing during backoff");
    t += NWR_STT_BACKOFF_MS;
    check(nwr_stt_logic_step(&logic, t) == NWR_STT_ACTION_PRESS,
          "retry: fresh burst after backoff");
    check(nwr_stt_logic_step(&logic, t + NWR_STT_PRESS_MS) ==
              NWR_STT_ACTION_RELEASE,
          "retry: fresh burst still releases");
}

static void test_off_cancels_retry_and_unknown_statuses_do_nothing(void) {
    NwrSttLogic logic = armed(0);

    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_BLINKING, 0);
    check(nwr_stt_logic_step(&logic, 0) == NWR_STT_ACTION_NONE,
          "blinking: no press");
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_INVALID, 0);
    check(nwr_stt_logic_step(&logic, 0) == NWR_STT_ACTION_NONE,
          "invalid: no press");

    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_ON, 0);
    check(nwr_stt_logic_step(&logic, 0) == NWR_STT_ACTION_PRESS,
          "retry-cancel: starts press");
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_BLINKING, 50);
    check(nwr_stt_logic_step(&logic, 50) == NWR_STT_ACTION_NONE,
          "retry-cancel: keeps holding the press");
    check(nwr_stt_logic_step(&logic, NWR_STT_PRESS_MS) ==
              NWR_STT_ACTION_RELEASE,
          "retry-cancel: still releases the button");
    check(nwr_stt_logic_deadline_ms(&logic, NWR_STT_PRESS_MS) ==
              NWR_STT_NO_DEADLINE,
          "retry-cancel: non-ON status ends the loop after release");

    /* The callback during a feedback pause also cancels the retry. */
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_ON, 1000);
    check(nwr_stt_logic_step(&logic, 1000) == NWR_STT_ACTION_PRESS,
          "edit: starts another press");
    uint64_t t = 1000 + NWR_STT_PRESS_MS;
    check(nwr_stt_logic_step(&logic, t) == NWR_STT_ACTION_RELEASE,
          "edit: releases");
    t += NWR_STT_FEEDBACK_MS;
    check(nwr_stt_logic_step(&logic, t) == NWR_STT_ACTION_NONE,
          "edit: waits the retry pause");
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_OFF, t + 1);
    check(nwr_stt_logic_step(&logic, t + 1) == NWR_STT_ACTION_NONE,
          "edit: OFF cancels retry");
    check(nwr_stt_logic_deadline_ms(&logic, t + 1) == NWR_STT_NO_DEADLINE,
          "edit: no deadline after OFF cancels retry");
    check(nwr_stt_logic_step(&logic, t + NWR_STT_RETRY_MS + 100) ==
              NWR_STT_ACTION_NONE,
          "edit: canceled retry never presses");
}

static void test_off_while_pressed_releases(void) {
    NwrSttLogic logic = armed(0);
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_ON, 0);
    check(nwr_stt_logic_step(&logic, 0) == NWR_STT_ACTION_PRESS,
          "disable-midpress: pressed");
    nwr_stt_logic_set_enabled(&logic, false, 50);
    check(nwr_stt_logic_step(&logic, 50) == NWR_STT_ACTION_RELEASE,
          "disable-midpress: immediate release");
    check(nwr_stt_logic_step(&logic, 60) == NWR_STT_ACTION_NONE,
          "disable-midpress: release only once");
    check(!nwr_stt_logic_wants_connection(&logic, 100000),
          "disable-midpress: connection no longer wanted");

    nwr_stt_logic_set_enabled(&logic, true, 100000);
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_ON, 100000);
    check(nwr_stt_logic_wants_connection(&logic, 100000),
          "re-enable: connection wanted again");
    check(nwr_stt_logic_step(&logic, 100000) == NWR_STT_ACTION_PRESS,
          "re-enable: checks the current ON state again");

    /* Turning the setting off during a retry pause clears the pause. */
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_ON, 100200);
    check(nwr_stt_logic_step(&logic, 100200) == NWR_STT_ACTION_RELEASE,
          "re-enable: release");
    uint64_t t = 100200 + NWR_STT_FEEDBACK_MS;
    check(nwr_stt_logic_step(&logic, t) == NWR_STT_ACTION_NONE,
          "re-enable: enters retry pause");
    nwr_stt_logic_set_enabled(&logic, false, t + 1);
    check(nwr_stt_logic_step(&logic, t + 1) == NWR_STT_ACTION_NONE,
          "re-enable: disabling clears pause");
    nwr_stt_logic_set_enabled(&logic, true, t + 2);
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_ON, t + 2);
    check(nwr_stt_logic_step(&logic, t + 2) == NWR_STT_ACTION_PRESS,
          "re-enable: fresh state starts fresh burst");
}

static void test_connection_loss(void) {
    NwrSttLogic logic = armed(0);
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_ON, 0);
    check(nwr_stt_logic_step(&logic, 0) == NWR_STT_ACTION_PRESS,
          "connection-loss: pressed");
    nwr_stt_logic_set_status_unknown(&logic, 50);
    check(nwr_stt_logic_step(&logic, 50) == NWR_STT_ACTION_NONE,
          "connection-loss: abandoned press has no release from logic");
    check(!nwr_stt_logic_wants_connection(&logic, 50) == false,
          "connection-loss: still wants a connection while enabled");
    check(nwr_stt_logic_step(&logic, 100000) == NWR_STT_ACTION_NONE,
          "connection-loss: nothing until a fresh status arrives");
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_ON, 100000);
    check(nwr_stt_logic_step(&logic, 100000) == NWR_STT_ACTION_PRESS,
          "connection-loss: fresh ON after status unknown starts over");
}

static void test_bad_raw_value_ignored(void) {
    NwrSttLogic logic = armed(0);
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_OFF, 0);
    nwr_stt_logic_set_status(&logic, 99, 1);
    check(nwr_stt_logic_step(&logic, 1) == NWR_STT_ACTION_NONE,
          "bad raw value: ignored, no press");
    nwr_stt_logic_set_status(&logic, -1, 2);
    check(nwr_stt_logic_step(&logic, 2) == NWR_STT_ACTION_NONE,
          "negative raw value: ignored, no press");
}

static void test_off_while_waiting_for_grace(void) {
    NwrSttLogic logic;
    nwr_stt_logic_init(&logic, 0, NWR_STT_GRACE_MS);
    nwr_stt_logic_set_enabled(&logic, true, 0);
    nwr_stt_logic_set_status(&logic, NWR_STT_STATUS_ON, 0);
    check(nwr_stt_logic_step(&logic, NWR_STT_GRACE_MS - 1) ==
              NWR_STT_ACTION_NONE,
          "grace-off: nothing before grace");
    nwr_stt_logic_set_enabled(&logic, false, NWR_STT_GRACE_MS - 1);
    check(nwr_stt_logic_step(&logic, NWR_STT_GRACE_MS - 1) ==
              NWR_STT_ACTION_NONE,
          "grace-off: disabled before grace does nothing");
    check(!nwr_stt_logic_wants_connection(&logic, NWR_STT_GRACE_MS),
          "grace-off: no connection after grace");
}

int main(void) {
    test_disabled_ignores_status();
    test_grace_period();
    test_press_release_and_success();
    test_feedback_retry_and_backoff();
    test_off_cancels_retry_and_unknown_statuses_do_nothing();
    test_off_while_pressed_releases();
    test_connection_loss();
    test_bad_raw_value_ignored();
    test_off_while_waiting_for_grace();

    printf("%d checks, %d failed\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
