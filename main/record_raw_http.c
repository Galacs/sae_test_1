/*
 * Record PCM from an analog microphone connected to the ESP32 internal ADC
 * (ADC1) and upload it to the example HTTP server as a chunked WAV stream.
 *
 * The ADC continuous (DMA) driver samples at 32 kHz; consecutive pairs are
 * averaged and decimated to 16 kHz mono 16-bit PCM.
 *
 * Wiring (default):
 *   mic module OUT -> GPIO34 (ADC1_CH6)
 *   mic module VCC -> 3.3 V
 *   mic module GND -> GND
 * Use a microphone module with a biased/AC-coupled output (e.g. MAX9814 or
 * MAX4466).  A bare electret capsule needs its own bias resistor and coupling
 * capacitor.
 *
 * REC  button: GPIO36 (active low) - press to record, release to upload
 * MODE button: GPIO39 (active low) - restart
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#include "esp_adc/adc_continuous.h"
#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

#include "driver/gpio.h"
#include "hal/adc_types.h"
#include "soc/soc_caps.h"

static const char *TAG = "REC_RAW_HTTP";

/* ---- Microphone / ADC configuration ------------------------------------ */

/* ADC1 channel -> GPIO mapping on ESP32:
 * 0=GPIO36, 1=GPIO37, 2=GPIO38, 3=GPIO39,
 * 4=GPIO32, 5=GPIO33, 6=GPIO34, 7=GPIO35. */
#define MIC_ADC_CHANNEL     ((adc_channel_t)CONFIG_MIC_ADC_CHANNEL)
#define MIC_ADC_ATTEN       ADC_ATTEN_DB_12     /* ~0 - 3.1 V input range */
#define MIC_ADC_GAIN        1                   /* external preamp provides gain */

/* The ESP32 ADC DMA minimum rate is 20 kHz, so sample at 32 kHz and
 * decimate by 2 to produce 16 kHz audio. */
#define ADC_SAMPLE_RATE     32000
#define ADC_DECIMATION      2
#define AUDIO_SAMPLE_RATE   (ADC_SAMPLE_RATE / ADC_DECIMATION)

#define AUDIO_BITS          16
#define AUDIO_CHANNELS      1

/* 1024 bytes = 512 ADC samples = 16 ms at 32 kHz */
#define ADC_FRAME_BYTES     1024
#define ADC_MAX_SAMPLES     (ADC_FRAME_BYTES / SOC_ADC_DIGI_RESULT_BYTES)
#define PCM_MAX_SAMPLES     (ADC_MAX_SAMPLES / ADC_DECIMATION)

/* Active-low record button.  GPIO0 is the BOOT button on most ESP32
 * development boards and has an internal pull-up.  Change REC_BUTTON_GPIO
 * in menuconfig if your board has a dedicated REC button. */
#define BUTTON_REC_GPIO     ((gpio_num_t)CONFIG_REC_BUTTON_GPIO)

static EventGroupHandle_t s_wifi_events;
#define WIFI_CONNECTED_BIT  BIT0

static adc_continuous_handle_t s_adc;
static int32_t s_dc_offset = 2048 * 16;
static int16_t s_pending_sample;
static bool s_have_pending;

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data)
{
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        ESP_LOGW(TAG, "Wi-Fi disconnected, reconnecting...");
        esp_wifi_connect();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "Got IP: " IPSTR, IP2STR(&event->ip_info.ip));
        xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
    }
}

static void wifi_init_sta(void)
{
    s_wifi_events = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                                        &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                                        &wifi_event_handler, NULL, NULL));

    wifi_config_t wifi_config = {0};
    strncpy((char *)wifi_config.sta.ssid, CONFIG_WIFI_SSID, sizeof(wifi_config.sta.ssid) - 1);
    strncpy((char *)wifi_config.sta.password, CONFIG_WIFI_PASSWORD, sizeof(wifi_config.sta.password) - 1);
    wifi_config.sta.threshold.authmode = WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_ps(WIFI_PS_NONE);

    ESP_LOGI(TAG, "Connecting to Wi-Fi SSID \"%s\"...", CONFIG_WIFI_SSID);
    xEventGroupWaitBits(s_wifi_events, WIFI_CONNECTED_BIT, pdFALSE, pdTRUE, portMAX_DELAY);
    ESP_LOGI(TAG, "Wi-Fi connected");
}

static void button_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << BUTTON_REC_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
}

static inline bool rec_pressed(void)
{
    return gpio_get_level(BUTTON_REC_GPIO) == 0;
}

static void adc_init(void)
{
    adc_continuous_handle_cfg_t adc_cfg = {
        .max_store_buf_size = 4096,
        .conv_frame_size = ADC_FRAME_BYTES,
    };
    ESP_ERROR_CHECK(adc_continuous_new_handle(&adc_cfg, &s_adc));

    adc_digi_pattern_config_t pattern = {
        .atten = MIC_ADC_ATTEN,
        .channel = MIC_ADC_CHANNEL,
        .unit = ADC_UNIT_1,
        .bit_width = SOC_ADC_DIGI_MAX_BITWIDTH,
    };
    adc_continuous_config_t dig_cfg = {
        .pattern_num = 1,
        .adc_pattern = &pattern,
        .sample_freq_hz = ADC_SAMPLE_RATE,
        .conv_mode = ADC_CONV_SINGLE_UNIT_1,
    };
    ESP_ERROR_CHECK(adc_continuous_config(s_adc, &dig_cfg));
}

/* Convert a 12-bit unsigned ADC value to signed 16-bit PCM.
 * A slow DC tracker removes the microphone bias / ADC offset. */
static inline int16_t adc_to_pcm(uint32_t raw)
{
    int32_t x = (int32_t)raw * 16;
    s_dc_offset += (x - s_dc_offset) / 512;
    int32_t sample = (x - s_dc_offset) * MIC_ADC_GAIN;
    if (sample > 32767) {
        sample = 32767;
    } else if (sample < -32768) {
        sample = -32768;
    }
    return (int16_t)sample;
}

static esp_http_client_handle_t upload_open(void)
{
    esp_http_client_config_t cfg = {
        .url = CONFIG_SERVER_URI,
        .method = HTTP_METHOD_POST,
        .timeout_ms = 10000,
    };
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == NULL) {
        ESP_LOGE(TAG, "Failed to create HTTP client");
        return NULL;
    }

    char value[16];
    snprintf(value, sizeof(value), "%d", AUDIO_SAMPLE_RATE);
    esp_http_client_set_header(client, "x-audio-sample-rates", value);
    snprintf(value, sizeof(value), "%d", AUDIO_BITS);
    esp_http_client_set_header(client, "x-audio-bits", value);
    snprintf(value, sizeof(value), "%d", AUDIO_CHANNELS);
    esp_http_client_set_header(client, "x-audio-channel", value);

    /* Negative content length selects Transfer-Encoding: chunked */
    if (esp_http_client_open(client, -1) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open HTTP connection to %s", CONFIG_SERVER_URI);
        esp_http_client_cleanup(client);
        return NULL;
    }
    return client;
}

static void record_and_upload(void)
{
    esp_http_client_handle_t client = upload_open();
    if (client == NULL) {
        return;
    }

    if (adc_continuous_start(s_adc) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start ADC");
        esp_http_client_close(client);
        esp_http_client_cleanup(client);
        return;
    }

    static adc_continuous_data_t adc_data[ADC_MAX_SAMPLES];
    static int16_t pcm[PCM_MAX_SAMPLES];
    int total = 0;
    bool ok = true;

    s_have_pending = false;
    s_dc_offset = 2048 * 16;

    while (rec_pressed()) {
        uint32_t num = 0;
        esp_err_t ret = adc_continuous_read_parse(s_adc, adc_data, ADC_MAX_SAMPLES, &num, 100);
        if (ret != ESP_OK) {
            continue;
        }

        int n = 0;
        for (uint32_t i = 0; i < num; i++) {
            if (!adc_data[i].valid) {
                continue;
            }
            int16_t sample = adc_to_pcm(adc_data[i].raw_data);
            if (!s_have_pending) {
                s_pending_sample = sample;
                s_have_pending = true;
            } else {
                if (n < PCM_MAX_SAMPLES) {
                    /* simple 2-tap average also acts as a mild low-pass */
                    pcm[n++] = (int16_t)(((int32_t)s_pending_sample + sample) / 2);
                }
                s_have_pending = false;
            }
        }

        int bytes = n * (int)sizeof(int16_t);
        if (bytes <= 0) {
            continue;
        }

        if (esp_http_client_chunk_write_begin(client, bytes) != 0 ||
                esp_http_client_write(client, (const char *)pcm, bytes) != bytes ||
                esp_http_client_chunk_write_end(client, false) != 0) {
            ESP_LOGE(TAG, "HTTP write failed after %d bytes", total);
            ok = false;
            break;
        }
        total += bytes;
        ESP_LOGD(TAG, "Sent %d bytes", total);
    }

    adc_continuous_stop(s_adc);

    if (ok) {
        if (esp_http_client_write(client, "0\r\n\r\n", 5) != 5) {
            ESP_LOGE(TAG, "Failed to send final chunk");
        } else if (esp_http_client_fetch_headers(client) >= 0) {
            ESP_LOGI(TAG, "Upload complete: %d bytes, HTTP status %d", total,
                     esp_http_client_get_status_code(client));
        }
    }

    esp_http_client_close(client);
    esp_http_client_cleanup(client);
}

void app_main(void)
{
    esp_log_level_set("*", ESP_LOG_WARN);
    esp_log_level_set(TAG, ESP_LOG_INFO);

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    wifi_init_sta();
    button_init();
    adc_init();

    ESP_LOGI(TAG, "Mic input: ADC1 channel %d, %d Hz mono",
             MIC_ADC_CHANNEL, AUDIO_SAMPLE_RATE);
    ESP_LOGI(TAG, "REC button: GPIO%d (active low), level=%d",
             BUTTON_REC_GPIO, gpio_get_level(BUTTON_REC_GPIO));
    ESP_LOGI(TAG, "Press the [Rec]/BOOT button to record, release it to upload");

    /* If the button is already low at boot (for example because the USB-UART
     * auto-reset circuit holds GPIO0 low), wait for it to be released before
     * arming the record loop. */
    while (gpio_get_level(BUTTON_REC_GPIO) == 0) {
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    while (true) {
        if (!rec_pressed()) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        /* Debounce */
        vTaskDelay(pdMS_TO_TICKS(30));
        if (!rec_pressed()) {
            continue;
        }

        ESP_LOGI(TAG, "Recording...");
        record_and_upload();

        while (rec_pressed()) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        ESP_LOGI(TAG, "Ready");
    }
}
