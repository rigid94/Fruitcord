// voice_probe.cpp - a payload of its own (not an app) that answers, on the real console, what voice chat stands on:
//   1. C++ exceptions work in a payload (mlspp throws)       2. libcrypto: random, AES-256-GCM, a P-256 key
//   3. libdave makes an MLS key package                       4. libopus encodes and decodes, and how fast
// Writes /data/fruitcord-voice-probe.log and exits. Contacts nothing. The microphone has a probe of its own: mic_probe.c.
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/ec.h>
#include <openssl/err.h>
#include <dave/dave.h>
#include <opus/opus.h>

static FILE *L;
static void say(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    if (L) { vfprintf(L, fmt, ap); fputc('\n', L); fflush(L); fsync(fileno(L)); }
    va_end(ap);
}
static double now_ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec / 1e6; }

// ---- 2: libcrypto, fed random bytes by the system's arc4random (the app uses net/rng.c the same way)
static int rnd_bytes(unsigned char *b, int n) { arc4random_buf(b, (size_t)n); return 1; }
static int rnd_status(void) { return 1; }
static const RAND_METHOD rnd = { NULL, rnd_bytes, NULL, NULL, rnd_bytes, rnd_status };

static void t_crypto(void) {
    RAND_set_rand_method(&rnd);
    unsigned char key[32], iv[12], pt[64], ct[80], tag[16], back[64]; int n = 0, m = 0;
    say("crypto: %s", OpenSSL_version(OPENSSL_VERSION));
    say("crypto: RAND_bytes %d", RAND_bytes(key, sizeof key)); RAND_bytes(iv, sizeof iv); memset(pt, 0x5a, sizeof pt);
    EVP_CIPHER_CTX *c = EVP_CIPHER_CTX_new();
    int ok = EVP_EncryptInit_ex(c, EVP_aes_256_gcm(), NULL, key, iv) && EVP_EncryptUpdate(c, ct, &n, pt, sizeof pt) &&
             EVP_EncryptFinal_ex(c, ct + n, &m) && EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_GET_TAG, 16, tag);
    ok = ok && EVP_DecryptInit_ex(c, EVP_aes_256_gcm(), NULL, key, iv) && EVP_DecryptUpdate(c, back, &n, ct, sizeof pt) &&
         EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_GCM_SET_TAG, 16, tag) && EVP_DecryptFinal_ex(c, back + n, &m) && !memcmp(pt, back, sizeof pt);
    EVP_CIPHER_CTX_free(c);
    say("crypto: AES-256-GCM round trip %s", ok ? "ok" : "FAILED");
    c = EVP_CIPHER_CTX_new(); unsigned char iv2[12] = {0};
    ok = EVP_EncryptInit_ex(c, EVP_chacha20_poly1305(), NULL, key, iv2) && EVP_EncryptUpdate(c, ct, &n, pt, sizeof pt) && EVP_EncryptFinal_ex(c, ct + n, &m);
    EVP_CIPHER_CTX_free(c);
    say("crypto: ChaCha20-Poly1305 %s", ok ? "ok" : "FAILED");
    double t0 = now_ms(); EVP_PKEY *k = EVP_EC_gen("P-256");
    say("crypto: P-256 key %s in %.1f ms", k ? "ok" : "FAILED", now_ms() - t0);
    if (!k) { unsigned long e = ERR_get_error(); char b[160]; ERR_error_string_n(e, b, sizeof b); say("crypto: %s", b); }
    EVP_PKEY_free(k);
}

// ---- 3: libdave
static void dave_log(DAVELoggingSeverity s, const char *file, int line, const char *msg) {
    if (s >= DAVE_LOGGING_SEVERITY_WARNING) say("dave says (%d) %s", (int)s, msg);
    (void)file; (void)line;
}
static void dave_fail(const char *source, const char *reason, void *u) { say("dave failure: %s: %s", source, reason); (void)u; }
static void t_dave(void) {
    daveSetLogSinkCallback(dave_log);
    say("dave: highest protocol version %u", daveMaxSupportedProtocolVersion());
    double t0 = now_ms();
    DAVESessionHandle s = daveSessionCreate(NULL, "", dave_fail, NULL);
    daveSessionInit(s, daveMaxSupportedProtocolVersion(), 123456789012345678ull, "234567890123456789");
    uint8_t *kp = NULL; size_t n = 0; daveSessionGetMarshalledKeyPackage(s, &kp, &n);
    say("dave: key package %zu bytes in %.1f ms", n, now_ms() - t0);
    daveFree(kp);
    // bytes that are no MLS message at all: must come back as a failure, through a C++ exception inside the library
    uint8_t junk[40]; memset(junk, 0xee, sizeof junk);
    DAVEWelcomeResultHandle w = daveSessionProcessWelcome(s, junk, sizeof junk);
    say("dave: a junk welcome is %s", w ? "ACCEPTED (wrong)" : "refused (right)");
    if (w) daveWelcomeResultDestroy(w);
    DAVEEncryptorHandle e = daveEncryptorCreate(); daveEncryptorSetPassthroughMode(e, true);
    uint8_t in[20] = {1, 2, 3}, out[64]; size_t wrote = 0;
    int r = daveEncryptorEncrypt(e, DAVE_MEDIA_TYPE_AUDIO, 1, in, sizeof in, out, sizeof out, &wrote);
    say("dave: passthrough encrypt result %d, %zu bytes", r, wrote);
    daveEncryptorDestroy(e); daveSessionDestroy(s);
}

// ---- 4: libopus
static void t_opus(void) {
    int err = 0;
    OpusEncoder *enc = opus_encoder_create(48000, 1, OPUS_APPLICATION_VOIP, &err);
    OpusDecoder *dec = opus_decoder_create(48000, 2, &err);
    if (!enc || !dec) { say("opus: create FAILED (%d)", err); return; }
    opus_encoder_ctl(enc, OPUS_SET_BITRATE(48000));
    static int16_t pcm[960], out[960 * 2]; unsigned char pkt[400]; int bytes = 0, got = 0; long long peak = 0;
    double t0 = now_ms();
    for (int f = 0; f < 50; f++) {      // one second of a 440 Hz tone, 20 ms at a time
        for (int i = 0; i < 960; i++) pcm[i] = (int16_t)(12000 * sin(2 * M_PI * 440 * (f * 960 + i) / 48000.0));
        int n = opus_encode(enc, pcm, 960, pkt, sizeof pkt); if (n < 0) { say("opus: encode FAILED %d", n); return; }
        bytes += n; got = opus_decode(dec, pkt, n, out, 960, 0); if (got < 0) { say("opus: decode FAILED %d", got); return; }
        for (int i = 0; i < got * 2; i++) if (llabs(out[i]) > peak) peak = llabs(out[i]);
    }
    say("opus: %s, 1 s encoded to %d bytes and decoded (%d frames a packet, peak %lld) in %.1f ms", opus_get_version_string(), bytes, got, peak, now_ms() - t0);
    opus_encoder_destroy(enc); opus_decoder_destroy(dec);
}

int main(void) {
    L = fopen("/data/fruitcord-voice-probe.log", "w");
    say("voice probe start");
    try { throw std::runtime_error("thrown"); } catch (const std::exception &e) { say("c++: an exception was %s and caught", e.what()); }
    t_crypto(); t_dave(); t_opus();
    say("voice probe end");
    if (L) fclose(L);
    return 0;
}
