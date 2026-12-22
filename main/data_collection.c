#include "data_collection.h"

static const char *TAG = "HTTP_GET";
static const char *TIME_TAG = "SNTP";

typedef struct {
    char *buffer;
    int len;      
    int capacity;  
} http_response_t;

static http_response_t response = {0};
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

void fetch_daily_games(void){
    if (response.buffer) {
        free(response.buffer);
        response.buffer = NULL;
    }
    response.len = 0;
    response.capacity = 0;

    ESP_LOGI(TAG, "Free internal heap: %d", (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    ESP_LOGI(TAG, "Largest internal block: %d", (int)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

    esp_http_client_config_t config = {
        .url = "https://site.api.espn.com/apis/site/v2/sports/basketball/nba/scoreboard?dates=?",
        .event_handler = http_event_handler,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 15000,
        .buffer_size = 4096,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    //esp_http_client_set_header(client, "Authorization", "a4e5efa7-6360-44bb-86c2-76329777e81b");
    esp_http_client_set_header(client, "User-Agent", "Mozilla/5.0 (compatible; ESP32Client/1.0)");
    esp_http_client_set_header(client, "Accept", "application/json");

    esp_err_t err = esp_http_client_perform(client);

    ESP_LOGI(TAG, "Free internal heap AFTER fetch: %d", (int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    ESP_LOGI(TAG, "Largest internal block AFTER fetch: %d", (int)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));

    bool response_ok = false;
    if (err == ESP_OK) {
        int status = esp_http_client_get_status_code(client);
        ESP_LOGI(TAG, "Status: %d", status);
        response_ok = status == 200 && response.buffer != NULL;
        if (!response_ok) {
            ESP_LOGE(TAG, "Scoreboard request returned HTTP %d or an empty body", status);
        }
    } else {
        ESP_LOGE(TAG, "GET request failed: %s", esp_err_to_name(err));
    }

    esp_http_client_cleanup(client);

    if (response_ok) {
        parse_content(response.buffer);
    }

}