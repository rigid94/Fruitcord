// ready.c - the gateway's payloads the app reads (dc.h): a server as its GUILD_CREATE tells it (most of it skipped)
// and the message events.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dc.h"
#include "json.h"

#define KEY(s) (!strcmp(k, s))

int dc_parse_guild_info(const char *d, size_t n, dc_ready *out, snow *guild) {
    js j; js_init(&j, d, n); char k[40]; snow gid = 0; int unavailable = 0, cap = 0;
    memset(out, 0, sizeof *out); *guild = 0;
    if (!js_obj(&j)) return DC_EPARSE;
    while (js_key(&j, k, sizeof k)) {
        if (KEY("id")) gid = js_id(&j);
        else if (KEY("unavailable")) unavailable = js_bool(&j);
        else if (KEY("channels") && js_type(&j) == '[') {
            js_arr(&j);
            while (js_elem(&j)) {
                dc_chanref c; memset(&c, 0, sizeof c); char name[DC_NAME] = "";
                if (js_obj(&j)) while (js_key(&j, k, sizeof k)) { if (KEY("id")) c.id = js_id(&j); else if (KEY("name")) js_str(&j, name, sizeof name); else js_skip(&j); }
                if (!c.id) continue;
                dc_text(c.name, sizeof c.name, name, DC_TXT_ONELINE, NULL, NULL);
                if (out->nchans == cap) { int nc = cap ? cap * 2 : 64; dc_chanref *nv = realloc(out->chans, (size_t)nc * sizeof *nv); if (!nv) { dc_ready_free(out); return DC_ENOMEM; } out->chans = nv; cap = nc; }
                out->chans[out->nchans++] = c;
            }
        } else js_skip(&j);
    }
    if (j.err || !gid) { dc_ready_free(out); return DC_EPARSE; }
    *guild = gid;
    if (unavailable) { dc_ready_free(out); return DC_OK; }
    for (int i = 0; i < out->nchans; i++) out->chans[i].guild = gid;   // ("id" may come after "channels")
    out->nguilds = 1;
    return DC_OK;
}
void dc_ready_drop(dc_ready *r, snow guild) {
    int k = 0;
    for (int i = 0; i < r->nchans; i++) if (r->chans[i].guild != guild) r->chans[k++] = r->chans[i];
    if (k != r->nchans && r->nguilds > 0) r->nguilds--;
    r->nchans = k;
}
int dc_ready_merge(dc_ready *into, dc_ready *one, snow guild) {
    int e = DC_OK;
    dc_ready_drop(into, guild);
    if (one->nchans) {
        dc_chanref *c = realloc(into->chans, (size_t)(into->nchans + one->nchans) * sizeof *c);
        if (!c) e = DC_ENOMEM;
        else { memcpy(c + into->nchans, one->chans, (size_t)one->nchans * sizeof *c); into->chans = c; into->nchans += one->nchans; into->nguilds++; }
    }
    dc_ready_free(one);
    return e;
}
void dc_ready_free(dc_ready *r) { free(r->chans); memset(r, 0, sizeof *r); }

int dc_parse_event_msg(const char *d, size_t n, snow me, snow also, dc_event_msg *out, dc_name_fn names, void *ctx) {
    memset(out, 0, sizeof *out);
    int e = dc_parse_message(d, n, &out->msg, names, ctx); if (e) return e;
    js j; js_init(&j, d, n); char k[40];
    if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
        if (KEY("channel_id")) out->chan = js_id(&j); else if (KEY("guild_id")) out->guild = js_id(&j);
        else if (KEY("mentions") && js_type(&j) == '[') {
            js_arr(&j);
            while (js_elem(&j)) {
                snow id = 0;
                if (js_obj(&j)) while (js_key(&j, k, sizeof k)) { if (KEY("id")) id = js_id(&j); else js_skip(&j); }
                if (id && (id == me || id == also)) out->mentions_me = 1;
            }
        } else js_skip(&j);
    }
    if (!out->chan) { free(out->msg.text); out->msg.text = NULL; return DC_EPARSE; }
    return DC_OK;
}

int dc_parse_event_ids(const char *d, size_t n, snow *id, snow *chan, snow *guild) {
    js j; js_init(&j, d, n); char k[40]; snow i = 0, c = 0, g = 0;
    if (!js_obj(&j)) return DC_EPARSE;
    while (js_key(&j, k, sizeof k)) {
        if (KEY("id") || KEY("message_id")) i = js_id(&j); else if (KEY("channel_id")) c = js_id(&j); else if (KEY("guild_id")) g = js_id(&j); else js_skip(&j);
    }
    if (id) *id = i;
    if (chan) *chan = c;
    if (guild) *guild = g;
    return j.err ? DC_EPARSE : DC_OK;
}

// ---- who is in the voice channels
static void voice_state_obj(js *j, dc_vstate *v) {
    char k[40]; memset(v, 0, sizeof *v); int self_mute = 0, mute = 0;
    if (js_obj(j)) while (js_key(j, k, sizeof k)) {
        if (KEY("guild_id")) v->guild = js_id(j); else if (KEY("channel_id")) v->chan = js_id(j); else if (KEY("user_id")) v->user = js_id(j);
        else if (KEY("self_mute")) self_mute = js_bool(j); else if (KEY("mute")) mute = js_bool(j);
        else if (KEY("member")) { snow id; char av[8]; const char *a = j->p; js_skip(j); if (!j->err) dc_parse_person(a, (size_t)(j->p - a), &id, v->name, sizeof v->name, av, sizeof av); }
        else js_skip(j);
    }
    v->mute = self_mute || mute;
}
int dc_parse_voice_state(const char *d, size_t n, dc_vstate *out) {
    js j; js_init(&j, d, n); voice_state_obj(&j, out);
    return j.err || !out->user ? DC_EPARSE : DC_OK;
}
int dc_parse_guild_voice(const char *d, size_t n, dc_vstate **out, int *count) {
    js j; js_init(&j, d, n); char k[40]; snow gid = 0; dc_vstate *v = NULL; int c = 0, cap = 0;
    struct who { snow id; char name[40]; } *w = NULL; int nw = 0, wcap = 0;
    *out = NULL; *count = 0;
    if (!js_obj(&j)) return DC_EPARSE;
    while (js_key(&j, k, sizeof k)) {
        if (KEY("id")) gid = js_id(&j);
        else if (KEY("voice_states") && js_type(&j) == '[') {
            js_arr(&j);
            while (js_elem(&j)) {
                dc_vstate s; voice_state_obj(&j, &s); if (!s.user || !s.chan) continue;
                if (c == cap) { cap = cap ? cap * 2 : 16; dc_vstate *nv = realloc(v, (size_t)cap * sizeof *v); if (!nv) break; v = nv; }
                v[c++] = s;
            }
        } else if (KEY("members") && js_type(&j) == '[') {
            js_arr(&j);
            while (js_elem(&j)) {
                struct who p; char av[8]; const char *a = j.p; js_skip(&j);
                if (j.err || nw >= 512 || dc_parse_person(a, (size_t)(j.p - a), &p.id, p.name, sizeof p.name, av, sizeof av)) continue;
                if (nw == wcap) { wcap = wcap ? wcap * 2 : 32; struct who *nv = realloc(w, (size_t)wcap * sizeof *w); if (!nv) break; w = nv; }
                w[nw++] = p;
            }
        } else js_skip(&j);
    }
    if (j.err) { free(v); free(w); return DC_EPARSE; }
    for (int i = 0; i < c; i++) {
        v[i].guild = gid;
        for (int a = 0; a < nw && !v[i].name[0]; a++) if (w[a].id == v[i].user) snprintf(v[i].name, sizeof v[i].name, "%s", w[a].name);
    }
    free(w); *out = v; *count = c; return DC_OK;
}

int dc_parse_interaction(const char *d, size_t n, dc_interaction *out) {
    js j; js_init(&j, d, n); char k[40]; int type = 0; char av[8];
    memset(out, 0, sizeof *out);
    if (!js_obj(&j)) return DC_EPARSE;
    while (js_key(&j, k, sizeof k)) {
        if (KEY("id")) out->id = js_id(&j); else if (KEY("type")) type = (int)js_int(&j); else if (KEY("token")) js_str(&j, out->token, sizeof out->token);
        else if (KEY("member") || KEY("user")) { const char *a = j.p; js_skip(&j); if (!j.err && !out->who[0]) dc_parse_person(a, (size_t)(j.p - a), &out->user, out->who, sizeof out->who, av, sizeof av); }
        else if (KEY("data")) {
            if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
                if (KEY("name")) js_str(&j, out->name, sizeof out->name);
                else if (KEY("options") && js_type(&j) == '[') {
                    js_arr(&j);
                    while (js_elem(&j)) {
                        char *val = NULL; int ot = 0;
                        if (js_obj(&j)) while (js_key(&j, k, sizeof k)) { if (KEY("type")) ot = (int)js_int(&j); else if (KEY("value") && js_type(&j) == '"') { free(val); val = js_strdup(&j); } else js_skip(&j); }
                        if (val && ot == 3 && !out->text[0]) dc_text(out->text, sizeof out->text, val, DC_TXT_ONELINE, NULL, NULL);
                        free(val);
                    }
                } else js_skip(&j);
            }
        } else js_skip(&j);
    }
    if (j.err || !out->id || type != 2) return DC_EPARSE;
    if (!dc_token_ok(out->token)) out->token[0] = 0;   // (it goes into a URL: this one can't be answered)
    return DC_OK;
}

int dc_parse_reaction(const char *d, size_t n, dc_reaction *out) {
    js j; js_init(&j, d, n); char k[40], en[40] = ""; snow eid = 0;
    memset(out, 0, sizeof *out);
    if (!js_obj(&j)) return DC_EPARSE;
    while (js_key(&j, k, sizeof k)) {
        if (KEY("channel_id")) out->chan = js_id(&j); else if (KEY("message_id")) out->msg = js_id(&j); else if (KEY("user_id")) out->user = js_id(&j);
        else if (KEY("emoji")) { if (js_obj(&j)) while (js_key(&j, k, sizeof k)) { if (KEY("id")) eid = js_id(&j); else if (KEY("name")) js_str(&j, en, sizeof en); else js_skip(&j); } }
        else js_skip(&j);
    }
    if (j.err || !out->chan || !out->msg) return DC_EPARSE;
    dc_emoji_name(out->name, sizeof out->name, en, eid);
    return DC_OK;
}
