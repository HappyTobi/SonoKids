idf_component_register(SRCS "network.cpp" INCLUDE_DIRS "include"
    REQUIRES model esp_wifi esp_netif esp_event esp_timer nvs_flash lwip mdns)
