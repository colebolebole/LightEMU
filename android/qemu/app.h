/* Between the devices and app.c. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef LIGHTEMU_APP_H
#define LIGHTEMU_APP_H

struct ANativeWindow;

/* x and y count the T399's pixels. id tells a finger from the others for as long as it is down. */
typedef struct { int32_t id, x, y; } Finger;
#define MAX_FINGERS 10

/* With the big lock held. Codes are Linux's KEY_... */
void goldfish_touch(const Finger *fingers, int n); /* all that are down now */
void goldfish_key(int code, bool down);
/* A line for guest/host.sh. False if it does not listen yet. */
bool pipe_tell_guest(const char *line);
/* Asks guest/host.sh whether a music player is at work: see pipe_music. */
void pipe_ask_music(void);
/* A socket whose other end sends files as guest/receive.c wants them. Takes it over. */
void pipe_files(int fd);

/* For who listens to app_listen. False if nobody does. */
bool G_GNUC_PRINTF(1, 2) app_tell(const char *what, ...);

/* On any thread. */
void pipe_set_window(struct ANativeWindow *window);
int pipe_frames(void); /* how many the guest has shown */
int pipe_music(void);  /* the answer to app_ask_music: 1 or 0, or -1 until it comes */

/* What the user does. Before the guest runs, it has no effect; app_files then leaves the socket to the caller. */
void app_touch(const Finger *fingers, int n);
void app_key(int code, bool down);
void app_running(bool on);
void app_off(void);
void app_call(const char *number);
void app_hang_up(void);
void app_text(const char *pdu);
bool app_files(int fd);
void app_ask_music(void);
void app_wake(void); /* lights the guest's screen */
void app_answer(void);
void app_sent(bool ok);
/* Waits for what the guest's modem has to tell, one line of modem.h at a time. Free it with g_free. */
char *app_listen(void);

int lightemu_run(int argc, char **argv);
/* The platform's own part: called once, before the guest runs. */
void platform_started(void);

#endif
