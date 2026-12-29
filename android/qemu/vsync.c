/*
 * The rhythm of this device's screen, for guest/hwcomposer.c in the T399.
 *
 * The guest writes '1' to have it and '0' to have it no more, and reads one byte for each time to draw, about
 * 60 times a second: also from screens that are faster. A beat that it has not read when the next one comes is lost.
 * The first byte is a greeting.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _WIN32_WINNT 0x0A00 /* for the timer; Android does not care */
#include "qemu/osdep.h"
#ifdef _WIN32
#include <math.h>
#include <dwmapi.h>
#else
#include <android/choreographer.h>
#include <android/looper.h>
#include <sys/resource.h>
#endif
#include "qemu/thread.h"
#include "system/runstate.h"
#include "vsync.h"

#define SHORTEST 10000000 /* ns between two beats: a screen with 90 pictures a second gives them all, one with 120 half */

struct Vsync {
    void (*wake)(void *);
    void *owner;
    QemuThread thread;
    QemuMutex lock;
    QemuCond changed;
    bool on, closed, greeting;
    int beats;          /* that can be read */
    int64_t last;       /* time of the last one */
    bool asked;         /* the screen will call; only for the thread */
};

static bool unseen;

void vsync_seen(bool seen)
{
    qatomic_set(&unseen, !seen);
}

static void beat(int64_t time, void *opaque)
{
    Vsync *v = opaque;

    v->asked = false;
    qemu_mutex_lock(&v->lock);
    if (v->on && !v->closed && time - v->last >= SHORTEST) {
        v->last = time;
        v->beats = 1;
        v->wake(v->owner);
    }
    qemu_mutex_unlock(&v->lock);
}

#ifdef _WIN32

/*
 * Sleeps until the next beat. On a screen that shows 60 pictures a second they are the screen's. For all others a clock
 * gives 60, so that the T399's games keep their speed. That also holds for 120 or 180: a picture is then hardly ever a
 * little early or late, while Windows' own signal comes too late more often when the PC is busy.
 */
static void next_beat(HANDLE timer, int64_t *due)
{
    static const double wanted = 1e9 / 60;
    DWM_TIMING_INFO t = { .cbSize = sizeof(t) };
    int64_t now = g_get_monotonic_time() * 1000;
    LARGE_INTEGER wait;

    if (SUCCEEDED(DwmGetCompositionTimingInfo(NULL, &t)) && t.rateRefresh.uiDenominator &&
        fabs((double)t.rateRefresh.uiNumerator / t.rateRefresh.uiDenominator - 60) < 1.5 && SUCCEEDED(DwmFlush())) {
        return;
    }
    *due += wanted;
    if (*due < now || *due > now + 2 * wanted) { /* it was off, or the PC asleep */
        *due = now + wanted;
    }
    wait.QuadPart = -(*due - now) / 100;
    if (timer && SetWaitableTimer(timer, &wait, 0, NULL, NULL, FALSE)) {
        WaitForSingleObject(timer, 100);
    } else {
        Sleep(16);
    }
}

static void *vsync_run(void *opaque)
{
    Vsync *v = opaque;
    HANDLE timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    int64_t due = 0;

    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    for (;;) {
        bool rest, closed;

        qemu_mutex_lock(&v->lock);
        while (!v->on && !v->closed) {
            qemu_cond_wait(&v->changed, &v->lock);
        }
        closed = v->closed;
        rest = !runstate_is_running();
        if (rest && !closed) {
            qemu_cond_timedwait(&v->changed, &v->lock, 100);
        }
        qemu_mutex_unlock(&v->lock);
        if (closed) {
            break;
        }
        if (!rest) {
            next_beat(timer, &due);
            beat(g_get_monotonic_time() * 1000, v);
        }
    }
    if (timer) {
        CloseHandle(timer);
    }
    return NULL;
}

#else

static void *vsync_run(void *opaque)
{
    Vsync *v = opaque;
    ALooper *looper = ALooper_prepare(0);
    AChoreographer *screen = AChoreographer_getInstance();

    setpriority(PRIO_PROCESS, 0, -10);
    for (;;) {
        bool rest, asked = v->asked;

        qemu_mutex_lock(&v->lock);
        while (!v->on && !v->closed) {
            qemu_cond_wait(&v->changed, &v->lock);
        }
        if (v->closed) {
            qemu_mutex_unlock(&v->lock);
            break;
        }
        rest = !runstate_is_running(); /* the app is not in front */
        if (rest) {
            qemu_cond_timedwait(&v->changed, &v->lock, 100);
        }
        qemu_mutex_unlock(&v->lock);
        if (rest) {
            continue;
        }
        if (qatomic_read(&unseen)) { /* it plays music behind another app: hardly draw, to save power */
            for (int i = 0; i < 10 && qatomic_read(&unseen); i++) {
                g_usleep(50000);
            }
            beat(g_get_monotonic_time() * 1000, v);
            v->asked = asked; /* the screen's call may still come */
            continue;
        }
        if (screen && !v->asked) {
            AChoreographer_postFrameCallback64(screen, beat, v);
            v->asked = true;
        }
        if (!screen || ALooper_pollOnce(100, NULL, NULL, NULL) == ALOOPER_POLL_TIMEOUT) {
            if (!screen) {
                g_usleep(16667);
            }
            beat(g_get_monotonic_time() * 1000, v); /* a dark screen has no rhythm */
            v->asked = screen;
        }
    }
    if (v->asked) { /* the call would come to memory that is gone */
        ALooper_pollOnce(200, NULL, NULL, NULL);
    }
    (void)looper;
    return NULL;
}

#endif

Vsync *vsync_new(void (*wake)(void *), void *owner)
{
    Vsync *v = g_new0(Vsync, 1);

    v->wake = wake;
    v->owner = owner;
    v->greeting = true;
    qemu_mutex_init(&v->lock);
    qemu_cond_init(&v->changed);
    qemu_thread_create(&v->thread, "vsync", vsync_run, v, QEMU_THREAD_JOINABLE);
    return v;
}

void vsync_free(Vsync *v)
{
    qemu_mutex_lock(&v->lock);
    v->closed = true;
    qemu_cond_signal(&v->changed);
    qemu_mutex_unlock(&v->lock);
    qemu_thread_join(&v->thread);
    qemu_cond_destroy(&v->changed);
    qemu_mutex_destroy(&v->lock);
    g_free(v);
}

void vsync_send(Vsync *v, const uint8_t *data, size_t size)
{
    if (size) {
        qemu_mutex_lock(&v->lock);
        v->on = data[size - 1] == '1';
        if (!v->on) {
            v->beats = 0;
        }
        qemu_cond_signal(&v->changed);
        qemu_mutex_unlock(&v->lock);
    }
}

size_t vsync_receive(Vsync *v, uint8_t *data, size_t size)
{
    size_t n = 0;

    qemu_mutex_lock(&v->lock);
    if (size && (v->greeting || v->beats)) {
        data[0] = v->greeting ? '!' : '.';
        if (v->greeting) {
            v->greeting = false;
        } else {
            v->beats = 0;
        }
        n = 1;
    }
    qemu_mutex_unlock(&v->lock);
    return n;
}

bool vsync_pending(Vsync *v)
{
    bool yes;

    qemu_mutex_lock(&v->lock);
    yes = v->greeting || v->beats;
    qemu_mutex_unlock(&v->lock);
    return yes;
}
