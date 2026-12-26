#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_check.h"
#include "esp_cockpit.h"
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

/* Development-only self-signed CA and leaf identity for esp-demo.local.
 * Production firmware MUST provision unique per-device identities and vendor CA roots. */
extern const uint8_t demo_ca_pem_start[] asm("_binary_demo_ca_pem_start");
extern const uint8_t demo_ca_pem_end[] asm("_binary_demo_ca_pem_end");
extern const uint8_t demo_device_cert_pem_start[] asm("_binary_demo_device_cert_pem_start");
extern const uint8_t demo_device_cert_pem_end[] asm("_binary_demo_device_cert_pem_end");
extern const uint8_t demo_device_key_pem_start[] asm("_binary_demo_device_key_pem_start");
extern const uint8_t demo_device_key_pem_end[] asm("_binary_demo_device_key_pem_end");

static const char *TAG = "example";
#define APP_NVS_NS      "demo_app"
#define NET_GOT_IP_BIT  BIT0

typedef struct {
    SemaphoreHandle_t lock;
    bool enabled;
    int32_t setpoint;
    uint32_t enabled_ver;
    uint32_t setpoint_ver;
} demo_state_t;

static demo_state_t s_state = {
    .lock = NULL,
    .enabled = false,
    .setpoint = 50,
    .enabled_ver = 1u,
    .setpoint_ver = 1u,
};

static EventGroupHandle_t s_net_events = NULL;
static char s_ip_str[32] = "0.0.0.0";
static esp_cockpit_handle_t s_cockpit = NULL;

static void app_state_load(void)
{
    nvs_handle_t nvs = 0;
    if (nvs_open(APP_NVS_NS, NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    uint8_t en = 0u;
    int32_t sp = 50;
    if (nvs_get_u8(nvs, "enabled", &en) == ESP_OK) {
        s_state.enabled = (en != 0u);
    }
    if (nvs_get_i32(nvs, "setpoint", &sp) == ESP_OK && sp >= 0 && sp <= 100) {
        s_state.setpoint = sp;
    }
    nvs_close(nvs);
}

static void app_state_save_locked(void)
{
    nvs_handle_t nvs = 0;
    if (nvs_open(APP_NVS_NS, NVS_READWRITE, &nvs) != ESP_OK) {
        return;
    }
    (void)nvs_set_u8(nvs, "enabled", s_state.enabled ? 1u : 0u);
    (void)nvs_set_i32(nvs, "setpoint", s_state.setpoint);
    (void)nvs_commit(nvs);
    nvs_close(nvs);
}

static esp_cockpit_callback_status_t demo_read(
    const char *attribute_id,
    bool version_only,
    esp_cockpit_read_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)error;
    demo_state_t *st = (demo_state_t *)user_ctx;
    if (st == NULL || out == NULL || out->version_buffer == NULL) {
        return ESP_COCKPIT_CALLBACK_ERROR;
    }

    xSemaphoreTake(st->lock, portMAX_DELAY);
    if (strcmp(attribute_id, "enabled") == 0) {
        const int n = snprintf(out->version_buffer, out->version_capacity, "e%" PRIu32, st->enabled_ver);
        if (n > 0 && (size_t)n < out->version_capacity) {
            out->version.data = out->version_buffer;
            out->version.length = (size_t)n;
        }
        if (!version_only) {
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_BOOL;
            out->value.as.boolean = st->enabled;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "setpoint") == 0) {
        const int n = snprintf(out->version_buffer, out->version_capacity, "s%" PRIu32, st->setpoint_ver);
        if (n > 0 && (size_t)n < out->version_capacity) {
            out->version.data = out->version_buffer;
            out->version.length = (size_t)n;
        }
        if (!version_only) {
            out->has_value = true;
            out->value.type = ESP_COCKPIT_VALUE_INT32;
            out->value.as.int32 = st->setpoint;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    xSemaphoreGive(st->lock);
    return ESP_COCKPIT_CALLBACK_ERROR;
}

static esp_cockpit_callback_status_t demo_write(
    const char *attribute_id,
    const esp_cockpit_value_t *value,
    esp_cockpit_text_t expected_version,
    esp_cockpit_write_result_t *out,
    esp_cockpit_callback_error_t *error,
    void *user_ctx)
{
    (void)error;
    demo_state_t *st = (demo_state_t *)user_ctx;
    if (st == NULL || value == NULL || out == NULL || out->version_buffer == NULL) {
        return ESP_COCKPIT_CALLBACK_ERROR;
    }

    char cur_ver[24];
    xSemaphoreTake(st->lock, portMAX_DELAY);
    if (strcmp(attribute_id, "enabled") == 0 && value->type == ESP_COCKPIT_VALUE_BOOL) {
        const int cn = snprintf(cur_ver, sizeof(cur_ver), "e%" PRIu32, st->enabled_ver);
        if (cn <= 0 || expected_version.length != (size_t)cn ||
            memcmp(expected_version.data, cur_ver, (size_t)cn) != 0) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        st->enabled = value->as.boolean;
        st->enabled_ver++;
        app_state_save_locked();
        const int nn = snprintf(out->version_buffer, out->version_capacity, "e%" PRIu32, st->enabled_ver);
        if (nn > 0 && (size_t)nn < out->version_capacity) {
            out->version.data = out->version_buffer;
            out->version.length = (size_t)nn;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    if (strcmp(attribute_id, "setpoint") == 0 && value->type == ESP_COCKPIT_VALUE_INT32) {
        const int cn = snprintf(cur_ver, sizeof(cur_ver), "s%" PRIu32, st->setpoint_ver);
        if (cn <= 0 || expected_version.length != (size_t)cn ||
            memcmp(expected_version.data, cur_ver, (size_t)cn) != 0) {
            xSemaphoreGive(st->lock);
            return ESP_COCKPIT_CALLBACK_CONFLICT;
        }
        st->setpoint = value->as.int32;
        st->setpoint_ver++;
        app_state_save_locked();
        const int nn = snprintf(out->version_buffer, out->version_capacity, "s%" PRIu32, st->setpoint_ver);
        if (nn > 0 && (size_t)nn < out->version_capacity) {
            out->version.data = out->version_buffer;
            out->version.length = (size_t)nn;
        }
        xSemaphoreGive(st->lock);
        return ESP_COCKPIT_CALLBACK_OK;
    }
    xSemaphoreGive(st->lock);
    return ESP_COCKPIT_CALLBACK_ERROR;
}

static void on_cockpit_event(
    esp_cockpit_handle_t handle,
    const esp_cockpit_event_data_t *event,
    void *user_ctx)
{
    (void)handle;
    (void)user_ctx;
    if (event->event_id == ESP_COCKPIT_EVENT_STATE_CHANGED) {
        ESP_LOGI(TAG, "state %d -> %d (last_error=0x%x)",
                 (int)event->data.state_changed.old_state,
                 (int)event->data.state_changed.new_state,
                 (unsigned)event->data.state_changed.last_error);
    } else if (event->event_id == ESP_COCKPIT_EVENT_FACTORY_RESET_COMPLETED) {
        xSemaphoreTake(s_state.lock, portMAX_DELAY);
        s_state.enabled = false;
        s_state.setpoint = 50;
        s_state.enabled_ver++;
        s_state.setpoint_ver++;
        app_state_save_locked();
        xSemaphoreGive(s_state.lock);
        ESP_LOGI(TAG, "factory reset completed; demo app state reset");
    } else {
        ESP_LOGI(TAG, "event_id=%d", (int)event->event_id);
    }
}

static const esp_cockpit_attribute_descriptor_t k_demo_attrs[] = {
    ESP_COCKPIT_ATTR_BOOL("enabled", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, "Enabled"),
    ESP_COCKPIT_ATTR_INT32("setpoint", ESP_COCKPIT_ACCESS_READ | ESP_COCKPIT_ACCESS_WRITE, 0, 100, "%", "Setpoint"),
};

static const esp_cockpit_cluster_descriptor_t k_demo_clusters[] = {
    {
        .id = "0/demo",
        .schema_version = 1u,
        .attributes = k_demo_attrs,
        .attribute_count = sizeof(k_demo_attrs) / sizeof(k_demo_attrs[0]),
        .commands = NULL,
        .command_count = 0u,
        .read = demo_read,
        .write = demo_write,
        .user_ctx = &s_state,
    },
};

static const esp_cockpit_app_descriptor_t k_demo_app = {
    .namespace_id = "com.example.esp_cockpit_demo",
    .clusters = k_demo_clusters,
    .cluster_count = sizeof(k_demo_clusters) / sizeof(k_demo_clusters[0]),
    .methods = NULL,
    .method_count = 0u,
    .capabilities = NULL,
    .capability_count = 0u,
    .app_error_first = 0,
    .app_error_last = 0,
};

#if CONFIG_EXAMPLE_NET_ETH_ESP32S31
static esp_eth_handle_t s_eth_handle = NULL;
static esp_netif_t *s_eth_netif = NULL;

static esp_err_t eth_phy_yt8531_specific_init(esp_eth_handle_t eth_handle)
{
    bool auto_nego_en = true;
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(eth_handle, ETH_CMD_S_AUTONEGO, &auto_nego_en), TAG, "set auto nego failed");

    esp_eth_phy_reg_rw_data_t phy_reg = {0};
    uint32_t reg_val = 0;
    phy_reg.reg_value_p = &reg_val;

    /* RX ~2 ns coarse delay (EXT_CHIP_CONFIG 0xA001, bit[8]). */
    reg_val = 0xA001;
    phy_reg.reg_addr = 0x1E;
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(eth_handle, ETH_CMD_WRITE_PHY_REG, &phy_reg), TAG, "write 0xA001 addr failed");
    phy_reg.reg_addr = 0x1F;
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(eth_handle, ETH_CMD_READ_PHY_REG, &phy_reg), TAG, "read 0xA001 failed");
    reg_val |= (1U << 8);
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(eth_handle, ETH_CMD_WRITE_PHY_REG, &phy_reg), TAG, "write 0xA001 failed");

    /* TX ~2 ns delay (EXT_RGMII_CONFIG1 0xA003, bits[7:0]). */
    reg_val = 0xA003;
    phy_reg.reg_addr = 0x1E;
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(eth_handle, ETH_CMD_WRITE_PHY_REG, &phy_reg), TAG, "write 0xA003 addr failed");
    phy_reg.reg_addr = 0x1F;
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(eth_handle, ETH_CMD_READ_PHY_REG, &phy_reg), TAG, "read 0xA003 failed");
    reg_val = (reg_val & ~0x00FFU) | (13U << 4) | (13U << 0);
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(eth_handle, ETH_CMD_WRITE_PHY_REG, &phy_reg), TAG, "write 0xA003 failed");
    return ESP_OK;
}

static void net_event_handler(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)arg;
    if (base == ETH_EVENT && event_id == ETHERNET_EVENT_DISCONNECTED) {
        xEventGroupClearBits(s_net_events, NET_GOT_IP_BIT);
        if (s_cockpit != NULL) {
            (void)esp_cockpit_set_external_network_ready(s_cockpit, false);
        }
    } else if (base == IP_EVENT && event_id == IP_EVENT_ETH_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)event_data;
        snprintf(s_ip_str, sizeof(s_ip_str), IPSTR, IP2STR(&ev->ip_info.ip));
        ESP_LOGI(TAG, "ETH got IP: %s", s_ip_str);
        xEventGroupSetBits(s_net_events, NET_GOT_IP_BIT);
        if (s_cockpit != NULL) {
            (void)esp_cockpit_set_external_network_ready(s_cockpit, true);
        }
    }
}

static bool init_network(void)
{
    esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_ETH();
    s_eth_netif = esp_netif_new(&netif_cfg);
    if (s_eth_netif == NULL) {
        return false;
    }
    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = -1;
    phy_cfg.reset_gpio_num = 7;
    eth_esp32_emac_config_t emac_cfg = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    emac_cfg.smi_gpio.mdc_num = 5;
    emac_cfg.smi_gpio.mdio_num = 6;
    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac_cfg, &mac_cfg);
    esp_eth_phy_t *phy = esp_eth_phy_new_generic(&phy_cfg);
    if (mac == NULL || phy == NULL) {
        return false;
    }
    esp_eth_config_t eth_cfg = ETH_DEFAULT_CONFIG(mac, phy);
    ESP_ERROR_CHECK(esp_eth_driver_install(&eth_cfg, &s_eth_handle));
    ESP_ERROR_CHECK(eth_phy_yt8531_specific_init(s_eth_handle));
    ESP_ERROR_CHECK(esp_netif_attach(s_eth_netif, esp_eth_new_netif_glue(s_eth_handle)));
    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, &net_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, &net_event_handler, NULL));
    ESP_ERROR_CHECK(esp_eth_start(s_eth_handle));
    EventBits_t bits = xEventGroupWaitBits(s_net_events, NET_GOT_IP_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(20000));
    return (bits & NET_GOT_IP_BIT) != 0;
}
#else
static void net_event_handler(void *arg, esp_event_base_t base, int32_t event_id, void *event_data)
{
    (void)arg;
    if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        (void)esp_wifi_connect();
    } else if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(s_net_events, NET_GOT_IP_BIT);
        if (s_cockpit != NULL) {
            (void)esp_cockpit_set_external_network_ready(s_cockpit, false);
        }
        (void)esp_wifi_connect();
    } else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *ev = (ip_event_got_ip_t *)event_data;
        snprintf(s_ip_str, sizeof(s_ip_str), IPSTR, IP2STR(&ev->ip_info.ip));
        ESP_LOGI(TAG, "Wi-Fi got IP: %s", s_ip_str);
        xEventGroupSetBits(s_net_events, NET_GOT_IP_BIT);
        if (s_cockpit != NULL) {
            (void)esp_cockpit_set_external_network_ready(s_cockpit, true);
        }
    }
}

static bool init_network(void)
{
    if (strlen(CONFIG_EXAMPLE_WIFI_SSID) == 0) {
        ESP_LOGW(TAG, "CONFIG_EXAMPLE_WIFI_SSID is empty; staying offline");
        return false;
    }
    (void)esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &net_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &net_event_handler, NULL));

    wifi_config_t wcfg = {0};
    strncpy((char *)wcfg.sta.ssid, CONFIG_EXAMPLE_WIFI_SSID, sizeof(wcfg.sta.ssid) - 1u);
    strncpy((char *)wcfg.sta.password, CONFIG_EXAMPLE_WIFI_PASSWORD, sizeof(wcfg.sta.password) - 1u);
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wcfg));
    ESP_ERROR_CHECK(esp_wifi_start());
    EventBits_t bits = xEventGroupWaitBits(s_net_events, NET_GOT_IP_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(25000));
    return (bits & NET_GOT_IP_BIT) != 0;
}
#endif

static void cmd_task(void *arg)
{
    (void)arg;
    setvbuf(stdin, NULL, _IONBF, 0);
    char line[64];
    size_t pos = 0u;
    for (;;) {
        const int ch = fgetc(stdin);
        if (ch == EOF) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (ch == '\r') {
            continue;
        }
        if (ch == '\n') {
            line[pos] = '\0';
            if (strcmp(line, "PING") == 0) {
                esp_cockpit_state_t st = ESP_COCKPIT_STATE_CREATED;
                esp_cockpit_security_status_t sec = {0};
                if (s_cockpit != NULL) {
                    (void)esp_cockpit_get_state(s_cockpit, &st);
                    (void)esp_cockpit_get_security_status(s_cockpit, &sec);
                }
                ESP_LOGI(TAG, "[EX-CMD] PONG ip=%s state=%d admin=%d init_win=%d",
                         s_ip_str, (int)st, sec.admin_initialized ? 1 : 0, sec.init_window_open ? 1 : 0);
            } else if (strcmp(line, "INIT_OPEN") == 0) {
                const esp_err_t err = esp_cockpit_open_init_window(s_cockpit);
                ESP_LOGI(TAG, "[EX-CMD] INIT_OPEN err=0x%x", (unsigned)err);
            }
            pos = 0u;
        } else if (pos < sizeof(line) - 1u) {
            line[pos++] = (char)ch;
        }
    }
}

void app_main(void)
{
    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    s_state.lock = xSemaphoreCreateMutex();
    s_net_events = xEventGroupCreate();
    ESP_ERROR_CHECK((s_state.lock != NULL && s_net_events != NULL) ? ESP_OK : ESP_ERR_NO_MEM);
    app_state_load();

    const bool net_ok = init_network();

    esp_cockpit_config_t cfg = ESP_COCKPIT_CONFIG_DEFAULT();
    cfg.mode = ESP_COCKPIT_NETWORK_MODE_EXTERNAL;
    cfg.tls.device_hostname = "esp-demo.local";
    cfg.tls.storage_namespace = "cockpit";
    cfg.tls.ca_bundle_pem = demo_ca_pem_start;
    cfg.tls.ca_bundle_pem_len = (size_t)(demo_ca_pem_end - demo_ca_pem_start);
    cfg.tls.initial_cert_pem = demo_device_cert_pem_start;
    cfg.tls.initial_cert_pem_len = (size_t)(demo_device_cert_pem_end - demo_device_cert_pem_start);
    cfg.tls.initial_key_pem = demo_device_key_pem_start;
    cfg.tls.initial_key_pem_len = (size_t)(demo_device_key_pem_end - demo_device_key_pem_start);

    ESP_ERROR_CHECK(esp_cockpit_new(&cfg, &k_demo_app, &s_cockpit));
    ESP_ERROR_CHECK(esp_cockpit_register_event_handler(s_cockpit, on_cockpit_event, NULL));
    ESP_ERROR_CHECK(esp_cockpit_start(s_cockpit));
    if (net_ok) {
        ESP_ERROR_CHECK(esp_cockpit_set_external_network_ready(s_cockpit, true));
    }

    xTaskCreate(cmd_task, "ex_cmd", 4096u, NULL, 3, NULL);
    ESP_LOGI(TAG, "ESP-Cockpit example ready (ip=%s, enabled=%d, setpoint=%" PRId32 ")",
             s_ip_str, s_state.enabled ? 1 : 0, s_state.setpoint);
}
