/*
 * Two-microphone acoustic bearing for ESP32-S3.
 *
 * Two analog MEMS microphones (e.g. ICS-40212 + preamp) are sampled on
 * ADC1 channels 0 and 1 (GPIO1 and GPIO2 by default), 20 cm apart.
 *
 * Processing follows the notebooks:
 *   - 4th-order Butterworth band-pass, 2 kHz .. 8 kHz
 *   - Hann-windowed GCC-PHAT, 1 % magnitude floor
 *   - parabolic interpolation of the correlation peak
 *   - TDOA -> angle, with a linear two-mic array
 *
 * A two-mic linear array measures the cone angle, not a full 360-degree
 * bearing: theta and 360-theta are indistinguishable.
 */

#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_adc/adc_continuous.h"
#include "led_strip.h"
#include "esp_log.h"
#include "hal/adc_types.h"
#include "soc/soc_caps.h"

static const char *TAG = "BEARING";

#if CONFIG_MIC0_ADC_CHANNEL == CONFIG_MIC1_ADC_CHANNEL
#error "MIC0_ADC_CHANNEL and MIC1_ADC_CHANNEL must be different"
#endif

#define MIC0_CHANNEL    ((adc_channel_t)CONFIG_MIC0_ADC_CHANNEL)
#define MIC1_CHANNEL    ((adc_channel_t)CONFIG_MIC1_ADC_CHANNEL)

#define MIC_FS          40000.0f
#define ADC_TOTAL_RATE  80000           /* 2 channels -> 40 kHz per channel */
#define ADC_FRAME_BYTES 8192
#define ADC_PARSED_MAX  (ADC_FRAME_BYTES / SOC_ADC_DIGI_RESULT_BYTES)

#define NFFT            4096
#define MAX_LAG         ((int)ceilf((CONFIG_MIC_SPACING_MM / 1000.0f) * MIC_FS / 343.0f) + 2)

#define SPEED_OF_SOUND  343.0f
#define SPACING_M       (CONFIG_MIC_SPACING_MM / 1000.0f)
#define TDOA_OFFSET_S   (CONFIG_TDOA_OFFSET_US * 1e-6f)

/* 4th-order Butterworth 800-2000 Hz at 40 kHz, SOS, a0 = 1 */
static const float s_sos[4][6] = {
    {6.23869835e-05f, 0.000124773967f, 6.23869835e-05f, 1.0f, -1.75803713f, 0.811271537f},
    {1.0f, 2.0f, 1.0f, 1.0f, -1.84411255f, 0.868832012f},
    {1.0f, -2.0f, 1.0f, 1.0f, -1.81589426f, 0.904254254f},
    {1.0f, -2.0f, 1.0f, 1.0f, -1.9415928f, 0.957894798f},
};

static adc_continuous_handle_t s_adc;
static adc_continuous_data_t s_adc_data[ADC_PARSED_MAX];

static float s_x0[NFFT];
static float s_x1[NFFT];

static float s_re0[NFFT], s_im0[NFFT];
static float s_re1[NFFT], s_im1[NFFT];
static float s_tw_r[NFFT / 2], s_tw_i[NFFT / 2];
static float s_win[NFFT];

static float s_z0[4][2];
static float s_z1[4][2];

static led_strip_handle_t s_led;

static void fft_init(void)
{
    for (int k = 0; k < NFFT / 2; k++) {
        float a = -2.0f * (float)M_PI * (float)k / (float)NFFT;
        s_tw_r[k] = cosf(a);
        s_tw_i[k] = sinf(a);
    }
    for (int n = 0; n < NFFT; n++) {
        s_win[n] = 0.5f * (1.0f - cosf(2.0f * (float)M_PI * (float)n / (float)(NFFT - 1)));
    }
}

static void fft(float *re, float *im, bool inverse)
{
    for (int i = 1, j = 0; i < NFFT; i++) {
        int bit = NFFT >> 1;
        for (; j & bit; bit >>= 1) {
            j ^= bit;
        }
        j ^= bit;
        if (i < j) {
            float tr = re[i]; re[i] = re[j]; re[j] = tr;
            float ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
    }

    for (int len = 2; len <= NFFT; len <<= 1) {
        int half = len >> 1;
        int step = NFFT / len;
        for (int i = 0; i < NFFT; i += len) {
            for (int j = 0; j < half; j++) {
                int k = j * step;
                float wr = s_tw_r[k];
                float wi = inverse ? -s_tw_i[k] : s_tw_i[k];
                int a = i + j;
                int b = a + half;
                float vr = re[b] * wr - im[b] * wi;
                float vi = re[b] * wi + im[b] * wr;
                re[b] = re[a] - vr;
                im[b] = im[a] - vi;
                re[a] += vr;
                im[a] += vi;
            }
        }
    }

    if (inverse) {
        for (int i = 0; i < NFFT; i++) {
            re[i] /= (float)NFFT;
            im[i] /= (float)NFFT;
        }
    }
}

static void biquad_filter(float *x, float z[4][2])
{
    for (int i = 0; i < NFFT; i++) {
        float v = x[i];
        for (int k = 0; k < 4; k++) {
            float y = s_sos[k][0] * v + z[k][0];
            z[k][0] = s_sos[k][1] * v - s_sos[k][4] * y + z[k][1];
            z[k][1] = s_sos[k][2] * v - s_sos[k][5] * y;
            v = y;
        }
        x[i] = v;
    }
}

static float rms_of(const float *x)
{
    double sum = 0.0;
    for (int i = 0; i < NFFT; i++) {
        sum += (double)x[i] * (double)x[i];
    }
    return (float)sqrt(sum / (double)NFFT);
}

static bool capture_window(void)
{
    int n0 = 0, n1 = 0;

    while (n0 < NFFT || n1 < NFFT) {
        uint32_t num = 0;
        esp_err_t err = adc_continuous_read_parse(s_adc, s_adc_data, ADC_PARSED_MAX, &num, 200);
        if (err == ESP_ERR_TIMEOUT) {
            continue;
        }
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "ADC read failed: %s", esp_err_to_name(err));
            return false;
        }

        for (uint32_t i = 0; i < num; i++) {
            if (!s_adc_data[i].valid) {
                continue;
            }
            if (s_adc_data[i].channel == MIC0_CHANNEL && n0 < NFFT) {
                s_x0[n0++] = (float)s_adc_data[i].raw_data;
            } else if (s_adc_data[i].channel == MIC1_CHANNEL && n1 < NFFT) {
                s_x1[n1++] = (float)s_adc_data[i].raw_data;
            }
        }
    }
    return true;
}

static bool estimate_bearing(float *angle_deg, float *tau_us, float *peak_ratio)
{
    for (int n = 0; n < NFFT; n++) {
        s_re0[n] = s_x0[n] * s_win[n];
        s_im0[n] = 0.0f;
        s_re1[n] = s_x1[n] * s_win[n];
        s_im1[n] = 0.0f;
    }

    fft(s_re0, s_im0, false);
    fft(s_re1, s_im1, false);

    float max_mag = 0.0f;
    for (int k = 0; k < NFFT; k++) {
        float cr = s_re0[k] * s_re1[k] + s_im0[k] * s_im1[k];
        float ci = s_im0[k] * s_re1[k] - s_re0[k] * s_im1[k];
        s_re0[k] = cr;
        s_im0[k] = ci;
        float m = sqrtf(cr * cr + ci * ci);
        if (m > max_mag) {
            max_mag = m;
        }
    }
    if (max_mag < 1e-12f) {
        return false;
    }

    float floor = 0.01f * max_mag;
    if (floor < 1e-12f) {
        floor = 1e-12f;
    }
    for (int k = 0; k < NFFT; k++) {
        float m = sqrtf(s_re0[k] * s_re0[k] + s_im0[k] * s_im0[k]);
        if (m < floor) {
            m = floor;
        }
        s_re0[k] /= m;
        s_im0[k] /= m;
    }

    fft(s_re0, s_im0, true);

    /* s_re0 now holds the circular correlation; lag l -> s_re0[(l + NFFT) % NFFT] */
    float best = -1e30f;
    int best_lag = 0;
    for (int l = -MAX_LAG; l <= MAX_LAG; l++) {
        float v = s_re0[(l + NFFT) % NFFT];
        if (v > best) {
            best = v;
            best_lag = l;
        }
    }

    float yl = s_re0[(best_lag - 1 + NFFT) % NFFT];
    float yc = s_re0[(best_lag + NFFT) % NFFT];
    float yr = s_re0[(best_lag + 1 + NFFT) % NFFT];
    float den = yl - 2.0f * yc + yr;
    float offset = (fabsf(den) > 1e-12f) ? 0.5f * (yl - yr) / den : 0.0f;

    float lag = (float)best_lag + offset;
    float tau = -lag / MIC_FS;
    tau -= TDOA_OFFSET_S;

    float cos_theta = -tau * SPEED_OF_SOUND / SPACING_M;
    if (cos_theta > 1.0f) {
        cos_theta = 1.0f;
    } else if (cos_theta < -1.0f) {
        cos_theta = -1.0f;
    }

    /* peak / std over the searched lag range, as in the notebooks */
    float sum = 0.0f, sum2 = 0.0f;
    int count = 2 * MAX_LAG + 1;
    for (int l = -MAX_LAG; l <= MAX_LAG; l++) {
        float v = s_re0[(l + NFFT) % NFFT];
        sum += v;
        sum2 += v * v;
    }
    float mean = sum / (float)count;
    float var = sum2 / (float)count - mean * mean;
    if (var < 0.0f) {
        var = 0.0f;
    }
    float std = sqrtf(var);

    *angle_deg = acosf(cos_theta) * (180.0f / (float)M_PI);
    *tau_us = tau * 1e6f;
    *peak_ratio = (std > 1e-12f) ? (yc / std) : 0.0f;
    return true;
}

static void adc_init(void)
{
    adc_continuous_handle_cfg_t cfg = {
        .max_store_buf_size = 16384,
        .conv_frame_size = ADC_FRAME_BYTES,
    };
    ESP_ERROR_CHECK(adc_continuous_new_handle(&cfg, &s_adc));

    adc_digi_pattern_config_t pattern[2] = {
        {
            .atten = ADC_ATTEN_DB_12,
            .channel = MIC0_CHANNEL,
            .unit = ADC_UNIT_1,
            .bit_width = SOC_ADC_DIGI_MAX_BITWIDTH,
        },
        {
            .atten = ADC_ATTEN_DB_12,
            .channel = MIC1_CHANNEL,
            .unit = ADC_UNIT_1,
            .bit_width = SOC_ADC_DIGI_MAX_BITWIDTH,
        },
    };

    adc_continuous_config_t dig_cfg = {
        .pattern_num = 2,
        .adc_pattern = pattern,
        .sample_freq_hz = ADC_TOTAL_RATE,
        .conv_mode = ADC_CONV_SINGLE_UNIT_1,
    };
    ESP_ERROR_CHECK(adc_continuous_config(s_adc, &dig_cfg));
}

static void led_ring_init(void)
{
    led_strip_config_t strip_cfg = {
        .strip_gpio_num = CONFIG_LED_RING_GPIO,
        .max_leds = CONFIG_LED_RING_COUNT,
        .led_model = LED_MODEL_WS2812, /* WS2813 uses the same 800 kHz GRB protocol */
        .color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB,
        .flags.invert_out = false,
    };
    led_strip_rmt_config_t rmt_cfg = {
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .mem_block_symbols = CONFIG_LED_RING_COUNT * 24,
        .flags.with_dma = true,
    };

    esp_err_t err = led_strip_new_rmt_device(&strip_cfg, &rmt_cfg, &s_led);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LED ring init failed: %s", esp_err_to_name(err));
        s_led = NULL;
        return;
    }
    led_strip_clear(s_led);
    led_strip_refresh(s_led);
    ESP_LOGI(TAG, "LED ring: GPIO%d, %d LEDs", CONFIG_LED_RING_GPIO, CONFIG_LED_RING_COUNT);
}

static float led_angle_for_index(int i)
{
    const int count = CONFIG_LED_RING_COUNT;
#if CONFIG_LED_RING_REVERSE
    int j = (count - i) % count;
#else
    int j = i;
#endif
    float a = (float)j * 360.0f / (float)count + (float)CONFIG_LED_RING_OFFSET_DEG;
    a = fmodf(a, 360.0f);
    if (a < 0.0f) {
        a += 360.0f;
    }
    return a;
}

static float angular_distance(float led_angle, float target)
{
    float d = fabsf(led_angle - target);
    if (d > 180.0f) {
        d = 360.0f - d;
    }
    return d;
}

static float angular_weight(float led_angle, float target, float sigma)
{
    float d = angular_distance(led_angle, target);
    float x = d / sigma;
    return expf(-0.5f * x * x);
}

static void led_ring_show(float angle)
{
    if (s_led == NULL) {
        return;
    }

    const float sigma = (float)CONFIG_LED_RING_GRADIENT_SIGMA_DEG;
    const float mirror = 360.0f - angle;
    const bool show_mirror = (angle > 1.0f && angle < 179.0f);

    for (int i = 0; i < CONFIG_LED_RING_COUNT; i++) {
        float led_angle = led_angle_for_index(i);
        float wp = angular_weight(led_angle, angle, sigma);
        float wm = 0.0f;
#if CONFIG_LED_RING_SHOW_MIRROR
        if (show_mirror) {
            wm = angular_weight(led_angle, mirror, sigma);
        }
#endif
        float w = wp;
        float d = angular_distance(led_angle, angle);
#if CONFIG_LED_RING_SHOW_MIRROR
        if (show_mirror && (0.45f * wm) > w) {
            w = 0.45f * wm;
            d = angular_distance(led_angle, mirror);
        }
#endif
        const float base = (float)CONFIG_LED_RING_BASE_BRIGHTNESS_PERCENT / 100.0f;
        float v = base + (1.0f - base) * w;
        int value = (int)(255.0f * v);
        if (value > 255) {
            value = 255;
        }

        float hue_f = fmodf(d * (float)CONFIG_LED_RING_HUE_PER_DEG, 360.0f);
        uint16_t hue = (uint16_t)lroundf(hue_f) % 360;
        led_strip_set_pixel_hsv(s_led, i, hue, 255, (uint8_t)value);
    }
    led_strip_refresh(s_led);
}

static float median3(const float *v)
{
    float t[3];
    memcpy(t, v, sizeof(t));
    for (int i = 1; i < 3; i++) {
        float key = t[i];
        int j = i - 1;
        while (j >= 0 && t[j] > key) {
            t[j + 1] = t[j];
            j--;
        }
        t[j + 1] = key;
    }
    return t[1];
}

void app_main(void)
{
    esp_log_level_set("*", ESP_LOG_WARN);
    esp_log_level_set(TAG, ESP_LOG_INFO);

    fft_init();
    led_ring_init();
    adc_init();
    ESP_ERROR_CHECK(adc_continuous_start(s_adc));

    ESP_LOGI(TAG, "Two-mic bearing: ADC1 ch%d (mic0) + ch%d (mic1), spacing %d mm",
             CONFIG_MIC0_ADC_CHANNEL, CONFIG_MIC1_ADC_CHANNEL, CONFIG_MIC_SPACING_MM);
    ESP_LOGI(TAG, "Band 800-2000 Hz, GCC-PHAT, NFFT=%d, fs=%.0f Hz", NFFT, MIC_FS);

    /* Let the IIR filters settle. */
    for (int i = 0; i < 2; i++) {
        if (!capture_window()) {
            ESP_LOGE(TAG, "Initial capture failed");
            return;
        }
        biquad_filter(s_x0, s_z0);
        biquad_filter(s_x1, s_z1);
    }

    float hist[3] = {0};
    int hist_idx = 0;
    int hist_fill = 0;
    float smooth_angle = -1.0f;
    uint32_t windows = 0;

    while (true) {
        if (!capture_window()) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        biquad_filter(s_x0, s_z0);
        biquad_filter(s_x1, s_z1);

        float rms0 = rms_of(s_x0);
        float rms1 = rms_of(s_x1);

        float angle, tau_us, peak_ratio;
        if (!estimate_bearing(&angle, &tau_us, &peak_ratio)) {
            continue;
        }

        windows++;
        if (windows <= 2) {
            continue;
        }

        hist[hist_idx] = angle;
        hist_idx = (hist_idx + 1) % 3;
        if (hist_fill < 3) {
            hist_fill++;
        }

        float target = (hist_fill == 3) ? median3(hist) : angle;
        if (smooth_angle < 0.0f) {
            smooth_angle = target;
        } else {
            const float alpha = (float)CONFIG_LED_RING_SMOOTHING_PERCENT / 100.0f;
            float step = alpha * (target - smooth_angle);
            const float max_step = (float)CONFIG_LED_RING_MAX_STEP_DEG;
            if (step > max_step) {
                step = max_step;
            } else if (step < -max_step) {
                step = -max_step;
            }
            smooth_angle += step;
        }

        /* 10 Hz LED update, with the smoothed angle. */
        led_ring_show(smooth_angle);

        if ((windows % 5) == 0) {
            ESP_LOGI(TAG,
                     "theta=%6.1f deg (mirror %6.1f)  tau=%+7.2f us  peak=%5.1f  rms=%4.0f/%4.0f",
                     target, 360.0f - target, tau_us, peak_ratio, rms0, rms1);
            if (rms0 < 2.0f || rms1 < 2.0f) {
                ESP_LOGW(TAG, "Low signal on one mic; check bias/preamp");
            }
        }

        vTaskDelay(pdMS_TO_TICKS(1));
    }
}
