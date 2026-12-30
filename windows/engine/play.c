/*
 * Plays a sound file of the user's, for who the T399 calls: with Media Foundation, which knows MP3, WAV, M4A and the sound
 * of videos. Windows editions without it ("N") cannot play any.
 * All but the callback is for one thread, which must have called play_begin.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define COBJMACROS
#define _WIN32_WINNT 0x0A00
#include "qemu/osdep.h"
#include "qemu/atomic.h"
#include <initguid.h>
#include <mfapi.h>
#include <mfplay.h>
#include "play.h"

static HRESULT (STDAPICALLTYPE *create)(LPCWSTR, BOOL, MFP_CREATION_OPTIONS, IMFPMediaPlayerCallback *, HWND, IMFPMediaPlayer **);
static void (*ended)(void);
static IMFPMediaPlayer *player;
static bool held;

static STDMETHODIMP query(IMFPMediaPlayerCallback *me, REFIID what, void **out)
{
    *out = IsEqualIID(what, &IID_IUnknown) || IsEqualIID(what, &IID_IMFPMediaPlayerCallback) ? me : NULL;
    return *out ? S_OK : E_NOINTERFACE;
}

static STDMETHODIMP_(ULONG) count(IMFPMediaPlayerCallback *me) { return 1; } /* it is there for ever */

static STDMETHODIMP_(void) event(IMFPMediaPlayerCallback *me, MFP_EVENT_HEADER *e)
{
    if (FAILED(e->hrEvent) || e->eEventType == MFP_EVENT_TYPE_PLAYBACK_ENDED) {
        ended();
    } else if (e->eEventType == MFP_EVENT_TYPE_MEDIAITEM_SET && !qatomic_read(&held)) {
        IMFPMediaPlayer_Play(e->pMediaPlayer);
    }
}

static const IMFPMediaPlayerCallbackVtbl callback_functions = { query, count, count, event };
static IMFPMediaPlayerCallback callback = { (IMFPMediaPlayerCallbackVtbl *)&callback_functions };

void play_begin(void (*when_ended)(void))
{
    HMODULE m = LoadLibraryExW(L"mfplay.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);

    ended = when_ended;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    create = m ? (void *)GetProcAddress(m, "MFPCreateMediaPlayer") : NULL;
}

/* The file with only its sound chosen, or NULL if it has none that can be played. */
static IMFPMediaItem *open_sound(IMFPMediaPlayer *p, const char *path)
{
    g_autofree wchar_t *name = (wchar_t *)g_utf8_to_utf16(path, -1, NULL, NULL, NULL);
    IMFPMediaItem *item = NULL;
    BOOL has = FALSE, chosen;
    DWORD n = 0;

    if (!name || FAILED(IMFPMediaPlayer_CreateMediaItemFromURL(p, name, TRUE, 0, &item))) {
        return NULL;
    }
    if (FAILED(IMFPMediaItem_HasAudio(item, &has, &chosen)) || !has) {
        IMFPMediaItem_Release(item);
        return NULL;
    }
    IMFPMediaItem_GetNumberOfStreams(item, &n);
    for (DWORD i = 0; i < n; i++) {
        PROPVARIANT kind;

        PropVariantInit(&kind);
        if (SUCCEEDED(IMFPMediaItem_GetStreamAttribute(item, i, &MF_MT_MAJOR_TYPE, &kind)) && kind.vt == VT_CLSID &&
            !IsEqualGUID(kind.puuid, &MFMediaType_Audio)) {
            IMFPMediaItem_SetStreamSelection(item, i, FALSE);
        }
        PropVariantClear(&kind);
    }
    return item;
}

static IMFPMediaPlayer *new_player(IMFPMediaPlayerCallback *c)
{
    IMFPMediaPlayer *p = NULL;

    return create && SUCCEEDED(create(NULL, FALSE, MFP_OPTION_FREE_THREADED_CALLBACK, c, NULL, &p)) ? p : NULL;
}

static void end_player(IMFPMediaPlayer *p)
{
    if (p) {
        IMFPMediaPlayer_Shutdown(p);
        IMFPMediaPlayer_Release(p);
    }
}

bool play_can(const char *path)
{
    IMFPMediaPlayer *p = new_player(NULL);
    IMFPMediaItem *item = p ? open_sound(p, path) : NULL;
    bool ok = item;

    if (item) {
        IMFPMediaItem_Release(item);
    }
    end_player(p);
    return ok;
}

void play_start(const char *path)
{
    IMFPMediaItem *item;

    play_stop();
    player = new_player(&callback);
    item = player ? open_sound(player, path) : NULL;
    if (!item || FAILED(IMFPMediaPlayer_SetMediaItem(player, item))) {
        ended();
    }
    if (item) {
        IMFPMediaItem_Release(item);
    }
}

void play_hold(bool yes)
{
    qatomic_set(&held, yes);
    if (player && yes) {
        IMFPMediaPlayer_Pause(player);
    } else if (player) {
        IMFPMediaPlayer_Play(player);
    }
}

void play_stop(void)
{
    end_player(player);
    player = NULL;
    qatomic_set(&held, false);
}
