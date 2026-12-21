/*
 * nwr_startstop_logic — the closed-loop Start-Stop watcher's decisions.
 *
 * Plain C, no D-Bus and no target, so the timing and retry rules are
 * unit-tested on the host. The service feeds it the setting and the raw
 * SORTIE_PUSH_STT status, then acts on the PRESS / RELEASE action it returns:
 *
 *   status 0  ON_FIXED   Start-Stop is enabled -> one button pulse
 *   status 1  OFF        already disabled
 *   status 2  ON_BLINKING / unavailable -> leave it alone
 *   status 3  INVALID    transitional / not actionable -> leave it alone
 *
 * The only action is a short press/release of the stock Start-Stop button
 * (signal 0x27). The logic never holds the button down indefinitely, bounds
 * each burst of attempts, and backs off when feedback stays ON.
 */

#ifndef NWR_STARTSTOP_LOGIC_H
#define NWR_STARTSTOP_LOGIC_H

#include <stdbool.h>
#include <stdint.h>

/* SensorFramework signal identifiers on the Wave 2 NAC. */
#define NWR_STT_SIGNAL_BUTTON 0x27  /* Start-Stop push button (setSignals) */
#define NWR_STT_SIGNAL_STATUS 0x209 /* SORTIE_PUSH_STT status (registerFor / getSignals) */

/* Raw SORTIE_PUSH_STT status values as the stock Drive application reads them. */
#define NWR_STT_STATUS_ON 0
#define NWR_STT_STATUS_OFF 1
#define NWR_STT_STATUS_BLINKING 2
#define NWR_STT_STATUS_INVALID 3

/* Timing. The startup grace lets the vehicle blocks wake before any action. */
#define NWR_STT_GRACE_MS 30000u
#define NWR_STT_PRESS_MS 200u
#define NWR_STT_FEEDBACK_MS 5000u
#define NWR_STT_RETRY_MS 10000u
#define NWR_STT_BACKOFF_MS 60000u
#define NWR_STT_MAX_ATTEMPTS 3u
#define NWR_STT_NO_DEADLINE UINT64_MAX

typedef enum {
    NWR_STT_ACTION_NONE = 0,
    NWR_STT_ACTION_PRESS,   /* setSignals: 0x27 = 1 */
    NWR_STT_ACTION_RELEASE  /* setSignals: 0x27 = 0 */
} NwrSttAction;

typedef enum {
    NWR_STT_PHASE_IDLE = 0, /* waiting for status 0 */
    NWR_STT_PHASE_PRESSED,  /* button is down until the release deadline */
    NWR_STT_PHASE_FEEDBACK, /* released, waiting for the status to leave ON */
    NWR_STT_PHASE_RETRY,    /* still ON: pause before the next attempt */
    NWR_STT_PHASE_BACKOFF   /* burst exhausted: long pause before retrying */
} NwrSttPhase;

typedef struct NwrSttLogic {
    bool enabled;
    uint64_t started_ms;
    uint64_t grace_ms;

    bool status_known;
    int status;

    NwrSttPhase phase;
    bool pressed;
    unsigned attempts;
    uint64_t deadline_ms;
} NwrSttLogic;

/* Starts disarmed. Call set_enabled() with the state file's value, then step(). */
void nwr_stt_logic_init(NwrSttLogic *logic, uint64_t started_ms,
                        uint64_t grace_ms);

/* Changes the setting. Call step() afterwards: turning the setting off during
 * a pulse still has to produce the matching RELEASE. */
void nwr_stt_logic_set_enabled(NwrSttLogic *logic, bool enabled,
                               uint64_t now_ms);

/* Records one raw SORTIE_PUSH_STT byte (0..3). Call step() afterwards. */
void nwr_stt_logic_set_status(NwrSttLogic *logic, int raw_status,
                              uint64_t now_ms);

/* Forgets the current status (the SensorFramework connection was lost).
 * Any press in progress is abandoned; the service sends a release on reconnect. */
void nwr_stt_logic_set_status_unknown(NwrSttLogic *logic, uint64_t now_ms);

/* Advances deadlines and returns at most one action to send now. */
NwrSttAction nwr_stt_logic_step(NwrSttLogic *logic, uint64_t now_ms);

/* Whether a SensorFramework connection is useful right now: the setting is on
 * and the startup grace has elapsed. */
bool nwr_stt_logic_wants_connection(const NwrSttLogic *logic,
                                    uint64_t now_ms);

/* When step() next has something to do (release, feedback timeout, retry,
 * backoff), or NWR_STT_NO_DEADLINE when only an external event can move it. */
uint64_t nwr_stt_logic_deadline_ms(const NwrSttLogic *logic, uint64_t now_ms);

#endif /* NWR_STARTSTOP_LOGIC_H */
