/* Sound through Windows' WASAPI. SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#define COBJMACROS
#include <initguid.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <avrt.h>
#include "qemu/thread.h"
#include "audio.h"

#define TRY(x) do { r = (x); if (FAILED(r)) { goto end; } } while (0)

struct Output {
    IAudioClient *client;
    IAudioRenderClient *render;
    HANDLE wanted, quit;
    UINT32 room; /* frames */
    QemuThread thread;
    bool started;
    void (*fill)(void *, void *, int);
    void (*gone)(void *);
    void *opaque;
};

static void *run(void *opaque)
{
    Output *o = opaque;
    HANDLE wait[] = { o->quit, o->wanted };
    DWORD task = 0;
    HRESULT r = S_OK;

    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    AvSetMmThreadCharacteristicsW(L"Pro Audio", &task);
    while (SUCCEEDED(r) && WaitForMultipleObjects(2, wait, FALSE, 2000) != WAIT_OBJECT_0) {
        UINT32 waiting, n;
        BYTE *data;

        /* A device that was unplugged reports it here, also when it stopped asking for sound. */
        r = IAudioClient_GetCurrentPadding(o->client, &waiting);
        n = SUCCEEDED(r) ? o->room - waiting : 0;
        if (n) {
            r = IAudioRenderClient_GetBuffer(o->render, n, &data);
            if (SUCCEEDED(r)) {
                o->fill(o->opaque, data, n);
                r = IAudioRenderClient_ReleaseBuffer(o->render, n, 0);
            }
        }
    }
    if (FAILED(r)) {
        o->gone(o->opaque);
    }
    CoUninitialize();
    return NULL;
}

Output *output_open(void (*fill)(void *, void *, int), void (*gone)(void *), void *opaque)
{
    static const WAVEFORMATEX format = {
        .wFormatTag = WAVE_FORMAT_PCM, .nChannels = 2, .nSamplesPerSec = AUDIO_RATE, .nAvgBytesPerSec = AUDIO_RATE * 4,
        .nBlockAlign = 4, .wBitsPerSample = 16,
    };
    Output *o = g_new0(Output, 1);
    IMMDeviceEnumerator *all = NULL;
    IMMDevice *device = NULL;
    HRESULT r;

    *o = (Output) { .fill = fill, .gone = gone, .opaque = opaque };
    o->wanted = CreateEventW(NULL, FALSE, FALSE, NULL);
    o->quit = CreateEventW(NULL, TRUE, FALSE, NULL);
    TRY(CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void **)&all));
    TRY(IMMDeviceEnumerator_GetDefaultAudioEndpoint(all, eRender, eConsole, &device));
    TRY(IMMDevice_Activate(device, &IID_IAudioClient, CLSCTX_ALL, NULL, (void **)&o->client));
    TRY(IAudioClient_Initialize(o->client, AUDCLNT_SHAREMODE_SHARED,
                                AUDCLNT_STREAMFLAGS_EVENTCALLBACK | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM |
                                AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY, 200000 /* 20 ms */, 0, &format, NULL));
    TRY(IAudioClient_SetEventHandle(o->client, o->wanted));
    TRY(IAudioClient_GetBufferSize(o->client, &o->room));
    TRY(IAudioClient_GetService(o->client, &IID_IAudioRenderClient, (void **)&o->render));
    TRY(IAudioClient_Start(o->client));
    qemu_thread_create(&o->thread, "sound", run, o, QEMU_THREAD_JOINABLE);
    o->started = true;
end:
    if (device) {
        IMMDevice_Release(device);
    }
    if (all) {
        IMMDeviceEnumerator_Release(all);
    }
    if (FAILED(r)) {
        fprintf(stderr, "no sound: error %08lx\n", (unsigned long)r);
        output_close(o);
        return NULL;
    }
    return o;
}

void output_close(Output *o)
{
    if (o->started) {
        SetEvent(o->quit);
        qemu_thread_join(&o->thread);
        IAudioClient_Stop(o->client);
    }
    if (o->render) {
        IAudioRenderClient_Release(o->render);
    }
    if (o->client) {
        IAudioClient_Release(o->client);
    }
    CloseHandle(o->wanted);
    CloseHandle(o->quit);
    g_free(o);
}

void output_thread(void)
{
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
}
