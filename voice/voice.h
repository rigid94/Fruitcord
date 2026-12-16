// voice.h - one Discord voice connection: the voice gateway (WebSocket), sound over UDP (RTP, Opus), the transport's
// encryption and Discord's end-to-end encryption for calls (DAVE, through Discord's own libdave).
// The app hands over what the main gateway said (VOICE_STATE_UPDATE's session id, VOICE_SERVER_UPDATE's token and
// endpoint) and two callbacks for sound. Three threads of its own; the callbacks run on them.
#pragma once
#include <stddef.h>
#include <stdint.h>

enum { VC_CONNECTING, VC_LIVE, VC_ENDED, VC_LOST };   // ENDED, LOST: the threads are finishing; why says what happened.
                                               // LOST: the connection failed (joining again may work); ENDED: it is over
typedef struct {
    char endpoint[320], token[160], session[100];   // endpoint: as Discord gives it: "host", "host:port" or "host:port/route"
    uint64_t guild, channel, user;                   // user: the bot's own id
} vc_join;
typedef struct {
    void (*state)(void *ctx, int state, const char *why);
    void (*log)(void *ctx, const char *line);        // for the app's log: no names, no tokens
    // 10 ms of what the others say, mixed: 480 frames, 48 kHz stereo. Called every 10 ms while live.
    void (*play)(void *ctx, const int16_t *pcm, unsigned frames);
    // The next 20 ms from the microphone, mono: 1 and *rate (16000 or 48000; pcm gets rate / 50 samples, at most 960),
    // or 0 when there is none right now (nothing is sent). May be NULL: listen only.
    int (*mic)(void *ctx, int16_t *pcm, int *rate);
} vc_cb;
typedef struct vc vc;
typedef struct { int others, speaking, dave, sent, heard, lost, undecodable, talking; } vc_stats;   // dave: the protocol version in use (0: none); talking: my own sound is going out

vc *vc_start(const vc_join *j, const vc_cb *cb, void *ctx);
void vc_stop(vc *v);                          // returns when its threads are gone (NULL is fine)
void vc_get_stats(vc *v, vc_stats *out);
// How loud this person is for us, in percent (0: not heard, 100: as they come, up to 200). Kept across calls: the app
// says it once. Only what we hear changes; nobody else in the channel is affected.
void vc_volume(uint64_t user, int percent);
void vc_mute(vc *v, int on);                  // 1: nothing from the microphone goes out
// 0: everything from the microphone goes out (but digital silence); else only while a sample reaches this level, and
// for 300 ms after (voice activation)
void vc_gate(vc *v, int level);
int vc_talking(vc *v, uint64_t *users, int max);   // the users whose sound is playing right now; returns how many
// A voice server address from Discord taken apart: "host[:port][/route][?query]", with or without "wss://" in front.
// target: what to ask the server for, the route kept (Discord answers 404 without it) and the gateway version added.
// 0, or -1 when it has no host or does not fit.
int vc_endpoint_parse(const char *endpoint, char *host, size_t host_n, int *port, char *target, size_t target_n);
void vc_endpoint_test(int tls, int port);     // tests: plain WebSocket and this port whatever the endpoint says (0, 0: back to normal)
const char *vc_selftest(void);                // the libraries on this machine: "" when all is well, else what failed

// ---- the transport's encryption and RTP (also used by the tests)
enum { VC_MODE_NONE, VC_MODE_GCM, VC_MODE_XCHACHA };   // aead_aes256_gcm_rtpsize, aead_xchacha20_poly1305_rtpsize
// One RTP packet out: 12-byte header, payload encrypted with the header as associated data, 16-byte tag, 4-byte counter.
// Returns its length (n + 32), or -1.
int vc_seal(int mode, const uint8_t key[32], uint16_t seq, uint32_t ts, uint32_t ssrc, uint32_t counter,
            const uint8_t *payload, size_t n, uint8_t *out, size_t cap);
// One packet in: checks and decrypts it, drops the header extension. Returns the payload's length (in out), or -1.
int vc_open(int mode, const uint8_t key[32], const uint8_t *pkt, size_t n, uint8_t *out, size_t cap,
            uint16_t *seq, uint32_t *ts, uint32_t *ssrc);
void vc_hchacha20(const uint8_t key[32], const uint8_t nonce[16], uint8_t out[32]);
