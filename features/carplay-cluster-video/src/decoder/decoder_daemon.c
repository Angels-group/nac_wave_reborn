/*
 * decoder_daemon.c - the carplay-cluster-video decoder process.
 *
 * Listens on the two Unix sockets described in ../common/nwr_cluster_proto.h:
 *   - /tmp/nwr_carplay_cluster.h264   receives Annex-B access units from the
 *     session hook in conn_DigitalIPodOut and runs them through the i.MX6 VPU
 *   - /tmp/nwr_carplay_cluster.frames subscribers (the cluster_output library
 *     inside the navigation process) receive NV12 frames
 *
 * One H.264 client and up to eight frame subscribers are served at a time.
 * A new H.264 connection starts a fresh VPU decoder (a new CarPlay stream
 * SETUP always carries fresh SPS/PPS and starts with an IDR frame).  When
 * the H.264 client goes away the overlay subscribers are sent an inactive
 * message so the cluster returns to stock navigation.
 *
 * NOT run on hardware yet.  The process shape follows the separation of
 * concerns (CarPlay service -> Unix socket -> separate decoder -> cluster).
 */

#define _GNU_SOURCE
#include "vpu_decoder.h"
#include "../common/nwr_cluster_proto.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define MAX_FRAME_CLIENTS 8
#define MAX_AU_SIZE (8u * 1024u * 1024u)
#define FRAME_SEND_TIMEOUT_MS 250

typedef struct {
    int fd;
} FrameClient;

typedef struct {
    int h264_listen;
    int frames_listen;
    int h264_fd;
    unsigned char *inbuf;
    size_t inlen;
    size_t incap;
    VpuDecoder *dec;
    FrameClient clients[MAX_FRAME_CLIENTS];
    unsigned long frames_sent;
} Daemon;

static volatile sig_atomic_t g_run = 1;

static void on_signal(int sig)
{
    (void)sig;
    g_run = 0;
}

static void log_msg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "nwr-carplay-decoder: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

static int make_unix_listener(const char *path)
{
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
    unlink(path);
    if (bind(fd, (struct sockaddr *)&sa, sizeof(sa)) != 0) {
        close(fd);
        return -1;
    }
    chmod(path, 0666);
    if (listen(fd, 4) != 0) {
        close(fd);
        unlink(path);
        return -1;
    }
    return fd;
}

static int send_all_timeout(int fd, const void *data, size_t len)
{
    const unsigned char *p = (const unsigned char *)data;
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

static void set_send_timeout(int fd)
{
    struct timeval tv;
    tv.tv_sec = FRAME_SEND_TIMEOUT_MS / 1000;
    tv.tv_usec = (FRAME_SEND_TIMEOUT_MS % 1000) * 1000;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

static void drop_client(Daemon *d, int idx)
{
    if (d->clients[idx].fd >= 0) {
        close(d->clients[idx].fd);
        d->clients[idx].fd = -1;
    }
}

static void broadcast_inactive(Daemon *d)
{
    uint8_t hdr[NWR_FRAME_HEADER_SIZE];
    nwr_frame_header_encode(hdr, 0, 0, 0, 0);
    for (int i = 0; i < MAX_FRAME_CLIENTS; i++) {
        if (d->clients[i].fd >= 0) {
            if (send_all_timeout(d->clients[i].fd, hdr, sizeof(hdr)) != 0) {
                drop_client(d, i);
            }
        }
    }
}

static int on_decoded_frame(const VpuFrame *f, void *user)
{
    Daemon *d = (Daemon *)user;
    if (!f || f->width <= 0 || f->height <= 0 || f->stride < f->width ||
        f->width > 4096 || f->height > 4096) {
        return 0;
    }
    if (d->frames_sent == 0) {
        log_msg("first decoded frame: %dx%d stride=%d", f->width, f->height, f->stride);
    }
    size_t luma = (size_t)f->stride * (size_t)f->height;
    size_t chroma = (size_t)f->stride * (size_t)(f->height / 2);
    uint8_t hdr[NWR_FRAME_HEADER_SIZE];
    nwr_frame_header_encode(hdr, f->width, f->height, f->stride,
                            NWR_FRAME_FLAG_ACTIVE);
    for (int i = 0; i < MAX_FRAME_CLIENTS; i++) {
        int fd = d->clients[i].fd;
        if (fd < 0) {
            continue;
        }
        if (send_all_timeout(fd, hdr, sizeof(hdr)) != 0 ||
            send_all_timeout(fd, f->y, luma) != 0 ||
            send_all_timeout(fd, f->uv, chroma) != 0) {
            drop_client(d, i);
        }
    }
    d->frames_sent++;
    return 0;
}

static void reset_decoder(Daemon *d)
{
    if (d->dec) {
        vpu_decoder_destroy(d->dec);
        d->dec = NULL;
    }
    d->inlen = 0;
}

static void close_h264_client(Daemon *d)
{
    if (d->h264_fd >= 0) {
        close(d->h264_fd);
        d->h264_fd = -1;
        reset_decoder(d);
        broadcast_inactive(d);
    }
}

static int append_input(Daemon *d, const unsigned char *data, size_t len)
{
    if (len > SIZE_MAX - d->inlen) {
        return -1;
    }
    size_t need = d->inlen + len;
    if (need > d->incap) {
        size_t cap = d->incap ? d->incap : 64 * 1024;
        while (cap < need) {
            if (cap > SIZE_MAX / 2) {
                cap = need;
                break;
            }
            cap *= 2;
        }
        unsigned char *nb = realloc(d->inbuf, cap);
        if (!nb) {
            return -1;
        }
        d->inbuf = nb;
        d->incap = cap;
    }
    memcpy(d->inbuf + d->inlen, data, len);
    d->inlen += len;
    return 0;
}

static int process_input(Daemon *d)
{
    size_t off = 0;
    while (d->inlen - off >= 4) {
        uint32_t len = nwr_get_u32le(d->inbuf + off);
        if (len == 0 || len > MAX_AU_SIZE) {
            return -1;
        }
        if (d->inlen - off < 4 + (size_t)len) {
            break;
        }
        if (!d->dec) {
            VpuDecStatus st = VPU_DEC_OK;
            d->dec = vpu_decoder_create(&st);
            if (!d->dec) {
                log_msg("decoder create failed: %s", vpu_decoder_strstatus(st));
                return -1;
            }
        }
        VpuDecStatus st = vpu_decoder_push(d->dec, d->inbuf + off + 4, len,
                                           on_decoded_frame, d);
        if (st != VPU_DEC_OK) {
            log_msg("decode error: %s", vpu_decoder_strstatus(st));
            return -1;
        }
        off += 4 + (size_t)len;
    }
    if (off > 0) {
        memmove(d->inbuf, d->inbuf + off, d->inlen - off);
        d->inlen -= off;
    }
    return 0;
}

static void accept_h264(Daemon *d)
{
    int fd = accept(d->h264_listen, NULL, NULL);
    if (fd < 0) {
        return;
    }
    close_h264_client(d);
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    d->h264_fd = fd;
    d->inlen = 0;
    log_msg("H.264 stream connected");
}

static void accept_frames(Daemon *d)
{
    int fd = accept(d->frames_listen, NULL, NULL);
    if (fd < 0) {
        return;
    }
    set_send_timeout(fd);
    for (int i = 0; i < MAX_FRAME_CLIENTS; i++) {
        if (d->clients[i].fd < 0) {
            d->clients[i].fd = fd;
            log_msg("frame subscriber connected");
            return;
        }
    }
    close(fd);
}

static void handle_h264_readable(Daemon *d)
{
    unsigned char buf[64 * 1024];
    for (;;) {
        ssize_t n = recv(d->h264_fd, buf, sizeof(buf), 0);
        if (n > 0) {
            if (append_input(d, buf, (size_t)n) != 0 || process_input(d) != 0) {
                log_msg("bad H.264 input, closing stream");
                close_h264_client(d);
            }
            continue;
        }
        if (n == 0) {
            log_msg("H.264 stream disconnected");
            close_h264_client(d);
            return;
        }
        if (errno == EINTR) {
            continue;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return;
        }
        log_msg("H.264 receive error: %s", strerror(errno));
        close_h264_client(d);
        return;
    }
}

static void daemon_init(Daemon *d)
{
    memset(d, 0, sizeof(*d));
    d->h264_listen = -1;
    d->frames_listen = -1;
    d->h264_fd = -1;
    for (int i = 0; i < MAX_FRAME_CLIENTS; i++) {
        d->clients[i].fd = -1;
    }
}

int main(void)
{
    Daemon d;
    daemon_init(&d);

    const char *h264_path = getenv("NWR_CARPLAY_H264_SOCKET");
    const char *frames_path = getenv("NWR_CARPLAY_FRAMES_SOCKET");
    if (!h264_path || !*h264_path) h264_path = NWR_CARPLAY_H264_SOCKET;
    if (!frames_path || !*frames_path) frames_path = NWR_CARPLAY_FRAMES_SOCKET;

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    d.h264_listen = make_unix_listener(h264_path);
    if (d.h264_listen < 0) {
        log_msg("cannot listen on %s: %s", h264_path, strerror(errno));
        return 1;
    }
    d.frames_listen = make_unix_listener(frames_path);
    if (d.frames_listen < 0) {
        log_msg("cannot listen on %s: %s", frames_path, strerror(errno));
        return 1;
    }
    log_msg("listening on %s and %s", h264_path, frames_path);

    while (g_run) {
        struct pollfd pfds[2 + MAX_FRAME_CLIENTS + 1];
        int nfds = 0;
        int idx_h264_listen = nfds;
        pfds[nfds].fd = d.h264_listen;
        pfds[nfds].events = POLLIN;
        nfds++;
        int idx_frames_listen = nfds;
        pfds[nfds].fd = d.frames_listen;
        pfds[nfds].events = POLLIN;
        nfds++;
        int idx_h264_fd = -1;
        if (d.h264_fd >= 0) {
            idx_h264_fd = nfds;
            pfds[nfds].fd = d.h264_fd;
            pfds[nfds].events = POLLIN;
            nfds++;
        }
        (void)pfds;
        /* Clients may be dropped by frame sends; rebuild their poll slots
         * each iteration and check them only for HUP/ERR. */
        int first_client = nfds;
        int client_slot[MAX_FRAME_CLIENTS];
        for (int i = 0; i < MAX_FRAME_CLIENTS; i++) {
            client_slot[i] = -1;
            if (d.clients[i].fd >= 0) {
                client_slot[i] = nfds;
                pfds[nfds].fd = d.clients[i].fd;
                pfds[nfds].events = 0; /* only interested in HUP/ERR */
                nfds++;
            }
        }

        int pr = poll(pfds, (nfds_t)nfds, 500);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (pr == 0) {
            continue;
        }
        if (pfds[idx_h264_listen].revents & POLLIN) {
            accept_h264(&d);
        }
        if (pfds[idx_frames_listen].revents & POLLIN) {
            accept_frames(&d);
        }
        /* Check HUP/ERR before reading, but only for sockets still open. */
        for (int i = 0; i < MAX_FRAME_CLIENTS; i++) {
            if (client_slot[i] >= 0 && d.clients[i].fd >= 0) {
                short re = pfds[client_slot[i]].revents;
                if (re & (POLLHUP | POLLERR | POLLNVAL)) {
                    drop_client(&d, i);
                }
            }
        }
        if (idx_h264_fd >= 0 && d.h264_fd >= 0 &&
            pfds[idx_h264_fd].fd == d.h264_fd) {
            short re = pfds[idx_h264_fd].revents;
            if (re & POLLIN) {
                handle_h264_readable(&d);
            } else if (re & (POLLHUP | POLLERR | POLLNVAL)) {
                close_h264_client(&d);
            }
        }
        (void)first_client;
    }

    close_h264_client(&d);
    for (int i = 0; i < MAX_FRAME_CLIENTS; i++) {
        drop_client(&d, i);
    }
    close(d.h264_listen);
    close(d.frames_listen);
    unlink(h264_path);
    unlink(frames_path);
    free(d.inbuf);
    return 0;
}
