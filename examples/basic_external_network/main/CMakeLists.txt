idf_component_register(
    SRCS "main.c" "cpp_compat_check.cpp"
    INCLUDE_DIRS "."
    REQUIRES nvs_flash esp_netif esp_event
)
