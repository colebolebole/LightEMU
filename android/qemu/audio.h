/* Plays what the T399 plays. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef LIGHTEMU_AUDIO_H
#define LIGHTEMU_AUDIO_H

typedef struct Audio Audio;

/* 44100 Hz, stereo, 16 bits. wake(owner), called on any thread but not after audio_free, says that there is room. */
Audio *audio_new(void (*wake)(void *), void *owner);
void audio_free(Audio *a);
size_t audio_send(Audio *a, const uint8_t *data, size_t size); /* how much was taken */
bool audio_room(Audio *a);
bool audio_sounds(void); /* on any thread: something plays, or did until a few seconds ago */

/* ---- This device's own output, for audio.c ---- */

#define AUDIO_RATE 44100
typedef struct Output Output;

/*
 * Plays what `fill` puts into the buffer, in stereo frames of 16 bits, until output_close. `gone` says that the output has
 * ended by itself: headphones were unplugged, say. Both are called on threads of the output's own. NULL without sound.
 */
Output *output_open(void (*fill)(void *opaque, void *data, int frames), void (*gone)(void *opaque), void *opaque);
void output_close(Output *o); /* waits for `fill` to end */
void output_thread(void);     /* the thread that opens and closes it starts */

#endif
