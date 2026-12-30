/*
 * The T399's modem: the AT commands that Android 4.2's reference radio driver sends.
 *
 * It has a SIM card, a network with good reception, and mobile data, which is the emulated
 * Ethernet card under another name. There is nobody on the network: a call rings out without
 * an answer, and a text message is refused rather than reported as sent, unless the app plays
 * the other side. Calls and messages that come in are always the app's play.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/timer.h"
#include "app.h"
#include "modem.h"
#ifdef __ANDROID__
#include <sys/system_properties.h>
#endif

#define OPERATOR "Android"
#define NETWORK "310260" /* T-Mobile US, whose settings the T399 has built in */
#define IMSI NETWORK "000000000"
#define IMEI "000000000000000"
#define SIGNAL_BARS 5
#define RING_TIME 15000 /* ms until an unanswered call ends */
#define RING_TIME_IN 30000 /* the same for one that comes in */
#define SENDING_TIME 5000 /* ms that the app has to say whether a message went */
#define LONGEST 4096

struct Modem {
    void (*wake)(void *);
    void *owner;
    GString *in, *out;
    QEMUTimer *call_end, *text_end;
    char number[84];    /* of the call, or empty */
    int call;           /* its state */
    bool incoming;
    char apn[104];
    char zone[96];      /* the time zone the guest was last told of */
    bool on, data, text; /* text: the next input is a message, up to Ctrl-Z */
    bool sending;       /* the app has the message */
    uint8_t sent;       /* how many went: their number */
};

enum { CALL_ACTIVE, CALL_HELD, CALL_DIALING, CALL_ALERTING, CALL_INCOMING }; /* as +CLCC numbers them */

static Modem *modem;    /* the T399 has one */
static int state;       /* of MODEM_... */

static void tell_state(Modem *m)
{
    qatomic_set(&state, !m || !m->on ? MODEM_NONE : !m->number[0] ? MODEM_IDLE :
                        m->call == CALL_INCOMING ? MODEM_RINGING : MODEM_BUSY);
}

int modem_state(void)
{
    return qatomic_read(&state);
}

/* ---- The SIM card ---- */

typedef struct {
    unsigned id, record; /* record length, or 0 for a file without records */
    const char *hex;
} SimFile;

static const SimFile sim_files[] = {
    { 0x2fe2, 0, "98101430121181157002" },                       /* card number */
    { 0x6f38, 0, "ff30ffff3c003c03000c0000f03f00" },             /* services */
    { 0x6f46, 0, "00416e64726f6964ffffffffffffffffff" },         /* operator name: OPERATOR */
    { 0x6fad, 0, "00000003" },                                   /* the network code has 3 digits */
    { 0x6f11, 0, "55" },                                         /* no voice mail waiting */
    /* own number, 1 555 521 5554 */
    { 0x6f40, 32, "ffffffffffffffffffffffffffffffffffff" "07915155255155f4" "ffffffffffff" },
};

enum { SIM_READ = 176, SIM_READ_RECORD = 178, SIM_GET_RESPONSE = 192 };

static void sim_access(GString *out, const char *args)
{
    unsigned command, id, p1, p2, size;
    const SimFile *f = NULL;

    if (sscanf(args, "%u,%u,%u,%u,%u", &command, &id, &p1, &p2, &size) != 5) {
        g_string_append(out, "ERROR\r\n");
        return;
    }
    for (int i = 0; i < ARRAY_SIZE(sim_files); i++) {
        if (sim_files[i].id == id) {
            f = &sim_files[i];
        }
    }
    if (!f) {
        g_string_append(out, "+CRSM: 148,4\r\n"); /* no such file */
    } else {
        unsigned total = strlen(f->hex) / 2, from = 0;
        bool ok = true;

        switch (command) {
        case SIM_GET_RESPONSE:
            g_string_append_printf(out, "+CRSM: 144,0,0000%04x%04x04000fa0aa0102%02x%02x\r\n",
                                   total, id, f->record ? 1 : 0, f->record);
            break;
        case SIM_READ:
        case SIM_READ_RECORD:
            if (command == SIM_READ) {
                from = p1 << 8 | (p2 & 0xff);
                ok = !f->record;
            } else {
                from = (p1 - 1) * f->record;
                ok = f->record && p1 && p1 <= total / f->record && size == f->record;
            }
            if (ok && from <= total && size <= total - from) {
                g_string_append_printf(out, "+CRSM: 144,0,%.*s\r\n", (int)size * 2, f->hex + from * 2);
            } else {
                g_string_append(out, "+CRSM: 148,2\r\n"); /* out of range */
            }
            break;
        default:
            g_string_append(out, "+CRSM: 109,0\r\n"); /* the card cannot do that */
        }
    }
    g_string_append(out, "OK\r\n");
}

/* ---- Calls ---- */

static void forget_call(Modem *m)
{
    timer_del(m->call_end);
    if (m->number[0] && !m->incoming) {
        app_tell("end");
    }
    m->number[0] = 0;
}

static void call_end(void *opaque)
{
    Modem *m = opaque;

    if (m->number[0]) {
        forget_call(m);
        tell_state(m);
        g_string_append(m->out, "\r\nNO CARRIER\r\n");
        m->wake(m->owner);
    }
}

static void dial(Modem *m, const char *number)
{
    size_t n = strspn(number, "+0123456789*#");

    if (g_str_has_prefix(number, "*99")) { /* mobile data */
        m->data = m->on;
        g_string_append(m->out, m->data ? "CONNECT\r\n" : "NO CARRIER\r\n");
        return;
    }
    if (!m->on || m->number[0] || !n || n >= sizeof(m->number)) {
        g_string_append(m->out, "ERROR\r\n");
        return;
    }
    memcpy(m->number, number, n);
    m->number[n] = 0;
    m->call = CALL_ALERTING;
    m->incoming = false;
    timer_mod(m->call_end, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + RING_TIME);
    g_string_append(m->out, "OK\r\n");
    app_tell("call %s", m->number);
}

void modem_call(const char *number)
{
    Modem *m = modem;

    if (!m || !m->on || m->number[0] || !number[0] || strlen(number) >= sizeof(m->number) ||
        number[strspn(number, "+0123456789*#")]) {
        return;
    }
    strcpy(m->number, number);
    m->call = CALL_INCOMING;
    m->incoming = true;
    tell_state(m);
    timer_mod(m->call_end, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + RING_TIME_IN);
    g_string_append(m->out, "\r\nRING\r\n");
    m->wake(m->owner);
}

void modem_hang_up(void)
{
    if (modem) {
        call_end(modem);
    }
}

static void answer(Modem *m)
{
    timer_del(m->call_end);
    m->call = CALL_ACTIVE;
}

void modem_answer(void)
{
    Modem *m = modem;

    if (m && m->number[0] && m->call == CALL_ALERTING) {
        answer(m);
        g_string_append(m->out, "\r\nRING\r\n"); /* the driver takes it for: look at the calls again */
        m->wake(m->owner);
    }
}

/* AT+CHLD: what to do with calls. There is only ever one. */
static void handle_call(Modem *m, char what)
{
    if (what == '2' && m->number[0]) { /* swap, or answer */
        if (m->call == CALL_INCOMING) {
            answer(m);
        } else if (m->call == CALL_ACTIVE || m->call == CALL_HELD) {
            m->call = m->call == CALL_ACTIVE ? CALL_HELD : CALL_ACTIVE;
            if (!m->incoming) {
                app_tell(m->call == CALL_HELD ? "hold" : "go");
            }
        }
    } else if (what != '2') {
        forget_call(m);
    }
}

/* ---- Messages ---- */

void modem_text(const char *pdu)
{
    if (modem && modem->on) {
        g_string_append_printf(modem->out, "\r\n+CMT: ,%zu\r\n%s\r\n", strlen(pdu) / 2 - 1, pdu);
        modem->wake(modem->owner);
    }
}

static void text_end(Modem *m, bool ok)
{
    timer_del(m->text_end);
    m->sending = false;
    if (ok) {
        g_string_append_printf(m->out, "\r\n+CMGS: %d\r\n\r\nOK\r\n", m->sent++);
    } else {
        g_string_append(m->out, "\r\n+CMS ERROR: 38\r\n"); /* network out of order */
    }
}

void modem_sent(bool ok)
{
    if (modem && modem->sending) {
        text_end(modem, ok);
        modem->wake(modem->owner);
    }
}

static void text_late(void *opaque)
{
    modem_sent(false);
}

/* The guest's message is in m->in. */
static void send_text(Modem *m)
{
    m->text = false;
    m->sending = m->on && m->in->len && !m->in->str[strspn(m->in->str, "0123456789abcdefABCDEF")] &&
                 app_tell("text %s", m->in->str);
    g_string_truncate(m->in, 0);
    if (m->sending) {
        timer_mod(m->text_end, qemu_clock_get_ms(QEMU_CLOCK_REALTIME) + SENDING_TIME);
    } else {
        text_end(m, false);
    }
}

/* ---- Time zone: the network tells it, as "yy/mm/dd:hh:mm:ss+quarters:summer:area!city" in UTC ---- */

/* This device's time zone by its name in the tz database, if it can be had. Returns seconds east of UTC. */
#ifdef _WIN32
static int own_zone(char *zone, size_t size, const struct tm *local)
{
    TIME_ZONE_INFORMATION z;
    DWORD now = GetTimeZoneInformation(&z);
    HMODULE icu = LoadLibraryExW(L"icu.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32); /* since Windows 10 1903 */
    int32_t (*get)(uint16_t *, int32_t, int *) = icu ? (void *)GetProcAddress(icu, "ucal_getDefaultTimeZone") : NULL;
    uint16_t name[96];
    int error = 0, n = get ? get(name, ARRAY_SIZE(name), &error) : 0;

    if (error <= 0 && n > 0 && n < size) {
        for (int i = 0; i <= n; i++) {
            zone[i] = name[i];
        }
    }
    return -60 * (z.Bias + (now == TIME_ZONE_ID_DAYLIGHT ? z.DaylightBias : z.StandardBias));
}
#else
static int own_zone(char *zone, size_t size, const struct tm *local)
{
#ifdef __ANDROID__
    char name[PROP_VALUE_MAX] = "";

    __system_property_get("persist.sys.timezone", name);
    snprintf(zone, size, "%s", name[0] ? name : local->tm_zone);
#else
    snprintf(zone, size, "%s", local->tm_zone);
#endif
    return local->tm_gmtoff;
}
#endif

static void tell_time(Modem *m)
{
    char zone[96] = "UTC";
    time_t now = time(NULL);
    struct tm utc, local;
    int quarters, offset;

    gmtime_r(&now, &utc);
    localtime_r(&now, &local);
    offset = own_zone(zone, sizeof(zone), &local);
    if (!strcmp(zone, m->zone)) {
        return;
    }
    strcpy(m->zone, zone);
    quarters = offset / 900;
    g_strdelimit(zone, "/", '!');
    g_string_append_printf(m->out, "%%CTZV: %02d/%02d/%02d:%02d:%02d:%02d%c%d:%d:%s\r\n",
                           utc.tm_year % 100, utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec,
                           quarters < 0 ? '-' : '+', abs(quarters), local.tm_isdst > 0, zone);
}

/* ---- Commands ---- */

static void registration(Modem *m, const char *kind)
{
    if (m->on) { /* at home; area, cell, and technology 0xb: HSPA */
        g_string_append_printf(m->out, "+%s: 2,1,\"0001\",\"0001\",\"000b\"\r\n", kind);
    } else {
        g_string_append_printf(m->out, "+%s: 2,0\r\n", kind);
    }
}

static void operator_names(Modem *m, bool all)
{
    if (!m->on) {
        for (int i = 0; i < (all ? 3 : 1); i++) {
            g_string_append(m->out, "+COPS: 0\r\n");
        }
        return;
    }
    if (all) {
        g_string_append(m->out, "+COPS: 0,0,\"" OPERATOR "\"\r\n+COPS: 0,1,\"" OPERATOR "\"\r\n");
    }
    g_string_append(m->out, "+COPS: 0,2,\"" NETWORK "\"\r\n");
}

/* Settings that need no action here. */
static const char *const accepted[] = {
    "E0Q0V1", "S0=0", "+CMEE=", "+CREG=", "+CGREG=", "+CCWA=", "+CMOD=", "+CMUT=", "+CSSN=", "+COLP=",
    "+CSCS=", "+CUSD=1", "+CUSD=2", "+CGEREP=", "+CMGF=", "+CNMI=", "+CGQREQ=", "+CGQMIN=", "+CNMA=",
    "+COPS=0", "+VTS=", "+CHLD=3",
};

static void command(Modem *m, const char *line)
{
    const char *c = line, *arg;
    int n, cid;

    if (g_ascii_strncasecmp(c, "AT", 2)) {
        return; /* noise */
    }
    c += 2;
    g_string_append(m->out, "\r\n");
    if (c[0] == 'D') {
        dial(m, c + 1);
        return;
    }
    if (g_str_has_prefix(c, "+CRSM=")) {
        sim_access(m->out, c + 6);
        return;
    }
    if (g_str_has_prefix(c, "+CMGS=")) {
        m->text = true;
        g_string_append(m->out, "> ");
        return;
    }
    if (!strcmp(c, "+CPIN?")) {
        g_string_append(m->out, "+CPIN: READY\r\n");
    } else if (!strcmp(c, "+CFUN?")) {
        g_string_append_printf(m->out, "+CFUN: %d\r\n", m->on);
    } else if (sscanf(c, "+CFUN=%d", &n) == 1) {
        m->on = n == 1;
        m->zone[0] = 0;
        if (!m->on) {
            m->data = false;
            call_end(m);
        }
    } else if (!strcmp(c, "+CSQ")) {
        /* GSM, then CDMA, EVDO and LTE, which this phone's driver also wants to read. Samsung's Android takes the
         * number of bars from the second byte of the GSM strength, the first byte being the usual 0 to 31. */
        g_string_append_printf(m->out, "+CSQ: %d,99,125,160,125,160,8,99,2147483647,2147483647,2147483647,2147483647\r\n",
                               SIGNAL_BARS << 8 | 25);
    } else if (!strcmp(c, "+CREG?") || !strcmp(c, "+CGREG?")) {
        registration(m, c[2] == 'G' ? "CGREG" : "CREG");
    } else if (g_str_has_prefix(c, "+COPS=3,0;+COPS?")) {
        operator_names(m, true);
        if (m->on) {
            g_string_append(m->out, "OK\r\n");
            tell_time(m);
            return;
        }
    } else if (!strcmp(c, "+COPS?")) {
        operator_names(m, false);
    } else if (!strcmp(c, "+CIMI")) {
        g_string_append(m->out, IMSI "\r\n");
    } else if (!strcmp(c, "+CGSN")) {
        g_string_append(m->out, IMEI "\r\n");
    } else if (!strcmp(c, "+CSMS=1")) {
        g_string_append(m->out, "+CSMS: 1,1,1\r\n");
    } else if (!strcmp(c, "+CLCC")) {
        if (m->number[0]) { /* call 1, voice, not a conference */
            g_string_append_printf(m->out, "+CLCC: 1,%d,%d,0,0,\"%s\",%d\r\n", m->incoming, m->call, m->number,
                                   m->number[0] == '+' ? 145 : 129);
        }
    } else if (!strcmp(c, "A")) {
        if (!m->number[0] || m->call != CALL_INCOMING) {
            g_string_append(m->out, "ERROR\r\n");
            return;
        }
        answer(m);
    } else if (!strcmp(c, "H")) {
        handle_call(m, '0');
    } else if (g_str_has_prefix(c, "+CHLD=") && c[6] >= '0' && c[6] <= '2') {
        handle_call(m, c[6]);
    } else if (!strcmp(c, "+CGACT?")) {
        g_string_append_printf(m->out, "+CGACT: 1,%d\r\n", m->data);
    } else if (sscanf(c, "+CGACT=%d,%d", &n, &cid) == 2) {
        m->data = m->data && n;
    } else if (!strcmp(c, "+CGDCONT?")) {
        g_string_append_printf(m->out, "+CGDCONT: 1,\"IP\",\"%s\",\"10.0.2.15\",0,0\r\n", m->apn);
    } else if (g_str_has_prefix(c, "+CGDCONT=1,\"")) {
        arg = strstr(c, "\",\"");
        n = arg ? strcspn(arg + 3, "\"") : 0;
        snprintf(m->apn, sizeof(m->apn), "%.*s", n, arg ? arg + 3 : "");
    } else {
        for (n = 0; n < ARRAY_SIZE(accepted) && !g_str_has_prefix(c, accepted[n]); n++) {
        }
        if (n == ARRAY_SIZE(accepted)) {
            qemu_log_mask(LOG_UNIMP, "modem: no answer to %s\n", line);
            g_string_append(m->out, "ERROR\r\n");
            return;
        }
    }
    g_string_append(m->out, "OK\r\n");
}

void modem_send(Modem *m, const uint8_t *data, size_t size)
{
    for (size_t i = 0; i < size; i++) {
        char c = data[i];

        if (m->text) {
            if (c == 0x1a) {
                send_text(m);
            } else if (c == 0x1b) {
                m->text = false;
                g_string_truncate(m->in, 0);
                g_string_append(m->out, "\r\nOK\r\n");
            } else if (g_ascii_isalnum(c) && m->in->len < LONGEST) {
                g_string_append_c(m->in, c);
            }
        } else if (c == '\r') {
            command(m, m->in->str);
            tell_state(m);
            g_string_truncate(m->in, 0);
        } else if (c != '\n' && c && m->in->len < LONGEST) {
            g_string_append_c(m->in, c);
        }
    }
    if (m->out->len) {
        m->wake(m->owner);
    }
}

size_t modem_receive(Modem *m, uint8_t *data, size_t size)
{
    size = MIN(size, m->out->len);
    memcpy(data, m->out->str, size);
    g_string_erase(m->out, 0, size);
    return size;
}

bool modem_pending(Modem *m)
{
    return m->out->len;
}

Modem *modem_new(void (*wake)(void *), void *owner)
{
    Modem *m = g_new0(Modem, 1);

    m->wake = wake;
    m->owner = owner;
    m->in = g_string_new(NULL);
    m->out = g_string_new(NULL);
    m->call_end = timer_new_ms(QEMU_CLOCK_REALTIME, call_end, m);
    m->text_end = timer_new_ms(QEMU_CLOCK_REALTIME, text_late, NULL);
    modem = m;
    tell_state(m);
    return m;
}

void modem_free(Modem *m)
{
    if (modem == m) {
        modem = NULL;
        tell_state(NULL);
    }
    forget_call(m);
    timer_free(m->call_end);
    timer_free(m->text_end);
    g_string_free(m->in, true);
    g_string_free(m->out, true);
    g_free(m);
}
