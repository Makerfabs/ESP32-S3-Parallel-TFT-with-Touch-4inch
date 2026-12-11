/* rtc_judge.h - what the boot makes of the clock chip's registers (0.4.3).
 *
 * The PCF85063's seven time registers (seconds .. year, BCD; bit 7 of the
 * seconds is its stop flag) are read at boot and the system clock is set from
 * them. Until 0.4.3 ONE read decided: a read that came back wrong but
 * acknowledged - a bit turned on the bus, the registers caught mid-carry -
 * set the clock to whatever it said, and the boot lived the difference
 * (a day field one too high is a day of grass, algae and hunger: C1704 on the
 * 1.8, 2026-11-20, "Weird RTC behavior" - not proven to be this, no log from
 * his board); and one read with the stop flag up had the save's older stamp
 * written over a chip that may have held good time.
 *
 * Now two reads must tell the same story, and the fields must be a date:
 *   - OK:      two reads, both running, both a real date from 2024 on, at most
 *              RTCJ_AGREE_S apart. The second one's time is the clock.
 *   - STOPPED: two reads that both say the chip lost its time (the stop flag,
 *              a year before 2024, or fields that are no date). As before:
 *              the clock is unset, the internet or the save gives it back and
 *              that is written into the chip.
 *   - UNKNOWN: no answer, or reads that do not agree after a third. As a chip
 *              that did not answer (0.4 rc round two): the clock is unset at
 *              this boot and the chip is NEVER written over - it may hold
 *              good time.
 * Pure, so the sim drives it (--selftest-rtc-judge); rtc_port_pcf85063.c is
 * the only caller on a board. */
#ifndef RTC_JUDGE_H
#define RTC_JUDGE_H
#include <stdbool.h>
#include <stdint.h>

enum { RTCJ_UNKNOWN = -1, RTCJ_STOPPED = 0, RTCJ_OK = 1 };
/* (0.4.4) Control_1 (register 0x00) bit 1, 12_24: 1 = the chip counts in 12-HOUR mode (hours 1..12, bit 5 = PM). Every
 * read here is 24-hour, so such a chip's afternoon reads 8 hours late (2:44 PM = 0x22 = "22:44"), its 12 AM hour 12 late,
 * and 4 PM .. 12 PM come back as no date at all. C1704's 1.8 read 7 h 58 min ahead at 14:44 UTC (11-21) and 19 h 58 min
 * (11-24, 8 + 12) - what a 12-hour chip, its misreads written back into it, would show. Nothing in the firmware sets the
 * bit (another program on the board may have); the boot clears it and takes the chip's time as lost (rtc_port_pcf85063.c) */
#define RTCJ_CTL1_12H 0x02
#define RTCJ_AGREE_S 2                  /* two reads 5 ms apart: a second may turn between them */
#define RTCJ_YEAR_MIN 2024
/* (0.4.4) THE YEAR CAP: a chip's year more than RTCJ_YEAR_AHEAD past the build's own year is not a time this firmware
 * can have lived to: a chip never set (the Tab5 on Strato's bench, 11-28: VLF clear, the flags "time kept", and the
 * year 2044) - judged as a chip that lost its time, so the internet or the save gives the clock back. The build's year
 * is the compiler's __DATE__ ("Nov 28 2026"). TEN years: past the cap even a RIGHT clock reads as never set on every board
 * (each boot seeds back to the save's stamp, a power-off is never lived, the network's time reads 0) - it degrades, it
 * does not corrupt, but a tank is kept for years without an update, so the horizon is long; a 2026 build still refuses
 * 2044 (the Tab5's never-set chip, 18 years ahead). The save's stamp is held to the same cap where the clock is given
 * back from it (main.c, rtcj_seed_stamp), and the running clock (clock_port_now_unix) too: a year a never-set chip gave
 * the run before survives a restart or a flash in RTC memory. */
#define RTCJ_YEAR_AHEAD 10
#define RTCJ_BUILD_YEAR ((__DATE__[7] - '0') * 1000 + (__DATE__[8] - '0') * 100 + (__DATE__[9] - '0') * 10 + (__DATE__[10] - '0'))
#define RTCJ_YEAR_MAX (RTCJ_BUILD_YEAR + RTCJ_YEAR_AHEAD)

typedef bool (*rtcj_read_fn)(void *ctx, uint8_t b[7]);   /* one read of the seven registers; false = the chip did not answer */

static inline bool rtcj_bcd(uint8_t v, int lo, int hi, int *out) {
    if ((v & 0x0f) > 9 || (v >> 4) > 9) return false;
    const int n = (v >> 4) * 10 + (v & 0x0f);
    if (n < lo || n > hi) return false;
    *out = n; return true;
}
/* days since 1970-01-01 (the civil-days count; the clock is UTC throughout) */
static inline int64_t rtcj_days(int y, int mo, int d) {
    const int yy = mo <= 2 ? y - 1 : y, era = yy / 400, yoe = yy - era * 400;
    const int doy = (153 * (mo + (mo > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (int64_t)era * 146097 + doe - 719468;
}
/* (0.4.4) a time (UTC seconds) inside the cap: before the first second of RTCJ_YEAR_MAX + 1 */
static inline bool rtcj_unix_sane(int64_t u) { return u < rtcj_days(RTCJ_YEAR_MAX + 1, 1, 1) * 86400; }
/* (0.4.4) what the boot gives the clock back from the save's stamp: the stamp, or 0 (the build time) past the cap */
static inline int64_t rtcj_seed_stamp(int64_t st) { return rtcj_unix_sane(st) ? st : 0; }
/* (0.4.4 audit CK-1) A PCF85063 found in 12-HOUR mode at a boot: is the clock the ESP32 kept through the restart kept?
 * Its registers cannot be read back as a time (0x21 is 1 PM in 12-hour mode, or 21:00 written by our 24-hour store), and the
 * clock a SOFT restart kept (an update's install, SWAP IN, update mode) came from the run before - on 0.4.3 and older, as
 * likely as not this very chip MISREAD (8 or 12 h ahead). So the time is lost IN FACT: the clock is unset (0) and the boot
 * takes the stopped chip's path - the internet sets it, or the save's stamp resumes it with the stretch owed - and the store
 * writes that back into the chip as 24-hour. Before this, the gate saw a clock set, skipped, and nothing was ever written:
 * the next cold boot read the 12-hour registers as 24-hour and lived 8 or 12 hours that never happened.
 * A DEEP-SLEEP WAKE keeps its clock: the run that slept was this firmware, which never reads a 12-hour chip (it clears the
 * bit first, or, the write refused, leaves the clock unset), so that clock is the internet's or the save's, never a misread
 * - and the port writes it into the chip at once (the review: a wake asks nothing, and nothing else would write it).
 * Returns the clock the boot keeps (0 = unset). */
static inline int64_t rtcj_mode12_clock(int64_t kept, bool deep_sleep_wake) { return deep_sleep_wake ? kept : 0; }
/* one read: RTCJ_OK and its time (UTC seconds), or RTCJ_STOPPED */
static inline int rtcj_one(const uint8_t b[7], int64_t *unix_out) {
    static const int mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    int s, mi, h, d, mo, y;
    if (b[0] & 0x80) return RTCJ_STOPPED;                 /* the stop flag: the oscillator stopped, the time is not to be trusted */
    if (!rtcj_bcd(b[0] & 0x7f, 0, 59, &s) || !rtcj_bcd(b[1] & 0x7f, 0, 59, &mi) || !rtcj_bcd(b[2] & 0x3f, 0, 23, &h) ||
        !rtcj_bcd(b[3] & 0x3f, 1, 31, &d) || !rtcj_bcd(b[5] & 0x1f, 1, 12, &mo) || !rtcj_bcd(b[6], 0, 99, &y)) return RTCJ_STOPPED;
    y += 2000;
    if (y < RTCJ_YEAR_MIN) return RTCJ_STOPPED;           /* a chip that lost its power starts again at 2000 */
    if (y > RTCJ_YEAR_MAX) return RTCJ_STOPPED;           /* (0.4.4) a chip never set: a year past the cap (above) */
    if (d > mdays[mo - 1] + (mo == 2 && y % 4 == 0)) return RTCJ_STOPPED;   /* (2000..2099: every fourth year leaps) */
    *unix_out = rtcj_days(y, mo, d) * 86400 + h * 3600 + mi * 60 + s;
    return RTCJ_OK;
}
static inline bool rtcj_same(int va, int64_t ua, int vb, int64_t ub) {
    if (va != vb) return false;
    if (va != RTCJ_OK) return true;
    return ub >= ua ? ub - ua <= RTCJ_AGREE_S : false;    /* (the later read is never the earlier time) */
}
/* the boot's verdict. `rd` is called up to 3 times for each of up to 3 reads (a read that gets no answer is tried again,
   `pause` between any two calls); *reads counts the answered ones. */
static inline int rtcj_boot(rtcj_read_fn rd, void *ctx, void (*pause)(void), int64_t *unix_out, int *reads) {
    int v[3]; int64_t u[3] = { 0, 0, 0 };
    if (reads) *reads = 0;
    for (int k = 0; k < 3; k++) {
        uint8_t b[7]; bool got = false;
        if (k && pause) pause();
        for (int t = 0; t < 3 && !got; t++) { if (t && pause) pause(); got = rd(ctx, b); }
        if (!got) return RTCJ_UNKNOWN;                    /* three calls, no answer */
        v[k] = rtcj_one(b, &u[k]);
        if (reads) *reads = k + 1;
        if (k >= 1 && rtcj_same(v[k - 1], u[k - 1], v[k], u[k])) { if (v[k] == RTCJ_OK) *unix_out = u[k]; return v[k]; }
    }
    if (rtcj_same(v[0], u[0], v[2], u[2])) { if (v[2] == RTCJ_OK) *unix_out = u[2]; return v[2]; }   /* (the odd one was the middle read) */
    return RTCJ_UNKNOWN;                                  /* three reads, no two alike */
}

/* THE TAB5's CLOCK CHIP (0.4.4): an Epson RX8130CE at 0x32, not a PCF85063. Its registers from 0x10, read in one burst
 * (RTCJ_RX_N bytes, 0x10..0x1F; the chip holds its carry while a read is on the bus, Epson's manual 14.1):
 *   0x10 sec, 0x11 min, 0x12 hour, 0x13 WEEK (one bit per day, not a number), 0x14 day, 0x15 month, 0x16 year (BCD),
 *   0x1C extension (TE bit 4, WADA bit 3), 0x1D flags (VBLF 7, UF 5, TF 4, AF 3, RSF 2, VLF 1, VBFF 0),
 *   0x1E control 0 (TEST 7, STOP 6, UIE 5, TIE 4, AIE 3), 0x1F control 1 (CHGEN 5, INIEN 4).
 * The judge's seven bytes are the PCF85063's order (sec, min, hour, DAY, weekday, month, year; bit 7 of the seconds the
 * "time lost" flag). rtcj_rx8130 lays the RX8130's burst out that way: its time lost is VLF (the oscillator stopped or
 * the supply fell: "RTC register data are invalid", manual table 31) or STOP (the count held). The week register goes in
 * the weekday's place, which the judge never reads. */
#define RTCJ_RX_N 16
#define RTCJ_RX_VLF   0x02          /* 0x1D */
#define RTCJ_RX_STOP  0x40          /* 0x1E */
static inline void rtcj_rx8130(const uint8_t r[RTCJ_RX_N], uint8_t b[7]) {
    b[0] = (uint8_t)((r[0] & 0x7f) | ((r[0x0D] & RTCJ_RX_VLF) || (r[0x0E] & RTCJ_RX_STOP) ? 0x80 : 0));
    b[1] = r[1]; b[2] = r[2]; b[3] = r[4]; b[4] = r[3]; b[5] = r[5]; b[6] = r[6];
}
/* control 1 as the boot leaves it: INIEN (the switch to the supercap when the supply falls) and CHGEN (the supercap
 * charged from the supply) on, the other bits as the chip has them. Both are 0 after the chip's own power-on reset
 * (manual table 13), and with them 0 the supercap is never charged nor used: a Tab5 with no battery lost its time at
 * every unplug. M5's driver sets the same two bits (M5Unified RX8130_Class, backup_charge on the Tab5). */
static inline uint8_t rtcj_rx8130_ctrl1(uint8_t now) { return (uint8_t)((now & ~0x08) | 0x30); }   /* (bit 3 must be written 0) */

/* the chip's registers as the port reaches them (the board: I2C; the sim's --selftest-rx8130: a pretend chip) */
typedef struct {
    bool (*rd)(void *ctx, uint8_t reg, uint8_t *v, int n);
    bool (*wr)(void *ctx, uint8_t reg, const uint8_t *v, int n);
    void *ctx;
} rtcj_rx_bus_t;
static inline bool rtcj_rx_w8(const rtcj_rx_bus_t *b, uint8_t reg, uint8_t v) { return b->wr(b->ctx, reg, &v, 1); }
/* every boot the chip answers, whatever its time: the supercap switched in and charged (0x1F), no alarm, timer or update
 * interrupt left on (0x1E's UIE TIE AIE, 0x1C's TE) and their flags cleared (0x1D: a 0 written clears a flag, a 1 leaves
 * it; bit 6 written 0) - the chip's /IRQ is the power controller's wake line on the Tab5 (E_TRG on the schematic: it
 * turns a switched-off board on). The time and VLF are not touched: a chip that lost its time says so until
 * rtcj_rx_set. *c1_was: control 1 as found (-1 unread). False: a write failed */
static inline bool rtcj_rx_setup(const rtcj_rx_bus_t *b, int *c1_was) {
    uint8_t c1 = 0, c0 = 0, ext = 0; bool ok = true;
    *c1_was = -1;
    if (b->rd(b->ctx, 0x1F, &c1, 1)) {
        *c1_was = c1;
        if (c1 != rtcj_rx8130_ctrl1(c1)) ok = rtcj_rx_w8(b, 0x1F, rtcj_rx8130_ctrl1(c1)) && ok;
    } else ok = false;
    if (b->rd(b->ctx, 0x1E, &c0, 1)) ok = rtcj_rx_w8(b, 0x1E, (uint8_t)(c0 & RTCJ_RX_STOP)) && ok;   /* TEST 0; STOP as it is */
    else ok = false;
    if (b->rd(b->ctx, 0x1C, &ext, 1)) { if (ext & 0x10) ok = rtcj_rx_w8(b, 0x1C, (uint8_t)(ext & ~0x10)) && ok; }
    else ok = false;
    return rtcj_rx_w8(b, 0x1D, 0x87) && ok;
}
/* the time into the chip (UTC fields; month 1..12, year 2000..2099, wday 0..6): Epson's way (manual 18.5) - STOP, the
 * seven registers, VLF cleared, STOP off. The STOP-off write is tried whatever failed before it (a STOP-on write that
 * reported a failure may still have landed): a chip left held reads STOPPED at the next boot, never a time that stood */
static inline bool rtcj_rx_set(const rtcj_rx_bus_t *b, int y, int mo, int d, int h, int mi, int s, int wday) {
    #define RTCJ_BCD(v) (uint8_t)((((v) / 10) << 4) | ((v) % 10))
    uint8_t c0 = 0;
    if (!b->rd(b->ctx, 0x1E, &c0, 1)) return false;
    bool ok = rtcj_rx_w8(b, 0x1E, (uint8_t)((c0 & ~0x80) | RTCJ_RX_STOP));
    const uint8_t t[7] = { RTCJ_BCD(s), RTCJ_BCD(mi), RTCJ_BCD(h), (uint8_t)(1u << (wday & 7)), RTCJ_BCD(d), RTCJ_BCD(mo), RTCJ_BCD(y - 2000) };
    ok = ok && b->wr(b->ctx, 0x10, t, 7) && rtcj_rx_w8(b, 0x1D, 0xBD);   /* VLF 0 (the other flags written 1: left) */
    const bool run = rtcj_rx_w8(b, 0x1E, (uint8_t)(c0 & ~(0x80 | RTCJ_RX_STOP)));
    #undef RTCJ_BCD
    return ok && run;
}
/* THE WAKE (0.4.4, the Tab5's switched-off test: director `tab5off N`): the ALARM, `minutes` from the chip's own time
 * (1 .. RTCJ_RX_ALARM_MAX: it matches the day of the month, the hour and the minute, so less than a month). The alarm
 * holds /IRQ low until its flag is cleared (manual 14.3), which the board's power controller takes as a press; the wakeup
 * timer's /IRQ lets go by itself after 7.6 ms (manual table 16) and a latch that debounces could miss it - M5 wakes the
 * Tab5 with the alarm too. Refused (false) when the chip's time is not to be trusted (VLF or STOP): the alarm would
 * fire at the wrong time, or never. Epson's order (manual 18.8): AIE off, WADA = day, the three registers, AF cleared,
 * AIE on. The next boot's rtcj_rx_setup turns AIE off and clears AF; the log says it fired */
#define RTCJ_RX_ALARM_MAX (27 * 1440)
static inline bool rtcj_rx_alarm(const rtcj_rx_bus_t *b, int minutes, int64_t *at_out) {
    uint8_t r[RTCJ_RX_N], b7[7], ext = 0;
    int64_t now = 0;
    if (minutes < 1) minutes = 1;
    if (minutes > RTCJ_RX_ALARM_MAX) minutes = RTCJ_RX_ALARM_MAX;
    if (!b->rd(b->ctx, 0x10, r, RTCJ_RX_N)) return false;
    rtcj_rx8130(r, b7);
    if (rtcj_one(b7, &now) != RTCJ_OK) return false;     /* (VLF, STOP, or no date) */
    const int64_t at = (now / 60 + minutes + (now % 60 ? 1 : 0)) * 60;   /* (the alarm matches whole minutes: never short of N) */
    const int64_t dd = at / 86400, sod = at % 86400;
    /* the day of the month (the civil-days count back to a date; rtcj_one's inverse) */
    const int64_t z = dd + 719468, era = z / 146097, doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    const int mday = (int)(doy - (153 * mp + 2) / 5 + 1);
    #define RTCJ_BCD(v) (uint8_t)((((v) / 10) << 4) | ((v) % 10))
    const uint8_t al[3] = { RTCJ_BCD((int)(sod / 60 % 60)), RTCJ_BCD((int)(sod / 3600)), RTCJ_BCD(mday) };   /* (AE bits 0: each one counts) */
    #undef RTCJ_BCD
    const uint8_t c0 = r[0x0E];
    bool ok = rtcj_rx_w8(b, 0x1E, (uint8_t)(c0 & ~(0x80 | 0x08)));   /* AIE off while it is set */
    ok = ok && b->rd(b->ctx, 0x1C, &ext, 1) && rtcj_rx_w8(b, 0x1C, (uint8_t)(ext | 0x08));   /* WADA 1: the day of the month */
    ok = ok && b->wr(b->ctx, 0x17, al, 3) && rtcj_rx_w8(b, 0x1D, 0xB7);   /* AF cleared (bit 3 written 0) */
    ok = ok && rtcj_rx_w8(b, 0x1E, (uint8_t)((c0 & ~0x80) | 0x08));        /* AIE on */
    if (ok && at_out) *at_out = at;
    return ok;
}
/* the boot's read for the judge (rtcj_read_fn): the burst from 0x10, laid out as the judge reads it. ctx = the bus;
 * the burst itself is left in rtcj_rx_last for the log */
static uint8_t rtcj_rx_last[RTCJ_RX_N];
static inline bool rtcj_rx_read(void *ctx, uint8_t b7[7]) {
    const rtcj_rx_bus_t *b = (const rtcj_rx_bus_t *)ctx;
    if (!b->rd(b->ctx, 0x10, rtcj_rx_last, RTCJ_RX_N)) return false;
    rtcj_rx8130(rtcj_rx_last, b7);
    return true;
}
/* THE PCF85063 IN 12-HOUR MODE (0.4.4 audit CK-1, the review of 51d1604c): clearing the 12H bit says nothing about the time
 * registers - they still hold 12-hour hours, read as 24-hour by every boot after. So the year register goes to 2000 FIRST
 * (rtcj_one reads a year before RTCJ_YEAR_MIN as STOPPED; rtc_port_store writes the year with the rest), then the bit is
 * cleared: whatever happens next - a store that fails, a power cut on the TIME CHECK page, a clear reported failed that the
 * chip took anyway - a chip whose time was never written back reads as stopped, never as a time. A cut between the two
 * writes leaves the bit set: the next boot does it again. (The year, not the OS flag in the seconds register: a year is
 * plainly written; the OS flag's software set is not relied on.) The bus is rtcj_rx_bus_t's: the board's I2C, or the sim's
 * pretend chip.
 * CONTROL_1 IS NEVER TAKEN FROM ONE READ (0.4.4 audit round 2, R2-PW-1): a read the chip acknowledges and then stops
 * driving comes back 0xFF, and written back with only 12H cleared that is 0xFD - STOP set, the chip frozen for good (every
 * later boot reads its frozen time as OK). So: two acknowledged reads that agree (up to five tries, a pause after a refused
 * read or a disagreement, none between two good reads: a good chip costs one read more); a value with an unused bit or SR
 * up (RTCJ_CTL1_NEVER: a real chip reads them 0) is no chip's and acted on never; and what is written is never the read
 * byte with one bit off - only CIE and CAP_SEL are kept from it, STOP, EXT_TEST and 12_24 written 0. A chip already
 * frozen (STOP or EXT_TEST, as RC8's write-back of a bad read left it) is set going the same way, its time marked lost.
 * Returns RTCJ_M12_NONE (a 24-hour chip, running: its time read as ever), RTCJ_M12_CLEARED (12-hour or frozen: set right,
 * the time marked lost), RTCJ_M12_FAILED (a write refused: the chip may still be as it was - the clock unset, the chip not
 * written, the next boot tries again) or RTCJ_M12_UNREAD (no two reads alike, or a value with a never-set bit and one to
 * act on: the chip left as it is, its time not read at this boot - as a chip that did not answer) */
#define RTCJ_PCF_CTL1  0x00
#define RTCJ_PCF_YEARS 0x0A
#define RTCJ_CTL1_STOP     0x20         /* the divider chain held: the time stands still */
#define RTCJ_CTL1_EXT_TEST 0x80         /* external clock test mode: counts only on CLKOUT's edges (none here) */
#define RTCJ_CTL1_KEEP     0x05         /* CIE, CAP_SEL: the bits written back as read */
#define RTCJ_CTL1_NEVER    0x58         /* bit 6, SR (reads 0), bit 3: never 1 on a real chip */
#define RTCJ_CTL1_ACT      (RTCJ_CTL1_12H | RTCJ_CTL1_STOP | RTCJ_CTL1_EXT_TEST)
#define RTCJ_CTL1_TRIES    5
enum { RTCJ_M12_NONE = 0, RTCJ_M12_CLEARED, RTCJ_M12_FAILED, RTCJ_M12_UNREAD };
static inline bool rtcj_pcf_ctl1_read(const rtcj_rx_bus_t *b, void (*pause)(void), uint8_t *out) {
    uint8_t seen[RTCJ_CTL1_TRIES]; int n = 0;
    for (int tries = 0; tries < RTCJ_CTL1_TRIES; tries++) {
        uint8_t v = 0;
        const bool ok = b->rd(b->ctx, RTCJ_PCF_CTL1, &v, 1);
        if (ok) {
            for (int i = 0; i < n; i++) if (seen[i] == v) { *out = v; return true; }
            seen[n++] = v;
        }
        if ((!ok || n > 1) && pause && tries + 1 < RTCJ_CTL1_TRIES) pause();   /* (none after a first good read) */
    }
    if (n) *out = seen[n - 1];                                                 /* (for the log only) */
    return false;
}
static inline int rtcj_pcf_mode12_fix(const rtcj_rx_bus_t *b, void (*pause)(void), uint8_t *c1_out) {
    uint8_t c1 = 0;
    const bool agreed = rtcj_pcf_ctl1_read(b, pause, &c1);
    if (c1_out) *c1_out = c1;
    if (!agreed) return RTCJ_M12_UNREAD;
    if (!(c1 & RTCJ_CTL1_ACT)) return RTCJ_M12_NONE;                          /* (a good chip: as before, whatever its other bits) */
    if (c1 & RTCJ_CTL1_NEVER) return RTCJ_M12_UNREAD;                         /* (0xFF and its like: no chip's value, never written back) */
    const uint8_t y2000 = 0x00, safe = (uint8_t)(c1 & RTCJ_CTL1_KEEP);
    if (!b->wr(b->ctx, RTCJ_PCF_YEARS, &y2000, 1)) return RTCJ_M12_FAILED;   /* (as it was: the bits are cleared only once the time is marked) */
    if (!b->wr(b->ctx, RTCJ_PCF_CTL1, &safe, 1)) return RTCJ_M12_FAILED;
    return RTCJ_M12_CLEARED;
}
#endif
