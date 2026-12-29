/*
 * frames_client.c - receive decoded NV12 frames from nwr_carplay_cluster_decoder.
 */

#define _GNU_SOURCE
#include "frames_client.h"
#include "cluster_overlay.h"
#include "../common/nwr_cluster_proto.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define MAX_FRAME_WIDTH 4096
#define MAX_FRAME_HEIGHT 4096
#define MAX_FRAME_PAYLOAD (32u * 1024u * 1024u)

static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static pthread_t g_thread;

static int recv_all(int fd, void *buf, size_t len)
{
    unsigned char *p = (unsigned char *)buf;
    while (len > 0) {
        ssize_t n = recv(fd, p, len, 0);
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

static int connect_frames_socket(void)
{
    const char *path = getenv("CLUSTER_OUTPUT_FRAMES_SOCKET");
    if (!path || !*path) {
        path = NWR_CARPLAY_FRAMES_SOCKET;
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

static void sleep_ms(int ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}

static void *frames_thread(void *arg)
{
    (void)arg;
    unsigned char *payload = NULL;
    size_t payload_cap = 0;

    for (;;) {
        int fd = connect_frames_socket();
        if (fd < 0) {
            sleep_ms(1000);
            continue;
        }
        for (;;) {
            uint8_t hdr[NWR_FRAME_HEADER_SIZE];
            if (recv_all(fd, hdr, sizeof(hdr)) != 0) {
                break;
            }
            int w = 0, h = 0, stride = 0;
            uint32_t flags = 0;
            if (nwr_frame_header_decode(hdr, &w, &h, &stride, &flags) != 0) {
                break;
            }
            if (!(flags & NWR_FRAME_FLAG_ACTIVE)) {
                cluster_overlay_set_active(0);
                continue;
            }
            if (w <= 0 || h <= 0 || w > MAX_FRAME_WIDTH || h > MAX_FRAME_HEIGHT ||
                stride < w || stride > MAX_FRAME_WIDTH || (h & 1) != 0) {
                break;
            }
            size_t luma = (size_t)stride * (size_t)h;
            size_t chroma = (size_t)stride * (size_t)(h / 2);
            size_t total = luma + chroma;
            if (total > MAX_FRAME_PAYLOAD) {
                break;
            }
            if (total > payload_cap) {
                unsigned char *np = realloc(payload, total);
                if (!np) {
                    break;
                }
                payload = np;
                payload_cap = total;
            }
            if (recv_all(fd, payload, total) != 0) {
                break;
            }
            cluster_overlay_set_active(1);
            cluster_overlay_submit_nv12(payload, payload + luma, w, h, stride);
        }
        cluster_overlay_set_active(0);
        close(fd);
        sleep_ms(1000);
    }
    free(payload);
    return NULL;
}

static void start_once(void)
{
    if (getenv("CLUSTER_OUTPUT_DISABLE")) {
        return;
    }
    if (pthread_create(&g_thread, NULL, frames_thread, NULL) == 0) {
        pthread_detach(g_thread);
    }
}

void cluster_frames_client_start(void)
{
    pthread_once(&g_once, start_once);
}
