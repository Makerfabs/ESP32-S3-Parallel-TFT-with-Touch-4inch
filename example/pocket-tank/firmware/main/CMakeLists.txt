set(SRCS main.c director.c brightness.c batlog.c codec_port.c advisor_llm_esp.c battery_port_axp2101.c imu_port_qmi8658.c
         update_mode.c model_trailer.c link_dev.c)
if(NOT CONFIG_POCKET_TANK_P4)   # THE BLACK BOX and THE I2C BUS GUARD (0.4.3): the pocket boards only. The big screens have never run them (blackbox.h)
    list(APPEND SRCS blackbox.c blackbox_ring.c i2c_guard.c)
else()                           # (0.4.4) the big screens: the breadcrumb alone, in RTC memory (blackbox_p4.c)
    list(APPEND SRCS blackbox_p4.c)
endif()
# Internet access is stubbed; ESP-NOW and its link spike keep the Wi-Fi driver for peer traffic.
list(APPEND SRCS net_port_stub.c link_spike.c link_port_espnow.c)
if(CONFIG_POCKET_TANK_DISPLAY_MAKERFABS_RGB)
    list(APPEND SRCS display_port_makerfabs.c)
elseif(CONFIG_POCKET_TANK_DISPLAY_SH8601)
    list(APPEND SRCS display_port_sh8601.c)
elseif(CONFIG_POCKET_TANK_DISPLAY_JD9365)   # the P4's DSI panel (its own target: the component below is built there only)
    list(APPEND SRCS display_port_jd9365.c)
else()
    list(APPEND SRCS display_port_stub.c)
endif()
if(CONFIG_POCKET_TANK_TOUCH_FT3168)
    list(APPEND SRCS touch_port_ft3168.c)
else()
    list(APPEND SRCS touch_port_stub.c)
endif()
if(CONFIG_POCKET_TANK_AUDIO_ES8311)
    list(APPEND SRCS audio_port_es8311.c)
else()
    list(APPEND SRCS audio_port_stub.c)
endif()
set(REQ tankcore llm esp_partition spi_flash esp_timer esp_driver_spi esp_driver_i2c esp_driver_i2s esp_driver_gpio esp_driver_usb_serial_jtag esp_lcd nvs_flash esp_app_format
        esp_wifi esp_netif esp_event app_update mbedtls bootloader_support fatfs sdmmc esp_driver_sdspi)
if(IDF_TARGET STREQUAL "esp32p4")   # the home tank: the PPA scales its frame, LEDC dims its backlight, UART0 is its console
    list(APPEND REQ esp_driver_ppa esp_driver_ledc esp_driver_uart esp_mm)
endif()
if(CONFIG_POCKET_TANK_DISPLAY_MAKERFABS_RGB)
    list(APPEND REQ esp_driver_ledc)
endif()
if("$ENV{PT_P4_RADIO}" STREQUAL "1")   # ... and, with its radio, the hosted stack (firmware/radio: the components come in with this alone)
    list(APPEND REQ pt_radio_deps esp_hosted esp_wifi_remote)
endif()
idf_component_register(
    SRCS ${SRCS}
    INCLUDE_DIRS "."
    REQUIRES ${REQ}
    EMBED_FILES "tokenizer.bin" "../../assets/sounds/sounds.bin"
)
# THE POWER BENCH (0.4.4, docs/home-power-0.4.4.md): the console's `p4sleep` (the Waveshare boards) and `tab5off` (the
# Tab5) are measuring tools, not the keeper's: only a build asked for with PT_POWER_BENCH=1 carries them (about 6.7 KB on
# the 10.1). The flash scripts pass -DPT_POWER_BENCH=0|1 on every build (the cache's value is then never a stale one);
# a bare idf.py build keeps the folder's cached value. On: a warning at configure, POWER BENCH in the boot line, and
# every release packer refuses the image (tools/pt_boards.py refuse_bench_image).
if(DEFINED ENV{PT_POWER_BENCH})
    set(PT_POWER_BENCH "$ENV{PT_POWER_BENCH}" CACHE STRING "1: the power bench's console commands (never a release)" FORCE)
endif()
if("${PT_POWER_BENCH}" STREQUAL "1")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE TANK_POWER_BENCH=1)
    message(WARNING "pocket-tank: PT_POWER_BENCH=1 - director p4sleep / tab5off built in (a bench build, not for release)")
endif()
# THE APP'S ROOM (0.4.2): the serial console, the battery log, the update page's mode, the Wi-Fi port and the tank
# link's device side never draw a frame or run the model: compiled for size (tankcore's CMakeLists has the shared ones)
set_source_files_properties(director.c batlog.c update_mode.c net_port_stub.c link_dev.c blackbox.c blackbox_ring.c blackbox_p4.c PROPERTIES COMPILE_OPTIONS "-Os")
if(CONFIG_POCKET_TANK_RADIO_HOSTED)   # (0.4.4: lwIP joins the radio image) the radio's own cold files and the model's trailer, the
                                      # codec's start-up (the 0.4.3 size report's cut 4, without the battery, IMU and backlight polls;
                                      # not link_port_hosted.c, whose send and drain run every tick while linked)
    set_source_files_properties(radio_up.c radio_mem.c model_trailer.c codec_port.c PROPERTIES COMPILE_OPTIONS "-Os")
    # (Strato 11-27, "size cuts, checked for frame rate") the battery gauge's read (about once a second) and the backlight's
    set_source_files_properties(battery_port_axp2101.c brightness.c PROPERTIES COMPILE_OPTIONS "-Os")
endif()
# the board marker (net_port_esp.c, version.h PT_BOARD_MARKER_OFFSET): nothing
# references it - the download reads it back from flash - so it is kept by name
# or --gc-sections drops it (ESP-IDF's "custom structure" recipe, app_image_format)
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u pt_board_marker")
if(CONFIG_POCKET_TANK_RADIO_HOSTED)   # (0.4.3, 11-23) the hosted stack's big DMA buffers in PSRAM, not internal RAM (radio_mem.h)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=eh_host_port_dma_alloc_aligned" "-Wl,--wrap=eh_host_port_dma_alloc")
    # (0.4.4, docs/home-wifi-0.4.4.md) lwIP's start-up hands its sockets to the VFS whether or not anything uses them, and
    # that one call links the whole socket layer (~12 KB the 10.1's slot has not got). Nothing on a big screen opens a
    # socket (the time question is lwIP's raw UDP, net_port_esp.c): the call is a no-op there, and the layer stays out.
    # TAKE IT OUT before anything on a big screen opens a socket (the update check's HTTPS, stage 2).
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_vfs_lwip_sockets_register")
endif()
# THE BLACK BOX and THE I2C BUS GUARD (0.4.3, blackbox.h / i2c_guard.h): the panic handler and the I2C master driver's
# transaction calls wrapped (ESP-IDF build system, "wrapping functions"): the panic leaves its record, and every
# transaction - ours and esp_lcd's touch drivers' - is counted by chip address and serialized by one lock
# The pocket boards only, as the sources above
if(NOT CONFIG_POCKET_TANK_P4)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_panic_handler"
        "-Wl,--wrap=i2c_master_transmit" "-Wl,--wrap=i2c_master_multi_buffer_transmit" "-Wl,--wrap=i2c_master_transmit_receive"
        "-Wl,--wrap=i2c_master_receive" "-Wl,--wrap=i2c_master_probe" "-Wl,--wrap=i2c_master_bus_add_device" "-Wl,--wrap=i2c_master_bus_rm_device")
endif()
# THE I2C FAULT (0.4.4, docs/i2c-044-bench.md): director `i2cfault` holds a bus line low, as a stuck chip does. A bench
# build's only (-DPT_I2C_FAULT=1, the cache variable in ../CMakeLists.txt); never in a release image - it says BENCH BUILD
# at boot, and the release packers refuse an image holding its "i2cfault:" lines
if(NOT CONFIG_POCKET_TANK_P4 AND PT_I2C_FAULT)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE PT_I2C_FAULT=1)
    message(WARNING "pocket-tank: PT_I2C_FAULT=1 - director i2cfault built in (a bench build, not for release)")
endif()
