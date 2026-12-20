/*
 * nwr_state — see nwr_state.h. Plain C and POSIX file I/O, nothing else, so it
 * can be built and exercised on a development machine.
 */

#include "nwr_state.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>

#define NWR_STATE_LINE_MAX 128

size_t nwr_state_format(const char *key, bool value, char *out, size_t out_size) {
    if (key == NULL || out == NULL) {
        return 0;
    }
    int written = snprintf(out, out_size, "%s=%d", key, value ? 1 : 0);
    if (written < 0 || (size_t)written >= out_size) {
        return 0;
    }
    return (size_t)written;
}

bool nwr_state_parse(const char *text, size_t length, const char *key,
                     bool *found) {
    if (found != NULL) {
        *found = false;
    }
    if (text == NULL || key == NULL) {
        return false;
    }

    char wanted[NWR_STATE_LINE_MAX];
    int wanted_length = snprintf(wanted, sizeof(wanted), "%s=", key);
    if (wanted_length <= 0 || (size_t)wanted_length >= sizeof(wanted)) {
        return false;
    }

    /* Line by line: a state file is one line, but a hand-edited one may carry
     * comments or several keys. */
    size_t position = 0;
    while (position < length) {
        size_t line_end = position;
        while (line_end < length && text[line_end] != '\n' &&
               text[line_end] != '\r') {
            ++line_end;
        }
        /* Trailing spaces are ignored, so "<key>=1 # comment" still reads. */
        size_t value_start = position + (size_t)wanted_length;
        if (line_end > value_start &&
            strncmp(text + position, wanted, (size_t)wanted_length) == 0) {
            char value = text[value_start];
            if (value == '1') {
                if (found != NULL) {
                    *found = true;
                }
                return true;
            }
            if (value == '0') {
                if (found != NULL) {
                    *found = true;
                }
                return false;
            }
        }
        position = line_end;
        while (position < length && (text[position] == '\n' || text[position] == '\r')) {
            ++position;
        }
    }
    return false;
}

/* Reads a whole file into a caller-supplied buffer. Returns the number of bytes
 * read, or (size_t)-1 when the file is not there or cannot be read. */
static size_t read_whole_file(const char *path, char *buffer, size_t buffer_size) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return (size_t)-1;
    }
    size_t total = 0;
    while (total < buffer_size - 1) {
        size_t read = fread(buffer + total, 1, buffer_size - 1 - total, file);
        if (read == 0) {
            break;
        }
        total += read;
    }
    fclose(file);
    buffer[total] = '\0';
    return total;
}

bool nwr_state_read_file(const char *path, const char *key, bool *found) {
    if (found != NULL) {
        *found = false;
    }
    if (path == NULL || key == NULL) {
        return false;
    }
    char text[NWR_STATE_LINE_MAX];
    size_t length = read_whole_file(path, text, sizeof(text));
    if (length == (size_t)-1) {
        return false;
    }
    return nwr_state_parse(text, length, key, found);
}

bool nwr_state_read(const char *session_path, const char *default_path,
                    const char *key, bool *found) {
    bool session_found = false;
    bool session_value = nwr_state_read_file(session_path, key, &session_found);
    if (session_found) {
        if (found != NULL) {
            *found = true;
        }
        return session_value;
    }
    bool default_found = false;
    bool default_value = nwr_state_read_file(default_path, key, &default_found);
    if (default_found) {
        if (found != NULL) {
            *found = true;
        }
        return default_value;
    }
    if (found != NULL) {
        *found = false;
    }
    return false;
}

/* Creates every directory on the way to the file's own. */
static int ensure_directory(const char *path) {
    char directory[NWR_STATE_LINE_MAX * 4];
    int written = snprintf(directory, sizeof(directory), "%s", path);
    if (written <= 0 || (size_t)written >= sizeof(directory)) {
        return -1;
    }
    for (char *c = directory + 1; *c != '\0'; ++c) {
        if (*c != '/') {
            continue;
        }
        *c = '\0';
        if (mkdir(directory, 0755) != 0 && errno != EEXIST) {
            return -1;
        }
        *c = '/';
    }
    return 0;
}

int nwr_state_write_file(const char *path, const char *key, bool value) {
    if (path == NULL || key == NULL) {
        return -1;
    }
    if (ensure_directory(path) != 0) {
        return -1;
    }
    char line[NWR_STATE_LINE_MAX];
    size_t length = nwr_state_format(key, value, line, sizeof(line));
    if (length == 0) {
        return -1;
    }
    FILE *file = fopen(path, "wb");
    if (file == NULL) {
        return -1;
    }
    size_t written = fwrite(line, 1, length, file);
    int flush_result = fflush(file);
    int close_result = fclose(file);
    if (written != length || flush_result != 0 || close_result != 0) {
        return -1;
    }
    return 0;
}
