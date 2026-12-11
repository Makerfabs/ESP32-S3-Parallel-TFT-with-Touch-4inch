/* i2c_guard_rule.h - when the I2C bus guard (i2c_guard.h) calls a bus stuck and recovers it. Pure, so the host tests
 * it (sim/selftest_i2cguard.c, with the watch's night of 11-24/25 replayed through it).
 *
 * 0.4.4 (the watch's 671 useless recoveries, 11-24/25): a line read low an instant after a failure is not yet a held
 * bus - it is held only if still low I2C_GUARD_HOLD_US later; a recovery that did not free a held line (or that ran
 * on lines already free, for failures in a row) doubles the wait before the next, up to I2C_GUARD_GAP_MAX_US; the
 * wait comes back to I2C_GUARD_GAP_US only after that long with no recovery wanted. */
#ifndef I2C_GUARD_RULE_H
#define I2C_GUARD_RULE_H
#include <stdbool.h>
#include <stdint.h>

#define I2C_GUARD_RUN        4              /* failures in a row, any chips, with no success between: the controller is wedged */
#define I2C_GUARD_GAP_US     2000000LL      /* the first wait between recoveries */
#define I2C_GUARD_GAP_MAX_US 600000000LL    /* ... doubled after each that freed nothing, to at most 10 min */
#define I2C_GUARD_HOLD_US    5000           /* a line still low this long after the failure is held (a chip lets go of a
                                               short hold by itself: the codec came up 78 ms after one, 11-24) */
#define I2C_GUARD_TOUCH_REST 0x38           /* the FT3168's reads that stretch past their 20 ms when it idles (11-02, the
                                               touch rest in touch_port_ft3168.c): counted apart, never a failure run */

typedef struct {
    int     run;            /* failures in a row (touch rests not counted) */
    int64_t gap_us;         /* the wait before the next recovery */
    int64_t last_rec_us;    /* when the last recovery ran */
    int64_t last_want_us;   /* when a recovery was last wanted (ran or not) */
} i2c_guard_rule_t;

static inline void i2c_guard_rule_init(i2c_guard_rule_t *g) {
    g->run = 0; g->gap_us = I2C_GUARD_GAP_US;
    g->last_rec_us = -I2C_GUARD_GAP_MAX_US; g->last_want_us = -I2C_GUARD_GAP_MAX_US;
}
static inline void i2c_guard_rule_ok(i2c_guard_rule_t *g) { g->run = 0; }

/* a touch rest: the FT3168's own stretched read (a timeout), the lines free again by the time it is seen */
static inline bool i2c_guard_is_touch_rest(uint8_t addr, bool timed_out, bool line_low) {
    return addr == I2C_GUARD_TOUCH_REST && timed_out && !line_low;
}

/* a failed transaction, the lines read at once (line_low: SDA or SCL low with the bus idle). True: look again
   (the HOLD_US poll) - a recovery is wanted and its wait is over. Cheap when false: no poll, no wait */
static inline bool i2c_guard_rule_fail(i2c_guard_rule_t *g, int64_t now_us, bool touch_rest, bool line_low) {
    if (!touch_rest) g->run++;
    if (!line_low && g->run < I2C_GUARD_RUN) return false;
    if (now_us - g->last_want_us > I2C_GUARD_GAP_MAX_US) g->gap_us = I2C_GUARD_GAP_US;   /* quiet that long: start over */
    g->last_want_us = now_us;
    return now_us - g->last_rec_us >= g->gap_us;
}

/* after the HOLD_US poll: recover? held = a line still low at its end */
static inline bool i2c_guard_rule_should_recover(const i2c_guard_rule_t *g, bool held) {
    return held || g->run >= I2C_GUARD_RUN;
}

/* a recovery ran: held = a line was held before it, freed = both lines high after it */
static inline void i2c_guard_rule_recovered(i2c_guard_rule_t *g, int64_t now_us, bool held, bool freed) {
    g->last_rec_us = now_us;
    g->run = 0;
    if (!(held && freed)) {                  /* it freed nothing (or had nothing to free): wait twice as long next time */
        g->gap_us *= 2;
        if (g->gap_us > I2C_GUARD_GAP_MAX_US) g->gap_us = I2C_GUARD_GAP_MAX_US;
    }
}

/* 0.4.3's rule, kept for the host test's control only (it must lose the replay) */
static inline bool i2c_guard_should_recover_043(bool sda_low, bool scl_low, int run, int64_t since_us) {
    if (since_us < I2C_GUARD_GAP_US) return false;
    return sda_low || scl_low || run >= I2C_GUARD_RUN;
}
#endif
