// json.h - a pull parser: walk a JSON text in place, taking the members you want and skipping the rest. No tree is
// built, so a multi-megabyte gateway message costs nothing beyond its own buffer.
//
//   js j; js_init(&j, text, len);
//   if (js_arr(&j)) while (js_elem(&j)) {
//       char k[32];
//       if (js_obj(&j)) while (js_key(&j, k, sizeof k)) {
//           if (!strcmp(k, "id")) id = js_id(&j); else if (!strcmp(k, "name")) js_str(&j, name, sizeof name); else js_skip(&j);
//       }
//   }
// Every value must be consumed (js_skip the ones you don't want). On bad input everything returns "nothing" and j.err is 1.
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct { const char *p, *end; int err; } js;
void js_init(js *j, const char *s, size_t n);
int js_type(js *j);                            // the next value: '{' '[' '"' '0' (number) 't' 'f' 'n'; 0: none
void js_skip(js *j);                           // pass over one value
int js_obj(js *j);                             // 1: inside an object now. 0: the value wasn't one (it's skipped)
int js_key(js *j, char *key, size_t n);        // 1: the next member's name, the cursor on its value. 0: the object ended
int js_arr(js *j);                             // 1: inside an array now. 0: not an array (skipped)
int js_elem(js *j);                            // 1: the cursor is on the next element. 0: the array ended
size_t js_str(js *j, char *out, size_t n);     // a string as UTF-8 (cut at a character to fit); anything else: "" (skipped)
char *js_strdup(js *j);                        // a string of any length (free it); NULL: not a string (skipped) or no memory
int64_t js_int(js *j);                         // a number, or a string of digits; true: 1; anything else: 0
double js_num(js *j);                          // a number with its fraction
uint64_t js_id(js *j);                         // a snowflake ("123", 123 or null -> 0)
int js_bool(js *j);                            // true: 1; anything else: 0
