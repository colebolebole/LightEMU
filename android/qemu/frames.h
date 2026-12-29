/* The screen as shared between QEMU and the app. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef LIGHTEMU_FRAMES_H
#define LIGHTEMU_FRAMES_H
#include <stdint.h>

#define FRAMES_MAGIC  0x4246454c /* "LEFB"; written last, once the rest is valid */
#define FRAMES_PIXELS 4096       /* rows of width * 4 bytes: red, green, blue, 255 */

struct Frames {
    uint32_t magic, width, height;
    uint32_t sequence; /* odd while QEMU is drawing, and different after each change */
};

#ifdef QEMU_OSDEP_H
void frames_show(DeviceState *screen, const char *path, uint32_t width, uint32_t height, Error **errp);
/* A finished frame from the OpenGL ES renderer, on any thread. From the first one on, only these are shown. */
void frames_post(const uint8_t *pixels, int width, int height);
bool frames_wanted(void); /* whether there is such a file: reading frames back costs time */
/* Lets the guest draw with the given renderer library (android/gl). */
bool pipe_start_gl(const char *library, uint32_t width, uint32_t height, Error **errp);
#endif
#endif
