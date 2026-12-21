/*
 * nwr_warmup_logic_test — the Comfort warm-up rules, on the host.
 *
 *     cc -std=c11 -Wall -Wextra -Werror -O2 \
 *       features/comfort-warmup/src/service/nwr_warmup_logic.c \
 *       features/comfort-warmup/tests/nwr_warmup_logic_test.c \
 *       -o /tmp/nwr_warmup_logic_test && /tmp/nwr_warmup_logic_test
 */

#include "../src/service/nwr_warmup_logic.h"

#include <stdio.h>

static int checks = 0;
static int failures = 0;

static void check(bool condition, const char *what) {
    ++checks;
    if (!condition) {
        ++failures;
        printf("FAIL  %s\n", what);
    }
}

/* A warm German winter: outside just below freezing, cabin set to 22. */
static void arm_cold(NwrWarmupLogic *logic, uint64_t now_ms) {
    nwr_warmup_logic_set_enabled(logic, true);
    nwr_warmup_logic_set_engine(logic, true);
    nwr_warmup_logic_set_coolant(logic, true, 5);
    nwr_warmup_logic_set_outside(logic, true, -2);
    nwr_warmup_logic_set_setpoint(logic, true, 22);
    nwr_warmup_logic_set_climate(logic, false, 0, false, false);
    (void)now_ms;
}

int main(void) {
    NwrWarmupLogic logic;

    /* Disarmed at rest: nothing ever happens. */
    nwr_warmup_logic_init(&logic);
    check(nwr_warmup_logic_step(&logic, 0) == NWR_WARMUP_ACTION_NONE,
          "a disarmed watcher does nothing");
    check(!nwr_warmup_logic_wants_connection(&logic),
          "a disarmed watcher does not want the signal connection");

    /* Enabled but the engine is off: still nothing, no connection. */
    nwr_warmup_logic_set_enabled(&logic, true);
    check(nwr_warmup_logic_step(&logic, 0) == NWR_WARMUP_ACTION_NONE,
          "no action while the engine is off");
    check(nwr_warmup_logic_wants_connection(&logic),
          "an armed watcher wants the signal connection");

    /* The whole cold-start path. */
    nwr_warmup_logic_init(&logic);
    arm_cold(&logic, 0);
    check(nwr_warmup_logic_step(&logic, 1000) == NWR_WARMUP_ACTION_OFF,
          "a cold engine with the cabin set warm presses the climate OFF");
    check(nwr_warmup_logic_step(&logic, 1000 + NWR_WARMUP_ENGAGE_GAP_MS - 1) ==
              NWR_WARMUP_ACTION_NONE,
          "the recirculation waits for the gap");
    check(nwr_warmup_logic_step(&logic, 1000 + NWR_WARMUP_ENGAGE_GAP_MS) ==
              NWR_WARMUP_ACTION_RECIRC,
          "then the air inlet is switched to recirculation");
    check(nwr_warmup_logic_step(&logic, 2000 + NWR_WARMUP_ENGAGE_GAP_MS) ==
              NWR_WARMUP_ACTION_NONE,
          "the watcher then waits");
    check(nwr_warmup_logic_deadline_ms(&logic,
                                       2000 + NWR_WARMUP_ENGAGE_GAP_MS) ==
              1000 + NWR_WARMUP_ENGAGE_GAP_MS + NWR_WARMUP_SETTLE_MS,
          "while engaged the next wake is the settle deadline");

    /* Reaching the warm threshold hands the climate back to AUTO. */
    nwr_warmup_logic_set_coolant(&logic, true, NWR_WARMUP_WARM_C);
    check(nwr_warmup_logic_step(&logic, 2000 + NWR_WARMUP_ENGAGE_GAP_MS) ==
              NWR_WARMUP_ACTION_AUTO,
          "a warm coolant switches the climate back to AUTO");

    /* An already warm engine is left alone. */
    nwr_warmup_logic_init(&logic);
    arm_cold(&logic, 0);
    nwr_warmup_logic_set_coolant(&logic, true, NWR_WARMUP_WARM_C);
    check(nwr_warmup_logic_step(&logic, 0) == NWR_WARMUP_ACTION_NONE,
          "a warm engine is not touched");
    check(nwr_warmup_logic_deadline_ms(&logic, 0) == NWR_WARMUP_NO_DEADLINE,
          "an idle watcher has no deadline");

    /* The cabin not asking for heat: setpoint a little above the outside. */
    nwr_warmup_logic_init(&logic);
    arm_cold(&logic, 0);
    nwr_warmup_logic_set_setpoint(&logic, true, 5);
    check(nwr_warmup_logic_step(&logic, 0) == NWR_WARMUP_ACTION_NONE,
          "a setpoint barely above the outside is not a request for heat");
    nwr_warmup_logic_set_setpoint(&logic, true, 8);
    check(nwr_warmup_logic_step(&logic, 0) == NWR_WARMUP_ACTION_OFF,
          "the delta threshold is inclusive");

    /* Without a setpoint, cold outside is the fallback. */
    nwr_warmup_logic_init(&logic);
    arm_cold(&logic, 0);
    nwr_warmup_logic_set_setpoint(&logic, false, 0);
    nwr_warmup_logic_set_outside(&logic, true, NWR_WARMUP_OUTSIDE_MAX_C);
    check(nwr_warmup_logic_step(&logic, 0) == NWR_WARMUP_ACTION_OFF,
          "the outside fallback engages at its ceiling");
    nwr_warmup_logic_init(&logic);
    arm_cold(&logic, 0);
    nwr_warmup_logic_set_setpoint(&logic, false, 0);
    nwr_warmup_logic_set_outside(&logic, true, NWR_WARMUP_OUTSIDE_MAX_C + 1);
    check(nwr_warmup_logic_step(&logic, 0) == NWR_WARMUP_ACTION_NONE,
          "a warm outside with no setpoint does nothing");

    /* Unknown data: do nothing. */
    nwr_warmup_logic_init(&logic);
    arm_cold(&logic, 0);
    nwr_warmup_logic_set_coolant(&logic, false, 0);
    check(nwr_warmup_logic_step(&logic, 0) == NWR_WARMUP_ACTION_NONE,
          "an unknown coolant does nothing");
    nwr_warmup_logic_init(&logic);
    arm_cold(&logic, 0);
    nwr_warmup_logic_set_outside(&logic, false, 0);
    check(nwr_warmup_logic_step(&logic, 0) == NWR_WARMUP_ACTION_NONE,
          "an unknown outside temperature does nothing");

    /* The driver turns the blower back on after the settle delay. */
    nwr_warmup_logic_init(&logic);
    arm_cold(&logic, 0);
    nwr_warmup_logic_set_climate(&logic, true, 0, true, true);
    check(nwr_warmup_logic_step(&logic, 0) == NWR_WARMUP_ACTION_OFF,
          "the driver's blower state does not stop the first press");
    uint64_t engaged_at = NWR_WARMUP_ENGAGE_GAP_MS;
    check(nwr_warmup_logic_step(&logic, engaged_at) == NWR_WARMUP_ACTION_RECIRC,
          "engagement completes");
    nwr_warmup_logic_set_climate(&logic, true, 4, true, true);
    check(nwr_warmup_logic_step(&logic, engaged_at + NWR_WARMUP_SETTLE_MS - 1) ==
              NWR_WARMUP_ACTION_NONE,
          "a change before the settle point is ignored");
    check(nwr_warmup_logic_step(&logic, engaged_at + NWR_WARMUP_SETTLE_MS) ==
              NWR_WARMUP_ACTION_NONE,
          "the blower back on backs the watcher off silently");
    check(nwr_warmup_logic_step(&logic, engaged_at + NWR_WARMUP_SETTLE_MS + 1) ==
              NWR_WARMUP_ACTION_NONE,
          "it stays off for the rest of the run");
    nwr_warmup_logic_set_coolant(&logic, true, NWR_WARMUP_WARM_C);
    check(nwr_warmup_logic_step(&logic, engaged_at + NWR_WARMUP_SETTLE_MS + 2) ==
              NWR_WARMUP_ACTION_NONE,
          "and does not press AUTO after backing off");

    /* The driver turns the recirculation off: same respect. */
    nwr_warmup_logic_init(&logic);
    arm_cold(&logic, 0);
    nwr_warmup_logic_set_climate(&logic, true, 0, true, true);
    nwr_warmup_logic_step(&logic, 0);
    engaged_at = NWR_WARMUP_ENGAGE_GAP_MS;
    nwr_warmup_logic_step(&logic, engaged_at);
    nwr_warmup_logic_set_climate(&logic, false, 0, true, false);
    check(nwr_warmup_logic_step(&logic, engaged_at + NWR_WARMUP_SETTLE_MS) ==
              NWR_WARMUP_ACTION_NONE,
          "recirculation turned off backs the watcher off");
    check(nwr_warmup_logic_step(&logic, engaged_at + NWR_WARMUP_SETTLE_MS + 1) ==
              NWR_WARMUP_ACTION_NONE,
          "and it does not re-engage in the same run");

    /* Stopping and restarting the engine re-arms the watcher. */
    nwr_warmup_logic_init(&logic);
    arm_cold(&logic, 0);
    nwr_warmup_logic_step(&logic, 0);
    nwr_warmup_logic_step(&logic, NWR_WARMUP_ENGAGE_GAP_MS);
    nwr_warmup_logic_set_coolant(&logic, true, NWR_WARMUP_WARM_C);
    check(nwr_warmup_logic_step(&logic, NWR_WARMUP_ENGAGE_GAP_MS + 1) ==
              NWR_WARMUP_ACTION_AUTO,
          "the run ends with AUTO");
    nwr_warmup_logic_set_engine(&logic, false);
    check(nwr_warmup_logic_step(&logic, NWR_WARMUP_ENGAGE_GAP_MS + 2) ==
              NWR_WARMUP_ACTION_NONE,
          "the engine stopping does nothing");
    nwr_warmup_logic_set_engine(&logic, true);
    nwr_warmup_logic_set_coolant(&logic, true, 5);
    check(nwr_warmup_logic_step(&logic, NWR_WARMUP_ENGAGE_GAP_MS + 3) ==
              NWR_WARMUP_ACTION_OFF,
          "a new cold start engages again");

    /* The setting turned off while engaged hands the climate back. */
    nwr_warmup_logic_init(&logic);
    arm_cold(&logic, 0);
    nwr_warmup_logic_step(&logic, 0);
    nwr_warmup_logic_step(&logic, NWR_WARMUP_ENGAGE_GAP_MS);
    nwr_warmup_logic_set_enabled(&logic, false);
    check(nwr_warmup_logic_step(&logic, NWR_WARMUP_ENGAGE_GAP_MS + 1) ==
              NWR_WARMUP_ACTION_AUTO,
          "turning the setting off while engaged hands the climate back to AUTO");
    check(nwr_warmup_logic_step(&logic, NWR_WARMUP_ENGAGE_GAP_MS + 2) ==
              NWR_WARMUP_ACTION_NONE,
          "and then nothing");
    nwr_warmup_logic_set_enabled(&logic, true);
    check(nwr_warmup_logic_step(&logic, NWR_WARMUP_ENGAGE_GAP_MS + 3) ==
              NWR_WARMUP_ACTION_OFF,
          "turning it back on can engage again");

    /* The long-engagement cap. */
    nwr_warmup_logic_init(&logic);
    arm_cold(&logic, 0);
    nwr_warmup_logic_step(&logic, 0);
    engaged_at = NWR_WARMUP_ENGAGE_GAP_MS;
    nwr_warmup_logic_step(&logic, engaged_at);
    check(nwr_warmup_logic_step(&logic, engaged_at + NWR_WARMUP_MAX_ENGAGED_MS) ==
              NWR_WARMUP_ACTION_AUTO,
          "a stuck engagement hands the climate back after the cap");

    /* The encodings and the plausibility windows. */
    check(nwr_warmup_coolant_c(0x148) == 0x148 - 40,
          "the coolant is the raw value less forty");
    check(nwr_warmup_outside_c(80) == 0,
          "the outside temperature is the raw value shifted and offset");
    check(nwr_warmup_outside_c(0) == -40,
          "the outside temperature bottom is minus forty");
    check(nwr_warmup_coolant_plausible(NWR_WARMUP_WARM_C) &&
              !nwr_warmup_coolant_plausible(NWR_WARMUP_COOLANT_MAX_C + 1),
          "the coolant plausibility window holds");
    check(nwr_warmup_outside_plausible(NWR_WARMUP_OUTSIDE_MIN_C) &&
              !nwr_warmup_outside_plausible(NWR_WARMUP_OUTSIDE_MIN_C - 1),
          "the outside plausibility window holds");
    check(nwr_warmup_setpoint_plausible(22) &&
              !nwr_warmup_setpoint_plausible(NWR_WARMUP_SETPOINT_MAX_C + 1),
          "the setpoint plausibility window holds");

    /* The ids are the ones the unit's own applications use. */
    check(NWR_WARMUP_SIGNAL_COOLANT == 0x148 && NWR_WARMUP_SIGNAL_OUTSIDE == 0x14a &&
              NWR_WARMUP_SIGNAL_RPM == 0x127,
          "the sensor ids are the documented ones");
    check(NWR_WARMUP_SIGNAL_OFF == 0x51 && NWR_WARMUP_SIGNAL_RECIRC == 0x41 &&
              NWR_WARMUP_SIGNAL_AUTO == 0x45,
          "the climate press ids are the documented ones");

    printf("%d checks, %d failed\n", checks, failures);
    return failures == 0 ? 0 : 1;
}
