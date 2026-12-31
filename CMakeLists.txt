set(ESP_COCKPIT_SRCS
    "src/core/esp_cockpit_core.c"
    "src/core/esp_cockpit_osal.c"
    "src/core/esp_cockpit_value.c"
    "src/transport/esp_cockpit_transport_logic.c"
    "src/transport/esp_cockpit_transport.c"
    "src/rpc/esp_cockpit_json_scan.c"
    "src/rpc/esp_cockpit_rpc.c"
    "src/rpc/esp_cockpit_rpc_dispatch.c"
    "src/security/esp_cockpit_crypto.c"
    "src/security/esp_cockpit_kdf.c"
    "src/security/esp_cockpit_pki.c"
    "src/security/esp_cockpit_store_nvs.c"
    "src/security/esp_cockpit_ecwp.c"
    "src/security/esp_cockpit_audit.c"
    "src/security/esp_cockpit_session.c"
    "src/security/esp_cockpit_security.c"
    "src/webui/esp_cockpit_fextra.c"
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
    esp_hw_support
    heap
    espressif__cjson
    espressif__zlib
)

idf_component_register(
    SRCS ${ESP_COCKPIT_SRCS}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    REQUIRES esp_common
    PRIV_REQUIRES ${ESP_COCKPIT_PRIV_REQUIRES}
)

if(NOT CMAKE_BUILD_EARLY_EXPANSION)
    foreach(_esp_cockpit_unimpl_plugin
            CONFIG_ESP_COCKPIT_PLUGIN_MANAGED_WIFI
            CONFIG_ESP_COCKPIT_PLUGIN_HTTP_OTA
            CONFIG_ESP_COCKPIT_PLUGIN_SYSINFO
            CONFIG_ESP_COCKPIT_PLUGIN_SYSLOG)
        if(${_esp_cockpit_unimpl_plugin})
            message(FATAL_ERROR "${_esp_cockpit_unimpl_plugin}=y is reserved for future releases and is not implemented in ESP-Cockpit v1.1.x (see docs/05-plugins-and-roadmap.md).")
        endif()
    endforeach()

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
        if(CONFIG_ESP_COCKPIT_ENABLE_CERT_MGMT OR CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP)
            if(NOT CONFIG_MBEDTLS_X509_CSR_WRITE_C)
                message(FATAL_ERROR "ESP-Cockpit cert management / recovery AP requires CONFIG_MBEDTLS_X509_CSR_WRITE_C=y (ensure CONFIG_MBEDTLS_X509_CREATE_C=y).")
            endif()
            if(NOT CONFIG_MBEDTLS_PEM_WRITE_C)
                message(FATAL_ERROR "ESP-Cockpit cert management / recovery AP requires CONFIG_MBEDTLS_PEM_WRITE_C=y.")
            endif()
            if(NOT CONFIG_MBEDTLS_PK_WRITE_C)
                message(FATAL_ERROR "ESP-Cockpit cert management / recovery AP requires CONFIG_MBEDTLS_PK_WRITE_C=y.")
            endif()
        endif()
        if(CONFIG_ESP_COCKPIT_ENABLE_IDENTITY_RECOVERY_AP OR CONFIG_ESP_COCKPIT_PLUGIN_MANAGED_WIFI)
            idf_build_get_property(_esp_cockpit_build_comps BUILD_COMPONENTS)
            if(NOT "esp_wifi" IN_LIST _esp_cockpit_build_comps)
                message(FATAL_ERROR "ESP-Cockpit Wi-Fi features require the esp_wifi component to be present in BUILD_COMPONENTS.")
            endif()
            idf_component_optional_requires(PRIVATE esp_wifi)
        endif()
    endif()

    if(CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION)
        set(_esp_cockpit_fi_header "${CMAKE_CURRENT_LIST_DIR}/test/include/esp_cockpit_test_fi.h")
        if(NOT EXISTS "${_esp_cockpit_fi_header}")
            message(FATAL_ERROR "CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION=y requires test/include/esp_cockpit_test_fi.h, which is excluded from packaged component releases.")
        endif()
        message(WARNING "CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION is enabled. DO NOT ship production firmware with this option.")
        target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/test/include")
        target_sources(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/src/core/esp_cockpit_fi.c")
    endif()

    # Generate ECWP v1 offline weak-password denylist binary from configured source list.
    if(DEFINED PYTHON AND NOT "${PYTHON}" STREQUAL "")
        set(_esp_cockpit_python "${PYTHON}")
    else()
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        set(_esp_cockpit_python "${Python3_EXECUTABLE}")
    endif()

    if(DEFINED CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_PATH AND NOT "${CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_PATH}" STREQUAL "")
        set(_esp_cockpit_weakpw_src "${CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_PATH}")
        if(NOT IS_ABSOLUTE "${_esp_cockpit_weakpw_src}")
            set(_esp_cockpit_weakpw_src "${CMAKE_SOURCE_DIR}/${_esp_cockpit_weakpw_src}")
        endif()
    else()
        set(_esp_cockpit_weakpw_src "${CMAKE_CURRENT_LIST_DIR}/assets/weak_passwords_default.txt")
    endif()
    get_filename_component(_esp_cockpit_weakpw_src "${_esp_cockpit_weakpw_src}" ABSOLUTE)

    if(DEFINED CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_MAX_ENTRIES AND NOT "${CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_MAX_ENTRIES}" STREQUAL "")
        set(_esp_cockpit_weakpw_max "${CONFIG_ESP_COCKPIT_WEAK_PASSWORD_LIST_MAX_ENTRIES}")
    else()
        set(_esp_cockpit_weakpw_max 10000)
    endif()

    set(_esp_cockpit_weakpw_script "${CMAKE_CURRENT_LIST_DIR}/tools/gen_weak_passwords.py")
    set(_esp_cockpit_weakpw_bin "${CMAKE_CURRENT_BINARY_DIR}/weak_passwords_ecwp.bin")

    execute_process(
        COMMAND "${_esp_cockpit_python}" "${_esp_cockpit_weakpw_script}"
            --input "${_esp_cockpit_weakpw_src}"
            --output-bin "${_esp_cockpit_weakpw_bin}"
            --max-entries "${_esp_cockpit_weakpw_max}"
        RESULT_VARIABLE _esp_cockpit_weakpw_res
        OUTPUT_VARIABLE _esp_cockpit_weakpw_out
        ERROR_VARIABLE _esp_cockpit_weakpw_err
    )
    if(NOT _esp_cockpit_weakpw_res EQUAL 0)
        message(FATAL_ERROR "Failed to generate ECWP v1 weak password table from ${_esp_cockpit_weakpw_src}: ${_esp_cockpit_weakpw_err}")
    endif()
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${_esp_cockpit_weakpw_src}"
        "${_esp_cockpit_weakpw_script}"
    )
    target_add_binary_data(${COMPONENT_LIB} "${_esp_cockpit_weakpw_bin}" BINARY)

    include("${CMAKE_CURRENT_LIST_DIR}/cmake/webui_embed.cmake")
    set(_esp_cockpit_embedded_gz "${CMAKE_CURRENT_BINARY_DIR}/webui_embedded.gz")
    esp_cockpit_prepare_embedded_webui(
        "${CMAKE_CURRENT_LIST_DIR}"
        "${CMAKE_SOURCE_DIR}"
        "${_esp_cockpit_embedded_gz}"
    )
    target_add_binary_data(${COMPONENT_LIB} "${_esp_cockpit_embedded_gz}" BINARY)
endif()
