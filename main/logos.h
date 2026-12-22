#ifndef LOGOS_H
#define LOGOS_H

#include "lvgl.h"
#include "json_parse.h"

const lv_img_dsc_t *get_logo(const char *abbreviation);
const lv_img_dsc_t *download_logo(const char *abbreviation);
void preload_today_logos(game_batch_t batch);

#endif
