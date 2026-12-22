#include "json_parse.h"
#include "esp_heap_caps.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

static const char *TAG = "JSON_PARSE";

QueueHandle_t game_queue;

// Custom allocation wrappers for cJSON
void* cjson_psram_malloc(size_t size) {
    return heap_caps_malloc(size, MALLOC_CAP_SPIRAM);
}

void cjson_psram_free(void* ptr) {
    heap_caps_free(ptr);
}

void init_json_parser() {
    // Force cJSON to use PSRAM hooks globally
    cJSON_Hooks hooks = {
        .malloc_fn = cjson_psram_malloc,
        .free_fn = cjson_psram_free
    };
    cJSON_InitHooks(&hooks);
    game_queue = xQueueCreate(2, sizeof(game_batch_t));
}

long date_to_int(const char *date_str) {
    int year, month, day;

    if (sscanf(date_str, "%d-%d-%d", &year, &month, &day) == 3) {
        return (year * 10000) + (month * 100) + day;
    }
    return -1; // Return error if parsing fails 
}

void get_current_date(char *out, size_t out_size) {
    time_t aest_time = time(NULL) + 10 * 60 * 60;
    struct tm aest_date;
    gmtime_r(&aest_time, &aest_date);
    strftime(out, out_size, "%Y-%m-%d", &aest_date);
}

static bool is_leap_year(int year) {
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

static void increment_date(int *year, int *month, int *day) {
    static const int days_in_month[] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };
    int max_day = days_in_month[*month - 1];
    if (*month == 2 && is_leap_year(*year)) max_day++;

    if (++*day > max_day) {
        *day = 1;
        if (++*month > 12) {
            *month = 1;
            ++*year;
        }
    }
}

void split_datetime(const char *datetime_str, char *date_out, char *time_out) {
    int year, month, day, hour, minute;

    if (sscanf(datetime_str, "%d-%d-%dT%d:%d",
               &year, &month, &day, &hour, &minute) != 5) {
        date_out[0] = '\0';
        time_out[0] = '\0';
        return;
    }

    // ESPN supplies UTC dates; convert the date and time to fixed UTC+10 AEST.
    hour += 10;
    if (hour >= 24) {
        hour -= 24;
        increment_date(&year, &month, &day);
    }
    snprintf(date_out, 11, "%04d-%02d-%02d", year, month, day);

    const char *period = hour >= 12 ? "PM" : "AM";
    int display_hour = hour % 12;
    if (display_hour == 0) display_hour = 12;
    snprintf(time_out, 16, "%d:%02d %s AEST", display_hour, minute, period);
}

void parse_content(char *response_buffer){
    cJSON *root = cJSON_Parse(response_buffer);
    if(root == NULL){
        const char *error_ptr = cJSON_GetErrorPtr();
        if (error_ptr != NULL){
            int offset = error_ptr - response_buffer;
            int start = (offset > 80) ? offset - 80 : 0;
            ESP_LOGE(TAG, "Parse failed at offset %d", offset);
            ESP_LOGE(TAG, "Context before+after: %.160s", response_buffer + start);
        }
        cJSON_Delete(root);
        return;
    }

    /*cJSON *day = cJSON_GetObjectItem(root, "day");
    cJSON *date = cJSON_GetObjectItem(day, "date");
    ESP_LOGI(TAG, "Date: %s\n", date->valuestring);*/

    cJSON *events = cJSON_GetObjectItem(root, "events");
    if (!cJSON_IsArray(events)) {
        ESP_LOGE(TAG, "Data not an array\n");
        cJSON_Delete(root);
        return;
    }

    int noOfGames = cJSON_GetArraySize(events);
    game_stats_t *arrayOfGames = noOfGames > 0
                                     ? malloc(noOfGames * sizeof(game_stats_t))
                                     : NULL;
    if (noOfGames > 0 && !arrayOfGames) {
        ESP_LOGE(TAG, "Could not allocate game batch");
        cJSON_Delete(root);
        return;
    }
    int counter = 0;

    cJSON *event = NULL;
    cJSON_ArrayForEach(event, events){
        cJSON *name = cJSON_GetObjectItem(event, "name");
        cJSON *shortName = cJSON_GetObjectItem(event, "shortName");
        ESP_LOGI(TAG, "Game: %s | Short Name: %s\n", name->valuestring, shortName->valuestring);

        cJSON *competitions = cJSON_GetObjectItem(event, "competitions");
        cJSON *competition = cJSON_GetArrayItem(competitions, 0);
        if (!competition) continue;

        cJSON *id = cJSON_GetObjectItem(competition, "id");
        cJSON *date = cJSON_GetObjectItem(competition, "date");

        cJSON *venue = cJSON_GetObjectItem(competition, "venue");
        cJSON *venueName = cJSON_GetObjectItem(venue, "fullName");

        cJSON *competitors = cJSON_GetObjectItem(competition, "competitors");
        if (!cJSON_IsArray(competitors)) continue;

        const char *home_name = "N/A", *away_name = "N/A";
        const char *home_score = "0", *away_score = "0";
        const char *home_abbr = "N/A", *away_abbr = "N/A";

        cJSON *competitor = NULL;
        cJSON_ArrayForEach(competitor, competitors) {
            cJSON *homeAway = cJSON_GetObjectItem(competitor, "homeAway");
            cJSON *score    = cJSON_GetObjectItem(competitor, "score");
            cJSON *team     = cJSON_GetObjectItem(competitor, "team");
            if (!homeAway || !team) continue;

            cJSON *displayName = cJSON_GetObjectItem(team, "displayName");
            cJSON *abbreviation = cJSON_GetObjectItem(team, "abbreviation");

            if (strcmp(homeAway->valuestring, "home") == 0) {
                home_name  = displayName ? displayName->valuestring : "N/A";
                home_abbr  = abbreviation ? abbreviation->valuestring : "N/A";
                home_score = score ? score->valuestring : "0";
            } else if (strcmp(homeAway->valuestring, "away") == 0) {
                away_name  = displayName ? displayName->valuestring : "N/A";
                away_abbr  = abbreviation ? abbreviation->valuestring : "N/A";
                away_score = score ? score->valuestring : "0";
            }
        }
        cJSON *status = cJSON_GetObjectItem(competition, "status");
        cJSON *displayClock = cJSON_GetObjectItem(status, "displayClock");
        cJSON *period = cJSON_GetObjectItem(status, "period");
        cJSON *statusType = cJSON_GetObjectItem(status, "type");
        cJSON *statusState = cJSON_GetObjectItem(statusType, "state");
        cJSON *statusCompleted = cJSON_GetObjectItem(statusType, "completed");

        arrayOfGames[counter].displayClock =
            strdup(displayClock && displayClock->valuestring ? displayClock->valuestring : "0:00");
        arrayOfGames[counter].period = period ? period->valueint : 0;

        split_datetime(date->valuestring, arrayOfGames[counter].start_date, arrayOfGames[counter].start_time);

        bool completed = cJSON_IsTrue(statusCompleted);
        bool underway = statusState && statusState->valuestring &&
                        strcmp(statusState->valuestring, "in") == 0;

        arrayOfGames[counter].gameFinished = completed;
        arrayOfGames[counter].gameStarted = underway;
        char current_date[11];
        get_current_date(current_date, sizeof(current_date));
        arrayOfGames[counter].gameDay =
            date_to_int(arrayOfGames[counter].start_date) == date_to_int(current_date);

        arrayOfGames[counter].home_team = strdup(home_abbr);
        arrayOfGames[counter].away_team = strdup(away_abbr);
        arrayOfGames[counter].home_score = atoi(home_score);
        arrayOfGames[counter].away_score = atoi(away_score);
        arrayOfGames[counter].gameID = strdup(id->valuestring);
        arrayOfGames[counter].venue = strdup(venueName->valuestring);
        counter++;
    }
    cJSON_Delete(root);

    for (int i = 0; i < counter; i++){
        ESP_LOGI(TAG, "%s: %d | ", arrayOfGames[i].home_team, arrayOfGames[i].home_score);
        ESP_LOGI(TAG, "%s: %d \n", arrayOfGames[i].away_team, arrayOfGames[i].away_score);
        ESP_LOGI(TAG, "Game ID: %s, Start Time: %s, Start Date: %s, Period: %d, Display Clock: %s",
                 arrayOfGames[i].gameID, arrayOfGames[i].start_time,
                 arrayOfGames[i].start_date, arrayOfGames[i].period,
                 arrayOfGames[i].displayClock);
    }

    game_batch_t batch = { .games = arrayOfGames, .count = counter };
    xQueueSend(game_queue, &batch, portMAX_DELAY);
}

static const char *get_json_string(cJSON *object, const char *key) {
    cJSON *value = cJSON_GetObjectItem(object, key);
    return cJSON_IsString(value) ? value->valuestring : NULL;
}

static bool parse_nonnegative_integer(cJSON *value, int *result) {
    if (cJSON_IsNumber(value)) {
        if (value->valuedouble < 0 || value->valuedouble > INT_MAX ||
            value->valuedouble != (double)(int)value->valuedouble) {
            return false;
        }
        *result = (int)value->valuedouble;
        return true;
    }

    if (!cJSON_IsString(value) || !value->valuestring ||
        value->valuestring[0] == '\0') {
        return false;
    }

    errno = 0;
    char *end = NULL;
    long parsed = strtol(value->valuestring, &end, 10);
    if (errno == ERANGE || end == value->valuestring || *end != '\0' ||
        parsed < 0 || parsed > INT_MAX) {
        return false;
    }

    *result = (int)parsed;
    return true;
}

static bool copy_clock_value(const char *clock, int period,
                             live_score_update_t *update) {
    if (!clock || clock[0] == '\0' || period <= 0 ||
        strlen(clock) >= sizeof(update->display_clock)) {
        return false;
    }

    strcpy(update->display_clock, clock);
    update->period = period;
    update->has_clock = true;
    return true;
}

static void parse_summary_clock(cJSON *competition, cJSON *root,
                                live_score_update_t *update) {
    cJSON *status = cJSON_GetObjectItem(competition, "status");
    cJSON *status_period = cJSON_GetObjectItem(status, "period");
    int period;

    if (parse_nonnegative_integer(status_period, &period) &&
        copy_clock_value(get_json_string(status, "displayClock"),
                         period, update)) {
        return;
    }

    cJSON *plays = cJSON_GetObjectItem(root, "plays");
    if (!cJSON_IsArray(plays)) return;

    cJSON *play = NULL;
    cJSON_ArrayForEach(play, plays) {
        cJSON *play_period = cJSON_GetObjectItem(play, "period");
        cJSON *play_clock = cJSON_GetObjectItem(play, "clock");
        int play_period_number;
        const char *clock = get_json_string(play_clock, "displayValue");
        cJSON *play_period_number_json =
            cJSON_GetObjectItem(play_period, "number");
        if (parse_nonnegative_integer(play_period_number_json,
                                      &play_period_number)) {
            copy_clock_value(clock, play_period_number, update);
        }
    }
}

static int find_stat_index(cJSON *keys, const char *name) {
    if (!cJSON_IsArray(keys)) return -1;

    int index = 0;
    cJSON *key = NULL;
    cJSON_ArrayForEach(key, keys) {
        if (cJSON_IsString(key) && key->valuestring &&
            strcmp(key->valuestring, name) == 0) {
            return index;
        }
        index++;
    }
    return -1;
}

static void copy_json_value(cJSON *value, char *destination,
                            size_t destination_size) {
    if (cJSON_IsString(value) && value->valuestring &&
        value->valuestring[0] != '\0') {
        snprintf(destination, destination_size, "%s", value->valuestring);
    } else if (cJSON_IsNumber(value)) {
        snprintf(destination, destination_size, "%g", value->valuedouble);
    } else {
        snprintf(destination, destination_size, "-");
    }
}

static void copy_player_stat(cJSON *keys, cJSON *stats, const char *key,
                             char destination[BOX_SCORE_VALUE_SIZE]) {
    int stat_index = find_stat_index(keys, key);
    cJSON *value = stat_index >= 0 && cJSON_IsArray(stats)
                       ? cJSON_GetArrayItem(stats, stat_index)
                       : NULL;
    copy_json_value(value, destination, BOX_SCORE_VALUE_SIZE);
}

static bool parse_box_score_team(cJSON *team_data, const char *team_id,
                                 box_score_team_t *team) {
    cJSON *team_json = cJSON_GetObjectItem(team_data, "team");
    const char *data_team_id = get_json_string(team_json, "id");
    if (!data_team_id || strcmp(data_team_id, team_id) != 0) return false;

    const char *abbreviation = get_json_string(team_json, "abbreviation");
    if (abbreviation) {
        snprintf(team->abbreviation, sizeof(team->abbreviation), "%s",
                 abbreviation);
    }

    cJSON *statistics = cJSON_GetObjectItem(team_data, "statistics");
    cJSON *statistic = NULL;
    cJSON_ArrayForEach(statistic, statistics) {
        cJSON *keys = cJSON_GetObjectItem(statistic, "keys");
        cJSON *athletes = cJSON_GetObjectItem(statistic, "athletes");
        if (!cJSON_IsArray(athletes)) continue;

        cJSON *athlete_entry = NULL;
        cJSON_ArrayForEach(athlete_entry, athletes) {
            if (team->player_count == BOX_SCORE_MAX_PLAYERS_PER_TEAM) {
                ESP_LOGW(TAG, "Box score for %s exceeds supported player count",
                         team->abbreviation);
                break;
            }

            box_score_player_t *player =
                &team->players[team->player_count++];
            cJSON *athlete = cJSON_GetObjectItem(athlete_entry, "athlete");
            const char *short_name = get_json_string(athlete, "shortName");
            if (!short_name) {
                short_name = get_json_string(athlete, "displayName");
            }
            snprintf(player->short_name, sizeof(player->short_name), "%s",
                     short_name ? short_name : "Unknown");

            player->did_not_play =
                cJSON_IsTrue(cJSON_GetObjectItem(athlete_entry,
                                                  "didNotPlay"));
            if (player->did_not_play) {
                snprintf(player->minutes, sizeof(player->minutes), "DNP");
                snprintf(player->points, sizeof(player->points), "-");
                snprintf(player->rebounds, sizeof(player->rebounds), "-");
                snprintf(player->assists, sizeof(player->assists), "-");
                snprintf(player->steals, sizeof(player->steals), "-");
                snprintf(player->blocks, sizeof(player->blocks), "-");
                continue;
            }

            cJSON *stats = cJSON_GetObjectItem(athlete_entry, "stats");
            copy_player_stat(keys, stats, "minutes", player->minutes);
            copy_player_stat(keys, stats, "points", player->points);
            copy_player_stat(keys, stats, "rebounds", player->rebounds);
            copy_player_stat(keys, stats, "assists", player->assists);
            copy_player_stat(keys, stats, "steals", player->steals);
            copy_player_stat(keys, stats, "blocks", player->blocks);
        }
        return true;
    }

    return false;
}

static void parse_box_score(cJSON *root, const char *home_team_id,
                            const char *away_team_id,
                            live_score_update_t *update) {
    cJSON *boxscore = cJSON_GetObjectItem(root, "boxscore");
    cJSON *teams = cJSON_GetObjectItem(boxscore, "players");
    if (!cJSON_IsArray(teams)) return;

    bool found_home = false;
    bool found_away = false;
    cJSON *team_data = NULL;
    cJSON_ArrayForEach(team_data, teams) {
        if (home_team_id) {
            found_home |= parse_box_score_team(team_data, home_team_id,
                                               &update->home_box_score);
        }
        if (away_team_id) {
            found_away |= parse_box_score_team(team_data, away_team_id,
                                               &update->away_box_score);
        }
    }

    update->boxscore_available = found_home && found_away;
    if (!update->boxscore_available) {
        ESP_LOGW(TAG, "Summary response did not contain both team box scores");
    }
}

bool parse_summary_content(const char *response_buffer,
                           const char *expected_game_id,
                           live_score_update_t *update) {
    if (!response_buffer || !expected_game_id || !update) {
        ESP_LOGE(TAG, "Invalid argument while parsing summary response");
        return false;
    }

    size_t game_id_length = strlen(expected_game_id);
    if (game_id_length == 0 || game_id_length >= ESPN_GAME_ID_SIZE) {
        ESP_LOGE(TAG, "Invalid ESPN game ID in summary request");
        return false;
    }

    cJSON *root = cJSON_Parse(response_buffer);
    if (!root) {
        ESP_LOGE(TAG, "Could not parse ESPN summary response");
        return false;
    }

    bool parsed = false;
    live_score_update_t result = {0};
    memcpy(result.game_id, expected_game_id, game_id_length + 1);

    cJSON *header = cJSON_GetObjectItem(root, "header");
    cJSON *competitions = cJSON_GetObjectItem(header, "competitions");
    if (!cJSON_IsArray(competitions)) {
        ESP_LOGW(TAG, "Summary response has no competition header");
        goto cleanup;
    }

    cJSON *competition = NULL;
    cJSON *candidate = NULL;
    cJSON_ArrayForEach(candidate, competitions) {
        const char *candidate_id = get_json_string(candidate, "id");
        if (candidate_id && strcmp(candidate_id, expected_game_id) == 0) {
            competition = candidate;
            break;
        }
    }

    if (!competition) {
        ESP_LOGW(TAG, "Summary response did not contain game %s",
                 expected_game_id);
        goto cleanup;
    }

    cJSON *competitors = cJSON_GetObjectItem(competition, "competitors");
    if (!cJSON_IsArray(competitors)) {
        ESP_LOGW(TAG, "Summary response has no competitors for %s",
                 expected_game_id);
        goto cleanup;
    }

    cJSON *competitor = NULL;
    bool found_home = false;
    bool found_away = false;
    bool found_home_score = false;
    bool found_away_score = false;
    const char *home_team_id = NULL;
    const char *away_team_id = NULL;
    cJSON_ArrayForEach(competitor, competitors) {
        const char *home_away = get_json_string(competitor, "homeAway");
        cJSON *score = cJSON_GetObjectItem(competitor, "score");
        int parsed_score;

        if (home_away && strcmp(home_away, "home") == 0) {
            cJSON *team = cJSON_GetObjectItem(competitor, "team");
            home_team_id = get_json_string(team, "id");
            found_home = true;
            if (parse_nonnegative_integer(score, &parsed_score)) {
                result.home_score = parsed_score;
                found_home_score = true;
            }
        } else if (home_away && strcmp(home_away, "away") == 0) {
            cJSON *team = cJSON_GetObjectItem(competitor, "team");
            away_team_id = get_json_string(team, "id");
            found_away = true;
            if (parse_nonnegative_integer(score, &parsed_score)) {
                result.away_score = parsed_score;
                found_away_score = true;
            }
        }
    }
    if (!found_home || !found_away) {
        ESP_LOGW(TAG, "Summary response has incomplete scores for %s",
                 expected_game_id);
        goto cleanup;
    }
    result.has_scores = found_home_score && found_away_score;
    if (!result.has_scores) {
        ESP_LOGI(TAG, "Summary response has no final scores yet for %s",
                 expected_game_id);
    }

    cJSON *status = cJSON_GetObjectItem(competition, "status");
    cJSON *status_type = cJSON_GetObjectItem(status, "type");
    const char *state = get_json_string(status_type, "state");
    if (!state) {
        ESP_LOGW(TAG, "Summary response has no game state for %s",
                 expected_game_id);
        goto cleanup;
    }

    cJSON *completed = cJSON_GetObjectItem(status_type, "completed");
    result.game_started = strcmp(state, "in") == 0;
    result.game_finished = cJSON_IsTrue(completed) ||
                           strcmp(state, "post") == 0;
    parse_summary_clock(competition, root, &result);
    parse_box_score(root, home_team_id, away_team_id, &result);
    *update = result;
    parsed = true;

cleanup:
    cJSON_Delete(root);
    return parsed;
}