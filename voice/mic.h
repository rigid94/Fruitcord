// mic.h - the PlayStation's microphone, captured inside the game's process (mic.c says why).
#pragma once
#include <stdint.h>
// Start capturing (takes a moment: it calls into the game; not on the main loop). 0: running. -1: not possible, log
// says why. The capture then stays with the game: it is left running, and a later start in the same game adopts it.
int mic_start(void (*log)(const char *line));
int mic_read(int16_t *pcm, int *rate);     // 1: the next 20 ms (rate / 50 samples, mono) and its rate; 0: none yet
void mic_gone(void);                       // the game's process changed: nothing of it is left
int mic_on(void);
