#pragma once

#include "tracking_policy.h"
#include <stddef.h>

// ET3 fixed-position unsigned fields. Times are seconds unless indicated.
enum {
    RC_REV, RC_BASE, RC_SLEEP, RC_BUMP, RC_MG, RC_QUIET_MIN, RC_PARK_MIN,
    RC_MOVING, RC_MED_SPEED, RC_MED_TIME, RC_HIGH_SPEED, RC_HIGH_TIME,
    RC_TEMP, RC_UNTIL, RC_HOLD, RC_METRIC,
    RC_BUDGET, RC_FIRST, RC_CAP, RC_COUNT
};
enum { RC_CUSTOM, RC_NORMAL, RC_SAVER, RC_ARMED, RC_RECOVERY, RC_MAINTENANCE };
typedef struct { uint32_t v[RC_COUNT]; } remote_policy_t;

bool remote_valid(const remote_policy_t *p);
bool remote_parse(const char *data, size_t len, uint32_t current,
                  uint32_t utc, remote_policy_t *out);
track_config_t remote_effective(const remote_policy_t *p, track_config_t local);
