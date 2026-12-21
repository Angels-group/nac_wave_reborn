/*
 * nwr_state — the state the tool's features are switched with.
 *
 * Each feature has two plain text files, one line each:
 *
 *     <key>=1        the feature is on
 *     <key>=0        the feature is off
 *
 *   /var/volatile/nwr/<key>          the session state (memory only)
 *   /opt/nac_wave/config/<key>       the configured default
 *
 * For example, the CarPlay status bar uses key "statusbar", the Start-Stop
 * auto-disable setting uses key "startstop", and the Comfort warm-up setting
 * uses key "warmup".
 *
 * The session state wins, the configured default is the fallback, and neither
 * file present means off. Nothing here touches the car's own storage: the
 * session state lives on a memory filesystem, so a reboot returns every feature
 * to its configured default.
 *
 * This file is the whole of the state's format and of its rules; it needs
 * neither D-Bus nor the target, so it is unit-tested on the host. The core
 * service (nwr_core_service.c) is the only writer at runtime; the screens and
 * feature services read the same files themselves, so a feature never has to
 * be running for its state to be readable.
 */

#ifndef NWR_STATE_H
#define NWR_STATE_H

#include <stdbool.h>
#include <stddef.h>

/* Where the state files live on the head unit: one file per key under each
 * directory. */
#define NWR_STATE_SESSION_DIR "/var/volatile/nwr"
#define NWR_STATE_DEFAULT_DIR "/opt/nac_wave/config"

/* The keys used by the tool's features. */
#define NWR_STATE_KEY_STATUSBAR "statusbar"
#define NWR_STATE_KEY_STARTSTOP "startstop"
#define NWR_STATE_KEY_WARMUP "warmup"

/* Ready-made paths for the features that have switches. */
#define NWR_STATE_SESSION_PATH NWR_STATE_SESSION_DIR "/" NWR_STATE_KEY_STATUSBAR
#define NWR_STATE_DEFAULT_PATH NWR_STATE_DEFAULT_DIR "/" NWR_STATE_KEY_STATUSBAR
#define NWR_STATE_STARTSTOP_SESSION_PATH \
    NWR_STATE_SESSION_DIR "/" NWR_STATE_KEY_STARTSTOP
#define NWR_STATE_STARTSTOP_DEFAULT_PATH \
    NWR_STATE_DEFAULT_DIR "/" NWR_STATE_KEY_STARTSTOP
#define NWR_STATE_WARMUP_SESSION_PATH \
    NWR_STATE_SESSION_DIR "/" NWR_STATE_KEY_WARMUP
#define NWR_STATE_WARMUP_DEFAULT_PATH \
    NWR_STATE_DEFAULT_DIR "/" NWR_STATE_KEY_WARMUP

/* Kept as the CarPlay status bar's key for the original callers and tests. */
#define NWR_STATE_KEY NWR_STATE_KEY_STATUSBAR

/* Reads "<key>=1" or "<key>=0" out of a state file. Returns the value it found
 * (defaulting to false); *found tells a missing or unreadable file, or one that
 * says nothing about <key>, from a real answer. */
bool nwr_state_read_file(const char *path, const char *key, bool *found);

/* The state for the current session: the session file if it answers, else the
 * configured default, else off. */
bool nwr_state_read(const char *session_path, const char *default_path,
                    const char *key, bool *found);

/* Writes "<key>=1" or "<key>=0" to a state file, creating the directory it
 * lives in when needed. Returns 0 on success, else -1. */
int nwr_state_write_file(const char *path, const char *key, bool value);

/* The file's own form, without a trailing newline: "<key>=1" or "<key>=0".
 * Returns the length written, or 0 when the buffer is too small. */
size_t nwr_state_format(const char *key, bool value, char *out, size_t out_size);

/* Parses a state file's text, looking for <key>. Returns the value it found
 * (defaulting to false); *found says whether the text answered. */
bool nwr_state_parse(const char *text, size_t length, const char *key,
                     bool *found);

#endif /* NWR_STATE_H */
