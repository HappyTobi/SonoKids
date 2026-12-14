idf_component_register(SRCS "content.cpp" "artwork.cpp" "xml.cpp" "control.cpp" "http.cpp" "library.cpp"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES lvgl esp_http_client)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
