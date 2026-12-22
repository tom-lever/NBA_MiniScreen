#ifndef JSON_PARSE_H
#define JSON_PARSE_H

#include <stdio.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#include "cJSON.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

#define ESPN_GAME_ID_SIZE 16
#define LIVE_DISPLAY_CLOCK_SIZE 16
#define BOX_SCORE_MAX_PLAYERS_PER_TEAM 20
#define BOX_SCORE_PLAYER_NAME_SIZE 32
#define BOX_SCORE_VALUE_SIZE 8

typedef struct {
    char short_name[BOX_SCORE_PLAYER_NAME_SIZE];
    char minutes[BOX_SCORE_VALUE_SIZE];
    char points[BOX_SCORE_VALUE_SIZE];
    char rebounds[BOX_SCORE_VALUE_SIZE];
    char assists[BOX_SCORE_VALUE_SIZE];
    char steals[BOX_SCORE_VALUE_SIZE];
    char blocks[BOX_SCORE_VALUE_SIZE];
    bool did_not_play;
} box_score_player_t;

typedef struct {
    char abbreviation[5];
    uint8_t player_count;
    box_score_player_t players[BOX_SCORE_MAX_PLAYERS_PER_TEAM];
} box_score_team_t;

typedef struct {
    const char *home_team;
    int home_score;
    const char *home_record;
    const char *away_team;
    int away_score;
    const char *away_record;
    char start_date[11];
    char start_time[16];
    bool gameStarted;
    bool gameFinished;
    bool gameDay;
    char *displayClock;
    int period;
    const char *gameID;
    const char *venue;
} game_stats_t;

typedef struct {
    char game_id[ESPN_GAME_ID_SIZE];
    uint32_t selection_generation;
    int home_score;
    int away_score;
    int period;
    char display_clock[LIVE_DISPLAY_CLOCK_SIZE];
    bool has_scores;
    bool has_clock;
    bool game_started;
    bool game_finished;
    bool boxscore_available;
    box_score_team_t away_box_score;
    box_score_team_t home_box_score;
} live_score_update_t;

typedef struct {
    game_stats_t *games;
    int count;
} game_batch_t;

extern QueueHandle_t game_queue;

void parse_content(char *response_buffer);
bool parse_summary_content(const char *response_buffer,
                           const char *expected_game_id,
                           live_score_update_t *update);
void init_json_parser();

#endif