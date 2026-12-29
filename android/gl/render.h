/*
 * The OpenGL ES renderer behind the guest's "opengles" pipe, as a library that QEMU loads.
 * Each connection is one guest thread's stream of OpenGL and window system calls.
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef LIGHTEMU_RENDER_H
#define LIGHTEMU_RENDER_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

struct ANativeWindow;
typedef struct RenderConn RenderConn;
enum { RENDER_READABLE = 1, RENDER_WRITABLE = 2, RENDER_CLOSED = 4 };

typedef struct {
    int width, height;
    /* A new frame: rows of red, green, blue, alpha bytes, the top one first. Called on any thread. May be NULL. */
    void (*post)(const uint8_t *pixels, int width, int height);
    /* A connection can be read or written again, or has closed. Called on any thread. */
    void (*wake)(void *owner);
} RenderHost;

typedef struct {
    int (*start)(const RenderHost *host); /* 0 if this device's OpenGL ES can be used */
    RenderConn *(*open)(void *owner);
    void (*close)(RenderConn *);          /* `wake` is not called for it any more after this */
    size_t (*send)(RenderConn *, const void *, size_t); /* how much was taken */
    size_t (*receive)(RenderConn *, void *, size_t);    /* how much there was */
    unsigned (*poll)(RenderConn *);
    /* Shows the guest's screen in this window, or nowhere if NULL. The one before is free on return. */
    void (*show)(struct ANativeWindow *);
    int (*frames)(void); /* how many the guest has finished */
} RenderApi;

/* The library's one symbol, "lightemu_render". */
extern const RenderApi lightemu_render;

#ifdef __cplusplus
}
#endif
#endif
