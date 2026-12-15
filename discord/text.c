// text.c - Discord text made safe and readable for the phone's labels (dc.h).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "dc.h"

static uint32_t next_cp(const char **pp) {   // one UTF-8 character (bad bytes: U+FFFD)
    const unsigned char *p = (const unsigned char *)*pp; uint32_t c = *p++; int more = 0;
    if (c >= 0xF0 && c < 0xF8) { c &= 7; more = 3; } else if (c >= 0xE0) { c &= 15; more = 2; } else if (c >= 0xC0) { c &= 31; more = 1; } else if (c >= 0x80) c = 0xFFFD;
    while (more--) { if ((*p & 0xC0) != 0x80) { c = 0xFFFD; break; } c = c << 6 | (*p++ & 63); }
    *pp = (const char *)p; return c;
}
static int put_cp(uint32_t cp, char *o) {
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | cp >> 6); o[1] = (char)(0x80 | (cp & 63)); return 2; }
    if (cp < 0x10000) { o[0] = (char)(0xE0 | cp >> 12); o[1] = (char)(0x80 | (cp >> 6 & 63)); o[2] = (char)(0x80 | (cp & 63)); return 3; }
    o[0] = (char)(0xF0 | cp >> 18); o[1] = (char)(0x80 | (cp >> 12 & 63)); o[2] = (char)(0x80 | (cp >> 6 & 63)); o[3] = (char)(0x80 | (cp & 63)); return 4;
}
// Characters the phone's font is taken not to have (emoji and their joiners), or that only steer text
static int dropped(uint32_t c) {
    return c < 0x20 || c == 0x7F || (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F)
        || (c >= 0x2600 && c <= 0x27BF) || (c >= 0x2B00 && c <= 0x2BFF) || (c >= 0xFE00 && c <= 0xFE0F) || c == 0xFEFF || c == 0xFFFD
        || c == 0x20E3 || (c >= 0x1F000 && c <= 0x1FAFF) || c >= 0xE0000;
}

typedef struct { char *o; size_t n, at; int cut; } outbuf;
static void emit(outbuf *b, const char *s, size_t k) {
    if (b->cut) return;
    if (b->at + k + 4 > b->n) {   // keep room for "..." and the 0
        if (b->at + 4 <= b->n) { memcpy(b->o + b->at, "\xe2\x80\xa6", 3); b->at += 3; }
        b->cut = 1; return;
    }
    memcpy(b->o + b->at, s, k); b->at += k;
}
static void emits(outbuf *b, const char *s) { emit(b, s, strlen(s)); }

static const char *const MON[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

size_t dc_text(char *out, size_t n, const char *in, int flags, dc_name_fn names, void *ctx) {
    outbuf b = {out, n, 0, 0}; int nl = 0, had = 0, any = 0;
    if (!n) return 0;
    if (n < 8) { out[0] = 0; return 0; }
    for (const char *p = in ? in : ""; *p && !b.cut; ) {
        if (*p == '<') {   // <@id> <@!id> <@&id> <#id> <:name:id> <a:name:id> <t:seconds[:style]>
            const char *q = p + 1, *e = strchr(p, '>');
            if (e && e - p < 80) {
                char kind = 0; if (*q == '@') { kind = '@'; q++; if (*q == '!') q++; else if (*q == '&') { kind = '&'; q++; } } else if (*q == '#') { kind = '#'; q++; }
                if (kind) {
                    char *end; snow id = strtoull(q, &end, 10);
                    if (end == e && end > q) {
                        const char *nm = names ? names(ctx, kind, id) : NULL;
                        emits(&b, kind == '#' ? "#" : "@"); emits(&b, nm && nm[0] ? nm : kind == '#' ? "channel" : kind == '&' ? "role" : "someone");
                        p = e + 1; had = any = 1; nl = 0; continue;
                    }
                } else if (*q == ':' || (*q == 'a' && q[1] == ':')) {
                    const char *a = strchr(q, ':') + 1, *c2 = memchr(a, ':', (size_t)(e - a));
                    if (c2 && c2 > a) { emits(&b, ":"); emit(&b, a, (size_t)(c2 - a)); emits(&b, ":"); p = e + 1; had = any = 1; nl = 0; continue; }
                } else if (*q == 't' && q[1] == ':') {
                    time_t t = (time_t)strtoll(q + 2, NULL, 10); struct tm tm; char d[32];
                    if (gmtime_r(&t, &tm)) { snprintf(d, sizeof d, "%s %d, %d", MON[tm.tm_mon], tm.tm_mday, tm.tm_year + 1900); emits(&b, d); p = e + 1; had = any = 1; nl = 0; continue; }
                }
            }
        }
        if (*p == '\n') {
            p++; any = 1;
            if (!had) continue;                      // none at the start
            nl++; continue;
        }
        if (*p == '~' || *p == '`' || *p == '\r') { p++; any = 1; continue; }
        if (*p == '*' && p[1] == '*') { p += 2; any = 1; continue; }
        const char *s = p; uint32_t c = next_cp(&p);
        any = 1;
        if (dropped(c)) continue;
        if (nl) {   // pending line breaks, now that more text follows
            if (flags & DC_TXT_RICH) { emits(&b, "~n~"); if (nl > 1) emits(&b, "~n~"); } else emits(&b, " ");
            nl = 0;
        }
        if (c == ' ' && !had) continue;
        (void)s; char tmp[4]; emit(&b, tmp, (size_t)put_cp(c, tmp)); had = 1;
    }
    while (b.at && !b.cut && out[b.at - 1] == ' ') b.at--;
    if (!b.at && any) { const char *e = "(emoji)"; memcpy(out, e, 8); return 7; }
    out[b.at] = 0;
    return b.at;
}

void dc_age(char *out, size_t n, int64_t then, int64_t now) {
    int64_t d = now - then;
    if (d < 60) snprintf(out, n, "now");
    else if (d < 3600) snprintf(out, n, "%dm", (int)(d / 60));
    else if (d < 86400) snprintf(out, n, "%dh", (int)(d / 3600));
    else if (d < 7 * 86400) snprintf(out, n, "%dd", (int)(d / 86400));
    else { time_t t = (time_t)then; struct tm tm; if (gmtime_r(&t, &tm)) snprintf(out, n, "%s %d", MON[tm.tm_mon], tm.tm_mday); else snprintf(out, n, "?"); }
}

int dc_split(const char *text, char *parts, int max_parts, size_t part_n) {
    int k = 0; size_t left = strlen(text);
    while (left && k < max_parts) {
        size_t take = left;
        if (take > part_n - 1) {
            take = part_n - 1;
            if (k == max_parts - 1) take -= 3;                                   // the last one ends in "..."
            while (take && ((unsigned char)text[take] & 0xC0) == 0x80) take--;   // not inside a character
            size_t best = 0;                                                      // prefer a line break, then a space
            for (size_t i = take; i > take / 2; i--) if (i >= 3 && !memcmp(text + i - 3, "~n~", 3)) { best = i; break; }
            if (!best) for (size_t i = take; i > take / 2; i--) if (text[i - 1] == ' ') { best = i; break; }
            if (!best) {   // no good place: at least not inside a "~n~"
                best = take;
                for (int back = 1; back <= 2; back++) if (best >= (size_t)back && text[best - (size_t)back] == '~' && !memcmp(text + best - (size_t)back, "~n~", 3)) { best -= (size_t)back; break; }
            }
            take = best;
        }
        char *o = parts + (size_t)k * part_n;
        memcpy(o, text, take); o[take] = 0;
        text += take; left -= take;
        if (take >= 3 && !memcmp(o + take - 3, "~n~", 3)) o[take - 3] = 0;        // (the next label starts the new line)
        if (left && k == max_parts - 1) strcat(o, "\xe2\x80\xa6");
        while (*text == ' ') { text++; left--; }
        k++;
    }
    return k;
}

// ---- emoji by name (the phone's font has none). The first ones are what the app offers as reactions.
const dc_emoji DC_EMOJI[] = {
    {"\xf0\x9f\x91\x8d", "thumbs up"}, {"\xe2\x9d\xa4\xef\xb8\x8f", "heart"}, {"\xf0\x9f\x98\x82", "laugh"}, {"\xf0\x9f\x94\xa5", "fire"},
    {"\xf0\x9f\x92\x80", "skull"}, {"\xf0\x9f\x98\xad", "cry"}, {"\xf0\x9f\x92\xaf", "100"}, {"\xf0\x9f\x91\x80", "eyes"},
    {"\xe2\x9c\x85", "check"}, {"\xe2\x9d\x8c", "cross"}, {"\xf0\x9f\x8e\x89", "party"}, {"\xf0\x9f\x98\xae", "wow"},
    {"\xf0\x9f\x98\xa1", "angry"}, {"\xf0\x9f\x91\x8e", "thumbs down"}, {"\xf0\x9f\x99\x8f", "thanks"}, {"\xf0\x9f\x98\x8e", "cool"},
    {"\xf0\x9f\xa4\x94", "thinking"}, {"\xf0\x9f\x91\x8b", "wave"}, {"\xf0\x9f\xab\xa1", "salute"}, {"\xf0\x9f\xa4\x9d", "handshake"},
    {"\xf0\x9f\x98\x80", "grin"},
};
const int DC_NEMOJI = (int)(sizeof DC_EMOJI / sizeof DC_EMOJI[0]);
void dc_emoji_name(char *out, size_t n, const char *name, snow id) {
    if (!id) {
        for (int i = 0; i < DC_NEMOJI; i++) {   // (with or without the variation selector)
            size_t l = strlen(DC_EMOJI[i].utf8), nl = strlen(name);
            if (!strcmp(DC_EMOJI[i].utf8, name) || (l == nl + 3 && !strncmp(DC_EMOJI[i].utf8, name, nl)) || (nl == l + 3 && !strncmp(DC_EMOJI[i].utf8, name, l) && !strcmp(name + l, "\xef\xb8\x8f"))) {
                snprintf(out, n, "%s", DC_EMOJI[i].name); return; }
        }
        snprintf(out, n, "emoji"); return;
    }
    char t[40]; snprintf(t, sizeof t, "%s", name[0] ? name : "emoji"); dc_text(out, n, t, DC_TXT_ONELINE, NULL, NULL);
    if (!out[0]) snprintf(out, n, "emoji");
}
