#include "tracking.h"
#include "remote.h"
#include "trail.h"
#include "ha_webhooks.h"
#include "imu_manager.h"
#include "settings_manager.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "esp_sleep.h"
#include "freertos/FreeRTOS.h"
#include <stdio.h>
#include <string.h>

static const settings_field_t fields[] = {
    SETTINGS_BOOL("enabled", false),
    SETTINGS_STR("remote_public_key", 130, ""),
    SETTINGS_BOOL("automatic_sleep", true),
    SETTINGS_INT("stationary_minutes", 1, 120, 5),
    SETTINGS_INT("parked_minutes", 5, 1440, 30),
    SETTINGS_INT("offline_minutes", 1, 30, 2),
    SETTINGS_INT("first_retry_minutes", 5, 1440, 15),
    SETTINGS_INT("max_retry_minutes", 5, 1440, 120),
    SETTINGS_BOOL("wake_on_bump", true),
    SETTINGS_INT("bump_mg", 4, 995, 50),
    SETTINGS_BOOL("immediate_bump_report", true),
    SETTINGS_STR_ENUM("speed_units", "mph,km/h", "mph"),
    SETTINGS_INT("moving_seconds", 5, 3600, 60),
    SETTINGS_INT("medium_speed", 4, 500, 15),
    SETTINGS_INT("medium_seconds", 5, 3600, 30),
    SETTINGS_INT("high_speed", 5, 600, 45),
    SETTINGS_INT("high_seconds", 5, 3600, 15),
};

static track_config_t config;
static track_policy_t state;
static ha_sleep_fn sleep_request;
static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static unsigned hold_until;
static unsigned sleep_retry;
static bool sleeping;
// Distinguish our own scheduled heartbeat from a console timer wake.
static RTC_DATA_ATTR unsigned scheduled_period;
static RTC_DATA_ATTR unsigned missed_wakes;
static bool scheduled_wake;
static bool fresh;
static double speed;

static unsigned seconds(void)
{
    return esp_timer_get_time() / 1000000;
}

static track_config_t parse(const cJSON *doc)
{
    bool metric = strcmp(cJSON_GetObjectItemCaseSensitive(doc, "speed_units")->valuestring,
                         "km/h") == 0;
    double scale = metric ? 1.609344 : 1.0;
#define FIELD(key) cJSON_GetObjectItemCaseSensitive(doc, key)
    track_config_t c = {
        .enabled = cJSON_IsTrue(FIELD("enabled")),
        .deep_sleep = cJSON_IsTrue(FIELD("automatic_sleep")),
        .quiet_s = FIELD("stationary_minutes")->valueint * 60,
        .parked_s = FIELD("parked_minutes")->valueint * 60,
        .budget_s = FIELD("offline_minutes")->valueint * 60,
        .retry_s = FIELD("first_retry_minutes")->valueint * 60,
        .retry_cap_s = FIELD("max_retry_minutes")->valueint * 60,
        .bump = cJSON_IsTrue(FIELD("wake_on_bump")),
        .threshold_mg = FIELD("bump_mg")->valueint,
        .immediate = cJSON_IsTrue(FIELD("immediate_bump_report")),
        .metric = metric,
        .moving_s = FIELD("moving_seconds")->valueint,
        .medium_s = FIELD("medium_seconds")->valueint,
        .high_s = FIELD("high_seconds")->valueint,
        .medium_mph = FIELD("medium_speed")->valueint / scale,
        .high_mph = FIELD("high_speed")->valueint / scale,
    };
#undef FIELD
    return c;
}

static esp_err_t validate(const cJSON *doc, char *err, size_t len)
{
    track_config_t c = parse(doc);
    if (!remote_key_format(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "remote_public_key"))))
    {
        if (err && len) snprintf(err, len, "Use the 130-character lowercase HA public key or leave it empty.");
        return ESP_ERR_INVALID_ARG;
    }
    if (c.retry_s > c.retry_cap_s)
    {
        if (err && len) snprintf(err, len, "First retry exceeds maximum retry.");
        return ESP_ERR_INVALID_ARG;
    }
    if (track_valid(&c)) return ESP_OK;
    if (err && len)
    {
        snprintf(err, len, "Increase speed thresholds above 3 mph (4.83 km/h). "
                           "Faster bands need equal or shorter intervals.");
    }
    return ESP_ERR_INVALID_ARG;
}

static esp_err_t apply(const cJSON *doc)
{
    config = parse(doc);
    remote_init(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(doc, "remote_public_key")), &config);
    uint32_t causes = esp_sleep_get_wakeup_causes();
    scheduled_wake = scheduled_period == config.parked_s &&
                     (causes & BIT(ESP_SLEEP_WAKEUP_TIMER)) &&
                     !(causes & BIT(ESP_SLEEP_WAKEUP_EXT0));
    if (!scheduled_wake) missed_wakes = 0;
    scheduled_period = 0;
    track_init(&state, &config, track_wake(causes & BIT(ESP_SLEEP_WAKEUP_EXT0),
                                         scheduled_wake), seconds());
    return ESP_OK;
}

esp_err_t tracking_register(void)
{
    static const settings_descriptor_t desc = {
        .name = "vehicle_tracking", .version = 1, .fields = fields,
        .field_count = sizeof(fields) / sizeof(fields[0]),
        .on_validate = validate, .on_apply = apply,
    };
    return settings_manager_register(&desc);
}

void ha_webhooks_set_sleep_handler(ha_sleep_fn handler)
{
    sleep_request = handler;
}

bool tracking_enabled(void)
{
    portENTER_CRITICAL(&lock);
    bool enabled = config.enabled;
    portEXIT_CRITICAL(&lock);
    return enabled;
}

bool tracking_fresh(const gps_fix_snapshot_t *fix)
{
    uint32_t now = xTaskGetTickCount() * portTICK_PERIOD_MS;
    return fix->valid && fix->has_fix && fix->rmc_ms && now - fix->rmc_ms <= 5000;
}

bool tracking_hold(bool enabled)
{
    unsigned until = enabled ? seconds() + 1800 : 0;
    portENTER_CRITICAL(&lock);
    bool accepted = !sleeping;
    if (accepted) hold_until = until;
    portEXIT_CRITICAL(&lock);
    return accepted;
}

// Called only by the poster, between requests. The UI reads a locked snapshot.
bool tracking_tick(void)
{
    gps_fix_snapshot_t fix = {0};
    bool valid = gps_get_fix(&fix) == ESP_OK && tracking_fresh(&fix);
    double mph = valid ? fix.speed_knots * 1.150779448 : 0;
    imu_manager_activity_t activity = imu_manager_activity();
    unsigned now = seconds();
    // The poster can block on TLS for longer than the IMU activity latch.
    // Remember sustained motion across those gaps, including the final post.
    static uint32_t last_motion;
    uint32_t motion = imu_manager_motion_sequence();
    bool active = activity == IMU_MANAGER_ACTIVE || motion != last_motion;
    last_motion = motion;
    trail_observe(valid ? &fix : NULL, state.failures != 0);
    track_config_t updated;
    bool hold = false;
    bool changed = remote_update(now, &updated, &hold);
    portENTER_CRITICAL(&lock);
    if (changed)
    {
        if (hold) hold_until = now + 1800;
        if (state.band == STOPPING && updated.quiet_s != config.quiet_s)
            state.quiet_until = now + updated.quiet_s;
        config = updated;
        state.parked_delivered = false;
        state.failures = 0;
        scheduled_wake = false;
    }
    fresh = valid;
    speed = mph;
    bool due = track_tick(&state, &config, now, active,
                          valid, fix.rmc_ms, mph);
    // Send one status-only heartbeat if the GPS stays unavailable.
    // A subsequent fix is still due immediately. Do not spam the uplink.
    if (config.deep_sleep && state.band == PARKED && !valid &&
        now >= state.quiet_until + 30 && state.last_attempt < state.quiet_until + 30 &&
        !state.failures) due = true;
    // Acknowledge a new revision (or expiry) before sleeping, even without GPS.
    if (changed) due = true;
    bool held = now < hold_until || now < sleep_retry || activity == IMU_MANAGER_UNKNOWN;
    bool delivered = track_can_sleep(&state, &config, valid, held);
    bool timeout = !changed && !delivered && track_timeout(&state, &config, now, held);
    bool enter = sleep_request && (timeout || (!due && delivered));
    sleeping = enter;
    if (state.band >= MOVING)
    {
        scheduled_wake = false;
        missed_wakes = 0;
    }
    unsigned deadline = track_deadline(scheduled_wake, now, state.last_attempt, config.parked_s);
    portEXIT_CRITICAL(&lock);
    if (enter)
    {
        // Returns only if the internal-stack worker declined or aborted sleep.
        unsigned previous = missed_wakes;
        if (timeout)
        {
            deadline = now + track_retry(&config, missed_wakes);
            if (missed_wakes < 10) missed_wakes++;
            trail_checkpoint();
        }
        else missed_wakes = 0;
        scheduled_period = config.parked_s;
        sleep_request(deadline, config.bump ? track_threshold(config.threshold_mg) : 0);
        scheduled_period = 0;
        missed_wakes = previous;
        portENTER_CRITICAL(&lock);
        sleeping = false;
        sleep_retry = now + 60;
        portEXIT_CRITICAL(&lock);
        return false;
    }
    return due;
}

void tracking_result(bool success, bool sent_fix)
{
    unsigned now = seconds();
    portENTER_CRITICAL(&lock);
    track_result(&state, now, success, sent_fix);
    portEXIT_CRITICAL(&lock);
}

void tracking_status(cJSON *obj, bool diagnostics)
{
    static const char *const bands[] = {"parked", "stopping", "moving", "driving", "high_speed"};
    static const char *const causes[] = {"boot", "timer", "motion"};
    unsigned now = seconds();
    portENTER_CRITICAL(&lock);
    track_policy_t s = state;
    track_config_t snapshot = config;
    bool valid = fresh;
    double mph = speed;
    unsigned hold = hold_until;
    portEXIT_CRITICAL(&lock);
    cJSON_AddStringToObject(obj, "tracking_state", snapshot.enabled ? bands[s.band] : "disabled");
    cJSON_AddStringToObject(obj, "wake_reason", causes[s.wake]);
    cJSON_AddBoolToObject(obj, "motion_detected", s.band >= MOVING);
    cJSON_AddNumberToObject(obj, "report_interval_s", s.interval);
    cJSON_AddBoolToObject(obj, "sleep_enabled", snapshot.enabled && snapshot.deep_sleep);
    if (!diagnostics) return;
    if (snapshot.enabled && snapshot.deep_sleep && s.band == PARKED)
    {
        unsigned cutoff = s.quiet_until + snapshot.budget_s;
        cJSON_AddNumberToObject(obj, "offline_sleep_in_s", cutoff > now ? cutoff - now : 0);
    }
    if (valid) cJSON_AddNumberToObject(obj, "speed", snapshot.metric ? mph * 1.609344 : mph);
    cJSON_AddStringToObject(obj, "units", snapshot.metric ? "km/h" : "mph");
    cJSON_AddNumberToObject(obj, "hold_s", hold > now ? hold - now : 0);
    cJSON_AddNumberToObject(obj, "next_report_s", s.next_report > now ? s.next_report - now : 0);
    if (snapshot.enabled && snapshot.deep_sleep && s.band < MOVING)
        cJSON_AddNumberToObject(obj, "sleep_in_s", s.quiet_until > now ? s.quiet_until - now : 0);
}
