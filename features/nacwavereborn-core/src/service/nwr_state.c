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
#include <unistd.h>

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

    const size_t key_length = strlen(key);
    if (key_length == 0) {
        return false;
    }

    /* A file edited on Windows may start with a UTF-8 BOM and use CRLF. */
    size_t position = 0;
    if (length >= 3 && (unsigned char)text[0] == 0xef &&
        (unsigned char)text[1] == 0xbb && (unsigned char)text[2] == 0xbf) {
        position = 3;
    }

    /* Line by line: a state file is one line, but a hand-edited one may carry
     * comments or several keys.  Spaces/tabs around the key and '=' are
     * tolerated; the value must be exactly 0 or 1, optionally followed by
     * whitespace and a comment.  "statusbar=10" and "statusbar=1x" are not
     * answers, not even a true one. */
    while (position < length) {
        size_t line_end = position;
        while (line_end < length && text[line_end] != '\n' &&
               text[line_end] != '\r') {
            ++line_end;
        }
        const char *line = text + position;
        const size_t line_length = line_end - position;

        size_t start = 0;
        while (start < line_length &&
               (line[start] == ' ' || line[start] == '\t')) {
            ++start;
        }
        if (start < line_length && line[start] != '#') {
            size_t eq = start;
            while (eq < line_length && line[eq] != '=') {
                ++eq;
            }
            if (eq < line_length) {
                size_t key_end = eq;
                while (key_end > start &&
                       (line[key_end - 1] == ' ' || line[key_end - 1] == '\t')) {
                    --key_end;
                }
                if (key_end - start == key_length &&
                    memcmp(line + start, key, key_length) == 0) {
                    size_t value = eq + 1;
                    while (value < line_length &&
                           (line[value] == ' ' || line[value] == '\t')) {
                        ++value;
                    }
                    if (value < line_length &&
                        (line[value] == '0' || line[value] == '1')) {
                        size_t after = value + 1;
                        while (after < line_length &&
                               (line[after] == ' ' || line[after] == '\t')) {
                            ++after;
                        }
                        if (after == line_length || line[after] == '#') {
                            if (found != NULL) {
                                *found = true;
                            }
                            return line[value] == '1';
                        }
                    }
                }
            }
        }

        position = line_end;
        while (position < length &&
               (text[position] == '\n' || text[position] == '\r')) {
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
    /* Write a sibling temporary, flush it to storage and rename it into
     * place: a power loss or full filesystem leaves the old state intact. */
    char temp_path[NWR_STATE_LINE_MAX * 5];
    int temp_written = snprintf(temp_path, sizeof(temp_path), "%s.nwr-new", path);
    if (temp_written <= 0 || (size_t)temp_written >= sizeof(temp_path)) {
        return -1;
    }
    FILE *file = fopen(temp_path, "wb");
    if (file == NULL) {
        return -1;
    }
    size_t written = fwrite(line, 1, length, file);
    int flush_result = fflush(file);
    int sync_result = (flush_result == 0) ? fsync(fileno(file)) : -1;
    int close_result = fclose(file);
    if (written != length || flush_result != 0 || sync_result != 0 ||
        close_result != 0) {
        remove(temp_path);
        return -1;
    }
    if (rename(temp_path, path) != 0) {
        remove(temp_path);
        return -1;
    }
    return 0;
}
