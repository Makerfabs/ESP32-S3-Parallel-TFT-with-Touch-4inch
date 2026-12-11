/* gauge_2s.h - the Tab5's battery from its INA226 (0.4.4): what the pill and the battery page show.
 *
 * The Tab5's pack is an NP-F550: two lithium-ion cells in series (7.4 V, 2000 mAh, 14.8 Wh; M5: "full (8.23 V) to
 * shutdown threshold (6.0 V)"). Its charger (IP2326) charges to 8.4 V and the board has no fuel gauge, only an INA226
 * on the pack's line (I2C 0x41, a 5 mOhm shunt, R39): the pack's voltage and the current in or out of it. The pocket
 * boards' AXP2101 gives a percent of its own; here the percent is worked out from the voltage, the current and time.
 *
 * THE CURVE. A lithium-ion cell's voltage is not a straight line in its charge: steep over the last tenth, flat across
 * the middle (3.6 to 3.9 V carries more than half the charge), steep again at the top. M5's own driver reads the pack as
 * a straight line from 3.3 V a cell (0%) to 4.15 V (100%), which says 50% at 3.73 V, where a cell at rest has about
 * 40% left, and drops fast at the end where a line says there is a fifth still to go. GAUGE_2S_OCV is a resting voltage
 * table for a cobalt or nickel-manganese-cobalt cell, the kind in L-series packs (the usual open-circuit curve, rounded),
 * with two choices of ours:
 *   - 0% is 3.30 V a cell (6.60 V the pack) at rest. The board cuts out at 6.0 V under load (M5); 0.30 V a cell above
 *     that is the margin for the dip when the model runs, so the tank says ALMOST EMPTY before it goes dark, not after.
 *   - 100% is 4.15 V a cell (8.30 V) at rest: a pack that has stood after the charger stopped (8.4 V) settles there.
 * LOW BATTERY (main.c, 10%) is then about 3.55 V a cell, 7.1 V the pack: an hour's margin or more on a 2000 mAh pack.
 *
 * UNDER LOAD the terminal voltage is lower than at rest by the current times the pack's resistance (two cells, the
 * protection switch, the contacts, the shunt: GAUGE_2S_R_MOHM, an estimate; the glass test reads it from a brightness
 * step). Discharging, the reading is lifted by I x R before the table; charging, lowered by it - and while charging the
 * percent stops at 99 until the charger is done (in its constant-voltage phase the voltage sits at 8.4 V whatever the
 * charge, and would read as full too early).
 *
 * THE STATE comes from the current's sign, not from the charger's status pin (its BAT_STAT is low only in the trickle
 * phase, IP2326 datasheet pin 5 - M5's driver does not use it either): into the pack = CHARGING; out of it by more than
 * the tank's smallest draw = ON BATTERY; neither = on the cable with the charger resting: FULL at the top, else
 * PLUGGED. With the tank awake the board draws 100 mA or more from a pack whenever no cable feeds it, so the two never
 * meet.
 *
 * NO BATTERY reads as no battery, never as an empty one: a voltage outside a 2-cell pack's range (below 5.5 V - a pack
 * whose protection has cut it reads near 0 - or above 8.9 V) hides the pill and the page, as on a board with no gauge.
 *
 * SMOOTHING: the reading is taken once a second; the percent follows a running average (about 20 s), and on battery it
 * only goes down (a short pause in the load lifts the voltage for a moment: the pill does not climb back for it).
 *
 * Pure: the board's port (firmware/main/battery_port_axp2101.c, TANK_TAB5_HW) feeds it, the sim drives it
 * (--selftest-gauge2s). */
#ifndef GAUGE_2S_H
#define GAUGE_2S_H
#include <stdbool.h>
#include <stdint.h>
#include "battery.h"

#define GAUGE_2S_MIN_MV      5500      /* below: no pack (or one cut off by its own protection) */
#define GAUGE_2S_MAX_MV      8900      /* above: not a 2-cell pack */
#define GAUGE_2S_R_MOHM      200       /* the pack's path, two cells to the shunt (estimate; see above) */
#define GAUGE_2S_CHG_MA      30        /* into the pack: charging */
#define GAUGE_2S_DIS_MA      40        /* out of it: on battery */
#define GAUGE_2S_FULL_MV     8100      /* on the cable, the charger resting, at or above: FULL (it recharges below 8.0 V) */
#define GAUGE_2S_TAU_S       20.0f

/* the INA226's registers: bus voltage 1.25 mV a bit; the shunt's voltage 2.5 uV a bit, over 5 mOhm = 0.5 mA a bit.
   The shunt is wired so a charge reads negative (M5's driver says the same): ma here is + into the pack */
static inline int gauge_2s_bus_mv(uint16_t raw) { return (int)((uint32_t)raw * 125 / 100); }
static inline int gauge_2s_ma(uint16_t raw) { return -(int)(int16_t)raw / 2; }

/* the resting voltage a cell (mV) -> percent: the table, straight between its points */
static inline float gauge_2s_cell_pct(int cell_mv) {
    static const int16_t mv[] = { 3300, 3450, 3550, 3620, 3680, 3730, 3780, 3840, 3900, 3980, 4060, 4150 };
    static const int8_t  pc[] = {    0,    5,   10,   18,   28,   38,   50,   60,   70,   80,   90,  100 };
    const int n = (int)(sizeof mv / sizeof mv[0]);
    if (cell_mv <= mv[0]) return 0;
    if (cell_mv >= mv[n - 1]) return 100;
    int k = 1; while (mv[k] < cell_mv) k++;
    return pc[k - 1] + (float)(pc[k] - pc[k - 1]) * (float)(cell_mv - mv[k - 1]) / (float)(mv[k] - mv[k - 1]);
}
static inline bool gauge_2s_present(int pack_mv) { return pack_mv >= GAUGE_2S_MIN_MV && pack_mv <= GAUGE_2S_MAX_MV; }
/* one reading -> percent at rest (no smoothing): the pack's voltage lifted (discharge) or lowered (charge) by I x R */
static inline float gauge_2s_pct(int pack_mv, int ma) {
    const int rest = pack_mv - ma * GAUGE_2S_R_MOHM / 1000;
    return gauge_2s_cell_pct(rest / 2);
}
static inline int gauge_2s_state(int pack_mv, int ma) {
    if (ma >= GAUGE_2S_CHG_MA) return BAT_CHARGING;
    if (ma <= -GAUGE_2S_DIS_MA) return BAT_ON_BATTERY;
    return pack_mv >= GAUGE_2S_FULL_MV ? BAT_FULL : BAT_PLUGGED;
}

/* THE STEADINESS (the blind review of 0.4.4): one reading never moves the meter by itself.
 *   - A new state is taken when two readings in a row say it (GAUGE_2S_SAME): one odd current reading on battery is not a
 *     cable going in (the chime, the pill), nor one on the cable a cable coming out.
 *   - No pack is taken after GAUGE_2S_GONE readings in a row: one acknowledged but wrong read (0 mV) does not hide the
 *     meter, nor start its average again from the top. A meter that never had a pack hides at once.
 *   - FULL holds down to GAUGE_2S_FULL_HOLD_MV, the charger's own restart below 8.0 V (IP2326): a pack resting at 8.1 V
 *     does not flicker between FULL and PLUGGED.
 *   - Between the two on-the-cable states the average carries on (PLUGGED starts where FULL left it, at most).
 * The percent falls only on battery, as before. */
#define GAUGE_2S_SAME 2
#define GAUGE_2S_GONE 3
#define GAUGE_2S_FULL_HOLD_MV 7950
/* NO PACK ON THE CABLE (seen on Strato's Tab5, 11-27, no battery fitted, USB in): the charger finds nothing to charge and
 * cycles - the INA226 read 8381, 4157, 8381, 8382, 8381, 8382, 4158 ... mV, a second apart, at 0 mA, and the charger's
 * BAT_STAT toggled with it. Its high half is a full pack's voltage at a full pack's (zero) current: on those two alone it
 * read FULL 100%. A pack cannot move a volt in a second at no current. So the meter shows only after GAUGE_2S_CONFIRM
 * readings in a row in a pack's range with no jump over GAUGE_2S_JUMP_MV between them; on the cable one jump or one
 * reading out of range hides it again until that many steady ones. On battery (the pack has been feeding the board) a
 * stray reading is held over, as before (GAUGE_2S_GONE). */
#define GAUGE_2S_CONFIRM 10
#define GAUGE_2S_JUMP_MV 1000
/* ... AND NO CURRENT IS NO PROOF (the integration review of 0.4.4: that capture's longest high run was 4 readings; a charger
 * whose high phase runs longer would pass 10). THE RULE: a pack with current through it (in or out) shows after
 * GAUGE_2S_CONFIRM steady readings; one with none (on the cable, the charger resting) only after GAUGE_2S_REST_CONFIRM steady
 * readings with the charger's BAT_STAT unchanged, and never once the charger has been seen cycling (a jump, or BAT_STAT
 * changing with no current) until current flows. A full pack left on the cable at the start shows after 2 minutes. */
#define GAUGE_2S_REST_CONFIRM 120
typedef struct { float pct; int state; bool have, cycled, stat_seen; int cand, cand_n, gone_n, steady_n, quiet_n, last_mv, last_stat; } gauge_2s_t;
/* a reading a second (dt seconds since the last); stat = the charger's BAT_STAT input (1 high, 0 low, -1 not read).
   False = no pack (or not yet shown to be one): hide the meter. Start from a zeroed gauge_2s_t */
static inline bool gauge_2s_feed(gauge_2s_t *g, int pack_mv, int ma, int stat, float dt) {
    const bool in = gauge_2s_present(pack_mv);
    const bool jump = g->last_mv > 0 && (pack_mv - g->last_mv > GAUGE_2S_JUMP_MV || g->last_mv - pack_mv > GAUGE_2S_JUMP_MV);
    const bool on_batt = g->have && g->state == BAT_ON_BATTERY;   /* (a pack is there: it has been feeding the board) */
    const bool current = ma >= GAUGE_2S_CHG_MA || ma <= -GAUGE_2S_DIS_MA;
    const bool stat_moved = stat >= 0 && g->stat_seen && stat != g->last_stat;
    g->last_mv = pack_mv;
    if (stat >= 0) { g->last_stat = stat; g->stat_seen = true; }
    if (current && in && !jump) g->cycled = false;                  /* a pack takes or gives current: the charger is not cycling on air */
    else if (!on_batt && (jump || (stat_moved && !current))) g->cycled = true;
    if (in && !jump) { if (g->steady_n < GAUGE_2S_REST_CONFIRM) g->steady_n++; }
    else g->steady_n = 0;
    if (in && !jump && !stat_moved) { if (g->quiet_n < GAUGE_2S_REST_CONFIRM) g->quiet_n++; }
    else g->quiet_n = 0;
    if (!in || jump) {
        if (on_batt && g->gone_n + 1 < GAUGE_2S_GONE) { g->gone_n++; return true; }   /* (on battery: a read gone wrong, held) */
        g->have = false; g->gone_n = 0; g->cand_n = 0; return false;
    }
    if (!g->have) {                                                  /* not yet shown to be a pack */
        if (current ? g->steady_n < GAUGE_2S_CONFIRM
                    : (g->cycled || g->steady_n < GAUGE_2S_REST_CONFIRM || g->quiet_n < GAUGE_2S_REST_CONFIRM)) return false;
    }
    g->gone_n = 0;
    int st = gauge_2s_state(pack_mv, ma);
    if (g->have && g->state == BAT_FULL && st == BAT_PLUGGED && pack_mv >= GAUGE_2S_FULL_HOLD_MV) st = BAT_FULL;
    const float p = st == BAT_FULL ? 100.0f : gauge_2s_pct(pack_mv, ma);
    if (!g->have) { g->pct = p; g->state = st; g->have = true; g->cand_n = 0; }
    else if (st != g->state) {
        if (st != g->cand) { g->cand = st; g->cand_n = 0; }
        if (++g->cand_n >= GAUGE_2S_SAME) {
            const bool cable = BAT_ON_POWER(st) && BAT_ON_POWER(g->state);
            float np = p;
            if (st == BAT_ON_BATTERY && np > g->pct) np = g->pct;        /* the cable out: never a jump up */
            if (cable && st == BAT_PLUGGED && np > g->pct) np = g->pct;  /* FULL -> PLUGGED: from where it stood */
            g->pct = np; g->state = st; g->cand_n = 0;
        }
    } else {
        g->cand_n = 0;
        float a = dt / GAUGE_2S_TAU_S; if (a > 1) a = 1; if (a < 0) a = 0;
        float n = g->pct + (p - g->pct) * a;
        if (st == BAT_ON_BATTERY && n > g->pct) n = g->pct;      /* on battery the percent only falls */
        if (st == BAT_FULL) n = 100;
        g->pct = n;
    }
    if (g->state == BAT_CHARGING && g->pct > 99) g->pct = 99;  /* full is the charger's word, not the voltage's */
    return true;
}
#endif
