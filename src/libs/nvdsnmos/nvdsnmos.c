/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Self-contained NvDsNmos (frozen includes/nvdsnmos.h). Sony nmos-cpp is not
 * packagable without sudo, so this is POSIX HTTP/1.1 serving, on one port:
 *
 *   - AMWA IS-04 v1.3 Node API: self, devices, sources, flows, senders,
 *     receivers (flow/source attributes derived from the SDP fmtp/rtpmap,
 *     node clock from 'ts-refclk').
 *   - AMWA IS-05 v1.1 Connection API: /single and /bulk, constraints, staged,
 *     active, transportfile, transporttype; immediate and scheduled
 *     activations call rtp_connection_activated with the SDP rewritten to the
 *     activated transport parameters (media format untouched).
 *
 * IS-04 Registration API client. NvDsNmosNodeConfig has no registry address
 * (the header is frozen). The registry is discovered by DNS-SD: Avahi mDNS
 * browse of _nmos-register._tcp (v1.3) and the legacy _nmos-registration._tcp,
 * plus unicast res_search against the system resolver when mDNS has not
 * answered. Avahi owns UDP 5353 on this host, so advertisements are published
 * through the daemon rather than a second multicast socket.
 * _nmos-node._tcp and _nmos-connection._tcp stay advertised after registration
 * (G9). Peer-to-peer ver_* TXT records are not added.
 * IS-09: GET /x-nmos/system/v1.0/global supplies ptp.domain_number and
 * is04.heartbeat_interval (default heartbeat 5s, clamped to 1..60).
 * Every usable Registration API advertisement is kept (up to 8) as a failover
 * candidate ordered by priority (IS-04 "Behaviour: Registration"): a 5xx, timeout
 * or refused connection moves to the next one (heartbeat first); when all have
 * failed, retries back off exponentially with jitter. A 409 unregisters at the
 * version named by its Location, then registers again. Removed resources are
 * DELETEd, and on destroy_nmos_node_server everything registered is DELETEd,
 * children first, the Node last.
 * Deprecated IS-04 PUT /receivers/{id}/target fetches manifest_href over HTTP
 * and activates that SDP. Receiver caps include one BCP-004-01 constraint set
 * taken from the SDP.
 *
 * Capacity (includes/nvdsnmos.h is frozen and does not state it): at most 8
 * host_addresses, 8 log_categories and 8 asset_tags functions, and 32 senders
 * and 32 receivers. create_nmos_node_server returns false for a configuration
 * over a limit; add_nmos_{sender,receiver}_to_node_server return false once 32
 * are present. An SDP must be shorter than 4096 bytes and its x-nvds-id shorter
 * than 80.
 *
 * Callbacks run without the internal lock held (they may call back into this
 * library) and, for Connection API requests, on the server thread; a callback
 * must not destroy the server that issued it.
 */
#include "nvdsnmos.h"

#include <arpa/inet.h>
#include <arpa/nameser.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <resolv.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#ifdef NVDSNMOS_HAVE_AVAHI
#include <avahi-client/client.h>
#include <avahi-client/lookup.h>
#include <avahi-client/publish.h>
#include <avahi-common/address.h>
#include <avahi-common/alternative.h>
#include <avahi-common/error.h>
#include <avahi-common/malloc.h>
#include <avahi-common/simple-watch.h>
#include <avahi-common/strlst.h>
#endif

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

#define NMOS_MAX_SENDERS 32
#define NMOS_MAX_RECEIVERS 32
#define NMOS_MAX_HOSTS 8
#define NMOS_MAX_FUNCS 8
#define NMOS_MAX_LOGCATS 8
#define NMOS_MAX_LEGS 2
#define NMOS_SDP_SZ 4096
#define NMOS_REQ_HDR_MAX 16384
#define NMOS_REQ_BODY_MAX (256 * 1024)
#define NMOS_JSON_BUFSZ (128 * 1024)
#define NMOS_DEFAULT_PORT 3212
#define NMOS_DEFAULT_RTP_PORT 5004
#define NMOS_POLL_MS 200
#define NMOS_MAX_REGS 8 /* discovered Registration APIs kept as failover candidates */
/* What one registry can hold for this node: node, device, 3 per sender, 1 per receiver. */
#define NMOS_MAX_REG_ITEMS (2 + 3 * NMOS_MAX_SENDERS + NMOS_MAX_RECEIVERS)
#define NMOS_REG_BASE "/x-nmos/registration/v1.3"

enum { RES_SENDER = 1, RES_RECEIVER = 2 };
/* Registration API resource types, parents first (Registration API RAML resourceType). */
enum { RT_NODE, RT_DEVICE, RT_SOURCE, RT_FLOW, RT_SENDER, RT_RECEIVER };
static const char *const k_reg_types[] = {"nodes", "devices", "sources",
                                          "flows", "senders", "receivers"};

/* A discovered Registration API. */
struct RegPeer {
    char host[64];
    unsigned port;
    int pri;
    unsigned rnd; /* orders equal priorities randomly (IS-04 Discovery: Registered Operation) */
    int bad;      /* failed since the last full round of candidates */
};

/* A resource the current registry accepted. */
struct RegItem {
    int rt;
    char id[40];
};
enum { ACT_NONE = 0, ACT_IMMEDIATE, ACT_ABSOLUTE, ACT_RELATIVE };

struct Buf {
    char *p;
    size_t n;
    size_t i;
    int overflow;
};

/* One IS-05 RTP leg. Strings: "" is JSON null, "auto" is auto; ports: -1 is auto. */
struct NmosLeg {
    char source_ip[64];
    char dest_ip[64];  /* sender destination_ip / receiver multicast_ip */
    char iface_ip[64]; /* receiver interface_ip */
    int source_port;
    int dest_port;
    int rtp_enabled;
};

/* An IS-05 /staged or /active endpoint. */
struct NmosConn {
    char peer_id[40]; /* sender: receiver_id, receiver: sender_id; "" is null */
    int master_enable;
    int mode;
    char requested_time[32];
    char activation_time[32];
    struct NmosLeg legs[NMOS_MAX_LEGS];
    int has_tf;
    char tf_data[NMOS_SDP_SZ];
};

struct NmosResource {
    int used;
    int kind;
    int is_video;
    char uuid[40];
    char nvds_id[80];
    char source_uuid[40];
    char flow_uuid[40];
    char group_hint[128];
    char sdp[NMOS_SDP_SZ];
    char version[48];
    int num_legs;
    char leg_iface[NMOS_MAX_LEGS][64]; /* what "auto" interface resolves to */
    char leg_dest[NMOS_MAX_LEGS][64];  /* what sender "auto" destination resolves to */
    struct NmosConn staged;
    struct NmosConn active;
    int sched_pending;
    struct timespec sched_at;
};

struct NmosImpl {
    NvDsNmosNodeServer *owner;
    int listen_fd;
    unsigned port;
    int stop;
    int thread_started;
    pthread_t thread;
    pthread_mutex_t mu;
    char host_name[256];
    char seed[256];
    char host_addrs[NMOS_MAX_HOSTS][64];
    unsigned num_host_addrs;
    char node_id[40];
    char device_id[40];
    char version[48];
    char iface_name[16];
    char port_id[24];
    nmos_connection_rtp_activation_callback rtp_cb;
    nmos_logging_callback log_cb;
    int log_level;
    char log_categories[NMOS_MAX_LOGCATS][64];
    unsigned num_log_categories;
    int have_asset;
    char manufacturer[128];
    char product[128];
    char instance_id[128];
    char functions[NMOS_MAX_FUNCS][64];
    unsigned num_functions;
    struct NmosResource senders[NMOS_MAX_SENDERS];
    struct NmosResource receivers[NMOS_MAX_RECEIVERS];
    /* Registration / DNS-SD. have_reg and friends are written on the reg thread. */
    int gen;
    int posted_gen;
    int heartbeat_sec;
    int ptp_domain;
    int have_reg;
    int reg_pri;
    char reg_host[64];
    unsigned reg_port;
    struct RegPeer regs[NMOS_MAX_REGS];
    int nregs;
    int reg_cur;
    int probe;     /* first contact after a failover is a heartbeat */
    int backoff_n; /* consecutive rounds in which every registry failed */
    long backoff_ms;
    struct timespec backoff_at;
    unsigned rnd;
    /* What the registry accepted. Before a round every entry is still on the node (the
     * removed ones were DELETEd), and a round adds at most what the node holds. */
    struct RegItem done[2 * NMOS_MAX_REG_ITEMS];
    int ndone;
    int have_sys;
    int sys_pri;
    char sys_host[64];
    unsigned sys_port;
    int sys_done;
    int reg_thread_started;
    pthread_t reg_thread;
    struct timespec started_mono;
    struct timespec last_hb;
    int have_hb;
    char adv_name[64];
    int adv_try;
    int browsers_up;
    void *avahi_client;
    void *avahi_group;
    void *avahi_browsers[3];
    void *apoll;
};

/* ------------------------------------------------------------ utilities --- */

static void copy_str(char *dst, size_t n, const char *src)
{
    size_t len = strlen(src);

    if (len >= n)
        len = n - 1;
    memmove(dst, src, len);
    dst[len] = 0;
}

static void copy_n(char *dst, size_t n, const char *src, size_t len)
{
    if (len >= n)
        len = n - 1;
    memcpy(dst, src, len);
    dst[len] = 0;
}

static void hash128(const char *s, unsigned char out[16])
{
    uint64_t h1 = 14695981039346656037ULL;
    uint64_t h2 = 1099511628211ULL;
    const unsigned char *p = (const unsigned char *)(s ? s : "");

    for (; *p; p++) {
        h1 ^= *p;
        h1 *= 1099511628211ULL;
        h2 ^= (uint64_t)(*p) + 0x9e;
        h2 *= 14695981039346656037ULL;
        h1 ^= h2 >> 17;
        h2 ^= h1 << 13;
    }
    memcpy(out, &h1, 8);
    memcpy(out + 8, &h2, 8);
}

static void uuid_fmt(char out[40], unsigned char b[16], int version)
{
    b[6] = (unsigned char)((b[6] & 0x0f) | (version << 4));
    b[8] = (unsigned char)((b[8] & 0x3f) | 0x80);
    snprintf(out, 40, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0],
             b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13],
             b[14], b[15]);
}

static void uuid_name(char out[40], const char *seed, const char *kind, const char *name)
{
    char buf[640];
    unsigned char h[16];

    snprintf(buf, sizeof buf, "%s|%s|%s", seed ? seed : "", kind ? kind : "", name ? name : "");
    hash128(buf, h);
    uuid_fmt(out, h, 5);
}

/* ^[0-9a-f]{8}-[0-9a-f]{4}-[1-5][0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$ */
static int is_uuid(const char *s)
{
    static const char *pat = "xxxxxxxx-xxxx-Vxxx-Yxxx-xxxxxxxxxxxx";
    size_t i;

    if (!s || strlen(s) != 36)
        return 0;
    for (i = 0; i < 36; i++) {
        char c = s[i];
        if (pat[i] == '-') {
            if (c != '-')
                return 0;
        }
        else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return 0;
        else if (pat[i] == 'V' && !(c >= '1' && c <= '5'))
            return 0;
        else if (pat[i] == 'Y' && !strchr("89ab", c))
            return 0;
    }
    return 1;
}

/* 32 hex digits and a NUL into out. */
static void random_seed(char out[33])
{
    unsigned char b[16];
    FILE *f = fopen("/dev/urandom", "rb");
    struct timespec ts;
    int i;

    memset(b, 0, sizeof b);
    if (f) {
        if (fread(b, 1, sizeof b, f) != sizeof b)
            memset(b, 0, sizeof b);
        fclose(f);
    }
    if (b[0] == 0 && b[1] == 0) {
        clock_gettime(CLOCK_REALTIME, &ts);
        memcpy(b, &ts, sizeof ts < sizeof b ? sizeof ts : sizeof b);
        b[8] ^= (unsigned char)(getpid() & 0xff);
        b[9] ^= (unsigned char)((getpid() >> 8) & 0xff);
    }
    for (i = 0; i < 16; i++)
        snprintf(out + i * 2, 3, "%02x", b[i]);
}

/* NMOS timestamps are TAI "<seconds>:<nanoseconds>". */
static void tai_now(struct timespec *ts)
{
#ifdef CLOCK_TAI
    if (clock_gettime(CLOCK_TAI, ts) == 0)
        return;
#endif
    clock_gettime(CLOCK_REALTIME, ts);
}

static void tai_fmt(char *out, size_t n, const struct timespec *ts)
{
    snprintf(out, n, "%lld:%ld", (long long)ts->tv_sec, (long)ts->tv_nsec);
}

static int tai_parse(const char *s, struct timespec *ts)
{
    long long sec = 0, nsec = 0;
    int digits = 0;

    if (!s || !isdigit((unsigned char)*s))
        return 0;
    for (; isdigit((unsigned char)*s); s++) {
        if (sec > 1000000000000LL)
            return 0;
        sec = sec * 10 + (*s - '0');
    }
    if (*s++ != ':' || !isdigit((unsigned char)*s))
        return 0;
    for (; isdigit((unsigned char)*s); s++, digits++) {
        if (digits >= 9)
            return 0;
        nsec = nsec * 10 + (*s - '0');
    }
    if (*s)
        return 0;
    ts->tv_sec = (time_t)sec;
    ts->tv_nsec = (long)nsec;
    return 1;
}

static int ts_before(const struct timespec *a, const struct timespec *b)
{
    return a->tv_sec < b->tv_sec || (a->tv_sec == b->tv_sec && a->tv_nsec < b->tv_nsec);
}

static void nmos_version_now(char *out, size_t n)
{
    struct timespec ts;

    tai_now(&ts);
    tai_fmt(out, n, &ts);
}

static in_addr_t parse_ip(const char *ip, int *ok)
{
    struct in_addr addr;

    *ok = 1;
    if (!ip || !ip[0] || strcmp(ip, "localhost") == 0)
        return htonl(INADDR_LOOPBACK);
    if (strcmp(ip, "0.0.0.0") == 0)
        return htonl(INADDR_ANY);
    if (inet_pton(AF_INET, ip, &addr) == 1)
        return addr.s_addr;
    *ok = 0;
    return htonl(INADDR_LOOPBACK);
}

static int is_ip(const char *s)
{
    unsigned char tmp[16];

    return s && (inet_pton(AF_INET, s, tmp) == 1 || inet_pton(AF_INET6, s, tmp) == 1);
}

static int is_multicast(const char *s)
{
    struct in_addr a4;

    if (!s || !s[0])
        return 0;
    if (inet_pton(AF_INET, s, &a4) == 1)
        return (ntohl(a4.s_addr) >> 28) == 0xe;
    return strncasecmp(s, "ff", 2) == 0 && strchr(s, ':') != NULL;
}

static const char *ip_type(const char *addr)
{
    return strchr(addr, ':') ? "IP6" : "IP4";
}

/* ---------------------------------------------------------------- output --- */

static void bputc(struct Buf *b, char c)
{
    if (b->i + 1 < b->n) {
        b->p[b->i++] = c;
        b->p[b->i] = 0;
    }
    else {
        b->overflow = 1;
    }
}

static void bputs(struct Buf *b, const char *s)
{
    while (*s)
        bputc(b, *s++);
}

static void bputn(struct Buf *b, const char *s, size_t n)
{
    while (n--)
        bputc(b, *s++);
}

static void bprintf(struct Buf *b, const char *fmt, ...)
{
    va_list ap;
    int n;

    va_start(ap, fmt);
    n = vsnprintf(b->p + b->i, b->n - b->i, fmt, ap);
    va_end(ap);
    if ((size_t)n >= b->n - b->i) {
        b->overflow = 1;
        b->i = b->n ? b->n - 1 : 0;
        if (b->n)
            b->p[b->i] = 0;
        return;
    }
    b->i += (size_t)n;
}

static void bjson_str(struct Buf *b, const char *s)
{
    const unsigned char *p;

    bputc(b, '"');
    p = (const unsigned char *)(s ? s : "");
    for (; *p; p++) {
        if (*p == '"' || *p == '\\') {
            bputc(b, '\\');
            bputc(b, (char)*p);
        }
        else if (*p == '\n')
            bputs(b, "\\n");
        else if (*p == '\r')
            bputs(b, "\\r");
        else if (*p == '\t')
            bputs(b, "\\t");
        else if (*p < 0x20)
            bprintf(b, "\\u%04x", *p);
        else
            bputc(b, (char)*p);
    }
    bputc(b, '"');
}

static void bjson_str_or_null(struct Buf *b, const char *s)
{
    if (!s || !s[0])
        bputs(b, "null");
    else
        bjson_str(b, s);
}

/* ------------------------------------------------------------------ SDP --- */

static size_t line_len(const char *p)
{
    size_t n = 0;

    while (p[n] && p[n] != '\r' && p[n] != '\n')
        n++;
    return n;
}

static const char *line_next(const char *p)
{
    const char *e = strchr(p, '\n');
    return e ? e + 1 : NULL;
}

static int starts(const char *s, size_t len, const char *pfx)
{
    size_t n = strlen(pfx);
    return len >= n && strncmp(s, pfx, n) == 0;
}

static int sdp_get(const char *sdp, const char *key, char *out, size_t n)
{
    char prefix[96];
    const char *p;
    size_t plen, len;

    snprintf(prefix, sizeof prefix, "a=%s:", key);
    plen = strlen(prefix);
    for (p = sdp; p && *p; p = line_next(p)) {
        len = line_len(p);
        if (starts(p, len, prefix)) {
            copy_n(out, n, p + plen, len - plen);
            return 1;
        }
    }
    out[0] = 0;
    return 0;
}

static int sdp_media_is(const char *sdp, const char *media)
{
    const char *p;
    size_t n;

    n = strlen(media);
    for (p = sdp; p && *p; p = line_next(p)) {
        if (p[0] == 'm' && p[1] == '=' && strncmp(p + 2, media, n) == 0)
            return 1;
    }
    return 0;
}

/* The idx-th whitespace-separated token of line[0..len). */
static int token(const char *line, size_t len, int idx, char *out, size_t n)
{
    size_t i = 0, s;
    int t = 0;

    while (i < len) {
        while (i < len && (line[i] == ' ' || line[i] == '\t'))
            i++;
        if (i >= len)
            break;
        s = i;
        while (i < len && line[i] != ' ' && line[i] != '\t')
            i++;
        if (t++ == idx) {
            copy_n(out, n, line + s, i - s);
            return 1;
        }
    }
    if (n)
        out[0] = 0;
    return 0;
}

/* Transport description of one m= section. */
struct SdpLeg {
    int port;
    int has_c;
    int inactive;
    int src_port;
    char addr[64];
    char sf_src[64];
    char iface[64];
};

static void c_addr(const char *line, size_t len, char *out, size_t n)
{
    char *slash;

    token(line + 2, len - 2, 2, out, n); /* c=IN IP4 <addr>[/ttl] */
    slash = strchr(out, '/');
    if (slash)
        *slash = 0;
}

static int sdp_parse_legs(const char *sdp, struct SdpLeg legs[NMOS_MAX_LEGS])
{
    char sess_addr[64] = "", sess_iface[64] = "", tok[64];
    const char *p;
    int mi = -1, count = 0;

    memset(legs, 0, sizeof(struct SdpLeg) * NMOS_MAX_LEGS);
    for (p = sdp; p && *p; p = line_next(p)) {
        size_t len = line_len(p);
        struct SdpLeg *L = (mi >= 0 && mi < NMOS_MAX_LEGS) ? &legs[mi] : NULL;

        if (starts(p, len, "m=")) {
            mi++;
            if (mi < NMOS_MAX_LEGS) {
                L = &legs[mi];
                count = mi + 1;
                token(p + 2, len - 2, 1, tok, sizeof tok);
                L->port = atoi(tok);
                L->src_port = -1;
                copy_str(L->addr, sizeof L->addr, sess_addr);
                copy_str(L->iface, sizeof L->iface, sess_iface);
            }
        }
        else if (starts(p, len, "c=")) {
            if (mi < 0)
                c_addr(p, len, sess_addr, sizeof sess_addr);
            else if (L) {
                c_addr(p, len, L->addr, sizeof L->addr);
                L->has_c = 1;
            }
        }
        else if (starts(p, len, "a=x-nvds-iface-ip:")) {
            if (mi < 0)
                copy_n(sess_iface, sizeof sess_iface, p + 18, len - 18);
            else if (L)
                copy_n(L->iface, sizeof L->iface, p + 18, len - 18);
        }
        else if (L && starts(p, len, "a=x-nvds-src-port:")) {
            copy_n(tok, sizeof tok, p + 18, len - 18);
            L->src_port = atoi(tok);
        }
        else if (L && starts(p, len, "a=source-filter:")) {
            /* a=source-filter: incl IN IP4 <dest> <src> (RFC 4570) */
            token(p + 16, len - 16, 0, tok, sizeof tok);
            if (strcmp(tok, "incl") == 0)
                token(p + 16, len - 16, 4, L->sf_src, sizeof L->sf_src);
        }
        else if (L && len == 10 && strncmp(p, "a=inactive", 10) == 0)
            L->inactive = 1;
    }
    return count;
}

/* Media information of the first m= section (ST 2110-20 / -30 fmtp, rtpmap). */
struct MediaInfo {
    int width, height, depth;
    long rate_num, rate_den;
    int interlace, segmented;
    char sampling[32];
    char colorimetry[32];
    char tcs[32];
    char encoding[16];
    long clock;
    int channels;
};

static void fmtp_param(struct MediaInfo *mi, const char *kv, size_t len)
{
    char key[32], val[48];
    const char *eq;

    while (len && (*kv == ' ' || *kv == '\t')) {
        kv++;
        len--;
    }
    while (len && (kv[len - 1] == ' ' || kv[len - 1] == '\t'))
        len--;
    if (!len)
        return;
    eq = memchr(kv, '=', len);
    if (!eq) {
        copy_n(key, sizeof key, kv, len);
        if (strcmp(key, "interlace") == 0)
            mi->interlace = 1;
        else if (strcmp(key, "segmented") == 0)
            mi->segmented = 1;
        return;
    }
    copy_n(key, sizeof key, kv, (size_t)(eq - kv));
    copy_n(val, sizeof val, eq + 1, len - (size_t)(eq - kv) - 1);
    if (strcmp(key, "width") == 0)
        mi->width = atoi(val);
    else if (strcmp(key, "height") == 0)
        mi->height = atoi(val);
    else if (strcmp(key, "depth") == 0)
        mi->depth = atoi(val);
    else if (strcmp(key, "sampling") == 0)
        copy_str(mi->sampling, sizeof mi->sampling, val);
    else if (strcmp(key, "colorimetry") == 0)
        copy_str(mi->colorimetry, sizeof mi->colorimetry, val);
    else if (strcmp(key, "TCS") == 0)
        copy_str(mi->tcs, sizeof mi->tcs, val);
    else if (strcmp(key, "exactframerate") == 0) {
        char *slash = strchr(val, '/');
        mi->rate_num = atol(val);
        mi->rate_den = slash ? atol(slash + 1) : 1;
        if (mi->rate_den <= 0)
            mi->rate_den = 1;
    }
}

static void sdp_media_info(const char *sdp, struct MediaInfo *mi)
{
    const char *p;
    int media = 0;

    memset(mi, 0, sizeof *mi);
    for (p = sdp; p && *p; p = line_next(p)) {
        size_t len = line_len(p);

        if (starts(p, len, "m=")) {
            if (media++)
                break;
        }
        else if (media && starts(p, len, "a=rtpmap:") && !mi->encoding[0]) {
            /* a=rtpmap:<pt> <encoding>/<clock>[/<channels>] */
            char enc[64], *s1, *s2;
            token(p + 9, len - 9, 1, enc, sizeof enc);
            s1 = strchr(enc, '/');
            if (s1) {
                *s1++ = 0;
                mi->clock = atol(s1);
                s2 = strchr(s1, '/');
                mi->channels = s2 ? atoi(s2 + 1) : 1;
            }
            copy_str(mi->encoding, sizeof mi->encoding, enc);
        }
        else if (media && starts(p, len, "a=fmtp:")) {
            const char *q = memchr(p, ' ', len);
            size_t rest;
            if (!q)
                continue;
            q++;
            rest = len - (size_t)(q - p);
            while (rest) {
                const char *semi = memchr(q, ';', rest);
                size_t seg = semi ? (size_t)(semi - q) : rest;
                fmtp_param(mi, q, seg);
                if (!semi)
                    break;
                rest -= seg + 1;
                q = semi + 1;
            }
        }
    }
    /* Where the fmtp is silent, the ST 2110-20 defaults of the sample configs. */
    if (mi->width <= 0)
        mi->width = 1920;
    if (mi->height <= 0)
        mi->height = 1080;
    if (mi->depth <= 0)
        mi->depth = 10;
    if (!mi->sampling[0])
        copy_str(mi->sampling, sizeof mi->sampling, "YCbCr-4:2:2");
    if (!mi->colorimetry[0])
        copy_str(mi->colorimetry, sizeof mi->colorimetry, "BT709");
    if (!(mi->encoding[0] == 'L' && isdigit((unsigned char)mi->encoding[1])))
        copy_str(mi->encoding, sizeof mi->encoding, "L24");
    if (mi->clock <= 0)
        mi->clock = 48000;
    if (mi->channels <= 0)
        mi->channels = 1;
}

/* gmid of 'a=ts-refclk:ptp=IEEE1588-2008:<gmid>[:<domain>]', lower-cased. */
static int sdp_ptp_gmid(const char *sdp, char gmid[24])
{
    static const char pfx[] = "a=ts-refclk:ptp=IEEE1588-2008:";
    const char *p;
    int i;

    for (p = sdp; p && *p; p = line_next(p)) {
        size_t len = line_len(p);
        const char *g = p + sizeof pfx - 1;

        if (!starts(p, len, pfx) || len < sizeof pfx - 1 + 23)
            continue;
        for (i = 0; i < 23; i++) {
            char c = (char)tolower((unsigned char)g[i]);
            if (i % 3 == 2 ? c != '-' : !isxdigit((unsigned char)c))
                break;
            gmid[i] = c;
        }
        if (i == 23 && (len == sizeof pfx - 1 + 23 || g[23] == ':')) {
            gmid[23] = 0;
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------ JSON output --- */

static void json_asset_tags(struct Buf *b, const struct NmosImpl *im, const char *group_hint)
{
    unsigned i;

    bputs(b, "\"tags\":{");
    if (im->have_asset) {
        bputs(b, "\"urn:x-nmos:tag:asset:manufacturer/v1.0\":[");
        bjson_str(b, im->manufacturer);
        bputs(b, "],\"urn:x-nmos:tag:asset:product/v1.0\":[");
        bjson_str(b, im->product);
        bputs(b, "],\"urn:x-nmos:tag:asset:instance-id/v1.0\":[");
        bjson_str(b, im->instance_id);
        bputs(b, "],\"urn:x-nmos:tag:asset:function/v1.0\":[");
        for (i = 0; i < im->num_functions; i++) {
            if (i)
                bputc(b, ',');
            bjson_str(b, im->functions[i]);
        }
        bputc(b, ']');
        if (group_hint && group_hint[0])
            bputc(b, ',');
    }
    if (group_hint && group_hint[0]) {
        bputs(b, "\"urn:x-nmos:tag:grouphint/v1.0\":[");
        bjson_str(b, group_hint);
        bputc(b, ']');
    }
    bputc(b, '}');
}

static const char *fmt_urn(const struct NmosResource *r)
{
    return r->is_video ? "urn:x-nmos:format:video" : "urn:x-nmos:format:audio";
}

static void media_type(const struct NmosResource *r, char *out, size_t n)
{
    struct MediaInfo mi;

    if (r->is_video) {
        copy_str(out, n, "video/raw");
        return;
    }
    sdp_media_info(r->sdp, &mi);
    snprintf(out, n, "audio/%s", mi.encoding);
}

static const char *primary_host(const struct NmosImpl *im)
{
    return im->num_host_addrs ? im->host_addrs[0] : "127.0.0.1";
}

static void json_clocks(struct Buf *b, const struct NmosImpl *im)
{
    char gmid[24];
    int i;

    for (i = 0; i < NMOS_MAX_SENDERS; i++) {
        if (im->senders[i].used && sdp_ptp_gmid(im->senders[i].sdp, gmid)) {
            bputs(b, "\"clocks\":[{\"name\":\"clk0\",\"ref_type\":\"ptp\",\"traceable\":false,"
                     "\"version\":\"IEEE1588-2008\",\"gmid\":");
            bjson_str(b, gmid);
            bputs(b, ",\"locked\":true}]");
            return;
        }
    }
    bputs(b, "\"clocks\":[{\"name\":\"clk0\",\"ref_type\":\"internal\"}]");
}

static void json_self(struct Buf *b, const struct NmosImpl *im)
{
    unsigned i;

    bputs(b, "{\"id\":");
    bjson_str(b, im->node_id);
    bputs(b, ",\"version\":");
    bjson_str(b, im->version);
    bputs(b, ",\"label\":");
    bjson_str(b, im->host_name);
    bputs(b, ",\"description\":");
    bjson_str(b, im->host_name);
    bputc(b, ',');
    json_asset_tags(b, im, NULL);
    bputs(b, ",\"href\":\"http://");
    bputs(b, primary_host(im));
    bprintf(b, ":%u/\"", im->port);
    bputs(b, ",\"hostname\":");
    bjson_str(b, im->host_name);
    bputs(b, ",\"caps\":{},\"api\":{\"versions\":[\"v1.3\"],\"endpoints\":[");
    for (i = 0; i < im->num_host_addrs; i++) {
        if (i)
            bputc(b, ',');
        bputs(b, "{\"host\":");
        bjson_str(b, im->host_addrs[i]);
        bprintf(b, ",\"port\":%u,\"protocol\":\"http\"}", im->port);
    }
    bputs(b, "]},\"services\":[{\"href\":\"http://");
    bputs(b, primary_host(im));
    bprintf(b, ":%u/x-nmos/connection/v1.1/\",", im->port);
    bputs(b, "\"type\":\"urn:x-nmos:service:connection/v1.1\"}],");
    json_clocks(b, im);
    bputs(b, ",\"interfaces\":[{\"name\":");
    bjson_str(b, im->iface_name);
    bputs(b, ",\"chassis_id\":null,\"port_id\":");
    bjson_str(b, im->port_id);
    bputs(b, "}]}");
}

static void json_uuids(struct Buf *b, const struct NmosResource *arr, int maxn, int slash)
{
    int i, first = 1;

    bputc(b, '[');
    for (i = 0; i < maxn; i++) {
        if (!arr[i].used)
            continue;
        if (!first)
            bputc(b, ',');
        first = 0;
        bprintf(b, "\"%s%s\"", arr[i].uuid, slash ? "/" : "");
    }
    bputc(b, ']');
}

static void json_device(struct Buf *b, const struct NmosImpl *im)
{
    bputs(b, "{\"id\":");
    bjson_str(b, im->device_id);
    bputs(b, ",\"version\":");
    bjson_str(b, im->version);
    bputs(b, ",\"label\":");
    bjson_str(b, im->host_name);
    bputs(b, ",\"description\":");
    bjson_str(b, im->host_name);
    bputc(b, ',');
    json_asset_tags(b, im, NULL);
    bputs(b, ",\"type\":\"urn:x-nmos:device:generic\",\"node_id\":");
    bjson_str(b, im->node_id);
    bputs(b, ",\"senders\":");
    json_uuids(b, im->senders, NMOS_MAX_SENDERS, 0);
    bputs(b, ",\"receivers\":");
    json_uuids(b, im->receivers, NMOS_MAX_RECEIVERS, 0);
    bputs(b, ",\"controls\":[{\"href\":\"http://");
    bputs(b, primary_host(im));
    bprintf(b, ":%u/x-nmos/connection/v1.1/\",", im->port);
    bputs(b, "\"type\":\"urn:x-nmos:control:sr-ctrl/v1.1\"}]}");
}

static void json_resource_core(struct Buf *b, const struct NmosImpl *im,
                               const struct NmosResource *r, const char *id)
{
    bputs(b, "{\"id\":");
    bjson_str(b, id);
    bputs(b, ",\"version\":");
    bjson_str(b, r->version[0] ? r->version : im->version);
    bputs(b, ",\"label\":");
    bjson_str(b, r->nvds_id);
    bputs(b, ",\"description\":");
    bjson_str(b, r->nvds_id);
    bputc(b, ',');
    json_asset_tags(b, im, r->group_hint);
}

static void json_sender(struct Buf *b, const struct NmosImpl *im, const struct NmosResource *r)
{
    json_resource_core(b, im, r, r->uuid);
    bputs(b, ",\"caps\":{},\"flow_id\":");
    bjson_str(b, r->flow_uuid);
    bputs(b, ",\"transport\":\"urn:x-nmos:transport:rtp\",\"device_id\":");
    bjson_str(b, im->device_id);
    bputs(b, ",\"manifest_href\":\"http://");
    bputs(b, primary_host(im));
    bprintf(b, ":%u/x-nmos/connection/v1.1/single/senders/", im->port);
    bputs(b, r->uuid);
    bputs(b, "/transportfile\",\"interface_bindings\":[");
    bjson_str(b, im->iface_name);
    bputs(b, "],\"subscription\":{\"receiver_id\":");
    bjson_str_or_null(b, r->active.peer_id);
    bputs(b, ",\"active\":");
    bputs(b, r->active.master_enable ? "true" : "false");
    bputs(b, "}}");
}

static void json_enum_int(struct Buf *b, const char *urn, long v)
{
    bprintf(b, "\"%s\":{\"enum\":[%ld]}", urn, v);
}

static void json_enum_str(struct Buf *b, const char *urn, const char *s)
{
    bprintf(b, "\"%s\":{\"enum\":[", urn);
    bjson_str(b, s);
    bputs(b, "]}");
}

/* One BCP-004-01 constraint set describing the SDP this receiver was given. */
static void json_receiver_caps(struct Buf *b, const struct NmosResource *r, const char *mt)
{
    struct MediaInfo mi;

    sdp_media_info(r->sdp, &mi);
    bputs(b, ",\"caps\":{\"media_types\":[");
    bjson_str(b, mt);
    bputs(b, "],\"version\":");
    bjson_str(b, r->version[0] ? r->version : "0:0");
    bputs(b, ",\"constraint_sets\":[{");
    bputs(b, "\"urn:x-nmos:cap:meta:label\":");
    bjson_str(b, "SDP format");
    if (r->is_video) {
        bputc(b, ',');
        json_enum_int(b, "urn:x-nmos:cap:format:frame_width", mi.width);
        bputc(b, ',');
        json_enum_int(b, "urn:x-nmos:cap:format:frame_height", mi.height);
        bputc(b, ',');
        json_enum_str(b, "urn:x-nmos:cap:format:interlace_mode",
                      mi.interlace ? "interlaced_tff" : "progressive");
        if (mi.rate_num > 0 && mi.rate_den > 0) {
            bprintf(b,
                    ",\"urn:x-nmos:cap:format:grain_rate\":{\"enum\":[{\"numerator\":%ld,"
                    "\"denominator\":%ld}]}",
                    mi.rate_num, mi.rate_den);
        }
        if (mi.sampling[0]) {
            bputc(b, ',');
            json_enum_str(b, "urn:x-nmos:cap:format:color_sampling", mi.sampling);
        }
        if (mi.depth > 0) {
            bputc(b, ',');
            json_enum_int(b, "urn:x-nmos:cap:format:component_depth", mi.depth);
        }
        if (mi.colorimetry[0]) {
            bputc(b, ',');
            json_enum_str(b, "urn:x-nmos:cap:format:colorspace", mi.colorimetry);
        }
        if (mi.tcs[0]) {
            bputc(b, ',');
            json_enum_str(b, "urn:x-nmos:cap:format:transfer_characteristic", mi.tcs);
        }
    }
    else {
        if (mi.channels > 0) {
            bputc(b, ',');
            json_enum_int(b, "urn:x-nmos:cap:format:channel_count", mi.channels);
        }
        if (mi.clock > 0) {
            bprintf(b,
                    ",\"urn:x-nmos:cap:format:sample_rate\":{\"enum\":[{\"numerator\":%ld,"
                    "\"denominator\":1}]}",
                    mi.clock);
        }
    }
    bputs(b, "}]}}");
}

static void json_receiver(struct Buf *b, const struct NmosImpl *im, const struct NmosResource *r)
{
    char mt[32];

    media_type(r, mt, sizeof mt);
    json_resource_core(b, im, r, r->uuid);
    bputs(b, ",\"device_id\":");
    bjson_str(b, im->device_id);
    bputs(b, ",\"transport\":\"urn:x-nmos:transport:rtp\",\"interface_bindings\":[");
    bjson_str(b, im->iface_name);
    bputs(b, "],\"subscription\":{\"sender_id\":");
    bjson_str_or_null(b, r->active.peer_id);
    bputs(b, ",\"active\":");
    bputs(b, r->active.master_enable ? "true" : "false");
    bputs(b, "},\"format\":");
    bjson_str(b, fmt_urn(r));
    json_receiver_caps(b, r, mt);
}

static void json_source(struct Buf *b, const struct NmosImpl *im, const struct NmosResource *r)
{
    struct MediaInfo mi;
    int i;

    json_resource_core(b, im, r, r->source_uuid);
    bputs(b, ",\"format\":");
    bjson_str(b, fmt_urn(r));
    bputs(b, ",\"caps\":{},\"parents\":[],\"device_id\":");
    bjson_str(b, im->device_id);
    bputs(b, ",\"clock_name\":\"clk0\"");
    if (!r->is_video) {
        sdp_media_info(r->sdp, &mi);
        bputs(b, ",\"channels\":[");
        for (i = 0; i < mi.channels && i < 64; i++)
            bprintf(b, "%s{\"label\":\"Channel %d\"}", i ? "," : "", i + 1);
        bputc(b, ']');
    }
    bputc(b, '}');
}

/* IS-04 flow_video_raw components from the ST 2110-20 sampling. */
static void json_components(struct Buf *b, const struct MediaInfo *mi)
{
    const char *names[3] = {"Y", "Cb", "Cr"};
    int n = 3, cw = mi->width, ch = mi->height, i;
    const char *s = mi->sampling;

    if (strncmp(s, "CL", 2) == 0)
        s += 2;
    if (strncmp(s, "ICtCp", 5) == 0) {
        names[0] = "I";
        names[1] = "Ct";
        names[2] = "Cp";
    }
    if (strcmp(s, "RGB") == 0) {
        names[0] = "R";
        names[1] = "G";
        names[2] = "B";
    }
    else if (strcmp(s, "KEY") == 0) {
        names[0] = "A";
        n = 1;
    }
    else if (strstr(s, "4:2:2")) {
        cw = mi->width / 2;
    }
    else if (strstr(s, "4:2:0")) {
        cw = mi->width / 2;
        ch = mi->height / 2;
    }
    bputs(b, "\"components\":[");
    for (i = 0; i < n; i++)
        bprintf(b, "%s{\"name\":\"%s\",\"width\":%d,\"height\":%d,\"bit_depth\":%d}", i ? "," : "",
                names[i], i ? cw : mi->width, i ? ch : mi->height, mi->depth);
    bputc(b, ']');
}

static void json_flow(struct Buf *b, const struct NmosImpl *im, const struct NmosResource *r)
{
    struct MediaInfo mi;
    char mt[32];

    sdp_media_info(r->sdp, &mi);
    media_type(r, mt, sizeof mt);
    json_resource_core(b, im, r, r->flow_uuid);
    bputs(b, ",\"format\":");
    bjson_str(b, fmt_urn(r));
    bputs(b, ",\"parents\":[],\"source_id\":");
    bjson_str(b, r->source_uuid);
    bputs(b, ",\"device_id\":");
    bjson_str(b, im->device_id);
    bputs(b, ",\"media_type\":");
    bjson_str(b, mt);
    if (r->is_video) {
        if (mi.rate_num > 0)
            bprintf(b, ",\"grain_rate\":{\"numerator\":%ld,\"denominator\":%ld}", mi.rate_num,
                    mi.rate_den);
        bprintf(b, ",\"frame_width\":%d,\"frame_height\":%d,\"interlace_mode\":\"%s\"", mi.width,
                mi.height,
                mi.segmented   ? "interlaced_psf"
                : mi.interlace ? "interlaced_tff"
                               : "progressive");
        bputs(b, ",\"colorspace\":");
        bjson_str(b, mi.colorimetry);
        if (mi.tcs[0]) {
            bputs(b, ",\"transfer_characteristic\":");
            bjson_str(b, mi.tcs);
        }
        bputc(b, ',');
        json_components(b, &mi);
    }
    else {
        bprintf(b, ",\"sample_rate\":{\"numerator\":%ld,\"denominator\":1},\"bit_depth\":%d",
                mi.clock, atoi(mi.encoding + 1));
    }
    bputc(b, '}');
}

/* IS-05 --------------------------------------------------------------------- */

static const char *mode_str(int mode)
{
    switch (mode) {
        case ACT_IMMEDIATE:
            return "activate_immediate";
        case ACT_ABSOLUTE:
            return "activate_scheduled_absolute";
        case ACT_RELATIVE:
            return "activate_scheduled_relative";
        default:
            return NULL;
    }
}

static void json_port(struct Buf *b, int port)
{
    if (port < 0)
        bputs(b, "\"auto\"");
    else
        bprintf(b, "%d", port);
}

static void json_leg(struct Buf *b, const struct NmosResource *r, const struct NmosLeg *L)
{
    if (r->kind == RES_SENDER) {
        bputs(b, "{\"source_ip\":");
        bjson_str(b, L->source_ip[0] ? L->source_ip : "auto");
        bputs(b, ",\"destination_ip\":");
        bjson_str(b, L->dest_ip[0] ? L->dest_ip : "auto");
        bputs(b, ",\"source_port\":");
        json_port(b, L->source_port);
    }
    else {
        bputs(b, "{\"source_ip\":");
        bjson_str_or_null(b, L->source_ip);
        bputs(b, ",\"multicast_ip\":");
        bjson_str_or_null(b, L->dest_ip);
        bputs(b, ",\"interface_ip\":");
        bjson_str(b, L->iface_ip[0] ? L->iface_ip : "auto");
    }
    bputs(b, ",\"destination_port\":");
    json_port(b, L->dest_port);
    bputs(b, ",\"rtp_enabled\":");
    bputs(b, L->rtp_enabled ? "true" : "false");
    bputc(b, '}');
}

static void json_conn(struct Buf *b, const struct NmosResource *r, const struct NmosConn *c,
                      int mode, const char *requested, const char *activated)
{
    int i;

    bputs(b, r->kind == RES_SENDER ? "{\"receiver_id\":" : "{\"sender_id\":");
    bjson_str_or_null(b, c->peer_id);
    bputs(b, ",\"master_enable\":");
    bputs(b, c->master_enable ? "true" : "false");
    bputs(b, ",\"activation\":{\"mode\":");
    bjson_str_or_null(b, mode_str(mode));
    bputs(b, ",\"requested_time\":");
    bjson_str_or_null(b, requested);
    bputs(b, ",\"activation_time\":");
    bjson_str_or_null(b, activated);
    bputc(b, '}');
    if (r->kind == RES_RECEIVER) {
        bputs(b, ",\"transport_file\":{\"data\":");
        bjson_str_or_null(b, c->has_tf ? c->tf_data : NULL);
        bputs(b, ",\"type\":");
        bjson_str_or_null(b, c->has_tf ? "application/sdp" : NULL);
        bputc(b, '}');
    }
    bputs(b, ",\"transport_params\":[");
    for (i = 0; i < r->num_legs; i++) {
        if (i)
            bputc(b, ',');
        json_leg(b, r, &c->legs[i]);
    }
    bputs(b, "]}");
}

static void json_conn_plain(struct Buf *b, const struct NmosResource *r, const struct NmosConn *c)
{
    json_conn(b, r, c, c->mode, c->requested_time, c->activation_time);
}

/* Interface addresses usable by a leg: its x-nvds-iface-ip plus the host addresses. */
static int iface_allowed(const struct NmosImpl *im, const struct NmosResource *r, int leg,
                         const char *ip)
{
    unsigned i;

    if (strcmp(ip, "auto") == 0 || strcmp(ip, r->leg_iface[leg]) == 0)
        return 1;
    for (i = 0; i < im->num_host_addrs; i++)
        if (strcmp(ip, im->host_addrs[i]) == 0)
            return 1;
    return 0;
}

static void json_iface_enum(struct Buf *b, const struct NmosImpl *im, const struct NmosResource *r,
                            int leg)
{
    unsigned i;

    bputs(b, "{\"enum\":[");
    bjson_str(b, r->leg_iface[leg]);
    for (i = 0; i < im->num_host_addrs; i++) {
        if (strcmp(im->host_addrs[i], r->leg_iface[leg]) == 0)
            continue;
        bputc(b, ',');
        bjson_str(b, im->host_addrs[i]);
    }
    bputs(b, "]}");
}

static void json_constraints(struct Buf *b, const struct NmosImpl *im, const struct NmosResource *r)
{
    int i;

    bputc(b, '[');
    for (i = 0; i < r->num_legs; i++) {
        if (i)
            bputc(b, ',');
        if (r->kind == RES_SENDER) {
            bputs(b, "{\"source_ip\":");
            json_iface_enum(b, im, r, i);
            bputs(b, ",\"destination_ip\":{},\"source_port\":{},");
        }
        else {
            bputs(b, "{\"source_ip\":{},\"multicast_ip\":{},\"interface_ip\":");
            json_iface_enum(b, im, r, i);
            bputc(b, ',');
        }
        bputs(b, "\"destination_port\":{},\"rtp_enabled\":{}}");
    }
    bputc(b, ']');
}

/* ------------------------------------------------------- IS-05 resources --- */

static struct NmosResource *res_array(struct NmosImpl *im, int kind, int *maxn)
{
    *maxn = kind == RES_SENDER ? NMOS_MAX_SENDERS : NMOS_MAX_RECEIVERS;
    return kind == RES_SENDER ? im->senders : im->receivers;
}

static struct NmosResource *find_res(struct NmosResource *arr, int maxn, const char *id)
{
    int i;

    for (i = 0; i < maxn; i++) {
        if (arr[i].used && (strcmp(arr[i].nvds_id, id) == 0 || strcasecmp(arr[i].uuid, id) == 0))
            return &arr[i];
    }
    return NULL;
}

static struct NmosResource *find_uuid(struct NmosImpl *im, int kind, const char *uuid)
{
    int maxn, i;
    struct NmosResource *arr = res_array(im, kind, &maxn);

    for (i = 0; i < maxn; i++)
        if (arr[i].used && strcmp(arr[i].uuid, uuid) == 0)
            return &arr[i];
    return NULL;
}

/* Transport parameters described by a resource's own SDP. */
static void legs_from_own_sdp(const struct NmosImpl *im, struct NmosResource *r, struct NmosConn *c)
{
    struct SdpLeg sl[NMOS_MAX_LEGS];
    int n = sdp_parse_legs(r->sdp, sl), i;

    if (n < 1) {
        n = 1;
        sl[0].src_port = -1;
    }
    r->num_legs = n;
    for (i = 0; i < n; i++) {
        struct NmosLeg *L = &c->legs[i];
        const char *iface = sl[i].iface[0] ? sl[i].iface : primary_host(im);

        memset(L, 0, sizeof *L);
        copy_str(r->leg_iface[i], sizeof r->leg_iface[i], iface);
        copy_str(r->leg_dest[i], sizeof r->leg_dest[i], sl[i].addr);
        L->rtp_enabled = !sl[i].inactive;
        L->dest_port = sl[i].port > 0 ? sl[i].port : NMOS_DEFAULT_RTP_PORT;
        if (r->kind == RES_SENDER) {
            copy_str(L->source_ip, sizeof L->source_ip, iface);
            copy_str(L->dest_ip, sizeof L->dest_ip, sl[i].addr[0] ? sl[i].addr : "auto");
            L->source_port = sl[i].src_port >= 0 ? sl[i].src_port : L->dest_port;
        }
        else {
            copy_str(L->source_ip, sizeof L->source_ip, sl[i].sf_src);
            if (is_multicast(sl[i].addr))
                copy_str(L->dest_ip, sizeof L->dest_ip, sl[i].addr);
            copy_str(L->iface_ip, sizeof L->iface_ip, iface);
        }
    }
}

static void resolve_auto(const struct NmosResource *r, struct NmosConn *c)
{
    int i;

    for (i = 0; i < r->num_legs; i++) {
        struct NmosLeg *L = &c->legs[i];
        if (r->kind == RES_SENDER) {
            if (strcmp(L->source_ip, "auto") == 0 || !L->source_ip[0])
                copy_str(L->source_ip, sizeof L->source_ip, r->leg_iface[i]);
            if ((strcmp(L->dest_ip, "auto") == 0 || !L->dest_ip[0]) && r->leg_dest[i][0])
                copy_str(L->dest_ip, sizeof L->dest_ip, r->leg_dest[i]);
            if (L->source_port < 0)
                L->source_port = NMOS_DEFAULT_RTP_PORT;
        }
        else if (strcmp(L->iface_ip, "auto") == 0 || !L->iface_ip[0])
            copy_str(L->iface_ip, sizeof L->iface_ip, r->leg_iface[i]);
        if (L->dest_port < 0)
            L->dest_port = NMOS_DEFAULT_RTP_PORT;
    }
}

static const char *leg_conn_addr(const struct NmosResource *r, const struct NmosLeg *L)
{
    if (r->kind == RES_SENDER)
        return L->dest_ip;
    return L->dest_ip[0] ? L->dest_ip : L->iface_ip;
}

static int usable_addr(const char *a)
{
    return a[0] && strcmp(a, "auto") != 0;
}

static void sdp_finish_media(struct Buf *b, const struct NmosResource *r, const struct NmosLeg *L,
                             int saw_iface, int saw_sf, int saw_srcport, const char *eol)
{
    if (!L)
        return;
    if (r->kind == RES_RECEIVER) {
        if (!saw_iface && L->iface_ip[0])
            bprintf(b, "a=x-nvds-iface-ip:%s%s", L->iface_ip, eol);
        if (!saw_sf && L->source_ip[0] && L->dest_ip[0])
            bprintf(b, "a=source-filter: incl IN %s %s %s%s", ip_type(L->dest_ip), L->dest_ip,
                    L->source_ip, eol);
    }
    else if (!saw_srcport)
        bprintf(b, "a=x-nvds-src-port:%d%s", L->source_port, eol);
    if (!L->rtp_enabled)
        bprintf(b, "a=inactive%s", eol);
}

/*
 * The resource's SDP with the transport lines of each leg (m= port, c=,
 * source-filter, x-nvds-iface-ip, x-nvds-src-port, inactive) set from c.
 * Every other line, i.e. the media format, is kept verbatim.
 */
static int sdp_rewrite(const struct NmosResource *r, const struct NmosConn *c, char *out,
                       size_t outn)
{
    struct SdpLeg sl[NMOS_MAX_LEGS];
    struct Buf b = {out, outn, 0, 0};
    const char *eol = strstr(r->sdp, "\r\n") ? "\r\n" : "\n";
    const char *p;
    const struct NmosLeg *L = NULL;
    int mi = -1, saw_iface = 0, saw_sf = 0, saw_srcport = 0;
    char suffix[16], tok[64];

    out[0] = 0;
    sdp_parse_legs(r->sdp, sl);
    for (p = r->sdp; p && *p; p = line_next(p)) {
        size_t len = line_len(p);
        const char *addr;

        if (!len)
            continue;
        if (starts(p, len, "m=")) {
            sdp_finish_media(&b, r, L, saw_iface, saw_sf, saw_srcport, eol);
            mi++;
            saw_iface = saw_sf = saw_srcport = 0;
            L = mi < r->num_legs ? &c->legs[mi] : NULL;
            if (L) {
                /* m=<media> <port>[/<n>] <proto> <fmt...> */
                const char *sp1 = memchr(p, ' ', len);
                const char *sp2 = sp1 ? memchr(sp1 + 1, ' ', len - (size_t)(sp1 + 1 - p)) : NULL;
                const char *tail;
                if (sp1 && sp2) {
                    tail = memchr(sp1 + 1, '/', (size_t)(sp2 - sp1 - 1));
                    if (!tail)
                        tail = sp2;
                    bputn(&b, p, (size_t)(sp1 + 1 - p));
                    bprintf(&b, "%d", L->dest_port);
                    bputn(&b, tail, len - (size_t)(tail - p));
                    bputs(&b, eol);
                    addr = leg_conn_addr(r, L);
                    if (!sl[mi].has_c && usable_addr(addr))
                        bprintf(&b, "c=IN %s %s%s", ip_type(addr), addr, eol);
                    continue;
                }
            }
        }
        else if (L && starts(p, len, "c=")) {
            const char *slash = memchr(p, '/', len);
            addr = leg_conn_addr(r, L);
            if (usable_addr(addr)) {
                /* RFC 4566 5.7: IP4 multicast is <addr>/<ttl>[/<n>], IP6 multicast
                 * <addr>[/<n>] (no TTL), so the suffix only carries over within one
                 * address type. */
                token(p + 2, len - 2, 1, tok, sizeof tok);
                if (strcmp(tok, ip_type(addr)) != 0)
                    slash = NULL;
                copy_n(suffix, sizeof suffix, slash ? slash : "",
                       slash ? len - (size_t)(slash - p) : 0);
                bprintf(&b, "c=IN %s %s%s%s", ip_type(addr), addr, is_multicast(addr) ? suffix : "",
                        eol);
                continue;
            }
        }
        else if (L && starts(p, len, "a=source-filter:")) {
            saw_sf = 1;
            if (r->kind == RES_RECEIVER && (!L->source_ip[0] || !L->dest_ip[0]))
                continue;
            token(p + 16, len - 16, 0, tok, sizeof tok);
            if (strcmp(tok, "incl") == 0 && usable_addr(L->dest_ip)) {
                bprintf(&b, "a=source-filter: incl IN %s %s %s%s", ip_type(L->dest_ip), L->dest_ip,
                        L->source_ip, eol);
                continue;
            }
        }
        else if (L && starts(p, len, "a=x-nvds-iface-ip:")) {
            saw_iface = 1;
            bprintf(&b, "a=x-nvds-iface-ip:%s%s",
                    r->kind == RES_SENDER ? L->source_ip : L->iface_ip, eol);
            continue;
        }
        else if (L && r->kind == RES_SENDER && starts(p, len, "a=x-nvds-src-port:")) {
            saw_srcport = 1;
            bprintf(&b, "a=x-nvds-src-port:%d%s", L->source_port, eol);
            continue;
        }
        else if (L && len == 10 && strncmp(p, "a=inactive", 10) == 0)
            continue;
        bputn(&b, p, len);
        bputs(&b, eol);
    }
    sdp_finish_media(&b, r, L, saw_iface, saw_sf, saw_srcport, eol);
    return !b.overflow;
}

/* ----------------------------------------------------------------- JSON in --- */

enum { J_NULL = 1, J_FALSE, J_TRUE, J_NUM, J_STR, J_ARR, J_OBJ };

struct JNode {
    int type;
    int is_int;
    long long ival;
    const char *s;
    const char *key;
    int child;
    int next;
};

#define J_MAX_NODES 2048

struct JDoc {
    struct JNode n[J_MAX_NODES];
    int count;
    char *pool;
    size_t pool_i, pool_n;
    const char *p;
};

static void j_ws(struct JDoc *d)
{
    while (*d->p == ' ' || *d->p == '\t' || *d->p == '\n' || *d->p == '\r')
        d->p++;
}

/*
 * The pool has room for len + 16 bytes (j_parse). Every string takes k + 2
 * input bytes (k between the quotes) and stores at most k + 1: a plain byte
 * stores one, a two-byte escape one, a "\uXXXX" escape at most three and a
 * surrogate pair of two escapes four, plus the terminating NUL. Strings do not
 * overlap, so at most len bytes are ever stored.
 */
static void j_put(struct JDoc *d, unsigned c)
{
    d->pool[d->pool_i++] = (char)c;
}

static void j_utf8(struct JDoc *d, unsigned cp)
{
    if (cp < 0x80)
        j_put(d, cp);
    else if (cp < 0x800) {
        j_put(d, 0xc0 | (cp >> 6));
        j_put(d, 0x80 | (cp & 0x3f));
    }
    else if (cp < 0x10000) {
        j_put(d, 0xe0 | (cp >> 12));
        j_put(d, 0x80 | ((cp >> 6) & 0x3f));
        j_put(d, 0x80 | (cp & 0x3f));
    }
    else {
        j_put(d, 0xf0 | (cp >> 18));
        j_put(d, 0x80 | ((cp >> 12) & 0x3f));
        j_put(d, 0x80 | ((cp >> 6) & 0x3f));
        j_put(d, 0x80 | (cp & 0x3f));
    }
}

static int j_hex4(const char *p, unsigned *out)
{
    int i;

    *out = 0;
    for (i = 0; i < 4; i++) {
        char c = p[i];
        *out <<= 4;
        if (c >= '0' && c <= '9')
            *out |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f')
            *out |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            *out |= (unsigned)(c - 'A' + 10);
        else
            return 0;
    }
    return 1;
}

static const char *j_string(struct JDoc *d)
{
    const char *start;

    if (*d->p != '"')
        return NULL;
    d->p++;
    start = d->pool + d->pool_i;
    while (*d->p != '"') {
        unsigned char c = (unsigned char)*d->p;
        if (c < 0x20)
            return NULL;
        if (c == '\\') {
            unsigned cp, lo;
            d->p++;
            switch (*d->p) {
                case '"':
                case '\\':
                case '/':
                    cp = (unsigned char)*d->p;
                    break;
                case 'b':
                    cp = '\b';
                    break;
                case 'f':
                    cp = '\f';
                    break;
                case 'n':
                    cp = '\n';
                    break;
                case 'r':
                    cp = '\r';
                    break;
                case 't':
                    cp = '\t';
                    break;
                case 'u':
                    if (!j_hex4(d->p + 1, &cp))
                        return NULL;
                    d->p += 4;
                    if (cp >= 0xd800 && cp < 0xdc00 && d->p[1] == '\\' && d->p[2] == 'u' &&
                        j_hex4(d->p + 3, &lo) && lo >= 0xdc00 && lo < 0xe000) {
                        cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00);
                        d->p += 6;
                    }
                    if (cp == 0)
                        return NULL;
                    break;
                default:
                    return NULL;
            }
            j_utf8(d, cp);
            d->p++;
            continue;
        }
        j_put(d, c);
        d->p++;
    }
    d->p++;
    j_put(d, 0);
    return start;
}

static int j_number(struct JDoc *d, struct JNode *nd)
{
    const char *s = d->p;
    int frac = 0;

    if (*d->p == '-')
        d->p++;
    if (*d->p == '0')
        d->p++;
    else if (isdigit((unsigned char)*d->p))
        while (isdigit((unsigned char)*d->p))
            d->p++;
    else
        return 0;
    if (*d->p == '.') {
        frac = 1;
        d->p++;
        if (!isdigit((unsigned char)*d->p))
            return 0;
        while (isdigit((unsigned char)*d->p))
            d->p++;
    }
    if (*d->p == 'e' || *d->p == 'E') {
        frac = 1;
        d->p++;
        if (*d->p == '+' || *d->p == '-')
            d->p++;
        if (!isdigit((unsigned char)*d->p))
            return 0;
        while (isdigit((unsigned char)*d->p))
            d->p++;
    }
    nd->type = J_NUM;
    if (!frac && d->p - s < 18) {
        nd->is_int = 1;
        nd->ival = strtoll(s, NULL, 10);
    }
    return 1;
}

static int j_value(struct JDoc *d, int depth)
{
    int idx, prev = -1, kid;
    struct JNode *nd;

    if (depth > 32 || d->count >= J_MAX_NODES)
        return -1;
    j_ws(d);
    idx = d->count++;
    nd = &d->n[idx];
    memset(nd, 0, sizeof *nd);
    nd->child = nd->next = -1;
    if (*d->p == '{' || *d->p == '[') {
        int obj = *d->p == '{';
        nd->type = obj ? J_OBJ : J_ARR;
        d->p++;
        j_ws(d);
        if (*d->p == (obj ? '}' : ']')) {
            d->p++;
            return idx;
        }
        for (;;) {
            const char *key = NULL;
            j_ws(d);
            if (obj) {
                key = j_string(d);
                if (!key)
                    return -1;
                j_ws(d);
                if (*d->p++ != ':')
                    return -1;
            }
            kid = j_value(d, depth + 1);
            if (kid < 0)
                return -1;
            d->n[kid].key = key;
            if (prev < 0)
                nd->child = kid;
            else
                d->n[prev].next = kid;
            prev = kid;
            j_ws(d);
            if (*d->p == ',') {
                d->p++;
                continue;
            }
            if (*d->p++ != (obj ? '}' : ']'))
                return -1;
            return idx;
        }
    }
    if (*d->p == '"') {
        nd->type = J_STR;
        nd->s = j_string(d);
        return nd->s ? idx : -1;
    }
    if (strncmp(d->p, "true", 4) == 0) {
        nd->type = J_TRUE;
        d->p += 4;
        return idx;
    }
    if (strncmp(d->p, "false", 5) == 0) {
        nd->type = J_FALSE;
        d->p += 5;
        return idx;
    }
    if (strncmp(d->p, "null", 4) == 0) {
        nd->type = J_NULL;
        d->p += 4;
        return idx;
    }
    return j_number(d, nd) ? idx : -1;
}

/* Parses NUL-terminated text; returns the root index or -1 (pool NULL: out of memory). */
static int j_parse(struct JDoc *d, const char *text, size_t len)
{
    int root;

    d->count = 0;
    d->pool_n = len + 16;
    d->pool_i = 0;
    d->pool = malloc(d->pool_n);
    if (!d->pool)
        return -1;
    d->p = text;
    root = j_value(d, 0);
    if (root < 0)
        return -1;
    j_ws(d);
    return *d->p ? -1 : root;
}

static int j_get(const struct JDoc *d, int obj, const char *key)
{
    int c;

    if (obj < 0 || d->n[obj].type != J_OBJ)
        return -1;
    for (c = d->n[obj].child; c >= 0; c = d->n[c].next)
        if (strcmp(d->n[c].key, key) == 0)
            return c;
    return -1;
}

static int j_len(const struct JDoc *d, int arr)
{
    int c, n = 0;

    for (c = d->n[arr].child; c >= 0; c = d->n[c].next)
        n++;
    return n;
}

static int j_only_keys(const struct JDoc *d, int obj, const char *const *keys)
{
    int c, i;

    for (c = d->n[obj].child; c >= 0; c = d->n[c].next) {
        for (i = 0; keys[i]; i++)
            if (strcmp(d->n[c].key, keys[i]) == 0)
                break;
        if (!keys[i])
            return 0;
    }
    return 1;
}

/* --------------------------------------------------------- IS-05 staging --- */

struct Err {
    char msg[192];
};

static int fail(struct Err *e, int code, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(e->msg, sizeof e->msg, fmt, ap);
    va_end(ap);
    return code;
}

static int j_port(const struct JDoc *d, int v, int min, int *out)
{
    if (d->n[v].type == J_STR && strcmp(d->n[v].s, "auto") == 0) {
        *out = -1;
        return 1;
    }
    if (d->n[v].type != J_NUM || !d->n[v].is_int || d->n[v].ival < min || d->n[v].ival > 65535)
        return 0;
    *out = (int)d->n[v].ival;
    return 1;
}

static int apply_leg(const struct NmosImpl *im, const struct NmosResource *r, int leg,
                     const struct JDoc *d, int obj, struct NmosLeg *L, struct Err *e)
{
    static const char *const sender_keys[] = {"source_ip",        "destination_ip", "source_port",
                                              "destination_port", "rtp_enabled",    NULL};
    static const char *const receiver_keys[] = {"source_ip",        "multicast_ip", "interface_ip",
                                                "destination_port", "rtp_enabled",  NULL};
    int c;

    if (d->n[obj].type != J_OBJ)
        return fail(e, 400, "transport_params[%d] is not an object", leg);
    if (!j_only_keys(d, obj, r->kind == RES_SENDER ? sender_keys : receiver_keys))
        return fail(e, 400, "transport_params[%d] has an unsupported parameter", leg);
    for (c = d->n[obj].child; c >= 0; c = d->n[c].next) {
        const char *k = d->n[c].key;
        const struct JNode *v = &d->n[c];
        int port;

        if (strcmp(k, "rtp_enabled") == 0) {
            if (v->type != J_TRUE && v->type != J_FALSE)
                return fail(e, 400, "rtp_enabled must be a boolean");
            L->rtp_enabled = v->type == J_TRUE;
        }
        else if (strcmp(k, "destination_port") == 0 || strcmp(k, "source_port") == 0) {
            int dst = k[0] == 'd';
            if (!j_port(d, c, dst ? 1 : 0, &port))
                return fail(e, 400, "%s must be a port number or \"auto\"", k);
            if (dst)
                L->dest_port = port;
            else
                L->source_port = port;
        }
        else if (r->kind == RES_RECEIVER &&
                 (strcmp(k, "source_ip") == 0 || strcmp(k, "multicast_ip") == 0)) {
            char *dst = k[0] == 's' ? L->source_ip : L->dest_ip;
            if (v->type == J_NULL)
                dst[0] = 0;
            else if (v->type == J_STR && is_ip(v->s))
                copy_str(dst, sizeof L->source_ip, v->s);
            else
                return fail(e, 400, "%s must be an IP address or null", k);
        }
        else {
            /* sender source_ip / destination_ip, receiver interface_ip */
            int is_dest = strcmp(k, "destination_ip") == 0;
            char *dst = is_dest                          ? L->dest_ip
                        : strcmp(k, "interface_ip") == 0 ? L->iface_ip
                                                         : L->source_ip;
            if (v->type != J_STR || !(strcmp(v->s, "auto") == 0 || is_ip(v->s)))
                return fail(e, 400, "%s must be an IP address or \"auto\"", k);
            if (!is_dest && !iface_allowed(im, r, leg, v->s))
                return fail(e, 400, "%s %s violates the constraints", k, v->s);
            copy_str(dst, sizeof L->source_ip, v->s);
        }
    }
    return 200;
}

/* IS-05 "Interpretation of SDP Files" for a receiver's transport_file. */
static void apply_transport_file(struct NmosResource *r, struct NmosConn *ns, const char *data)
{
    struct SdpLeg sl[NMOS_MAX_LEGS];
    int n = sdp_parse_legs(data, sl), i;

    for (i = 0; i < n && i < r->num_legs; i++) {
        struct NmosLeg *L = &ns->legs[i];
        if (is_multicast(sl[i].addr)) {
            copy_str(L->dest_ip, sizeof L->dest_ip, sl[i].addr);
            copy_str(L->iface_ip, sizeof L->iface_ip, "auto");
        }
        else {
            L->dest_ip[0] = 0;
            if (sl[i].addr[0])
                copy_str(L->iface_ip, sizeof L->iface_ip, sl[i].addr);
        }
        copy_str(L->source_ip, sizeof L->source_ip, sl[i].sf_src);
        if (sl[i].port > 0)
            L->dest_port = sl[i].port;
        L->rtp_enabled = !sl[i].inactive;
    }
    ns->has_tf = 1;
    copy_str(ns->tf_data, sizeof ns->tf_data, data);
}

/*
 * Validates a /staged PATCH document and applies it to *ns (a copy of the
 * current staged endpoint). *act is the requested activation mode, or -1 when
 * the request has no activation object. Returns an HTTP status.
 */
static int stage_patch(const struct NmosImpl *im, struct NmosResource *r, const struct JDoc *d,
                       int root, struct NmosConn *ns, int *act, struct Err *e)
{
    static const char *const sender_keys[] = {"receiver_id", "master_enable", "activation",
                                              "transport_params", NULL};
    static const char *const receiver_keys[] = {"sender_id",      "master_enable",    "activation",
                                                "transport_file", "transport_params", NULL};
    static const char *const act_keys[] = {"mode", "requested_time", NULL};
    static const char *const tf_keys[] = {"data", "type", NULL};
    int v, c, i, code;

    *act = -1;
    *ns = r->staged;
    if (root < 0 || d->n[root].type != J_OBJ)
        return fail(e, 400, "request body must be a JSON object");
    if (!j_only_keys(d, root, r->kind == RES_SENDER ? sender_keys : receiver_keys))
        return fail(e, 400, "request has a property not allowed for this resource");

    v = j_get(d, root, "activation");
    if (v >= 0) {
        int m;
        if (d->n[v].type != J_OBJ || !j_only_keys(d, v, act_keys))
            return fail(e, 400, "activation must be an object with mode and requested_time");
        m = j_get(d, v, "mode");
        if (m < 0 || d->n[m].type == J_NULL)
            *act = ACT_NONE;
        else if (d->n[m].type == J_STR && strcmp(d->n[m].s, "activate_immediate") == 0)
            *act = ACT_IMMEDIATE;
        else if (d->n[m].type == J_STR && strcmp(d->n[m].s, "activate_scheduled_absolute") == 0)
            *act = ACT_ABSOLUTE;
        else if (d->n[m].type == J_STR && strcmp(d->n[m].s, "activate_scheduled_relative") == 0)
            *act = ACT_RELATIVE;
        else
            return fail(e, 400, "unknown activation mode");
        c = j_get(d, v, "requested_time");
        ns->requested_time[0] = 0;
        if (c >= 0 && d->n[c].type != J_NULL) {
            struct timespec ts;
            if (d->n[c].type != J_STR || !tai_parse(d->n[c].s, &ts))
                return fail(e, 400, "requested_time must be a TAI <seconds>:<nanoseconds>");
            copy_str(ns->requested_time, sizeof ns->requested_time, d->n[c].s);
        }
        if ((*act == ACT_ABSOLUTE || *act == ACT_RELATIVE) && !ns->requested_time[0])
            return fail(e, 400, "scheduled activation requires requested_time");
    }
    if (r->sched_pending && *act != ACT_NONE)
        return fail(e, 423, "a scheduled activation is pending");

    v = j_get(d, root, "transport_file");
    if (v >= 0) {
        int data, type;
        if (d->n[v].type != J_OBJ || !j_only_keys(d, v, tf_keys))
            return fail(e, 400, "transport_file must be an object with data and type");
        data = j_get(d, v, "data");
        type = j_get(d, v, "type");
        if (data < 0 || type < 0)
            return fail(e, 400, "transport_file needs data and type");
        if (d->n[data].type == J_NULL && d->n[type].type == J_NULL)
            ns->has_tf = 0;
        else if (d->n[data].type == J_STR && d->n[type].type == J_STR) {
            if (strcmp(d->n[type].s, "application/sdp") != 0)
                return fail(e, 400, "unsupported transport_file type %s", d->n[type].s);
            if (strlen(d->n[data].s) >= sizeof ns->tf_data)
                return fail(e, 400, "transport_file too large");
            apply_transport_file(r, ns, d->n[data].s);
        }
        else
            return fail(e, 400, "transport_file data and type must both be strings or null");
    }

    v = j_get(d, root, "transport_params");
    if (v >= 0) {
        if (d->n[v].type != J_ARR)
            return fail(e, 400, "transport_params must be an array");
        if (j_len(d, v) > r->num_legs)
            return fail(e, 400, "transport_params has more legs than the resource (%d)",
                        r->num_legs);
        for (c = d->n[v].child, i = 0; c >= 0; c = d->n[c].next, i++) {
            code = apply_leg(im, r, i, d, c, &ns->legs[i], e);
            if (code != 200)
                return code;
        }
    }

    v = j_get(d, root, r->kind == RES_SENDER ? "receiver_id" : "sender_id");
    if (v >= 0) {
        if (d->n[v].type == J_NULL)
            ns->peer_id[0] = 0;
        else if (d->n[v].type == J_STR && is_uuid(d->n[v].s))
            copy_str(ns->peer_id, sizeof ns->peer_id, d->n[v].s);
        else
            return fail(e, 400, "%s must be a UUID or null", d->n[v].key);
    }

    v = j_get(d, root, "master_enable");
    if (v >= 0) {
        if (d->n[v].type != J_TRUE && d->n[v].type != J_FALSE)
            return fail(e, 400, "master_enable must be a boolean");
        ns->master_enable = d->n[v].type == J_TRUE;
    }
    return 200;
}

/* ------------------------------------------------------------- logging --- */

static void nmos_log(struct NmosImpl *im, int level, const char *fmt, ...)
{
    unsigned i;
    int ok;
    char msg[512];
    va_list ap;

    if (!im || !im->log_cb || !fmt)
        return;
    if (level < im->log_level)
        return;
    if (im->num_log_categories) {
        ok = 0;
        for (i = 0; i < im->num_log_categories; i++) {
            if (strcmp(im->log_categories[i], "nmos") == 0)
                ok = 1;
        }
        if (!ok)
            return;
    }
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    im->log_cb(im->owner, "nmos", level, msg);
}

/* ---------------------------------------------------------- activation --- */

/*
 * Activates r->staged. Called with im->mu held; drops it around the user
 * callback, so *rp is re-resolved afterwards (NULL if the resource was
 * removed meanwhile). Returns an HTTP status; act_time receives the
 * activation time on success.
 */
static int activate_locked(struct NmosImpl *im, struct NmosResource **rp, int mode, char *act_time,
                           size_t act_n, struct Err *e)
{
    struct NmosResource *r = *rp;
    struct NmosConn *next = malloc(sizeof *next);
    char *sdp = malloc(NMOS_SDP_SZ);
    char uuid[40], nvds_id[80], requested[32];
    nmos_connection_rtp_activation_callback cb = im->rtp_cb;
    int kind = r->kind, ok = 1, code = 200;
    struct timespec now;

    if (!next || !sdp) {
        code = fail(e, 500, "out of memory");
        goto reset;
    }
    *next = r->staged;
    resolve_auto(r, next);
    copy_str(uuid, sizeof uuid, r->uuid);
    copy_str(nvds_id, sizeof nvds_id, r->nvds_id);
    copy_str(requested, sizeof requested, r->staged.requested_time);
    if (next->master_enable && !sdp_rewrite(r, next, sdp, NMOS_SDP_SZ)) {
        code = fail(e, 500, "activated SDP does not fit");
        goto reset;
    }

    /* Callback and log callback both run unlocked: either may re-enter the API. */
    pthread_mutex_unlock(&im->mu);
    if (cb)
        ok = cb(im->owner, nvds_id, next->master_enable ? sdp : NULL);
    if (!ok)
        nmos_log(im, NVDSNMOS_LOG_ERROR, "activation of %s refused by the application", nvds_id);
    else
        nmos_log(im, NVDSNMOS_LOG_INFO, "%s %s %s", kind == RES_SENDER ? "sender" : "receiver",
                 nvds_id, next->master_enable ? "activated" : "deactivated");
    pthread_mutex_lock(&im->mu);

    r = *rp = find_uuid(im, kind, uuid);
    if (!r) {
        code = fail(e, 404, "resource removed during activation");
        goto out;
    }
    if (!ok) {
        code = fail(e, 500, "activation refused by the application");
        goto reset;
    }
    tai_now(&now);
    tai_fmt(act_time, act_n, &now);
    r->active = *next;
    r->active.mode = mode;
    copy_str(r->active.requested_time, sizeof r->active.requested_time,
             mode == ACT_IMMEDIATE ? "" : requested);
    copy_str(r->active.activation_time, sizeof r->active.activation_time, act_time);
    if (next->master_enable)
        copy_str(r->sdp, sizeof r->sdp, sdp);
    nmos_version_now(r->version, sizeof r->version);
    im->gen++; /* IS-04: the changed subscription is POSTed to the registry again */
reset:
    r->staged.mode = ACT_NONE;
    r->staged.requested_time[0] = 0;
    r->staged.activation_time[0] = 0;
    r->sched_pending = 0;
out:
    free(next);
    free(sdp);
    return code;
}

/* Runs due scheduled activations; returns milliseconds until the next one. */
static int sched_run(struct NmosImpl *im)
{
    int wait_ms = NMOS_POLL_MS;
    struct Err e;
    char t[32];

    pthread_mutex_lock(&im->mu);
    for (;;) {
        struct NmosResource *due = NULL, *next = NULL;
        struct timespec now;
        int kind, i;

        tai_now(&now);
        for (kind = RES_SENDER; kind <= RES_RECEIVER && !due; kind++) {
            int maxn;
            struct NmosResource *arr = res_array(im, kind, &maxn);
            for (i = 0; i < maxn; i++) {
                struct NmosResource *r = &arr[i];
                if (!r->used || !r->sched_pending)
                    continue;
                if (!ts_before(&now, &r->sched_at)) {
                    due = r;
                    break;
                }
                if (!next || ts_before(&r->sched_at, &next->sched_at))
                    next = r;
            }
        }
        if (due) {
            activate_locked(im, &due, due->staged.mode, t, sizeof t, &e);
            continue;
        }
        if (next) {
            long long ms = (long long)(next->sched_at.tv_sec - now.tv_sec) * 1000 +
                           (next->sched_at.tv_nsec - now.tv_nsec) / 1000000 + 1;
            if (ms < wait_ms)
                wait_ms = ms < 1 ? 1 : (int)ms;
        }
        break;
    }
    pthread_mutex_unlock(&im->mu);
    return wait_ms;
}

/*
 * PATCH /single/{senders|receivers}/{id}/staged, also used per bulk item.
 * Called with im->mu held. Writes the response body into b; returns status.
 */
static int patch_staged(struct NmosImpl *im, int kind, const char *uuid, const struct JDoc *d,
                        int root, struct Buf *b, struct Err *e)
{
    struct NmosResource *r = find_uuid(im, kind, uuid);
    struct NmosConn *ns;
    int act, code;
    char t[32];

    if (!r)
        return fail(e, 404, "no such %s", kind == RES_SENDER ? "sender" : "receiver");
    ns = malloc(sizeof *ns);
    if (!ns)
        return fail(e, 500, "out of memory");
    code = stage_patch(im, r, d, root, ns, &act, e);
    if (code != 200) {
        free(ns);
        return code;
    }
    if (act == ACT_NONE)
        r->sched_pending = 0;
    if (act >= 0) {
        ns->mode = ACT_NONE;
        ns->activation_time[0] = 0;
        if (act != ACT_ABSOLUTE && act != ACT_RELATIVE)
            ns->requested_time[0] = 0;
    }
    r->staged = *ns;
    free(ns);

    if (act == ACT_IMMEDIATE) {
        code = activate_locked(im, &r, ACT_IMMEDIATE, t, sizeof t, e);
        if (code == 200 && r)
            json_conn(b, r, &r->staged, ACT_IMMEDIATE, NULL, t);
        return code;
    }
    if (act == ACT_ABSOLUTE || act == ACT_RELATIVE) {
        struct timespec at;
        tai_parse(r->staged.requested_time, &at);
        if (act == ACT_RELATIVE) {
            struct timespec now;
            tai_now(&now);
            at.tv_sec += now.tv_sec;
            at.tv_nsec += now.tv_nsec;
            if (at.tv_nsec >= 1000000000L) {
                at.tv_sec++;
                at.tv_nsec -= 1000000000L;
            }
        }
        r->staged.mode = act;
        tai_fmt(r->staged.activation_time, sizeof r->staged.activation_time, &at);
        r->sched_at = at;
        r->sched_pending = 1;
        json_conn_plain(b, r, &r->staged);
        return 202;
    }
    json_conn_plain(b, r, &r->staged);
    return 200;
}

/* ----------------------------------------------------------------- HTTP --- */

static const char *http_phrase(int code)
{
    switch (code) {
        case 200:
            return "OK";
        case 202:
            return "Accepted";
        case 400:
            return "Bad Request";
        case 404:
            return "Not Found";
        case 405:
            return "Method Not Allowed";
        case 413:
            return "Payload Too Large";
        case 423:
            return "Locked";
        default:
            return code >= 500 ? "Internal Server Error" : "Error";
    }
}

static void send_all(int fd, const char *p, size_t n)
{
    while (n) {
        ssize_t w = send(fd, p, n, MSG_NOSIGNAL);
        if (w <= 0) {
            if (w < 0 && errno == EINTR)
                continue;
            return;
        }
        p += w;
        n -= (size_t)w;
    }
}

/* allow, if set, is sent as the Allow header of a 405 (RFC 9110 15.5.6). */
static void http_reply_allow(int fd, int code, const char *ctype, const char *body, int head_only,
                             const char *allow)
{
    char hdr[600];
    size_t blen = body ? strlen(body) : 0;
    int n =
        snprintf(hdr, sizeof hdr,
                 "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\n%s%s%s"
                 "Access-Control-Allow-Origin: *\r\n"
                 "Access-Control-Allow-Methods: GET, PUT, POST, PATCH, HEAD, OPTIONS, DELETE\r\n"
                 "Access-Control-Allow-Headers: Content-Type, Accept\r\n"
                 "Access-Control-Max-Age: 3600\r\nConnection: close\r\n\r\n",
                 code, http_phrase(code), ctype ? ctype : "application/json", blen,
                 allow ? "Allow: " : "", allow ? allow : "", allow ? "\r\n" : "");
    if (n > 0 && (size_t)n < sizeof hdr)
        send_all(fd, hdr, (size_t)n);
    if (body && blen && !head_only)
        send_all(fd, body, blen);
}

static void http_reply(int fd, int code, const char *ctype, const char *body, int head_only)
{
    http_reply_allow(fd, code, ctype, body, head_only, NULL);
}

/*
 * msg is at most 191 bytes (struct Err) or an HTTP reason phrase. JSON escaping
 * writes a control byte as six characters, so the body is at most
 * 20 + 2 + 191 * 6 + 14 = 1182 bytes: an error is never sent as truncated JSON.
 */
static void http_error_allow(int fd, int code, const char *msg, int head_only, const char *allow)
{
    char body[1280];
    struct Buf b = {body, sizeof body, 0, 0};

    bprintf(&b, "{\"code\":%d,\"error\":", code);
    bjson_str(&b, msg && msg[0] ? msg : http_phrase(code));
    bputs(&b, ",\"debug\":null}");
    http_reply_allow(fd, code, "application/json", body, head_only, allow);
}

static void http_error(int fd, int code, const char *msg, int head_only)
{
    http_error_allow(fd, code, msg, head_only, NULL);
}

static void normalize_path(char *path)
{
    char *q;
    size_t n;

    q = strchr(path, '?');
    if (q)
        *q = 0;
    n = strlen(path);
    while (n > 1 && path[n - 1] == '/')
        path[--n] = 0;
}

static const char *after_prefix(const char *path, const char *pfx)
{
    size_t n = strlen(pfx);

    if (strncmp(path, pfx, n) != 0)
        return NULL;
    return path[n] ? path + n : NULL;
}

static void json_array_of(struct Buf *b, const struct NmosImpl *im, int kind)
{
    const struct NmosResource *arr = kind == RES_SENDER ? im->senders : im->receivers;
    int maxn = kind == RES_SENDER ? NMOS_MAX_SENDERS : NMOS_MAX_RECEIVERS;
    int i, first = 1;

    bputc(b, '[');
    for (i = 0; i < maxn; i++) {
        if (!arr[i].used)
            continue;
        if (!first)
            bputc(b, ',');
        first = 0;
        if (kind == RES_SENDER)
            json_sender(b, im, &arr[i]);
        else
            json_receiver(b, im, &arr[i]);
    }
    bputc(b, ']');
}

static void json_sources_flows(struct Buf *b, const struct NmosImpl *im, int flows)
{
    int i, first = 1;

    bputc(b, '[');
    for (i = 0; i < NMOS_MAX_SENDERS; i++) {
        if (!im->senders[i].used)
            continue;
        if (!first)
            bputc(b, ',');
        first = 0;
        if (flows)
            json_flow(b, im, &im->senders[i]);
        else
            json_source(b, im, &im->senders[i]);
    }
    bputc(b, ']');
}

enum { ONE_DEVICE, ONE_SENDER, ONE_RECEIVER, ONE_SOURCE, ONE_FLOW };

static int node_one(struct Buf *b, struct NmosImpl *im, const char *id, int what)
{
    const struct NmosResource *r;
    int i;

    if (!id || !id[0] || strchr(id, '/'))
        return 404;
    if (what == ONE_DEVICE) {
        if (strcasecmp(id, im->device_id) != 0)
            return 404;
        json_device(b, im);
        return 200;
    }
    if (what == ONE_SENDER || what == ONE_RECEIVER) {
        r = find_uuid(im, what == ONE_SENDER ? RES_SENDER : RES_RECEIVER, id);
        if (!r)
            return 404;
        if (what == ONE_SENDER)
            json_sender(b, im, r);
        else
            json_receiver(b, im, r);
        return 200;
    }
    for (i = 0; i < NMOS_MAX_SENDERS; i++) {
        r = &im->senders[i];
        if (!r->used)
            continue;
        if (what == ONE_SOURCE && strcmp(r->source_uuid, id) == 0) {
            json_source(b, im, r);
            return 200;
        }
        if (what == ONE_FLOW && strcmp(r->flow_uuid, id) == 0) {
            json_flow(b, im, r);
            return 200;
        }
    }
    return 404;
}

/* /x-nmos/connection/v1.1/single/{senders|receivers}[/{id}[/{sub}]] */
struct ConnPath {
    int kind;
    int has_id;
    char id[40];
    char sub[24];
};

static int parse_conn_path(const char *path, struct ConnPath *cp)
{
    static const char pfx[] = "/x-nmos/connection/v1.1/single/";
    const char *rest, *slash;
    size_t idlen;

    memset(cp, 0, sizeof *cp);
    if (strncmp(path, pfx, sizeof pfx - 1) != 0)
        return 0;
    rest = path + sizeof pfx - 1;
    if (strncmp(rest, "senders", 7) == 0) {
        cp->kind = RES_SENDER;
        rest += 7;
    }
    else if (strncmp(rest, "receivers", 9) == 0) {
        cp->kind = RES_RECEIVER;
        rest += 9;
    }
    else
        return 0;
    if (!*rest)
        return 1;
    if (*rest++ != '/')
        return 0;
    slash = strchr(rest, '/');
    idlen = slash ? (size_t)(slash - rest) : strlen(rest);
    if (idlen >= sizeof cp->id)
        return 0;
    copy_n(cp->id, sizeof cp->id, rest, idlen);
    cp->has_id = 1;
    if (slash) {
        if (strchr(slash + 1, '/') || strlen(slash + 1) >= sizeof cp->sub)
            return 0;
        copy_str(cp->sub, sizeof cp->sub, slash + 1);
    }
    return 1;
}

static int route_connection(struct NmosImpl *im, const struct ConnPath *cp, struct Buf *b,
                            const char **ctype)
{
    struct NmosResource *r;
    int maxn;

    if (!cp->has_id) {
        const struct NmosResource *arr = res_array(im, cp->kind, &maxn);
        json_uuids(b, arr, maxn, 1);
        return 200;
    }
    r = find_uuid(im, cp->kind, cp->id);
    if (!r)
        return 404;
    if (!cp->sub[0])
        bputs(b, cp->kind == RES_SENDER ? "[\"constraints/\",\"staged/\",\"active/\","
                                          "\"transportfile/\",\"transporttype/\"]"
                                        : "[\"constraints/\",\"staged/\",\"active/\","
                                          "\"transporttype/\"]");
    else if (strcmp(cp->sub, "constraints") == 0)
        json_constraints(b, im, r);
    else if (strcmp(cp->sub, "staged") == 0)
        json_conn_plain(b, r, &r->staged);
    else if (strcmp(cp->sub, "active") == 0)
        json_conn_plain(b, r, &r->active);
    else if (strcmp(cp->sub, "transporttype") == 0)
        bputs(b, "\"urn:x-nmos:transport:rtp\"");
    else if (strcmp(cp->sub, "transportfile") == 0 && cp->kind == RES_SENDER) {
        *ctype = "application/sdp";
        bputs(b, r->sdp);
    }
    else
        return 404;
    return 200;
}

/* /x-nmos/node/v1.3/receivers/{uuid}/target */
static int parse_target_path(const char *path, char uuid[40])
{
    static const char pfx[] = "/x-nmos/node/v1.3/receivers/";
    static const char sfx[] = "/target";
    const char *rest;
    size_t n;

    if (!path || strncmp(path, pfx, sizeof pfx - 1) != 0)
        return 0;
    rest = path + sizeof pfx - 1;
    n = strlen(rest);
    if (n <= sizeof sfx - 1 || strcmp(rest + n - (sizeof sfx - 1), sfx) != 0)
        return 0;
    n -= sizeof sfx - 1;
    if (n == 0 || n >= 40)
        return 0;
    memcpy(uuid, rest, n);
    uuid[n] = 0;
    return 1;
}

/*
 * GET routing (lock held). Returns the status; *ctype may be set to non-JSON.
 * *allow is set when the path exists only for other methods.
 */
static int route_get(struct NmosImpl *im, const char *path, struct Buf *b, const char **ctype,
                     const char **allow)
{
    static const struct {
        const char *prefix;
        int what;
    } ones[] = {{"/x-nmos/node/v1.3/devices/", ONE_DEVICE},
                {"/x-nmos/node/v1.3/senders/", ONE_SENDER},
                {"/x-nmos/node/v1.3/receivers/", ONE_RECEIVER},
                {"/x-nmos/node/v1.3/sources/", ONE_SOURCE},
                {"/x-nmos/node/v1.3/flows/", ONE_FLOW}};
    const char *rest;
    struct ConnPath cp;
    size_t i;

    *ctype = "application/json";
    *allow = NULL;
    {
        char target_id[40];
        /*
         * Node API RAML: /receivers/{receiverId}/target only has PUT. As in
         * nmos-cpp, whose router registers PUT on a UUID-pattern id, any other
         * method on a UUID-shaped id is 405 with Allow, whether or not the
         * receiver exists; any other id matches no route.
         */
        if (parse_target_path(path, target_id)) {
            if (!is_uuid(target_id))
                return 404;
            *allow = "PUT, OPTIONS";
            return 405;
        }
    }
    for (i = 0; i < sizeof ones / sizeof ones[0]; i++)
        if ((rest = after_prefix(path, ones[i].prefix)))
            return node_one(b, im, rest, ones[i].what);
    if (parse_conn_path(path, &cp))
        return route_connection(im, &cp, b, ctype);
    if (strcmp(path, "/") == 0)
        bputs(b, "[\"x-nmos/\"]");
    else if (strcmp(path, "/x-nmos") == 0)
        bputs(b, "[\"node/\",\"connection/\"]");
    else if (strcmp(path, "/x-nmos/node") == 0)
        bputs(b, "[\"v1.3/\"]");
    else if (strcmp(path, "/x-nmos/node/v1.3") == 0)
        bputs(b, "[\"self/\",\"sources/\",\"flows/\",\"devices/\",\"senders/\",\"receivers/\"]");
    else if (strcmp(path, "/x-nmos/node/v1.3/self") == 0)
        json_self(b, im);
    else if (strcmp(path, "/x-nmos/node/v1.3/devices") == 0) {
        bputc(b, '[');
        json_device(b, im);
        bputc(b, ']');
    }
    else if (strcmp(path, "/x-nmos/node/v1.3/senders") == 0)
        json_array_of(b, im, RES_SENDER);
    else if (strcmp(path, "/x-nmos/node/v1.3/receivers") == 0)
        json_array_of(b, im, RES_RECEIVER);
    else if (strcmp(path, "/x-nmos/node/v1.3/sources") == 0)
        json_sources_flows(b, im, 0);
    else if (strcmp(path, "/x-nmos/node/v1.3/flows") == 0)
        json_sources_flows(b, im, 1);
    else if (strcmp(path, "/x-nmos/connection") == 0)
        bputs(b, "[\"v1.1/\"]");
    else if (strcmp(path, "/x-nmos/connection/v1.1") == 0)
        bputs(b, "[\"bulk/\",\"single/\"]");
    else if (strcmp(path, "/x-nmos/connection/v1.1/single") == 0 ||
             strcmp(path, "/x-nmos/connection/v1.1/bulk") == 0)
        bputs(b, "[\"senders/\",\"receivers/\"]");
    else if (strcmp(path, "/x-nmos/connection/v1.1/bulk/senders") == 0 ||
             strcmp(path, "/x-nmos/connection/v1.1/bulk/receivers") == 0) {
        *allow = "POST, OPTIONS"; /* POST only */
        return 405;
    }
    else
        return 404;
    return 200;
}

/*
 * Reads one request into buf, which holds NMOS_REQ_HDR_MAX + NMOS_REQ_BODY_MAX + 1
 * bytes. Returns 0, or an HTTP error status.
 */
static int read_request(int fd, char *buf, char **method, char **path, char **body,
                        size_t *body_len)
{
    size_t have = 0, hdr_len, need;
    char *end = NULL, *p, *sp;
    long long clen = 0;
    ssize_t n;

    while (have < NMOS_REQ_HDR_MAX) {
        n = recv(fd, buf + have, NMOS_REQ_HDR_MAX - have, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR)
                continue;
            break;
        }
        have += (size_t)n;
        buf[have] = 0;
        if ((end = strstr(buf, "\r\n\r\n")) != NULL)
            break;
    }
    buf[have] = 0;
    if (!end)
        return have >= NMOS_REQ_HDR_MAX ? 413 : 400;
    *end = 0;
    hdr_len = (size_t)(end - buf) + 4;
    for (p = strstr(buf, "\r\n"); p; p = strstr(p + 2, "\r\n")) {
        if (strncasecmp(p + 2, "Content-Length:", 15) == 0) {
            clen = strtoll(p + 17, NULL, 10);
            if (clen < 0)
                return 400;
        }
    }
    if (clen > NMOS_REQ_BODY_MAX)
        return 413;
    /* hdr_len <= NMOS_REQ_HDR_MAX and clen <= NMOS_REQ_BODY_MAX: buf holds need + 1. */
    need = hdr_len + (size_t)clen;
    while (have < need) {
        n = recv(fd, buf + have, need - have, 0);
        if (n <= 0) {
            if (n < 0 && errno == EINTR)
                continue;
            return 400;
        }
        have += (size_t)n;
    }
    *body = buf + hdr_len;
    (*body)[clen] = 0;
    *body_len = (size_t)clen;

    p = strstr(buf, "\r\n");
    if (p)
        *p = 0;
    *method = buf;
    sp = strchr(buf, ' ');
    if (!sp)
        return 400;
    *sp = 0;
    *path = sp + 1;
    sp = strchr(*path, ' ');
    if (sp)
        *sp = 0;
    if ((*path)[0] != '/')
        return 400;
    normalize_path(*path);
    return 0;
}

static int bulk_kind(const char *path)
{
    if (strcmp(path, "/x-nmos/connection/v1.1/bulk/senders") == 0)
        return RES_SENDER;
    if (strcmp(path, "/x-nmos/connection/v1.1/bulk/receivers") == 0)
        return RES_RECEIVER;
    return 0;
}

static int handle_bulk(struct NmosImpl *im, int kind, const struct JDoc *d, int root, struct Buf *b,
                       struct Err *e)
{
    static const char *const item_keys[] = {"id", "params", NULL};
    char *scratch;
    int c, first = 1;

    if (root < 0 || d->n[root].type != J_ARR)
        return fail(e, 400, "bulk request must be an array");
    for (c = d->n[root].child; c >= 0; c = d->n[c].next) {
        int id = j_get(d, c, "id"), params = j_get(d, c, "params");
        if (d->n[c].type != J_OBJ || !j_only_keys(d, c, item_keys) || id < 0 || params < 0 ||
            d->n[id].type != J_STR || !is_uuid(d->n[id].s))
            return fail(e, 400, "bulk items need a UUID id and params");
    }
    scratch = malloc(NMOS_JSON_BUFSZ);
    if (!scratch)
        return fail(e, 500, "out of memory");
    bputc(b, '[');
    for (c = d->n[root].child; c >= 0; c = d->n[c].next) {
        int idn = j_get(d, c, "id");
        const char *id;
        struct Buf sb = {scratch, NMOS_JSON_BUFSZ, 0, 0};
        struct Err ie;
        int code;

        /* The pass above accepted every item's id; the clamp only keeps
         * -Warray-bounds from assuming j_get's -1 here. */
        id = d->n[idn < 0 ? 0 : idn].s;
        ie.msg[0] = 0;
        code = patch_staged(im, kind, id, d, j_get(d, c, "params"), &sb, &ie);
        if (!first)
            bputc(b, ',');
        first = 0;
        bputs(b, "{\"id\":");
        bjson_str(b, id);
        bprintf(b, ",\"code\":%d", code);
        if (code >= 400) {
            bputs(b, ",\"error\":");
            bjson_str(b, ie.msg);
            bputs(b, ",\"debug\":null");
        }
        bputc(b, '}');
    }
    bputc(b, ']');
    free(scratch);
    return 200;
}

/* PATCH .../staged or POST .../bulk/{kind}: parse the JSON body, run under the lock. */
static void handle_write(struct NmosImpl *im, int fd, const struct ConnPath *cp, int bulk,
                         const char *body, size_t body_len, struct Buf *b)
{
    struct JDoc *doc = malloc(sizeof *doc);
    struct Err e;
    int root, code;

    e.msg[0] = 0;
    if (!doc) {
        http_error(fd, 500, "out of memory", 0);
        return;
    }
    root = j_parse(doc, body, body_len);
    if (root < 0) {
        if (!doc->pool)
            http_error(fd, 500, "out of memory", 0);
        else
            http_error(fd, 400, "request body is not valid JSON", 0);
        free(doc->pool);
        free(doc);
        return;
    }
    pthread_mutex_lock(&im->mu);
    if (bulk)
        code = handle_bulk(im, bulk, doc, root, b, &e);
    else
        code = patch_staged(im, cp->kind, cp->id, doc, root, b, &e);
    pthread_mutex_unlock(&im->mu);
    if (code >= 400)
        http_error(fd, code, e.msg, 0);
    else if (b->overflow)
        http_error(fd, 500, "response too large", 0);
    else
        http_reply(fd, code, "application/json", b->p, 0);
    free(doc->pool);
    free(doc);
}

static const char *skip_ws(const char *s)
{
    while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
        s++;
    return s;
}

static int json_key_value(const char *body, const char *key, const char **val)
{
    char pat[80];
    const char *p;

    snprintf(pat, sizeof pat, "\"%s\"", key);
    p = strstr(body, pat);
    if (!p)
        return 0;
    p = strchr(p + strlen(pat), ':');
    if (!p)
        return 0;
    *val = skip_ws(p + 1);
    return 1;
}

static int json_field_int(const char *body, const char *key, int *out)
{
    const char *v;
    char *end;
    long n;

    if (!json_key_value(body, key, &v))
        return 0;
    n = strtol(v, &end, 10);
    if (end == v)
        return 0;
    *out = (int)n;
    return 1;
}

/* url is shorter than 512 bytes (href[512], raw_url[160]), so its path fits path[512]. */
static int parse_http_url(const char *url, char *host, size_t host_n, unsigned *port,
                          char path[512])
{
    const char *p, *slash, *colon;
    size_t hlen, plen;

    if (!url || strncmp(url, "http://", 7) != 0)
        return 0;
    p = url + 7;
    slash = strchr(p, '/');
    if (!slash || slash == p)
        return 0;
    colon = memchr(p, ':', (size_t)(slash - p));
    if (colon) {
        hlen = (size_t)(colon - p);
        *port = (unsigned)atoi(colon + 1);
    }
    else {
        hlen = (size_t)(slash - p);
        *port = 80;
    }
    if (hlen == 0 || hlen + 1 > host_n || *port == 0 || *port > 65535)
        return 0;
    memcpy(host, p, hlen);
    host[hlen] = 0;
    plen = strlen(slash);
    memcpy(path, slash, plen + 1);
    return 1;
}

/* Full raw response in resp. Returns the HTTP status, -2 when this host cannot make a
 * socket, or -1 for any other failure (name, connection, answer). */
static int http_call(const char *host, unsigned port, const char *method, const char *path,
                     const char *req_body, char *resp, size_t resp_cap)
{
    char portstr[16], hdr[1024];
    struct addrinfo hints, *res = NULL;
    int fd = -1, st = -1, hn;
    size_t have = 0, blen = req_body ? strlen(req_body) : 0;
    struct timeval tv;

    snprintf(portstr, sizeof portstr, "%u", port);
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, portstr, &hints, &res) != 0 || !res)
        return -1;
    fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) {
        freeaddrinfo(res);
        return -2;
    }
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (connect(fd, res->ai_addr, res->ai_addrlen) < 0) {
        freeaddrinfo(res);
        close(fd);
        return -1;
    }
    freeaddrinfo(res);
    /* 72 fixed bytes + method 4 + path 511 + host 127 + port 5 + length 20 + 34 < 1024. */
    hn = snprintf(hdr, sizeof hdr,
                  "%s %s HTTP/1.1\r\nHost: %s:%u\r\nAccept: */*\r\nConnection: close\r\n"
                  "Content-Length: %zu\r\n%s",
                  method, path, host, port, blen,
                  blen ? "Content-Type: application/json\r\n\r\n" : "\r\n");
    send_all(fd, hdr, (size_t)hn);
    if (blen)
        send_all(fd, req_body, blen);
    while (have + 1 < resp_cap) {
        ssize_t n = recv(fd, resp + have, resp_cap - 1 - have, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        have += (size_t)n;
    }
    resp[have] = 0;
    close(fd);
    if (sscanf(resp, "HTTP/1.%*d %d", &st) != 1)
        return -1;
    return st;
}

/* 0, -2 when this host could not make the request (http_call), else -1. */
static int http_get_url(const char *url, char *body, size_t cap)
{
    char host[128], path[512], raw[8192];
    unsigned port = 0;
    int st;
    char *b;

    if (!parse_http_url(url, host, sizeof host, &port, path))
        return -1;
    st = http_call(host, port, "GET", path, NULL, raw, sizeof raw);
    if (st == -2)
        return -2;
    if (st < 200 || st >= 300)
        return -1;
    b = strstr(raw, "\r\n\r\n");
    if (!b)
        return -1;
    b += 4;
    if (strlen(b) + 1 > cap)
        return -1;
    memcpy(body, b, strlen(b) + 1);
    return 0;
}

/*
 * Deprecated IS-04 PUT /receivers/{id}/target (Node API RAML,
 * nodeapi-receiver-target.json): the body is a sender (subscribe: fetch its
 * manifest_href, then the same activation path as nmos_connection_rtp_activate)
 * or {} (unsubscribe). 202 echoes the body; 400 malformed; 404 unknown receiver.
 * The RAML lists 202, 400, 404, 409 and 501 only, so a manifest_href that cannot
 * be fetched or does not return SDP is a 400 (the request cannot be acted on); a
 * failure of this host (no socket) is a 500 (APIs: generic 5xx handling).
 */
static void handle_put_target(struct NmosImpl *im, int fd, const char *uuid, const char *body,
                              size_t body_len)
{
    char sender[40], href[512], sdp[NMOS_SDP_SZ], nvds_id[80];
    struct JDoc *doc = malloc(sizeof *doc);
    int root, subscribe, idn, hrefn, ok = 1, fetched;
    struct NmosResource *r;
    nmos_connection_rtp_activation_callback cb;

    if (!doc) {
        http_error(fd, 500, "out of memory", 0);
        return;
    }
    root = j_parse(doc, body, body_len);
    if (root < 0 && !doc->pool) {
        http_error(fd, 500, "out of memory", 0);
        goto done;
    }
    if (root < 0 || doc->n[root].type != J_OBJ) {
        http_error(fd, 400, "target must be a sender object or {}", 0);
        goto done;
    }
    subscribe = doc->n[root].child >= 0;
    sender[0] = href[0] = sdp[0] = 0;
    if (subscribe) {
        idn = j_get(doc, root, "id");
        hrefn = j_get(doc, root, "manifest_href");
        if (idn < 0 || doc->n[idn].type != J_STR || !is_uuid(doc->n[idn].s) || hrefn < 0 ||
            doc->n[hrefn].type != J_STR) {
            http_error(fd, 400, "target sender needs a UUID id and a manifest_href", 0);
            goto done;
        }
        /* A shortened manifest_href would name another resource. */
        if (strlen(doc->n[hrefn].s) >= sizeof href) {
            http_error(fd, 400, "manifest_href too long to fetch", 0);
            goto done;
        }
        copy_str(sender, sizeof sender, doc->n[idn].s);
        copy_str(href, sizeof href, doc->n[hrefn].s);
    }
    pthread_mutex_lock(&im->mu);
    r = find_uuid(im, RES_RECEIVER, uuid);
    if (r)
        copy_str(nvds_id, sizeof nvds_id, r->nvds_id);
    cb = im->rtp_cb;
    pthread_mutex_unlock(&im->mu);
    if (!r) {
        http_error(fd, 404, "receiver not found", 0);
        goto done;
    }
    fetched = subscribe ? http_get_url(href, sdp, sizeof sdp) : 0;
    if (fetched == -2) {
        http_error(fd, 500, "no socket to fetch manifest_href", 0);
        goto done;
    }
    if (subscribe && (fetched != 0 || !strstr(sdp, "v=0"))) {
        http_error(fd, 400, "manifest_href cannot be fetched or is not SDP", 0);
        goto done;
    }

    if (cb)
        ok = cb(im->owner, nvds_id, subscribe ? sdp : NULL) ? 1 : 0;

    pthread_mutex_lock(&im->mu);
    r = find_uuid(im, RES_RECEIVER, uuid);
    if (ok && r) {
        if (subscribe) {
            copy_str(r->sdp, sizeof r->sdp, sdp);
            legs_from_own_sdp(im, r, &r->active);
            r->active.master_enable = 1;
            copy_str(r->active.peer_id, sizeof r->active.peer_id, sender);
        }
        else {
            r->active.master_enable = 0;
            r->active.peer_id[0] = 0;
        }
        r->active.mode = ACT_IMMEDIATE;
        nmos_version_now(r->active.activation_time, sizeof r->active.activation_time);
        memcpy(r->staged.legs, r->active.legs, sizeof r->staged.legs);
        r->staged.master_enable = r->active.master_enable;
        nmos_version_now(r->version, sizeof r->version);
        nmos_version_now(im->version, sizeof im->version);
        im->gen++;
    }
    pthread_mutex_unlock(&im->mu);
    if (!ok || !r)
        http_error(fd, 500, "activation rejected", 0);
    else
        http_reply(fd, 202, "application/json", subscribe ? body : "{}", 0);
done:
    free(doc->pool);
    free(doc);
}

/* A reply sent before the request was read: closing a socket with unread
 * request bytes resets the connection, and the client can lose the reply
 * still in flight. Send FIN, then take what the client sends until it closes. */
static void drain_unread_request(int fd)
{
    char sink[4096];
    size_t total = 0;

    shutdown(fd, SHUT_WR);
    while (total < NMOS_REQ_HDR_MAX + NMOS_REQ_BODY_MAX) {
        ssize_t n = recv(fd, sink, sizeof sink, 0);
        if (n <= 0)
            break;
        total += (size_t)n;
    }
}

static void handle_conn(struct NmosImpl *im, int fd)
{
    size_t cap = NMOS_REQ_HDR_MAX + NMOS_REQ_BODY_MAX + 1;
    char *req = malloc(cap);
    char *json = malloc(NMOS_JSON_BUFSZ);
    char *method = NULL, *path = NULL, *body = NULL;
    size_t body_len = 0;
    struct Buf b = {json, NMOS_JSON_BUFSZ, 0, 0};
    const char *ctype = "application/json";
    const char *allow = NULL;
    struct timeval tv;
    struct ConnPath cp;
    int code, head;

    tv.tv_sec = 2;
    tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    if (!req || !json) {
        http_error(fd, 500, "out of memory", 0);
        drain_unread_request(fd);
        goto done;
    }
    json[0] = 0;
    code = read_request(fd, req, &method, &path, &body, &body_len);
    if (code) {
        http_error(fd, code, NULL, 0);
        goto done;
    }
    head = strcmp(method, "HEAD") == 0;
    if (strcmp(method, "OPTIONS") == 0) {
        http_reply(fd, 200, "text/plain", "", 0);
        goto done;
    }
    {
        char target_id[40];
        if (strcmp(method, "PUT") == 0 && parse_target_path(path, target_id) &&
            is_uuid(target_id)) {
            handle_put_target(im, fd, target_id, body ? body : "", body_len);
            goto done;
        }
    }
    if (strcmp(method, "PATCH") == 0 && parse_conn_path(path, &cp) && cp.has_id &&
        strcmp(cp.sub, "staged") == 0) {
        handle_write(im, fd, &cp, 0, body, body_len, &b);
        goto done;
    }
    if (strcmp(method, "POST") == 0 && bulk_kind(path)) {
        handle_write(im, fd, NULL, bulk_kind(path), body, body_len, &b);
        goto done;
    }
    pthread_mutex_lock(&im->mu);
    code = route_get(im, path, &b, &ctype, &allow);
    pthread_mutex_unlock(&im->mu);
    if (allow)
        http_error_allow(fd, code, NULL, head, allow);
    else if (strcmp(method, "GET") != 0 && !head) {
        /*
         * Known resource, wrong method. Allow lists the methods nmos-cpp
         * registers for the path, then OPTIONS, then HEAD when GET is one of
         * them: IS-05 staged has PATCH then GET, every other resource is GET.
         */
        int staged = parse_conn_path(path, &cp) && cp.has_id && strcmp(cp.sub, "staged") == 0;
        if (code == 404)
            http_error(fd, 404, NULL, 0);
        else
            http_error_allow(fd, 405, NULL, 0,
                             staged ? "PATCH, GET, OPTIONS, HEAD" : "GET, OPTIONS, HEAD");
    }
    else if (code != 200)
        http_error(fd, code, NULL, head);
    else if (b.overflow || !json[0])
        http_error(fd, 500, "response too large", head);
    else
        http_reply(fd, 200, ctype, json, head);
done:
    free(req);
    free(json);
}

static void *serve_thread(void *arg)
{
    struct NmosImpl *im = arg;

    while (!im->stop) {
        struct pollfd pfd = {.fd = im->listen_fd, .events = POLLIN, .revents = 0};
        int pr = poll(&pfd, 1, sched_run(im));
        int cfd;

        if (pr < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pr == 0 || !(pfd.revents & POLLIN))
            continue;
        cfd = accept(im->listen_fd, NULL, NULL);
        if (cfd < 0)
            continue;
        handle_conn(im, cfd);
        close(cfd);
    }
    return NULL;
}

/* ------------------------------------------------------------ resources --- */

static struct NmosResource *slot_for(struct NmosResource *arr, int maxn, const char *nvds_id)
{
    int i, free_i = -1;

    for (i = 0; i < maxn; i++) {
        if (arr[i].used && strcmp(arr[i].nvds_id, nvds_id) == 0)
            return &arr[i];
        if (!arr[i].used && free_i < 0)
            free_i = i;
    }
    return free_i >= 0 ? &arr[free_i] : NULL;
}

static int add_resource(struct NmosImpl *im, int kind, const char *sdp)
{
    char nvds_id[sizeof((struct NmosResource *)0)->nvds_id + 1];
    int maxn;
    struct NmosResource *arr = res_array(im, kind, &maxn);
    struct NmosResource *r;

    /* An identifier that would be truncated could not be found again by it. */
    if (!sdp_get(sdp, "x-nvds-id", nvds_id, sizeof nvds_id) || !nvds_id[0] ||
        strlen(nvds_id) >= sizeof nvds_id - 1)
        return 0;
    if (strlen(sdp) >= NMOS_SDP_SZ)
        return 0;
    r = slot_for(arr, maxn, nvds_id);
    if (!r)
        return 0;
    if (!r->used) {
        memset(r, 0, sizeof *r);
        uuid_name(r->uuid, im->seed, kind == RES_SENDER ? "sender" : "receiver", nvds_id);
        uuid_name(r->source_uuid, im->seed, "source", nvds_id);
        uuid_name(r->flow_uuid, im->seed, "flow", nvds_id);
        r->used = 1;
        r->kind = kind;
    }
    copy_str(r->nvds_id, sizeof r->nvds_id, nvds_id);
    copy_str(r->sdp, sizeof r->sdp, sdp);
    r->is_video = !sdp_media_is(sdp, "audio");
    sdp_get(sdp, "x-nvds-group-hint", r->group_hint, sizeof r->group_hint);
    /* (Re)configuration resets the transport parameters, keeps the enable state. */
    legs_from_own_sdp(im, r, &r->active);
    memcpy(r->staged.legs, r->active.legs, sizeof r->staged.legs);
    r->sched_pending = 0;
    r->staged.mode = ACT_NONE;
    r->staged.requested_time[0] = 0;
    r->staged.activation_time[0] = 0;
    nmos_version_now(r->version, sizeof r->version);
    nmos_version_now(im->version, sizeof im->version);
    im->gen++;
    return 1;
}

static int remove_resource(struct NmosImpl *im, int kind, const char *id)
{
    int maxn;
    struct NmosResource *arr = res_array(im, kind, &maxn);
    struct NmosResource *r = find_res(arr, maxn, id);

    if (!r)
        return 0;
    memset(r, 0, sizeof *r);
    nmos_version_now(im->version, sizeof im->version);
    im->gen++;
    return 1;
}

/* ------------------------------------------------- DNS-SD / registration --- */

static long since_ms(const struct timespec *then)
{
    struct timespec now;

    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long)(now.tv_sec - then->tv_sec) * 1000L +
           (long)(now.tv_nsec - then->tv_nsec) / 1000000L;
}

#ifdef NVDSNMOS_HAVE_AVAHI
static int csv_has(const char *list, const char *tok)
{
    size_t n;
    const char *p;

    n = strlen(tok);
    for (p = list; *p;) {
        if (!strncmp(p, tok, n) && (p[n] == 0 || p[n] == ','))
            return 1;
        p = strchr(p, ',');
        if (!p)
            break;
        p++;
    }
    return 0;
}
#endif

static void reg_use(struct NmosImpl *im, int i)
{
    im->reg_cur = i;
    copy_str(im->reg_host, sizeof im->reg_host, im->regs[i].host);
    im->reg_port = im->regs[i].port;
    im->reg_pri = im->regs[i].pri;
    im->have_reg = 1;
}

/* Lower pri first; equal priorities in the random order drawn at discovery. */
static int reg_before(const struct RegPeer *a, const struct RegPeer *b)
{
    return a->pri != b->pri ? a->pri < b->pri : a->rnd < b->rnd;
}

/* The best candidate that has not failed; 0 if every one has. */
static int reg_select(struct NmosImpl *im)
{
    int i, best = -1;

    for (i = 0; i < im->nregs; i++)
        if (!im->regs[i].bad && (best < 0 || reg_before(&im->regs[i], &im->regs[best])))
            best = i;
    if (best < 0)
        return 0;
    reg_use(im, best);
    return 1;
}

/* Registration API candidates (IS-04 "Discovery: Registered Operation"): every usable
 * advertisement is kept for failover; a higher-priority one is used at once. */
static void consider_peer(struct NmosImpl *im, int system, int pri, const char *host, unsigned port)
{
    int i;

    if (!host || !host[0] || port == 0 || port > 65535)
        return;
    if (system) {
        if (im->have_sys && pri >= im->sys_pri)
            return;
        copy_str(im->sys_host, sizeof im->sys_host, host);
        im->sys_port = port;
        im->sys_pri = pri;
        im->have_sys = 1;
        im->sys_done = 0;
        return;
    }
    for (i = 0; i < im->nregs; i++) {
        if (im->regs[i].port == port && strcmp(im->regs[i].host, host) == 0) {
            im->regs[i].pri = pri < im->regs[i].pri ? pri : im->regs[i].pri;
            return;
        }
    }
    if (i == NMOS_MAX_REGS)
        return;
    copy_str(im->regs[i].host, sizeof im->regs[i].host, host);
    im->regs[i].port = port;
    im->regs[i].pri = pri;
    im->regs[i].rnd = (unsigned)rand_r(&im->rnd);
    im->regs[i].bad = 0;
    im->nregs++;
    if (im->have_reg && pri >= im->reg_pri)
        return;
    reg_use(im, i);
    im->posted_gen = -1;
    im->have_hb = 0;
    im->ndone = 0;
    im->probe = 0;
    im->backoff_ms = 0;
}

#ifdef NVDSNMOS_HAVE_AVAHI
static int txt_pair(AvahiStringList *txt, const char *key, char *out, size_t n)
{
    AvahiStringList *l = avahi_string_list_find(txt, key);
    char *k = NULL, *v = NULL;
    size_t sz = 0;
    int ok = 0;

    if (!l || avahi_string_list_get_pair(l, &k, &v, &sz) < 0)
        return 0;
    if (v) {
        copy_str(out, n, v);
        ok = 1;
    }
    avahi_free(k);
    avahi_free(v);
    return ok;
}

static void publish_services(struct NmosImpl *im, AvahiClient *client);

static void group_cb(AvahiEntryGroup *g, AvahiEntryGroupState state, void *userdata)
{
    struct NmosImpl *im = userdata;

    if (state == AVAHI_ENTRY_GROUP_COLLISION && im->adv_try < 8) {
        char *alt = avahi_alternative_service_name(im->adv_name);
        im->adv_try++;
        if (alt) {
            copy_str(im->adv_name, sizeof im->adv_name, alt);
            avahi_free(alt);
        }
        avahi_entry_group_reset(g);
        if (im->avahi_client)
            publish_services(im, im->avahi_client);
    }
}

static void publish_services(struct NmosImpl *im, AvahiClient *client)
{
    AvahiEntryGroup *group;
    AvahiStringList *node = NULL, *conn = NULL;
    int err = 0;

    im->avahi_client = client;
    if (!im->avahi_group)
        im->avahi_group = avahi_entry_group_new(client, group_cb, im);
    group = im->avahi_group;
    if (!group || !avahi_entry_group_is_empty(group))
        return;
    node = avahi_string_list_add_pair(node, "api_auth", "false");
    node = avahi_string_list_add_pair(node, "api_ver", "v1.3");
    node = avahi_string_list_add_pair(node, "api_proto", "http");
    conn = avahi_string_list_add_pair(conn, "api_auth", "false");
    conn = avahi_string_list_add_pair(conn, "api_ver", "v1.1");
    conn = avahi_string_list_add_pair(conn, "api_proto", "http");
    err = avahi_entry_group_add_service_strlst(group, AVAHI_IF_UNSPEC, AVAHI_PROTO_INET, 0,
                                               im->adv_name, "_nmos-node._tcp", NULL, NULL,
                                               (uint16_t)im->port, node);
    if (!err)
        err = avahi_entry_group_add_service_strlst(group, AVAHI_IF_UNSPEC, AVAHI_PROTO_INET, 0,
                                                   im->adv_name, "_nmos-connection._tcp", NULL,
                                                   NULL, (uint16_t)im->port, conn);
    avahi_string_list_free(node);
    avahi_string_list_free(conn);
    if (err == AVAHI_ERR_COLLISION) {
        group_cb(group, AVAHI_ENTRY_GROUP_COLLISION, im);
        return;
    }
    if (!err)
        avahi_entry_group_commit(group);
    else
        nmos_log(im, NVDSNMOS_LOG_WARNING, "NMOS DNS-SD publish failed: %s", avahi_strerror(err));
}

static void resolve_cb(AvahiServiceResolver *r, AvahiIfIndex interface, AvahiProtocol protocol,
                       AvahiResolverEvent event, const char *name, const char *type,
                       const char *domain, const char *host_name, const AvahiAddress *address,
                       uint16_t port, AvahiStringList *txt, AvahiLookupResultFlags flags,
                       void *userdata)
{
    struct NmosImpl *im = userdata;
    char proto[16], ver[64], auth[16], pri_s[16], addr[AVAHI_ADDRESS_STR_MAX];
    int pri = 100, system;

    (void)interface;
    (void)protocol;
    (void)name;
    (void)domain;
    (void)host_name;
    (void)flags;
    if (event != AVAHI_RESOLVER_FOUND || !type || !address || address->proto != AVAHI_PROTO_INET)
        goto done;
    proto[0] = ver[0] = auth[0] = pri_s[0] = 0;
    txt_pair(txt, "api_proto", proto, sizeof proto);
    txt_pair(txt, "api_ver", ver, sizeof ver);
    txt_pair(txt, "api_auth", auth, sizeof auth);
    txt_pair(txt, "pri", pri_s, sizeof pri_s);
    if (proto[0] && strcmp(proto, "http") != 0)
        goto done;
    if (!strcmp(auth, "true"))
        goto done;
    if (pri_s[0])
        pri = atoi(pri_s);
    system = strcmp(type, "_nmos-system._tcp") == 0;
    if (system) {
        if (ver[0] && !csv_has(ver, "v1.0"))
            goto done;
    }
    else if (ver[0] && !csv_has(ver, "v1.3"))
        goto done;
    avahi_address_snprint(addr, sizeof addr, address);
    consider_peer(im, system, pri, addr, port);
done:
    avahi_service_resolver_free(r);
}

static void browse_cb(AvahiServiceBrowser *b, AvahiIfIndex interface, AvahiProtocol protocol,
                      AvahiBrowserEvent event, const char *name, const char *type,
                      const char *domain, AvahiLookupResultFlags flags, void *userdata)
{
    struct NmosImpl *im = userdata;
    (void)b;
    (void)flags;
    if (event != AVAHI_BROWSER_NEW || !im->avahi_client)
        return;
    if (!avahi_service_resolver_new(im->avahi_client, interface, protocol, name, type, domain,
                                    AVAHI_PROTO_INET, 0, resolve_cb, im))
        nmos_log(im, NVDSNMOS_LOG_WARNING, "NMOS DNS-SD resolve failed");
}

static void client_cb(AvahiClient *c, AvahiClientState state, void *userdata)
{
    struct NmosImpl *im = userdata;
    static const char *types[] = {"_nmos-register._tcp", "_nmos-registration._tcp",
                                  "_nmos-system._tcp"};
    int i;

    if (state != AVAHI_CLIENT_S_RUNNING)
        return;
    publish_services(im, c);
    if (im->browsers_up)
        return;
    for (i = 0; i < 3; i++)
        im->avahi_browsers[i] = avahi_service_browser_new(c, AVAHI_IF_UNSPEC, AVAHI_PROTO_INET,
                                                          types[i], NULL, 0, browse_cb, im);
    im->browsers_up = 1;
}
#endif /* NVDSNMOS_HAVE_AVAHI */

static void dns_init_once(void)
{
    static int once;

    if (once)
        return;
    res_init();
    _res.retrans = 1;
    _res.retry = 1;
    once = 1;
}

/* Unicast DNS-SD: PTR + SRV for svc (for example "_nmos-register._tcp"). */
static int dns_find(const char *svc, char *host, size_t host_n, unsigned *port)
{
    unsigned char buf[2048];
    ns_msg msg;
    int len, i, count;

    dns_init_once();
    len = res_search(svc, ns_c_in, ns_t_ptr, buf, (int)sizeof buf);
    if (len < 0 || ns_initparse(buf, len, &msg) < 0)
        return 0;
    count = ns_msg_count(msg, ns_s_an);
    for (i = 0; i < count; i++) {
        ns_rr rr;
        char ptrname[256];
        unsigned char sbuf[2048];
        ns_msg smsg;
        int slen, j, scount;

        if (ns_parserr(&msg, ns_s_an, i, &rr) < 0 || ns_rr_type(rr) != ns_t_ptr)
            continue;
        if (ns_name_uncompress(ns_msg_base(msg), ns_msg_end(msg), ns_rr_rdata(rr), ptrname,
                               sizeof ptrname) < 0)
            continue;
        slen = res_query(ptrname, ns_c_in, ns_t_srv, sbuf, (int)sizeof sbuf);
        if (slen < 0 || ns_initparse(sbuf, slen, &smsg) < 0)
            continue;
        scount = ns_msg_count(smsg, ns_s_an);
        for (j = 0; j < scount; j++) {
            ns_rr sr;
            char target[256];
            const unsigned char *rd;

            if (ns_parserr(&smsg, ns_s_an, j, &sr) < 0 || ns_rr_type(sr) != ns_t_srv)
                continue;
            if (ns_rr_rdlen(sr) < 7)
                continue;
            rd = ns_rr_rdata(sr);
            *port = ns_get16(rd + 4);
            if (ns_name_uncompress(ns_msg_base(smsg), ns_msg_end(smsg), rd + 6, target,
                                   sizeof target) < 0)
                continue;
            copy_str(host, host_n, target);
            return *port != 0 && host[0];
        }
    }
    return 0;
}

struct RegPost {
    const char *type;
    int rt;
    char id[40];
    char *json;
};

/*
 * b is the 128 KiB build_posts scratch holding one resource, each below 16 KiB: the
 * largest, the node, has JSON escaping at most sextuple three 255-byte host names,
 * the asset tags (3 * 127 + 8 * 63 bytes), eight 63-byte host addresses and
 * fixed text stay below 16 KiB. b never overflows and b->i < b->n.
 */
static char *dup_buf(struct Buf *b)
{
    char *s;

    b->p[b->i] = 0;
    s = malloc(b->i + 1);
    if (!s)
        return NULL;
    memcpy(s, b->p, b->i + 1);
    return s;
}

static int reg_push(struct RegPost **arr, int *n, int *cap, const char *type, int rt,
                    const char *id, char *json)
{
    if (!json)
        return 0;
    if (*n == *cap) {
        int nc = *cap ? *cap * 2 : 8;
        struct RegPost *grown = realloc(*arr, (size_t)nc * sizeof *grown);
        if (!grown) {
            free(json);
            return 0;
        }
        *arr = grown;
        *cap = nc;
    }
    (*arr)[*n].type = type;
    (*arr)[*n].rt = rt;
    copy_str((*arr)[*n].id, sizeof(*arr)[*n].id, id);
    (*arr)[*n].json = json;
    (*n)++;
    return 1;
}

static void reg_free(struct RegPost *arr, int n)
{
    int i;

    for (i = 0; i < n; i++)
        free(arr[i].json);
    free(arr);
}

/* Caller does not hold im->mu. Snapshot generation is *gen_out. */
static int build_posts(struct NmosImpl *im, struct RegPost **out, int *out_n, int *gen_out)
{
    char *scratch = malloc(NMOS_JSON_BUFSZ);
    struct RegPost *arr = NULL;
    int n = 0, cap = 0, i, locked = 0;
    struct Buf b;

    if (!scratch)
        return 0;
    pthread_mutex_lock(&im->mu);
    locked = 1;
    *gen_out = im->gen;
    b = (struct Buf){scratch, NMOS_JSON_BUFSZ, 0, 0};
    json_self(&b, im);
    if (!reg_push(&arr, &n, &cap, "node", RT_NODE, im->node_id, dup_buf(&b)))
        goto fail;
    b.i = 0;
    b.overflow = 0;
    json_device(&b, im);
    if (!reg_push(&arr, &n, &cap, "device", RT_DEVICE, im->device_id, dup_buf(&b)))
        goto fail;
    for (i = 0; i < NMOS_MAX_SENDERS; i++) {
        if (!im->senders[i].used)
            continue;
        b.i = 0;
        b.overflow = 0;
        json_source(&b, im, &im->senders[i]);
        if (!reg_push(&arr, &n, &cap, "source", RT_SOURCE, im->senders[i].source_uuid, dup_buf(&b)))
            goto fail;
        b.i = 0;
        b.overflow = 0;
        json_flow(&b, im, &im->senders[i]);
        if (!reg_push(&arr, &n, &cap, "flow", RT_FLOW, im->senders[i].flow_uuid, dup_buf(&b)))
            goto fail;
        b.i = 0;
        b.overflow = 0;
        json_sender(&b, im, &im->senders[i]);
        if (!reg_push(&arr, &n, &cap, "sender", RT_SENDER, im->senders[i].uuid, dup_buf(&b)))
            goto fail;
    }
    for (i = 0; i < NMOS_MAX_RECEIVERS; i++) {
        if (!im->receivers[i].used)
            continue;
        b.i = 0;
        b.overflow = 0;
        json_receiver(&b, im, &im->receivers[i]);
        if (!reg_push(&arr, &n, &cap, "receiver", RT_RECEIVER, im->receivers[i].uuid, dup_buf(&b)))
            goto fail;
    }
    pthread_mutex_unlock(&im->mu);
    free(scratch);
    *out = arr;
    *out_n = n;
    return 1;
fail:
    if (locked)
        pthread_mutex_unlock(&im->mu);
    free(scratch);
    reg_free(arr, n);
    return 0;
}

static int post_one(const char *host, unsigned port, const char *type, const char *json, char *raw,
                    size_t raw_n)
{
    char *body;
    int st;
    size_t n = strlen(json) + strlen(type) + 24;

    body = malloc(n);
    if (!body)
        return -1;
    snprintf(body, n, "{\"type\":\"%s\",\"data\":%s}", type, json);
    st = http_call(host, port, "POST", NMOS_REG_BASE "/resource", body, raw, raw_n);
    free(body);
    return st;
}

static void fetch_system(struct NmosImpl *im)
{
    char raw_url[160], body[4096];
    int hb = 5, domain = -1;

    snprintf(raw_url, sizeof raw_url, "http://%s:%u/x-nmos/system/v1.0/global", im->sys_host,
             im->sys_port);
    if (http_get_url(raw_url, body, sizeof body) != 0)
        return;
    if (json_field_int(body, "heartbeat_interval", &hb)) {
        if (hb < 1)
            hb = 1;
        if (hb > 60)
            hb = 60;
        im->heartbeat_sec = hb;
    }
    if (json_field_int(body, "domain_number", &domain) && domain >= 0 && domain <= 127)
        im->ptp_domain = domain;
    im->sys_done = 1;
    nmos_log(im, NVDSNMOS_LOG_INFO, "IS-09 ptp domain %d heartbeat %ds", im->ptp_domain,
             im->heartbeat_sec);
}

/* IS-04 "Behaviour: Registration", 5xx: no answer, a timeout or a 5xx means the
 * Registration API is unavailable. */
static int reg_down(int st)
{
    return st < 0 || st >= 500;
}

/*
 * The current registry failed: use the next by priority, heartbeating first if the node
 * was registered (the registry may be one of a cluster). When every discovered registry
 * has failed, start over after an exponential back-off (1, 2, 4 ... 32 s) with jitter
 * (half to all of it), so that nodes do not retry in step.
 */
static void reg_fail(struct NmosImpl *im)
{
    long base;
    int i;

    im->regs[im->reg_cur].bad = 1;
    nmos_log(im, NVDSNMOS_LOG_WARNING, "NMOS registry %s:%u unavailable", im->reg_host,
             im->reg_port);
    if (!reg_select(im)) {
        base = 1000L << (im->backoff_n < 5 ? im->backoff_n : 5);
        im->backoff_n++;
        im->backoff_ms = base / 2 + (long)(rand_r(&im->rnd) % (unsigned)(base / 2 + 1));
        clock_gettime(CLOCK_MONOTONIC, &im->backoff_at);
        for (i = 0; i < im->nregs; i++)
            im->regs[i].bad = 0;
        reg_select(im);
    }
    im->probe = im->posted_gen != -1;
    im->have_hb = 0;
}

/* The version in a 409's Location (Registration API RAML): the one the node is
 * registered at, e.g. "v1.2" in /x-nmos/registration/v1.2/health/nodes/{id}. */
static int conflict_version(const char *raw, char ver[16])
{
    const char *end = strstr(raw, "\r\n\r\n"), *p, *v, *e;

    for (p = raw; (p = strstr(p, "\r\n")) != NULL && p != end; p += 2)
        if (strncasecmp(p + 2, "Location:", 9) == 0)
            break;
    v = p && p != end ? strstr(p, "/x-nmos/registration/") : NULL;
    e = v ? strchr(v + 21, '/') : NULL;
    if (!e || e - v < 22 || e - v > 36 || memchr(v, '\r', (size_t)(e - v)))
        return 0;
    copy_n(ver, 16, v + 21, (size_t)(e - v - 21));
    return 1;
}

/*
 * IS-04 "Node Encounters HTTP 409 On Registration Or Heartbeat": the node is registered
 * here at another API version and MUST fully unregister at that version before it
 * registers again. Deleting the Node removes its children (Referential Integrity). With
 * no usable Location the version is unknown: treat the registry as unusable.
 */
static void reg_conflict(struct NmosImpl *im, const char *raw)
{
    char ver[16], path[160], resp[1024];

    if (!conflict_version(raw, ver)) {
        reg_fail(im);
        return;
    }
    snprintf(path, sizeof path, "/x-nmos/registration/%s/resource/nodes/%s", ver, im->node_id);
    if (reg_down(http_call(im->reg_host, im->reg_port, "DELETE", path, NULL, resp, sizeof resp))) {
        reg_fail(im);
        return;
    }
    im->posted_gen = -1;
    im->have_hb = 0;
    im->ndone = 0;
}

static int send_heartbeat(struct NmosImpl *im, char *raw, size_t raw_n)
{
    char path[128];

    snprintf(path, sizeof path, NMOS_REG_BASE "/health/nodes/%s", im->node_id);
    return http_call(im->reg_host, im->reg_port, "POST", path, "{}", raw, raw_n);
}

static void reg_heartbeat(struct NmosImpl *im)
{
    char raw[1024];
    int st = send_heartbeat(im, raw, sizeof raw);

    if (reg_down(st))
        reg_fail(im);
    else if (st == 409)
        reg_conflict(im, raw);
    else if (st == 404) {
        /* Not known to the registry: register each resource again, in order. */
        im->posted_gen = -1;
        im->have_hb = 0;
        im->ndone = 0;
    }
    else if (st >= 200 && st < 300) {
        clock_gettime(CLOCK_MONOTONIC, &im->last_hb);
        im->have_hb = 1;
        im->backoff_n = 0;
    }
}

static void reg_mark(struct NmosImpl *im, int rt, const char *id)
{
    int i;

    for (i = 0; i < im->ndone; i++)
        if (im->done[i].rt == rt && strcmp(im->done[i].id, id) == 0)
            return;
    im->done[im->ndone].rt = rt;
    copy_str(im->done[im->ndone].id, sizeof im->done[0].id, id);
    im->ndone++;
}

/* Caller holds im->mu. rt is a source, flow, sender or receiver (the node and its device
 * are never removed). */
static int reg_present(struct NmosImpl *im, int rt, const char *id)
{
    int i, maxn;
    struct NmosResource *arr = res_array(im, rt == RT_RECEIVER ? RES_RECEIVER : RES_SENDER, &maxn);

    for (i = 0; i < maxn; i++)
        if (arr[i].used && (strcmp(arr[i].uuid, id) == 0 || strcmp(arr[i].source_uuid, id) == 0 ||
                            strcmp(arr[i].flow_uuid, id) == 0))
            return 1;
    return 0;
}

/* IS-04 "Registration Updates": resources removed from the node are DELETEd, children
 * first. 0 when the registry failed or conflicted (already handled). */
static int reg_delete_removed(struct NmosImpl *im)
{
    static const int order[] = {RT_RECEIVER, RT_SENDER, RT_FLOW, RT_SOURCE};
    char path[160], raw[1024];
    int k, i, st, gone;

    for (k = 0; k < 4; k++) {
        for (i = 0; i < im->ndone; i++) {
            if (im->done[i].rt != order[k])
                continue;
            pthread_mutex_lock(&im->mu);
            gone = !reg_present(im, order[k], im->done[i].id);
            pthread_mutex_unlock(&im->mu);
            if (!gone)
                continue;
            snprintf(path, sizeof path, NMOS_REG_BASE "/resource/%s/%s", k_reg_types[order[k]],
                     im->done[i].id);
            st = http_call(im->reg_host, im->reg_port, "DELETE", path, NULL, raw, sizeof raw);
            if (reg_down(st)) {
                reg_fail(im);
                return 0;
            }
            if (st == 409) {
                reg_conflict(im, raw);
                return 0;
            }
            /* 204, or 404: it is not registered any more. */
            im->done[i--] = im->done[--im->ndone];
        }
    }
    return 1;
}

/*
 * One registration round, parents first. A 5xx or no answer fails the registry, a 409
 * unregisters at the registered version; both end the round. Any other refusal (400 ...)
 * MUST NOT be repeated unchanged (IS-04 "Node Encounters HTTP 400"): it is logged and the
 * round completes, so the resource is sent again only once something changes.
 */
static void register_all(struct NmosImpl *im)
{
    struct RegPost *posts = NULL;
    int n = 0, gen = 0, i, st;
    char raw[1024];

    if (!build_posts(im, &posts, &n, &gen))
        return;
    for (i = 0; i < n; i++) {
        st = post_one(im->reg_host, im->reg_port, posts[i].type, posts[i].json, raw, sizeof raw);
        if (reg_down(st)) {
            reg_fail(im);
            break;
        }
        if (st == 409) {
            reg_conflict(im, raw);
            break;
        }
        if (st >= 300) {
            nmos_log(im, NVDSNMOS_LOG_ERROR, "NMOS registry refused %s %s (HTTP %d)", posts[i].type,
                     posts[i].id, st);
            continue;
        }
        reg_mark(im, posts[i].rt, posts[i].id);
    }
    if (i == n) {
        im->posted_gen = gen;
        im->have_hb = 0;
        im->backoff_n = 0;
    }
    reg_free(posts, n);
}

static void reg_maintain(struct NmosImpl *im)
{
    int gen, hb_sec;

    if (im->have_sys && !im->sys_done)
        fetch_system(im);
    if (!im->have_reg || since_ms(&im->backoff_at) < im->backoff_ms)
        return;
    if (im->probe) {
        im->probe = 0;
        reg_heartbeat(im);
        return;
    }
    pthread_mutex_lock(&im->mu);
    gen = im->gen;
    pthread_mutex_unlock(&im->mu);
    if (im->posted_gen != gen && !reg_delete_removed(im))
        return;
    if ((im->sys_done || since_ms(&im->started_mono) >= 1500) && im->posted_gen != gen)
        register_all(im);
    if (im->posted_gen != gen)
        return;
    hb_sec = im->heartbeat_sec > 0 ? im->heartbeat_sec : 5;
    if (!im->have_hb || since_ms(&im->last_hb) >= hb_sec * 1000L)
        reg_heartbeat(im);
}

/* IS-04 "Controlled Unregistration": DELETE what the registry holds, children before
 * parents, the Node last. A registry that does not answer ends it (garbage collection
 * removes the rest), so shutdown is never held up for long. */
static void reg_unregister(struct NmosImpl *im)
{
    char path[160], raw[1024];
    int t, i;

    for (t = RT_RECEIVER; t >= RT_NODE; t--) {
        for (i = 0; i < im->ndone; i++) {
            if (im->done[i].rt != t)
                continue;
            snprintf(path, sizeof path, NMOS_REG_BASE "/resource/%s/%s", k_reg_types[t],
                     im->done[i].id);
            if (reg_down(
                    http_call(im->reg_host, im->reg_port, "DELETE", path, NULL, raw, sizeof raw)))
                return;
        }
    }
}

/* Unicast DNS-SD every 3 s until a registry is known (with or without Avahi). */
static void unicast_discover(struct NmosImpl *im, struct timespec *last_dns)
{
    char host[64];
    unsigned port = 0;

    if (im->have_reg || since_ms(last_dns) < 3000)
        return;
    clock_gettime(CLOCK_MONOTONIC, last_dns);
    if (dns_find("_nmos-register._tcp", host, sizeof host, &port) ||
        dns_find("_nmos-registration._tcp", host, sizeof host, &port))
        consider_peer(im, 0, 100, host, port);
    port = 0;
    if (!im->have_sys && dns_find("_nmos-system._tcp", host, sizeof host, &port))
        consider_peer(im, 1, 100, host, port);
}

static void *reg_thread(void *arg)
{
    struct NmosImpl *im = arg;
    struct timespec last_dns;
    unsigned i;

    clock_gettime(CLOCK_MONOTONIC, &im->started_mono);
    last_dns = im->started_mono;
    im->rnd = (unsigned)im->started_mono.tv_nsec ^ (unsigned)getpid();
    copy_str(im->adv_name, sizeof im->adv_name, im->host_name[0] ? im->host_name : "nmos-node");
    for (i = 0; im->adv_name[i]; i++)
        if (im->adv_name[i] == '.')
            im->adv_name[i] = '-';
#ifdef NVDSNMOS_HAVE_AVAHI
    {
        AvahiSimplePoll *sp = avahi_simple_poll_new();
        int err = 0;
        im->apoll = sp;
        if (sp) {
            im->avahi_client = avahi_client_new(avahi_simple_poll_get(sp), AVAHI_CLIENT_NO_FAIL,
                                                client_cb, im, &err);
            if (!im->avahi_client)
                nmos_log(im, NVDSNMOS_LOG_WARNING, "Avahi client failed: %s", avahi_strerror(err));
        }
        while (!im->stop) {
            if (sp)
                avahi_simple_poll_iterate(sp, 200);
            else
                poll(NULL, 0, 200);
            if (im->stop)
                break;
            unicast_discover(im, &last_dns);
            reg_maintain(im);
        }
        /* avahi_client_free releases browsers and the entry group. */
        if (im->avahi_client)
            avahi_client_free(im->avahi_client);
        im->avahi_client = NULL;
        im->avahi_group = NULL;
        for (i = 0; i < 3; i++)
            im->avahi_browsers[i] = NULL;
        if (sp)
            avahi_simple_poll_free(sp);
        im->apoll = NULL;
    }
#else
    while (!im->stop) {
        poll(NULL, 0, 200);
        if (im->stop)
            break;
        unicast_discover(im, &last_dns);
        reg_maintain(im);
    }
#endif
    reg_unregister(im);
    return NULL;
}

static void impl_free(struct NmosImpl *im, int join_thread)
{
    im->stop = 1;
    if (im->listen_fd >= 0)
        shutdown(im->listen_fd, SHUT_RDWR);
    if (join_thread && im->thread_started)
        pthread_join(im->thread, NULL);
    if (join_thread && im->reg_thread_started)
        pthread_join(im->reg_thread, NULL);
    if (im->listen_fd >= 0)
        close(im->listen_fd);
    pthread_mutex_destroy(&im->mu);
    free(im);
}

static int copy_config(struct NmosImpl *im, const NvDsNmosNodeConfig *cfg)
{
    unsigned i;
    int ok;

    if (cfg->host_name && cfg->host_name[0])
        copy_str(im->host_name, sizeof im->host_name, cfg->host_name);
    else {
        if (gethostname(im->host_name, sizeof im->host_name) != 0)
            copy_str(im->host_name, sizeof im->host_name, "nmos-node.local");
        im->host_name[sizeof im->host_name - 1] = 0;
    }
    if (cfg->seed && cfg->seed[0])
        copy_str(im->seed, sizeof im->seed, cfg->seed);
    else
        random_seed(im->seed);

    if (cfg->num_host_addresses && !cfg->host_addresses)
        return 0;
    if (cfg->num_host_addresses > NMOS_MAX_HOSTS)
        return 0;
    for (i = 0; i < cfg->num_host_addresses; i++) {
        if (!cfg->host_addresses[i] || !cfg->host_addresses[i][0])
            return 0;
        parse_ip(cfg->host_addresses[i], &ok);
        if (!ok)
            return 0;
        copy_str(im->host_addrs[i], sizeof im->host_addrs[i], cfg->host_addresses[i]);
    }
    im->num_host_addrs = cfg->num_host_addresses;
    if (im->num_host_addrs == 0)
        copy_str(im->host_addrs[im->num_host_addrs++], sizeof im->host_addrs[0], "127.0.0.1");

    im->rtp_cb = cfg->rtp_connection_activated;
    im->log_cb = cfg->log_callback;
    im->log_level = cfg->log_level;
    if (cfg->num_log_categories && !cfg->log_categories)
        return 0;
    if (cfg->num_log_categories > NMOS_MAX_LOGCATS)
        return 0;
    for (i = 0; i < cfg->num_log_categories; i++) {
        if (!cfg->log_categories[i])
            return 0;
        copy_str(im->log_categories[i], sizeof im->log_categories[i], cfg->log_categories[i]);
    }
    im->num_log_categories = cfg->num_log_categories;

    if (cfg->asset_tags && cfg->asset_tags->manufacturer && cfg->asset_tags->product &&
        cfg->asset_tags->instance_id && cfg->asset_tags->functions &&
        cfg->asset_tags->num_functions) {
        if (cfg->asset_tags->num_functions > NMOS_MAX_FUNCS)
            return 0;
        copy_str(im->manufacturer, sizeof im->manufacturer, cfg->asset_tags->manufacturer);
        copy_str(im->product, sizeof im->product, cfg->asset_tags->product);
        copy_str(im->instance_id, sizeof im->instance_id, cfg->asset_tags->instance_id);
        im->num_functions = cfg->asset_tags->num_functions;
        for (i = 0; i < im->num_functions; i++) {
            if (!cfg->asset_tags->functions[i])
                return 0;
            copy_str(im->functions[i], sizeof im->functions[i], cfg->asset_tags->functions[i]);
        }
        im->have_asset = 1;
    }

    uuid_name(im->node_id, im->seed, "node", im->host_name);
    uuid_name(im->device_id, im->seed, "device", "0");
    nmos_version_now(im->version, sizeof im->version);
    copy_str(im->iface_name, sizeof im->iface_name,
             strcmp(primary_host(im), "127.0.0.1") == 0 ? "lo" : "eth0");
    {
        unsigned char h[16];
        hash128(im->node_id, h);
        snprintf(im->port_id, sizeof im->port_id, "%02x-%02x-%02x-%02x-%02x-%02x", h[0], h[1], h[2],
                 h[3], h[4], h[5]);
    }
    return 1;
}

/* ------------------------------------------------------------ public API --- */

bool create_nmos_node_server(const NvDsNmosNodeConfig *config, NvDsNmosNodeServer *server)
{
    struct NmosImpl *im;
    struct sockaddr_in addr;
    socklen_t alen = sizeof addr;
    int on = 1, ok, fl;
    unsigned i;
    unsigned port;
    in_addr_t bind_ip;

    if (!config || !server)
        return false;
    if (server->impl)
        return false;
    if (config->num_receivers && !config->receivers)
        return false;
    if (config->num_senders && !config->senders)
        return false;
    if (config->http_port > 65535)
        return false;

    im = calloc(1, sizeof *im);
    if (!im)
        return false;
    im->owner = server;
    im->listen_fd = -1;
    pthread_mutex_init(&im->mu, NULL);
    if (!copy_config(im, config)) {
        impl_free(im, 0);
        return false;
    }
    for (i = 0; i < config->num_receivers; i++) {
        if (!config->receivers[i].sdp ||
            !add_resource(im, RES_RECEIVER, config->receivers[i].sdp)) {
            impl_free(im, 0);
            return false;
        }
    }
    for (i = 0; i < config->num_senders; i++) {
        if (!config->senders[i].sdp || !add_resource(im, RES_SENDER, config->senders[i].sdp)) {
            impl_free(im, 0);
            return false;
        }
    }

    port = config->http_port ? config->http_port : NMOS_DEFAULT_PORT;
    /* copy_config accepted every host address with parse_ip. */
    bind_ip = parse_ip(primary_host(im), &ok);
    im->listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (im->listen_fd < 0) {
        impl_free(im, 0);
        return false;
    }
    setsockopt(im->listen_fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof on);
    fl = fcntl(im->listen_fd, F_GETFD, 0);
    if (fl >= 0)
        fcntl(im->listen_fd, F_SETFD, fl | FD_CLOEXEC);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    addr.sin_addr.s_addr = bind_ip;
    if (bind(im->listen_fd, (struct sockaddr *)&addr, sizeof addr) < 0 ||
        listen(im->listen_fd, 16) < 0) {
        impl_free(im, 0);
        return false;
    }
    if (getsockname(im->listen_fd, (struct sockaddr *)&addr, &alen) == 0)
        im->port = ntohs(addr.sin_port);
    else
        im->port = port;
    if (pthread_create(&im->thread, NULL, serve_thread, im) != 0) {
        impl_free(im, 0);
        return false;
    }
    im->thread_started = 1;
    im->posted_gen = -1;
    im->heartbeat_sec = 5;
    im->ptp_domain = -1;
    im->reg_pri = 1000;
    im->sys_pri = 1000;
    if (pthread_create(&im->reg_thread, NULL, reg_thread, im) == 0)
        im->reg_thread_started = 1;
    server->impl = im;
    nmos_log(im, NVDSNMOS_LOG_INFO, "NMOS Node started");
    return true;
}

bool destroy_nmos_node_server(NvDsNmosNodeServer *server)
{
    struct NmosImpl *im;

    if (!server || !server->impl)
        return false;
    im = server->impl;
    nmos_log(im, NVDSNMOS_LOG_INFO, "NMOS Node stopped");
    server->impl = NULL;
    impl_free(im, 1);
    return true;
}

bool add_nmos_receiver_to_node_server(NvDsNmosNodeServer *server,
                                      const NvDsNmosReceiverConfig *config)
{
    struct NmosImpl *im;
    int ok;

    if (!server || !server->impl || !config || !config->sdp)
        return false;
    im = server->impl;
    pthread_mutex_lock(&im->mu);
    ok = add_resource(im, RES_RECEIVER, config->sdp);
    pthread_mutex_unlock(&im->mu);
    return ok ? true : false;
}

bool remove_nmos_receiver_from_node_server(NvDsNmosNodeServer *server, const char *id)
{
    struct NmosImpl *im;
    int ok;

    if (!server || !server->impl || !id)
        return false;
    im = server->impl;
    pthread_mutex_lock(&im->mu);
    ok = remove_resource(im, RES_RECEIVER, id);
    pthread_mutex_unlock(&im->mu);
    return ok ? true : false;
}

bool add_nmos_sender_to_node_server(NvDsNmosNodeServer *server, const NvDsNmosSenderConfig *config)
{
    struct NmosImpl *im;
    int ok;

    if (!server || !server->impl || !config || !config->sdp)
        return false;
    im = server->impl;
    pthread_mutex_lock(&im->mu);
    ok = add_resource(im, RES_SENDER, config->sdp);
    pthread_mutex_unlock(&im->mu);
    return ok ? true : false;
}

bool remove_nmos_sender_from_node_server(NvDsNmosNodeServer *server, const char *id)
{
    struct NmosImpl *im;
    int ok;

    if (!server || !server->impl || !id)
        return false;
    im = server->impl;
    pthread_mutex_lock(&im->mu);
    ok = remove_resource(im, RES_SENDER, id);
    pthread_mutex_unlock(&im->mu);
    return ok ? true : false;
}

/*
 * Application-side activation: the callback is consulted, then the SDP's
 * transport parameters become both /staged and /active (as for an IS-04
 * /target connection, see IS-05 "Interoperability - IS-04").
 */
bool nmos_connection_rtp_activate(NvDsNmosNodeServer *server, const char *id, const char *sdp)
{
    struct NmosImpl *im;
    struct NmosResource *r;
    nmos_connection_rtp_activation_callback cb;
    char uuid[40], nvds_id[80];
    int kind;
    bool ok = true;

    if (!server || !server->impl || !id)
        return false;
    if (sdp && strlen(sdp) >= NMOS_SDP_SZ)
        return false;
    im = server->impl;
    pthread_mutex_lock(&im->mu);
    r = find_res(im->receivers, NMOS_MAX_RECEIVERS, id);
    if (!r)
        r = find_res(im->senders, NMOS_MAX_SENDERS, id);
    if (!r) {
        pthread_mutex_unlock(&im->mu);
        return false;
    }
    kind = r->kind;
    copy_str(uuid, sizeof uuid, r->uuid);
    copy_str(nvds_id, sizeof nvds_id, r->nvds_id);
    cb = im->rtp_cb;
    pthread_mutex_unlock(&im->mu);

    if (cb)
        ok = cb(server, nvds_id, sdp);

    pthread_mutex_lock(&im->mu);
    r = find_uuid(im, kind, uuid);
    if (ok && r) {
        if (sdp) {
            copy_str(r->sdp, sizeof r->sdp, sdp);
            legs_from_own_sdp(im, r, &r->active);
        }
        r->active.master_enable = sdp != NULL;
        r->active.mode = ACT_IMMEDIATE;
        r->active.requested_time[0] = 0;
        nmos_version_now(r->active.activation_time, sizeof r->active.activation_time);
        memcpy(r->staged.legs, r->active.legs, sizeof r->staged.legs);
        r->staged.master_enable = r->active.master_enable;
        nmos_version_now(r->version, sizeof r->version);
        im->gen++;
    }
    pthread_mutex_unlock(&im->mu);
    return ok && r;
}
