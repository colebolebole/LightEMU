/*
 * audio.primary.ranchu.so: the T399's sound, for an emulator whose kernel has no sound driver.
 *
 * Samsung's silent stand-in, audio.primary.default.so, does all but one thing: what Android plays goes to the
 * pipe "lightemu-audio" (android/qemu/audio.c). Going through Samsung's keeps the fields that Samsung added to
 * Android's structures right. Without that pipe all stays silent.
 *
 * Built against Android 5's C library but runs on 4.2, so it uses little of it.
 */
#include <dlfcn.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <unistd.h>

/* Android 4.2's hardware/hardware.h and hardware/audio.h, as far as used here */
struct module;
struct device;
struct methods { int (*open)(const struct module *, const char *id, struct device **); };
struct module {
    uint32_t tag;
    uint16_t version, hal_version;
    const char *id, *name, *author;
    const struct methods *methods;
    void *dso;
    uint32_t reserved[25];
};

struct stream {
    uint32_t (*get_sample_rate)(const struct stream *);
    void *set_sample_rate, *get_buffer_size, *get_channels, *get_format, *set_format, *standby, *dump, *get_device,
        *set_device, *set_parameters, *get_parameters, *add_effect, *remove_effect;
    uint32_t (*get_latency)(const struct stream *);
    void *set_volume;
    int (*write)(struct stream *, const void *, size_t);
};

struct device {
    uint32_t common[16];
    void *get_supported_devices, *init_check, *set_voice_volume, *set_master_volume, *get_master_volume, *set_mode,
        *set_mic_mute, *get_mic_mute, *set_parameters, *get_parameters, *get_input_buffer_size;
    int (*open_output)(struct device *, int handle, uint32_t devices, int flags, void *config, struct stream **);
};

_Static_assert(sizeof(struct module) == 128 && offsetof(struct stream, write) == 0x40 &&
               offsetof(struct device, open_output) == 0x6c, "not as in Android 4.2");

static int (*open_output)(struct device *, int, uint32_t, int, void *, struct stream **);
static int (*silent_write)(struct stream *, const void *, size_t);
static int pipe_fd = -2; /* not tried yet; -1: there is none */

static int play(struct stream *s, const void *data, size_t size)
{
    static const char name[] = "pipe:lightemu-audio";
    size_t done = 0;

    if (pipe_fd == -2) {
        pipe_fd = open("/dev/qemu_pipe", O_RDWR);
        if (pipe_fd >= 0 && write(pipe_fd, name, sizeof(name)) != sizeof(name)) {
            close(pipe_fd);
            pipe_fd = -1;
        }
    }
    /* The pipe takes no more than what is to be played soon, so this waits as real hardware does. */
    while (pipe_fd >= 0 && done < size) {
        ssize_t n = write(pipe_fd, (const char *)data + done, size - done);

        if (n <= 0) {
            return silent_write(s, data, size);
        }
        done += n;
    }
    return pipe_fd >= 0 ? (int)size : silent_write(s, data, size);
}

static uint32_t latency(const struct stream *s)
{
    return 100;
}

static int open_ours(struct device *d, int handle, uint32_t devices, int flags, void *config, struct stream **out)
{
    int r = open_output(d, handle, devices, flags, config, out);

    if (r == 0) {
        silent_write = (*out)->write;
        (*out)->write = play;
        (*out)->get_latency = latency;
    }
    return r;
}

static int open_module(const struct module *m, const char *id, struct device **out)
{
    void *lib = dlopen("/system/lib/hw/audio.primary.default.so", RTLD_NOW);
    const struct module *samsung = lib ? dlsym(lib, "HMI") : NULL;
    int r = samsung ? samsung->methods->open(samsung, id, out) : -22;

    if (r == 0) {
        open_output = (*out)->open_output;
        (*out)->open_output = open_ours;
    }
    return r;
}

static const struct methods methods = { open_module };

__attribute__((visibility("default"))) struct module HMI = {
    .tag = 'H' << 24 | 'W' << 16 | 'M' << 8 | 'T',
    .version = 1,
    .hal_version = 0x100,
    .id = "audio",
    .name = "LightEMU sound",
    .author = "LightEMU",
    .methods = &methods,
};
