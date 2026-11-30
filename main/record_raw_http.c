/*
 * Record raw PCM from the on-board microphone (ES8388 ADC) and upload it to
 * the example HTTP server as a chunked WAV stream.
 *
 * This is a native ESP-IDF v6.x implementation of the original ESP-ADF
 * "pipeline_raw_http" example.  It uses the new I2S/I2C drivers and the
 * esp_codec_dev component, so it does not depend on ESP-ADF.
 *
 * Hardware: ESP32-Lyrat V4.3 (ES8388 codec)
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/task.h"

#include "esp_event.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "nvs_flash.h"

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"

#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "es8388_codec.h"

static const char *TAG = "REC_RAW_HTTP";

/* ESP32-Lyrat V4.3 board wiring */
#define I2C_SDA_GPIO        GPIO_NUM_18
#define I2C_SCL_GPIO        GPIO_NUM_23

#define I2S_MCLK_GPIO       GPIO_NUM_0
#define I2S_BCLK_GPIO       GPIO_NUM_5
#define I2S_WS_GPIO         GPIO_NUM_25
#define I2S_DOUT_GPIO       GPIO_NUM_26
#define I2S_DIN_GPIO        GPIO_NUM_35

#define BUTTON_REC_GPIO     GPIO_NUM_36
#define BUTTON_MODE_GPIO    GPIO_NUM_39

#define AUDIO_SAMPLE_RATE   16000
#define AUDIO_BITS          16
#define AUDIO_CHANNELS      1

/* Read 512 stereo frames at a time, send 512 mono samples */
#define READ_FRAMES         512

static EventGroupHandle_t s_wifi_events;
#define WIFI_CONNECTED_BIT  BIT0

static i2c_master_bus_handle_t s_i2c_bus;
static i2s_chan_handle_t s_i2s_rx;
static esp_codec_dev_handle_t s_codec;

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
        .pin_bit_mask = (1ULL << BUTTON_REC_GPIO) | (1ULL << BUTTON_MODE_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&io));
}

static inline bool button_pressed(void)
{
    return gpio_get_level(BUTTON_REC_GPIO) == 0;
}

static void codec_hw_init(void)
{
    i2c_master_bus_config_t i2c_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = I2C_SDA_GPIO,
        .scl_io_num = I2C_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_cfg, &s_i2c_bus));

    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 6;
    chan_cfg.dma_frame_num = 240;
    chan_cfg.auto_clear = true;
    ESP_ERROR_CHECK(i2s_new_channel(&chan_cfg, NULL, &s_i2s_rx));

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_MCLK_GPIO,
            .bclk = I2S_BCLK_GPIO,
            .ws = I2S_WS_GPIO,
            .dout = I2S_DOUT_GPIO,
            .din = I2S_DIN_GPIO,
            .invert_flags = {.mclk_inv = false, .bclk_inv = false, .ws_inv = false},
        },
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(s_i2s_rx, &std_cfg));

    audio_codec_i2c_cfg_t i2c_codec_cfg = {
        .port = I2C_NUM_0,
        .addr = ES8388_CODEC_DEFAULT_ADDR,
        .bus_handle = s_i2c_bus,
    };
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&i2c_codec_cfg);
    assert(ctrl_if);

    audio_codec_i2s_cfg_t i2s_codec_cfg = {
        .port = I2S_NUM_0,
        .rx_handle = s_i2s_rx,
        .tx_handle = NULL,
    };
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&i2s_codec_cfg);
    assert(data_if);

    es8388_codec_cfg_t es_cfg = {
        .ctrl_if = ctrl_if,
        .gpio_if = audio_codec_new_gpio(),
        .codec_mode = ESP_CODEC_DEV_WORK_MODE_ADC,
        .master_mode = false,
        .pa_pin = -1,
        .pa_reverted = false,
        .hw_gain = {
            .pa_voltage = 5.0f,
            .codec_dac_voltage = 3.3f,
        },
    };
    const audio_codec_if_t *codec_if = es8388_codec_new(&es_cfg);
    assert(codec_if);

    esp_codec_dev_cfg_t dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN,
        .codec_if = codec_if,
        .data_if = data_if,
    };
    s_codec = esp_codec_dev_new(&dev_cfg);
    assert(s_codec);
}

static bool codec_open(void)
{
    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = AUDIO_BITS,
        .channel = 2,
        .channel_mask = 0,
        .sample_rate = AUDIO_SAMPLE_RATE,
        .mclk_multiple = 0,
    };
    int ret = esp_codec_dev_open(s_codec, &fs);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "Failed to open codec: %d", ret);
        return false;
    }
    esp_codec_dev_set_in_gain(s_codec, 0.0f);
    return true;
}

static void codec_close(void)
{
    if (s_codec) {
        esp_codec_dev_close(s_codec);
    }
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
    if (!codec_open()) {
        return;
    }

    esp_http_client_handle_t client = upload_open();
    if (client == NULL) {
        codec_close();
        return;
    }

    static int16_t raw[READ_FRAMES * 2];
    static int16_t mono[READ_FRAMES];
    bool ok = true;
    int total = 0;

    while (button_pressed()) {
        int n = esp_codec_dev_read(s_codec, raw, sizeof(raw));
        if (n <= 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        int frames = n / (int)(2 * sizeof(int16_t)); /* stereo 16-bit frames */
        if (frames > READ_FRAMES) {
            frames = READ_FRAMES;
        }
        for (int i = 0; i < frames; i++) {
            mono[i] = raw[2 * i]; /* left channel */
        }
        int bytes = frames * (int)sizeof(int16_t);
        if (bytes <= 0) {
            continue;
        }

        if (esp_http_client_chunk_write_begin(client, bytes) != 0 ||
                esp_http_client_write(client, (const char *)mono, bytes) != bytes ||
                esp_http_client_chunk_write_end(client, false) != 0) {
            ESP_LOGE(TAG, "HTTP write failed after %d bytes", total);
            ok = false;
            break;
        }
        total += bytes;
        ESP_LOGD(TAG, "Sent %d bytes", total);
    }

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
    codec_close();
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
    codec_hw_init();

    ESP_LOGI(TAG, "Press the [Rec] button to record, release it to upload");

    while (true) {
        if (gpio_get_level(BUTTON_MODE_GPIO) == 0) {
            ESP_LOGI(TAG, "Mode button pressed, restarting...");
            esp_restart();
        }
        if (!button_pressed()) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }

        /* Debounce */
        vTaskDelay(pdMS_TO_TICKS(30));
        if (!button_pressed()) {
            continue;
        }

        ESP_LOGI(TAG, "Recording...");
        record_and_upload();

        while (button_pressed()) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        ESP_LOGI(TAG, "Ready");
    }
}
