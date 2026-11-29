#include <string.h>
#include <errno.h>
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_log.h"
#include "esp_vfs.h"
#include "freertos/FreeRTOS.h"
#include "nvs_flash.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include "esp_wifi.h"
#include <sys/select.h>
#include <ctype.h>

#include "wifi_sta.h"

#define UART_PORT_NUM 0


// Settings
static const uint64_t connection_timeout_ms = 10000;
static const uint32_t sleep_time_ms = 1000;
static const char *TAG = "wifi_demo";

/**
 * @brief Reads input from stdin with a timeout.
 * @param buf Buffer to store the input.
 * @param max_len Maximum length of the input buffer.
 * @param min_len Minimum length of input required to return.
 * @param timeout_ms Timeout in milliseconds. Pass 0 for no timeout (i.e. full blocking).
 * @return Number of bytes read on success, 0 on timeout, -1 on error.
 */
int read_input_timed(char *buf, size_t max_len, size_t min_len, int timeout_ms) {
    //to add: some kind of input echoing to show user what they have typed so far as they type.
    static const char *R_INP_TAG = "read_input_timed";
    fd_set read_fds;
    FD_ZERO(&read_fds);
    FD_SET(STDIN_FILENO, &read_fds);
    ssize_t bytes_read = 0;
    ssize_t cur_read = 0;
    struct timeval tv = {
        .tv_sec = timeout_ms / 1000,
        .tv_usec = (timeout_ms % 1000) * 1000,
    };
    int ret;

    if (timeout_ms <= 0) { //no timeout, i.e. read_input_timed is fully-blocking
        ret = select(STDIN_FILENO + 1, &read_fds, NULL, NULL, NULL);//fully-blocking
    } else {
        ret = select(STDIN_FILENO + 1, &read_fds, NULL, NULL, &tv);//timed-blocking
    }
    if (ret <= 0) {
        if (ret <0) {
            printf("select failed: errno=%d (%s)\n", errno, strerror(errno));
        }
        return ret;  // 0 = timeout, -1 = error (check errno)
    }

    if (FD_ISSET(STDIN_FILENO, &read_fds)) {
        bool exitCondition = false;
        while (!exitCondition) {
            cur_read = read(STDIN_FILENO, &buf[bytes_read], 1);
            if (cur_read > 0) {        //Make sure read() didn't return -1 (indicating an error) or 0 (indicating EOF)
                bytes_read += cur_read; //increment bytes_read if one is read
                // printf("cur_read: %d\n", cur_read);
                // printf("Last char's ascii number: %d\n", (int)buf[bytes_read]);
                if (buf[bytes_read - 1] == '\b' || buf[bytes_read - 1] == 0x7F) { //Check if user hit backspace (or 0x7F = DEL on mac, i think)
                    if (bytes_read > 1) {//Only actually execute backspace if there is a previous char received. Otherwise, just throw it out.
                        memset(&buf[bytes_read - 1], '\0', 1); //delete last char
                        bytes_read = bytes_read - 1;
                        putchar('\b');  //Puts backspace char, which sort of moves the cursor back one spot.
                        putchar(' ');   //Replaces char at spot with space.
                        putchar('\b');  //Moves cursor back one again. The "\b \b" sequence emulates backspace in user's terminal.
                    }
                        memset(&buf[bytes_read - 1], '\0', 1); //delete the '\b' char.
                        bytes_read = bytes_read - 1;
                } else if (isprint(buf[bytes_read - 1])) {   //only accept printable chars, and newline as below.
                    putchar(buf[bytes_read - 1]);   //Show user what they've typed
                } else if (buf[bytes_read - 1] == '\n' ) { //Check if user hit enter,
                    exitCondition = true;           //if so, then quit getting input.
                } else {
                    memset(&buf[bytes_read - cur_read], '\0', cur_read);
                    bytes_read = bytes_read - cur_read;
                }
                fflush(stdout); //flush stdout to push chars in stdout buffer to terminal
            } else {
                ESP_LOGE(R_INP_TAG, "read() got %d bytes read, therefore error\n", cur_read);
            }
            if (bytes_read >= min_len) {             //If we got min_len bytes of input.
                // printf("Detected bytes_read reached min_len\n");
                exitCondition = true;
            }
            if (bytes_read >= max_len - 1) {
                exitCondition = true;
            }
        }
        putchar('\n');  //Newline in case user didn't put newline, keeps terminal cleaner
        buf[bytes_read] = '\0';
        fflush(stdout);
        return (int)bytes_read;
    }
    return 0;
}

void app_main(void){
    // esp_log_level_set("*", ESP_LOG_NONE);    //turn off all logs for inspecting printfs

    // Initialize nvs flash, try to see if wifi data already there.
    esp_err_t esp_ret;
    
    esp_ret = nvs_flash_init();
    ESP_LOGI(TAG, "nvs_flash_init() gave outcode %x", esp_ret);
    if ((esp_ret == ESP_ERR_NVS_NO_FREE_PAGES) || (esp_ret == ESP_ERR_NVS_NEW_VERSION_FOUND)) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        esp_ret = nvs_flash_init();
    }
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Error (%d): Failed to initialize NVS", esp_ret);
        abort();
    }
    esp_ret = esp_netif_init();
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Error (%d): Failed to initialize network interface in main", esp_ret);
        abort();
    }
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_ret = esp_wifi_init(&cfg);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize WiFi in main");
        abort();
    }

    //Install uart drivers for user input
    uart_driver_install((uart_port_t)UART_PORT_NUM, 2048, 0, 0, NULL, 0);
    uart_vfs_dev_register();
    uart_vfs_dev_use_driver(UART_PORT_NUM); //makes fgets() and stuff blocking.

    credentials creds = {"", ""};
    wifi_config_t wifi_cfg;
    char buf[64];
    int bufLen = 0;
    int bytes_read = 0;

    esp_wifi_set_storage(WIFI_STORAGE_RAM); //to avoid inflicting tons of write-cycles unto NVS, store recovered credentials in ram.
                                            //If user wants to change them by force, only then do we write them into NVS.
    esp_ret = esp_wifi_get_config(WIFI_IF_STA, &wifi_cfg);
    
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Error (%d): Failed to get wifi config from NVS", esp_ret);   

        // uart_vfs_dev_use_driver(UART_PORT_NUM);
        printf("Enter your ssid: ");
        fflush(stdout);
        bytes_read = read_input_timed(buf, 31, 31, 0); //get exactly 31 characters (or escape earlier with newline)
        if (bytes_read < 0) {
            ESP_LOGE(TAG, "ERROR READING INPUT FROM read_input_timed");
        }
        if (buf[bytes_read-1] == '\n') {
            buf[bytes_read-1] = '\0';
        }
        // bufLen = strlen(buf);
        // memset(buf+bufLen-1, '\0', 1);  //remove newline
        
        printf("Got ssid: %s\n", buf);
        strcpy(creds.ssid, buf);

        printf("Enter your passphrase: ");
        fflush(stdout);
        // if (fgets(buf, 64, stdin) == NULL) {
        //     if (ferror (stdin))
        //     {
        //         printf ("Encountered an error getting your passphrase!\n");
        //         perror ("Error message");
        //     }
        // }
        bytes_read = read_input_timed(buf, 63, 63, 0); //get exactly 63 characters (or escape earlier with newline)
        if (bytes_read < 0) {
            ESP_LOGE(TAG, "ERROR READING INPUT FROM read_input_timed");
        }
        if (buf[bytes_read-1] == '\n') {
            buf[bytes_read-1] = '\0';
        }
        
        // bufLen = strlen(buf);
        // memset(buf+bufLen-1, '\0', 1);

        printf("Got pass: %s\n", buf);
        strcpy(creds.pass, buf);
    } else {
        strncpy(creds.ssid, (char *)wifi_cfg.sta.ssid, 32);
        strncpy(creds.pass, (char *)wifi_cfg.sta.password, 64);
    }
    esp_wifi_deinit();
    printf("creds.ssid: %s, creds.pass: %s\n", (creds.ssid), (creds.pass));

    
    EventGroupHandle_t network_event_group;
    EventBits_t network_event_bits;

    network_event_group = xEventGroupCreate();
    if (network_event_group == NULL) {
        ESP_LOGE(TAG, "Error: Could not initialize event group");
        abort();
    }

    esp_ret = esp_event_loop_create_default();
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Error (%d): Failed to create default event loop", esp_ret);
        abort();
    }
    //Blocking but time-limited input so user can force new credentials with enter key
    printf("Press enter to enter new credentials\n");
    bytes_read = read_input_timed(buf, sizeof(buf), 1, 3000);
    if (bytes_read < 0) {
        ESP_LOGE(TAG, "ERROR READING INPUT FROM read_input_timed");
    }
    if (strcmp(buf, "\n") == 0) {
        printf("Enter your ssid: ");    //esp terminal actually seems to need newlines for printf to flush stdout,
        fflush(stdout);                 //so, I am flushing manually here.
        bytes_read = read_input_timed(buf, 31, 31, 0);  //get exactly 32 characters (or escape with newline)
        if (bytes_read < 0) {
            ESP_LOGE(TAG, "ERROR READING INPUT FROM read_input_timed");
        }
        if (buf[bytes_read-1] == '\n') {
            buf[bytes_read-1] = '\0';
        }
        printf("Got ssid: %s\n", buf);
        strcpy(creds.ssid, buf);

        printf("Enter your passphrase: ");
        fflush(stdout);
        bytes_read = read_input_timed(buf, 63, 63, 0);
        if (bytes_read < 0) {
            ESP_LOGE(TAG, "ERROR READING INPUT FROM read_input_timed");
        }
        if (buf[bytes_read-1] == '\n') {
            buf[bytes_read-1] = '\0';
        }
        printf("Got pass: %s\n", buf);
        strcpy(creds.pass, buf);
    } 
    else {
        strncpy(creds.ssid, (char *)wifi_cfg.sta.ssid, 32);
        strncpy(creds.pass, (char *)wifi_cfg.sta.password, 64);
    }

    esp_ret = wifi_sta_init(network_event_group, creds);
    if (esp_ret != ESP_OK) {
        ESP_LOGE(TAG, "Error (%d): Failed to initialize WiFi", esp_ret);
        abort();
    }

    ESP_LOGI(TAG, "Waiting for network to connect");
    network_event_bits = xEventGroupWaitBits(network_event_group, WIFI_STA_CONNECTED_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(connection_timeout_ms));
    if (network_event_bits & WIFI_STA_CONNECTED_BIT) {
        ESP_LOGI(TAG, "Connected to WiFI network");
    } else {
        ESP_LOGE(TAG, "Failed to connect to network");
        abort();
    }

    ESP_LOGI(TAG, "Waiting for IP address");
    network_event_bits = xEventGroupWaitBits(network_event_group, WIFI_STA_IPV4_OBTAINED_BIT, pdFALSE, pdTRUE, pdMS_TO_TICKS(connection_timeout_ms));
    if (network_event_bits & WIFI_STA_IPV4_OBTAINED_BIT) {
        ESP_LOGI(TAG, "Obtained IPv4 address");
    } else {
        ESP_LOGI(TAG, "Failed to obtain IP address");
    }

    memset(&buf, '\0', 64); //clear buffer
    //Superloop:
    printf("Type 'reconnect' to enter new credentials:\n");
    while(1) {
        if (network_event_bits & WIFI_STA_CONNECTED_BIT) {
            
            esp_wifi_get_config(WIFI_IF_STA, &wifi_cfg);
            ESP_LOGI(TAG, "Still connected to WiFi network w/ SSID '%s'", (char *)wifi_cfg.sta.ssid);
        } else {
            ESP_LOGE(TAG, "Lost connection to the network");
            abort();
        }
        if (read_input_timed(buf, sizeof(buf), 10, 10000) < 0) {
            ESP_LOGE(TAG, "ERROR READING INPUT FROM read_input_timed");
        }
        if (strcmp(buf, "help\n") == 0) {
            printf("Type 'reconnect' to enter new credentials\n");
        }
        else if (((strcmp(buf, "reconnect\n") != 0) && (strcmp(buf, "Reconnect\n") != 0))){ //AND logic. I know it's messy, but it just means this: If buf doesn't match "reconnect" nor "Reconnect", take this branch.
            if (ferror (stdin)){
                printf ("Encountered an error getting your response!\n");
            } else{
                printf("Didn't enter 'reconnect'!\n");
            }
        } else {    //If buf matches either reconnect string, we take this branch and get new creds.
            printf("Enter your ssid: ");
            fflush(stdout);
            bytes_read = read_input_timed(buf, 31, 31, 0);
            if (bytes_read < 0) {
                ESP_LOGE(TAG, "ERROR READING INPUT FROM read_input_timed");
            }
            if (buf[bytes_read-1] == '\n') {
                buf[bytes_read-1] = '\0';
            }
            printf("Got ssid: %s\n", buf);
            strcpy(creds.ssid, buf);

            printf("Enter your passphrase: ");
            fflush(stdout);
            bytes_read = read_input_timed(buf, 63, 63, 0);
            if (bytes_read < 0) {
                ESP_LOGE(TAG, "ERROR READING INPUT FROM read_input_timed");
            }
            if (buf[bytes_read-1] == '\n') {
                buf[bytes_read-1] = '\0';
            }

            printf("Got pass: %s\n", buf);
            strcpy(creds.pass, buf);
            esp_wifi_set_storage(WIFI_STORAGE_FLASH);   //store credentials in flash again.
            wifi_sta_reconnect(creds);    
        }
        // Delay:
        vTaskDelay(sleep_time_ms / portTICK_PERIOD_MS);
    }




}