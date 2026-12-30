/* Plays a sound file, one at a time. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef LIGHTEMU_PLAY_H
#define LIGHTEMU_PLAY_H

void play_begin(void (*when_ended)(void)); /* called on any thread at a sound's end, also if it cannot be played */
bool play_can(const char *path);           /* names are in UTF-8 */
void play_start(const char *path);
void play_hold(bool yes);
void play_stop(void);

#endif
