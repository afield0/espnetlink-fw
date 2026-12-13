#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <time.h>

#define TRAIL_SIZE 32
typedef struct { uint32_t utc; int32_t lat_e6, lon_e6; } trail_fix_t;
typedef struct { trail_fix_t points[TRAIL_SIZE]; unsigned count; } trail_t;

uint32_t trail_utc(const struct tm *t);
void trail_append(trail_t *trail, trail_fix_t fix, bool final);
