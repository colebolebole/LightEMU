/*
 * hwcomposer.ranchu.so: the rhythm in which the T399 draws, and the right colours for its logo.
 *
 * Without such a driver, Android's SurfaceFlinger sleeps from frame to frame. The emulator's kernel can only sleep for
 * steps of 10 ms, so that 60 frames a second came 20, 20 and 10 ms after each other, and many were late. This one takes
 * the rhythm from the pipe "lightemu-vsync" (android/qemu/vsync.c), which has it from the phone's own screen. All layers
 * are still drawn with OpenGL ES.
 *
 * Where there is no such pipe this driver does not open, and Android does what it did before.
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

/* Android 4.2's hardware/hardware.h and hardware/hwcomposer.h, version 1.0, as far as used here */
struct device;
struct methods { int (*open)(const void *module, const char *id, struct device **); };
struct module {
    uint32_t tag;
    uint16_t version, hal_version;
    const char *id, *name, *author;
    const struct methods *methods;
    void *dso;
    uint32_t reserved[25];
};
struct procs {
    void (*invalidate)(const struct procs *);
    void (*vsync)(const struct procs *, int display, int64_t time);
};
struct contents { int retire_fence; void *display, *surface; uint32_t flags; size_t layers; };
struct device {
    uint32_t tag, version;
    const struct module *module;
    uint32_t reserved[12];
    int (*close)(struct device *);
    int (*prepare)(struct device *, size_t, struct contents **);
    int (*set)(struct device *, size_t, struct contents **);
    int (*event_control)(struct device *, int display, int event, int on);
    int (*blank)(struct device *, int display, int blank);
    int (*query)(struct device *, int what, int *value);
    void (*register_procs)(struct device *, const struct procs *);
    void *dump, *get_configs, *get_attributes, *more[4];
};
_Static_assert(offsetof(struct device, set) == 0x44 && offsetof(struct device, register_procs) == 0x54, "as SurfaceFlinger has it");

static unsigned (*swap_buffers)(void *, void *);
static int channel = -1;

static void *beat(void *of) {
    const struct procs *p = of;
    char c;
    setpriority(PRIO_PROCESS, 0, -9);
    for (;;) {
        struct timespec t;
        if (read(channel, &c, 1) != 1) { /* not while the emulator runs */
            usleep(16667);
        }
        clock_gettime(CLOCK_MONOTONIC, &t);
        p->vsync(p, 0, t.tv_sec * 1000000000ll + t.tv_nsec);
    }
    return 0;
}

/* All layers stay as they come: for OpenGL ES. */
static int prepare(struct device *d, size_t n, struct contents **c) { return 0; }

static int set(struct device *d, size_t n, struct contents **c) {
    if (!n || !c || !c[0] || !c[0]->surface) return 0;
    return swap_buffers(c[0]->display, c[0]->surface) ? 0 : -1;
}

static int event_control(struct device *d, int display, int event, int on) {
    char c = on ? '1' : '0';
    return event == 0 && write(channel, &c, 1) == 1 ? 0 : -22;
}

static int blank(struct device *d, int display, int blank) { return 0; }
static int query(struct device *d, int what, int *value) { return -22; }

/*
 * Samsung's SurfaceFlinger waits for the service that comes with Samsung's own driver. It is in a library that
 * SurfaceFlinger has loaded, and only notes things in that driver's memory, for which this is a blank stand-in. At one
 * place there it finds the functions that ask for a new picture.
 */
static void start_samsungs_service(const struct procs *p) {
    static uint32_t blank_driver[1024];
    void *lib = dlopen("libExynosHWCService.so", RTLD_NOW);
    void *(*get)(void) = lib ? dlsym(lib, "_ZN7android16ExynosHWCService19getExynosHWCServiceEv") : 0;
    void (*set_driver)(void *, void *) = lib ? dlsym(lib, "_ZN7android16ExynosHWCService15setExynosHWCCtxEP31exynos4_hwc_composer_device_1_t") : 0;
    if (!get || !set_driver) return;
    blank_driver[0xc4 / 4] = (uintptr_t)p;
    set_driver(get(), blank_driver);
}

static void register_procs(struct device *d, const struct procs *p) {
    pthread_t t;
    start_samsungs_service(p);
    pthread_create(&t, 0, beat, (void *)p);
}

/*
 * Google's gralloc.ranchu.so, which hands out memory for pictures, takes blue-green-red ones for red-green-blue. Samsung's
 * startup animation draws such a one, so that the magenta of T-Mobile's logo came out purple. All such memory comes from
 * SurfaceFlinger, where this driver runs, before it first asks for any. So put the right name into what is handed out.
 */
enum { BGRA_8888 = 5, GL_RGBA = 0x1908, GL_BGRA = 0x80e1, GL_UNSIGNED_BYTE = 0x1401 };

struct handle { int version, fds, ints, data[]; };
struct allocator {
    uint32_t common[16];
    int (*alloc)(struct allocator *, int w, int h, int format, int usage, struct handle **, int *stride);
};
static const struct methods *google;
static int (*google_alloc)(struct allocator *, int, int, int, int, struct handle **, int *);

static int alloc(struct allocator *a, int w, int h, int format, int usage, struct handle **out, int *stride) {
    int r = google_alloc(a, w, h, format, usage, out, stride);
    if (r == 0 && format == BGRA_8888) {
        struct handle *n = *out;
        for (int i = n->fds; i + 1 < n->fds + n->ints; i++) {
            if (n->data[i] == GL_RGBA && n->data[i + 1] == GL_UNSIGNED_BYTE) {
                n->data[i] = GL_BGRA;
                break;
            }
        }
    }
    return r;
}

static int open_allocator(const void *module, const char *id, struct device **out) {
    int r = google->open(module, id, out);
    if (r == 0 && id[0] == 'g' && id[1] == 'p' && id[2] == 'u') { /* gpu0. The other one, fb0, is the screen */
        struct allocator *a = (struct allocator *)*out;
        google_alloc = a->alloc;
        a->alloc = alloc;
    }
    return r;
}

static void name_colours(void) {
    static const struct methods ours = { open_allocator };
    void *lib = dlopen("libhardware.so", RTLD_NOW);
    int (*get)(const char *, struct module **) = lib ? dlsym(lib, "hw_get_module") : 0;
    struct module *m;
    if (get && get("gralloc", &m) == 0 && m->methods != &ours) {
        google = m->methods;
        m->methods = &ours;
    }
}

static int close_device(struct device *d) { return 0; }

static int open_device(const void *module, const char *id, struct device **out) {
    static const char service[] = "pipe:lightemu-vsync";
    static struct device d;
    void *egl = dlopen("libEGL.so", RTLD_NOW);
    char yes = 0;
    if (egl) *(void **)&swap_buffers = dlsym(egl, "eglSwapBuffers");
    if (!swap_buffers) return -22;
    channel = open("/dev/qemu_pipe", O_RDWR);
    if (channel < 0) return -19;
    /* It greets, which no other emulator does. */
    if (write(channel, service, sizeof(service)) != sizeof(service) || read(channel, &yes, 1) != 1 || yes != '!') {
        close(channel);
        return -19;
    }
    name_colours();
    d.tag = 0x48574454; /* HWDT */
    d.version = 0x01000001;
    d.module = module;
    d.close = close_device;
    d.prepare = prepare;
    d.set = set;
    d.event_control = event_control;
    d.blank = blank;
    d.query = query;
    d.register_procs = register_procs;
    *out = &d;
    return 0;
}

static const struct methods methods = { open_device };
__attribute__((visibility("default"))) struct module HMI = {
    0x48574D54 /* HWMT */, 1, 0, "hwcomposer", "LightEMU screen rhythm", "LightEMU", &methods,
};
