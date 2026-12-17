/*
 * Standalone compile-check shim (NOT used in IDF builds).
 *
 * In an ESP-IDF build the reconstruction compiles with the real FreeRTOS
 * headers ("freertos/FreeRTOS.h" + "freertos/portmacro.h"); this shim only
 * exists for the host/standalone -fsyntax-only check where pulling the full
 * IDF header forest would be disproportionate. It mirrors the exact surface
 * gsp_config.c uses: portMUX_TYPE, portMUX_INITIALIZER_UNLOCKED and the
 * two critical-section calls (expanded by the riscv multi-core port to
 * xPortEnterCriticalTimeout(mux, -1) / vPortExitCriticalMultiCore(mux) —
 * the same pair the archive object references).
 */
#pragma once

#include <stdint.h>

#ifdef GSP_RECON_FREERTOS_SHIM
typedef struct {
    volatile uint32_t owner;
    uint32_t count;
} gsp_shim_port_mux_t;
#define portMUX_TYPE gsp_shim_port_mux_t
#define portMUX_INITIALIZER_UNLOCKED { 0xB33FFFFFU, 0U }
extern uint32_t xPortEnterCriticalTimeout(void *mux, int32_t timeout);
extern void vPortExitCriticalMultiCore(void *mux);
#define portENTER_CRITICAL(mux) ((void)xPortEnterCriticalTimeout((mux), -1))
#define portEXIT_CRITICAL(mux)  (vPortExitCriticalMultiCore((mux)))
#endif
