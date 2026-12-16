// voice.c - see voice.h. Three threads a connection:
//   control  the voice gateway (WebSocket): hello, identify, ready, select protocol, heartbeats, who is here, and
//            the DAVE messages (MLS key packages, proposals, commits, welcomes, transitions)
//   receive  UDP in: transport decryption, DAVE decryption, Opus decoding into a short buffer per speaker
//   sound    every 10 ms: mix the speakers' buffers for the app to play; every 20 ms: the microphone out
// Locks: ml (the speakers) before dl (every libdave call). The WebSocket belongs to the control thread alone.
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <dave/dave.h>
#include <opus/opus.h>
#include "voice.h"
#include "net.h"
#include "json.h"

// ---- libcrypto's random bytes come from the app's own source (net/rng.c): it was built with no seeding of its own
static int rnd_bytes(unsigned char *b, int n) { return net_random(b, (size_t)n) ? 0 : 1; }
static int rnd_status(void) { return 1; }
static const RAND_METHOD g_rnd = { NULL, rnd_bytes, NULL, NULL, rnd_bytes, rnd_status };
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static void dave_quiet(DAVELoggingSeverity sev, const char *file, int line, const char *msg) { (void)sev; (void)file; (void)line; (void)msg; }
// (libdave writes every step to stdout unless told otherwise; its failures still come through the session's callback)
static void once(void) { RAND_set_rand_method(&g_rnd); daveSetLogSinkCallback(dave_quiet); }

// ---- the transport's encryption
static uint32_t le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
#define ROTL(v, c) ((v) << (c) | (v) >> (32 - (c)))
#define QR(a, b, c, d) (x[a] += x[b], x[d] = ROTL(x[d] ^ x[a], 16), x[c] += x[d], x[b] = ROTL(x[b] ^ x[c], 12), \
                        x[a] += x[b], x[d] = ROTL(x[d] ^ x[a], 8), x[c] += x[d], x[b] = ROTL(x[b] ^ x[c], 7))
void vc_hchacha20(const uint8_t key[32], const uint8_t nonce[16], uint8_t out[32]) {
    uint32_t x[16] = {0x61707865, 0x3320646e, 0x79622d32, 0x6b206574};
    for (int i = 0; i < 8; i++) x[4 + i] = le32(key + 4 * i);
    for (int i = 0; i < 4; i++) x[12 + i] = le32(nonce + 4 * i);
    for (int i = 0; i < 10; i++) { QR(0, 4, 8, 12); QR(1, 5, 9, 13); QR(2, 6, 10, 14); QR(3, 7, 11, 15);
                                   QR(0, 5, 10, 15); QR(1, 6, 11, 12); QR(2, 7, 8, 13); QR(3, 4, 9, 14); }
    for (int i = 0; i < 4; i++) for (int b = 0; b < 4; b++) { out[4 * i + b] = (uint8_t)(x[i] >> 8 * b); out[16 + 4 * i + b] = (uint8_t)(x[12 + i] >> 8 * b); }
}
// ctr: the packet's 4 counter bytes, the start of the nonce (the rest is zeros)
static int aead(int mode, int enc, const uint8_t key[32], const uint8_t ctr[4], const uint8_t *aad, size_t aadn,
                const uint8_t *in, size_t n, uint8_t *out, uint8_t tag[16]) {
    uint8_t iv[12] = {0}, sub[32]; const uint8_t *k = key; const EVP_CIPHER *c;
    if (mode == VC_MODE_GCM) { memcpy(iv, ctr, 4); c = EVP_aes_256_gcm(); }
    else if (mode == VC_MODE_XCHACHA) {   // XChaCha20: a key for this nonce's first 16 bytes, then ChaCha20 with its last 8
        uint8_t n16[16] = {0}; memcpy(n16, ctr, 4); vc_hchacha20(key, n16, sub); k = sub; c = EVP_chacha20_poly1305(); }
    else return -1;
    EVP_CIPHER_CTX *x = EVP_CIPHER_CTX_new(); int a = 0, b = 0;
    int ok = x && EVP_CipherInit_ex(x, c, NULL, k, iv, enc);
    if (ok && !enc) ok = EVP_CIPHER_CTX_ctrl(x, EVP_CTRL_AEAD_SET_TAG, 16, tag);
    ok = ok && EVP_CipherUpdate(x, NULL, &a, aad, (int)aadn) && EVP_CipherUpdate(x, out, &a, in, (int)n) && EVP_CipherFinal_ex(x, out + a, &b);
    if (ok && enc) ok = EVP_CIPHER_CTX_ctrl(x, EVP_CTRL_AEAD_GET_TAG, 16, tag);
    EVP_CIPHER_CTX_free(x);
    return ok ? 0 : -1;
}
int vc_seal(int mode, const uint8_t key[32], uint16_t seq, uint32_t ts, uint32_t ssrc, uint32_t counter,
            const uint8_t *payload, size_t n, uint8_t *out, size_t cap) {
    if (cap < n + 32) return -1;
    uint8_t h[12] = {0x80, 0x78, (uint8_t)(seq >> 8), (uint8_t)seq, (uint8_t)(ts >> 24), (uint8_t)(ts >> 16), (uint8_t)(ts >> 8), (uint8_t)ts,
                     (uint8_t)(ssrc >> 24), (uint8_t)(ssrc >> 16), (uint8_t)(ssrc >> 8), (uint8_t)ssrc};
    uint8_t ctr[4] = {(uint8_t)(counter >> 24), (uint8_t)(counter >> 16), (uint8_t)(counter >> 8), (uint8_t)counter};
    memcpy(out, h, 12);
    if (aead(mode, 1, key, ctr, h, 12, payload, n, out + 12, out + 12 + n)) return -1;
    memcpy(out + 12 + n + 16, ctr, 4);
    return (int)n + 32;
}
int vc_open(int mode, const uint8_t key[32], const uint8_t *p, size_t n, uint8_t *out, size_t cap,
            uint16_t *seq, uint32_t *ts, uint32_t *ssrc) {
    if (n < 12 + 20 || (p[0] & 0xc0) != 0x80 || (p[1] & 0x7f) != 0x78) return -1;
    size_t hl = 12 + 4 * (size_t)(p[0] & 15); int ext = p[0] & 0x10;
    if (ext) hl += 4;                              // the extension's own 4-byte header is not encrypted, its body is
    if (n < hl + 20 || cap < n - hl - 20) return -1;
    size_t cn = n - hl - 20; uint8_t tag[16]; memcpy(tag, p + n - 20, 16);
    if (aead(mode, 0, key, p + n - 4, p, hl, p + hl, cn, out, tag)) return -1;
    size_t skip = ext ? 4 * (size_t)(p[hl - 2] << 8 | p[hl - 1]) : 0;
    if (skip > cn) return -1;
    memmove(out, out + skip, cn - skip);
    *seq = (uint16_t)(p[2] << 8 | p[3]); *ts = (uint32_t)p[4] << 24 | (uint32_t)p[5] << 16 | (uint32_t)p[6] << 8 | p[7];
    *ssrc = (uint32_t)p[8] << 24 | (uint32_t)p[9] << 16 | (uint32_t)p[10] << 8 | p[11];
    return (int)(cn - skip);
}

// ---- a connection
#define SLOTS 24
#define RING 9600                        // frames kept per speaker: 200 ms
#define PREFILL 2880                     // a speaker starts playing with 60 ms waiting
typedef struct {
    int used; uint64_t user; uint32_t ssrc;
    OpusDecoder *dec; DAVEDecryptorHandle dx;
    int16_t ring[RING * 2]; unsigned r, n; int playing;
    uint16_t seq; int have_seq;
} slot;
struct vc {
    vc_join j; vc_cb cb; void *ctx;
    pthread_t th_ctl, th_rx, th_au; int rx_on, au_on;
    atomic_int stop, live, speak_due, spoke;
    uint32_t ssrc; int mode; uint8_t key[32];
    int udp; struct sockaddr_in to;
    pthread_mutex_t dl, ml;
    DAVESessionHandle ds; DAVEEncryptorHandle ex;
    atomic_int dave_cfg, dave_ver;       // the version the session was set up for / the one frames are encrypted with now
    int group;                           // the MLS group exists (a commit or a welcome went through)
    uint8_t *ext; size_t ext_n;          // the voice server's external sender, as it came
    struct { int used, id, ver; } pend[8];
    uint64_t users[64]; int nusers;      // the others here
    slot s[SLOTS];
    atomic_int sent, heard, lost, bad, speaking;
    atomic_int mute, gate, talking;
    int64_t seq_ack; int have_ack;
};
static int g_test_tls, g_test_port;
void vc_endpoint_test(int tls, int port) { g_test_tls = tls; g_test_port = port; }
int vc_endpoint_parse(const char *ep, char *host, size_t host_n, int *port, char *target, size_t target_n) {
    const char *p = strstr(ep, "://"); p = p ? p + 3 : ep;
    size_t hl = strcspn(p, ":/?#"); const char *q = p + hl; int pt = 443;
    if (!hl || hl >= host_n) return -1;
    memcpy(host, p, hl); host[hl] = 0;
    if (*q == ':') { pt = atoi(q + 1); q += 1 + strspn(q + 1, "0123456789"); if (pt <= 0 || pt > 65535) return -1; }
    size_t rl = strcspn(q, "#");                      // the route and its query, if any
    int has_q = memchr(q, '?', rl) != NULL;
    int n = snprintf(target, target_n, "%s%.*s%sv=8", *q == '/' ? "" : "/", (int)rl, q, has_q ? "&" : "?");
    if (n < 0 || (size_t)n >= target_n) return -1;
    *port = pt; return 0;
}

static double mono(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec / 1e9; }
static void vlog(vc *v, const char *fmt, ...) {
    char b[240]; va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    if (v->cb.log) v->cb.log(v->ctx, b);
}
static void idstr(char out[24], uint64_t id) { snprintf(out, 24, "%llu", (unsigned long long)id); }

// ---- DAVE (dl held unless said)
static void dave_fail(const char *source, const char *reason, void *u) { vlog(u, "voice: encryption: %s: %s", source ? source : "", reason ? reason : ""); }
static int send_bin(ws *w, int op, const uint8_t *p, size_t n) {
    uint8_t *m = malloc(n + 1); if (!m) return -1;
    m[0] = (uint8_t)op; memcpy(m + 1, p, n); int r = ws_send(w, WS_BINARY, m, n + 1); free(m); return r;
}
static void slot_key(vc *v, slot *s) {   // this speaker's decryptor gets the current epoch's key
    char id[24]; idstr(id, s->user);
    DAVEKeyRatchetHandle k = v->group ? daveSessionGetKeyRatchet(v->ds, id) : NULL;
    if (k) { daveDecryptorTransitionToKeyRatchet(s->dx, k); daveKeyRatchetDestroy(k); }
}
// Start (or start again) the MLS session for this call and offer our key package
static void dave_begin(vc *v, ws *w, int ver) {
    pthread_mutex_lock(&v->dl);
    if (!v->ds) v->ds = daveSessionCreate(NULL, "", dave_fail, v);
    char me[24]; idstr(me, v->j.user);
    daveSessionInit(v->ds, (uint16_t)ver, v->j.channel, me);
    daveSessionAddRecognizedUser(v->ds, me);
    for (int i = 0; i < v->nusers; i++) { char id[24]; idstr(id, v->users[i]); daveSessionAddRecognizedUser(v->ds, id); }
    if (v->ext_n) daveSessionSetExternalSender(v->ds, v->ext, v->ext_n);
    v->dave_cfg = ver; v->group = 0;
    uint8_t *kp = NULL; size_t n = 0; daveSessionGetMarshalledKeyPackage(v->ds, &kp, &n);
    pthread_mutex_unlock(&v->dl);
    if (kp && n) send_bin(w, 26, kp, n);
    vlog(v, "voice: encryption: version %d, key package of %zu bytes offered", ver, n);
    daveFree(kp);
}
static void dave_execute(vc *v, int ver) {   // frames are encrypted the new way from here on
    if (ver == 0) daveEncryptorSetPassthroughMode(v->ex, true);
    else {
        char me[24]; idstr(me, v->j.user);
        DAVEKeyRatchetHandle k = v->group ? daveSessionGetKeyRatchet(v->ds, me) : NULL;
        if (k) { daveEncryptorSetKeyRatchet(v->ex, k); daveKeyRatchetDestroy(k); }
        daveEncryptorSetPassthroughMode(v->ex, false);
    }
    v->dave_ver = ver;
}
// A change of keys or version was prepared: number 0 takes effect at once, any other when the server says (op 22)
static void dave_transition(vc *v, ws *w, int id, int ver) {
    if (id == 0) { dave_execute(v, ver); return; }
    int at = 0; for (int i = 0; i < 8; i++) if (!v->pend[i].used || v->pend[i].id == id) { at = i; break; }
    v->pend[at].used = 1; v->pend[at].id = id; v->pend[at].ver = ver;
    char m[80]; snprintf(m, sizeof m, "{\"op\":23,\"d\":{\"transition_id\":%d}}", id); ws_send(w, WS_TEXT, m, strlen(m));
}
static void dave_bad(vc *v, ws *w, int id, const char *what) {   // a commit or welcome we can't use: say so, start over
    char m[80]; snprintf(m, sizeof m, "{\"op\":31,\"d\":{\"transition_id\":%d}}", id); ws_send(w, WS_TEXT, m, strlen(m));
    vlog(v, "voice: encryption: %s %d not usable, starting the session again", what, id);
    dave_begin(v, w, v->dave_cfg);
}
static void dave_binary(vc *v, ws *w, int op, const uint8_t *p, size_t n) {
    if (op == 25) {                                    // the voice server's credentials for the MLS group
        free(v->ext); v->ext = malloc(n ? n : 1); v->ext_n = v->ext ? n : 0; if (v->ext) memcpy(v->ext, p, n);
        pthread_mutex_lock(&v->dl); if (v->ds && v->dave_cfg) daveSessionSetExternalSender(v->ds, p, n); pthread_mutex_unlock(&v->dl);
        return;
    }
    if (!v->ds) return;
    if (op == 27) {                                    // proposals (people to add or remove): answer with a commit
        uint8_t *out = NULL; size_t on = 0;
        pthread_mutex_lock(&v->dl); daveSessionProcessProposals(v->ds, p, n, &out, &on); pthread_mutex_unlock(&v->dl);
        if (out && on) send_bin(w, 28, out, on);
        daveFree(out); return;
    }
    if ((op != 29 && op != 30) || n < 2) return;
    int id = p[0] << 8 | p[1], ok = 0, ignored = 0;
    pthread_mutex_lock(&v->ml); pthread_mutex_lock(&v->dl);
    if (op == 29) {                                    // the commit everyone moves to
        DAVECommitResultHandle r = daveSessionProcessCommit(v->ds, p + 2, n - 2);
        ok = r && !daveCommitResultIsFailed(r); ignored = r && daveCommitResultIsIgnored(r);
        if (r) daveCommitResultDestroy(r);
    } else {                                           // a welcome: we were added to the group
        DAVEWelcomeResultHandle r = daveSessionProcessWelcome(v->ds, p + 2, n - 2);
        ok = r != NULL; if (r) daveWelcomeResultDestroy(r);
    }
    if (ok && !ignored) {
        v->group = 1;
        for (int i = 0; i < SLOTS; i++) if (v->s[i].used) slot_key(v, &v->s[i]);
        dave_transition(v, w, id, v->dave_cfg);
    }
    pthread_mutex_unlock(&v->dl); pthread_mutex_unlock(&v->ml);
    if (!ok) dave_bad(v, w, id, op == 29 ? "commit" : "welcome");
    else if (!ignored) vlog(v, "voice: encryption: %s %d taken", op == 29 ? "commit" : "welcome", id);
}

// ---- the speakers (ml held)
static slot *slot_for(vc *v, uint64_t user, uint32_t ssrc) {
    slot *s = NULL;
    for (int i = 0; i < SLOTS; i++) if (v->s[i].used && v->s[i].user == user) s = &v->s[i];
    if (!s) {
        for (int i = 0; i < SLOTS && !s; i++) if (!v->s[i].used) s = &v->s[i];
        if (!s) return NULL;
        int err = 0; memset(s, 0, sizeof *s);
        s->dec = opus_decoder_create(48000, 2, &err); if (!s->dec) return NULL;
        pthread_mutex_lock(&v->dl);
        s->dx = daveDecryptorCreate(); s->user = user; s->used = 1;
        if (v->dave_cfg) slot_key(v, s); else daveDecryptorTransitionToPassthroughMode(s->dx, true);
        pthread_mutex_unlock(&v->dl);
    }
    s->ssrc = ssrc; return s;
}
static void slot_drop(vc *v, slot *s) {
    if (s->dec) opus_decoder_destroy(s->dec);
    pthread_mutex_lock(&v->dl); if (s->dx) daveDecryptorDestroy(s->dx); pthread_mutex_unlock(&v->dl);
    memset(s, 0, sizeof *s);
}
static void push(slot *s, const int16_t *pcm, int frames) {
    for (int i = 0; i < frames && s->n < RING; i++, s->n++) {
        unsigned w = (s->r + s->n) % RING; s->ring[2 * w] = pcm[2 * i]; s->ring[2 * w + 1] = pcm[2 * i + 1]; }
}

// ---- receive
static void *run_rx(void *arg) {
    vc *v = arg; static const uint8_t SILENCE[3] = {0xf8, 0xff, 0xfe};
    uint8_t pkt[2048], pay[2048], plain[2048]; int16_t *pcm = malloc(sizeof(int16_t) * 5760 * 2);
    while (!v->stop && pcm) {
        struct pollfd pf = { v->udp, POLLIN, 0 };
        if (poll(&pf, 1, 100) <= 0) continue;
        ssize_t n = recv(v->udp, pkt, sizeof pkt, 0);
        if (n < 32 || (pkt[1] & 0x7f) != 0x78) continue;       // keep-alive echoes, RTCP, anything else
        uint16_t seq; uint32_t ts, ssrc;
        int pn = vc_open(v->mode, v->key, pkt, (size_t)n, pay, sizeof pay, &seq, &ts, &ssrc);
        if (pn < 0) { v->bad++; continue; }
        pthread_mutex_lock(&v->ml);
        slot *s = NULL; for (int i = 0; i < SLOTS; i++) if (v->s[i].used && v->s[i].ssrc == ssrc) s = &v->s[i];
        const uint8_t *op = pay; int on = pn;
        if (s && v->dave_cfg && !(pn == 3 && !memcmp(pay, SILENCE, 3))) {
            size_t wrote = 0;
            pthread_mutex_lock(&v->dl);
            int r = daveDecryptorDecrypt(s->dx, DAVE_MEDIA_TYPE_AUDIO, pay, (size_t)pn, plain, sizeof plain, &wrote);
            pthread_mutex_unlock(&v->dl);
            if (r != DAVE_DECRYPTOR_RESULT_CODE_SUCCESS) { v->bad++; s = NULL; } else { op = plain; on = (int)wrote; }
        }
        if (s) {
            int gap = s->have_seq ? (int16_t)(seq - s->seq) : 1;
            if (gap > 0 || gap < -200) {
                if (gap > 1 && gap <= 4) for (int k = 1; k < gap; k++) {      // a few lost packets: let Opus fill them in
                    int f = opus_decode(s->dec, NULL, 0, pcm, 960, 0); if (f > 0) push(s, pcm, f); v->lost++; }
                int f = opus_decode(s->dec, op, on, pcm, 5760, 0);
                if (f > 0) { push(s, pcm, f); v->heard++; } else v->bad++;
                s->seq = seq; s->have_seq = 1;
            }
        }
        pthread_mutex_unlock(&v->ml);
    }
    free(pcm); return NULL;
}

// ---- how loud each person is for us (the app's choice; kept across calls)
#define VOLS 64
static struct { uint64_t user; int pct; } g_vol[VOLS]; static int g_nvol; static pthread_mutex_t g_vol_mu = PTHREAD_MUTEX_INITIALIZER;
void vc_volume(uint64_t user, int percent) {
    int pct = percent < 0 ? 0 : percent > 200 ? 200 : percent, at = -1; if (!user) return;
    pthread_mutex_lock(&g_vol_mu);
    for (int i = 0; i < g_nvol; i++) if (g_vol[i].user == user) at = i;
    if (pct == 100) { if (at >= 0) g_vol[at] = g_vol[--g_nvol]; }          // (100: no entry)
    else { if (at < 0 && g_nvol < VOLS) at = g_nvol++; if (at >= 0) { g_vol[at].user = user; g_vol[at].pct = pct; } }
    pthread_mutex_unlock(&g_vol_mu);
}
static int vol_of(uint64_t user) {
    int pct = 100; pthread_mutex_lock(&g_vol_mu);
    for (int i = 0; i < g_nvol; i++) if (g_vol[i].user == user) pct = g_vol[i].pct;
    pthread_mutex_unlock(&g_vol_mu); return pct;
}
// ---- sound: the mix out, the microphone in
static void mix(vc *v) {
    int32_t acc[480 * 2] = {0}; int16_t out[480 * 2]; int talking = 0;
    pthread_mutex_lock(&v->ml);
    for (int i = 0; i < SLOTS; i++) {
        slot *s = &v->s[i]; if (!s->used) continue;
        if (!s->playing && s->n >= PREFILL) s->playing = 1;
        if (!s->playing) continue;
        unsigned take = s->n < 480 ? s->n : 480; int g = vol_of(s->user);
        for (unsigned k = 0; k < take; k++) { unsigned r = (s->r + k) % RING; acc[2 * k] += s->ring[2 * r] * g / 100; acc[2 * k + 1] += s->ring[2 * r + 1] * g / 100; }
        s->r = (s->r + take) % RING; s->n -= take; talking++;
        if (take < 480) s->playing = 0;                 // ran dry: wait for a little to build up again
    }
    pthread_mutex_unlock(&v->ml);
    v->speaking = talking;
    for (int k = 0; k < 960; k++) out[k] = (int16_t)(acc[k] > 32767 ? 32767 : acc[k] < -32768 ? -32768 : acc[k]);
    if (v->cb.play) v->cb.play(v->ctx, out, 480);
}
static void *run_au(void *arg) {
    vc *v = arg; OpusEncoder *enc = NULL; int enc_rate = 0;
    uint16_t seq = 0; uint32_t ts = 0, ctr = 0; uint64_t tick = 0; double t0 = mono(), alive = 0;
    int16_t pcm[960]; uint8_t op[1200], sealed[1400], frame[1300]; int hang = 0, tail = 0;
    while (!v->stop) {
        double due = t0 + (double)(++tick) * 0.010, now = mono();
        if (due > now) { struct timespec ts_ = { 0, (long)((due - now) * 1e9) }; nanosleep(&ts_, NULL); }
        else if (now - due > 0.2) { t0 = now; tick = 0; }          // fell far behind (the console was busy): start the clock again
        mix(v);
        if (now - alive > 5) { uint8_t ka[8] = {0}; memcpy(ka, &tick, 4); sendto(v->udp, ka, 8, 0, (struct sockaddr *)&v->to, sizeof v->to); alive = now; }
        if (!(tick & 1) || !v->cb.mic) continue;
        int rate = 48000;
        if (!v->cb.mic(v->ctx, pcm, &rate)) continue;
        if (!v->spoke) { v->speak_due = 1; continue; }             // "speaking" has to be said before the first sound
        {   // muted, digital silence (the controller's mute button) or under the gate: nothing goes out but five frames of
            // Opus silence to end what was said (they go out as they are: silence is not end-to-end encrypted)
            int peak = 0, gate = v->gate; for (int k = 0; k < rate / 50; k++) { int a = pcm[k] < 0 ? -pcm[k] : pcm[k]; if (a > peak) peak = a; }
            if (peak >= (gate > 0 ? gate : 1)) hang = 15; else if (hang > 0) hang--;
            if (v->mute || !hang) {
                v->talking = 0;
                if (tail > 0) { static const uint8_t SIL[3] = {0xf8, 0xff, 0xfe}; tail--;
                    int sn = vc_seal(v->mode, v->key, seq++, ts, v->ssrc, ctr++, SIL, 3, sealed, sizeof sealed); ts += 960;
                    if (sn > 0) sendto(v->udp, sealed, (size_t)sn, 0, (struct sockaddr *)&v->to, sizeof v->to); }
                else ts += 960;
                continue;
            }
            tail = 5;
        }
        if (!enc || enc_rate != rate) {
            if (enc) opus_encoder_destroy(enc);
            int err = 0; enc = opus_encoder_create(rate, 1, OPUS_APPLICATION_VOIP, &err); enc_rate = rate;
            if (!enc) continue;
            opus_encoder_ctl(enc, OPUS_SET_BITRATE(40000));
        }
        int n = opus_encode(enc, pcm, rate / 50, op, sizeof op); if (n <= 0) continue;
        const uint8_t *pay = op; size_t pn = (size_t)n;
        if (v->dave_cfg) {
            size_t wrote = 0;
            pthread_mutex_lock(&v->dl);
            int r = daveEncryptorEncrypt(v->ex, DAVE_MEDIA_TYPE_AUDIO, v->ssrc, op, (size_t)n, frame, sizeof frame, &wrote);
            pthread_mutex_unlock(&v->dl);
            if (r != DAVE_ENCRYPTOR_RESULT_CODE_SUCCESS) continue;  // no key yet: nothing goes out unencrypted
            pay = frame; pn = wrote;
        }
        int sn = vc_seal(v->mode, v->key, seq++, ts, v->ssrc, ctr++, pay, pn, sealed, sizeof sealed); ts += 960;
        if (sn > 0 && sendto(v->udp, sealed, (size_t)sn, 0, (struct sockaddr *)&v->to, sizeof v->to) == sn) { v->sent++; v->talking = 1; }
    }
    if (enc) opus_encoder_destroy(enc);
    return NULL;
}

// ---- control: the voice gateway
static int send_text(ws *w, const char *s) { return ws_send(w, WS_TEXT, s, strlen(s)); }
// {"op":..,"d":..,"seq":..}: 0 and op, d (a slice of m), seq (-1: none)
static int envelope(const char *m, size_t n, int *op, const char **d, size_t *dn, int64_t *seq) {
    js j; js_init(&j, m, n); char k[16]; *op = -1; *d = "null"; *dn = 4; *seq = -1;
    if (!js_obj(&j)) return -1;
    while (js_key(&j, k, sizeof k)) {
        if (!strcmp(k, "op")) *op = (int)js_int(&j);
        else if (!strcmp(k, "seq")) *seq = js_int(&j);
        else if (!strcmp(k, "d")) { const char *a = j.p; js_skip(&j); *d = a; *dn = (size_t)(j.p - a); }
        else js_skip(&j);
    }
    return j.err || *op < 0 ? -1 : 0;
}
static int discover(vc *v, char *ip, size_t ipn, int *port, char *why, size_t wn) {   // our address as the voice server sees it
    uint8_t q[74] = {0, 1, 0, 70, (uint8_t)(v->ssrc >> 24), (uint8_t)(v->ssrc >> 16), (uint8_t)(v->ssrc >> 8), (uint8_t)v->ssrc}, a[128];
    for (int tries = 0; tries < 4 && !v->stop; tries++) {
        sendto(v->udp, q, sizeof q, 0, (struct sockaddr *)&v->to, sizeof v->to);
        struct pollfd pf = { v->udp, POLLIN, 0 };
        for (double end = mono() + 1.5; mono() < end; ) {
            if (poll(&pf, 1, 200) <= 0) continue;
            ssize_t n = recv(v->udp, a, sizeof a, 0);
            if (n >= 74 && a[0] == 0 && a[1] == 2) { a[71] = 0; snprintf(ip, ipn, "%s", (char *)a + 8); *port = a[72] << 8 | a[73]; return 0; }
        }
    }
    snprintf(why, wn, "the voice server didn't answer over UDP (a firewall?)"); return -1;
}
// 0: left on request; -1: over (thrown out, the call ended); -2: the connection failed
static int session(vc *v, ws *w, char *why, size_t wn) {
    uint8_t *m; int wop = 0, code = 0, op; const char *d; size_t dn; int64_t seq; char out[700], k[40];
    int n = ws_recv(w, &m, &wop, &code, 15000, 1 << 20);
    if (n < 0 || wop != WS_TEXT || envelope((char *)m, (size_t)n, &op, &d, &dn, &seq) || op != 8) { snprintf(why, wn, "no hello from the voice server: %s", n < 0 ? ws_why(w) : "something else came"); return -2; }
    double interval = 13.75;
    { js j; js_init(&j, d, dn); if (js_obj(&j)) while (js_key(&j, k, sizeof k)) { if (!strcmp(k, "heartbeat_interval")) interval = js_num(&j) / 1000.0; else js_skip(&j); } }
    if (interval < 0.05) interval = 0.05;
    snprintf(out, sizeof out, "{\"op\":0,\"d\":{\"server_id\":\"%llu\",\"user_id\":\"%llu\",\"session_id\":\"%s\",\"token\":\"%s\",\"max_dave_protocol_version\":%u}}",
             (unsigned long long)v->j.guild, (unsigned long long)v->j.user, v->j.session, v->j.token, daveMaxSupportedProtocolVersion());
    if (send_text(w, out)) { snprintf(why, wn, "%s", ws_why(w)); return -2; }
    double next = mono() + interval, said = mono();
    for (;;) {
        if (v->stop) { snprintf(why, wn, "left"); return 0; }
        double now = mono();
        if (now >= next) {
            if (v->have_ack) snprintf(out, sizeof out, "{\"op\":3,\"d\":{\"t\":%lld,\"seq_ack\":%lld}}", (long long)(now * 1000), (long long)v->seq_ack);
            else snprintf(out, sizeof out, "{\"op\":3,\"d\":{\"t\":%lld}}", (long long)(now * 1000));
            if (send_text(w, out)) { snprintf(why, wn, "%s", ws_why(w)); return -2; }
            next = now + interval;
        }
        if (v->speak_due && v->live) {
            v->speak_due = 0; snprintf(out, sizeof out, "{\"op\":5,\"d\":{\"speaking\":1,\"delay\":0,\"ssrc\":%u}}", v->ssrc);
            if (send_text(w, out)) { snprintf(why, wn, "%s", ws_why(w)); return -2; }
            v->spoke = 1;
        }
        if (v->live && now - said > 30) {
            said = now; vlog(v, "voice: %d packets sent, %d heard, %d lost, %d not decodable, %d others here, encryption version %d",
                             (int)v->sent, (int)v->heard, (int)v->lost, (int)v->bad, v->nusers, (int)v->dave_ver);
        }
        n = ws_recv(w, &m, &wop, &code, 20, 1 << 20);
        if (n == NET_TIMEOUT) continue;
        if (n < 0) { snprintf(why, wn, "the voice connection was lost: %s", ws_why(w)); return -2; }
        if (wop == WS_CLOSE) {
            snprintf(why, wn, code == 4014 ? "disconnected from the channel" : code == 4022 ? "the call ended" :
                              code == 4017 ? "this channel needs end-to-end encryption this build can't do" :
                              code == 4006 || code == 4009 ? "the voice session ran out" : "the voice server closed the connection (%d)", code);
            return code == 4014 || code == 4022 || code == 4017 || code == 4004 || code == 4016 ? -1 : -2;
        }
        if (wop == WS_BINARY) {
            if (n < 3) continue;
            v->seq_ack = m[0] << 8 | m[1]; v->have_ack = 1;
            dave_binary(v, w, m[2], m + 3, (size_t)n - 3); continue;
        }
        if (wop != WS_TEXT || envelope((char *)m, (size_t)n, &op, &d, &dn, &seq)) continue;
        if (seq >= 0) { v->seq_ack = seq; v->have_ack = 1; }
        js j; js_init(&j, d, dn);
        if (op == 2) {                                 // ready: where the sound goes, and how it may be encrypted
            char ip[64] = "", me[64] = ""; int port = 0, gcm = 0, xcha = 0, myport = 0;
            if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
                if (!strcmp(k, "ssrc")) v->ssrc = (uint32_t)js_int(&j);
                else if (!strcmp(k, "ip")) js_str(&j, ip, sizeof ip);
                else if (!strcmp(k, "port")) port = (int)js_int(&j);
                else if (!strcmp(k, "modes")) { if (js_arr(&j)) while (js_elem(&j)) { char mo[48]; js_str(&j, mo, sizeof mo);
                        if (!strcmp(mo, "aead_aes256_gcm_rtpsize")) gcm = 1; else if (!strcmp(mo, "aead_xchacha20_poly1305_rtpsize")) xcha = 1; } }
                else js_skip(&j);
            }
            if (!gcm && !xcha) { snprintf(why, wn, "the voice server offers no encryption this build knows"); return -1; }
            v->udp = socket(AF_INET, SOCK_DGRAM, 0);
            memset(&v->to, 0, sizeof v->to); v->to.sin_family = AF_INET; v->to.sin_port = htons((uint16_t)port);
            if (v->udp < 0 || inet_pton(AF_INET, ip, &v->to.sin_addr) != 1) { snprintf(why, wn, "no UDP socket for the voice server"); return -1; }
            if (discover(v, me, sizeof me, &myport, why, wn)) return -2;
            pthread_mutex_lock(&v->dl); daveEncryptorAssignSsrcToCodec(v->ex, v->ssrc, DAVE_CODEC_OPUS); pthread_mutex_unlock(&v->dl);
            snprintf(out, sizeof out, "{\"op\":1,\"d\":{\"protocol\":\"udp\",\"data\":{\"address\":\"%s\",\"port\":%d,\"mode\":\"%s\"}}}",
                     me, myport, gcm ? "aead_aes256_gcm_rtpsize" : "aead_xchacha20_poly1305_rtpsize");
            if (send_text(w, out)) { snprintf(why, wn, "%s", ws_why(w)); return -1; }
        }
        else if (op == 4) {                            // session description: the key, and whether the call is end-to-end encrypted
            int ver = 0, kn = 0; char mo[48] = "";
            if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
                if (!strcmp(k, "mode")) js_str(&j, mo, sizeof mo);
                else if (!strcmp(k, "dave_protocol_version")) ver = (int)js_int(&j);
                else if (!strcmp(k, "secret_key")) { if (js_arr(&j)) while (js_elem(&j)) { int b = (int)js_int(&j); if (kn < 32) v->key[kn] = (uint8_t)b; kn++; } }
                else js_skip(&j);
            }
            v->mode = !strcmp(mo, "aead_aes256_gcm_rtpsize") ? VC_MODE_GCM : !strcmp(mo, "aead_xchacha20_poly1305_rtpsize") ? VC_MODE_XCHACHA : VC_MODE_NONE;
            if (kn != 32 || v->mode == VC_MODE_NONE) { snprintf(why, wn, "the voice server's session description is not usable"); return -1; }
            if (v->live) continue;
            pthread_mutex_lock(&v->dl); daveEncryptorSetPassthroughMode(v->ex, ver == 0); pthread_mutex_unlock(&v->dl);
            if (ver > 0) dave_begin(v, w, ver);
            v->live = 1;
            v->rx_on = !pthread_create(&v->th_rx, NULL, run_rx, v); v->au_on = !pthread_create(&v->th_au, NULL, run_au, v);
            vlog(v, "voice: connected (%s, end-to-end encryption %s)", v->mode == VC_MODE_GCM ? "AES-256-GCM" : "XChaCha20-Poly1305", ver ? "on" : "off");
            if (v->cb.state) v->cb.state(v->ctx, VC_LIVE, "");
        }
        else if (op == 5 || op == 13) {                // someone's sound source, or someone left
            uint64_t user = 0; uint32_t ssrc = 0;
            if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
                if (!strcmp(k, "user_id")) user = js_id(&j); else if (!strcmp(k, "ssrc")) ssrc = (uint32_t)js_int(&j); else js_skip(&j); }
            if (!user || user == v->j.user) continue;
            pthread_mutex_lock(&v->ml);
            if (op == 5) slot_for(v, user, ssrc);
            else {
                for (int i = 0; i < SLOTS; i++) if (v->s[i].used && v->s[i].user == user) slot_drop(v, &v->s[i]);
                for (int i = 0; i < v->nusers; i++) if (v->users[i] == user) { v->users[i] = v->users[--v->nusers]; break; }
                char id[24]; idstr(id, user);
                pthread_mutex_lock(&v->dl); if (v->ds) daveSessionRemoveRecognizedUser(v->ds, id); pthread_mutex_unlock(&v->dl);
            }
            pthread_mutex_unlock(&v->ml);
        }
        else if (op == 11) {                           // who else is connected
            if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
                if (strcmp(k, "user_ids")) { js_skip(&j); continue; }
                if (js_arr(&j)) while (js_elem(&j)) {
                    uint64_t u = js_id(&j); int have = u == v->j.user || !u;
                    for (int i = 0; i < v->nusers; i++) if (v->users[i] == u) have = 1;
                    if (have || v->nusers >= 64) continue;
                    v->users[v->nusers++] = u; char id[24]; idstr(id, u);
                    pthread_mutex_lock(&v->dl); if (v->ds) daveSessionAddRecognizedUser(v->ds, id); pthread_mutex_unlock(&v->dl);
                }
            }
        }
        else if (op == 21 || op == 22 || op == 24) {   // DAVE: prepare a transition, execute one, prepare an epoch
            int ver = 0, id = 0, epoch = 0;
            if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
                if (!strcmp(k, "protocol_version")) ver = (int)js_int(&j); else if (!strcmp(k, "transition_id")) id = (int)js_int(&j);
                else if (!strcmp(k, "epoch")) epoch = (int)js_int(&j); else js_skip(&j); }
            if (op == 24) { if (epoch == 1) dave_begin(v, w, ver); continue; }
            pthread_mutex_lock(&v->ml); pthread_mutex_lock(&v->dl);
            if (op == 21) {
                if (ver == 0) for (int i = 0; i < SLOTS; i++) if (v->s[i].used) daveDecryptorTransitionToPassthroughMode(v->s[i].dx, true);
                dave_transition(v, w, id, ver);
            } else for (int i = 0; i < 8; i++) if (v->pend[i].used && v->pend[i].id == id) {
                v->pend[i].used = 0; dave_execute(v, v->pend[i].ver);
                if (v->pend[i].ver == 0) v->dave_cfg = 0;
            }
            pthread_mutex_unlock(&v->dl); pthread_mutex_unlock(&v->ml);
        }
    }
}
static void *run_ctl(void *arg) {
    vc *v = arg; char why[200] = "", host[200], target[400]; int port = 443, tls = 1, err = 0, r = -2;
    int bad = vc_endpoint_parse(v->j.endpoint, host, sizeof host, &port, target, sizeof target);
    if (g_test_port) { port = g_test_port; tls = g_test_tls; }
    if (v->cb.state) v->cb.state(v->ctx, VC_CONNECTING, "");
    ws *w = NULL;
    if (bad) snprintf(why, sizeof why, "the voice server's address can't be read (%d bytes)", (int)strlen(v->j.endpoint));
    else {
        if (strlen(target) > 5) vlog(v, "voice: the server's address has a route (%d bytes), kept", (int)strlen(target) - 5);
        w = ws_open(host, port, tls, target, NULL, 15000, &err, why, sizeof why);
    }
    if (w) { r = session(v, w, why, sizeof why); ws_close(w, 1000); }
    if (v->stop) r = 0;
    v->stop = 1;
    if (v->rx_on) pthread_join(v->th_rx, NULL);
    if (v->au_on) pthread_join(v->th_au, NULL);
    vlog(v, "voice: ended: %s (%d sent, %d heard, %d lost, %d not decodable)", why, (int)v->sent, (int)v->heard, (int)v->lost, (int)v->bad);
    if (v->cb.state) v->cb.state(v->ctx, r == -2 ? VC_LOST : VC_ENDED, why);
    return NULL;
}

vc *vc_start(const vc_join *j, const vc_cb *cb, void *ctx) {
    pthread_once(&g_once, once);
    vc *v = calloc(1, sizeof *v); if (!v) return NULL;
    v->j = *j; v->cb = *cb; v->ctx = ctx; v->udp = -1;
    pthread_mutex_init(&v->dl, NULL); pthread_mutex_init(&v->ml, NULL);
    v->ex = daveEncryptorCreate();
    if (!v->ex || pthread_create(&v->th_ctl, NULL, run_ctl, v)) { if (v->ex) daveEncryptorDestroy(v->ex); free(v); return NULL; }
    return v;
}
void vc_stop(vc *v) {
    if (!v) return;
    v->stop = 1; pthread_join(v->th_ctl, NULL);
    for (int i = 0; i < SLOTS; i++) if (v->s[i].used) slot_drop(v, &v->s[i]);
    if (v->ex) daveEncryptorDestroy(v->ex);
    if (v->ds) daveSessionDestroy(v->ds);
    if (v->udp >= 0) close(v->udp);
    free(v->ext); memset(v->key, 0, sizeof v->key); memset(&v->j, 0, sizeof v->j);
    pthread_mutex_destroy(&v->dl); pthread_mutex_destroy(&v->ml); free(v);
}
void vc_get_stats(vc *v, vc_stats *o) {
    memset(o, 0, sizeof *o); if (!v) return;
    o->others = v->nusers; o->speaking = v->speaking; o->dave = v->dave_ver; o->sent = v->sent; o->heard = v->heard; o->lost = v->lost; o->undecodable = v->bad; o->talking = v->talking;
}
void vc_mute(vc *v, int on) { if (v) v->mute = on; }
void vc_gate(vc *v, int level) { if (v) v->gate = level; }
int vc_talking(vc *v, uint64_t *users, int max) {
    int n = 0; if (!v) return 0;
    pthread_mutex_lock(&v->ml);
    for (int i = 0; i < SLOTS && n < max; i++) if (v->s[i].used && v->s[i].playing) users[n++] = v->s[i].user;
    pthread_mutex_unlock(&v->ml);
    return n;
}

// ---- the libraries, tried once on this machine (the "vtest" trigger on the console)
static void quiet(const char *a, const char *b, void *c) { (void)a; (void)b; (void)c; }
const char *vc_selftest(void) {
    pthread_once(&g_once, once);
    uint8_t key[32], pay[40], sealed[80], back[80]; uint16_t seq; uint32_t ts, ssrc;
    if (RAND_bytes(key, sizeof key) != 1) return "no random bytes";
    memset(pay, 0x5a, sizeof pay);
    for (int mode = VC_MODE_GCM; mode <= VC_MODE_XCHACHA; mode++) {
        int n = vc_seal(mode, key, 7, 960, 42, 1, pay, sizeof pay, sealed, sizeof sealed);
        if (n != 72 || vc_open(mode, key, sealed, (size_t)n, back, sizeof back, &seq, &ts, &ssrc) != 40 || memcmp(pay, back, 40) || seq != 7 || ssrc != 42)
            return mode == VC_MODE_GCM ? "AES-256-GCM failed" : "XChaCha20-Poly1305 failed";
        sealed[20] ^= 1; if (vc_open(mode, key, sealed, (size_t)n, back, sizeof back, &seq, &ts, &ssrc) >= 0) return "a changed packet was accepted";
    }
    DAVESessionHandle s = daveSessionCreate(NULL, "", quiet, NULL); if (!s) return "no MLS session";
    daveSessionInit(s, daveMaxSupportedProtocolVersion(), 1, "2");
    uint8_t *kp = NULL; size_t kn = 0; daveSessionGetMarshalledKeyPackage(s, &kp, &kn); daveFree(kp);
    DAVEWelcomeResultHandle wr = daveSessionProcessWelcome(s, pay, sizeof pay);   // not a welcome: refused through a C++ exception
    if (wr) daveWelcomeResultDestroy(wr);
    daveSessionDestroy(s);
    if (!kn) return "no MLS key package"; if (wr) return "MLS took nonsense";
    int err = 0; OpusEncoder *e = opus_encoder_create(16000, 1, OPUS_APPLICATION_VOIP, &err); OpusDecoder *d = opus_decoder_create(48000, 2, &err);
    static int16_t in[320], outp[960 * 2]; uint8_t pk[400]; int ok = 0;
    if (e && d) { int n = opus_encode(e, in, 320, pk, sizeof pk); ok = n > 0 && opus_decode(d, pk, n, outp, 960, 0) == 960; }
    if (e) opus_encoder_destroy(e); if (d) opus_decoder_destroy(d);
    return ok ? "" : "Opus failed";
}
