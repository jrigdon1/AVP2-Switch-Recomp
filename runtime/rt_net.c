// WSOCK32: the game's sockets on Winsock (PC) or BSD sockets (Switch, libnx).
// Guest threads are cooperative (rt_thread.c), so a host call must never block: every host socket is non-blocking, and
// a guest socket in blocking mode (only the old sign-in code uses those) retries with a short guest sleep in between.
// Guest sockaddr_in and the socket constants are the same on all sides; error numbers are Winsock's and are translated.
// The PC services the original called home to (Sierra / WON, GameSpy) are gone: their names are answered with
// "host not found" without asking anyone. AVP2_NET=0: no networking at all; AVP2_NETLOG=1: log each call that matters, 2: each packet too.
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
typedef SOCKET HSock;
typedef int HLen;
#define HBAD INVALID_SOCKET
#define hclose closesocket
static int herr(void) { return WSAGetLastError(); }
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/ioctl.h>
#ifdef __SWITCH__
#include <switch.h>
#endif
typedef int HSock;
typedef socklen_t HLen;
#define HBAD (-1)
#define hclose close
#endif
#include "rt.h"
#include <ctype.h>

#define IMP(name) static uint32_t imp_##name(CPU* c)
#define UNUSED (void)c
#define SOCKERR 0xffffffffu
enum { W_EINTR = 10004, W_EFAULT = 10014, W_EINVAL = 10022, W_EMFILE = 10024, W_EWOULDBLOCK = 10035, W_EINPROGRESS = 10036, W_EALREADY = 10037,
       W_ENOTSOCK = 10038, W_ECONNRESET = 10054, W_EISCONN = 10056, W_ETIMEDOUT = 10060, W_NOTREADY = 10091, W_NOTINIT = 10093, W_HOSTNOTFOUND = 11001 };

static int g_up, g_log = -1; static uint32_t g_err;                      /* g_up: WSAStartup calls not yet undone */
#define LOG(...) do { if (g_log > 0) fprintf(stderr, "[net] " __VA_ARGS__); } while (0)

#ifndef _WIN32
static int herr(void)                                                    /* errno -> Winsock */
{
    switch (errno) {
    case EINTR: return 10004;  case EBADF: return 10038;  case EACCES: case EPERM: return 10013;  case EFAULT: return 10014;  case EINVAL: return 10022;
    case EMFILE: case ENFILE: return 10024;  case EINPROGRESS: return 10036;  case EALREADY: return 10037;  case ENOTSOCK: return 10038;
    case EDESTADDRREQ: return 10039;  case EMSGSIZE: return 10040;  case EPROTOTYPE: return 10041;  case ENOPROTOOPT: return 10042;
    case EPROTONOSUPPORT: return 10043;  case EOPNOTSUPP: return 10045;  case EAFNOSUPPORT: return 10047;  case EADDRINUSE: return 10048;
    case EADDRNOTAVAIL: return 10049;  case ENETDOWN: return 10050;  case ENETUNREACH: return 10051;  case ENETRESET: return 10052;
    case ECONNABORTED: return 10053;  case ECONNRESET: case EPIPE: return 10054;  case ENOBUFS: case ENOMEM: return 10055;  case EISCONN: return 10056;
    case ENOTCONN: return 10057;  case ETIMEDOUT: return 10060;  case ECONNREFUSED: return 10061;  case EHOSTDOWN: return 10064;  case EHOSTUNREACH: return 10065;
    default: if (errno == EAGAIN || errno == EWOULDBLOCK) return W_EWOULDBLOCK; return 10050;
    }
}
#endif
static uint32_t fail(int e) { g_err = (uint32_t)e; return SOCKERR; }

/* ---------------- sockets ---------------- */
typedef struct { int used, nonblock, stream; HSock s; } GSock;
#define NSOCK 64
#define SOCK_BASE 0x500u                                                 /* 0 means "no socket" to the engine; step 4 like Windows handles */
static GSock g_s[NSOCK];
static GSock* gs(uint32_t h) { uint32_t i = (h - SOCK_BASE) / 4u; return (h >= SOCK_BASE && !(h & 3u) && i < NSOCK && g_s[i].used) ? &g_s[i] : NULL; }
static uint32_t gs_new(HSock s, int stream)
{
#ifdef _WIN32
    u_long on = 1; ioctlsocket(s, FIONBIO, &on);
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
#endif
    for (uint32_t i = 0; i < NSOCK; ++i) if (!g_s[i].used) { g_s[i] = (GSock){ 1, 0, stream, s }; return SOCK_BASE + 4u * i; }
    hclose(s); return fail(W_EMFILE);
}
/* wait at most ms for a socket: bit 0 readable, bit 1 writable, bit 2 error; ms is 0 everywhere (guest threads must go on) */
static int ready(HSock s, int want)
{
#ifdef _WIN32
    fd_set r, w, e; FD_ZERO(&r); FD_ZERO(&w); FD_ZERO(&e); struct timeval tv = { 0, 0 };
    if (want & 1) FD_SET(s, &r); if (want & 2) FD_SET(s, &w); FD_SET(s, &e);
    if (select(0, &r, &w, &e, &tv) <= 0) return 0;
    return (FD_ISSET(s, &r) ? 1 : 0) | (FD_ISSET(s, &w) ? 2 : 0) | (FD_ISSET(s, &e) ? 4 : 0);
#else
    struct pollfd p = { .fd = s, .events = (short)(((want & 1) ? POLLIN : 0) | ((want & 2) ? POLLOUT : 0)) };
    if (poll(&p, 1, 0) <= 0) return 0;
    int bad = (p.revents & (POLLERR | POLLNVAL)) != 0;                   /* HUP: the end of a stream is readable */
    return ((p.revents & (POLLIN | POLLHUP)) && (want & 1) ? 1 : 0) | ((p.revents & POLLOUT) ? 2 : 0) | (bad ? 4 : 0);
#endif
}
#define BLOCK_MAX_US 20000000u                                           /* a blocking guest call gives up after 20 s */

static void guest_addr(uint32_t ga, uint32_t len, struct sockaddr_in* a)
{
    memset(a, 0, sizeof *a); a->sin_family = AF_INET;
    if (ga && len >= 8) { memcpy(&a->sin_port, g_mem + ga + 2, 2); memcpy(&a->sin_addr, g_mem + ga + 4, 4); }
}
static void addr_guest(const struct sockaddr_in* a, uint32_t ga, uint32_t glen)
{
    uint8_t b[16] = { 2, 0 }; if (!ga) return;                           /* AF_INET = 2, no length byte as BSD has */
    memcpy(b + 2, &a->sin_port, 2); memcpy(b + 4, &a->sin_addr, 4);
    uint32_t n = glen ? LD32(glen) : 16u; if (n > 16u) n = 16u;
    memcpy(g_mem + ga, b, n); if (glen) ST32(glen, 16);
}
static int inside(uint32_t p, uint32_t n) { return p >= 0x1000u && n <= RT_GUEST_SIZE && p <= RT_GUEST_SIZE - n; }
static const char* astr(const struct sockaddr_in* a, char* b) { const uint8_t* p = (const uint8_t*)&a->sin_addr; snprintf(b, 32, "%u.%u.%u.%u:%u", p[0], p[1], p[2], p[3], (unsigned)ntohs(a->sin_port)); return b; }

IMP(WSAStartup)                                                          /* (version, WSADATA*) */
{
    if (g_log < 0) g_log = getenv("AVP2_NETLOG") ? atoi(getenv("AVP2_NETLOG")) : 0;
    if (getenv("AVP2_NET") && !atoi(getenv("AVP2_NET"))) return W_NOTREADY;
    if (!g_up) {
#ifdef _WIN32
        WSADATA d; int e = WSAStartup(MAKEWORD(2, 2), &d); if (e) return (uint32_t)e;
#elif defined(__SWITCH__)
        SocketInitConfig cfg = *socketGetDefaultInitConfig();
        Result r = socketInitialize(&cfg);
        if (R_FAILED(r)) { fprintf(stderr, "[net] no networking (socketInitialize 0x%x)\n", r); return W_NOTREADY; }
#endif
        fprintf(stderr, "[net] networking on\n");
    }
    ++g_up;
    uint32_t p = IARG(c, 1);
    if (p) { memset(g_mem + p, 0, 398); uint32_t v = IARG(c, 0) & 0xffffu; ST16(p, v); ST16(p + 2, 0x0202); strcpy((char*)g_mem + p + 4, "WinSock 2.0"); strcpy((char*)g_mem + p + 261, "Running"); ST16(p + 390, NSOCK); ST16(p + 392, 65467); }
    return 0;
}
void rt_net_exit(void)                                                   /* the program ends: give the sockets back */
{
    if (!g_up) return;
    for (int i = 0; i < NSOCK; ++i) if (g_s[i].used) { hclose(g_s[i].s); g_s[i].used = 0; }
    g_up = 0;
#ifdef _WIN32
    WSACleanup();
#elif defined(__SWITCH__)
    socketExit();
#endif
}
IMP(WSACleanup) { UNUSED; if (!g_up) return fail(W_NOTINIT); if (g_up == 1) rt_net_exit(); else --g_up; return 0; }
IMP(WSAGetLastError) { UNUSED; return g_up ? g_err : (uint32_t)W_NOTINIT; }

IMP(socket)                                                              /* (af, type, protocol) */
{
    if (!g_up) return fail(W_NOTINIT);
    uint32_t type = IARG(c, 1);
    HSock s = socket(AF_INET, type == 1 ? SOCK_STREAM : SOCK_DGRAM, type == 1 ? IPPROTO_TCP : IPPROTO_UDP);
    if (s == HBAD) return fail(herr());
    uint32_t h = gs_new(s, type == 1);
    if (type != 1 && h != SOCKERR) {
        int n = 0x10000; setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char*)&n, sizeof n);       /* a burst of level data must fit */
#ifdef _WIN32
        BOOL off = FALSE; DWORD got; WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, NULL, 0, &got, NULL, NULL);   /* SIO_UDP_CONNRESET off: an ICMP answer is no receive error, as in Winsock 1 */
#endif
    }
    LOG("socket %s -> %x\n", type == 1 ? "tcp" : "udp", h);
    return h;
}
IMP(closesocket) { GSock* s = gs(IARG(c, 0)); if (!s) return fail(W_ENOTSOCK); hclose(s->s); s->used = 0; LOG("close %x\n", IARG(c, 0)); return 0; }
IMP(bind)
{
    GSock* s = gs(IARG(c, 0)); struct sockaddr_in a; char b[32]; if (!s) return fail(W_ENOTSOCK);
    guest_addr(IARG(c, 1), IARG(c, 2), &a);
    if (bind(s->s, (struct sockaddr*)&a, sizeof a) != 0) { int e = herr(); LOG("bind %s: error %d\n", astr(&a, b), e); return fail(e); }
    LOG("bind %x to %s\n", IARG(c, 0), astr(&a, b)); return 0;
}
IMP(getsockname)
{
    GSock* s = gs(IARG(c, 0)); struct sockaddr_in a; HLen n = sizeof a; if (!s) return fail(W_ENOTSOCK);
    memset(&a, 0, sizeof a); if (getsockname(s->s, (struct sockaddr*)&a, &n) != 0) return fail(herr());
    addr_guest(&a, IARG(c, 1), IARG(c, 2)); return 0;
}
static int sock_error(HSock s) { int e = 0; HLen n = sizeof e; getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&e, &n);
#ifndef _WIN32
    if (e) { errno = e; e = herr(); }
#endif
    return e; }
IMP(connect)
{
    GSock* s = gs(IARG(c, 0)); struct sockaddr_in a; char b[32]; if (!s) return fail(W_ENOTSOCK);
    guest_addr(IARG(c, 1), IARG(c, 2), &a);
    LOG("connect %x to %s\n", IARG(c, 0), astr(&a, b));
    if (connect(s->s, (struct sockaddr*)&a, sizeof a) == 0) return 0;
    int e = herr(); if (e != W_EWOULDBLOCK && e != W_EINPROGRESS) return fail(e);
    if (s->nonblock) return fail(W_EWOULDBLOCK);
    for (uint64_t end = rt_now_us() + BLOCK_MAX_US; rt_now_us() < end; rt_thread_sleep(5)) {
        if (!s->used) return fail(W_EINTR);
        int r = ready(s->s, 2); if (!r) continue;
        e = sock_error(s->s); return e ? fail(e) : (r & 2) ? 0 : fail(W_ETIMEDOUT);
    }
    return fail(W_ETIMEDOUT);
}
IMP(ioctlsocket)                                                         /* (s, cmd, u_long*) */
{
    GSock* s = gs(IARG(c, 0)); uint32_t cmd = IARG(c, 1), p = IARG(c, 2); if (!s) return fail(W_ENOTSOCK);
    if (cmd == 0x8004667eu) { s->nonblock = LD32(p) != 0; return 0; }    /* FIONBIO */
    if (cmd == 0x4004667fu) {                                            /* FIONREAD */
#ifdef _WIN32
        u_long n = 0; if (ioctlsocket(s->s, FIONREAD, &n) != 0) return fail(herr());
#else
        int n = 0; if (ioctl(s->s, FIONREAD, &n) != 0) return fail(herr());
#endif
        ST32(p, (uint32_t)n); return 0;
    }
    return fail(W_EINVAL);
}
/* Options used: SOL_SOCKET (0xffff) SO_REUSEADDR 4, SO_KEEPALIVE 8, SO_BROADCAST 0x20, SO_SNDBUF 0x1001, SO_RCVBUF 0x1002, SO_ERROR 0x1007; TCP_NODELAY (6, 1) */
static int opt_map(uint32_t l, uint32_t o, int* hl, int* ho)
{
    if (l == 6 && o == 1) { *hl = IPPROTO_TCP; *ho = 1; return 1; }
    if (l != 0xffffu) return 0;
    *hl = SOL_SOCKET;
    switch (o) {
    case 4: *ho = SO_REUSEADDR; return 1;   case 8: *ho = SO_KEEPALIVE; return 1;   case 0x20: *ho = SO_BROADCAST; return 1;
    case 0x1001: *ho = SO_SNDBUF; return 1; case 0x1002: *ho = SO_RCVBUF; return 1; case 0x1007: *ho = SO_ERROR; return 1;
    }
    return 0;
}
IMP(setsockopt)                                                          /* (s, level, opt, val*, len) */
{
    GSock* s = gs(IARG(c, 0)); int hl, ho, v = 0; uint32_t p = IARG(c, 3), n = IARG(c, 4); if (!s) return fail(W_ENOTSOCK);
    if (!opt_map(IARG(c, 1), IARG(c, 2), &hl, &ho)) { LOG("setsockopt level %x option %x: left out\n", IARG(c, 1), IARG(c, 2)); return 0; }
    if (p) memcpy(&v, g_mem + p, n < 4 ? n : 4);
    return setsockopt(s->s, hl, ho, (const char*)&v, sizeof v) == 0 ? 0 : fail(herr());
}
IMP(getsockopt)
{
    GSock* s = gs(IARG(c, 0)); int hl, ho, v = 0; HLen n = sizeof v; if (!s) return fail(W_ENOTSOCK);
    if (!opt_map(IARG(c, 1), IARG(c, 2), &hl, &ho)) return fail(W_EINVAL);
    if (ho == SO_ERROR) v = sock_error(s->s); else if (getsockopt(s->s, hl, ho, (char*)&v, &n) != 0) return fail(herr());
    ST32(IARG(c, 3), (uint32_t)v); if (IARG(c, 4)) ST32(IARG(c, 4), 4); return 0;
}

static uint32_t do_recv(CPU* c, uint32_t from, uint32_t flen)            /* (s, buf, len, flags[, from, fromlen]) */
{
    GSock* s = gs(IARG(c, 0)); uint32_t buf = IARG(c, 1), len = IARG(c, 2); if (!s) return fail(W_ENOTSOCK);
    if (!inside(buf, len)) return fail(W_EFAULT);
    for (uint64_t end = rt_now_us() + BLOCK_MAX_US;;) {
        struct sockaddr_in a; HLen n = sizeof a; memset(&a, 0, sizeof a);
        int r = (int)recvfrom(s->s, (char*)g_mem + buf, (int)len, (IARG(c, 3) & 2u) ? MSG_PEEK : 0, (struct sockaddr*)&a, &n);
        if (r >= 0) { if (from) addr_guest(&a, from, flen); if (g_log > 1) { char b[32]; LOG("%x <- %s: %d bytes\n", IARG(c, 0), astr(&a, b), r); } return (uint32_t)r; }
        int e = herr(); if (!s->stream && (e == 10054 || e == 10061)) { if (rt_now_us() < end) continue; }   /* an answer to something sent to a player who has gone: nothing to the others */
        if (e != W_EWOULDBLOCK) LOG("receive on %x: error %d\n", IARG(c, 0), e); if (e != W_EWOULDBLOCK || s->nonblock) return fail(e);
        if (rt_now_us() >= end) return fail(W_ETIMEDOUT);
        rt_thread_sleep(5); if (!s->used) return fail(W_EINTR);
    }
}
IMP(recv) { return do_recv(c, 0, 0); }
IMP(recvfrom) { return do_recv(c, IARG(c, 4), IARG(c, 5)); }
static uint32_t do_send(CPU* c, uint32_t to, uint32_t tlen)              /* (s, buf, len, flags[, to, tolen]) */
{
    GSock* s = gs(IARG(c, 0)); uint32_t buf = IARG(c, 1), len = IARG(c, 2); if (!s) return fail(W_ENOTSOCK);
    if (!inside(buf, len)) return fail(W_EFAULT);
    struct sockaddr_in a; if (to) guest_addr(to, tlen, &a);
    for (uint64_t end = rt_now_us() + BLOCK_MAX_US;;) {
        int r = to ? (int)sendto(s->s, (const char*)g_mem + buf, (int)len, 0, (struct sockaddr*)&a, sizeof a) : (int)send(s->s, (const char*)g_mem + buf, (int)len, 0);
        if (g_log > 1 && to) { char b[32]; LOG("%x -> %s: %d of %u bytes\n", IARG(c, 0), astr(&a, b), r, len); }
        if (r >= 0) return (uint32_t)r;
        int e = herr(); if (e != W_EWOULDBLOCK) LOG("send on %x: error %d\n", IARG(c, 0), e); if (e != W_EWOULDBLOCK || s->nonblock) return fail(e);
        if (rt_now_us() >= end) return fail(W_ETIMEDOUT);
        rt_thread_sleep(5); if (!s->used) return fail(W_EINTR);
    }
}
IMP(send) { return do_send(c, 0, 0); }
IMP(sendto) { return do_send(c, IARG(c, 4), IARG(c, 5)); }

/* fd_set: { u_int count; SOCKET s[64]; } */
IMP(FDIsSet) { uint32_t h = IARG(c, 0), p = IARG(c, 1), n = LD32(p); for (uint32_t i = 0; i < n && i < 64; ++i) if (LD32(p + 4 + 4 * i) == h) return 1; return 0; }
IMP(select)                                                              /* (n, read*, write*, except*, timeval*) */
{
    uint32_t tv = IARG(c, 4), set[3]; uint64_t end = tv ? rt_now_us() + LD32(tv) * 1000000ull + LD32(tv + 4) : UINT64_MAX;
    for (int k = 0; k < 3; ++k) set[k] = IARG(c, k + 1);
    for (;;) {
        uint32_t out[3][64], n[3] = { 0, 0, 0 };
        for (int k = 0; k < 3; ++k) if (set[k]) {
            uint32_t m = LD32(set[k]); if (m > 64) m = 64;
            for (uint32_t i = 0; i < m; ++i) {
                uint32_t h = LD32(set[k] + 4 + 4 * i); GSock* s = gs(h); if (!s) return fail(W_ENOTSOCK);
                int r = ready(s->s, k == 0 ? 1 : 2);
                if (r & (k == 0 ? 1 | 4 : k == 1 ? 2 : 4)) out[k][n[k]++] = h;
            }
        }
        uint32_t total = n[0] + n[1] + n[2];
        if (total || rt_now_us() >= end) {
            for (int k = 0; k < 3; ++k) if (set[k]) { ST32(set[k], n[k]); for (uint32_t i = 0; i < n[k]; ++i) ST32(set[k] + 4 + 4 * i, out[k][i]); }
            return total;
        }
        uint64_t left = end - rt_now_us(); rt_thread_sleep(left > 5000u ? 5u : 1u);
    }
}
IMP(shutdown) { GSock* s = gs(IARG(c, 0)); if (!s) return fail(W_ENOTSOCK); return shutdown(s->s, (int)IARG(c, 1)) == 0 ? 0 : fail(herr()); }

/* ---------------- names and addresses ---------------- */
static int closed_service(const char* n)                                 /* long gone; whoever owns the names today is not asked */
{
    static const char* d[] = { "sierra.com", "won.net", "gamespy.com", "gamespy.net" };
    size_t l = strlen(n);
    if (getenv("AVP2_NETLAN") && strchr(n, '.')) return 1;                /* test switch: no internet names at all */
    for (size_t i = 0; i < sizeof d / sizeof d[0]; ++i) {
        size_t k = strlen(d[i]); if (l < k || (l > k && n[l - k - 1] != '.')) continue;
        size_t j = 0; while (j < k && tolower((unsigned char)n[l - k + j]) == d[i][j]) ++j;
        if (j == k) return 1;
    }
    return 0;
}
static int parse_ip(const char* s, uint8_t ip[4])
{
    unsigned a, b, d, e; char extra;
    if (sscanf(s, "%u.%u.%u.%u%c", &a, &b, &d, &e, &extra) != 4 || a > 255 || b > 255 || d > 255 || e > 255) return 0;
    ip[0] = (uint8_t)a; ip[1] = (uint8_t)b; ip[2] = (uint8_t)d; ip[3] = (uint8_t)e; return 1;
}
IMP(gethostbyname)
{
    static uint32_t buf; char n[256]; uint8_t ip[8][4]; uint32_t g = IARG(c, 0), k = 0; size_t i = 0;
    if (!g_up) { g_err = W_NOTINIT; return 0; }
    while (g && i + 1 < sizeof n && LD8(g + (uint32_t)i)) { n[i] = (char)LD8(g + (uint32_t)i); ++i; } n[i] = 0;
    if (closed_service(n)) { LOG("%s: a service that closed, not asked\n", n); g_err = W_HOSTNOTFOUND; return 0; }
    if (g_log > 1) LOG("name %s asked from %08x\n", n, LD32(c->r[4])); if (parse_ip(n, ip[0])) k = 1;                                       /* already an address (the game asks about every player and server this way): no name server */
    else {
        struct hostent* h = gethostbyname(n);
        if (h && h->h_addrtype == AF_INET) for (; k < 8 && h->h_addr_list[k]; ++k) memcpy(ip[k], h->h_addr_list[k], 4);
        if (!k) { LOG("%s: not found\n", n); g_err = W_HOSTNOTFOUND; return 0; }
        LOG("%s is %u.%u.%u.%u\n", n, ip[0][0], ip[0][1], ip[0][2], ip[0][3]);
    }
    if (!buf) buf = rt_malloc(512);                                      /* hostent: name, aliases, short type, short length, list */
    uint32_t list = buf + 32, adr = buf + 80, nm = buf + 128;
    memset(g_mem + buf, 0, 512); snprintf((char*)g_mem + nm, 256, "%s", n);
    for (uint32_t j = 0; j < k; ++j) { memcpy(g_mem + adr + 4 * j, ip[j], 4); ST32(list + 4 * j, adr + 4 * j); }
    ST32(buf, nm); ST32(buf + 4, list + 4 * k); ST16(buf + 8, 2); ST16(buf + 10, 4); ST32(buf + 12, list);
    return buf;
}
IMP(gethostname)
{
    char n[128] = ""; uint32_t p = IARG(c, 0), l = IARG(c, 1);
    if (!g_up) return fail(W_NOTINIT);
    if (gethostname(n, sizeof n - 1) != 0) return fail(herr());
    if (!l || strlen(n) >= l) return fail(W_EFAULT);
    memcpy(g_mem + p, n, strlen(n) + 1); return 0;
}
IMP(htonl) { return __builtin_bswap32(IARG(c, 0)); }
IMP(htons) { return (uint32_t)__builtin_bswap16((uint16_t)IARG(c, 0)); }
IMP(inet_addr)
{
    char s[64]; uint32_t g = IARG(c, 0); size_t i = 0; while (g && i + 1 < sizeof s && LD8(g + (uint32_t)i)) { s[i] = (char)LD8(g + (uint32_t)i); ++i; } s[i] = 0;
    unsigned a, b, d, e; char extra;
    if (sscanf(s, "%u.%u.%u.%u%c", &a, &b, &d, &e, &extra) != 4 || a > 255 || b > 255 || d > 255 || e > 255) return 0xffffffffu;   /* INADDR_NONE */
    return a | (b << 8) | (d << 16) | (e << 24);                         /* network byte order as stored in memory */
}
IMP(inet_ntoa) { static uint32_t buf; if (!buf) buf = rt_malloc(16); uint32_t a = IARG(c, 0); char s[16]; snprintf(s, sizeof s, "%u.%u.%u.%u", a & 255u, (a >> 8) & 255u, (a >> 16) & 255u, a >> 24); memcpy(g_mem + buf, s, strlen(s) + 1); return buf; }

#define S(ord, fn, pop) { "WSOCK32.dll", ord, imp_##fn, pop }
IMP(none) { (void)c; return 0; }
const RtImpImpl rt_impls_net[] = {
    S("#2", bind, 12), S("#3", closesocket, 4), S("#4", connect, 12), S("#6", getsockname, 12), S("#7", getsockopt, 20), S("#8", htonl, 4), S("#9", htons, 4),
    /* the Master Server Patch's server code (test server only): no city database, no names for addresses */
    { "libGeoIP-1.dll", "GeoIP_open", imp_none, 0 }, { "libGeoIP-1.dll", "GeoIP_delete", imp_none, 0 }, { "libGeoIP-1.dll", "GeoIP_record_by_addr", imp_none, 0 }, { "libGeoIP-1.dll", "GeoIPRecord_delete", imp_none, 0 },
    S("#51", none, 12),
    S("#10", inet_addr, 4), S("#11", inet_ntoa, 4), S("#12", ioctlsocket, 12), S("#14", htonl, 4), S("#15", htons, 4), S("#16", recv, 16), S("#17", recvfrom, 24),
    S("#18", select, 20), S("#19", send, 16), S("#20", sendto, 24), S("#21", setsockopt, 20), S("#22", shutdown, 8), S("#23", socket, 12),
    S("#52", gethostbyname, 4), S("#57", gethostname, 8), S("#111", WSAGetLastError, 0), S("#115", WSAStartup, 8), S("#116", WSACleanup, 0), S("#151", FDIsSet, 8),
};
const uint32_t rt_nimpls_net = sizeof rt_impls_net / sizeof rt_impls_net[0];
