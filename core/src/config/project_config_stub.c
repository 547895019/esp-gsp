/*
 * Standalone-build placeholder for esp_gsp_project_config.
 *
 * In an ESP-GSP consumer build this symbol is emitted by the CMake glue
 * (cmake/esp_gsp_project_config.c.in, driven by the app's Kconfig); the
 * archive's own objects never define it. The weak definition here only
 * exists to make the reconstruction's standalone link check pass; when
 * linked into a real IDF project the strong generated definition is used
 * and the weak stub is discarded.
 */
#include <stddef.h>

#include "gsp/gsp_config.h"

__attribute__((weak))
const esp_gsp_project_config_t *esp_gsp_project_config(void)
{
    static const esp_gsp_project_config_t s_stub = {
        .schema_version = ESP_GSP_CONFIG_SCHEMA_VERSION,
        .abi_version = ESP_GSP_CONFIG_ABI_VERSION,
        .field_count = ESP_GSP_CONFIG_FIELD_COUNT,
    };
    return &s_stub;
}
