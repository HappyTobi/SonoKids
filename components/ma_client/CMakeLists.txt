idf_component_register(
    SRCS "src/core.cpp" "src/protocol.cpp" "src/ma_client.cpp"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES model
    PRIV_REQUIRES json esp_timer mbedtls pthread esp_websocket_client
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
