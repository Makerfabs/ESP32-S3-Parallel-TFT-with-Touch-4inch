/* rtc_port_pcf85063.c — PCF85063 RTC (I2C 0x51) -> system wall clock.
 * At boot: if the RTC holds a plausible time, set the system clock from it.
 * A chip that STOPPED (its OS flag, or a year before 2024: a board with no
 * cell that was unplugged, or a first power-up) leaves the clock UNSET - 0
 * from clock_port_now_unix - and main.c gives it back the way the clockless
 * 1.75C gets its time: the internet at boot (the time away lived from the
 * save), or the save's own stamp (rtc_port_seed; the stretch is owed). It
 * used to seed BUILD TIME here and write it into the chip (2026-08 .. 0.3.8):
 * older than any save, so a battery-less tank unplugged for the night woke
 * with nothing lived - "unplugging 7+ hours doesn't count as a full night's
 * sleep" (abumaia on Discord, 2026-10-24) - and a wrong clock for good, since
 * a board with a chip never asked the internet. rtc_port_store writes the
 * system clock back into the chip once something has set it. The
 * progression save stamps clock_port_now_unix(); nothing else needs RTC. */
#include "rtc_port.h"
#include "rtc_judge.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_system.h"
#include <string.h>
#include <sys/time.h>
#include <time.h>

#ifdef TANK_TAB5_HW
/* THE TAB5 (0.4.4): its clock chip is an RX8130CE at 0x32 (common/rtc_judge.h has its registers). The same judge, the same
   STOPPED / UNKNOWN rules and the same callers in main.c as the pocket boards' PCF85063; only the registers differ. The
   chip runs on the board's standby supply whenever USB or the battery is there (VDD_STBY on the schematic, alive with the
   board off), and on its 70 mF supercap through a power cut - once rtc_rx_setup has switched the supercap in */
#define PCF85063_ADDR 0x32     /* (the chip's address: the name kept so the code below reads the same for both chips) */
#define REG_SECONDS   0x10     /* sec, min, hour, WEEK, day, month, year (BCD; the week one bit a day) */
#else
#define PCF85063_ADDR 0x51
#define REG_SECONDS   0x04     /* sec, min, hour, day, weekday, month, year (BCD) */
#endif
static const char *TAG = "rtc";
static i2c_master_dev_handle_t s_dev;
static bool s_stopped;                                /* the chip answered but had lost its time at this boot (stays set: the boot log tells it) */
static bool s_unread;                                 /* the chip did not answer the read at this boot: its time unknown, never written over */
static bool s_mode12;                                 /* (0.4.4) the chip was in 12-hour mode at this boot (rtc_judge.h RTCJ_CTL1_12H) */

#ifdef TANK_TAB5_HW
/* the chip's own steps are common/rtc_judge.h's (rtcj_rx_*), so the sim runs them against a pretend chip */
static bool rx_rd(void *ctx, uint8_t reg, uint8_t *v, int n) { (void)ctx; return i2c_master_transmit_receive(s_dev, &reg, 1, v, (size_t)n, 100) == ESP_OK; }
static bool rx_wr(void *ctx, uint8_t reg, const uint8_t *v, int n) {
    (void)ctx; uint8_t w[8];
    if (n < 1 || n > 7) return false;
    w[0] = reg; memcpy(w + 1, v, (size_t)n);
    return i2c_master_transmit(s_dev, w, (size_t)n + 1, 100) == ESP_OK;
}
static const rtcj_rx_bus_t s_rxb = { rx_rd, rx_wr, NULL };
static bool rtc_read_raw(void *ctx, uint8_t b[7]) { (void)ctx; return rtcj_rx_read((void *)&s_rxb, b); }
static void rtc_rx_setup(void) {
    int c1 = -1;
    const bool ok = rtcj_rx_setup(&s_rxb, &c1);
    const uint8_t f = rtcj_rx_last[0x0D];
    ESP_LOGI(TAG, "RTC chip RX8130CE: flags 0x%02x (%s%s%s) | supercap %s%s", f, f & RTCJ_RX_VLF ? "TIME LOST" : "time kept",
             f & 0x18 ? ", an alarm or timer had fired" : "", f & 0x80 ? ", backup low" : "",
             c1 < 0 ? "UNREAD" : (c1 & 0x30) == 0x30 ? "already on" : "switched on now (it was off: no time was kept through a power cut)",
             ok ? "" : " - a register write FAILED");
}
#else
static uint8_t bin2bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }
static bool rtc_read_raw(void *ctx, uint8_t b[7]) {  /* (rtc_judge.h's reader: the seven registers, sec .. year, BCD) */
    (void)ctx;
    uint8_t reg = REG_SECONDS;
    return i2c_master_transmit_receive(s_dev, &reg, 1, b, 7, 100) == ESP_OK;
}
#endif
static void rtc_read_pause(void) { esp_rom_delay_us(5000); }
#if !defined(TANK_TAB5_HW) && !defined(TANK_P4)
static bool pcf_rd(void *ctx, uint8_t reg, uint8_t *v, int n) { (void)ctx; return i2c_master_transmit_receive(s_dev, &reg, 1, v, (size_t)n, 100) == ESP_OK; }
static bool pcf_wr(void *ctx, uint8_t reg, const uint8_t *v, int n) {
    (void)ctx; uint8_t w[8];
    if (n < 1 || n > 7) return false;
    w[0] = reg; memcpy(w + 1, v, (size_t)n);
    return i2c_master_transmit(s_dev, w, (size_t)n + 1, 100) == ESP_OK;
}
#endif
static bool rtc_write(const struct tm *t) {
#ifdef TANK_TAB5_HW
    return rtcj_rx_set(&s_rxb, t->tm_year + 1900, t->tm_mon + 1, t->tm_mday, t->tm_hour, t->tm_min, t->tm_sec, t->tm_wday);
#else
    uint8_t w[8] = { REG_SECONDS, bin2bcd(t->tm_sec), bin2bcd(t->tm_min), bin2bcd(t->tm_hour),
                     bin2bcd(t->tm_mday), (uint8_t)t->tm_wday, bin2bcd(t->tm_mon + 1), bin2bcd(t->tm_year - 100) };
    return i2c_master_transmit(s_dev, w, sizeof w, 100) == ESP_OK;
#endif
}

static time_t build_unix(void) {                        /* "Aug 21 2026" "10:15:00" */
    static const char mon[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char ms[4] = {0}; int d = 1, y = 2026, hh = 0, mm = 0, ss = 0;
    sscanf(__DATE__, "%3s %d %d", ms, &d, &y); sscanf(__TIME__, "%d:%d:%d", &hh, &mm, &ss);
    struct tm t; memset(&t, 0, sizeof t);
    const char *m = strstr(mon, ms);
    t.tm_mon = m ? (int)((m - mon) / 3) : 0; t.tm_mday = d; t.tm_year = y - 1900;
    t.tm_hour = hh; t.tm_min = mm; t.tm_sec = ss;
    return mktime(&t);
}
void rtc_port_seed(int64_t not_before) {
    time_t at = build_unix();
    if (not_before > (int64_t)at) at = (time_t)not_before;
    struct timeval tv = { .tv_sec = at }; settimeofday(&tv, NULL);
    ESP_LOGI(TAG, "no RTC chip: the system clock starts at %s (it runs through deep sleep, not through a power cut)",
             not_before > 0 && (time_t)not_before == at ? "the save's stamp" : "the build time");
}
bool rtc_port_init(i2c_master_bus_handle_t bus) {
    i2c_device_config_t cfg = { .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = PCF85063_ADDR, .scl_speed_hz = 400000 };
    /* a board with no RTC chip (the round 1.75C): the system clock stays unset,
       so clock_port_now_unix says 0 = unknown - a build-time seed with nothing
       to keep it would read as a real clock and every flash as time away */
    if (bus && i2c_master_probe(bus, PCF85063_ADDR, 50) != ESP_OK) {
        ESP_LOGW(TAG, "no RTC chip on this board: the ESP32's own clock (%s)", time(NULL) > 1700000000 ? "still running from before this boot" : "unset: seeded once the save is loaded");
        return false;
    }
    if (!bus || i2c_master_bus_add_device(bus, &cfg, &s_dev) != ESP_OK) { ESP_LOGW(TAG, "no RTC"); return false; }
#ifndef TANK_TAB5_HW   /* (int-044 merge fix) the PCF85063's Control_1 only: the Tab5's RX8130 counts from 0x10 */
    {   /* (0.4.4) a chip left in 12-HOUR mode misreads by 8 or 12 hours (rtc_judge.h RTCJ_CTL1_12H): back to 24-hour, and its
           time is taken as lost - the internet (or the save, the stretch owed) sets it, and the store writes it back right */
#if !defined(TANK_P4)   /* (the boards with this chip: the 1.8, the watch, the square, the plain 1.75 / 1.75-B - the round image; the 1.75C has
                           none and is turned away by the probe above, before any of this) */
        /* (0.4.4 audit CK-1 and its review) the time marked STOPPED (the year to 2000) before the bit is cleared, so a chip
           whose time is never written back reads as stopped; the clock a soft restart kept dropped (it may be this chip
           misread); a deep-sleep wake's clock (this firmware's) written into the chip at once (rtc_judge.h) */
        uint8_t c1 = 0;
        const rtcj_rx_bus_t pb = { pcf_rd, pcf_wr, NULL };
        const int m12 = rtcj_pcf_mode12_fix(&pb, rtc_read_pause, &c1);
        if (m12 == RTCJ_M12_UNREAD) {   /* (0.4.4 audit R2-PW-1/2) Control_1 not read twice alike, or a value no chip holds: the chip
                                           left as it is and its time not read at this boot - as a chip that did not answer */
            s_unread = true;
            ESP_LOGW(TAG, "RTC chip: its control register gave no two reads alike or no real value (0x%02x): the clock is unset at this boot, the chip is left as it is", c1);
            return true;
        }
        if (m12 != RTCJ_M12_NONE) {
            s_mode12 = (c1 & RTCJ_CTL1_12H) != 0;     /* (STOP or EXT_TEST alone, left by RC8's write-back of a bad read: stopped, not 12-hour) */
            if (m12 == RTCJ_M12_CLEARED) s_stopped = true; else s_unread = true;
            const int64_t kept = (int64_t)time(NULL);
            const bool wake = esp_reset_reason() == ESP_RST_DEEPSLEEP;
            struct timeval tv = { .tv_sec = (time_t)rtcj_mode12_clock(kept, wake) };
            if (tv.tv_sec != kept) { settimeofday(&tv, NULL); if (kept > 1700000000) ESP_LOGW(TAG, "RTC chip in 12-HOUR mode or stopped: the clock this restart kept is dropped too (it may be the chip misread)"); }
            else if (m12 == RTCJ_M12_CLEARED && kept > 1700000000 && rtcj_unix_sane(kept)) {
                struct tm t; time_t tt = (time_t)kept; gmtime_r(&tt, &t);
                if (rtc_write(&t)) { s_stopped = false; ESP_LOGI(TAG, "RTC chip set going at a deep-sleep wake: written back from the kept clock (24-hour)"); }
            }
            ESP_LOGW(TAG, "RTC chip was %s (control 0x%02x); %s", s_mode12 ? "in 12-HOUR mode, its hours misread" : "STOPPED by its control register", c1,
                     m12 == RTCJ_M12_FAILED ? "a write failed, the clock is unset at this boot" : s_stopped ? "set going in 24-hour, its time taken as lost" : "set going in 24-hour, the time written back");
            return true;
        }
#else
        uint8_t reg = 0x00, c1 = 0;
        if (i2c_master_transmit_receive(s_dev, &reg, 1, &c1, 1, 100) == ESP_OK && (c1 & RTCJ_CTL1_12H)) {
            const uint8_t w[2] = { 0x00, (uint8_t)(c1 & ~RTCJ_CTL1_12H) };
            s_mode12 = true;
            if (i2c_master_transmit(s_dev, w, sizeof w, 100) == ESP_OK) s_stopped = true;
            else s_unread = true;                     /* (still in 12-hour mode: never written, as a chip that did not answer) */
            ESP_LOGW(TAG, "RTC chip was in 12-HOUR mode (control 0x%02x): its hours misread; %s", c1,
                     s_stopped ? "set back to 24-hour, its time taken as lost" : "the write failed, the clock is unset at this boot");
            return true;
        }
#endif
    }
#endif
    /* two reads that agree, the fields a real date (0.4.3, common/rtc_judge.h): one acknowledged read that came back wrong
       no longer sets the clock, and one read with the stop flag up no longer has the save's stamp written over the chip */
    int64_t u = 0; int reads = 0;
    const int r = rtcj_boot(rtc_read_raw, NULL, rtc_read_pause, &u, &reads);
#ifdef TANK_TAB5_HW
    if (reads > 0) rtc_rx_setup();                      /* (a chip that answered: its supercap and its interrupts, whatever its time) */
#endif
    if (r == RTCJ_UNKNOWN) {
        /* no answer three times, or reads that never agreed: UNKNOWN, not stopped (0.4 rc round two) - the clock stays unset
           as for a stopped chip, but main.c never seeds the save's older stamp into it (rtc_port_unread): it may hold good time */
        s_unread = true;
        if (reads < 3) ESP_LOGW(TAG, "RTC chip did not answer the read: the clock is unset at this boot, the chip is left as it is");
        else ESP_LOGW(TAG, "RTC chip: three reads, no two alike: the clock is unset at this boot, the chip is left as it is");
    } else if (r == RTCJ_OK) {
        struct timeval tv = { .tv_sec = (time_t)u };
        settimeofday(&tv, NULL);
        struct tm t; time_t tt = (time_t)u; gmtime_r(&tt, &t);
        ESP_LOGI(TAG, "system clock set from RTC: %04d-%02d-%02d %02d:%02d%s", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min,
                 reads > 2 ? " (one read of three disagreed)" : "");
    } else {
        /* the chip lost its power (no cell, the cable out; or a first power-up):
           the clock stays UNSET - the internet or the save's stamp sets it
           (main.c), then rtc_port_store puts it back into the chip */
        s_stopped = true;
        ESP_LOGW(TAG, "RTC chip STOPPED (it lost power): the clock is unset until the internet or the save gives it back");
    }
    return true;
}
bool rtc_port_stopped(void) { return s_stopped; }
bool rtc_port_unread(void) { return s_unread; }
bool rtc_port_mode12(void) { return s_mode12; }
bool rtc_port_store(void) {
    if (!s_dev) return true;                            /* no chip: the system clock is all there is */
    time_t now = time(NULL);
    if (now < 1704067200) return false;                 /* 2024-01-01: nothing worth keeping */
    struct tm t; gmtime_r(&now, &t);                    /* the clock is UTC throughout (mktime/gmtime pair: TZ is never set) */
    if (rtc_write(&t)) { ESP_LOGI(TAG, "RTC chip set from the system clock (%04d-%02d-%02d %02d:%02d)", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min); return true; }
    ESP_LOGW(TAG, "RTC chip: the write failed");
    return false;
}
bool rtc_port_wake_in(int minutes) {
#ifdef TANK_TAB5_HW
    if (!s_dev) return false;
    int64_t at = 0;
    const bool ok = rtcj_rx_alarm(&s_rxb, minutes, &at);
    if (ok) ESP_LOGI(TAG, "RTC chip: the wake alarm set %d min ahead (at %lld on the chip's clock)", minutes, (long long)at);
    else ESP_LOGW(TAG, "RTC chip: the wake alarm NOT set (a write failed, or the chip's time is not to be trusted)");
    return ok;
#else
    (void)minutes; return false;
#endif
}
