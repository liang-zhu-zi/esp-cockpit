set(ESP_COCKPIT_SRCS
    "src/core/esp_cockpit_core.c"
    "src/transport/esp_cockpit_transport.c"
    "src/rpc/esp_cockpit_rpc.c"
    "src/security/esp_cockpit_security.c"
    "src/webui/esp_cockpit_webui.c"
    "src/sub/esp_cockpit_sub.c"
)

set(ESP_COCKPIT_PRIV_REQUIRES
    esp_https_server
    esp_http_server
    esp_netif
    esp_event
    nvs_flash
    mbedtls
    esp_timer
    freertos
)

if(CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP OR CONFIG_ESP_COCKPIT_PLUGIN_MANAGED_WIFI)
    list(APPEND ESP_COCKPIT_PRIV_REQUIRES esp_wifi)
endif()

idf_component_register(
    SRCS ${ESP_COCKPIT_SRCS}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES esp_common
    PRIV_REQUIRES ${ESP_COCKPIT_PRIV_REQUIRES}
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    if(NOT "${IDF_TARGET}" STREQUAL "linux")
        if(NOT CONFIG_ESP_HTTPS_SERVER_ENABLE)
            message(FATAL_ERROR "ESP-Cockpit requires CONFIG_ESP_HTTPS_SERVER_ENABLE=y.")
        endif()
        if(NOT CONFIG_HTTPD_WS_SUPPORT)
            message(FATAL_ERROR "ESP-Cockpit requires CONFIG_HTTPD_WS_SUPPORT=y.")
        endif()
        if(NOT CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT OR NOT CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT)
            message(FATAL_ERROR "ESP-Cockpit requires CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_SUPPORT=y and CONFIG_HTTPD_WS_POST_HANDSHAKE_CB_SUPPORT=y (ESP-IDF v6.1.1 no longer calls uri->handler for WS upgrade handshakes).")
        endif()
        if(NOT DEFINED CONFIG_LWIP_MAX_SOCKETS OR CONFIG_LWIP_MAX_SOCKETS LESS 20)
            message(FATAL_ERROR "ESP-Cockpit requires CONFIG_LWIP_MAX_SOCKETS >= 20 (3 internal httpd sockets + >=12 open sockets + system headroom).")
        endif()
        if(CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT AND NOT CONFIG_MBEDTLS_X509_CSR_WRITE_C)
            message(FATAL_ERROR "CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT=y requires CONFIG_MBEDTLS_X509_CSR_WRITE_C=y (ensure CONFIG_MBEDTLS_X509_CREATE_C=y).")
        endif()
    endif()

    if(CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION)
        message(WARNING "CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION is enabled. DO NOT ship production firmware with this option.")
        target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/test/include")
    endif()

    include("${CMAKE_CURRENT_LIST_DIR}/cmake/webui_embed.cmake")
    set(_esp_cockpit_embedded_gz "${CMAKE_CURRENT_BINARY_DIR}/webui_embedded.gz")
    esp_cockpit_prepare_embedded_webui(
        "${CMAKE_CURRENT_LIST_DIR}"
        "${CMAKE_SOURCE_DIR}"
        "${_esp_cockpit_embedded_gz}"
    )
    target_add_binary_data(${COMPONENT_LIB} "${_esp_cockpit_embedded_gz}" BINARY)
endif()
