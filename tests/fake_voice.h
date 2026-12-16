// fake_voice.h - a voice server on 127.0.0.1 for the tests: the voice gateway (plain WebSocket: hello, ready, session
// description, heartbeat answers) and the UDP side (IP discovery, sound both ways with the real transport encryption
// and Opus). It does not do end-to-end encryption: its session description says DAVE version 0.
#pragma once
#include <stddef.h>
#include <stdint.h>

typedef struct {
    int connects, heartbeats, speaking_said;   // speaking_said: op 5 came from the client
    long long last_seq_ack;                    // the last heartbeat's seq_ack (-1: none)
    char identify[600], select[300];           // as sent
    int rx_packets, rx_decoded, rx_peak;       // sound from the client: packets, frames that decoded, the loudest sample
    int rx_before_speaking;                    // packets that came before the client said it was speaking
    int discoveries;
    char target[300];                          // what the client asked for in its WebSocket handshake
    int refused;                               // handshakes answered 404 (see fv_route)
} fv_stats;

int fv_start(int xchacha_only);               // the gateway's port (0: failed). A new call starts over (one client at a time).
void fv_speaker(unsigned long long user, unsigned ssrc);   // op 5: this user's sound comes with this ssrc
// One 20 ms packet of a 440 Hz tone from ssrc to the client (seq: its place in the stream). ext: with an RTP header
// extension, as Discord's clients send (AES-GCM only).
void fv_tone(unsigned ssrc, unsigned seq, int ext);
void fv_gone(unsigned long long user);        // op 13
// As Discord since December 2026: the gateway is only at this route ("/abc"); anything else gets HTTP 404. NULL: anywhere.
void fv_route(const char *route);
void fv_close(int code);
void fv_get(fv_stats *out);
