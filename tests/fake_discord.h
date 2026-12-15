// fake_discord.h - a small HTTP/1.1 server on 127.0.0.1 for the tests: the test's handler answers each request, the
// server keeps what was asked. Plain HTTP (dc_rest_endpoint("127.0.0.1", port, 0)); nothing here talks to Discord.
#pragma once
#include <stddef.h>

typedef struct {
    char method[8], path[300], auth[300], agent[160], ctype[80];
    const char *body;            // "" for none
} fd_req;
typedef struct {
    int status;                  // default 200
    const char *body;            // default "{}"
    size_t body_len;             // for a body that isn't text (0: it is, strlen says)
    const char *headers;         // extra lines, each ending "\r\n" (or NULL)
    int chunked;                 // send the body in chunks instead of with a Content-Length
    int close;                   // close the connection after this answer
} fd_reply;
typedef void (*fd_handler)(const fd_req *q, fd_reply *r);   // called under the server's lock, one request at a time

int fd_start(fd_handler h);                     // the port (0: failed)
int fd_count(void);                             // requests so far
void fd_get(int i, fd_req *out, char *body, size_t body_n);   // request i (0-based; -1: the last one)
void fd_reset(void);                            // forget the requests so far
