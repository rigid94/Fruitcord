// setup.h - the sign-in page: a tiny web server on the local network, up only while the phone shows Settings. A phone
// or PC on the same network opens http://<console>:<port>, types the code the phone shows and pastes the bot's token
// (and, if they like, their own user id). Plain HTTP: it is meant for the home network, and the README says so.
#pragma once
#include <stddef.h>

typedef struct {
    int (*submit)(void *ctx, const char *token, const char *you);   // a token came in with the right code (you: a user id, or ""): keep them, sign in. 0: taken
    void (*status)(void *ctx, char *out, size_t n);       // one line for the page: how the sign-in is going
} setup_cb;

// Start it. *port: where it listens (SETUP_PORT, or one of the next few when that is taken); code: 4 digits + 0, new
// each time. Returns 0, or -1 when no port could be opened.
#define SETUP_PORT 8713
int setup_start(const setup_cb *cb, void *ctx, int *port, char code[5]);
void setup_stop(void);                                    // returns at once; the server winds down by itself
int setup_local_ip(char *out, size_t n);                  // this machine's address on the network ("192.168.0.20"); -1: none
