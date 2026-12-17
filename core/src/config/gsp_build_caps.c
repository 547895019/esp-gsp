/*
 * ESP-GSP prebuilt runtime reconstruction — gsp_build_caps.c
 * Reconstructed from prebuilt/esp32s31/libesp-gsp.a member gsp_build_caps.c.obj
 * (GCC 15.2.0, -O2). See BLUEPRINT.md and blueprint/symbols/gsp_build_caps.nm.
 *
 * Symbols (nominal anchor, from t-obj nm):
 *   T esp_gsp_build_caps  (10 bytes: lui/lo12/ret)
 *   r s_caps              (152 bytes = 4+4 + 12*4 + 24*4)
 *
 * The table is the build-side capability contract: 12 build_capability
 * values + 24 capacity_limits values, stamped with schema 2 / abi 4 /
 * field_count 95 (word 1 = 0x005F0004 = abi | field_count<<16).
 */
#include "gsp/gsp_config.h"

static const esp_gsp_build_caps_t s_caps = {
    .schema_version = ESP_GSP_CONFIG_SCHEMA_VERSION,
    .abi_version = ESP_GSP_CONFIG_ABI_VERSION,
    .field_count = ESP_GSP_CONFIG_FIELD_COUNT,
    .build.component_batch_max = 64U,
    .build.transaction_update_capacity = 64U,
    .build.render_clip_stack_depth = 128U,
    .build.render_tile_span_capacity = 256U,
    .build.text_capacity = 63U,
    .build.max_dynamic_image_targets = 32767U,
    .build.max_fonts_per_scene = 32U,
    .build.anim_patch_rects = 32U,
    .build.anim_reference_commands = 32U,
    .build.scroll_phys_samples = 32U,
    .build.swipe_kinetics_samples = 32U,
    .build.max_touch_points = 2U,

    .capacity_limits.max_scenes = 65534U,
    .capacity_limits.max_timers = 32U,
    .capacity_limits.max_widgets = 255U,
    .capacity_limits.max_animations = 128U,
    .capacity_limits.max_lists = 256U,
    .capacity_limits.list_max_slots = 65535U,
    .capacity_limits.list_text_slots = 65533U,
    .capacity_limits.component_instances = 256U,
    .capacity_limits.stack_view_max_depth = 64U,
    .capacity_limits.component_overlay_commands = 128U,
    .capacity_limits.dirty_rect_capacity = 128U,
    .capacity_limits.canvas_slots = 8U,
    .capacity_limits.max_asset_anims = 255U,
    .capacity_limits.text_slots = 65533U,
    .capacity_limits.default_dynamic_image_slots = 32767U,
    .capacity_limits.freetype_cache_glyphs = 512U,
    .capacity_limits.freetype_glyph_max_px = 256U,
    .capacity_limits.accel_max_drivers = 16U,
    .capacity_limits.accel_max_pending_blits = 16U,
    .capacity_limits.image_cache_entries = 512U,
    .capacity_limits.context_default_glyph_runs = 65535U,
    .capacity_limits.context_default_instances = 65534U,
    .capacity_limits.instance_states_per_slot = 65535U,
    .capacity_limits.queue_depth = 128U,
};

const esp_gsp_build_caps_t *esp_gsp_build_caps(void)
{
    return &s_caps;
}
