/*
 * nwr_warmup_logic — see nwr_warmup_logic.h. Plain arithmetic and state
 * transitions only, so it builds and runs anywhere.
 */

#include "nwr_warmup_logic.h"

#include <stddef.h>

int nwr_warmup_coolant_c(int raw) {
    return raw - NWR_WARMUP_COOLANT_OFFSET_C;
}

int nwr_warmup_outside_c(int raw) {
    return (raw >> NWR_WARMUP_OUTSIDE_SHIFT) - NWR_WARMUP_OUTSIDE_OFFSET_C;
}

bool nwr_warmup_coolant_plausible(int celsius) {
    return celsius >= NWR_WARMUP_COOLANT_MIN_C &&
           celsius <= NWR_WARMUP_COOLANT_MAX_C;
}

bool nwr_warmup_outside_plausible(int celsius) {
    return celsius >= NWR_WARMUP_OUTSIDE_MIN_C &&
           celsius <= NWR_WARMUP_OUTSIDE_MAX_ABS_C;
}

bool nwr_warmup_setpoint_plausible(int celsius) {
    return celsius >= NWR_WARMUP_SETPOINT_MIN_C &&
           celsius <= NWR_WARMUP_SETPOINT_MAX_C;
}

void nwr_warmup_logic_init(NwrWarmupLogic *logic) {
    if (logic == NULL) {
        return;
    }
    logic->enabled = false;
    logic->engine_on = false;
    logic->coolant_known = false;
    logic->coolant_c = 0;
    logic->outside_known = false;
    logic->outside_c = 0;
    logic->setpoint_known = false;
    logic->setpoint_c = 0;
    logic->blower_known = false;
    logic->blower_level = 0;
    logic->recirc_known = false;
    logic->recirc_on = false;
    logic->phase = NWR_WARMUP_PHASE_IDLE;
    logic->acted_this_run = false;
    logic->gap_deadline_ms = NWR_WARMUP_NO_DEADLINE;
    logic->settle_deadline_ms = NWR_WARMUP_NO_DEADLINE;
    logic->cap_deadline_ms = NWR_WARMUP_NO_DEADLINE;
}

void nwr_warmup_logic_set_enabled(NwrWarmupLogic *logic, bool enabled) {
    if (logic == NULL) {
        return;
    }
    logic->enabled = enabled;
}

void nwr_warmup_logic_set_engine(NwrWarmupLogic *logic, bool running) {
    if (logic == NULL) {
        return;
    }
    if (!running) {
        /* A stopped engine ends the run: the latch clears when it starts
         * again. Any engagement goes back through the top of step(). */
        logic->engine_on = false;
        return;
    }
    logic->engine_on = true;
}

void nwr_warmup_logic_set_coolant(NwrWarmupLogic *logic, bool known, int celsius) {
    if (logic == NULL) {
        return;
    }
    logic->coolant_known = known;
    logic->coolant_c = celsius;
}

void nwr_warmup_logic_set_outside(NwrWarmupLogic *logic, bool known, int celsius) {
    if (logic == NULL) {
        return;
    }
    logic->outside_known = known;
    logic->outside_c = celsius;
}

void nwr_warmup_logic_set_setpoint(NwrWarmupLogic *logic, bool known, int celsius) {
    if (logic == NULL) {
        return;
    }
    logic->setpoint_known = known;
    logic->setpoint_c = celsius;
}

void nwr_warmup_logic_set_climate(NwrWarmupLogic *logic, bool blower_known,
                                  int blower_level, bool recirc_known,
                                  bool recirc_on) {
    if (logic == NULL) {
        return;
    }
    logic->blower_known = blower_known;
    logic->blower_level = blower_level;
    logic->recirc_known = recirc_known;
    logic->recirc_on = recirc_on;
}

/* Whether the cabin is asking for heat. With a setpoint it is the comparison
 * the feature is about; without one, "it is cold outside" is the fallback. */
static bool wants_heat(const NwrWarmupLogic *logic) {
    if (logic->setpoint_known && logic->outside_known) {
        return (logic->setpoint_c - logic->outside_c) >= NWR_WARMUP_DELTA_C;
    }
    if (logic->outside_known) {
        return logic->outside_c <= NWR_WARMUP_OUTSIDE_MAX_C;
    }
    return false;
}

NwrWarmupAction nwr_warmup_logic_step(NwrWarmupLogic *logic, uint64_t now_ms) {
    if (logic == NULL) {
        return NWR_WARMUP_ACTION_NONE;
    }

    if (!logic->enabled) {
        if (logic->phase != NWR_WARMUP_PHASE_IDLE) {
            /* Hand the climate back rather than leaving a silent cabin. */
            logic->phase = NWR_WARMUP_PHASE_IDLE;
            logic->acted_this_run = false;
            return NWR_WARMUP_ACTION_AUTO;
        }
        logic->acted_this_run = false;
        return NWR_WARMUP_ACTION_NONE;
    }

    if (!logic->engine_on) {
        logic->phase = NWR_WARMUP_PHASE_IDLE;
        logic->acted_this_run = false;
        return NWR_WARMUP_ACTION_NONE;
    }

    switch (logic->phase) {
    case NWR_WARMUP_PHASE_IDLE:
        if (logic->acted_this_run) {
            return NWR_WARMUP_ACTION_NONE;
        }
        if (!logic->coolant_known ||
            logic->coolant_c >= NWR_WARMUP_WARM_C) {
            return NWR_WARMUP_ACTION_NONE;
        }
        if (!wants_heat(logic)) {
            return NWR_WARMUP_ACTION_NONE;
        }
        logic->phase = NWR_WARMUP_PHASE_ENGAGING;
        logic->acted_this_run = true;
        logic->gap_deadline_ms = now_ms + NWR_WARMUP_ENGAGE_GAP_MS;
        return NWR_WARMUP_ACTION_OFF;

    case NWR_WARMUP_PHASE_ENGAGING:
        if (now_ms < logic->gap_deadline_ms) {
            return NWR_WARMUP_ACTION_NONE;
        }
        logic->phase = NWR_WARMUP_PHASE_ENGAGED;
        logic->settle_deadline_ms = now_ms + NWR_WARMUP_SETTLE_MS;
        logic->cap_deadline_ms = now_ms + NWR_WARMUP_MAX_ENGAGED_MS;
        return NWR_WARMUP_ACTION_RECIRC;

    case NWR_WARMUP_PHASE_ENGAGED:
        if (logic->coolant_known && logic->coolant_c >= NWR_WARMUP_WARM_C) {
            logic->phase = NWR_WARMUP_PHASE_IDLE;
            return NWR_WARMUP_ACTION_AUTO;
        }
        if (now_ms >= logic->cap_deadline_ms) {
            logic->phase = NWR_WARMUP_PHASE_IDLE;
            return NWR_WARMUP_ACTION_AUTO;
        }
        if (now_ms >= logic->settle_deadline_ms) {
            if (logic->blower_known && logic->blower_level > 0) {
                /* Someone turned the blower back on: let them have it. */
                logic->phase = NWR_WARMUP_PHASE_IDLE;
                return NWR_WARMUP_ACTION_NONE;
            }
            if (logic->recirc_known && !logic->recirc_on) {
                logic->phase = NWR_WARMUP_PHASE_IDLE;
                return NWR_WARMUP_ACTION_NONE;
            }
        }
        return NWR_WARMUP_ACTION_NONE;
    }

    logic->phase = NWR_WARMUP_PHASE_IDLE;
    return NWR_WARMUP_ACTION_NONE;
}

uint64_t nwr_warmup_logic_deadline_ms(const NwrWarmupLogic *logic,
                                      uint64_t now_ms) {
    if (logic == NULL || !logic->enabled || !logic->engine_on) {
        return NWR_WARMUP_NO_DEADLINE;
    }
    switch (logic->phase) {
    case NWR_WARMUP_PHASE_ENGAGING:
        return logic->gap_deadline_ms;
    case NWR_WARMUP_PHASE_ENGAGED: {
        uint64_t deadline = logic->cap_deadline_ms;
        if (now_ms < logic->settle_deadline_ms &&
            logic->settle_deadline_ms < deadline) {
            deadline = logic->settle_deadline_ms;
        }
        return deadline;
    }
    case NWR_WARMUP_PHASE_IDLE:
        return NWR_WARMUP_NO_DEADLINE;
    }
    return NWR_WARMUP_NO_DEADLINE;
}

bool nwr_warmup_logic_wants_connection(const NwrWarmupLogic *logic) {
    return logic != NULL && logic->enabled;
}
