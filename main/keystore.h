#pragma once
#include <stdbool.h>
#include <stddef.h>

#include "adb.h"
#include "esp_err.h"

/* Loads the ADB key from NVS or generates (and stores) a new one. */
esp_err_t keystore_load_or_create(adb_key_t *key);
esp_err_t keystore_set_paired(const char *peer);
bool keystore_get_paired(char *out, size_t size);
/* Deletes the key and pairing info (a new key is generated on next boot). */
esp_err_t keystore_forget(void);
