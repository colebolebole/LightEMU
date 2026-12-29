/* lelogd: stands in for the kernel's Android logger, which the emulator kernel lacks.
 * Without "lelog" among the kernel's options it does nothing: then Android's programs find no log and write none, which
 * saves time. Google's old emulator (qemu=1 without ndns=1) always has it.
 * Offers /dev/log/{main,system,radio,events} as FIFOs and appends readable lines to /dev/lelog. */
static long sc(long n, long a, long b, long c) {
    register long r7 asm("r7") = n, r0 asm("r0") = a, r1 asm("r1") = b, r2 asm("r2") = c, r3 asm("r3") = 0;
    asm volatile("svc 0" : "+r"(r0) : "r"(r7), "r"(r1), "r"(r2), "r"(r3) : "memory");
    return r0;
}
enum { EXIT = 1, READ = 3, WRITE = 4, OPEN = 5, MKNOD = 14, CHMOD = 15, MKDIR = 39, POLL = 168, FTRUNC = 93, LSEEK = 19 };
struct pfd { int fd; short ev, rev; };
static char buf[65536], out[70000];
static const char *const path[] = { "/dev/log/main", "/dev/log/system", "/dev/log/radio", "/dev/log/events" };
static int has(const char *text, long n, const char *word) {
    for (long i = 0; i < n; i++) {
        long k = 0;
        while (word[k] && i + k < n && text[i + k] == word[k]) k++;
        if (!word[k]) return 1;
    }
    return 0;
}
void _start(void) {
    struct pfd p[4];
    long total = 0, options = sc(OPEN, (long)"/proc/cmdline", 0, 0), length = sc(READ, options, (long)buf, 4096);
    if (has(buf, length, "ndns=1") && !has(buf, length, "lelog")) sc(EXIT, 0, 0, 0);
    sc(MKDIR, (long)"/dev/log", 0755, 0);
    sc(CHMOD, (long)"/dev/log", 0755, 0);
    for (int i = 0; i < 4; i++) {
        sc(MKNOD, (long)path[i], 0010666, 0);
        sc(CHMOD, (long)path[i], 0666, 0);
        p[i].fd = sc(OPEN, (long)path[i], 2 | 04000, 0); /* O_RDWR keeps a reader present for good */
        p[i].ev = 1;
    }
    int o = sc(OPEN, (long)"/dev/lelog", 1 | 0100 | 02000, 0644);
    for (;;) {
        if (sc(POLL, (long)p, 4, -1) < 0) continue;
        for (int i = 0; i < 4; i++) {
            if (!(p[i].rev & 1)) continue;
            long n = sc(READ, p[i].fd, (long)buf, sizeof buf), w = 0;
            if (n <= 0 || i == 3) continue; /* events are binary */
            for (long k = 0; k < n; k++) {
                unsigned char c = buf[k];
                if (c && c < 9) { out[w++] = '\n'; out[w++] = "??VDIWEF"[c]; out[w++] = "/  R"[i == 2 ? 3 : 0]; }
                else out[w++] = c ? c : ' ';
                if (w > (long)sizeof out - 8) { sc(WRITE, o, (long)out, w); total += w; w = 0; }
            }
            sc(WRITE, o, (long)out, w);
            if ((total += w) > 32 << 20) { sc(FTRUNC, o, 0, 0); total = 0; }
        }
    }
}
