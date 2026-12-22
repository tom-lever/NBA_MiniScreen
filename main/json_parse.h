#ifndef JSON_PARSE_H
#define JSON_PARSE_H

#include <stdio.h>
#include <stdbool.h>
#include <time.h>

#include "cJSON.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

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
    game_stats_t *games;
    int count;
} game_batch_t;

extern QueueHandle_t game_queue;

void parse_content(char *response_buffer);
void init_json_parser();

#endif