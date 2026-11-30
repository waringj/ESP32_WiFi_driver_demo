//Credit for this driver is entirely to Shawn Hymel:
//https://www.youtube.com/watch?v=j1ve8mYjUoU

#include "esp_event.h"
#include "esp_log.h"
#include "esp_private/wifi.h"
#include "esp_wifi.h"
#include "esp_wifi_netif.h"

#include "wifi_sta.h"

static const char * TAG = "wifi_sta";

//static global variables
static esp_netif_t *s_wifi_netif = NULL;    //network interface handle
static EventGroupHandle_t s_wifi_event_group = NULL;
static wifi_netif_driver_t s_wifi_driver = NULL;

//private function prototypes:

//on_wifi callback: gives low-level access point connection details
static void on_wifi_event(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data);

//on_ip callback: gives DHCP-related (i.e. automatic IP assignment by router) info
static void on_ip_event(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data);

static void wifi_start(void *esp_netif, esp_event_base_t base, int32_t event_id, void *data, credentials creds);

//private function definitions:
static void on_wifi_event(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data){
    //  Switch statement to determine event type from event_id (something like "WIFI_EVENT_STA_START", 
    //      defined in components/esp_wifi/include/esp_wifi_types_generic.h).
    switch(event_id) {
        //  WiFi started event
        case WIFI_EVENT_STA_START:
            if (s_wifi_netif != NULL) { //First, check if we have wifi interface handle defined yet
                // printf("Credentials passed to on_wifi_event: ssid=%s, pass=%s\n", ((credentials *)arg)->ssid, ((credentials *)arg)->pass);
                wifi_start(s_wifi_netif, event_base, event_id, event_data, *((credentials *)arg)); //eventually fires off "WIFI_EVENT_STA_CONNECTED"
            }
            break;
        
        //  WiFi stopped event
        case WIFI_EVENT_STA_STOP:
            if (s_wifi_netif != NULL) { //Again, check if we have wifi interface handle
                esp_netif_action_stop(s_wifi_netif, event_base, event_id, event_data);
            }
            break;

        case WIFI_EVENT_STA_CONNECTED:
            if (s_wifi_netif == NULL) { //Again, check if we have wifi interface handle
                ESP_LOGI(TAG, "WiFi not started : interface handle is NULL");   //If not, just let user know as error for now.
                return;
            }
            //Connection established; print access point info:
            wifi_event_sta_connected_t * event_sta_connected = (wifi_event_sta_connected_t *)event_data;
            ESP_LOGI(TAG, "Connected to AP");
            ESP_LOGI(TAG, "SSID: %s", (char*)event_sta_connected->ssid);
            ESP_LOGI(TAG, "Channel: %d", event_sta_connected->channel);
            ESP_LOGI(TAG, "Auth mode: %d", event_sta_connected->authmode);
            ESP_LOGI(TAG, "AID: %d", event_sta_connected->aid);

            //(from ESP WiFi docs section 2.4): Registering interface receive callback
            wifi_netif_driver_t driver = esp_netif_get_io_driver(s_wifi_netif);
            if(!esp_wifi_is_if_ready_when_started(driver)) {
                esp_err_t esp_ret = esp_wifi_register_if_rxcb(driver, esp_netif_receive, s_wifi_netif);
                if (esp_ret != ESP_OK) {
                    ESP_LOGE(TAG, "Failed to register WiFi Rx callback");
                    return;
                }
            }
            //(from ESP WiFi docs section 4.2): set up WiFi interface and start DHCP process
            esp_netif_action_connected(s_wifi_netif, event_base, event_id, event_data);
            //Now set our event group's "WiFi connected" bit:
            xEventGroupSetBits(s_wifi_event_group, WIFI_STA_CONNECTED_BIT);
            //LEAVING OUT IPV6 STUFF, CUZ WE WONT USE IT FOR NOW
            break;

        //Disconnected from WiFi:
        case WIFI_EVENT_STA_DISCONNECTED:
        // printf("Inside DISCO wifi event\n");
            if (s_wifi_netif != NULL) {
                esp_netif_action_disconnected(s_wifi_netif, event_base, event_id, event_data);
            }
            xEventGroupClearBits(s_wifi_event_group, WIFI_STA_CONNECTED_BIT);
            //Could add reconnect behaviour here, i.e.:
            //ESP_LOGII(TAG, "Attempting to reconnect");
            //wifi_sta_reconnect();
            break;

    }
}

static void on_ip_event(void *arg, esp_event_base_t event_base, int32_t event_id, void *event_data){
    esp_err_t esp_ret;

    //Determine event type:
    switch(event_id) {
        // (from ESP docs section 5.2): Got IPv4 address:
        case IP_EVENT_STA_GOT_IP:

            //Again, check for valid interface handle
            if (s_wifi_netif == NULL) {
                ESP_LOGE(TAG, "On obtain IPv4 addr: Interface handle is NULL");
                return;
            }
            //Notify WiFi driver that we got IP:
            esp_ret = esp_wifi_internal_set_sta_ip();
            if (esp_ret != ESP_OK) {
                ESP_LOGE(TAG, "Failed to notify WiFi driver of IP address");
            }
            //  Set our connected bit:
            xEventGroupSetBits(s_wifi_event_group, WIFI_STA_IPV4_OBTAINED_BIT);

            vTaskDelay(10 / portTICK_PERIOD_MS);
            //Print some ip info:
            ip_event_got_ip_t *event_ip = (ip_event_got_ip_t *)event_data;
            esp_netif_ip_info_t *ip_info = &event_ip->ip_info;
            ESP_LOGI(TAG, "WiFI IPv4 address obtained");
            ESP_LOGI(TAG, "IP address:" IPSTR, IP2STR(&ip_info->ip));
            ESP_LOGI(TAG, "Netmask:" IPSTR, IP2STR(&ip_info->netmask));
            ESP_LOGI(TAG, "Gateway:" IPSTR, IP2STR(&ip_info->gw));

            break;
            //Leaving out IPv6 address part, for now.

        case IP_EVENT_STA_LOST_IP:
            xEventGroupClearBits(s_wifi_event_group, WIFI_STA_IPV4_OBTAINED_BIT);
            // xEventGroupClearBits(s_wifi_event_group, WIFI_STA_IPV6_OBTAINED_BIT);
            ESP_LOGI(TAG, "WiFi lost IP address");
            break;

        default:
            ESP_LOGI(TAG, "Unhandled IP event: %li", event_id);
            break;
    }
}

static void wifi_start(void *esp_netif, esp_event_base_t base, int32_t event_id, void *data, credentials creds){
    uint8_t mac_addr[6] = {0};
    esp_err_t esp_ret;

    //ESP Wifi docs section 1.3:
    //Get esp-netif driver handle
    wifi_netif_driver_t driver = esp_netif_get_io_driver(esp_netif);
    if (driver == NULL) {
        ESP_LOGE(TAG, "Failed to get WiFi driver handle");
        return;
    }

    //ESP Wifi docs section 1.3:
    //Get WiFi interface MAC address
    esp_ret = esp_wifi_get_if_mac(driver, mac_addr);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to get MAC address");
        return;
    }

    ESP_LOGI(TAG, "WiFi MAC address: %02x:%02x:%02x:%02x:%02x:%02x", 
        mac_addr[0], mac_addr[1], mac_addr[2], mac_addr[3], mac_addr[4], mac_addr[5]);

    //Register netstack buffer reference and free callback
    esp_ret = esp_wifi_internal_reg_netstack_buf_cb(esp_netif_netstack_buf_ref, esp_netif_netstack_buf_free);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Error (%d): Netstack callback registration failed", esp_ret);
        return;
    }

    //Set MAC address of WiFi interface
    esp_ret = esp_netif_set_mac(esp_netif, mac_addr);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set MAC address");
        return;
    }

    //Start WiFi interface
    esp_netif_action_start(esp_netif, base, event_id, data);

    //Connect to WiFi:
    ESP_LOGI(TAG, "Connecting to %s with password %s\n", creds.ssid, creds.pass);
    esp_ret = esp_wifi_connect();
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to connect to WiFi");
    }
}

//************************************************//
//public functions:
esp_err_t wifi_sta_init(EventGroupHandle_t event_group, credentials * creds, bool * write_creds_to_nvs) {
    esp_err_t esp_ret;

    ESP_LOGI(TAG, "Starting WiFi in station mode");

    if (event_group != NULL) {
        s_wifi_event_group = event_group;
    }
    if (s_wifi_event_group == NULL) {
        ESP_LOGE(TAG, "Event group handle is NULL");
        return ESP_FAIL;
    }

    //(section 1.3) Create default WiFi network interface
    esp_netif_config_t netif_cfg = ESP_NETIF_DEFAULT_WIFI_STA();
    s_wifi_netif = esp_netif_new(&netif_cfg);
    if (s_wifi_netif == NULL) {
        ESP_LOGE(TAG, "Failed to create WiFi network interface");
        return ESP_FAIL;
    }

    //Create WiFi driver
    s_wifi_driver = esp_wifi_create_if_driver(WIFI_IF_STA);
    if (s_wifi_driver == NULL) {
        ESP_LOGE(TAG, "Failed to create WiFi driver handle");
        return ESP_FAIL;
    }

    //Connect WiFi driver to network interface:
    esp_ret = esp_netif_attach(s_wifi_netif, s_wifi_driver);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to attach WiFi driver to network interface");
        return ESP_FAIL;
    }

    //Register WiFi event: station start;
    esp_ret = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_START, &on_wifi_event, creds);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register WiFi STA start event handler");
        return ESP_FAIL;
    } else {
        // printf("START REG'D\n");
    }

    //Register WiFi event: station stop;
    esp_ret = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_STOP, &on_wifi_event, NULL);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register WiFi STA stop event handler");
        return ESP_FAIL;
    } else {
        // printf("STOP REG'D\n");
    }

    //Register WiFi event: station connected;
    esp_ret = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, &on_wifi_event, NULL);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register WiFi STA connected event handler");
        return ESP_FAIL;
    } else {
        // printf("CONN REG'D\n");
    }

    //Register WiFi event: station DISconnected;
    esp_ret = esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &on_wifi_event, NULL);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register WiFi STA disconnected event handler");
        return ESP_FAIL;
    }else {
        // printf("DISCO REG'D\n");
    }

    //IPV4-specific:
    //Register IP event: station got IPv4 address
    esp_ret = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &on_ip_event, NULL);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register IPv4 event handler");
        return ESP_FAIL;
    }
    else {
        // printf("IPV4 REG'D\n");
    }
    //LEAVING OUT IPV6 PART FOR NOW.
    
    // Register IP event: station lost IP address
    esp_ret = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_LOST_IP, &on_ip_event, NULL);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register lost IP address event handler");
        return ESP_FAIL;
    }

    //Register shutdown handler
    esp_ret = esp_register_shutdown_handler((shutdown_handler_t)esp_wifi_stop);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to register shutdown handler");
        return ESP_FAIL;
    }

    //Section 1.4; Initialize WiFi:
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_ret = esp_wifi_init(&cfg);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize WiFi");
        return ESP_FAIL;
    }
    // printf("write_creds_to_nvs: %d\n", (int)*write_creds_to_nvs);
    if (*write_creds_to_nvs) {
        esp_ret = esp_wifi_set_storage(WIFI_STORAGE_FLASH);   //store credentials in NVS flash
        ESP_LOGI(TAG, "Saving credentials to FLASH");
        // esp_ret = esp_wifi_set_storage(WIFI_STORAGE_RAM);   //store credentials in RAM.
        // printf("Saving to flash\n");
    } else {
        esp_ret = esp_wifi_set_storage(WIFI_STORAGE_RAM);   //store credentials in RAM since they are already in flash. Don't want to stress NVS more than necessary.
        ESP_LOGI(TAG, "Saving credentials to RAM");
        // esp_ret = esp_wifi_set_storage(WIFI_STORAGE_FLASH);   //store credentials in NVS flash
        // printf("Saving to RAM\n");
    }

    //Section 2; Set WiFi mode to station (device)
    esp_ret = esp_wifi_set_mode(WIFI_MODE_STA);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set WiFi mode to station");
        return ESP_FAIL;
    }

    const wifi_auth_mode_t auth_mode = WIFI_AUTH_WPA2_WPA3_PSK;
    const wifi_sae_pwe_method_t sae_pwe_method = WPA3_SAE_PWE_BOTH;

    wifi_config_t wifi_config = {
        .sta = {
            .threshold.authmode = auth_mode,
            .sae_pwe_h2e = sae_pwe_method,
            .sae_h2e_identifier = "",
        },
    };
    strncpy((char*)wifi_config.sta.ssid, creds->ssid, strlen(creds->ssid));
    strncpy((char*)wifi_config.sta.password, creds->pass, strlen(creds->pass));
    // printf("In wifi_sta_init: wifi_config.sta.ssid: %s, wifi_config.sta.password: %s\n", (char*)wifi_config.sta.ssid, (char*)wifi_config.sta.password);


    esp_ret = esp_wifi_set_config(WIFI_IF_STA, &wifi_config);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to set WiFi configuration");
        return ESP_FAIL;
    }

    //Start driver:
    esp_ret = esp_wifi_start();
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start WiFi driver");
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t wifi_sta_stop(void) {
    esp_err_t esp_ret;
    ESP_LOGI(TAG, "Stopping WiFi");

    //Unregister events:
    esp_ret = esp_event_handler_unregister(WIFI_EVENT, WIFI_EVENT_STA_START, &on_wifi_event);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to unregister WiFi STA start event handler");
        return ESP_FAIL;
    }

    esp_ret = esp_event_handler_unregister(WIFI_EVENT, WIFI_EVENT_STA_STOP, &on_wifi_event);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to unregister WiFi STA stop event handler");
        return ESP_FAIL;
    }

    esp_ret = esp_event_handler_unregister(WIFI_EVENT, WIFI_EVENT_STA_CONNECTED, &on_wifi_event);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to unregister WiFi STA connected event handler");
        return ESP_FAIL;
    }

    esp_ret = esp_event_handler_unregister(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &on_wifi_event);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to unregister WiFi STA disconnected event handler");
        return ESP_FAIL;
    }

    //ipv4 event:
    esp_ret = esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, &on_ip_event);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to unregister IPv4 event handler");
        return ESP_FAIL;
    }

    //Unregister IP event: station lost IP address
    esp_ret = esp_event_handler_unregister(IP_EVENT, IP_EVENT_STA_LOST_IP, &on_ip_event);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to unregister lost IP address event handler");
        return ESP_FAIL;
    }

    //Unregister shutdown handler
    esp_ret = esp_unregister_shutdown_handler((shutdown_handler_t)esp_wifi_stop);
    if (esp_ret == ESP_ERR_INVALID_STATE) {
        ESP_LOGI(TAG, "Shutdown handler already unregistered");
    } else if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to unregister shutdown handler");
        return ESP_FAIL;
    }

    //Disconnect from WiFi:
    esp_ret = esp_wifi_disconnect();
    if (esp_ret == ESP_ERR_WIFI_NOT_INIT || esp_ret == ESP_ERR_WIFI_NOT_STARTED) {
        ESP_LOGI(TAG, "WiFi already disconnected");
    } else if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Error (%d): Failed to disconnect from WiFi", esp_ret);
        return ESP_FAIL;
    } else {
        ESP_LOGI(TAG, "Disconnected from WiFi");
    }

    //Stop WiFi driver:
    esp_ret = esp_wifi_stop();
    if (esp_ret == ESP_ERR_WIFI_NOT_INIT) {
        ESP_LOGI(TAG, "WiFi driver already stopped");
    } else if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Error (%d): Failed to stop WiFi driver", esp_ret);
        return ESP_FAIL;
    }

    //Unload WiFi driver, free resources:
    esp_ret = esp_wifi_deinit();
    if (esp_ret == ESP_ERR_WIFI_NOT_INIT) {
        ESP_LOGI(TAG, "WiFi driver already deinit'd");
    } else if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Error (%d): Failed to deinitialize WiFi", esp_ret);
        return ESP_FAIL;
    }

    //Detach and free WiFi driver:
    if (s_wifi_driver != NULL) {
        esp_wifi_destroy_if_driver(s_wifi_driver);
        s_wifi_driver = NULL;
    }

    //Destroy network interface
    if (s_wifi_netif != NULL) {
        esp_netif_destroy(s_wifi_netif);
    }

    if (s_wifi_event_group != NULL) {
        xEventGroupClearBits(s_wifi_event_group, WIFI_STA_CONNECTED_BIT);
        xEventGroupClearBits(s_wifi_event_group, WIFI_STA_IPV4_OBTAINED_BIT);
        // printf("Bits cleared\n");
        // xEventGroupClearBits(s_wifi_event_group, WIFI_STA_IPV6_OBTAINED_BIT);
    }

    //Set IF handle to null:
    s_wifi_netif = NULL;

    ESP_LOGI(TAG, "WiFi stopped");

    return ESP_OK;
}

esp_err_t wifi_sta_reconnect(credentials * creds) {
    esp_err_t esp_ret;

    //Stop WiFi
    esp_ret = wifi_sta_stop();
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to stop WiFi during reconnect");
        return esp_ret;
    }

    //Start WiFi
    bool t = true;
    esp_ret = wifi_sta_init(s_wifi_event_group, creds, &t);  //Write to NVS since we are reconnecting with new credentials
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize WiFi during reconnect");
        return esp_ret;
    }

    return ESP_OK;
}
//************************************************//