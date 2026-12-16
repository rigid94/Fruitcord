// test_voice.c - voice/voice.c against tests/fake_voice.c: the transport's encryption, the voice gateway's handshake,
// sound in both directions (real Opus, real AES-256-GCM / XChaCha20-Poly1305). End-to-end encryption (DAVE) needs
// Discord's voice server as the MLS group's outside party, so here it is only started and stopped (vc_selftest).
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <time.h>
#include "voice.h"
#include "fake_voice.h"
#include "t.h"

static atomic_int g_state = -1, g_play_calls, g_play_peak, g_mic_on, g_mic_n;
static char g_why[200]; static char g_log[4000];
static pthread_mutex_t g_lmu = PTHREAD_MUTEX_INITIALIZER;
static void st(void *c, int s, const char *why) { (void)c; pthread_mutex_lock(&g_lmu); snprintf(g_why, sizeof g_why, "%s", why); pthread_mutex_unlock(&g_lmu); g_state = s; }
static void lg(void *c, const char *l) { (void)c; pthread_mutex_lock(&g_lmu); size_t n = strlen(g_log); snprintf(g_log + n, sizeof g_log - n, "%s\n", l); pthread_mutex_unlock(&g_lmu); }
static void play(void *c, const int16_t *pcm, unsigned frames) {
    (void)c; g_play_calls++; if (frames != 480) g_play_peak = -1;
    for (unsigned i = 0; i < frames * 2; i++) if (abs(pcm[i]) > g_play_peak) g_play_peak = abs(pcm[i]);
}
static int mic(void *c, int16_t *pcm, int *rate) {     // a 300 Hz tone at 16 kHz, 20 ms a call
    (void)c; if (!g_mic_on) return 0;
    int k = g_mic_n++; for (int i = 0; i < 320; i++) pcm[i] = (int16_t)(9000 * sin(2 * M_PI * 300 * (double)(k * 320 + i) / 16000.0));
    *rate = 16000; return 1;
}
static void nap(int ms) { struct timespec t = {ms / 1000, (ms % 1000) * 1000000L}; nanosleep(&t, NULL); }
static int wait_for(atomic_int *v, int want, int ms) { for (int i = 0; i < ms / 5 && *v != want; i++) nap(5); return *v == want; }

static void connection(int xchacha_only) {
    fv_stats s; vc_stats vs; vc_join j; memset(&j, 0, sizeof j);
    int port = fv_start(xchacha_only); CHECK(port > 0);
    vc_endpoint_test(0, port);
    // Discord's voice servers sit behind a route since December 2026; the second run joins the way it gives the address now
    fv_route(xchacha_only ? "/route-0123456789abcdef" : NULL);
    snprintf(j.endpoint, sizeof j.endpoint, "%s", xchacha_only ? "127.0.0.1:443/route-0123456789abcdef" : "127.0.0.1:443"); snprintf(j.token, sizeof j.token, "voice-token-1"); snprintf(j.session, sizeof j.session, "session-abc");
    j.guild = 100; j.channel = 200; j.user = 7;
    vc_cb cb = { st, lg, play, mic };
    g_state = -1; g_play_calls = 0; g_play_peak = 0; g_mic_on = 0; g_mic_n = 0; g_log[0] = 0;
    vc *v = vc_start(&j, &cb, NULL); CHECK(v != NULL);
    CHECK(wait_for(&g_state, VC_LIVE, 5000));
    fv_get(&s);
    CHECK_STR(s.target, xchacha_only ? "/route-0123456789abcdef?v=8" : "/?v=8"); CHECK_INT(s.refused, 0);
    CHECK(strstr(s.identify, "\"server_id\":\"100\"") && strstr(s.identify, "\"user_id\":\"7\"") && strstr(s.identify, "\"session_id\":\"session-abc\""));
    CHECK(strstr(s.identify, "\"token\":\"voice-token-1\"") && strstr(s.identify, "\"max_dave_protocol_version\":1"));
    CHECK(strstr(s.select, "\"protocol\":\"udp\"") && strstr(s.select, "\"address\":\"127.0.0.1\""));
    CHECK(strstr(s.select, xchacha_only ? "aead_xchacha20_poly1305_rtpsize" : "aead_aes256_gcm_rtpsize") != NULL);   // AES-GCM when it's on offer
    CHECK_INT(s.discoveries, 1);

    // someone talks: 1.2 s of a tone, a packet every 20 ms, three of them lost on the way
    fv_speaker(500, 2222); nap(60);
    uint64_t who[4] = {0}; int talkers = 0;
    for (unsigned q = 0; q < 60; q++) { if (q != 20 && q != 21 && q != 40) fv_tone(2222, q, !xchacha_only && q % 2); nap(20); if (q == 30) talkers = vc_talking(v, who, 4); }
    CHECK_INT(talkers, 1); CHECK(who[0] == 500);                          // who is talking
    nap(150);
    vc_get_stats(v, &vs);
    CHECK_INT(vs.heard, 57); CHECK_INT(vs.lost, 3); CHECK_INT(vs.undecodable, 0); CHECK_INT(vs.others, 2); CHECK_INT(vs.dave, 0);
    CHECK(g_play_peak > 3000 && g_play_peak < 20000);                     // the tone came out of the mix, 480 frames a call
    CHECK(g_play_calls > 100);
    // how loud they are for us: half, not at all, as they come again (somebody else's setting changes nothing)
    int full = g_play_peak, half, none, other;
    vc_volume(500, 50); g_play_peak = 0; for (unsigned q = 60; q < 75; q++) { fv_tone(2222, q, 0); nap(20); } nap(150); half = g_play_peak;
    vc_volume(500, 0); g_play_peak = 0; for (unsigned q = 75; q < 90; q++) { fv_tone(2222, q, 0); nap(20); } nap(150); none = g_play_peak;
    vc_volume(500, 100); vc_volume(501, 0); g_play_peak = 0; for (unsigned q = 90; q < 105; q++) { fv_tone(2222, q, 0); nap(20); } nap(150); other = g_play_peak;
    vc_volume(501, 100);
    CHECK(other > 9000 && other < 11000 && other <= full);                // (the tone is 10000 high; the first run's peak has the lost packets' filling in it)
    CHECK(half > other * 45 / 100 && half < other * 55 / 100); CHECK_INT(none, 0);
    fv_tone(3333, 0, 0); nap(60);                                         // a sound source nobody announced: dropped quietly
    vc_get_stats(v, &vs); CHECK_INT(vs.heard, 102);
    fv_gone(500); nap(60); fv_tone(2222, 106, 0); nap(60);                // they left: their source is gone
    vc_get_stats(v, &vs); CHECK_INT(vs.heard, 102); CHECK_INT(vs.others, 1);

    // we talk: nothing before "speaking" is said, then a packet every 20 ms that decodes to the tone
    fv_get(&s); CHECK_INT(s.rx_packets, 0); CHECK_INT(s.speaking_said, 0);
    g_mic_on = 1; nap(700); g_mic_on = 0; nap(100);
    fv_get(&s); vc_get_stats(v, &vs);
    CHECK_INT(s.speaking_said, 1); CHECK_INT(s.rx_before_speaking, 0);
    CHECK(s.rx_packets >= 25 && s.rx_packets <= 36); CHECK_INT(s.rx_decoded, s.rx_packets); CHECK_INT(vs.sent, s.rx_packets);
    CHECK(s.rx_peak > 3000 && s.rx_peak < 20000);
    CHECK(s.heartbeats >= 5); CHECK_INT(s.last_seq_ack, 7);               // the heartbeat says the last numbered message it got

    // muted: at most five frames of silence, then nothing. Open again: sound. Under the gate: nothing; over it: sound
    int a, b;
    vc_mute(v, 1); g_mic_on = 1; nap(300); fv_get(&s); a = s.rx_packets; CHECK(a - vs.sent <= 5); nap(300); fv_get(&s); CHECK_INT(s.rx_packets, a);
    vc_get_stats(v, &vs); CHECK_INT(vs.talking, 0);
    vc_mute(v, 0); nap(300); fv_get(&s); b = s.rx_packets; CHECK(b >= a + 8); vc_get_stats(v, &vs); CHECK_INT(vs.talking, 1);
    vc_gate(v, 20000); nap(600); fv_get(&s); a = s.rx_packets; nap(300); fv_get(&s); CHECK_INT(s.rx_packets, a);   // the tone's peak is 9000
    vc_gate(v, 3000); nap(300); fv_get(&s); CHECK(s.rx_packets >= a + 8);
    CHECK_INT(s.rx_decoded, s.rx_packets);
    g_mic_on = 0; vc_gate(v, 0);

    // kicked out of the channel: over. The session ran out: lost (the app joins again)
    fv_close(xchacha_only ? 4006 : 4014);
    CHECK(wait_for(&g_state, xchacha_only ? VC_LOST : VC_ENDED, 3000));
    pthread_mutex_lock(&g_lmu); CHECK_STR(g_why, xchacha_only ? "the voice session ran out" : "disconnected from the channel"); CHECK(strstr(g_log, "voice: connected (") != NULL);
    CHECK(!strstr(g_log, "voice-token-1") && !strstr(g_log, "session-abc") && !strstr(g_log, "route-0123456789abcdef")); pthread_mutex_unlock(&g_lmu);
    vc_stop(v); fv_route(NULL);
}

// the address Discord gives for a voice server, in every form seen
static void endpoints(void) {
    char h[64], t[64]; int p;
    p = 0; CHECK_INT(vc_endpoint_parse("c-atl01-ab12.discord.media", h, sizeof h, &p, t, sizeof t), 0); CHECK_STR(h, "c-atl01-ab12.discord.media"); CHECK_INT(p, 443); CHECK_STR(t, "/?v=8");
    p = 0; CHECK_INT(vc_endpoint_parse("c-atl01-ab12.discord.media:2087", h, sizeof h, &p, t, sizeof t), 0); CHECK_STR(h, "c-atl01-ab12.discord.media"); CHECK_INT(p, 2087); CHECK_STR(t, "/?v=8");
    p = 0; CHECK_INT(vc_endpoint_parse("c-atl01-ab12.discord.media:443/9f3c", h, sizeof h, &p, t, sizeof t), 0); CHECK_STR(h, "c-atl01-ab12.discord.media"); CHECK_INT(p, 443); CHECK_STR(t, "/9f3c?v=8");
    p = 0; CHECK_INT(vc_endpoint_parse("c-atl01-ab12.discord.media/9f3c/x", h, sizeof h, &p, t, sizeof t), 0); CHECK_INT(p, 443); CHECK_STR(t, "/9f3c/x?v=8");
    p = 0; CHECK_INT(vc_endpoint_parse("wss://voice.example:8443/r?k=1#frag", h, sizeof h, &p, t, sizeof t), 0); CHECK_STR(h, "voice.example"); CHECK_INT(p, 8443); CHECK_STR(t, "/r?k=1&v=8");
    p = 0; CHECK_INT(vc_endpoint_parse("voice.example:443/", h, sizeof h, &p, t, sizeof t), 0); CHECK_STR(t, "/?v=8");
    CHECK_INT(vc_endpoint_parse("", h, sizeof h, &p, t, sizeof t), -1); CHECK_INT(vc_endpoint_parse(":443/abc", h, sizeof h, &p, t, sizeof t), -1);
    CHECK_INT(vc_endpoint_parse("voice.example:0", h, sizeof h, &p, t, sizeof t), -1); CHECK_INT(vc_endpoint_parse("voice.example:99999", h, sizeof h, &p, t, sizeof t), -1);
    CHECK_INT(vc_endpoint_parse("voice.example:443/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", h, sizeof h, &p, t, sizeof t), -1);   // too long for t: refused, not cut
    char big[80]; memset(big, 'a', 79); big[79] = 0; CHECK_INT(vc_endpoint_parse(big, h, sizeof h, &p, t, sizeof t), -1);
}

int main(void) {
    endpoints();
    // HChaCha20, the test vector of draft-irtf-cfrg-xchacha section 2.2.1
    uint8_t key[32], nonce[16] = {0, 0, 0, 9, 0, 0, 0, 0x4a, 0, 0, 0, 0, 0x31, 0x41, 0x59, 0x27}, sub[32];
    static const uint8_t want[32] = {0x82, 0x41, 0x3b, 0x42, 0x27, 0xb2, 0x7b, 0xfe, 0xd3, 0x0e, 0x42, 0x50, 0x8a, 0x87, 0x7d, 0x73,
                                     0xa0, 0xf9, 0xe4, 0xd5, 0x8a, 0x74, 0xa8, 0x53, 0xc1, 0x2e, 0xc4, 0x13, 0x26, 0xd3, 0xec, 0xdc};
    for (int i = 0; i < 32; i++) key[i] = (uint8_t)i;
    vc_hchacha20(key, nonce, sub); CHECK(!memcmp(sub, want, 32));

    // a packet: header in the clear, payload sealed, the counter at the end; anything changed is refused
    uint8_t pay[50], pkt[120], out[120]; uint16_t seq; uint32_t ts, ssrc;
    for (int i = 0; i < 50; i++) pay[i] = (uint8_t)(i * 3);
    for (int mode = VC_MODE_GCM; mode <= VC_MODE_XCHACHA; mode++) {
        int n = vc_seal(mode, key, 0xabcd, 0x01020304, 0x0a0b0c0d, 0x11223344, pay, 50, pkt, sizeof pkt);
        CHECK_INT(n, 82); CHECK(pkt[0] == 0x80 && pkt[1] == 0x78 && pkt[2] == 0xab && pkt[3] == 0xcd && pkt[8] == 0x0a && pkt[11] == 0x0d);
        CHECK(pkt[78] == 0x11 && pkt[81] == 0x44 && memcmp(pkt + 12, pay, 50));
        CHECK_INT(vc_open(mode, key, pkt, 82, out, sizeof out, &seq, &ts, &ssrc), 50);
        CHECK(!memcmp(out, pay, 50) && seq == 0xabcd && ts == 0x01020304 && ssrc == 0x0a0b0c0d);
        for (int at = 0; at < 82; at += 9) { pkt[at] ^= 0x40; CHECK(vc_open(mode, key, pkt, 82, out, sizeof out, &seq, &ts, &ssrc) < 0); pkt[at] ^= 0x40; }
        CHECK(vc_open(mode, key, pkt, 31, out, sizeof out, &seq, &ts, &ssrc) < 0);
        CHECK(vc_open(mode == VC_MODE_GCM ? VC_MODE_XCHACHA : VC_MODE_GCM, key, pkt, 82, out, sizeof out, &seq, &ts, &ssrc) < 0);
        CHECK(vc_seal(mode, key, 1, 2, 3, 4, pay, 50, pkt, 81) < 0);
    }
    CHECK_STR(vc_selftest(), "");       // libcrypto, libdave (an MLS key package; nonsense refused), libopus

    connection(0);
    connection(1);
    T_END();
}
