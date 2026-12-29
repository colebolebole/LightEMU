/*
 * receive: puts the files that the Android app sends into the T399's Download folder. host.sh starts it.
 *
 * The app sends messages: a kind, the length of what follows (32 bits, little endian), and that.
 *   F name   a file begins      D bytes  more of it
 *   E        it is complete: answered with one byte, 0 or Linux's number of the error
 *   X        it is not wanted after all
 * Ends when the app hangs up, with 0 if any file arrived.
 */
#define PLACE "/data/media/0/Download"
#define PART PLACE "/.lightemu.part"
#define MEDIA_RW 1023 /* who owns the files there */
enum { READ = 3, WRITE = 4, OPEN = 5, CLOSE = 6, LINK = 9, UNLINK = 10, MKDIR = 39, FCHMOD = 94, FCHOWN = 207, CHOWN = 212 };
enum { EIO = 5, EEXIST = 17 };
enum { NEW = 01 | 0100 | 01000 | 0400000 }; /* O_WRONLY | O_CREAT | O_TRUNC | O_LARGEFILE */

static long sc(long n, long a, long b, long c) {
    register long r7 asm("r7") = n, r0 asm("r0") = a, r1 asm("r1") = b, r2 asm("r2") = c;
    asm volatile("svc 0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2) : "memory");
    return r0;
}

static int app, out = -1, error, arrived;
static unsigned char data[1 << 17];
static char path[400];
static unsigned dot, end; /* where the name's ending begins, and where the path ends */

static int get(void *to, unsigned n) {
    for (unsigned char *p = to; n;) {
        long r = sc(READ, app, (long)p, n);
        if (r <= 0) return 0;
        p += r, n -= r;
    }
    return 1;
}

static void drop(void) {
    if (out >= 0) sc(CLOSE, out, 0, 0), sc(UNLINK, (long)PART, 0, 0);
    out = -1;
}

static void begin(unsigned length) {
    unsigned n = 0;
    drop();
    for (const char *s = PLACE "/"; *s; s++) path[n++] = *s;
    dot = 0;
    error = length ? 0 : EIO;
    for (unsigned i = 0; i < length; i++, n++) {
        path[n] = data[i];
        if (data[i] == '/' || !data[i]) error = EIO;
        if (data[i] == '.' && i) dot = n;
    }
    end = n;
    if (!dot) dot = n;
    if (error) return;
    if (sc(MKDIR, (long)PLACE, 0775, 0) == 0) sc(CHOWN, (long)PLACE, MEDIA_RW, MEDIA_RW);
    out = sc(OPEN, (long)PART, NEW, 0664);
    if (out < 0) error = -out, out = -1;
}

static void more(unsigned n) {
    for (unsigned done = 0; !error && done < n;) {
        long r = sc(WRITE, out, (long)data + done, n - done);
        if (r <= 0) error = r ? -r : EIO, drop(); /* at once: the disk may be full */
        else done += r;
    }
}

/* Gives the file its name, or "name (2).ending" and so on if there is one already. */
static void complete(void) {
    static char other[sizeof(path) + 8];
    long r = 0;
    if (!error && out < 0) error = EIO;
    if (!error) {
        sc(FCHOWN, out, MEDIA_RW, MEDIA_RW);
        sc(FCHMOD, out, 0664, 0);
        r = -EEXIST;
        for (unsigned k = 1; k < 1000 && r == -EEXIST; k++) {
            unsigned n = 0, i = 0;
            for (; i < dot; i++) other[n++] = path[i];
            if (k > 1) {
                other[n++] = ' ', other[n++] = '(';
                if (k > 99) other[n++] = '0' + k / 100;
                if (k > 9) other[n++] = '0' + k / 10 % 10;
                other[n++] = '0' + k % 10, other[n++] = ')';
            }
            for (; i < end; i++) other[n++] = path[i];
            other[n] = 0;
            r = sc(LINK, (long)PART, (long)other, 0);
        }
        if (r < 0) error = -r;
        else arrived = 1;
    }
    drop();
    data[0] = error;
    sc(WRITE, app, (long)data, 1);
}

__attribute__((used)) static void run(void) {
    static const char service[] = "pipe:lightemu-files";
    unsigned char head[5];
    app = sc(OPEN, (long)"/dev/qemu_pipe", 02, 0);
    if (app < 0 || sc(WRITE, app, (long)service, sizeof(service)) != sizeof(service)) sc(1, 1, 0, 0);
    while (get(head, 5)) {
        unsigned n = head[1] | head[2] << 8 | head[3] << 16 | (unsigned)head[4] << 24;
        if (head[0] == 'F') {
            if (n > 255 || !get(data, n)) break;
            begin(n);
        } else if (head[0] == 'D') {
            while (n) {
                unsigned k = n < sizeof(data) ? n : sizeof(data);
                if (!get(data, k)) goto over;
                more(k);
                n -= k;
            }
        } else if (head[0] == 'E') {
            complete();
        } else {
            drop();
        }
    }
over:
    drop();
    sc(1, !arrived, 0, 0);
}
__attribute__((naked)) void _start(void) { asm("b run"); }
