// test_text.c - Discord text made safe for the phone's labels (discord/text.c)
#include <stdlib.h>
#include "dc.h"
#include "t.h"

static const char *names(void *ctx, char kind, snow id) {
    (void)ctx;
    if (kind == '@' && id == 123) return "Vik";
    if (kind == '#' && id == 5) return "general";
    if (kind == '&' && id == 9) return "Mods";
    return NULL;
}
static const char *one(const char *in, int flags) { static char o[512]; dc_text(o, sizeof o, in, flags, names, NULL); return o; }
static int utf8_ok(const char *s) {
    for (const unsigned char *p = (const unsigned char *)s; *p; ) {
        int more = *p >= 0xF0 ? 3 : *p >= 0xE0 ? 2 : *p >= 0xC0 ? 1 : *p >= 0x80 ? -1 : 0;
        if (more < 0) return 0;
        p++; while (more--) { if ((*p & 0xC0) != 0x80) return 0; p++; }
    }
    return 1;
}

int main(void) {
    // the game's text codes start with '~': none may reach a label
    CHECK_STR(one("hello ~r~world~s~", 0), "hello rworlds");
    CHECK_STR(one("~~~", 0), "(emoji)");
    // mentions, channels, roles, custom emoji, timestamps
    CHECK_STR(one("hey <@123> and <@!123>", 0), "hey @Vik and @Vik");
    CHECK_STR(one("<@999> in <#5> or <#6>", 0), "@someone in #general or #channel");
    CHECK_STR(one("ping <@&9> <@&8>", 0), "ping @Mods @role");
    CHECK_STR(one("nice <:pog:111> <a:dance:222>", 0), "nice :pog: :dance:");
    CHECK_STR(one("at <t:0> and <t:86400:R>", 0), "at Jan 1, 1970 and Jan 2, 1970");
    CHECK_STR(one("a < b > c <notatag> <@12x>", 0), "a < b > c <notatag> <@12x>");
    // line breaks: a space in a row, the game's break in a rich label; none at the start or the end
    CHECK_STR(one("a\nb", DC_TXT_ONELINE), "a b");
    CHECK_STR(one("a\nb", DC_TXT_RICH), "a~n~b");
    CHECK_STR(one("a\r\n\r\n\r\nb", DC_TXT_RICH), "a~n~~n~b");
    CHECK_STR(one("\n\n  a\n\n", DC_TXT_RICH), "a");
    // markdown marks, emoji, control characters
    CHECK_STR(one("**bold** `code` *it*", 0), "bold code *it*");
    CHECK_STR(one("ok \xf0\x9f\x98\x80 fine \xe2\x9c\x85", 0), "ok  fine");
    CHECK_STR(one("\xf0\x9f\x98\x80\xf0\x9f\x98\x80", 0), "(emoji)");
    CHECK_STR(one("", 0), "");
    CHECK_STR(one("caf\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac", 0), "caf\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac");
    CHECK_STR(one("bad \xff\xfe bytes", 0), "bad  bytes");
    {   // too long: cut with an ellipsis at a whole character, never past the buffer
        char in[400], o[32]; for (int i = 0; i < 99; i++) memcpy(in + i * 4, "\xc3\xa9" "ab", 4); in[396] = 0;
        for (size_t n = 8; n <= sizeof o; n++) {
            memset(o, 'Z', sizeof o); size_t w = dc_text(o, n, in, 0, NULL, NULL);
            CHECK(w < n); CHECK(strlen(o) == w); CHECK(utf8_ok(o)); CHECK(w >= 3 && !strcmp(o + w - 3, "\xe2\x80\xa6"));
            for (size_t i = n; i < sizeof o; i++) if (o[i] != 'Z') { CHECK(!"wrote past its size"); break; }
        }
        char tiny[4] = "ZZZ"; CHECK_INT(dc_text(tiny, sizeof tiny, "hello", 0, NULL, NULL), 0); CHECK_STR(tiny, "");
    }
    {   // ages
        char a[16]; int64_t now = 1800000000;
        dc_age(a, sizeof a, now - 5, now); CHECK_STR(a, "now");
        dc_age(a, sizeof a, now - 61, now); CHECK_STR(a, "1m");
        dc_age(a, sizeof a, now - 3 * 3600 - 5, now); CHECK_STR(a, "3h");
        dc_age(a, sizeof a, now - 2 * 86400, now); CHECK_STR(a, "2d");
        dc_age(a, sizeof a, 0, now); CHECK_STR(a, "Jan 1");
        dc_age(a, sizeof a, now + 30, now); CHECK_STR(a, "now");   // (a clock a little behind)
        CHECK(dc_snow_time(175928847299117063ULL) == 1462015105);   // (the example in Discord's docs)
    }
    {   // a long text over several labels
        char parts[5][64];
        CHECK_INT(dc_split("", parts[0], 5, 64), 0);
        CHECK_INT(dc_split("short", parts[0], 5, 64), 1); CHECK_STR(parts[0], "short");
        char in[600] = ""; for (int i = 0; i < 40; i++) strcat(in, i % 9 == 8 ? "word~n~" : "word ");   // 40 words
        int k = dc_split(in, parts[0], 5, 64); CHECK(k >= 3 && k <= 5);
        char back[700] = ""; int words = 0;
        for (int i = 0; i < k; i++) {
            CHECK(strlen(parts[i]) < 64); CHECK(utf8_ok(parts[i]));
            CHECK(parts[i][0] == 'w');                                   // a piece starts at a word,
            size_t l = strlen(parts[i]); CHECK(l < 3 || strcmp(parts[i] + l - 3, "~n~"));   // doesn't end in a break
            CHECK(!strstr(parts[i], "~n") || strstr(parts[i], "~n~"));     // and never holds half of one
            for (const char *p = parts[i]; (p = strstr(p, "word")); p += 4) words++;
            strcat(back, parts[i]);
        }
        CHECK_INT(words, 40);
        // more than fits in all the labels: the last one ends in an ellipsis
        char big[2000] = ""; for (int i = 0; i < 300; i++) strcat(big, "abcd ");
        k = dc_split(big, parts[0], 5, 64); CHECK_INT(k, 5);
        size_t l = strlen(parts[4]); CHECK(l < 64); CHECK(l >= 3 && !strcmp(parts[4] + l - 3, "\xe2\x80\xa6"));
        // no spaces at all: still cut at whole characters
        char solid[400]; for (int i = 0; i < 130; i++) memcpy(solid + i * 3, "\xe6\x97\xa5", 3); solid[390] = 0;
        k = dc_split(solid, parts[0], 5, 64); CHECK_INT(k, 5);
        for (int i = 0; i < k; i++) { CHECK(strlen(parts[i]) < 64); CHECK(utf8_ok(parts[i])); }
    }
    T_END();
}
