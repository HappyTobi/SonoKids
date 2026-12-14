idf_component_register(SRCS "main.cpp" "measure.cpp" INCLUDE_DIRS "."
    REQUIRES model board ui network parent backend update nvs_flash esp_app_format lwip)
