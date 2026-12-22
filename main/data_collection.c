#include "data_collection.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/queue.h"

static const char *TAG = "HTTP_GET";

typedef struct {
    char *buffer;
    int len;      
    int capacity;  
} http_response_t;

static http_response_t response = {0};
static QueueHandle_t selected_game_queue;
static QueueHandle_t live_update_queue;

bool data_collection_init(void) {
    if (selected_game_queue && live_update_queue) return true;

    selected_game_queue = xQueueCreate(1, sizeof(selected_game_request_t));
    live_update_queue = xQueueCreate(1, sizeof(live_score_update_t));
    if (!selected_game_queue || !live_update_queue) {
        ESP_LOGE(TAG, "Could not create live game queues");
        if (selected_game_queue) vQueueDelete(selected_game_queue);
        if (live_update_queue) vQueueDelete(live_update_queue);
        selected_game_queue = NULL;
        live_update_queue = NULL;
        return false;
    }

    return true;
}

void data_collection_set_selected_game(const game_stats_t *game,
                                       uint32_t selection_generation,
                                       bool request_summary) {
    if (!selected_game_queue) {
        ESP_LOGE(TAG, "Selected-game queue has not been initialized");
        return;
    }

    selected_game_request_t request = {
        .selection_generation = selection_generation,
        .request_summary = request_summary,
    };
    if (game && game->gameID) {
        size_t game_id_length = strlen(game->gameID);
        if (game_id_length >= sizeof(request.game_id)) {
            ESP_LOGE(TAG, "Selected game ID is too long");
        } else {
            memcpy(request.game_id, game->gameID, game_id_length + 1);
            request.in_progress = game->gameStarted && !game->gameFinished;
        }
    }

    if (xQueueOverwrite(selected_game_queue, &request) != pdTRUE) {
        ESP_LOGE(TAG, "Could not publish selected game");
    }
}

bool data_collection_receive_selected_game(selected_game_request_t *request,
                                           TickType_t timeout) {
    return selected_game_queue && request &&
           xQueueReceive(selected_game_queue, request, timeout) == pdTRUE;
}

void data_collection_publish_live_update(const live_score_update_t *update) {
    if (!live_update_queue || !update) {
        ESP_LOGE(TAG, "Live-update queue is unavailable");
        return;
    }
    if (xQueueOverwrite(live_update_queue, update) != pdTRUE) {
        ESP_LOGE(TAG, "Could not publish live score update");
    }
}

bool data_collection_receive_live_update(live_score_update_t *update,
                                         TickType_t timeout) {
    return live_update_queue && update &&
           xQueueReceive(live_update_queue, update, timeout) == pdTRUE;
}

/*static const char *gts_we1_cert_pem = \
"-----BEGIN CERTIFICATE-----\n" \
"MIICnzCCAiWgAwIBAgIQf/MZd5csIkp2FV0TttaF4zAKBggqhkjOPQQDAzBHMQsw\n" \
"CQYDVQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2VzIExMQzEU\n" \
"MBIGA1UEAxMLR1RTIFJvb3QgUjQwHhcNMjMxMjEzMDkwMDAwWhcNMjkwMjIwMTQw\n" \
"MDAwWjA7MQswCQYDVQQGEwJVUzEeMBwGA1UEChMVR29vZ2xlIFRydXN0IFNlcnZp\n" \
"Y2VzMQwwCgYDVQQDEwNXRTEwWTATBgcqhkjOPQIBBggqhkjOPQMBBwNCAARvzTr+\n" \
"Z1dHTCEDhUDCR127WEcPQMFcF4XGGTfn1XzthkubgdnXGhOlCgP4mMTG6J7/EFmP\n" \
"LCaY9eYmJbsPAvpWo4H+MIH7MA4GA1UdDwEB/wQEAwIBhjAdBgNVHSUEFjAUBggr\n" \
"BgEFBQcDAQYIKwYBBQUHAwIwEgYDVR0TAQH/BAgwBgEB/wIBADAdBgNVHQ4EFgQU\n" \
"kHeSNWfE/6jMqeZ72YB5e8yT+TgwHwYDVR0jBBgwFoAUgEzW63T/STaj1dj8tT7F\n" \
"avCUHYwwNAYIKwYBBQUHAQEEKDAmMCQGCCsGAQUFBzAChhhodHRwOi8vaS5wa2ku\n" \
"Z29vZy9yNC5jcnQwKwYDVR0fBCQwIjAgoB6gHIYaaHR0cDovL2MucGtpLmdvb2cv\n" \
"ci9yNC5jcmwwEwYDVR0gBAwwCjAIBgZngQwBAgEwCgYIKoZIzj0EAwMDaAAwZQIx\n" \
"AOcCq1HW90OVznX+0RGU1cxAQXomvtgM8zItPZCuFQ8jSBJSjz5keROv9aYsAm5V\n" \
"sQIwJonMaAFi54mrfhfoFNZEfuNMSQ6/bIBiNLiyoX46FohQvKeIoJ99cx7sUkFN\n" \
"7uJW\n" \
"-----END CERTIFICATE-----\n";*/


esp_err_t http_event_handler(esp_http_client_event_t *evt) {
    switch (evt->event_id) {
        case HTTP_EVENT_ON_DATA: {
            static int call_count = 0;
            if (++call_count % 5 == 0) { // every 5th chunk, adjust as needed
                ESP_LOGI(TAG, "Mid-transfer internal heap: %d, largest block: %d",
                        (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                        (int)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
            }

            
            int needed = response.len + evt->data_len + 1; // +1 for null terminator

            if (needed > response.capacity || response.buffer == NULL) {
                int new_capacity = needed * 2; // grow with some headroom
                char *new_buf = heap_caps_realloc(response.buffer, new_capacity,  MALLOC_CAP_SPIRAM);
                if (!new_buf) {
                    ESP_LOGE(TAG, "realloc failed for %d bytes", new_capacity);
                    return ESP_FAIL;
                }
                response.buffer = new_buf;
                response.capacity = new_capacity;
            }

            memcpy(response.buffer + response.len, evt->data, evt->data_len);
            response.len += evt->data_len;
            break;
        }

        case HTTP_EVENT_ON_HEADER:
            ESP_LOGI(TAG, "Header: %s: %s", evt->header_key, evt->header_value);
            break;

        case HTTP_EVENT_ON_FINISH:
            if (response.buffer) {
                response.buffer[response.len] = '\0';
            }
            break;

        default:
            break;
    }
    return ESP_OK;
}

static void reset_http_response(void) {
    if (response.buffer) {
        free(response.buffer);
    }
    memset(&response, 0, sizeof(response));
}

static esp_err_t perform_http_get(const char *url, int timeout_ms,
                                  int *status_code) {
    esp_http_client_config_t config = {
        .url = url,
        .event_handler = http_event_handler,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = timeout_ms,
        .buffer_size = 4096,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        ESP_LOGE(TAG, "Could not initialize ESPN HTTP client");
        return ESP_ERR_NO_MEM;
    }

    esp_http_client_set_header(client, "User-Agent", "Mozilla/5.0 (compatible; ESP32Client/1.0)");
    esp_http_client_set_header(client, "Accept", "application/json");

    esp_err_t err = esp_http_client_perform(client);
    if (err == ESP_OK && status_code) {
        *status_code = esp_http_client_get_status_code(client);
    }
    esp_http_client_cleanup(client);
    return err;
}

void fetch_daily_games(void) {
    static const char *url =
        "https://site.api.espn.com/apis/site/v2/sports/basketball/nba/scoreboard?dates=?";
    reset_http_response();

    ESP_LOGI(TAG, "Free internal heap: %d",
             (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    ESP_LOGI(TAG, "Largest internal block: %d",
             (int)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

    int status = 0;
    esp_err_t err = perform_http_get(url, 15000, &status);
    ESP_LOGI(TAG, "Free internal heap AFTER fetch: %d", (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    ESP_LOGI(TAG, "Largest internal block AFTER fetch: %d", (int)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "Status: %d", status);
        if (status != 200 || !response.buffer) {
            ESP_LOGE(TAG, "Scoreboard request returned HTTP %d or an empty body", status);
        } else {
            parse_content(response.buffer);
        }
    } else {
        ESP_LOGE(TAG, "GET request failed: %s", esp_err_to_name(err));
    }
}

static bool is_numeric_game_id(const char *game_id) {
    if (!game_id || game_id[0] == '\0' ||
        strlen(game_id) >= ESPN_GAME_ID_SIZE) {
        return false;
    }

    for (const char *character = game_id; *character; character++) {
        if (!isdigit((unsigned char)*character)) return false;
    }

    return true;
}

bool data_collection_fetch_live_game_summary(
    const char *game_id, live_score_update_t *update) {
    if (!update || !is_numeric_game_id(game_id)) {
        ESP_LOGE(TAG, "Invalid game ID for ESPN summary request");
        return false;
    }

    char url[128];
    int url_length = snprintf(
        url, sizeof(url),
        "https://site.api.espn.com/apis/site/v2/sports/basketball/nba/summary?event=%s",
        game_id);
    if (url_length < 0 || (size_t)url_length >= sizeof(url)) {
        ESP_LOGE(TAG, "ESPN summary URL is too long");
        return false;
    }

    ESP_LOGI(TAG, "Fetching ESPN summary for selected game %s", game_id);
    reset_http_response();
    int status = 0;
    esp_err_t err = perform_http_get(url, 8000, &status);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "ESPN summary request failed: %s; internal heap free=%u largest=%u",
                 esp_err_to_name(err),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        return false;
    }
    if (status != 200 || !response.buffer) {
        ESP_LOGW(TAG, "ESPN summary returned HTTP %d or an empty body", status);
        return false;
    }

    if (!parse_summary_content(response.buffer, game_id, update)) {
        ESP_LOGW(TAG, "Could not parse live summary for game %s", game_id);
        return false;
    }

    ESP_LOGI(TAG, "Fetched ESPN summary for game %s (HTTP %d)",
             game_id, status);
    return true;
}