idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    EMBED_TXTFILES "certs/server_cert.pem" "certs/server_key.pem"
    REQUIRES
        esp_eth
        esp_netif
        esp_event
        esp_wifi
        esp_https_server
        esp_http_server
        mbedtls
        nvs_flash
        esp_partition
        esp_psram
        esp_timer
        lwip
        spi_flash
        esp_system
        mdns
)
