# esp-gsp core — reconstruction build (Phase B)
# Produces libgsp_recon.a covering the reconstructed CUs; the archive-level
# acceptance (Phase B2) links this in place of prebuilt/libesp-gsp.a with
# stubs for the not-yet-reconstructed CUs.

cmake_minimum_required(VERSION 3.16)
project(gsp_recon C)

set(CMAKE_C_STANDARD 23)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Same flags family as the archive build (build-info.json: GCC, -O2, no LTO,
# function sections for per-symbol parity).
add_compile_options(-O2 -ffunction-sections -fdata-sections -fno-lto
                    -Wall -Wextra)

set(GSP_ROOT ${CMAKE_CURRENT_LIST_DIR}/..)

add_library(gsp_recon STATIC
    src/config/gsp_build_caps.c
    src/config/gsp_config_desc.c
    src/config/gsp_config.c
    src/codec/gsp_codec.c
    src/codec/gsp_codec_qoi.c
    src/codec/gsp_codec_rle16.c
    src/codec/gsp_codec_rle16_a8.c
    src/codec/gsp_codec_rle32.c
)

target_include_directories(gsp_recon
    PUBLIC  ${GSP_ROOT}/include
           ${CMAKE_CURRENT_LIST_DIR}/priv_include
)

# esp_gsp_project_config comes from the consumer build
# (cmake/esp_gsp_project_config.c.in + Kconfig) — not part of the archive.
# Declare it undefined here so the consumer build resolves it; for a
# standalone link check we provide a weak placeholder.
target_sources(gsp_recon PRIVATE src/config/project_config_stub.c)
target_link_options(gsp_recon INTERFACE "LINKER:--allow-multiple-definition")

if(NOT ESP_GSP_RECON_NO_LINKCHECK)
    # FreeRTOS critical-section symbols only exist under an IDF build; for a
    # host-side syntax/link check we allow undefined symbols here.
    target_link_options(gsp_recon PRIVATE "LINKER:--unresolved-symbols=ignore-all")
endif()
