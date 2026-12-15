// test_pic.c - discord/pic.c: a picture of any size ends up whole in the phone's 256 x 256 texture (BC7 mode 6, tiled
// order), files are decoded, and a message's picture is fetched from the media server without the bot's token.
#include <math.h>
#include <stdlib.h>
#include "dc.h"
#include "fake_discord.h"
#include "pic_fixture.h"
#include "t.h"

static uint8_t out[DC_PIC_BYTES];
static void pixel(int x, int y, uint8_t rgba[4]) {   // out's pixel (x, y), through the block it is in
    uint8_t px[16][4]; dc_pic_unpack_block(out + (size_t)dc_pic_block_at(x / 4, y / 4) * 16, px);
    memcpy(rgba, px[(y & 3) * 4 + (x & 3)], 4);
}
static int near(int x, int y, int r, int g, int b, int tol) {
    uint8_t p[4]; pixel(x, y, p);
    return abs(p[0] - r) <= tol && abs(p[1] - g) <= tol && abs(p[2] - b) <= tol && p[3] >= 254;
}

static int g_mode, g_hits; static char g_paths[4][300], g_auth[4][64];
enum { M_SMALL, M_ONLY_WHOLE, M_GONE, M_JUNK };
static void handler(const fd_req *q, fd_reply *r) {
    if (g_hits < 4) { snprintf(g_paths[g_hits], 300, "%s", q->path); snprintf(g_auth[g_hits], 64, "%s", q->auth); }
    g_hits++;
    int small = strstr(q->path, "format=jpeg") != NULL;
    if (g_mode == M_GONE) { r->status = 404; r->body = "gone"; }
    else if (g_mode == M_JUNK) r->body = "RIFF....WEBPVP8 not something the app reads";
    else if (g_mode == M_ONLY_WHOLE && small) { r->status = 415; r->body = "no"; }
    else if (small) { r->body = (const char *)PIC_JPG; r->body_len = sizeof PIC_JPG; }
    else { r->body = (const char *)PIC_PNG; r->body_len = sizeof PIC_PNG; }
}

int main(void) {
    // ---- the tiled order: every block has its own place; the first tile's first blocks go y0 y1 x0 x1 ...
    { static uint8_t seen[4096]; int twice = 0;
      for (int y = 0; y < 64; y++) for (int x = 0; x < 64; x++) { int o = dc_pic_block_at(x, y); if (o < 0 || o >= 4096 || seen[o]++) twice++; }
      CHECK_INT(twice, 0);
      CHECK_INT(dc_pic_block_at(0, 0), 0); CHECK_INT(dc_pic_block_at(0, 1), 1); CHECK_INT(dc_pic_block_at(0, 2), 2); CHECK_INT(dc_pic_block_at(1, 0), 4);
      CHECK_INT(dc_pic_block_at(2, 0), 8); CHECK_INT(dc_pic_block_at(0, 4), 16); CHECK_INT(dc_pic_block_at(4, 0), 32); CHECK_INT(dc_pic_block_at(16, 0), 256); CHECK_INT(dc_pic_block_at(0, 16), 1024); }

    // ---- a wide picture (512 x 256, smooth colors): whole and centered, dark above and below; close to the original
    { int w = 512, h = 256; uint8_t *rgb = malloc((size_t)w * h * 3);
      for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { uint8_t *p = rgb + (y * w + x) * 3; p[0] = (uint8_t)(x / 2); p[1] = (uint8_t)y; p[2] = (uint8_t)(255 - x / 2); }
      CHECK_INT(dc_pic_pack(rgb, w, h, out), DC_OK);
      CHECK(near(10, 10, 24, 26, 32, 2)); CHECK(near(250, 60, 24, 26, 32, 2)); CHECK(near(128, 200, 24, 26, 32, 2));
      double se = 0; int worst = 0;
      for (int y = 64; y < 192; y++) for (int x = 0; x < 256; x++) {
          uint8_t p[4]; pixel(x, y, p); int want[3] = {x, (y - 64) * 2, 255 - x};   // (each pixel: the mean of the 2 x 2 it covers, within 1)
          for (int a = 0; a < 3; a++) { int d = abs(p[a] - want[a]); se += d * d; if (d > worst) worst = d; }
      }
      double psnr = 10 * log10(255.0 * 255.0 / (se / (128 * 256 * 3)));
      CHECK(psnr > 40); CHECK(worst <= 12);
      if (psnr <= 40 || worst > 12) printf("       psnr %.1f dB, worst %d\n", psnr, worst);
      // a tall one: dark left and right
      CHECK_INT(dc_pic_pack(rgb, 64, 256, out), DC_OK); CHECK(near(10, 128, 24, 26, 32, 2)); CHECK(near(245, 128, 24, 26, 32, 2)); CHECK(!near(128, 128, 24, 26, 32, 8));
      // a tiny one is made larger; nothing to pack is said so
      { uint8_t one[3] = {200, 100, 50}; CHECK_INT(dc_pic_pack(one, 1, 1, out), DC_OK); CHECK(near(0, 0, 200, 100, 50, 2)); CHECK(near(255, 255, 200, 100, 50, 2)); }
      CHECK_INT(dc_pic_pack(NULL, 4, 4, out), DC_EPARSE); CHECK_INT(dc_pic_pack(rgb, 0, 4, out), DC_EPARSE);
      free(rgb); }

    // ---- files: a PNG and a JPEG (left red, right blue, twice as wide as high); what isn't a picture
    CHECK_INT(dc_pic_decode(PIC_PNG, sizeof PIC_PNG, out), DC_OK);
    CHECK(near(40, 128, 230, 20, 20, 3)); CHECK(near(215, 128, 20, 20, 230, 3)); CHECK(near(128, 30, 24, 26, 32, 2)); CHECK(near(128, 225, 24, 26, 32, 2));
    CHECK_INT(dc_pic_decode(PIC_JPG, sizeof PIC_JPG, out), DC_OK);
    CHECK(near(40, 128, 230, 20, 20, 12)); CHECK(near(215, 128, 20, 20, 230, 12)); CHECK(near(128, 30, 24, 26, 32, 2));
    CHECK_INT(dc_pic_decode("GIF89a but not really", 21, out), DC_EPARSE); CHECK_INT(dc_pic_decode("", 0, out), DC_EPARSE);
    CHECK_INT(dc_pic_decode(PIC_PNG, sizeof PIC_PNG - 20, out), DC_EPARSE);

    // ---- a message's picture: asked for small and as a JPEG; no token goes along
    int port = fd_start(handler); CHECK(port > 0);
    dc_pic_endpoint("127.0.0.1", port, 0);
    char why[120];
    g_mode = M_SMALL; memset(out, 0, sizeof out);
    CHECK_INT(dc_pic_load("https://media.discordapp.net/attachments/1/2/photo.png?ex=1&is=2&hm=3&", 2000, 1000, out, why, sizeof why), DC_OK);
    CHECK_INT(g_hits, 1); CHECK_STR(g_paths[0], "/attachments/1/2/photo.png?ex=1&is=2&hm=3&format=jpeg&width=512&height=256"); CHECK_STR(g_auth[0], "");
    CHECK(near(40, 128, 230, 20, 20, 12)); CHECK(near(215, 128, 20, 20, 230, 12));
    g_hits = 0; CHECK_INT(dc_pic_load("https://cdn.discordapp.com/attachments/1/2/p.jpg", 300, 200, out, why, sizeof why), DC_OK);
    CHECK_STR(g_paths[0], "/attachments/1/2/p.jpg?format=jpeg&width=300&height=200");
    g_hits = 0; CHECK_INT(dc_pic_load("https://cdn.discordapp.com/attachments/1/2/p.jpg?a=1", 300, 200, out, why, sizeof why), DC_OK);
    CHECK_STR(g_paths[0], "/attachments/1/2/p.jpg?a=1&format=jpeg&width=300&height=200");
    // the media server won't resize it: the file as it is
    g_mode = M_ONLY_WHOLE; g_hits = 0; memset(out, 0, sizeof out);
    CHECK_INT(dc_pic_load("https://media.discordapp.net/attachments/1/2/photo.png?ex=1", 8, 4, out, why, sizeof why), DC_OK);
    CHECK_INT(g_hits, 2); CHECK_STR(g_paths[1], "/attachments/1/2/photo.png?ex=1"); CHECK(near(40, 128, 230, 20, 20, 3));
    // gone; not a picture the app reads; not Discord's address (nothing is asked)
    g_mode = M_GONE; g_hits = 0; CHECK_INT(dc_pic_load("https://media.discordapp.net/attachments/1/2/photo.png", 8, 4, out, why, sizeof why), DC_EHTTP); CHECK_STR(why, "HTTP 404");
    g_mode = M_JUNK; g_hits = 0; CHECK_INT(dc_pic_load("https://media.discordapp.net/attachments/1/2/photo.webp", 8, 4, out, why, sizeof why), DC_EPARSE); CHECK(!strstr(why, "attachments"));
    g_hits = 0;
    CHECK_INT(dc_pic_load("https://example.com/attachments/1/2/photo.png", 8, 4, out, why, sizeof why), DC_EPARSE);
    CHECK_INT(dc_pic_load("https://media.discordapp.net.example.com/a.png", 8, 4, out, why, sizeof why), DC_EPARSE);
    CHECK_INT(dc_pic_load("http://media.discordapp.net/a.png", 8, 4, out, why, sizeof why), DC_EPARSE);
    CHECK_INT(dc_pic_load("https://media.discordapp.net/a b.png", 8, 4, out, why, sizeof why), DC_EPARSE);
    CHECK_INT(dc_pic_load("", 8, 4, out, why, sizeof why), DC_EPARSE); CHECK_INT(g_hits, 0);
    T_END();
}
