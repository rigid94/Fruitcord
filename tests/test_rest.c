// test_rest.c - discord/rest.c against the fake server: what goes out (path, token, the honest User-Agent), how
// errors are told apart, how rate limits are waited out.
#include <stdlib.h>
#include <time.h>
#include "dc.h"
#include "fake_discord.h"
#include "t.h"

#define TOKEN "test-token.not-a-real-one"
static int g_mode, g_hits;
enum { M_OK, M_401, M_403, M_404, M_500, M_429_ONCE, M_429_ALWAYS, M_429_LONG, M_429_HEADER, M_CAPTCHA, M_CHUNKED, M_CLOSE, M_HTML };

static void handler(const fd_req *q, fd_reply *r) {
    g_hits++;
    switch (g_mode) {
    case M_401: r->status = 401; r->body = "{\"message\":\"401: Unauthorized\",\"code\":0}"; break;
    case M_403: r->status = 403; r->body = "{\"message\":\"Missing Access\",\"code\":50001}"; break;
    case M_404: r->status = 404; r->body = "{\"message\":\"Unknown Channel\",\"code\":10003}"; break;
    case M_500: r->status = 500; r->body = "oops"; break;
    case M_HTML: r->status = 502; r->body = "<html><body>Bad gateway {\"message\":</body></html>"; break;
    case M_429_ONCE: if (g_hits == 1) { r->status = 429; r->body = "{\"message\":\"You are being rate limited.\",\"retry_after\":0.3,\"global\":false}"; } else r->body = "{\"ok\":true}"; break;
    case M_429_ALWAYS: r->status = 429; r->body = "{\"message\":\"You are being rate limited.\",\"retry_after\":0.05}"; break;
    case M_429_LONG: r->status = 429; r->body = "{\"message\":\"You are being rate limited.\",\"retry_after\":600.0}"; break;
    case M_429_HEADER: if (g_hits == 1) { r->status = 429; r->body = "slow down"; r->headers = "Retry-After: 0.2\r\n"; } else r->body = "{\"ok\":true}"; break;
    case M_CAPTCHA: r->status = 400; r->body = "{\"captcha_key\":[\"captcha-required\"],\"captcha_sitekey\":\"x\",\"captcha_service\":\"hcaptcha\"}"; break;
    case M_CHUNKED: r->chunked = 1; r->body = "{\"id\":\"7\",\"username\":\"chunky\"}"; break;
    case M_CLOSE: r->close = 1; r->body = "{\"n\":1}"; break;
    default: r->body = !strcmp(q->method, "POST") ? "{\"id\":\"9\"}" : "{\"id\":\"7\",\"username\":\"tester\"}";
    }
}
static double now_s(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9; }
static void mode(int m) { g_mode = m; g_hits = 0; fd_reset(); }

int main(void) {
    int port = fd_start(handler); CHECK(port > 0);
    dc_rest_endpoint("127.0.0.1", port, 0);
    dc_rest *r = dc_rest_new(TOKEN); CHECK(r != NULL);
    char *body; size_t n; fd_req q; char sent[512];

    mode(M_OK);
    CHECK_INT(dc_rest_get(r, "/users/@me", &body, &n), DC_OK);
    CHECK(body && n == strlen(body) && strstr(body, "tester")); free(body);
    fd_get(-1, &q, sent, sizeof sent);
    CHECK_STR(q.method, "GET"); CHECK_STR(q.path, "/api/v10/users/@me"); CHECK_STR(q.auth, "Bot " TOKEN);
    CHECK(!strncmp(q.agent, "DiscordBot (", 12) && strstr(q.agent, "Fruitcord"));   // says what it is, the way Discord asks of bots:
    CHECK(!strstr(q.agent, "Mozilla") && !strstr(q.agent, "Discord/"));               // not a browser, not Discord's app

    CHECK_INT(dc_rest_post(r, "/channels/12/messages", "{\"content\":\"hi\"}", &body, &n), DC_OK);
    CHECK(body && strstr(body, "\"9\"")); free(body);
    fd_get(-1, &q, sent, sizeof sent);
    CHECK_STR(q.method, "POST"); CHECK_STR(q.path, "/api/v10/channels/12/messages"); CHECK_STR(sent, "{\"content\":\"hi\"}");
    CHECK_STR(q.ctype, "application/json"); CHECK_STR(q.auth, "Bot " TOKEN);
    CHECK_INT(dc_rest_get(r, "/users/@me", NULL, NULL), DC_OK);       // (an answer nobody wants)

    mode(M_401); CHECK_INT(dc_rest_get(r, "/users/@me", &body, &n), DC_EAUTH); CHECK(!body); CHECK(strstr(dc_rest_why(r), "401: Unauthorized"));
    CHECK(!strstr(dc_rest_why(r), TOKEN));
    mode(M_403); CHECK_INT(dc_rest_get(r, "/channels/1/messages", &body, &n), DC_EFORBIDDEN); CHECK(strstr(dc_rest_why(r), "Missing Access"));
    mode(M_404); CHECK_INT(dc_rest_get(r, "/channels/1", &body, &n), DC_ENOTFOUND);
    mode(M_500); CHECK_INT(dc_rest_get(r, "/users/@me", &body, &n), DC_EHTTP); CHECK_INT(g_hits, 1);
    mode(M_HTML); CHECK_INT(dc_rest_get(r, "/users/@me", &body, &n), DC_EHTTP); CHECK(strstr(dc_rest_why(r), "HTTP 502"));

    // rate limits: wait as long as Discord says, then ask again; give up after a few; don't sit through a long one
    mode(M_429_ONCE); double t0 = now_s();
    CHECK_INT(dc_rest_get(r, "/users/@me", &body, &n), DC_OK); CHECK(body && strstr(body, "ok")); free(body);
    CHECK_INT(g_hits, 2); CHECK(now_s() - t0 >= 0.3);
    mode(M_429_HEADER); t0 = now_s();
    CHECK_INT(dc_rest_get(r, "/users/@me", &body, &n), DC_OK); free(body); CHECK_INT(g_hits, 2); CHECK(now_s() - t0 >= 0.2);
    mode(M_429_ALWAYS); CHECK_INT(dc_rest_post(r, "/channels/12/messages", "{}", &body, &n), DC_ERATE); CHECK_INT(g_hits, 4);
    mode(M_429_LONG); t0 = now_s();
    CHECK_INT(dc_rest_get(r, "/users/@me", &body, &n), DC_ERATE); CHECK_INT(g_hits, 1); CHECK(now_s() - t0 < 2);

    // a captcha is reported as one: the app stops and says so (it has no way around it, and wants none)
    mode(M_CAPTCHA); CHECK_INT(dc_rest_post(r, "/channels/12/messages", "{}", &body, &n), DC_ECAPTCHA); CHECK_INT(g_hits, 1);
    CHECK(strstr(dc_strerror(DC_ECAPTCHA), "captcha"));

    mode(M_CHUNKED); CHECK_INT(dc_rest_get(r, "/users/@me", &body, &n), DC_OK); CHECK_STR(body ? body : "", "{\"id\":\"7\",\"username\":\"chunky\"}"); CHECK_INT(n, 30); free(body);
    // the server hangs up after an answer: the next request gets a new connection
    mode(M_CLOSE); CHECK_INT(dc_rest_get(r, "/a", &body, &n), DC_OK); free(body);
    CHECK_INT(dc_rest_get(r, "/b", &body, &n), DC_OK); free(body); CHECK_INT(g_hits, 2);
    mode(M_OK); CHECK_INT(dc_rest_get(r, "/users/@me", &body, &n), DC_OK); free(body);
    dc_rest_free(r);

    // nothing listening
    dc_rest_endpoint("127.0.0.1", 1, 0); r = dc_rest_new(TOKEN);
    CHECK_INT(dc_rest_get(r, "/users/@me", &body, &n), DC_ENET); CHECK(!body); CHECK(dc_rest_why(r)[0]); CHECK(!strstr(dc_rest_why(r), TOKEN));
    dc_rest_free(r);
    T_END();
}
