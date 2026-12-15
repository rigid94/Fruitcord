// json.c - the pull parser (json.h).
#include <stdlib.h>
#include <string.h>
#include "json.h"

void js_init(js *j, const char *s, size_t n) { j->p = s; j->end = s + n; j->err = 0; }
static void bad(js *j) { j->err = 1; j->p = j->end; }
static void ws(js *j) { while (j->p < j->end && (*j->p == ' ' || *j->p == '\n' || *j->p == '\t' || *j->p == '\r')) j->p++; }

int js_type(js *j) {
    ws(j); if (j->p >= j->end) return 0;
    char c = *j->p;
    if (c == '{' || c == '[' || c == '"' || c == 't' || c == 'f' || c == 'n') return c;
    if (c == '-' || (c >= '0' && c <= '9')) return '0';
    return 0;
}

static int hex4(const char *p) {
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i]; v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0'; else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10; else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10; else return -1;
    }
    return v;
}
static int utf8(uint32_t cp, char *o) {
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) { o[0] = (char)(0xC0 | cp >> 6); o[1] = (char)(0x80 | (cp & 63)); return 2; }
    if (cp < 0x10000) { o[0] = (char)(0xE0 | cp >> 12); o[1] = (char)(0x80 | (cp >> 6 & 63)); o[2] = (char)(0x80 | (cp & 63)); return 3; }
    o[0] = (char)(0xF0 | cp >> 18); o[1] = (char)(0x80 | (cp >> 12 & 63)); o[2] = (char)(0x80 | (cp >> 6 & 63)); o[3] = (char)(0x80 | (cp & 63)); return 4;
}
// The string at the cursor (on its opening quote) into out (n bytes with the 0; NULL: only count). Returns its
// unescaped length in full, whatever fitted. Text that doesn't fit is cut before a whole character.
static size_t string(js *j, char *out, size_t n) {
    size_t len = 0, o = 0; int full = 0;
    j->p++;
    while (j->p < j->end && *j->p != '"') {
        char tmp[4]; int k = 1; unsigned char c = (unsigned char)*j->p++;
        if (c == '\\') {
            if (j->p >= j->end) { bad(j); break; }
            char e = *j->p++;
            switch (e) {
            case 'n': tmp[0] = '\n'; break; case 't': tmp[0] = '\t'; break; case 'r': tmp[0] = '\r'; break;
            case 'b': tmp[0] = '\b'; break; case 'f': tmp[0] = '\f'; break;
            case 'u': {
                if (j->end - j->p < 4) { bad(j); k = 0; break; }
                int v = hex4(j->p); if (v < 0) { bad(j); k = 0; break; }
                j->p += 4; uint32_t cp = (uint32_t)v;
                if (cp >= 0xD800 && cp < 0xDC00 && j->end - j->p >= 6 && j->p[0] == '\\' && j->p[1] == 'u') {
                    int lo = hex4(j->p + 2);
                    if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (uint32_t)(lo - 0xDC00); j->p += 6; }
                }
                if (cp >= 0xD800 && cp < 0xE000) cp = 0xFFFD;
                k = utf8(cp, tmp); break;
            }
            default: tmp[0] = e;
            }
        } else if (c >= 0x80) {   // a UTF-8 sequence: keep it whole
            tmp[0] = (char)c; int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
            while (more-- && j->p < j->end && ((unsigned char)*j->p & 0xC0) == 0x80 && k < 4) tmp[k++] = *j->p++;
        } else tmp[0] = (char)c;
        len += (size_t)k;
        if (out && !full) { if (o + (size_t)k < n) { memcpy(out + o, tmp, (size_t)k); o += (size_t)k; } else full = 1; }
    }
    if (j->p < j->end) j->p++; else bad(j);
    if (out && n) out[o] = 0;
    return len;
}

void js_skip(js *j) {
    int t = js_type(j);
    if (!t) { bad(j); return; }
    if (t == '"') { string(j, NULL, 0); return; }
    if (t != '{' && t != '[') {   // a number, true, false, null
        while (j->p < j->end && !strchr(",}] \n\r\t", *j->p)) j->p++;
        return;
    }
    int depth = 0;   // an object or array: to its closing bracket (brackets inside strings don't count)
    while (j->p < j->end) {
        char c = *j->p;
        if (c == '"') { string(j, NULL, 0); if (j->err) return; continue; }
        j->p++;
        if (c == '{' || c == '[') depth++;
        else if ((c == '}' || c == ']') && --depth == 0) return;
    }
    bad(j);
}

int js_obj(js *j) { if (js_type(j) == '{') { j->p++; return 1; } js_skip(j); return 0; }
int js_arr(js *j) { if (js_type(j) == '[') { j->p++; return 1; } js_skip(j); return 0; }
int js_key(js *j, char *key, size_t n) {
    ws(j); if (j->p < j->end && *j->p == ',') { j->p++; ws(j); }
    if (j->p >= j->end) { bad(j); return 0; }
    if (*j->p == '}') { j->p++; return 0; }
    if (*j->p != '"') { bad(j); return 0; }
    string(j, key, n); ws(j);
    if (j->p >= j->end || *j->p != ':') { bad(j); return 0; }
    j->p++; return 1;
}
int js_elem(js *j) {
    ws(j); if (j->p < j->end && *j->p == ',') { j->p++; ws(j); }
    if (j->p >= j->end) { bad(j); return 0; }
    if (*j->p == ']') { j->p++; return 0; }
    return 1;
}
size_t js_str(js *j, char *out, size_t n) {
    if (n) out[0] = 0;
    if (js_type(j) != '"') { js_skip(j); return 0; }
    string(j, out, n); return strlen(out);
}
char *js_strdup(js *j) {
    if (js_type(j) != '"') { js_skip(j); return NULL; }
    js probe = *j; size_t len = string(&probe, NULL, 0);
    char *s = malloc(len + 1); if (!s) { js_skip(j); return NULL; }
    string(j, s, len + 1); return s;
}
double js_num(js *j) {
    int t = js_type(j);
    if (t == '0') { char *e; double v = strtod(j->p, &e); j->p = e > j->end ? j->end : e; return v; }
    if (t == '"') { char b[40]; js_str(j, b, sizeof b); return strtod(b, NULL); }
    if (t == 't') { js_skip(j); return 1; }
    js_skip(j); return 0;
}
int64_t js_int(js *j) {
    int t = js_type(j);
    if (t == '0') { char *e; long long v = strtoll(j->p, &e, 10); if (e < j->end && (*e == '.' || *e == 'e' || *e == 'E')) return (int64_t)js_num(j); j->p = e > j->end ? j->end : e; return v; }
    if (t == '"') { char b[40]; js_str(j, b, sizeof b); return strtoll(b, NULL, 10); }
    if (t == 't') { js_skip(j); return 1; }
    js_skip(j); return 0;
}
uint64_t js_id(js *j) {
    int t = js_type(j);
    if (t == '"') { char b[32]; js_str(j, b, sizeof b); return strtoull(b, NULL, 10); }
    if (t == '0') { char *e; unsigned long long v = strtoull(j->p, &e, 10); j->p = e > j->end ? j->end : e; return v; }
    js_skip(j); return 0;
}
int js_bool(js *j) { int t = js_type(j); js_skip(j); return t == 't'; }
