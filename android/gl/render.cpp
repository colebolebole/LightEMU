// Draws what the guest's OpenGL ES drivers send, with this device's own OpenGL ES.
// The protocol decoders in gen/ are Google's; this does what their emulator's FrameBuffer,
// ColorBuffer, WindowSurface and RenderThread classes do, as far as Android 4.2 needs it.
// SPDX-License-Identifier: Apache-2.0
#define EGL_EGLEXT_PROTOTYPES
#define GL_GLEXT_PROTOTYPES
#include "render.h"
#include "GLESv1Decoder.h"
#include "GLESv2Decoder.h"
#include "renderControl_dec.h"
#include "OpenGLESDispatch/GLESv1Dispatch.h"
#include "OpenGLESDispatch/GLESv2Dispatch.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#ifdef _WIN32
#include <windows.h>
#undef near
#undef far
#else
#include <dlfcn.h>
#include <pthread.h>
#include <sched.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
// ANGLE, which draws with Direct3D, has OpenGL ES 1 and 2 in one library.
constexpr const char *kLibrary1 = "libGLESv2.dll", *kLibrary2 = "libGLESv2.dll";
enum { RTLD_NOW };
static void *dlopen(const char *name, int) { return LoadLibraryA(name); }
static void *dlsym(void *lib, const char *name) { return reinterpret_cast<void *>(GetProcAddress(static_cast<HMODULE>(lib), name)); }
#else
constexpr const char *kLibrary1 = "libGLESv1_CM.so", *kLibrary2 = "libGLESv2.so";
#endif

void gles1_unimplemented() {}
void gles2_unimplemented() {}

#define LOG(...) (fprintf(stderr, "gl: " __VA_ARGS__), fputc('\n', stderr))

namespace {

using Lock = std::lock_guard<std::mutex>;

constexpr size_t kMaxIn = 4 << 20;        // more than a full screen of pixels
constexpr size_t kMaxPacket = 256 << 20;  // beyond this, the stream is damaged

RenderHost gHost;
EGLDisplay gDpy;

// ---- Where time goes, for developers: build with -DLIGHTEMU_STATS ----

#ifdef LIGHTEMU_STATS
int64_t nanos() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000000ll + t.tv_nsec; }
struct Stat { int n = 0; int64_t ns = 0; };
std::mutex gStatLock;
std::map<std::string, Stat> gStats;
void stat(const char *name, int64_t since) {
    int64_t d = nanos() - since;
    std::lock_guard<std::mutex> l(gStatLock);
    Stat &s = gStats[name];
    s.n++;
    s.ns += d;
}
void statFrame() {
    static int64_t begun = nanos();
    static int frames;
    if (++frames < 60) return;
    std::lock_guard<std::mutex> l(gStatLock);
    LOG("---- %d frames in %.0f ms; per frame:", frames, (nanos() - begun) / 1e6);
    for (auto &i : gStats) LOG("%-22s %6.1f times %7.3f ms", i.first.c_str(), i.second.n / 60.0, i.second.ns / 60e6);
    gStats.clear();
    frames = 0;
    begun = nanos();
}
struct Timed {
    const char *name;
    int64_t since = nanos();
    ~Timed() { stat(name, since); }
};
#define TIMED2(name, line) Timed timed##line{ name }
#define TIMED1(name, line) TIMED2(name, line)
#define TIMED(name) TIMED1(name, __LINE__)
#else
#define TIMED(name)
inline void statFrame() {}
#endif

// ---- Functions the decoders look up by name ----

void *gLib1, *gLib2;

void *missing() { return nullptr; }

template <class F> void *entry(F *f) { return reinterpret_cast<void *>(f); }

void *find(void *lib, const char *name) {
    void *f = dlsym(lib, name);
    if (!f) f = reinterpret_cast<void *>(eglGetProcAddress(name));
    return f ? f : entry(missing);
}

// These four also say how long the array is, which a driver on the same device need not know.
// Each place in the code looks its function up once.
#define CALL1(type, name, ...) ([&] { \
    static const auto f = reinterpret_cast<type>(find(gLib1, name)); \
    return f(__VA_ARGS__); \
}())
void vertexPointer(GLint n, GLenum t, GLsizei s, const void *p, GLsizei) { CALL1(void (*)(GLint, GLenum, GLsizei, const void *), "glVertexPointer", n, t, s, p); }
void colorPointer(GLint n, GLenum t, GLsizei s, const void *p, GLsizei) { CALL1(void (*)(GLint, GLenum, GLsizei, const void *), "glColorPointer", n, t, s, p); }
void texCoordPointer(GLint n, GLenum t, GLsizei s, const void *p, GLsizei) { CALL1(void (*)(GLint, GLenum, GLsizei, const void *), "glTexCoordPointer", n, t, s, p); }
void normalPointer(GLenum t, GLsizei s, const void *p, GLsizei) { CALL1(void (*)(GLenum, GLsizei, const void *), "glNormalPointer", t, s, p); }

// What an OpenGL ES 1 context draws in. Not every driver answers that question correctly.
void setTarget1(GLenum kind, GLuint name);
void deleteTargets1(GLsizei n, const GLuint *names);
bool gEmulated; // on the Android emulator, that is, for testing

void *find1(const char *name, void *) {
    if (!strcmp(name, "glBindFramebufferOES")) return entry(setTarget1);
    if (!strcmp(name, "glDeleteFramebuffersOES")) return entry(deleteTargets1);
    if (!strcmp(name, "glVertexPointerWithDataSize")) return entry(vertexPointer);
    if (!strcmp(name, "glColorPointerWithDataSize")) return entry(colorPointer);
    if (!strcmp(name, "glTexCoordPointerWithDataSize")) return entry(texCoordPointer);
    if (!strcmp(name, "glNormalPointerWithDataSize")) return entry(normalPointer);
    return find(gLib1, name);
}

void *find2(const char *name, void *) {
    // The decoder falls back to the plain calls when it is given its own "unimplemented" function.
    if (strstr(name, "WithDataSize")) return entry(gles2_unimplemented);
    return find(gLib2, name);
}

// ---- Screen configurations ----

const EGLint kAttributes[] = {
    EGL_DEPTH_SIZE, EGL_STENCIL_SIZE, EGL_RENDERABLE_TYPE, EGL_SURFACE_TYPE, EGL_CONFIG_ID, EGL_BUFFER_SIZE,
    EGL_ALPHA_SIZE, EGL_BLUE_SIZE, EGL_GREEN_SIZE, EGL_RED_SIZE, EGL_CONFIG_CAVEAT, EGL_LEVEL,
    EGL_MAX_PBUFFER_HEIGHT, EGL_MAX_PBUFFER_PIXELS, EGL_MAX_PBUFFER_WIDTH, EGL_NATIVE_RENDERABLE,
    EGL_NATIVE_VISUAL_ID, EGL_NATIVE_VISUAL_TYPE, EGL_SAMPLES, EGL_SAMPLE_BUFFERS, EGL_TRANSPARENT_TYPE,
    EGL_TRANSPARENT_BLUE_VALUE, EGL_TRANSPARENT_GREEN_VALUE, EGL_TRANSPARENT_RED_VALUE, EGL_BIND_TO_TEXTURE_RGB,
    EGL_BIND_TO_TEXTURE_RGBA, EGL_MIN_SWAP_INTERVAL, EGL_MAX_SWAP_INTERVAL, EGL_LUMINANCE_SIZE,
    EGL_ALPHA_MASK_SIZE, EGL_COLOR_BUFFER_TYPE, EGL_CONFORMANT,
};
constexpr int kAttributeCount = sizeof(kAttributes) / sizeof(kAttributes[0]);
constexpr EGLint kEs1And2 = EGL_OPENGL_ES_BIT | EGL_OPENGL_ES2_BIT;

auto &gConfigs = *new std::vector<EGLConfig>; // the guest knows them by their place in this list
// What each is drawn with: 8 bits of red, green, blue and alpha. Finished frames are copied into RGBA textures,
// and OpenGL ES forbids copying from a surface that lacks one of the texture's channels.
auto &gDrawn = *new std::vector<EGLConfig>;

EGLint attribute(EGLConfig c, EGLint name) {
    EGLint v = 0;
    if (!eglGetConfigAttrib(gDpy, c, name, &v)) eglGetError();
    return v;
}

void listConfigs() {
    EGLint n = 0;
    eglGetConfigs(gDpy, nullptr, 0, &n);
    std::vector<EGLConfig> all(n);
    eglGetConfigs(gDpy, all.data(), n, &n);
    for (EGLConfig c : all) {
        // Guest windows are drawn in pbuffers. Android 4.2 knows no more than 8 bits per colour.
        bool usable = attribute(c, EGL_SURFACE_TYPE) & EGL_PBUFFER_BIT &&
                      (attribute(c, EGL_RENDERABLE_TYPE) & kEs1And2) == kEs1And2 && !attribute(c, EGL_SAMPLES);
        for (EGLint size : { EGL_RED_SIZE, EGL_GREEN_SIZE, EGL_BLUE_SIZE }) {
            EGLint bits = attribute(c, size);
            usable = usable && bits >= 4 && bits <= 8;
        }
        if (usable) gConfigs.push_back(c);
    }
    auto rgba = [](EGLConfig c) {
        return attribute(c, EGL_RED_SIZE) == 8 && attribute(c, EGL_GREEN_SIZE) == 8 &&
               attribute(c, EGL_BLUE_SIZE) == 8 && attribute(c, EGL_ALPHA_SIZE) == 8;
    };
    std::vector<EGLConfig> offered;
    for (EGLConfig c : gConfigs) {
        EGLConfig best = nullptr;
        int least = 0;
        for (EGLConfig d : gConfigs) {
            if (!rgba(d)) continue;
            int depth = attribute(d, EGL_DEPTH_SIZE) - attribute(c, EGL_DEPTH_SIZE);
            int stencil = attribute(d, EGL_STENCIL_SIZE) - attribute(c, EGL_STENCIL_SIZE);
            if (depth < 0 || stencil < 0 || (best && depth + stencil >= least)) continue;
            best = d;
            least = depth + stencil;
        }
        if (!best) continue;
        offered.push_back(c);
        gDrawn.push_back(rgba(c) ? c : best);
    }
    gConfigs = offered;
}

// LIGHTEMU_GL_CHECK=1 in the environment reports errors, at a cost in speed.
const bool gCheck = getenv("LIGHTEMU_GL_CHECK");

void check(const char *where) {
    if (!gCheck) return;
    static std::map<std::pair<std::string, GLenum>, int> seen;
    static std::mutex lock;
    Lock l(lock);
    for (GLenum e; (e = glGetError()) != GL_NO_ERROR;) {
        if (seen[{ where, e }]++ < 3) LOG("%s: OpenGL error 0x%x", where, e);
    }
    EGLint e = eglGetError();
    if (e != EGL_SUCCESS && seen[{ where, e }]++ < 3) LOG("%s: EGL error 0x%x", where, e);
}

// ---- What the guest makes ----

struct Context {
    EGLContext egl = EGL_NO_CONTEXT;
    int version = 0;
    GLuint target1 = 0; // of OpenGL ES 1
    bool shared = false; // its textures and so on belong to other contexts too
    std::map<GLenum, bool> enabled; // what glIsEnabled will say once all that was sent is done; guarded by RenderConn::lock
    GLDecoderContextData arrays;
    ~Context() { if (egl) eglDestroyContext(gDpy, egl); }
};

// An image that all of Android's processes can share: a window's contents, or the whole screen.
struct ColorBuffer {
    int width = 0, height = 0, users = 1;
    bool opaque = false;             // the guest's format has no alpha
    GLuint texture = 0, copy = 0;    // `copy` takes a finished frame, still upside down
    GLuint target = 0;               // framebuffer that draws in `texture`
    EGLImageKHR image = EGL_NO_IMAGE_KHR, copyImage = EGL_NO_IMAGE_KHR;
    std::mutex fenceLock;
    EGLSyncKHR fence = EGL_NO_SYNC_KHR; // the last drawing in `texture`
    ~ColorBuffer();
};

struct Window {
    int width = 0, height = 0;
    EGLSurface egl = EGL_NO_SURFACE;
    std::shared_ptr<ColorBuffer> buffer;
    ~Window() { if (egl) eglDestroySurface(gDpy, egl); }
};

// Frames whose guest was told that they are finished while they still wait to be copied (see RenderConn::answerAhead).
// Whoever wants such a colour buffer waits for the frames that were sent before it asked, and only for those: later ones
// may need the asking thread itself, which would then wait for ever.
std::mutex &gPromiseLock = *new std::mutex;
std::condition_variable &gPromiseKept = *new std::condition_variable;
auto &gPromised = *new std::map<uint32_t, std::set<uint64_t>>; // by colour buffer: the promises, numbered as they came
uint64_t gLastPromise;
auto &gWindowBuffer = *new std::map<uint32_t, uint32_t>; // as the guest has set them

void await(uint32_t buffer, uint64_t last) {
    std::unique_lock<std::mutex> l(gPromiseLock);
    gPromiseKept.wait(l, [&] {
        auto i = gPromised.find(buffer);
        return i == gPromised.end() || *i->second.begin() > last;
    });
}

void keepPromise(uint32_t buffer, uint64_t which) {
    Lock l(gPromiseLock);
    auto i = gPromised.find(buffer);
    if (i != gPromised.end()) {
        i->second.erase(which);
        if (i->second.empty()) gPromised.erase(i);
    }
    gPromiseKept.notify_all();
}

std::mutex &gLock = *new std::mutex; // guards the tables, `users` and Window::buffer
uint32_t gNext = 1;
// Never destroyed: when the process exits, threads still draw.
auto &gContexts = *new std::map<uint32_t, std::shared_ptr<Context>>;
auto &gWindows = *new std::map<uint32_t, std::shared_ptr<Window>>;
auto &gBuffers = *new std::map<uint32_t, std::shared_ptr<ColorBuffer>>;

template <class T> uint32_t add(std::map<uint32_t, std::shared_ptr<T>> &table, std::shared_ptr<T> t) {
    Lock l(gLock);
    table[gNext] = std::move(t);
    return gNext++;
}

template <class T> std::shared_ptr<T> get(std::map<uint32_t, std::shared_ptr<T>> &table, uint32_t id) {
    Lock l(gLock);
    auto i = table.find(id);
    return i == table.end() ? nullptr : i->second;
}

// Takes it out of the table; the caller lets go of it outside the lock.
template <class T> std::shared_ptr<T> take(std::map<uint32_t, std::shared_ptr<T>> &table, uint32_t id) {
    Lock l(gLock);
    auto i = table.find(id);
    if (i == table.end()) return nullptr;
    auto t = std::move(i->second);
    table.erase(i);
    return t;
}

// ANGLE's Direct3D 11 side has one record of what is set, for all contexts, and only looks again when a context is made
// current. Threads that draw by turns, each with a context of its own, would find what another one has set, and fail. So on
// Windows only one draws at a time, and tells ANGLE when it was another one before. Taken before gContextLock, and never
// while waiting for another thread. It all goes into one queue of Direct3D: as it is in order, no fences are needed either.
#ifdef _WIN32
std::recursive_mutex &gTurn = *new std::recursive_mutex;
struct Turn {
    std::lock_guard<std::recursive_mutex> l{ gTurn };
    Turn() {
        static DWORD last;
        const DWORD me = GetCurrentThreadId();
        if (last == me) return;
        last = me;
        const EGLContext c = eglGetCurrentContext();
        if (c == EGL_NO_CONTEXT) return;
        const EGLSurface draw = eglGetCurrentSurface(EGL_DRAW), read = eglGetCurrentSurface(EGL_READ);
        eglMakeCurrent(gDpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        eglMakeCurrent(gDpy, draw, read, c);
    }
};
#else
struct Turn { Turn() {} };
#endif

// ---- Our own context, which owns all colour buffers ----

EGLContext gContext;
EGLConfig gOurConfig;
EGLSurface gSurface;
std::recursive_mutex &gContextLock = *new std::recursive_mutex;
GLuint gFlip;
GLint gFlipAlpha;

class OurContext {
    std::lock_guard<std::recursive_mutex> lock{ gContextLock };
    EGLContext context = eglGetCurrentContext();
    EGLSurface draw = eglGetCurrentSurface(EGL_DRAW), read = eglGetCurrentSurface(EGL_READ);
public:
    const bool ok = context == gContext || eglMakeCurrent(gDpy, gSurface, gSurface, gContext);
    ~OurContext() {
        if (context != gContext) eglMakeCurrent(gDpy, draw, read, context);
    }
};

// In OpenGL ES 1 contexts some drivers leave an OpenGL error after making or awaiting a fence. The guest must
// not find it: SurfaceFlinger would then drop the picture.
void clearErrors(bool es2) {
    if (!es2) for (int i = 0; i < 8 && glGetError() != GL_NO_ERROR; i++) {}
}

EGLSyncKHR makeFence(bool es2 = true) {
#ifdef _WIN32
    return EGL_NO_SYNC_KHR;
#endif
    EGLSyncKHR f = eglCreateSyncKHR(gDpy, EGL_SYNC_FENCE_KHR, nullptr);
    clearErrors(es2);
    glFlush();
    return f;
}

// Some drivers can make the GPU wait only in OpenGL ES 2 contexts.
void waitFence(EGLSyncKHR f, bool es2 = true) {
    static const auto wait = reinterpret_cast<PFNEGLWAITSYNCKHRPROC>(eglGetProcAddress("eglWaitSyncKHR"));
    static const bool gpu = wait && strstr(eglQueryString(gDpy, EGL_EXTENSIONS), "EGL_KHR_wait_sync");
    if (f == EGL_NO_SYNC_KHR) return;
    if (!gpu || !es2 || wait(gDpy, f, 0) != EGL_TRUE) eglClientWaitSyncKHR(gDpy, f, 0, EGL_FOREVER_KHR);
    clearErrors(es2);
}

// Drawing that follows in the current context sees the buffer finished.
void settle(ColorBuffer &b, bool es2 = true) {
    Lock l(b.fenceLock);
    waitFence(b.fence, es2);
}

// Call in our context after changing the buffer.
void changed(ColorBuffer &b) {
    EGLSyncKHR f = makeFence();
    Lock l(b.fenceLock);
    if (b.fence != EGL_NO_SYNC_KHR) eglDestroySyncKHR(gDpy, b.fence);
    b.fence = f;
}

ColorBuffer::~ColorBuffer() {
    OurContext c;
    if (fence != EGL_NO_SYNC_KHR) eglDestroySyncKHR(gDpy, fence);
    if (image != EGL_NO_IMAGE_KHR) eglDestroyImageKHR(gDpy, image);
    if (copyImage != EGL_NO_IMAGE_KHR) eglDestroyImageKHR(gDpy, copyImage);
    if (!c.ok) return;
    glDeleteFramebuffers(1, &target);
    glDeleteTextures(1, &texture);
    glDeleteTextures(1, &copy);
}

GLuint shader(GLenum kind, const char *text) {
    GLuint s = glCreateShader(kind);
    glShaderSource(s, 1, &text, nullptr);
    glCompileShader(s);
    return s;
}

bool makeOurContext() {
    const EGLint want[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT | EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
        EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
    const EGLint version[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE }, tiny[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
    EGLConfig &config = gOurConfig;
    EGLint n = 0;
    if (!eglChooseConfig(gDpy, want, &config, 1, &n) || !n) return false;
    gContext = eglCreateContext(gDpy, config, EGL_NO_CONTEXT, version);
    gSurface = eglCreatePbufferSurface(gDpy, config, tiny);
    OurContext c;
    if (!c.ok) return false;

    gFlip = glCreateProgram();
    glAttachShader(gFlip, shader(GL_VERTEX_SHADER,
        "attribute vec2 at; varying vec2 from;\n"
        "void main() { gl_Position = vec4(at * 2.0 - 1.0, 0.0, 1.0); from = vec2(at.x, 1.0 - at.y); }"));
    glAttachShader(gFlip, shader(GL_FRAGMENT_SHADER,
        "precision mediump float; varying highp vec2 from; uniform sampler2D image; uniform float alpha;\n"
        "void main() { vec4 c = texture2D(image, from); gl_FragColor = vec4(c.rgb, max(c.a, alpha)); }"));
    glBindAttribLocation(gFlip, 0, "at");
    glLinkProgram(gFlip);
    GLint linked = 0;
    glGetProgramiv(gFlip, GL_LINK_STATUS, &linked);
    if (!linked) return false;
    glUseProgram(gFlip);
    gFlipAlpha = glGetUniformLocation(gFlip, "alpha");
    static const GLfloat corners[] = { 0, 0, 1, 0, 0, 1, 1, 1 };
    GLuint vertices;
    glGenBuffers(1, &vertices);
    glBindBuffer(GL_ARRAY_BUFFER, vertices);
    glBufferData(GL_ARRAY_BUFFER, sizeof(corners), corners, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    return true;
}

// ---- One connection ----

} // namespace

// The calls that RenderConn::answerAhead looks at. gen/*_opcodes.h have macros, the same ones for OpenGL ES 1 and 2.
enum Call : uint32_t {
    kDisable1 = 1088, kEnable1 = 1092, kGetError1 = 1105, kIsEnabled1 = 1118, kFinish1 = 1185,
    kDisable2 = 2086, kEnable2 = 2090, kGetError2 = 2108, kIsEnabled2 = 2130, kFinish2 = 2255,
    kDestroyWindow = 10011, kSetWindowBuffer = 10015, kFlushWindow = 10016, kPost = 10018, kBindTexture = 10020,
    kBindRenderbuffer = 10021, kReadBuffer = 10023, kUpdateBuffer = 10024, kUpdateBufferDma = 10034,
};

struct RenderConn final : IOStream {
    void *owner;
    std::mutex lock;
    std::condition_variable arrived;
    std::vector<uint8_t> in, out;
    size_t outAt = 0;
    bool closed = false;   // by the guest
    bool finished = false; // by us
    bool starved = false;  // the guest found `in` full

    // Most calls that want an answer get it at once, in the guest's own thread: see foresee().
    struct Foreseen {
        uint64_t at;     // where in the stream
        uint32_t op, argument;
        uint32_t buffer; // of a finished frame, or that is wanted
        bool answered;
        uint64_t promise; // that this is, or the last one to wait for
    };
    std::deque<Foreseen> foreseen;
    uint64_t sent = 0;         // bytes of the stream that foresee() has seen
    uint32_t head[5];          // the packet it is in: call, size, and up to three arguments
    uint32_t headBytes = 0;
    uint64_t packetLeft = 0;
    int calm = 0;              // how often in a row glGetError found nothing
    GLenum lateError = GL_NO_ERROR;

#ifdef LIGHTEMU_STATS
    int64_t sentAt = 0, repliedAt = 0;
    uint32_t op = 0;
#endif

    // Of the drawing thread:
    std::vector<uint8_t> reply;
    GLESv1Decoder gl1;
    GLESv2Decoder gl2;
    renderControl_decoder_context_t control;
    std::shared_ptr<Context> context;
    std::shared_ptr<Window> draw, read;
    EGLSurface nowhere = EGL_NO_SURFACE;

    explicit RenderConn(void *o) : IOStream(1024), owner(o) {}

    void wake() { // with `lock` held, so that close() can rely on it
        if (!closed) gHost.wake(owner);
    }

    // IOStream, through which the decoders answer
    void *allocBuffer(size_t n) override {
        if (reply.size() < n) reply.resize(n);
        return reply.data();
    }
    int commitBuffer(size_t n) override {
        Lock l(lock);
        if (outAt == out.size()) { out.clear(); outAt = 0; }
#ifdef LIGHTEMU_STATS
        stat("reply after send", sentAt);
        stat(("reply to " + std::to_string(op)).c_str(), sentAt);
        repliedAt = nanos();
#endif
        out.insert(out.end(), reply.begin(), reply.begin() + n);
        wake();
        return n;
    }
    const unsigned char *readRaw(void *, size_t *) override { return nullptr; }
    void *getDmaForReading(uint64_t) override { return nullptr; }
    void unlockDma(uint64_t) override {}
    void onSave(android::base::Stream *) override {}
    unsigned char *onLoad(android::base::Stream *) override { return nullptr; }

    // Waits for more data and adds it to `to`. False once the guest has closed.
    bool more(std::vector<uint8_t> &to) {
        std::unique_lock<std::mutex> l(lock);
        arrived.wait(l, [&] { return closed || !in.empty(); });
        if (in.empty()) return false;
        if (to.empty()) to.swap(in); else to.insert(to.end(), in.begin(), in.end());
        in.clear();
        if (starved) { starved = false; wake(); }
        return true;
    }

    void run();
    void serve();
    void foresee(const uint8_t *data, size_t size);
    void answerAhead(uint64_t packet);
    void doForeseen(const Foreseen &f);
    bool makeCurrent(std::shared_ptr<Context> c, std::shared_ptr<Window> d, std::shared_ptr<Window> r);
};

namespace {

thread_local RenderConn *self;

void setTarget1(GLenum kind, GLuint name) {
    if (self->context) self->context->target1 = name;
    CALL1(void (*)(GLenum, GLuint), "glBindFramebufferOES", kind, name);
}

void deleteTargets1(GLsizei n, const GLuint *names) {
    // Deleting the one in use goes back to the window.
    if (self->context && std::find(names, names + n, self->context->target1) != names + n) setTarget1(GL_FRAMEBUFFER, 0);
    // The Android emulator's own OpenGL ES 1 driver crashes in this call.
    if (!gEmulated) CALL1(void (*)(GLsizei, const GLuint *), "glDeleteFramebuffersOES", n, names);
}

// ---- The guest's window system calls ----

GLint rcGetRendererVersion() { return 1; }

EGLint rcGetEGLVersion(EGLint *major, EGLint *minor) {
    *major = 1;
    *minor = 4;
    return EGL_TRUE;
}

EGLint answer(const std::string &s, void *buffer, EGLint size) {
    EGLint need = s.size() + 1;
    if (!buffer || need > size) return -need;
    memcpy(buffer, s.c_str(), need);
    return need;
}

EGLint rcQueryEGLString(EGLenum name, void *buffer, EGLint size) {
    switch (name) {
    case EGL_VENDOR: return answer("LightEMU", buffer, size);
    case EGL_VERSION: return answer("1.4", buffer, size);
    case EGL_CLIENT_APIS: return answer("OpenGL_ES", buffer, size);
    // The guest's driver adds what it does itself.
    case EGL_EXTENSIONS: return answer("EGL_KHR_image_base EGL_KHR_gl_texture_2D_image ", buffer, size);
    }
    return 0;
}

// The guest's driver can pass on only these, and apps crash if told of more.
const auto &kExtensions = *new std::set<std::string>{
    "GL_OES_EGL_image", "GL_OES_EGL_image_external", "GL_OES_depth24", "GL_OES_depth32", "GL_OES_element_index_uint",
    "GL_OES_texture_float", "GL_OES_texture_float_linear", "GL_OES_compressed_ETC1_RGB8_texture",
    "GL_OES_depth_texture", "GL_OES_packed_depth_stencil", "GL_OES_rgb8_rgba8", "GL_OES_texture_npot",
    "GL_OES_standard_derivatives", "GL_EXT_texture_format_BGRA8888", "GL_EXT_texture_filter_anisotropic",
    "GL_OES_framebuffer_object", "GL_OES_draw_texture", "GL_OES_blend_subtract", "GL_OES_blend_equation_separate",
    "GL_OES_blend_func_separate", "GL_OES_texture_cube_map", "GL_OES_point_sprite", "GL_OES_point_size_array",
    "GL_OES_stencil_wrap", "GL_OES_byte_coordinates", "GL_OES_fixed_point", "GL_OES_single_precision",
    "GL_OES_matrix_get", "GL_OES_read_format", "GL_OES_stencil8", "GL_OES_query_matrix", "GL_OES_texture_env_crossbar",
    "GL_OES_texture_mirrored_repeat",
};

EGLint rcGetGLString(EGLenum name, void *buffer, EGLint size) {
    if (!self->context) return answer("", buffer, size);
    auto text = reinterpret_cast<const char *>(glGetString(name));
    std::string s = text ? text : "";
    if (name == GL_VERSION) {
        s = self->context->version == 1 ? "OpenGL ES-CM 1.1" : "OpenGL ES 2.0";
    } else if (name == GL_EXTENSIONS) {
        std::string known;
        for (size_t at = 0, end; at < s.size(); at = end + 1) {
            end = std::min(s.find(' ', at), s.size());
            std::string e = s.substr(at, end - at);
            if (kExtensions.count(e)) known += e + " ";
        }
        s = known + "ANDROID_EMU_gles_max_version_2 ";
    } else if (name == GL_SHADING_LANGUAGE_VERSION) {
        s = "OpenGL ES GLSL ES 1.00";
    }
    return answer(s, buffer, size);
}

EGLint rcGetNumConfigs(uint32_t *attributes) {
    if (attributes) *attributes = kAttributeCount;
    return gConfigs.size();
}

EGLint rcGetConfigs(uint32_t bytes, GLuint *out) {
    uint32_t need = (gConfigs.size() + 1) * sizeof(kAttributes);
    if (!out || bytes < need) return -static_cast<EGLint>(need);
    memcpy(out, kAttributes, sizeof(kAttributes));
    out += kAttributeCount;
    for (EGLConfig c : gConfigs) {
        for (EGLint a : kAttributes) {
            EGLint v = attribute(c, a);
            if (a == EGL_SURFACE_TYPE) v = EGL_WINDOW_BIT | EGL_PBUFFER_BIT;
            if (a == EGL_RENDERABLE_TYPE || a == EGL_CONFORMANT) v &= kEs1And2;
            *out++ = v;
        }
    }
    return gConfigs.size();
}

EGLint rcChooseConfig(EGLint *attributes, uint32_t bytes, uint32_t *out, uint32_t room) {
    std::vector<EGLint> want;
    for (uint32_t i = 0; i + 1 < bytes / 4 && attributes[i] != EGL_NONE; i += 2) {
        EGLint name = attributes[i], value = attributes[i + 1];
        if (name == EGL_SURFACE_TYPE || name == EGL_RECORDABLE_ANDROID || name == EGL_FRAMEBUFFER_TARGET_ANDROID) continue;
        if (name == EGL_RENDERABLE_TYPE && value != EGL_DONT_CARE && value & ~kEs1And2) return 0;
        want.insert(want.end(), { name, value });
    }
    want.insert(want.end(), { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_NONE });
    EGLint n = 0;
    if (!eglChooseConfig(gDpy, want.data(), nullptr, 0, &n)) return -eglGetError();
    std::vector<EGLConfig> found(n);
    eglChooseConfig(gDpy, want.data(), found.data(), n, &n);
    EGLint count = 0;
    for (EGLint i = 0; i < n; i++) {
        auto at = std::find(gConfigs.begin(), gConfigs.end(), found[i]);
        if (at == gConfigs.end()) continue;
        if (out && room) {
            if (count >= static_cast<EGLint>(room)) break;
            out[count] = at - gConfigs.begin();
        }
        count++;
    }
    return count;
}

EGLint rcGetFBParam(EGLint what) {
    switch (what) {
    case FB_WIDTH: return gHost.width;
    case FB_HEIGHT: return gHost.height;
    case FB_XDPI: case FB_YDPI: return 72;
    case FB_FPS: return 60;
    case FB_MIN_SWAP_INTERVAL: case FB_MAX_SWAP_INTERVAL: return 1;
    }
    return 0;
}

uint32_t rcCreateContext(uint32_t config, uint32_t share, uint32_t version) {
    if (config >= gConfigs.size() || version < 1 || version > 2) return 0;
    auto shared = get(gContexts, share);
    if (share && !shared) return 0;
    const EGLint attributes[] = { EGL_CONTEXT_CLIENT_VERSION, static_cast<EGLint>(version), EGL_NONE };
    auto c = std::make_shared<Context>();
    c->version = version;
    c->egl = eglCreateContext(gDpy, gDrawn[config], shared ? shared->egl : EGL_NO_CONTEXT, attributes);
    c->shared = share;
    if (shared) shared->shared = true;
    if (c->egl == EGL_NO_CONTEXT) {
        LOG("no context: EGL error 0x%x", eglGetError());
        return 0;
    }
    return add(gContexts, std::move(c));
}

void rcDestroyContext(uint32_t id) { take(gContexts, id); }

uint32_t rcCreateWindowSurface(uint32_t config, uint32_t width, uint32_t height) {
    if (config >= gConfigs.size() || !width || !height || width > 8192 || height > 8192) return 0;
    auto w = std::make_shared<Window>();
    w->width = width;
    w->height = height;
    const EGLint size[] = { EGL_WIDTH, w->width, EGL_HEIGHT, w->height, EGL_NONE };
    w->egl = eglCreatePbufferSurface(gDpy, gDrawn[config], size);
    if (w->egl == EGL_NO_SURFACE) {
        LOG("no %ux%u surface: EGL error 0x%x", width, height, eglGetError());
        return 0;
    }
    return add(gWindows, std::move(w));
}

void rcDestroyWindowSurface(uint32_t id) { take(gWindows, id); }

GLuint makeTexture(int width, int height, EGLImageKHR *image) {
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    const EGLint keep[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
    *image = eglCreateImageKHR(gDpy, gContext, EGL_GL_TEXTURE_2D_KHR,
                               reinterpret_cast<EGLClientBuffer>(static_cast<uintptr_t>(t)), keep);
    return t;
}

uint32_t rcCreateColorBuffer(uint32_t width, uint32_t height, GLenum format) {
    if (!width || !height || width > 8192 || height > 8192) return 0;
    auto b = std::make_shared<ColorBuffer>();
    b->width = width;
    b->height = height;
    // All are kept as RGBA: every device can draw in that and share it.
    b->opaque = format == GL_RGB || format == GL_RGB565 || format == GL_RGB8_OES;
    OurContext c;
    if (!c.ok) return 0;
    b->texture = makeTexture(width, height, &b->image);
    b->copy = makeTexture(width, height, &b->copyImage);
    glGenFramebuffers(1, &b->target);
    glBindFramebuffer(GL_FRAMEBUFFER, b->target);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, b->texture, 0);
    if (b->image == EGL_NO_IMAGE_KHR || b->copyImage == EGL_NO_IMAGE_KHR ||
        glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        LOG("no %ux%u colour buffer: EGL error 0x%x", width, height, eglGetError());
        return 0;
    }
    glClearColor(0, 0, 0, b->opaque);
    glClear(GL_COLOR_BUFFER_BIT);
    changed(*b);
    return add(gBuffers, std::move(b));
}

uint32_t rcCreateColorBufferDMA(uint32_t width, uint32_t height, GLenum format, int) {
    return rcCreateColorBuffer(width, height, format);
}

int rcOpenColorBuffer2(uint32_t id) {
    Lock l(gLock);
    auto i = gBuffers.find(id);
    if (i == gBuffers.end()) return -1;
    i->second->users++;
    return 0;
}

void rcOpenColorBuffer(uint32_t id) { rcOpenColorBuffer2(id); }

void rcCloseColorBuffer(uint32_t id) {
    std::shared_ptr<ColorBuffer> last;
    Lock l(gLock);
    auto i = gBuffers.find(id);
    if (i == gBuffers.end() || --i->second->users > 0) return;
    last = std::move(i->second);
    gBuffers.erase(i);
}

void rcSetWindowColorBuffer(uint32_t window, uint32_t buffer) {
    auto w = get(gWindows, window);
    auto b = get(gBuffers, buffer);
    if (!w) return;
    Lock l(gLock);
    w->buffer.swap(b);
}

// The guest has finished a frame: copies it out of the pbuffer and turns it the right way up.
int rcFlushWindowColorBuffer(uint32_t window) {
    TIMED("flush");
    auto w = get(gWindows, window);
    std::shared_ptr<ColorBuffer> b;
    if (w) { Lock l(gLock); b = w->buffer; }
    if (!b || !self->context || self->draw != w || b->width != w->width || b->height != w->height) return -1;

    // OpenGL ES 1 and 2 share all names used here, apart from the framebuffer ones.
    const bool es2 = self->context->version > 1;
    GLint bound = 0, target = 0;
    check("before the end of a frame");
    auto drawIn = [&](GLuint name) {
        if (es2) glBindFramebuffer(GL_FRAMEBUFFER, name);
        else CALL1(void (*)(GLenum, GLuint), "glBindFramebufferOES", GL_FRAMEBUFFER, name);
    };
    if (es2) glGetIntegerv(GL_FRAMEBUFFER_BINDING, &target);
    else target = self->context->target1;
    if (target) drawIn(0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &bound);
    GLuint t;
    glGenTextures(1, &t);
    glBindTexture(GL_TEXTURE_2D, t);
    glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, b->copyImage);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, w->width, w->height);
    glBindTexture(GL_TEXTURE_2D, bound);
    glDeleteTextures(1, &t);
    if (target) drawIn(target);
    check("copying a frame");
    EGLSyncKHR copied = makeFence(es2);

    {
        OurContext c;
        if (!c.ok) return -1;
        waitFence(copied);
        settle(*b);
        glBindFramebuffer(GL_FRAMEBUFFER, b->target);
        glViewport(0, 0, b->width, b->height);
        glBindTexture(GL_TEXTURE_2D, b->copy);
        glUniform1f(gFlipAlpha, b->opaque);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        check("turning a frame");
        changed(*b);
    }
    if (copied != EGL_NO_SYNC_KHR) eglDestroySyncKHR(gDpy, copied);
    return 0;
}

void rcFlushWindowColorBufferAsync(uint32_t window) { rcFlushWindowColorBuffer(window); }

EGLint rcMakeCurrent(uint32_t context, uint32_t draw, uint32_t read) {
    TIMED("makeCurrent");
    auto c = get(gContexts, context);
    auto d = get(gWindows, draw), r = get(gWindows, read);
    if ((context && !c) || (draw && !d) || (read && !r)) return EGL_FALSE;
    return self->makeCurrent(std::move(c), std::move(d), std::move(r));
}

// Reads the whole buffer as RGBA, the top row first.
bool readAll(ColorBuffer &b, std::vector<uint8_t> &pixels) {
    OurContext c;
    if (!c.ok) return false;
    pixels.resize(static_cast<size_t>(b.width) * b.height * 4);
    settle(b);
    glBindFramebuffer(GL_FRAMEBUFFER, b.target);
    glReadPixels(0, 0, b.width, b.height, GL_RGBA, GL_UNSIGNED_BYTE, pixels.data());
    check("reading a colour buffer");
    return true;
}

// The guest's screen in a window of the app. All of it belongs to our context and its lock.
EGLSurface gWindow = EGL_NO_SURFACE;
std::shared_ptr<ColorBuffer> &gShown = *new std::shared_ptr<ColorBuffer>; // the last frame
std::atomic<int> gFrames;

void drawWindow() {
    TIMED("drawWindow");
    if (gWindow == EGL_NO_SURFACE || !gShown) return;
    OurContext c;
    if (!c.ok || !eglMakeCurrent(gDpy, gWindow, gWindow, gContext)) return;
    EGLint w = 0, h = 0;
    eglQuerySurface(gDpy, gWindow, EGL_WIDTH, &w);
    eglQuerySurface(gDpy, gWindow, EGL_HEIGHT, &h);
    eglSwapInterval(gDpy, 0); // the guest has its own rhythm and must not wait here
    settle(*gShown);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, w, h);
    glBindTexture(GL_TEXTURE_2D, gShown->texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glUniform1f(gFlipAlpha, 1);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    TIMED("swap+restore");
    if (!eglSwapBuffers(gDpy, gWindow)) LOG("cannot show a frame: EGL error 0x%x", eglGetError());
    eglMakeCurrent(gDpy, gSurface, gSurface, gContext);
}

void rcFBPost(uint32_t id) {
    TIMED("post");
    statFrame();
    static std::mutex posting;
    static auto &pixels = *new std::vector<uint8_t>;
    auto b = get(gBuffers, id);
    if (!b) return;
    {
        std::lock_guard<std::recursive_mutex> l(gContextLock);
        gShown = b;
        drawWindow();
    }
    gFrames++;
    if (!gHost.post) return;
    Lock l(posting);
    if (readAll(*b, pixels)) gHost.post(pixels.data(), b->width, b->height);
}

void rcFBSetSwapInterval(EGLint) {}

void rcBindTexture(uint32_t id) {
    TIMED("bindTexture");
    auto b = get(gBuffers, id);
    if (!b || !self->context) return;
    check("before binding a colour buffer");
    settle(*b, self->context->version > 1);
    check("waiting for a colour buffer");
    glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, b->image);
    check("binding a colour buffer");
}

void rcBindRenderbuffer(uint32_t id) {
    auto b = get(gBuffers, id);
    if (!b || !self->context) return;
    settle(*b, self->context->version > 1);
    glEGLImageTargetRenderbufferStorageOES(GL_RENDERBUFFER, b->image);
}

EGLint rcColorBufferCacheFlush(uint32_t, EGLint, int) { return 0; }

// Bytes per pixel of the formats Android's software drawing uses, or 0.
int pixelBytes(GLenum format, GLenum type) {
    if (type == GL_UNSIGNED_SHORT_5_6_5 || type == GL_UNSIGNED_SHORT_4_4_4_4 || type == GL_UNSIGNED_SHORT_5_5_5_1) return 2;
    if (type != GL_UNSIGNED_BYTE) return format == GL_RGB565 ? 2 : 0;
    switch (format) {
    case GL_RGBA: case GL_BGRA_EXT: return 4;
    case GL_RGB: return 3;
    case GL_RGB565: return 2;
    }
    return 0;
}

GLenum packedType(GLenum format, GLenum type) { return format == GL_RGB565 ? GL_UNSIGNED_SHORT_5_6_5 : type; }

uint8_t widen(unsigned v, int bits) { return v * 255 / ((1 << bits) - 1); }

bool inside(const ColorBuffer &b, GLint x, GLint y, GLint w, GLint h) {
    return x >= 0 && y >= 0 && w > 0 && h > 0 && w <= b.width - x && h <= b.height - y;
}

void rcReadColorBuffer(uint32_t id, GLint x, GLint y, GLint w, GLint h, GLenum format, GLenum type, void *out) {
    auto b = get(gBuffers, id);
    const int size = pixelBytes(format, type);
    std::vector<uint8_t> all;
    if (!b || !out || !size || !inside(*b, x, y, w, h) || !readAll(*b, all)) return;
    type = packedType(format, type);
    auto to = static_cast<uint8_t *>(out);
    for (GLint row = y; row < y + h; row++) {
        const uint8_t *p = &all[(static_cast<size_t>(row) * b->width + x) * 4];
        for (GLint i = 0; i < w; i++, p += 4, to += size) {
            if (size == 2) {
                uint16_t v = type == GL_UNSIGNED_SHORT_5_6_5 ? p[0] >> 3 << 11 | p[1] >> 2 << 5 | p[2] >> 3
                    : type == GL_UNSIGNED_SHORT_4_4_4_4 ? p[0] >> 4 << 12 | p[1] >> 4 << 8 | p[2] >> 4 << 4 | p[3] >> 4
                    : p[0] >> 3 << 11 | p[1] >> 3 << 6 | p[2] >> 3 << 1 | p[3] >> 7;
                memcpy(to, &v, 2);
            } else {
                const bool bgr = format == GL_BGRA_EXT;
                to[0] = p[bgr ? 2 : 0];
                to[1] = p[1];
                to[2] = p[bgr ? 0 : 2];
                if (size == 4) to[3] = p[3];
            }
        }
    }
}

int rcUpdateColorBuffer(uint32_t id, GLint x, GLint y, GLint w, GLint h, GLenum format, GLenum type, void *in) {
    auto b = get(gBuffers, id);
    const int size = pixelBytes(format, type);
    if (!b || !in || !size || !inside(*b, x, y, w, h)) return -1;
    type = packedType(format, type);
    const uint8_t *pixels = static_cast<uint8_t *>(in);
    std::vector<uint8_t> rgba;
    if (format != GL_RGBA || size != 4 || b->opaque) {
        const size_t count = static_cast<size_t>(w) * h;
        rgba.resize(count * 4);
        uint8_t *to = rgba.data();
        for (size_t i = 0; i < count; i++, pixels += size, to += 4) {
            if (size == 2) {
                uint16_t v;
                memcpy(&v, pixels, 2);
                if (type == GL_UNSIGNED_SHORT_5_6_5) {
                    to[0] = widen(v >> 11, 5); to[1] = widen(v >> 5 & 63, 6); to[2] = widen(v & 31, 5); to[3] = 255;
                } else if (type == GL_UNSIGNED_SHORT_4_4_4_4) {
                    to[0] = widen(v >> 12, 4); to[1] = widen(v >> 8 & 15, 4); to[2] = widen(v >> 4 & 15, 4); to[3] = widen(v & 15, 4);
                } else {
                    to[0] = widen(v >> 11, 5); to[1] = widen(v >> 6 & 31, 5); to[2] = widen(v >> 1 & 31, 5); to[3] = v & 1 ? 255 : 0;
                }
            } else {
                const bool bgr = format == GL_BGRA_EXT;
                to[0] = pixels[bgr ? 2 : 0];
                to[1] = pixels[1];
                to[2] = pixels[bgr ? 0 : 2];
                to[3] = size == 4 ? pixels[3] : 255;
            }
            if (b->opaque) to[3] = 255;
        }
        pixels = rgba.data();
    }
    OurContext c;
    if (!c.ok) return -1;
    settle(*b);
    glBindTexture(GL_TEXTURE_2D, b->texture);
    glTexSubImage2D(GL_TEXTURE_2D, 0, x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    check("updating a colour buffer");
    changed(*b);
    return 0;
}

int rcUpdateColorBufferDMA(uint32_t id, GLint x, GLint y, GLint w, GLint h, GLenum format, GLenum type, void *in, uint32_t) {
    return rcUpdateColorBuffer(id, x, y, w, h, format, type, in);
}

// Android 4.2's driver makes none of these calls.
uint32_t rcCreateClientImage(uint32_t, EGLenum, GLuint) { return 0; }
int rcDestroyClientImage(uint32_t) { return EGL_FALSE; }
void rcSelectChecksumHelper(uint32_t, uint32_t) {}
void rcCreateSyncKHR(EGLenum, EGLint *, uint32_t, int, uint64_t *sync, uint64_t *thread) { *sync = *thread = 0; }
EGLint rcClientWaitSyncKHR(uint64_t, EGLint, uint64_t) { return EGL_CONDITION_SATISFIED_KHR; }
int rcDestroySyncKHR(uint64_t) { return 0; }
void rcSetPuid(uint64_t) {}
void rcWaitSyncKHR(uint64_t, EGLint) {}

void setUp(renderControl_decoder_context_t &c) {
#define USE(f) c.f = f
    USE(rcGetRendererVersion); USE(rcGetEGLVersion); USE(rcQueryEGLString); USE(rcGetGLString); USE(rcGetNumConfigs);
    USE(rcGetConfigs); USE(rcChooseConfig); USE(rcGetFBParam); USE(rcCreateContext); USE(rcDestroyContext);
    USE(rcCreateWindowSurface); USE(rcDestroyWindowSurface); USE(rcCreateColorBuffer); USE(rcOpenColorBuffer);
    USE(rcCloseColorBuffer); USE(rcSetWindowColorBuffer); USE(rcFlushWindowColorBuffer); USE(rcMakeCurrent);
    USE(rcFBPost); USE(rcFBSetSwapInterval); USE(rcBindTexture); USE(rcBindRenderbuffer); USE(rcColorBufferCacheFlush);
    USE(rcReadColorBuffer); USE(rcUpdateColorBuffer); USE(rcOpenColorBuffer2); USE(rcCreateClientImage);
    USE(rcDestroyClientImage); USE(rcSelectChecksumHelper); USE(rcCreateSyncKHR); USE(rcClientWaitSyncKHR);
    USE(rcFlushWindowColorBufferAsync); USE(rcDestroySyncKHR); USE(rcSetPuid); USE(rcUpdateColorBufferDMA);
    USE(rcCreateColorBufferDMA); USE(rcWaitSyncKHR);
#undef USE
}

} // namespace

bool RenderConn::makeCurrent(std::shared_ptr<Context> c, std::shared_ptr<Window> d, std::shared_ptr<Window> r) {
    EGLSurface ds = d ? d->egl : EGL_NO_SURFACE, rs = r ? r->egl : EGL_NO_SURFACE;
    if (c && (!d || !r)) { // a context without a window still needs some surface
        if (nowhere == EGL_NO_SURFACE) {
            const EGLint tiny[] = { EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE };
            EGLint id = 0, n = 0;
            EGLConfig config;
            eglQueryContext(gDpy, c->egl, EGL_CONFIG_ID, &id);
            const EGLint same[] = { EGL_CONFIG_ID, id, EGL_NONE };
            if (eglChooseConfig(gDpy, same, &config, 1, &n) && n) nowhere = eglCreatePbufferSurface(gDpy, config, tiny);
        }
        ds = rs = nowhere;
    }
    if (!eglMakeCurrent(gDpy, c ? ds : EGL_NO_SURFACE, c ? rs : EGL_NO_SURFACE, c ? c->egl : EGL_NO_CONTEXT)) {
        LOG("cannot switch context: EGL error 0x%x", eglGetError());
        return false;
    }
    context = std::move(c);
    draw = std::move(d);
    read = std::move(r);
    gl1.setContextData(context ? &context->arrays : nullptr);
    gl2.setContextData(context ? &context->arrays : nullptr);
    return true;
}

// Those of glEnable that mean the same in OpenGL ES 1 and 2, and do not depend on the texture unit.
bool isTracked(GLenum what) {
    return what == GL_BLEND || what == GL_CULL_FACE || what == GL_DEPTH_TEST || what == GL_STENCIL_TEST || what == GL_SCISSOR_TEST;
}

// The guest stops at each call that has an answer until this side has done all before it, which takes several
// threads and longer than the work itself. So these are answered as soon as they are sent, and done later in their turn:
//   the end of a frame   others that want it wait: see await()
//   glGetError           an error is reported one call later. Not before many calls in a row found none, as
//                        programs that test what works do so when they start
//   glIsEnabled          from what was sent
//   glFinish             only for a context that shares nothing, so that nobody can tell
// Called with `lock` held. The context may be looked at, as the guest waits whenever that changes.
// `head` holds the packet. The guest reads the answer after it has sent all, so there is no need to wake it.
void RenderConn::answerAhead(uint64_t packet) {
    Foreseen f{ packet, head[0], head[2], 0, true, 0 };
    uint32_t answer = 0;
    size_t size = 4;
    switch (head[0]) {
    case kSetWindowBuffer: {
        Lock l(gPromiseLock);
        gWindowBuffer[head[2]] = head[3];
        return;
    }
    case kPost: case kBindTexture: case kBindRenderbuffer: case kReadBuffer: case kUpdateBuffer: case kUpdateBufferDma: {
        Lock l(gPromiseLock);
        if (!gPromised.count(head[2])) return;
        f.buffer = head[2];
        f.promise = gLastPromise;
        foreseen.push_back(f);
        return;
    }
    case kDestroyWindow: {
        Lock l(gPromiseLock);
        gWindowBuffer.erase(head[2]);
        return;
    }
    case kFlushWindow: {
        Lock l(gPromiseLock);
        auto i = gWindowBuffer.find(head[2]);
        if (i == gWindowBuffer.end() || !i->second) return;
        f.buffer = i->second;
        gPromised[f.buffer].insert(f.promise = ++gLastPromise);
        break;
    }
    case kEnable1: case kEnable2: case kDisable1: case kDisable2:
        if (context && isTracked(head[2])) context->enabled[head[2]] = head[0] == kEnable1 || head[0] == kEnable2;
        return;
    case kIsEnabled1: case kIsEnabled2: {
        if (!context || !isTracked(head[2])) return;
        auto i = context->enabled.find(head[2]); // off at first
        answer = i != context->enabled.end() && i->second;
        size = 1;
        break;
    }
    case kGetError1: case kGetError2:
        f.answered = calm >= 100;
        if (!f.answered) break;
        answer = lateError;
        lateError = GL_NO_ERROR;
        break;
    case kFinish1: case kFinish2:
        if (!context || context->shared) return;
        break;
    default:
        return;
    }
    foreseen.push_back(f);
    if (!f.answered) return;
    if (outAt == out.size()) { out.clear(); outAt = 0; }
    auto p = reinterpret_cast<const uint8_t *>(&answer);
    out.insert(out.end(), p, p + size);
}

// Follows the stream from packet to packet. Called with `lock` held.
void RenderConn::foresee(const uint8_t *data, size_t size) {
    if (sent < 4) { // the flags
        size_t n = std::min<size_t>(4 - sent, size);
        sent += n; data += n; size -= n;
    }
    while (size) {
        if (!packetLeft || headBytes < std::min<uint64_t>(sizeof(head), headBytes + packetLeft)) {
            // At least the call and its size, then as many arguments as it has.
            size_t want = headBytes < 8 ? 8 - headBytes : std::min<uint64_t>(sizeof(head) - headBytes, packetLeft);
            size_t n = std::min(want, size);
            memcpy(reinterpret_cast<uint8_t *>(head) + headBytes, data, n);
            const bool begun = headBytes >= 8;
            headBytes += n; sent += n; data += n; size -= n;
            if (begun) packetLeft -= n;
            else if (headBytes == 8) packetLeft = head[1] > 8 ? head[1] - 8 : 0;
            if (headBytes < 8) return;
        } else {
            size_t n = std::min<uint64_t>(packetLeft, size);
            packetLeft -= n; sent += n; data += n; size -= n;
        }
        if (!packetLeft) {
            answerAhead(sent - std::max<uint32_t>(head[1], 8));
            headBytes = 0;
        }
    }
}

// Later, in the drawing thread.
void RenderConn::doForeseen(const Foreseen &f) {
    switch (f.op) {
    case kFlushWindow:
        rcFlushWindowColorBuffer(f.argument);
        keepPromise(f.buffer, f.promise);
        break;
    case kGetError1: case kGetError2:
    {
        GLenum e = glGetError();
        {
            Lock l(lock);
            if (!f.answered && !e) std::swap(e, lateError);
            calm = e ? 0 : calm + 1;
            if (f.answered && e) lateError = e;
        }
        if (!f.answered) {
            memcpy(allocBuffer(4), &e, 4);
            commitBuffer(4);
        }
        break;
    }
    }
}

void RenderConn::serve() {
    std::vector<uint8_t> data;
    uint64_t before = 0; // bytes of the stream that are gone from `data`
    size_t at = 4; // the stream starts with four bytes of flags that mean nothing now
    ChecksumCalculator none;
    while (more(data)) {
        while (data.size() >= at + 8) {
            uint32_t size;
            memcpy(&size, &data[at + 4], 4);
            if (size < 8 || size > kMaxPacket) {
                LOG("damaged stream: a packet of %u bytes", size);
                return;
            }
            if (size > data.size() - at) {
                data.reserve(at + size);
                break;
            }
            const size_t begin = at;
            size_t end = data.size();
            {
                Foreseen f{};
                {
                    Lock l(lock);
                    if (!foreseen.empty()) {
                        if (foreseen.front().at == before + at) {
                            f = foreseen.front();
                            foreseen.pop_front();
                        } else {
                            end = std::min<uint64_t>(end, foreseen.front().at - before);
                        }
                    }
                }
                if (f.op >= kPost) { // it wants a buffer: once that is there, it is done like any other call
                    await(f.buffer, f.promise);
                    continue;
                }
                if (f.op) {
                    Turn turn;
                    doForeseen(f);
                    at += size;
                    continue;
                }
            }
#ifdef LIGHTEMU_STATS
            end = at + size; // one at a time, to know which it is
            memcpy(&op, &data[at], 4);
#endif
            Turn turn;
            at += gl1.decode(&data[at], end - at, this, &none);
            if (at < end) at += gl2.decode(&data[at], end - at, this, &none);
            if (at < end) at += control.decode(&data[at], end - at, this, &none);
            if (at == begin) {
                uint32_t code;
                memcpy(&code, &data[at], 4);
                LOG("unknown call %u", code);
                return;
            }
        }
        if (at == data.size()) { before += at; data.clear(); at = 0; }
        else if (at > data.size() / 2) { before += at; data.erase(data.begin(), data.begin() + at); at = 0; }
    }
}

#ifdef _WIN32
void beDrawing() { SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL); }
#else
// The emulated cores have the two fastest cores to themselves (see take_fast_cores in qemu/app.c); drawing goes on the rest.
void beDrawing() {
    pthread_setname_np(pthread_self(), "drawing");
    cpu_set_t taken, rest;
    const int n = std::min<long>(sysconf(_SC_NPROCESSORS_CONF), CPU_SETSIZE);
    if (sched_getaffinity(0, sizeof(taken), &taken) != 0) return;
    CPU_ZERO(&rest);
    for (int i = 0; i < n; i++) if (!CPU_ISSET(i, &taken)) CPU_SET(i, &rest);
    if (CPU_COUNT(&rest) >= 2) sched_setaffinity(0, sizeof(rest), &rest);
}
#endif

void RenderConn::run() {
    self = this;
    beDrawing();
    gl1.initGL(find1, nullptr);
    gl2.initGL(find2, nullptr);
    setUp(control);
    serve();
    { // Nobody shall wait for frames that never come.
        Lock l(lock);
        for (const Foreseen &f : foreseen) if (f.op == kFlushWindow) keepPromise(f.buffer, f.promise);
        foreseen.clear();
        finished = true;
    }
    {
        Turn turn;
        makeCurrent(nullptr, nullptr, nullptr);
        if (nowhere != EGL_NO_SURFACE) eglDestroySurface(gDpy, nowhere);
        eglReleaseThread();
    }

    std::unique_lock<std::mutex> l(lock);
    finished = true;
    wake();
    arrived.wait(l, [&] { return closed; });
    l.unlock();
    delete this;
}

namespace {

int start(const RenderHost *host) {
    gHost = *host;
    gLib1 = dlopen(kLibrary1, RTLD_NOW);
    gLib2 = dlopen(kLibrary2, RTLD_NOW);
    gDpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!gLib1 || !gLib2 || !eglInitialize(gDpy, nullptr, nullptr)) {
        LOG("this device offers no OpenGL ES");
        return -1;
    }
    listConfigs();
    if (gConfigs.empty() || !makeOurContext()) {
        LOG("this device's OpenGL ES cannot be used: EGL error 0x%x", eglGetError());
        return -1;
    }
    OurContext c;
    gEmulated = strstr(reinterpret_cast<const char *>(glGetString(GL_RENDERER)), "Android Emulator");
    LOG("%s, %s, %zu configurations", glGetString(GL_RENDERER), glGetString(GL_VERSION), gConfigs.size());
    return 0;
}

RenderConn *open(void *owner) {
    auto c = new RenderConn(owner);
    std::thread(&RenderConn::run, c).detach();
    return c;
}

// The connection's own thread deletes it.
void close(RenderConn *c) {
    Lock l(c->lock);
    c->closed = true;
    c->arrived.notify_all();
}

size_t send(RenderConn *c, const void *data, size_t size) {
    Lock l(c->lock);
    if (c->finished) return size; // nobody listens; the guest learns of it from poll
    size = std::min(size, kMaxIn - c->in.size());
    if (!size) c->starved = true;
    auto p = static_cast<const uint8_t *>(data);
#ifdef LIGHTEMU_STATS
    if (c->in.empty()) stat("batches", nanos());
    c->sentAt = nanos();
#endif
    c->in.insert(c->in.end(), p, p + size);
    c->foresee(p, size);
    c->arrived.notify_all();
    return size;
}

size_t receive(RenderConn *c, void *data, size_t size) {
    Lock l(c->lock);
    size = std::min(size, c->out.size() - c->outAt);
    memcpy(data, c->out.data() + c->outAt, size);
#ifdef LIGHTEMU_STATS
    if (size && c->repliedAt) stat("read after reply", c->repliedAt), c->repliedAt = 0;
#endif
    c->outAt += size;
    return size;
}

unsigned poll(RenderConn *c) {
    Lock l(c->lock);
    if (c->in.size() >= kMaxIn) c->starved = true;
    return (c->out.size() > c->outAt ? RENDER_READABLE : 0) | (c->in.size() < kMaxIn ? RENDER_WRITABLE : 0) |
           (c->finished ? RENDER_CLOSED : 0);
}

void show(ANativeWindow *window) {
    Turn turn;
    std::lock_guard<std::recursive_mutex> l(gContextLock);
#ifdef _WIN32
    static ANativeWindow *last;
    if (window && window == last) { // it has another size, which ANGLE sees when it shows the first picture
        drawWindow();
        drawWindow();
        return;
    }
    last = window;
#endif
    if (gWindow != EGL_NO_SURFACE) eglDestroySurface(gDpy, gWindow);
    gWindow = window ? eglCreateWindowSurface(gDpy, gOurConfig, reinterpret_cast<EGLNativeWindowType>(window), nullptr) : EGL_NO_SURFACE;
    if (window && gWindow == EGL_NO_SURFACE) LOG("cannot draw in the window: EGL error 0x%x", eglGetError());
    drawWindow();
}

int frames() { return gFrames; }

} // namespace

extern "C" __attribute__((visibility("default"))) const RenderApi lightemu_render = { start, open, close, send, receive, poll, show, frames };
