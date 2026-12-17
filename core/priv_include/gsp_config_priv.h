/*
 * Library-internal declarations for the reconstructed esp-gsp runtime core.
 * Private header — not installed, not part of the public include/gsp tree.
 */
#pragma once

#include <stdint.h>

#include "gsp/gsp_config.h"

/*
 * gsp_config_resolve — established from the sole cross-CU call site
 * (esp_gsp_ui.c.obj):
 *   a0 = outer overrides (bundle-level, may be NULL)
 *   a1 = external overrides (caller-provided table, may be NULL)
 *   a2 = effective config output (344B), must be non-NULL
 *   a3 = uint16_t *fail_field (may be NULL)
 * Return: int; 0 on success, negative error code otherwise.
 */
int gsp_config_resolve(const esp_gsp_config_overrides_t *outer,
                       const esp_gsp_config_overrides_t *external,
                       esp_gsp_effective_config_t *config,
                       uint16_t *fail_field);

/*
 * gsp_platform_config_acquire — established from the sole cross-CU call
 * site (esp_gsp_ui.c.obj; a1..a3 outputs, all may be NULL):
 *   a0 = candidate effective config
 *   a1 = uint16_t *fail_field, a2 = uint32_t *runtime_value,
 *   a3 = uint32_t *project_value
 * First caller snapshot; later acquirers of a different PLATFORM-scope
 * value still succeed but return ESP_GSP -15 reporting the conflicting
 * field (a2 = stored runtime value, a3 = newly offered project value).
 */
int gsp_platform_config_acquire(const esp_gsp_effective_config_t *config,
                                uint16_t *fail_field,
                                uint32_t *runtime_value,
                                uint32_t *project_value);

/*
 * gsp_platform_config_release — no arguments in the archive listing; drops
 * the process-wide reference count and clears the 344B snapshot when the
 * last user releases. Return int (0) for the symmetric caller ABI.
 */
int gsp_platform_config_release(void);
