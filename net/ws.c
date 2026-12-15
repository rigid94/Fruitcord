// ws.c - a WebSocket client (RFC 6455): the opening handshake, masked frames out, whole messages in.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "bearssl.h"
#include "net.h"

struct ws {
    nconn *c;
    uint8_t *in; size_t in_n, in_cap;      // raw bytes read and not yet parsed
    uint8_t *msg; size_t msg_n, msg_cap;   // the message being put together
    int msg_op, closed;
    char why[160];
};
const char *ws_why(ws *w) { return w->why[0] ? w->why : net_why(w->c); }

static int grow(uint8_t **b, size_t *cap, size_t need) {
    if (need <= *cap) return 0;
    size_t nc = *cap ? *cap : 4096; while (nc < need) nc *= 2;
    uint8_t *nb = realloc(*b, nc); if (!nb) return -1;
    *b = nb; *cap = nc; return 0;
}

ws *ws_open(const char *host, int port, int tls, const char *path, const char *headers, int timeout_ms,
            int *err, char *why, size_t why_n) {
    int e = NET_OK; if (why && why_n) why[0] = 0;
    ws *w = calloc(1, sizeof *w); if (!w) { if (err) *err = NET_ENOMEM; return NULL; }
    w->c = net_open(host, port, tls, timeout_ms, &e, why, why_n);
    if (!w->c) { free(w); if (err) *err = e; return NULL; }
    uint8_t key[16]; char key64[32], want64[32]; net_random(key, sizeof key); net_base64(key, sizeof key, key64);
    { // the accept value the server has to answer with: base64(SHA-1(key + GUID))
        br_sha1_context sh; uint8_t dig[20]; br_sha1_init(&sh);
        br_sha1_update(&sh, key64, strlen(key64)); br_sha1_update(&sh, "258EAFA5-E914-47DA-95CA-C5AB0DC85B11", 36);
        br_sha1_out(&sh, dig); net_base64(dig, sizeof dig, want64);
    }
    char *req = malloc(strlen(path) + strlen(host) + (headers ? strlen(headers) : 0) + 256);
    if (!req) { e = NET_ENOMEM; goto fail; }
    int n = sprintf(req, "GET %s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: %s\r\n"
                         "Sec-WebSocket-Version: 13\r\n%s\r\n", path, host, key64, headers ? headers : "");
    e = net_write(w->c, req, (size_t)n); free(req);
    if (e != NET_OK) goto fail;
    // the answer's header block; bytes after it are already frames
    for (;;) {
        if (grow(&w->in, &w->in_cap, w->in_n + 2049)) { e = NET_ENOMEM; goto fail; }
        int k = net_read(w->c, w->in + w->in_n, 2048, timeout_ms);
        if (k <= 0) { e = k ? k : NET_EIO; goto fail; }
        w->in_n += (size_t)k; w->in[w->in_n] = 0;
        char *end = strstr((char *)w->in, "\r\n\r\n");
        if (end) {
            int status = 0; char *acc = strcasestr((char *)w->in, "\r\nSec-WebSocket-Accept:");
            if (sscanf((char *)w->in, "HTTP/%*d.%*d %d", &status) != 1 || status != 101) {
                snprintf(w->why, sizeof w->why, "no upgrade: HTTP %d", status); e = NET_EPROTO; goto fail;
            }
            if (acc) { acc += 23; while (*acc == ' ') acc++; }
            if (!acc || acc > end || strncmp(acc, want64, strlen(want64))) { snprintf(w->why, sizeof w->why, "bad accept key"); e = NET_EPROTO; goto fail; }
            size_t used = (size_t)(end + 4 - (char *)w->in);
            memmove(w->in, w->in + used, w->in_n - used); w->in_n -= used;
            break;
        }
        if (w->in_n > 32 * 1024) { e = NET_EPROTO; goto fail; }
    }
    if (err) *err = NET_OK;
    return w;
fail:
    if (err) *err = e;
    if (why && why_n && !why[0]) snprintf(why, why_n, "%s%s%s", net_strerror(e), ws_why(w)[0] ? ": " : "", ws_why(w));
    net_close(w->c); free(w->in); free(w->msg); free(w);
    return NULL;
}

int ws_send(ws *w, int op, const void *data, size_t n) {
    if (w->closed) return NET_CLOSED;
    uint8_t *f = malloc(n + 14); if (!f) return NET_ENOMEM;
    size_t o = 0; f[o++] = (uint8_t)(0x80 | op);
    if (n < 126) f[o++] = (uint8_t)(0x80 | n);
    else if (n < 65536) { f[o++] = 0x80 | 126; f[o++] = (uint8_t)(n >> 8); f[o++] = (uint8_t)n; }
    else { f[o++] = 0x80 | 127; for (int i = 7; i >= 0; i--) f[o++] = (uint8_t)((uint64_t)n >> (8 * i)); }
    uint8_t mask[4]; net_random(mask, 4); memcpy(f + o, mask, 4); o += 4;
    const uint8_t *d = data; for (size_t i = 0; i < n; i++) f[o + i] = d[i] ^ mask[i & 3];
    int e = net_write(w->c, f, o + n); free(f);
    return e;
}

// One frame from w->in if it's all there: 1 (taken), 0 (need more bytes), NET_E*
static int take_frame(ws *w, int *fin, int *op, uint8_t **payload, size_t *plen, size_t *total, size_t max) {
    if (w->in_n < 2) return 0;
    uint8_t *p = w->in; size_t hl = 2; uint64_t len = p[1] & 0x7f; int masked = p[1] & 0x80;
    if (len == 126) { if (w->in_n < 4) return 0; len = (uint64_t)p[2] << 8 | p[3]; hl = 4; }
    else if (len == 127) { if (w->in_n < 10) return 0; len = 0; for (int i = 0; i < 8; i++) len = len << 8 | p[2 + i]; hl = 10; }
    if (masked) hl += 4;
    if (len > max) return NET_ETOOBIG;
    if (w->in_n < hl + len) { if (grow(&w->in, &w->in_cap, hl + (size_t)len + 1)) return NET_ENOMEM; return 0; }
    p = w->in;
    if (masked) for (uint64_t i = 0; i < len; i++) p[hl + i] ^= p[hl - 4 + (i & 3)];
    *fin = p[0] & 0x80; *op = p[0] & 0x0f; *payload = p + hl; *plen = (size_t)len; *total = hl + (size_t)len;
    return 1;
}

int ws_recv(ws *w, uint8_t **msg, int *op, int *code, int timeout_ms, size_t max) {
    if (w->closed) return NET_CLOSED;
    for (;;) {
        int fin, fop; uint8_t *pl; size_t pn, total;
        int r = take_frame(w, &fin, &fop, &pl, &pn, &total, max);
        if (r < 0) { snprintf(w->why, sizeof w->why, "frame: %s", net_strerror(r)); return r; }
        if (r == 1) {
            int done = 0;
            if (fop == 9) { int e = ws_send(w, 10, pl, pn); if (e) return e; }                      // ping -> pong
            else if (fop == 10) { }                                                                    // pong
            else if (fop == 8) {
                if (code) *code = pn >= 2 ? pl[0] << 8 | pl[1] : 1005;
                if (grow(&w->msg, &w->msg_cap, pn + 1)) return NET_ENOMEM;
                w->msg_n = pn >= 2 ? pn - 2 : 0; memcpy(w->msg, pl + (pn >= 2 ? 2 : 0), w->msg_n); w->msg[w->msg_n] = 0;
                w->closed = 1; *msg = w->msg; *op = WS_CLOSE; return (int)w->msg_n;
            } else if (fop == 0 || fop == WS_TEXT || fop == WS_BINARY) {
                if (fop) { w->msg_n = 0; w->msg_op = fop; }
                if (w->msg_n + pn > max) return NET_ETOOBIG;
                if (grow(&w->msg, &w->msg_cap, w->msg_n + pn + 1)) return NET_ENOMEM;
                memcpy(w->msg + w->msg_n, pl, pn); w->msg_n += pn; done = fin != 0;
            } else { snprintf(w->why, sizeof w->why, "unknown frame type %d", fop); return NET_EPROTO; }
            memmove(w->in, w->in + total, w->in_n - total); w->in_n -= total;
            if (done) { w->msg[w->msg_n] = 0; *msg = w->msg; *op = w->msg_op; size_t n = w->msg_n; w->msg_n = 0; return (int)n; }
            continue;
        }
        if (grow(&w->in, &w->in_cap, w->in_n + 16384)) return NET_ENOMEM;
        int k = net_read(w->c, w->in + w->in_n, w->in_cap - w->in_n, timeout_ms);
        if (k <= 0) return k ? k : NET_EIO;
        w->in_n += (size_t)k;
    }
}

void ws_close(ws *w, int code) {
    if (!w) return;
    if (code && !w->closed) { uint8_t b[2] = {(uint8_t)(code >> 8), (uint8_t)code}; ws_send(w, 8, b, 2); }
    net_close(w->c); free(w->in); free(w->msg); free(w);
}
