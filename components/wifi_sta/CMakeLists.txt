idf_component_register(SRCS "wifi_sta.c"
                       PRIV_REQUIRES esp_wifi esp_netif
                       INCLUDE_DIRS "." "./include")