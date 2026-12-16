// phone_stub.c - see phone_stub.h
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "phone.h"
#include "phone_stub.h"

static char g_dir[128];
static char g_texts[10][512]; static int32_t g_ints[8];
static int g_page;
static int g_evq[32], g_nev;
static int g_kb_open, g_kb_result = PHONE_TEXT_CANCELLED; static char g_kb_title[128], g_kb_text[1024];
static pthread_mutex_t g_lmu = PTHREAD_MUTEX_INITIALIZER;
static char *g_logbuf; static size_t g_logn, g_logcap;

void stub_init(void) {
    snprintf(g_dir, sizeof g_dir, "/tmp/fruitcord-test-XXXXXX");
    if (!mkdtemp(g_dir)) { perror("mkdtemp"); exit(2); }
}
const char *phone_dir(void) { return g_dir; }
void phone_log(const char *fmt, ...) {
    char line[1024]; va_list ap; va_start(ap, fmt); vsnprintf(line, sizeof line, fmt, ap); va_end(ap);
    pthread_mutex_lock(&g_lmu);
    size_t l = strlen(line);
    if (g_logn + l + 2 > g_logcap) { g_logcap = (g_logcap + l + 2) * 2; g_logbuf = realloc(g_logbuf, g_logcap); }
    memcpy(g_logbuf + g_logn, line, l); g_logn += l; g_logbuf[g_logn++] = '\n'; g_logbuf[g_logn] = 0;
    pthread_mutex_unlock(&g_lmu);
    if (getenv("STUB_LOG")) fprintf(stderr, "  log: %s\n", line);
}
const char *stub_log(void) { return g_logbuf ? g_logbuf : ""; }

void phone_text(int i, const char *utf8) { if (i >= 0 && i < 10) snprintf(g_texts[i], sizeof g_texts[i], "%s", utf8); }
void phone_int(int i, int32_t v) { if (i >= 0 && i < 8) g_ints[i] = v; }
const char *stub_text(int i) { return g_texts[i]; }
int stub_int(int i) { return g_ints[i]; }

// The list pages' rows, read back out of the texts app.c put them in (rows_out: three rows to a text, a row
// "title~n~~COLOR_...~second line~s~", "~n~ ~n~" between rows) and int 1, the rows filled
static const int ROW_TX[] = {2, 4, 5, 6, 7, 8, 9};
#define ROW_GAP "~n~ ~n~"
static const char *row_at(int i) {
    if (i < 0 || i >= g_ints[1] || i >= 21) return NULL;
    const char *s = g_texts[ROW_TX[i / 3]];
    for (int k = 0; k < i % 3; k++) { s = strstr(s, ROW_GAP); if (!s) return NULL; s += strlen(ROW_GAP); }
    return s;
}
static char *out_buf(void) { static char b[8][256]; static int k; return b[k++ & 7]; }
int stub_rows(void) { return g_ints[1]; }
const char *stub_row(int i) {
    const char *s = row_at(i), *e = s ? strstr(s, "~n~") : NULL; char *o = out_buf(); o[0] = 0;
    if (e) snprintf(o, 256, "%.*s", (int)(e - s), s);
    return o;
}
const char *stub_sub(int i) {
    const char *s = row_at(i); char *o = out_buf(); o[0] = 0;
    if (!s || !(s = strstr(s, "~n~~COLOR_")) || !(s = strchr(s + 4, '~'))) return o;
    const char *e = strstr(++s, "~s~");
    if (e) snprintf(o, 256, "%.*s", (int)(e - s), s);
    if (!strcmp(o, " ")) o[0] = 0;   // (an empty second line is a blank one)
    return o;
}
int stub_hot(int i) { const char *s = row_at(i), *e = s ? strstr(s, "~s~") : NULL, *c = s ? strstr(s, "~COLOR_PHONE_OS_BLUE~") : NULL; return c && e && c < e; }
int stub_find_row(const char *part) { for (int i = 0; i < stub_rows(); i++) if (strstr(stub_row(i), part)) return i; return -1; }

void phone_page(int n) { if (g_nev < 32) g_evq[g_nev++] = PHONE_EV_PAGE(n); }
int stub_page(void) { return g_page; }
void stub_pump(void) {
    for (int guard = 0; g_nev && guard < 64; guard++) {
        int ev = g_evq[0]; memmove(g_evq, g_evq + 1, (size_t)--g_nev * sizeof g_evq[0]);
        if (ev >= PHONE_EV_PAGE(0) && ev < PHONE_EV_PAGE(16)) g_page = ev - PHONE_EV_PAGE(0);
        app_event(ev);
    }
}
void stub_go(int page) { phone_page(page); stub_pump(); }

int phone_text_input(const char *title, const char *initial, unsigned max_chars) {
    (void)initial; (void)max_chars;
    if (g_kb_open) return PHONE_TEXT_BUSY;
    g_kb_open = 1; g_kb_result = PHONE_TEXT_PENDING; snprintf(g_kb_title, sizeof g_kb_title, "%s", title);
    return 0;
}
int phone_text_input_result(char *out, unsigned size) {
    if (size) snprintf(out, size, "%s", g_kb_result == PHONE_TEXT_OK ? g_kb_text : "");
    return g_kb_result;
}
int stub_keyboard(char *title, int n) { if (title && n) snprintf(title, (size_t)n, "%s", g_kb_open ? g_kb_title : ""); return g_kb_open; }
void stub_type(const char *text) { snprintf(g_kb_text, sizeof g_kb_text, "%s", text); g_kb_open = 0; g_kb_result = PHONE_TEXT_OK; app_event(PHONE_EV_TEXT); stub_pump(); }
void stub_cancel(void) { g_kb_open = 0; g_kb_result = PHONE_TEXT_CANCELLED; app_event(PHONE_EV_TEXT); stub_pump(); }

int phone_trigger(const char *name) { char p[300]; snprintf(p, sizeof p, "%s/%s", g_dir, name); return access(p, F_OK) == 0 && remove(p) == 0; }
void stub_touch(const char *name) { char p[300]; snprintf(p, sizeof p, "%s/%s", g_dir, name); FILE *f = fopen(p, "w"); if (f) fclose(f); }

static unsigned char g_picture[1 << 16]; static int g_npictures, g_pic_slot; static unsigned g_pic_size;
int phone_picture(int i, const void *bc7, uint32_t size) { g_pic_slot = i; g_pic_size = size; memcpy(g_picture, bc7, size < sizeof g_picture ? size : sizeof g_picture); g_npictures++; return 0; }
int stub_pictures(void) { return g_npictures; }
const unsigned char *stub_picture(int *slot, unsigned *size) { if (slot) *slot = g_pic_slot; if (size) *size = g_pic_size; return g_picture; }

static pthread_mutex_t g_tmu = PTHREAD_MUTEX_INITIALIZER;
static struct { char title[256], body[256]; } g_shown_toasts[64]; static int g_ntoasts, g_toast_result;
int phone_toast(const char *title, const char *body) {
    pthread_mutex_lock(&g_tmu);
    int r = g_toast_result;
    if (!r && g_ntoasts < 64) { snprintf(g_shown_toasts[g_ntoasts].title, 256, "%s", title); snprintf(g_shown_toasts[g_ntoasts].body, 256, "%s", body); g_ntoasts++; }
    pthread_mutex_unlock(&g_tmu);
    if (getenv("STUB_LOG") && !r) fprintf(stderr, "  toast: [%s] %s\n", title, body);
    return r;
}
int stub_toasts(void) { pthread_mutex_lock(&g_tmu); int n = g_ntoasts; pthread_mutex_unlock(&g_tmu); return n; }
const char *stub_toast_title(int i) { int n = stub_toasts(); if (i < 0) i = n - 1; return i >= 0 && i < n ? g_shown_toasts[i].title : ""; }
const char *stub_toast_body(int i) { int n = stub_toasts(); if (i < 0) i = n - 1; return i >= 0 && i < n ? g_shown_toasts[i].body : ""; }
void stub_toast_result(int r) { pthread_mutex_lock(&g_tmu); g_toast_result = r; pthread_mutex_unlock(&g_tmu); }

// ---- sound: what the app writes is counted, not played
static int g_audio_open, g_audio_frames, g_audio_peak;
uint32_t phone_host_caps(void) { return 0x100; }   // PH_CAP_AUDIO
int phone_audio_open(unsigned flags) { (void)flags; g_audio_open = 1; return 5; }
int phone_audio_write(int h, const int16_t *pcm, unsigned frames) { if (h != 5 || !g_audio_open) return -1;
    for (unsigned i = 0; i < frames * 2; i++) { int a = pcm[i] < 0 ? -pcm[i] : pcm[i]; if (a > __atomic_load_n(&g_audio_peak, __ATOMIC_SEQ_CST)) __atomic_store_n(&g_audio_peak, a, __ATOMIC_SEQ_CST); }
    __atomic_add_fetch(&g_audio_frames, (int)frames, __ATOMIC_SEQ_CST); return (int)frames; }
int phone_audio_pause(int h, int paused) { (void)h; (void)paused; return 0; }
int phone_audio_close(int h) { (void)h; g_audio_open = 0; return 0; }
int stub_audio_open(void) { return g_audio_open; }
int stub_audio_peak(int reset) { return reset ? __atomic_exchange_n(&g_audio_peak, 0, __ATOMIC_SEQ_CST) : __atomic_load_n(&g_audio_peak, __ATOMIC_SEQ_CST); }
int stub_audio_frames(void) { return __atomic_load_n(&g_audio_frames, __ATOMIC_SEQ_CST); }
