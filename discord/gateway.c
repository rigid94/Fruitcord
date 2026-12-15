// gateway.c - Discord's live connection (dc.h), as a bot: identify with the intents the app needs, heartbeat,
// dispatches; resume after a lost connection. The identify names Fruitcord.
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "dc.h"
#include "json.h"
#include "net.h"

#define GW_PATH "/?v=10&encoding=json"
#define GW_AGENT "User-Agent: " DC_AGENT "\r\n"
#define GW_MAX (48u << 20)        // the largest message taken (a big server's GUILD_CREATE runs to megabytes)

static char g_host[128] = "gateway.discord.gg"; static int g_port = 443, g_tls = 1, g_custom, g_backoff = 1000;
void dc_gw_endpoint(const char *host, int port, int tls) { snprintf(g_host, sizeof g_host, "%s", host); g_port = port; g_tls = tls; g_custom = 1; }
void dc_gw_test_backoff(int ms) { g_backoff = ms; }


struct dc_gw {
    pthread_t th; dc_gw_cb cb; void *ctx; char token[300];
    atomic_int stop, drop;                    // set from other threads
    char session[200], resume_host[160];      // the session to resume ("" for none) and where
    int64_t seq; int have_seq;
    atomic_int vs_due, vs_mute; _Atomic uint64_t vs_guild, vs_channel;   // a voice state to send (dc_gw_voice)
    pthread_mutex_t pl; char playing[128]; atomic_int pr_due;   // what the bot shows as playing (dc_gw_presence)
};

static double mono(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9; }
static void nap(dc_gw *g, int ms) {   // (in steps: a stop doesn't wait it out)
    for (int left = ms; left > 0 && !g->stop; left -= 50) { struct timespec ts = {0, (left < 50 ? left : 50) * 1000000L}; nanosleep(&ts, NULL); }
}
static unsigned rnd(unsigned below) { unsigned r = 0; net_random(&r, sizeof r); return below ? r % below : 0; }
static void state(dc_gw *g, int st, const char *why) { if (g->cb.state) g->cb.state(g->ctx, st, why ? why : ""); }

// {"t": type or null, "s": number or null, "op": n, "d": anything}: d as the span of the message it takes
static int envelope(const char *m, size_t n, int *op, int64_t *s, int *has_s, char *t, size_t tn, const char **d, size_t *dn) {
    js j; js_init(&j, m, n); char k[16];
    *op = -1; *has_s = 0; t[0] = 0; *d = "null"; *dn = 4;
    if (!js_obj(&j)) return -1;
    while (js_key(&j, k, sizeof k)) {
        if (!strcmp(k, "op")) *op = (int)js_int(&j);
        else if (!strcmp(k, "s")) { if (js_type(&j) == '0') { *s = js_int(&j); *has_s = 1; } else js_skip(&j); }
        else if (!strcmp(k, "t")) js_str(&j, t, tn);
        else if (!strcmp(k, "d")) { js_type(&j); const char *a = j.p; js_skip(&j); if (!j.err) { *d = a; *dn = (size_t)(j.p - a); } }
        else js_skip(&j);
    }
    return j.err || *op < 0 ? -1 : 0;
}
static int send_json(ws *w, const char *s) { return ws_send(w, WS_TEXT, s, strlen(s)); }
static int beat(dc_gw *g, ws *w) {
    char b[64];
    if (g->have_seq) snprintf(b, sizeof b, "{\"op\":1,\"d\":%lld}", (long long)g->seq); else snprintf(b, sizeof b, "{\"op\":1,\"d\":null}");
    return send_json(w, b);
}
// {"since":null,"activities":[...],"status":"online","afk":false}
static void presence(dc_gw *g, char *out, size_t n) {
    char name[128]; pthread_mutex_lock(&g->pl); snprintf(name, sizeof name, "%s", g->playing); pthread_mutex_unlock(&g->pl);
    if (name[0]) snprintf(out, n, "{\"since\":null,\"activities\":[{\"name\":\"%s\",\"type\":0}],\"status\":\"online\",\"afk\":false}", name);
    else snprintf(out, n, "{\"since\":null,\"activities\":[],\"status\":\"online\",\"afk\":false}");
}
static void forget(dc_gw *g) { g->session[0] = 0; g->resume_host[0] = 0; g->have_seq = 0; g->seq = 0; }

// READY: the session's id and the host Discord wants a resume to go to (taken only when it is one of Discord's)
static void ready_session(dc_gw *g, const char *d, size_t n) {
    js j; js_init(&j, d, n); char k[40], url[200] = "";
    g->session[0] = 0; g->resume_host[0] = 0;
    if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
        if (!strcmp(k, "session_id")) js_str(&j, g->session, sizeof g->session);
        else if (!strcmp(k, "resume_gateway_url")) js_str(&j, url, sizeof url); else js_skip(&j);
    }
    if (!dc_token_ok(g->session)) g->session[0] = 0;          // (it goes back out inside JSON)
    if (!strncmp(url, "wss://", 6)) {
        char *h = url + 6; h[strcspn(h, "/:?")] = 0; size_t l = strlen(h);
        int ok = l > 11 && !strcmp(h + l - 11, ".discord.gg");
        for (char *c = h; *c && ok; c++) if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '.' || *c == '-')) ok = 0;
        if (ok) snprintf(g->resume_host, sizeof g->resume_host, "%s", h);
    }
}

// One connection, from the hello to its end. Returns the close code to send (0: none, the connection is gone),
// -1: Discord refuses the bot (*why says so). *live: a READY or RESUMED came.
static int session(dc_gw *g, ws *w, int *live, char *why, size_t wn) {
    uint8_t *m; int wop = 0, code = 0, op, has_s; int64_t s = 0; char t[48]; const char *d; size_t dn;
    int n = ws_recv(w, &m, &wop, &code, 15000, GW_MAX);
    if (n < 0 || wop != WS_TEXT || envelope((char *)m, (size_t)n, &op, &s, &has_s, t, sizeof t, &d, &dn) || op != 10) {
        snprintf(why, wn, "no hello: %s", n < 0 ? ws_why(w) : "something else came"); return n < 0 ? 0 : 4000;
    }
    double interval = 41.25;
    { js j; js_init(&j, d, dn); char k[32]; if (js_obj(&j)) while (js_key(&j, k, sizeof k)) { if (!strcmp(k, "heartbeat_interval")) interval = js_num(&j) / 1000.0; else js_skip(&j); } }
    if (interval < 0.05) interval = 0.05;

    char out[1200], pres[300];
    if (g->session[0] && g->have_seq)
        snprintf(out, sizeof out, "{\"op\":6,\"d\":{\"token\":\"%s\",\"session_id\":\"%s\",\"seq\":%lld}}", g->token, g->session, (long long)g->seq);
    else {
        forget(g);
        g->pr_due = 0; presence(g, pres, sizeof pres);
        snprintf(out, sizeof out, "{\"op\":2,\"d\":{\"token\":\"%s\",\"intents\":%d,\"properties\":{\"os\":\"PlayStation 5\",\"browser\":\"Fruitcord\",\"device\":\"Fruitcord\"},"
                 "\"compress\":false,\"presence\":%s}}", g->token, DC_INTENTS, pres);
    }
    if (send_json(w, out)) { snprintf(why, wn, "%s", ws_why(w)); return 0; }

    double next = mono() + interval * (0.1 + (double)rnd(800) / 1000.0); int acked = 1;
    for (;;) {
        if (g->stop) return 1000;
        if (g->drop) { g->drop = 0; snprintf(why, wn, "connection dropped on request"); return 0; }
        double now = mono();
        if (now >= next) {
            if (!acked) { snprintf(why, wn, "no answer to the heartbeat"); return 4000; }     // (not 1000: the session stays resumable)
            if (beat(g, w)) { snprintf(why, wn, "%s", ws_why(w)); return 0; }
            acked = 0; next = now + interval;
        }
        if (*live && g->vs_due) {
            g->vs_due = 0; unsigned long long ch = g->vs_channel; char chs[32] = "null"; if (ch) snprintf(chs, sizeof chs, "\"%llu\"", ch);
            snprintf(out, sizeof out, "{\"op\":4,\"d\":{\"guild_id\":\"%llu\",\"channel_id\":%s,\"self_mute\":%s,\"self_deaf\":false}}", (unsigned long long)g->vs_guild, chs, g->vs_mute ? "true" : "false");
            if (send_json(w, out)) { snprintf(why, wn, "%s", ws_why(w)); return 0; }
        }
        if (*live && g->pr_due) {
            g->pr_due = 0; presence(g, pres, sizeof pres); snprintf(out, sizeof out, "{\"op\":3,\"d\":%s}", pres);
            if (send_json(w, out)) { snprintf(why, wn, "%s", ws_why(w)); return 0; }
        }
        int wait = (int)((next - now) * 1000) + 1; if (wait > 100) wait = 100;
        n = ws_recv(w, &m, &wop, &code, wait, GW_MAX);
        if (n == NET_TIMEOUT) continue;
        if (n < 0) { snprintf(why, wn, "%s", ws_why(w)); return 0; }
        if (wop == WS_CLOSE) {
            snprintf(why, wn, "Discord closed the connection (%d%s%.80s)", code, n ? ": " : "", (char *)m);
            if (code == 4004) { snprintf(why, wn, "Discord refused the token"); return -1; }
            if (code == 4014) { snprintf(why, wn, "Turn on Message Content Intent for the bot (Developer Portal, Bot)"); return -1; }
            if (code >= 4010 && code <= 4013) return -1;
            if (code == 1000 || code == 1001 || code == 4007 || code == 4009) forget(g);
            return 0;
        }
        if (wop != WS_TEXT || envelope((char *)m, (size_t)n, &op, &s, &has_s, t, sizeof t, &d, &dn)) continue;
        if (op == 0) {
            if (has_s) { g->seq = s; g->have_seq = 1; }
            if (!strcmp(t, "READY")) { ready_session(g, d, dn); *live = 1; state(g, DC_GW_LIVE, "new session"); if (g->cb.ready) g->cb.ready(g->ctx, d, dn); }
            else if (!strcmp(t, "RESUMED")) { *live = 1; state(g, DC_GW_LIVE, "resumed"); }
            else if (g->cb.event) g->cb.event(g->ctx, t, d, dn);
        }
        else if (op == 1) { if (beat(g, w)) { snprintf(why, wn, "%s", ws_why(w)); return 0; } }
        else if (op == 7) { snprintf(why, wn, "Discord asked for a reconnect"); return 4000; }
        else if (op == 9) {
            int resumable = dn == 4 && !memcmp(d, "true", 4);
            snprintf(why, wn, "session invalid (%s)", resumable ? "resumable" : "start again");
            if (!resumable) forget(g);
            nap(g, 1000 + (int)rnd(g_custom ? 1 : 4000));      // (Discord asks for 1-5 s before the next identify)
            return 4000;
        }
        else if (op == 11) acked = 1;
    }
}

static void *run(void *arg) {
    dc_gw *g = arg; int fails = 0;
    while (!g->stop) {
        char why[200] = ""; int e = 0, live = 0;
        state(g, DC_GW_CONNECTING, "");
        const char *host = !g_custom && g->session[0] && g->resume_host[0] ? g->resume_host : g_host;
        ws *w = ws_open(host, g_port, g_tls, GW_PATH, GW_AGENT, 10000, &e, why, sizeof why);
        int code = 0;
        if (w) { code = session(g, w, &live, why, sizeof why); ws_close(w, code > 0 ? code : 0); }
        if (g->stop) break;
        if (code < 0) { state(g, DC_GW_REFUSED, why); return NULL; }
        state(g, DC_GW_DOWN, why);
        fails = live ? 0 : fails + 1;
        int wait = g_backoff << (fails > 6 ? 6 : fails); if (wait > 60000) wait = 60000;
        nap(g, wait + (int)rnd((unsigned)wait / 4 + 1));
    }
    return NULL;
}

dc_gw *dc_gw_start(const char *token, const dc_gw_cb *cb, void *ctx) {
    if (!dc_token_ok(token) || strlen(token) >= sizeof ((dc_gw *)0)->token) return NULL;
    dc_gw *g = calloc(1, sizeof *g); if (!g) return NULL;
    snprintf(g->token, sizeof g->token, "%s", token); g->cb = *cb; g->ctx = ctx; pthread_mutex_init(&g->pl, NULL);
    pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 1024 * 1024);
    int e = pthread_create(&g->th, &at, run, g); pthread_attr_destroy(&at);
    if (e) { free(g); return NULL; }
    return g;
}
void dc_gw_stop(dc_gw *g) { if (!g) return; g->stop = 1; pthread_join(g->th, NULL); memset(g->token, 0, sizeof g->token); free(g); }
void dc_gw_drop(dc_gw *g) { if (g) g->drop = 1; }
void dc_gw_voice(dc_gw *g, snow guild, snow channel, int mute) { if (!g) return; g->vs_guild = guild; g->vs_channel = channel; g->vs_mute = mute; g->vs_due = 1; }
void dc_gw_presence(dc_gw *g, const char *playing) {   // (it goes out inside JSON: quotes, backslashes and control characters are left out)
    if (!g) return;
    char t[128]; size_t o = 0;
    for (const char *s = playing; *s && o < sizeof t - 1; s++) if ((unsigned char)*s >= 0x20 && *s != '"' && *s != '\\') t[o++] = *s;
    t[o] = 0;
    pthread_mutex_lock(&g->pl); int same = !strcmp(t, g->playing); snprintf(g->playing, sizeof g->playing, "%s", t); pthread_mutex_unlock(&g->pl);
    if (!same) g->pr_due = 1;
}
