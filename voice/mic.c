// mic.c - the PlayStation's microphone (the controller's, or a headset's) for voice chat.
// The console kills a payload that opens the microphone (the system asks which user launched the app, and nobody
// launched a payload). The game was launched by the player, so the port is opened there: mic_cave.c's two functions
// go into the app's code space in the game, sceAudioInOpen is called through phone_native, and a thread of the game
// reads 256-sample blocks into a ring in the app's game data space. This file reads the ring from outside.
#include <stdio.h>
#include <string.h>
#include "mic.h"
#ifdef __FreeBSD__
#include <stdarg.h>
#include <stddef.h>
#include <unistd.h>
#include <ps5/kernel.h>
#include "phone.h"
#include "mic_cave.h"                      // build/mic_cave.h: CAVE[], CAVE_CALL, CAVE_LOOP (offsets)

#define TAG  "discord.mic"
#define DTAG "discord.mic.d"
struct micd { uint64_t input, nap; int32_t handle; volatile int32_t run; volatile uint32_t w; int32_t last, rate, pad; int16_t ring[32][256]; };
#define D_THREAD (sizeof(struct micd))     // then: the thread's id, its name, a library path
#define D_NAME   (D_THREAD + 16)
#define D_PATH   (D_NAME + 32)
#define D_SIZE   (D_PATH + 64)
_Static_assert(offsetof(struct micd, ring) == 40, "mic_cave.c's layout");

int sceUserServiceInitialize(void *); int sceUserServiceGetForegroundUser(int32_t *id); int sceUserServiceGetInitialUser(int32_t *id);
static struct { int on, pid, rate, fill; uint64_t code, data; uint32_t r; int16_t fifo[4096]; void (*log)(const char *); } M;
static void say(const char *fmt, ...) { char b[200]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap); if (M.log) M.log(b); }
static int call(uint64_t fn, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4, uint64_t a5, uint64_t a6, int64_t *out) {
    uint64_t args[7] = {fn, a1, a2, a3, a4, a5, a6}, ret[3] = {0, 0, 0};
    int rc = phone_native(M.code + CAVE_CALL, args, 7, ret, PHONE_NATIVE_ANY_TIME | PHONE_NATIVE_WAIT(5));
    *out = (int64_t)ret[0]; return rc;
}
static uint64_t sym(uint32_t lib, const char *name) { intptr_t a = kernel_dynlib_dlsym(M.pid, lib, name); return a > 0 ? (uint64_t)a : 0; }

int mic_start(void (*log)(const char *line)) {
    if (M.on) return 0;
    memset(&M, 0, sizeof M); M.log = log;
    M.pid = phone_game_pid(); if (!M.pid) { say("mic: no game running"); return -1; }
    M.code = phone_code_alloc(TAG, sizeof CAVE, 0); M.data = M.code ? phone_data_alloc(DTAG, D_SIZE) : 0;
    if (!M.code || !M.data) { say("mic: no space in the game for it (%d)", phone_code_status()); return -1; }
    struct micd h; memset(&h, 0, sizeof h);
    if (phone_game_read(M.data, &h, offsetof(struct micd, ring))) { say("mic: the game's memory can't be read"); return -1; }
    if (h.run == 1 && h.input && h.rate) {             // this game already has our thread (the app was restarted)
        M.rate = h.rate; M.r = h.w; M.on = 1; say("mic: already running in this game (%d Hz)", M.rate); return 0; }
    int handle = h.input && h.rate && h.handle > 0 ? h.handle : -1;   // a port an earlier try opened here: use it, don't open another
    if (handle >= 0) M.rate = h.rate;
    int st = phone_code_write(TAG, 0, CAVE, sizeof CAVE, NULL);
    if (st) { say("mic: the code could not be written into the game (%d)", st); return -1; }

    uint32_t lk = 0, la = 0; int64_t r = 0;
    if (kernel_dynlib_handle(M.pid, "libkernel.sprx", &lk)) { say("mic: the game's libkernel wasn't found"); return -1; }
    uint64_t f_thread = sym(lk, "scePthreadCreate"), f_nap = sym(lk, "sceKernelUsleep"), f_load = sym(lk, "sceKernelLoadStartModule");
    if (kernel_dynlib_handle(M.pid, "libSceAudioIn.sprx", &la)) {       // the game hasn't loaded the microphone library: have it do so
        static const char path[64] = "/system/common/lib/libSceAudioIn.sprx";
        if (!f_load || phone_game_write(M.data + D_PATH, path, sizeof path) || call(f_load, M.data + D_PATH, 0, 0, 0, 0, 0, &r) || r < 0) {
            say("mic: the microphone library would not load in the game (%#x)", (unsigned)r); return -1; }
        if (kernel_dynlib_handle(M.pid, "libSceAudioIn.sprx", &la)) la = (uint32_t)r;
        say("mic: microphone library loaded in the game");
    }
    uint64_t f_open = sym(la, "sceAudioInOpen"), f_input = sym(la, "sceAudioInInput");
    if (!f_thread || !f_nap || !f_open || !f_input) { say("mic: functions missing in the game (%d%d%d%d)", !!f_thread, !!f_nap, !!f_open, !!f_input); return -1; }

    int32_t user = -1; sceUserServiceInitialize(0);
    if (sceUserServiceGetForegroundUser(&user)) sceUserServiceGetInitialUser(&user);
    // type 0: voice chat (16 kHz), 1: general (48 kHz), as on the PS4. 256 samples a read, mono 16-bit.
    static const struct { uint32_t type, rate; } tries[] = { {0, 16000}, {1, 48000}, {1, 16000}, {0, 48000} };
    for (unsigned t = 0; t < sizeof tries / sizeof *tries && handle < 0; t++) {
        int rc = call(f_open, (uint64_t)(uint32_t)user, tries[t].type, 0, 256, tries[t].rate, 0, &r);
        say("mic: open type %u at %u Hz: %s %#x", tries[t].type, tries[t].rate, rc ? "not called," : "", rc ? (unsigned)rc : (unsigned)r);
        if (rc) return -1;                             // the game didn't take the call: don't ask again
        if (r >= 0) { handle = (int)r; M.rate = (int)tries[t].rate; }
    }
    if (handle < 0) { say("mic: no microphone port opened"); return -1; }

    memset(&h, 0, sizeof h); h.input = f_input; h.nap = f_nap; h.handle = handle; h.run = 1; h.rate = M.rate;
    static const char name[32] = "FruitcordMic";
    if (phone_game_write(M.data, &h, offsetof(struct micd, ring)) || phone_game_write(M.data + D_NAME, name, sizeof name)) { say("mic: the game's memory can't be written"); return -1; }
    if (call(f_thread, M.data + D_THREAD, 0, M.code + CAVE_LOOP, M.data, M.data + D_NAME, 0, &r) || r) {
        int32_t off = 0; phone_game_write(M.data + offsetof(struct micd, run), &off, 4);   // (so the next try doesn't take a thread for running)
        say("mic: no thread in the game (%#x)", (unsigned)r); return -1; }
    M.on = 1; say("mic: running in the game at %d Hz", M.rate);
    return 0;
}
int mic_read(int16_t *pcm, int *rate) {
    if (!M.on) return 0;
    uint32_t w = 0;
    if (phone_game_read(M.data + offsetof(struct micd, w), &w, 4)) return 0;
    if (w - M.r > 24) M.r = w - 4;                      // fell behind: keep only the newest
    while (M.r != w && M.fill + 256 <= (int)(sizeof M.fifo / 2)) {
        if (phone_game_read(M.data + offsetof(struct micd, ring) + (M.r & 31) * 512, M.fifo + M.fill, 512)) return 0;
        M.fill += 256; M.r++;
    }
    int need = M.rate / 50;
    if (M.fill < need) return 0;
    memcpy(pcm, M.fifo, (size_t)need * 2); M.fill -= need; memmove(M.fifo, M.fifo + need, (size_t)M.fill * 2);
    *rate = M.rate; return 1;
}
void mic_gone(void) { M.on = 0; }
int mic_on(void) { return M.on; }
#else
// A PC has no game to put it in: the tests feed the voice code their own sound.
int mic_start(void (*log)(const char *line)) { (void)log; return -1; }
int mic_read(int16_t *pcm, int *rate) { (void)pcm; (void)rate; return 0; }
void mic_gone(void) {}
int mic_on(void) { return 0; }
#endif
