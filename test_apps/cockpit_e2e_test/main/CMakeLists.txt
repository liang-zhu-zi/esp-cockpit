idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "certs/ca_cert.pem" "certs/device_cert.pem" "certs/device_key.pem"
    REQUIRES
        esp-cockpit
        esp_eth
        esp_netif
        esp_event
        esp_wifi
        nvs_flash
        esp_timer
        esp_system
        lwip
        mdns
        driver
)
