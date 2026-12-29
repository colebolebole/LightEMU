/* The rhythm of this device's screen. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef LIGHTEMU_VSYNC_H
#define LIGHTEMU_VSYNC_H

typedef struct Vsync Vsync;

/* wake(owner) is called, on any thread, when it can be read. */
Vsync *vsync_new(void (*wake)(void *), void *owner);
void vsync_free(Vsync *v);
void vsync_send(Vsync *v, const uint8_t *data, size_t size);
size_t vsync_receive(Vsync *v, uint8_t *data, size_t size);
bool vsync_pending(Vsync *v);
void vsync_seen(bool seen); /* on any thread: whether anyone sees the pictures (Android) */

#endif
