extern "C" {
#include "emuapi.h"
}

#ifdef HAS_SND
#include <stdint.h>
#include <string.h>
#include "esp_timer.h"
#ifdef ESP_PLATFORM
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#endif
#include "AudioPlaySystem.h"
#include "c64_fabgl_bridge.h"

static int16_t s_mixBuffer[2][DEFAULT_SAMPLESIZE];

static const short square[64] = {
     32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767,
     32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767,
     32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767,
     32767, 32767, 32767, 32767, 32767, 32767, 32767, 32767,
    -32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,
    -32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,
    -32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,
    -32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,
};

#define NOISEBSIZE 0x100

static const short noise[NOISEBSIZE] = {
    -32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,
    -32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767,-32767, 32767,-32767,
    -32767,-32767, 32767,-32767,-32767,-32767, 32767,-32767,-32767,-32767, 32767,-32767,-32767,-32767, 32767,-32767,
    -32767,-32767, 32767,-32767,-32767,-32767, 32767,-32767,-32767,-32767, 32767,-32767,-32767, 32767, 32767,-32767,
    -32767,-32767, 32767,-32767,-32767, 32767, 32767,-32767,-32767,-32767, 32767,-32767,-32767, 32767, 32767,-32767,
    -32767,-32767, 32767,-32767,-32767, 32767, 32767,-32767,-32767,-32767, 32767,-32767, 32767, 32767, 32767,-32767,
     32767,-32767, 32767,-32767,-32767, 32767, 32767,-32767,-32767,-32767, 32767,-32767, 32767, 32767, 32767,-32767,
     32767,-32767, 32767,-32767,-32767, 32767, 32767,-32767,-32767,-32767, 32767, 32767, 32767, 32767, 32767,-32767,
     32767,-32767, 32767,-32767,-32767, 32767, 32767,-32767,-32767,-32767, 32767, 32767, 32767, 32767, 32767,-32767,
     32767,-32767, 32767,-32767,-32767, 32767, 32767,-32767,-32767,-32767,-32767, 32767, 32767, 32767,-32767,-32767,
     32767,-32767,-32767,-32767,-32767, 32767,-32767,-32767,-32767,-32767, 32767, 32767, 32767, 32767, 32767,-32767,
     32767,-32767, 32767,-32767,-32767, 32767, 32767,-32767,-32767, 32767,-32767, 32767, 32767, 32767,-32767,-32767,
     32767, 32767,-32767,-32767,-32767, 32767,-32767,-32767,-32767,-32767, 32767, 32767, 32767, 32767, 32767,-32767,
     32767,-32767, 32767,-32767,-32767, 32767, 32767,-32767, 32767, 32767,-32767, 32767,-32767, 32767,-32767,-32767,
     32767, 32767,-32767,-32767,-32767, 32767,-32767,-32767,-32767,-32767, 32767, 32767, 32767, 32767, 32767,-32767,
     32767,-32767, 32767,-32767,-32767, 32767, 32767, 32767, 32767, 32767,-32767, 32767,-32767, 32767,-32767,-32767,
};

typedef struct {
    unsigned int spos;
    unsigned int sinc;
    unsigned int vol;
} Channel;

static volatile bool playing = false;
static Channel chan[6] = {{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0},{0,0,0}};

static void snd_Reset(void)
{
    memset(chan, 0, sizeof(chan));
}

#ifdef CUSTOM_SND
void SND_Process(void * sndbuffer, int sndn);
#endif

static void snd_Mixer16(int16_t * stream, int len)
{
    if (!playing) {
        memset(stream, 0, (size_t)len * sizeof(int16_t));
        return;
    }
#ifdef CUSTOM_SND
    SND_Process((void *)stream, len);
#else
    const short v0 = (short)chan[0].vol;
    const short v1 = (short)chan[1].vol;
    const short v2 = (short)chan[2].vol;
    const short v3 = (short)chan[3].vol;
    const short v4 = (short)chan[4].vol;
    const short v5 = (short)chan[5].vol;
    for (int i = 0; i < len; ++i) {
        long s  = (long)v0 * square[(chan[0].spos >> 8) & 0x3f];
        s      += (long)v1 * square[(chan[1].spos >> 8) & 0x3f];
        s      += (long)v2 * square[(chan[2].spos >> 8) & 0x3f];
        s      += (long)v3 * noise[(chan[3].spos >> 8) & (NOISEBSIZE - 1)];
        s      += (long)v4 * noise[(chan[4].spos >> 8) & (NOISEBSIZE - 1)];
        s      += (long)v5 * noise[(chan[5].spos >> 8) & (NOISEBSIZE - 1)];
        *stream++ = (int16_t)(s >> 11);
        chan[0].spos += chan[0].sinc;
        chan[1].spos += chan[1].sinc;
        chan[2].spos += chan[2].sinc;
        chan[3].spos += chan[3].sinc;
        chan[4].spos += chan[4].sinc;
        chan[5].spos += chan[5].sinc;
    }
#endif
}

#ifdef ESP_PLATFORM
static TaskHandle_t      s_sidWorkerTask = nullptr;
static SemaphoreHandle_t s_sidDoneSem    = nullptr;
static volatile int      s_synthBufIdx   = 1;
static int               s_playBufIdx    = 0;

/* Core 1 pure-compute SID synthesis worker (runs below VGA Level-1 ISR) */
static void sid_synth_worker_task(void * arg)
{
    (void)arg;
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        const int idx = s_synthBufIdx;
        const int64_t t0 = esp_timer_get_time();
        snd_Mixer16(s_mixBuffer[idx], DEFAULT_SAMPLESIZE);
        const int64_t t1 = esp_timer_get_time();
        c64_bridge_record_sid_us((uint32_t)(t1 - t0));
        xSemaphoreGive(s_sidDoneSem);
    }
}
#endif

void AudioPlaySystem::begin(void)
{
    c64_bridge_audio_init(DEFAULT_SAMPLERATE);
#ifdef ESP_PLATFORM
    if (!s_sidWorkerTask) {
        memset(s_mixBuffer, 0, sizeof(s_mixBuffer));
        s_sidDoneSem = xSemaphoreCreateBinary();
        if (s_sidDoneSem) {
            xSemaphoreGive(s_sidDoneSem);
            if (xTaskCreatePinnedToCore(sid_synth_worker_task, "c64_sid_c1", 3072, nullptr, 2, &s_sidWorkerTask, 1) != pdPASS) {
                s_sidWorkerTask = nullptr;
            }
        }
    }
#endif
}

void AudioPlaySystem::start(void)
{
    playing = true;
}

void AudioPlaySystem::setSampleParameters(float clockfreq, float samplerate)
{
    (void)clockfreq;
    (void)samplerate;
}

void AudioPlaySystem::reset(void)
{
    snd_Reset();
}

void AudioPlaySystem::stop(void)
{
    playing = false;
    c64_bridge_audio_stop();
}

bool AudioPlaySystem::isPlaying(void)
{
    return playing;
}

void AudioPlaySystem::sound(int C, int F, int V)
{
    if (C >= 0 && C < 6) {
        chan[C].vol  = (unsigned int)V;
        chan[C].sinc = (unsigned int)(F >> 1);
    }
}

void AudioPlaySystem::buzz(int size, int val)
{
    (void)size;
    (void)val;
}

void AudioPlaySystem::step(void)
{
    if (!playing || c64_bridge_menu_is_open() || c64_bridge_is_warp_mode()) {
        c64_bridge_audio_silence(DEFAULT_SAMPLESIZE);
        return;
    }
#ifdef ESP_PLATFORM
    if (s_sidWorkerTask && s_sidDoneSem) {
        xSemaphoreTake(s_sidDoneSem, portMAX_DELAY);
        const int playIdx  = s_playBufIdx;
        const int synthIdx = playIdx ^ 1;
        s_synthBufIdx      = synthIdx;
        s_playBufIdx       = synthIdx;
        xTaskNotifyGive(s_sidWorkerTask);
        c64_bridge_audio_submit_s16(s_mixBuffer[playIdx], DEFAULT_SAMPLESIZE);
        return;
    }
#endif
    const int64_t t0 = esp_timer_get_time();
    snd_Mixer16(s_mixBuffer[0], DEFAULT_SAMPLESIZE);
    const int64_t t1 = esp_timer_get_time();
    c64_bridge_record_sid_us((uint32_t)(t1 - t0));
    c64_bridge_audio_submit_s16(s_mixBuffer[0], DEFAULT_SAMPLESIZE);
}

#endif
