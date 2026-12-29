/*
 * Shows the board's screen in a file that another process maps: the app draws from it.
 * The layout is in frames.h.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#ifndef _WIN32 /* only tests use it, on Android */
#include <sys/mman.h>
#include "qemu/atomic.h"
#include "qemu/bswap.h"
#include "qemu/main-loop.h"
#include "qapi/error.h"
#include "ui/console.h"
#include "ui/surface.h"
#include "frames.h"

typedef struct {
    DisplayChangeListener dcl;
    DisplaySurface *surface;
    struct Frames *out;
    bool posted; /* the renderer has taken over */
} FrameSink;

static FrameSink *sink;

static void sink_refresh(DisplayChangeListener *dcl)
{
    if (!qatomic_read(&container_of(dcl, FrameSink, dcl)->posted)) { /* looking for changes costs time */
        qemu_console_hw_update(dcl->con);
    }
}

static void sink_update(DisplayChangeListener *dcl, int x, int y, int w, int h)
{
    FrameSink *s = container_of(dcl, FrameSink, dcl);
    struct Frames *f = s->out;

    if (!s->surface || qatomic_read(&s->posted) || x + w > f->width || y + h > f->height) {
        return;
    }
    qatomic_set(&f->sequence, f->sequence + 1);
    smp_wmb();
    for (int j = y; j < y + h; j++) {
        const uint32_t *src = (uint32_t *)((uint8_t *)surface_data(s->surface) +
                                           j * surface_stride(s->surface));
        uint8_t *dst = (uint8_t *)f + FRAMES_PIXELS + (j * f->width + x) * 4;

        for (int i = x; i < x + w; i++, dst += 4) {
            stl_be_p(dst, src[i] << 8 | 0xff); /* red, green, blue, opaque */
        }
    }
    smp_wmb();
    qatomic_set(&f->sequence, f->sequence + 1);
}

bool frames_wanted(void)
{
    return sink;
}

void frames_post(const uint8_t *pixels, int width, int height)
{
    struct Frames *f = sink ? sink->out : NULL;

    if (!f || width != f->width || height != f->height) {
        return;
    }
    if (!qatomic_read(&sink->posted)) {
        BQL_LOCK_GUARD(); /* let a drawing sink_update finish */
        qatomic_set(&sink->posted, true);
    }
    qatomic_set(&f->sequence, f->sequence + 1);
    smp_wmb();
    memcpy((uint8_t *)f + FRAMES_PIXELS, pixels, (size_t)width * height * 4);
    smp_wmb();
    qatomic_set(&f->sequence, f->sequence + 1);
}

static void sink_switch(DisplayChangeListener *dcl, DisplaySurface *surface)
{
    FrameSink *s = container_of(dcl, FrameSink, dcl);

    s->surface = surface;
    if (surface) {
        sink_update(dcl, 0, 0, MIN(surface_width(surface), s->out->width),
                    MIN(surface_height(surface), s->out->height));
    }
}

static const DisplayChangeListenerOps sink_ops = {
    .dpy_name = "frames",
    .dpy_refresh = sink_refresh,
    .dpy_gfx_update = sink_update,
    .dpy_gfx_switch = sink_switch,
};

void frames_show(DeviceState *screen, const char *path, uint32_t width, uint32_t height, Error **errp)
{
    size_t size = FRAMES_PIXELS + (size_t)width * height * 4;
    FrameSink *s = g_new0(FrameSink, 1);
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);

    if (fd < 0 || ftruncate(fd, size) < 0) {
        error_setg_errno(errp, errno, "cannot make the frame file %s", path);
        return;
    }
    s->out = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (s->out == MAP_FAILED) {
        error_setg_errno(errp, errno, "cannot map the frame file %s", path);
        return;
    }
    s->out->width = width;
    s->out->height = height;
    s->out->sequence = 0;
    smp_wmb();
    s->out->magic = FRAMES_MAGIC;
    sink = s;
    s->dcl.ops = &sink_ops;
    s->dcl.update_interval = 16;
    qemu_console_register_listener(qemu_console_lookup_by_device(screen, 0), &s->dcl, &sink_ops);
}

#else
#include "qapi/error.h"
#include "frames.h"

bool frames_wanted(void) { return false; }
void frames_post(const uint8_t *pixels, int width, int height) { }
void frames_show(DeviceState *screen, const char *path, uint32_t width, uint32_t height, Error **errp)
{
    error_setg(errp, "frames= is not for Windows");
}
#endif
