/*
 * nwr_warmup_logic — the Comfort warm-up watcher's decisions.
 *
 * Plain C, no D-Bus and no target, so the timing and threshold rules are
 * unit-tested on the host. The service feeds it the setting, the vehicle
 * signals (coolant, outside, engine speed) and the climate state, then acts on
 * the OFF / RECIRC / AUTO action it returns:
 *
 *   cold engine + the cabin asking for heat -> press the climate OFF, then
 *   switch the air inlet to recirculation; when the coolant is warm -> AUTO.
 *
 * Safety rules: one action per engine run, respect a driver's change after a
 * settle delay, hand the climate back to AUTO if it stays engaged too long, and
 * do nothing at all when a temperature is unknown or implausible.
 */

#ifndef NWR_WARMUP_LOGIC_H
#define NWR_WARMUP_LOGIC_H

#include <stdbool.h>
#include <stdint.h>

/* Vehicle signal ids on this firmware (NAC Wave 2, 21.08.87.32). */
#define NWR_WARMUP_SIGNAL_COOLANT 0x148  /* SIG_ID_TEAU                    */
#define NWR_WARMUP_SIGNAL_OUTSIDE 0x14a  /* SIG_ID_T_EXT_FILT              */
#define NWR_WARMUP_SIGNAL_RPM 0x127      /* SIG_ID_REGIME_MOTEUR           */
#define NWR_WARMUP_SIGNAL_SETPOINT_LEFT 0x215  /* SIG_ID_VAL_CONS_TEMP_AVG  */
#define NWR_WARMUP_SIGNAL_SETPOINT_RIGHT 0x217 /* SIG_ID_VAL_CONS_TEMP_AVD  */

/* Climate presses, momentary, one short pulse each. */
#define NWR_WARMUP_SIGNAL_OFF 0x51    /* SIG_ID_DMD_PUSH_OFF   */
#define NWR_WARMUP_SIGNAL_RECIRC 0x41 /* SIG_ID_DMD_ENTREE_AIR */
#define NWR_WARMUP_SIGNAL_AUTO 0x45   /* SIG_ID_DMD_AUTO       */

/* Encodings. The coolant and the outside temperature are plain offset
 * encodings; the outside one is a half-degree (see the design notes). */
#define NWR_WARMUP_COOLANT_OFFSET_C 40
#define NWR_WARMUP_OUTSIDE_SHIFT 1
#define NWR_WARMUP_OUTSIDE_OFFSET_C 40

/* Thresholds. */
#define NWR_WARMUP_WARM_C 45  /* coolant warm enough to blow warm air */
#define NWR_WARMUP_DELTA_C 8  /* setpoint must be this much above outside */
#define NWR_WARMUP_OUTSIDE_MAX_C 10 /* fallback used when the setpoint is unknown */

/* Plausibility windows: outside them the value is treated as unknown. */
#define NWR_WARMUP_COOLANT_MIN_C (-40)
#define NWR_WARMUP_COOLANT_MAX_C 150
#define NWR_WARMUP_OUTSIDE_MIN_C (-60)
#define NWR_WARMUP_OUTSIDE_MAX_ABS_C 80
#define NWR_WARMUP_SETPOINT_MIN_C (-40)
#define NWR_WARMUP_SETPOINT_MAX_C 100

/* Timing. */
#define NWR_WARMUP_ENGAGE_GAP_MS 1500u    /* between the OFF and the recirculation */
#define NWR_WARMUP_SETTLE_MS 15000u       /* ignore a driver change before this */
#define NWR_WARMUP_MAX_ENGAGED_MS 1200000u /* 20 min: hand back AUTO after this */
#define NWR_WARMUP_NO_DEADLINE UINT64_MAX

typedef enum {
    NWR_WARMUP_ACTION_NONE = 0,
    NWR_WARMUP_ACTION_OFF,    /* setSignals: SIG_ID_DMD_PUSH_OFF */
    NWR_WARMUP_ACTION_RECIRC, /* setSignals: SIG_ID_DMD_ENTREE_AIR */
    NWR_WARMUP_ACTION_AUTO    /* setSignals: SIG_ID_DMD_AUTO */
} NwrWarmupAction;

typedef enum {
    NWR_WARMUP_PHASE_IDLE = 0, /* watching for a cold start */
    NWR_WARMUP_PHASE_ENGAGING, /* OFF sent, waiting to send RECIRC */
    NWR_WARMUP_PHASE_ENGAGED   /* OFF + recirculation sent, waiting for warm */
} NwrWarmupPhase;

typedef struct NwrWarmupLogic {
    bool enabled;
    bool engine_on;

    bool coolant_known;
    int coolant_c;

    bool outside_known;
    int outside_c;

    bool setpoint_known;
    int setpoint_c;

    bool blower_known;
    int blower_level; /* 0 = off */

    bool recirc_known;
    bool recirc_on;

    NwrWarmupPhase phase;
    bool acted_this_run;
    uint64_t gap_deadline_ms;
    uint64_t settle_deadline_ms;
    uint64_t cap_deadline_ms;
} NwrWarmupLogic;

/* Starts idle, disarmed. Set the inputs, then step(). */
void nwr_warmup_logic_init(NwrWarmupLogic *logic);

void nwr_warmup_logic_set_enabled(NwrWarmupLogic *logic, bool enabled);

/* Engine running. Stopping the engine clears the once-per-run latch, so a new
 * cold start can engage again. Call step() afterwards. */
void nwr_warmup_logic_set_engine(NwrWarmupLogic *logic, bool running);

/* Raw sensors, already converted to whole degrees where a scale is known, with
 * a "known" flag that is false for a missing or implausible value. */
void nwr_warmup_logic_set_coolant(NwrWarmupLogic *logic, bool known, int celsius);
void nwr_warmup_logic_set_outside(NwrWarmupLogic *logic, bool known, int celsius);
void nwr_warmup_logic_set_setpoint(NwrWarmupLogic *logic, bool known, int celsius);

/* Current climate state, best effort; used only to notice a driver's change. */
void nwr_warmup_logic_set_climate(NwrWarmupLogic *logic, bool blower_known,
                                  int blower_level, bool recirc_known,
                                  bool recirc_on);

/* Advances the state machine and returns at most one action to send now. */
NwrWarmupAction nwr_warmup_logic_step(NwrWarmupLogic *logic, uint64_t now_ms);

/* When step() next has something to do, or NWR_WARMUP_NO_DEADLINE. */
uint64_t nwr_warmup_logic_deadline_ms(const NwrWarmupLogic *logic, uint64_t now_ms);

/* Whether a vehicle-signal connection is useful right now. */
bool nwr_warmup_logic_wants_connection(const NwrWarmupLogic *logic);

/* Helpers the service shares, so the encodings live in one place. */
int nwr_warmup_coolant_c(int raw);
int nwr_warmup_outside_c(int raw);
bool nwr_warmup_coolant_plausible(int celsius);
bool nwr_warmup_outside_plausible(int celsius);
bool nwr_warmup_setpoint_plausible(int celsius);

#endif /* NWR_WARMUP_LOGIC_H */
