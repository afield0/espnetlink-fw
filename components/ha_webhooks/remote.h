#pragma once
#include "remote_policy.h"
#include "cJSON.h"

bool remote_key_format(const char *key);
void remote_init(const char *key, track_config_t *local);
// All subsequent calls are serialized by the webhook poster.
void remote_report(cJSON *status);
void remote_response(const char *body, size_t len);
bool remote_update(unsigned now, track_config_t *out, bool *hold);
