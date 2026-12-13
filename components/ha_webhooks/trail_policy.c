#include "trail_policy.h"
#include <string.h>

// RMC supplies UTC even before the cellular clock is available. Avoid local TZ.
uint32_t trail_utc(const struct tm *t)
{
    static const int days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    int y = t->tm_year, m = t->tm_mon;
    if (y < 120 || y > 199 || m < 0 || m > 11 || t->tm_mday < 1 ||
        t->tm_mday > days[m] + (m == 1 && y % 4 == 0) ||
        (unsigned)t->tm_hour >= 24 || (unsigned)t->tm_min >= 60 ||
        (unsigned)t->tm_sec >= 60) return 0;
    unsigned d = (y - 70) * 365 + (y - 69) / 4 + t->tm_mday - 1;
    for (int i = 0; i < m; ++i) d += days[i] + (i == 1 && y % 4 == 0);
    return d * 86400u + t->tm_hour * 3600 + t->tm_min * 60 + t->tm_sec;
}

void trail_append(trail_t *trail, trail_fix_t fix, bool final)
{
    if (!fix.utc) return;
    if (trail->count)
    {
        uint32_t last = trail->points[trail->count - 1].utc;
        if (fix.utc <= last || (!final && fix.utc - last < 60)) return;
    }
    if (trail->count == TRAIL_SIZE)
    {
        memmove(trail->points, trail->points + 1, (TRAIL_SIZE - 1) * sizeof(fix));
        --trail->count;
    }
    trail->points[trail->count++] = fix;
}
