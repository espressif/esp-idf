/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Unlicense OR CC0-1.0
 *
 * Joins Wi-Fi/Ethernet and listens on one TCP port. With stealth mode enabled
 * (default), outbound TCP RST and ICMP unreachable replies are dropped by the
 * lwIP output hooks so other ports look "filtered" to nmap.
 */
#include <string.h>
#include <sys/param.h>
#include <errno.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "esp_netif.h"
#include "protocol_examples_common.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"

#define PORT CONFIG_EXAMPLE_OPEN_PORT

static const char *TAG = "filtered_host";

static void echo_task(void *arg)
{
    const int sock = (int)arg;
    char rx_buffer[128];

    while (1) {
        int len = recv(sock, rx_buffer, sizeof(rx_buffer) - 1, 0);
        if (len < 0) {
            ESP_LOGE(TAG, "recv failed: errno %d", errno);
            break;
        }
        if (len == 0) {
            break;
        }
        rx_buffer[len] = 0;
        ESP_LOGI(TAG, "echo %d bytes: %s", len, rx_buffer);
        if (send(sock, rx_buffer, len, 0) < 0) {
            ESP_LOGE(TAG, "send failed: errno %d", errno);
            break;
        }
    }

    shutdown(sock, 0);
    close(sock);
    vTaskDelete(NULL);
}

static void tcp_listen_task(void *arg)
{
    (void)arg;

    struct sockaddr_in dest_addr = {
        .sin_family = AF_INET,
        .sin_addr.s_addr = htonl(INADDR_ANY),
        .sin_port = htons(PORT),
    };

    int listen_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_IP);
    if (listen_sock < 0) {
        ESP_LOGE(TAG, "Unable to create socket: errno %d", errno);
        vTaskDelete(NULL);
        return;
    }

    int opt = 1;
    setsockopt(listen_sock, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    if (bind(listen_sock, (struct sockaddr *)&dest_addr, sizeof(dest_addr)) != 0) {
        ESP_LOGE(TAG, "Socket unable to bind: errno %d", errno);
        close(listen_sock);
        vTaskDelete(NULL);
        return;
    }
    if (listen(listen_sock, 1) != 0) {
        ESP_LOGE(TAG, "Error during listen: errno %d", errno);
        close(listen_sock);
        vTaskDelete(NULL);
        return;
    }

    ESP_LOGI(TAG, "TCP echo listening on port %d (this port should appear OPEN in nmap)", PORT);

    while (1) {
        struct sockaddr_in source_addr;
        socklen_t addr_len = sizeof(source_addr);
        int sock = accept(listen_sock, (struct sockaddr *)&source_addr, &addr_len);
        if (sock < 0) {
            ESP_LOGE(TAG, "Unable to accept: errno %d", errno);
            break;
        }
        ESP_LOGI(TAG, "Accepted connection");
        xTaskCreate(echo_task, "echo", 4096, (void *)sock, 5, NULL);
    }

    close(listen_sock);
    vTaskDelete(NULL);
}

void app_main(void)
{
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(example_connect());

#if CONFIG_EXAMPLE_STEALTH_MODE
    ESP_LOGW(TAG, "Stealth mode ON: outbound TCP RST + ICMP unreachable are dropped");
    ESP_LOGI(TAG, "Scan this device with nmap; closed ports should show as filtered");
#else
    ESP_LOGW(TAG, "Stealth mode OFF: stack sends normal RST / ICMP unreachable");
#endif

    xTaskCreate(tcp_listen_task, "tcp_listen", 4096, NULL, 5, NULL);
}
