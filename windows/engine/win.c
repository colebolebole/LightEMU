/*
 * The T399 on Windows: its window, with the keys under the screen, and the lines by which the LightEMU program tells
 * this one what to do.
 *
 *   lightemu-engine [--hidden] <QEMU's options>
 *
 * Standard input, a line each:           Standard output:
 *   call <number>, hangup                  modem <n>   MODEM_... of modem.h, at each change
 *   text <SMS-DELIVER in hex digits>       drawing     the guest shows its first picture
 *   files <port> <word>                    off         it was turned off properly
 *   frames                                 frames <so many so far> <ms>
 *   key <Linux's code>                     told <line>  what the T399's modem does: the lines of modem.h
 *   off                                    played       a sound is over, or could not be played
 *   answer, sent <1 or 0>                  can <1 or 0>
 *   play <file>, pause, resume, silence  Standard error has QEMU's own words.
 *   can <file>                             whether that sound can be played
 * When standard input ends, the T399 turns itself off. Files are named in UTF-8, up to the end of the line.
 * `files` is a port on 127.0.0.1 that wants the word and then sends files as guest/receive.c takes them.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _WIN32_WINNT 0x0A00
#include "qemu/osdep.h"
#include <windowsx.h>
#include <timeapi.h>
#include "qemu/thread.h"
#include "standard-headers/linux/input-event-codes.h"
#include "app.h"
#include "modem.h"
#include "play.h"

#define WIDTH 480
#define HEIGHT 800
#define BAR 64          /* the keys' height when the screen has its own size */
#define HOLD 700        /* ms until the power key means "off" */
#define PATIENCE 20000  /* ms for the guest to turn itself off */

enum { TIMER_LOOK = 1, TIMER_HOLD, TIMER_OFF };
enum { WM_TURN_OFF = WM_APP };

static HWND top, screen;
static bool hidden, turning_off, seen;
static int told_modem = -1;

static const struct { int code; const WCHAR *name; } keys[] = {
    { KEY_POWER, L"Power" }, { KEY_MENU, L"Menu" }, { KEY_HOME, L"Home" }, { KEY_BACK, L"Back" },
};
static int pressed = -1; /* of keys[], with the mouse */

/* ---- To the LightEMU program ---- */

static void say(const char *format, ...)
{
    va_list a;

    va_start(a, format);
    _lock_file(stdout); /* several threads have something to say */
    vfprintf(stdout, format, a);
    fputc('\n', stdout);
    fflush(stdout);
    _unlock_file(stdout);
    va_end(a);
}

static void turn_off(void)
{
    if (!turning_off) {
        turning_off = true;
        SetWindowTextW(top, L"Galaxy Light \x2013 turning off\x2026");
        SetTimer(top, TIMER_OFF, PATIENCE, NULL);
        app_off();
    }
}

static void take_files(int port, const char *word)
{
    struct sockaddr_in at = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    size_t n = strlen(word);

    if (fd < 0) {
        return;
    }
    if (connect(fd, (struct sockaddr *)&at, sizeof(at)) != 0 || send(fd, word, n, 0) != n || !app_files(fd)) {
        close(fd);
    }
}

static void played(void)
{
    say("played");
}

static void *listen_to_modem(void *opaque)
{
    for (;;) {
        g_autofree char *what = app_listen();

        say("told %s", what);
    }
    return NULL;
}

static void *listen_to_program(void *opaque)
{
    char line[8192];

    play_begin(played);
    while (fgets(line, sizeof(line), stdin)) {
        char *what, *a, *b;

        line[strcspn(line, "\r\n")] = 0;
        if (g_str_has_prefix(line, "play ")) {
            play_start(line + 5);
            continue;
        }
        if (g_str_has_prefix(line, "can ")) {
            say("can %d", play_can(line + 4));
            continue;
        }
        what = strtok(line, " ");
        a = strtok(NULL, " ");
        b = strtok(NULL, " ");
        if (!what) {
            continue;
        } else if (!strcmp(what, "answer")) {
            app_answer();
        } else if (!strcmp(what, "sent") && a) {
            app_sent(atoi(a));
        } else if (!strcmp(what, "pause")) {
            play_hold(true);
        } else if (!strcmp(what, "resume")) {
            play_hold(false);
        } else if (!strcmp(what, "silence")) {
            play_stop();
        } else if (!strcmp(what, "call") && a) {
            app_call(a);
        } else if (!strcmp(what, "hangup")) {
            app_hang_up();
        } else if (!strcmp(what, "text") && a) {
            app_text(a);
        } else if (!strcmp(what, "files") && b) {
            take_files(atoi(a), b);
        } else if (!strcmp(what, "key") && a) {
            app_key(atoi(a), true);
            g_usleep(60000);
            app_key(atoi(a), false);
        } else if (!strcmp(what, "frames")) {
            say("frames %d %lld", pipe_frames(), (long long)(g_get_monotonic_time() / 1000));
        } else if (!strcmp(what, "off")) {
            PostMessageW(top, WM_TURN_OFF, 0, 0);
        }
    }
    PostMessageW(top, WM_TURN_OFF, 0, 0);
    return NULL;
}

/* ---- Fingers ---- */

static Finger fingers[MAX_FINGERS];
static int fingers_down;
static bool mouse_down, mouse_two;

static Finger finger_at(int id, int x, int y)
{
    RECT r;

    GetClientRect(screen, &r);
    return (Finger) { id, x * WIDTH / MAX(r.right, 1), y * HEIGHT / MAX(r.bottom, 1) };
}

/* The mouse is one finger. With Ctrl there is another one, opposite it from the middle of the screen: to zoom and turn. */
static void mouse(int x, int y, bool down)
{
    Finger f[2] = { finger_at(MAX_FINGERS, x, y) };

    f[1] = (Finger) { MAX_FINGERS + 1, WIDTH - f[0].x, HEIGHT - f[0].y };
    app_touch(f, !down ? 0 : mouse_two ? 2 : 1);
    mouse_down = down;
}

/* Of a touch screen or pen. Returns false if it is neither. */
static bool pointer(UINT message, WPARAM w, LPARAM l)
{
    UINT32 id = GET_POINTERID_WPARAM(w);
    POINTER_INPUT_TYPE type = PT_POINTER;
    POINT p = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
    bool up = message == WM_POINTERUP || message == WM_POINTERCAPTURECHANGED || !IS_POINTER_INCONTACT_WPARAM(w);
    int i;

    GetPointerType(id, &type);
    if (type != PT_TOUCH && type != PT_PEN) {
        return false;
    }
    ScreenToClient(screen, &p);
    for (i = 0; i < fingers_down && fingers[i].id != id; i++) {
    }
    if (up) {
        if (i == fingers_down) {
            return true;
        }
        fingers[i] = fingers[--fingers_down];
    } else {
        if (i == MAX_FINGERS || (i == fingers_down && message != WM_POINTERDOWN)) {
            return true;
        }
        fingers[i] = finger_at(id, p.x, p.y);
        fingers_down = MAX(fingers_down, i + 1);
    }
    app_touch(fingers, fingers_down);
    return true;
}

/* ---- The screen. The renderer draws in it from its own threads. ---- */

static LRESULT CALLBACK screen_proc(HWND w, UINT message, WPARAM a, LPARAM b)
{
    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        if (!pipe_frames()) {
            PAINTSTRUCT p;
            RECT r;
            HDC dc = BeginPaint(w, &p);
            HFONT font = CreateFontW(-MulDiv(13, GetDpiForWindow(w), 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                     CLEARTYPE_QUALITY, 0, L"Segoe UI");

            GetClientRect(w, &r);
            FillRect(dc, &r, GetStockObject(BLACK_BRUSH));
            SetTextColor(dc, RGB(150, 165, 180));
            SetBkMode(dc, TRANSPARENT);
            SelectObject(dc, font);
            DrawTextW(dc, L"Turning on\x2026", -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            EndPaint(w, &p);
            DeleteObject(font);
            return 0;
        }
        break;
    case WM_LBUTTONDOWN:
        SetFocus(top);
        SetCapture(w);
        mouse_two = a & MK_CONTROL;
        mouse(GET_X_LPARAM(b), GET_Y_LPARAM(b), true);
        return 0;
    case WM_MOUSEMOVE:
        if (mouse_down) {
            mouse(GET_X_LPARAM(b), GET_Y_LPARAM(b), true);
        }
        return 0;
    case WM_LBUTTONUP:
        if (mouse_down) {
            mouse(GET_X_LPARAM(b), GET_Y_LPARAM(b), false);
            ReleaseCapture();
        }
        return 0;
    case WM_CAPTURECHANGED:
        if (mouse_down) {
            mouse(0, 0, false);
        }
        return 0;
    case WM_RBUTTONDOWN:
        app_key(KEY_BACK, true);
        return 0;
    case WM_RBUTTONUP:
        app_key(KEY_BACK, false);
        return 0;
    case WM_POINTERDOWN:
    case WM_POINTERUPDATE:
    case WM_POINTERUP:
    case WM_POINTERCAPTURECHANGED:
        if (pointer(message, a, b)) {
            return 0;
        }
        break;
    }
    return DefWindowProcW(w, message, a, b);
}

/* ---- The window around it ---- */

static int bar_height(int height) { return height * BAR / (HEIGHT + BAR); }

static void place_screen(void)
{
    RECT r;
    int h, w;

    GetClientRect(top, &r);
    h = r.bottom - bar_height(r.bottom);
    w = MIN(r.right, h * WIDTH / HEIGHT);
    h = w * HEIGHT / WIDTH;
    SetWindowPos(screen, NULL, (r.right - w) / 2, (r.bottom - bar_height(r.bottom) - h) / 2, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(top, NULL, FALSE);
}

static int key_at(int x, int y)
{
    RECT r;
    int n = ARRAY_SIZE(keys);

    GetClientRect(top, &r);
    return y < r.bottom - bar_height(r.bottom) || x < 0 || x >= r.right ? -1 : x * n / MAX(r.right, 1);
}

static void draw_key(HDC dc, int key, int x, int y, int s) /* s: half its size */
{
    switch (keys[key].code) {
    case KEY_POWER:
        Arc(dc, x - s, y - s, x + s, y + s, x - s * 6 / 10, y - s * 8 / 10, x + s * 6 / 10, y - s * 8 / 10);
        MoveToEx(dc, x, y - s * 12 / 10, NULL);
        LineTo(dc, x, y);
        break;
    case KEY_MENU:
        for (int i = -1; i <= 1; i++) {
            MoveToEx(dc, x - s, y + i * s * 7 / 10, NULL);
            LineTo(dc, x + s, y + i * s * 7 / 10);
        }
        break;
    case KEY_HOME:
        RoundRect(dc, x - s * 13 / 10, y - s * 6 / 10, x + s * 13 / 10, y + s * 6 / 10, s / 2, s / 2);
        break;
    case KEY_BACK:
        MoveToEx(dc, x - s * 4 / 10, y - s, NULL);
        LineTo(dc, x - s, y - s * 4 / 10);
        LineTo(dc, x - s * 4 / 10, y + s * 2 / 10);
        MoveToEx(dc, x - s, y - s * 4 / 10, NULL);
        LineTo(dc, x + s * 5 / 10, y - s * 4 / 10);
        Arc(dc, x, y - s * 4 / 10, x + s, y + s * 8 / 10, x + s / 2, y + s * 8 / 10, x + s / 2, y - s * 4 / 10);
        MoveToEx(dc, x + s / 2, y + s * 8 / 10, NULL);
        LineTo(dc, x - s * 4 / 10, y + s * 8 / 10);
        break;
    }
}

static void paint(HWND w)
{
    PAINTSTRUCT p;
    RECT r, bar;
    HDC to = BeginPaint(w, &p), dc = CreateCompatibleDC(to);
    HBITMAP picture;
    HBRUSH dark = CreateSolidBrush(RGB(52, 64, 76));
    int s, n = ARRAY_SIZE(keys);
    LOGBRUSH white = { BS_SOLID, RGB(230, 237, 243), 0 };
    HPEN pen;

    GetClientRect(w, &r);
    s = MAX(bar_height(r.bottom) / 6, 4);
    pen = ExtCreatePen(PS_GEOMETRIC | PS_SOLID | PS_ENDCAP_ROUND | PS_JOIN_ROUND, MAX(s / 5, 1), &white, 0, NULL);
    picture = CreateCompatibleBitmap(to, r.right, r.bottom);
    SelectObject(dc, picture);
    FillRect(dc, &r, GetStockObject(BLACK_BRUSH));
    SelectObject(dc, pen);
    SelectObject(dc, GetStockObject(NULL_BRUSH));
    for (int i = 0; i < n; i++) {
        bar = (RECT) { r.right * i / n, r.bottom - bar_height(r.bottom), r.right * (i + 1) / n, r.bottom };
        if (i == pressed) {
            FillRect(dc, &bar, dark);
        }
        draw_key(dc, i, (bar.left + bar.right) / 2, (bar.top + bar.bottom) / 2, s);
    }
    ExcludeClipRect(to, 0, 0, 0, 0);
    BitBlt(to, 0, 0, r.right, r.bottom, dc, 0, 0, SRCCOPY);
    DeleteDC(dc);
    DeleteObject(picture);
    DeleteObject(pen);
    DeleteObject(dark);
    EndPaint(w, &p);
}

static void press(int key, bool down)
{
    if (keys[key].code == KEY_POWER) { /* a short one is sent when it is over, a long one asks */
        if (down) {
            SetTimer(top, TIMER_HOLD, HOLD, NULL);
        } else if (KillTimer(top, TIMER_HOLD)) {
            app_key(KEY_POWER, true);
            g_usleep(60000);
            app_key(KEY_POWER, false);
        }
    } else {
        app_key(keys[key].code, down);
    }
    pressed = down ? key : -1;
    InvalidateRect(top, NULL, FALSE);
}

static void look(void)
{
    int m = modem_state();

    if (m != told_modem) {
        told_modem = m;
        say("modem %d", m);
    }
    if (!seen && pipe_frames()) {
        seen = true;
        say("drawing");
    }
}

static LRESULT CALLBACK top_proc(HWND w, UINT message, WPARAM a, LPARAM b)
{
    static const struct { int from, to; } board[] = {
        { VK_HOME, KEY_HOME }, { VK_ESCAPE, KEY_BACK }, { VK_F2, KEY_MENU }, { VK_F7, KEY_POWER },
    };

    switch (message) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        paint(w);
        return 0;
    case WM_SIZE:
        if (screen && a != SIZE_MINIMIZED) {
            place_screen();
            pipe_set_window((struct ANativeWindow *)screen); /* the same: draws the last picture in the new size */
        }
        return 0;
    case WM_SIZING: { /* keeps the T399's shape */
        RECT *r = (RECT *)b, edge = { 0 };
        int width, height;

        AdjustWindowRectExForDpi(&edge, GetWindowLongW(w, GWL_STYLE), FALSE, 0, GetDpiForWindow(w));
        width = r->right - r->left - (edge.right - edge.left);
        height = r->bottom - r->top - (edge.bottom - edge.top);
        if (a == WMSZ_TOP || a == WMSZ_BOTTOM) {
            r->right = r->left + height * WIDTH / (HEIGHT + BAR) + edge.right - edge.left;
        } else if (a == WMSZ_TOPLEFT || a == WMSZ_TOPRIGHT) {
            r->top = r->bottom - width * (HEIGHT + BAR) / WIDTH - (edge.bottom - edge.top);
        } else {
            r->bottom = r->top + width * (HEIGHT + BAR) / WIDTH + edge.bottom - edge.top;
        }
        return TRUE;
    }
    case WM_DPICHANGED: {
        const RECT *r = (RECT *)b;

        SetWindowPos(w, NULL, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        int key = key_at(GET_X_LPARAM(b), GET_Y_LPARAM(b));

        if (key >= 0) {
            SetCapture(w);
            press(key, true);
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (pressed >= 0) {
            press(pressed, false);
            ReleaseCapture();
        }
        return 0;
    case WM_KEYDOWN:
    case WM_KEYUP:
        for (int i = 0; i < ARRAY_SIZE(board); i++) {
            if (board[i].from == a && !(message == WM_KEYDOWN && b & 1 << 30)) { /* not when it repeats */
                app_key(board[i].to, message == WM_KEYDOWN);
            }
        }
        return 0;
    case WM_TIMER:
        if (a == TIMER_LOOK) {
            look();
        } else if (a == TIMER_HOLD) {
            KillTimer(w, TIMER_HOLD);
            pressed = -1;
            ReleaseCapture();
            InvalidateRect(w, NULL, FALSE);
            if (MessageBoxW(w, L"Turn off the Galaxy Light?", L"LightEMU", MB_OKCANCEL | MB_ICONQUESTION) == IDOK) {
                turn_off();
            }
        } else if (a == TIMER_OFF) {
            fprintf(stderr, "it did not turn itself off\n");
            fflush(NULL);
            _exit(1);
        }
        return 0;
    case WM_CLOSE:
    case WM_TURN_OFF:
        turn_off();
        return 0;
    case WM_QUERYENDSESSION: /* Windows shuts down: give the guest what little time there is */
        turn_off();
        return TRUE;
    }
    return DefWindowProcW(w, message, a, b);
}

static void *window_run(void *opaque)
{
    QemuEvent *ready = opaque;
    HINSTANCE me = GetModuleHandleW(NULL);
    HICON icon = LoadIconW(me, MAKEINTRESOURCEW(1));
    WNDCLASSW c = { .lpfnWndProc = top_proc, .hInstance = me, .lpszClassName = L"LightEMU phone",
                    .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW), .hIcon = icon };
    RECT area = { 0, 0, 1280, 720 }, r;
    DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    int h, w;
    MSG m;

    RegisterClassW(&c);
    c.lpfnWndProc = screen_proc;
    c.lpszClassName = L"LightEMU screen";
    c.style = CS_OWNDC;
    RegisterClassW(&c);
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
    r = (RECT) { 0, 0, 0, 0 };
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, GetDpiForSystem());
    h = MIN((HEIGHT + BAR) * GetDpiForSystem() / 96, (area.bottom - area.top) * 94 / 100 - (r.bottom - r.top));
    w = h * WIDTH / (HEIGHT + BAR);
    top = CreateWindowExW(0, L"LightEMU phone", L"Galaxy Light", style, CW_USEDEFAULT, CW_USEDEFAULT,
                          w + r.right - r.left, h + r.bottom - r.top, NULL, NULL, me, NULL);
    screen = CreateWindowExW(0, L"LightEMU screen", L"", WS_CHILD | WS_VISIBLE, 0, 0, 1, 1, top, NULL, me, NULL);
    place_screen();
    /* In the middle, also from top to bottom. */
    SetWindowPos(top, NULL, (area.left + area.right - w - r.right + r.left) / 2, (area.top + area.bottom - h - r.bottom + r.top) / 2,
                 0, 0, SWP_NOSIZE | SWP_NOZORDER);
    pipe_set_window((struct ANativeWindow *)screen);
    SetTimer(top, TIMER_LOOK, 200, NULL);
    if (!hidden) {
        ShowWindow(top, SW_SHOWNORMAL);
    }
    qemu_event_set(ready);
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return NULL;
}

/* ---- */

/* Leaves in the log where this program failed: offsets in its .exe or in a .dll, the innermost first. */
static LONG CALLBACK failed(EXCEPTION_POINTERS *e)
{
    static int told;
    CONTEXT c = *e->ContextRecord;

    switch (e->ExceptionRecord->ExceptionCode) {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_BREAKPOINT: /* libraries that give up */
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_STACK_OVERFLOW:
        break;
    default:
        return EXCEPTION_CONTINUE_SEARCH;
    }
    if (told++ > 3) { /* somebody deals with them */
        return EXCEPTION_CONTINUE_SEARCH;
    }

    fprintf(stderr, "failed with %08lx in thread %lu, at %p, for %p\n", e->ExceptionRecord->ExceptionCode, GetCurrentThreadId(),
            e->ExceptionRecord->ExceptionAddress,
            e->ExceptionRecord->NumberParameters > 1 ? (void *)e->ExceptionRecord->ExceptionInformation[1] : NULL);
    for (int i = 0; i < 24 && c.Rip; i++) {
        HMODULE m = NULL;
        char name[MAX_PATH] = "generated code";
        DWORD64 base, establisher;
        void *data;
        PRUNTIME_FUNCTION f;

        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (char *)c.Rip, &m);
        if (m) {
            GetModuleFileNameA(m, name, sizeof(name));
        }
        fprintf(stderr, "  %s + %llx\n", strrchr(name, '\\') ? strrchr(name, '\\') + 1 : name,
                (unsigned long long)(m ? c.Rip - (uintptr_t)m : c.Rip));
        f = RtlLookupFunctionEntry(c.Rip, &base, NULL);
        if (f) {
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &data, &establisher, NULL);
        } else if (i == 0) { /* a call to nowhere, or a function without a frame */
            c.Rip = *(DWORD64 *)c.Rsp;
            c.Rsp += 8;
        } else {
            break;
        }
    }
    fflush(NULL);
    return EXCEPTION_CONTINUE_SEARCH;
}

/* Windows slows programs in the background, and lets them sleep in steps of 16 ms. Not this one: the guest's clock needs it. */
static void full_speed(void)
{
    PROCESS_POWER_THROTTLING_STATE s = {
        .Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION,
        .ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | 4 /* ..._IGNORE_TIMER_RESOLUTION */,
    };

    timeBeginPeriod(1);
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &s, sizeof(s));
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
}

void platform_started(void)
{
    QemuThread t;

    qemu_thread_create(&t, "program", listen_to_program, NULL, QEMU_THREAD_DETACHED);
    qemu_thread_create(&t, "modem", listen_to_modem, NULL, QEMU_THREAD_DETACHED);
}

/*
 * QEMU calls this where it can prove that nothing ever comes, and the compiler complains if one remains. All are gone, but
 * the linker for Windows still wants to know the name when it optimises.
 */
void qemu_build_not_reached_always(void)
{
    abort();
}

/* QEMU's own main() calls this at once: see android/qemu/apply.sh. */
int lightemu_main(int argc, char **argv);
int lightemu_main(int argc, char **argv)
{
    QemuThread t;
    QemuEvent ready;

    if (argc > 1 && !strcmp(argv[1], "--hidden")) {
        hidden = true;
        argv[1] = argv[0];
        argv++;
        argc--;
    }
    setvbuf(stderr, NULL, _IONBF, 0);
    AddVectoredExceptionHandler(1, failed);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    full_speed();
    qemu_event_init(&ready, false);
    qemu_thread_create(&t, "window", window_run, &ready, QEMU_THREAD_DETACHED);
    qemu_event_wait(&ready);
    lightemu_run(argc, argv);
    say("off");
    fflush(NULL);
    _exit(0); /* the drawing threads still run */
}
