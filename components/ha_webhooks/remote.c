// ET4: one pinned P-256 key, one request challenge, one atomic NVS record.
// Only the webhook poster owns this state after startup. No key is sent to HA.
#include "remote.h"
#include "dev_status_manager.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "psa/crypto.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define POINT_SIZE 65
#define SIG_SIZE 64
#define NONCE_SIZE 16
static const char *TAG = "ha_webhooks";
typedef struct {
    uint8_t point[POINT_SIZE];
    remote_policy_t policy;
} record_t;

static record_t current;
static bool paired, changed;
static track_config_t baseline;
static char key_id[17], nonce[NONCE_SIZE * 2 + 1];
static unsigned deadline;
static StaticSemaphore_t done_buf;
static SemaphoreHandle_t done;

static int nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool decode(const char *hex, uint8_t *out, size_t len)
{
    for (size_t i = 0; i < len; ++i)
    {
        int a = nibble(hex[2*i]), b = nibble(hex[2*i+1]);
        if (a < 0 || b < 0) return false;
        out[i] = (a << 4) | b;
    }
    return true;
}

bool remote_key_format(const char *key)
{
    uint8_t point[POINT_SIZE];
    return !key || !*key || (strlen(key) == 2 * POINT_SIZE &&
           decode(key, point, POINT_SIZE) && point[0] == 4);
}

static bool verify(const char *message, size_t len, const uint8_t *sig)
{
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_key_id_t id;
    psa_algorithm_t alg = PSA_ALG_ECDSA(PSA_ALG_SHA_256);
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_VERIFY_MESSAGE);
    psa_set_key_algorithm(&attr, alg);
    psa_status_t rc = psa_import_key(&attr, current.point, POINT_SIZE, &id);
    psa_reset_key_attributes(&attr);
    if (rc != PSA_SUCCESS) return false;
    rc = psa_verify_message(id, alg, (const uint8_t *)message, len, sig, SIG_SIZE);
    psa_destroy_key(id);
    return rc == PSA_SUCCESS;
}

void remote_init(const char *key, track_config_t *local)
{
    if (!local->enabled || !key || !*key || !remote_key_format(key)) return;
    if (psa_crypto_init() != PSA_SUCCESS) return;
    baseline = *local;
    decode(key, current.point, POINT_SIZE);
    memcpy(key_id, key + 2, sizeof(key_id)-1);
    double scale = local->metric ? 1.609344 : 1;
    current.policy = (remote_policy_t){ .v = {
        0, RC_CUSTOM, local->deep_sleep, local->bump, local->threshold_mg,
        local->quiet_s / 60, local->parked_s / 60, local->moving_s,
        lround(local->medium_mph * scale), local->medium_s,
        lround(local->high_mph * scale), local->high_s, 0, 0, 0, local->metric,
        local->budget_s / 60, local->retry_s / 60, local->retry_cap_s / 60
    }};
    nvs_handle_t h;
    if (nvs_open("tracker", NVS_READONLY, &h) == ESP_OK)
    {
        // ET3 records end immediately before the three new policy fields.
        // Read the old prefix over local defaults, preserving key and revision.
        record_t saved = current;
        size_t n = sizeof(saved);
        if (nvs_get_blob(h, "et3", &saved, &n) == ESP_OK &&
            (n == sizeof(saved) || n == offsetof(record_t, policy) + RC_BUDGET * sizeof(uint32_t)) &&
            !memcmp(saved.point, current.point, POINT_SIZE) && remote_valid(&saved.policy))
        {
            current.policy = saved.policy;
            // Do not activate a temporary override until the network clock is ready.
            remote_policy_t base = current.policy;
            base.v[RC_TEMP] = 0;
            *local = remote_effective(&base, baseline);
        }
        nvs_close(h);
    }
    done = xSemaphoreCreateBinaryStatic(&done_buf);
    paired = true;
}

void remote_report(cJSON *status)
{
    nonce[0] = 0;
    if (!paired) return;
    uint8_t random[NONCE_SIZE];
    if (psa_generate_random(random, sizeof(random)) != PSA_SUCCESS) return;
    for (size_t i = 0; i < sizeof(random); i++)
        snprintf(nonce + i*2, 3, "%02x", random[i]);
    cJSON *rc = cJSON_AddArrayToObject(status, "rc");
    if (!rc) return;
    cJSON_AddItemToArray(rc, cJSON_CreateString(key_id));
    cJSON_AddItemToArray(rc, cJSON_CreateString(nonce));
    for (unsigned i = 0; i < RC_COUNT; ++i)
        cJSON_AddItemToArray(rc, cJSON_CreateNumber(current.policy.v[i]));
}

typedef struct {
    record_t next;
    const char *message;
    size_t len;
    uint8_t sig[SIG_SIZE];
    bool saved;
} update_t;

// Signature verification and flash writes must not run on the PSRAM poster stack.
static void commit_task(void *arg)
{
    update_t *job = arg;
    nvs_handle_t h;
    if (verify(job->message, job->len, job->sig) &&
        nvs_open("tracker", NVS_READWRITE, &h) == ESP_OK)
    {
        record_t record = job->next;
        record.policy.v[RC_HOLD] = 0; // never replay a one-shot hold across boots
        job->saved = nvs_set_blob(h, "et3", &record, sizeof(record)) == ESP_OK &&
                     nvs_commit(h) == ESP_OK;
        nvs_close(h);
    }
    xSemaphoreGive(done);
    vTaskDelete(NULL);
}

void remote_response(const char *body, size_t len)
{
    if (!paired || !nonce[0] || !body || len > 384 || len < 2*SIG_SIZE + 2) return;
    char prefix[64];
    int n = snprintf(prefix, sizeof(prefix), "ET4:%s:%s:", dev_status_manager_device_id(), nonce);
    nonce[0] = 0;
    size_t end = len - 2*SIG_SIZE - 1;
    update_t job = {.next = current, .message = body, .len = end};
    if (n <= 0 || (size_t)n >= sizeof(prefix) || end <= (size_t)n ||
        body[end] != ':' || memcmp(body, prefix, n) ||
        !decode(body + end + 1, job.sig, SIG_SIZE) ||
        !remote_parse(body+n, end-n, current.policy.v[RC_REV], time(NULL), &job.next.policy))
        return;
    if (xTaskCreate(commit_task, "tracker_save", 8192, &job,
                    uxTaskPriorityGet(NULL), NULL) != pdPASS) return;
    xSemaphoreTake(done, portMAX_DELAY);
    if (!job.saved)
    {
        ESP_LOGW(TAG, "Tracking update verification or storage failed");
        return;
    }
    current = job.next;
    changed = true;
    deadline = 0;
}

bool remote_update(unsigned now, track_config_t *out, bool *hold)
{
    if (!paired) return false;
    uint32_t *v = current.policy.v;
    if (v[RC_TEMP])
    {
        time_t utc = time(NULL);
        if (!deadline && utc >= 1700000000)
        {
            time_t left = (time_t)v[RC_UNTIL] - utc;
            deadline = now + (left > 0 && left <= 86400 ? (unsigned)left : 0);
            changed = true;
        }
        if (utc >= v[RC_UNTIL] || (deadline && now >= deadline))
        {
            v[RC_TEMP] = v[RC_UNTIL] = 0;
            changed = true;
        }
    }
    if (!changed) return false;
    *hold = v[RC_HOLD];
    v[RC_HOLD] = 0;
    *out = remote_effective(&current.policy, baseline);
    changed = false;
    return true;
}
