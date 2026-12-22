#include "scoreboard.h"
#include "data_collection.h"
#include "freertos/queue.h"
#include "esp_log.h"

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SCREENS 16
#define BOX_SCORE_COLUMN_COUNT 7

static const char *TAG = "SCOREBOARD";
static QueueHandle_t navigation_queue;

enum {
    NAVIGATE_PREVIOUS = -1,
    NAVIGATE_NEXT = 1,
    NAVIGATE_TOGGLE_BOX_SCORE = 2,
    NAVIGATE_SCROLL_UP = 3,
    NAVIGATE_SCROLL_DOWN = 4,
};

typedef struct {
    char game_id[ESPN_GAME_ID_SIZE];
    bool fetch_attempted;
    bool available;
    box_score_team_t away;
    box_score_team_t home;
} box_score_cache_entry_t;

static lv_obj_t *games_list_screen;
static lv_obj_t *games_list;

static lv_obj_t *scoreboard_screens[MAX_SCREENS];
static lv_obj_t *box_score_screens[MAX_SCREENS];
static lv_obj_t *box_score_scroll[MAX_SCREENS];
static lv_obj_t *box_score_status[MAX_SCREENS];
static lv_obj_t *box_score_away_table[MAX_SCREENS];
static lv_obj_t *box_score_home_table[MAX_SCREENS];
static char box_score_game_ids[MAX_SCREENS][ESPN_GAME_ID_SIZE];
static box_score_cache_entry_t box_score_cache[MAX_SCREENS];

static lv_obj_t *away_logo_img[MAX_SCREENS];
static lv_obj_t *away_score_label[MAX_SCREENS];
static lv_obj_t *away_name_label[MAX_SCREENS];

static lv_obj_t *home_logo_img[MAX_SCREENS];
static lv_obj_t *home_score_label[MAX_SCREENS];
static lv_obj_t *home_name_label[MAX_SCREENS];

static lv_obj_t *status_label[MAX_SCREENS]; // quarter + clock, or "FINAL"
static lv_obj_t *venue_label[MAX_SCREENS];

static int num_screens = 0;

static void free_game_batch(game_batch_t *batch) {
    if (!batch || !batch->games) return;

    for (int i = 0; i < batch->count; i++) {
        free((void *)batch->games[i].displayClock);
        free((void *)batch->games[i].home_team);
        free((void *)batch->games[i].away_team);
        free((void *)batch->games[i].gameID);
        free((void *)batch->games[i].venue);
    }
    free(batch->games);
    memset(batch, 0, sizeof(*batch));
}

static box_score_cache_entry_t *find_box_score_cache(const char *game_id,
                                                      bool create) {
    if (!game_id || game_id[0] == '\0') return NULL;

    box_score_cache_entry_t *empty_entry = NULL;
    for (int i = 0; i < MAX_SCREENS; i++) {
        if (strcmp(box_score_cache[i].game_id, game_id) == 0) {
            return &box_score_cache[i];
        }
        if (!empty_entry && box_score_cache[i].game_id[0] == '\0') {
            empty_entry = &box_score_cache[i];
        }
    }

    if (!create || !empty_entry) {
        if (create) ESP_LOGE(TAG, "Box-score cache is full");
        return NULL;
    }

    snprintf(empty_entry->game_id, sizeof(empty_entry->game_id), "%s",
             game_id);
    return empty_entry;
}

static void publish_selected_game(const game_batch_t *batch, int screen,
                                  uint32_t *selection_generation,
                                  char published_game_id[ESPN_GAME_ID_SIZE],
                                  bool invalidate_pending_updates,
                                  bool box_score_open) {
    const game_stats_t *game = NULL;
    if (batch && batch->games && screen >= 0 && screen < batch->count) {
        game = &batch->games[screen];
    }

    const char *game_id = game && game->gameID ? game->gameID : "";
    size_t game_id_length = strlen(game_id);
    if (game_id_length >= ESPN_GAME_ID_SIZE) {
        ESP_LOGE(TAG, "Selected game ID is too long");
        game = NULL;
        game_id = "";
        game_id_length = 0;
    }

    bool selection_changed =
        strcmp(published_game_id, game_id) != 0;
    if (selection_changed || invalidate_pending_updates) {
        (*selection_generation)++;
        memcpy(published_game_id, game_id, game_id_length);
        published_game_id[game_id_length] = '\0';
    }

    box_score_cache_entry_t *cache =
        game ? find_box_score_cache(game_id, box_score_open) : NULL;
    bool request_summary = box_score_open && cache && !cache->available &&
                           !cache->fetch_attempted;
    if (request_summary) cache->fetch_attempted = true;
    data_collection_set_selected_game(game, *selection_generation,
                                      request_summary);
}

static void set_box_score_table(lv_obj_t *table,
                                const box_score_team_t *team) {
    lv_table_set_row_cnt(table, team->player_count + 1);
    lv_table_set_cell_value(table, 0, 0, "PLAYER");
    lv_table_set_cell_value(table, 0, 1, "MIN");
    lv_table_set_cell_value(table, 0, 2, "PTS");
    lv_table_set_cell_value(table, 0, 3, "REB");
    lv_table_set_cell_value(table, 0, 4, "AST");
    lv_table_set_cell_value(table, 0, 5, "STL");
    lv_table_set_cell_value(table, 0, 6, "BLK");

    for (uint8_t player_index = 0; player_index < team->player_count;
         player_index++) {
        const box_score_player_t *player = &team->players[player_index];
        uint16_t row = player_index + 1;
        lv_table_set_cell_value(table, row, 0, player->short_name);
        lv_table_set_cell_value(table, row, 1, player->minutes);
        lv_table_set_cell_value(table, row, 2, player->points);
        lv_table_set_cell_value(table, row, 3, player->rebounds);
        lv_table_set_cell_value(table, row, 4, player->assists);
        lv_table_set_cell_value(table, row, 5, player->steals);
        lv_table_set_cell_value(table, row, 6, player->blocks);
    }
}

static void render_box_score(int screen) {
    box_score_cache_entry_t *cache =
        find_box_score_cache(box_score_game_ids[screen], false);
    if (!cache || !cache->available) {
        lv_label_set_text(box_score_status[screen],
                          "Loading box score...");
        box_score_team_t empty_team = {0};
        set_box_score_table(box_score_away_table[screen], &empty_team);
        set_box_score_table(box_score_home_table[screen], &empty_team);
        return;
    }

    lv_label_set_text(box_score_status[screen], "");
    set_box_score_table(box_score_away_table[screen],
                        &cache->away);
    set_box_score_table(box_score_home_table[screen],
                        &cache->home);
}

static void box_score_ui_init(int screen) {
    box_score_screens[screen] = lv_obj_create(NULL);
    lv_obj_set_style_bg_opa(box_score_screens[screen], LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(box_score_screens[screen], lv_color_white(), 0);
    lv_obj_set_style_pad_all(box_score_screens[screen], 10, 0);
    lv_obj_set_flex_flow(box_score_screens[screen], LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box_score_screens[screen], LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START);

    lv_obj_t *title = lv_label_create(box_score_screens[screen]);
    lv_label_set_text(title, "BOX SCORE");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0x111111), 0);

    box_score_status[screen] = lv_label_create(box_score_screens[screen]);
    lv_obj_set_style_text_font(box_score_status[screen],
                               &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(box_score_status[screen],
                                lv_color_hex(0x555555), 0);

    box_score_scroll[screen] = lv_obj_create(box_score_screens[screen]);
    lv_obj_set_size(box_score_scroll[screen], LV_PCT(100), 260);
    lv_obj_set_style_bg_opa(box_score_scroll[screen], LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(box_score_scroll[screen], 0, 0);
    lv_obj_set_style_pad_all(box_score_scroll[screen], 0, 0);
    lv_obj_set_flex_flow(box_score_scroll[screen], LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(box_score_scroll[screen], LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    lv_obj_set_scroll_dir(box_score_scroll[screen], LV_DIR_VER);

    lv_obj_t *away_heading = lv_label_create(box_score_scroll[screen]);
    lv_label_set_text(away_heading, "AWAY");
    lv_obj_set_style_text_font(away_heading, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(away_heading, lv_color_hex(0x111111), 0);

    box_score_away_table[screen] = lv_table_create(box_score_scroll[screen]);
    lv_table_set_col_cnt(box_score_away_table[screen],
                         BOX_SCORE_COLUMN_COUNT);
    lv_table_set_col_width(box_score_away_table[screen], 0, 142);
    for (uint16_t column = 1; column < BOX_SCORE_COLUMN_COUNT; column++) {
        lv_table_set_col_width(box_score_away_table[screen], column, 44);
    }
    lv_obj_set_style_text_font(box_score_away_table[screen],
                               &lv_font_montserrat_14, LV_PART_ITEMS);
    lv_obj_set_style_text_color(box_score_away_table[screen],
                                lv_color_hex(0x111111), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(box_score_away_table[screen],
                              lv_color_white(), LV_PART_ITEMS);
    lv_obj_set_style_border_width(box_score_away_table[screen], 0,
                                  LV_PART_ITEMS);

    lv_obj_t *home_heading = lv_label_create(box_score_scroll[screen]);
    lv_label_set_text(home_heading, "HOME");
    lv_obj_set_style_text_font(home_heading, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(home_heading, lv_color_hex(0x111111), 0);

    box_score_home_table[screen] = lv_table_create(box_score_scroll[screen]);
    lv_table_set_col_cnt(box_score_home_table[screen],
                         BOX_SCORE_COLUMN_COUNT);
    lv_table_set_col_width(box_score_home_table[screen], 0, 142);
    for (uint16_t column = 1; column < BOX_SCORE_COLUMN_COUNT; column++) {
        lv_table_set_col_width(box_score_home_table[screen], column, 44);
    }
    lv_obj_set_style_text_font(box_score_home_table[screen],
                               &lv_font_montserrat_14, LV_PART_ITEMS);
    lv_obj_set_style_text_color(box_score_home_table[screen],
                                lv_color_hex(0x111111), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(box_score_home_table[screen],
                              lv_color_white(), LV_PART_ITEMS);
    lv_obj_set_style_border_width(box_score_home_table[screen], 0,
                                  LV_PART_ITEMS);

    render_box_score(screen);
}

static void scoreboard_apply_live_update(const live_score_update_t *update,
                                         int game_no) {
    box_score_cache_entry_t *cache =
        find_box_score_cache(update->game_id, update->boxscore_available);
    bool box_score_updated = update->boxscore_available && cache;
    if (box_score_updated) {
        cache->away = update->away_box_score;
        cache->home = update->home_box_score;
        cache->available = true;
    }

    lvgl_port_lock(0);

    if (update->has_scores) {
        lv_label_set_text_fmt(away_score_label[game_no], "%d",
                              update->away_score);
        lv_label_set_text_fmt(home_score_label[game_no], "%d",
                              update->home_score);
    }

    if (update->game_finished) {
        lv_label_set_text(status_label[game_no], "FINAL");
    } else if (update->game_started && update->has_clock) {
        if (update->period > 4) {
            lv_label_set_text_fmt(status_label[game_no], "OT - %s",
                                  update->display_clock);
        } else {
            lv_label_set_text_fmt(status_label[game_no], "Q%d - %s",
                                  update->period, update->display_clock);
        }
    }
    if (box_score_updated) render_box_score(game_no);

    lvgl_port_unlock();

    if (update->has_scores && update->game_finished) {
        ESP_LOGI(TAG, "Refreshed game %s screen: %d-%d FINAL",
                 update->game_id, update->away_score, update->home_score);
    } else if (update->has_scores && update->game_started &&
               update->has_clock) {
        ESP_LOGI(TAG, "Refreshed game %s screen: %d-%d Q%d %s",
                 update->game_id, update->away_score, update->home_score,
                 update->period, update->display_clock);
    } else if (box_score_updated) {
        ESP_LOGI(TAG, "Refreshed box score for game %s", update->game_id);
    } else {
        ESP_LOGI(TAG, "Refreshed summary for game %s (scores unchanged)",
                 update->game_id);
    }
}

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

void scoreboard_toggle_box_score(void) {
    if (navigation_queue == NULL) {
        ESP_LOGE(TAG, "Navigation queue has not been initialized");
        return;
    }

    int command = NAVIGATE_TOGGLE_BOX_SCORE;
    if (xQueueSend(navigation_queue, &command, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Ignoring box-score input because the queue is full");
    }
}

void scoreboard_scroll_box_score(int direction) {
    if (navigation_queue == NULL) {
        ESP_LOGE(TAG, "Navigation queue has not been initialized");
        return;
    }

    int command = direction < 0 ? NAVIGATE_SCROLL_UP : NAVIGATE_SCROLL_DOWN;
    if (xQueueSend(navigation_queue, &command, 0) != pdTRUE) {
        ESP_LOGW(TAG, "Ignoring box-score scroll because the queue is full");
    }
}

void scoreboard_ui_init_batch(game_batch_t batch){
    int batch_count = batch.count;
    if (batch_count > MAX_SCREENS){
        batch_count = MAX_SCREENS;
    }

    for (int cache_index = 0; cache_index < MAX_SCREENS; cache_index++) {
        if (box_score_cache[cache_index].game_id[0] == '\0') continue;

        bool game_is_current = false;
        for (int game_index = 0; game_index < batch_count; game_index++) {
            if (batch.games[game_index].gameID &&
                strcmp(box_score_cache[cache_index].game_id,
                       batch.games[game_index].gameID) == 0) {
                game_is_current = true;
                break;
            }
        }
        if (!game_is_current) {
            memset(&box_score_cache[cache_index], 0,
                   sizeof(box_score_cache[cache_index]));
        }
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

    box_score_ui_init(i);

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
    bool game_changed = false;
    if (game.gameID &&
        strcmp(box_score_game_ids[gameNo], game.gameID) != 0) {
        snprintf(box_score_game_ids[gameNo],
                 sizeof(box_score_game_ids[gameNo]), "%s", game.gameID);
        game_changed = true;
    }

    lvgl_port_lock(0);
    if (game_changed) render_box_score(gameNo);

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
    uint32_t selection_generation = 0;
    char published_game_id[ESPN_GAME_ID_SIZE] = {0};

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
        publish_selected_game(&current_batch, current_screen,
                              &selection_generation, published_game_id,
                              false, false);
    }

    bool box_score_mode = false;
    while(1){
        game_batch_t refreshed_batch;
        if (xQueueReceive(game_queue, &refreshed_batch,
                          pdMS_TO_TICKS(100)) == pdTRUE) {
            game_batch_t previous_batch = current_batch;
            ESP_LOGI(TAG, "Refreshing all scoreboard screens from 30-second feed (%d games)",
                     refreshed_batch.count);
            scoreboard_ui_init_batch(refreshed_batch);

            if (refreshed_batch.count > 0 &&
                current_screen >= refreshed_batch.count) {
                current_screen = refreshed_batch.count - 1;
            }

            if (refreshed_batch.count > 0) {
                lvgl_port_lock(0);
                if (box_score_mode) render_box_score(current_screen);
                lv_scr_load(box_score_mode
                                ? box_score_screens[current_screen]
                                : scoreboard_screens[current_screen]);
                lvgl_port_unlock();
            }

            publish_selected_game(&refreshed_batch, current_screen,
                                  &selection_generation, published_game_id,
                                  true, box_score_mode);

            if (refreshed_batch.count > 0) {
                scoreboard_load_logo(away_logo_img[current_screen],
                                     refreshed_batch.games[current_screen].away_team);
                scoreboard_load_logo(home_logo_img[current_screen],
                                     refreshed_batch.games[current_screen].home_team);
            }

            current_batch = refreshed_batch;
            free_game_batch(&previous_batch);
        }

        int command;
        while (xQueueReceive(navigation_queue, &command, 0) == pdTRUE) {
            if (current_batch.count == 0) continue;

            if (command == NAVIGATE_TOGGLE_BOX_SCORE) {
                box_score_mode = !box_score_mode;
                lvgl_port_lock(0);
                if (box_score_mode) render_box_score(current_screen);
                lv_scr_load(box_score_mode
                                ? box_score_screens[current_screen]
                                : scoreboard_screens[current_screen]);
                lvgl_port_unlock();
                publish_selected_game(&current_batch, current_screen,
                                      &selection_generation,
                                      published_game_id, false,
                                      box_score_mode);
                ESP_LOGI(TAG, "Showing %s for game %s",
                         box_score_mode ? "box score" : "scoreboard",
                         current_batch.games[current_screen].gameID);
                continue;
            }

            if (command == NAVIGATE_SCROLL_UP ||
                command == NAVIGATE_SCROLL_DOWN) {
                if (box_score_mode) {
                    lvgl_port_lock(0);
                    lv_obj_scroll_by(box_score_scroll[current_screen], 0,
                                     command == NAVIGATE_SCROLL_UP ? -72 : 72,
                                     LV_ANIM_ON);
                    lvgl_port_unlock();
                }
                continue;
            }

            if (command != NAVIGATE_PREVIOUS &&
                command != NAVIGATE_NEXT) {
                continue;
            }

            current_screen += command;
            if (current_screen < 0) {
                current_screen = current_batch.count - 1;
            } else if (current_screen >= current_batch.count) {
                current_screen = 0;
            }

            lvgl_port_lock(0);
            if (box_score_mode) render_box_score(current_screen);
            lv_scr_load(box_score_mode
                            ? box_score_screens[current_screen]
                            : scoreboard_screens[current_screen]);
            lvgl_port_unlock();
            publish_selected_game(&current_batch, current_screen,
                                  &selection_generation, published_game_id,
                                  false, box_score_mode);
            scoreboard_load_logo(away_logo_img[current_screen],
                                 current_batch.games[current_screen].away_team);
            scoreboard_load_logo(home_logo_img[current_screen],
                                 current_batch.games[current_screen].home_team);
        }

        live_score_update_t live_update;
        while (data_collection_receive_live_update(&live_update, 0)) {
            if (live_update.selection_generation != selection_generation ||
                current_screen >= current_batch.count ||
                !current_batch.games[current_screen].gameID ||
                strcmp(live_update.game_id,
                       current_batch.games[current_screen].gameID) != 0) {
                continue;
            }
            scoreboard_apply_live_update(&live_update, current_screen);
        }
    }
}