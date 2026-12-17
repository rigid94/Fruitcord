// Fruitcord - an unofficial Discord client for the GTA VI phone (FruitBasket app; layout.py has the screens).
// It signs in as a bot (Discord's Developer Portal makes one): that is the way Discord lets other programs in. It
// sees the servers the bot was added to and the people who write to the bot; what it sends, the bot sends.
//
// One worker thread talks to Discord (discord/rest.c) and fills the model under g_mu; the main loop (app_tick /
// app_event) draws the model into the phone's texts and rows, and turns button presses into jobs.
// The gateway (discord/gateway.c, a thread of its own) brings what happens meanwhile: new messages into the open
// channel, counts of what's new, and a toast in the game for a message to the bot or a mention.
// Files in the app's folder (/data/fruitbasket/apps/fruitcord/): token.txt the bot's token, you.txt the owner's own
// user id (optional: a mention of it toasts too), dms.txt the conversations seen (Discord has no list of a bot's).
// Triggers (files there, each runs once): "retry" signs in again, "dump" logs what the app holds, "toast" shows a
// test toast, "drop" cuts the gateway's connection (it should resume), "probe" logs what the first servers answer,
// "sample" fills the list pages with made-up rows (and takes them away again): to look at the rows without signing in.
#include <dirent.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "phone.h"
#include "proto.h"
#include "app_gen.h"
#include "net.h"
#include "dc.h"
#include "setup.h"
#include "json.h"
#include "voice.h"
#include "mic.h"

enum { PG_SERVERS, PG_DMS, PG_SETTINGS, PG_CHANNELS, PG_MESSAGES, PG_VOICE, PG_SOUNDS, PG_QUICK, PG_REACT, PG_MEMBERS, PG_PERSON, PG_MESSAGE, PG_PICTURE, PG_ABOUT, PG_COUNT };   // layout.py's pages
#define LISTP(p) ((p) <= PG_PERSON)   // the pages that are rows (layout.py LIST_PAGES)
enum { TX_HEAD = 0, TX_STATUS = 1, TX_TITLE = 2, TX_BODY = 4 /* 4..8 */ };                                           // its texts
enum { IN_CAN_SEND = 0, IN_ROWS = 1, IN_LIST = 2, IN_MINE = 4, IN_PIC = 5 };                                          // its ints
#define BODY_PARTS 5
// The list pages' rows are the app's own (layout.py): ROWS focusable rows under the texts of ROW_TX, ROWS_PER rows to
// a text, a row three lines. (Not phone_list_*: FruitBasket 0.2.9's list rows went dead one by one in a game session
// and stayed off for the whole of the next.)
#define ROWS 21
#define ROWS_PER 3
static const int ROW_TX[ROWS / ROWS_PER] = {2, 4, 5, 6, 7, 8, 9};
_Static_assert(EV_DC_ROW20 - EV_DC_ROW0 == ROWS - 1, "layout.py: the rows' events in a run");
#define PAGE_MSGS 50           // messages asked for at a time

// ---- the model (g_mu)
enum { ST_NONE, ST_LOADING, ST_READY, ST_FAILED };
enum { AUTH_NONE, AUTH_CHECKING, AUTH_OK, AUTH_REFUSED, AUTH_OFFLINE };
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static struct {
    int auth; unsigned epoch;                    // epoch: bumped on sign-out, so answers for the old bot are dropped
    dc_user me;
    dc_guild *guilds; int nguilds, guilds_st;
    dc_channel *dms; int ndms, dms_st;
    dc_guild guild; dc_channel *chans; int nchans, chans_st;     // the server that's open
    dc_channel chan; dc_msg *msgs; int nmsgs, msgs_st, msgs_more, sending;   // the channel that's open (newest first)
    char err[200];                               // the last failure, for the status line
    unsigned rev;                                // bumped on every change: the main loop redraws
} M;
static char g_token[256];
static snow g_you;                              // the owner's own user id (you.txt; 0: none given)
// what the gateway brought (g_mu)
static dc_ready R;                              // the servers' channel names (a GUILD_CREATE each)
static dc_unread *g_unread; static int g_nunread, g_unread_cap;   // what came in since the app started and wasn't looked at
static dc_gw *g_gw; static int g_gw_state = DC_GW_DOWN, g_guilds_due; static char g_gw_why[160];   // g_gw_why: why Discord refused the live connection
static atomic_int g_shown;                      // the app's screen is on the phone
typedef struct { snow chan; int count; char who[48], where[44], line[200]; time_t at; } toast;
#define TOASTS 8
static toast g_toasts[TOASTS]; static int g_ntoasts;   // waiting to be shown (the game takes one per 2 s from all apps)
static void gw_state(void *ctx, int st, const char *why);
static void gw_ready(void *ctx, const char *d, size_t n);
static void gw_event(void *ctx, const char *type, const char *d, size_t n);
static void do_voice(void);
static void do_mic_test(void);
static void do_cmd(dc_rest *r);
// a message's picture (page Picture): the worker fetches and packs it, the main loop paints it
static uint8_t g_pic_data[DC_PIC_BYTES], g_pic_blank[DC_PIC_BYTES]; static int g_pic_st; static snow g_pic_for; static atomic_int g_pic_due;   // (due 1: the picture, 2: the empty one)

// ---- more the app holds (g_mu)
#define VMEMBERS 96
static dc_vstate g_vm[VMEMBERS]; static int g_nvm;             // who is in the servers' voice channels (the gateway tells)
static dc_sound *g_sounds; static int g_nsounds, g_sounds_st;  // the soundboard: the server's sounds, then Discord's
// Somebody in the voice channel, opened from their row: how loud they are for us, a message to them. volume.txt keeps
// the choices, a line "<user id> <percent> <1: not heard>" each (only people changed from 100).
#define VOLS 64
#define VOL_STEP 10
static struct { snow user; int pct, mute; } g_vol[VOLS]; static int g_nvol;
static struct { snow user; char name[44]; } g_person;
static dc_member *g_members; static int g_nmembers, g_members_st;   // people found in the open server
#define QUICKS 21
static char g_quick[QUICKS][100]; static int g_nquick;         // quick replies (quick.txt, a line each)
static struct { snow chan; dc_hook h; } g_hooks[8]; static int g_nhooks;   // the app's webhooks, by channel (for "Post as")
static struct { int on; char name[81], avatar[160]; } g_as;    // "Post as": the owner's name and picture on what is sent (postas.txt)
static struct { snow chan; char name[44]; time_t seen; atomic_int busy; } g_share;   // the game camera's photos go to this channel by themselves (share.txt)
enum { KB_MSG, KB_EDIT, KB_FIND, KB_NAME };
static int g_input; static snow g_edit;                        // what the keyboard is open for; the message being edited
static atomic_int g_goto = -1;                                 // a page the worker wants shown (the main loop shows it)
static int g_dm_open;
int g_voice_retry_ms = 1000;                                   // the first wait before joining a lost voice channel again (the tests shorten it)
#define GATE_LEVEL 1200                                        // "when you speak": the loudness that opens the microphone (of 32767)
static void open_channel(const dc_channel *c);
static void toast_add(snow chan, int count, const char *who, const char *where, const char *line, time_t at, int front);
static double mono_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static void react_bump(dc_msg *m, const char *name, int delta, int me) {   // one reaction more or less on a message
    int at = -1; for (int i = 0; i < m->nreact; i++) if (!strcmp(m->react[i].name, name)) at = i;
    if (at < 0) {
        if (delta <= 0 || m->nreact == DC_REACTS) return;
        at = m->nreact++; memset(&m->react[at], 0, sizeof m->react[0]); snprintf(m->react[at].name, sizeof m->react[0].name, "%s", name);
    }
    m->react[at].count += delta; if (me) m->react[at].me = 1;
    if (m->react[at].count <= 0) { memmove(&m->react[at], &m->react[at + 1], (size_t)(m->nreact - at - 1) * sizeof m->react[0]); m->nreact--; }
}
static int msg_mine(const dc_msg *m) {   // (g_mu held) the bot wrote it, or the app's own webhook did
    if (m->author_id == M.me.id) return 1;
    for (int i = 0; m->webhook && i < g_nhooks; i++) if (g_hooks[i].h.id == m->webhook) return 1;
    return 0;
}

// ---- jobs for the worker
enum { J_LOGIN, J_GUILDS, J_CHANNELS, J_MESSAGES, J_OLDER, J_SEND, J_DM, J_PROBE, J_VOICE, J_MIC, J_PHOTO,
       J_SOUNDS, J_SOUND, J_REACT, J_EDIT, J_DELETE, J_FIND, J_OPENDM, J_WHO, J_SHARE, J_ACK, J_PIC };
typedef struct job { int type; snow a, b; char *text; struct job *next; } job;
static pthread_mutex_t g_jmu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_jcv = PTHREAD_COND_INITIALIZER;
static job *g_jobs, **g_jtail = &g_jobs;
static void enqueue(int type, snow a, snow b, const char *text) {
    job *j = calloc(1, sizeof *j); if (!j) return;
    j->type = type; j->a = a; j->b = b; j->text = text ? strdup(text) : NULL;
    pthread_mutex_lock(&g_jmu); *g_jtail = j; g_jtail = &j->next; pthread_cond_signal(&g_jcv); pthread_mutex_unlock(&g_jmu);
}

// ---- the app's files
#define DMS_KEPT 64
static void file_path(char *p, size_t n, const char *name) { snprintf(p, n, "%s/%s", phone_dir(), name); }
static void token_load(void) {   // (and the owner's id)
    char p[300], t[256] = "", y[40] = ""; file_path(p, sizeof p, "token.txt");
    FILE *f = fopen(p, "r"); if (f) { if (!fgets(t, sizeof t, f)) t[0] = 0; fclose(f); }
    char *s = t; while (*s == ' ' || *s == '"') s++;
    size_t l = strlen(s); while (l && (s[l - 1] == '\n' || s[l - 1] == '\r' || s[l - 1] == ' ' || s[l - 1] == '"')) s[--l] = 0;
    file_path(p, sizeof p, "you.txt");
    f = fopen(p, "r"); if (f) { if (!fgets(y, sizeof y, f)) y[0] = 0; fclose(f); }
    pthread_mutex_lock(&g_mu); snprintf(g_token, sizeof g_token, "%s", s); g_you = strtoull(y, NULL, 10); pthread_mutex_unlock(&g_mu);
}
static int file_save(const char *name, const char *t) {   // ("": the file goes)
    char p[300]; file_path(p, sizeof p, name);
    if (!t[0]) { remove(p); return 0; }
    FILE *f = fopen(p, "w"); if (!f) return -1;
    int ok = fputs(t, f) >= 0; ok &= fclose(f) == 0; return ok ? 0 : -1;
}
static int file_read(const char *name, char *out, size_t n) {   // the file's text (0: there is none)
    char p[300]; file_path(p, sizeof p, name); out[0] = 0;
    FILE *f = fopen(p, "r"); if (!f) return 0;
    size_t got = fread(out, 1, n - 1, f); out[got] = 0; fclose(f); return got > 0;
}
// quick.txt: the quick replies, a line each. postas.txt: "1" or "0", the name, the picture's address. share.txt: "<channel
// id> <name>". gate.txt: there while the microphone opens only when you speak.
static void as_save(void) {
    char b[300]; pthread_mutex_lock(&g_mu); snprintf(b, sizeof b, "%d\n%s\n%s\n", g_as.on, g_as.name, g_as.avatar); int any = g_as.name[0] != 0; pthread_mutex_unlock(&g_mu);
    file_save("postas.txt", any ? b : "");
}
static void share_save(void) {
    char b[100] = ""; pthread_mutex_lock(&g_mu); if (g_share.chan) snprintf(b, sizeof b, "%llu %s\n", (unsigned long long)g_share.chan, g_share.name); pthread_mutex_unlock(&g_mu);
    file_save("share.txt", b);
}
static int vol_at(snow user) { for (int i = 0; i < g_nvol; i++) if (g_vol[i].user == user) return i; return -1; }   // (g_mu held)
static void vol_get(snow user, int *pct, int *mute) { int i = vol_at(user); *pct = i < 0 ? 100 : g_vol[i].pct; *mute = i < 0 ? 0 : g_vol[i].mute; }
static void vol_set(snow user, int pct, int mute) {   // (g_mu held) and the voice connection hears of it
    int i = vol_at(user); pct = pct < 0 ? 0 : pct > 200 ? 200 : pct;
    if (pct == 100 && !mute) { if (i >= 0) { memmove(g_vol + i, g_vol + i + 1, (size_t)(--g_nvol - i) * sizeof g_vol[0]); } }
    else {
        if (i < 0 && g_nvol == VOLS) { vc_volume(g_vol[0].user, 100); memmove(g_vol, g_vol + 1, (size_t)--g_nvol * sizeof g_vol[0]); }   // (the oldest goes)
        if (i < 0) i = g_nvol++;
        g_vol[i].user = user; g_vol[i].pct = pct; g_vol[i].mute = mute;
    }
    vc_volume(user, mute ? 0 : pct);
}
static void vol_save(void) {
    char b[VOLS * 32 + 1]; size_t o = 0; b[0] = 0;
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < g_nvol && o + 32 < sizeof b; i++) o += (size_t)snprintf(b + o, sizeof b - o, "%llu %d %d\n", (unsigned long long)g_vol[i].user, g_vol[i].pct, g_vol[i].mute);
    pthread_mutex_unlock(&g_mu);
    file_save("volume.txt", b);
}
static void prefs_load(void);
static void token_clear(void) {   // (with what was kept for that bot)
    file_save("token.txt", ""); file_save("you.txt", ""); file_save("dms.txt", ""); file_save("share.txt", ""); file_save("postas.txt", ""); file_save("volume.txt", "");
    pthread_mutex_lock(&g_mu); g_token[0] = 0; g_you = 0; pthread_mutex_unlock(&g_mu);
}
// dms.txt: a line "<channel id> <name>" for each conversation, the newest first
static void dms_save(void) {
    pthread_mutex_lock(&g_mu);
    int n = M.ndms < DMS_KEPT ? M.ndms : DMS_KEPT; char *b = malloc((size_t)n * (DC_NAME + 24) + 2), *o = b;
    if (b) { *b = 0; for (int i = 0; i < n; i++) o += sprintf(o, "%llu %s\n", (unsigned long long)M.dms[i].id, M.dms[i].name); }
    pthread_mutex_unlock(&g_mu);
    if (b) { file_save("dms.txt", b); free(b); }
}
static int dms_load(unsigned epoch) {
    char p[300], line[DC_NAME + 40]; file_path(p, sizeof p, "dms.txt");
    dc_channel *v = calloc(DMS_KEPT, sizeof *v); int n = 0;
    FILE *f = v ? fopen(p, "r") : NULL;
    while (f && n < DMS_KEPT && fgets(line, sizeof line, f)) {
        char *name; snow id = strtoull(line, &name, 10); if (!id || *name != ' ') continue;
        name++; name[strcspn(name, "\r\n")] = 0;
        for (char *c = name; *c; c++) if (*c == '~') *c = '-';
        dc_channel *c = &v[n++]; c->id = id; c->type = DC_CH_DM; c->perms = ~0ULL; snprintf(c->name, sizeof c->name, "%s", name[0] ? name : "Unnamed");
    }
    if (f) fclose(f);
    pthread_mutex_lock(&g_mu);
    if (epoch != M.epoch) { pthread_mutex_unlock(&g_mu); free(v); return 0; }
    free(M.dms); M.dms = v; M.ndms = v ? n : 0; M.dms_st = ST_READY; M.rev++;
    pthread_mutex_unlock(&g_mu);
    return n;
}

// ---- the worker
static const char *channel_name(void *ctx, char kind, snow id) {   // <#id> in a message: a channel of the open server
    (void)ctx; static __thread char name[DC_NAME];
    if (kind != '#') return NULL;
    name[0] = 0;
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < M.nchans; i++) if (M.chans[i].id == id) { snprintf(name, sizeof name, "%s", M.chans[i].name); break; }
    for (int i = 0; !name[0] && i < R.nchans; i++) if (R.chans[i].id == id) snprintf(name, sizeof name, "%s", R.chans[i].name);
    pthread_mutex_unlock(&g_mu);
    return name[0] ? name : NULL;
}
static void fail(dc_rest *r, int e, int *state) {   // (g_mu held)
    snprintf(M.err, sizeof M.err, "%s", dc_strerror(e));
    if (state) *state = ST_FAILED;
    M.rev++;
    phone_log("failed: %s (%s)", dc_strerror(e), r ? dc_rest_why(r) : "");
}
static char *json_quote(const char *s) {
    char *o = malloc(strlen(s) * 6 + 3), *p = o; if (!o) return NULL;
    *p++ = '"';
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { *p++ = '\\'; *p++ = (char)c; }
        else if (c == '\n') { *p++ = '\\'; *p++ = 'n'; }
        else if (c < 0x20) p += sprintf(p, "\\u%04x", c);
        else *p++ = (char)c;
    }
    *p++ = '"'; *p = 0; return o;
}

static int load_guilds(dc_rest *r, unsigned epoch) {   // the servers the bot is in
    char *body; size_t n; dc_guild *gs = NULL; int ng = 0;
    pthread_mutex_lock(&g_mu); g_guilds_due = 0; pthread_mutex_unlock(&g_mu);
    int e = dc_rest_get(r, "/users/@me/guilds", &body, &n);
    if (!e) { e = dc_parse_guilds(body, n, &gs, &ng); free(body); }
    pthread_mutex_lock(&g_mu);
    if (epoch != M.epoch) { pthread_mutex_unlock(&g_mu); free(gs); return 0; }
    if (e) { if (M.guilds_st != ST_READY) fail(r, e, &M.guilds_st); else phone_log("servers not refreshed: %s", dc_strerror(e)); }
    else { free(M.guilds); M.guilds = gs; M.nguilds = ng; M.guilds_st = ST_READY; M.rev++; }
    pthread_mutex_unlock(&g_mu);
    return e ? 0 : ng;
}
// Somebody new wrote to the bot: the conversation joins the list and dms.txt. who: the writer's name, used when
// Discord doesn't tell whose conversation it is.
static void do_dm(dc_rest *r, snow chan, const char *who) {
    char path[64], *body = NULL; size_t n = 0; dc_channel c, *ds = NULL; int nd = 0; unsigned epoch;
    memset(&c, 0, sizeof c); c.id = chan; c.type = DC_CH_DM; c.perms = ~0ULL; snprintf(c.name, sizeof c.name, "%s", who[0] ? who : "Unnamed");
    pthread_mutex_lock(&g_mu); epoch = M.epoch; pthread_mutex_unlock(&g_mu);
    snprintf(path, sizeof path, "/channels/%llu", (unsigned long long)chan);
    if (!dc_rest_get(r, path, &body, &n) && body) {
        char *arr = malloc(n + 3);
        if (arr) { arr[0] = '['; memcpy(arr + 1, body, n); arr[n + 1] = ']'; arr[n + 2] = 0; if (!dc_parse_dms(arr, n + 2, &ds, &nd) && nd == 1) c = ds[0]; free(arr); free(ds); }
    }
    free(body);
    pthread_mutex_lock(&g_mu);
    int known = epoch != M.epoch; for (int i = 0; i < M.ndms; i++) if (M.dms[i].id == chan) known = 1;
    dc_channel *all = known ? NULL : realloc(M.dms, (size_t)(M.ndms + 1) * sizeof *all);
    if (all) { memmove(all + 1, all, (size_t)M.ndms * sizeof *all); all[0] = c; M.dms = all; M.ndms++; M.dms_st = ST_READY; M.rev++; }
    pthread_mutex_unlock(&g_mu);
    if (all) dms_save();
}

static void do_login(dc_rest **rest) {
    char token[256]; unsigned epoch;
    pthread_mutex_lock(&g_mu); snprintf(token, sizeof token, "%s", g_token); epoch = M.epoch;
    M.auth = token[0] ? AUTH_CHECKING : AUTH_NONE; M.err[0] = 0; M.rev++;
    dc_gw *old = g_gw; g_gw = NULL; g_gw_state = DC_GW_DOWN; g_gw_why[0] = 0; pthread_mutex_unlock(&g_mu);
    dc_gw_stop(old);
    dc_rest_free(*rest); *rest = NULL;
    if (!token[0]) return;
    if (!dc_token_ok(token)) {   // (it goes into a header and into JSON as it is)
        pthread_mutex_lock(&g_mu); if (epoch == M.epoch) { M.auth = AUTH_REFUSED; M.rev++; } pthread_mutex_unlock(&g_mu);
        phone_log("token.txt holds something that isn't a token"); return;
    }
    dc_rest *r = *rest = dc_rest_new(token); if (!r) return;
    char *body; size_t n; dc_user me;
    int e = dc_rest_get(r, "/users/@me", &body, &n);
    if (!e) { e = dc_parse_user(body, n, &me); free(body); }
    pthread_mutex_lock(&g_mu);
    if (epoch != M.epoch) { pthread_mutex_unlock(&g_mu); return; }
    if (e) { M.auth = e == DC_EAUTH ? AUTH_REFUSED : AUTH_OFFLINE; fail(r, e, NULL); pthread_mutex_unlock(&g_mu); return; }
    M.auth = AUTH_OK; M.me = me; M.guilds_st = M.dms_st = ST_LOADING; M.rev++;
    pthread_mutex_unlock(&g_mu);
    phone_log("signed in as a bot (%d-character name)", (int)strlen(me.name));
    {   // the live connection, for this bot (ctx: its epoch)
        dc_gw_cb cb = {gw_state, gw_ready, gw_event}; dc_gw *gw = dc_gw_start(token, &cb, (void *)(uintptr_t)epoch);
        dc_gw_presence(gw, "GTA VI");              // the bot shows as playing it
        pthread_mutex_lock(&g_mu); if (epoch == M.epoch && gw) { g_gw = gw; gw = NULL; } pthread_mutex_unlock(&g_mu);
        dc_gw_stop(gw);
    }

    int ng = load_guilds(r, epoch), nd = dms_load(epoch);
    phone_log("loaded %d servers, %d conversations kept", ng, nd);
    do_cmd(r);
}

static void do_channels(dc_rest *r, snow guild) {
    dc_guild g; snow me; char path[96], *body; size_t n; int found = 0;
    pthread_mutex_lock(&g_mu);
    for (int i = 0; i < M.nguilds; i++) if (M.guilds[i].id == guild) { g = M.guilds[i]; found = 1; }
    me = M.me.id; pthread_mutex_unlock(&g_mu);
    if (!found) return;
    snow *roles = NULL; int nroles = 0;
    if (!g.owner && !(g.perms & DC_PERM_ADMIN)) {   // the bot's roles: for the channels' permission overwrites
        snprintf(path, sizeof path, "/guilds/%llu/members/%llu", (unsigned long long)guild, (unsigned long long)me);
        int em = dc_rest_get(r, path, &body, &n);
        if (!em) { dc_parse_roles(body, n, &roles, &nroles); free(body); }
        else phone_log("the bot's roles in that server aren't known (%s): some channels may be missing", dc_rest_why(r));
    }
    dc_channel *cs = NULL; int nc = 0;
    snprintf(path, sizeof path, "/guilds/%llu/channels", (unsigned long long)guild);
    int e = dc_rest_get(r, path, &body, &n);
    if (!e) { e = dc_parse_channels(body, n, &g, me, roles, nroles, &cs, &nc); free(body); }
    free(roles);
    if (!e) {   // the open threads and forum posts, each under its channel
        snprintf(path, sizeof path, "/guilds/%llu/threads/active", (unsigned long long)guild);
        int et = dc_rest_get(r, path, &body, &n);
        if (!et) { dc_add_threads(body, n, &cs, &nc); free(body); } else phone_log("threads not loaded (%s)", dc_rest_why(r));
    }
    pthread_mutex_lock(&g_mu);
    if (M.guild.id != guild) { pthread_mutex_unlock(&g_mu); free(cs); return; }   // another server was opened meanwhile
    if (e) fail(r, e, &M.chans_st); else { free(M.chans); M.chans = cs; M.nchans = nc; M.chans_st = ST_READY; M.rev++; }
    pthread_mutex_unlock(&g_mu);
}

static void do_messages(dc_rest *r, snow chan, snow before) {
    char path[128], *body; size_t n; dc_msg *ms = NULL; int nm = 0;
    if (before) snprintf(path, sizeof path, "/channels/%llu/messages?limit=%d&before=%llu", (unsigned long long)chan, PAGE_MSGS, (unsigned long long)before);
    else snprintf(path, sizeof path, "/channels/%llu/messages?limit=%d", (unsigned long long)chan, PAGE_MSGS);
    int e = dc_rest_get(r, path, &body, &n);
    if (!e) { e = dc_parse_messages(body, n, &ms, &nm, channel_name, NULL); free(body); }
    pthread_mutex_lock(&g_mu);
    if (M.chan.id != chan) { pthread_mutex_unlock(&g_mu); dc_free_messages(ms, nm); return; }
    if (e) fail(r, e, &M.msgs_st);
    else if (!before) { dc_free_messages(M.msgs, M.nmsgs); M.msgs = ms; M.nmsgs = nm; ms = NULL; M.msgs_more = nm == PAGE_MSGS; M.msgs_st = ST_READY; M.rev++; }
    else {   // older ones: after the ones held
        dc_msg *all = realloc(M.msgs, (size_t)(M.nmsgs + nm + 1) * sizeof *all);
        M.msgs_more = all && nm == PAGE_MSGS;
        if (all) { memcpy(all + M.nmsgs, ms, (size_t)nm * sizeof *ms); M.msgs = all; M.nmsgs += nm; free(ms); ms = NULL; nm = 0; }
        M.msgs_st = ST_READY; M.rev++;
    }
    pthread_mutex_unlock(&g_mu);
    if (ms) dc_free_messages(ms, nm);
}

// The app's webhook in a channel (for "Post as"): the one kept, else one of the app's that the channel has, else a new one
static int hook_for(dc_rest *r, snow chan, dc_hook *out) {
    char path[96], *body = NULL; size_t n = 0; snow me;
    pthread_mutex_lock(&g_mu); me = M.me.id;
    for (int i = 0; i < g_nhooks; i++) if (g_hooks[i].chan == chan) { *out = g_hooks[i].h; pthread_mutex_unlock(&g_mu); return 0; }
    pthread_mutex_unlock(&g_mu);
    snprintf(path, sizeof path, "/channels/%llu/webhooks", (unsigned long long)chan);
    int e = dc_rest_get(r, path, &body, &n), found = -1;
    if (!e && body) found = dc_parse_hook(body, n, me, out);
    free(body); body = NULL;
    if (e) return e;
    if (found) {
        e = dc_rest_post(r, path, "{\"name\":\"Fruitcord\"}", &body, &n);
        if (!e && body) found = dc_parse_hook(body, n, me, out);
        free(body);
        if (e) return e;
        if (found) return DC_EPARSE;
        phone_log("a webhook was made in a channel (for Post as)");
    }
    pthread_mutex_lock(&g_mu);
    if (g_nhooks == 8) memmove(g_hooks, g_hooks + 1, (size_t)--g_nhooks * sizeof g_hooks[0]);
    g_hooks[g_nhooks].chan = chan; g_hooks[g_nhooks].h = *out; g_nhooks++;
    pthread_mutex_unlock(&g_mu);
    return 0;
}
static void do_send(dc_rest *r, snow chan, snow reply_to, const char *text) {
    char *q = json_quote(text), path[360], *body = NULL; size_t n = 0; int e = -1;
    if (!q) return;
    // "Post as": through the app's webhook in the channel (a thread: its channel's), under the owner's name and picture.
    // Not a reply (a webhook can't reply), not in a DM: the bot posts those.
    dc_channel c; char as[81] = "", av[160] = ""; memset(&c, 0, sizeof c);
    pthread_mutex_lock(&g_mu);
    if (M.chan.id == chan) c = M.chan;
    if (g_as.on) { snprintf(as, sizeof as, "%s", g_as.name); snprintf(av, sizeof av, "%s", g_as.avatar); }
    pthread_mutex_unlock(&g_mu);
    if (as[0] && !reply_to && (c.type == DC_CH_TEXT || c.type == DC_CH_NEWS || dc_is_thread(c.type)) && c.id && (c.perms & DC_PERM_WEBHOOKS)) {
        dc_hook h; snow in = dc_is_thread(c.type) ? c.parent : chan; int he = hook_for(r, in, &h);
        if (!he) {
            char *qa = json_quote(as), *req = qa ? malloc(strlen(q) + strlen(qa) + 400) : NULL;
            if (req) {
                int o = sprintf(req, "{\"content\":%s,\"username\":%s,\"allowed_mentions\":{\"parse\":[\"users\"]}", q, qa);
                if (av[0]) o += sprintf(req + o, ",\"avatar_url\":\"%s\"", av);
                sprintf(req + o, "}");
                o = snprintf(path, sizeof path, "/webhooks/%llu/%s?wait=true", (unsigned long long)h.id, h.token);
                if (in != chan) snprintf(path + o, sizeof path - (size_t)o, "&thread_id=%llu", (unsigned long long)chan);
                e = dc_rest_post(r, path, req, &body, &n);
                if (e) { phone_log("posting as you did not work (%s): the bot posts instead", dc_rest_why(r)); free(body); body = NULL; }
            }
            free(qa); free(req);
        } else phone_log("no webhook in this channel (%s): the bot posts instead", dc_strerror(he));
    }
    if (e) {
        uint64_t nonce = 0; net_random(&nonce, sizeof nonce); nonce >>= 1;
        char *req = malloc(strlen(q) + 200);
        if (!req) { free(q); return; }
        int o = sprintf(req, "{\"content\":%s,\"nonce\":\"%llu\",\"enforce_nonce\":true", q, (unsigned long long)nonce);
        if (reply_to) o += sprintf(req + o, ",\"message_reference\":{\"message_id\":\"%llu\"}", (unsigned long long)reply_to);
        sprintf(req + o, "}");
        snprintf(path, sizeof path, "/channels/%llu/messages", (unsigned long long)chan);
        e = dc_rest_post(r, path, req, &body, &n);
        free(req);
    }
    free(q);
    dc_msg m; int have = 0;
    if (!e && body) have = dc_parse_message(body, n, &m, channel_name, NULL) == DC_OK;
    free(body);
    pthread_mutex_lock(&g_mu);
    M.sending = 0;
    if (e) fail(r, e, NULL);
    else if (have && M.chan.id == chan) {
        int dup = 0; for (int i = 0; i < M.nmsgs && i < 8; i++) if (M.msgs[i].id == m.id) dup = 1;   // (the gateway may have brought it already)
        dc_msg *all = dup ? NULL : realloc(M.msgs, (size_t)(M.nmsgs + 1) * sizeof *all);
        if (all) { memmove(all + 1, all, (size_t)M.nmsgs * sizeof *all); all[0] = m; M.msgs = all; M.nmsgs++; have = 0; }
    }
    M.rev++;
    pthread_mutex_unlock(&g_mu);
    if (have) free(m.text);
    phone_log(e ? "send failed" : "message sent");
}

// ---- Send newest camera photo / Send newest screenshot: a picture goes to the open channel as a file. The first is the
// newest photo of the game's own (what the phone's camera app takes), the second the newest of the console's media
// library. One taken in the last two minutes is sent at once; for an older one the status line says how old it is and
// a second press sends it.
const char *g_photo_root = "/user/av_contents/photo";   // <root>/<app>/<title>/<xxx>/<date>_<time>_<n>.jpg (the tests point it elsewhere)
// The game writes each photo of its camera app into its download folder as GA<nnn>_<id>: a header, the tag "JPEG",
// the buffer's size and the picture's length (u32 each), then the JPEG (960 x 536), padding, and JSON / TITL / DESC
// blocks. A second file of the same moment (GA8.., smaller) holds a square cut of it: the larger file is the photo.
const char *g_photo_game_root = "/mnt/sandbox";    // <root>/<title>_000/download0/GA...
static void photo_game(char *best, size_t bn, time_t *best_t, long long *best_size) {
    DIR *d = opendir(g_photo_game_root), *g; struct dirent *e, *f; char dir[300], p[420]; struct stat st;
    if (!d) return;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || !strncmp(e->d_name, "NPXS", 4)) continue;   // (NPXS: the system's own apps)
        snprintf(dir, sizeof dir, "%s/%s/download0", g_photo_game_root, e->d_name);
        if (!(g = opendir(dir))) continue;
        while ((f = readdir(g))) {
            if (strncmp(f->d_name, "GA", 2) || strchr(f->d_name, '.') || (size_t)snprintf(p, sizeof p, "%s/%s", dir, f->d_name) >= sizeof p) continue;
            if (stat(p, &st) || !S_ISREG(st.st_mode) || st.st_size < 1024 || st.st_size > (4 << 20)) continue;
            if (st.st_mtime > *best_t || (st.st_mtime == *best_t && (long long)st.st_size > *best_size)) {
                *best_t = st.st_mtime; *best_size = (long long)st.st_size; snprintf(best, bn, "%s", p); }
        }
        closedir(g);
    }
    closedir(d);
}
// The JPEG inside a game photo file: its place and length (0: not one)
static size_t photo_game_jpeg(const uint8_t *d, size_t n, size_t *len) {
    for (size_t o = 0; o + 16 < n && o < 4096; o++) {
        if (memcmp(d + o, "JPEG", 4)) continue;
        uint32_t cap = (uint32_t)d[o + 4] | (uint32_t)d[o + 5] << 8 | (uint32_t)d[o + 6] << 16 | (uint32_t)d[o + 7] << 24;
        uint32_t l = (uint32_t)d[o + 8] | (uint32_t)d[o + 9] << 8 | (uint32_t)d[o + 10] << 16 | (uint32_t)d[o + 11] << 24;
        if (l >= 4 && l <= cap && o + 12 + (size_t)l <= n && d[o + 12] == 0xff && d[o + 13] == 0xd8) { *len = l; return o + 12; }
    }
    return 0;
}
#define PHOTO_MAX (10u << 20)                      // what Discord takes from a bot
#define PHOTO_FRESH 120
static struct { char path[420]; double at; } g_photo_armed;   // (the worker) the old photo a second press sends
static void photo_walk(const char *dir, int depth, char *best, size_t bn, time_t *best_t, long long *best_size) {
    DIR *d = opendir(dir); struct dirent *e; char p[420]; struct stat st;
    if (!d) return;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' || (size_t)snprintf(p, sizeof p, "%s/%s", dir, e->d_name) >= sizeof p) continue;
        const char *x = strrchr(e->d_name, '.');
        int img = x && (!strcasecmp(x, ".jpg") || !strcasecmp(x, ".jpeg") || !strcasecmp(x, ".png"));
        if (!img && x) continue;                   // (.meta, .dat)
        if (stat(p, &st)) continue;
        if (S_ISDIR(st.st_mode)) { if (depth < 4) photo_walk(p, depth + 1, best, bn, best_t, best_size); }
        else if (img && S_ISREG(st.st_mode) && st.st_mtime >= *best_t) { *best_t = st.st_mtime; *best_size = (long long)st.st_size; snprintf(best, bn, "%s", p); }
    }
    closedir(d);
}
static void photo_note(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    pthread_mutex_lock(&g_mu); vsnprintf(M.err, sizeof M.err, fmt, ap); M.sending = 0; M.rev++; pthread_mutex_unlock(&g_mu);
    va_end(ap);
}
// The newest picture of one kind (game: the game camera's, else the media library's). 1: found
static int photo_find(int game, char *path, size_t pn, time_t *t, long long *size) {
    path[0] = 0; *t = 0; *size = 0;
    if (game) photo_game(path, pn, t, size); else photo_walk(g_photo_root, 0, path, pn, t, size);
    return path[0] != 0;
}
// A picture file to a channel, as a message. 0: sent (*body: the message, *sent: the bytes), a DC_E, 1: the file could
// not be read, 2: it is not one of the game's photos
static int photo_upload(dc_rest *r, snow chan, const char *path, long long size, int game, char **body, size_t *n, size_t *sent) {
    char url[96]; FILE *f = fopen(path, "rb"); char *data = f ? malloc((size_t)size + 1) : NULL;
    size_t got = data ? fread(data, 1, (size_t)size, f) : 0;
    if (f) fclose(f);
    if (!data || got != (size_t)size || !got) { free(data); return 1; }
    const char *x = strrchr(path, '.'); int png = !game && x && !strcasecmp(x, ".png");
    const char *send = data;
    if (game) {                                    // the JPEG inside the game's file
        size_t at = photo_game_jpeg((const uint8_t *)data, got, &got);
        if (!at) { free(data); return 2; }
        send = data + at;
    }
    snprintf(url, sizeof url, "/channels/%llu/messages", (unsigned long long)chan);
    int e = dc_rest_upload(r, url, png ? "photo.png" : "photo.jpg", png ? "image/png" : "image/jpeg", send, got, body, n);
    free(data); *sent = got; return e;
}
static void do_photo(dc_rest *r, snow chan, int game) {
    char path[420] = "", age[40], *body = NULL; time_t t = 0; long long size = 0; size_t n = 0;
    const char *kind = game ? "camera photo" : "screenshot";
    if (!photo_find(game, path, sizeof path, &t, &size)) {
        phone_log("photo: no %s found", kind); photo_note(game ? "No photo from the game's camera yet" : "No screenshot on the console yet"); return; }
    long old = (long)(time(NULL) - t); if (old < 0) old = 0;
    if (old < 120) snprintf(age, sizeof age, "%ld s", old); else if (old < 7200) snprintf(age, sizeof age, "%ld min", old / 60);
    else if (old < 172800) snprintf(age, sizeof age, "%ld hours", old / 3600); else snprintf(age, sizeof age, "%ld days", old / 86400);
    phone_log("photo: newest %s is %lld bytes, %ld s old", kind, size, old);
    if (size > (long long)PHOTO_MAX) { photo_note("The newest %s is too big for Discord (%lld MB, 10 at most)", kind, size >> 20); return; }
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); double now = (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
    if (old > PHOTO_FRESH && !(now - g_photo_armed.at < 20 && !strcmp(g_photo_armed.path, path))) {
        snprintf(g_photo_armed.path, sizeof g_photo_armed.path, "%s", path); g_photo_armed.at = now;
        photo_note("The newest %s is %s old. Press again to send it", kind, age); return;
    }
    g_photo_armed.path[0] = 0;
    pthread_mutex_lock(&g_mu); M.sending = 1; M.err[0] = 0; M.rev++; pthread_mutex_unlock(&g_mu);
    size_t got = 0; int e = photo_upload(r, chan, path, size, game, &body, &n, &got);
    if (e == 1) { phone_log("photo: could not be read"); photo_note("The picture could not be read"); return; }
    if (e == 2) { phone_log("photo: not a game photo file"); photo_note("The game's photo could not be read"); return; }
    dc_msg m; int have = 0;
    if (!e && body) have = dc_parse_message(body, n, &m, channel_name, NULL) == DC_OK;
    free(body);
    pthread_mutex_lock(&g_mu);
    M.sending = 0;
    if (e == DC_EFORBIDDEN) { snprintf(M.err, sizeof M.err, "The bot may not attach files here"); phone_log("failed: photo not allowed (%s)", dc_rest_why(r)); }
    else if (e) fail(r, e, NULL);
    else {
        snprintf(M.err, sizeof M.err, "%s sent", game ? "Camera photo" : "Screenshot");
        if (have && M.chan.id == chan) {
            int dup = 0; for (int i = 0; i < M.nmsgs && i < 8; i++) if (M.msgs[i].id == m.id) dup = 1;   // (the gateway may have brought it already)
            dc_msg *all = dup ? NULL : realloc(M.msgs, (size_t)(M.nmsgs + 1) * sizeof *all);
            if (all) { memmove(all + 1, all, (size_t)M.nmsgs * sizeof *all); all[0] = m; M.msgs = all; M.nmsgs++; have = 0; }
        }
    }
    M.rev++;
    pthread_mutex_unlock(&g_mu);
    if (have) free(m.text);
    if (!e) phone_log("%s sent (%zu bytes)", kind, got);
}

// ---- the game camera's photos share themselves: every few seconds the worker looks for a photo newer than the last
static void do_share(dc_rest *r) {
    char path[420], where[44], *body = NULL; time_t t = 0, seen; long long size = 0; size_t n = 0, got = 0; snow chan;
    pthread_mutex_lock(&g_mu); chan = g_share.chan; seen = g_share.seen; snprintf(where, sizeof where, "%s", g_share.name); pthread_mutex_unlock(&g_mu);
    if (chan && photo_find(1, path, sizeof path, &t, &size) && t > seen && time(NULL) - t >= 2 && size <= (long long)PHOTO_MAX) {   // (2 s: the game is done writing it)
        int e = photo_upload(r, chan, path, size, 1, &body, &n, &got);
        free(body);
        pthread_mutex_lock(&g_mu);
        if (g_share.chan == chan) g_share.seen = t;                       // (one try a photo)
        if (!e) { char line[100]; snprintf(line, sizeof line, "Camera photo shared to %s", where); toast_add(1, 1, "Fruitcord", "", line, time(NULL), 0); }
        pthread_mutex_unlock(&g_mu);
        if (e) phone_log("auto-share: photo not sent (%s)", e < 0 ? dc_rest_why(r) : "not readable"); else phone_log("auto-share: camera photo sent (%zu bytes)", got);
    }
    g_share.busy = 0;
}

// ---- voice: the soundboard
static void do_sounds(dc_rest *r, snow guild) {
    char path[96], *body; size_t n; dc_sound *a = NULL, *b = NULL; int na = 0, nb = 0;
    snprintf(path, sizeof path, "/guilds/%llu/soundboard-sounds", (unsigned long long)guild);
    int e1 = dc_rest_get(r, path, &body, &n); if (!e1) { dc_parse_sounds(body, n, &a, &na); free(body); }
    int e2 = dc_rest_get(r, "/soundboard-default-sounds", &body, &n); if (!e2) { dc_parse_sounds(body, n, &b, &nb); free(body); }
    dc_sound *all = malloc((size_t)(na + nb + 1) * sizeof *all);
    if (all) { for (int i = 0; i < na; i++) { all[i] = a[i]; all[i].guild = guild; } for (int i = 0; i < nb; i++) { all[na + i] = b[i]; all[na + i].guild = 0; } }
    free(a); free(b);
    pthread_mutex_lock(&g_mu);
    free(g_sounds); g_sounds = all; g_nsounds = all ? na + nb : 0;
    if (e1 && e2) fail(r, e1, &g_sounds_st); else { g_sounds_st = ST_READY; M.rev++; }
    pthread_mutex_unlock(&g_mu);
    phone_log("soundboard: %d of the server's, %d of Discord's", na, nb);
}
static void do_sound(dc_rest *r, snow chan, snow sound) {
    char path[96], req[80];
    snprintf(path, sizeof path, "/channels/%llu/send-soundboard-sound", (unsigned long long)chan);
    snprintf(req, sizeof req, "{\"sound_id\":\"%llu\"}", (unsigned long long)sound);
    int e = dc_rest_post(r, path, req, NULL, NULL);
    pthread_mutex_lock(&g_mu);
    if (e == DC_EFORBIDDEN) { snprintf(M.err, sizeof M.err, "The bot may not use the soundboard here"); M.rev++; } else if (e) fail(r, e, NULL); else { snprintf(M.err, sizeof M.err, "Played"); M.rev++; }
    pthread_mutex_unlock(&g_mu);
    if (e) phone_log("sound not played (%s)", dc_rest_why(r)); else phone_log("sound played");
}

// ---- messages: a reaction, an edit, a delete
static void do_react(dc_rest *r, snow chan, snow msg, const char *emoji) {
    char path[220], enc[100] = "", name[20]; size_t o = 0;
    for (const unsigned char *c = (const unsigned char *)emoji; *c && o + 4 < sizeof enc; c++) o += (size_t)sprintf(enc + o, "%%%02X", *c);
    snprintf(path, sizeof path, "/channels/%llu/messages/%llu/reactions/%s/@me", (unsigned long long)chan, (unsigned long long)msg, enc);
    int e = dc_rest_send(r, "PUT", path, NULL, NULL, NULL);
    dc_emoji_name(name, sizeof name, emoji, 0);
    pthread_mutex_lock(&g_mu);
    if (e == DC_EFORBIDDEN) { snprintf(M.err, sizeof M.err, "The bot may not react here"); phone_log("failed: reaction not allowed (%s)", dc_rest_why(r)); }
    else if (e) fail(r, e, NULL);
    else {
        for (int i = 0; M.chan.id == chan && i < M.nmsgs; i++) if (M.msgs[i].id == msg) {
            int had = 0; for (int k = 0; k < M.msgs[i].nreact; k++) if (M.msgs[i].react[k].me && !strcmp(M.msgs[i].react[k].name, name)) had = 1;
            if (!had) react_bump(&M.msgs[i], name, 1, 1);
            break;
        }
        snprintf(M.err, sizeof M.err, "Reacted: %s", name);
    }
    M.rev++;
    pthread_mutex_unlock(&g_mu);
}
static void do_edit(dc_rest *r, snow chan, snow msg, const char *text) {   // text NULL: delete it
    dc_channel c; snow webhook = 0; dc_hook h; int hooked = 0, o; char path[400], *body = NULL; size_t n = 0; memset(&c, 0, sizeof c);
    pthread_mutex_lock(&g_mu);
    if (M.chan.id == chan) { c = M.chan; for (int i = 0; i < M.nmsgs; i++) if (M.msgs[i].id == msg) webhook = M.msgs[i].webhook; }
    for (int i = 0; webhook && i < g_nhooks; i++) if (g_hooks[i].h.id == webhook) { h = g_hooks[i].h; hooked = 1; }
    pthread_mutex_unlock(&g_mu);
    if (hooked) {   // what "Post as" sent: by its webhook
        o = snprintf(path, sizeof path, "/webhooks/%llu/%s/messages/%llu", (unsigned long long)h.id, h.token, (unsigned long long)msg);
        if (dc_is_thread(c.type)) snprintf(path + o, sizeof path - (size_t)o, "?thread_id=%llu", (unsigned long long)chan);
    } else snprintf(path, sizeof path, "/channels/%llu/messages/%llu", (unsigned long long)chan, (unsigned long long)msg);
    int e;
    if (text) {
        char *q = json_quote(text), *req = q ? malloc(strlen(q) + 40) : NULL;
        if (!req) { free(q); return; }
        sprintf(req, "{\"content\":%s}", q);
        e = dc_rest_send(r, "PATCH", path, req, &body, &n);
        free(req); free(q);
    } else e = dc_rest_send(r, "DELETE", path, NULL, NULL, NULL);
    dc_msg m; int have = 0;
    if (!e && text && body) have = dc_parse_message(body, n, &m, channel_name, NULL) == DC_OK;
    free(body);
    pthread_mutex_lock(&g_mu);
    M.sending = 0;
    if (e == DC_EFORBIDDEN) snprintf(M.err, sizeof M.err, "The bot may not change that message"); else if (e) fail(r, e, NULL);
    else {
        for (int i = 0; M.chan.id == chan && i < M.nmsgs; i++) if (M.msgs[i].id == msg) {
            if (!text) { free(M.msgs[i].text); memmove(M.msgs + i, M.msgs + i + 1, (size_t)(M.nmsgs - i - 1) * sizeof M.msgs[0]); M.nmsgs--; }
            else if (have) {
                if (!m.nreact) { memcpy(m.react, M.msgs[i].react, sizeof m.react); m.nreact = M.msgs[i].nreact; }
                free(M.msgs[i].text); M.msgs[i] = m; have = 0;
            }
            break;
        }
        snprintf(M.err, sizeof M.err, text ? "Edited" : "Message deleted");
    }
    M.rev++;
    pthread_mutex_unlock(&g_mu);
    if (have) free(m.text);
    phone_log(e ? "message not %s" : "message %s", text ? "edited" : "deleted");
}

// ---- people: find someone in the open server by name, and open the conversation with them
static void do_find(dc_rest *r, snow guild, const char *text) {
    char path[420], enc[200] = "", *body; size_t n, o = 0; dc_member *ms = NULL; int nm = 0;
    for (const unsigned char *c = (const unsigned char *)text; *c && o + 4 < sizeof enc; c++) {
        if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9')) enc[o++] = (char)*c; else o += (size_t)sprintf(enc + o, "%%%02X", *c);
    }
    enc[o] = 0;
    snprintf(path, sizeof path, "/guilds/%llu/members/search?query=%s&limit=%d", (unsigned long long)guild, enc, ROWS);
    int e = dc_rest_get(r, path, &body, &n);
    if (!e) { e = dc_parse_members(body, n, &ms, &nm); free(body); }
    pthread_mutex_lock(&g_mu);
    free(g_members); g_members = ms; g_nmembers = e ? 0 : nm;
    if (e) fail(r, e, &g_members_st); else { g_members_st = ST_READY; M.rev++; }
    pthread_mutex_unlock(&g_mu);
    phone_log("people found: %d", e ? 0 : nm);
}
static void do_messages(dc_rest *r, snow chan, snow before);
static void do_opendm(dc_rest *r, snow user, const char *name) {
    char req[80], *body = NULL; size_t n = 0; dc_channel c, *ds = NULL; int nd = 0, added = 0;
    memset(&c, 0, sizeof c);
    snprintf(req, sizeof req, "{\"recipient_id\":\"%llu\"}", (unsigned long long)user);
    int e = dc_rest_post(r, "/users/@me/channels", req, &body, &n);
    if (!e && body) {
        char *arr = malloc(n + 3);
        if (arr) { arr[0] = '['; memcpy(arr + 1, body, n); arr[n + 1] = ']'; arr[n + 2] = 0; if (!dc_parse_dms(arr, n + 2, &ds, &nd) && nd == 1) c = ds[0]; free(arr); free(ds); }
    }
    free(body);
    if (!e && !c.id) e = DC_EPARSE;
    if (!e && (!c.name[0] || !strcmp(c.name, "Unnamed")) && name[0]) snprintf(c.name, sizeof c.name, "%s", name);
    pthread_mutex_lock(&g_mu);
    if (e) { if (e == DC_EFORBIDDEN) { snprintf(M.err, sizeof M.err, "Discord won't let the bot message them"); M.rev++; } else fail(r, e, NULL); pthread_mutex_unlock(&g_mu); return; }
    int known = 0; for (int i = 0; i < M.ndms; i++) if (M.dms[i].id == c.id) known = 1;
    dc_channel *all = known ? NULL : realloc(M.dms, (size_t)(M.ndms + 1) * sizeof *all);
    if (all) { memmove(all + 1, all, (size_t)M.ndms * sizeof *all); all[0] = c; M.dms = all; M.ndms++; M.dms_st = ST_READY; added = 1; }
    open_channel(&c); g_dm_open = 1; M.rev++;
    pthread_mutex_unlock(&g_mu);
    if (added) dms_save();
    g_goto = PG_MESSAGES;
    do_messages(r, c.id, 0);
}
// "Post as": the owner's name and picture, by the user id they gave when signing in
static void do_who(dc_rest *r) {
    char path[64], *body = NULL, name[81] = "", av[160] = ""; size_t n = 0; snow you;
    pthread_mutex_lock(&g_mu); you = g_you; pthread_mutex_unlock(&g_mu);
    if (!you) return;
    snprintf(path, sizeof path, "/users/%llu", (unsigned long long)you);
    int e = dc_rest_get(r, path, &body, &n);
    if (!e && body) e = dc_parse_person(body, n, NULL, name, sizeof name, av, sizeof av);
    free(body);
    pthread_mutex_lock(&g_mu);
    if (e || !name[0]) { g_as.on = 0; snprintf(M.err, sizeof M.err, "Your Discord name could not be read"); }
    else { g_as.on = 1; snprintf(g_as.name, sizeof g_as.name, "%s", name); snprintf(g_as.avatar, sizeof g_as.avatar, "%s", av); M.err[0] = 0; }
    M.rev++;
    pthread_mutex_unlock(&g_mu);
    as_save();
}

// ---- a message's picture, for the phone's screen
static void do_pic(snow chan, snow msg) {
    char url[480] = "", why[120] = ""; int w = 0, h = 0;
    pthread_mutex_lock(&g_mu);
    for (int i = 0; M.chan.id == chan && i < M.nmsgs; i++) if (M.msgs[i].id == msg) { snprintf(url, sizeof url, "%s", M.msgs[i].pic); w = M.msgs[i].pic_w; h = M.msgs[i].pic_h; }
    pthread_mutex_unlock(&g_mu);
    uint8_t *buf = malloc(DC_PIC_BYTES);
    int e = !buf ? DC_ENOMEM : !url[0] ? DC_EPARSE : dc_pic_load(url, w, h, buf, why, sizeof why);
    pthread_mutex_lock(&g_mu);
    if (g_pic_for == msg) {
        if (!e) { memcpy(g_pic_data, buf, DC_PIC_BYTES); g_pic_st = ST_READY; g_pic_due = 1; M.err[0] = 0; }
        else { g_pic_st = ST_FAILED; snprintf(M.err, sizeof M.err, "%s", e == DC_ETOOBIG ? "This picture is too large for the phone" : e == DC_ENET ? "The picture could not be fetched" : "The phone can't show this kind of picture"); }
        M.rev++;
    }
    pthread_mutex_unlock(&g_mu);
    free(buf);
    if (e) phone_log("picture not shown (%s)", why[0] ? why : dc_strerror(e)); else phone_log("picture shown (%d x %d)", w, h);
}

// ---- /toast: a command the bot's servers get. Somebody uses it in Discord, the text shows as a toast in the game.
static void do_cmd(dc_rest *r) {   // registered once for a bot (cmd.txt remembers)
    char mark[40], have[40] = "", path[96]; snow me;
    pthread_mutex_lock(&g_mu); me = M.me.id; pthread_mutex_unlock(&g_mu);
    snprintf(mark, sizeof mark, "%llu 1", (unsigned long long)me);
    if (file_read("cmd.txt", have, sizeof have) && !strncmp(have, mark, strlen(mark))) return;
    snprintf(path, sizeof path, "/applications/%llu/commands", (unsigned long long)me);
    int e = dc_rest_post(r, path, "{\"name\":\"toast\",\"type\":1,\"description\":\"Show a message on the phone in GTA VI\","
                                  "\"options\":[{\"type\":3,\"name\":\"message\",\"description\":\"What to show\",\"required\":true,\"max_length\":200}]}", NULL, NULL);
    if (e) phone_log("the /toast command was not registered (%s)", dc_rest_why(r)); else { file_save("cmd.txt", mark); phone_log("the /toast command is registered"); }
}
static void do_ack(dc_rest *r, snow id, int shown, const char *token) {   // the answer only the one who used it sees
    char path[400]; snprintf(path, sizeof path, "/interactions/%llu/%s/callback", (unsigned long long)id, token);
    int e = dc_rest_post(r, path, shown ? "{\"type\":4,\"data\":{\"content\":\"Shown on the phone in GTA VI.\",\"flags\":64}}"
                                        : "{\"type\":4,\"data\":{\"content\":\"Fruitcord doesn't know that command.\",\"flags\":64}}", NULL, NULL);
    if (e) phone_log("command not answered (%s)", dc_rest_why(r));
}

// The "probe" trigger: what Discord answers for the first few servers, in numbers (no names, no text), for the log
static void do_probe(dc_rest *r) {
    dc_guild g[6]; int ng = 0; snow me; char path[96], *body; size_t n;
    pthread_mutex_lock(&g_mu); for (int i = 0; i < M.nguilds && ng < 6; i++) g[ng++] = M.guilds[i]; me = M.me.id; pthread_mutex_unlock(&g_mu);
    for (int i = 0; i < ng; i++) {
        snow *roles = NULL; int nroles = 0, em, ec, total = 0, text = 0, nc = 0; dc_channel *cs = NULL;
        snprintf(path, sizeof path, "/guilds/%llu/members/%llu", (unsigned long long)g[i].id, (unsigned long long)me);
        em = dc_rest_get(r, path, &body, &n);
        if (!em) { dc_parse_roles(body, n, &roles, &nroles); free(body); }
        snprintf(path, sizeof path, "/guilds/%llu/channels", (unsigned long long)g[i].id);
        ec = dc_rest_get(r, path, &body, &n);
        if (!ec) { dc_count_channels(body, n, &total, &text); dc_parse_channels(body, n, &g[i], me, roles, nroles, &cs, &nc); free(body); }
        phone_log("probe %d: perms %llx, owner %d, member %d, %d roles, channels %d (%s): %d in all, %d text, %d shown",
                  i, (unsigned long long)g[i].perms, g[i].owner, em, nroles, ec, ec ? dc_rest_why(r) : "", total, text, nc);
        free(roles); free(cs);
    }
}

static void *worker(void *arg) {
    (void)arg; dc_rest *rest = NULL;
    for (;;) {
        pthread_mutex_lock(&g_jmu);
        while (!g_jobs) pthread_cond_wait(&g_jcv, &g_jmu);
        job *j = g_jobs; g_jobs = j->next; if (!g_jobs) g_jtail = &g_jobs;
        pthread_mutex_unlock(&g_jmu);
        if (j->type == J_LOGIN) do_login(&rest);
        else if (rest) {
            if (j->type == J_CHANNELS) do_channels(rest, j->a);
            else if (j->type == J_MESSAGES) do_messages(rest, j->a, 0);
            else if (j->type == J_OLDER) do_messages(rest, j->a, j->b);
            else if (j->type == J_GUILDS) { pthread_mutex_lock(&g_mu); unsigned ep = M.epoch; pthread_mutex_unlock(&g_mu); load_guilds(rest, ep); }
            else if (j->type == J_DM) do_dm(rest, j->a, j->text ? j->text : "");
            else if (j->type == J_PROBE) do_probe(rest);
            else if (j->type == J_VOICE) do_voice();
            else if (j->type == J_MIC) do_mic_test();
            else if (j->type == J_SEND) do_send(rest, j->a, j->b, j->text ? j->text : "");
            else if (j->type == J_PHOTO) do_photo(rest, j->a, (int)j->b);
            else if (j->type == J_SHARE) do_share(rest);
            else if (j->type == J_SOUNDS) do_sounds(rest, j->a);
            else if (j->type == J_SOUND) do_sound(rest, j->a, j->b);
            else if (j->type == J_REACT) do_react(rest, j->a, j->b, j->text ? j->text : "");
            else if (j->type == J_EDIT) do_edit(rest, j->a, j->b, j->text ? j->text : "");
            else if (j->type == J_DELETE) do_edit(rest, j->a, j->b, NULL);
            else if (j->type == J_FIND) do_find(rest, j->a, j->text ? j->text : "");
            else if (j->type == J_OPENDM) do_opendm(rest, j->a, j->text ? j->text : "");
            else if (j->type == J_WHO) do_who(rest);
            else if (j->type == J_ACK) do_ack(rest, j->a, (int)j->b, j->text ? j->text : "");
            else if (j->type == J_PIC) do_pic(j->a, j->b);
        }
        if (j->type == J_SHARE) g_share.busy = 0;   // (also when nobody is signed in)
        {
        }
        free(j->text); free(j);
    }
    return NULL;
}

// ---- the screen (main loop only)
enum { R_NONE, R_GUILD, R_DM, R_CHANNEL, R_MSG, R_ACT, R_SOUND, R_QUICK, R_EMOJI, R_MEMBER, R_VMEMBER };
enum { A_MUTE, A_GATE, A_SOUNDS, A_LEAVE, A_FIND, A_VOL, A_DEAF, A_DM, A_VOICE, A_POSTAS, A_SHARE, A_RETRY, A_SIGNOUT };   // R_ACT rows: what Cross does
static struct { int kind, idx, hot; char title[64], sub[72]; } g_rows[ROWS];   // (three of them fit a text's 511 bytes)
static int g_page, g_off[PG_COUNT], g_redraw = 1;   // g_off: the first item of the window a list page shows
static snow g_sel;             // the message open on the Message page
static int g_want_off;         // Messages: the window to move to once the older messages asked for are in
static unsigned g_drawn_rev = ~0u;
static snow g_reply_to;
static double g_retry_at, g_aged_at;
static int g_sample;           // the "sample" trigger: made-up rows on the list pages
static int g_setup_on; static char g_setup_url[100], g_setup_code[8];   // the sign-in page (setup/setup.c): up while Settings shows and nobody is signed in

// ---- what's new since the app started, toasts (g_mu held). A bot has no read marks at Discord: the app keeps count
static dc_unread *unread_find(snow chan) { for (int i = 0; i < g_nunread; i++) if (g_unread[i].chan == chan) return &g_unread[i]; return NULL; }
static int unread_of(snow chan) { dc_unread *u = unread_find(chan); return u ? u->mentions : 0; }
static int unread_guild(snow guild) { int n = 0; for (int i = 0; i < g_nunread; i++) if (g_unread[i].guild == guild) n += g_unread[i].mentions; return n; }
static void unread_add(snow chan, snow guild, int n) {
    dc_unread *u = unread_find(chan);
    if (u) { u->mentions += n; return; }
    if (g_nunread == g_unread_cap) { int nc = g_unread_cap ? g_unread_cap * 2 : 16; dc_unread *nv = realloc(g_unread, (size_t)nc * sizeof *nv); if (!nv) return; g_unread = nv; g_unread_cap = nc; }
    g_unread[g_nunread++] = (dc_unread){chan, guild, n};
}
static void unread_clear(snow chan) { dc_unread *u = unread_find(chan); if (u) *u = g_unread[--g_nunread]; }
static const dc_chanref *chan_ref(snow id) { for (int i = 0; i < R.nchans; i++) if (R.chans[i].id == id) return &R.chans[i]; return NULL; }
static void toast_add(snow chan, int count, const char *who, const char *where, const char *line, time_t at, int front) {
    toast *t = NULL;
    for (int i = 0; i < g_ntoasts; i++) if (g_toasts[i].chan == chan) t = &g_toasts[i];
    if (t) { t->count += count; if (front) return; }   // a burst in one channel is one toast (front: an older one back in line)
    else {
        if (g_ntoasts == TOASTS) memmove(g_toasts, g_toasts + 1, (size_t)--g_ntoasts * sizeof g_toasts[0]);   // (the oldest gives way)
        if (front) { memmove(g_toasts + 1, g_toasts, (size_t)g_ntoasts * sizeof g_toasts[0]); t = &g_toasts[0]; } else t = &g_toasts[g_ntoasts];
        g_ntoasts++; memset(t, 0, sizeof *t); t->chan = chan; t->count = count;
    }
    snprintf(t->who, sizeof t->who, "%s", who); snprintf(t->where, sizeof t->where, "%s", where); snprintf(t->line, sizeof t->line, "%s", line); t->at = at;
}
static void nap_ms(int ms) { struct timespec ts = {ms / 1000, (ms % 1000) * 1000000L}; nanosleep(&ts, NULL); }
// Its own thread: phone_toast() waits for the host's answer (seconds when the host is gone)
static void *toaster(void *arg) {
    (void)arg;
    for (;;) {
        nap_ms(100);
        toast t; int have = 0;
        pthread_mutex_lock(&g_mu);
        if (g_ntoasts) { t = g_toasts[0]; memmove(g_toasts, g_toasts + 1, (size_t)--g_ntoasts * sizeof g_toasts[0]); have = 1; }
        pthread_mutex_unlock(&g_mu);
        if (!have || time(NULL) - t.at > 60) continue;   // (a minute late is too late)
        char title[128], body[256];
        if (!t.where[0]) { if (t.count > 1) snprintf(title, sizeof title, "%s (%d new)", t.who, t.count); else snprintf(title, sizeof title, "%s", t.who); snprintf(body, sizeof body, "%s", t.line); }
        else if (t.count > 1) { snprintf(title, sizeof title, "#%s (%d mentions)", t.where, t.count); snprintf(body, sizeof body, "%s: %s", t.who, t.line); }
        else { snprintf(title, sizeof title, "%s in #%s", t.who, t.where); snprintf(body, sizeof body, "%s", t.line); }
        int r = phone_toast(title, body);
        if (r == PHONE_TOAST_LIMITED || r == PHONE_TOAST_BUSY) {   // another one is up: back in line
            pthread_mutex_lock(&g_mu); toast_add(t.chan, t.count, t.who, t.where, t.line, t.at, 1); pthread_mutex_unlock(&g_mu);
            nap_ms(600);
        } else if (r) phone_log("toast not shown (%d)", r);
        else nap_ms(2000);
    }
    return NULL;
}

// ---- the gateway's callbacks (its thread). ctx: the epoch of the bot it was started for
// ---- voice: one channel at a time. The main gateway is asked to move the bot there (dc_gw_voice) and answers with a
// session id (VOICE_STATE_UPDATE) and a voice server (VOICE_SERVER_UPDATE); the worker starts voice/voice.c with them.
static struct {                                    // (g_mu)
    vc *v; snow guild, chan; char name[DC_NAME];   // chan 0: not in a voice channel (v may still be ending)
    char session[100], token[160], endpoint[320];
    int state, ended, fresh;                       // state: VC_*; fresh: session and server are new, (re)connect
    int mute, gate;                                // the microphone: off; open only over this loudness (0: always)
    // a lost connection: the bot leaves the channel and joins again. rejoin: 1 waiting to leave, 2 left (waiting for
    // Discord to say so), 3 asked to join again; retry_at: when the step is due or given up; retries: tries in a row
    int lost, rejoin, retries; double retry_at, live_at;
    unsigned gen;                                  // the connection that counts (older ones' reports are dropped)
    char why[120]; int why_page;                   // how the last one ended, for the status line of the page it happened on
} V;
static atomic_int g_audio;                         // the phone host's sound stream (the main loop opens and closes it)
static void v_state(void *ctx, int st, const char *why) {
    pthread_mutex_lock(&g_mu);
    if ((unsigned)(uintptr_t)ctx != V.gen) { pthread_mutex_unlock(&g_mu); return; }
    if (st == VC_LOST) { V.lost = 1; V.state = VC_CONNECTING; snprintf(V.why, sizeof V.why, "%s", why); V.why_page = g_page; }
    else {
        V.state = st;
        if (st == VC_ENDED) { V.ended = 1; snprintf(V.why, sizeof V.why, "%s", why); V.why_page = g_page; }
        if (st == VC_LIVE) { V.rejoin = 0; V.live_at = mono_now(); V.why[0] = 0; }
    }
    M.rev++;
    pthread_mutex_unlock(&g_mu);
    if (st == VC_ENDED || st == VC_LOST) enqueue(J_VOICE, 0, 0, NULL);
}
static void v_log(void *ctx, const char *line) { (void)ctx; phone_log("%s", line); }
static void v_play(void *ctx, const int16_t *pcm, unsigned frames) { (void)ctx; int h = g_audio; if (h > 0) phone_audio_write(h, pcm, frames); }
static int v_mic(void *ctx, int16_t *pcm, int *rate) { (void)ctx; return mic_read(pcm, rate); }
static void m_log(const char *line) { phone_log("%s", line); }
static void voice_leave(const char *why) {         // (g_mu held)
    if (!V.chan && !V.v) return;
    if (V.chan && g_gw) dc_gw_voice(g_gw, V.guild, 0, 0);
    V.chan = 0; V.fresh = 0; V.ended = 0; V.lost = V.rejoin = V.retries = 0; V.gen++; V.session[0] = V.token[0] = V.endpoint[0] = 0; snprintf(V.why, sizeof V.why, "%s", why); V.why_page = g_page; M.rev++;
    enqueue(J_VOICE, 0, 0, NULL);
}
static void voice_join(snow guild, const dc_channel *c) {   // (g_mu held) Cross on a voice channel: in, or out again
    if (V.chan == c->id || !g_gw) return;
    V.guild = guild; V.chan = c->id; snprintf(V.name, sizeof V.name, "%s", c->name);
    V.session[0] = V.token[0] = V.endpoint[0] = 0; V.fresh = 0; V.ended = 0; V.lost = V.rejoin = V.retries = 0; V.gen++; V.why[0] = 0; V.state = VC_CONNECTING; M.rev++;
    dc_gw_voice(g_gw, guild, c->id, V.mute);
    enqueue(J_VOICE, 0, 0, NULL);                  // (ends a connection to another channel)
    phone_log("voice: asking to join a channel");
}
static void voice_event(unsigned epoch, int server, const char *d, size_t n) {   // the gateway's two answers
    char session[100] = "", token[160] = "", endpoint[320] = "", k[24]; snow guild = 0, chan = 0, user = 0;
    js j; js_init(&j, d, n);
    if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
        if (!strcmp(k, "guild_id")) guild = js_id(&j); else if (!strcmp(k, "channel_id")) chan = js_id(&j);
        else if (!strcmp(k, "user_id")) user = js_id(&j); else if (!strcmp(k, "session_id")) js_str(&j, session, sizeof session);
        else if (!strcmp(k, "token")) js_str(&j, token, sizeof token); else if (!strcmp(k, "endpoint")) js_str(&j, endpoint, sizeof endpoint);
        else js_skip(&j);
    }
    pthread_mutex_lock(&g_mu);
    if (epoch == M.epoch && guild == V.guild && V.chan) {
        if (!server) {
            if (user != M.me.id) { pthread_mutex_unlock(&g_mu); return; }
            if (!chan && V.rejoin == 2) { if (g_gw) dc_gw_voice(g_gw, V.guild, V.chan, V.mute); V.rejoin = 3; V.retry_at = mono_now() + 15; }   // out: now in again
            else if (!chan && V.rejoin == 3) ;         // (the same leave told twice)
            else if (!chan) { V.chan = 0; V.gen++; V.ended = 0; V.rejoin = 0; snprintf(V.why, sizeof V.why, "disconnected from the channel"); V.why_page = g_page; enqueue(J_VOICE, 0, 0, NULL); }
            else {
                if (chan != V.chan) {                  // moved to another channel by somebody
                    const dc_chanref *cr = chan_ref(chan); V.chan = chan; snprintf(V.name, sizeof V.name, "%s", cr ? cr->name : "Voice"); V.token[0] = V.endpoint[0] = 0;
                }
                snprintf(V.session, sizeof V.session, "%s", session);
            }
        } else if (token[0] && endpoint[0]) { snprintf(V.token, sizeof V.token, "%s", token); snprintf(V.endpoint, sizeof V.endpoint, "%s", endpoint); }
        if (V.chan && V.session[0] && V.token[0] && V.endpoint[0] && (server || !V.v)) { V.fresh = 1; enqueue(J_VOICE, 0, 0, NULL); }
        M.rev++;
    }
    pthread_mutex_unlock(&g_mu);
}
static void do_voice(void) {                       // (the worker) end what is over, start what is due
    vc *old = NULL; vc_join j; int start = 0; unsigned gen = 0;
    pthread_mutex_lock(&g_mu);
    int ended = V.ended, lost = V.lost, again = 0; V.ended = V.lost = 0;
    if (V.v && (ended || lost || !V.chan || V.fresh)) { old = V.v; V.v = NULL; }
    if (lost && V.chan && !V.fresh && V.rejoin < 2) {   // the connection failed: out of the channel and in again, a few times
        static const int WAIT[5] = {1, 2, 4, 8, 15};
        if (V.live_at && mono_now() - V.live_at > 30) V.retries = 0;
        if (V.retries < 5) { V.rejoin = 1; V.retry_at = mono_now() + WAIT[V.retries] * g_voice_retry_ms / 1000.0; again = ++V.retries; V.state = VC_CONNECTING; V.live_at = 0; }
        else ended = 1;
    }
    if (ended && V.chan && !V.fresh) { if (g_gw) dc_gw_voice(g_gw, V.guild, 0, 0); V.chan = 0; V.rejoin = 0; }   // it ended by itself: out of the channel
    if (!V.v && V.chan && V.fresh && V.session[0] && V.token[0] && V.endpoint[0]) {
        memset(&j, 0, sizeof j); snprintf(j.endpoint, sizeof j.endpoint, "%s", V.endpoint); snprintf(j.token, sizeof j.token, "%s", V.token);
        snprintf(j.session, sizeof j.session, "%s", V.session); j.guild = V.guild; j.channel = V.chan; j.user = M.me.id;
        V.fresh = 0; V.state = VC_CONNECTING; start = 1; gen = ++V.gen;
    }
    M.rev++;
    pthread_mutex_unlock(&g_mu);
    if (old) vc_stop(old);
    if (again) phone_log("voice: connection lost, joining again (try %d)", again);
    if (!start) return;
    char p[300]; file_path(p, sizeof p, "nomic");  // a file named nomic in the app's folder: listen only
    int listen_only = !access(p, F_OK);
    if (listen_only) phone_log("voice: listen only (nomic)"); else if (!mic_on()) mic_start(m_log);
    vc_cb cb = { v_state, v_log, v_play, listen_only ? NULL : v_mic };
    vc *v = vc_start(&j, &cb, (void *)(uintptr_t)gen);
    memset(&j, 0, sizeof j);
    pthread_mutex_lock(&g_mu);
    if (v && !V.v && V.chan && gen == V.gen) { vc_mute(v, V.mute); vc_gate(v, V.gate); V.v = v; v = NULL; }
    pthread_mutex_unlock(&g_mu);
    if (v) vc_stop(v);
}
// Someone's voice channel changed (chan 0: they left). A toast when it is about the channel the bot is in.
static void vm_set(const dc_vstate *v, int quiet) {   // (g_mu held)
    int at = -1; char name[40];
    for (int i = 0; i < g_nvm; i++) if (g_vm[i].guild == v->guild && g_vm[i].user == v->user) at = i;
    snow was = at >= 0 ? g_vm[at].chan : 0;
    snprintf(name, sizeof name, "%s", v->name[0] ? v->name : at >= 0 && g_vm[at].name[0] ? g_vm[at].name : "Someone");
    if (!v->chan) { if (at >= 0) g_vm[at] = g_vm[--g_nvm]; }
    else {
        if (at < 0 && g_nvm < VMEMBERS) at = g_nvm++;
        if (at >= 0) { g_vm[at] = *v; snprintf(g_vm[at].name, sizeof g_vm[at].name, "%s", name); }
    }
    if (!quiet && v->user != M.me.id && V.chan && v->guild == V.guild && was != v->chan && (was == V.chan || v->chan == V.chan)) {
        char line[80]; snprintf(line, sizeof line, v->chan == V.chan ? "joined %.40s" : "left %.40s", V.name);
        toast_add(v->user, 1, name, "", line, time(NULL), 0);
    }
    M.rev++;
}
static void do_mic_test(void) {                    // (the worker; a file named mictest) the microphone alone, no Discord: 3 s, levels only
    int16_t pcm[960]; int rate = 0, blocks = 0, peak = 0;
    pthread_mutex_lock(&g_mu); int busy = V.v != NULL; pthread_mutex_unlock(&g_mu);
    if (busy) { phone_log("mic test: not while in a voice channel"); return; }
    if (!mic_on() && mic_start(m_log)) { phone_log("mic test: the microphone did not start"); return; }
    for (int i = 0; i < 300; i++) {
        while (mic_read(pcm, &rate)) { blocks++; for (int k = 0; k < rate / 50; k++) { int a = pcm[k] < 0 ? -pcm[k] : pcm[k]; if (a > peak) peak = a; } }
        usleep(10000);
    }
    phone_log("mic test: %d blocks of 20 ms in 3 s at %d Hz, loudest sample %d of 32767", blocks, rate, peak);
}
static void voice_line(char *out, size_t n) {      // (g_mu held) "" when there's nothing to say
    out[0] = 0;
    if (V.chan) {
        vc_stats st; vc_get_stats(V.v, &st);
        if (V.v && V.state == VC_LIVE) snprintf(out, n, "Voice: %.40s \xc2\xb7 %d other%s%s%s", V.name, st.others, st.others == 1 ? "" : "s",
                                                st.speaking ? " \xc2\xb7 talking" : "", V.mute ? " \xc2\xb7 muted" : mic_on() ? "" : " \xc2\xb7 no mic");
        else snprintf(out, n, "Voice: %.40s \xc2\xb7 %s\xe2\x80\xa6", V.name, V.retries ? "reconnecting" : "connecting");
    } else if (V.why[0] && V.why_page == g_page) snprintf(out, n, "Voice ended: %.100s", V.why);
}

static void gw_state(void *ctx, int st, const char *why) {
    static char last[200]; int say;
    pthread_mutex_lock(&g_mu);
    if ((unsigned)(uintptr_t)ctx != M.epoch) { pthread_mutex_unlock(&g_mu); return; }
    g_gw_state = st; M.rev++;
    if (st == DC_GW_REFUSED) snprintf(g_gw_why, sizeof g_gw_why, "%s", why);
    say = st == DC_GW_LIVE || ((st == DC_GW_DOWN || st == DC_GW_REFUSED) && strcmp(last, why));   // (not the same failure every minute)
    snprintf(last, sizeof last, "%s", st == DC_GW_LIVE ? "" : st == DC_GW_CONNECTING ? last : why);
    pthread_mutex_unlock(&g_mu);
    if (say) phone_log("gateway: %s%s%s", st == DC_GW_LIVE ? "live" : st == DC_GW_REFUSED ? "refused" : "down", why[0] ? ": " : "", why);
}
static void gw_ready(void *ctx, const char *d, size_t n) {   // a new session (the servers follow, a GUILD_CREATE each)
    (void)d; phone_log("gateway: ready (%zu bytes)", n);
    pthread_mutex_lock(&g_mu);
    if ((unsigned)(uintptr_t)ctx == M.epoch) {
        g_nvm = 0;                                     // (each server tells again who is in its voice channels)
        if (V.chan && g_gw) {                          // the old session's place in the voice channel is gone with it: in again
            V.session[0] = V.token[0] = V.endpoint[0] = 0; V.fresh = 0; V.rejoin = 3; V.retry_at = mono_now() + 15; V.state = VC_CONNECTING;
            dc_gw_voice(g_gw, V.guild, V.chan, V.mute); phone_log("voice: a new session with Discord, joining the channel again");
        }
        M.rev++;
    }
    pthread_mutex_unlock(&g_mu);
}
static void gw_event(void *ctx, const char *type, const char *d, size_t n) {
    unsigned epoch = (unsigned)(uintptr_t)ctx; snow id = 0, chan = 0, guild = 0;
    if (!strcmp(type, "VOICE_STATE_UPDATE")) {
        dc_vstate v;
        if (!dc_parse_voice_state(d, n, &v) && v.guild) { pthread_mutex_lock(&g_mu); if (epoch == M.epoch) vm_set(&v, 0); pthread_mutex_unlock(&g_mu); }
    }
    if (!strcmp(type, "VOICE_STATE_UPDATE") || !strcmp(type, "VOICE_SERVER_UPDATE")) { voice_event(epoch, type[7] == 'E', d, n); return; }
    if (!strcmp(type, "INTERACTION_CREATE")) {         // a slash command: /toast shows its text in the game
        dc_interaction it; if (dc_parse_interaction(d, n, &it)) return;
        int shown = !strcmp(it.name, "toast") && it.text[0];
        pthread_mutex_lock(&g_mu);
        if (epoch != M.epoch) shown = -1; else if (shown) toast_add(it.user, 1, it.who[0] ? it.who : "Discord", "", it.text, time(NULL), 0);
        pthread_mutex_unlock(&g_mu);
        if (shown < 0) return;
        phone_log("command: %s (%d characters)", shown ? "toast" : "not one of the app's", (int)strlen(it.text));
        if (it.token[0]) enqueue(J_ACK, it.id, (snow)shown, it.token);
        return;
    }
    if (!strcmp(type, "MESSAGE_REACTION_ADD") || !strcmp(type, "MESSAGE_REACTION_REMOVE")) {
        dc_reaction rc; if (dc_parse_reaction(d, n, &rc)) return;
        pthread_mutex_lock(&g_mu);
        if (epoch == M.epoch && rc.chan == M.chan.id && rc.user != M.me.id)   // (the bot's own: counted when it reacted)
            for (int i = 0; i < M.nmsgs; i++) if (M.msgs[i].id == rc.msg) { react_bump(&M.msgs[i], rc.name, type[17] == 'A' ? 1 : -1, 0); M.rev++; break; }
        pthread_mutex_unlock(&g_mu);
        return;
    }
    if (!strcmp(type, "MESSAGE_CREATE") || !strcmp(type, "MESSAGE_UPDATE")) {
        int create = type[8] == 'C', new_dm = 0; snow me, you; dc_event_msg ev; char who[48];
        pthread_mutex_lock(&g_mu); me = M.me.id; you = g_you; pthread_mutex_unlock(&g_mu);
        if (dc_parse_event_msg(d, n, me, you, &ev, channel_name, NULL)) return;
        snprintf(who, sizeof who, "%s", ev.msg.author_id == me ? "" : ev.msg.author);
        if (!create && !ev.msg.author_id) { free(ev.msg.text); return; }   // (an update without the text: a link's preview arriving)
        pthread_mutex_lock(&g_mu);
        if (epoch != M.epoch) { pthread_mutex_unlock(&g_mu); free(ev.msg.text); return; }
        if (ev.chan == M.chan.id && M.msgs_st == ST_READY) {
            int at = -1; for (int i = 0; i < M.nmsgs && (!create || i < 8); i++) if (M.msgs[i].id == ev.msg.id) { at = i; break; }
            if (!create) { if (at >= 0) {
                if (!ev.msg.nreact) { memcpy(ev.msg.react, M.msgs[at].react, sizeof ev.msg.react); ev.msg.nreact = M.msgs[at].nreact; }   // (an edit comes without them)
                free(M.msgs[at].text); M.msgs[at] = ev.msg; ev.msg.text = NULL; M.rev++; } }
            else if (at < 0) {   // (at >= 0: my own, already put there by the answer to sending it)
                dc_msg *all = realloc(M.msgs, (size_t)(M.nmsgs + 1) * sizeof *all);
                if (all) {
                    memmove(all + 1, all, (size_t)M.nmsgs * sizeof *all); all[0] = ev.msg; ev.msg.text = NULL; M.msgs = all; M.nmsgs++;
                    if (g_off[PG_MESSAGES] > 0) g_off[PG_MESSAGES]++;   // (paged back: the window stays on the same messages)
                    M.rev++;
                }
            }
        }
        if (create) {
            const dc_chanref *cr = chan_ref(ev.chan);
            if (!ev.guild && cr) ev.guild = cr->guild;
            int mine = ev.msg.author_id == me || (you && ev.msg.author_id == you), dm = !ev.guild, known = 0;
            if (dm) {   // the conversation moves to the top of Messages
                for (int i = 0; i < M.ndms; i++) if (M.dms[i].id == ev.chan) {
                    dc_channel c = M.dms[i]; c.last_msg = ev.msg.id; memmove(M.dms + 1, M.dms, (size_t)i * sizeof c); M.dms[0] = c; known = 1; M.rev++; break;
                }
                if (!known && M.dms_st == ST_READY) new_dm = 1;
            }
            int on_screen = g_shown && (g_page == PG_MESSAGES || g_page == PG_MESSAGE) && ev.chan == M.chan.id;
            if (!mine && (dm || ev.mentions_me) && !on_screen) {   // to the bot, or a mention of it or of the owner
                unread_add(ev.chan, ev.guild, 1); M.rev++;
                toast_add(ev.chan, 1, ev.msg.author, dm ? "" : cr ? cr->name : "a channel", ev.msg.line, time(NULL), 0);
            }
        }
        pthread_mutex_unlock(&g_mu);
        free(ev.msg.text);
        if (new_dm) enqueue(J_DM, ev.chan, 0, who);
    }
    else if (!strcmp(type, "MESSAGE_DELETE")) {
        if (dc_parse_event_ids(d, n, &id, &chan, &guild) || !id) return;
        pthread_mutex_lock(&g_mu);
        if (epoch == M.epoch && chan == M.chan.id) for (int i = 0; i < M.nmsgs; i++) if (M.msgs[i].id == id) {
            free(M.msgs[i].text); memmove(M.msgs + i, M.msgs + i + 1, (size_t)(M.nmsgs - i - 1) * sizeof M.msgs[0]); M.nmsgs--; M.rev++; break;
        }
        pthread_mutex_unlock(&g_mu);
    }
    else if (!strcmp(type, "GUILD_CREATE") || !strcmp(type, "GUILD_DELETE")) {
        // CREATE: a server's channels (one for each server after READY; later: the bot was added to one).
        // DELETE: the bot was taken out of one (or, "unavailable", the server is down for a while: nothing to do)
        dc_ready one; int created = type[6] == 'C', refresh = 0; dc_vstate *vs = NULL; int nvs = 0;
        if (dc_parse_guild_info(d, n, &one, &guild)) return;
        if (created) dc_parse_guild_voice(d, n, &vs, &nvs);
        pthread_mutex_lock(&g_mu);
        if (epoch == M.epoch && created && one.nguilds) {   // who is in its voice channels
            int k = 0; for (int i = 0; i < g_nvm; i++) if (g_vm[i].guild != guild) g_vm[k++] = g_vm[i];
            g_nvm = k; for (int i = 0; i < nvs; i++) vm_set(&vs[i], 1);
        }
        free(vs);
        if (epoch == M.epoch && (created || one.nguilds)) {
            int listed = 0; for (int i = 0; i < M.nguilds; i++) if (M.guilds[i].id == guild) listed = 1;
            if (created) dc_ready_merge(&R, &one, guild); else dc_ready_drop(&R, guild);
            if (M.guilds_st == ST_READY && !g_guilds_due && listed != created) refresh = g_guilds_due = 1;
            M.rev++;
        }
        pthread_mutex_unlock(&g_mu);
        dc_ready_free(&one);
        if (refresh) enqueue(J_GUILDS, 0, 0, NULL);
    }
}

static int nrow;
static int sel_index(void) { for (int i = 0; g_sel && i < M.nmsgs; i++) if (M.msgs[i].id == g_sel) return i; return -1; }   // (g_mu held)
// A row's line: at most `chars` characters and n - 1 bytes, cut at a character with "..." (the label only clips);
// no '~' (the rows' texts are rich: it starts a code)
static void fit(char *dst, size_t n, const char *src, int chars) {
    size_t i = 0, last = 0; int c = 0;   // last: the longest cut that leaves room for the dots
    while (src[i]) {
        size_t l = 1; while (((unsigned char)src[i + l] & 0xC0) == 0x80) l++;
        if (c + 1 > chars || i + l > n - 1) break;
        i += l; c++;
        if (c <= chars - 3 && i <= n - 4) last = i;
    }
    if (src[i]) { i = last; memcpy(dst + i, "...", 4); }
    else dst[i] = 0;
    memcpy(dst, src, i);
    for (size_t k = 0; k < i; k++) if (dst[k] == '~') dst[k] = '-';
}
#define ROW_CHARS 44           // what a row's line holds at the rows' text size, about
static void row(int kind, int idx, int hot, const char *title, const char *sub) {   // hot: its second line in blue (something new)
    if (nrow >= ROWS) return;
    g_rows[nrow].kind = kind; g_rows[nrow].idx = idx; g_rows[nrow].hot = hot;
    fit(g_rows[nrow].title, sizeof g_rows[nrow].title, title[0] ? title : " ", ROW_CHARS);
    fit(g_rows[nrow].sub, sizeof g_rows[nrow].sub, sub && sub[0] ? sub : " ", ROW_CHARS);
    nrow++;
}
static void rows_out(void) {   // the rows into their texts: a row = its title, its second line, a blank line
    for (int k = 0; k < ROWS / ROWS_PER; k++) {
        char t[512]; size_t o = 0;
        for (int i = k * ROWS_PER; i < nrow && i < (k + 1) * ROWS_PER && o < sizeof t; i++)
            o += (size_t)snprintf(t + o, sizeof t - o, "%s%s~n~%s%s~s~", i % ROWS_PER ? "~n~ ~n~" : "", g_rows[i].title,
                                  g_rows[i].hot ? "~COLOR_PHONE_OS_BLUE~" : "~COLOR_GRAY_MID~", g_rows[i].sub);
        phone_text(ROW_TX[k], o ? t : " ");
    }
    phone_int(IN_ROWS, nrow);
}
static const char *st_text(int st, int count, const char *what, char *buf, size_t n) {
    if (st == ST_LOADING) return "Loading\xe2\x80\xa6";
    if (st == ST_FAILED) return M.err;
    if (st != ST_READY) return " ";
    if (count) snprintf(buf, n, "%d %s%s", count, what, count == 1 ? "" : "s"); else snprintf(buf, n, "No %ss", what);
    return buf;
}
static int list_count(void) {   // (g_mu held) the items of the list page on screen (a server's channels: and "Message someone")
    switch (g_page) {
    case PG_SERVERS: return M.nguilds; case PG_DMS: return M.ndms; case PG_CHANNELS: return M.nchans + (M.chans_st == ST_READY);
    case PG_MESSAGES: return M.nmsgs; case PG_SOUNDS: return g_nsounds; default: return 0;
    }
}
// While the bot is in a voice channel, the lists of servers, conversations and channels begin with a row that goes
// back to its page (on every window of the list, so a window holds one item less).
static int holds_channels(void) { return g_page == PG_SERVERS || g_page == PG_DMS || g_page == PG_CHANNELS; }
static int pinned(void) { return V.chan && holds_channels(); }   // (g_mu held)
static void render(void) {   // (g_mu held)
    char head[160] = " ", status[220] = " ", buf[96], t[340], age[16]; int64_t now = (int64_t)time(NULL); int can = 0, busy = 0;
    nrow = 0;
    const char *signin = M.auth == AUTH_CHECKING ? "Signing in\xe2\x80\xa6" : M.auth == AUTH_OFFLINE ? M.err
                       : M.auth == AUTH_NONE ? "Open Settings to sign in" : M.auth == AUTH_REFUSED ? "Discord refused the token: open Settings"
                       : g_gw_state == DC_GW_REFUSED && g_page != PG_CHANNELS ? "No live updates: open Settings" : NULL;
    if (holds_channels()) {
        int n = g_page == PG_SERVERS ? M.nguilds : g_page == PG_DMS ? M.ndms : M.nchans;
        int st = g_page == PG_SERVERS ? M.guilds_st : g_page == PG_DMS ? M.dms_st : M.chans_st;
        int items = list_count(), pin = pinned(), win = ROWS - pin;
        if (pin) { snprintf(t, sizeof t, "Voice: %s", V.name); row(R_ACT, A_VOICE, 1, t, "You're in \xc2\xb7 press to go back to it"); }
        int *off = &g_off[g_page]; if (*off > items - win) *off = items - win;   // (the last window is a full one)
        if (*off < 0) *off = 0;
        busy = st == ST_LOADING || M.auth == AUTH_CHECKING;
        for (int i = *off; i < items && i < *off + win; i++) {
            char sub[96] = ""; int u;
            if (g_page == PG_SERVERS) { if ((u = unread_guild(M.guilds[i].id))) snprintf(sub, sizeof sub, "%d mention%s", u, u == 1 ? "" : "s"); row(R_GUILD, i, u, M.guilds[i].name, sub); }
            else if (g_page == PG_DMS) { if ((u = unread_of(M.dms[i].id))) snprintf(sub, sizeof sub, "%d new", u); row(R_DM, i, u, M.dms[i].name, u ? sub : M.dms[i].group); }
            else {
                if (i == M.nchans) { row(R_ACT, A_FIND, 0, "Message someone", "Find a member of this server by name"); continue; }
                if (M.chans[i].type == DC_CH_VOICE) {   // Cross: join it; its page has mute, the soundboard and who is there
                    int in = V.chan == M.chans[i].id, here = 0;
                    for (int k = 0; k < g_nvm; k++) if (g_vm[k].chan == M.chans[i].id && g_vm[k].user != M.me.id) here++;
                    if (in) snprintf(sub, sizeof sub, "Voice \xc2\xb7 you're in \xc2\xb7 press for mute and more");
                    else if (here) snprintf(sub, sizeof sub, "Voice \xc2\xb7 %d here \xc2\xb7 press to join", here);
                    else snprintf(sub, sizeof sub, "Voice \xc2\xb7 press to join");
                    row(R_CHANNEL, i, in, M.chans[i].name, sub);
                    continue;
                }
                if (dc_is_forum(M.chans[i].type)) { row(R_CHANNEL, i, 0, M.chans[i].name, "Forum \xc2\xb7 its open posts follow"); continue; }
                if (dc_is_thread(M.chans[i].type)) { u = unread_of(M.chans[i].id); row(R_CHANNEL, i, u, M.chans[i].name, M.chans[i].group); continue; }
                snprintf(t, sizeof t, "# %s", M.chans[i].name);
                if ((u = unread_of(M.chans[i].id))) snprintf(sub, sizeof sub, "%s%s%d mention%s", M.chans[i].group, M.chans[i].group[0] ? " \xc2\xb7 " : "", u, u == 1 ? "" : "s");
                row(R_CHANNEL, i, u, t, u ? sub : M.chans[i].group);
            }
        }
        snprintf(head, sizeof head, "%s", g_page == PG_CHANNELS ? M.guild.name : M.me.name[0] ? M.me.name : M.auth == AUTH_OK ? " " : "Not signed in");
        const char *what = g_page == PG_SERVERS ? "server" : g_page == PG_DMS ? "conversation" : "channel";
        if (!signin && st == ST_READY && items > win) snprintf(status, sizeof status, "%d-%d of %d %ss \xc2\xb7 Left / Right: more", *off + 1, *off + nrow - pin > n ? n : *off + nrow - pin, n, what);
        else snprintf(status, sizeof status, "%s", signin ? signin : g_page == PG_DMS && st == ST_READY && !n ? "Nobody has written to the bot yet" : st_text(st, n, what, buf, sizeof buf));
    } else if (g_page == PG_MESSAGES) {
        int *off = &g_off[PG_MESSAGES];
        can = (M.chan.perms & DC_PERM_SEND) != 0; busy = M.msgs_st == ST_LOADING;
        if (g_want_off && M.msgs_st != ST_LOADING) { if (M.nmsgs > g_want_off) *off = g_want_off; g_want_off = 0; }
        if (*off > M.nmsgs - ROWS) *off = M.nmsgs - ROWS;
        if (*off < 0) *off = 0;
        for (int i = *off; i < M.nmsgs && i < *off + ROWS; i++) {
            dc_age(age, sizeof age, dc_snow_time(M.msgs[i].id), now);
            int rn = 0; char rs[40] = ""; for (int k = 0; k < M.msgs[i].nreact; k++) rn += M.msgs[i].react[k].count;
            if (rn) snprintf(rs, sizeof rs, " \xc2\xb7 %d reaction%s", rn, rn == 1 ? "" : "s");
            if (M.msgs[i].reply_to[0]) snprintf(t, sizeof t, "%s \xc2\xb7 %s \xc2\xb7 to %s%s", M.msgs[i].author, age, M.msgs[i].reply_to, rs);
            else snprintf(t, sizeof t, "%s \xc2\xb7 %s%s", M.msgs[i].author, age, rs);
            row(R_MSG, i, 0, t, M.msgs[i].line);
        }
        snprintf(head, sizeof head, "%s%s", M.chan.type == DC_CH_DM || M.chan.type == DC_CH_GROUP ? "" : "# ", M.chan.name);
        if (M.sending) snprintf(status, sizeof status, "Sending\xe2\x80\xa6");
        else if (M.msgs_st != ST_READY || M.err[0] || !M.nmsgs) snprintf(status, sizeof status, "%s", M.msgs_st == ST_READY && M.err[0] ? M.err : st_text(M.msgs_st, M.nmsgs, "message", buf, sizeof buf));
        else {   // where the other messages are (Left / Right on a row)
            int newer = *off > 0, older = *off + ROWS < M.nmsgs || M.msgs_more;
            snprintf(status, sizeof status, "%s%s%s", can ? "" : "You can't write here", !can && (newer || older) ? " \xc2\xb7 " : "",
                     newer && older ? "Left: newer \xc2\xb7 Right: older" : newer ? "Left: newer" : older ? "Right: older" : can ? " " : "");
        }
    } else if (g_page == PG_MESSAGE) {
        char parts[BODY_PARTS][512]; int k = 0, si = sel_index();
        if (si >= 0) {
            dc_msg *m = &M.msgs[si]; dc_age(age, sizeof age, dc_snow_time(m->id), now);
            if (m->reply_to[0]) snprintf(t, sizeof t, "%s \xc2\xb7 %s~n~Replying to %s", m->author, age, m->reply_to);
            else snprintf(t, sizeof t, "%s \xc2\xb7 %s", m->author, age);
            for (int q = 0; q < m->nreact; q++) { size_t tl = strlen(t); snprintf(t + tl, sizeof t - tl, "%s%s %d", q ? ", " : "~n~", m->react[q].name, m->react[q].count); }
            phone_text(TX_TITLE, t);
            k = dc_split(m->text ? m->text : "", parts[0], BODY_PARTS, sizeof parts[0]);
            phone_int(IN_MINE, msg_mine(m)); phone_int(IN_PIC, m->pic[0] != 0);
        } else { phone_text(TX_TITLE, " "); phone_int(IN_MINE, 0); phone_int(IN_PIC, 0); }
        for (int i = 0; i < BODY_PARTS; i++) phone_text(TX_BODY + i, i < k ? parts[i] : " ");
        phone_int(IN_CAN_SEND, (M.chan.perms & DC_PERM_SEND) != 0);
        snprintf(status, sizeof status, "%s", M.sending ? "Sending\xe2\x80\xa6" : M.err[0] ? M.err : " ");
    } else if (g_page == PG_VOICE) {   // the voice channel the bot is in: the microphone, the soundboard, who is there
        snprintf(head, sizeof head, "%s", V.chan ? V.name : "Voice");
        if (V.chan) {
            vc_stats vs; vc_get_stats(V.v, &vs); uint64_t talk[8]; int nt = vc_talking(V.v, talk, 8);
            row(R_ACT, A_MUTE, V.mute, V.mute ? "Unmute the microphone" : "Mute the microphone", V.mute ? "Muted: nobody hears you" : vs.talking ? "On \xc2\xb7 you are being heard" : "On");
            row(R_ACT, A_GATE, 0, V.gate ? "Microphone: when you speak" : "Microphone: always open", "Press to change");
            row(R_ACT, A_SOUNDS, 0, "Soundboard", "Play a sound to everyone here");
            row(R_ACT, A_LEAVE, 0, "Leave the channel", NULL);
            for (int i = 0; i < g_nvm; i++) if (g_vm[i].guild == V.guild && g_vm[i].chan == V.chan && g_vm[i].user != M.me.id) {
                int talking = 0; for (int q = 0; q < nt; q++) if (talk[q] == g_vm[i].user) talking = 1;
                int pct, deaf; vol_get(g_vm[i].user, &pct, &deaf); char sub[64];   // Cross: how loud they are for you, a message to them
                const char *st = talking ? "Talking" : g_vm[i].mute ? "Muted" : "";
                if (deaf) snprintf(sub, sizeof sub, "%s%sYou muted them", st, st[0] ? " \xc2\xb7 " : "");
                else if (pct != 100) snprintf(sub, sizeof sub, "%s%sVolume %d%%", st, st[0] ? " \xc2\xb7 " : "", pct);
                else snprintf(sub, sizeof sub, "%s", st[0] ? st : "Press for volume or a message");
                row(R_VMEMBER, i, talking, g_vm[i].name[0] ? g_vm[i].name : "Someone", sub);
            }
        } else row(R_NONE, 0, 0, "Not in a voice channel", "Join one from a server's channels");
        snprintf(status, sizeof status, "%s", M.err[0] ? M.err : " ");
    } else if (g_page == PG_SOUNDS) {
        int *off = &g_off[PG_SOUNDS]; if (*off > g_nsounds - ROWS) *off = g_nsounds - ROWS;
        if (*off < 0) *off = 0;
        busy = g_sounds_st == ST_LOADING;
        for (int i = *off; i < g_nsounds && i < *off + ROWS; i++) row(R_SOUND, i, 0, g_sounds[i].name, g_sounds[i].guild ? "This server's" : "Discord's");
        snprintf(status, sizeof status, "%s", g_sounds_st == ST_READY && M.err[0] ? M.err : st_text(g_sounds_st, g_nsounds, "sound", buf, sizeof buf));
    } else if (g_page == PG_QUICK) {
        for (int i = 0; i < g_nquick; i++) row(R_QUICK, i, 0, g_quick[i], NULL);
        snprintf(status, sizeof status, g_reply_to ? "Press one to send it as a reply" : "Press one to send it");
    } else if (g_page == PG_REACT) {
        for (int i = 0; i < DC_NEMOJI && i < ROWS; i++) { snprintf(buf, sizeof buf, "%s", DC_EMOJI[i].name); if (buf[0] >= 'a' && buf[0] <= 'z') buf[0] -= 32; row(R_EMOJI, i, 0, buf, NULL); }
        snprintf(status, sizeof status, "Press one to react with it");
    } else if (g_page == PG_MEMBERS) {
        busy = g_members_st == ST_LOADING;
        for (int i = 0; i < g_nmembers; i++) row(R_MEMBER, i, 0, g_members[i].name, g_members[i].bot ? "A bot" : "Press to message");
        if (M.err[0]) snprintf(status, sizeof status, "%s", M.err);
        else if (busy) snprintf(status, sizeof status, "Looking\xe2\x80\xa6");
        else if (g_nmembers) snprintf(status, sizeof status, "%d found", g_nmembers); else snprintf(status, sizeof status, "Nobody by that name");
    } else if (g_page == PG_PERSON) {   // somebody in the voice channel: how loud they are for us, a message to them
        int pct, deaf, here = 0, talking = 0; vol_get(g_person.user, &pct, &deaf);
        uint64_t talk[8]; int nt = V.chan ? vc_talking(V.v, talk, 8) : 0; for (int q = 0; q < nt; q++) if (talk[q] == g_person.user) talking = 1;
        for (int i = 0; i < g_nvm; i++) if (g_vm[i].guild == V.guild && g_vm[i].chan == V.chan && g_vm[i].user == g_person.user) here = V.chan != 0;
        snprintf(head, sizeof head, "%s", g_person.name[0] ? g_person.name : "Someone");
        snprintf(buf, sizeof buf, "Volume: %d%%", pct);
        row(R_ACT, A_VOL, 0, buf, pct == 100 ? "Left: quieter \xc2\xb7 Right: louder" : "Left / Right \xc2\xb7 press for 100%");
        row(R_ACT, A_DEAF, deaf, deaf ? "Unmute them" : "Mute them for you", deaf ? "Muted: you don't hear them" : "Only you stop hearing them");
        row(R_ACT, A_DM, 0, "Send a message", "A direct message from the bot");
        snprintf(status, sizeof status, "%s", M.err[0] ? M.err : !here ? "Not in the channel any more" : talking ? "Talking" : " ");
    } else if (g_page == PG_PICTURE) {
        snprintf(status, sizeof status, "%s", M.err[0] ? M.err : g_pic_st == ST_LOADING ? "Loading the picture\xe2\x80\xa6" : " ");
    } else if (g_page == PG_SETTINGS) {
        int refused = M.auth == AUTH_OK && g_gw_state == DC_GW_REFUSED;
        row(R_NONE, 0, 0, M.auth == AUTH_OK ? M.me.name : M.auth == AUTH_CHECKING ? "Signing in\xe2\x80\xa6" : M.auth == AUTH_REFUSED ? "Token refused" : M.auth == AUTH_OFFLINE ? "Offline" : "Not signed in",
            M.auth == AUTH_OK ? "The bot you are signed in as" : M.auth == AUTH_REFUSED ? "It takes a bot's token, not an account's" : M.auth == AUTH_OFFLINE ? "It tries again by itself" : NULL);
        if (g_setup_on) {
            row(R_NONE, 0, 1, g_setup_url, "Open this on a phone or PC on this network");
            snprintf(buf, sizeof buf, "Enter the code %s", g_setup_code); row(R_NONE, 0, 1, buf, "There, with the bot's token");
        } else if (refused) row(R_NONE, 0, 1, "Switch on Message Content Intent", "discord.com/developers, your app, Bot");
        if (M.auth != AUTH_OK || refused) row(R_ACT, A_RETRY, 0, "Check again", "Signs in with the token in token.txt");
        row(R_ACT, A_POSTAS, g_as.on && g_as.name[0], "Post as", g_as.on && g_as.name[0] ? g_as.name : "The bot");
        row(R_ACT, A_SHARE, g_share.chan != 0, "Share camera photos", !g_share.chan ? "Off" : g_share.name[0] ? g_share.name : "On");
        if (M.auth == AUTH_OK && !refused) row(R_ACT, A_RETRY, 0, "Check again", "Connects again with the token in token.txt");
        if (M.auth != AUTH_NONE) row(R_ACT, A_SIGNOUT, 0, "Sign out", "Deletes the bot's token from this console");
        snprintf(status, sizeof status, "%s", M.auth == AUTH_REFUSED ? "Discord refused the token: it takes a bot's token" : M.auth == AUTH_OFFLINE ? M.err
                 : M.err[0] ? M.err : M.auth != AUTH_OK ? " " : g_gw_state == DC_GW_LIVE ? "Live updates on" : refused ? (g_gw_why[0] ? g_gw_why : "Discord refused live updates") : "Live updates connecting\xe2\x80\xa6");
    }
    if (LISTP(g_page) && g_sample) {
        for (nrow = 0; nrow < ROWS; ) { char a[48], b[64]; snprintf(a, sizeof a, "Sample row %d", nrow + 1); snprintf(b, sizeof b, nrow % 4 == 1 ? "%d mentions" : "The second line of row %d", nrow + 1); row(R_NONE, 0, nrow % 4 == 1, a, b); }
        snprintf(status, sizeof status, "Sample rows \xc2\xb7 1-%d of %d", ROWS, ROWS);
    }
    if (LISTP(g_page)) {
        if (!nrow) row(R_NONE, 0, 0, busy ? "Loading..." : "Nothing here", NULL);   // (row 0 is always there)
        rows_out(); phone_int(IN_CAN_SEND, g_page == PG_MESSAGES && can);
    }
    phone_int(IN_LIST, LISTP(g_page));
    { char vl[200]; voice_line(vl, sizeof vl); if (vl[0] && (holds_channels() || g_page == PG_VOICE)) snprintf(status, sizeof status, "%s", vl); }
    phone_text(TX_HEAD, head); phone_text(TX_STATUS, status);
}

static void on_page(int n) {
    pthread_mutex_lock(&g_mu);
    int no_guild = !M.guild.id, no_chan = !M.chan.id; if (M.auth == AUTH_OK) M.err[0] = 0;
    g_page = n; g_redraw = 1;   // (under the lock: the gateway's thread reads the page)
    pthread_mutex_unlock(&g_mu);
    if (n == PG_CHANNELS && (g_dm_open || no_guild)) { phone_page(g_dm_open ? PG_DMS : PG_SERVERS); return; }   // Circle from a DM's messages
    if ((n == PG_MESSAGES || n == PG_MESSAGE || n == PG_QUICK || n == PG_REACT || n == PG_PICTURE) && no_chan) { phone_page(PG_SERVERS); return; }
    if (n == PG_PERSON) { pthread_mutex_lock(&g_mu); int none = !g_person.user; pthread_mutex_unlock(&g_mu); if (none) { phone_page(PG_VOICE); return; } }
    if (n == PG_MESSAGES) g_reply_to = 0;
}
static void open_channel(const dc_channel *c) {   // (g_mu held)
    unread_clear(c->id);
    for (int i = 0; i < g_ntoasts; i++) if (g_toasts[i].chan == c->id) { memmove(g_toasts + i, g_toasts + i + 1, (size_t)(--g_ntoasts - i) * sizeof g_toasts[0]); break; }
    M.chan = *c; dc_free_messages(M.msgs, M.nmsgs); M.msgs = NULL; M.nmsgs = 0; M.msgs_more = 0; M.msgs_st = ST_LOADING; M.err[0] = 0; M.rev++;
    g_off[PG_MESSAGES] = 0; g_want_off = 0;
}
static void sign_in(void);
static void sign_out(void);
static void post_as(void) {        // Settings: who the messages are posted as
    pthread_mutex_lock(&g_mu); int on = g_as.on; snow you = g_you; if (on) { g_as.on = 0; M.rev++; } M.err[0] = 0; pthread_mutex_unlock(&g_mu);
    if (on) as_save(); else if (you) enqueue(J_WHO, 0, 0, NULL);
    else { g_input = KB_NAME; phone_text_input("Your name on what you post", "", 80); }
}
static void share_toggle(void) {   // Settings: the game camera's photos go to the channel last opened, or stop
    pthread_mutex_lock(&g_mu);
    if (g_share.chan) g_share.chan = 0;
    else if (M.chan.id && (M.chan.perms & DC_PERM_SEND) && (M.chan.perms & DC_PERM_ATTACH)) {
        g_share.chan = M.chan.id; g_share.seen = time(NULL); M.err[0] = 0;
        snprintf(g_share.name, sizeof g_share.name, "%s%.40s", M.chan.type == DC_CH_DM || M.chan.type == DC_CH_GROUP ? "" : "#", M.chan.name);
    } else snprintf(M.err, sizeof M.err, "Open the channel to share to first, then come back here");
    M.rev++;
    pthread_mutex_unlock(&g_mu);
    share_save();
}
static void on_row(int i) {   // Cross on row i
    if (i < 0 || i >= nrow) return;
    int kind = g_rows[i].kind, idx = g_rows[i].idx, go = -1; snow a = 0, b = 0; int jtype = -1, gate = -1, find = 0, vols = 0, set = -1; char text[128] = "";
    pthread_mutex_lock(&g_mu);
    switch (kind) {
    case R_GUILD: if (idx < M.nguilds) {
        M.guild = M.guilds[idx]; free(M.chans); M.chans = NULL; M.nchans = 0; M.chans_st = ST_LOADING; M.err[0] = 0; M.rev++;
        g_dm_open = 0; g_off[PG_CHANNELS] = 0; jtype = J_CHANNELS; a = M.guild.id; go = PG_CHANNELS; } break;
    case R_DM: if (idx < M.ndms) { open_channel(&M.dms[idx]); g_dm_open = 1; jtype = J_MESSAGES; a = M.chan.id; go = PG_MESSAGES; } break;
    case R_CHANNEL: if (idx < M.nchans && M.chans[idx].type == DC_CH_VOICE) { voice_join(M.guild.id, &M.chans[idx]); M.err[0] = 0; go = PG_VOICE; }
        else if (idx < M.nchans && dc_is_forum(M.chans[idx].type)) ;   // (its posts are the rows after it)
        else if (idx < M.nchans) { open_channel(&M.chans[idx]); g_dm_open = 0; jtype = J_MESSAGES; a = M.chan.id; go = PG_MESSAGES; } break;
    case R_ACT:
        if (idx == A_MUTE && V.chan) { V.mute = !V.mute; vc_mute(V.v, V.mute); if (g_gw) dc_gw_voice(g_gw, V.guild, V.chan, V.mute); phone_log("voice: microphone %s", V.mute ? "muted" : "on"); }
        else if (idx == A_GATE) { V.gate = V.gate ? 0 : GATE_LEVEL; vc_gate(V.v, V.gate); gate = V.gate != 0; }
        else if (idx == A_SOUNDS && V.chan) { g_sounds_st = ST_LOADING; g_nsounds = 0; g_off[PG_SOUNDS] = 0; M.err[0] = 0; jtype = J_SOUNDS; a = V.guild; go = PG_SOUNDS; }
        else if (idx == A_LEAVE) { voice_leave(""); phone_log("voice: leaving"); go = PG_CHANNELS; }
        else if (idx == A_FIND && M.guild.id) find = 1;
        else if (idx == A_VOICE) { if (V.chan) { M.err[0] = 0; go = PG_VOICE; } }
        else if ((idx == A_VOL || idx == A_DEAF) && g_person.user) {   // Cross on the volume: back to as they come
            int pct, deaf; vol_get(g_person.user, &pct, &deaf);
            if (idx == A_VOL) vol_set(g_person.user, 100, deaf); else vol_set(g_person.user, pct, !deaf);
            vols = 1;
        }
        else if (idx == A_DM && g_person.user) { jtype = J_OPENDM; a = g_person.user; snprintf(text, sizeof text, "%s", g_person.name); M.err[0] = 0; }
        else if (idx == A_POSTAS || idx == A_SHARE || idx == A_RETRY || idx == A_SIGNOUT) set = idx;   // Settings (below: they take g_mu)
        break;
    case R_VMEMBER: if (idx < g_nvm && g_vm[idx].user) {
        g_person.user = g_vm[idx].user; snprintf(g_person.name, sizeof g_person.name, "%s", g_vm[idx].name[0] ? g_vm[idx].name : "Someone"); M.err[0] = 0; go = PG_PERSON; } break;
    case R_SOUND: if (idx < g_nsounds && V.chan) { jtype = J_SOUND; a = V.chan; b = g_sounds[idx].id; snprintf(M.err, sizeof M.err, "Playing\xe2\x80\xa6"); } break;
    case R_QUICK: if (idx < g_nquick && M.chan.id && (M.chan.perms & DC_PERM_SEND) && !M.sending) {
        M.sending = 1; M.err[0] = 0; g_off[PG_MESSAGES] = 0; g_want_off = 0;
        jtype = J_SEND; a = M.chan.id; b = g_reply_to; snprintf(text, sizeof text, "%s", g_quick[idx]); go = PG_MESSAGES; } break;
    case R_EMOJI: if (idx < DC_NEMOJI && sel_index() >= 0) { jtype = J_REACT; a = M.chan.id; b = g_sel; snprintf(text, sizeof text, "%s", DC_EMOJI[idx].utf8); go = PG_MESSAGE; } break;
    case R_MEMBER: if (idx < g_nmembers) { jtype = J_OPENDM; a = g_members[idx].id; snprintf(text, sizeof text, "%s", g_members[idx].name); M.err[0] = 0; } break;
    case R_MSG: if (idx < M.nmsgs) { g_sel = M.msgs[idx].id; go = PG_MESSAGE; } break;
    default: break;
    }
    M.rev++;
    pthread_mutex_unlock(&g_mu);
    g_redraw = 1;
    if (set == A_POSTAS) post_as(); else if (set == A_SHARE) share_toggle(); else if (set == A_RETRY) sign_in(); else if (set == A_SIGNOUT) sign_out();
    if (gate >= 0) file_save("gate.txt", gate ? "1" : "");
    if (vols) vol_save();
    if (jtype >= 0) enqueue(jtype, a, b, text[0] ? text : NULL);
    if (go >= 0) phone_page(go);
    if (find) { g_input = KB_FIND; int r = phone_text_input("Find a member by name", "", 32); if (r) phone_log("keyboard: %d", r); }
}
static void on_turn(int left) {   // Left / Right on a row: the window before / after (Messages: newer / older, fetched when it's time)
    int jtype = -1, vols = 0; snow a = 0, b = 0;
    pthread_mutex_lock(&g_mu);
    if (g_page == PG_PERSON) {                     // Left / Right: quieter / louder (it takes their mute off too)
        int pct, deaf; vol_get(g_person.user, &pct, &deaf);
        if (g_person.user) { vol_set(g_person.user, pct + (left ? -VOL_STEP : VOL_STEP), 0); vols = 1; M.rev++; }
    } else if (LISTP(g_page)) {
        int n = list_count(), *off = &g_off[g_page], win = ROWS - pinned();
        if (left) *off = *off > win ? *off - win : 0;
        else if (*off + win < n) *off += win;
        else if (g_page == PG_MESSAGES && M.msgs_more && n && M.msgs_st != ST_LOADING) {
            M.msgs_st = ST_LOADING; jtype = J_OLDER; a = M.chan.id; b = M.msgs[n - 1].id; g_want_off = *off + ROWS; }
        M.rev++;
    }
    pthread_mutex_unlock(&g_mu);
    g_redraw = 1;
    if (vols) vol_save();
    if (jtype >= 0) enqueue(jtype, a, b, NULL);
}
static void on_write(void) {      // Cross on Write a message
    char title[96]; int ok;
    pthread_mutex_lock(&g_mu);
    ok = g_page == PG_MESSAGES && M.chan.id && (M.chan.perms & DC_PERM_SEND);
    snprintf(title, sizeof title, "Message %s%s", M.chan.type == DC_CH_TEXT || M.chan.type == DC_CH_NEWS ? "#" : "", M.chan.name);
    pthread_mutex_unlock(&g_mu);
    if (!ok) return;
    g_reply_to = 0; g_input = KB_MSG; int r = phone_text_input(title, "", 255); if (r) phone_log("keyboard: %d", r);
}
static void on_photo(int game) {  // Cross on Send newest camera photo / screenshot
    pthread_mutex_lock(&g_mu);
    snow chan = g_page == PG_MESSAGES && (M.chan.perms & DC_PERM_SEND) && !M.sending ? M.chan.id : 0;
    if (chan && !(M.chan.perms & DC_PERM_ATTACH)) { snprintf(M.err, sizeof M.err, "The bot may not attach files here"); M.rev++; chan = 0; }
    if (chan) { g_off[PG_MESSAGES] = 0; g_want_off = 0; }
    pthread_mutex_unlock(&g_mu);
    if (chan) enqueue(J_PHOTO, chan, (snow)game, NULL);
}
static void on_text(void) {
    char text[PHONE_TEXT_MAX * 3 + 1]; int kind = g_input; g_input = KB_MSG;
    if (phone_text_input_result(text, sizeof text) != PHONE_TEXT_OK) return;
    const char *s = text; while (*s == ' ') s++;
    if (!*s) return;
    if (kind == KB_FIND) {                         // a name to look for in the open server
        pthread_mutex_lock(&g_mu); snow guild = M.guild.id; g_members_st = ST_LOADING; g_nmembers = 0; M.err[0] = 0; M.rev++; pthread_mutex_unlock(&g_mu);
        if (guild) { enqueue(J_FIND, guild, 0, s); phone_page(PG_MEMBERS); }
        return;
    }
    if (kind == KB_NAME) {                         // "Post as" without a user id: the name as typed, no picture
        pthread_mutex_lock(&g_mu); g_as.on = 1; fit(g_as.name, sizeof g_as.name, s, 80); g_as.avatar[0] = 0; M.rev++; pthread_mutex_unlock(&g_mu);
        as_save(); return;
    }
    if (kind == KB_EDIT) {
        pthread_mutex_lock(&g_mu); snow chan = M.chan.id, msg = g_edit; if (chan && msg) M.sending = 1; M.err[0] = 0; M.rev++; pthread_mutex_unlock(&g_mu);
        if (chan && msg) enqueue(J_EDIT, chan, msg, s);
        return;
    }
    pthread_mutex_lock(&g_mu); snow chan = M.chan.id; M.sending = 1; M.err[0] = 0; M.rev++;
    g_off[PG_MESSAGES] = 0; g_want_off = 0;   // (back at the newest, where it will show)
    pthread_mutex_unlock(&g_mu);
    if (chan) enqueue(J_SEND, chan, g_reply_to, s);
    g_reply_to = 0;
    if (g_page == PG_MESSAGE) phone_page(PG_MESSAGES);
}
static void sign_in(void) { token_load(); enqueue(J_LOGIN, 0, 0, NULL); }   // (any thread)
static void sign_out(void) {
    token_clear();
    pthread_mutex_lock(&g_mu);
    voice_leave("signed out");
    M.epoch++; M.auth = AUTH_NONE; memset(&M.me, 0, sizeof M.me);
    free(M.guilds); free(M.dms); free(M.chans); dc_free_messages(M.msgs, M.nmsgs);
    M.guilds = NULL; M.dms = NULL; M.chans = NULL; M.msgs = NULL; M.nguilds = M.ndms = M.nchans = M.nmsgs = 0;
    M.guilds_st = M.dms_st = M.chans_st = M.msgs_st = ST_NONE; memset(&M.guild, 0, sizeof M.guild); memset(&M.chan, 0, sizeof M.chan);
    M.err[0] = 0; M.rev++;
    dc_ready old = R; memset(&R, 0, sizeof R); g_ntoasts = 0;
    free(g_unread); g_unread = NULL; g_nunread = g_unread_cap = 0; g_gw_why[0] = 0; g_guilds_due = 0;
    g_nvm = 0; g_nhooks = 0; memset(g_hooks, 0, sizeof g_hooks); free(g_sounds); g_sounds = NULL; g_nsounds = 0; free(g_members); g_members = NULL; g_nmembers = 0;
    g_share.chan = 0; memset(&g_as, 0, sizeof g_as);
    for (int i = 0; i < g_nvol; i++) vc_volume(g_vol[i].user, 100);
    g_nvol = 0; memset(&g_person, 0, sizeof g_person);
    pthread_mutex_unlock(&g_mu);
    dc_ready_free(&old);
    enqueue(J_LOGIN, 0, 0, NULL);   // (drops the worker's connections for the old bot)
    phone_log("signed out");
}

// The sign-in page's two questions (its thread)
static void sign_in(void);
static int setup_submit(void *ctx, const char *token, const char *you) {
    (void)ctx; if (file_save("token.txt", token) || file_save("you.txt", you)) return -1;
    phone_log("a token came in over the sign-in page%s", you[0] ? ", with a user id" : ""); sign_in(); return 0;
}
static void setup_status(void *ctx, char *out, size_t n) {
    (void)ctx; pthread_mutex_lock(&g_mu);
    if (M.auth == AUTH_OK && g_gw_state == DC_GW_REFUSED) snprintf(out, n, "Signed in as %s, but without live updates: %s.", M.me.name, g_gw_why[0] ? g_gw_why : "Discord refused them");
    else if (M.auth == AUTH_OK) snprintf(out, n, "Signed in as %s. You can close this page.", M.me.name);
    else snprintf(out, n, "%s", M.auth == AUTH_CHECKING ? "Checking the token with Discord\xe2\x80\xa6" : M.auth == AUTH_REFUSED ? "Discord refused that token. It takes a bot's token, not an account's." : M.auth == AUTH_OFFLINE ? "The console can't reach Discord right now." : "Not signed in.");
    pthread_mutex_unlock(&g_mu);
}
static void setup_sync(int auth) {   // (main loop) start or stop it with what's on the phone
    int on = g_shown && g_page == PG_SETTINGS;
    if (!on && g_setup_on) { setup_stop(); g_setup_on = 0; g_redraw = 1; }
    else if (on && !g_setup_on && auth != AUTH_OK && auth != AUTH_CHECKING) {
        setup_cb cb = {setup_submit, setup_status}; int port = 0; char code[5], ip[64];
        if (setup_start(&cb, NULL, &port, code)) return;
        if (setup_local_ip(ip, sizeof ip)) snprintf(ip, sizeof ip, "<this console's address>");
        snprintf(g_setup_url, sizeof g_setup_url, "http://%s:%d", ip, port); snprintf(g_setup_code, sizeof g_setup_code, "%s", code);
        g_setup_on = 1; g_redraw = 1; phone_log("sign-in page up on port %d", port);
    }
}

static void prefs_load(void) {
    static const char *QUICK[] = {"On my way", "Be right back", "Give me a minute", "Yes", "No", "GG", "LOL", "Nice one", "Thanks", "Hop in voice?",
                                  "Can't talk, in a mission", "Check the photo I sent"};
    char q[QUICKS * 100 + 100], as[300], sh[100], gt[8], vl[VOLS * 32 + 1], *save = NULL; int hv = file_read("volume.txt", vl, sizeof vl);
    int hq = file_read("quick.txt", q, sizeof q), ha = file_read("postas.txt", as, sizeof as), hs = file_read("share.txt", sh, sizeof sh), hg = file_read("gate.txt", gt, sizeof gt);
    pthread_mutex_lock(&g_mu);
    g_nquick = 0;
    for (char *l = hq ? strtok_r(q, "\r\n", &save) : NULL; l && g_nquick < QUICKS; l = strtok_r(NULL, "\r\n", &save)) { while (*l == ' ') l++; if (*l) fit(g_quick[g_nquick++], sizeof g_quick[0], l, 99); }
    if (!g_nquick) for (size_t i = 0; i < sizeof QUICK / sizeof QUICK[0]; i++) { snprintf(g_quick[i], sizeof g_quick[0], "%s", QUICK[i]); g_nquick = (int)i + 1; }
    memset(&g_as, 0, sizeof g_as);
    if (ha) {
        char *l1 = strtok_r(as, "\n", &save), *l2 = l1 ? strtok_r(NULL, "\n", &save) : NULL, *l3 = l2 ? strtok_r(NULL, "\n", &save) : NULL;
        if (l2) { fit(g_as.name, sizeof g_as.name, l2, 80); g_as.on = l1[0] == '1' && g_as.name[0] && strcmp(g_as.name, " "); }
        if (l3 && !strncmp(l3, "https://cdn.discordapp.com/", 27) && !strpbrk(l3, "\"\\ \r") && strlen(l3) < sizeof g_as.avatar) snprintf(g_as.avatar, sizeof g_as.avatar, "%s", l3);
    }
    for (int i = 0; i < g_nvol; i++) vc_volume(g_vol[i].user, 100);
    g_nvol = 0;
    for (char *l = hv ? strtok_r(vl, "\r\n", &save) : NULL; l; l = strtok_r(NULL, "\r\n", &save)) {
        unsigned long long u = 0; int pct = 100, mute = 0;
        if (sscanf(l, "%llu %d %d", &u, &pct, &mute) >= 2 && u) vol_set((snow)u, pct, mute != 0);
    }
    g_share.chan = 0;
    if (hs) { char *name; g_share.chan = strtoull(sh, &name, 10); while (*name == ' ') name++; name[strcspn(name, "\r\n")] = 0; fit(g_share.name, sizeof g_share.name, name, 40); g_share.seen = time(NULL); }
    V.gate = hg ? GATE_LEVEL : 0;
    pthread_mutex_unlock(&g_mu);
}

// Up to 1.0 the package was called "discord". The first start under the new name takes the sign-in and the settings
// over from the old folder, tells the old app to leave, and some seconds later removes what is left of it. Only a folder
// that is Fruitcord's (its app.json says so), and only when everything in it that matters made it across.
char g_old_dir[300];               // (the tests set it)
double g_old_gone_at;
void old_move_in(void) {
    static const char *KEEP[] = {"token.txt", "you.txt", "dms.txt", "quick.txt", "postas.txt", "share.txt", "gate.txt", "volume.txt", "cmd.txt", "nomic"};
    char a[420], b[420], j[2048] = ""; struct stat st; int moved = 0, failed = 0;
    if (!g_old_dir[0]) {
        const char *d = phone_dir(), *base = strrchr(d, '/'); if (!base || strcmp(base + 1, "fruitcord")) return;
        snprintf(g_old_dir, sizeof g_old_dir, "%.*s/discord", (int)(base - d), d);
    }
    snprintf(a, sizeof a, "%s/app.json", g_old_dir); FILE *f = fopen(a, "r"); if (!f) return;
    j[fread(j, 1, sizeof j - 1, f)] = 0; fclose(f);
    if (!strstr(j, "\"name\": \"Fruitcord\"")) return;
    snprintf(a, sizeof a, "%s/stop", g_old_dir); if ((f = fopen(a, "w"))) fclose(f);
    for (size_t i = 0; i < sizeof KEEP / sizeof KEEP[0]; i++) {
        snprintf(a, sizeof a, "%s/%s", g_old_dir, KEEP[i]); file_path(b, sizeof b, KEEP[i]);
        if (stat(a, &st) || !stat(b, &st)) continue;   // (not there, or this folder has its own)
        if (rename(a, b)) failed++; else moved++;
    }
    phone_log("the old package (discord): %d files moved in%s", moved, failed ? ", some could not be: its folder stays" : "");
    if (!failed) g_old_gone_at = mono_now() + 4;
}
void old_remove(void) {
    char p[560]; struct dirent *e; g_old_gone_at = 0;
    DIR *d = opendir(g_old_dir); if (!d) return;
    while ((e = readdir(d))) if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) { snprintf(p, sizeof p, "%s/%s", g_old_dir, e->d_name); unlink(p); }
    closedir(d);
    phone_log("the old package (discord): %s", rmdir(g_old_dir) ? "its folder could not be removed" : "removed");
}

static void draw(void) { if (g_redraw || M.rev != g_drawn_rev) { g_drawn_rev = M.rev; g_redraw = 0; render(); } }   // (g_mu held)

void app_init(void) {
    signal(SIGPIPE, SIG_IGN);
    pthread_attr_t at; pthread_attr_init(&at); pthread_attr_setstacksize(&at, 1024 * 1024); pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    pthread_t t; if (pthread_create(&t, &at, worker, NULL)) phone_log("no worker thread");
    if (pthread_create(&t, &at, toaster, NULL)) phone_log("no toast thread");
    pthread_attr_destroy(&at);
    { static const uint8_t dark[3] = {24, 26, 32}; dc_pic_pack(dark, 1, 1, g_pic_blank); }
    old_move_in();
    prefs_load();
    sign_in();
}

void app_tick(double now) {
    if (g_old_gone_at && mono_now() >= g_old_gone_at) old_remove();
    if (phone_trigger("retry")) sign_in();
    if (phone_trigger("probe")) enqueue(J_PROBE, 0, 0, NULL);
    if (phone_trigger("mictest")) enqueue(J_MIC, 0, 0, NULL);
    if (phone_trigger("phototest")) {              // looks for the newest photo and logs its size and age; sends nothing
        char p[420]; time_t t; long long size;
        for (int game = 1; game >= 0; game--) {
            if (photo_find(game, p, sizeof p, &t, &size)) phone_log("photo test: newest %s is %lld bytes, %ld s old", game ? "camera photo" : "screenshot", size, (long)(time(NULL) - t));
            else phone_log("photo test: no %s found", game ? "camera photo" : "screenshot");
        }
    }
    if (phone_trigger("vtest")) { const char *r = vc_selftest(); phone_log("voice self-test: %s", r[0] ? r : "ok"); }
    {   // the sound stream is open while the bot is in a voice channel (it plays with the phone put away too)
        static double redrawn; static int said;
        pthread_mutex_lock(&g_mu); int want = V.chan != 0; if (phone_trigger("vleave")) voice_leave("");
        if (V.chan && V.rejoin && g_gw) {             // a lost connection: out of the channel, in again (voice_event takes it from there)
            double t = mono_now();
            if (V.rejoin == 1 && t >= V.retry_at) { V.session[0] = V.token[0] = V.endpoint[0] = 0; V.fresh = 0; dc_gw_voice(g_gw, V.guild, 0, 0); V.rejoin = 2; V.retry_at = t + 3 * g_voice_retry_ms / 1000.0; }
            else if (V.rejoin == 2 && t >= V.retry_at) { dc_gw_voice(g_gw, V.guild, V.chan, V.mute); V.rejoin = 3; V.retry_at = t + 15; }
            else if (V.rejoin == 3 && t >= V.retry_at) { V.rejoin = 0; V.lost = 1; snprintf(V.why, sizeof V.why, "Discord did not answer"); V.why_page = g_page; enqueue(J_VOICE, 0, 0, NULL); }
        }
        pthread_mutex_unlock(&g_mu);
        if (want && g_audio <= 0 && (phone_host_caps() & PH_CAP_AUDIO)) {
            int h = phone_audio_open(PHONE_AUDIO_TV | PHONE_AUDIO_BACKGROUND); g_audio = h > 0 ? h : 0;
            if (!said) { said = 1; phone_log("voice: sound stream %s", h > 0 ? "open" : "not available"); }
        } else if (!want && g_audio > 0) { int h = g_audio; g_audio = 0; phone_audio_close(h); said = 0; }
        if (want && now - redrawn > (g_page == PG_VOICE ? 0.5 : 2)) { redrawn = now; g_redraw = 1; }   // (who is here, who is talking)
    }
    { int go = atomic_exchange(&g_goto, -1); if (go >= 0) phone_page(go); }   // (a conversation the worker opened)
    { int due = atomic_exchange(&g_pic_due, 0); if (due) { pthread_mutex_lock(&g_mu); phone_picture(PIC_VIEW, due == 1 ? g_pic_data : g_pic_blank, DC_PIC_BYTES); pthread_mutex_unlock(&g_mu); } }
    {   // the game camera's photos share themselves: a look every 3 s
        static double looked;
        if (now - looked > 3) {
            looked = now;
            pthread_mutex_lock(&g_mu); int on = g_share.chan && M.auth == AUTH_OK; pthread_mutex_unlock(&g_mu);
            if (on && !atomic_exchange(&g_share.busy, 1)) enqueue(J_SHARE, 0, 0, NULL);
        }
    }
    if (phone_trigger("sample")) { g_sample = !g_sample; g_redraw = 1; phone_log("sample rows %s", g_sample ? "on" : "off"); }
    pthread_mutex_lock(&g_mu);
    if (phone_trigger("dump"))
        phone_log("dump: auth %d, page %d, %d servers, %d DMs, %d channels (state %d), %d messages (state %d, more %d), err \"%s\", gateway %d, %d channel names, %d unread, %d toasts waiting",
                  M.auth, g_page, M.nguilds, M.ndms, M.nchans, M.chans_st, M.nmsgs, M.msgs_st, M.msgs_more, M.err, g_gw_state, R.nchans, g_nunread, g_ntoasts);
    if (phone_trigger("toast")) toast_add(0, 1, "Fruitcord", "", "This is a test toast", time(NULL), 0);
    if (phone_trigger("drop") && g_gw) { dc_gw_drop(g_gw); phone_log("dropping the gateway's connection"); }
    int offline = M.auth == AUTH_OFFLINE, auth = M.auth;
    pthread_mutex_unlock(&g_mu); setup_sync(auth); pthread_mutex_lock(&g_mu);
    if (g_page == PG_MESSAGES && now - g_aged_at > 30) { g_aged_at = now; g_redraw = 1; }   // the messages' ages move on
    draw();
    pthread_mutex_unlock(&g_mu);
    if (offline) { if (!g_retry_at) g_retry_at = now + 15; else if (now >= g_retry_at) { g_retry_at = 0; sign_in(); } } else g_retry_at = 0;
}

void app_event(int ev) {
    if (ev == PHONE_EV_SHOWN) { g_shown = 1; on_page(g_page); }
    else if (ev == PHONE_EV_HIDDEN) g_shown = 0;
    else if (ev == PHONE_EV_GAME) mic_gone();
    else if (ev >= PHONE_EV_PAGE(0) && ev < PHONE_EV_PAGE(16)) { pthread_mutex_lock(&g_mu); V.why[0] = 0; pthread_mutex_unlock(&g_mu); on_page(ev - PHONE_EV_PAGE(0)); }
    else if (ev >= EV_DC_ROW0 && ev < EV_DC_ROW0 + ROWS) on_row(ev - EV_DC_ROW0);
    else if (ev == EV_DC_PAGE || ev == (PHONE_EV_LEFT | EV_DC_PAGE)) on_turn(ev != EV_DC_PAGE);
    else if (ev == EV_DC_WRITE) on_write();
    else if (ev == EV_DC_PHOTO) on_photo(1);
    else if (ev == EV_DC_SHOT) on_photo(0);
    else if (ev == PHONE_EV_TEXT) on_text();
    else if (ev == EV_DC_REPLY) {
        char title[96] = "Reply"; int ok = 0;
        pthread_mutex_lock(&g_mu);
        int si = sel_index();
        if (si >= 0 && (M.chan.perms & DC_PERM_SEND)) { g_reply_to = g_sel; snprintf(title, sizeof title, "Reply to %s", M.msgs[si].author); ok = 1; }
        pthread_mutex_unlock(&g_mu);
        if (ok) { g_input = KB_MSG; phone_text_input(title, "", 255); }
    }
    else if (ev == EV_DC_QUICK || ev == EV_DC_MQUICK || ev == EV_DC_REACT) {   // the quick replies (from a message: as a reply to it), the reactions
        pthread_mutex_lock(&g_mu);
        int can = M.chan.id && (M.chan.perms & DC_PERM_SEND), sel = sel_index() >= 0;
        pthread_mutex_unlock(&g_mu);
        if (ev == EV_DC_QUICK && can) { g_reply_to = 0; phone_page(PG_QUICK); }
        else if (ev == EV_DC_MQUICK && can && sel) { g_reply_to = g_sel; phone_page(PG_QUICK); }
        else if (ev == EV_DC_REACT && sel) phone_page(PG_REACT);
    }
    else if (ev == EV_DC_EDIT) {                   // the bot's own message: the keyboard, with its text when that fits
        char init[256] = ""; int ok = 0;
        pthread_mutex_lock(&g_mu);
        int si = sel_index();
        if (si >= 0 && msg_mine(&M.msgs[si])) { const char *raw = dc_msg_raw(&M.msgs[si]); if (strlen(raw) < sizeof init) snprintf(init, sizeof init, "%s", raw); g_edit = g_sel; ok = 1; }
        pthread_mutex_unlock(&g_mu);
        if (ok) { g_input = KB_EDIT; phone_text_input("Edit your message", init, 255); }
    }
    else if (ev == EV_DC_DELETE) {                 // a second press within 5 s deletes
        static double armed; static snow armed_for; int go = 0; snow chan = 0, msg = 0; double t = mono_now();
        pthread_mutex_lock(&g_mu);
        int si = sel_index();
        if (si >= 0 && msg_mine(&M.msgs[si])) {
            if (armed_for == g_sel && t - armed < 5) { go = 1; chan = M.chan.id; msg = g_sel; armed_for = 0; M.sending = 1; M.err[0] = 0; }
            else { armed = t; armed_for = g_sel; snprintf(M.err, sizeof M.err, "Press Delete again to delete this message"); }
            M.rev++;
        }
        pthread_mutex_unlock(&g_mu);
        if (go) { enqueue(J_DELETE, chan, msg, NULL); phone_page(PG_MESSAGES); }
    }
    else if (ev == EV_DC_VIEW) {                   // the message's picture: its page, empty until the worker has it
        snow chan = 0, msg = 0;
        pthread_mutex_lock(&g_mu);
        int si = sel_index();
        if (si >= 0 && M.msgs[si].pic[0]) { chan = M.chan.id; msg = g_sel; g_pic_for = msg; g_pic_st = ST_LOADING; g_pic_due = 2; M.err[0] = 0; M.rev++; }
        pthread_mutex_unlock(&g_mu);
        if (msg) { enqueue(J_PIC, chan, msg, NULL); phone_page(PG_PICTURE); }
    }
    pthread_mutex_lock(&g_mu); draw(); pthread_mutex_unlock(&g_mu);
}
