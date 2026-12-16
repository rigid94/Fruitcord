// phone_stub.h - the phone for the PC tests: phone_stub.c stands in for sdk/runtime/client.c, keeps what the app
// put on the screen and plays the host's part (a page asked for comes on screen, the keyboard hands back a text).
#pragma once

void stub_init(void);                    // a fresh, empty app folder (phone_dir())
const char *stub_text(int i);            // text i as the app last set it ("" before)
int stub_int(int i);
int stub_rows(void);                     // a list page's rows on screen (read back from the texts the app filled)
const char *stub_row(int i);             // row i's title ("" past the end)
const char *stub_sub(int i);             // its second line
int stub_hot(int i);                     // 1: its second line is the blue one (something new)
int stub_find_row(const char *title_part);   // the first row whose title has it, -1: none
int stub_page(void);                     // the page on screen
void stub_pump(void);                    // hand the app the events the host owes it (pages it asked for)
void stub_go(int page);                  // the player moved to a page (a tab, Circle): the app gets its event
int stub_keyboard(char *title, int n);   // 1: a keyboard is open (its title in title)
void stub_type(const char *text);        // the player typed this and accepted: the app gets PHONE_EV_TEXT
void stub_cancel(void);                  // the player backed out of the keyboard
const char *stub_log(void);              // everything phone_log()ged so far
void stub_touch(const char *name);       // make a trigger file in the app folder
int stub_pictures(void);                // pictures the app painted so far (phone_picture)
const unsigned char *stub_picture(int *slot, unsigned *size);   // the last one
int stub_toasts(void);                   // toasts the game showed so far
const char *stub_toast_title(int i);     // toast i's title (-1: the last one)
const char *stub_toast_body(int i);
void stub_toast_result(int r);           // what phone_toast() answers from now on (0: shown; PHONE_TOAST_*: not)
int stub_audio_open(void);           // the app has the sound stream open
int stub_audio_peak(int reset);      // the loudest sample written to it (reset: and start over)
int stub_audio_frames(void);         // frames written to it so far
