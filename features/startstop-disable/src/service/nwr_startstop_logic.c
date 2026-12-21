/*
 * nwr_startstop_logic — see nwr_startstop_logic.h. Plain arithmetic and state
 * transitions only, so it builds and runs anywhere.
 */

#include "nwr_startstop_logic.h"

#include <stddef.h>

static void enter_idle(NwrSttLogic *logic) {
    logic->phase = NWR_STT_PHASE_IDLE;
    logic->pressed = false;
    logic->attempts = 0;
    logic->deadline_ms = NWR_STT_NO_DEADLINE;
}

static NwrSttAction begin_press(NwrSttLogic *logic, uint64_t now_ms) {
    logic->phase = NWR_STT_PHASE_PRESSED;
    logic->pressed = true;
    ++logic->attempts;
    logic->deadline_ms = now_ms + NWR_STT_PRESS_MS;
    return NWR_STT_ACTION_PRESS;
}

static bool status_is_on(const NwrSttLogic *logic) {
    return logic->status_known && logic->status == NWR_STT_STATUS_ON;
}

static bool status_is_known_non_on(const NwrSttLogic *logic) {
    return logic->status_known && logic->status != NWR_STT_STATUS_ON;
}

static bool past_grace(const NwrSttLogic *logic, uint64_t now_ms) {
    return now_ms >= logic->started_ms + logic->grace_ms;
}

void nwr_stt_logic_init(NwrSttLogic *logic, uint64_t started_ms,
                        uint64_t grace_ms) {
    if (logic == NULL) {
        return;
    }
    logic->enabled = false;
    logic->started_ms = started_ms;
    logic->grace_ms = grace_ms;
    logic->status_known = false;
    logic->status = NWR_STT_STATUS_INVALID;
    logic->phase = NWR_STT_PHASE_IDLE;
    logic->pressed = false;
    logic->attempts = 0;
    logic->deadline_ms = NWR_STT_NO_DEADLINE;
}

void nwr_stt_logic_set_enabled(NwrSttLogic *logic, bool enabled,
                               uint64_t now_ms) {
    (void)now_ms;
    if (logic == NULL) {
        return;
    }
    logic->enabled = enabled;
}

void nwr_stt_logic_set_status(NwrSttLogic *logic, int raw_status,
                              uint64_t now_ms) {
    (void)now_ms;
    if (logic == NULL) {
        return;
    }
    if (raw_status < NWR_STT_STATUS_ON || raw_status > NWR_STT_STATUS_INVALID) {
        return;
    }
    logic->status_known = true;
    logic->status = raw_status;
}

void nwr_stt_logic_set_status_unknown(NwrSttLogic *logic, uint64_t now_ms) {
    (void)now_ms;
    if (logic == NULL) {
        return;
    }
    logic->status_known = false;
    logic->status = NWR_STT_STATUS_INVALID;
    logic->phase = NWR_STT_PHASE_IDLE;
    logic->pressed = false;
    logic->attempts = 0;
    logic->deadline_ms = NWR_STT_NO_DEADLINE;
}

NwrSttAction nwr_stt_logic_step(NwrSttLogic *logic, uint64_t now_ms) {
    if (logic == NULL) {
        return NWR_STT_ACTION_NONE;
    }

    if (!logic->enabled) {
        if (logic->pressed) {
            logic->pressed = false;
            enter_idle(logic);
            return NWR_STT_ACTION_RELEASE;
        }
        enter_idle(logic);
        return NWR_STT_ACTION_NONE;
    }

    if (!past_grace(logic, now_ms)) {
        return NWR_STT_ACTION_NONE;
    }

    switch (logic->phase) {
    case NWR_STT_PHASE_IDLE:
        if (status_is_on(logic)) {
            return begin_press(logic, now_ms);
        }
        logic->deadline_ms = NWR_STT_NO_DEADLINE;
        return NWR_STT_ACTION_NONE;

    case NWR_STT_PHASE_PRESSED:
        if (now_ms < logic->deadline_ms) {
            return NWR_STT_ACTION_NONE;
        }
        logic->pressed = false;
        if (status_is_known_non_on(logic)) {
            /* The status already changed while the button was down, but the
             * release still goes out so the button can never stay stuck. */
            enter_idle(logic);
            return NWR_STT_ACTION_RELEASE;
        }
        logic->phase = NWR_STT_PHASE_FEEDBACK;
        logic->deadline_ms = now_ms + NWR_STT_FEEDBACK_MS;
        return NWR_STT_ACTION_RELEASE;

    case NWR_STT_PHASE_FEEDBACK:
        if (status_is_known_non_on(logic)) {
            enter_idle(logic);
            return NWR_STT_ACTION_NONE;
        }
        if (now_ms < logic->deadline_ms) {
            return NWR_STT_ACTION_NONE;
        }
        if (logic->attempts >= NWR_STT_MAX_ATTEMPTS) {
            logic->phase = NWR_STT_PHASE_BACKOFF;
            logic->deadline_ms = now_ms + NWR_STT_BACKOFF_MS;
        } else {
            logic->phase = NWR_STT_PHASE_RETRY;
            logic->deadline_ms = now_ms + NWR_STT_RETRY_MS;
        }
        return NWR_STT_ACTION_NONE;

    case NWR_STT_PHASE_RETRY:
        if (status_is_known_non_on(logic)) {
            enter_idle(logic);
            return NWR_STT_ACTION_NONE;
        }
        if (now_ms < logic->deadline_ms) {
            return NWR_STT_ACTION_NONE;
        }
        if (status_is_on(logic)) {
            return begin_press(logic, now_ms);
        }
        logic->deadline_ms = NWR_STT_NO_DEADLINE;
        return NWR_STT_ACTION_NONE;

    case NWR_STT_PHASE_BACKOFF:
        if (status_is_known_non_on(logic)) {
            enter_idle(logic);
            return NWR_STT_ACTION_NONE;
        }
        if (now_ms < logic->deadline_ms) {
            return NWR_STT_ACTION_NONE;
        }
        if (status_is_on(logic)) {
            logic->attempts = 0;
            return begin_press(logic, now_ms);
        }
        logic->deadline_ms = NWR_STT_NO_DEADLINE;
        return NWR_STT_ACTION_NONE;
    }

    enter_idle(logic);
    return NWR_STT_ACTION_NONE;
}

bool nwr_stt_logic_wants_connection(const NwrSttLogic *logic,
                                    uint64_t now_ms) {
    if (logic == NULL || !logic->enabled) {
        return false;
    }
    return past_grace(logic, now_ms);
}

uint64_t nwr_stt_logic_deadline_ms(const NwrSttLogic *logic, uint64_t now_ms) {
    (void)now_ms;
    if (logic == NULL || !logic->enabled) {
        return NWR_STT_NO_DEADLINE;
    }
    switch (logic->phase) {
    case NWR_STT_PHASE_PRESSED:
    case NWR_STT_PHASE_FEEDBACK:
    case NWR_STT_PHASE_RETRY:
    case NWR_STT_PHASE_BACKOFF:
        return logic->deadline_ms;
    case NWR_STT_PHASE_IDLE:
        return NWR_STT_NO_DEADLINE;
    }
    return NWR_STT_NO_DEADLINE;
}
