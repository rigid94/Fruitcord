// setup.c - see setup.h. One thread, one connection at a time, requests of a few kilobytes at most. The bot's token
// is never sent back out and never logged.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#include "dc.h"
#include "net.h"
#include "setup.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#define MAX_REQ 8192
#define MAX_TRIES 5

typedef struct { int ls; setup_cb cb; void *ctx; char code[5]; atomic_int stop; int wrong; } server;
static server *g_cur;    // the one running (its thread frees it after stop)

static const char PAGE_HEAD[] =
    "<!doctype html><html lang=en><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>Fruitcord setup</title><style>body{font:16px/1.45 system-ui,sans-serif;background:#111318;color:#e8e9ed;margin:0}"
    "main{max-width:34em;margin:auto;padding:1.2em}h1{font-size:1.4em}input{font:inherit;width:100%;box-sizing:border-box;padding:.6em;"
    "margin:.3em 0 1em;border-radius:.5em;border:1px solid #444;background:#1c1f27;color:inherit}button{font:inherit;padding:.7em 1.4em;"
    "border:0;border-radius:.5em;background:#5b62d6;color:#fff}.w{background:#2a2210;border:1px solid #7a5d12;padding:.8em;border-radius:.5em}"
    ".m{padding:.8em;border-radius:.5em;background:#1c1f27}small{color:#9aa0ad}</style><main><h1>Fruitcord setup</h1>";
static const char PAGE_FORM[] =
    "<p class=w><b>Fruitcord is not made by Discord.</b> It signs in as a bot, never as your own account. A bot's token is its "
    "login: it is kept in plain text on the console, and this page sends it over your home network without encryption. If it gets "
    "out, press Reset Token on the bot's page.</p>"
    "<form method=post action=/token autocomplete=off>"
    "<label>Code shown on the phone<input name=code inputmode=numeric maxlength=4 required autofocus></label>"
    "<label>The bot's token<input name=token type=password required></label>"
    "<label>Your own user ID (optional)<input name=you inputmode=numeric maxlength=20></label>"
    "<button>Sign in</button></form>"
    "<p><small>The token: discord.com/developers, your application, Bot, Reset Token. Switch on Message Content Intent on the same "
    "page. The user ID lets the phone tell you when someone mentions you: in Discord, turn on Developer Mode, then right-click "
    "your name and choose Copy User ID. Never paste your own account's token anywhere.</small></p>";
static const char PAGE_TAIL[] = "</main></html>";

static void send_all(int fd, const char *b, size_t n) { while (n) { ssize_t k = send(fd, b, n, MSG_NOSIGNAL); if (k <= 0) return; b += k; n -= (size_t)k; } }
static void reply(int fd, int status, const char *extra_head, const char *a, const char *b) {
    char head[300]; size_t n = strlen(PAGE_HEAD) + strlen(a) + strlen(b) + strlen(PAGE_TAIL);
    int o = snprintf(head, sizeof head, "HTTP/1.1 %d %s\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
                     "X-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\nConnection: close\r\n%s\r\n", status, status == 200 ? "OK" : "Error", n, extra_head ? extra_head : "");
    send_all(fd, head, (size_t)o); send_all(fd, PAGE_HEAD, strlen(PAGE_HEAD)); send_all(fd, a, strlen(a)); send_all(fd, b, strlen(b)); send_all(fd, PAGE_TAIL, strlen(PAGE_TAIL));
}
static void html(char *out, size_t n, const char *s) {   // text into HTML
    size_t o = 0;
    for (; *s && o + 7 < n; s++) {
        if (*s == '<') o += (size_t)sprintf(out + o, "&lt;"); else if (*s == '>') o += (size_t)sprintf(out + o, "&gt;");
        else if (*s == '&') o += (size_t)sprintf(out + o, "&amp;"); else if (*s == '"') o += (size_t)sprintf(out + o, "&quot;"); else out[o++] = *s;
    }
    out[o] = 0;
}
// name=value from a form body, decoded (%XX, +), into out. 1: found
static int field(const char *body, const char *name, char *out, size_t n) {
    size_t nl = strlen(name); out[0] = 0;
    for (const char *p = body; p && *p; ) {
        const char *e = strchr(p, '&'); size_t l = e ? (size_t)(e - p) : strlen(p);
        if (l > nl && !strncmp(p, name, nl) && p[nl] == '=') {
            size_t o = 0;
            for (size_t i = nl + 1; i < l && o + 1 < n; i++) {
                char c = p[i];
                if (c == '+') c = ' ';
                else if (c == '%') {
                    if (i + 2 >= l) break;
                    char h[3] = {p[i + 1], p[i + 2], 0}; char *end; long v = strtol(h, &end, 16); if (*end) break;
                    c = (char)v; i += 2;
                }
                out[o++] = c;
            }
            out[o] = 0; return 1;
        }
        p = e ? e + 1 : NULL;
    }
    return 0;
}

static void handle(server *s, int fd) {
    char *req = malloc(MAX_REQ + 1); if (!req) return;
    size_t have = 0, head_n = 0, body_n = 0; char *end = NULL;
    struct timeval tv = {3, 0}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv); setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    for (;;) {
        if (have >= MAX_REQ) { reply(fd, 413, NULL, "<p class=m>That request is too large.</p>", ""); goto out; }
        ssize_t k = recv(fd, req + have, MAX_REQ - have, 0); if (k <= 0) goto out;
        have += (size_t)k; req[have] = 0;
        if (!end && (end = strstr(req, "\r\n\r\n"))) {
            head_n = (size_t)(end - req) + 4;
            char *cl = strcasestr(req, "\r\nContent-Length:"); if (cl && cl < end) body_n = (size_t)atol(cl + 17);
            if (body_n > MAX_REQ || head_n + body_n > MAX_REQ) { reply(fd, 413, NULL, "<p class=m>That request is too large.</p>", ""); goto out; }
        }
        if (end && have >= head_n + body_n) break;
    }
    char method[8] = "", path[64] = ""; sscanf(req, "%7s %63s", method, path);
    const char *body = req + head_n;
    if (!strcmp(method, "GET") && !strcmp(path, "/")) reply(fd, 200, NULL, PAGE_FORM, "");
    else if (!strcmp(method, "GET") && !strcmp(path, "/status")) {
        char line[160], safe[400], msg[600]; line[0] = 0; s->cb.status(s->ctx, line, sizeof line); html(safe, sizeof safe, line);
        snprintf(msg, sizeof msg, "<p class=m>%s</p><p><a href=/status style='color:#9aa7ff'>Check again</a> &middot; <a href=/ style='color:#9aa7ff'>Enter another token</a></p>", safe);
        reply(fd, 200, NULL, msg, "");
    }
    else if (!strcmp(method, "POST") && !strcmp(path, "/token")) {
        char code[16], token[400], you[32];
        field(body, "code", code, sizeof code); field(body, "token", token, sizeof token); field(body, "you", you, sizeof you);
        char *t = token; while (*t == ' ' || *t == '"') t++;
        if (!strncmp(t, "Bot ", 4)) { t += 4; while (*t == ' ' || *t == '"') t++; }
        char *y = you; while (*y == ' ') y++;
        size_t yl = strlen(y); while (yl && y[yl - 1] == ' ') y[--yl] = 0;
        size_t l = strlen(t); while (l && (t[l - 1] == ' ' || t[l - 1] == '"' || t[l - 1] == '\r' || t[l - 1] == '\n')) t[--l] = 0;
        if (s->wrong >= MAX_TRIES) reply(fd, 403, NULL, "<p class=m>Too many wrong codes. Leave Settings on the phone and open it again for a new code.</p>", "");
        else if (strcmp(code, s->code)) { s->wrong++; reply(fd, 403, NULL, "<p class=m>That isn't the code on the phone.</p>", PAGE_FORM); }
        else if (!dc_token_ok(t) || l < 20) reply(fd, 400, NULL, "<p class=m>That doesn't look like a bot's token. Copy the whole token, nothing else.</p>", PAGE_FORM);
        else if (yl && (yl < 15 || strspn(y, "0123456789") != yl)) reply(fd, 400, NULL, "<p class=m>That isn't a user ID: it is a number of 17 to 20 digits. Leave it empty if you like.</p>", PAGE_FORM);
        else if (s->cb.submit(s->ctx, t, y)) reply(fd, 500, NULL, "<p class=m>The console couldn't save it.</p>", PAGE_FORM);
        else reply(fd, 200, "Refresh: 3; url=/status\r\n", "<p class=m>Saved on the console. Checking it with Discord&hellip;</p>", "");
        memset(token, 0, sizeof token);
    }
    else reply(fd, 404, NULL, "<p class=m>Nothing here.</p>", "");
out:
    memset(req, 0, MAX_REQ); free(req);
}

static void *run(void *arg) {
    server *s = arg;
    while (!s->stop) {
        fd_set r; FD_ZERO(&r); FD_SET(s->ls, &r); struct timeval tv = {0, 250000};
        if (select(s->ls + 1, &r, NULL, NULL, &tv) <= 0) continue;
        int fd = accept(s->ls, NULL, NULL); if (fd < 0) continue;
#ifdef SO_NOSIGPIPE
        { int one = 1; setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one); }
#endif
        handle(s, fd); shutdown(fd, SHUT_RDWR); close(fd);
    }
    close(s->ls); free(s); return NULL;
}

int setup_start(const setup_cb *cb, void *ctx, int *port, char code[5]) {
    setup_stop();
    server *s = calloc(1, sizeof *s); if (!s) return -1;
    s->cb = *cb; s->ctx = ctx; s->ls = -1;
    for (int p = SETUP_PORT; p < SETUP_PORT + 5 && s->ls < 0; p++) {
        int ls = socket(AF_INET, SOCK_STREAM, 0); if (ls < 0) break;
        int one = 1; setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_ANY); a.sin_port = htons((uint16_t)p);
        if (!bind(ls, (struct sockaddr *)&a, sizeof a) && !listen(ls, 4)) { s->ls = ls; *port = p; } else close(ls);
    }
    if (s->ls < 0) { free(s); return -1; }
    uint32_t r = 0; net_random(&r, sizeof r); snprintf(s->code, sizeof s->code, "%04u", (unsigned)(r % 10000)); memcpy(code, s->code, 5);
    pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 256 * 1024); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_t t; int e = pthread_create(&t, &at, run, s); pthread_attr_destroy(&at);
    if (e) { close(s->ls); free(s); return -1; }
    g_cur = s; return 0;
}
void setup_stop(void) { if (g_cur) { g_cur->stop = 1; g_cur = NULL; } }

// The address this machine uses toward the internet: a UDP socket "connected" there (nothing is sent) tells
int setup_local_ip(char *out, size_t n) {
    int fd = socket(AF_INET, SOCK_DGRAM, 0); if (fd < 0) return -1;
    struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons(53); inet_pton(AF_INET, "1.1.1.1", &a.sin_addr);
    socklen_t al = sizeof a; int ok = !connect(fd, (struct sockaddr *)&a, sizeof a) && !getsockname(fd, (struct sockaddr *)&a, &al);
    close(fd);
    if (!ok || !a.sin_addr.s_addr) return -1;
    return inet_ntop(AF_INET, &a.sin_addr, out, (socklen_t)n) ? 0 : -1;
}
