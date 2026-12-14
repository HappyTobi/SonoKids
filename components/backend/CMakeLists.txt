idf_component_register(
    SRCS "registry.cpp" "ma_backend.cpp" "sonos_backend.cpp"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    REQUIRES model
    PRIV_REQUIRES ma_client sonos_client artwork pthread esp_timer
)
target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
