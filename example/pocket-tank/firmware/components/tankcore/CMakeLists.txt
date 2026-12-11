# Platform-agnostic reflex layer + renderer + progression, shared verbatim with
# sim/ via ../../../common, plus this platform's implementation of the
# progression ports (NVS + wall clock). The ports live here, not in main, so
# the static-archive link order resolves (tankcore -> nvs_flash).
set(COMMON ${CMAKE_CURRENT_LIST_DIR}/../../../common)
idf_component_register(
    SRCS "${COMMON}/tank.c" "${COMMON}/advisor.c" "${COMMON}/render.c" "${COMMON}/backgrounds.c" "${COMMON}/icons.c" "${COMMON}/vicons.c" "${COMMON}/icons4.c" "${COMMON}/progression.c" "${COMMON}/setup.c"
         "${COMMON}/audio.c" "${COMMON}/notice.c" "${COMMON}/sounds.c" "${COMMON}/battery.c" "${COMMON}/update.c" "${COMMON}/wifi_nets.c" "${COMMON}/advanced.c" "${COMMON}/shelf.c" "${COMMON}/boot_show.c" "${COMMON}/passport.c" "${COMMON}/link.c" "${COMMON}/tank_link.c" "${COMMON}/collection.c" "${COMMON}/gift.c" "${COMMON}/sdgift.c" "${COMMON}/swap.c" "${COMMON}/jelly.c" "${COMMON}/octo.c" "${COMMON}/octopus.c" "${COMMON}/school.c" "${COMMON}/piranha_spike.c" "${COMMON}/lib_thumbs.c" "${COMMON}/lib_pics.c" "${COMMON}/xt_notice.c"
         "persist_port_esp.c" "rtc_port_pcf85063.c"
    INCLUDE_DIRS "${COMMON}" "."
    PRIV_REQUIRES nvs_flash esp_driver_i2c esp_partition
)
# POP_CAP (the keeper's 5-fish cap) is common/tank.h's, the same for the sim and every board: never defined here
# (tank.h stops a build that does). N_FISH_MAX stays 6, the array bound.
target_compile_options(${COMPONENT_LIB} PRIVATE -O2 -ffast-math)
# the frame's fine split on the glass (measurement builds only: `PT_PERF=1 idf.py ...`; never a release build)
if(DEFINED ENV{PT_PERF})
    target_compile_definitions(${COMPONENT_LIB} PUBLIC PT_PERF)
endif()
# THE APP'S ROOM (0.4.2): the code that never draws a pixel or runs the model - the save, the shelf's books, the tank
# link and its gifts, the passport's data, ADVANCED - is compiled for size (~25 KB of the app slot); the renderer, the
# reflexes and the setup page keep -O2 (a frame never waits on these). Source options come after the target's -O2.
set_source_files_properties("${COMMON}/progression.c" "${COMMON}/advanced.c" "${COMMON}/shelf.c" "${COMMON}/passport.c"
    "${COMMON}/link.c" "${COMMON}/tank_link.c" "${COMMON}/collection.c" "${COMMON}/gift.c" "${COMMON}/sdgift.c" "${COMMON}/swap.c"
    PROPERTIES COMPILE_OPTIONS "-Os")
# (0.4.4, the big screens' Wi-Fi: lwIP joins the radio image) the saved networks, the save's flash port and the clock
# chip's are cold too (the 0.4.3 size report's cut 6), and the battery's sums, the notices' (a few lines a frame at most)
# and the shelf notice's (Strato 11-27, "size cuts, checked for frame rate"): for size in the radio image only
if(CONFIG_POCKET_TANK_RADIO_HOSTED)
    set_source_files_properties("${COMMON}/wifi_nets.c" "persist_port_esp.c" "rtc_port_pcf85063.c" "${COMMON}/battery.c" "${COMMON}/notice.c"
                                "${COMMON}/xt_notice.c" PROPERTIES COMPILE_OPTIONS "-Os")
endif()
# (0.4.4, Strato 11-27: "size cuts, checked for frame rate") the setup pages' code (the welcome, the name wheel, the
# placement page, the lab, the reveal) for size on the 10.1's radio image only (the Tab5 has the room; ~13.8 KB): these
# pages are drawn over the live tank every frame, so this goes in ONLY if the bench's step 10 shows no drop
# (docs/home-wifi-bench-0.4.4.md). A commit of its own, to drop if it does.
if(CONFIG_POCKET_TANK_RADIO_HOSTED AND NOT CONFIG_POCKET_TANK_TAB5)
    set_source_files_properties("${COMMON}/setup.c" PROPERTIES COMPILE_OPTIONS "-Os")
endif()
# the world's shape is compiled in (common/tank.h): the bowl for the round board.
# PUBLIC: every component that sees tank.h must see the same world.
if(CONFIG_POCKET_TANK_ROUND)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC TANK_ROUND)
endif()
# the frame in the panel's byte order on every board (2026-10-23, render.h PT_FB_SWAP): the SPI DMA
# sends it straight from PSRAM on the flush task; the sim builds without it (its pixel tests)
if(NOT CONFIG_POCKET_TANK_P4 AND NOT CONFIG_POCKET_TANK_MAKERFABS)   # Makerfabs RGB needs native RGB565 words; the SPI AMOLED needs byte-swapped frames
    target_compile_definitions(${COMPONENT_LIB} PUBLIC PT_FB_SWAP=1)
endif()
if(CONFIG_POCKET_TANK_WATCH)   # the watch's 410 x 502 portrait tank
    target_compile_definitions(${COMPONENT_LIB} PUBLIC TANK_WATCH)
endif()
if(CONFIG_POCKET_TANK_SQUARE)  # the square's 480 x 480 tank
    target_compile_definitions(${COMPONENT_LIB} PUBLIC TANK_SQUARE)
endif()
if(CONFIG_POCKET_TANK_MAKERFABS)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC TANK_MAKERFABS)
endif()
if(CONFIG_POCKET_TANK_P4)      # the P4 home tank's 640 x 400 world
    target_compile_definitions(${COMPONENT_LIB} PUBLIC TANK_P4)
endif()
if(CONFIG_POCKET_TANK_TAB5)    # the small home tank (M5Stack Tab5): the same world, 720 tall - and its own hardware (TANK_TAB5_HW: the
    target_compile_definitions(${COMPONENT_LIB} PUBLIC TANK_TAB5 TANK_TAB5_HW)   # firmware's ports; TANK_TAB5 alone is the 720-tall world)
endif()
if(CONFIG_POCKET_TANK_P4_LCD7) # BETA (2026-11-22): the Waveshare 7 inch - the Tab5's 720-tall world on Waveshare's board (docs/board-p4-7-8-beta.md)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC TANK_TAB5 TANK_P4_LCD7 TANK_P4_BETA)
endif()
if(CONFIG_POCKET_TANK_P4_LCD8) # BETA (2026-11-22): the Waveshare 8 inch - the 10.1's world and board, its own panel table
    target_compile_definitions(${COMPONENT_LIB} PUBLIC TANK_P4_LCD8 TANK_P4_BETA)
endif()

# the code-drawn icons (0.4.4): plain IEEE floats - not the component's -ffast-math, no fused multiply-adds - so a board
# draws the pixels the sim pins (--selftest-vicons; the boot log's "card icons: ... as the sim pins them" checks it once)
set_source_files_properties("${COMMON}/vicons.c" PROPERTIES COMPILE_OPTIONS "-fno-fast-math;-ffp-contract=off")
