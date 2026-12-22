#include "scoreboard.h"
#include "freertos/queue.h"
#include "esp_log.h"

#define MAX_SCREENS 16

static const char *TAG = "SCOREBOARD";
static QueueHandle_t navigation_queue;

static lv_obj_t *games_list_screen;
static lv_obj_t *games_list;

static lv_obj_t *scoreboard_screens[MAX_SCREENS];

static lv_obj_t *away_logo_img[MAX_SCREENS];
static lv_obj_t *away_score_label[MAX_SCREENS];
static lv_obj_t *away_name_label[MAX_SCREENS];

static lv_obj_t *home_logo_img[MAX_SCREENS];
static lv_obj_t *home_score_label[MAX_SCREENS];
static lv_obj_t *home_name_label[MAX_SCREENS];

static lv_obj_t *status_label[MAX_SCREENS]; // quarter + clock, or "FINAL"
static lv_obj_t *venue_label[MAX_SCREENS];

static int num_screens = 0;

bool scoreboard_navigation_init(void) {
    navigation_queue = xQueueCreate(8, sizeof(int));
    return navigation_queue != NULL;
}

void scoreboard_navigate(int direction) {
    if (navigation_queue == NULL) {
        ESP_LOGE(TAG, "Navigation queue has not been initialized");
        return;
    }

    if (xQueueSend(navigation_queue, &direction, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Ignoring navigation input because the queue is full");
    }
}

void scoreboard_ui_init_batch(game_batch_t batch){
    int batch_count = batch.count;
    if (batch_count > MAX_SCREENS){
        batch_count = MAX_SCREENS;
    }

    for (int i = 0; i < batch_count; i++){
        if (i < num_screens) {
            scoreboard_update(batch.games[i], i);
        } else {
            scoreboard_ui_init(i, batch);
        }
    }

    if (batch_count > num_screens) {
        num_screens = batch_count;
    }
}

void scoreboard_ui_init(int i, game_batch_t batch) {
    scoreboard_screens[i] = lv_obj_create(NULL);
    lv_obj_set_style_bg_opa(scoreboard_screens[i], LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(scoreboard_screens[i], lv_color_white(), 0);
    lv_obj_set_style_pad_all(scoreboard_screens[i], 16, 0);

    // Outer container: column layout (venue/status top, teams middle)
    lv_obj_set_flex_flow(scoreboard_screens[i], LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(scoreboard_screens[i],
                           LV_FLEX_ALIGN_SPACE_BETWEEN,
                           LV_FLEX_ALIGN_CENTER,
                           LV_FLEX_ALIGN_CENTER);

    // --- Top: venue ---
    venue_label[i] = lv_label_create(scoreboard_screens[i]);
    lv_obj_set_style_text_font(venue_label[i], &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(venue_label[i], lv_color_hex(0x555555), 0);

    // --- Middle: teams row (home vs away) ---
    lv_obj_t *teams_row = lv_obj_create(scoreboard_screens[i]);
    lv_obj_set_size(teams_row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(teams_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(teams_row, 0, 0);
    lv_obj_set_flex_flow(teams_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(teams_row,
                           LV_FLEX_ALIGN_SPACE_EVENLY,
                           LV_FLEX_ALIGN_CENTER,
                           LV_FLEX_ALIGN_CENTER);

    // Home team column
    lv_obj_t *home_col = lv_obj_create(teams_row);
    lv_obj_set_size(home_col, 150, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(home_col, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(home_col, 0, 0);
    lv_obj_set_flex_flow(home_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(home_col,
                           LV_FLEX_ALIGN_CENTER,
                           LV_FLEX_ALIGN_CENTER,
                           LV_FLEX_ALIGN_CENTER);

    home_logo_img[i] = lv_img_create(home_col);
    lv_obj_add_flag(home_logo_img[i], LV_OBJ_FLAG_HIDDEN);

    home_name_label[i] = lv_label_create(home_col);
    lv_obj_set_style_text_font(home_name_label[i], &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(home_name_label[i], lv_color_hex(0x111111), 0);
    

    home_score_label[i] = lv_label_create(home_col);
    lv_obj_set_style_text_font(home_score_label[i], &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(home_score_label[i], lv_color_hex(0x111111), 0);

    // Center "at"/separator
    lv_obj_t *sep_label = lv_label_create(teams_row);
    lv_obj_set_style_text_font(sep_label, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(sep_label, lv_color_hex(0x555555), 0);
    lv_label_set_text(sep_label, "-");

    // Away team column
    lv_obj_t *away_col = lv_obj_create(teams_row);
    lv_obj_set_size(away_col, 150, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(away_col, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(away_col, 0, 0);
    lv_obj_set_flex_flow(away_col, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(away_col,
                           LV_FLEX_ALIGN_CENTER,
                           LV_FLEX_ALIGN_CENTER,
                           LV_FLEX_ALIGN_CENTER);

    away_logo_img[i] = lv_img_create(away_col);
    lv_obj_add_flag(away_logo_img[i], LV_OBJ_FLAG_HIDDEN);

    away_name_label[i] = lv_label_create(away_col);
    lv_obj_set_style_text_font(away_name_label[i], &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(away_name_label[i], lv_color_hex(0x111111), 0);

    away_score_label[i] = lv_label_create(away_col);
    lv_obj_set_style_text_font(away_score_label[i], &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(away_score_label[i], lv_color_hex(0x111111), 0);

    // --- Bottom: status (start time / clock / FINAL) ---
    status_label[i] = lv_label_create(scoreboard_screens[i]);
    lv_obj_set_style_text_font(status_label[i], &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(status_label[i], lv_color_hex(0x806000), 0);

    scoreboard_update(batch.games[i], i);
}

void games_list_ui_init(void){
    games_list_screen = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(games_list_screen, lv_color_white(), 0);

    games_list = lv_list_create(games_list_screen);
    lv_obj_set_size(games_list, 460, 300);
    lv_obj_center(games_list);
}

void scoreboard_update(game_stats_t game, int gameNo) {
    lvgl_port_lock(0);

    const lv_img_dsc_t *away_logo = get_logo(game.away_team);
    if (away_logo) {
        lv_img_set_src(away_logo_img[gameNo], away_logo);
        lv_obj_clear_flag(away_logo_img[gameNo], LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(away_logo_img[gameNo], LV_OBJ_FLAG_HIDDEN);
    }

    const lv_img_dsc_t *home_logo = get_logo(game.home_team);
    if (home_logo) {
        lv_img_set_src(home_logo_img[gameNo], home_logo);
        lv_obj_clear_flag(home_logo_img[gameNo], LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(home_logo_img[gameNo], LV_OBJ_FLAG_HIDDEN);
    }

    lv_label_set_text_fmt(away_score_label[gameNo], "%d", game.away_score);
    lv_label_set_text(away_name_label[gameNo], game.away_team);

    lv_label_set_text_fmt(home_score_label[gameNo], "%d", game.home_score);
    lv_label_set_text(home_name_label[gameNo], game.home_team);

    lv_label_set_text(venue_label[gameNo], game.venue);

    if (game.gameFinished) {
        lv_label_set_text(status_label[gameNo], "FINAL");
    } else if (game.gameStarted) {
        if (game.period > 4) {
            lv_label_set_text_fmt(status_label[gameNo], "OT - %s",
                                  game.displayClock);
        } else {
            lv_label_set_text_fmt(status_label[gameNo], "Q%d - %s",
                                  game.period, game.displayClock);
        }
    } else {
        lv_label_set_text(status_label[gameNo], game.start_time);
    }

    lvgl_port_unlock();
}

static void scoreboard_load_logo(lv_obj_t *image, const char *team) {
    const lv_img_dsc_t *logo = download_logo(team);

    lvgl_port_lock(0);
    if (logo) {
        lv_img_set_src(image, logo);
        lv_obj_clear_flag(image, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(image, LV_OBJ_FLAG_HIDDEN);
    }
    lvgl_port_unlock();

    ESP_LOGI("SCOREBOARD", "Stack high-water mark after logo load: %u bytes",
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

void games_list_update(const char **matchup_strings, int count) {
    lvgl_port_lock(0);

    lv_obj_clean(games_list);
    for (int i = 0; i < count; i++) {
        lv_list_add_btn(games_list, NULL, matchup_strings[i]);
    }

    lvgl_port_unlock();
}

// Test Function
void games_list_load_test_data(void) {
    static const char *test_matchups[] = {
        "LAL 102 - BOS 98   (Final)",
        "GSW 88  - MIA 91   (Q3 5:42)",
        "DEN 76  - PHX 80   (Q2 2:15)",
        "MIL 110 - PHI 105  (Final)",
        "DAL 0   - NYK 0    (7:30 PM)",
    };

    int count = sizeof(test_matchups) / sizeof(test_matchups[0]);
    games_list_update(test_matchups, count);
}

/*lv_obj_t* scoreboard_get_screen(void) {
    return scoreboard_screens[i];
}*/

lv_obj_t* games_list_get_screen(void) {
    return games_list_screen;
}

void scoreboard_task(void* pVparameters) {
    game_batch_t current_batch = {0};
    int current_screen = 0;

    if (xQueueReceive(game_queue, &current_batch, portMAX_DELAY) == pdTRUE){
        scoreboard_ui_init_batch(current_batch);
        if (current_batch.count > 0) {
            lvgl_port_lock(0);
            lv_scr_load(scoreboard_screens[current_screen]);
            lvgl_port_unlock();
            scoreboard_load_logo(away_logo_img[current_screen],
                                 current_batch.games[current_screen].away_team);
            scoreboard_load_logo(home_logo_img[current_screen],
                                 current_batch.games[current_screen].home_team);
        }
    }

    while(1){
        game_batch_t refreshed_batch;
        if (xQueueReceive(game_queue, &refreshed_batch,
                          pdMS_TO_TICKS(100)) == pdTRUE) {
            current_batch = refreshed_batch;
            scoreboard_ui_init_batch(current_batch);

            if (current_batch.count > 0 &&
                current_screen >= current_batch.count) {
                current_screen = current_batch.count - 1;
                lvgl_port_lock(0);
                lv_scr_load(scoreboard_screens[current_screen]);
                lvgl_port_unlock();
            }

            if (current_batch.count > 0) {
                scoreboard_load_logo(away_logo_img[current_screen],
                                     current_batch.games[current_screen].away_team);
                scoreboard_load_logo(home_logo_img[current_screen],
                                     current_batch.games[current_screen].home_team);
            }
        }

        int direction;
        while (xQueueReceive(navigation_queue, &direction, 0) == pdTRUE) {
            if (current_batch.count == 0) continue;

            current_screen += direction;
            if (current_screen < 0) {
                current_screen = current_batch.count - 1;
            } else if (current_screen >= current_batch.count) {
                current_screen = 0;
            }

            lvgl_port_lock(0);
            lv_scr_load(scoreboard_screens[current_screen]);
            lvgl_port_unlock();
            scoreboard_load_logo(away_logo_img[current_screen],
                                 current_batch.games[current_screen].away_team);
            scoreboard_load_logo(home_logo_img[current_screen],
                                 current_batch.games[current_screen].home_team);
        }
    }
}