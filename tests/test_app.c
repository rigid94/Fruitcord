// test_app.c - the whole app (app.c) on a stand-in phone (phone_stub.c) against the fake server, which plays Discord
// as a bot sees it: sign in, browse servers, channels and messages, page through history, open a message, reply,
// write, conversations with the bot, toasts, sign out. Made-up data only.
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include "phone.h"
#include "app_gen.h"
#include "dc.h"
#include "json.h"
#include "net.h"
#include "fake_discord.h"
#include <sys/stat.h>
#include <sys/time.h>
#include "fake_gateway.h"
#include "fake_voice.h"
#include "voice.h"
#include "phone_stub.h"
#include "pic_fixture.h"
#include "t.h"

enum { PG_SERVERS, PG_DMS, PG_SETTINGS, PG_CHANNELS, PG_MESSAGES, PG_VOICE, PG_SOUNDS, PG_QUICK, PG_REACT, PG_MEMBERS, PG_PERSON, PG_MESSAGE, PG_PICTURE, PG_ABOUT };
extern char g_old_dir[300]; extern double g_old_gone_at; void old_move_in(void), old_remove(void);
#define GOOD "good-token.for-the-tests"
#define WRONG "wrong-token.for-the-tests"
#define OWNER "123456789012345678"       // the user id of the bot's owner, as typed into the sign-in page
#define DOT " \xc2\xb7 "

static int g_me_fails, g_posts, g_third;
static int64_t g_t0_ms; static char g_sent[600], g_sent_ref[32], g_sent_raw[1024], g_before[32];
static snow msg_id(int i) { return ((uint64_t)(g_t0_ms - (int64_t)i * 60000 - 5000 - DC_EPOCH_MS) << 22) | (uint64_t)i; }

static const char CHANNELS[] = "["
    "{\"id\":\"10\",\"type\":4,\"name\":\"Info\",\"position\":0},"
    "{\"id\":\"11\",\"type\":0,\"name\":\"rules\",\"position\":0,\"parent_id\":\"10\",\"permission_overwrites\":[{\"id\":\"100\",\"type\":0,\"allow\":\"0\",\"deny\":\"2048\"}]},"
    "{\"id\":\"12\",\"type\":0,\"name\":\"general\",\"position\":1},"
    "{\"id\":\"13\",\"type\":0,\"name\":\"secret\",\"position\":1,\"parent_id\":\"10\",\"permission_overwrites\":[{\"id\":\"100\",\"type\":0,\"allow\":\"0\",\"deny\":\"1024\"}]},"
    "{\"id\":\"14\",\"type\":0,\"name\":\"mods\",\"position\":2,\"parent_id\":\"10\",\"permission_overwrites\":[{\"id\":\"100\",\"type\":0,\"allow\":\"0\",\"deny\":\"1024\"},{\"id\":\"200\",\"type\":0,\"allow\":\"1024\",\"deny\":\"0\"}]},"
    "{\"id\":\"16\",\"type\":2,\"name\":\"Voice\",\"position\":0}]";
#define GUILD_A "{\"id\":\"100\",\"name\":\"Vice City\",\"owner\":false,\"permissions\":\"275414813696\"}"   // (view, send, attach files, manage webhooks, send in threads)
#define GUILD_B "{\"id\":\"101\",\"name\":\"~r~Leonida~s~ Crew\",\"owner\":true,\"permissions\":\"0\"}"
#define GUILD_C "{\"id\":\"102\",\"name\":\"Port Gellhorn\",\"owner\":false,\"permissions\":\"3072\"}"

static char *messages(int from, int count) {   // message i is i minutes old; number 28 is a long one
    static char buf[1 << 17]; char *p = buf; p += sprintf(p, "[");
    for (int i = from; i < from + count; i++) {
        p += sprintf(p, "%s{\"id\":\"%llu\",\"type\":0,\"author\":{\"id\":\"9\",\"username\":\"lucia\",\"global_name\":\"Lucia\"},\"content\":\"", i > from ? "," : "", (unsigned long long)msg_id(i));
        if (i == 28) for (int k = 0; k < 150; k++) p += sprintf(p, "lorem ipsum ");
        p += sprintf(p, "message %d\"}", i);
    }
    sprintf(p, "]"); return buf;
}
static int g_photo_posts, g_photo_refused; static char g_photo_got[200];
extern const char *g_photo_root, *g_photo_game_root;
extern int g_voice_retry_ms;
static void photo_file_n(const char *root, const char *rel, const void *content, size_t n, long age) {   // a picture in a made-up media library
    char p[400], *sl; snprintf(p, sizeof p, "%s/%s", root, rel);
    for (sl = p + strlen(root) + 1; (sl = strchr(sl, '/')); sl++) { *sl = 0; mkdir(p, 0700); *sl = '/'; }
    FILE *f = fopen(p, "wb"); if (f) { fwrite(content, 1, n, f); fclose(f); }
    struct timeval tv[2] = {{time(NULL) - age, 0}, {time(NULL) - age, 0}}; utimes(p, tv);
}
static void photo_file(const char *root, const char *rel, const char *content, long age) { photo_file_n(root, rel, content, strlen(content), age); }
// A photo as the game's camera app writes it: a header, "JPEG", the buffer's size, the picture's length, the picture, padding, more blocks
static void game_photo(const char *root, const char *rel, const char *jpeg, size_t total, long age) {
    uint8_t *b = calloc(1, total); uint32_t cap = (uint32_t)total - 396 - 200, len = (uint32_t)strlen(jpeg);
    memcpy(b, "ASAV\1\0\0\0", 8); memcpy(b + 384, "JPEG", 4); memcpy(b + 388, &cap, 4); memcpy(b + 392, &len, 4); memcpy(b + 396, jpeg, len);
    memcpy(b + 396 + cap, "JSON", 4); memcpy(b + total - 4, "JEND", 4);
    photo_file_n(root, rel, b, total, age); free(b);
}
// What 0.6 asks for: threads, the soundboard, reactions, edits, the app's webhook, people, the /toast command
static int g_threads, g_sound_posts, g_sound_refused, g_reacts, g_edits, g_deletes, g_hook_posts, g_hook_edits, g_cmds, g_acks, g_pics, g_dm_posts, g_sent_chan;
static char g_sound_raw[200], g_react_path[300], g_edit_raw[400], g_hook_raw[600], g_hook_path[300], g_cmd_raw[700], g_ack_raw[300], g_ack_path[300], g_pic_path[300], g_pic_auth[64], g_dm_raw[100];
static const char THREADS[] = "{\"threads\":["
    "{\"id\":\"70\",\"type\":11,\"name\":\"patch ~notes\",\"parent_id\":\"12\",\"last_message_id\":\"5\",\"thread_metadata\":{\"archived\":false,\"locked\":false}},"
    "{\"id\":\"71\",\"type\":11,\"name\":\"crew meet\",\"parent_id\":\"17\",\"thread_metadata\":{\"archived\":false,\"locked\":false}},"
    "{\"id\":\"72\",\"type\":11,\"name\":\"archived one\",\"parent_id\":\"12\",\"thread_metadata\":{\"archived\":true,\"locked\":false}},"
    "{\"id\":\"73\",\"type\":11,\"name\":\"under a hidden channel\",\"parent_id\":\"13\",\"thread_metadata\":{\"archived\":false}}],\"members\":[]}";
static void content_of(const char *body, char *out, size_t n) {
    char k[32]; js j; js_init(&j, body, strlen(body)); out[0] = 0;
    if (js_obj(&j)) while (js_key(&j, k, sizeof k)) { if (!strcmp(k, "content")) js_str(&j, out, n); else js_skip(&j); }
}
static int more(const fd_req *q, const char *p, fd_reply *r) {
    static char buf[1200]; char content[300] = "", id[32];
    int post = !strcmp(q->method, "POST"), get = !strcmp(q->method, "GET"), patch = !strcmp(q->method, "PATCH");
    if (get && !strcmp(p, "/guilds/100/channels") && g_threads) {   // (with a forum)
        snprintf(buf, sizeof buf, "%.*s,{\"id\":\"17\",\"type\":15,\"name\":\"help\",\"position\":3}]", (int)strlen(CHANNELS) - 1, CHANNELS); r->body = buf; }
    else if (get && !strcmp(p, "/guilds/100/threads/active")) r->body = g_threads ? THREADS : "{\"threads\":[],\"members\":[]}";
    else if (get && strstr(p, "/threads/active")) r->body = "{\"threads\":[],\"members\":[]}";
    else if (post && !strcmp(p, "/applications/7/commands")) { g_cmds++; snprintf(g_cmd_raw, sizeof g_cmd_raw, "%s", q->body); r->body = "{\"id\":\"1\",\"name\":\"toast\"}"; }
    else if (get && !strcmp(p, "/guilds/100/soundboard-sounds")) r->body = "{\"items\":[{\"name\":\"air~horn\",\"sound_id\":\"900\",\"guild_id\":\"100\",\"available\":true},"
                                                                             "{\"name\":\"gone\",\"sound_id\":\"901\",\"guild_id\":\"100\",\"available\":false}]}";
    else if (get && !strcmp(p, "/soundboard-default-sounds")) r->body = "[{\"name\":\"quack\",\"sound_id\":\"1\",\"available\":true}]";
    else if (post && !strcmp(p, "/channels/16/send-soundboard-sound")) {
        if (g_sound_refused) { r->status = 403; r->body = "{\"message\":\"Missing Permissions\",\"code\":50013}"; }
        else { g_sound_posts++; snprintf(g_sound_raw, sizeof g_sound_raw, "%s", q->body); r->status = 204; r->body = ""; }
    }
    else if (!strcmp(q->method, "PUT") && !strncmp(p, "/channels/12/messages/", 22) && strstr(p, "/reactions/")) { g_reacts++; snprintf(g_react_path, sizeof g_react_path, "%s", p); r->status = 204; r->body = ""; }
    else if (patch && !strncmp(p, "/channels/12/messages/", 22)) {
        g_edits++; snprintf(g_edit_raw, sizeof g_edit_raw, "%s", q->body); content_of(q->body, content, sizeof content);
        snprintf(buf, sizeof buf, "{\"id\":\"%s\",\"type\":0,\"content\":\"%s\",\"author\":{\"id\":\"7\",\"username\":\"Test Bot\",\"bot\":true}}", p + 22, content); r->body = buf;
    }
    else if (!strcmp(q->method, "DELETE") && !strncmp(p, "/channels/12/messages/", 22)) { g_deletes++; r->status = 204; r->body = ""; }
    else if (get && !strcmp(p, "/channels/12/webhooks")) r->body = "[{\"id\":\"799\",\"type\":1,\"token\":\"somebody-elses\",\"application_id\":null,\"user\":{\"id\":\"9\",\"username\":\"lucia\"}}]";
    else if (post && !strcmp(p, "/channels/12/webhooks")) r->body = "{\"id\":\"800\",\"type\":1,\"token\":\"hook-token-AbC_1\",\"application_id\":\"7\",\"user\":{\"id\":\"7\",\"username\":\"Test Bot\"}}";
    else if (post && !strncmp(p, "/webhooks/800/hook-token-AbC_1?wait=true", 40)) {
        g_hook_posts++; snprintf(g_hook_path, sizeof g_hook_path, "%s", p); snprintf(g_hook_raw, sizeof g_hook_raw, "%s", q->body); content_of(q->body, content, sizeof content);
        snprintf(buf, sizeof buf, "{\"id\":\"%llu\",\"type\":0,\"content\":\"%s\",\"webhook_id\":\"800\",\"author\":{\"id\":\"800\",\"username\":\"Sam\",\"bot\":true}}",
                 (unsigned long long)(msg_id(0) + 3000 + (unsigned)g_hook_posts), content); r->body = buf;
    }
    else if (patch && !strncmp(p, "/webhooks/800/hook-token-AbC_1/messages/", 40)) {
        g_hook_edits++; content_of(q->body, content, sizeof content); snprintf(id, sizeof id, "%.*s", (int)strcspn(p + 40, "?"), p + 40);
        snprintf(buf, sizeof buf, "{\"id\":\"%s\",\"type\":0,\"content\":\"%s\",\"webhook_id\":\"800\",\"author\":{\"id\":\"800\",\"username\":\"Sam\",\"bot\":true}}", id, content); r->body = buf;
    }
    else if (get && !strncmp(p, "/guilds/100/members/search?", 27)) r->body = "[{\"user\":{\"id\":\"8\",\"username\":\"jason\",\"global_name\":\"Jason\"},\"nick\":null},{\"user\":{\"id\":\"77\",\"username\":\"helper\",\"bot\":true}}]";
    else if (post && !strcmp(p, "/users/@me/channels")) {
        g_dm_posts++; snprintf(g_dm_raw, sizeof g_dm_raw, "%s", q->body);
        r->body = "{\"id\":\"50\",\"type\":1,\"last_message_id\":\"500\",\"recipients\":[{\"id\":\"8\",\"username\":\"jason\",\"global_name\":\"Jason\"}]}";
    }
    else if (get && !strcmp(p, "/users/" OWNER)) r->body = "{\"id\":\"" OWNER "\",\"username\":\"sam\",\"global_name\":\"Sam\",\"avatar\":\"abc123\"}";
    else if (post && !strncmp(p, "/interactions/", 14)) { g_acks++; snprintf(g_ack_path, sizeof g_ack_path, "%s", p); snprintf(g_ack_raw, sizeof g_ack_raw, "%s", q->body); r->status = 204; r->body = ""; }
    else if (get && !strncmp(p, "/channels/70/messages", 21)) r->body = messages(0, 1);
    else return 0;
    return 1;
}
// Discord as a bot sees it: "Authorization: Bot <token>"; no list of conversations, no read marks
static void handler(const fd_req *q, fd_reply *r) {
    static char buf[512];
    const char *p = q->path;
    if (!strncmp(p, "/attachments/", 13)) {   // the media server: a picture, whoever asks
        g_pics++; snprintf(g_pic_path, sizeof g_pic_path, "%s", p); snprintf(g_pic_auth, sizeof g_pic_auth, "%s", q->auth); r->body = (const char *)PIC_JPG; r->body_len = sizeof PIC_JPG; return; }
    if (strncmp(p, "/api/v10/", 9)) { r->status = 404; return; }
    p += 8;
    if (strcmp(q->auth, "Bot " GOOD)) { r->status = 401; r->body = "{\"message\":\"401: Unauthorized\",\"code\":0}"; return; }
    if (more(q, p, r)) return;
    if (!strcmp(p, "/users/@me")) { if (g_me_fails) r->status = 500; else r->body = "{\"id\":\"7\",\"username\":\"Test Bot\",\"global_name\":null,\"bot\":true}"; }
    else if (!strcmp(p, "/users/@me/guilds")) r->body = g_third ? "[" GUILD_A "," GUILD_B "," GUILD_C "]" : "[" GUILD_A "," GUILD_B "]";
    else if (!strcmp(p, "/guilds/100/members/7")) r->body = "{\"user\":{\"id\":\"7\",\"username\":\"Test Bot\",\"bot\":true},\"nick\":null,\"roles\":[\"200\"]}";
    else if (!strcmp(p, "/guilds/100/channels")) r->body = CHANNELS;
    else if (!strcmp(p, "/guilds/101/channels")) r->body = "[]";
    else if (!strcmp(p, "/channels/50")) r->body = "{\"id\":\"50\",\"type\":1,\"last_message_id\":\"500\",\"recipients\":[{\"id\":\"8\",\"username\":\"jason\",\"global_name\":\"Jason\"}]}";
    else if (!strcmp(p, "/channels/52")) r->body = "{\"id\":\"52\",\"type\":1,\"last_message_id\":\"100\",\"recipients\":[{\"id\":\"9\",\"username\":\"lucia\"}]}";
    else if (!strcmp(q->method, "POST") && !strcmp(p, "/channels/12/messages") && !strncmp(q->ctype, "multipart/form-data; boundary=", 30)) {
        // a file: one part named files[0], the picture's bytes between the boundaries
        char open[120], close[120]; snprintf(open, sizeof open, "--%s\r\n", q->ctype + 30); snprintf(close, sizeof close, "\r\n--%s--\r\n", q->ctype + 30);
        const char *data = strstr(q->body, "\r\n\r\n"), *end = strstr(q->body, close);
        int ok = !strncmp(q->body, open, strlen(open)) && data && end && strstr(q->body, "name=\"files[0]\"; filename=\"photo.jpg\"") && strstr(q->body, "Content-Type: image/jpeg\r\n");
        if (!ok || g_photo_refused) { r->status = g_photo_refused ? 403 : 400; r->body = "{\"message\":\"Missing Permissions\",\"code\":50013}"; return; }
        snprintf(g_photo_got, sizeof g_photo_got, "%.*s", (int)(end - data - 4), data + 4); g_photo_posts++;
        snprintf(buf, sizeof buf, "{\"id\":\"%llu\",\"type\":0,\"content\":\"\",\"attachments\":[{\"id\":\"1\",\"filename\":\"photo.jpg\",\"size\":20}],\"author\":{\"id\":\"7\",\"username\":\"Test Bot\",\"bot\":true}}",
                 (unsigned long long)(msg_id(0) + 2000 + (unsigned)g_photo_posts));
        r->body = buf;
    }
    else if (!strcmp(q->method, "POST") && (!strcmp(p, "/channels/12/messages") || !strcmp(p, "/channels/70/messages") || !strcmp(p, "/channels/50/messages"))) {
        g_sent_chan = atoi(p + 10);
        char k[32]; js j; js_init(&j, q->body, strlen(q->body)); g_sent[0] = g_sent_ref[0] = 0; snprintf(g_sent_raw, sizeof g_sent_raw, "%s", q->body);
        if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
            if (!strcmp(k, "content")) js_str(&j, g_sent, sizeof g_sent);
            else if (!strcmp(k, "message_reference")) { if (js_obj(&j)) while (js_key(&j, k, sizeof k)) { if (!strcmp(k, "message_id")) js_str(&j, g_sent_ref, sizeof g_sent_ref); else js_skip(&j); } }
            else js_skip(&j);
        }
        if (j.err) { r->status = 400; r->body = "{\"message\":\"Invalid Form Body\",\"code\":50035}"; return; }
        g_posts++;
        snprintf(buf, sizeof buf, "{\"id\":\"%llu\",\"type\":0,\"content\":\"delivered %d\",\"author\":{\"id\":\"7\",\"username\":\"Test Bot\",\"bot\":true}}",
                 (unsigned long long)(msg_id(0) + 1000 + (unsigned)g_posts), g_posts);
        r->body = buf;
    }
    else if (!strncmp(p, "/channels/12/messages?limit=50", 30)) {
        const char *b = strstr(p, "&before=");
        if (b) { snprintf(g_before, sizeof g_before, "%s", b + 8); r->body = messages(50, 10); } else r->body = messages(0, 50);
    }
    else if (!strncmp(p, "/channels/11/messages", 21)) r->body = messages(0, 1);
    else if (!strncmp(p, "/channels/50/messages", 21)) r->body = messages(0, 2);
    else { r->status = 404; r->body = "{\"message\":\"404: Not Found\",\"code\":0}"; }   // (also: conversation 60, which Discord won't tell about)
}

// A message event as the gateway sends it (guild 0: a direct message; mention: a user id the message mentions, or 0)
static void live(const char *type, snow id, int chan, int guild, snow author, const char *name, const char *content, snow mention) {
    char d[900], g[48] = "", m[120] = ""; if (guild) snprintf(g, sizeof g, "\"guild_id\":\"%d\",", guild);
    if (mention) snprintf(m, sizeof m, "{\"id\":\"%llu\",\"username\":\"%s\"}", (unsigned long long)mention, mention == 7 ? "Test Bot" : "owner");
    snprintf(d, sizeof d, "{\"id\":\"%llu\",\"type\":0,\"channel_id\":\"%d\",%s\"author\":{\"id\":\"%llu\",\"username\":\"u%llu\",\"global_name\":\"%s\"},\"content\":\"%s\",\"mentions\":[%s]}",
             (unsigned long long)id, chan, g, (unsigned long long)author, (unsigned long long)author, name, content, m);
    fg_dispatch(type, d);
}
// A bot's READY: the servers as stubs; each comes whole in a GUILD_CREATE right after
static const char READY[] = "{\"v\":10,\"session_id\":\"sess-1\",\"resume_gateway_url\":\"wss://gateway-test.discord.gg\",\"user\":{\"id\":\"7\",\"username\":\"Test Bot\",\"bot\":true},"
    "\"guilds\":[{\"id\":\"100\",\"unavailable\":true},{\"id\":\"101\",\"unavailable\":true}],\"application\":{\"id\":\"7\",\"flags\":0}}";
static void guilds_come(void) {
    fg_dispatch("GUILD_CREATE", "{\"id\":\"100\",\"name\":\"Vice City\",\"member_count\":3,\"channels\":[{\"id\":\"11\",\"type\":0,\"name\":\"rules\"},{\"id\":\"12\",\"type\":0,\"name\":\"general\"},"
                                "{\"id\":\"14\",\"type\":0,\"name\":\"mods\"}],\"members\":[{\"user\":{\"id\":\"7\"},\"roles\":[\"200\"]}]}");
    fg_dispatch("GUILD_CREATE", "{\"id\":\"101\",\"name\":\"Leonida Crew\",\"channels\":[]}");
}

// Somebody's place in a voice channel (chan 0: out of it), a reaction somebody gave or took back
static void vstate(int chan, int user, const char *name, int mute) {
    char d[500], c[24] = "null"; if (chan) snprintf(c, sizeof c, "\"%d\"", chan);
    snprintf(d, sizeof d, "{\"guild_id\":\"100\",\"channel_id\":%s,\"user_id\":\"%d\",\"session_id\":\"s-%d\",\"self_mute\":%s,\"mute\":false,"
             "\"member\":{\"user\":{\"id\":\"%d\",\"username\":\"u%d\",\"global_name\":\"%s\"},\"nick\":null}}", c, user, user, mute ? "true" : "false", user, user, name);
    fg_dispatch("VOICE_STATE_UPDATE", d);
}
static void reaction(snow msg, int user, const char *emoji, int add) {
    char d[300]; snprintf(d, sizeof d, "{\"user_id\":\"%d\",\"channel_id\":\"12\",\"message_id\":\"%llu\",\"guild_id\":\"100\",\"emoji\":{\"id\":null,\"name\":\"%s\"}}", user, (unsigned long long)msg, emoji);
    fg_dispatch(add ? "MESSAGE_REACTION_ADD" : "MESSAGE_REACTION_REMOVE", d);
}
static double g_now = 100;
static void tick(void) { stub_pump(); app_tick(g_now); g_now += 0.1; }
static void show(void) {
    printf("       page %d, head \"%s\", status \"%s\", %d rows\n", stub_page(), stub_text(0), stub_text(1), stub_rows());
    for (int i = 0; i < stub_rows() && i < 4; i++) printf("         %d: \"%s\" / \"%s\"\n", i, stub_row(i), stub_sub(i));
}
#define WAIT(cond) do { int ok_ = 0; for (int i_ = 0; i_ < 1200 && !ok_; i_++) { tick(); if (cond) ok_ = 1; else usleep(5000); } \
    t_n++; if (!ok_) { t_fail++; printf("FAIL %s:%d  never happened: %s\n", __FILE__, __LINE__, #cond); show(); } } while (0)
static void press(int row) { app_event(EV_DC_ROW0 + row); }                                   // Cross on a row
static void setting(const char *name) { tick(); int r = stub_find_row(name); CHECK(r >= 0); press(r); }   // Cross on a row of Settings
static void turn(int left) { app_event(left ? (PHONE_EV_LEFT | EV_DC_PAGE) : EV_DC_PAGE); }    // Left / Right on a row
static void write_token(const char *text) {
    char p[300]; snprintf(p, sizeof p, "%s/token.txt", phone_dir()); FILE *f = fopen(p, "w"); fputs(text, f); fclose(f);
}
static int file_there(const char *name) { char p[300]; snprintf(p, sizeof p, "%s/%s", phone_dir(), name); return access(p, F_OK) == 0; }
static int file_has(const char *name, const char *text) {
    char p[300], b[4096] = ""; snprintf(p, sizeof p, "%s/%s", phone_dir(), name);
    FILE *f = fopen(p, "r"); if (!f) return 0;
    size_t n = fread(b, 1, sizeof b - 1, f); b[n] = 0; fclose(f); return strstr(b, text) != NULL;
}
static int token_file(void) { return file_there("token.txt"); }
// The sign-in page, as a browser on the network would use it. Returns the HTTP status (0: no answer); page: what came back
static int web(int port, const char *method, const char *path, const char *form, char *page, size_t n) {
    http_client *h = http_new("127.0.0.1", port, 0); http_resp r; int status = 0; page[0] = 0;
    if (!http_request(h, method, path, form ? "Content-Type: application/x-www-form-urlencoded\r\n" : NULL, form, form ? strlen(form) : 0, &r, 1 << 20)) {
        status = r.status; snprintf(page, n, "%s", r.body ? r.body : ""); http_resp_free(&r);
    }
    http_free(h); return status;
}
static int asked_get(const char *path_part) {
    int n = 0; fd_req q;
    for (int i = 0; i < fd_count(); i++) { fd_get(i, &q, NULL, 0); if (!strcmp(q.method, "GET") && strstr(q.path, path_part)) n++; }
    return n;
}
static int asked(const char *path_part) {
    int n = 0; fd_req q;
    for (int i = 0; i < fd_count(); i++) { fd_get(i, &q, NULL, 0); if (strstr(q.path, path_part)) n++; }
    return n;
}

int main(void) {
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); g_t0_ms = (int64_t)ts.tv_sec * 1000;
    stub_init();
    int port = fd_start(handler); CHECK(port > 0);
    dc_rest_endpoint("127.0.0.1", port, 0); dc_pic_endpoint("127.0.0.1", port, 0);
    int gport = fg_start(GOOD, 200); CHECK(gport > 0); fg_ready(READY);
    dc_gw_endpoint("127.0.0.1", gport, 0); dc_gw_test_backoff(30);
    char title[128]; fg_stats gs; int reqs_before_bad; snow owner = strtoull(OWNER, NULL, 10);

    // ---- another app's folder under the old package name is left alone; Fruitcord's own (up to 1.0) moves in and goes
    { char p[420]; snprintf(g_old_dir, sizeof g_old_dir, "%s-old", phone_dir()); mkdir(g_old_dir, 0700);
      #define OLD(name, text) do { snprintf(p, sizeof p, "%s/%s", g_old_dir, name); FILE *f_ = fopen(p, "w"); fputs(text, f_); fclose(f_); } while (0)
      #define OLD_HAS(name) (snprintf(p, sizeof p, "%s/%s", g_old_dir, name), access(p, F_OK) == 0)
      OLD("app.json", "{\n \"name\": \"Something else\"\n}"); OLD("token.txt", "theirs");
      old_move_in(); CHECK(OLD_HAS("token.txt")); CHECK(!OLD_HAS("stop")); CHECK(!token_file()); CHECK(g_old_gone_at == 0);
      OLD("app.json", "{\n \"name\": \"Fruitcord\",\n \"slug\": \"discord\"\n}"); OLD("token.txt", "old-token"); OLD("quick.txt", "Old line\n"); OLD("you.txt", "1"); OLD("app.elf", "x"); OLD("discord.log", "x");
      { snprintf(p, sizeof p, "%s/you.txt", phone_dir()); FILE *f_ = fopen(p, "w"); fputs("2", f_); fclose(f_); }
      old_move_in(); CHECK(OLD_HAS("stop")); CHECK(!OLD_HAS("token.txt")); CHECK(file_has("token.txt", "old-token")); CHECK(file_has("quick.txt", "Old line")); CHECK(file_has("you.txt", "2"));
      CHECK(OLD_HAS("app.elf")); CHECK(g_old_gone_at > 0); CHECK(!strstr(stub_log(), "old-token"));
      old_remove(); CHECK(access(g_old_dir, F_OK) != 0); CHECK(strstr(stub_log(), "(discord): removed"));
      old_move_in(); CHECK(g_old_gone_at == 0);                                    // (the next start: nothing to do)
      static const char *G[] = {"token.txt", "quick.txt", "you.txt"}; for (int i = 0; i < 3; i++) { snprintf(p, sizeof p, "%s/%s", phone_dir(), G[i]); unlink(p); } }

    // ---- no token yet: says where to go, asks Discord nothing
    app_init(); app_event(PHONE_EV_SHOWN);
    WAIT(strstr(stub_text(1), "Open Settings to sign in"));
    CHECK_STR(stub_text(0), "Not signed in"); CHECK_INT(stub_rows(), 1); CHECK_STR(stub_row(0), "Nothing here"); CHECK_INT(stub_int(2), 1); CHECK_INT(fd_count(), 0);
    // the "sample" trigger: made-up rows to look at, and away again
    stub_touch("sample"); tick(); CHECK_INT(stub_rows(), 21); CHECK_STR(stub_row(0), "Sample row 1"); CHECK_STR(stub_row(20), "Sample row 21"); CHECK(stub_hot(1)); CHECK(!stub_hot(0));
    for (int k = 2; k < 10; k++) CHECK(strlen(stub_text(k)) < 500);
    stub_touch("sample"); tick(); CHECK_INT(stub_rows(), 1); CHECK_STR(stub_row(0), "Nothing here"); CHECK_INT(fd_count(), 0);
    stub_go(PG_SETTINGS); tick(); CHECK_STR(stub_row(0), "Not signed in"); CHECK_INT(stub_int(2), 1);

    // ---- a token Discord refuses (an account's token is one: every request says "Bot")
    write_token(WRONG "\n"); setting("Check again");
    WAIT(!strcmp(stub_row(0), "Token refused")); CHECK(strstr(stub_text(1), "refused the token")); CHECK(strstr(stub_text(1), "bot's token"));
    stub_go(PG_SERVERS); tick(); CHECK(strstr(stub_text(1), "refused the token")); CHECK_INT(stub_rows(), 1);
    stub_go(PG_SETTINGS);
    CHECK_INT(asked("/guilds"), 0); fg_get(&gs); CHECK_INT(gs.connects, 0);
    // ---- something that can't be a token (it would end up in a header): never sent anywhere
    reqs_before_bad = fd_count(); write_token("abc def\n"); setting("Check again");
    for (int i = 0; i < 30; i++) { tick(); usleep(3000); }
    CHECK_STR(stub_row(0), "Token refused"); CHECK_INT(fd_count(), reqs_before_bad); stub_go(PG_SERVERS);

    // ---- the right one (as an editor may leave it: quotes, Windows line end)
    write_token("\"" GOOD "\"\r\n"); stub_touch("retry");
    WAIT(stub_rows() == 2 && !strcmp(stub_text(1), "2 servers"));
    CHECK_STR(stub_text(0), "Test Bot"); CHECK_STR(stub_row(0), "Vice City"); CHECK_STR(stub_row(1), "rLeonidas Crew");
    CHECK_STR(stub_sub(0), ""); CHECK(!stub_hot(0)); CHECK_INT(stub_int(0), 0);
    // nobody has written to the bot: Discord has no list of a bot's conversations to ask for
    stub_go(PG_DMS); WAIT(!strcmp(stub_text(1), "Nobody has written to the bot yet")); CHECK_INT(stub_rows(), 1); CHECK_STR(stub_row(0), "Nothing here");
    stub_go(PG_SETTINGS); WAIT(!strcmp(stub_text(1), "Live updates on")); CHECK_STR(stub_row(0), "Test Bot");
    fg_get(&gs); CHECK_INT(gs.identifies, 1); CHECK(strstr(gs.identify, "\"browser\":\"Fruitcord\"")); CHECK(strstr(gs.identify, "\"intents\":46721"));
    guilds_come();

    // ---- a server's channels
    stub_go(PG_SERVERS); tick(); press(0);
    WAIT(stub_page() == PG_CHANNELS && stub_rows() == 5);
    CHECK_STR(stub_text(0), "Vice City"); CHECK_STR(stub_text(1), "4 channels"); CHECK_STR(stub_row(4), "Message someone");
    CHECK_STR(stub_row(1), "# general"); CHECK_STR(stub_sub(1), ""); CHECK_STR(stub_row(2), "# rules"); CHECK_STR(stub_sub(2), "Info"); CHECK_STR(stub_row(3), "# mods");
    CHECK_STR(stub_row(0), "Voice"); CHECK_STR(stub_sub(0), "Voice" DOT "press to join");   // (the voice channels come first)
    CHECK_INT(asked("/guilds/100/members/7"), 1);   // (the bot's roles: #mods shows through one of them)

    // ---- a channel: Write a message (a button of its own), the newest 21; Left / Right on a row: the windows around
    press(1);
    WAIT(stub_page() == PG_MESSAGES && stub_rows() == 21);
    CHECK_STR(stub_text(0), "# general"); CHECK_STR(stub_text(1), "Right: older"); CHECK_INT(stub_int(0), 1);
    CHECK_STR(stub_row(0), "Lucia" DOT "now"); CHECK_STR(stub_sub(0), "message 0");
    CHECK_STR(stub_row(2), "Lucia" DOT "2m"); CHECK_STR(stub_sub(20), "message 20");
    // the next window is in hand: no request. A long message is cut to a line
    int reqs = fd_count(); turn(0); tick();
    CHECK_INT(stub_rows(), 21); CHECK_STR(stub_sub(0), "message 21"); CHECK_STR(stub_sub(20), "message 41"); CHECK_STR(stub_text(1), "Left: newer" DOT "Right: older");
    CHECK(!strncmp(stub_sub(7), "lorem ipsum", 11)); CHECK_INT((int)strlen(stub_sub(7)), 44); CHECK(strstr(stub_sub(7), "..."));
    for (int k = 2; k < 10; k++) CHECK(strlen(stub_text(k)) < 500);
    // the last window in hand is a full one
    turn(0); tick(); CHECK_STR(stub_sub(0), "message 29"); CHECK_STR(stub_sub(20), "message 49"); CHECK_INT(fd_count(), reqs);
    // past what is held: ask for the ones before the oldest
    turn(0);
    WAIT(!strcmp(stub_sub(20), "message 59"));
    char want[32]; snprintf(want, sizeof want, "%llu", (unsigned long long)msg_id(49)); CHECK_STR(g_before, want);
    CHECK_STR(stub_sub(0), "message 39"); CHECK_STR(stub_text(1), "Left: newer");
    reqs = fd_count(); turn(0); for (int i = 0; i < 10; i++) { tick(); usleep(2000); }
    CHECK_STR(stub_sub(0), "message 39"); CHECK_INT(fd_count(), reqs);                                         // the end: nothing more to ask for
    turn(1); tick(); CHECK_STR(stub_sub(0), "message 18"); turn(1); tick(); CHECK_STR(stub_sub(0), "message 0");   // Left: back a window, to the newest
    turn(1); tick(); CHECK_STR(stub_sub(0), "message 0"); CHECK_STR(stub_text(1), "Right: older");

    // ---- one message in full, over several labels
    turn(0); tick(); press(7);
    WAIT(stub_page() == PG_MESSAGE);
    CHECK_STR(stub_text(2), "Lucia" DOT "28m"); CHECK_INT(stub_int(0), 1);
    CHECK(!strncmp(stub_text(4), "lorem ipsum", 11)); CHECK(strlen(stub_text(4)) > 400 && strlen(stub_text(4)) < 512);
    CHECK(strlen(stub_text(5)) > 400); CHECK(strlen(stub_text(6)) > 400);
    { const char *last = stub_text(7); size_t l = strlen(last); CHECK(l > 10 && !strcmp(last + l - 10, "message 28")); }
    CHECK_STR(stub_text(8), " ");

    // ---- reply to it: the keyboard, then the message goes out (the bot says it) and shows at the top
    app_event(EV_DC_REPLY);
    CHECK(stub_keyboard(title, sizeof title)); CHECK_STR(title, "Reply to Lucia");
    stub_type("it's \"me\" \\ ok\nline two");
    WAIT(g_posts == 1 && stub_page() == PG_MESSAGES && !strcmp(stub_sub(0), "delivered 1"));
    CHECK_STR(g_sent, "it's \"me\" \\ ok\nline two");
    snprintf(want, sizeof want, "%llu", (unsigned long long)msg_id(28)); CHECK_STR(g_sent_ref, want);
    CHECK(strstr(g_sent_raw, "\"nonce\":\"") && strstr(g_sent_raw, "\"enforce_nonce\":true"));
    CHECK_STR(stub_row(0), "Test Bot" DOT "now"); CHECK_STR(stub_sub(1), "message 0");

    // ---- write a new one; backing out or typing nothing sends nothing
    app_event(EV_DC_WRITE); CHECK(stub_keyboard(title, sizeof title)); CHECK_STR(title, "Message #general");
    stub_cancel(); for (int i = 0; i < 20; i++) { tick(); usleep(2000); } CHECK_INT(g_posts, 1);
    app_event(EV_DC_WRITE); stub_type("   "); for (int i = 0; i < 20; i++) { tick(); usleep(2000); } CHECK_INT(g_posts, 1);
    app_event(EV_DC_WRITE); stub_type("  second");
    WAIT(g_posts == 2 && !strcmp(stub_sub(0), "delivered 2"));
    CHECK_STR(g_sent, "second"); CHECK_STR(g_sent_ref, ""); CHECK(!strstr(g_sent_raw, "message_reference"));
    CHECK_STR(stub_sub(1), "delivered 1"); CHECK_STR(stub_text(1), "Right: older");

    // ---- Send newest screenshot: the newest picture of the console's media library, as a file
    {
        static char lib[300], game[300]; snprintf(lib, sizeof lib, "%s/photos", phone_dir()); mkdir(lib, 0700); g_photo_root = lib;
        snprintf(game, sizeof game, "%s/sandbox", phone_dir()); mkdir(game, 0700); g_photo_game_root = game;
        app_event(EV_DC_SHOT); WAIT(!strcmp(stub_text(1), "No screenshot on the console yet")); CHECK_INT(g_photo_posts, 0);
        app_event(EV_DC_PHOTO); WAIT(!strcmp(stub_text(1), "No photo from the game's camera yet")); CHECK_INT(g_photo_posts, 0);
        photo_file(lib, "NPXS40087/PPSA00001/0a1/20261201_000000_1.jpg", "\xff\xd8 an old picture", 7200);
        photo_file(lib, "NPXS40087/PPSA00002/2f5/20261215_000000_2.jpg", "\xff\xd8 the newest picture \xff\xd9", 30);
        photo_file(lib, "NPXS40087/PPSA00002/2f5/20261215_000000_2.meta", "not a picture, and newer", 1);
        app_event(EV_DC_SHOT);                                             // taken half a minute ago: sent at once
        WAIT(g_photo_posts == 1 && !strcmp(stub_text(1), "Screenshot sent"));
        CHECK_STR(g_photo_got, "\xff\xd8 the newest picture \xff\xd9"); CHECK_STR(stub_sub(0), "[File: photo.jpg]"); CHECK_STR(stub_sub(1), "delivered 2");
        remove(lib), photo_file(lib, "NPXS40087/PPSA00002/2f5/20261215_000000_2.jpg", "\xff\xd8 now an hour old", 3600);
        app_event(EV_DC_SHOT);                                             // an older one: says so, the second press sends it
        WAIT(!strcmp(stub_text(1), "The newest screenshot is 60 min old. Press again to send it")); CHECK_INT(g_photo_posts, 1);
        app_event(EV_DC_SHOT); WAIT(g_photo_posts == 2); CHECK_STR(g_photo_got, "\xff\xd8 now an hour old");
        WAIT(!strcmp(stub_text(1), "Screenshot sent"));
        g_photo_refused = 1; app_event(EV_DC_SHOT); WAIT(!strcmp(stub_text(1), "The newest screenshot is 60 min old. Press again to send it"));
        app_event(EV_DC_SHOT); WAIT(!strcmp(stub_text(1), "The bot may not attach files here")); CHECK_INT(g_photo_posts, 2); g_photo_refused = 0;
        CHECK(!strstr(stub_log(), "20261215_000000") && !strstr(stub_log(), "PPSA00002"));   // (the log: sizes and ages, not names)
        CHECK_STR(stub_sub(0), "[File: photo.jpg]"); CHECK_STR(stub_sub(2), "delivered 2");
        // ---- Send newest camera photo: the game camera's newest (the JPEG out of the game's file; the square cut written
        // with it, a system app's folder and an older photo are passed over), whatever screenshots there are
        game_photo(game, "PPSA00002_000/download0/GA412_111", "\xff\xd8 an older game photo \xff\xd9", 5000, 600);
        game_photo(game, "PPSA00002_000/download0/GA412_222", "\xff\xd8 the game photo \xff\xd9", 5000, 20);
        game_photo(game, "PPSA00002_000/download0/GA812_222", "\xff\xd8 its square cut \xff\xd9", 3000, 20);
        game_photo(game, "NPXS40087_000/download0/GA412_333", "\xff\xd8 not the game's \xff\xd9", 9000, 5);
        photo_file(game, "PPSA00002_000/download0/settings/GA412_444", "\xff\xd8 in a folder below", 1);
        app_event(EV_DC_PHOTO); WAIT(g_photo_posts == 3 && !strcmp(stub_text(1), "Camera photo sent"));
        CHECK_STR(g_photo_got, "\xff\xd8 the game photo \xff\xd9");
        photo_file(lib, "NPXS40087/PPSA00002/001/20261215_000001_3.jpg", "\xff\xd8 a screenshot after it", 5);   // a screenshot taken since: each button keeps to its kind
        app_event(EV_DC_PHOTO); WAIT(g_photo_posts == 4 && !strcmp(stub_text(1), "Camera photo sent")); CHECK_STR(g_photo_got, "\xff\xd8 the game photo \xff\xd9");
        g_photo_got[0] = 0; app_event(EV_DC_SHOT); WAIT(g_photo_posts == 5 && !strcmp(stub_text(1), "Screenshot sent")); CHECK_STR(g_photo_got, "\xff\xd8 a screenshot after it");
        photo_file(game, "PPSA00002_000/download0/GA412_555", "a file of the game that is no photo, long enough to be looked at: "
                   "0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789"
                   "0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789"
                   "0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789"
                   "0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789"
                   "0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789"
                   "0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789"
                   "0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789", 0);
        app_event(EV_DC_PHOTO); WAIT(!strcmp(stub_text(1), "The game's photo could not be read")); CHECK_INT(g_photo_posts, 5);
        CHECK(!strstr(stub_log(), "GA412") && !strstr(stub_log(), "download0"));
    }

    // ---- Circle: back to the channels; a channel the bot can only read
    stub_go(PG_CHANNELS); tick(); CHECK_INT(stub_int(0), 0); CHECK_INT(stub_rows(), 5); CHECK_STR(stub_text(0), "Vice City"); CHECK_STR(stub_sub(1), "");
    press(2);
    WAIT(stub_page() == PG_MESSAGES && !strcmp(stub_sub(0), "message 0"));
    CHECK_STR(stub_text(0), "# rules"); CHECK_INT(stub_rows(), 1); CHECK_STR(stub_text(1), "You can't write here"); CHECK_INT(stub_int(0), 0);
    app_event(EV_DC_WRITE); CHECK(!stub_keyboard(NULL, 0));
    press(0); WAIT(stub_page() == PG_MESSAGE); CHECK_INT(stub_int(0), 0); CHECK_STR(stub_text(4), "message 0");
    app_event(EV_DC_REPLY); CHECK(!stub_keyboard(NULL, 0)); CHECK_INT(g_posts, 2);

    // ---- a voice channel: Cross joins it and opens its page (the microphone, the soundboard, who is there)
    {
        fv_stats fs; int vport = fv_start(0); CHECK(vport > 0); vc_endpoint_test(0, vport); g_voice_retry_ms = 20;
        int t0 = stub_toasts(), v0;
        stub_go(PG_CHANNELS); tick();
        CHECK_STR(stub_row(0), "Voice"); CHECK_STR(stub_sub(0), "Voice" DOT "press to join"); CHECK(!stub_hot(0));
        vstate(16, 500, "Jason", 0);                                               // someone is in it already: the list says so
        WAIT(!strcmp(stub_sub(0), "Voice" DOT "1 here" DOT "press to join"));
        press(0); tick(); CHECK_INT(stub_page(), PG_VOICE); CHECK_STR(stub_text(0), "Voice");
        CHECK_STR(stub_text(1), "Voice: Voice" DOT "connecting\xe2\x80\xa6");
        CHECK_STR(stub_row(0), "Mute the microphone"); CHECK_STR(stub_sub(0), "On"); CHECK_STR(stub_row(1), "Microphone: always open"); CHECK_STR(stub_row(2), "Soundboard");
        CHECK_STR(stub_row(3), "Leave the channel"); CHECK_STR(stub_row(4), "Jason"); CHECK_INT(stub_rows(), 5);
        WAIT((fg_get(&gs), gs.voices == 1)); CHECK(strstr(gs.voice, "\"channel_id\":\"16\"") && strstr(gs.voice, "\"self_mute\":false"));
        WAIT(stub_audio_open());
        fg_dispatch("VOICE_STATE_UPDATE", "{\"guild_id\":\"100\",\"channel_id\":\"15\",\"user_id\":\"999\",\"session_id\":\"someone-else\"}");   // (somebody, in another channel)
        fg_dispatch("VOICE_STATE_UPDATE", "{\"guild_id\":\"100\",\"channel_id\":\"16\",\"user_id\":\"7\",\"session_id\":\"voice-sess-1\"}");
        fg_dispatch("VOICE_SERVER_UPDATE", "{\"token\":\"voice-tok-1\",\"guild_id\":\"100\",\"endpoint\":\"127.0.0.1:443\"}");
        WAIT(strstr(stub_text(1), "2 others"));
        CHECK_STR(stub_text(1), "Voice: Voice" DOT "2 others" DOT "no mic");
        fv_get(&fs); CHECK(strstr(fs.identify, "\"session_id\":\"voice-sess-1\"") && strstr(fs.identify, "\"token\":\"voice-tok-1\"") && strstr(fs.identify, "\"user_id\":\"7\""));
        int before = stub_audio_frames(), talked = 0, jr = stub_find_row("Jason");
        fv_speaker(500, 2222); usleep(60000);
        for (unsigned q = 0; q < 25; q++) { fv_tone(2222, q, 0); usleep(20000); tick(); if (jr >= 0 && !strcmp(stub_sub(jr), "Talking")) talked = 1; }
        CHECK(stub_audio_frames() - before > 15000);                               // the mix goes to the phone's sound stream, 480 frames every 10 ms
        CHECK(talked);                                                             // ...and the page says who it is
        stub_go(PG_SERVERS); tick(); CHECK(strstr(stub_text(1), "Voice: Voice"));  // the status line says it on the list pages
        stub_go(PG_VOICE); tick();
        // somebody joins, then leaves: on the page, and a toast each
        vstate(16, 501, "Lucia", 1);
        WAIT(stub_find_row("Lucia") >= 4); CHECK_STR(stub_sub(stub_find_row("Lucia")), "Muted"); CHECK_INT(stub_rows(), 6);
        WAIT(stub_toasts() == t0 + 1); CHECK_STR(stub_toast_title(-1), "Lucia"); CHECK_STR(stub_toast_body(-1), "joined Voice");
        vstate(0, 501, "Lucia", 0);
        WAIT(stub_find_row("Lucia") < 0); WAIT(stub_toasts() == t0 + 2); CHECK_STR(stub_toast_title(-1), "Lucia"); CHECK_STR(stub_toast_body(-1), "left Voice");
        // a name on the page: how loud they are for us (kept in volume.txt), and a message to them
        { int pr = stub_find_row("Jason"), dp = g_dm_posts, loud, quiet, off; unsigned sq = 25; CHECK(pr >= 4); CHECK_STR(stub_sub(pr), "Press for volume or a message");
          usleep(200000); stub_audio_peak(1); for (int q = 0; q < 15; q++) { fv_tone(2222, sq++, 0); usleep(20000); } usleep(200000); loud = stub_audio_peak(1); CHECK(loud > 3000);
          press(pr); tick(); CHECK_INT(stub_page(), PG_PERSON); CHECK_STR(stub_text(0), "Jason"); CHECK_INT(stub_rows(), 3);
          CHECK_STR(stub_row(0), "Volume: 100%"); CHECK_STR(stub_row(1), "Mute them for you"); CHECK_STR(stub_row(2), "Send a message"); CHECK(!file_has("volume.txt", "500"));
          turn(1); tick(); CHECK_STR(stub_row(0), "Volume: 90%"); CHECK(file_has("volume.txt", "500 90 0\n"));           // Left: quieter
          for (int q = 0; q < 4; q++) turn(1);
          tick(); CHECK_STR(stub_row(0), "Volume: 50%"); CHECK_STR(stub_sub(0), "Left / Right" DOT "press for 100%");
          for (int q = 0; q < 15; q++) { fv_tone(2222, sq++, 0); usleep(20000); } usleep(200000); quiet = stub_audio_peak(1); CHECK(quiet > loud * 3 / 10 && quiet < loud * 7 / 10);
          for (int q = 0; q < 9; q++) turn(1);
          tick(); CHECK_STR(stub_row(0), "Volume: 0%"); for (int q = 0; q < 30; q++) turn(0);                                // (0 and 200 are the ends)
          tick(); CHECK_STR(stub_row(0), "Volume: 200%"); for (int q = 0; q < 8; q++) turn(1);
          tick(); CHECK_STR(stub_row(0), "Volume: 120%");
          press(1); tick(); CHECK_STR(stub_row(1), "Unmute them"); CHECK_STR(stub_sub(1), "Muted: you don't hear them"); CHECK(file_has("volume.txt", "500 120 1\n"));
          usleep(200000); stub_audio_peak(1); for (int q = 0; q < 15; q++) { fv_tone(2222, sq++, 0); usleep(20000); tick(); } usleep(200000); off = stub_audio_peak(1); CHECK_INT(off, 0);
          stub_go(PG_VOICE); tick(); CHECK_STR(stub_sub(pr), "You muted them");
          press(pr); tick(); press(1); tick(); CHECK_STR(stub_row(1), "Mute them for you"); CHECK(file_has("volume.txt", "500 120 0\n"));
          stub_go(PG_VOICE); tick(); CHECK_STR(stub_sub(pr), "Volume 120%");
          press(pr); tick(); press(0); tick(); CHECK_STR(stub_row(0), "Volume: 100%"); CHECK(!file_has("volume.txt", "500"));   // Cross on it: as they come
          press(2); WAIT(stub_page() == PG_MESSAGES && !strcmp(stub_text(0), "Jason")); CHECK_STR(g_dm_raw, "{\"recipient_id\":\"500\"}"); CHECK_INT(g_dm_posts, dp + 1);
          CHECK(stub_audio_open());                                             // (the call goes on meanwhile)
          // in a call, the lists begin with the way back to it: from the conversations, the servers, a server's channels
          stub_go(PG_CHANNELS); tick(); CHECK_INT(stub_page(), PG_DMS); CHECK_STR(stub_row(0), "Voice: Voice"); CHECK_STR(stub_sub(0), "You're in" DOT "press to go back to it");
          press(0); tick(); CHECK_INT(stub_page(), PG_VOICE); CHECK_STR(stub_row(0), "Mute the microphone");
          stub_go(PG_SERVERS); tick(); CHECK_INT(stub_rows(), 3); CHECK_STR(stub_row(0), "Voice: Voice"); CHECK_STR(stub_row(1), "Vice City");
          press(1); WAIT(stub_page() == PG_CHANNELS && stub_rows() == 6); CHECK_STR(stub_row(0), "Voice: Voice"); CHECK_STR(stub_row(5), "Message someone");
          CHECK_STR(stub_sub(1), "Voice" DOT "you're in" DOT "press for mute and more");
          press(0); tick(); CHECK_INT(stub_page(), PG_VOICE); CHECK_STR(stub_row(0), "Mute the microphone"); }
        // mute: nothing is sent, and Discord shows the bot as muted
        press(0); tick(); CHECK_STR(stub_row(0), "Unmute the microphone"); CHECK_STR(stub_sub(0), "Muted: nobody hears you"); CHECK(strstr(stub_text(1), DOT "muted"));
        WAIT((fg_get(&gs), strstr(gs.voice, "\"self_mute\":true") != NULL)); CHECK(strstr(gs.voice, "\"channel_id\":\"16\""));
        press(0); tick(); CHECK_STR(stub_row(0), "Mute the microphone"); WAIT((fg_get(&gs), strstr(gs.voice, "\"self_mute\":false") != NULL));
        // the microphone: always open, or only while there is something to hear (kept in gate.txt)
        press(1); tick(); CHECK_STR(stub_row(1), "Microphone: when you speak"); CHECK(file_has("gate.txt", "1"));
        press(1); tick(); CHECK_STR(stub_row(1), "Microphone: always open"); CHECK(!file_has("gate.txt", "1"));
        // the soundboard: the server's sounds, then Discord's; Cross plays one to the channel
        press(2); WAIT(stub_page() == PG_SOUNDS && stub_rows() == 2 && !strcmp(stub_row(0), "airhorn"));
        CHECK_STR(stub_sub(0), "This server's"); CHECK_STR(stub_row(1), "quack"); CHECK_STR(stub_sub(1), "Discord's");
        press(0); WAIT(g_sound_posts == 1 && !strcmp(stub_text(1), "Played")); CHECK_STR(g_sound_raw, "{\"sound_id\":\"900\"}");
        g_sound_refused = 1; press(1); WAIT(!strcmp(stub_text(1), "The bot may not use the soundboard here")); g_sound_refused = 0; CHECK_INT(g_sound_posts, 1);
        // Leave the channel
        stub_go(PG_VOICE); tick(); CHECK_INT(stub_rows(), 5); press(3); tick(); CHECK_INT(stub_page(), PG_CHANNELS);
        WAIT(!strstr(stub_text(1), "Voice:") && !stub_audio_open());
        CHECK_STR(stub_sub(0), "Voice" DOT "1 here" DOT "press to join");
        WAIT((fg_get(&gs), strstr(gs.voice, "\"channel_id\":null") != NULL));
        // the connection to the voice server is lost: the bot leaves the channel and joins it again by itself
        press(0); tick(); CHECK_INT(stub_page(), PG_VOICE);
        fg_dispatch("VOICE_STATE_UPDATE", "{\"guild_id\":\"100\",\"channel_id\":\"16\",\"user_id\":\"7\",\"session_id\":\"voice-sess-2\"}");
        fg_dispatch("VOICE_SERVER_UPDATE", "{\"token\":\"voice-tok-2\",\"guild_id\":\"100\",\"endpoint\":\"127.0.0.1:443\"}");
        WAIT(strstr(stub_text(1), "2 others"));
        fg_get(&gs); v0 = gs.voices;
        fv_close(4006);
        WAIT(strstr(stub_text(1), "reconnecting"));
        WAIT((fg_get(&gs), gs.voices >= v0 + 1)); fg_dispatch("VOICE_STATE_UPDATE", "{\"guild_id\":\"100\",\"channel_id\":null,\"user_id\":\"7\",\"session_id\":\"voice-sess-2\"}");
        WAIT((fg_get(&gs), gs.voices == v0 + 2)); CHECK(strstr(gs.voice, "\"channel_id\":\"16\""));
        fg_dispatch("VOICE_STATE_UPDATE", "{\"guild_id\":\"100\",\"channel_id\":\"16\",\"user_id\":\"7\",\"session_id\":\"voice-sess-3\"}");
        fg_dispatch("VOICE_SERVER_UPDATE", "{\"token\":\"voice-tok-3\",\"guild_id\":\"100\",\"endpoint\":\"127.0.0.1:443\"}");
        WAIT(strstr(stub_text(1), "2 others")); CHECK_INT(stub_page(), PG_VOICE); CHECK(stub_audio_open());
        fv_get(&fs); CHECK(strstr(fs.identify, "\"session_id\":\"voice-sess-3\"") && strstr(fs.identify, "\"token\":\"voice-tok-3\""));
        CHECK(strstr(stub_log(), "voice: connection lost, joining again (try 1)"));
        // the server throws the bot out of the channel: that is the end of it
        fv_close(4014);
        WAIT(!strcmp(stub_text(1), "Voice ended: disconnected from the channel")); CHECK_STR(stub_row(0), "Not in a voice channel"); CHECK_INT(stub_rows(), 1);
        WAIT(!stub_audio_open());
        for (int i = 0; i < 60; i++) { tick(); usleep(3000); }
        CHECK(!stub_audio_open()); CHECK(!strstr(stub_log(), "(try 2)"));
        stub_go(PG_CHANNELS); tick(); CHECK_INT(stub_rows(), 5); CHECK_STR(stub_sub(0), "Voice" DOT "1 here" DOT "press to join");   // (no call: no row for it)
        vstate(0, 500, "Jason", 0); vstate(0, 999, "", 0); WAIT(!strcmp(stub_sub(0), "Voice" DOT "press to join")); CHECK_INT(stub_toasts(), t0 + 2);
        CHECK(!strstr(stub_log(), "voice-tok") && !strstr(stub_log(), "voice-sess") && !strstr(stub_log(), "Jason"));
        vc_endpoint_test(0, 0);
    }

    // ---- quick replies: lines kept ready, sent without the keyboard; from a message, as a reply to it
    {
        char title[80], d[700]; int posts = g_posts; snow mid;
        stub_go(PG_CHANNELS); tick(); press(1); WAIT(stub_page() == PG_MESSAGES && !strcmp(stub_text(0), "# general") && stub_rows() > 3);
        app_event(EV_DC_QUICK); tick(); CHECK_INT(stub_page(), PG_QUICK); CHECK_INT(stub_rows(), 12); CHECK_STR(stub_row(0), "On my way"); CHECK_STR(stub_text(1), "Press one to send it");
        press(1); WAIT(g_posts == posts + 1 && stub_page() == PG_MESSAGES); CHECK_STR(g_sent, "Be right back"); CHECK_STR(g_sent_ref, "");
        WAIT(strstr(stub_sub(0), "delivered"));
        press(2); WAIT(stub_page() == PG_MESSAGE);
        app_event(EV_DC_MQUICK); tick(); CHECK_INT(stub_page(), PG_QUICK); CHECK_STR(stub_text(1), "Press one to send it as a reply");
        press(3); WAIT(g_posts == posts + 2 && stub_page() == PG_MESSAGES); CHECK_STR(g_sent, "Yes"); CHECK(g_sent_ref[0] != 0);
        snprintf(d, sizeof d, "delivered %d", g_posts); WAIT(!strcmp(stub_sub(0), d));
        mid = msg_id(0) + 1000 + (unsigned)g_posts;

        // ---- reactions: one of the app's list on a message; other people's are counted as they come and go
        press(0); WAIT(stub_page() == PG_MESSAGE); CHECK_INT(stub_int(4), 1); CHECK_INT(stub_int(5), 0);
        app_event(EV_DC_REACT); tick(); CHECK_INT(stub_page(), PG_REACT); CHECK_INT(stub_rows(), 21); CHECK_STR(stub_row(0), "Thumbs up"); CHECK_STR(stub_row(3), "Fire");
        press(0); WAIT(g_reacts == 1 && stub_page() == PG_MESSAGE);
        snprintf(d, sizeof d, "/channels/12/messages/%llu/reactions/%%F0%%9F%%91%%8D/@me", (unsigned long long)mid); CHECK_STR(g_react_path, d);
        WAIT(strstr(stub_text(2), "~n~thumbs up 1"));
        reaction(mid, 7, "\xf0\x9f\x91\x8d", 1);                                    // (Discord tells the bot of its own: not counted twice)
        reaction(mid, 9, "\xf0\x9f\x91\x8d", 1); reaction(mid, 9, "\xf0\x9f\x94\xa5", 1);
        WAIT(strstr(stub_text(2), "~n~thumbs up 2, fire 1"));
        reaction(mid, 9, "\xf0\x9f\x94\xa5", 0); WAIT(!strstr(stub_text(2), "fire")); CHECK(strstr(stub_text(2), "thumbs up 2"));
        stub_go(PG_MESSAGES); tick(); CHECK(strstr(stub_row(0), DOT "2 reactions")); CHECK(!strstr(stub_row(1), "reaction"));

        // ---- the bot's own message: edited (its reactions stay), then deleted with a second press; nobody else's
        press(0); WAIT(stub_page() == PG_MESSAGE);
        app_event(EV_DC_EDIT); CHECK(stub_keyboard(title, sizeof title)); CHECK_STR(title, "Edit your message"); stub_type("edited text");
        WAIT(g_edits == 1 && !strcmp(stub_text(4), "edited text")); CHECK_STR(g_edit_raw, "{\"content\":\"edited text\"}"); WAIT(!strcmp(stub_text(1), "Edited"));
        CHECK(strstr(stub_text(2), "thumbs up 2"));
        app_event(EV_DC_DELETE); tick(); CHECK_STR(stub_text(1), "Press Delete again to delete this message"); CHECK_INT(g_deletes, 0); CHECK_INT(stub_page(), PG_MESSAGE);
        app_event(EV_DC_DELETE); WAIT(g_deletes == 1 && stub_page() == PG_MESSAGES); WAIT(!strstr(stub_row(0), "reactions") && strcmp(stub_sub(0), "edited text"));
        { int lr = stub_find_row("Lucia"); CHECK(lr > 0); press(lr); WAIT(stub_page() == PG_MESSAGE); CHECK_INT(stub_int(4), 0);
          app_event(EV_DC_EDIT); CHECK(!stub_keyboard(NULL, 0)); app_event(EV_DC_DELETE); app_event(EV_DC_DELETE); tick(); CHECK_INT(g_deletes, 1); CHECK_INT(g_edits, 1);
          app_event(EV_DC_VIEW); tick(); CHECK_INT(stub_page(), PG_MESSAGE); }       // (no picture on it: nothing to view)

        // ---- a picture somebody posted: on the phone's screen, fetched from the media server without the bot's token
        stub_go(PG_MESSAGES); tick();
        snprintf(d, sizeof d, "{\"id\":\"%llu\",\"type\":0,\"channel_id\":\"12\",\"guild_id\":\"100\",\"author\":{\"id\":\"9\",\"username\":\"lucia\",\"global_name\":\"Lucia\"},\"content\":\"look at this\",\"mentions\":[],"
                 "\"attachments\":[{\"id\":\"5\",\"filename\":\"shot.png\",\"content_type\":\"image/png\",\"width\":2000,\"height\":1000,"
                 "\"proxy_url\":\"https://media.discordapp.net/attachments/12/5/shot.png?ex=1&is=2&hm=3&\"}]}", (unsigned long long)(msg_id(0) + 4000));
        fg_dispatch("MESSAGE_CREATE", d);
        WAIT(strstr(stub_sub(0), "look at this")); press(0); WAIT(stub_page() == PG_MESSAGE); CHECK_INT(stub_int(5), 1); CHECK_INT(stub_int(4), 0);
        { int pics = stub_pictures(), slot = -1; unsigned size = 0; uint8_t px[16][4];
          app_event(EV_DC_VIEW); tick(); CHECK_INT(stub_page(), PG_PICTURE);
          WAIT(g_pics == 1 && stub_pictures() == pics + 2);                         // (the empty one, then the picture)
          const unsigned char *bc = stub_picture(&slot, &size); CHECK_INT(slot, PIC_VIEW); CHECK_INT(size, 65536);
          dc_pic_unpack_block(bc + dc_pic_block_at(10, 32) * 16, px); CHECK(px[0][0] > 200 && px[0][2] < 60);    // its left half is red,
          dc_pic_unpack_block(bc + dc_pic_block_at(54, 32) * 16, px); CHECK(px[0][2] > 200 && px[0][0] < 60);    // its right half blue,
          dc_pic_unpack_block(bc + dc_pic_block_at(32, 4) * 16, px); CHECK(px[0][0] < 40 && px[0][2] < 50); }    // dark above it
        CHECK_STR(g_pic_path, "/attachments/12/5/shot.png?ex=1&is=2&hm=3&format=jpeg&width=512&height=256"); CHECK_STR(g_pic_auth, "");
        tick(); CHECK_STR(stub_text(1), " "); CHECK(!strstr(stub_log(), "shot.png") && !strstr(stub_log(), "hm=3")); CHECK(strstr(stub_log(), "picture shown (2000 x 1000)"));

        // ---- Post as: under a name of your own, through the app's webhook in the channel
        stub_go(PG_SETTINGS); tick(); CHECK_STR(stub_sub(stub_find_row("Post as")), "The bot"); CHECK_STR(stub_sub(stub_find_row("Share camera")), "Off");
        setting("Post as"); CHECK(stub_keyboard(title, sizeof title)); CHECK_STR(title, "Your name on what you post"); stub_type("Sam");
        tick(); CHECK_STR(stub_sub(stub_find_row("Post as")), "Sam"); CHECK(file_has("postas.txt", "1\nSam\n"));
        stub_go(PG_MESSAGES); tick(); posts = g_posts;
        app_event(EV_DC_WRITE); CHECK(stub_keyboard(NULL, 0)); stub_type("posted as me");
        WAIT(g_hook_posts == 1 && !strcmp(stub_sub(0), "posted as me")); CHECK(strstr(stub_row(0), "Sam")); CHECK_INT(g_posts, posts);
        CHECK(strstr(g_hook_raw, "\"content\":\"posted as me\"") && strstr(g_hook_raw, "\"username\":\"Sam\"") && strstr(g_hook_raw, "\"allowed_mentions\":{\"parse\":[\"users\"]}") && !strstr(g_hook_raw, "avatar_url"));
        CHECK_STR(g_hook_path, "/webhooks/800/hook-token-AbC_1?wait=true"); CHECK_INT(asked("/channels/12/webhooks"), 2);   // (looked for, then made: somebody else's is left alone)
        press(0); WAIT(stub_page() == PG_MESSAGE); CHECK_INT(stub_int(4), 1);       // the app's own: it can be edited, by the webhook
        app_event(EV_DC_EDIT); CHECK(stub_keyboard(NULL, 0)); stub_type("posted, then edited"); WAIT(g_hook_edits == 1 && !strcmp(stub_text(4), "posted, then edited")); CHECK_INT(g_edits, 1);
        stub_go(PG_MESSAGES); tick(); app_event(EV_DC_WRITE); stub_type("again");   // the next one: the same webhook, not asked for again
        WAIT(g_hook_posts == 2 && !strcmp(stub_sub(0), "again")); CHECK_INT(asked("/channels/12/webhooks"), 2);
        press(0); WAIT(stub_page() == PG_MESSAGE); app_event(EV_DC_REPLY); CHECK(stub_keyboard(NULL, 0)); stub_type("a reply");   // a webhook can't reply: the bot does
        WAIT(g_posts == posts + 1); CHECK_INT(g_hook_posts, 2); CHECK_STR(g_sent, "a reply"); CHECK(g_sent_ref[0] != 0);

        // ---- threads and forum posts: listed under their channel, read and written like one (Post as: by the channel's webhook)
        g_threads = 1; stub_go(PG_SERVERS); tick(); press(0);
        WAIT(stub_page() == PG_CHANNELS && stub_rows() == 8); CHECK_STR(stub_text(1), "7 channels");
        { int tr = stub_find_row("patch notes"), fr = stub_find_row("help"), pr = stub_find_row("crew meet");
          CHECK_INT(tr, 2); CHECK_STR(stub_sub(tr), "Thread in #general"); CHECK(fr > 1 && pr == fr + 1); CHECK_STR(stub_sub(fr), "Forum" DOT "its open posts follow"); CHECK_STR(stub_sub(pr), "Post in help");
          CHECK(stub_find_row("archived") < 0 && stub_find_row("hidden") < 0);
          press(fr); tick(); tick(); CHECK_INT(stub_page(), PG_CHANNELS);            // (a forum itself has no messages)
          press(tr); WAIT(stub_page() == PG_MESSAGES && !strcmp(stub_sub(0), "message 0")); CHECK_INT(stub_int(0), 1); CHECK(strstr(stub_text(0), "patch notes")); }
        app_event(EV_DC_WRITE); CHECK(stub_keyboard(NULL, 0)); stub_type("in the thread");
        WAIT(g_hook_posts == 3); CHECK_STR(g_hook_path, "/webhooks/800/hook-token-AbC_1?wait=true&thread_id=70"); CHECK_INT(asked("/channels/12/webhooks"), 2);
        stub_go(PG_SETTINGS); tick(); setting("Post as"); tick(); CHECK_STR(stub_sub(stub_find_row("Post as")), "The bot"); CHECK(file_has("postas.txt", "0\nSam\n"));   // off again
        stub_go(PG_MESSAGES); tick(); posts = g_posts; app_event(EV_DC_WRITE); stub_type("the bot, in the thread"); WAIT(g_posts == posts + 1); CHECK_INT(g_sent_chan, 70); CHECK_INT(g_hook_posts, 3);
        g_threads = 0; stub_go(PG_SERVERS); tick(); press(0); WAIT(stub_page() == PG_CHANNELS && stub_rows() == 5);
        CHECK(!strstr(stub_log(), "hook-token"));

        // ---- Share camera photos: each new photo of the game's camera posts itself to the channel that was open
        press(1); WAIT(stub_page() == PG_MESSAGES && !strcmp(stub_text(0), "# general"));
        stub_go(PG_SETTINGS); tick(); setting("Share camera photos"); tick(); CHECK_STR(stub_sub(stub_find_row("Share camera")), "#general"); CHECK(file_has("share.txt", "12 #general"));
        { int pp = g_photo_posts, tt = stub_toasts();
          for (int i = 0; i < 80; i++) { tick(); usleep(2000); }
          CHECK_INT(g_photo_posts, pp);                                              // (what was taken before stays where it is)
          game_photo(g_photo_game_root, "PPSA00002_000/download0/GA412_777", "\xff\xd8 shared by itself \xff\xd9", 5000, -1);
          WAIT(g_photo_posts == pp + 1); CHECK_STR(g_photo_got, "\xff\xd8 shared by itself \xff\xd9");
          WAIT(stub_toasts() == tt + 1); CHECK_STR(stub_toast_title(-1), "Fruitcord"); CHECK_STR(stub_toast_body(-1), "Camera photo shared to #general");
          for (int i = 0; i < 80; i++) { tick(); usleep(2000); }
          CHECK_INT(g_photo_posts, pp + 1);                                          // (once)
          setting("Share camera photos"); tick(); CHECK_STR(stub_sub(stub_find_row("Share camera")), "Off"); CHECK(!file_has("share.txt", "12")); }
        CHECK(strstr(stub_log(), "auto-share: camera photo sent"));

        // ---- /toast: a command the bot has in its servers. Somebody uses it in Discord, the text shows in the game
        { int tt = stub_toasts();
          CHECK_INT(g_cmds, 1); CHECK(strstr(g_cmd_raw, "\"name\":\"toast\"") && strstr(g_cmd_raw, "\"type\":3")); CHECK(file_has("cmd.txt", "7 1"));   // registered at sign-in
          fg_dispatch("INTERACTION_CREATE", "{\"id\":\"555\",\"type\":2,\"token\":\"itok-XyZ_1\",\"guild_id\":\"100\",\"channel_id\":\"12\","
                      "\"member\":{\"user\":{\"id\":\"8\",\"username\":\"jason\",\"global_name\":\"Jason\"},\"nick\":null},"
                      "\"data\":{\"id\":\"1\",\"name\":\"toast\",\"type\":1,\"options\":[{\"name\":\"message\",\"type\":3,\"value\":\"get ~r~online\"}]}}");
          WAIT(stub_toasts() == tt + 1); CHECK_STR(stub_toast_title(-1), "Jason"); CHECK_STR(stub_toast_body(-1), "get ronline");
          WAIT(g_acks == 1); CHECK_STR(g_ack_path, "/interactions/555/itok-XyZ_1/callback"); CHECK(strstr(g_ack_raw, "Shown on the phone") && strstr(g_ack_raw, "\"flags\":64"));
          fg_dispatch("INTERACTION_CREATE", "{\"id\":\"556\",\"type\":2,\"token\":\"itok-XyZ_2\",\"user\":{\"id\":\"8\",\"username\":\"jason\"},\"data\":{\"id\":\"2\",\"name\":\"other\",\"type\":1}}");
          WAIT(g_acks == 2); CHECK(strstr(g_ack_raw, "doesn't know that command")); CHECK_INT(stub_toasts(), tt + 1);
          CHECK(!strstr(stub_log(), "itok-") && !strstr(stub_log(), "ronline")); CHECK(strstr(stub_log(), "command: toast (11 characters)")); }
        // ---- the bot's status in Discord says what it is for
        fg_get(&gs); CHECK(strstr(gs.identify, "\"activities\":[{\"name\":\"GTA VI\",\"type\":0}]") || strstr(gs.presence, "\"activities\":[{\"name\":\"GTA VI\",\"type\":0}]"));
    }

    // ---- an empty server
    stub_go(PG_SERVERS); tick(); press(1);
    WAIT(stub_page() == PG_CHANNELS && !strcmp(stub_text(1), "No channels")); CHECK_INT(stub_rows(), 1); CHECK_STR(stub_row(0), "Message someone");
    press(0); tick(); CHECK(stub_keyboard(NULL, 0)); stub_cancel(); tick(); CHECK_INT(stub_page(), PG_CHANNELS); CHECK_STR(stub_text(0), "rLeonidas Crew");
    CHECK_INT(asked("/guilds/101/members"), 0);   // (the bot owns it: no need to ask for its roles)

    // ---- somebody writes to the bot: the conversation joins Messages (and dms.txt), with a toast
    snow nid = msg_id(0) + 5000; int t0 = stub_toasts();
    stub_go(PG_DMS); tick(); CHECK_INT(stub_rows(), 1);
    live("MESSAGE_CREATE", ++nid, 50, 0, 8, "Jason", "hello bot", 0);
    WAIT(!strcmp(stub_row(0), "Jason") && !strcmp(stub_sub(0), "1 new")); CHECK_INT(stub_rows(), 1); CHECK_STR(stub_text(1), "1 conversation"); CHECK(stub_hot(0));
    WAIT(stub_toasts() == t0 + 1); CHECK_STR(stub_toast_title(t0 + 0), "Jason"); CHECK_STR(stub_toast_body(t0 + 0), "hello bot");
    CHECK_INT(asked("/channels/50"), 1); WAIT(file_has("dms.txt", "50 Jason"));

    // ---- a direct message: no '#', and Circle from it goes to Messages, not to a server's channels; opening it ends its count
    press(0);
    WAIT(stub_page() == PG_MESSAGES && stub_rows() == 2);
    CHECK_STR(stub_text(0), "Jason"); CHECK_INT(stub_int(0), 1); CHECK_STR(stub_text(1), " ");
    stub_go(PG_CHANNELS); CHECK_INT(stub_page(), PG_DMS); tick(); CHECK_INT(stub_rows(), 1); CHECK_STR(stub_sub(0), "");

    // ---- live: a message in the conversation on screen shows at once, with no toast
    stub_go(PG_MESSAGES); tick(); CHECK_INT(stub_rows(), 2);
    live("MESSAGE_CREATE", ++nid, 50, 0, 8, "Jason", "yo ~r~live", 0);
    WAIT(stub_rows() == 3 && !strcmp(stub_sub(0), "yo rlive")); CHECK_STR(stub_row(0), "Jason" DOT "now");
    CHECK_INT(stub_toasts(), t0 + 1);
    // edited, a link's preview arriving (no text in that update), deleted
    live("MESSAGE_UPDATE", nid, 50, 0, 8, "Jason", "yo edited", 0); WAIT(!strcmp(stub_sub(0), "yo edited")); CHECK_INT(stub_rows(), 3);
    { char d[200]; snprintf(d, sizeof d, "{\"id\":\"%llu\",\"channel_id\":\"50\",\"embeds\":[{\"title\":\"x\"}]}", (unsigned long long)nid); fg_dispatch("MESSAGE_UPDATE", d);
      snprintf(d, sizeof d, "{\"id\":\"%llu\",\"channel_id\":\"50\"}", (unsigned long long)nid); for (int i = 0; i < 20; i++) { tick(); usleep(3000); } CHECK_STR(stub_sub(0), "yo edited");
      fg_dispatch("MESSAGE_DELETE", d); WAIT(stub_rows() == 2 && !strcmp(stub_sub(0), "message 0")); }

    // ---- the phone put away: a message to the bot and a mention of it each give a toast in the game
    app_event(PHONE_EV_HIDDEN);
    live("MESSAGE_CREATE", ++nid, 50, 0, 8, "Jason", "are you there", 0);
    WAIT(stub_toasts() == t0 + 2); CHECK_STR(stub_toast_title(t0 + 1), "Jason"); CHECK_STR(stub_toast_body(t0 + 1), "are you there");
    live("MESSAGE_CREATE", ++nid, 12, 100, 9, "Lucia", "<@7> come ~g~online", 7);
    WAIT(stub_toasts() == t0 + 3); CHECK_STR(stub_toast_title(t0 + 2), "Lucia in #general"); CHECK_STR(stub_toast_body(t0 + 2), "@Test Bot come gonline");
    // ...and nothing else does: a message that isn't for the bot, the bot's own sent from somewhere else
    live("MESSAGE_CREATE", ++nid, 12, 100, 9, "Lucia", "just chatting", 0);
    live("MESSAGE_CREATE", ++nid, 50, 0, 7, "Test Bot", "sent by the bot elsewhere", 0);
    live("MESSAGE_CREATE", ++nid, 52, 0, 9, "Lucia", "the next toast", 0);
    WAIT(stub_toasts() == t0 + 4); CHECK_STR(stub_toast_title(t0 + 3), "Lucia"); CHECK_STR(stub_toast_body(t0 + 3), "the next toast");
    // the counts (the app's own, since it started): by server, by channel, by conversation (the newest conversation first)
    stub_go(PG_SERVERS); tick(); CHECK_STR(stub_sub(0), "1 mention");
    press(0); WAIT(stub_page() == PG_CHANNELS && stub_rows() == 5); CHECK_STR(stub_sub(1), "1 mention");
    stub_go(PG_DMS); WAIT(stub_rows() == 2 && !strcmp(stub_row(0), "lucia"));
    CHECK_STR(stub_sub(0), "1 new"); CHECK_STR(stub_row(1), "Jason"); CHECK_STR(stub_sub(1), "1 new"); WAIT(file_has("dms.txt", "52 lucia"));
    // a burst while the game can't take a toast becomes one toast
    stub_toast_result(PHONE_TOAST_LIMITED);
    for (int i = 1; i <= 3; i++) { char c[32]; snprintf(c, sizeof c, "burst %d", i); live("MESSAGE_CREATE", ++nid, 50, 0, 8, "Jason", c, 0); }
    WAIT(!strcmp(stub_sub(0), "4 new")); CHECK_STR(stub_row(0), "Jason"); CHECK_INT(stub_toasts(), t0 + 4);
    stub_toast_result(0);
    WAIT(stub_toasts() == t0 + 5); CHECK_STR(stub_toast_title(t0 + 4), "Jason (3 new)"); CHECK_STR(stub_toast_body(t0 + 4), "burst 3");
    // a conversation Discord won't tell about: listed under the writer's name
    live("MESSAGE_CREATE", ++nid, 60, 0, 10, "Newbie", "hello stranger", 0);
    WAIT(stub_rows() == 3 && stub_find_row("Newbie") == 0); CHECK_STR(stub_sub(0), "1 new");
    WAIT(stub_toasts() == t0 + 6); CHECK_STR(stub_toast_title(t0 + 5), "Newbie");
    // the connection drops: it is resumed, and events go on
    stub_touch("drop"); WAIT((fg_get(&gs), gs.resumes == 1)); CHECK_INT(gs.identifies, 1);
    stub_go(PG_SETTINGS); WAIT(!strcmp(stub_text(1), "Live updates on")); stub_go(PG_DMS);
    live("MESSAGE_CREATE", ++nid, 52, 0, 9, "Lucia", "after the drop", 0);
    WAIT(stub_find_row("lucia") == 0 && !strcmp(stub_sub(0), "2 new"));
    stub_touch("toast"); WAIT(!strcmp(stub_toast_body(-1), "This is a test toast"));
    app_event(PHONE_EV_SHOWN);

    // ---- the bot is added to a server, then taken out of it; a server that is only down for a while stays
    stub_go(PG_SERVERS); tick(); CHECK_INT(stub_rows(), 2); CHECK_INT(asked("/users/@me/guilds"), 1);
    g_third = 1; fg_dispatch("GUILD_CREATE", "{\"id\":\"102\",\"name\":\"Port Gellhorn\",\"channels\":[{\"id\":\"31\",\"type\":0,\"name\":\"docks\"}]}");
    WAIT(stub_rows() == 3 && !strcmp(stub_row(2), "Port Gellhorn"));
    g_third = 0; fg_dispatch("GUILD_DELETE", "{\"id\":\"100\",\"unavailable\":true}"); fg_dispatch("GUILD_DELETE", "{\"id\":\"102\"}");
    WAIT(stub_rows() == 2); CHECK_STR(stub_row(0), "Vice City"); CHECK_INT(asked("/users/@me/guilds"), 3);

    // ---- Discord won't give the bot what it asks for (Message Content Intent is off, close 4014): said, with where
    // to switch it on; it doesn't keep knocking. Check again brings the live connection back
    fg_close(4014); stub_go(PG_SETTINGS);
    WAIT(strstr(stub_text(1), "Message Content Intent")); CHECK(strstr(stub_text(2), "discord.com/developers")); CHECK_STR(stub_row(0), "Test Bot");
    stub_go(PG_SERVERS); tick(); CHECK_STR(stub_text(1), "No live updates: open Settings"); CHECK_INT(stub_rows(), 2);
    { fg_get(&gs); int c0 = gs.connects; for (int i = 0; i < 40; i++) { tick(); usleep(5000); } fg_get(&gs); CHECK_INT(gs.connects, c0); }
    stub_go(PG_SETTINGS); setting("Check again"); WAIT(!strcmp(stub_text(1), "Live updates on")); fg_get(&gs); CHECK_INT(gs.identifies, 2); guilds_come();

    // ---- Discord unreachable: said on screen; the app tries again by itself, and the conversations come back from dms.txt
    stub_go(PG_DMS); g_me_fails = 1; stub_touch("retry");
    WAIT(strstr(stub_text(1), "Discord answered with an error"));
    stub_go(PG_SETTINGS); tick(); CHECK_STR(stub_row(0), "Offline");
    g_me_fails = 0; stub_go(PG_DMS);
    WAIT(!strcmp(stub_text(1), "3 conversations"));
    WAIT((fg_get(&gs), gs.identifies == 3)); WAIT(stub_find_row("Jason") >= 0 && !strcmp(stub_sub(stub_find_row("Jason")), "4 new"));
    stub_touch("dump"); tick(); CHECK(strstr(stub_log(), "dump: auth 2"));

    // ---- sign out: the token file goes with what was kept for the bot, nothing of it stays on screen
    stub_go(PG_SETTINGS); setting("Sign out");
    WAIT(!strcmp(stub_row(0), "Not signed in")); CHECK(!token_file()); CHECK(!file_there("dms.txt"));
    WAIT(!fg_connected()); int toasts = stub_toasts(); fg_get(&gs); int conns = gs.connects;
    stub_go(PG_DMS); tick(); CHECK_INT(stub_rows(), 1); CHECK_STR(stub_row(0), "Nothing here"); CHECK_STR(stub_text(0), "Not signed in");
    stub_go(PG_MESSAGES); CHECK_INT(stub_page(), PG_SERVERS); tick(); CHECK_INT(stub_rows(), 1);
    reqs = fd_count(); for (int i = 0; i < 30; i++) { tick(); usleep(2000); } CHECK_INT(fd_count(), reqs);
    fg_get(&gs); CHECK_INT(gs.connects, conns); CHECK_INT(stub_toasts(), toasts);

    // ---- the sign-in page: up while Settings shows and nobody is signed in; the code on the phone is needed
    { static char page[20000]; char form[400]; int sport = 0; char code[8] = "";
      stub_go(PG_SETTINGS); WAIT(strstr(stub_text(2), "http://"));
      { const char *u = strstr(stub_text(2), "http://"), *c = strstr(stub_text(2), "code "); const char *colon = u ? strchr(u + 7, ':') : NULL;
        if (colon) sport = atoi(colon + 1);
        if (c) snprintf(code, sizeof code, "%.4s", c + 5); }
      CHECK(sport >= 8713 && sport < 8718); CHECK_INT(strlen(code), 4);
      CHECK_INT(web(sport, "GET", "/", NULL, page, sizeof page), 200);
      CHECK(strstr(page, "Fruitcord setup") && strstr(page, "not made by Discord") && strstr(page, "name=token") && strstr(page, "name=you") && strstr(page, "bot's token"));
      CHECK_INT(web(sport, "GET", "/token.txt", NULL, page, sizeof page), 404);
      snprintf(form, sizeof form, "code=%04d&token=" GOOD, (atoi(code) + 1) % 10000);
      CHECK_INT(web(sport, "POST", "/token", form, page, sizeof page), 403); CHECK(strstr(page, "isn't the code")); CHECK(!token_file());
      snprintf(form, sizeof form, "code=%s&token=not+a%%0D%%0Atoken+at+all+really+not", code);
      CHECK_INT(web(sport, "POST", "/token", form, page, sizeof page), 400); CHECK(!token_file());
      snprintf(form, sizeof form, "code=%s&token=" GOOD "&you=not-a-number", code);
      CHECK_INT(web(sport, "POST", "/token", form, page, sizeof page), 400); CHECK(strstr(page, "isn't a user ID")); CHECK(!token_file());
      { static char big[12000]; memset(big, 'a', sizeof big - 1); memcpy(big, "code=", 5); CHECK(web(sport, "POST", "/token", big, page, sizeof page) != 200); CHECK(!token_file()); }
      CHECK_INT(web(sport, "GET", "/status", NULL, page, sizeof page), 200); CHECK(strstr(page, "Not signed in"));
      snprintf(form, sizeof form, "code=%s&token=%%22Bot+" GOOD "%%22+&you=+" OWNER "+", code);   // (pasted with "Bot", quotes and spaces)
      CHECK_INT(web(sport, "POST", "/token", form, page, sizeof page), 200); CHECK(strstr(page, "Saved")); CHECK(!strstr(page, GOOD));
      CHECK(token_file()); CHECK(!file_has("token.txt", "Bot")); CHECK(file_has("you.txt", OWNER));
      WAIT(!strcmp(stub_row(0), "Test Bot"));
      CHECK_INT(web(sport, "GET", "/status", NULL, page, sizeof page), 200); CHECK(strstr(page, "Signed in as Test Bot")); CHECK(!strstr(page, GOOD));
      // the owner's user id came along: a mention of the owner toasts like one of the bot; what the owner writes doesn't
      WAIT(!strcmp(stub_text(1), "Live updates on")); guilds_come(); app_event(PHONE_EV_HIDDEN); toasts = stub_toasts();
      live("MESSAGE_CREATE", ++nid, 12, 100, 9, "Lucia", "<@" OWNER "> ping", owner);
      WAIT(stub_toasts() == toasts + 1); CHECK_STR(stub_toast_title(-1), "Lucia in #general"); CHECK_STR(stub_toast_body(-1), "@owner ping");
      live("MESSAGE_CREATE", ++nid, 12, 100, owner, "Me", "<@7> from my own phone", 7);
      live("MESSAGE_CREATE", ++nid, 50, 0, 8, "Jason", "last one", 0);
      WAIT(stub_toasts() == toasts + 2); CHECK_STR(stub_toast_title(-1), "Jason"); app_event(PHONE_EV_SHOWN);
      // leaving Settings takes the page down
      stub_go(PG_SERVERS); WAIT(stub_rows() == 2);
      for (int i = 0; i < 100; i++) { tick(); usleep(5000); }
      CHECK_INT(web(sport, "GET", "/", NULL, page, sizeof page), 0);
      // the owner's id is known: Post as takes the name and the picture from Discord
      stub_go(PG_SETTINGS); tick(); CHECK_STR(stub_sub(stub_find_row("Post as")), "The bot"); setting("Post as"); CHECK(!stub_keyboard(NULL, 0));
      WAIT(!strcmp(stub_sub(stub_find_row("Post as")), "Sam")); CHECK(file_has("postas.txt", "1\nSam\nhttps://cdn.discordapp.com/avatars/" OWNER "/abc123.png?size=128\n"));
      // a member of a server, found by name: the conversation with them opens (there the bot posts as itself)
      stub_go(PG_SERVERS); tick(); press(0); WAIT(stub_page() == PG_CHANNELS && stub_find_row("Message someone") >= 0);
      press(stub_find_row("Message someone")); { char title[80]; CHECK(stub_keyboard(title, sizeof title)); CHECK_STR(title, "Find a member by name"); } stub_type("vik os");
      WAIT(stub_page() == PG_MEMBERS && stub_rows() == 2 && !strcmp(stub_row(0), "Jason")); CHECK_STR(stub_sub(0), "Press to message"); CHECK_STR(stub_row(1), "helper"); CHECK_STR(stub_sub(1), "A bot");
      CHECK_STR(stub_text(1), "2 found"); CHECK_INT(asked("/guilds/100/members/search?query=vik%20os&limit=21"), 1);
      press(0); WAIT(stub_page() == PG_MESSAGES && !strcmp(stub_text(0), "Jason")); CHECK_STR(g_dm_raw, "{\"recipient_id\":\"8\"}"); CHECK_INT(g_dm_posts, 2);
      { int hp = g_hook_posts, bp = g_posts; app_event(EV_DC_WRITE); CHECK(stub_keyboard(NULL, 0)); stub_type("hello from the game");
        WAIT(g_posts == bp + 1); CHECK_INT(g_hook_posts, hp); CHECK_STR(g_sent, "hello from the game"); CHECK_INT(g_sent_chan, 50); }
      stub_go(PG_CHANNELS); CHECK_INT(stub_page(), PG_DMS); stub_go(PG_SERVERS); WAIT(stub_rows() == 2);
      // signed in: Settings doesn't bring it back; signing out does, with a new page (and the owner's id is forgotten)
      stub_go(PG_SETTINGS); for (int i = 0; i < 40; i++) { tick(); usleep(5000); } CHECK(!strstr(stub_text(2), "http://"));
      setting("Sign out"); WAIT(strstr(stub_text(2), "http://") && !token_file()); CHECK(!file_there("you.txt")); CHECK(!file_there("dms.txt"));
      CHECK(!file_has("postas.txt", "Sam")); tick(); CHECK_STR(stub_sub(stub_find_row("Post as")), "The bot");
      stub_go(PG_SERVERS); tick(); }

    // ---- every request said it is a bot, with the token it should; Discord was never asked for what a bot has none
    // of (a list of conversations, read marks); the log holds no token, no name and no message text
    { fd_req q; int bad = 0, agent = 0;
      for (int i = 0; i < fd_count(); i++) { fd_get(i, &q, NULL, 0); if (!strncmp(q.path, "/attachments/", 13) ? q.auth[0] != 0 : strcmp(q.auth, "Bot " GOOD) && strcmp(q.auth, "Bot " WRONG)) bad++; if (strncmp(q.agent, "DiscordBot (", 12)) agent++; }
      CHECK_INT(bad, 0); CHECK_INT(agent, 0); }
    CHECK_INT(asked_get("/users/@me/channels"), 0); CHECK_INT(asked("/ack"), 0); CHECK_INT(g_cmds, 1);
    CHECK(!strstr(stub_log(), GOOD)); CHECK(!strstr(stub_log(), WRONG)); CHECK(strstr(stub_log(), "signed in as a bot"));
    CHECK(!strstr(stub_log(), "Jason")); CHECK(!strstr(stub_log(), "hello bot")); CHECK(!strstr(stub_log(), OWNER));
    CHECK(!strstr(stub_log(), "hook-token") && !strstr(stub_log(), "itok-") && !strstr(stub_log(), "abc123") && !strstr(stub_log(), "Lucia") && !strstr(stub_log(), "airhorn"));
    T_END();
}
