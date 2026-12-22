#include "logos.h"

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "extra/libs/png/lodepng.h"

#define LOGO_CACHE_SIZE 30
#define LOGO_ABBREVIATION_SIZE 5
#define LOGO_DIMENSION 64
#define MAX_LOGO_PNG_SIZE (256 * 1024)
#define MAX_LOGO_SOURCE_DIMENSION 512
#define LOGO_RETRY_DELAY_MS (5 * 60 * 1000)

static const char *TAG = "TEAM_LOGO";

extern const lv_img_dsc_t lakers_logo;

typedef struct {
    uint8_t *buffer;
    size_t length;
    size_t capacity;
} logo_response_t;

typedef struct {
    char abbreviation[LOGO_ABBREVIATION_SIZE];
    lv_img_dsc_t image;
    uint8_t *pixels;
    TickType_t retry_after;
} logo_cache_entry_t;

static logo_cache_entry_t logo_cache[LOGO_CACHE_SIZE];
static size_t logo_cache_count;

static bool normalize_abbreviation(const char *input,
                                   char output[LOGO_ABBREVIATION_SIZE]) {
    if (!input) return false;

    size_t length = strlen(input);
    if (length == 0 || length >= LOGO_ABBREVIATION_SIZE) return false;

    for (size_t i = 0; i < length; i++) {
        unsigned char character = (unsigned char)input[i];
        if (!isalnum(character)) return false;
        output[i] = (char)tolower(character);
    }
    output[length] = '\0';
    return true;
}

static logo_cache_entry_t *find_cache_entry(const char *abbreviation,
                                             bool create) {
    for (size_t i = 0; i < logo_cache_count; i++) {
        if (strcmp(logo_cache[i].abbreviation, abbreviation) == 0) {
            return &logo_cache[i];
        }
    }

    if (!create || logo_cache_count == LOGO_CACHE_SIZE) return NULL;

    logo_cache_entry_t *entry = &logo_cache[logo_cache_count++];
    memset(entry, 0, sizeof(*entry));
    strcpy(entry->abbreviation, abbreviation);
    return entry;
}

static esp_err_t logo_http_event_handler(esp_http_client_event_t *event) {
    if (event->event_id != HTTP_EVENT_ON_DATA || event->data_len <= 0) {
        return ESP_OK;
    }

    logo_response_t *response = event->user_data;
    size_t chunk_size = (size_t)event->data_len;
    if (chunk_size > MAX_LOGO_PNG_SIZE - response->length) {
        ESP_LOGE(TAG, "Logo response exceeds %d bytes", MAX_LOGO_PNG_SIZE);
        return ESP_FAIL;
    }

    size_t required = response->length + chunk_size;
    if (required > response->capacity) {
        size_t capacity = response->capacity ? response->capacity : 4096;
        while (capacity < required) capacity *= 2;
        if (capacity > MAX_LOGO_PNG_SIZE) capacity = MAX_LOGO_PNG_SIZE;

        uint8_t *buffer = heap_caps_realloc(
            response->buffer, capacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!buffer) {
            ESP_LOGE(TAG, "Could not allocate %u bytes for logo download",
                     (unsigned)capacity);
            return ESP_ERR_NO_MEM;
        }
        response->buffer = buffer;
        response->capacity = capacity;
    }

    memcpy(response->buffer + response->length, event->data, chunk_size);
    response->length = required;
    return ESP_OK;
}

static uint32_t read_big_endian_u32(const uint8_t *bytes) {
    return ((uint32_t)bytes[0] << 24) |
           ((uint32_t)bytes[1] << 16) |
           ((uint32_t)bytes[2] << 8) |
           (uint32_t)bytes[3];
}

static bool decode_logo_png(const logo_response_t *response,
                            logo_cache_entry_t *entry) {
    static const uint8_t png_signature[] = {
        0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A
    };

    if (response->length < 24 ||
        memcmp(response->buffer, png_signature, sizeof(png_signature)) != 0) {
        ESP_LOGE(TAG, "Invalid PNG response for %s", entry->abbreviation);
        return false;
    }

    uint32_t expected_width = read_big_endian_u32(response->buffer + 16);
    uint32_t expected_height = read_big_endian_u32(response->buffer + 20);
    if (expected_width == 0 || expected_height == 0 ||
        expected_width > MAX_LOGO_SOURCE_DIMENSION ||
        expected_height > MAX_LOGO_SOURCE_DIMENSION) {
        ESP_LOGE(TAG, "Unexpected logo dimensions %ux%u for %s",
                 (unsigned)expected_width, (unsigned)expected_height,
                 entry->abbreviation);
        return false;
    }

    unsigned char *rgba = NULL;
    unsigned width = 0;
    unsigned height = 0;
    unsigned error = lodepng_decode32(&rgba, &width, &height,
                                      response->buffer, response->length);
    if (error != 0) {
        ESP_LOGE(TAG, "PNG decode failed for %s: %s",
                 entry->abbreviation, lodepng_error_text(error));
        if (rgba) lv_mem_free(rgba);
        return false;
    }

    if (width != expected_width || height != expected_height) {
        ESP_LOGE(TAG, "PNG dimensions changed while decoding %s",
                 entry->abbreviation);
        lv_mem_free(rgba);
        return false;
    }

    const size_t thumbnail_size =
        LOGO_DIMENSION * LOGO_DIMENSION * 3;
    uint8_t *pixels = heap_caps_malloc(
        thumbnail_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!pixels) {
        ESP_LOGE(TAG, "Could not allocate logo thumbnail for %s",
                 entry->abbreviation);
        lv_mem_free(rgba);
        return false;
    }

    for (unsigned y = 0; y < LOGO_DIMENSION; y++) {
        unsigned source_y = y * height / LOGO_DIMENSION;
        for (unsigned x = 0; x < LOGO_DIMENSION; x++) {
            unsigned source_x = x * width / LOGO_DIMENSION;
            size_t source_index = ((size_t)source_y * width + source_x) * 4;
            size_t destination_index =
                ((size_t)y * LOGO_DIMENSION + x) * 3;
            lv_color_t color = lv_color_make(rgba[source_index],
                                             rgba[source_index + 1],
                                             rgba[source_index + 2]);
            pixels[destination_index] = color.full & 0xFF;
            pixels[destination_index + 1] = color.full >> 8;
            pixels[destination_index + 2] = rgba[source_index + 3];
        }
    }
    lv_mem_free(rgba);

    entry->pixels = pixels;
    entry->image.header.always_zero = 0;
    entry->image.header.w = LOGO_DIMENSION;
    entry->image.header.h = LOGO_DIMENSION;
    entry->image.header.cf = LV_IMG_CF_TRUE_COLOR_ALPHA;
    entry->image.data_size = (uint32_t)thumbnail_size;
    entry->image.data = pixels;
    return true;
}

static bool fetch_and_decode_logo(logo_cache_entry_t *entry) {
    char url[96];
    int url_length = snprintf(url, sizeof(url),
                              "https://a.espncdn.com/i/teamlogos/nba/500/%s.png",
                              entry->abbreviation);
    if (url_length < 0 || (size_t)url_length >= sizeof(url)) {
        ESP_LOGE(TAG, "Logo URL is too long for %s", entry->abbreviation);
        return false;
    }

    logo_response_t response = {0};
    esp_http_client_config_t config = {
        .url = url,
        .event_handler = logo_http_event_handler,
        .user_data = &response,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 8000,
        .buffer_size = 2048,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        ESP_LOGE(TAG, "Could not initialize HTTP client for %s",
                 entry->abbreviation);
        return false;
    }

    esp_http_client_set_header(client, "User-Agent",
                               "Mozilla/5.0 (compatible; ESP32Client/1.0)");
    esp_http_client_set_header(client, "Accept", "image/png");
    esp_err_t result = esp_http_client_perform(client);
    int status_code = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    bool decoded = false;
    if (result != ESP_OK) {
        ESP_LOGW(TAG, "Logo download failed for %s: %s",
                 entry->abbreviation, esp_err_to_name(result));
    } else if (status_code != 200) {
        ESP_LOGW(TAG, "Logo request for %s returned HTTP %d",
                 entry->abbreviation, status_code);
    } else {
        decoded = decode_logo_png(&response, entry);
    }

    if (response.buffer) heap_caps_free(response.buffer);
    return decoded;
}

const lv_img_dsc_t *get_logo(const char *abbreviation) {
    char normalized[LOGO_ABBREVIATION_SIZE];
    if (!normalize_abbreviation(abbreviation, normalized)) return NULL;

    logo_cache_entry_t *entry = find_cache_entry(normalized, false);
    if (entry && entry->pixels) return &entry->image;
    if (strcmp(normalized, "lal") == 0) return &lakers_logo;
    return NULL;
}

const lv_img_dsc_t *download_logo(const char *abbreviation) {
    char normalized[LOGO_ABBREVIATION_SIZE];
    if (!normalize_abbreviation(abbreviation, normalized)) {
        ESP_LOGW(TAG, "Invalid team abbreviation for logo");
        return NULL;
    }

    logo_cache_entry_t *entry = find_cache_entry(normalized, true);
    if (!entry) {
        ESP_LOGE(TAG, "Logo cache is full; cannot cache %s", normalized);
        return get_logo(abbreviation);
    }
    if (entry->pixels) return &entry->image;

    TickType_t now = xTaskGetTickCount();
    if (entry->retry_after != 0 && (int32_t)(now - entry->retry_after) < 0) {
        return get_logo(abbreviation);
    }

    if (!fetch_and_decode_logo(entry)) {
        entry->retry_after = xTaskGetTickCount() +
                             pdMS_TO_TICKS(LOGO_RETRY_DELAY_MS);
        return get_logo(abbreviation);
    }

    entry->retry_after = 0;
    ESP_LOGI(TAG, "Cached %s logo at %dx%d",
             normalized, LOGO_DIMENSION, LOGO_DIMENSION);
    return &entry->image;
}

void preload_today_logos(game_batch_t batch) {
    int cached_games = 0;
    for (int i = 0; i < batch.count; i++) {
        if (!batch.games[i].gameDay) continue;

        cached_games++;
        download_logo(batch.games[i].away_team);
        download_logo(batch.games[i].home_team);
    }

    ESP_LOGI(TAG, "Startup logo preload checked %d games scheduled for today",
             cached_games);
}
