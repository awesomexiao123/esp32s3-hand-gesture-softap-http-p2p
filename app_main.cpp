#include <cstring>
#include <list>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "esp_err.h"
#include "nvs_flash.h"

#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"

#include "esp_camera.h"
#include "esp_http_client.h"

#include "dl_image.hpp"
#include "dl_image_jpeg.hpp"
#include "hand_detect.hpp"
#include "hand_gesture_recognition.hpp"

#include "camera_pins.h"

static const char *TAG = "HAND_SOFTAP";

/* ================= SoftAP 配置 ================= */
#define WIFI_SSID      "HAND_AP"
#define WIFI_PASS      "12345678"
#define WIFI_CHANNEL   1
#define MAX_STA_CONN   2

/* ================= Station HTTP ================= */
#define STATION_IP     "192.168.4.2"
#define STATION_PORT   80

/* ================= SoftAP 初始化 ================= */
static void wifi_init_softap(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    wifi_config_t wifi_config = {};
    strcpy((char *)wifi_config.ap.ssid, WIFI_SSID);
    strcpy((char *)wifi_config.ap.password, WIFI_PASS);

    wifi_config.ap.ssid_len       = strlen(WIFI_SSID);
    wifi_config.ap.channel        = WIFI_CHANNEL;
    wifi_config.ap.max_connection = MAX_STA_CONN;
    wifi_config.ap.authmode       = WIFI_AUTH_WPA_WPA2_PSK;

    if (strlen(WIFI_PASS) == 0) wifi_config.ap.authmode = WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "SoftAP started: SSID=%s IP=192.168.4.1", WIFI_SSID);
}

/* ================= Camera 初始化 ================= */
static esp_err_t init_camera()
{
    camera_config_t config = {};
    config.ledc_channel = LEDC_CHANNEL_0;
    config.ledc_timer   = LEDC_TIMER_0;

    config.pin_d0 = Y2_GPIO_NUM;
    config.pin_d1 = Y3_GPIO_NUM;
    config.pin_d2 = Y4_GPIO_NUM;
    config.pin_d3 = Y5_GPIO_NUM;
    config.pin_d4 = Y6_GPIO_NUM;
    config.pin_d5 = Y7_GPIO_NUM;
    config.pin_d6 = Y8_GPIO_NUM;
    config.pin_d7 = Y9_GPIO_NUM;

    config.pin_xclk  = XCLK_GPIO_NUM;
    config.pin_pclk  = PCLK_GPIO_NUM;
    config.pin_vsync = VSYNC_GPIO_NUM;
    config.pin_href  = HREF_GPIO_NUM;
    config.pin_sccb_sda = SIOD_GPIO_NUM;
    config.pin_sccb_scl = SIOC_GPIO_NUM;
    config.pin_pwdn  = PWDN_GPIO_NUM;
    config.pin_reset = RESET_GPIO_NUM;

    config.xclk_freq_hz = 16000000;
    config.pixel_format = PIXFORMAT_JPEG;

    // 关键：直接让相机出 240x240（你现在就是这个），先保持稳定
    config.frame_size   = FRAMESIZE_240X240;
    config.jpeg_quality = 15;
    config.fb_count     = 2;     // 缓冲多一帧更稳

    return esp_camera_init(&config);
}

/* ================= HTTP 发送 ================= */
static void send_http_cmd(const char *cmd)
{
    char url[128];
    snprintf(url, sizeof(url), "http://%s:%d/arm?cmd=%s", STATION_IP, STATION_PORT, cmd);

    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.method = HTTP_METHOD_GET;
    cfg.timeout_ms = 1500;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client) return;

    esp_err_t err = esp_http_client_perform(client);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "HTTP sent: %s", cmd);
    } else {
        ESP_LOGW(TAG, "HTTP failed: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);
}

/* ================= 手势事件 ================= */
static void on_gesture_event(const char *name, float score)
{
    if (score < 0.80f) return;

    // 注意：你的日志里出现过 "two" / "no_gesture" / "dislike" 这类小写或别名
    // 所以这里同时兼容大小写/别名（先让系统可用）
    ESP_LOGI(TAG, "EVENT: %s (%.2f)", name, score);

    if (!strcmp(name, "FIVE") || !strcmp(name, "five")) {
        send_http_cmd("five");
    } else if (!strcmp(name, "TWO") || !strcmp(name, "two")) {
        send_http_cmd("two");
    } else if (!strcmp(name, "OK") || !strcmp(name, "ok")) {
        send_http_cmd("ok");
    }
}

/* ================= 识别任务（稳态版） ================= */
static void hand_gesture_task(void *arg)
{
    // 1) 先把内部疯狂刷 W 的 tag 静音（核心：避免 UART 打印卡死）
    esp_log_level_set("HandGestureRecognizer", ESP_LOG_ERROR);

    // 2) 模型/对象一次性创建（避免 loop 里动态加载卡顿）
    HandDetect *hand_detect = new HandDetect();
    HandGestureRecognizer *gesture =
        new HandGestureRecognizer(HandGestureCls::MOBILENETV2_0_5_S8_V1);

    // 3) 先做一次“热身推理”，把 model load 完（避免运行中突然 load）
    {
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb) {
            dl::image::jpeg_img_t jpeg = {.data = fb->buf, .data_len = fb->len};
            auto rgb = dl::image::sw_decode_jpeg(jpeg, dl::image::DL_IMAGE_PIX_TYPE_RGB888);
            esp_camera_fb_return(fb);
            if (rgb.data) {
                auto det = hand_detect->run(rgb);
                (void)gesture->recognize(rgb, det);
                heap_caps_free(rgb.data);
            }
        }
    }

    // 4) 识别节奏：先稳（2 FPS），稳定后你再调到 5~10 FPS
    const TickType_t infer_period = pdMS_TO_TICKS(500);
    TickType_t last = xTaskGetTickCount();

    while (true) {
        // 丢旧帧：只取最新，避免拿到过时帧
        camera_fb_t *fb = nullptr;
        for (int i = 0; i < 2; i++) {
            camera_fb_t *tmp = esp_camera_fb_get();
            if (tmp) {
                if (fb) esp_camera_fb_return(fb);
                fb = tmp;
            }
        }
        if (!fb) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        dl::image::jpeg_img_t jpeg = {.data = fb->buf, .data_len = fb->len};
        auto rgb = dl::image::sw_decode_jpeg(jpeg, dl::image::DL_IMAGE_PIX_TYPE_RGB888);
        esp_camera_fb_return(fb);

        if (!rgb.data) {
            vTaskDelayUntil(&last, infer_period);
            continue;
        }

        // 重点：先不要你自己的 resize/crop 了（你相机已经 240x240）
        // 额外 resize 会降低细节，反而更难 detect。
        auto det = hand_detect->run(rgb);
        auto cls = gesture->recognize(rgb, det);

        for (auto &res : cls) {
            on_gesture_event(res.cat_name, res.score);
        }

        heap_caps_free(rgb.data);

        // 给 idle / Wi-Fi 足够时间
        vTaskDelayUntil(&last, infer_period);
    }
}

extern "C" void app_main(void)
{
    // 全局日志控制：保留你自己的 info，但压住模型内部刷屏
    esp_log_level_set("*", ESP_LOG_INFO);
    esp_log_level_set("HandGestureRecognizer", ESP_LOG_ERROR);
    esp_log_level_set("hand_gesture_cls", ESP_LOG_WARN);
    esp_log_level_set("dl::Model", ESP_LOG_WARN);

    ESP_LOGI(TAG, "Init SoftAP...");
    wifi_init_softap();

    ESP_LOGI(TAG, "Init camera...");
    ESP_ERROR_CHECK(init_camera());
    ESP_LOGI(TAG, "Camera ready");

    // 摄像头预热
    for (int i = 0; i < 5; ++i) {
        camera_fb_t *fb = esp_camera_fb_get();
        if (fb) esp_camera_fb_return(fb);
        vTaskDelay(pdMS_TO_TICKS(50));
    }

    // 关键：把任务放 CPU0，CPU1 留给 Wi-Fi/idle，避免 IDLE1 WDT
    xTaskCreatePinnedToCore(
        hand_gesture_task,
        "hand_gesture_task",
        12 * 1024,
        nullptr,
        5,
        nullptr,
        0
    );
}
