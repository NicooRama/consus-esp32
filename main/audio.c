#include "audio.h"

#include <math.h>

#include "esp_check.h"
#include "esp_codec_dev.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "settings.h"
#include "speaker_microphone.h"

static const char *TAG = "audio";

#define MIC_GAIN_DB       37.5f  // ES7210 max analog PGA gain
#define PLAY_CHUNK_FRAMES 512

static esp_codec_dev_handle_t s_spk;
static esp_codec_dev_handle_t s_mic;
static SemaphoreHandle_t s_play_lock;
static float s_boost = 1.0f;  // software gain on top of the codec's 0 dB, for the top of the slider

// Above BOOST_FROM the codec is already at full scale, so the rest of the slider is digital
// gain with a soft knee: loud peaks round off instead of clipping hard.
#define BOOST_FROM 70
#define BOOST_MAX  2.8f   // ~ +9 dB at 100
#define KNEE       0.55f  // fraction of full scale where compression starts

static inline int16_t soft_clip(float x)
{
    float a = fabsf(x) / 32767.0f;
    if (a > KNEE) {
        a = KNEE + (1.0f - KNEE) * tanhf((a - KNEE) / (1.0f - KNEE));
    }
    return (int16_t)copysignf(a * 32767.0f, x);
}

esp_err_t audio_init(void)
{
    s_spk = speaker_init();
    ESP_RETURN_ON_FALSE(s_spk, ESP_FAIL, TAG, "speaker init failed");
    s_mic = microphone_init();
    ESP_RETURN_ON_FALSE(s_mic, ESP_FAIL, TAG, "microphone init failed");

    esp_codec_dev_sample_info_t fs = {
        .sample_rate = AUDIO_SAMPLE_RATE,
        .channel = AUDIO_CHANNELS,
        .bits_per_sample = 16,
    };
    ESP_RETURN_ON_FALSE(esp_codec_dev_open(s_spk, &fs) == ESP_CODEC_DEV_OK, ESP_FAIL, TAG, "open speaker");
    ESP_RETURN_ON_FALSE(esp_codec_dev_open(s_mic, &fs) == ESP_CODEC_DEV_OK, ESP_FAIL, TAG, "open mic");
    esp_codec_dev_set_in_gain(s_mic, MIC_GAIN_DB);
    audio_set_volume(settings_get_volume());

    s_play_lock = xSemaphoreCreateMutex();
    ESP_LOGI(TAG, "codecs ready: %d Hz, %d ch, 16-bit", AUDIO_SAMPLE_RATE, AUDIO_CHANNELS);
    return ESP_OK;
}

esp_err_t audio_read(int16_t *frames, size_t bytes)
{
    return esp_codec_dev_read(s_mic, frames, bytes) == ESP_CODEC_DEV_OK ? ESP_OK : ESP_FAIL;
}

esp_err_t audio_play_mono(const int16_t *samples, size_t count)
{
    static int16_t stereo[PLAY_CHUNK_FRAMES * 2];
    esp_err_t ret = ESP_OK;

    xSemaphoreTake(s_play_lock, portMAX_DELAY);
    while (count > 0 && ret == ESP_OK) {
        size_t n = count < PLAY_CHUNK_FRAMES ? count : PLAY_CHUNK_FRAMES;
        const float boost = s_boost;
        for (size_t i = 0; i < n; i++) {
            int16_t v = boost > 1.0f ? soft_clip(samples[i] * boost) : samples[i];
            stereo[2 * i] = v;
            stereo[2 * i + 1] = v;
        }
        if (esp_codec_dev_write(s_spk, stereo, n * 2 * sizeof(int16_t)) != ESP_CODEC_DEV_OK) {
            ret = ESP_FAIL;
        }
        samples += n;
        count -= n;
    }
    xSemaphoreGive(s_play_lock);
    return ret;
}

void audio_beep(void)
{
    // 120 ms sweep 660 -> 990 Hz with a short fade so it doesn't click.
    enum { N = AUDIO_SAMPLE_RATE * 120 / 1000, FADE = AUDIO_SAMPLE_RATE * 10 / 1000 };
    static int16_t tone[N];
    float phase = 0;
    for (int i = 0; i < N; i++) {
        float freq = 660.0f + 330.0f * i / N;
        phase += 2.0f * (float)M_PI * freq / AUDIO_SAMPLE_RATE;
        float env = 1.0f;
        if (i < FADE) {
            env = (float)i / FADE;
        } else if (i > N - FADE) {
            env = (float)(N - i) / FADE;
        }
        tone[i] = (int16_t)(sinf(phase) * 9000.0f * env);
    }
    audio_play_mono(tone, N);
}

void audio_set_volume(int volume_0_100)
{
    int v = volume_0_100 < 0 ? 0 : volume_0_100 > 100 ? 100 : volume_0_100;
    // 0..BOOST_FROM drives the codec over its whole range; above that the codec stays at max
    // and the samples get boosted.
    esp_codec_dev_set_out_vol(s_spk, v >= BOOST_FROM ? 100 : v * 100 / BOOST_FROM);
    s_boost = v <= BOOST_FROM ? 1.0f : 1.0f + (BOOST_MAX - 1.0f) * (v - BOOST_FROM) / (100 - BOOST_FROM);
}
