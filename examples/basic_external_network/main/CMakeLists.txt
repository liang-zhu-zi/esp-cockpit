idf_component_register(
    SRCS "main.c" "cpp_compat_check.cpp"
    INCLUDE_DIRS "."
    EMBED_TXTFILES
        "certs/demo_ca.pem"
        "certs/demo_device_cert.pem"
        "certs/demo_device_key.pem"
    REQUIRES
        esp-cockpit
        nvs_flash
        esp_netif
        esp_event
        esp_eth
        esp_wifi
        esp_system
        lwip
        driver
        mdns
)
