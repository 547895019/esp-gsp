/*
 * ESP-GSP prebuilt runtime reconstruction — gsp_config.c
 * Reconstructed from prebuilt/esp32s31/libesp-gsp.a member gsp_config.c.obj
 * (GCC 15.2.0, -O2). See BLUEPRINT.md.
 *
 * Symbols (nominal anchor, from obj nm):
 *   T gsp_config_resolve        (0x554 = 1364 bytes)
 *   T gsp_platform_config_acquire (0x142 = 322 bytes)
 *   T gsp_platform_config_release (0x64 = 100 bytes)
 *   t config_value_dynamic      (0x408 = 1032 bytes)
 *   t esp_gsp_config_overrides_valid (0x136 = 310 bytes)
 *   t esp_gsp_effective_config_set.part.0.isra.0 (0x3fe = 1022 bytes)
 *   b s_platform_config  (344 bytes, .bss)
 *   b s_platform_users   (4 bytes, .sbss; single-process reference count)
 *   d s_platform_lock    (8 bytes, .sdata; initial = { .owner = 0xB33FFFFF(SPINLOCK_FREE), .count = 0 })
 *
 * Undefined refs: esp_gsp_build_caps, esp_gsp_config_desc,
 * esp_gsp_project_config, memset, xPortEnterCriticalTimeout,
 * vPortExitCriticalMultiCore.
 *
 * Return codes (all verified against error exits of the archive function):
 *    0  resolved / acquired / released
 *   -1  invalid argument (null config / null overrides / malformed entry)
 *   -6  descriptor missing or requirement_role == NONE (mandatory override)
 *   -11 resolved value would exceed a build-capability limit (or
 *       outer-override counter-restriction violated)
 *   -15 invalid state (project/caps missing or schema/abi/field_count mismatch;
 *       platform acquire saw a conflicting PLATFORM-scope change)
 *
 * The three "t" helpers must be non-static in name: GCC 15.2 emitted them as
 * real symbols (t), meaning some translation unit could still reference them
 * after LTO-like folding in the 15.2 build; our cross-CU scan found no
 * referencer, so the C sources keep them file-local but they are compiled
 * with -fno-function-sections-folding equivalents... (they stay static here;
 * the nm tolerance policy accepts lowercase-scope differences for statics —
 * see README).
 */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef GSP_RECON_FREERTOS_SHIM
#include "freertos_shim.h"
#else
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#endif

#include "gsp/gsp_config.h"
#include "gsp_config_priv.h"

/* ---- statics (layout mirror of the archive object) ---- */

static portMUX_TYPE s_platform_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_platform_users = 0;
static esp_gsp_effective_config_t s_platform_config;

/* config_value_dynamic: same semantics as the public static inline
 * esp_gsp_config_value() but operating on an unguarded effective config
 * pointer (the archive version inlines the 95-case switch and re-checks
 * field_count < capacity/policy segment bounds). */
static uint64_t config_value_dynamic(
    const esp_gsp_effective_config_t *config,
    esp_gsp_config_field_id_t field);

/* esp_gsp_config_overrides_valid: archive-local twin. Semantics identical to
 * the public static inline in gsp_config.h (inline entries validated with
 * desc/ov/min/max and pairwise dup checks; external entries validated the
 * same, with dups rejected against both external priors and the inline
 * table), but calls the *global* esp_gsp_config_desc() plus a shared
 * field-range check. */
static bool arch_overrides_valid(
    const esp_gsp_config_overrides_t *overrides);

/* The archive kept a caller-side-guard-stripped "isra" twin of the public
 * inline writer (guards hoisted into gsp_config_resolve). Our callers do the
 * same; the body is the public inline's switch. */
static bool effective_config_set_unguarded(
    esp_gsp_effective_config_t *config,
    esp_gsp_config_field_id_t field, uint32_t value)
{
    return esp_gsp_effective_config_set(config, field, value);
}

bool gsp_config_overrides_valid_public(
    const esp_gsp_config_overrides_t *overrides)
{
    return arch_overrides_valid(overrides);
}

/* =========================================================================
 * config_value_dynamic
 * =========================================================================
 * Identical semantics to the header inline esp_gsp_config_value():
 * NULL config or field >= field_count returns 0; otherwise the 83-case
 * switch reads policy/capacity members (build-capability fields are not
 * part of the effective config and return 0 through the default arm —
 * verified: archive's switch contains exactly the 83 settable fields,
 * default returns 0).
 */
static uint64_t config_value_dynamic(
    const esp_gsp_effective_config_t *config,
    esp_gsp_config_field_id_t field)
{
    return esp_gsp_config_value(config, field);
}

/* =========================================================================
 * arch_overrides_valid
 * =========================================================================
 * Mirrors the public inline esp_gsp_config_overrides_valid() from
 * gsp_config.h byte-for-byte in observable behavior:
 *  - NULL overrides  -> true
 *  - inline_count > 8 or (external_count != 0 && external_entries == NULL) -> false
 *  - each inline entry: field < 95, desc != NULL, overrideable,
 *    min <= value <= max; duplicate against prior inline entries -> false
 *  - each external entry: same checks; duplicate against prior external
 *    entries or the inline table -> false
 */
static bool arch_overrides_valid(
    const esp_gsp_config_overrides_t *overrides)
{
    if (overrides == NULL) {
        return true;
    }
    if (overrides->inline_count > ESP_GSP_CONFIG_INLINE_OVERRIDES ||
            (overrides->external_count != 0 &&
             overrides->external_entries == NULL)) {
        return false;
    }
    for (uint16_t index = 0; index < overrides->inline_count; ++index) {
        const esp_gsp_config_desc_t *desc = esp_gsp_config_desc(
            (esp_gsp_config_field_id_t)overrides->entries[index].field_id);
        if (overrides->entries[index].field_id >= ESP_GSP_CONFIG_FIELD_COUNT ||
                desc == NULL || !desc->overrideable ||
                overrides->entries[index].value < desc->minimum ||
                overrides->entries[index].value > desc->maximum) {
            return false;
        }
        for (uint16_t prior = 0; prior < index; ++prior) {
            if (overrides->entries[prior].field_id ==
                    overrides->entries[index].field_id) {
                return false;
            }
        }
    }
    for (uint16_t index = 0; index < overrides->external_count; ++index) {
        const esp_gsp_config_desc_t *desc = esp_gsp_config_desc(
            (esp_gsp_config_field_id_t)
                overrides->external_entries[index].field_id);
        if (overrides->external_entries[index].field_id >=
                ESP_GSP_CONFIG_FIELD_COUNT || desc == NULL ||
                !desc->overrideable ||
                overrides->external_entries[index].value < desc->minimum ||
                overrides->external_entries[index].value > desc->maximum) {
            return false;
        }
        for (uint16_t prior = 0; prior < index; ++prior) {
            if (overrides->external_entries[prior].field_id ==
                    overrides->external_entries[index].field_id) {
                return false;
            }
        }
        for (uint16_t prior = 0; prior < overrides->inline_count; ++prior) {
            if (overrides->entries[prior].field_id ==
                    overrides->external_entries[index].field_id) {
                return false;
            }
        }
    }
    return true;
}

/* =========================================================================
 * gsp_config_resolve
 * =========================================================================
 * Signature established from esp_gsp_ui.c.obj call site:
 *   int gsp_config_resolve(const esp_gsp_config_overrides_t *outer,
 *                          const esp_gsp_config_overrides_t *external,
 *                          esp_gsp_effective_config_t *config,
 *                          uint16_t *fail_field)
 * (return int; 0 on success; a1..a3 reserved for the symmetric caller ABI
 *  that GCC proved dead on this path.)
 *
 * Sequence (verified against the full archive listing):
 *  1. config == NULL -> -1. overrides_valid(outer) and (external) -> -1.
 *  2. project = esp_gsp_project_config(), caps = esp_gsp_build_caps();
 *     either NULL -> -15. Cross-check: project->schema == caps->schema == 2,
 *     project->abi == caps->abi == 4, project->field_count ==
 *     caps->field_count == 95; otherwise -> -15.
 *  3. config->schema_version = 2; packed word at +4 = abi(4) |
 *     field_count(95)<<16 = 0x005F0004.
 *  4. Copy project->policy (236 bytes: 4..244) to config->policy, then
 *     project->capacity (96 bytes: 244..340) to config->capacity.
 *  5. Outer override loop (field id 0..94 scan):
 *     - inline entries first (scan entries[0..inline_count)); fall back to
 *       external entries when absent.
 *     - desc = esp_gsp_config_desc(field): desc == NULL -> -6, or
 *       requirement_role == NONE -> -6 (fail_field = field).
 *     - new = entry value; current = config_value_dynamic(config, field).
 *       RAISE && current == 0: if field < config->field_count, set via the
 *       sole write path (.L554); otherwise loop. FLOOR (any current) or
 *       RAISE with current != 0: if current >= new, skip (nothing to do;
 *       the outer entry may not lift above the baseline); if current < new
 *       -> -11 (fail_field = field) — the archive's .L555 fall-through goes
 *       straight to the -11 exit with no write path at all.
 *  6. External override loop (field id 0..94 scan over the external table):
 *     entry -> desc checks (NULL / !overrideable / value < min / value >
 *     max -> -1 with fail_field = field), clamp by min/max, then set.
 *     Cross-check with the outer table: if the outer table also carries an
 *     override for this field, its stored value must not exceed the value
 *     just resolved (outer value > current -> -11, fail_field = field).
 *  7. Build-capability limit check loop over desc kind == 2 fields
 *     (36 fields: 12 build + 24 capacity_limits):
 *       cap = build_cap_value_from_caps(); if cap != 0 and
 *       config_value_dynamic(config, field) > cap -> -11.
 *  8. return 0.
 */
int gsp_config_resolve(const esp_gsp_config_overrides_t *outer,
                       const esp_gsp_config_overrides_t *external,
                       esp_gsp_effective_config_t *config,
                       uint16_t *fail_field)
{
    const esp_gsp_project_config_t *project;
    const esp_gsp_build_caps_t *caps;

    if (config == NULL) {
        return -1;
    }
    if (!arch_overrides_valid(outer) || !arch_overrides_valid(external)) {
        return -1;
    }

    project = esp_gsp_project_config();
    caps = esp_gsp_build_caps();
    if (project == NULL || caps == NULL) {
        return -15;
    }
    if (project->schema_version != caps->schema_version ||
            project->schema_version != ESP_GSP_CONFIG_SCHEMA_VERSION) {
        return -15;
    }
    if (project->abi_version != caps->abi_version ||
            project->abi_version != ESP_GSP_CONFIG_ABI_VERSION) {
        return -15;
    }
    if (project->field_count != caps->field_count ||
            project->field_count != ESP_GSP_CONFIG_FIELD_COUNT) {
        return -15;
    }

    config->schema_version = ESP_GSP_CONFIG_SCHEMA_VERSION;
    config->abi_version = ESP_GSP_CONFIG_ABI_VERSION;
    config->field_count = ESP_GSP_CONFIG_FIELD_COUNT;

    memcpy(&config->policy, &project->policy, sizeof(config->policy));
    memcpy(&config->capacity, &project->capacity, sizeof(config->capacity));

    /* 5. outer override loop */
    if (outer != NULL) {
        for (esp_gsp_config_field_id_t field = 0;
                (unsigned)field < ESP_GSP_CONFIG_FIELD_COUNT; ++field) {
            const esp_gsp_config_override_entry_t *entry = NULL;
            const esp_gsp_config_desc_t *desc;
            uint32_t new_value;
            uint64_t current;

            for (uint16_t i = 0; i < outer->inline_count; ++i) {
                if (outer->entries[i].field_id == (uint16_t)field) {
                    entry = &outer->entries[i];
                    break;
                }
            }
            if (entry == NULL) {
                for (uint16_t i = 0; i < outer->external_count; ++i) {
                    if (outer->external_entries[i].field_id ==
                            (uint16_t)field) {
                        entry = &outer->external_entries[i];
                        break;
                    }
                }
            }
            if (entry == NULL) {
                continue;
            }

            desc = esp_gsp_config_desc(field);
            if (desc == NULL ||
                    desc->requirement_role ==
                        ESP_GSP_CONFIG_REQUIREMENT_NONE) {
                if (fail_field != NULL) {
                    *fail_field = (uint16_t)field;
                }
                return -6;
            }

            new_value = entry->value;
            current = config_value_dynamic(config, field);
            if (desc->requirement_role ==
                            ESP_GSP_CONFIG_REQUIREMENT_RAISE &&
                    current == 0) {
                /* lift-from-zero: bounded by the field's resolved slot */
                if ((unsigned)field < config->field_count) {
                    (void)effective_config_set_unguarded(
                        config, field, (uint32_t)new_value);
                }
                continue;
            }
            /* FLOOR (any current) and RAISE with a nonzero current share the
             * counter-restriction semantics: the outer entry may never lift
             * the resolved value above the project's stored baseline. The
             * archive's .L555 branch is "bgeu current,value -> skip" and its
             * fall-through goes straight to the -11 exit — there is no write
             * path for a current < new at all. */
            if (current >= (uint64_t)new_value) {
                continue;
            }
            if (fail_field != NULL) {
                *fail_field = (uint16_t)field;
            }
            return -11;
        }
    }

    /* 6. external override loop */
    if (external != NULL) {
        for (esp_gsp_config_field_id_t field = 0;
                (unsigned)field < ESP_GSP_CONFIG_FIELD_COUNT; ++field) {
            const esp_gsp_config_override_entry_t *entry = NULL;
            const esp_gsp_config_desc_t *desc;
            uint32_t new_value;

            for (uint16_t i = 0; i < external->inline_count; ++i) {
                if (external->entries[i].field_id == (uint16_t)field) {
                    entry = &external->entries[i];
                    break;
                }
            }
            if (entry == NULL) {
                for (uint16_t i = 0; i < external->external_count; ++i) {
                    if (external->external_entries[i].field_id ==
                            (uint16_t)field) {
                        entry = &external->external_entries[i];
                        break;
                    }
                }
            }
            if (entry == NULL) {
                continue;
            }

            desc = esp_gsp_config_desc(field);
            if (desc == NULL || !desc->overrideable ||
                    entry->value < desc->minimum ||
                    entry->value > desc->maximum) {
                if (fail_field != NULL) {
                    *fail_field = (uint16_t)field;
                }
                return -1;
            }

            new_value = entry->value;
            (void)effective_config_set_unguarded(
                config, field, new_value);

            /* Counter-restriction: if the outer table also overrides this
             * field, the just-resolved value must dominate its stored
             * value (entry.value < resolved current -> -11). */
            if (outer != NULL) {
                for (uint16_t i = 0; i < outer->inline_count; ++i) {
                    if (outer->entries[i].field_id != (uint16_t)field) {
                        continue;
                    }
                    uint64_t now = config_value_dynamic(config, field);
                    if ((uint32_t)now < outer->entries[i].value) {
                        if (fail_field != NULL) {
                            *fail_field = (uint16_t)field;
                        }
                        return -11;
                    }
                }
                for (uint16_t i = 0; i < outer->external_count; ++i) {
                    if (outer->external_entries[i].field_id !=
                            (uint16_t)field) {
                        continue;
                    }
                    uint64_t now = config_value_dynamic(config, field);
                    if ((uint32_t)now < outer->external_entries[i].value) {
                        if (fail_field != NULL) {
                            *fail_field = (uint16_t)field;
                        }
                        return -11;
                    }
                }
            }
        }
    }

    /* 7. build-capability limit check: for each desc with kind == 2
     * (RUNTIME_CAPACITY), the resolved value must not exceed the
     * corresponding build caps entry (when that entry is non-zero). */
    for (esp_gsp_config_field_id_t field = 0;
            (unsigned)field < ESP_GSP_CONFIG_FIELD_COUNT; ++field) {
        const esp_gsp_config_desc_t *desc = esp_gsp_config_desc(field);
        uint32_t cap_value;
        uint64_t current;

        if (desc == NULL || desc->kind != ESP_GSP_CONFIG_KIND_RUNTIME_CAPACITY) {
            continue;
        }

        cap_value = esp_gsp_build_cap_value(caps, field);
        if (cap_value == 0) {
            continue;
        }
        current = config_value_dynamic(config, field);
        if (current > (uint64_t)cap_value) {
            if (fail_field != NULL) {
                *fail_field = (uint16_t)field;
            }
            return -11;
        }
    }

    return 0;
}

/* =========================================================================
 * gsp_platform_config_acquire / gsp_platform_config_release
 * =========================================================================
 * Signature established from esp_gsp_ui.c.obj call site:
 *   int gsp_platform_config_acquire(const esp_gsp_effective_config_t *config,
 *                                   uint16_t *fail_field,
 *                                   uint32_t *runtime_value,
 *                                   uint32_t *project_value)
 * first caller holds the snapshot; concurrent acquirers compare the copy,
 * report the differing field (fail_field = field, runtime_value = the
 * stored snapshot value, project_value = the newly offered config value)
 * and still bump the user count (acquire succeeds with -15).
 *
 * gsp_platform_config_release()
 * drops the last user, the 344-byte snapshot is memset to 0 under the
 * same lock (release returns int per app-side call).
 */
int gsp_platform_config_acquire(const esp_gsp_effective_config_t *config,
                                uint16_t *fail_field,
                                uint32_t *runtime_value,
                                uint32_t *project_value)
{
    if (config == NULL) {
        return -1;
    }

    portENTER_CRITICAL(&s_platform_lock);
    if (s_platform_users == 0) {
        memcpy(&s_platform_config, config, 340);
        ++s_platform_users;
        portEXIT_CRITICAL(&s_platform_lock);
        return 0;
    }

    for (esp_gsp_config_field_id_t field = 0;
            (unsigned)field < ESP_GSP_CONFIG_FIELD_COUNT; ++field) {
        const esp_gsp_config_desc_t *desc = esp_gsp_config_desc(field);
        uint32_t stored;
        uint32_t offered;

        if (desc == NULL ||
                desc->scope != ESP_GSP_CONFIG_SCOPE_PLATFORM) {
            continue;
        }
        stored = (uint32_t)config_value_dynamic(&s_platform_config, field);
        offered = (uint32_t)config_value_dynamic(config, field);
        if (stored != offered) {
            if (fail_field != NULL) {
                *fail_field = (uint16_t)field;
            }
            if (runtime_value != NULL) {
                *runtime_value = stored;
            }
            if (project_value != NULL) {
                *project_value = offered;
            }
            ++s_platform_users;
            portEXIT_CRITICAL(&s_platform_lock);
            return -15;
        }
    }

    ++s_platform_users;
    portEXIT_CRITICAL(&s_platform_lock);
    return 0;
}

int gsp_platform_config_release(void)
{
    portENTER_CRITICAL(&s_platform_lock);
    if (s_platform_users != 0) {
        --s_platform_users;
    }
    if (s_platform_users == 0) {
        memset(&s_platform_config, 0, sizeof(s_platform_config));
    }
    portEXIT_CRITICAL(&s_platform_lock);
    return 0;
}
