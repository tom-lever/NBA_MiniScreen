#include "json_parse.h"
#include "esp_heap_caps.h"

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
        return;
    }

    int noOfGames = cJSON_GetArraySize(events);
    game_stats_t *arrayOfGames = malloc(noOfGames * sizeof(game_stats_t));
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

    for (int i = 0; i < noOfGames; i++){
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