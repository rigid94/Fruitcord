// test_json.c - the pull parser (discord/json.c)
#include <stdlib.h>
#include "json.h"
#include "t.h"

#define INIT(s) js j; js_init(&j, s, strlen(s))

int main(void) {
    char k[32], s[64];
    {   // an object: members taken, the rest skipped (also nested ones)
        INIT("{\"a\": 1, \"skip\": {\"x\": [1, {\"y\": \"}]\"}], \"z\": null}, \"name\": \"hi\", \"t\": true, \"f\": false, \"id\": \"123456789012345678\", \"n\": -2.5e1}");
        int a = 0, t = 0, f = 1; uint64_t id = 0; double n = 0; s[0] = 0;
        CHECK(js_obj(&j));
        while (js_key(&j, k, sizeof k)) {
            if (!strcmp(k, "a")) a = (int)js_int(&j); else if (!strcmp(k, "name")) js_str(&j, s, sizeof s);
            else if (!strcmp(k, "t")) t = js_bool(&j); else if (!strcmp(k, "f")) f = js_bool(&j);
            else if (!strcmp(k, "id")) id = js_id(&j); else if (!strcmp(k, "n")) n = js_num(&j); else js_skip(&j);
        }
        CHECK(!j.err); CHECK_INT(a, 1); CHECK_STR(s, "hi"); CHECK_INT(t, 1); CHECK_INT(f, 0);
        CHECK(id == 123456789012345678ULL); CHECK(n == -25.0);
    }
    {   // arrays, also empty ones and arrays in arrays
        INIT("[[], [1, 2, 3], [[4]], {}]"); int sum = 0, outer = 0;
        CHECK(js_arr(&j));
        while (js_elem(&j)) {
            outer++;
            if (js_type(&j) == '[') { js_arr(&j); while (js_elem(&j)) { if (js_type(&j) == '0') sum += (int)js_int(&j); else js_skip(&j); } }
            else js_skip(&j);
        }
        CHECK(!j.err); CHECK_INT(outer, 4); CHECK_INT(sum, 6);
    }
    {   // string escapes: quotes, line breaks, \u (also a surrogate pair)
        INIT("[\"a\\\"b\\\\c\\/d\\n\\t\", \"caf\\u00e9\", \"\\ud83d\\ude00!\", \"\"]");
        CHECK(js_arr(&j));
        CHECK(js_elem(&j)); js_str(&j, s, sizeof s); CHECK_STR(s, "a\"b\\c/d\n\t");
        CHECK(js_elem(&j)); js_str(&j, s, sizeof s); CHECK_STR(s, "caf\xc3\xa9");
        CHECK(js_elem(&j)); js_str(&j, s, sizeof s); CHECK_STR(s, "\xf0\x9f\x98\x80!");
        CHECK(js_elem(&j)); js_str(&j, s, sizeof s); CHECK_STR(s, "");
        CHECK(!js_elem(&j)); CHECK(!j.err);
    }
    {   // a string that doesn't fit is cut at a whole character; the cursor still moves past it
        INIT("[\"ab\xc3\xa9\xc3\xa9\", 7]"); char small[5];
        CHECK(js_arr(&j)); CHECK(js_elem(&j));
        js_str(&j, small, sizeof small); CHECK_STR(small, "ab\xc3\xa9");
        CHECK(js_elem(&j)); CHECK_INT(js_int(&j), 7); CHECK(!js_elem(&j)); CHECK(!j.err);
    }
    {   // js_strdup takes any length
        char big[5000]; memset(big, 'x', sizeof big); big[0] = '"'; big[4998] = '"'; big[4999] = 0;
        js j; js_init(&j, big, strlen(big)); char *d = js_strdup(&j);
        CHECK(d && strlen(d) == 4997); free(d);
    }
    {   // ids: a string, a number, null; the wrong type gives "nothing" and is passed over
        INIT("[\"42\", 43, null, {\"a\": 1}, \"x\"]");
        CHECK(js_arr(&j));
        CHECK(js_elem(&j)); CHECK(js_id(&j) == 42); CHECK(js_elem(&j)); CHECK(js_id(&j) == 43);
        CHECK(js_elem(&j)); CHECK(js_id(&j) == 0); CHECK(js_elem(&j)); CHECK(js_id(&j) == 0);
        CHECK(js_elem(&j)); js_str(&j, s, sizeof s); CHECK_STR(s, "x");
        CHECK(!js_elem(&j)); CHECK(!j.err);
    }
    {   // not an object / an array: 0, and the value is passed over
        INIT("[5, {\"a\": 1}]");
        CHECK(js_arr(&j)); CHECK(js_elem(&j)); CHECK(!js_obj(&j)); CHECK(js_elem(&j)); CHECK(!js_arr(&j)); CHECK(!js_elem(&j)); CHECK(!j.err);
    }
    {   // cut-off and broken input: an error, never a read past the end
        const char *bad[] = {"{\"a\": [1, 2", "{\"a\": \"unterminated", "[1, 2", "{\"a\" 1}", "", "{\"a\": \"x\\u12", "[\"\\"};
        for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            size_t n = strlen(bad[i]); char *copy = malloc(n ? n : 1); memcpy(copy, bad[i], n);   // (no 0 after it: ASan sees an overrun)
            js j; js_init(&j, copy, n); int guard = 0;
            if (js_type(&j) == '{') { if (js_obj(&j)) while (js_key(&j, k, sizeof k) && guard++ < 100) { if (js_type(&j) == '[') { js_arr(&j); while (js_elem(&j) && guard++ < 100) js_skip(&j); } else js_str(&j, s, sizeof s); } }
            else if (js_arr(&j)) while (js_elem(&j) && guard++ < 100) js_str(&j, s, sizeof s);
            CHECK(j.err); CHECK(guard < 100);
            free(copy);
        }
    }
    T_END();
}
