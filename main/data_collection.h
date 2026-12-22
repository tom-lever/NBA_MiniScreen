#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include <time.h>
#include "json_parse.h"

void fetch_daily_games(void);

void sync_time(void);