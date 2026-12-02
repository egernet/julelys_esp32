#include "ota_update.h"

#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char TAG[] = "Julelys.OTA";

static bool has_ip() {
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t ip = {};
    return sta != NULL && esp_netif_get_ip_info(sta, &ip) == ESP_OK && ip.ip.addr != 0;
}

/* A freshly updated image is on probation until it is back on the network -
 * the network is the only way to update it again. */
static void verify_task(void *arg) {
    for (int i = 0; i < OTA_VERIFY_SECONDS && !has_ip(); i++) {
        vTaskDelay(1000 / portTICK_PERIOD_MS);
    }
    if (has_ip()) {
        ESP_LOGI(TAG, "New firmware is on the network, keeping it");
        esp_ota_mark_app_valid_cancel_rollback();
    } else {
        ESP_LOGE(TAG, "New firmware got no IP in %d s, rolling back", OTA_VERIFY_SECONDS);
        esp_ota_mark_app_invalid_rollback_and_reboot();
    }
    vTaskDelete(NULL);
}

static void restart_task(void *arg) {
    vTaskDelay(500 / portTICK_PERIOD_MS);
    esp_restart();
}

static esp_err_t update_handler(httpd_req_t *req) {
    const esp_partition_t *slot = esp_ota_get_next_update_partition(NULL);
    if (slot == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No OTA slot (old partition table?)");
        return ESP_FAIL;
    }
    if (req->content_len == 0 || req->content_len > slot->size) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Image missing or larger than the slot");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Receiving %u bytes into %s", (unsigned)req->content_len, slot->label);
    esp_ota_handle_t ota = 0;
    esp_err_t err = esp_ota_begin(slot, req->content_len, &ota);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, esp_err_to_name(err));
        return ESP_FAIL;
    }

    char buf[1024];
    size_t left = req->content_len;
    while (left > 0) {
        int n = httpd_req_recv(req, buf, left < sizeof(buf) ? left : sizeof(buf));
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0) {
            esp_ota_abort(ota);
            ESP_LOGE(TAG, "Upload broke off with %u bytes left", (unsigned)left);
            return ESP_FAIL;
        }
        err = esp_ota_write(ota, buf, n);
        if (err != ESP_OK) {
            esp_ota_abort(ota);
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, esp_err_to_name(err));
            return ESP_FAIL;
        }
        left -= n;
    }

    err = esp_ota_end(ota);  // checks the image (magic, SHA-256)
    if (err == ESP_OK) err = esp_ota_set_boot_partition(slot);
    if (err != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, esp_err_to_name(err));
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "Update written to %s, restarting", slot->label);
    httpd_resp_sendstr(req, "OK, restarting\n");
    xTaskCreate(restart_task, "ota_restart", 2048, NULL, 5, NULL);
    return ESP_OK;
}

static esp_err_t info_handler(httpd_req_t *req) {
    const esp_app_desc_t *app = esp_app_get_description();
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    esp_ota_get_state_partition(running, &state);
    char reply[256];
    snprintf(reply, sizeof(reply),
             "{\"version\":\"%s\",\"built\":\"%s %s\",\"idf\":\"%s\",\"partition\":\"%s\",\"pendingVerify\":%s,\"uptime\":%lu}\n",
             app->version, app->date, app->time, app->idf_ver, running->label,
             state == ESP_OTA_IMG_PENDING_VERIFY ? "true" : "false",
             (unsigned long)(esp_timer_get_time() / 1000000));
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, reply);
}

void startupOtaUpdate() {
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if (esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
        xTaskCreate(verify_task, "ota_verify", 3072, NULL, 5, NULL);
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.recv_wait_timeout = 10;
    httpd_handle_t server = NULL;
    if (httpd_start(&server, &config) != ESP_OK) {
        ESP_LOGE(TAG, "Could not start the update server");
        return;
    }
    const httpd_uri_t update = { .uri = "/update", .method = HTTP_POST, .handler = update_handler, .user_ctx = NULL };
    const httpd_uri_t info = { .uri = "/info", .method = HTTP_GET, .handler = info_handler, .user_ctx = NULL };
    httpd_register_uri_handler(server, &update);
    httpd_register_uri_handler(server, &info);
    ESP_LOGI(TAG, "Update server on port %d (POST /update, GET /info), running from %s",
             config.server_port, running->label);
}
