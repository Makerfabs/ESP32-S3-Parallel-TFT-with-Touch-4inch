/* board_pins.h — the boards one image runs on, told apart at boot over I2C
 * (display_port_init; SDA / SCL, the QSPI data lines and LCD_CS are shared):
 *
 * Waveshare ESP32-S3-Touch-AMOLED-1.8 (V1: SH8601 + FT3168; V2: CO5300 +
 * CST816). Sources: Waveshare esp-idf examples and the official Arduino
 * variant. VERIFY I2C SDA/SCL on the bench: Waveshare's own code says
 * SDA=15/SCL=14, the Arduino variant says the reverse.
 *
 * Waveshare ESP32-S3-Touch-AMOLED-1.75C (2026-10-01; ROUND 466x466 CO5300 +
 * CST9217). Sources: resources/ESP32-S3-Touch-AMOLED-1.75C/ (the schematic's
 * GPIO table) and Waveshare's BSP (waveshare/esp32_s3_touch_amoled_1_75c).
 * No IO expander - the resets are GPIOs - no RTC chip, no SD card; an ES7210
 * microphone ADC the 1.8 does not have (its I2C address is how the board is
 * recognized). PMIC, IMU, codec, amp and every audio pin: as on the 1.8.
 *
 * Waveshare ESP32-S3-Touch-AMOLED-2.06, the WATCH (2026-10-02; 410x502
 * CO5300 + FT3168, the 1.8's panel family a size up; worn, so its own build
 * is a PORTRAIT 410x502 tank, the panel unturned). Sources: resources/ESP32-S3-Touch-AMOLED-2.06-Watch/ (schematic,
 * wiki page) and Waveshare's BSP (waveshare/esp32_s3_touch_amoled_2_06).
 * No IO expander: the resets are GPIOs 8 and 9 - the pins the 1.8 plays its
 * I2S bit clock and data on, so the AUDIO PINS differ here (audio_port) and
 * the 1.8's would hold the panel in reset. An ES7210 like the 1.75C's, and an
 * RTC chip unlike it: no expander + ES7210 + RTC = the watch. DSI_PWR_EN is
 * not a GPIO: it is pulled up to ALDO2, so that rail IS the panel's power
 * switch. PWR key sense on GPIO 10 (SYS_OUT), an SD slot (1/2/3/17) and a
 * vibration motor (GPIO 18, fed from ALDO3) the tank does not use.
 *
 * Waveshare ESP32-S3-Touch-AMOLED-2.16, the SQUARE (2026-10-12; 480x480
 * CO5300 + CST9220, a desk box with the USB at its foot). Sources:
 * resources/ESP32-S3-Touch-AMOLED-2.16/ (schematic, wiki page) and Waveshare's
 * BSP (waveshare/esp32_s3_touch_amoled_2_16: the init sequence, the touch
 * driver = the 1.75C's CST9217 family). No expander: resets on GPIOs 39 / 40;
 * the clock on 38 like the 1.75C; an ES7210 and an RTC like the watch - the
 * same I2C signature, so it is told from the watch by its touch chip
 * (CST92xx at 0x5A, the watch's FT3168 at 0x38). The panel's 3V3 is VCC3V3
 * (no rail to cut, as the 1.75C) with DSI_PWR_EN pulled up. Audio pins as the
 * 1.8's but the master clock on GPIO 42 (16 is SYS_OUT, the PWR key sense).
 *
 * Waveshare ESP32-S3-Touch-AMOLED-1.75 (and -B, the same board in a plastic
 * case; -G adds a GPS), 2026-10-17, BETA - no board on the bench: a keeper
 * (Bryan) has the -B. Sources: resources/ESP32-S3-Touch-AMOLED-1.75/ (the
 * schematic's GPIO table) and Waveshare's HARDWARE_REFERENCE for it. The
 * 1.75C's panel (CO5300 466 round) and touch (CST9217 at 0x5A, INT 11) with
 * the clock on 38, but its resets on 39 / 40 (the square's numbers; 1 / 2 / 3
 * are an SD slot here), a TCA9554 at 0x20 like the 1.8's - P3 RTC_INT,
 * P4 SYS_OUT (the PWR key sense), P5 AXP_IRQ, P6 QMI_INT1, P7 GPS_RST, all
 * inputs: no resets on it - an RTC (PCF85063) unlike the 1.75C, an ES7210
 * on A3V3 = ALDO1 (the 1.75C's trap: off, it clamps the bus) and the audio
 * master clock on 42. Told from the 1.8 by the ES7210: expander + ES7210.
 * Before this, the board took the 1.8's path: wrong clock pin, its panel
 * reset never driven, and the 1.8's rail trim cut ALDO1 - a dark glass. */
#ifndef BOARD_PINS_H
#define BOARD_PINS_H
#define PIN_LCD_CS        12
#define PIN_LCD_PCLK      11
#define PIN_LCD_DATA0     4
#define PIN_LCD_DATA1     5
#define PIN_LCD_DATA2     6
#define PIN_LCD_DATA3     7
#define PIN_I2C_SDA       15
#define PIN_I2C_SCL       14
#define PIN_TP_INT        21
#define I2C_ADDR_EXPANDER 0x20     /* TCA9554: bit0 LCD_RST, bit1 DSI_PWR_EN, bit2 TOUCH_RST, bit7 SD_CS */
#define I2C_ADDR_FT3168   0x38     /* V1 touch */
#define I2C_ADDR_CST816   0x15     /* V2 touch (probe => V2 board) */
#define PANEL_W           368      /* native portrait */
#define PANEL_H           448
#define V2_PANEL_X_GAP    0x10

/* ---- the 1.75C ---- */
#define R_PIN_LCD_PCLK    38
#define R_PIN_LCD_RST     1
#define R_PIN_LCD_TE      13       /* unused */
#define R_PIN_TP_RST      2
#define R_PIN_TP_INT      11
#define R_PIN_IMU_INT1    21       /* unused */
#define R_PIN_PWR_SENSE   3        /* SYS_OUT: high while the PWR key is down (unused: the PMIC is asked, as on the 1.8) */
#define I2C_ADDR_ES7210   0x40     /* the microphone ADC (probe, with no expander => the 1.75C). Its BASE: AD0 / AD1 put it at 0x40 + 0..3
                                      (a 1.75C rev 1.1 answers at 0x42) - the probe tries all four (board_probe.h), board_es7210_addr() says which */
#define I2C_ADDR_CST9217  0x5A
#define R_PANEL           466      /* round: 466 across, the corners of the square are not there */
#define R_PANEL_X_GAP     6

/* ---- the 2.06 watch ---- */
#define W_PIN_LCD_RST     8
#define W_PIN_TP_RST      9
#define W_PIN_TP_INT      38       /* unused: polled, like the others */
#define W_PIN_LCD_TE      13       /* unused */
#define W_PIN_PWR_SENSE   10       /* SYS_OUT: high while the PWR key is down */
#define W_PIN_I2S_BCLK    41
#define W_PIN_I2S_DOUT    40       /* ESP -> codec DSDIN */
#define W_PIN_MOTOR       18       /* unused (pulled off on the board) */
#define I2C_ADDR_RTC      0x51     /* PCF85063: the 1.8 and the watch have one, the 1.75C does not */
#define W_PANEL_W         410      /* native portrait */
#define W_PANEL_H         502
#define W_PANEL_X_GAP     0x16

/* ---- the 2.16 square ---- */
#define S_PIN_LCD_PCLK    38
#define S_PIN_LCD_RST     39
#define S_PIN_TP_RST      40
#define S_PIN_TP_INT      11       /* unused: polled */
#define S_PIN_LCD_TE      13       /* unused (the RTC's INT shares the number on the wiki table: TE is on the panel header) */
#define S_PIN_PWR_SENSE   16       /* SYS_OUT: high while the PWR key is down */
#define S_PIN_I2S_MCLK    42
#define S_PIN_KEY3        18       /* the user button (unused) */
#define S_PANEL           480
#define S_PANEL_X_GAP     0

/* ---- Makerfabs ESP32-S3 Parallel TFT with Touch 4.0in (ST7701 RGB) ----
 * Pin map transcribed from the supplied Makerfabs LovyanGFX example and
 * factory test. This is a separate 480x480 target from the Waveshare square. */
#define MF_PIN_LCD_CS       1
#define MF_PIN_LCD_SCLK    12
#define MF_PIN_LCD_MOSI    11
#define MF_PIN_LCD_DE      45
#define MF_PIN_LCD_VSYNC    4
#define MF_PIN_LCD_HSYNC    5
#define MF_PIN_LCD_PCLK    21
#define MF_PIN_LCD_B0       6
#define MF_PIN_LCD_B1       7
#define MF_PIN_LCD_B2      15
#define MF_PIN_LCD_B3      16
#define MF_PIN_LCD_B4       8
#define MF_PIN_LCD_G0       0
#define MF_PIN_LCD_G1       9
#define MF_PIN_LCD_G2      14
#define MF_PIN_LCD_G3      47
#define MF_PIN_LCD_G4      48
#define MF_PIN_LCD_G5       3
#define MF_PIN_LCD_R0      39
#define MF_PIN_LCD_R1      40
#define MF_PIN_LCD_R2      41
#define MF_PIN_LCD_R3      42
#define MF_PIN_LCD_R4       2
#define MF_PIN_TP_SDA      17
#define MF_PIN_TP_SCL      18
#define MF_PIN_TP_RST      38
#define MF_PANEL_W        480
#define MF_PANEL_H        480
#define MF_PIN_BACKLIGHT   44       /* Makerfabs brightness example: active-low PWM backlight */
#define MF_PIN_SLEEP_UNUSED 13      /* RTC-capable SD-MISO is unused by this build; GPIO0 is the RGB G0 output */
#define MF_PIN_I2S_DOUT    19
#define MF_PIN_I2S_BCLK    20
#define MF_PIN_I2S_LRCK    46
/* ---- the P4 HOME TANK (Waveshare ESP32-P4-WIFI6-Touch-LCD-10.1, 2026-10-12) ----
 * Its own target and image (TANK_P4): nothing is probed to tell it apart.
 * Sources: Waveshare's BSP (waveshare/esp32_p4_wifi6_touch_lcd_x 2.0.3) and
 * resources/ESP32-P4-Touch-LCD-10.1/. A 10.1" IPS over two MIPI-DSI lanes
 * (JD9365), a GT911-class touch sharing the panel's reset, the C6 radio over
 * SDIO (not driven yet), ES8311 + ES7210 + a speaker amp, a backlight on PWM.
 * No PMIC, no IMU, no RTC chip, no expander. The BOOT key is the P4's own
 * strapping pin, 35 (not 0). The native USB is not wired to a port: the
 * console is UART0 through the CH343. */
#define P4_PIN_I2C_SDA    7
#define P4_PIN_I2C_SCL    8
#define P4_PIN_LCD_RST    27       /* the touch chip's reset too */
#define P4_PIN_LCD_BL     26       /* backlight (LEDC PWM) */
#define P4_PIN_I2S_MCLK   13
#define P4_PIN_I2S_BCLK   12
#define P4_PIN_I2S_WS     10
#define P4_PIN_I2S_DOUT   9        /* ESP -> codec DSDIN */
#define P4_PIN_I2S_DIN    11       /* codec -> ESP (unused) */
#define P4_PIN_AMP_EN     53
#define P4_PIN_BOOT       35
#define I2C_ADDR_GT911    0x5D     /* or 0x14, by the chip's INT level at reset */
#define I2C_ADDR_GT911_ALT 0x14
#ifdef TANK_TAB5_HW
/* ---- the SMALL HOME TANK (M5Stack Tab5, 2026-10-19) ----
 * The same P4 (but silicon v1.x: its own image), its own board. Sources: M5's
 * factory firmware (github.com/m5stack/M5Tab5-UserDemo, platforms/tab5:
 * the BSP component m5stack_tab5 and esp_lcd_st7121) and resources/M5Stack-Tab5/.
 * A 5" 720 x 1280 IPS over two DSI lanes at 965 Mbps, in THREE revisions told
 * apart by the touch chip: ILI9881C + GT911 at 0x14 (before 2025-10-14),
 * ST7123 at 0x55 (its register 0 reads 3), ST7121 at 0x55 (reads 1, from
 * 2026-04-28). The ST712x are display + touch in one chip (TDDI). The resets,
 * the speaker amp, the C6's power and the charger hang on two PI4IOE5V6408
 * expanders; ES8388 + ES7210, BMI270, RX8130CE, INA226 share the bus. The
 * console is the P4's own USB serial/JTAG on the Type-C. */
#define P4_PIN_LCD_BL_TAB5 22      /* backlight (LEDC PWM) */
#define TAB5_PIN_I2C_SDA  31
#define TAB5_PIN_I2C_SCL  32
#define TAB5_PIN_TP_INT   23       /* unused: polled */
#define I2C_ADDR_IOX1     0x43     /* P0 antenna switch, P1 SPK_EN, P2 EXT5V_EN, P4 LCD_RST, P5 TP_RST, P6 CAM_RST, P7 HP_DET (in) */
#define I2C_ADDR_IOX2     0x44     /* P0 WLAN_PWR_EN, P3 USB5V_EN, P4 PWROFF_PULSE, P5 nCHG_QC_EN, P6 CHG_STAT (in), P7 CHG_EN */
#define I2C_ADDR_ST712X   0x55
#define P4_PANEL_W        720      /* native portrait */
#define P4_PANEL_H        1280
#define P4_DSI_LANES      2
#define P4_DSI_MBPS       965
#elif defined(TANK_P4_LCD7)
/* ---- BETA (2026-11-22): the Waveshare ESP32-P4-WIFI6-Touch-LCD-7 ----
 * The 10.1's board (Waveshare's BSP 2.0.3 has ONE pin map for the three sizes,
 * and their one schematic one "7/8/10.1inch Display" connector) with a 7"
 * 720 x 1280 ILI9881C panel at 1000 Mbps a lane, two lanes, and a panel
 * controller on the I2C bus at 0x45 that switches the panel's power and sets
 * its backlight (Waveshare's esp_lcd_ili9881c 2.0.0 writes it before the
 * panel starts). NOT SEEN ON A BOARD: docs/board-p4-7-8-beta.md. NOT the -7B. */
#define P4_PANEL_W        720      /* native portrait: the Tab5's 1280 x 720 world turned onto it */
#define P4_PANEL_H        1280
#define P4_DSI_LANES      2
#define P4_DSI_MBPS       1000
#define I2C_ADDR_LCD7_MCU 0x45     /* 0x95 power bits, 0x96 backlight 0..255, 0x97 size, 0x98 id, 0x99 version */
#else                              /* the 10.1, and (BETA) the 8 inch: the same 800 x 1280 grid, rate and lanes in Waveshare's BSP */
#define P4_PANEL_W        800      /* native portrait: the tank's 640 x 400 is turned and doubled onto it */
#define P4_PANEL_H        1280
#define P4_DSI_LANES      2
#define P4_DSI_MBPS       1500
#endif
#define P4_DSI_LDO_CHAN   3        /* LDO_VO3 feeds VDD_MIPI_DPHY (both boards) */
#define P4_DSI_LDO_MV     2500

/* ---- the 1.75 / 1.75-B (expander, RTC, SD slot): the 1.75C's panel otherwise ---- */
#define B_PIN_LCD_RST     39
#define B_PIN_TP_RST      40
#define B_PIN_I2S_MCLK    42
#endif
