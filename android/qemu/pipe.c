/*
 * The fast channel between Android 4.x and its emulator, /dev/qemu_pipe in the guest.
 *
 * This is version 2 of the protocol as the emulator's Linux 3.10 kernel has it. A pipe is a page
 * of guest memory that holds its commands; writing its number to the device runs the command.
 * A new pipe first sends the name of the service it wants, "pipe:<name>".
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#ifdef _WIN32
#define MSG_NOSIGNAL 0
/* Windows' windows belong to nobody. */
#define ANativeWindow_acquire(w) ((void)(w))
#define ANativeWindow_release(w) ((void)(w))
#else
#include <dlfcn.h>
#include <sys/socket.h>
#include <android/native_window.h>
#endif
#include "qemu/atomic.h"
#include "qemu/error-report.h"
#include "qemu/log.h"
#include "qemu/main-loop.h"
#include "qapi/error.h"
#include "hw/core/irq.h"
#include "hw/core/qdev-properties.h"
#include "hw/core/sysbus.h"
#include "system/address-spaces.h"
#include "system/runstate.h"
#include "render.h"
#include "modem.h"
#include "audio.h"
#include "vsync.h"
#include "frames.h"
#include "app.h"

#define TYPE_GOLDFISH_PIPE "goldfish-pipe"
OBJECT_DECLARE_SIMPLE_TYPE(GoldfishPipe, GOLDFISH_PIPE)

enum {
    REG_COMMAND = 0x00, REG_SIGNALS_HIGH = 0x04, REG_SIGNALS = 0x08, REG_SIGNALS_ROOM = 0x0c,
    REG_OPEN_HIGH = 0x14, REG_OPEN = 0x18, REG_VERSION = 0x24, REG_GET_SIGNALS = 0x30,
};
enum { OPEN = 1, CLOSE, POLL, WRITE, WAKE_ON_WRITE, READ, WAKE_ON_READ };
enum { FAIL_INVALID = -1, FAIL_AGAIN = -2, FAIL_IO = -4 };
enum { CAN_READ = 1, CAN_WRITE = 2, HUNG_UP = 4 };
enum { WAKE_CLOSED = 1, WAKE_READ = 2, WAKE_WRITE = 4 };

/* A command page */
enum {
    PAGE_COMMAND = 0, PAGE_STATUS = 8, PAGE_ADDRESSES = 16, PAGE_SIZES = 1296, PAGE_COUNT = 1936,
    PAGE_DONE = 1940, MAX_PARTS = 160,
};

typedef struct Pipe Pipe;

typedef struct {
    const char *name;
    void *(*open)(Pipe *);
    void (*close)(void *);
    size_t (*send)(void *, const void *, size_t);
    size_t (*receive)(void *, void *, size_t);
    unsigned (*poll)(void *); /* as RenderApi's */
} Service;

struct Pipe {
    GoldfishPipe *dev;
    uint32_t id;
    hwaddr page;
    char name[80];
    unsigned name_length;
    const Service *service;
    void *conn;
    unsigned waiting;   /* WAKE_READ and WAKE_WRITE: what the guest sleeps for */
    unsigned signals;   /* what it is still to be told */
    bool poked;         /* set on any thread */
};

struct GoldfishPipe {
    SysBusDevice parent;
    MemoryRegion io;
    qemu_irq irq;
    QEMUBH *bh;
    GHashTable *pipes;
    hwaddr signals, open;
    uint32_t signals_room;
};

static uint32_t guest_load(hwaddr at)
{
    return address_space_ldl_le(&address_space_memory, at, MEMTXATTRS_UNSPECIFIED, NULL);
}

static void guest_store(hwaddr at, uint32_t v)
{
    address_space_stl_le(&address_space_memory, at, v, MEMTXATTRS_UNSPECIFIED, NULL);
}

/* ---- OpenGL ES ---- */

static const RenderApi *render;

static void *gl_open(Pipe *p)
{
    return render ? render->open(p) : NULL;
}
static void gl_close(void *c) { render->close(c); }
static size_t gl_send(void *c, const void *d, size_t n) { return render->send(c, d, n); }
static size_t gl_receive(void *c, void *d, size_t n) { return render->receive(c, d, n); }
static unsigned gl_poll(void *c) { return render->poll(c); }

/* On any thread. The pipe cannot go away meanwhile: closing the service waits for this. */
static void pipe_wake(void *owner)
{
    Pipe *p = owner;

    qatomic_set(&p->poked, true);
    qemu_bh_schedule(p->dev->bh);
}

/* ---- Boot properties: the guest sends "list", framed by its length in four hex digits ---- */

typedef struct {
    GByteArray *in, *out;
} Messages;

static void message_put(Messages *m, const char *text)
{
    g_autofree char *s = g_strdup_printf("%04zx%s", strlen(text), text);

    g_byte_array_append(m->out, (uint8_t *)s, strlen(s));
}

static void *props_open(Pipe *p)
{
    Messages *m = g_new0(Messages, 1);

    m->in = g_byte_array_new();
    m->out = g_byte_array_new();
    return m;
}

static void props_close(void *c)
{
    Messages *m = c;

    g_byte_array_unref(m->in);
    g_byte_array_unref(m->out);
    g_free(m);
}

static size_t props_send(void *c, const void *data, size_t size)
{
    Messages *m = c;

    if (m->in->len + size > 4096) {
        return size; /* nothing real is that long */
    }
    g_byte_array_append(m->in, data, size);
    while (m->in->len >= 4) {
        char digits[5] = { 0 };
        unsigned length;

        memcpy(digits, m->in->data, 4);
        length = strtoul(digits, NULL, 16);
        if (m->in->len < 4 + length) {
            break;
        }
        if (length == 4 && !memcmp(m->in->data + 4, "list", 4)) {
            g_autofree char *now = g_strdup_printf("qemu.le.time=%" PRId64, g_get_real_time() / G_USEC_PER_SEC);

            message_put(m, now);
            message_put(m, "qemu.sf.lcd_density=240");
            message_put(m, "qemu.hw.mainkeys=1");
            message_put(m, "ro.opengles.version=131072");
            g_byte_array_append(m->out, (const uint8_t *)"0001", 5); /* a lone NUL ends the list */
        }
        g_byte_array_remove_range(m->in, 0, 4 + length);
    }
    return size;
}

static size_t props_receive(void *c, void *data, size_t size)
{
    Messages *m = c;

    size = MIN(size, m->out->len);
    if (size) {
        memcpy(data, m->out->data, size);
        g_byte_array_remove_range(m->out, 0, size);
    }
    return size;
}

static unsigned props_poll(void *c)
{
    return RENDER_WRITABLE | (((Messages *)c)->out->len ? RENDER_READABLE : 0);
}

/* ---- The app: lines to and from guest/host.sh ---- */

static Pipe *app_pipe;

static void *app_open(Pipe *p)
{
    app_pipe = p;
    return props_open(p);
}

static void app_close(void *c)
{
    if (app_pipe && app_pipe->conn == c) {
        app_pipe = NULL;
    }
    props_close(c);
}

static int music;

static size_t app_send(void *c, const void *data, size_t size)
{
    const char *m = g_strstr_len(data, size, "music ");

    if (m && m + 6 < (const char *)data + size) {
        qatomic_set(&music, m[6] == '1');
    }
    if (g_strstr_len(data, size, "off")) { /* its disks are written */
        qemu_system_shutdown_request(SHUTDOWN_CAUSE_GUEST_SHUTDOWN);
    }
    return size;
}

bool pipe_tell_guest(const char *line)
{
    if (!app_pipe || !app_pipe->conn) {
        return false;
    }
    g_byte_array_append(((Messages *)app_pipe->conn)->out, (const uint8_t *)line, strlen(line));
    pipe_wake(app_pipe);
    return true;
}

void pipe_ask_music(void)
{
    qatomic_set(&music, -1);
    if (!pipe_tell_guest("music\n")) {
        qatomic_set(&music, 0);
    }
}

int pipe_music(void)
{
    return qatomic_read(&music);
}

/* ---- Files: what the app and guest/receive.c say to each other passes through ---- */

static int files_fd = -1; /* the app's socket, until the guest asks for it */

typedef struct {
    Pipe *pipe;
    int fd;
    bool ended;
} Relay;

void pipe_files(int fd)
{
    if (files_fd >= 0) {
        close(files_fd);
    }
    files_fd = fd;
    qemu_set_blocking(fd, false, NULL);
    if (!pipe_tell_guest("files\n")) { /* not far enough to listen: hang up */
        close(files_fd);
        files_fd = -1;
    }
}

static void *files_open(Pipe *p)
{
    Relay *r;

    if (files_fd < 0) {
        return NULL;
    }
    r = g_new0(Relay, 1);
    r->pipe = p;
    r->fd = files_fd;
    files_fd = -1;
    return r;
}

static void files_close(void *c)
{
    Relay *r = c;

    qemu_set_fd_handler(r->fd, NULL, NULL, NULL);
    close(r->fd);
    g_free(r);
}

static void files_ready(void *c)
{
    Relay *r = c;

    qemu_set_fd_handler(r->fd, NULL, NULL, NULL);
    pipe_wake(r->pipe);
}

/* The guest only sends single bytes, for which there is always room. */
static size_t files_send(void *c, const void *data, size_t size)
{
    if (send(((Relay *)c)->fd, data, size, MSG_NOSIGNAL) != size) {
        ((Relay *)c)->ended = true;
    }
    return size;
}

static size_t files_receive(void *c, void *data, size_t size)
{
    Relay *r = c;
    ssize_t n = r->ended ? 0 : RETRY_ON_EINTR(recv(r->fd, data, size, 0));

    if (n > 0) {
        return n;
    }
    if (n < 0 && errno == EAGAIN) {
        qemu_set_fd_handler(r->fd, files_ready, NULL, r);
    } else {
        r->ended = true;
    }
    return 0;
}

static unsigned files_poll(void *c)
{
    Relay *r = c;
    char next;

    if (r->ended) {
        return RENDER_CLOSED;
    }
    /* Its end can be "read" too. */
    return RENDER_WRITABLE | (recv(r->fd, &next, 1, MSG_PEEK) >= 0 || errno != EAGAIN ? RENDER_READABLE : 0);
}

/* ---- The modem: AT commands, without framing ---- */

static void *gsm_open(Pipe *p) { return modem_new(pipe_wake, p); }
static void gsm_close(void *c) { modem_free(c); }
static size_t gsm_send(void *c, const void *d, size_t n)
{
    modem_send(c, d, n);
    return n;
}
static size_t gsm_receive(void *c, void *d, size_t n) { return modem_receive(c, d, n); }
static unsigned gsm_poll(void *c) { return RENDER_WRITABLE | (modem_pending(c) ? RENDER_READABLE : 0); }

/* ---- Sound ---- */

static void *sound_open(Pipe *p) { return audio_new(pipe_wake, p); }
static void sound_close(void *c) { audio_free(c); }
static size_t sound_send(void *c, const void *d, size_t n) { return audio_send(c, d, n); }
static size_t sound_receive(void *c, void *d, size_t n) { return 0; }
static unsigned sound_poll(void *c) { return audio_room(c) ? RENDER_WRITABLE : 0; }

/* ---- The screen's rhythm ---- */

static void *beat_open(Pipe *p) { return vsync_new(pipe_wake, p); }
static void beat_close(void *c) { vsync_free(c); }
static size_t beat_send(void *c, const void *d, size_t n)
{
    vsync_send(c, d, n);
    return n;
}
static size_t beat_receive(void *c, void *d, size_t n) { return vsync_receive(c, d, n); }
static unsigned beat_poll(void *c) { return RENDER_WRITABLE | (vsync_pending(c) ? RENDER_READABLE : 0); }

static const Service services[] = {
    { "opengles", gl_open, gl_close, gl_send, gl_receive, gl_poll },
    { "qemud:boot-properties", props_open, props_close, props_send, props_receive, props_poll },
    { "lightemu-audio", sound_open, sound_close, sound_send, sound_receive, sound_poll },
    { "lightemu", app_open, app_close, app_send, props_receive, props_poll },
    { "lightemu-vsync", beat_open, beat_close, beat_send, beat_receive, beat_poll },
    { "lightemu-files", files_open, files_close, files_send, files_receive, files_poll },
    { "qemud:gsm", gsm_open, gsm_close, gsm_send, gsm_receive, gsm_poll },
};

/* ---- The device ---- */

static void pipe_irq(GoldfishPipe *s)
{
    GHashTableIter i;
    gpointer p;
    bool any = false;

    g_hash_table_iter_init(&i, s->pipes);
    while (!any && g_hash_table_iter_next(&i, NULL, &p)) {
        any = ((Pipe *)p)->signals;
    }
    qemu_set_irq(s->irq, any);
}

/* Tells the guest if what it sleeps for has come. */
static void pipe_check(Pipe *p)
{
    unsigned state = p->conn ? p->service->poll(p->conn) : 0, now = 0;

    if (state & RENDER_CLOSED) {
        now |= p->waiting ? WAKE_CLOSED | p->waiting : 0;
    }
    if (state & RENDER_READABLE) {
        now |= p->waiting & WAKE_READ;
    }
    if (state & RENDER_WRITABLE) {
        now |= p->waiting & WAKE_WRITE;
    }
    p->waiting &= ~now;
    p->signals |= now;
}

static void pipe_bh(void *opaque)
{
    GoldfishPipe *s = opaque;
    GHashTableIter i;
    gpointer v;

    g_hash_table_iter_init(&i, s->pipes);
    while (g_hash_table_iter_next(&i, NULL, &v)) {
        Pipe *p = v;

        if (qatomic_xchg(&p->poked, false)) {
            pipe_check(p);
        }
    }
    pipe_irq(s);
}

/* Takes in the service's name, and opens it once the name is complete. False if there is none such. */
static bool pipe_name(Pipe *p, const uint8_t **data, hwaddr *size)
{
    while (*size && !p->service) {
        char c = *(*data)++;

        --*size;
        if (p->name_length >= sizeof(p->name)) {
            return false;
        }
        p->name[p->name_length++] = c;
        if (c) {
            continue;
        }
        for (int i = 0; i < ARRAY_SIZE(services); i++) {
            if (g_str_has_prefix(p->name, "pipe:") && !strcmp(p->name + 5, services[i].name)) {
                p->service = &services[i];
                p->conn = p->service->open(p);
            }
        }
        if (!p->conn) {
            return false;
        }
    }
    return true;
}

static int pipe_transfer(Pipe *p, bool write)
{
    uint32_t parts = MIN(guest_load(p->page + PAGE_COUNT), MAX_PARTS), done = 0;

    for (uint32_t i = 0; i < parts; i++) {
        hwaddr at = guest_load(p->page + PAGE_ADDRESSES + i * 8) |
                    (hwaddr)guest_load(p->page + PAGE_ADDRESSES + i * 8 + 4) << 32;
        hwaddr left = guest_load(p->page + PAGE_SIZES + i * 4);

        while (left) {
            hwaddr length = left, moved = 0;
            uint8_t *data = address_space_map(&address_space_memory, at, &length, !write,
                                              MEMTXATTRS_UNSPECIFIED);

            if (!data) {
                goto end;
            }
            if (write) {
                const uint8_t *from = data;
                hwaddr rest = length;

                if (!p->service && !pipe_name(p, &from, &rest)) {
                    address_space_unmap(&address_space_memory, data, length, false, 0);
                    guest_store(p->page + PAGE_DONE, 0);
                    return FAIL_INVALID;
                }
                moved = from - data;
                if (rest) {
                    moved += p->service->send(p->conn, from, rest);
                }
            } else if (p->conn) {
                moved = p->service->receive(p->conn, data, length);
            }
            address_space_unmap(&address_space_memory, data, length, !write, write ? 0 : moved);
            done += moved;
            at += moved;
            left -= moved;
            if (moved < length) {
                goto end;
            }
        }
    }
end:
    guest_store(p->page + PAGE_DONE, done);
    if (done) {
        return done;
    }
    return p->conn && p->service->poll(p->conn) & RENDER_CLOSED ? FAIL_IO : FAIL_AGAIN;
}

static void pipe_free(gpointer v)
{
    Pipe *p = v;

    if (p->conn) {
        p->service->close(p->conn);
    }
    g_free(p);
}

static int pipe_command(GoldfishPipe *s, Pipe *p, uint32_t command)
{
    unsigned state;

    switch (command) {
    case OPEN:
        return 0;
    case CLOSE:
        g_hash_table_remove(s->pipes, GUINT_TO_POINTER(p->id));
        pipe_irq(s);
        return 0;
    case POLL:
        state = p->conn ? p->service->poll(p->conn) : RENDER_WRITABLE;
        return (state & RENDER_READABLE ? CAN_READ : 0) | (state & RENDER_WRITABLE ? CAN_WRITE : 0) |
               (state & RENDER_CLOSED ? HUNG_UP : 0);
    case WRITE:
    case READ:
        return pipe_transfer(p, command == WRITE);
    case WAKE_ON_WRITE:
    case WAKE_ON_READ:
        p->waiting |= command == WAKE_ON_READ ? WAKE_READ : WAKE_WRITE;
        pipe_check(p);
        pipe_irq(s);
        return 0;
    }
    return FAIL_INVALID;
}

static void pipe_run(GoldfishPipe *s, uint32_t id)
{
    Pipe *p = g_hash_table_lookup(s->pipes, GUINT_TO_POINTER(id));
    hwaddr page;
    uint32_t command;

    if (!p) {
        page = guest_load(s->open) | (hwaddr)guest_load(s->open + 4) << 32;
        if (guest_load(page + PAGE_COMMAND) != OPEN) {
            qemu_log_mask(LOG_GUEST_ERROR, "goldfish-pipe: pipe %u is not open\n", id);
            return;
        }
        p = g_new0(Pipe, 1);
        p->dev = s;
        p->id = id;
        p->page = page;
        g_hash_table_insert(s->pipes, GUINT_TO_POINTER(id), p);
    }
    page = p->page;
    command = guest_load(page + PAGE_COMMAND);
    guest_store(page + PAGE_STATUS, pipe_command(s, p, command));
}

/* Hands the guest its list of who to wake. */
static uint32_t pipe_signals(GoldfishPipe *s)
{
    GHashTableIter i;
    gpointer v;
    uint32_t n = 0;

    g_hash_table_iter_init(&i, s->pipes);
    while (n < s->signals_room && g_hash_table_iter_next(&i, NULL, &v)) {
        Pipe *p = v;

        if (p->signals) {
            guest_store(s->signals + n * 8, p->id);
            guest_store(s->signals + n * 8 + 4, p->signals);
            p->signals = 0;
            n++;
        }
    }
    pipe_irq(s);
    return n;
}

static uint64_t pipe_read(void *opaque, hwaddr at, unsigned size)
{
    switch (at) {
    case REG_VERSION: return 2;
    case REG_GET_SIGNALS: return pipe_signals(opaque);
    }
    return 0;
}

static void pipe_write(void *opaque, hwaddr at, uint64_t v, unsigned size)
{
    GoldfishPipe *s = opaque;

    switch (at) {
    case REG_COMMAND: pipe_run(s, v); break;
    case REG_SIGNALS_HIGH: s->signals = deposit64(s->signals, 32, 32, v); break;
    case REG_SIGNALS: s->signals = deposit64(s->signals, 0, 32, v); break;
    case REG_SIGNALS_ROOM: s->signals_room = v; break;
    case REG_OPEN_HIGH: s->open = deposit64(s->open, 32, 32, v); break;
    case REG_OPEN: s->open = deposit64(s->open, 0, 32, v); break;
    }
}

static const MemoryRegionOps pipe_ops = {
    .read = pipe_read,
    .write = pipe_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .impl.min_access_size = 4,
    .impl.max_access_size = 4,
};

static void pipe_reset(DeviceState *dev)
{
    GoldfishPipe *s = GOLDFISH_PIPE(dev);

    g_hash_table_remove_all(s->pipes);
    qemu_set_irq(s->irq, 0);
}

static void pipe_realize(DeviceState *dev, Error **errp)
{
    GoldfishPipe *s = GOLDFISH_PIPE(dev);

    memory_region_init_io(&s->io, OBJECT(dev), &pipe_ops, s, "goldfish-pipe", 0x2000);
    sysbus_init_mmio(SYS_BUS_DEVICE(dev), &s->io);
    sysbus_init_irq(SYS_BUS_DEVICE(dev), &s->irq);
    s->pipes = g_hash_table_new_full(NULL, NULL, NULL, pipe_free);
    s->bh = qemu_bh_new(pipe_bh, s);
}

static void pipe_class_init(ObjectClass *oc, const void *data)
{
    DEVICE_CLASS(oc)->realize = pipe_realize;
    DEVICE_CLASS(oc)->user_creatable = false;
    device_class_set_legacy_reset(DEVICE_CLASS(oc), pipe_reset);
}

static const TypeInfo pipe_types[] = {
    { .name = TYPE_GOLDFISH_PIPE, .parent = TYPE_SYS_BUS_DEVICE,
      .instance_size = sizeof(GoldfishPipe), .class_init = pipe_class_init },
};
DEFINE_TYPES(pipe_types)

/* The app may have its window before there is a renderer. */
static GMutex window_lock;
static struct ANativeWindow *early_window;

void pipe_set_window(struct ANativeWindow *window)
{
    vsync_seen(window);
    g_mutex_lock(&window_lock);
    if (render) {
        render->show(window);
    } else {
        if (early_window) {
            ANativeWindow_release(early_window);
        }
        if (window) {
            ANativeWindow_acquire(window);
        }
        early_window = window;
    }
    g_mutex_unlock(&window_lock);
}

bool pipe_start_gl(const char *library, uint32_t width, uint32_t height, Error **errp)
{
    const RenderHost host = { .width = width, .height = height, .post = frames_wanted() ? frames_post : NULL, .wake = pipe_wake };
#ifdef _WIN32
    const RenderApi *api = &lightemu_render; /* linked in */
#else
    void *lib = dlopen(library, RTLD_NOW);
    const RenderApi *api = lib ? dlsym(lib, "lightemu_render") : NULL;

    if (!api) {
        error_setg(errp, "cannot load the OpenGL ES renderer: %s", dlerror());
        return false;
    }
#endif
    if (api->start(&host) != 0) {
        error_setg(errp, "this device's OpenGL ES cannot be used");
        return false;
    }
    g_mutex_lock(&window_lock);
    qatomic_store_release(&render, api);
    if (early_window) {
        render->show(early_window);
        ANativeWindow_release(early_window);
        early_window = NULL;
    }
    g_mutex_unlock(&window_lock);
    return true;
}

int pipe_frames(void)
{
    return qatomic_load_acquire(&render) ? render->frames() : 0;
}
