set(src_dirs
    .
)

set(include_dirs
    .
)

set(requires
    # ===== esp-dl 手势识别 =====
    hand_gesture_recognition

    # ===== 系统存储 =====
    nvs_flash

    # ===== Wi-Fi / SoftAP / HTTP =====
    esp_wifi
    esp_event
    esp_netif
    esp_http_client

    # ===== Camera =====
    esp32-camera
)

# ===== 板级支持 =====
if (IDF_TARGET STREQUAL "esp32s3")
    list(APPEND requires
        esp32_s3_eye_noglib
        esp_lcd
    )
elseif (IDF_TARGET STREQUAL "esp32p4")
    list(APPEND requires
        esp32_p4_function_ev_board_noglib
        esp_lcd
    )
endif()

# ===== 内嵌手势图片资源 =====
file(GLOB embed_files "${PROJECT_DIR}/gestures/*.jpg")

idf_component_register(
    SRC_DIRS       ${src_dirs}
    INCLUDE_DIRS   ${include_dirs}
    REQUIRES       ${requires}
    EMBED_FILES    ${embed_files}
)
