// fake_voice.c - see fake_voice.h
#include <arpa/inet.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <openssl/evp.h>
#include <opus/opus.h>
#include "fake_voice.h"
#include "voice.h"
#include "net.h"

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;   // everything below, and writes to g_fd
static int g_listen = -1, g_fd = -1, g_udp = -1, g_udp_port, g_xonly, g_mode, g_have_peer;
static struct sockaddr_in g_peer;
static uint8_t g_key[32];
static fv_stats g_st;
static char g_route[200];
static OpusDecoder *g_dec; static OpusEncoder *g_enc;
static uint32_t g_ctr;

static int send_all(int fd, const void *b, size_t n) { const char *p = b; while (n) { ssize_t k = send(fd, p, n, MSG_NOSIGNAL); if (k <= 0) return -1; p += k; n -= (size_t)k; } return 0; }
static int recv_all(int fd, void *b, size_t n) { char *p = b; while (n) { ssize_t k = recv(fd, p, n, 0); if (k <= 0) return -1; p += k; n -= (size_t)k; } return 0; }
static void frame(int fd, int op, const void *data, size_t n) {   // (g_mu held) unmasked, as a server's are
    uint8_t h[4] = {(uint8_t)(0x80 | op)}; size_t hn = 2;
    if (fd < 0) return;
    if (n < 126) h[1] = (uint8_t)n; else { h[1] = 126; h[2] = (uint8_t)(n >> 8); h[3] = (uint8_t)n; hn = 4; }
    send_all(fd, h, hn); send_all(fd, data, n);
}
static void text(const char *s) { frame(g_fd, 1, s, strlen(s)); }
static long long num_after(const char *m, const char *key) { const char *p = strstr(m, key); return p ? atoll(p + strlen(key)) : -1; }

static void *udp_side(void *arg) {
    (void)arg; uint8_t p[2048], pay[2048]; int16_t pcm[5760];
    for (;;) {
        struct sockaddr_in from; socklen_t fl = sizeof from;
        ssize_t n = recvfrom(g_udp, p, sizeof p, 0, (struct sockaddr *)&from, &fl);
        if (n <= 0) return NULL;
        pthread_mutex_lock(&g_mu);
        if (n == 74 && p[1] == 1) {                    // IP discovery: say where the question came from
            uint8_t a[74] = {0, 2, 0, 70}; memcpy(a + 4, p + 4, 4);
            inet_ntop(AF_INET, &from.sin_addr, (char *)a + 8, 60); a[72] = (uint8_t)(ntohs(from.sin_port) >> 8); a[73] = (uint8_t)ntohs(from.sin_port);
            sendto(g_udp, a, sizeof a, 0, (struct sockaddr *)&from, fl);
            g_peer = from; g_have_peer = 1; g_st.discoveries++;
        } else if (n >= 32 && (p[1] & 0x7f) == 0x78 && g_mode) {
            uint16_t seq; uint32_t ts, ssrc;
            int pn = vc_open(g_mode, g_key, p, (size_t)n, pay, sizeof pay, &seq, &ts, &ssrc);
            g_st.rx_packets++; if (!g_st.speaking_said) g_st.rx_before_speaking++;
            int f = pn > 0 ? opus_decode(g_dec, pay, pn, pcm, 5760, 0) : -1;
            if (f > 0) { g_st.rx_decoded++; for (int i = 0; i < f; i++) if (abs(pcm[i]) > g_st.rx_peak) g_st.rx_peak = abs(pcm[i]); }
        }
        pthread_mutex_unlock(&g_mu);
    }
}
static void *serve(void *arg) {
    (void)arg;
    for (;;) {
        int fd = accept(g_listen, NULL, NULL); if (fd < 0) return NULL;
        char req[2048]; size_t rn = 0;                 // the WebSocket handshake
        while (rn < sizeof req - 1 && !(rn >= 4 && !memcmp(req + rn - 4, "\r\n\r\n", 4))) { if (recv(fd, req + rn, 1, 0) != 1) break; rn++; }
        req[rn] = 0;
        char *k = strstr(req, "Sec-WebSocket-Key: "), cat[128], acc[64], out[256]; unsigned char sha[20]; unsigned sl = 0;
        if (!k) { close(fd); continue; }
        char tg[300] = ""; sscanf(req, "GET %299s", tg); size_t rl = strlen(g_route);
        pthread_mutex_lock(&g_mu); snprintf(g_st.target, sizeof g_st.target, "%s", tg);
        int no = rl && (strncmp(tg, g_route, rl) || tg[rl] != '?'); if (no) g_st.refused++;
        pthread_mutex_unlock(&g_mu);
        if (no) { const char *nf = "HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n"; send_all(fd, nf, strlen(nf)); close(fd); continue; }
        k += 19; *strchr(k, '\r') = 0; snprintf(cat, sizeof cat, "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", k);
        EVP_Digest(cat, strlen(cat), sha, &sl, EVP_sha1(), NULL); net_base64(sha, 20, acc);
        snprintf(out, sizeof out, "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: %s\r\n\r\n", acc);
        send_all(fd, out, strlen(out));
        pthread_mutex_lock(&g_mu);
        g_fd = fd; g_st.connects++; g_mode = 0; g_ctr = 0; text("{\"op\":8,\"d\":{\"v\":8,\"heartbeat_interval\":150}}");
        pthread_mutex_unlock(&g_mu);
        for (;;) {
            uint8_t h[2], mask[4]; static char m[70000]; size_t n;
            if (recv_all(fd, h, 2)) break;
            n = h[1] & 127; if (n == 126) { uint8_t e[2]; if (recv_all(fd, e, 2)) break; n = (size_t)(e[0] << 8 | e[1]); }
            if (n >= sizeof m || recv_all(fd, mask, 4) || recv_all(fd, m, n)) break;
            for (size_t i = 0; i < n; i++) m[i] ^= (char)mask[i & 3];
            m[n] = 0;
            if ((h[0] & 15) == 8) break;
            if ((h[0] & 15) != 1) continue;
            long long op = num_after(m, "\"op\":");
            pthread_mutex_lock(&g_mu);
            if (op == 0) {
                snprintf(g_st.identify, sizeof g_st.identify, "%s", m);
                snprintf(out, sizeof out, "{\"op\":2,\"d\":{\"ssrc\":1111,\"ip\":\"127.0.0.1\",\"port\":%d,\"modes\":[%s\"aead_xchacha20_poly1305_rtpsize\",\"xsalsa20_poly1305\"]}}",
                         g_udp_port, g_xonly ? "" : "\"aead_aes256_gcm_rtpsize\",");
                text(out);
            } else if (op == 1) {
                snprintf(g_st.select, sizeof g_st.select, "%s", m);
                int gcm = strstr(m, "aead_aes256_gcm_rtpsize") != NULL; char ks[200] = ""; size_t kl = 0;
                for (int i = 0; i < 32; i++) { g_key[i] = (uint8_t)(i * 7 + 3); kl += (size_t)snprintf(ks + kl, sizeof ks - kl, "%s%d", i ? "," : "", g_key[i]); }
                char sd[400]; snprintf(sd, sizeof sd, "{\"op\":4,\"d\":{\"mode\":\"%s\",\"secret_key\":[%s],\"dave_protocol_version\":0}}", gcm ? "aead_aes256_gcm_rtpsize" : "aead_xchacha20_poly1305_rtpsize", ks);
                g_mode = gcm ? VC_MODE_GCM : VC_MODE_XCHACHA; text(sd);
                text("{\"op\":11,\"seq\":7,\"d\":{\"user_ids\":[\"500\",\"501\"]}}");
            } else if (op == 3) {
                g_st.heartbeats++; g_st.last_seq_ack = num_after(m, "\"seq_ack\":");
                snprintf(out, sizeof out, "{\"op\":6,\"d\":{\"t\":%lld}}", num_after(m, "\"t\":")); text(out);
            } else if (op == 5) g_st.speaking_said = 1;
            pthread_mutex_unlock(&g_mu);
        }
        pthread_mutex_lock(&g_mu); g_fd = -1; pthread_mutex_unlock(&g_mu);
        close(fd);
    }
}
int fv_start(int xchacha_only) {
    pthread_mutex_lock(&g_mu);
    g_xonly = xchacha_only; memset(&g_st, 0, sizeof g_st); g_st.last_seq_ack = -1; g_have_peer = 0;
    if (g_enc) opus_encoder_ctl(g_enc, OPUS_RESET_STATE);     // (a new client's decoder starts from nothing too)
    if (g_listen >= 0) { int p = 0; struct sockaddr_in a; socklen_t al = sizeof a; if (!getsockname(g_listen, (struct sockaddr *)&a, &al)) p = ntohs(a.sin_port); pthread_mutex_unlock(&g_mu); return p; }
    struct sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); socklen_t al = sizeof a; int err = 0;
    g_listen = socket(AF_INET, SOCK_STREAM, 0); g_udp = socket(AF_INET, SOCK_DGRAM, 0);
    int ok = g_listen >= 0 && g_udp >= 0 && !bind(g_listen, (struct sockaddr *)&a, sizeof a) && !listen(g_listen, 4) && !bind(g_udp, (struct sockaddr *)&a, sizeof a);
    if (ok && !getsockname(g_udp, (struct sockaddr *)&a, &al)) g_udp_port = ntohs(a.sin_port);
    int port = ok && !getsockname(g_listen, (struct sockaddr *)&a, &al) ? ntohs(a.sin_port) : 0;
    g_dec = opus_decoder_create(48000, 1, &err); g_enc = opus_encoder_create(48000, 2, OPUS_APPLICATION_AUDIO, &err);
    pthread_t t; if (port) { pthread_create(&t, NULL, serve, NULL); pthread_detach(t); pthread_create(&t, NULL, udp_side, NULL); pthread_detach(t); }
    pthread_mutex_unlock(&g_mu);
    return port;
}
void fv_speaker(unsigned long long user, unsigned ssrc) {
    char m[160]; snprintf(m, sizeof m, "{\"op\":5,\"d\":{\"user_id\":\"%llu\",\"ssrc\":%u,\"speaking\":1}}", user, ssrc);
    pthread_mutex_lock(&g_mu); text(m); pthread_mutex_unlock(&g_mu);
}
void fv_gone(unsigned long long user) {
    char m[120]; snprintf(m, sizeof m, "{\"op\":13,\"d\":{\"user_id\":\"%llu\"}}", user);
    pthread_mutex_lock(&g_mu); text(m); pthread_mutex_unlock(&g_mu);
}
void fv_tone(unsigned ssrc, unsigned seq, int ext) {
    int16_t pcm[960 * 2]; uint8_t op[600], pkt[900]; int n, pn = -1;
    for (int i = 0; i < 960; i++) pcm[2 * i] = pcm[2 * i + 1] = (int16_t)(10000 * sin(2 * M_PI * 440 * (double)(seq * 960 + (unsigned)i) / 48000.0));
    pthread_mutex_lock(&g_mu);
    n = opus_encode(g_enc, pcm, 960, op, sizeof op);
    if (n > 0 && !ext) pn = vc_seal(g_mode, g_key, (uint16_t)seq, seq * 960, ssrc, g_ctr++, op, (size_t)n, pkt, sizeof pkt);
    else if (n > 0 && g_mode == VC_MODE_GCM) {         // as a Discord client sends: a one-word header extension, its body encrypted with the sound
        uint8_t h[16] = {0x90, 0x78, (uint8_t)(seq >> 8), (uint8_t)seq, 0, 0, 0, 0, (uint8_t)(ssrc >> 24), (uint8_t)(ssrc >> 16), (uint8_t)(ssrc >> 8), (uint8_t)ssrc, 0xbe, 0xde, 0, 1};
        uint8_t plain[700] = {0x51, 0x02, 0x00, 0x00}, iv[12] = {0}; int a = 0, b = 0; uint32_t c = g_ctr++;
        iv[0] = (uint8_t)(c >> 24); iv[1] = (uint8_t)(c >> 16); iv[2] = (uint8_t)(c >> 8); iv[3] = (uint8_t)c;
        memcpy(plain + 4, op, (size_t)n); memcpy(pkt, h, 16);
        EVP_CIPHER_CTX *x = EVP_CIPHER_CTX_new();
        EVP_EncryptInit_ex(x, EVP_aes_256_gcm(), NULL, g_key, iv); EVP_EncryptUpdate(x, NULL, &a, h, 16);
        EVP_EncryptUpdate(x, pkt + 16, &a, plain, n + 4); EVP_EncryptFinal_ex(x, pkt + 16 + a, &b);
        EVP_CIPHER_CTX_ctrl(x, EVP_CTRL_AEAD_GET_TAG, 16, pkt + 16 + n + 4); EVP_CIPHER_CTX_free(x);
        memcpy(pkt + 16 + n + 4 + 16, iv, 4); pn = 16 + n + 4 + 16 + 4;
    }
    if (pn > 0 && g_have_peer) sendto(g_udp, pkt, (size_t)pn, 0, (struct sockaddr *)&g_peer, sizeof g_peer);
    pthread_mutex_unlock(&g_mu);
}
void fv_route(const char *route) { pthread_mutex_lock(&g_mu); snprintf(g_route, sizeof g_route, "%s", route ? route : ""); pthread_mutex_unlock(&g_mu); }
void fv_close(int code) {
    uint8_t b[2] = {(uint8_t)(code >> 8), (uint8_t)code};
    pthread_mutex_lock(&g_mu); frame(g_fd, 8, b, 2); if (g_fd >= 0) shutdown(g_fd, SHUT_RDWR); pthread_mutex_unlock(&g_mu);
}
void fv_get(fv_stats *out) { pthread_mutex_lock(&g_mu); *out = g_st; pthread_mutex_unlock(&g_mu); }
