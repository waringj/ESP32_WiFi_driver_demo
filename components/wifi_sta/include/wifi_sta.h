#ifndef WIFI_STA_H
#define WIFI_STA_H

#include "esp_err.h"

/**
 * @brief Event group bits for WiFi events
 */
#define WIFI_STA_CONNECTED_BIT BIT0
#define WIFI_STA_IPV4_OBTAINED_BIT BIT1

typedef struct credentials_struct {
    char ssid[32];
    char pass[64];
} credentials;

esp_err_t wifi_sta_init(EventGroupHandle_t event_group, credentials * creds, bool * write_creds_to_nvs);

esp_err_t wifi_sta_stop(void);

esp_err_t wifi_sta_reconnect(credentials * creds);

#endif
