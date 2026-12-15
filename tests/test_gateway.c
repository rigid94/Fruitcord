// test_gateway.c - discord/gateway.c against the fake gateway: identify, heartbeat, dispatches, and every way the
// connection ends (hung up, asked to reconnect, session invalid, no heartbeat answers, token refused).
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>
#include "dc.h"
#include "fake_gateway.h"
#include "t.h"

#define GOOD "good-token.for-the-tests"
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static int n_live, n_down, n_refused, n_ready, n_events, last_state = -1; static char last_type[48], last_d[256], last_why[200]; static size_t ready_len;

static void on_state(void *ctx, int st, const char *why) {
    (void)ctx; pthread_mutex_lock(&mu); last_state = st;
    if (st == DC_GW_LIVE) n_live++; else if (st == DC_GW_DOWN) { n_down++; snprintf(last_why, sizeof last_why, "%s", why); }
    else if (st == DC_GW_REFUSED) { n_refused++; snprintf(last_why, sizeof last_why, "%s", why); }
    pthread_mutex_unlock(&mu);
}
static void on_ready(void *ctx, const char *d, size_t n) { (void)ctx; (void)d; pthread_mutex_lock(&mu); n_ready++; ready_len = n; pthread_mutex_unlock(&mu); }
static void on_event(void *ctx, const char *type, const char *d, size_t n) {
    (void)ctx; pthread_mutex_lock(&mu); n_events++; snprintf(last_type, sizeof last_type, "%s", type); snprintf(last_d, sizeof last_d, "%.*s", (int)n, d); pthread_mutex_unlock(&mu);
}
static int get(int *v) { pthread_mutex_lock(&mu); int x = *v; pthread_mutex_unlock(&mu); return x; }
#define WAIT(cond) do { int ok_ = 0; for (int i_ = 0; i_ < 1500 && !ok_; i_++) { if (cond) ok_ = 1; else usleep(4000); } \
    t_n++; if (!ok_) { t_fail++; printf("FAIL %s:%d  never happened: %s (last: %s)\n", __FILE__, __LINE__, #cond, last_why); } } while (0)

int main(void) {
    CHECK(dc_token_ok("abc.DEF-123_x")); CHECK(!dc_token_ok("")); CHECK(!dc_token_ok("a b")); CHECK(!dc_token_ok("a\"b")); CHECK(!dc_token_ok("a\r\nX: y"));
    int port = fg_start(GOOD, 150); CHECK(port > 0);
    dc_gw_endpoint("127.0.0.1", port, 0); dc_gw_test_backoff(30);
    dc_gw_cb cb = {on_state, on_ready, on_event}; fg_stats st;

    // a new session: hello, identify, READY
    dc_gw *g = dc_gw_start(GOOD, &cb, NULL); CHECK(g != NULL);
    WAIT(get(&n_ready) == 1 && get(&n_live) == 1);
    fg_get(&st); CHECK_INT(st.identifies, 1); CHECK_INT(st.resumes, 0);
    CHECK(strstr(st.identify, "\"token\":\"" GOOD "\"")); CHECK(strstr(st.identify, "\"browser\":\"Fruitcord\""));
    CHECK(strstr(st.identify, "\"intents\":46721"));   // a bot's identify: servers, their voice states, messages and reactions, direct messages, message content
    CHECK(!strstr(st.identify, "Discord Client") && !strstr(st.identify, "Chrome") && !strstr(st.identify, "Mozilla"));
    CHECK(strstr(st.identify, "\"presence\":{\"since\":null,\"activities\":[],\"status\":\"online\",\"afk\":false}"));   // (nothing set: no activity)

    // dispatches reach the app as they are; heartbeats carry the last seq and keep coming
    fg_dispatch("MESSAGE_CREATE", "{\"id\":\"5\",\"content\":\"a \\\"quoted\\\" {brace}\",\"nested\":{\"a\":[1,2]}}");
    WAIT(get(&n_events) == 1);
    CHECK_STR(last_type, "MESSAGE_CREATE"); CHECK_STR(last_d, "{\"id\":\"5\",\"content\":\"a \\\"quoted\\\" {brace}\",\"nested\":{\"a\":[1,2]}}");
    fg_get(&st); int beats = st.heartbeats;
    WAIT((fg_get(&st), st.heartbeats >= beats + 3)); CHECK_INT(st.last_beat_seq, 2); CHECK_INT(st.connects, 1);
    fg_raw("{\"t\":null,\"s\":null,\"op\":1,\"d\":null}");        // Discord asks for one now
    beats = st.heartbeats; usleep(60000); fg_get(&st); CHECK(st.heartbeats > beats);

    // the line goes dead: reconnect and resume where it was, no new identify
    fg_kill();
    WAIT(get(&n_live) == 2);
    fg_get(&st); CHECK_INT(st.resumes, 1); CHECK_INT(st.identifies, 1); CHECK_STR(st.resume_session, "sess-1"); CHECK_INT(st.resume_seq, 2); CHECK_INT(get(&n_ready), 1);
    fg_dispatch("MESSAGE_DELETE", "{\"id\":\"5\"}"); WAIT(get(&n_events) == 2); CHECK_STR(last_type, "MESSAGE_DELETE");

    // Discord asks for a reconnect (op 7): resume
    fg_raw("{\"t\":null,\"s\":null,\"op\":7,\"d\":null}");
    WAIT(get(&n_live) == 3); fg_get(&st); CHECK_INT(st.resumes, 2); CHECK_INT(st.identifies, 1);

    // no answers to heartbeats: the connection is taken for dead and replaced
    fg_set(0, 1); int c0 = st.connects;
    WAIT((fg_get(&st), st.connects > c0)); fg_set(1, 1);
    WAIT(get(&last_state) == DC_GW_LIVE && (fg_get(&st), st.resumes >= 3)); CHECK_INT(st.identifies, 1);

    // the session can't be resumed (op 9 false): a new one, with a new READY
    fg_set(1, 0); fg_ready("{\"session_id\":\"sess-2\",\"resume_gateway_url\":\"wss://evil.example.com\",\"pad\":\"x\"}"); fg_kill();
    WAIT(get(&n_ready) == 2); fg_get(&st); CHECK_INT(st.identifies, 2); fg_set(1, 1);
    // a close that ends the session (4009 timed out): identify again, don't resume
    int r0 = st.resumes; fg_close(4009);
    WAIT(get(&n_ready) == 3); fg_get(&st); CHECK_INT(st.resumes, r0); CHECK_INT(st.identifies, 3);

    // a READY of several megabytes arrives whole
    { size_t big = 3u << 20; char *d = malloc(big + 200); int o = sprintf(d, "{\"session_id\":\"sess-3\",\"pad\":\""); memset(d + o, 'x', big); strcpy(d + o + big, "\"}");
      fg_ready(d); fg_close(4009); WAIT(get(&n_ready) == 4); CHECK(ready_len == strlen(d)); free(d); }

    // stopping is quick and final
    int c1; fg_get(&st); c1 = st.connects;
    dc_gw_stop(g); usleep(200000); fg_get(&st); CHECK_INT(st.connects, c1); CHECK(!fg_connected());

    // a token Discord refuses (close 4004): said once, no retries
    g = dc_gw_start("wrong-token", &cb, NULL); CHECK(g != NULL);
    WAIT(get(&n_refused) == 1); CHECK(strstr(last_why, "refused the token"));
    fg_get(&st); c1 = st.connects; usleep(300000); fg_get(&st); CHECK_INT(st.connects, c1);
    dc_gw_stop(g);
    CHECK(dc_gw_start("bad token\r\n", &cb, NULL) == NULL);

    // Discord won't give what the identify asks for (close 4014: Message Content Intent is off): said, no retries
    g = dc_gw_start(GOOD, &cb, NULL); CHECK(g != NULL);
    WAIT(get(&last_state) == DC_GW_LIVE); int rf = get(&n_refused); fg_close(4014);
    WAIT(get(&n_refused) == rf + 1); CHECK(strstr(last_why, "Message Content Intent"));
    fg_get(&st); c1 = st.connects; usleep(300000); fg_get(&st); CHECK_INT(st.connects, c1);
    dc_gw_stop(g);

    // nobody there: keeps trying, comes up when the server is back (here: a port that never answers, then stop)
    dc_gw_endpoint("127.0.0.1", 1, 0); int d0 = get(&n_down);
    g = dc_gw_start(GOOD, &cb, NULL); WAIT(get(&n_down) >= d0 + 3); dc_gw_stop(g);
    T_END();
}
