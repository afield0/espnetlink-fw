#pragma once
#include "cJSON.h"
#include "esp_err.h"
#include "gps.h"
#include "tracking_policy.h"

esp_err_t tracking_register(void);
bool tracking_enabled(void);
bool tracking_tick(void);
void tracking_result(bool success, bool sent_fix);
bool tracking_fresh(const gps_fix_snapshot_t *fix);
void tracking_status(cJSON *obj, bool diagnostics);
bool tracking_hold(bool enabled);
