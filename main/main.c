#include <stdio.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_lcd_ili9488.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_lvgl_port.h"
#include "esp_sntp.h"
#include "lvgl.h"
#include "scoreboard.h"
#include "data_collection.h"
#include "wifi_connect.h"
#include "json_parse.h"
#include "logos.h"

static const char *TAG = "display_test";

#define SCOREBOARD_TASK_STACK_SIZE 16384
#define INITIAL_DATA_READY_BIT BIT0
#define SCOREBOARD_REFRESH_INTERVAL_MS 30000
#define LIVE_SUMMARY_REFRESH_INTERVAL_MS 5000

static EventGroupHandle_t startup_event_group;

static bool deadline_reached(TickType_t now, TickType_t deadline) {
    return (int32_t)(now - deadline) >= 0;
}

static TickType_t ticks_until(TickType_t now, TickType_t deadline) {
    int32_t remaining = (int32_t)(deadline - now);
    return remaining > 0 ? (TickType_t)remaining : 0;
}

static bool update_selected_game_request(
    selected_game_request_t *current,
    const selected_game_request_t *incoming) {
    bool selection_changed =
        current->selection_generation != incoming->selection_generation ||
        strcmp(current->game_id, incoming->game_id) != 0;
    bool game_started = !current->in_progress && incoming->in_progress;
    bool summary_requested = incoming->request_summary;
    *current = *incoming;
    current->request_summary = summary_requested;
    return selection_changed || game_started || summary_requested;
}

// ---- Pin definitions (ESP32-CAM, no camera used) ----
#define PIN_MOSI   12
#define PIN_SCLK   4
#define PIN_CS     15
#define PIN_DC     13
#define PIN_RST    14
#define PIN_MISO   -1   // not used

#define LCD_H_RES  320
#define LCD_V_RES  480
#define LCD_DRAW_BUFFER_LINES 10
#define LCD_PIXEL_CLOCK_HZ (27 * 1000 * 1000)


void initialize_sntp(void) {
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_init();
}

void wait_for_time_sync(void) {
    time_t now = 0;
    struct tm timeinfo = { 0 };
    int retry = 0;
    const int retry_count = 15;

    while (timeinfo.tm_year < (2020 - 1900) && ++retry < retry_count) {
        printf("Waiting for system time to be set... (%d/%d)\n", retry, retry_count);
        vTaskDelay(2000 / portTICK_PERIOD_MS);
        time(&now);
        localtime_r(&now, &timeinfo);
    }
}


void lcd_init(void){
    ESP_LOGI(TAG, "Initializing SPI bus");

    spi_bus_config_t buscfg = {
        .mosi_io_num = PIN_MOSI,
        .miso_io_num = PIN_MISO,
        .sclk_io_num = PIN_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = LCD_H_RES * LCD_DRAW_BUFFER_LINES * 3,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO));

    ESP_LOGI(TAG, "Installing panel IO");

    esp_lcd_panel_io_handle_t io_handle = NULL;
    esp_lcd_panel_io_spi_config_t io_config = {
        .cs_gpio_num = PIN_CS,
        .dc_gpio_num = PIN_DC,
        .spi_mode = 0,
        .pclk_hz = LCD_PIXEL_CLOCK_HZ,
        .trans_queue_depth = 10,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI2_HOST, &io_config, &io_handle));

    ESP_LOGI(TAG, "Installing ILI9488 panel driver");

    esp_lcd_panel_handle_t panel_handle = NULL;
    esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = PIN_RST,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
        .bits_per_pixel = 18,
    };
    ESP_LOGI(TAG, "DMA heap before ILI9488 init: free=%u largest=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DMA),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_DMA));
    ESP_ERROR_CHECK(esp_lcd_new_panel_ili9488(
        io_handle, &panel_config,
        LCD_H_RES * LCD_DRAW_BUFFER_LINES, &panel_handle));

    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_handle, true));

        ESP_LOGI(TAG, "Initialising LVGL");

    lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    ESP_ERROR_CHECK(lvgl_port_init(&lvgl_cfg));

    lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io_handle,
        .panel_handle = panel_handle,
        .buffer_size = LCD_H_RES * LCD_DRAW_BUFFER_LINES,
        .double_buffer = true,
        .hres = LCD_H_RES,
        .vres = LCD_V_RES,
        .monochrome = false,
        .rotation = {
            .swap_xy = false,
            .mirror_x = false,
            .mirror_y = false,
        },
    };

    lv_disp_t *disp = lvgl_port_add_disp(&disp_cfg);
    lv_disp_set_rotation(disp, LV_DISP_ROT_90);

    if (disp == NULL) {
        ESP_LOGE(TAG, "failed to add display to LVGL");
        return;
    }

    ESP_LOGI(TAG, "LVGL ready, building UI");
}

void fetch_daily_games_task(void *pvParameters) {
    game_batch_t initial_batch;
    bool initial_data_ready = false;

    while (!initial_data_ready) {
        fetch_daily_games();
        if (xQueuePeek(game_queue, &initial_batch, 0) == pdTRUE) {
            preload_today_logos(initial_batch);
            initial_data_ready = true;
            xEventGroupSetBits(startup_event_group, INITIAL_DATA_READY_BIT);
        } else {
            ESP_LOGW(TAG, "Initial scoreboard data unavailable; retrying");
            vTaskDelay(pdMS_TO_TICKS(30000));
        }
    }

    TickType_t next_scoreboard_refresh =
        xTaskGetTickCount() +
        pdMS_TO_TICKS(SCOREBOARD_REFRESH_INTERVAL_MS);
    TickType_t next_live_refresh = xTaskGetTickCount();
    selected_game_request_t selected_game = {0};

    while (1) {
        selected_game_request_t incoming_selection;
        while (data_collection_receive_selected_game(&incoming_selection, 0)) {
            if (update_selected_game_request(&selected_game,
                                             &incoming_selection)) {
                next_live_refresh = xTaskGetTickCount();
            }
        }

        TickType_t now = xTaskGetTickCount();
        if (selected_game.game_id[0] != '\0' &&
            (selected_game.request_summary ||
             (selected_game.in_progress &&
              deadline_reached(now, next_live_refresh)))) {
            live_score_update_t update = {0};
            if (data_collection_fetch_live_game_summary(
                    selected_game.game_id, &update)) {
                update.selection_generation =
                    selected_game.selection_generation;
                data_collection_publish_live_update(&update);
                selected_game.in_progress =
                    update.game_started && !update.game_finished;
            }
            selected_game.request_summary = false;
            next_live_refresh =
                xTaskGetTickCount() +
                pdMS_TO_TICKS(LIVE_SUMMARY_REFRESH_INTERVAL_MS);
            continue;
        }

        if (deadline_reached(now, next_scoreboard_refresh)) {
            fetch_daily_games();
            next_scoreboard_refresh =
                xTaskGetTickCount() +
                pdMS_TO_TICKS(SCOREBOARD_REFRESH_INTERVAL_MS);
            continue;
        }

        now = xTaskGetTickCount();
        TickType_t wait = ticks_until(now, next_scoreboard_refresh);
        if (selected_game.in_progress && selected_game.game_id[0] != '\0' &&
            !selected_game.request_summary) {
            TickType_t live_wait = ticks_until(now, next_live_refresh);
            if (live_wait < wait) wait = live_wait;
        }

        if (data_collection_receive_selected_game(&incoming_selection, wait) &&
            update_selected_game_request(&selected_game,
                                         &incoming_selection)) {
            next_live_refresh = xTaskGetTickCount();
        }
    }
}

static int uart_console_read_char(void) {
    int character = getchar();
    if (character != EOF) return character;

    int read_error = errno;
    clearerr(stdin);
    if (read_error == EWOULDBLOCK || read_error == EAGAIN) {
        vTaskDelay(pdMS_TO_TICKS(10));
    } else {
        ESP_LOGE(TAG, "UART console read failed: errno=%d", read_error);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
    return EOF;
}

static void uart_keyboard_task(void *pvParameters) {
    ESP_LOGI(TAG, "Left/right or A/D change games; Space toggles box score; up/down or W/S scroll");

    while (1) {
        int key = uart_console_read_char();
        int direction = 0;
        int scroll_direction = 0;
        bool toggle_box_score = false;
        if (key == EOF) continue;

        if (key == 0x1B) {
            int prefix = uart_console_read_char();
            if (prefix == EOF) continue;
            if (prefix == '[' || prefix == 'O') {
                int arrow = uart_console_read_char();
                if (arrow == EOF) continue;
                if (arrow == 'D') direction = -1;
                if (arrow == 'C') direction = 1;
                if (arrow == 'A') scroll_direction = -1;
                if (arrow == 'B') scroll_direction = 1;
            }
        } else if (key == 'a' || key == 'A') {
            direction = -1;
        } else if (key == 'd' || key == 'D') {
            direction = 1;
        } else if (key == 'w' || key == 'W') {
            scroll_direction = -1;
        } else if (key == 's' || key == 'S') {
            scroll_direction = 1;
        } else if (key == ' ') {
            toggle_box_score = true;
        }

        if (direction != 0) {
            scoreboard_navigate(direction);
        }
        if (scroll_direction != 0) {
            scoreboard_scroll_box_score(scroll_direction);
        }
        if (toggle_box_score) {
            scoreboard_toggle_box_score();
        }
    }
}

void app_main(void)
{
    wifi_init_sta();
    initialize_sntp();
    wait_for_time_sync();
    //scoreboard_ui_init();
    //games_list_ui_init();
    //games_list_load_test_data();
    //scoreboard_update("LAL", 100, "LAL", 100, "Q3 - 5:42");
    init_json_parser();
    if (!data_collection_init()) {
        ESP_LOGE(TAG, "Could not initialize live data collection queues");
        return;
    }

    startup_event_group = xEventGroupCreate();
    if (startup_event_group == NULL) {
        ESP_LOGE(TAG, "Could not create startup event group");
        return;
    }

    if (xTaskCreate(fetch_daily_games_task, "Games", 65536, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Could not create games task");
        return;
    }
    xEventGroupWaitBits(startup_event_group, INITIAL_DATA_READY_BIT,
                        pdFALSE, pdTRUE, portMAX_DELAY);

    lcd_init();
    if (!scoreboard_navigation_init()) {
        ESP_LOGE(TAG, "Could not create scoreboard navigation queue");
        return;
    }
    xTaskCreate(scoreboard_task, "Scoreboard", SCOREBOARD_TASK_STACK_SIZE, NULL, 5, NULL);
    xTaskCreate(uart_keyboard_task, "Keyboard", 4096, NULL, 5, NULL);

    /*while (1){
        lv_scr_load(scoreboard_get_screen());
        vTaskDelay(pdMS_TO_TICKS(10000));
        lv_scr_load(games_list_get_screen());
        vTaskDelay(pdMS_TO_TICKS(10000));
    }*/
}
