idf_component_register(SRCS "update.cpp" "update_policy.cpp" "update_health.cpp"
    INCLUDE_DIRS "include"
    REQUIRES model app_update esp_http_client mbedtls json esp_system)

if(NOT CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE OR NOT CONFIG_MBEDTLS_CERTIFICATE_BUNDLE)
    message(FATAL_ERROR "Signed OTA requires bootloader rollback and the TLS certificate bundle")
endif()

# Trust is build-time only. Do not fetch a key from the release being verified.
if(NOT DEFINED SONOKIDS_UPDATE_PUBLIC_KEY_FILE)
    set(SONOKIDS_UPDATE_PUBLIC_KEY_FILE "${CMAKE_CURRENT_SOURCE_DIR}/trusted_public_key.pem")
endif()
if(SONOKIDS_UPDATE_PUBLIC_KEY_FILE)
    if(NOT EXISTS "${SONOKIDS_UPDATE_PUBLIC_KEY_FILE}")
        message(FATAL_ERROR "SONOKIDS_UPDATE_PUBLIC_KEY_FILE does not exist")
    endif()
    file(READ "${SONOKIDS_UPDATE_PUBLIC_KEY_FILE}" OTA_PUBLIC_KEY)
    if(NOT OTA_PUBLIC_KEY MATCHES "-----BEGIN PUBLIC KEY-----" OR
       OTA_PUBLIC_KEY MATCHES "PRIVATE KEY")
        message(FATAL_ERROR "OTA trust file must contain only an SPKI PUBLIC KEY")
    endif()
else()
    set(OTA_PUBLIC_KEY "")
endif()
configure_file("trusted_key.hpp.in" "${CMAKE_CURRENT_BINARY_DIR}/trusted_key.hpp" @ONLY)
target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
