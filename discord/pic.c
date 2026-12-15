// pic.c - a message's picture for the phone: fetched from Discord's media servers (no token goes there), decoded
// (JPEG, PNG, GIF's first frame: vendor/stb), fitted whole into 256 x 256 and packed as the phone's texture wants it:
// BC7 mode 6 blocks in the texture's tiled order, the same method as sdk/layout/phonekit/picture.py.
#include "dc.h"
#include "net.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_GIF
#define STBI_NO_THREAD_LOCALS
#define STBI_ASSERT(x) ((void)0)
#define STBI_MAX_DIMENSIONS 8192
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#endif
#include "../vendor/stb/stb_image.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#define PIC_MAX_FILE (8u << 20)          // the largest answer taken
#define PIC_MAX_PIXELS (12u << 20)       // the largest picture decoded (36 MB as RGB)
#define SIDE DC_PIC_SIDE

static char g_host[64]; static int g_port, g_tls;   // tests: every picture comes from here instead
void dc_pic_endpoint(const char *host, int port, int tls) { snprintf(g_host, sizeof g_host, "%s", host ? host : ""); g_port = port; g_tls = tls; }

// ---- BC7 mode 6: one subset, 7-bit RGBA endpoints with a p-bit each, 16 4-bit indices (the first one 3 bits)
static const int W4[16] = {0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64};
static void quant(const double v[4], int c[4], int *p, int e[4]) {   // the p-bit that gives the smaller error
    double best = 0;
    for (int pb = 0; pb < 2; pb++) {
        int cc[4], ee[4]; double err = 0;
        for (int a = 0; a < 4; a++) {
            double q = floor((v[a] - pb) / 2 + 0.5); cc[a] = q < 0 ? 0 : q > 127 ? 127 : (int)q; ee[a] = cc[a] << 1 | pb;
            double d = ee[a] - floor(v[a] + 0.5); err += d * d;
        }
        if (!pb || err < best) { best = err; *p = pb; memcpy(c, cc, sizeof cc); memcpy(e, ee, sizeof ee); }
    }
}
static void put(uint8_t out[16], int *bit, unsigned v, int n) { for (int i = 0; i < n; i++, (*bit)++) if (v >> i & 1) out[*bit >> 3] |= (uint8_t)(1 << (*bit & 7)); }
static void block(const uint8_t px[16][4], uint8_t out[16]) {
    double mean[4] = {0}, cov[4][4] = {{0}}, ax[4] = {1, 1, 1, .25}, d[16][4];
    for (int i = 0; i < 16; i++) for (int a = 0; a < 4; a++) mean[a] += px[i][a] / 16.0;
    for (int i = 0; i < 16; i++) for (int a = 0; a < 4; a++) d[i][a] = px[i][a] - mean[a];
    for (int i = 0; i < 16; i++) for (int a = 0; a < 4; a++) for (int b = 0; b < 4; b++) cov[a][b] += d[i][a] * d[i][b];
    for (int it = 0; it < 8; it++) {   // the block's main axis of color (power iteration)
        double nx[4], m = 0;
        for (int a = 0; a < 4; a++) { nx[a] = 0; for (int b = 0; b < 4; b++) nx[a] += cov[a][b] * ax[b]; if (nx[a] * nx[a] > m) m = nx[a] * nx[a]; }
        if (m >= 1e-6) { double s = sqrt(m); for (int a = 0; a < 4; a++) ax[a] = nx[a] / s; }
    }
    double l2 = 0, tmin = 0, tmax = 0, v0[4], v1[4];
    for (int a = 0; a < 4; a++) l2 += ax[a] * ax[a];
    if (l2 > 1e-6) for (int i = 0; i < 16; i++) {
        double t = 0; for (int a = 0; a < 4; a++) t += d[i][a] * ax[a];
        t /= l2; if (!i || t < tmin) tmin = t; if (!i || t > tmax) tmax = t;
    }
    for (int a = 0; a < 4; a++) {
        v0[a] = mean[a] + tmin * ax[a]; v0[a] = v0[a] < 0 ? 0 : v0[a] > 255 ? 255 : v0[a];
        v1[a] = mean[a] + tmax * ax[a]; v1[a] = v1[a] < 0 ? 0 : v1[a] > 255 ? 255 : v1[a];
    }
    int c0[4], c1[4], e0[4], e1[4], p0, p1, idx[16];
    quant(v0, c0, &p0, e0); quant(v1, c1, &p1, e1);
    for (int i = 0; i < 16; i++) {
        long best = -1;
        for (int k = 0; k < 16; k++) {
            long err = 0;
            for (int a = 0; a < 4; a++) { long q = px[i][a] - (((64 - W4[k]) * e0[a] + W4[k] * e1[a] + 32) >> 6); err += q * q; }
            if (best < 0 || err < best) { best = err; idx[i] = k; }
        }
    }
    if (idx[0] & 8) {   // the first index has 3 bits: its top bit must be 0, so the endpoints trade places
        for (int a = 0; a < 4; a++) { int t = c0[a]; c0[a] = c1[a]; c1[a] = t; }
        int t = p0; p0 = p1; p1 = t;
        for (int i = 0; i < 16; i++) idx[i] = 15 - idx[i];
    }
    int bit = 0; memset(out, 0, 16);
    put(out, &bit, 1 << 6, 7);
    for (int a = 0; a < 4; a++) { put(out, &bit, (unsigned)c0[a], 7); put(out, &bit, (unsigned)c1[a], 7); }
    put(out, &bit, (unsigned)p0, 1); put(out, &bit, (unsigned)p1, 1);
    put(out, &bit, (unsigned)idx[0], 3);
    for (int i = 1; i < 16; i++) put(out, &bit, (unsigned)idx[i], 4);
}
// Block (x, y) -> where it lies in the texture's memory: 16 x 16-block tiles, row-major, each addressed by the bits
// y0 y1 x0 x1 y2 x2 y3 x3 (bit 0 first)
static unsigned tile(unsigned x, unsigned y, unsigned bw) {
    unsigned m = (y & 1) | (y >> 1 & 1) << 1 | (x & 1) << 2 | (x >> 1 & 1) << 3 | (y >> 2 & 1) << 4 | (x >> 2 & 1) << 5 | (y >> 3 & 1) << 6 | (x >> 3 & 1) << 7;
    return ((y >> 4) * (bw >> 4) + (x >> 4)) << 8 | m;
}

// rgb (w x h, 3 bytes a pixel, any size) -> out (DC_PIC_BYTES): the picture whole, centered, the rest dark
int dc_pic_pack(const uint8_t *rgb, int w, int h, uint8_t *out) {
    static const uint8_t BACK[3] = {24, 26, 32};
    if (!rgb || w < 1 || h < 1) return DC_EPARSE;
    uint8_t *fit = malloc(SIDE * SIDE * 3); if (!fit) return DC_ENOMEM;
    int dw = w >= h ? SIDE : (int)((long long)w * SIDE / h), dh = h >= w ? SIDE : (int)((long long)h * SIDE / w);
    if (dw < 1) dw = 1;
    if (dh < 1) dh = 1;
    int ox = (SIDE - dw) / 2, oy = (SIDE - dh) / 2;
    for (int y = 0; y < SIDE; y++) for (int x = 0; x < SIDE; x++) {
        uint8_t *o = fit + (y * SIDE + x) * 3;
        if (x < ox || x >= ox + dw || y < oy || y >= oy + dh) { memcpy(o, BACK, 3); continue; }
        // the source pixels this one covers, averaged (at least one)
        int x0 = (int)((long long)(x - ox) * w / dw), x1 = (int)((long long)(x - ox + 1) * w / dw), y0 = (int)((long long)(y - oy) * h / dh), y1 = (int)((long long)(y - oy + 1) * h / dh);
        if (x1 <= x0) x1 = x0 + 1;
        if (y1 <= y0) y1 = y0 + 1;
        if (x1 > w) x1 = w;
        if (y1 > h) y1 = h;
        unsigned long s[3] = {0, 0, 0}, cnt = 0;
        for (int sy = y0; sy < y1; sy++) { const uint8_t *q = rgb + ((size_t)sy * (size_t)w + (size_t)x0) * 3; for (int sx = x0; sx < x1; sx++, q += 3) { s[0] += q[0]; s[1] += q[1]; s[2] += q[2]; cnt++; } }
        if (!cnt) { memcpy(o, BACK, 3); continue; }
        o[0] = (uint8_t)((s[0] + cnt / 2) / cnt); o[1] = (uint8_t)((s[1] + cnt / 2) / cnt); o[2] = (uint8_t)((s[2] + cnt / 2) / cnt);
    }
    unsigned bw = SIDE / 4;
    for (unsigned by = 0; by < bw; by++) for (unsigned bx = 0; bx < bw; bx++) {
        uint8_t px[16][4];
        for (int i = 0; i < 16; i++) { const uint8_t *q = fit + ((by * 4 + (unsigned)i / 4) * SIDE + bx * 4 + (unsigned)i % 4) * 3; px[i][0] = q[0]; px[i][1] = q[1]; px[i][2] = q[2]; px[i][3] = 255; }
        block(px, out + (size_t)tile(bx, by, bw) * 16);
    }
    free(fit);
    return DC_OK;
}
// One block back to its 16 RGBA pixels (the tests; what the game's decoder does with it)
void dc_pic_unpack_block(const uint8_t in[16], uint8_t px[16][4]) {
    int bit = 7, c[2][4], p[2], e[2][4];
#define GET(n) ({ unsigned v_ = 0; for (int i_ = 0; i_ < (n); i_++, bit++) v_ |= (unsigned)(in[bit >> 3] >> (bit & 7) & 1) << i_; (int)v_; })
    for (int a = 0; a < 4; a++) { c[0][a] = GET(7); c[1][a] = GET(7); }
    p[0] = GET(1); p[1] = GET(1);
    for (int a = 0; a < 4; a++) { e[0][a] = c[0][a] << 1 | p[0]; e[1][a] = c[1][a] << 1 | p[1]; }
    for (int i = 0; i < 16; i++) { int k = GET(i ? 4 : 3); for (int a = 0; a < 4; a++) px[i][a] = (uint8_t)(((64 - W4[k]) * e[0][a] + W4[k] * e[1][a] + 32) >> 6); }
#undef GET
}
int dc_pic_block_at(int bx, int by) { return (int)tile((unsigned)bx, (unsigned)by, SIDE / 4); }

int dc_pic_decode(const void *file, size_t n, uint8_t *out) {
    int w = 0, h = 0, comp = 0;
    if (n > PIC_MAX_FILE || !stbi_info_from_memory(file, (int)n, &w, &h, &comp)) return DC_EPARSE;
    if (w < 1 || h < 1 || (unsigned long long)w * (unsigned long long)h > PIC_MAX_PIXELS) return DC_ETOOBIG;
    uint8_t *rgb = stbi_load_from_memory(file, (int)n, &w, &h, &comp, 3);
    if (!rgb) return DC_EPARSE;
    int e = dc_pic_pack(rgb, w, h, out);
    stbi_image_free(rgb);
    return e;
}

static int get(const char *host, const char *path, uint8_t *out, char *why, size_t wn) {
    http_client *h = g_host[0] ? http_new(g_host, g_port, g_tls) : http_new(host, 443, 1);
    if (!h) return DC_ENOMEM;
    http_resp resp; int e = http_request(h, "GET", path, "User-Agent: " DC_AGENT "\r\nAccept: image/jpeg, image/png\r\n", NULL, 0, &resp, PIC_MAX_FILE);
    if (e) { snprintf(why, wn, "%s", http_why(h)); http_free(h); return e == NET_ETOOBIG ? DC_ETOOBIG : DC_ENET; }
    if (resp.status != 200) { snprintf(why, wn, "HTTP %d", resp.status); e = DC_EHTTP; }
    else { e = dc_pic_decode(resp.body, resp.len, out); if (e) snprintf(why, wn, "%zu bytes that are no picture the app can read", resp.len); }
    http_resp_free(&resp); http_free(h);
    return e;
}
// url: an attachment's proxy_url (https, on Discord's media or CDN host); w, h: the picture's size as Discord gave it.
// The media server is asked for a JPEG no larger than 512 across; when that doesn't work, for the file as it is.
int dc_pic_load(const char *url, int w, int h, uint8_t *out, char *why, size_t wn) {
    static const char *HOSTS[] = {"media.discordapp.net", "cdn.discordapp.com"};
    const char *host = NULL, *path = NULL; char small[640];
    if (wn) why[0] = 0;
    for (size_t i = 0; url && i < 2; i++) {
        size_t hl = strlen(HOSTS[i]);
        if (!strncmp(url, "https://", 8) && !strncmp(url + 8, HOSTS[i], hl) && url[8 + hl] == '/') { host = HOSTS[i]; path = url + 8 + hl; }
    }
    if (!host || strlen(path) > 500) { snprintf(why, wn, "not one of Discord's picture addresses"); return DC_EPARSE; }
    for (const char *c = path; *c; c++) if ((unsigned char)*c <= ' ' || *c == 0x7f) { snprintf(why, wn, "not one of Discord's picture addresses"); return DC_EPARSE; }
    int big = w > h ? w : h, tw = w, th = h;
    if (big > 512) { tw = (int)((long long)w * 512 / big); th = (int)((long long)h * 512 / big); }
    if (tw < 1) tw = 1;
    if (th < 1) th = 1;
    size_t pl = strlen(path); const char *join = !strchr(path, '?') ? "?" : (path[pl - 1] == '&' || path[pl - 1] == '?') ? "" : "&";
    snprintf(small, sizeof small, "%s%sformat=jpeg&width=%d&height=%d", path, join, tw, th);
    int e = get(host, small, out, why, wn);
    if (e == DC_EHTTP || e == DC_EPARSE) e = get(host, path, out, why, wn);
    return e;
}
