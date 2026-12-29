/*
 * rtsp_proxy.c - the CarPlay session hook for conn_DigitalIPodOut.
 *
 * Wave 2's stock CarPlay stack advertises one screen and knows only stream
 * type 110.  This library is loaded with LD_PRELOAD into the CarPlay service
 * process.  It interposes accept(): every accepted TCP connection is bridged
 * through a local loopback socket pair, and a small thread inspects the
 * traffic.  Connections whose first bytes are an RTSP/HTTP request become an
 * RTSP control proxy:
 *
 *   /info responses       the cluster display (type 111) and altScreen /
 *                         viewAreas are added to the binary plist
 *   /setup requests       a stream type 111 entry is taken out before stock
 *                         sees it; streamConnectionID and uuid are remembered
 *   /setup responses      stream 111 gets a dataPort from our own listener;
 *                         altScreen/viewAreas are merged for every setup reply
 *
 * The phone then connects to our stream-111 listener directly.  The listener
 * takes the 16-byte session AES key captured from the stock key derivation
 * call (key_capture.c), decrypts the screen frames with the protocol core and
 * forwards Annex-B access units to nwr_carplay_cluster_decoder over a Unix
 * socket.  Non-RTSP connections (screen 110, audio, event, ...) are copied
 * byte for byte.
 *
 * Nothing in the stock binaries or unit files is modified on disk.  The
 * in-memory key hook is installed by key_capture.c and only reads arguments
 * while still calling the original function.
 */

#define _GNU_SOURCE
#include "../carplay/cluster_session.h"
#include "../common/nwr_cluster_proto.h"
#include "key_capture.h"
#include "stream_server.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dlfcn.h>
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
#include <sys/types.h>
#include <unistd.h>

#define MAX_HEADER_BYTES (128u * 1024u)
#define MAX_BODY_BYTES   (4u * 1024u * 1024u)
#define PENDING_MAX      16

static int debug_enabled(void)
{
    const char *s = getenv("NWR_CARPLAY_CLUSTER_DEBUG");
    return s && *s && strcmp(s, "0") != 0;
}

#define DBG(...) do { if (debug_enabled()) { fprintf(stderr, "nwr-carplay-proxy: "); fprintf(stderr, __VA_ARGS__); fprintf(stderr, "\n"); } } while (0)

/* ------------------------------------------------------------------------- */
/* Real accept and raw syscalls                                              */
/* ------------------------------------------------------------------------- */

typedef int (*accept_fn)(int, struct sockaddr *, socklen_t *);
typedef int (*accept4_fn)(int, struct sockaddr *, socklen_t *, int);
typedef int (*getname_fn)(int, struct sockaddr *, socklen_t *);
typedef int (*close_fn)(int);

static accept_fn g_real_accept;
static accept4_fn g_real_accept4;
static getname_fn g_real_getpeername;
static getname_fn g_real_getsockname;
static close_fn g_real_close;

static void resolve_accept(void)
{
    if (!g_real_accept) {
        g_real_accept = (accept_fn)dlsym(RTLD_NEXT, "accept");
    }
    if (!g_real_accept4) {
        g_real_accept4 = (accept4_fn)dlsym(RTLD_NEXT, "accept4");
    }
    if (!g_real_getpeername) {
        g_real_getpeername = (getname_fn)dlsym(RTLD_NEXT, "getpeername");
    }
    if (!g_real_getsockname) {
        g_real_getsockname = (getname_fn)dlsym(RTLD_NEXT, "getsockname");
    }
    if (!g_real_close) {
        g_real_close = (close_fn)dlsym(RTLD_NEXT, "close");
    }
}

/*
 * Accepted sockets are loopback sockets connected to our proxy thread, so
 * the application would otherwise see 127.0.0.1 as peer/local.  Remember the
 * real addresses per returned fd and answer getpeername/getsockname from
 * this table; close() drops the entry.
 */
#define ADDR_MAP_SIZE 64
typedef struct {
    int fd;
    struct sockaddr_storage peer;
    socklen_t peer_len;
    struct sockaddr_storage local;
    socklen_t local_len;
} AddrEntry;

static pthread_mutex_t g_addr_lock = PTHREAD_MUTEX_INITIALIZER;
static AddrEntry g_addr_map[ADDR_MAP_SIZE];

static void addr_map_add(int fd, const struct sockaddr *peer, socklen_t peer_len,
                         const struct sockaddr *local, socklen_t local_len)
{
    pthread_mutex_lock(&g_addr_lock);
    int slot = -1;
    for (int i = 0; i < ADDR_MAP_SIZE; i++) {
        if (g_addr_map[i].fd == fd) {
            slot = i;
            break;
        }
        if (g_addr_map[i].fd == 0 && slot < 0) {
            slot = i;
        }
    }
    if (slot >= 0) {
        g_addr_map[slot].fd = fd;
        memset(&g_addr_map[slot].peer, 0, sizeof(g_addr_map[slot].peer));
        memset(&g_addr_map[slot].local, 0, sizeof(g_addr_map[slot].local));
        if (peer && peer_len > 0 && peer_len <= sizeof(g_addr_map[slot].peer)) {
            memcpy(&g_addr_map[slot].peer, peer, peer_len);
            g_addr_map[slot].peer_len = peer_len;
        } else {
            g_addr_map[slot].peer_len = 0;
        }
        if (local && local_len > 0 && local_len <= sizeof(g_addr_map[slot].local)) {
            memcpy(&g_addr_map[slot].local, local, local_len);
            g_addr_map[slot].local_len = local_len;
        } else {
            g_addr_map[slot].local_len = 0;
        }
    }
    pthread_mutex_unlock(&g_addr_lock);
}

static void addr_map_remove(int fd)
{
    pthread_mutex_lock(&g_addr_lock);
    for (int i = 0; i < ADDR_MAP_SIZE; i++) {
        if (g_addr_map[i].fd == fd) {
            memset(&g_addr_map[i], 0, sizeof(g_addr_map[i]));
            break;
        }
    }
    pthread_mutex_unlock(&g_addr_lock);
}

static int addr_map_copy(int fd, struct sockaddr *addr, socklen_t *len,
                         int want_peer)
{
    struct sockaddr_storage ss;
    socklen_t slen = 0;
    int found = 0;
    pthread_mutex_lock(&g_addr_lock);
    for (int i = 0; i < ADDR_MAP_SIZE; i++) {
        if (g_addr_map[i].fd == fd) {
            if (want_peer && g_addr_map[i].peer_len) {
                memcpy(&ss, &g_addr_map[i].peer, sizeof(ss));
                slen = g_addr_map[i].peer_len;
                found = 1;
            } else if (!want_peer && g_addr_map[i].local_len) {
                memcpy(&ss, &g_addr_map[i].local, sizeof(ss));
                slen = g_addr_map[i].local_len;
                found = 1;
            }
            break;
        }
    }
    pthread_mutex_unlock(&g_addr_lock);
    if (!found) {
        return 0;
    }
    if (addr && len) {
        socklen_t n = *len < slen ? *len : slen;
        memcpy(addr, &ss, n);
        *len = slen;
    }
    return 1;
}

int getpeername(int fd, struct sockaddr *addr, socklen_t *len)
{
    resolve_accept();
    if (addr_map_copy(fd, addr, len, 1)) {
        return 0;
    }
    if (!g_real_getpeername) {
        errno = ENOSYS;
        return -1;
    }
    return g_real_getpeername(fd, addr, len);
}

int getsockname(int fd, struct sockaddr *addr, socklen_t *len)
{
    resolve_accept();
    if (addr_map_copy(fd, addr, len, 0)) {
        return 0;
    }
    if (!g_real_getsockname) {
        errno = ENOSYS;
        return -1;
    }
    return g_real_getsockname(fd, addr, len);
}

int close(int fd)
{
    resolve_accept();
    addr_map_remove(fd);
    if (!g_real_close) {
        errno = ENOSYS;
        return -1;
    }
    return g_real_close(fd);
}

static int raw_accept4(int fd, struct sockaddr *addr, socklen_t *len, int flags)
{
#ifdef __NR_accept4
    return (int)syscall(__NR_accept4, fd, addr, len, flags);
#else
    (void)flags;
    return (int)syscall(__NR_accept, fd, addr, len);
#endif
}

/* ------------------------------------------------------------------------- */
/* Small buffers and HTTP/RTSP message parsing                               */
/* ------------------------------------------------------------------------- */

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} Buf;

static void buf_free(Buf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = b->cap = 0;
}

static int buf_append(Buf *b, const void *data, size_t len)
{
    if (len > SIZE_MAX - b->len) {
        return -1;
    }
    size_t need = b->len + len;
    if (need > b->cap) {
        size_t cap = b->cap ? b->cap : 4096;
        while (cap < need) {
            if (cap > SIZE_MAX / 2) {
                cap = need;
                break;
            }
            cap *= 2;
        }
        uint8_t *nd = realloc(b->data, cap);
        if (!nd) {
            return -1;
        }
        b->data = nd;
        b->cap = cap;
    }
    if (len) {
        memcpy(b->data + b->len, data, len);
    }
    b->len += len;
    return 0;
}

static void buf_consume(Buf *b, size_t n)
{
    if (n >= b->len) {
        b->len = 0;
        return;
    }
    memmove(b->data, b->data + n, b->len - n);
    b->len -= n;
}

typedef struct {
    uint8_t *head;     /* request/status line + headers + blank line */
    size_t head_len;
    uint8_t *body;
    size_t body_len;
} HttpMsg;

static void msg_free(HttpMsg *m)
{
    free(m->head);
    free(m->body);
    memset(m, 0, sizeof(*m));
}

static int ci_prefix(const char *s, const char *prefix)
{
    while (*prefix) {
        if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) {
            return 0;
        }
        s++;
        prefix++;
    }
    return 1;
}

static const char *find_line_end(const uint8_t *data, size_t len, size_t start, size_t *line_len)
{
    for (size_t i = start; i < len; i++) {
        if (data[i] == '\n') {
            size_t n = i - start;
            if (n > 0 && data[start + n - 1] == '\r') {
                n--;
            }
            *line_len = n;
            return (const char *)(data + start);
        }
    }
    return NULL;
}

static int header_value(const HttpMsg *m, const char *name, char *out, size_t out_cap)
{
    size_t pos = 0;
    size_t line_len = 0;
    /* Skip the first line. */
    const char *first = find_line_end(m->head, m->head_len, 0, &line_len);
    if (!first) {
        return 0;
    }
    pos = (size_t)(first - (const char *)m->head) + line_len;
    if (pos < m->head_len && m->head[pos] == '\r') pos++;
    if (pos < m->head_len && m->head[pos] == '\n') pos++;
    while (pos < m->head_len) {
        const char *line = find_line_end(m->head, m->head_len, pos, &line_len);
        if (!line) {
            break;
        }
        /* advance past \r?\n */
        size_t line_start = pos;
        pos = (size_t)(line - (const char *)m->head) + line_len;
        if (pos < m->head_len && m->head[pos] == '\r') pos++;
        if (pos < m->head_len && m->head[pos] == '\n') pos++;
        if (line_len == 0) {
            break;
        }
        const char *colon = memchr(line, ':', line_len);
        if (!colon) {
            continue;
        }
        size_t name_len = (size_t)(colon - line);
        if (strlen(name) != name_len || !ci_prefix(line, name)) {
            continue;
        }
        const char *v = colon + 1;
        const char *end = line + line_len;
        while (v < end && (*v == ' ' || *v == '\t')) v++;
        while (end > v && (end[-1] == ' ' || end[-1] == '\t')) end--;
        size_t n = (size_t)(end - v);
        if (out && out_cap) {
            if (n >= out_cap) n = out_cap - 1;
            memcpy(out, v, n);
            out[n] = '\0';
        }
        (void)line_start;
        return 1;
    }
    return 0;
}

static int parse_message(const uint8_t *data, size_t len, HttpMsg *msg, size_t *consumed)
{
    memset(msg, 0, sizeof(*msg));
    size_t hdr_end = 0;
    int found = 0;
    for (size_t i = 0; i + 3 < len; i++) {
        if (data[i] == '\r' && data[i + 1] == '\n' &&
            data[i + 2] == '\r' && data[i + 3] == '\n') {
            hdr_end = i + 4;
            found = 1;
            break;
        }
    }
    if (!found) {
        for (size_t i = 0; i + 1 < len; i++) {
            if (data[i] == '\n' && data[i + 1] == '\n') {
                hdr_end = i + 2;
                found = 1;
                break;
            }
        }
    }
    if (!found) {
        if (len > MAX_HEADER_BYTES) {
            return -1;
        }
        return 0;
    }
    if (hdr_end > MAX_HEADER_BYTES) {
        return -1;
    }
    msg->head = malloc(hdr_end);
    if (!msg->head) {
        return -1;
    }
    memcpy(msg->head, data, hdr_end);
    msg->head_len = hdr_end;

    char clbuf[32];
    size_t cl = 0;
    if (header_value(msg, "Content-Length", clbuf, sizeof(clbuf))) {
        char *end = NULL;
        unsigned long v = strtoul(clbuf, &end, 10);
        if (end == clbuf || v > MAX_BODY_BYTES) {
            msg_free(msg);
            return -1;
        }
        cl = (size_t)v;
    }
    if (len - hdr_end < cl) {
        msg_free(msg);
        return 0;
    }
    if (cl) {
        msg->body = malloc(cl);
        if (!msg->body) {
            msg_free(msg);
            return -1;
        }
        memcpy(msg->body, data + hdr_end, cl);
        msg->body_len = cl;
    }
    *consumed = hdr_end + cl;
    return 1;
}

static int first_line(const HttpMsg *m, char *line, size_t cap)
{
    size_t line_len = 0;
    const char *p = find_line_end(m->head, m->head_len, 0, &line_len);
    if (!p) {
        return -1;
    }
    if (line_len >= cap) line_len = cap - 1;
    memcpy(line, p, line_len);
    line[line_len] = '\0';
    return 0;
}

static void parse_request_line(const char *line, char *method, size_t mcap,
                               char *path, size_t pcap)
{
    method[0] = '\0';
    path[0] = '\0';
    const char *sp1 = strchr(line, ' ');
    if (!sp1) {
        return;
    }
    size_t ml = (size_t)(sp1 - line);
    if (ml >= mcap) ml = mcap - 1;
    memcpy(method, line, ml);
    method[ml] = '\0';
    const char *p = sp1 + 1;
    const char *sp2 = strchr(p, ' ');
    size_t pl = sp2 ? (size_t)(sp2 - p) : strlen(p);
    if (pl >= pcap) pl = pcap - 1;
    memcpy(path, p, pl);
    path[pl] = '\0';
}

static void path_token(const char *path, char *out, size_t cap)
{
    /* Accept an absolute rtsp://host/path as well as /path?query. */
    const char *p = path;
    if (ci_prefix(p, "rtsp://")) {
        const char *slash = strchr(p + 7, '/');
        p = slash ? slash : "/";
    }
    const char *q = strchr(p, '?');
    size_t n = q ? (size_t)(q - p) : strlen(p);
    if (n >= cap) n = cap - 1;
    memcpy(out, p, n);
    out[n] = '\0';
}

static int path_is(const char *path, const char *want)
{
    char tok[256];
    path_token(path, tok, sizeof(tok));
    return strcmp(tok, want) == 0;
}

static int response_status(const HttpMsg *m, char *proto, size_t pcap, int *code)
{
    char line[512];
    if (first_line(m, line, sizeof(line)) != 0) {
        return -1;
    }
    char *sp = strchr(line, ' ');
    if (!sp) {
        return -1;
    }
    size_t pl = (size_t)(sp - line);
    if (proto && pcap) {
        if (pl >= pcap) pl = pcap - 1;
        memcpy(proto, line, pl);
        proto[pl] = '\0';
    }
    *code = atoi(sp + 1);
    return 0;
}

/* Build a message from an existing one with optional new first line, new
 * body and forced plist Content-Type; updates Content-Length. */
static int build_message(const HttpMsg *in, const char *new_first_line,
                         const uint8_t *new_body, size_t new_body_len,
                         int force_plist_ct, Buf *out)
{
    memset(out, 0, sizeof(*out));
    char line[1024];
    if (new_first_line) {
        if (buf_append(out, new_first_line, strlen(new_first_line)) != 0 ||
            buf_append(out, "\r\n", 2) != 0) goto fail;
    } else {
        if (first_line(in, line, sizeof(line)) != 0) goto fail;
        if (buf_append(out, line, strlen(line)) != 0 ||
            buf_append(out, "\r\n", 2) != 0) goto fail;
    }

    /* Copy all headers except Content-Length (and Content-Type when forcing). */
    size_t pos = 0, line_len = 0;
    const char *first = find_line_end(in->head, in->head_len, 0, &line_len);
    if (!first) goto fail;
    pos = (size_t)(first - (const char *)in->head) + line_len;
    if (pos < in->head_len && in->head[pos] == '\r') pos++;
    if (pos < in->head_len && in->head[pos] == '\n') pos++;
    while (pos < in->head_len) {
        const char *l = find_line_end(in->head, in->head_len, pos, &line_len);
        if (!l) break;
        if (line_len == 0) break;
        size_t start = pos;
        pos = (size_t)(l - (const char *)in->head) + line_len;
        if (pos < in->head_len && in->head[pos] == '\r') pos++;
        if (pos < in->head_len && in->head[pos] == '\n') pos++;
        int skip = 0;
        if (line_len >= 15 && ci_prefix(l, "Content-Length:")) skip = 1;
        if (force_plist_ct && line_len >= 13 && ci_prefix(l, "Content-Type:")) skip = 1;
        if (!skip) {
            if (buf_append(out, l, line_len) != 0 ||
                buf_append(out, "\r\n", 2) != 0) goto fail;
        }
        (void)start;
    }
    if (force_plist_ct) {
        static const char ct[] = "Content-Type: application/x-apple-binary-plist\r\n";
        if (buf_append(out, ct, sizeof(ct) - 1) != 0) goto fail;
    }
    char cl[64];
    int n = snprintf(cl, sizeof(cl), "Content-Length: %zu\r\n\r\n", new_body_len);
    if (n <= 0 || buf_append(out, cl, (size_t)n) != 0) goto fail;
    if (new_body_len && buf_append(out, new_body, new_body_len) != 0) goto fail;
    return 0;
fail:
    buf_free(out);
    return -1;
}

static int send_all_fd(int fd, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    while (len > 0) {
        ssize_t n = send(fd, p, len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) return -1;
        p += (size_t)n;
        len -= (size_t)n;
    }
    return 0;
}

static int forward_msg(int fd, const HttpMsg *m)
{
    if (send_all_fd(fd, m->head, m->head_len) != 0) return -1;
    if (m->body_len && send_all_fd(fd, m->body, m->body_len) != 0) return -1;
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Pending request queue                                                     */
/* ------------------------------------------------------------------------- */

typedef enum { REQ_OTHER = 0, REQ_INFO, REQ_SETUP } ReqKind;

typedef struct {
    ReqKind kind;
    char cseq[32];
    int has111;
    uint64_t cid;
    uint16_t port;
} PendingReq;

typedef struct {
    PendingReq q[PENDING_MAX];
    int n;
} PendingQueue;

static void queue_push(PendingQueue *q, const PendingReq *r)
{
    if (q->n >= PENDING_MAX) {
        memmove(&q->q[0], &q->q[1], (PENDING_MAX - 1) * sizeof(q->q[0]));
        q->n = PENDING_MAX - 1;
    }
    q->q[q->n++] = *r;
}

static int queue_take(PendingQueue *q, const char *cseq, PendingReq *out)
{
    int idx = -1;
    if (q->n == 0) {
        memset(out, 0, sizeof(*out));
        return 0;
    }
    if (cseq && *cseq) {
        for (int i = 0; i < q->n; i++) {
            if (strcmp(q->q[i].cseq, cseq) == 0) {
                idx = i;
                break;
            }
        }
    }
    if (idx < 0) idx = 0;
    *out = q->q[idx];
    for (int i = idx; i + 1 < q->n; i++) {
        q->q[i] = q->q[i + 1];
    }
    q->n--;
    return 1;
}

/* ------------------------------------------------------------------------- */
/* One proxied connection                                                    */
/* ------------------------------------------------------------------------- */

typedef struct {
    int phone_fd;
    int app_fd;
    int mode; /* 0 unknown, 1 RTSP/HTTP, 2 binary */
    struct sockaddr_storage local_addr;
    socklen_t local_len;
    Buf reqbuf;
    Buf respbuf;
    PendingQueue q;
} ProxyConn;

static int classify_http(const uint8_t *data, size_t len)
{
    /* Returns 1 HTTP, 0 binary, -1 need more bytes. */
    size_t i = 0;
    while (i < len && i < 32) {
        unsigned char c = data[i];
        if (c == ' ') {
            break;
        }
        if (!(c >= 'A' && c <= 'Z')) {
            /* RTSP/HTTP against a numeric binary header starts with low bytes */
            return 0;
        }
        i++;
    }
    if (i == len || i >= 32) {
        return len >= 8 ? 0 : -1;
    }
    static const char *const methods[] = {
        "GET", "POST", "SETUP", "OPTIONS", "TEARDOWN", "PAUSE", "RECORD",
        "FLUSH", "ANNOUNCE", "GET_PARAMETER", "SET_PARAMETER", NULL
    };
    for (int k = 0; methods[k]; k++) {
        if (strlen(methods[k]) == i && memcmp(data, methods[k], i) == 0) {
            return 1;
        }
    }
    /* Any all-uppercase token followed by a space is treated as HTTP; the
     * AirPlay world uses these verbs. */
    return i >= 3 ? 1 : 0;
}

static int process_request(ProxyConn *pc, const HttpMsg *msg);
static int process_response(ProxyConn *pc, const HttpMsg *msg);

static void handle_http_incoming(ProxyConn *pc, int from_phone)
{
    Buf *b = from_phone ? &pc->reqbuf : &pc->respbuf;
    for (;;) {
        HttpMsg msg;
        size_t consumed = 0;
        int rc = parse_message(b->data, b->len, &msg, &consumed);
        if (rc == 0) {
            break;
        }
        if (rc < 0) {
            DBG("malformed RTSP message, closing connection");
            /* close both so the peer notices; the main loop stops */
            shutdown(pc->phone_fd, SHUT_RDWR);
            shutdown(pc->app_fd, SHUT_RDWR);
            return;
        }
        int out = from_phone ? process_request(pc, &msg)
                             : process_response(pc, &msg);
        msg_free(&msg);
        buf_consume(b, consumed);
        if (out != 0) {
            shutdown(pc->phone_fd, SHUT_RDWR);
            shutdown(pc->app_fd, SHUT_RDWR);
            return;
        }
    }
}

static int process_request(ProxyConn *pc, const HttpMsg *msg)
{
    char line[1024];
    char method[32], path[512];
    if (first_line(msg, line, sizeof(line)) != 0) {
        return forward_msg(pc->app_fd, msg);
    }
    parse_request_line(line, method, sizeof(method), path, sizeof(path));
    PendingReq pr;
    memset(&pr, 0, sizeof(pr));
    header_value(msg, "CSeq", pr.cseq, sizeof(pr.cseq));
    if (path_is(path, "/info")) {
        pr.kind = REQ_INFO;
    } else if (path_is(path, "/setup")) {
        pr.kind = REQ_SETUP;
    } else {
        pr.kind = REQ_OTHER;
    }

    Buf changed;
    memset(&changed, 0, sizeof(changed));
    int have_changed = 0;
    if (pr.kind == REQ_SETUP && msg->body_len > 0) {
        int found = 0;
        uint64_t cid = 0;
        char uuid[64];
        uint8_t *filtered = NULL;
        size_t filtered_len = 0;
        if (nwr_carplay_extract_stream111(msg->body, msg->body_len, &found,
                                          &cid, uuid, &filtered,
                                          &filtered_len) == 0 && found) {
            uint16_t port = 0;
            if (nwr_stream_server_prepare(cid, (struct sockaddr *)&pc->local_addr,
                                          pc->local_len, &port) == 0) {
                pr.has111 = 1;
                pr.cid = cid;
                pr.port = port;
                if (build_message(msg, NULL, filtered, filtered_len, 0, &changed) == 0) {
                    have_changed = 1;
                }
                DBG("SETUP stream 111: cid=%llu port=%u uuid=%s",
                    (unsigned long long)cid, (unsigned)port, uuid);
            } else {
                DBG("SETUP stream 111: could not open listener; passing through");
            }
            free(filtered);
        }
    }
    queue_push(&pc->q, &pr);
    int rc;
    if (have_changed) {
        rc = send_all_fd(pc->app_fd, changed.data, changed.len);
        buf_free(&changed);
    } else {
        rc = forward_msg(pc->app_fd, msg);
    }
    return rc;
}

static int process_response(ProxyConn *pc, const HttpMsg *msg)
{
    char cseq[32] = {0};
    header_value(msg, "CSeq", cseq, sizeof(cseq));
    PendingReq pr;
    queue_take(&pc->q, cseq, &pr);

    char proto[32] = "RTSP/1.0";
    int code = 0;
    if (response_status(msg, proto, sizeof(proto), &code) != 0) {
        proto[0] = '\0';
    }
    if (proto[0] == '\0') {
        strcpy(proto, "RTSP/1.0");
    }

    if (pr.kind == REQ_INFO && msg->body_len > 0) {
        NwrCarplayClusterDisplay disp;
        nwr_carplay_cluster_display_default(&disp);
        uint8_t *outbody = NULL;
        size_t outlen = 0;
        int changed = 0;
        if (nwr_carplay_patch_info(msg->body, msg->body_len, &disp,
                                   &outbody, &outlen, &changed) == 0) {
            if (changed && outbody) {
                Buf out;
                if (build_message(msg, NULL, outbody, outlen, 0, &out) == 0) {
                    DBG("/info response: cluster display added");
                    free(outbody);
                    int rc = send_all_fd(pc->phone_fd, out.data, out.len);
                    buf_free(&out);
                    return rc;
                }
            }
            free(outbody);
        }
    }

    if (pr.kind == REQ_SETUP) {
        int modified = 0;
        Buf out;
        memset(&out, 0, sizeof(out));
        uint8_t *outbody = NULL;
        size_t outlen = 0;
        int changed = 0;

        if (pr.has111 && (code != 200 || msg->body_len == 0)) {
            /* Stock may have answered the stripped (possibly empty) request
             * with an error or no body.  Reply 200 ourselves with the 111
             * stream entry and the feature acceptance. */
            if (nwr_carplay_patch_setup_response(NULL, 0, pr.cid, pr.port,
                                                 &outbody, &outlen, &changed) == 0) {
                char status[64];
                snprintf(status, sizeof(status), "%s 200 OK", proto);
                if (build_message(msg, status, outbody, outlen, 1, &out) == 0) {
                    modified = 1;
                }
                free(outbody);
            }
        } else if (msg->body_len > 0) {
            if (pr.has111) {
                if (nwr_carplay_patch_setup_response(msg->body, msg->body_len,
                                                     pr.cid, pr.port,
                                                     &outbody, &outlen,
                                                     &changed) != 0) {
                    /* Bad stock plist: synthesize a minimal 200 response. */
                    if (nwr_carplay_patch_setup_response(NULL, 0, pr.cid, pr.port,
                                                         &outbody, &outlen,
                                                         &changed) == 0) {
                        char status[64];
                        snprintf(status, sizeof(status), "%s 200 OK", proto);
                        if (build_message(msg, status, outbody, outlen, 1, &out) == 0) {
                            modified = 1;
                        }
                        free(outbody);
                    }
                } else if (changed && outbody) {
                    if (build_message(msg, NULL, outbody, outlen, 0, &out) == 0) {
                        modified = 1;
                    }
                    free(outbody);
                } else {
                    free(outbody);
                }
            } else {
                /* Still merge altScreen/viewAreas into every setup reply. */
                if (nwr_carplay_patch_setup_response(msg->body, msg->body_len,
                                                     0, 0, &outbody, &outlen,
                                                     &changed) == 0) {
                    if (changed && outbody) {
                        if (build_message(msg, NULL, outbody, outlen, 0, &out) == 0) {
                            modified = 1;
                        }
                    }
                    free(outbody);
                }
            }
        }
        if (modified) {
            DBG("/setup response patched (has111=%d, code=%d)", pr.has111, code);
            int rc = send_all_fd(pc->phone_fd, out.data, out.len);
            buf_free(&out);
            return rc;
        }
        buf_free(&out);
    }

    return forward_msg(pc->phone_fd, msg);
}

static void *proxy_thread(void *arg)
{
    ProxyConn *pc = (ProxyConn *)arg;
    int rc = 0;

    while (1) {
        struct pollfd pfds[2];
        pfds[0].fd = pc->phone_fd;
        pfds[0].events = POLLIN;
        pfds[1].fd = pc->app_fd;
        pfds[1].events = POLLIN;
        int pr = poll(pfds, 2, 500);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;

        for (int i = 0; i < 2; i++) {
            short re = pfds[i].revents;
            int from_phone = (i == 0);
            int rfd = from_phone ? pc->phone_fd : pc->app_fd;
            int wfd = from_phone ? pc->app_fd : pc->phone_fd;
            if (re & (POLLIN | POLLHUP | POLLERR)) {
                uint8_t tmp[16 * 1024];
                ssize_t n = recv(rfd, tmp, sizeof(tmp), 0);
                if (n <= 0) {
                    if (n < 0 && (errno == EINTR)) continue;
                    goto done;
                }
                if (pc->mode == 2) {
                    if (send_all_fd(wfd, tmp, (size_t)n) != 0) goto done;
                } else if (pc->mode == 1) {
                    Buf *b = from_phone ? &pc->reqbuf : &pc->respbuf;
                    if (buf_append(b, tmp, (size_t)n) != 0) goto done;
                    handle_http_incoming(pc, from_phone);
                } else {
                    if (from_phone) {
                        if (buf_append(&pc->reqbuf, tmp, (size_t)n) != 0) goto done;
                        int cls = classify_http(pc->reqbuf.data, pc->reqbuf.len);
                        if (cls < 0) {
                            continue;
                        }
                        if (cls == 0) {
                            pc->mode = 2;
                            if (pc->reqbuf.len && send_all_fd(pc->app_fd, pc->reqbuf.data,
                                                              pc->reqbuf.len) != 0) {
                                goto done;
                            }
                            buf_consume(&pc->reqbuf, pc->reqbuf.len);
                        } else {
                            pc->mode = 1;
                            handle_http_incoming(pc, 1);
                        }
                    } else {
                        /* Server sent first: not RTSP; become a raw pipe. */
                        pc->mode = 2;
                        if (send_all_fd(pc->phone_fd, tmp, (size_t)n) != 0) goto done;
                        if (pc->reqbuf.len && send_all_fd(pc->app_fd, pc->reqbuf.data,
                                                          pc->reqbuf.len) != 0) {
                            goto done;
                        }
                        buf_consume(&pc->reqbuf, pc->reqbuf.len);
                    }
                }
            }
        }
    }
done:
    (void)rc;
    shutdown(pc->phone_fd, SHUT_RDWR);
    shutdown(pc->app_fd, SHUT_RDWR);
    close(pc->phone_fd);
    close(pc->app_fd);
    buf_free(&pc->reqbuf);
    buf_free(&pc->respbuf);
    free(pc);
    return NULL;
}

/* ------------------------------------------------------------------------- */
/* accept() interposer                                                       */
/* ------------------------------------------------------------------------- */

static int make_tcp_pair(int *app_fd, int *proxy_fd)
{
    int listener = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (listener < 0) return -1;
    struct sockaddr_in sin;
    memset(&sin, 0, sizeof(sin));
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sin.sin_port = 0;
    if (bind(listener, (struct sockaddr *)&sin, sizeof(sin)) != 0 ||
        listen(listener, 1) != 0) {
        close(listener);
        return -1;
    }
    socklen_t slen = sizeof(sin);
    if (getsockname(listener, (struct sockaddr *)&sin, &slen) != 0) {
        close(listener);
        return -1;
    }
    int client = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (client < 0) {
        close(listener);
        return -1;
    }
    if (connect(client, (struct sockaddr *)&sin, sizeof(sin)) != 0) {
        close(client);
        close(listener);
        return -1;
    }
    int server = raw_accept4(listener, NULL, NULL, SOCK_CLOEXEC);
    close(listener);
    if (server < 0) {
        close(client);
        return -1;
    }
    int one = 1;
    setsockopt(client, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    setsockopt(server, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    *app_fd = server;
    *proxy_fd = client;
    return 0;
}

static int wrap_accepted(int real_fd)
{
    int app_fd = -1, proxy_fd = -1;
    struct sockaddr_storage local, peer;
    socklen_t local_len = sizeof(local), peer_len = sizeof(peer);
    memset(&local, 0, sizeof(local));
    memset(&peer, 0, sizeof(peer));
    resolve_accept();
    if (g_real_getsockname &&
        g_real_getsockname(real_fd, (struct sockaddr *)&local, &local_len) != 0) {
        local_len = 0;
    }
    if (g_real_getpeername &&
        g_real_getpeername(real_fd, (struct sockaddr *)&peer, &peer_len) != 0) {
        peer_len = 0;
    }
    if (make_tcp_pair(&app_fd, &proxy_fd) != 0) {
        DBG("could not create proxy socket pair: %s; passing through", strerror(errno));
        return real_fd;
    }
    ProxyConn *pc = calloc(1, sizeof(*pc));
    if (!pc) {
        close(app_fd);
        close(proxy_fd);
        return real_fd;
    }
    pc->phone_fd = real_fd;
    pc->app_fd = proxy_fd;
    if (local_len > 0) {
        memcpy(&pc->local_addr, &local, sizeof(pc->local_addr));
        pc->local_len = local_len;
    }
    pthread_t tid;
    if (pthread_create(&tid, NULL, proxy_thread, pc) != 0) {
        free(pc);
        close(app_fd);
        close(proxy_fd);
        return real_fd;
    }
    pthread_detach(tid);
    addr_map_add(app_fd, peer_len ? (struct sockaddr *)&peer : NULL, peer_len,
                 local_len ? (struct sockaddr *)&local : NULL, local_len);
    return app_fd;
}

int accept(int sockfd, struct sockaddr *addr, socklen_t *addrlen)
{
    resolve_accept();
    if (!g_real_accept) {
        errno = ENOSYS;
        return -1;
    }
    int fd = g_real_accept(sockfd, addr, addrlen);
    if (fd < 0) {
        return -1;
    }
    return wrap_accepted(fd);
}

int accept4(int sockfd, struct sockaddr *addr, socklen_t *addrlen, int flags)
{
    resolve_accept();
    int fd = -1;
    if (g_real_accept4) {
        fd = g_real_accept4(sockfd, addr, addrlen, flags);
    } else if (g_real_accept) {
        fd = g_real_accept(sockfd, addr, addrlen);
        if (fd >= 0) {
            if (flags & SOCK_NONBLOCK) {
                int fl = fcntl(fd, F_GETFL, 0);
                if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
            }
            if (flags & SOCK_CLOEXEC) {
                fcntl(fd, F_SETFD, FD_CLOEXEC);
            }
        }
    } else {
        errno = ENOSYS;
    }
    if (fd < 0) {
        return -1;
    }
    int out = wrap_accepted(fd);
    if (out != fd) {
        if (flags & SOCK_NONBLOCK) {
            int fl = fcntl(out, F_GETFL, 0);
            if (fl >= 0) fcntl(out, F_SETFL, fl | O_NONBLOCK);
        }
        if (flags & SOCK_CLOEXEC) {
            fcntl(out, F_SETFD, FD_CLOEXEC);
        }
    }
    return out;
}

__attribute__((constructor))
static void carplay_cluster_hook_init(void)
{
    const char *disabled = getenv("NWR_CARPLAY_CLUSTER_DISABLE");
    if (disabled && *disabled && strcmp(disabled, "0") != 0) {
        return;
    }
    nwr_key_capture_install();
    DBG("session hook loaded");
}

__attribute__((destructor))
static void carplay_cluster_hook_fini(void)
{
    nwr_stream_server_stop();
}
