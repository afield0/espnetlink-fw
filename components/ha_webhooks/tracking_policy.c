#include "tracking_policy.h"

track_wake_t track_wake(bool bump, bool timer)
{
    return bump ? TRACK_BUMP : timer ? TRACK_TIMER : TRACK_BOOT;
}

unsigned track_deadline(bool timer, unsigned now, unsigned last_post, unsigned period)
{
    // Timer wake starts a new cadence window at boot. After an extended
    // outage or a drive, start the next window from the delivered report.
    if (timer && now + 30 < period) return period;
    return last_post + period;
}

uint8_t track_threshold(unsigned mg)
{
    // One register step is 1/256 g. Round to the nearest usable step.
    unsigned steps = (mg * 256 + 500) / 1000;
    if (steps == 0) return 1;
    return steps > 255 ? 255 : steps;
}

unsigned track_retry(const track_config_t *c, unsigned misses)
{
    unsigned delay = c->retry_s;
    while (misses && delay < c->retry_cap_s)
    {
        delay *= 2;
        --misses;
    }
    return delay < c->retry_cap_s ? delay : c->retry_cap_s;
}

// Elapsed time also covers an absent uplink, when no POST is attempted.
bool track_timeout(const track_policy_t *s, const track_config_t *c, unsigned now, bool held)
{
    return c->enabled && c->deep_sleep && !held && s->band == PARKED &&
           !s->previous_fast && now >= s->quiet_until + c->budget_s;
}

bool track_valid(const track_config_t *c)
{
    return c->budget_s && c->retry_s && c->retry_s <= c->retry_cap_s &&
           c->medium_mph > 3 && c->medium_mph < c->high_mph &&
           c->parked_s >= 300 && c->moving_s >= c->medium_s &&
           c->medium_s >= c->high_s;
}

void track_init(track_policy_t *s, const track_config_t *c,
                track_wake_t wake, unsigned now)
{
    *s = (track_policy_t){
        .wake = wake, .band = STOPPING,
        .quiet_until = now + (wake == TRACK_TIMER ? 5 : c->quiet_s),
    };
}

static track_band_t speed_band(track_band_t previous, const track_config_t *c,
                               double mph)
{
    if (mph >= c->high_mph || (previous == HIGH_SPEED && mph >= c->high_mph - 2))
        return HIGH_SPEED;
    if (mph >= c->medium_mph || (previous >= DRIVING && mph >= c->medium_mph - 2))
        return DRIVING;
    return MOVING;
}

bool track_tick(track_policy_t *s, const track_config_t *c, unsigned now,
                bool active, bool fresh, unsigned sample_ms, double mph)
{
    track_band_t previous = s->band;
    if (!fresh) s->previous_fast = false;
    if (fresh && sample_ms != s->last_sample)
    {
        bool fast = mph > 3;
        s->motion = fast && s->previous_fast && sample_ms - s->last_sample <= 5000;
        s->previous_fast = fast;
        s->last_sample = sample_ms;
    }
    if (!fresh) s->motion = false;
    if (active || s->motion)
    {
        s->moved_since_wake = true;
        s->quiet_until = now + c->quiet_s;
        s->band = speed_band(previous, c, fresh ? mph : 0);
        s->parked_delivered = false;
    }
    else
    {
        s->band = now >= s->quiet_until ? PARKED : STOPPING;
    }

    switch (s->band)
    {
        case PARKED: s->interval = c->parked_s; break;
        case HIGH_SPEED: s->interval = c->high_s; break;
        case DRIVING: s->interval = c->medium_s; break;
        default: s->interval = c->moving_s; break;
    }

    s->next_report = s->last_attempt + s->interval;
    bool parking = s->band == PARKED &&
                   (previous != PARKED || (c->deep_sleep && !s->parked_delivered));
    bool departing = s->band >= MOVING && previous < MOVING;
    if (!s->sent || (s->needs_fix && fresh) || parking || departing)
        s->next_report = now;
    if (s->wake == TRACK_BUMP && !c->immediate && !s->sent && s->band == STOPPING)
        s->next_report = c->moving_s;
    if (departing) s->failures = 0; // motion supersedes the parked retry delay
    if (s->failures) s->next_report = s->retry_at;
    // A slow LTE attach must not swallow the original bump notification.
    bool bump_pending = s->wake == TRACK_BUMP && c->immediate && !s->sent;
    if (s->band == PARKED && !bump_pending && (s->previous_fast || (!fresh && c->deep_sleep)))
        return false;
    if (s->wake == TRACK_TIMER && s->band == STOPPING && !s->sent &&
        !s->moved_since_wake) return false;
    return now >= s->next_report;
}

void track_result(track_policy_t *s, unsigned now, bool success, bool sent_fix)
{
    static const unsigned delay[] = {15, 30, 60, 120, 300};
    s->last_attempt = now;
    if (!success)
    {
        s->retry_at = now + delay[s->failures];
        if (s->failures < 4) s->failures++;
        return;
    }
    s->sent = true;
    s->failures = 0;
    s->needs_fix = !sent_fix;
    s->parked_delivered = s->band == PARKED && sent_fix;
}

bool track_can_sleep(const track_policy_t *s, const track_config_t *c,
                     bool fresh, bool held)
{
    return c->enabled && c->deep_sleep && !held && s->band == PARKED &&
           s->parked_delivered && !s->failures && fresh && !s->previous_fast;
}
