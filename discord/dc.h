// dc.h - the Discord side of the app: what it keeps of servers, channels and messages (model.c), text made safe for
// the phone's labels (text.c) and the REST API (rest.c).
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef uint64_t snow;                                  // a Discord id
#define DC_NAME 64
#define DC_EPOCH_MS 1420070400000LL
static inline int64_t dc_snow_time(snow id) { return (int64_t)(((id >> 22) + DC_EPOCH_MS) / 1000); }   // when it was made (unix s)

// ---- text.c
#define DC_TXT_ONELINE 1     // line breaks become spaces (list rows)
#define DC_TXT_RICH    2     // line breaks become the game's "~n~" (a rich=True label)
// Names for <@id> ('@'), <#id> ('#') and <@&id> ('&') in a message; NULL: not known
typedef const char *(*dc_name_fn)(void *ctx, char kind, snow id);
// in -> out (n bytes with the 0): mentions and custom emoji as readable names, no '~' (it breaks the game's text
// codes), no characters the phone's font lacks (emoji), markdown's ** and ` dropped. Cut with "..." at a character
// when it doesn't fit. Returns the bytes written.
size_t dc_text(char *out, size_t n, const char *in, int flags, dc_name_fn names, void *ctx);
void dc_age(char *out, size_t n, int64_t then, int64_t now);    // "now", "5m", "3h", "2d", "Dec 3"
// Split a long text for several labels: up to max_parts pieces of at most part_n - 1 bytes, cut at a line break or a
// space where there is one. parts: max_parts buffers of part_n bytes. Returns how many were used.
int dc_split(const char *text, char *parts, int max_parts, size_t part_n);

// ---- model.c
enum { DC_CH_TEXT = 0, DC_CH_DM = 1, DC_CH_VOICE = 2, DC_CH_GROUP = 3, DC_CH_CATEGORY = 4, DC_CH_NEWS = 5,
       DC_CH_THREAD_NEWS = 10, DC_CH_THREAD = 11, DC_CH_THREAD_PRIVATE = 12, DC_CH_STAGE = 13, DC_CH_FORUM = 15, DC_CH_MEDIA = 16 };
static inline int dc_is_thread(int type) { return type >= DC_CH_THREAD_NEWS && type <= DC_CH_THREAD_PRIVATE; }
static inline int dc_is_forum(int type) { return type == DC_CH_FORUM || type == DC_CH_MEDIA; }
#define DC_PERM_ADMIN  (1ULL << 3)
#define DC_PERM_REACT  (1ULL << 6)
#define DC_PERM_VIEW   (1ULL << 10)
#define DC_PERM_SEND   (1ULL << 11)
#define DC_PERM_ATTACH (1ULL << 15)
#define DC_PERM_HISTORY (1ULL << 16)
#define DC_PERM_WEBHOOKS (1ULL << 29)
#define DC_PERM_THREAD_SEND (1ULL << 38)
#define DC_PERM_SOUNDBOARD (1ULL << 42)

typedef struct { snow id; char name[DC_NAME]; } dc_user;
#define DC_REACTS 6
typedef struct {
    snow id; char name[DC_NAME];
    uint64_t perms;            // mine in the server, before channel overwrites
    int owner;
} dc_guild;
typedef struct {
    snow id, guild, parent, last_msg;
    int type, pos;
    char name[DC_NAME];
    char group[DC_NAME];       // its category's name ("" for none; DMs: "")
    uint64_t perms;            // mine in this channel
} dc_channel;
typedef struct {
    snow id, author_id;
    int type;                  // Discord's message type (0 default, 19 reply, ...)
    char author[48];
    char reply_to[48];         // the author it answers ("" for none)
    char line[256];            // the row text: one line, cleaned
    char *text;                // the whole message for the details page: cleaned, "~n~" line breaks
    snow webhook;              // the webhook that posted it (0: a person or a bot)
    struct { char name[20]; int count, me; } react[DC_REACTS]; int nreact;   // its reactions (name: dc_emoji_name)
    char pic[480];             // its first picture, by Discord's proxy ("": none)
    int pic_w, pic_h;          // its size as Discord gave it
} dc_msg;

int dc_parse_user(const char *json, size_t n, dc_user *out);                       // 0 ok
int dc_parse_guilds(const char *json, size_t n, dc_guild **out, int *count);       // GET /users/@me/guilds
int dc_parse_roles(const char *json, size_t n, snow **roles, int *count);          // GET /guilds/{id}/members/{user}
// GET /guilds/{id}/channels -> the channels I can see: every voice channel first, then the others, each part in the
// order Discord shows them (uncategorised first, then each category's). me, roles: for the permission overwrites.
int dc_parse_channels(const char *json, size_t n, const dc_guild *g, snow me, const snow *roles, int nroles,
                      dc_channel **out, int *count);
int dc_parse_dms(const char *json, size_t n, dc_channel **out, int *count);        // an array of DM channel objects, newest first
// GET /guilds/{id}/threads/active into the list (*chans grows): each open thread after its channel, the newest first,
// group "Thread in #channel" (a forum's: "Post in forum"); the bot may write there when the channel lets it write in
// threads and the thread isn't locked.
int dc_add_threads(const char *json, size_t n, dc_channel **chans, int *count);
typedef struct { snow id, guild; char name[40]; } dc_sound;                        // guild 0: one of Discord's own
int dc_parse_sounds(const char *json, size_t n, dc_sound **out, int *count);       // {"items": [...]} or a bare array; only the available ones
typedef struct { snow id; char name[48]; int bot; } dc_member;
int dc_parse_members(const char *json, size_t n, dc_member **out, int *count);     // GET /guilds/{id}/members/search
// A user object or a server member object -> the name people see (the nickname first) and the avatar's address ("": none)
int dc_parse_person(const char *json, size_t n, snow *id, char *name, size_t nn, char *avatar, size_t an);
typedef struct { snow id; char token[100]; } dc_hook;
// One webhook object, or GET /channels/{id}/webhooks's array: the first incoming webhook made by application app that
// comes with its token. 0: found.
int dc_parse_hook(const char *json, size_t n, snow app, dc_hook *out);
// emoji the phone's font doesn't have, by name
typedef struct { const char *utf8, *name; } dc_emoji;
extern const dc_emoji DC_EMOJI[]; extern const int DC_NEMOJI;                      // the ones the app offers as reactions
void dc_emoji_name(char *out, size_t n, const char *name, snow id);                // a reaction's emoji as text (a custom one: its name)
// GET /channels/{id}/messages (newest first, as Discord sends them). names: for <#id> (mentioned users come with
// each message).
int dc_parse_messages(const char *json, size_t n, dc_msg **out, int *count, dc_name_fn names, void *ctx);
int dc_parse_message(const char *json, size_t n, dc_msg *out, dc_name_fn names, void *ctx);   // one message object
void dc_free_messages(dc_msg *m, int count);

// ---- a message's picture for the phone (pic.c): 256 x 256, BC7 mode 6 in the texture's tiled order
#define DC_PIC_SIDE 256
#define DC_PIC_BYTES (DC_PIC_SIDE * DC_PIC_SIDE)          // (a 4 x 4 block: 16 bytes)
// url: the message's pic; w, h: its size. No token goes along. why: a line for the log (no address in it).
int dc_pic_load(const char *url, int w, int h, uint8_t *out, char *why, size_t wn);
int dc_pic_decode(const void *file, size_t n, uint8_t *out);            // a JPEG, PNG or GIF file -> out
int dc_pic_pack(const uint8_t *rgb, int w, int h, uint8_t *out);        // RGB pixels of any size -> out (whole, centered)
void dc_pic_unpack_block(const uint8_t in[16], uint8_t px[16][4]);      // tests: one block back to RGBA
int dc_pic_block_at(int bx, int by);                                    // tests: where block (bx, by) lies in out, in blocks
void dc_pic_endpoint(const char *host, int port, int tls);              // tests: where pictures come from ("": Discord)
static inline const char *dc_msg_raw(const dc_msg *m) { return m->text ? m->text + strlen(m->text) + 1 : ""; }   // the content as Discord has it (a parsed message's)

// ---- rest.c: Discord's REST API as a bot ("Authorization: Bot <token>")
// What the app calls itself to Discord, in the form Discord asks of bots: DiscordBot (url, version). There is no
// project page yet: put its address in place of the description when there is one.
#define DC_AGENT "DiscordBot (Fruitcord: a FruitBasket app for the GTA VI phone, 0.6)"
enum { DC_OK = 0, DC_ENET = -1, DC_EAUTH = -2, DC_EFORBIDDEN = -3, DC_ENOTFOUND = -4, DC_ERATE = -5, DC_EHTTP = -6,
       DC_ECAPTCHA = -7, DC_ENOMEM = -8, DC_EPARSE = -9, DC_ETOOBIG = -10 };
typedef struct dc_rest dc_rest;
dc_rest *dc_rest_new(const char *token);
void dc_rest_free(dc_rest *r);
void dc_rest_endpoint(const char *host, int port, int tls);    // tests: another server (default discord.com:443, TLS)
// path: after /api/v10. *body: the answer (free it), also on DC_EHTTP-like failures when the server sent one (may be NULL).
int dc_rest_get(dc_rest *r, const char *path, char **body, size_t *len);
int dc_rest_post(dc_rest *r, const char *path, const char *json, char **body, size_t *len);
int dc_rest_send(dc_rest *r, const char *method, const char *path, const char *json, char **body, size_t *len);   // PUT, PATCH, DELETE (json may be NULL)
int dc_rest_upload(dc_rest *r, const char *path, const char *filename, const char *mime, const void *data, size_t n, char **body, size_t *len);   // one file as a message
const char *dc_rest_why(dc_rest *r);                           // the last failure, for the log and the screen
const char *dc_strerror(int e);

// ---- gateway.c: Discord's live connection (WebSocket, JSON), as a bot. One thread per connection object: it
// identifies with the token and DC_INTENTS, keeps the heartbeat going, and after a lost connection resumes the session
// (or starts a new one) by itself.
// GUILDS, GUILD_VOICE_STATES, GUILD_MESSAGES, GUILD_MESSAGE_REACTIONS, DIRECT_MESSAGES, DIRECT_MESSAGE_REACTIONS,
// MESSAGE_CONTENT (the bot's page must allow that one)
#define DC_INTENTS (1 << 0 | 1 << 7 | 1 << 9 | 1 << 10 | 1 << 12 | 1 << 13 | 1 << 15)
enum { DC_GW_CONNECTING, DC_GW_LIVE, DC_GW_DOWN, DC_GW_REFUSED };   // REFUSED: Discord won't have this token; the thread ended
typedef struct {   // all called on the gateway's thread
    void (*state)(void *ctx, int state, const char *why);
    void (*ready)(void *ctx, const char *d, size_t n);                       // a new session's READY ("d", JSON): its GUILD_CREATEs follow
    void (*event)(void *ctx, const char *type, const char *d, size_t n);     // every other dispatch
} dc_gw_cb;
typedef struct dc_gw dc_gw;
dc_gw *dc_gw_start(const char *token, const dc_gw_cb *cb, void *ctx);
void dc_gw_stop(dc_gw *g);                                     // returns when its thread is gone (a moment; NULL is fine)
// Ask to join a voice channel (channel 0: leave the one in that server). Sent by the gateway's thread within a moment,
// once it is live; Discord answers with VOICE_STATE_UPDATE (the session id) and VOICE_SERVER_UPDATE (where to connect).
void dc_gw_voice(dc_gw *g, snow guild, snow channel, int mute);       // mute: the bot shows as muted to the others
// What the bot shows as playing ("": nothing). Sent with the sign-in and again when it changes.
void dc_gw_presence(dc_gw *g, const char *playing);
void dc_gw_drop(dc_gw *g);                                     // cut the connection as a network failure would (tests, the "drop" trigger)
void dc_gw_endpoint(const char *host, int port, int tls);      // tests: another server (default gateway.discord.gg:443, TLS)
void dc_gw_test_backoff(int ms);                               // tests: the first wait before reconnecting (default 1000)
// 1: only characters a token has (safe in a header, in JSON and in a URL)
static inline int dc_token_ok(const char *t) {
    if (!t || !t[0]) return 0;
    for (; *t; t++) if (!((*t >= 'A' && *t <= 'Z') || (*t >= 'a' && *t <= 'z') || (*t >= '0' && *t <= '9') || *t == '.' || *t == '_' || *t == '-')) return 0;
    return 1;
}

// ---- ready.c: what the app keeps of the gateway's payloads
typedef struct { snow id, guild; char name[40]; } dc_chanref;              // a server's channel: for names and for whose it is
typedef struct { snow chan, guild; int mentions; } dc_unread;              // a channel with something new since the app started (the app counts)
typedef struct { dc_chanref *chans; int nchans, nguilds; } dc_ready;       // the servers the session told about (a GUILD_CREATE each)
// A GUILD_CREATE's (or GUILD_DELETE's) "d" -> that server's channel names, alone in *out (dc_ready_free it); *guild:
// its id. 0 ok. An unavailable server gives nothing (out->nguilds 0).
int dc_parse_guild_info(const char *d, size_t n, dc_ready *out, snow *guild);
int dc_ready_merge(dc_ready *into, dc_ready *one, snow guild);            // one server's (from dc_parse_guild_info; emptied) in place of what was held for it. 0 ok
void dc_ready_drop(dc_ready *r, snow guild);                               // forget a server
void dc_ready_free(dc_ready *r);
void dc_count_channels(const char *json, size_t n, int *total, int *text);    // for the log
// A MESSAGE_CREATE's "d": the message, where it was written, and whether it mentions user me or user also (0: nobody else)
typedef struct { dc_msg msg; snow chan, guild; int mentions_me; } dc_event_msg;
int dc_parse_event_msg(const char *d, size_t n, snow me, snow also, dc_event_msg *out, dc_name_fn names, void *ctx);   // 0 ok (free msg.text)
typedef struct { snow guild, chan, user; char name[40]; int mute; } dc_vstate;     // someone in a voice channel (chan 0: they left)
int dc_parse_guild_voice(const char *d, size_t n, dc_vstate **out, int *count);    // a GUILD_CREATE's "d": who is in its voice channels
int dc_parse_voice_state(const char *d, size_t n, dc_vstate *out);                 // a VOICE_STATE_UPDATE's "d"
typedef struct { snow id, user; char token[320], name[33], who[48], text[256]; } dc_interaction;   // a slash command: its name, who used it, its first text option
int dc_parse_interaction(const char *d, size_t n, dc_interaction *out);            // an INTERACTION_CREATE's "d" (0: a command)
typedef struct { snow chan, msg, user; char name[20]; } dc_reaction;
int dc_parse_reaction(const char *d, size_t n, dc_reaction *out);                  // MESSAGE_REACTION_ADD / _REMOVE
int dc_parse_event_ids(const char *d, size_t n, snow *id, snow *chan, snow *guild);   // MESSAGE_DELETE, GUILD_DELETE: "id" or "message_id", "channel_id", "guild_id"
