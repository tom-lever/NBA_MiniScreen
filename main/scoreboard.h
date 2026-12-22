#include <string.h>         
#include "lvgl.h"           
#include "esp_lvgl_port.h"   
#include "logos.h"
#include "json_parse.h"

void scoreboard_update(game_stats_t game, int gameNo);

void scoreboard_ui_init(int i, game_batch_t batch);

void games_list_ui_init(void);

void games_list_update(const char **matchup_strings, int count);

//lv_obj_t* scoreboard_get_screen(void);

lv_obj_t* games_list_get_screen(void);

// Test Function
void games_list_load_test_data(void);

void scoreboard_task(void* pVparameters);

bool scoreboard_navigation_init(void);
void scoreboard_navigate(int direction);
void scoreboard_toggle_box_score(void);
void scoreboard_scroll_box_score(int direction);