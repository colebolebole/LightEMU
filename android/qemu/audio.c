/*
 * Plays what the T399 plays, through audio-android.c or windows/engine/wasapi.c.
 *
 * The guest (guest/audio.c) sends sound as fast as we take it, and we take little more than is to be
 * played soon: that keeps the guest at the right speed. A sound starts once `target` bytes are there.
 * If the guest then falls behind, the target grows, for a longer delay but fewer gaps.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/lockable.h"
#include "qemu/thread.h"
#include "audio.h"

#define RATE AUDIO_RATE
#define FRAME 4                 /* bytes */
#define MS(n) ((size_t)(n) * RATE / 1000 * FRAME)
#define RING 65536              /* a power of 2 */
#define TARGET_MIN MS(60)
#define TARGET_MAX MS(200)
#define TARGET_STEP MS(20)
#define PAUSE MS(300)           /* silence this short was a gap, not an end */
#define IDLE MS(3000)           /* silence this long gives the output back, to save power */

QEMU_BUILD_BUG_ON(TARGET_MAX + MS(50) > RING);

struct Audio {
    void (*wake)(void *);
    void *owner;
    QemuThread thread;
    QemuMutex lock;             /* never held for long: the player takes it too */
    QemuCond cond;
    uint8_t ring[RING];
    size_t in, out;             /* in bytes since the start */
    size_t target;
    size_t silent;              /* played since the last sound */
    bool started;               /* the sound that is being played has reached its target */
    FILE *record;               /* LIGHTEMU_SOUND=<file> records all that is played, gaps included */
    bool playing, broken, quit; /* the output: is open, has gone (headphones, say), is to end */
};

static bool sounds;

bool audio_sounds(void)
{
    return qatomic_read(&sounds);
}

/* With the lock held: fills `to`, and says whether the guest is to be told that there is room. */
static bool take(Audio *a, uint8_t *to, size_t size)
{
    size_t have = a->in - a->out, n = 0;
    bool was_full = have >= a->target;

    if (have >= a->target) {
        a->started = true;
    }
    if (a->started) {
        n = MIN(size, have);
        for (size_t done = 0; done < n;) {
            size_t at = (a->out + done) % RING, part = MIN(n - done, RING - at);

            if (to) {
                memcpy(to + done, a->ring + at, part);
            }
            done += part;
        }
        a->out += n;
        a->silent = 0;
        a->started = n == size;
    }
    if (to) {
        memset(to + n, 0, size - n);
    }
    /* A short sound never reaches the target: play it when no more comes. */
    if (!a->started && a->in != a->out && a->silent >= a->target) {
        a->started = true;
    }
    a->silent += size - n;
    return was_full && n;
}

static void play(void *opaque, void *data, int frames)
{
    Audio *a = opaque;
    bool room;

    qemu_mutex_lock(&a->lock);
    room = take(a, data, (size_t)frames * FRAME);
    if (a->silent > IDLE) {
        qemu_cond_signal(&a->cond);
    }
    qemu_mutex_unlock(&a->lock);
    if (a->record) {
        fwrite(data, FRAME, frames, a->record);
        fflush(a->record);
    }
    if (room) {
        a->wake(a->owner);
    }
}

static void gone(void *opaque)
{
    Audio *a = opaque;

    QEMU_LOCK_GUARD(&a->lock);
    a->broken = true;
    qemu_cond_signal(&a->cond);
}

/* Opens the output when there is sound and closes it when there has been none for a while. */
static void *work(void *opaque)
{
    Audio *a = opaque;
    Output *s = NULL;

    output_thread();
    qemu_mutex_lock(&a->lock);
    while (!a->quit) {
        if (s && (a->broken || a->silent > IDLE)) {
            a->playing = a->broken = false;
            qatomic_set(&sounds, false);
            qemu_mutex_unlock(&a->lock);
            output_close(s); /* waits for `play` */
            s = NULL;
            qemu_mutex_lock(&a->lock);
        } else if (!s && a->in != a->out) {
            a->silent = 0;
            a->started = false;
            qemu_mutex_unlock(&a->lock);
            s = output_open(play, gone, a);
            qemu_mutex_lock(&a->lock);
            a->playing = s;
            qatomic_set(&sounds, a->playing);
            if (!s) {
                /* Take the sound at the right speed all the same, or the guest would wait for ever. */
                for (int i = 0; i < 100 && !a->quit; i++) {
                    bool room = take(a, NULL, MS(20));

                    qemu_mutex_unlock(&a->lock);
                    if (room) {
                        a->wake(a->owner);
                    }
                    g_usleep(20000);
                    qemu_mutex_lock(&a->lock);
                }
            }
        } else {
            qemu_cond_wait(&a->cond, &a->lock);
        }
    }
    qatomic_set(&sounds, false);
    qemu_mutex_unlock(&a->lock);
    if (s) {
        output_close(s);
    }
    return NULL;
}

size_t audio_send(Audio *a, const uint8_t *data, size_t size)
{
    size_t have, n;

    QEMU_LOCK_GUARD(&a->lock);
    have = a->in - a->out;
    if (!have && !a->started && a->silent && a->silent < PAUSE && a->in && a->playing) {
        a->target = MIN(a->target + TARGET_STEP, TARGET_MAX);
    }
    n = have < a->target ? MIN(size, a->target + MS(24) - have) : 0;
    n -= n % FRAME;
    for (size_t done = 0; done < n;) {
        size_t at = (a->in + done) % RING, part = MIN(n - done, RING - at);

        memcpy(a->ring + at, data + done, part);
        done += part;
    }
    a->in += n;
    if (!a->playing) {
        qemu_cond_signal(&a->cond);
    }
    return n;
}

bool audio_room(Audio *a)
{
    QEMU_LOCK_GUARD(&a->lock);
    return a->in - a->out < a->target;
}

Audio *audio_new(void (*wake)(void *), void *owner)
{
    Audio *a = g_new0(Audio, 1);

    a->wake = wake;
    a->owner = owner;
    a->target = TARGET_MIN;
    if (getenv("LIGHTEMU_SOUND")) {
        a->record = fopen(getenv("LIGHTEMU_SOUND"), "wb");
    }
    qemu_mutex_init(&a->lock);
    qemu_cond_init(&a->cond);
    qemu_thread_create(&a->thread, "audio", work, a, QEMU_THREAD_JOINABLE);
    return a;
}

void audio_free(Audio *a)
{
    qemu_mutex_lock(&a->lock);
    a->quit = true;
    qemu_cond_signal(&a->cond);
    qemu_mutex_unlock(&a->lock);
    qemu_thread_join(&a->thread);
    if (a->record) {
        fclose(a->record);
    }
    qemu_cond_destroy(&a->cond);
    qemu_mutex_destroy(&a->lock);
    g_free(a);
}
