/*
 * Long text messages: loaded into Google's rild (LD_PRELOAD in init.ranchu.rc), between it and libril.
 *
 * Android 4.2 sends a long message in parts, and all but the last with a request of their own, which says that more
 * follows. The reference radio driver does not know it, so that every long message failed. It gets an ordinary one here.
 */
#include <dlfcn.h>
#include <stddef.h>

enum { SEND_SMS = 25, SEND_SMS_EXPECT_MORE = 26 }; /* RIL_REQUEST_... */

typedef void (*Request)(int request, void *data, size_t size, void *token);

/* RIL_RadioFunctions: a version, onRequest, and more functions that stay as they are. */
typedef struct { int version; Request request; void *others[6]; } Functions;

static Request driver;

static void on_request(int request, void *data, size_t size, void *token)
{
    driver(request == SEND_SMS_EXPECT_MORE ? SEND_SMS : request, data, size, token);
}

__attribute__((visibility("default"))) void RIL_register(const Functions *f)
{
    static Functions ours;
    void *libril = dlopen("libril.so", RTLD_NOW); /* rild has it already */
    void (*next)(const Functions *) = (void (*)(const Functions *))dlsym(libril, "RIL_register");

    ours = *f;
    driver = f->request;
    ours.request = on_request;
    next(&ours);
}
