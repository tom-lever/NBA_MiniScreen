#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include <time.h>
#include "json_parse.h"

typedef struct {
    char game_id[ESPN_GAME_ID_SIZE];
    uint32_t selection_generation;
    bool in_progress;
    bool request_summary;
} selected_game_request_t;

bool data_collection_init(void);
void data_collection_set_selected_game(const game_stats_t *game,
                                       uint32_t selection_generation,
                                       bool request_summary);
bool data_collection_receive_selected_game(selected_game_request_t *request,
                                           TickType_t timeout);
void fetch_daily_games(void);
bool data_collection_fetch_live_game_summary(
    const char *game_id, live_score_update_t *update);
void data_collection_publish_live_update(const live_score_update_t *update);
bool data_collection_receive_live_update(live_score_update_t *update,
                                         TickType_t timeout);

void sync_time(void);