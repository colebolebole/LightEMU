/* settime <unix seconds>: sets the clock directly; toolbox's date needs an RTC the machine lacks. */
static long sc(long n, long a, long b) {
    register long r7 asm("r7") = n, r0 asm("r0") = a, r1 asm("r1") = b;
    asm volatile("svc 0" : "+r"(r0) : "r"(r7), "r"(r1) : "memory");
    return r0;
}
__attribute__((used)) static void run(long *sp) {
    long tv[2] = { 0, 0 };
    if (sp[0] > 1) for (const char *s = (const char *)sp[2]; *s >= '0' && *s <= '9'; s++) tv[0] = tv[0] * 10 + *s - '0';
    sc(1, tv[0] ? sc(79, (long)tv, 0) != 0 : 1, 0);
}
__attribute__((naked)) void _start(void) { asm("mov r0, sp\n b run"); }
