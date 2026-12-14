idf_component_register(SRCS "artwork.cpp" "jpeg.cpp" "decode.cpp" "scaled.cpp" INCLUDE_DIRS "include"
    REQUIRES model esp_http_client mbedtls lvgl)
