/* Sound through Android's AAudio. SPDX-License-Identifier: GPL-2.0-or-later */
#include "qemu/osdep.h"
#include <sched.h>
#include <aaudio/AAudio.h>
#include "audio.h"

struct Output {
    AAudioStream *stream;
    void (*fill)(void *, void *, int);
    void (*gone)(void *);
    void *opaque;
};

static aaudio_data_callback_result_t data_wanted(AAudioStream *s, void *opaque, void *data, int32_t frames)
{
    Output *o = opaque;

    o->fill(o->opaque, data, frames);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void error_came(AAudioStream *s, void *opaque, aaudio_result_t error)
{
    Output *o = opaque;

    o->gone(o->opaque);
}

Output *output_open(void (*fill)(void *, void *, int), void (*gone)(void *), void *opaque)
{
    AAudioStreamBuilder *b;
    Output *o;
    aaudio_result_t r = AAudio_createStreamBuilder(&b);

    if (r != AAUDIO_OK) {
        return NULL;
    }
    o = g_new0(Output, 1);
    *o = (Output) { .fill = fill, .gone = gone, .opaque = opaque };
    AAudioStreamBuilder_setSampleRate(b, AUDIO_RATE);
    AAudioStreamBuilder_setChannelCount(b, 2);
    AAudioStreamBuilder_setFormat(b, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setPerformanceMode(b, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setUsage(b, AAUDIO_USAGE_GAME);
    AAudioStreamBuilder_setDataCallback(b, data_wanted, o);
    AAudioStreamBuilder_setErrorCallback(b, error_came, o);
    r = AAudioStreamBuilder_openStream(b, &o->stream);
    AAudioStreamBuilder_delete(b);
    if (r == AAUDIO_OK) {
        AAudioStream_setBufferSizeInFrames(o->stream, AAudioStream_getFramesPerBurst(o->stream) * 3);
        r = AAudioStream_requestStart(o->stream);
    }
    if (r != AAUDIO_OK) {
        fprintf(stderr, "no sound: %s\n", AAudio_convertResultToText(r));
        output_close(o);
        return NULL;
    }
    return o;
}

void output_close(Output *o)
{
    if (o->stream) {
        AAudioStream_close(o->stream);
    }
    g_free(o);
}

void output_thread(void)
{
    cpu_set_t all;

    memset(&all, 0xff, sizeof(all));
    sched_setaffinity(0, sizeof(all), &all); /* leave the fast cores to the engine */
}
