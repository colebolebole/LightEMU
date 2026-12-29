/* A GSM modem that speaks AT commands. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef LIGHTEMU_MODEM_H
#define LIGHTEMU_MODEM_H

typedef struct Modem Modem;

/* wake(owner) is called when the modem has something new to say. */
Modem *modem_new(void (*wake)(void *), void *owner);
void modem_free(Modem *m);
void modem_send(Modem *m, const uint8_t *data, size_t size);
size_t modem_receive(Modem *m, uint8_t *data, size_t size);
bool modem_pending(Modem *m);

/*
 * What the app plays on the T399, with the big lock held. A call rings for a while, and then it is a missed one.
 * A message is an SMS-DELIVER in hex digits, after a 00 for the centre that is not named.
 */
void modem_call(const char *number);
void modem_hang_up(void);
void modem_text(const char *pdu);

/* On any thread. MODEM_NONE: the T399 has not switched it on. */
enum { MODEM_NONE, MODEM_IDLE, MODEM_RINGING, MODEM_BUSY };
int modem_state(void);

#endif
