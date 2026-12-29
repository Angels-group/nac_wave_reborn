/*
 * frame_link.c - H.264 Unix-socket link to nwr_carplay_cluster_decoder.
 */

#define _GNU_SOURCE
#include "frame_link.h"
#include "../common/nwr_cluster_proto.h"

#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_fd = -1;

static int connect_decoder(void)
{
    const char *path = getenv("NWR_CARPLAY_H264_SOCKET");
    if (!path || !*path) {
        path = NWR_CARPLAY_H264_SOCKET;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(sa.sun_path)) {
        close(fd);
        return -1;
    }
    strcpy(sa.sun_path, path);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int send_all(int fd, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    while (len > 0) {
        ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            return -1;
        }
        p += (size_t)n;
        len -= (size_t)n;
    }
    return 0;
}

int nwr_frame_link_send(const uint8_t *data, size_t len)
{
    if (!data || len == 0 || len > 0xffffffffu) {
        return -1;
    }
    pthread_mutex_lock(&g_lock);
    if (g_fd < 0) {
        g_fd = connect_decoder();
    }
    if (g_fd < 0) {
        pthread_mutex_unlock(&g_lock);
        return -1;
    }
    uint8_t hdr[4];
    nwr_put_u32le(hdr, (uint32_t)len);
    int rc = send_all(g_fd, hdr, sizeof(hdr));
    if (rc == 0) {
        rc = send_all(g_fd, data, len);
    }
    if (rc != 0) {
        close(g_fd);
        g_fd = -1;
    }
    pthread_mutex_unlock(&g_lock);
    return rc;
}

void nwr_frame_link_close(void)
{
    pthread_mutex_lock(&g_lock);
    if (g_fd >= 0) {
        close(g_fd);
        g_fd = -1;
    }
    pthread_mutex_unlock(&g_lock);
}
