#include <stdio.h>
#include <errno.h>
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

static EventGroupHandle_t startup_event_group;

// ---- Pin definitions (ESP32-CAM, no camera used) ----
#define PIN_MOSI   12
#define PIN_SCLK   4
#define PIN_CS     15
#define PIN_DC     13
#define PIN_RST    14
#define PIN_MISO   -1   // not used

#define LCD_H_RES  320
#define LCD_V_RES  480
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
        .max_transfer_sz = LCD_H_RES * 40 * 2, // enough for a chunk of lines at 16bpp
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
    ESP_ERROR_CHECK(esp_lcd_new_panel_ili9488(io_handle, &panel_config, LCD_H_RES * 40, &panel_handle));

    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_handle, true));

        ESP_LOGI(TAG, "Initialising LVGL");

    lvgl_port_cfg_t lvgl_cfg = ESP_LVGL_PORT_INIT_CONFIG();
    ESP_ERROR_CHECK(lvgl_port_init(&lvgl_cfg));

    lvgl_port_display_cfg_t disp_cfg = {
        .io_handle = io_handle,
        .panel_handle = panel_handle,
        .buffer_size = LCD_H_RES * 40,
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

    while(1){
        vTaskDelay(pdMS_TO_TICKS(30000));
        fetch_daily_games();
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
    ESP_LOGI(TAG, "Use left/right arrow keys to change games (A/D also work)");

    while (1) {
        int key = uart_console_read_char();
        int direction = 0;
        if (key == EOF) continue;

        if (key == 0x1B) {
            int prefix = uart_console_read_char();
            if (prefix == EOF) continue;
            if (prefix == '[' || prefix == 'O') {
                int arrow = uart_console_read_char();
                if (arrow == EOF) continue;
                if (arrow == 'D') direction = -1;
                if (arrow == 'C') direction = 1;
            }
        } else if (key == 'a' || key == 'A') {
            direction = -1;
        } else if (key == 'd' || key == 'D') {
            direction = 1;
        }

        if (direction != 0) {
            scoreboard_navigate(direction);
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
