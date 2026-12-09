/* SPDX-License-Identifier: LGPL-2.1-or-later */
#include <stdatomic.h>
#include <stdint.h>
#include <unistd.h>

#include "audio/format.h"
#include "audio/out/ao.h"
#include "audio/out/internal.h"
#include "common/msg.h"
#include "osdep/threads.h"
#include "osdep/timer.h"
#include "solin_audio_abi.h"

enum { PERIOD_MS = 20, LEAD_MS = 40, FRAMES = SOLIN_AUDIO_RATE * PERIOD_MS / 1000 };

struct solin_audio {
    mp_thread thread;
    bool started;
    atomic_bool running;
};

static long console_audio(unsigned operation, const int16_t *samples,
                          unsigned frames, unsigned delay_ms)
{
    return syscall(SOLIN_LINUX_SYS_AUDIO, operation, samples, frames, delay_ms);
}

static MP_THREAD_VOID audio_loop(void *context)
{
    struct ao *ao = context;
    struct solin_audio *priv = ao->priv;
    int16_t samples[FRAMES * SOLIN_AUDIO_CHANNELS];
    void *data[] = {samples};
    int64_t next = 0;
    while (atomic_load(&priv->running)) {
        int64_t now = mp_time_ns();
        if (next < now)
            next = now + MP_TIME_MS_TO_NS(LEAD_MS);
        int frames = ao_read_data(ao, data, FRAMES, next + MP_TIME_MS_TO_NS(PERIOD_MS),
                                  NULL, false, true);
        if (frames > 0) {
            unsigned delay = next > now ? (next - now) / MP_TIME_MS_TO_NS(1) : 0;
            long sent = console_audio(SOLIN_AUDIO_WRITE_AFTER, samples, frames, delay);
            if (sent < 0) {
                MP_WARN(ao, "Solin browser audio is unavailable.\n");
                ao_request_reload(ao);
                break;
            }
        }
        next += MP_TIME_MS_TO_NS(PERIOD_MS);
        mp_sleep_ns(next - MP_TIME_MS_TO_NS(LEAD_MS) - mp_time_ns());
    }
    MP_THREAD_RETURN();
}

static int init(struct ao *ao)
{
    if (console_audio(SOLIN_AUDIO_STATUS, NULL, 0, 0) < 0)
        return -1;

    struct solin_audio *priv = ao->priv;
    atomic_init(&priv->running, false);
    ao->format = AF_FORMAT_S16;
    ao->samplerate = SOLIN_AUDIO_RATE;
    ao->channels = (struct mp_chmap)MP_CHMAP_INIT_STEREO;
    ao->device_buffer = FRAMES * (1 + LEAD_MS / PERIOD_MS);
    return 0;
}

static void reset(struct ao *ao)
{
    struct solin_audio *priv = ao->priv;
    if (!priv->started)
        return;
    atomic_store(&priv->running, false);
    mp_thread_join(priv->thread);
    priv->started = false;
    console_audio(SOLIN_AUDIO_RESET, NULL, 0, 0);
}

static void start(struct ao *ao)
{
    struct solin_audio *priv = ao->priv;
    if (priv->started)
        return;
    atomic_store(&priv->running, true);
    if (mp_thread_create(&priv->thread, audio_loop, ao)) {
        atomic_store(&priv->running, false);
        MP_ERR(ao, "Could not start Solin audio output.\n");
        return;
    }
    priv->started = true;
}

const struct ao_driver audio_out_solin = {
    .name = "solin",
    .description = "Solin browser audio",
    .init = init,
    .start = start,
    .reset = reset,
    .uninit = reset,
    .priv_size = sizeof(struct solin_audio),
};
