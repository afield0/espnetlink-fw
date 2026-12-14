#pragma once
#include "gps.h"
#include "cJSON.h"

// Only the webhook poster owns the offline buffer.
void trail_observe(const gps_fix_snapshot_t *fix, bool failed);
void trail_sample(void);
void trail_checkpoint(void);
void trail_attach(cJSON *root);
void trail_finish(bool success);
