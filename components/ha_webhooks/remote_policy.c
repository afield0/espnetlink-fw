#include "remote_policy.h"

bool remote_valid(const remote_policy_t *p)
{
    const uint32_t *v = p->v;
    return v[RC_BUDGET] >= 1 && v[RC_BUDGET] <= 30 &&
           v[RC_FIRST] >= 5 && v[RC_FIRST] <= v[RC_CAP] && v[RC_CAP] <= 1440 &&
           v[RC_BASE] <= RC_ARMED && v[RC_SLEEP] <= 1 && v[RC_BUMP] <= 1 &&
           v[RC_MG] >= 4 && v[RC_MG] <= 995 &&
           v[RC_QUIET_MIN] >= 1 && v[RC_QUIET_MIN] <= 120 &&
           v[RC_PARK_MIN] >= 5 && v[RC_PARK_MIN] <= 1440 &&
           v[RC_MOVING] <= 3600 && v[RC_MOVING] >= v[RC_MED_TIME] &&
           v[RC_MED_TIME] >= v[RC_HIGH_TIME] && v[RC_HIGH_TIME] >= 5 &&
           v[RC_METRIC] <= 1 && v[RC_MED_SPEED] >= (v[RC_METRIC] ? 5 : 4) &&
           v[RC_MED_SPEED] <= 500 && v[RC_HIGH_SPEED] > v[RC_MED_SPEED] &&
           v[RC_HIGH_SPEED] <= 600 && v[RC_HOLD] <= 1 &&
           ((v[RC_TEMP] == 0 && v[RC_UNTIL] == 0) ||
            ((v[RC_TEMP] == RC_RECOVERY || v[RC_TEMP] == RC_MAINTENANCE) &&
             v[RC_UNTIL] != 0));
}

// Strict decimal grammar. Unknown fields, signs, overflows and partial updates fail closed.
bool remote_parse(const char *data, size_t len, uint32_t current,
                  uint32_t utc, remote_policy_t *out)
{
    remote_policy_t p = {0};
    size_t pos = 0;
    for (unsigned i = 0; i < RC_COUNT; ++i)
    {
        if (i && (pos >= len || data[pos++] != ',')) return false;
        size_t begin = pos;
        while (pos < len && data[pos] >= '0' && data[pos] <= '9')
        {
            uint32_t d = data[pos++] - '0';
            if (p.v[i] > (UINT32_MAX - d) / 10) return false;
            p.v[i] = p.v[i] * 10 + d;
        }
        if (begin == pos || (data[begin] == '0' && pos > begin + 1)) return false;
    }
    if (pos != len || !remote_valid(&p) || p.v[RC_REV] <= current) return false;
    uint32_t until = p.v[RC_UNTIL];
    if (until && (until <= utc || until - utc > 86400)) return false;
    *out = p;
    return true;
}

track_config_t remote_effective(const remote_policy_t *p, track_config_t c)
{
    const uint32_t *v = p->v;
    c.budget_s = v[RC_BUDGET] * 60;
    c.retry_s = v[RC_FIRST] * 60;
    c.retry_cap_s = v[RC_CAP] * 60;
    c.deep_sleep = v[RC_SLEEP];
    c.bump = v[RC_BUMP];
    c.threshold_mg = v[RC_MG];
    c.quiet_s = v[RC_QUIET_MIN] * 60;
    c.parked_s = v[RC_PARK_MIN] * 60;
    c.moving_s = v[RC_MOVING];
    c.medium_s = v[RC_MED_TIME];
    c.high_s = v[RC_HIGH_TIME];
    double scale = v[RC_METRIC] ? 1.609344 : 1;
    c.medium_mph = v[RC_MED_SPEED] / scale;
    c.high_mph = v[RC_HIGH_SPEED] / scale;
    if (v[RC_TEMP])
    {
        bool recovery = v[RC_TEMP] == RC_RECOVERY;
        c.deep_sleep = false;
        c.parked_s = recovery ? 30 : 60;
        c.moving_s = c.medium_s = c.high_s = recovery ? 30 : 60;
    }
    return c;
}
