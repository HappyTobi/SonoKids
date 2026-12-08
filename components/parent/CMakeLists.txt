idf_component_register(
    SRCS "parent.cpp" "core.cpp" "storage.cpp"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES model
    PRIV_REQUIRES artwork nvs_flash esp_http_server esp_timer esp_system mbedtls json lwip
    EMBED_TXTFILES "web/index.html" "web/app.js" "web/style.css"
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
