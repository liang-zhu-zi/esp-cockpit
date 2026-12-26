idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES
        "certs/ca_cert.pem"
        "certs/device_cert.pem"
        "certs/device_key.pem"
        "certs/bundle_pub.pem"
    EMBED_FILES
        "certs/webui_v2_valid.gz"
        "certs/webui_v2_badsig.gz"
        "certs/webui_v1_downgrade.gz"
    REQUIRES
        esp-cockpit
        esp_eth
        esp_netif
        esp_event
        esp_wifi
        nvs_flash
        esp_timer
        esp_system
        spiffs
        lwip
        mdns
        driver
)

if(CONFIG_ESP_COCKPIT_ENABLE_FAULT_INJECTION)
    target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../../test/include")
endif()
