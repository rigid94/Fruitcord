// fake_discord.c - see fake_discord.h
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
#include "fake_discord.h"

#define KEEP 256
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static fd_handler g_handler;
static struct { fd_req q; char *body; } g_log[KEEP];
static int g_n;

static void header(const char *head, const char *name, char *out, size_t n) {
    out[0] = 0; size_t nl = strlen(name);
    for (const char *p = head; p && *p; ) {
        const char *e = strstr(p, "\r\n"); if (!e) break;
        if ((size_t)(e - p) > nl && !strncasecmp(p, name, nl) && p[nl] == ':') {
            const char *v = p + nl + 1; while (*v == ' ') v++;
            size_t l = (size_t)(e - v); if (l >= n) l = n - 1;
            memcpy(out, v, l); out[l] = 0; return;
        }
        p = e + 2;
    }
}
static int send_all(int fd, const char *b, size_t n) {
    while (n) { ssize_t k = send(fd, b, n, MSG_NOSIGNAL); if (k <= 0) return -1; b += k; n -= (size_t)k; }
    return 0;
}

static void *serve(void *arg) {
    int fd = (int)(intptr_t)arg; size_t cap = 1 << 16, have = 0; char *buf = malloc(cap);
    for (;;) {
        char *end;
        for (;;) {   // one request's head
            buf[have] = 0; end = strstr(buf, "\r\n\r\n"); if (end) break;
            if (have + 1 >= cap) goto out;
            ssize_t k = recv(fd, buf + have, cap - 1 - have, 0); if (k <= 0) goto out;
            have += (size_t)k;
        }
        size_t head_n = (size_t)(end - buf) + 4; char cl[32];
        end[2] = 0;   // (the head, each line with its "\r\n")
        header(strstr(buf, "\r\n") + 2, "Content-Length", cl, sizeof cl);
        size_t body_n = (size_t)atol(cl);
        if (head_n + body_n + 1 > cap) { cap = head_n + body_n + 1; buf = realloc(buf, cap); }
        while (have < head_n + body_n) { ssize_t k = recv(fd, buf + have, head_n + body_n - have, 0); if (k <= 0) goto out; have += (size_t)k; }

        fd_req q; memset(&q, 0, sizeof q);
        sscanf(buf, "%7s %299s", q.method, q.path);
        const char *lines = strstr(buf, "\r\n") + 2;
        header(lines, "Authorization", q.auth, sizeof q.auth); header(lines, "User-Agent", q.agent, sizeof q.agent);
        header(lines, "Content-Type", q.ctype, sizeof q.ctype);
        char *body = malloc(body_n + 1); memcpy(body, buf + head_n, body_n); body[body_n] = 0; q.body = body;

        fd_reply r = {.status = 200, .body = "{}"};
        pthread_mutex_lock(&g_mu);
        if (g_n < KEEP) { g_log[g_n].q = q; g_log[g_n].body = strdup(body); g_n++; }
        if (g_handler) g_handler(&q, &r);
        pthread_mutex_unlock(&g_mu);
        free(body);

        size_t bl = r.body_len ? r.body_len : strlen(r.body); char *out = malloc(bl * 2 + 1024); int o;
        o = sprintf(out, "HTTP/1.1 %d X\r\nContent-Type: application/json\r\n%s%s", r.status, r.headers ? r.headers : "", r.close ? "Connection: close\r\n" : "");
        if (r.chunked) {   // two chunks (one when it is a single byte), then the end
            size_t a = bl / 2;
            o += sprintf(out + o, "Transfer-Encoding: chunked\r\n\r\n");
            if (a) { o += sprintf(out + o, "%zx\r\n", a); memcpy(out + o, r.body, a); o += (int)a; o += sprintf(out + o, "\r\n"); }
            if (bl - a) { o += sprintf(out + o, "%zx;ext=1\r\n", bl - a); memcpy(out + o, r.body + a, bl - a); o += (int)(bl - a); o += sprintf(out + o, "\r\n"); }
            o += sprintf(out + o, "0\r\n\r\n");
        } else { o += sprintf(out + o, "Content-Length: %zu\r\n\r\n", bl); memcpy(out + o, r.body, bl); o += (int)bl; }
        int bad = send_all(fd, out, (size_t)o); free(out);
        if (bad || r.close) goto out;
        memmove(buf, buf + head_n + body_n, have - head_n - body_n); have -= head_n + body_n;
    }
out:
    free(buf); close(fd); return NULL;
}

static void *acceptor(void *arg) {
    int ls = (int)(intptr_t)arg;
    for (;;) {
        int fd = accept(ls, NULL, NULL); if (fd < 0) continue;
        pthread_t t; pthread_create(&t, NULL, serve, (void *)(intptr_t)fd); pthread_detach(t);
    }
    return NULL;
}

int fd_start(fd_handler h) {
    g_handler = h;
    int ls = socket(AF_INET, SOCK_STREAM, 0); if (ls < 0) return 0;
    struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t al = sizeof a;
    if (bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 16) || getsockname(ls, (struct sockaddr *)&a, &al)) { close(ls); return 0; }
    pthread_t t; pthread_create(&t, NULL, acceptor, (void *)(intptr_t)ls); pthread_detach(t);
    return ntohs(a.sin_port);
}
int fd_count(void) { pthread_mutex_lock(&g_mu); int n = g_n; pthread_mutex_unlock(&g_mu); return n; }
void fd_get(int i, fd_req *out, char *body, size_t body_n) {
    pthread_mutex_lock(&g_mu);
    if (i < 0) i = g_n - 1;
    memset(out, 0, sizeof *out); if (body && body_n) body[0] = 0;
    if (i >= 0 && i < g_n) { *out = g_log[i].q; if (body && body_n) snprintf(body, body_n, "%s", g_log[i].body); }
    out->body = body && body_n ? body : "";
    pthread_mutex_unlock(&g_mu);
}
void fd_reset(void) {
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < g_n; i++) free(g_log[i].body);
    g_n = 0;
    pthread_mutex_unlock(&g_mu);
}
