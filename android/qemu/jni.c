/*
 * The methods of the Android app's class org.lightemu.Engine.
 * They may be called on any thread but `run`, which takes one over and does not return.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include <dlfcn.h>
#include <jni.h>
#include <sched.h>
#include <sys/resource.h>
#include <android/native_window_jni.h>
#include "qemu/main-loop.h"
#include "qemu/thread.h"
#include "qemu/timer.h"
#include "hw/core/cpu.h"
#include "app.h"
#include "audio.h"
#include "modem.h"

#define EXPORT __attribute__((visibility("default")))
#define ENGINE(ret, name) EXPORT JNIEXPORT ret JNICALL Java_org_lightemu_Engine_##name

/* For strings of digits: Java's own spelling of UTF-8 does not matter there. */
static void with_digits(JNIEnv *env, jstring s, void (*what)(const char *))
{
    const char *digits = (*env)->GetStringUTFChars(env, s, NULL);

    if (digits) {
        what(digits);
        (*env)->ReleaseStringUTFChars(env, s, digits);
    }
}

ENGINE(void, touch)(JNIEnv *env, jclass c, jintArray fingers) /* id, x and y of each */
{
    int n = MIN((*env)->GetArrayLength(env, fingers) / 3, MAX_FINGERS);
    Finger f[MAX_FINGERS];

    (*env)->GetIntArrayRegion(env, fingers, 0, n * 3, (jint *)f);
    app_touch(f, n);
}
ENGINE(void, key)(JNIEnv *env, jclass c, jint code, jboolean down) { app_key(code, down); }
ENGINE(void, running)(JNIEnv *env, jclass c, jboolean on) { app_running(on); }
ENGINE(void, off)(JNIEnv *env, jclass c) { app_off(); }
ENGINE(void, call)(JNIEnv *env, jclass c, jstring number) { with_digits(env, number, app_call); }
ENGINE(void, hangUp)(JNIEnv *env, jclass c) { app_hang_up(); }
ENGINE(void, text)(JNIEnv *env, jclass c, jstring pdu) { with_digits(env, pdu, app_text); }
ENGINE(jint, modem)(JNIEnv *env, jclass c) { return modem_state(); }
ENGINE(void, answer)(JNIEnv *env, jclass c) { app_answer(); }
ENGINE(void, sent)(JNIEnv *env, jclass c, jboolean ok) { app_sent(ok); }
ENGINE(jstring, listen)(JNIEnv *env, jclass c)
{
    char *what = app_listen();
    jstring s = (*env)->NewStringUTF(env, what);

    g_free(what);
    return s;
}
ENGINE(void, files)(JNIEnv *env, jclass c, jint fd)
{
    if (!app_files(fd)) {
        close(fd);
    }
}
ENGINE(jboolean, sounds)(JNIEnv *env, jclass c) { return audio_sounds(); }
ENGINE(void, askMusic)(JNIEnv *env, jclass c) { app_ask_music(); }
ENGINE(jint, music)(JNIEnv *env, jclass c) { return pipe_music(); }
ENGINE(void, wake)(JNIEnv *env, jclass c) { app_wake(); }
ENGINE(jint, frames)(JNIEnv *env, jclass c) { return pipe_frames(); }

/* When this returns, the engine no longer draws on the surface it had before. */
ENGINE(void, surface)(JNIEnv *env, jclass c, jobject surface)
{
    ANativeWindow *w = surface ? ANativeWindow_fromSurface(env, surface) : NULL;

    pipe_set_window(w);
    if (w) {
        ANativeWindow_release(w); /* the renderer has its own reference */
    }
}

/*
 * Two emulated cores do best on the phone's fastest ones, and at least two of those. The
 * threads that this one starts stay there too.
 */
static void take_fast_cores(void)
{
    /* As Android's own drawing threads. */
    setpriority(PRIO_PROCESS, 0, -10);

    long speed[CPU_SETSIZE] = { 0 }, best;
    int n = MIN(sysconf(_SC_NPROCESSORS_CONF), CPU_SETSIZE), taken = 0;
    cpu_set_t set;

    CPU_ZERO(&set);
    for (int i = 0; i < n; i++) {
        g_autofree char *path = g_strdup_printf("/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", i);
        g_autofree char *text = NULL;

        if (!g_file_get_contents(path, &text, NULL, NULL)) {
            return; /* leave it to the system */
        }
        speed[i] = strtol(text, NULL, 10);
    }
    while (taken < 2 && taken < n) {
        best = 0;
        for (int i = 0; i < n; i++) {
            best = MAX(best, speed[i]);
        }
        for (int i = 0; i < n; i++) {
            if (speed[i] == best) {
                CPU_SET(i, &set);
                speed[i] = -1;
                taken++;
            }
        }
    }
    if (sched_setaffinity(0, sizeof(set), &set) != 0) {
        fprintf(stderr, "cannot choose cores: %s\n", strerror(errno));
    }
}

/*
 * Clock speed. The phone sees two threads that often wait for something, and slows their cores down, although the T399 is
 * late. Since Android 13 an app can say so: as if there were work to do for each picture, and it took too long. That is
 * said while an emulated core is busy for more than half of the time. The clock of this timer stands still when the T399
 * does.
 */
#define PICTURE 16666667 /* ns */
#define LOOK_EVERY 50    /* ms */

typedef struct APerformanceHintManager Manager;
typedef struct APerformanceHintSession Session;

static struct {
    QEMUTimer *timer;
    Session *session;
    int (*report)(Session *, int64_t);
    int64_t at, used[8];
} speed;

static void speed_look(void *opaque)
{
    int64_t now = g_get_monotonic_time() * 1000, most = 0, took = now - speed.at;
    CPUState *cpu;

    CPU_FOREACH(cpu) {
        clockid_t clock;
        struct timespec t;

        if (cpu->cpu_index < ARRAY_SIZE(speed.used) && pthread_getcpuclockid(cpu->thread->thread, &clock) == 0 &&
            clock_gettime(clock, &t) == 0) {
            int64_t used = t.tv_sec * NANOSECONDS_PER_SECOND + t.tv_nsec;

            most = MAX(most, used - speed.used[cpu->cpu_index]);
            speed.used[cpu->cpu_index] = used;
        }
    }
    speed.at = now;
    if (took > 0 && most > took / 2) {
        speed.report(speed.session, PICTURE + PICTURE * MIN(most, took) / took);
    }
    timer_mod(speed.timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) + LOOK_EVERY);
}

void platform_started(void)
{
    void *lib = dlopen("libandroid.so", RTLD_NOW);
    Manager *(*manager)(void) = lib ? dlsym(lib, "APerformanceHint_getManager") : NULL;
    Session *(*create)(Manager *, const int32_t *, size_t, int64_t) = lib ? dlsym(lib, "APerformanceHint_createSession") : NULL;
    int32_t threads[ARRAY_SIZE(speed.used)];
    int n = 0;
    CPUState *cpu;

    speed.report = lib ? dlsym(lib, "APerformanceHint_reportActualWorkDuration") : NULL;
    CPU_FOREACH(cpu) {
        if (n < ARRAY_SIZE(threads)) {
            threads[n++] = cpu->thread_id;
        }
    }
    if (manager && create && speed.report) {
        Manager *m = manager();

        speed.session = m ? create(m, threads, n, PICTURE) : NULL;
    }
    fprintf(stderr, "speed: %d cores, %s\n", n, speed.session ? "asks the phone" : "cannot ask the phone");
    if (speed.session) {
        speed.timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, speed_look, NULL);
        speed_look(NULL);
    }
}

ENGINE(void, run)(JNIEnv *env, jclass c, jobjectArray args, jstring log)
{
    int argc = (*env)->GetArrayLength(env, args), fd;
    char **argv = g_new0(char *, argc + 1);
    const char *path = (*env)->GetStringUTFChars(env, log, NULL);

    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        dup2(fd, STDOUT_FILENO);
        dup2(fd, STDERR_FILENO);
        close(fd);
        setvbuf(stderr, NULL, _IOLBF, 0);
    }
    for (int i = 0; i < argc; i++) {
        jstring s = (*env)->GetObjectArrayElement(env, args, i);

        argv[i] = g_strdup((*env)->GetStringUTFChars(env, s, NULL));
    }
    take_fast_cores();
    lightemu_run(argc, argv);
    fprintf(stderr, "off\n"); /* tells the app that all went well */
    fflush(NULL);
    _exit(0); /* Android's own threads do not expect exit() */
}
