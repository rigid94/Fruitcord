// model.c - Discord's JSON into the few things the app keeps (dc.h).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dc.h"
#include "json.h"

#define KEY(s) (!strcmp(k, s))

// A name as Discord sent it -> one the phone can show (no '~', which would start a text code; no emoji)
static void clean(char *s, size_t n) { char t[DC_NAME * 2]; snprintf(t, sizeof t, "%s", s); dc_text(s, n, t, DC_TXT_ONELINE, NULL, NULL); }

// {"id", "username", "global_name"}: the name people see
static void user_obj(js *j, snow *id, char *name, size_t n) {
    char k[32], user[DC_NAME] = "", global[DC_NAME] = ""; snow uid = 0;
    if (js_obj(j)) while (js_key(j, k, sizeof k)) {
        if (KEY("id")) uid = js_id(j); else if (KEY("username")) js_str(j, user, sizeof user);
        else if (KEY("global_name")) js_str(j, global, sizeof global); else js_skip(j);
    }
    if (id) *id = uid;
    if (name) { snprintf(name, n, "%s", global[0] ? global : user); clean(name, n); }
}

int dc_parse_user(const char *json, size_t n, dc_user *out) {
    js j; js_init(&j, json, n); memset(out, 0, sizeof *out);
    user_obj(&j, &out->id, out->name, sizeof out->name);
    return out->id && !j.err ? DC_OK : DC_EPARSE;
}

int dc_parse_guilds(const char *json, size_t n, dc_guild **out, int *count) {
    js j; js_init(&j, json, n); dc_guild *v = NULL; int c = 0, cap = 0; char k[32];
    *out = NULL; *count = 0;
    if (!js_arr(&j)) return DC_EPARSE;
    while (js_elem(&j)) {
        dc_guild g; memset(&g, 0, sizeof g);
        if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
            if (KEY("id")) g.id = js_id(&j); else if (KEY("name")) js_str(&j, g.name, sizeof g.name);
            else if (KEY("permissions")) g.perms = js_id(&j); else if (KEY("owner")) g.owner = js_bool(&j); else js_skip(&j);
        }
        if (!g.id) continue;
        clean(g.name, sizeof g.name);
        if (c == cap) { cap = cap ? cap * 2 : 32; dc_guild *nv = realloc(v, (size_t)cap * sizeof *v); if (!nv) { free(v); return DC_ENOMEM; } v = nv; }
        v[c++] = g;
    }
    if (j.err) { free(v); return DC_EPARSE; }
    *out = v; *count = c; return DC_OK;
}

int dc_parse_roles(const char *json, size_t n, snow **roles, int *count) {
    js j; js_init(&j, json, n); snow *v = NULL; int c = 0, cap = 0; char k[32];
    *roles = NULL; *count = 0;
    if (!js_obj(&j)) return DC_EPARSE;
    while (js_key(&j, k, sizeof k)) {
        if (KEY("roles") && js_type(&j) == '[') {
            js_arr(&j);
            while (js_elem(&j)) {
                if (c == cap) { cap = cap ? cap * 2 : 16; snow *nv = realloc(v, (size_t)cap * sizeof *v); if (!nv) { free(v); return DC_ENOMEM; } v = nv; }
                v[c++] = js_id(&j);
            }
        } else js_skip(&j);
    }
    if (j.err) { free(v); return DC_EPARSE; }
    *roles = v; *count = c; return DC_OK;
}

// ---- server channels
typedef struct { dc_channel ch; uint64_t ev_allow, ev_deny, role_allow, role_deny, me_allow, me_deny; } rawch;
static int by_pos(const void *a, const void *b) {
    const rawch *x = a, *y = b;
    if (x->ch.pos != y->ch.pos) return x->ch.pos < y->ch.pos ? -1 : 1;
    return x->ch.id < y->ch.id ? -1 : x->ch.id > y->ch.id;
}
static int texty(int type) { return type == DC_CH_TEXT || type == DC_CH_NEWS || type == DC_CH_VOICE || dc_is_forum(type); }   // (the ones the list shows)

int dc_parse_channels(const char *json, size_t n, const dc_guild *g, snow me, const snow *roles, int nroles,
                      dc_channel **out, int *count) {
    js j; js_init(&j, json, n); rawch *v = NULL; int c = 0, cap = 0; char k[40];
    *out = NULL; *count = 0;
    if (!js_arr(&j)) return DC_EPARSE;
    while (js_elem(&j)) {
        rawch r; memset(&r, 0, sizeof r); r.ch.guild = g->id;
        if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
            if (KEY("id")) r.ch.id = js_id(&j); else if (KEY("name")) js_str(&j, r.ch.name, sizeof r.ch.name);
            else if (KEY("type")) r.ch.type = (int)js_int(&j); else if (KEY("position")) r.ch.pos = (int)js_int(&j);
            else if (KEY("parent_id")) r.ch.parent = js_id(&j); else if (KEY("last_message_id")) r.ch.last_msg = js_id(&j);
            else if (KEY("permission_overwrites") && js_type(&j) == '[') {
                js_arr(&j);
                while (js_elem(&j)) {
                    snow id = 0; int type = 0; uint64_t allow = 0, deny = 0;
                    if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
                        if (KEY("id")) id = js_id(&j); else if (KEY("type")) type = (int)js_int(&j);
                        else if (KEY("allow")) allow = js_id(&j); else if (KEY("deny")) deny = js_id(&j); else js_skip(&j);
                    }
                    if (type == 1) { if (id == me) { r.me_allow = allow; r.me_deny = deny; } }
                    else if (id == g->id) { r.ev_allow = allow; r.ev_deny = deny; }
                    else for (int i = 0; i < nroles; i++) if (roles[i] == id) { r.role_allow |= allow; r.role_deny |= deny; break; }
                }
            } else js_skip(&j);
        }
        if (!r.ch.id) continue;
        clean(r.ch.name, sizeof r.ch.name);
        // my permissions here: the server's, then @everyone's overwrite, my roles', my own (Discord's order)
        uint64_t p = g->perms;
        if (g->owner || (p & DC_PERM_ADMIN)) p = ~0ULL;
        else { p = (p & ~r.ev_deny) | r.ev_allow; p = (p & ~r.role_deny) | r.role_allow; p = (p & ~r.me_deny) | r.me_allow; }
        r.ch.perms = p;
        if (c == cap) { cap = cap ? cap * 2 : 64; rawch *nv = realloc(v, (size_t)cap * sizeof *v); if (!nv) { free(v); return DC_ENOMEM; } v = nv; }
        v[c++] = r;
    }
    if (j.err) { free(v); return DC_EPARSE; }
    if (c) qsort(v, (size_t)c, sizeof *v, by_pos);
    dc_channel *o = malloc((size_t)(c ? c : 1) * sizeof *o); if (!o) { free(v); return DC_ENOMEM; }
    int m = 0;
    // every voice channel first, then the others; within each: the ones without a category, then category by category
    for (int voice = 1; voice >= 0; voice--) {
        for (int i = 0; i < c; i++)
            if (texty(v[i].ch.type) && (v[i].ch.type == DC_CH_VOICE) == voice && !v[i].ch.parent && (v[i].ch.perms & DC_PERM_VIEW)) o[m++] = v[i].ch;
        for (int a = 0; a < c; a++) {
            if (v[a].ch.type != DC_CH_CATEGORY) continue;
            for (int i = 0; i < c; i++)
                if (texty(v[i].ch.type) && (v[i].ch.type == DC_CH_VOICE) == voice && v[i].ch.parent == v[a].ch.id && (v[i].ch.perms & DC_PERM_VIEW)) {
                    o[m] = v[i].ch; snprintf(o[m].group, sizeof o[m].group, "%s", v[a].ch.name); m++;
                }
        }
    }
    free(v);
    *out = o; *count = m; return DC_OK;
}

// For the log: how many channels a server's list holds, how many of them are text channels
void dc_count_channels(const char *json, size_t n, int *total, int *text) {
    js j; js_init(&j, json, n); char k[40]; *total = *text = 0;
    if (!js_arr(&j)) return;
    while (js_elem(&j)) {
        int type = -1;
        if (js_obj(&j)) while (js_key(&j, k, sizeof k)) { if (KEY("type")) type = (int)js_int(&j); else js_skip(&j); }
        (*total)++; if (texty(type)) (*text)++;
    }
}

static int newest_first(const void *a, const void *b) {
    const dc_channel *x = a, *y = b;
    snow kx = x->last_msg ? x->last_msg : x->id, ky = y->last_msg ? y->last_msg : y->id;
    return kx > ky ? -1 : kx < ky;
}
int dc_parse_dms(const char *json, size_t n, dc_channel **out, int *count) {
    js j; js_init(&j, json, n); dc_channel *v = NULL; int c = 0, cap = 0; char k[40];
    *out = NULL; *count = 0;
    if (!js_arr(&j)) return DC_EPARSE;
    while (js_elem(&j)) {
        dc_channel ch; memset(&ch, 0, sizeof ch); char people[DC_NAME * 2] = ""; int np = 0;
        ch.perms = ~0ULL;
        if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
            if (KEY("id")) ch.id = js_id(&j); else if (KEY("name")) js_str(&j, ch.name, sizeof ch.name);
            else if (KEY("type")) ch.type = (int)js_int(&j); else if (KEY("last_message_id")) ch.last_msg = js_id(&j);
            else if (KEY("recipients") && js_type(&j) == '[') {
                js_arr(&j);
                while (js_elem(&j)) {
                    char nm[DC_NAME]; user_obj(&j, NULL, nm, sizeof nm);
                    size_t l = strlen(people);
                    if (nm[0] && l + strlen(nm) + 3 < sizeof people) { snprintf(people + l, sizeof people - l, "%s%s", np ? ", " : "", nm); np++; }
                }
            } else js_skip(&j);
        }
        if (!ch.id || (ch.type != DC_CH_DM && ch.type != DC_CH_GROUP)) continue;
        clean(ch.name, sizeof ch.name);
        if (!ch.name[0]) snprintf(ch.name, sizeof ch.name, "%s", people[0] ? people : "Unnamed");
        if (ch.type == DC_CH_GROUP) snprintf(ch.group, sizeof ch.group, "Group");
        if (c == cap) { cap = cap ? cap * 2 : 32; dc_channel *nv = realloc(v, (size_t)cap * sizeof *v); if (!nv) { free(v); return DC_ENOMEM; } v = nv; }
        v[c++] = ch;
    }
    if (j.err) { free(v); return DC_EPARSE; }
    if (c) qsort(v, (size_t)c, sizeof *v, newest_first);
    *out = v; *count = c; return DC_OK;
}

// ---- messages
typedef struct { dc_user u[16]; int n; dc_name_fn next; void *next_ctx; } mentions;
static const char *mention_name(void *ctx, char kind, snow id) {
    mentions *m = ctx;
    if (kind == '@') for (int i = 0; i < m->n; i++) if (m->u[i].id == id) return m->u[i].name;
    return m->next ? m->next(m->next_ctx, kind, id) : NULL;
}
static const char *system_text(int type) {
    switch (type) {
    case 1: return "added someone to the group"; case 2: return "removed someone from the group"; case 3: return "started a call";
    case 4: return "changed the channel name"; case 5: return "changed the channel icon"; case 6: return "pinned a message";
    case 7: return "joined the server"; case 8: case 9: case 10: case 11: return "boosted the server";
    case 12: return "followed a channel"; case 18: return "started a thread"; case 46: return "started a poll";
    default: return NULL;
    }
}
static int message_obj(js *j, dc_msg *m, dc_name_fn names, void *ctx) {
    char k[40]; char *content = NULL; mentions mn; mn.n = 0; mn.next = names; mn.next_ctx = ctx;
    int nattach = 0, nembed = 0, nsticker = 0; char attach[80] = "", embed[120] = "", nick[48] = "";
    char *ref_content = NULL;
    memset(m, 0, sizeof *m);
    if (!js_obj(j)) return DC_EPARSE;
    while (js_key(j, k, sizeof k)) {
        if (KEY("id")) m->id = js_id(j);
        else if (KEY("type")) m->type = (int)js_int(j);
        else if (KEY("content")) { free(content); content = js_strdup(j); }
        else if (KEY("author")) user_obj(j, &m->author_id, m->author, sizeof m->author);
        else if (KEY("webhook_id")) m->webhook = js_id(j);
        else if (KEY("reactions") && js_type(j) == '[') {
            js_arr(j);
            while (js_elem(j)) {
                int count = 0, me = 0; char en[40] = ""; snow eid = 0;
                if (js_obj(j)) while (js_key(j, k, sizeof k)) {
                    if (KEY("count")) count = (int)js_int(j); else if (KEY("me")) me = js_bool(j);
                    else if (KEY("emoji")) { if (js_obj(j)) while (js_key(j, k, sizeof k)) { if (KEY("id")) eid = js_id(j); else if (KEY("name")) js_str(j, en, sizeof en); else js_skip(j); } }
                    else js_skip(j);
                }
                if (m->nreact < DC_REACTS && count > 0) { dc_emoji_name(m->react[m->nreact].name, sizeof m->react[0].name, en, eid); m->react[m->nreact].count = count; m->react[m->nreact].me = me; m->nreact++; }
            }
        }
        else if (KEY("member")) {   // the server nickname (gateway messages carry it)
            if (js_obj(j)) while (js_key(j, k, sizeof k)) { if (KEY("nick")) js_str(j, nick, sizeof nick); else js_skip(j); }
        }
        else if (KEY("mentions") && js_type(j) == '[') {
            js_arr(j);
            while (js_elem(j)) { dc_user u; user_obj(j, &u.id, u.name, sizeof u.name); if (mn.n < 16 && u.id) mn.u[mn.n++] = u; }
        }
        else if (KEY("attachments") && js_type(j) == '[') {
            js_arr(j);
            while (js_elem(j)) {
                char fn[80] = "", ct[40] = "", url[sizeof m->pic] = ""; int w = 0, h = 0;
                if (js_obj(j)) while (js_key(j, k, sizeof k)) {
                    if (KEY("filename")) js_str(j, fn, sizeof fn); else if (KEY("content_type")) js_str(j, ct, sizeof ct);
                    else if (KEY("proxy_url")) { char *u = js_strdup(j); if (u && strlen(u) < sizeof url) snprintf(url, sizeof url, "%s", u); free(u); }
                    else if (KEY("width")) w = (int)js_int(j); else if (KEY("height")) h = (int)js_int(j); else js_skip(j);
                }
                if (!m->pic[0] && w > 0 && h > 0 && !strncmp(ct, "image/", 6) && !strncmp(url, "https://", 8)) { snprintf(m->pic, sizeof m->pic, "%s", url); m->pic_w = w; m->pic_h = h; }
                if (!nattach++) snprintf(attach, sizeof attach, "%s", fn);
            }
        }
        else if (KEY("embeds") && js_type(j) == '[') {
            js_arr(j);
            while (js_elem(j)) {
                char title[120] = "", desc[120] = "";
                if (js_obj(j)) while (js_key(j, k, sizeof k)) {
                    if (KEY("title")) js_str(j, title, sizeof title); else if (KEY("description")) js_str(j, desc, sizeof desc); else js_skip(j);
                }
                if (!nembed++) snprintf(embed, sizeof embed, "%s", title[0] ? title : desc);
            }
        }
        else if (KEY("sticker_items") && js_type(j) == '[') { js_arr(j); while (js_elem(j)) { js_skip(j); nsticker++; } }
        else if (KEY("referenced_message")) {
            if (js_obj(j)) while (js_key(j, k, sizeof k)) {
                if (KEY("author")) user_obj(j, NULL, m->reply_to, sizeof m->reply_to);
                else if (KEY("content")) { free(ref_content); ref_content = js_strdup(j); } else js_skip(j);
            }
        }
        else js_skip(j);
    }
    if (j->err || !m->id) { free(content); free(ref_content); return DC_EPARSE; }
    clean(nick, sizeof nick);
    if (nick[0]) snprintf(m->author, sizeof m->author, "%s", nick);
    if (!m->author[0]) snprintf(m->author, sizeof m->author, "Unknown");

    // the whole text: the content, then what came with it, one thing a line
    size_t cap = (content ? strlen(content) : 0) * 2 + 1024; char *full = malloc(cap), *raw = malloc(cap);
    if (!full || !raw) { free(full); free(raw); free(content); free(ref_content); return DC_ENOMEM; }
    size_t o = 0; const char *sys = system_text(m->type);
    raw[0] = 0;
#define ADD(...) do { if (o < cap) o += (size_t)snprintf(raw + o, cap - o, __VA_ARGS__); if (o >= cap) o = cap - 1; } while (0)
    if (sys) ADD("%s", sys);
    if (content && content[0]) ADD("%s%s", o ? "\n" : "", content);
    if (nattach) { if (nattach == 1) ADD("%s[File: %s]", o ? "\n" : "", attach[0] ? attach : "attachment"); else ADD("%s[%d files: %s, ...]", o ? "\n" : "", nattach, attach); }
    if (nembed && embed[0]) ADD("%s[Link: %s]", o ? "\n" : "", embed);
    else if (nembed && !(content && content[0])) ADD("%s[Embed]", o ? "\n" : "");
    if (nsticker) ADD("%s[Sticker]", o ? "\n" : "");
    if (!o) ADD("(empty message)");
#undef ADD
    dc_text(full, cap, raw, DC_TXT_RICH, mention_name, &mn);
    dc_text(m->line, sizeof m->line, raw, DC_TXT_ONELINE, mention_name, &mn);
    {   // the content as Discord has it goes behind the cleaned text (dc_msg_raw)
        size_t fl = strlen(full), cl = content ? strlen(content) : 0; char *both = realloc(full, fl + cl + 2);
        if (!both) { free(full); free(raw); free(content); free(ref_content); return DC_ENOMEM; }
        memcpy(both + fl + 1, content ? content : "", cl); both[fl + 1 + cl] = 0; full = both;
    }
    m->text = full;
    free(raw); free(content); free(ref_content);
    return DC_OK;
}

int dc_parse_message(const char *json, size_t n, dc_msg *out, dc_name_fn names, void *ctx) {
    js j; js_init(&j, json, n);
    return message_obj(&j, out, names, ctx);
}
int dc_parse_messages(const char *json, size_t n, dc_msg **out, int *count, dc_name_fn names, void *ctx) {
    js j; js_init(&j, json, n); dc_msg *v = NULL; int c = 0, cap = 0;
    *out = NULL; *count = 0;
    if (!js_arr(&j)) return DC_EPARSE;
    while (js_elem(&j)) {
        dc_msg m; int e = message_obj(&j, &m, names, ctx);
        if (e == DC_ENOMEM) { dc_free_messages(v, c); return e; }
        if (e) continue;
        if (c == cap) { cap = cap ? cap * 2 : 64; dc_msg *nv = realloc(v, (size_t)cap * sizeof *v); if (!nv) { free(m.text); dc_free_messages(v, c); return DC_ENOMEM; } v = nv; }
        v[c++] = m;
    }
    if (j.err) { dc_free_messages(v, c); return DC_EPARSE; }
    *out = v; *count = c; return DC_OK;
}
void dc_free_messages(dc_msg *m, int count) {
    if (!m) return;
    for (int i = 0; i < count; i++) free(m[i].text);
    free(m);
}

// ---- threads, sounds, people, webhooks
static int newer_first(const void *a, const void *b) { const dc_channel *x = a, *y = b; return x->id > y->id ? -1 : x->id < y->id; }
int dc_add_threads(const char *json, size_t n, dc_channel **chans, int *count) {
    js j; js_init(&j, json, n); char k[40]; dc_channel *t = NULL; int nt = 0, cap = 0;
    if (!js_obj(&j)) return DC_EPARSE;
    while (js_key(&j, k, sizeof k)) {
        if (!(KEY("threads") && js_type(&j) == '[')) { js_skip(&j); continue; }
        js_arr(&j);
        while (js_elem(&j)) {
            dc_channel c; memset(&c, 0, sizeof c); int archived = 0, locked = 0;
            if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
                if (KEY("id")) c.id = js_id(&j); else if (KEY("parent_id")) c.parent = js_id(&j); else if (KEY("name")) js_str(&j, c.name, sizeof c.name);
                else if (KEY("type")) c.type = (int)js_int(&j); else if (KEY("last_message_id")) c.last_msg = js_id(&j);
                else if (KEY("thread_metadata")) {
                    if (js_obj(&j)) while (js_key(&j, k, sizeof k)) { if (KEY("archived")) archived = js_bool(&j); else if (KEY("locked")) locked = js_bool(&j); else js_skip(&j); }
                } else js_skip(&j);
            }
            if (!c.id || !c.parent || !dc_is_thread(c.type) || archived) continue;
            clean(c.name, sizeof c.name); c.pos = locked;
            if (nt == cap) { cap = cap ? cap * 2 : 32; dc_channel *nv = realloc(t, (size_t)cap * sizeof *t); if (!nv) { free(t); return DC_ENOMEM; } t = nv; }
            t[nt++] = c;
        }
    }
    if (j.err) { free(t); return DC_EPARSE; }
    if (!nt) { free(t); return DC_OK; }
    qsort(t, (size_t)nt, sizeof *t, newer_first);
    dc_channel *o = malloc((size_t)(*count + nt) * sizeof *o); if (!o) { free(t); return DC_ENOMEM; }
    int m = 0;
    for (int i = 0; i < *count; i++) {
        const dc_channel *p = &(*chans)[i]; o[m++] = *p;
        for (int a = 0; a < nt; a++) if (t[a].parent == p->id) {
            dc_channel c = t[a]; c.guild = p->guild;
            c.perms = p->perms & ~DC_PERM_SEND; if ((p->perms & DC_PERM_THREAD_SEND) && !c.pos) c.perms |= DC_PERM_SEND;
            c.pos = 0; snprintf(c.group, sizeof c.group, dc_is_forum(p->type) ? "Post in %.50s" : "Thread in #%.48s", p->name);
            o[m++] = c;
        }
    }
    free(t); free(*chans); *chans = o; *count = m; return DC_OK;
}

int dc_parse_sounds(const char *json, size_t n, dc_sound **out, int *count) {
    js j; js_init(&j, json, n); char k[40]; dc_sound *v = NULL; int c = 0, cap = 0, in_obj = 0;
    *out = NULL; *count = 0;
    if (js_type(&j) == '{') {   // {"items": [...]}
        if (!js_obj(&j)) return DC_EPARSE;
        while (js_key(&j, k, sizeof k)) { if (KEY("items") && js_type(&j) == '[') { in_obj = 1; break; } js_skip(&j); }
        if (!in_obj) return j.err ? DC_EPARSE : DC_OK;
    }
    if (!js_arr(&j)) return DC_EPARSE;
    while (js_elem(&j)) {
        dc_sound s; memset(&s, 0, sizeof s); int available = 1; char name[80] = "";
        if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
            if (KEY("sound_id")) s.id = js_id(&j); else if (KEY("guild_id")) s.guild = js_id(&j); else if (KEY("name")) js_str(&j, name, sizeof name);
            else if (KEY("available")) available = js_bool(&j); else js_skip(&j);
        }
        if (!s.id || !available) continue;
        dc_text(s.name, sizeof s.name, name, DC_TXT_ONELINE, NULL, NULL); if (!s.name[0]) snprintf(s.name, sizeof s.name, "Sound");
        if (c == cap) { cap = cap ? cap * 2 : 32; dc_sound *nv = realloc(v, (size_t)cap * sizeof *v); if (!nv) { free(v); return DC_ENOMEM; } v = nv; }
        v[c++] = s;
    }
    if (j.err) { free(v); return DC_EPARSE; }
    *out = v; *count = c; return DC_OK;
}

// A user object, or a member object with its "user" inside: the nickname, else the name people see
typedef struct { snow id; char name[DC_NAME], avatar[80]; int bot; } person;
static void person_obj(js *j, person *p) {
    char k[32], user[DC_NAME] = "", global[DC_NAME] = "", nick[DC_NAME] = "", av[80] = ""; person in; int has_user = 0;
    memset(p, 0, sizeof *p); memset(&in, 0, sizeof in);
    if (js_obj(j)) while (js_key(j, k, sizeof k)) {
        if (KEY("id")) p->id = js_id(j); else if (KEY("username")) js_str(j, user, sizeof user);
        else if (KEY("global_name")) js_str(j, global, sizeof global); else if (KEY("nick")) js_str(j, nick, sizeof nick);
        else if (KEY("avatar")) js_str(j, av, sizeof av); else if (KEY("bot")) p->bot = js_bool(j);
        else if (KEY("user")) { person_obj(j, &in); has_user = 1; } else js_skip(j);
    }
    if (has_user) { p->id = in.id; p->bot = in.bot; snprintf(p->avatar, sizeof p->avatar, "%s", in.avatar); snprintf(p->name, sizeof p->name, "%s", in.name); }
    else { snprintf(p->avatar, sizeof p->avatar, "%s", av); snprintf(p->name, sizeof p->name, "%s", global[0] ? global : user); }
    if (nick[0]) snprintf(p->name, sizeof p->name, "%s", nick);
    clean(p->name, sizeof p->name);
    for (char *c = p->avatar; *c; c++) if (!((*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '_')) { p->avatar[0] = 0; break; }   // (a hash: it goes into a URL)
}
int dc_parse_members(const char *json, size_t n, dc_member **out, int *count) {
    js j; js_init(&j, json, n); dc_member *v = NULL; int c = 0, cap = 0;
    *out = NULL; *count = 0;
    if (!js_arr(&j)) return DC_EPARSE;
    while (js_elem(&j)) {
        person p; person_obj(&j, &p); if (!p.id) continue;
        if (c == cap) { cap = cap ? cap * 2 : 32; dc_member *nv = realloc(v, (size_t)cap * sizeof *v); if (!nv) { free(v); return DC_ENOMEM; } v = nv; }
        v[c].id = p.id; v[c].bot = p.bot; snprintf(v[c].name, sizeof v[c].name, "%s", p.name[0] ? p.name : "Unnamed"); c++;
    }
    if (j.err) { free(v); return DC_EPARSE; }
    *out = v; *count = c; return DC_OK;
}
int dc_parse_person(const char *json, size_t n, snow *id, char *name, size_t nn, char *avatar, size_t an) {
    js j; js_init(&j, json, n); person p; person_obj(&j, &p);
    if (j.err || !p.id) return DC_EPARSE;
    if (id) *id = p.id;
    snprintf(name, nn, "%s", p.name);
    if (p.avatar[0]) snprintf(avatar, an, "https://cdn.discordapp.com/avatars/%llu/%s.png?size=128", (unsigned long long)p.id, p.avatar); else avatar[0] = 0;
    return DC_OK;
}
static int hook_obj(js *j, snow app, dc_hook *out) {   // 0: this is one of ours, with its token
    char k[32]; dc_hook h; memset(&h, 0, sizeof h); int type = 0; snow by = 0, user = 0;
    if (js_obj(j)) while (js_key(j, k, sizeof k)) {
        if (KEY("id")) h.id = js_id(j); else if (KEY("type")) type = (int)js_int(j); else if (KEY("token")) js_str(j, h.token, sizeof h.token);
        else if (KEY("application_id")) by = js_id(j);
        else if (KEY("user")) { person p; person_obj(j, &p); user = p.id; } else js_skip(j);
    }
    if (!h.id || type != 1 || !h.token[0] || !dc_token_ok(h.token) || (by != app && user != app)) return -1;
    *out = h; return 0;
}
int dc_parse_hook(const char *json, size_t n, snow app, dc_hook *out) {
    js j; js_init(&j, json, n); int found = -1;
    memset(out, 0, sizeof *out);
    if (js_type(&j) != '[') return hook_obj(&j, app, out);
    js_arr(&j);
    while (js_elem(&j)) { dc_hook h; if (!hook_obj(&j, app, &h) && found) { *out = h; found = 0; } }
    return found;
}
