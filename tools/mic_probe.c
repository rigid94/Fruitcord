// mic_probe.c - a payload of its own: is the console's microphone library there, does a port open from a payload,
// does sound come in. Writes /data/fruitcord-mic-probe.log and exits.
#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <ps5/kernel.h>
static FILE *L;
static void say(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    if (L) { vfprintf(L, fmt, ap); fputc('\n', L); fflush(L); fsync(fileno(L)); }
    va_end(ap);
}
static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }
// ---- 5: the microphone
int sceKernelLoadStartModule(const char *name, size_t argc, const void *argv, uint32_t flags, void *opt, int *res);
int sceKernelDlsym(int handle, const char *symbol, void **addr);
int sceUserServiceInitialize(void *);
int sceUserServiceGetForegroundUser(int32_t *id);
int sceUserServiceGetInitialUser(int32_t *id);
static volatile int g_mic_stage;        // what the microphone test is inside of, for the watchdog
static void *watchdog(void *unused) {
    for (int waited = 0, last = -1; ; ) {
        usleep(250000);
        if (g_mic_stage == 0) return NULL;
        if (g_mic_stage != last) { last = g_mic_stage; waited = 0; continue; }
        if ((waited += 250) >= 4000) { say("mic: STALLED in stage %d for 4 s: giving up", last); if (L) fclose(L); _exit(3); }
    }
}
static void died(int sig) {       // a crash inside the library: say where, then go
    static const char m[] = "mic: CRASHED (signal) in stage ";
    char b[64]; int n = 0, st = g_mic_stage; memcpy(b, m, sizeof m - 1); n = sizeof m - 1;
    b[n++] = '0' + st / 100 % 10; b[n++] = '0' + st / 10 % 10; b[n++] = '0' + st % 10; b[n++] = ' '; b[n++] = '0' + sig / 10; b[n++] = '0' + sig % 10; b[n++] = '\n';
    if (L) write(fileno(L), b, n);
    _exit(4);
}
static void t_mic(void) {
    for (int sg = 1; sg < 32; sg++) if (sg != SIGKILL && sg != SIGSTOP && sg != SIGCHLD) signal(sg, died);
    static const char *names[] = { "/system/common/lib/libSceAudioIn.sprx", "libSceAudioIn.sprx" };
    int h = -1;
    for (int i = 0; i < 2 && h < 0; i++) h = sceKernelLoadStartModule(names[i], 0, NULL, 0, NULL, NULL);
    say("mic: libSceAudioIn handle %#x", h);
    if (h < 0) return;
    static const char *syms[] = { "sceAudioInOpen", "sceAudioInInput", "sceAudioInClose", "sceAudioInInit", "sceAudioInGetSilentState", "sceAudioInOpenEx", "sceAudioInSetUserMute", "sceAudioInIsSharedDevice", "sceAudioInVmicCreate" };
    void *fn[9] = {0};
    for (int i = 0; i < 9; i++) { fn[i] = (void *)kernel_dynlib_dlsym(-1, (uint32_t)h, syms[i]); say("mic: %-26s %s", syms[i], fn[i] ? "present" : "absent"); }
    if (!fn[0] || !fn[1] || !fn[2]) return;
    int (*in_open)(int32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t) = (int (*)(int32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t))fn[0];
    int (*in_input)(int, void *) = (int (*)(int, void *))fn[1];
    int (*in_close)(int) = (int (*)(int))fn[2];
    int (*in_silent)(int) = (int (*)(int))fn[4];
    int32_t user = -1; sceUserServiceInitialize(0);
    int ur = sceUserServiceGetForegroundUser(&user); if (ur) ur = sceUserServiceGetInitialUser(&user);
    say("mic: user service %#x, user %s", ur, user == -1 ? "none" : "found");
    pthread_t wd; g_mic_stage = 1; pthread_create(&wd, NULL, watchdog, NULL);
    if (fn[3]) { g_mic_stage = 2; say("mic: calling init"); say("mic: init %#x", ((int (*)(void))fn[3])()); }
    // type: 0 voice chat, 1 general, 5 voice recognition (as on the PS4). 256 samples a read, mono 16-bit.
    static const struct { uint32_t type, freq; } tries[] = { {1, 48000}, {0, 48000}, {1, 16000}, {0, 16000}, {5, 16000} };
    for (unsigned t = 0; t < sizeof tries / sizeof *tries; t++) {
        g_mic_stage = 10 + (int)t;
        say("mic: calling open type %u at %u Hz", tries[t].type, tries[t].freq);
        int p = in_open(user, tries[t].type, 0, 256, tries[t].freq, 0);
        say("mic: open type %u at %u Hz: %#x", tries[t].type, tries[t].freq, p);
        if (p < 0) continue;
        g_mic_stage = 20 + (int)t;
        if (in_silent) say("mic: silent state %#x", in_silent(p));
        static int16_t buf[2048]; long long peak = 0, sum = 0; int reads = 0, last = 0; double t0 = now_ms();
        for (int i = 0; i < 190; i++) {        // about a second at 48 kHz
            g_mic_stage = 100 + i;
            last = in_input(p, buf); if (last < 0) break;
            reads++; for (int k = 0; k < last && k < 2048; k++) { long long a = llabs(buf[k]); if (a > peak) peak = a; sum += a; }
        }
        say("mic: %d reads, last returned %#x, %.0f ms, peak %lld, mean %lld", reads, last, now_ms() - t0, peak, reads ? sum / (reads * 256LL) : 0);
        g_mic_stage = 30 + (int)t;
        say("mic: close %#x", in_close(p));
        if (reads > 0) break;
    }
    g_mic_stage = 0; pthread_join(wd, NULL);
}

int main(void) {
    L = fopen("/data/fruitcord-mic-probe.log", "w");
    say("mic probe start"); t_mic(); say("mic probe end");
    if (L) fclose(L);
    return 0;
}
