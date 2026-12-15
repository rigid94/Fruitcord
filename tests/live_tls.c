// live_tls.c - checks against the real servers that need no account (make live):
//   1. HTTPS to discord.com with the certificate verified against the built-in roots: GET /api/v10/gateway
//   2. the same host with the clock set ten years ahead: refused as a date problem (NET_ECLOCK)
//   3. a host whose certificate is for another name / self-signed (badssl.com): refused (NET_ECERT)
//   4. WebSocket to the gateway: its first message is op 10 (hello) with a heartbeat interval
//   5. the other hosts the app talks to: a verified handshake each
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "net.h"

static int g_fail;
static void check(int ok, const char *what, const char *detail) {
    printf("%s  %s%s%s\n", ok ? "ok  " : "FAIL", what, detail && detail[0] ? ": " : "", detail ? detail : "");
    if (!ok) g_fail = 1;
}

int main(void) {
    char why[200], d[300];
    { // 1
        http_client *h = http_new("discord.com", 443, 1); http_resp r;
        int e = http_request(h, "GET", "/api/v10/gateway", "User-Agent: Fruitcord-test\r\n", NULL, 0, &r, 1 << 20);
        if (e) check(0, "GET https://discord.com/api/v10/gateway", http_why(h));
        else {
            snprintf(d, sizeof d, "HTTP %d, %zu bytes: %.80s", r.status, r.len, r.body);
            check(r.status == 200 && strstr(r.body, "wss://"), "GET https://discord.com/api/v10/gateway", d);
            // the kept-alive connection again
            http_resp r2; e = http_request(h, "GET", "/api/v10/gateway", "User-Agent: Fruitcord-test\r\n", NULL, 0, &r2, 1 << 20);
            check(e == 0 && r2.status == 200, "second request on the same connection", e ? http_why(h) : "");
            if (!e) http_resp_free(&r2);
            http_resp_free(&r);
        }
        http_free(h);
    }
    { // 2
        int e = 0; net_test_time((int64_t)time(NULL) + 10LL * 365 * 86400);
        nconn *c = net_open("discord.com", 443, 1, 10000, &e, why, sizeof why);
        check(!c && e == NET_ECLOCK, "clock ten years ahead is refused as a date problem", why);
        if (c) net_close(c);
        net_test_time(0);
    }
    { // 3
        const char *bad[] = {"wrong.host.badssl.com", "self-signed.badssl.com", "untrusted-root.badssl.com"};
        for (int i = 0; i < 3; i++) {
            int e = 0; nconn *c = net_open(bad[i], 443, 1, 10000, &e, why, sizeof why);
            snprintf(d, sizeof d, "%s -> %s", bad[i], c ? "ACCEPTED" : why);
            check(!c && e == NET_ECERT, "bad certificate is refused", d);
            if (c) net_close(c);
        }
    }
    { // 4
        int e = 0; ws *w = ws_open("gateway.discord.gg", 443, 1, "/?v=10&encoding=json", "User-Agent: Fruitcord-test\r\n", 10000, &e, why, sizeof why);
        if (!w) check(0, "WebSocket to gateway.discord.gg", why);
        else {
            uint8_t *m; int op = 0, code = 0, n = ws_recv(w, &m, &op, &code, 10000, 1 << 20);
            snprintf(d, sizeof d, "%d bytes: %.100s", n, n > 0 ? (char *)m : net_strerror(n));
            check(n > 0 && op == WS_TEXT && strstr((char *)m, "\"op\":10") && strstr((char *)m, "heartbeat_interval"), "gateway hello", d);
            n = ws_recv(w, &m, &op, &code, 300, 1 << 20);
            check(n == NET_TIMEOUT, "a read with nothing pending times out and keeps the connection", net_strerror(n < 0 ? n : 0));
            e = ws_send(w, WS_TEXT, "{\"op\":1,\"d\":null}", 17);
            n = e ? e : ws_recv(w, &m, &op, &code, 10000, 1 << 20);
            snprintf(d, sizeof d, "%.60s", n > 0 ? (char *)m : net_strerror(n));
            check(n > 0 && strstr((char *)m, "\"op\":11"), "heartbeat is acknowledged", d);
            ws_close(w, 1000);
        }
    }
    { // 5
        const char *hosts[] = {"cdn.discordapp.com", "media.discordapp.net", "remote-auth-gateway.discord.gg"};
        for (int i = 0; i < 3; i++) {
            int e = 0; nconn *c = net_open(hosts[i], 443, 1, 10000, &e, why, sizeof why);
            snprintf(d, sizeof d, "%s%s%s", hosts[i], c ? "" : " -> ", c ? "" : why);
            check(c != NULL, "verified handshake", d);
            if (c) net_close(c);
        }
    }
    printf(g_fail ? "FAILED\n" : "all live checks passed\n");
    return g_fail;
}
