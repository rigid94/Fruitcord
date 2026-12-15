// mic_cave.c - the two functions Fruitcord puts in the game's process for the microphone (the console only lets an app
// the player launched open it; a payload that tries is killed). Compiled alone into raw bytes (build/mic_cave.h) and
// written into the app's code space (fbcode.h), which is execute-only and at an address not known here: so no data in
// the code, no globals, no strings, no calls except through pointers handed in.
typedef unsigned long u64;
struct call { u64 *args, *ret; };          // what phone_native hands a handler
struct micd {                              // in the game's data space (mic.c has the same)
    u64 input, nap;                        // sceAudioInInput, sceKernelUsleep
    int handle; volatile int run;          // run: 1 go, 0 stop asked for, 2 the thread has ended
    volatile unsigned w;                   // blocks written so far
    int last, rate, pad;
    short ring[32][256];
};
// args[0](args[1] .. args[6]), its int result in ret[0]
void cave_call(struct call *c) {
    u64 *a = c->args;
    int r = ((int (*)(u64, u64, u64, u64, u64, u64))a[0])(a[1], a[2], a[3], a[4], a[5], a[6]);
    c->ret[0] = (u64)(long)r;
}
// a thread of its own in the game: one block of 256 samples after another into the ring
void *cave_loop(struct micd *m) {
    while (m->run == 1) {
        int n = ((int (*)(int, void *))m->input)(m->handle, m->ring[m->w & 31]);
        m->last = n;
        if (n >= 0) m->w = m->w + 1;
        // the read waits for the next block by itself; the nap keeps this loop off the game's processor if it ever doesn't
        ((int (*)(unsigned))m->nap)(n < 0 ? 20000 : 1000);
    }
    m->run = 2;
    return 0;
}
