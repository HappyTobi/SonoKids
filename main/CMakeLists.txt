idf_component_register(SRCS "main.cpp" INCLUDE_DIRS "."
    REQUIRES model board ui network parent ma_client update nvs_flash esp_app_format)
