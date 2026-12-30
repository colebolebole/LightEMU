/*
 * QEMU as a part of an app: what the app asks for, on any thread, is done here on QEMU's own.
 * jni.c has the Android app's side of it, and windows/engine/win.c the Windows program's.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/main-loop.h"
#include "qemu/lockable.h"
#include "qemu/thread.h"
#include "system/runstate.h"
#include "system/system.h"
#include "app.h"
#include "modem.h"

/* What the app asks for, in order. QEMU's own thread does it. */
typedef struct {
    enum { DO_TOUCH, DO_KEY, DO_RUN, DO_OFF, DO_CALL, DO_HANG_UP, DO_TEXT, DO_FILES, DO_ASK_MUSIC, DO_WAKE, DO_ANSWER,
           DO_SENT } what;
    int a, b, c;
    char *text; /* or fingers, or NULL */
} Request;

static QemuMutex lock;
static GQueue requests = G_QUEUE_INIT;
static QEMUBH *bh;

/* What the app is to hear, in order. This lock exists before QEMU runs, as the app may listen that early. */
static GMutex told_lock;
static GCond told_more;
static GQueue told = G_QUEUE_INIT;
static bool listening;

static void serve(void *opaque)
{
    for (;;) {
        g_autofree Request *r = NULL;
        g_autofree char *text = NULL;

        WITH_QEMU_LOCK_GUARD(&lock) {
            r = g_queue_pop_head(&requests);
        }
        if (!r) {
            return;
        }
        text = r->text;
        switch (r->what) {
        case DO_TOUCH:
            goldfish_touch((const Finger *)text, r->a);
            break;
        case DO_KEY:
            goldfish_key(r->a, r->b);
            break;
        case DO_RUN:
            if (r->a && !runstate_is_running()) {
                g_autofree char *now = g_strdup_printf("time %" PRId64 "\n",
                                                       g_get_real_time() / G_USEC_PER_SEC);
                vm_start();
                pipe_tell_guest(now); /* its clock stood still */
            } else if (!r->a && runstate_is_running()) {
                vm_stop(RUN_STATE_PAUSED);
            }
            break;
        case DO_OFF:
            if (!runstate_is_running()) {
                vm_start();
            }
            if (!pipe_tell_guest("off\n")) { /* not far enough to listen */
                qemu_system_shutdown_request(SHUTDOWN_CAUSE_HOST_UI);
            }
            break;
        case DO_CALL:
            modem_call(text);
            break;
        case DO_HANG_UP:
            modem_hang_up();
            break;
        case DO_TEXT:
            modem_text(text);
            break;
        case DO_FILES:
            pipe_files(r->a);
            break;
        case DO_ASK_MUSIC:
            pipe_ask_music();
            break;
        case DO_WAKE:
            pipe_tell_guest("wake\n");
            break;
        case DO_ANSWER:
            modem_answer();
            break;
        case DO_SENT:
            modem_sent(r->a);
            break;
        }
    }
}

static bool request_text(int what, int a, int b, int c, char *text)
{
    Request *r;

    if (!qatomic_read(&bh)) {
        g_free(text);
        return false; /* still starting */
    }
    r = g_new(Request, 1);
    *r = (Request) { .what = what, .a = a, .b = b, .c = c, .text = text };
    WITH_QEMU_LOCK_GUARD(&lock) {
        g_queue_push_tail(&requests, r);
    }
    qemu_bh_schedule(bh);
    return true;
}

static void request(int what, int a, int b, int c)
{
    request_text(what, a, b, c, NULL);
}

void app_touch(const Finger *fingers, int n)
{
    Finger *f = g_new0(Finger, MAX_FINGERS);

    n = MIN(n, MAX_FINGERS);
    memcpy(f, fingers, n * sizeof(*f));
    request_text(DO_TOUCH, n, 0, 0, (char *)f);
}
void app_key(int code, bool down) { request(DO_KEY, code, down, 0); }
void app_running(bool on) { request(DO_RUN, on, 0, 0); }
void app_off(void) { request(DO_OFF, 0, 0, 0); }
void app_call(const char *number) { request_text(DO_CALL, 0, 0, 0, g_strdup(number)); }
void app_hang_up(void) { request(DO_HANG_UP, 0, 0, 0); }
void app_text(const char *pdu) { request_text(DO_TEXT, 0, 0, 0, g_strdup(pdu)); }
void app_ask_music(void) { request(DO_ASK_MUSIC, 0, 0, 0); }
void app_wake(void) { request(DO_WAKE, 0, 0, 0); }
void app_answer(void) { request(DO_ANSWER, 0, 0, 0); }
void app_sent(bool ok) { request(DO_SENT, ok, 0, 0); }
bool app_files(int fd) { return request_text(DO_FILES, fd, 0, 0, NULL); }

bool app_tell(const char *what, ...)
{
    va_list args;
    bool heard;

    g_mutex_lock(&told_lock);
    heard = listening;
    if (heard) {
        va_start(args, what);
        g_queue_push_tail(&told, g_strdup_vprintf(what, args));
        va_end(args);
        g_cond_signal(&told_more);
    }
    g_mutex_unlock(&told_lock);
    return heard;
}

char *app_listen(void)
{
    char *what;

    g_mutex_lock(&told_lock);
    listening = true;
    while (!(what = g_queue_pop_head(&told))) {
        g_cond_wait(&told_more, &told_lock);
    }
    g_mutex_unlock(&told_lock);
    return what;
}

__attribute__((visibility("default"))) int lightemu_run(int argc, char **argv)
{
    int status;

    qemu_mutex_init(&lock);
    qemu_init(argc, argv);
    qatomic_set_mb(&bh, qemu_bh_new(serve, NULL));
    platform_started();
    status = qemu_main_loop();
    qemu_cleanup(status);
    return status;
}

