idf_component_register(SRCS "ui.cpp"
    "fonts/sonokids_text_14.c" "fonts/sonokids_text_16.c" "fonts/sonokids_text_18.c"
    "fonts/sonokids_text_20.c" "fonts/sonokids_text_24.c"
    INCLUDE_DIRS "include" REQUIRES model artwork board lvgl esp_timer)
target_compile_definitions(${COMPONENT_LIB} PRIVATE LV_LVGL_H_INCLUDE_SIMPLE)
