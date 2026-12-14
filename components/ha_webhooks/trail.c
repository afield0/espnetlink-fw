#include "trail.h"
#include "trail_policy.h"
#include "esp_attr.h"
#include <math.h>

static RTC_DATA_ATTR trail_t history;
static trail_fix_t latest;
static bool attached;

void trail_observe(const gps_fix_snapshot_t *fix, bool failed)
{
    if (!fix || !(fabs(fix->lat) <= 90 && fabs(fix->lon) <= 180)) return;
    uint32_t utc = trail_utc(&fix->rmc_utc);
    if (!utc) return;
    latest = (trail_fix_t){utc, lround(fix->lat * 1e6), lround(fix->lon * 1e6)};
    if (failed) trail_sample();
}

void trail_sample(void) { trail_append(&history, latest, false); }
void trail_checkpoint(void) { trail_append(&history, latest, true); }

void trail_attach(cJSON *root)
{
    attached = false;
    if (!history.count) return;
    cJSON *rows = cJSON_CreateArray();
    if (!rows) return;
    for (unsigned i = 0; i < history.count; ++i)
    {
        trail_fix_t f = history.points[i];
        double values[] = {f.utc, f.lat_e6, f.lon_e6};
        cJSON *row = cJSON_CreateDoubleArray(values, 3);
        if (!row || cJSON_GetArraySize(row) != 3 || !cJSON_AddItemToArray(rows, row))
        {
            cJSON_Delete(row);
            cJSON_Delete(rows);
            return;
        }
    }
    attached = cJSON_AddItemToObject(root, "trail", rows);
    if (!attached) cJSON_Delete(rows);
}

void trail_finish(bool success)
{
    if (success && attached) history.count = 0;
    if (!success) trail_sample();
    attached = false;
}
