#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum { TRACK_BOOT, TRACK_TIMER, TRACK_BUMP } track_wake_t;
typedef enum { PARKED, STOPPING, MOVING, DRIVING, HIGH_SPEED } track_band_t;

typedef struct {
    bool enabled, deep_sleep, bump, immediate, metric;
    unsigned quiet_s, parked_s, threshold_mg;
    unsigned budget_s, retry_s, retry_cap_s;
    unsigned moving_s, medium_s, high_s;
    double medium_mph, high_mph;
} track_config_t;

typedef struct {
    track_wake_t wake;
    track_band_t band;
    unsigned quiet_until, last_attempt, retry_at, failures;
    unsigned interval, next_report, last_sample;
    bool moved_since_wake, previous_fast, sent, needs_fix, parked_delivered, motion;
} track_policy_t;

track_wake_t track_wake(bool bump, bool timer);
unsigned track_deadline(bool timer, unsigned now, unsigned last_post, unsigned period);
uint8_t track_threshold(unsigned mg);
unsigned track_retry(const track_config_t *c, unsigned misses);
bool track_timeout(const track_policy_t *s, const track_config_t *c, unsigned now, bool held);
bool track_valid(const track_config_t *config);
void track_init(track_policy_t *state, const track_config_t *config,
                track_wake_t wake, unsigned now);
bool track_tick(track_policy_t *state, const track_config_t *config, unsigned now,
                bool active, bool fresh, unsigned sample_ms, double mph);
void track_result(track_policy_t *state, unsigned now, bool success, bool sent_fix);
bool track_can_sleep(const track_policy_t *state, const track_config_t *config,
                     bool fresh, bool held);
