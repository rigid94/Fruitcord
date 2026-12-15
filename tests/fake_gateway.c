// fake_gateway.c - see fake_gateway.h
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>
#include "bearssl.h"
#include "net.h"
#include "json.h"
#include "fake_gateway.h"

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;   // the state below and writes to g_fd
static int g_fd = -1, g_beat_ms = 200, g_answer = 1, g_resume = 1;
static long long g_seq;
static char g_token[200], *g_ready;
static fg_stats g_st;

static int send_all(int fd, const void *b, size_t n) {
    const char *p = b; while (n) { ssize_t k = send(fd, p, n, MSG_NOSIGNAL); if (k <= 0) return -1; p += k; n -= (size_t)k; }
    return 0;
}
static int recv_all(int fd, void *b, size_t n) {
    char *p = b; while (n) { ssize_t k = recv(fd, p, n, 0); if (k <= 0) return -1; p += k; n -= (size_t)k; }
    return 0;
}
static void frame(int fd, int op, const void *data, size_t n) {   // (g_mu held) server frames go out unmasked
    uint8_t h[10]; size_t o = 0; h[o++] = (uint8_t)(0x80 | op);
    if (n < 126) h[o++] = (uint8_t)n;
    else if (n < 65536) { h[o++] = 126; h[o++] = (uint8_t)(n >> 8); h[o++] = (uint8_t)n; }
    else { h[o++] = 127; for (int i = 7; i >= 0; i--) h[o++] = (uint8_t)((uint64_t)n >> (8 * i)); }
    if (fd >= 0) { send_all(fd, h, o); send_all(fd, data, n); }
}
static void text(int fd, const char *s) { frame(fd, 1, s, strlen(s)); }

static void *serve(void *arg) {
    int fd = (int)(intptr_t)arg; char head[4096]; size_t have = 0;
    for (;;) {   // the upgrade request
        ssize_t k = recv(fd, head + have, sizeof head - 1 - have, 0); if (k <= 0) { close(fd); return NULL; }
        have += (size_t)k; head[have] = 0; if (strstr(head, "\r\n\r\n")) break;
    }
    char *key = strcasestr(head, "Sec-WebSocket-Key:"), acc[64], out[256];
    if (!key) { close(fd); return NULL; }
    key += 18; while (*key == ' ') key++; key[strcspn(key, "\r\n")] = 0;
    br_sha1_context sh; uint8_t dig[20]; br_sha1_init(&sh); br_sha1_update(&sh, key, strlen(key));
    br_sha1_update(&sh, "258EAFA5-E914-47DA-95CA-C5AB0DC85B11", 36); br_sha1_out(&sh, dig); net_base64(dig, 20, acc);
    int o = snprintf(out, sizeof out, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n", acc);
    send_all(fd, out, (size_t)o);

    pthread_mutex_lock(&g_mu);
    if (g_fd >= 0) shutdown(g_fd, SHUT_RDWR);
    g_fd = fd; g_st.connects++;
    snprintf(out, sizeof out, "{\"t\":null,\"s\":null,\"op\":10,\"d\":{\"heartbeat_interval\":%d,\"_trace\":[\"fake\"]}}", g_beat_ms); text(fd, out);
    pthread_mutex_unlock(&g_mu);

    for (;;) {
        uint8_t h[2], ext[8], mask[4]; uint64_t len;
        if (recv_all(fd, h, 2)) break;
        len = h[1] & 0x7f;
        if (len == 126) { if (recv_all(fd, ext, 2)) break; len = (uint64_t)ext[0] << 8 | ext[1]; }
        else if (len == 127) { if (recv_all(fd, ext, 8)) break; len = 0; for (int i = 0; i < 8; i++) len = len << 8 | ext[i]; }
        if (!(h[1] & 0x80) || len > (1 << 20)) break;                      // a client's frames are masked
        if (recv_all(fd, mask, 4)) break;
        char *p = malloc(len + 1); if (recv_all(fd, p, len)) { free(p); break; }
        for (uint64_t i = 0; i < len; i++) p[i] ^= (char)mask[i & 3];
        p[len] = 0;
        int wop = h[0] & 15;
        if (wop == 8) { free(p); break; }
        if (wop != 1) { free(p); continue; }

        js j; js_init(&j, p, len); char k[32], tok[200] = "", sess[128] = ""; int op = -1; long long seq = -1, bseq = -1;
        if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
            if (!strcmp(k, "op")) op = (int)js_int(&j);
            else if (!strcmp(k, "d") && js_type(&j) == '{') {
                js_obj(&j);
                while (js_key(&j, k, sizeof k)) {
                    if (!strcmp(k, "token")) js_str(&j, tok, sizeof tok); else if (!strcmp(k, "session_id")) js_str(&j, sess, sizeof sess);
                    else if (!strcmp(k, "seq")) seq = js_int(&j); else js_skip(&j);
                }
            }
            else if (!strcmp(k, "d") && js_type(&j) == '0') bseq = js_int(&j);
            else js_skip(&j);
        }
        pthread_mutex_lock(&g_mu);
        int mine = g_fd == fd, bye = 0;
        if (!mine) { }
        else if (op == 1) { g_st.heartbeats++; g_st.last_beat_seq = bseq; if (g_answer) text(fd, "{\"t\":null,\"s\":null,\"op\":11,\"d\":null}"); }
        else if (op == 2) {
            g_st.identifies++; snprintf(g_st.identify, sizeof g_st.identify, "%s", p);
            if (strcmp(tok, g_token)) { uint8_t c[] = {4004 >> 8, 4004 & 255, 'A', 'u', 't', 'h'}; frame(fd, 8, c, sizeof c); bye = 1; }
            else {
                g_seq = 1; size_t n = strlen(g_ready) + 64; char *m = malloc(n);
                snprintf(m, n, "{\"t\":\"READY\",\"s\":1,\"op\":0,\"d\":%s}", g_ready); text(fd, m); free(m);
            }
        }
        else if (op == 4) { g_st.voices++; snprintf(g_st.voice, sizeof g_st.voice, "%s", p); }
        else if (op == 3) { g_st.presences++; snprintf(g_st.presence, sizeof g_st.presence, "%s", p); }
        else if (op == 6) {
            g_st.resumes++; g_st.resume_seq = seq; snprintf(g_st.resume_session, sizeof g_st.resume_session, "%s", sess);
            if (g_resume && !strcmp(tok, g_token)) { snprintf(out, sizeof out, "{\"t\":\"RESUMED\",\"s\":%lld,\"op\":0,\"d\":{\"_trace\":[]}}", ++g_seq); text(fd, out); }
            else text(fd, "{\"t\":null,\"s\":null,\"op\":9,\"d\":false}");
        }
        pthread_mutex_unlock(&g_mu);
        free(p);
        if (bye) break;
    }
    pthread_mutex_lock(&g_mu); if (g_fd == fd) g_fd = -1; pthread_mutex_unlock(&g_mu);
    close(fd); return NULL;
}
static void *acceptor(void *arg) {
    int ls = (int)(intptr_t)arg;
    for (;;) { int fd = accept(ls, NULL, NULL); if (fd < 0) continue; pthread_t t; pthread_create(&t, NULL, serve, (void *)(intptr_t)fd); pthread_detach(t); }
    return NULL;
}

int fg_start(const char *good_token, int heartbeat_ms) {
    snprintf(g_token, sizeof g_token, "%s", good_token); g_beat_ms = heartbeat_ms;
    if (!g_ready) g_ready = strdup("{\"session_id\":\"sess-1\",\"resume_gateway_url\":\"wss://gateway-test.discord.gg\"}");
    int ls = socket(AF_INET, SOCK_STREAM, 0); if (ls < 0) return 0;
    struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); socklen_t al = sizeof a;
    if (bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 16) || getsockname(ls, (struct sockaddr *)&a, &al)) { close(ls); return 0; }
    pthread_t t; pthread_create(&t, NULL, acceptor, (void *)(intptr_t)ls); pthread_detach(t);
    return ntohs(a.sin_port);
}
void fg_ready(const char *d) { pthread_mutex_lock(&g_mu); free(g_ready); g_ready = strdup(d); pthread_mutex_unlock(&g_mu); }
void fg_dispatch(const char *type, const char *d) {
    size_t n = strlen(d) + strlen(type) + 64; char *m = malloc(n);
    pthread_mutex_lock(&g_mu);
    snprintf(m, n, "{\"t\":\"%s\",\"s\":%lld,\"op\":0,\"d\":%s}", type, ++g_seq, d); text(g_fd, m);
    pthread_mutex_unlock(&g_mu); free(m);
}
void fg_raw(const char *json) { pthread_mutex_lock(&g_mu); text(g_fd, json); pthread_mutex_unlock(&g_mu); }
void fg_close(int code) {
    pthread_mutex_lock(&g_mu);
    uint8_t c[2] = {(uint8_t)(code >> 8), (uint8_t)code}; frame(g_fd, 8, c, 2);
    if (g_fd >= 0) shutdown(g_fd, SHUT_RDWR);
    pthread_mutex_unlock(&g_mu);
}
void fg_kill(void) { pthread_mutex_lock(&g_mu); if (g_fd >= 0) shutdown(g_fd, SHUT_RDWR); pthread_mutex_unlock(&g_mu); }
void fg_set(int answer_beats, int allow_resume) { pthread_mutex_lock(&g_mu); g_answer = answer_beats; g_resume = allow_resume; pthread_mutex_unlock(&g_mu); }
void fg_get(fg_stats *out) { pthread_mutex_lock(&g_mu); *out = g_st; pthread_mutex_unlock(&g_mu); }
int fg_connected(void) { pthread_mutex_lock(&g_mu); int c = g_fd >= 0; pthread_mutex_unlock(&g_mu); return c; }
