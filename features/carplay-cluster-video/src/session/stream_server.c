/*
 * stream_server.c - accepts and decrypts CarPlay stream 111.
 *
 * The session proxy replaces the stock SETUP reply's dataPort for stream 111
 * with the port of this listener.  Once the iPhone connects, the stream is
 * framed/decrypted by the protocol core (src/carplay/screen_stream.c) and
 * each decrypted Annex-B access unit is sent to nwr_carplay_cluster_decoder.
 */

#define _GNU_SOURCE
#include "stream_server.h"
#include "frame_link.h"
#include "key_capture.h"
#include "../carplay/screen_stream.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

typedef struct {
    int stop;
    int listen_fd;
    int wake[2];
    int conn_fd;
    uint64_t cid;
    pthread_t tid;
    int has_local;
    struct sockaddr_storage local_addr;
    socklen_t local_len;
} StreamCtx;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static StreamCtx *g_current;

static int debug_enabled(void)
{
    const char *s = getenv("NWR_CARPLAY_CLUSTER_DEBUG");
    return s && *s && strcmp(s, "0") != 0;
}

#define DBG(...) do { if (debug_enabled()) { fprintf(stderr, "nwr-carplay-stream: "); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

static int raw_accept(int fd)
{
#ifdef __NR_accept4
    return (int)syscall(__NR_accept4, fd, NULL, NULL, SOCK_CLOEXEC);
#else
    return (int)syscall(__NR_accept, fd, NULL, NULL);
#endif
}

static int make_listener(const StreamCtx *ctx)
{
    int family = AF_INET;
    struct sockaddr_storage bind_addr;
    memset(&bind_addr, 0, sizeof(bind_addr));
    socklen_t bind_len = sizeof(struct sockaddr_in);

    if (ctx->has_local && ctx->local_len > 0 &&
        (ctx->local_addr.ss_family == AF_INET ||
         ctx->local_addr.ss_family == AF_INET6)) {
        memcpy(&bind_addr, &ctx->local_addr, sizeof(bind_addr));
        family = ctx->local_addr.ss_family;
        bind_len = ctx->local_len;
        if (family == AF_INET) {
            ((struct sockaddr_in *)&bind_addr)->sin_port = 0;
        } else {
            ((struct sockaddr_in6 *)&bind_addr)->sin6_port = 0;
        }
    } else {
        struct sockaddr_in *sin = (struct sockaddr_in *)&bind_addr;
        sin->sin_family = AF_INET;
        sin->sin_addr.s_addr = htonl(INADDR_ANY);
        sin->sin_port = 0;
    }

    int fd = socket(family, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        return -1;
    }
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (bind(fd, (struct sockaddr *)&bind_addr, bind_len) != 0) {
        close(fd);
        return -1;
    }
    if (listen(fd, 4) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void stream_config_cb(const uint8_t *avcc, size_t len,
                             const NwrAvcConfig *cfg, void *user)
{
    (void)avcc;
    (void)len;
    (void)user;
    if (cfg) {
        DBG("stream 111 config: %dx%d nal_len=%d", cfg->width, cfg->height,
            cfg->nal_length_size);
    }
}

static int stream_video_cb(const uint8_t *annexb, size_t len, int keyframe,
                           void *user)
{
    (void)user;
    (void)keyframe;
    (void)nwr_frame_link_send(annexb, len);
    return 0;
}

static void close_connection(StreamCtx *ctx, NwrScreenStream *stream, int *inited)
{
    if (ctx->conn_fd >= 0) {
        close(ctx->conn_fd);
        ctx->conn_fd = -1;
    }
    if (stream && *inited) {
        nwr_screen_stream_free(stream);
    }
    *inited = 0;
    nwr_frame_link_close();
}

static void *stream_thread(void *arg)
{
    StreamCtx *ctx = (StreamCtx *)arg;
    NwrScreenStream stream;
    int stream_inited = 0;
    uint8_t key[16];
    int key_wait_ticks = 0;

    memset(&stream, 0, sizeof(stream));
    while (!__sync_fetch_and_or(&ctx->stop, 0)) {
        struct pollfd pfds[3];
        int nfds = 0;
        int idx_listen = nfds;
        pfds[nfds].fd = ctx->listen_fd;
        pfds[nfds].events = POLLIN;
        nfds++;
        int idx_wake = nfds;
        pfds[nfds].fd = ctx->wake[0];
        pfds[nfds].events = POLLIN;
        nfds++;
        int idx_conn = -1;
        int poll_conn = (ctx->conn_fd >= 0 && stream_inited);
        if (poll_conn) {
            idx_conn = nfds;
            pfds[nfds].fd = ctx->conn_fd;
            pfds[nfds].events = POLLIN;
            nfds++;
        }

        int timeout = 200;
        int pr = poll(pfds, (nfds_t)nfds, timeout);
        if (pr < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (ctx->stop) {
            break;
        }
        if (pr == 0) {
            if (ctx->conn_fd >= 0 && !stream_inited) {
                if (nwr_key_capture_poll(key)) {
                    nwr_screen_stream_init(&stream);
                    if (nwr_screen_stream_init_aes(&stream, key, ctx->cid) == 0) {
                        stream_inited = 1;
                        DBG("stream 111 ready (cid=%llu)", (unsigned long long)ctx->cid);
                    }
                } else if (++key_wait_ticks > 75) {
                    DBG("no session key for stream 111, closing connection");
                    close_connection(ctx, &stream, &stream_inited);
                    key_wait_ticks = 0;
                }
            }
            continue;
        }
        if (pfds[idx_wake].revents & POLLIN) {
            char tmp[16];
            while (read(ctx->wake[0], tmp, sizeof(tmp)) > 0) {
            }
        }
        if (pfds[idx_listen].revents & POLLIN) {
            int fd = raw_accept(ctx->listen_fd);
            if (fd >= 0) {
                int one = 1;
                setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
                if (ctx->conn_fd >= 0) {
                    close_connection(ctx, &stream, &stream_inited);
                }
                ctx->conn_fd = fd;
                key_wait_ticks = 0;
                stream_inited = 0;
                DBG("stream 111 client connected (cid=%llu)", (unsigned long long)ctx->cid);
                if (nwr_key_capture_poll(key)) {
                    nwr_screen_stream_init(&stream);
                    if (nwr_screen_stream_init_aes(&stream, key, ctx->cid) == 0) {
                        stream_inited = 1;
                    }
                }
            }
        }
        if (idx_conn >= 0 && ctx->conn_fd >= 0 &&
            pfds[idx_conn].fd == ctx->conn_fd &&
            (pfds[idx_conn].revents & POLLIN)) {
            uint8_t buf[32 * 1024];
            ssize_t n = recv(ctx->conn_fd, buf, sizeof(buf), 0);
            if (n > 0) {
                if (!stream_inited) {
                    if (nwr_key_capture_poll(key)) {
                        nwr_screen_stream_init(&stream);
                        if (nwr_screen_stream_init_aes(&stream, key, ctx->cid) == 0) {
                            stream_inited = 1;
                        }
                    }
                }
                if (stream_inited) {
                    if (nwr_screen_stream_feed(&stream, buf, (size_t)n,
                                               stream_config_cb, stream_video_cb,
                                               NULL) != 0) {
                        DBG("stream 111 decode error, closing connection");
                        close_connection(ctx, &stream, &stream_inited);
                    }
                }
            } else if (n == 0 || (errno != EINTR && errno != EAGAIN &&
                                  errno != EWOULDBLOCK)) {
                DBG("stream 111 disconnected");
                close_connection(ctx, &stream, &stream_inited);
            }
        }
    }

    if (stream_inited) {
        nwr_screen_stream_free(&stream);
    }
    if (ctx->conn_fd >= 0) {
        close(ctx->conn_fd);
    }
    if (ctx->listen_fd >= 0) {
        close(ctx->listen_fd);
    }
    if (ctx->wake[0] >= 0) close(ctx->wake[0]);
    if (ctx->wake[1] >= 0) close(ctx->wake[1]);
    nwr_frame_link_close();

    pthread_mutex_lock(&g_lock);
    if (g_current == ctx) {
        g_current = NULL;
    }
    pthread_mutex_unlock(&g_lock);
    free(ctx);
    return NULL;
}

int nwr_stream_server_prepare(uint64_t stream_connection_id,
                              const struct sockaddr *local_addr,
                              socklen_t local_addr_len,
                              uint16_t *port_out)
{
    StreamCtx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) {
        return -1;
    }
    ctx->listen_fd = -1;
    ctx->conn_fd = -1;
    ctx->wake[0] = ctx->wake[1] = -1;
    ctx->cid = stream_connection_id;
    if (local_addr && local_addr_len > 0 && local_addr_len <= sizeof(ctx->local_addr)) {
        memcpy(&ctx->local_addr, local_addr, local_addr_len);
        ctx->local_len = local_addr_len;
        ctx->has_local = 1;
    }
    if (pipe(ctx->wake) != 0) {
        free(ctx);
        return -1;
    }
    fcntl(ctx->wake[0], F_SETFL, O_NONBLOCK);
    fcntl(ctx->wake[1], F_SETFL, O_NONBLOCK);
    ctx->listen_fd = make_listener(ctx);
    if (ctx->listen_fd < 0) {
        DBG("cannot create stream 111 listener: %s", strerror(errno));
        close(ctx->wake[0]);
        close(ctx->wake[1]);
        free(ctx);
        return -1;
    }

    struct sockaddr_storage ss;
    socklen_t slen = sizeof(ss);
    if (getsockname(ctx->listen_fd, (struct sockaddr *)&ss, &slen) != 0) {
        close(ctx->listen_fd);
        close(ctx->wake[0]);
        close(ctx->wake[1]);
        free(ctx);
        return -1;
    }
    uint16_t port = 0;
    if (ss.ss_family == AF_INET) {
        port = ntohs(((struct sockaddr_in *)&ss)->sin_port);
    } else if (ss.ss_family == AF_INET6) {
        port = ntohs(((struct sockaddr_in6 *)&ss)->sin6_port);
    }
    if (!port) {
        close(ctx->listen_fd);
        close(ctx->wake[0]);
        close(ctx->wake[1]);
        free(ctx);
        return -1;
    }

    pthread_mutex_lock(&g_lock);
    StreamCtx *old = g_current;
    g_current = ctx;
    if (old) {
        __sync_lock_test_and_set(&old->stop, 1);
        char b = 'x';
        (void)write(old->wake[1], &b, 1);
        if (old->conn_fd >= 0) {
            shutdown(old->conn_fd, SHUT_RDWR);
        }
    }
    pthread_mutex_unlock(&g_lock);

    if (pthread_create(&ctx->tid, NULL, stream_thread, ctx) != 0) {
        pthread_mutex_lock(&g_lock);
        if (g_current == ctx) {
            g_current = NULL;
        }
        pthread_mutex_unlock(&g_lock);
        close(ctx->listen_fd);
        close(ctx->wake[0]);
        close(ctx->wake[1]);
        free(ctx);
        return -1;
    }
    pthread_detach(ctx->tid);
    if (port_out) {
        *port_out = port;
    }
    DBG("stream 111 listener on port %u (cid=%llu)", (unsigned)port,
        (unsigned long long)stream_connection_id);
    return 0;
}

void nwr_stream_server_stop(void)
{
    pthread_mutex_lock(&g_lock);
    StreamCtx *old = g_current;
    g_current = NULL;
    if (old) {
        __sync_lock_test_and_set(&old->stop, 1);
        char b = 'x';
        (void)write(old->wake[1], &b, 1);
        if (old->conn_fd >= 0) {
            shutdown(old->conn_fd, SHUT_RDWR);
        }
    }
    pthread_mutex_unlock(&g_lock);
}
