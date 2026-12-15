// fake_gateway.h - a WebSocket server on 127.0.0.1 that plays Discord's gateway for the tests: hello, READY after an
// identify with the right token, RESUMED after a resume, heartbeat answers; the test sends dispatches and breaks things.
#pragma once
#include <stddef.h>

typedef struct {
    int connects, identifies, resumes, heartbeats;
    long long last_beat_seq;         // the seq of the last heartbeat (-1: null)
    long long resume_seq;            // the last resume's
    char resume_session[128];
    char identify[1024];             // the last identify, as sent
    int voices, presences;           // voice state updates (op 4) and presence updates (op 3) so far
    char voice[256], presence[320];  // the last of each, as sent
} fg_stats;

int fg_start(const char *good_token, int heartbeat_ms);   // the port (0: failed)
void fg_ready(const char *d_json);        // READY's "d" for the next identify (must carry "session_id")
void fg_dispatch(const char *type, const char *d_json);   // to the client connected now, with the next seq
void fg_raw(const char *json);            // any message, as is
void fg_close(int code);                  // a close frame with this code, then hang up
void fg_kill(void);                       // hang up without a word
void fg_set(int answer_beats, int allow_resume);          // defaults 1, 1 (no resume: op 9 false instead)
void fg_get(fg_stats *out);
int fg_connected(void);
