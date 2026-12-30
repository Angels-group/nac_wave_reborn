/*
 * nwr_state_test — the state's rules, on the host. No D-Bus, no target: this is
 * the half of the core service that a development machine can check on its own.
 *
 *     c++ -std=c++17 -Wall -Wextra -O2 \
 *       features/nacwavereborn-core/src/service/nwr_state.c \
 *       features/nacwavereborn-core/tests/nwr_state_test.c -o /tmp/nwr_state_test
 *     /tmp/nwr_state_test
 *
 * The file is compiled as C or C++; the state module is plain C.
 */

#include "../src/service/nwr_state.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures = 0;
static int checks = 0;

static void check(bool condition, const char *what) {
    ++checks;
    if (!condition) {
        ++failures;
        printf("FAIL  %s\n", what);
    }
}

int main(void) {
    char directory[] = "/tmp/nwr_state_test_XXXXXX";
    if (mkdtemp(directory) == NULL) {
        printf("FAIL  could not create a temporary directory\n");
        return 1;
    }

    char session[512];
    char configured[512];
    snprintf(session, sizeof(session), "%s/session/statusbar", directory);
    snprintf(configured, sizeof(configured), "%s/config/statusbar", directory);

    /* The file's own form. */
    char line[64];
    check(nwr_state_format("statusbar", true, line, sizeof(line)) ==
              strlen("statusbar=1") &&
              strcmp(line, "statusbar=1") == 0,
          "format writes statusbar=1");
    check(nwr_state_format("statusbar", false, line, sizeof(line)) ==
              strlen("statusbar=0") &&
              strcmp(line, "statusbar=0") == 0,
          "format writes statusbar=0");
    check(nwr_state_format("statusbar", true, line, 4) == 0,
          "format refuses a buffer that is too small");
    check(nwr_state_format("startstop", true, line, sizeof(line)) ==
              strlen("startstop=1") && strcmp(line, "startstop=1") == 0,
          "format writes startstop=1");
    check(nwr_state_format("startstop", false, line, sizeof(line)) ==
              strlen("startstop=0") && strcmp(line, "startstop=0") == 0,
          "format writes startstop=0");
    check(strcmp(NWR_STATE_STARTSTOP_SESSION_PATH,
                 "/var/volatile/nwr/startstop") == 0 &&
              strcmp(NWR_STATE_STARTSTOP_DEFAULT_PATH,
                     "/opt/nac_wave/config/startstop") == 0,
          "the Start-Stop state has its own pair of files");
    check(nwr_state_format("warmup", true, line, sizeof(line)) ==
              strlen("warmup=1") && strcmp(line, "warmup=1") == 0,
          "format writes warmup=1");
    check(nwr_state_format("warmup", false, line, sizeof(line)) ==
              strlen("warmup=0") && strcmp(line, "warmup=0") == 0,
          "format writes warmup=0");
    check(strcmp(NWR_STATE_WARMUP_SESSION_PATH,
                 "/var/volatile/nwr/warmup") == 0 &&
              strcmp(NWR_STATE_WARMUP_DEFAULT_PATH,
                     "/opt/nac_wave/config/warmup") == 0,
          "the Comfort warm-up state has its own pair of files");

    /* Parsing. */
    bool found = true;
    check(nwr_state_parse("statusbar=1\n", 12, "statusbar", &found) == true &&
              found == true,
          "parse reads statusbar=1");
    found = true;
    check(nwr_state_parse("statusbar=0\n", 12, "statusbar", &found) == false &&
              found == true,
          "parse reads statusbar=0");
    found = true;
    check(nwr_state_parse("statusbar=1", 11, "statusbar", &found) == true &&
              found == true,
          "parse reads a file without a trailing newline");
    found = true;
    check(nwr_state_parse("# a note\nstatusbar=1\n", 23, "statusbar", &found) ==
              true && found == true,
          "parse skips comment lines");
    found = true;
    check(nwr_state_parse("other=1\n", 8, "statusbar", &found) == false &&
              found == false,
          "parse ignores another key");
    found = true;
    check(nwr_state_parse("statusbar=yes\n", 14, "statusbar", &found) == false &&
              found == false,
          "parse reports nothing found for a value it does not know");
    check(nwr_state_parse("statusbar", 9, "statusbar", &found) == false &&
              found == false,
          "parse reports nothing found for a key without a value");
    found = true;
    check(nwr_state_parse("startstop=1\n", 12, "startstop", &found) == true &&
              found == true,
          "parse reads startstop=1");
    found = true;
    check(nwr_state_parse("statusbar=1\n", 12, "startstop", &found) == false &&
              found == false,
          "the two settings do not answer for each other");
    found = true;
    check(nwr_state_parse("warmup=1\n", 9, "warmup", &found) == true &&
              found == true,
          "parse reads warmup=1");
    found = true;
    check(nwr_state_parse("startstop=1\n", 12, "warmup", &found) == false &&
              found == false,
          "the Comfort warm-up setting is distinct from the others");

    /* Hand edits: BOM/CRLF, spaces and comments are tolerated, but a value
     * with trailing garbage is not a state. */
    static const char bom_crlf[] = "\xef\xbb\xbfstatusbar=1\r\n";
    found = true;
    check(nwr_state_parse(bom_crlf, sizeof(bom_crlf) - 1, "statusbar", &found) == true &&
              found == true,
          "parse accepts a UTF-8 BOM and CRLF");
    static const char spaced_comment[] = "  statusbar = 1  # on\n";
    found = true;
    check(nwr_state_parse(spaced_comment, sizeof(spaced_comment) - 1, "statusbar", &found) == true &&
              found == true,
          "parse accepts spaces around = and a trailing comment");
    found = true;
    check(nwr_state_parse("statusbar=10\n", 13, "statusbar", &found) == false &&
              found == false,
          "statusbar=10 is not a valid state");
    found = true;
    check(nwr_state_parse("statusbar=1x\n", 12, "statusbar", &found) == false &&
              found == false,
          "statusbar=1x is not a valid state");

    /* A missing file answers nothing; a written one answers. */
    found = true;
    check(nwr_state_read_file(session, "statusbar", &found) == false &&
              found == false,
          "a missing file is not an answer");
    char session_temp[600];
    snprintf(session_temp, sizeof(session_temp), "%s.nwr-new", session);
    check(nwr_state_write_file(session, "statusbar", true) == 0,
          "write creates the directory and the file");
    check(access(session_temp, F_OK) != 0,
          "write leaves no temporary file behind");
    check(nwr_state_read_file(session, "statusbar", &found) == true &&
              found == true,
          "the written file reads back");
    check(nwr_state_write_file(session, "statusbar", false) == 0,
          "write replaces the value");
    check(nwr_state_read_file(session, "statusbar", &found) == false &&
              found == true,
          "the replaced value reads back");

    /* The session state wins; the configured default is the fallback. */
    remove(session);
    check(nwr_state_read(session, configured, "statusbar", &found) == false &&
              found == false,
          "neither file is off");
    check(nwr_state_write_file(configured, "statusbar", true) == 0,
          "the configured default is written");
    check(nwr_state_read(session, configured, "statusbar", &found) == true &&
              found == true,
          "the configured default is used when the session file is gone");
    check(nwr_state_write_file(session, "statusbar", false) == 0,
          "the session state is written");
    check(nwr_state_read(session, configured, "statusbar", &found) == false &&
              found == true,
          "the session state wins over the configured default");

    /* The same rules for the Start-Stop setting, in its own files. */
    char st_session[512];
    char st_configured[512];
    snprintf(st_session, sizeof(st_session), "%s/session/startstop", directory);
    snprintf(st_configured, sizeof(st_configured), "%s/config/startstop",
             directory);
    check(nwr_state_write_file(st_configured, "startstop", true) == 0,
          "the Start-Stop configured default is written");
    check(nwr_state_read(st_session, st_configured, "startstop", &found) ==
              true && found == true,
          "the Start-Stop default answers when no session file exists");
    check(nwr_state_write_file(st_session, "startstop", false) == 0,
          "the Start-Stop session state is written");
    check(nwr_state_read(st_session, st_configured, "startstop", &found) ==
              false && found == true,
          "the Start-Stop session state wins over its default");
    check(nwr_state_read(st_session, st_configured, "statusbar", &found) ==
              false && found == false,
          "the Start-Stop files do not answer for the status bar");

    /* And the same for the Comfort warm-up setting. */
    char wp_session[512];
    char wp_configured[512];
    snprintf(wp_session, sizeof(wp_session), "%s/session/warmup", directory);
    snprintf(wp_configured, sizeof(wp_configured), "%s/config/warmup",
             directory);
    check(nwr_state_write_file(wp_configured, "warmup", true) == 0,
          "the Comfort warm-up configured default is written");
    check(nwr_state_read(wp_session, wp_configured, "warmup", &found) == true &&
              found == true,
          "the Comfort warm-up default answers when no session file exists");
    check(nwr_state_write_file(wp_session, "warmup", false) == 0,
          "the Comfort warm-up session state is written");
    check(nwr_state_read(wp_session, wp_configured, "warmup", &found) == false &&
              found == true,
          "the Comfort warm-up session state wins over its default");
    check(nwr_state_read(wp_session, wp_configured, "startstop", &found) ==
              false && found == false,
          "the Comfort warm-up files do not answer for Start-Stop");

    printf("%d checks, %d failed\n", checks, failures);

    /* Leave nothing behind. */
    remove(st_session);
    remove(st_configured);
    remove(wp_session);
    remove(wp_configured);
    remove(session);
    remove(configured);
    rmdir(directory);
    return failures == 0 ? 0 : 1;
}
