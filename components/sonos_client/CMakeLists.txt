idf_component_register(SRCS "content.cpp" "xml.cpp" "control.cpp" "http.cpp" "library.cpp" "ssdp.cpp" "discovery.cpp" "events.cpp" "listener.cpp"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES esp_http_client mbedtls lwip esp_timer esp_netif)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
