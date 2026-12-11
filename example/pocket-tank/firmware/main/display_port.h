/* display_port.h — the ONLY platform-specific seam for the renderer.
 * The tank renders into an RGB565 buffer (common/render.c); this port ships
 * it to the panel. QEMU/bring-up: stub. Track 4: SH8601 over QSPI (V1 board)
 * or CO5300 (V2), rotated 90 degrees so the tank is landscape 448x368. */
#ifndef DISPLAY_PORT_H
#define DISPLAY_PORT_H
#include <stdint.h>
#include <stdbool.h>

bool display_port_init(void);
/* push a full TANK_W x TANK_H RGB565 frame; may return before DMA completes */
void display_port_flush(const uint16_t *fb);
void display_port_flush_prof(int64_t *wait_us, int64_t *send_us);   /* since the last call: waiting on the wire, inside the send */
/* the asynchronous flush (2026-10-23): the frame leaves on a flush task (the stripes copied out of PSRAM by GDMA, swapped in
 * internal RAM, sent by the SPI DMA) while the next frame renders. flush_async hands a frame over (false: not available, or a
 * clear is owed - flush it the plain way); `done` is called on the flush task once the frame has left. flush_wait blocks until
 * no flush of fb (NULL: of any frame) is in flight - before a buffer is written again. */
bool display_port_flush_async(const uint16_t *fb, void (*done)(const uint16_t *fb, void *arg), void *arg);
void display_port_flush_wait(const uint16_t *fb);
void display_port_flush_async_prof(int64_t *task_us, int *frames, int64_t *copy_us);   /* since the last call: the task's time, its frames, waiting on the copies */
/* power the panel down for device sleep; display_port_wake (or a boot's
 * display_port_init) re-sequences it */
void display_port_sleep(void);
/* the watch's panel power (0.4.2 item 7): ALDO2 found off while awake -> on again, the panel re-inited, a W line; true
   when it healed. Asked by the tank task every 10 s while awake. Other boards: false */
bool display_port_panel_power_check(void);
uint32_t display_port_panel_heals(void);
/* the watch-dark work (0.4.3): REG 90 as watch_rails_on found it at boot (-1: not read) - the black box keeps it;
   whether the panel came up; and, on the watch's image with no panel, whether the board's chips answer now (main restarts) */
int  display_port_boot_reg90(void);
bool display_port_panel_up(void);
bool display_port_board_back(void);
void display_port_panel_rail_test_off(void);   /* director `panelrail off`: the test */
/* re-power and re-init the panel after display_port_sleep, without reboot */
void display_port_wake(void);
/* true = present the frame rotated 180 degrees (device held upside down) */
void display_port_set_inverted(bool inverted);
/* the picture's quarter turns clockwise, 0..3 (tank_orient): 2 is the flip
 * above; 1 and 3 only where display_port_quarters (the square's and the
 * pendant's own builds, 0.3.9.3) - elsewhere a side is ignored */
void display_port_set_quarter(int q);
bool display_port_quarters(void);
/* director `turn`: try another MADCTL / gap for a side (-1 keeps one), and read them back */
void display_port_side_tune(int madctl, int gx, int gy);
void display_port_side_info(int *madctl, int *gx, int *gy, bool *on);
void display_port_probe(bool on);   /* director `turn probe on|off`: the edges' colour bands (display_port_sh8601.c) */
/* panel brightness 0..255 (DCS 0x51; the init sequence starts at 255). Kept
 * across display_port_wake, which re-inits the panel. */
void    display_port_set_brightness(uint8_t level);
uint8_t display_port_brightness(void);
/* the ROUND board (Waveshare 1.75C, 466 px across), known once
 * display_port_init has probed the I2C bus. The tank is still the 448x368
 * frame; the port presents it on the round glass one of two ways:
 *   FIT  - 4 panel px for 5 of the tank's (area-filtered): 360x296, the whole
 *          frame inside the circle, corners and all
 *   FULL - px for px, centered: the circle crops the frame's four corners
 * display_port_panel_to_tank turns a touch on the panel into the tank px
 * under it as if the picture were upright (the view included; the touch port
 * turns it after its calibration, 2026-10-02; it may land outside the frame -
 * the caller clamps). */
enum { DISPLAY_VIEW_FIT, DISPLAY_VIEW_FULL };
bool board_is_round(void);
/* the round board before a deep sleep: the panel's reset held high (it stays
 * in its sleep-in or deep standby), the touch chip's held low (or high, asleep
 * by its own command), the panel's chip select held
 * high - every other digital pad is isolated by the deep-sleep hold. A boot's
 * display_port_init lets them go. No-op on the 1.8 (its expander holds them). */
void display_port_deep_sleep_pins(bool tp_awake_high);   /* tp_awake_high: the touch chip took its own sleep - hold its reset HIGH, not low */
void display_port_deep_sleep_bus(void);   /* the round board: the QSPI clock + data lines driven low and held - a powered panel's inputs never float */
void display_port_deep_standby(void);   /* the CO5300's 4Fh deep standby (~3 uA vs sleep-in's ~135); only a reset ends it */
bool board_has_expander(void);                  /* the 1.8, positively: its IO expander answered (and no ES7210 - the 1.75 has both) */
uint8_t board_es7210_addr(void);                /* the address the ES7210 mic ADC answered at (0x40..0x43, board_probe.h), 0 = none (0.4.2) */
void board_sd_select(bool on);                  /* the 1.8's TF card select (EXIO7), for sd_spike.c; nothing on the other boards */
/* the 1.75 / 1.75-B (BETA, 2026-10-17): the round board with an expander, an
 * RTC and its resets on 39 / 40. board_is_round() is true on it too. */
bool board_is_175(void);
/* the WATCH (Waveshare 2.06, 410 x 502 portrait), with GPIO resets like the
 * round board's. Its own build (TANK_WATCH) is a portrait tank that IS the
 * panel, sent unturned; the rectangle image still runs on it the 1.8's way -
 * its 448 x 368 frame turned 90 degrees, centred in the glass. */
bool board_is_watch(void);
/* the SQUARE (Waveshare 2.16, 480 x 480), GPIO resets like the round board's;
 * its own build (TANK_SQUARE) is a tank that IS the panel, sent unturned */
bool board_is_square(void);
/* Makerfabs ESP32-S3 + ST7701 RGB board (same 480x480 geometry, different hardware). */
bool board_is_makerfabs(void);
/* the boot's chip probe has run (0.3.9.3): before it, board_port_hw() (progression.h)
 * cannot tell - the installer's early question waits for it (director.c) */
bool board_port_probed(void);
void display_port_set_madctl(uint8_t v);         /* the square: the panel's orientation register (0x36), live */
uint8_t display_port_madctl(void);
int  board_pwr_sense_pin(void);                 /* the GPIO that is high while the PWR key is down (the 1.75C: 3, the watch: 10), -1 = none */
/* a portrait panel bigger than the frame (the rectangle image on the watch):
 * where the frame's corner sits on the panel, in panel px (0, 0 otherwise) */
void display_port_frame_origin(int *px, int *py);
void display_port_set_view(int view);
int  display_port_view(void);
void display_port_panel_to_tank(int px, int py, float *tx, float *ty);
#endif
