/* backlight_map.h - THE BIG SCREENS' BACKLIGHT FLOOR (0.4.4, 11-28): level -> LED PWM duty.
 *
 * Why: the keeper's level (brightness.c: slider 5..100 -> 12..255, x0.6 with the tank's light off) was squared
 * straight into the 10-bit duty, so the slider's low end and the light-off dimming reached duties the LED drivers
 * do not light at all: slider 20 = duty 40/1023 (the 8 inch is black, #help 11-27), slider 25 with the light off
 * = 22, slider 5 with the light off = 0 - dark on every big screen, the Tab5 too. A keeper there cannot see the
 * slider to get back. Now any level above 0 lands at or above the board's floor, the slider's whole range spread
 * between the floor and full; only 0 (a real sleep: display_port_sleep) turns the LED off. The floor lives here,
 * in the duty, so every saved level (0.4.3's included) is visible from the first frame after the update: nothing
 * to rewrite in NVS.
 *
 * The floors are one constant a board. The 10.1 and the Tab5: first guesses, to be measured on the glass with the
 * director's `bldty N` (raw duty, display_port_jd9365.c). The 8 and 7 inch: nobody here has one, so higher - the
 * 8 inch was black at 40 and lit at 63 in the keeper's report; 96 stands well above that. The 7 inch's panel
 * controller (0x45, register 0x96, 0..255) gets its own floor the same way.
 * Pure arithmetic, no ESP-IDF: firmware/host_test/backlight_host.c checks it on the Mac. */
#ifndef BACKLIGHT_MAP_H
#define BACKLIGHT_MAP_H
#include <stdint.h>

#define BL_DUTY_MAX      1023u      /* LEDC 10 bit */
#define BL_FLOOR_P4_101    64u      /* the 10.1 (measure: `bldty`) */
#define BL_FLOOR_P4_BETA   96u      /* 8 inch (Bananna 11-29, `bldty`): blank at 25, visible from 30, light on and off; 96 kept. 7 inch: the same 96, assumed from the 8 inch, not measured (Strato 11-29) */
#define BL_FLOOR_TAB5      64u      /* the Tab5 (measure: `bldty`) */
#define BL_FLOOR_LCD7_MCU  48u      /* the 7 inch's 0x96 (0..255): assumed with the 96 above, not measured (Strato 11-29) */

/* the PWM frequency (0.4.4, 11-28 on Strato's Tab5): the Tab5's GPIO 22 drives its ME2212 boost converter's ENABLE,
 * not a dimming input - at 5 kHz (and 1 or 20 kHz) the converter cannot follow and duties 20..1023 all look alike; at
 * 200 Hz full vs the floor read as ~80% vs ~40%, no flicker, and 100 Hz dims no further. Untested: a slow backlight
 * rate can band on a phone camera at low brightness - revisit only if a keeper reports it. Every other board stays
 * at 5 kHz. */
#define BL_FREQ_TAB5    200u
#define BL_FREQ_P4     5000u

#if defined(TANK_TAB5_HW)
#define BL_FREQ  BL_FREQ_TAB5
#else
#define BL_FREQ  BL_FREQ_P4
#endif

#if defined(TANK_TAB5_HW)
#define BL_FLOOR BL_FLOOR_TAB5
#elif defined(TANK_P4_LCD7) || defined(TANK_P4_LCD8)
#define BL_FLOOR BL_FLOOR_P4_BETA
#else
#define BL_FLOOR BL_FLOOR_P4_101
#endif

/* level 0 = off; 1..255 -> floor .. max, squared above the floor (a backlight is linear in light) */
static inline uint32_t bl_duty(uint8_t level, uint32_t floor, uint32_t max) {
    if (!level) return 0;
    return floor + (uint32_t)level * level * (max - floor) / (255u * 255u);
}
/* the 7 inch's panel controller: linear 0..255 above its floor */
static inline uint8_t bl_mcu(uint8_t level, uint32_t floor) {
    if (!level) return 0;
    return (uint8_t)(floor + (uint32_t)level * (255u - floor) / 255u);
}

void display_port_backlight_raw(int duty);   /* director `bldty N`: N/1023 straight to the LED, no floor (until the next level change) */
#endif
