/* tank.c — reflex layer. See tank.h. Faithful port of the browser prototype's
 * updateFish/targetForGoal/wall handling, with prototype px values scaled by
 * ~0.55 for the 448-wide tank. */
#include "tank.h"
#include "octopus.h"
#include "tank_events.h"
#include <math.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define TAU 6.2831853f
static void veg_sync(tank_t *t);   /* veg_growth[] = per-bed mean of veg_h[][] */

const char *const GOAL_NAMES[GOAL_COUNT] = {
    "seek_food", "flee_shadow", "visit_bubbles", "follow_friend",
    "explore", "rest", "dart_play", "inspect_reef",
};

/* ---- the event bus (tank_events.h): one listener, synchronous ---- */
const char *const TANK_EVENT_NAMES[TEV_COUNT] = {
    "tap", "feed", "light_on", "light_off", "wipe", "snip", "eat", "spook", "investigate", "bubbles",
    "welcome", "wheel_tick", "confirm", "crab_find", "crab_coin", "plop",
};
static tank_event_fn s_ev_fn; static void *s_ev_ud;
void tank_events_set(tank_event_fn fn, void *ud) { s_ev_fn = fn; s_ev_ud = ud; }
void tank_emit(int ev, int fish) { if (s_ev_fn) s_ev_fn(ev, fish, s_ev_ud); }

const char *const STAGE_NAMES[4] = { "fry", "juv", "adult", "elder" };
const char *const TRAINED_NAMES[N_TRAINED_NAMES] = { "mira", "bolt", "kelp", "nori" };

int tank_reflex_overrides = 0;   /* starvation-ignored episodes (diagnostic) */

/* deterministic xorshift32 */
static uint32_t xr(tank_t *t) {
    uint32_t x = t->rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return t->rng = x;
}
float tank_randf(tank_t *t, float lo, float hi) {
    return lo + (hi - lo) * (float)(xr(t) & 0xffffff) / 16777215.0f;
}

/* identity (0.4): the platform's entropy when it has some; else a splitmix of
 * the seed-derived state, the clock and a count - never t->rng itself */
uint32_t (*tank_entropy)(void) = NULL;
uint32_t tank_new_uid(tank_t *t) {
    for (;;) {
        uint32_t z;
        if (tank_entropy) z = tank_entropy();
        else {
            uint64_t x = ((uint64_t)t->rng << 32) ^ ((uint64_t)++t->uid_n * 0x9E3779B97F4A7C15ull) ^ (uint64_t)(t->clock * 1000.0);
            x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull; x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
            z = (uint32_t)(x ^ (x >> 31));
        }
        if (!z) continue;
        bool taken = z == t->uid;
        for (int i = 0; i < N_FISH_MAX && !taken; i++) taken = t->fish[i].uid == z;
        if (!taken) return z;
    }
}
void tank_ensure_ids(tank_t *t) {
    if (!t->uid) t->uid = tank_new_uid(t);
    for (int i = 0; i < t->n_fish; i++) if (!t->fish[i].uid) t->fish[i].uid = tank_new_uid(t);
    for (int i = 0; i < t->n_fish; i++) {
        fish_t *f = &t->fish[i];
        if (!f->parent_uid[0] && f->parent_a >= 0 && f->parent_a < t->n_fish) f->parent_uid[0] = t->fish[f->parent_a].uid;
        if (!f->parent_uid[1] && f->parent_b >= 0 && f->parent_b < t->n_fish) f->parent_uid[1] = t->fish[f->parent_b].uid;
    }
}
static bool box_clear_beds(const tank_t *t, float x0, float x1, float y1);   /* SWIM DEPTH (below) */
static float depth_hash(const tank_t *t, float x, float y, uint32_t salt);
static uint8_t critter_depth_roll(const tank_t *t, float x, uint32_t salt) {   /* a floor critter's want against the grass: a fifth behind, a third through */
    float r = depth_hash(t, x, 0, salt);
    return r < 0.22f ? FISH_DEPTH_BEHIND : r < 0.55f ? FISH_DEPTH_THROUGH : FISH_DEPTH_FRONT;
}
static float clampf(float v, float lo, float hi) {
    return v < lo ? lo : v > hi ? hi : v;
}
static float norm_ang(float a) {
    if (!(fabsf(a) < 64.0f)) a = remainderf(a, TAU);   /* never a spin: a huge angle (a bug elsewhere) is folded, inf becomes NaN */
    while (a >  3.14159265f) a -= TAU;
    while (a < -3.14159265f) a += TAU;
    return a;
}
static float lerpf(float a, float b, float p) { return a + (b - a) * p; }

float tank_dist(float ax, float ay, float bx, float by) {
    float dx = ax - bx, dy = ay - by;
    return sqrtf(dx * dx + dy * dy);
}

/* ---- the glass (tank.h). The rectangle's is its frame; the bowl's is the
 * circle, with the flat bottom at TANK_BOT. ---- */
#ifdef TANK_ROUND
static float glass_half(float d) {                 /* half the chord, d px off the centre line */
    float r2 = TANK_RAD * TANK_RAD - d * d;
    return r2 > 0 ? sqrtf(r2) : 0;
}
float tank_glass_x0(float y) { return TANK_RAD - glass_half(y - TANK_RAD); }
float tank_glass_x1(float y) { return TANK_RAD + glass_half(y - TANK_RAD); }
float tank_glass_top(float x) { return TANK_RAD - glass_half(x - TANK_RAD); }
void tank_glass_clamp(float *x, float *y, float m) {
    if (*y > TANK_BOT - m) *y = TANK_BOT - m;
    float dx = *x - TANK_RAD, dy = *y - TANK_RAD, d = sqrtf(dx * dx + dy * dy), lim = TANK_RAD - m;
    if (d > lim && d > 0) {
        *x = TANK_RAD + dx * lim / d; *y = TANK_RAD + dy * lim / d;
        if (*y > TANK_BOT - m) {                   /* the corner where the glass meets the floor: along the floor to the glass */
            *y = TANK_BOT - m;
            float h = glass_half(*y - TANK_RAD) - m; if (h < 0) h = 0;
            *x = dx < 0 ? TANK_RAD - h : TANK_RAD + h;
        }
    }
}
#elif defined(TANK_CORNER_R)
/* the watch: the rectangle's frame, and in each corner's R x R square the
 * arc. corner_in says how far a point stands off its corner's centre (0 = it
 * is in no corner's square: the straight glass is the limit there). */
static float corner_in(float x, float y, float *cx, float *cy) {
    const float R = TANK_CORNER_R;
    if (x < R) *cx = R; else if (x > TANK_W - R) *cx = TANK_W - R; else return 0;
    if (y < R) *cy = R; else if (y > TANK_H - R) *cy = TANK_H - R; else return 0;
    return sqrtf((x - *cx) * (x - *cx) + (y - *cy) * (y - *cy));
}
static float corner_inset(float v, float len) {    /* how far the glass stands in from the frame, v px along a side of length len */
    const float R = TANK_CORNER_R;
    float d = v < R ? R - v : v > len - R ? v - (len - R) : 0;
    if (d <= 0) return 0;
    return d >= R ? R : R - sqrtf(R * R - d * d);
}
float tank_glass_x0(float y) { return corner_inset(y, TANK_H); }
float tank_glass_x1(float y) { return TANK_W - corner_inset(y, TANK_H); }
float tank_glass_top(float x) { return corner_inset(x, TANK_W); }
static void corner_clamp(float *x, float *y, float m) {   /* out of a corner: back along its radius to m inside the arc */
    float cx, cy, d = corner_in(*x, *y, &cx, &cy), lim = TANK_CORNER_R - m;
    if (d > lim && d > 0) { *x = cx + (*x - cx) * lim / d; *y = cy + (*y - cy) * lim / d; }
}
void tank_glass_clamp(float *x, float *y, float m) {
    *x = clampf(*x, m, TANK_W - m); *y = clampf(*y, m, TANK_H - m);
    corner_clamp(x, y, m);
}
#else
float tank_glass_x0(float y) { (void)y; return 0; }
float tank_glass_x1(float y) { (void)y; return TANK_W; }
float tank_glass_top(float x) { (void)x; return 0; }
void tank_glass_clamp(float *x, float *y, float m) {
    *x = clampf(*x, m, TANK_W - m); *y = clampf(*y, m, TANK_H - m);
}
#endif
#ifndef TANK_CORNER_R
#define corner_clamp(x, y, m) ((void)0)            /* the plain rectangle (and the bowl, which has its own): no corners */
#endif
/* a random point of open water: y in [y0, y1], x at least mx off the side glass at that height */
static void rand_water(tank_t *t, float mx, float y0, float y1, float *x, float *y) {
#if defined(TANK_ROUND) || defined(TANK_CORNER_R)
    *y = tank_randf(t, y0, y1);
    float lo = tank_glass_x0(*y) + mx, hi = tank_glass_x1(*y) - mx;
    *x = lo < hi ? tank_randf(t, lo, hi) : TANK_W * 0.5f;
#else
    *x = tank_randf(t, mx, TANK_W - mx); *y = tank_randf(t, y0, y1);
#endif
}

int tank_nearest_food(const tank_t *t, const fish_t *f, float *dist_out) {
    int best = -1; float bd = 1e9f;
    for (int i = 0; i < MAX_FOOD; i++) {
        if (!t->food[i].alive) continue;
        float d = tank_dist(f->x, f->y, t->food[i].x, t->food[i].y);
        if (d < bd) { bd = d; best = i; }
    }
    if (dist_out) *dist_out = bd;
    return best;
}

int tank_nearest_friend(const tank_t *t, int fish_idx, float *dist_out) {
    const fish_t *f = &t->fish[fish_idx];
    int best = -1; float bd = 1e9f;
    for (int i = 0; i < N_FISH_SLOTS; i++) {             /* (visitors are friends too; a fish next door is not here) */
        if (i == fish_idx || !tank_swims(t, i)) continue;
        float d = tank_dist(f->x, f->y, t->fish[i].x, t->fish[i].y);
        if (d < bd) { bd = d; best = i; }
    }
    if (dist_out) *dist_out = bd;
    return best;
}

/* ---- roster: six presets (the prototype's four + two), colors chosen for
 * contrast on AMOLED black. A preset is a look + temperament; bold/social are
 * rolled per tank (starting pair) or inherited (arrivals). ---- */
typedef struct {
    const char *name; uint32_t color, fin, accent;
    float size, curiosity, lazy, turn_rate;
} preset_t;
static const preset_t ROSTER[] = {
    /* name    color     fin       accent    size  cur  lazy  turn */
    { "mira", 0x38dcc7, 0x1d9f98, 0xffd166, 1.08f, 7.5f, 0.2f, 3.2f },   /* (markings orange ffbd59 / cream ffe08a until 0.4's one palette) */
    { "bolt", 0xff725c, 0xb83a43, 0xe8f1f2, 0.94f, 6.0f, 0.2f, 4.2f },
    { "kelp", 0x78d67d, 0x3f8b55, 0xa799ff, 0.86f, 4.0f, 0.1f, 3.2f },
    { "nori", 0xa799ff, 0x6b5ed6, 0x78d67d, 1.00f, 5.0f, 0.7f, 2.4f },
    { "pip",  0xffd166, 0xc98a1e, 0x38dcc7, 0.90f, 6.5f, 0.3f, 3.8f },
    { "sol",  0xf48fb1, 0xb0456f, 0xe8f1f2, 1.04f, 5.5f, 0.4f, 2.9f },
};
#define ROSTER_N ((int)(sizeof ROSTER / sizeof ROSTER[0]))
int tank_roster_count(void) { return ROSTER_N; }
const char *tank_roster_name(int preset) { return preset >= 0 && preset < ROSTER_N ? ROSTER[preset].name : "?"; }
float tank_roster_size(int preset) { return preset >= 0 && preset < ROSTER_N ? ROSTER[preset].size : 1.0f; }
float tank_roster_turn(int preset) { return preset >= 0 && preset < ROSTER_N ? ROSTER[preset].turn_rate : ROSTER[0].turn_rate; }

/* the keeper's palette (setup.c; one for the body and the markings since
 * 0.4): the six roster bodies, blue, silver, and charcoal (Strato: black
 * fish). Until 0.4 the markings had their own eight - orange, cream, white,
 * the stress red, a dark ink among them; silver and charcoal stand in for
 * white and ink, the roster's orange / cream markings became gold / silver. */
const uint32_t LOOK_COLORS[LOOK_N] = { 0x38dcc7, 0xff725c, 0x78d67d, 0xa799ff, 0xffd166, 0xf48fb1, 0x4da3ff, 0xe8f1f2, 0x23262c };
/* the coral's swatches (2026-09-23): the reference art's orange first, then
 * reef colours - pink, magenta, violet, blue, teal, green, gold */
const uint32_t CORAL_PAL[CORAL_N] = { 0xff7a1e, 0xf2698f, 0xd24bb4, 0x8a5be0, 0x3f8ff0, 0x2ec9b4, 0x7fc64a, 0xf2c23a };
/* the reef cluster's three looks (2026-09-24): REEF is the art's - an
 * orange coral, purple tubes, a cyan brain; LAGOON pink / blue / lime;
 * DUSK magenta / teal / gold */
const cluster_scheme_t CLUSTER_SCHEMES[CLUSTER_SCHEME_N] = {
    { "REEF",   0xff6a2a, 0x9b4fe0, 0x5fd8e8 },
    { "LAGOON", 0xf25c8a, 0x3f8ff0, 0xb9f04a },
    { "DUSK",   0xd24bb4, 0x2ec9b4, 0xf2c23a },
};

const char *const SHAPE_NAMES[SHAPE_N]     = { "CLASSIC", "SLENDER", "BULBOUS" };
const char *const FINS_NAMES[FINS_N]       = { "CLASSIC", "VEIL", "SAIL" };
const char *const PATTERN_NAMES[PATTERN_N] = { "BARS", "MASK", "EYE BAND", "SOLID" };
const char *const GENE_NAMES[GENE_N]       = { "SHAPE", "FINS", "PATTERN", "BODY", "MARKINGS" };
int tank_gene_values(int g) { return g == GENE_SHAPE ? SHAPE_N : g == GENE_FINS ? FINS_N : g == GENE_PATTERN ? PATTERN_N : LOOK_N; }

/* heredity's stream: xorshift like rng, its own state (tank_t.gene_rng) */
static uint32_t gene_xr(tank_t *t) {
    uint32_t x = t->gene_rng; x ^= x << 13; x ^= x >> 17; x ^= x << 5; return t->gene_rng = x;
}
static float gene_f(tank_t *t) { return (float)(gene_xr(t) & 0xffffff) / 16777216.0f; }
static int   gene_i(tank_t *t, int n) { return (int)(gene_xr(t) % (uint32_t)n); }
/* a colour's palette index: exact, or the nearest swatch */
static int look_index(const uint32_t *pal, uint32_t rgb) {
    int best = 0; long bd = -1;
    for (int i = 0; i < LOOK_N; i++) {
        long dr = (long)(pal[i] >> 16 & 255) - (rgb >> 16 & 255), dg = (long)(pal[i] >> 8 & 255) - (rgb >> 8 & 255),
             db = (long)(pal[i] & 255) - (rgb & 255), d = dr * dr + dg * dg + db * db;
        if (bd < 0 || d < bd) { bd = d; best = i; }
    }
    return best;
}

void tank_set_name(tank_t *t, int slot, const char *name) {
    if (slot < 0 || slot >= N_FISH_MAX) return;
    fish_t *f = &t->fish[slot];
    if (!name || !*name) name = tank_roster_name(f->preset);
    int n = 0;
    /* canonical lowercase (2026-09-15): the roster, the director and the
     * trained names are lowercase, the display uppercases at draw, and the
     * wheel used to write capitals into the slots it spun ("FeZ", "LArRY") */
    while (name[n] && n < FISH_NAME_MAX) {
        char c = name[n];
        f->name[n] = c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
        n++;
    }
    f->name[n] = 0;
}
void tank_set_crit_name(tank_t *t, int k, const char *name) {
    if (k < 0 || k >= CRIT_NAME_N) return;
    int n = 0;
    for (const char *p = name ? name : ""; *p && n < FISH_NAME_MAX; p++) {
        char c = *p;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        if (c >= 'a' && c <= 'z') t->crit_name[k][n++] = c;          /* (the wheel's blanks closed up, as a fish's) */
    }
    memset(t->crit_name[k] + n, 0, sizeof t->crit_name[k] - n);
}
uint32_t tank_crit_name_item(int k) {
    switch (k) {
    case CRIT_NAME_SNAIL:    return SD_ITEM_SNAIL;
    case CRIT_NAME_URCHIN:   return SD_ITEM_URCHIN;
    case CRIT_NAME_CRAB:     return SD_ITEM_CRAB;
    case CRIT_NAME_SEAHORSE: return SD_ITEM_SEAHORSE;
    case CRIT_NAME_OCTOPUS:  return SD_ITEM_OCTOPUS;
    default:                 return 0;
    }
}
void tank_crit_names_owned(tank_t *t) {
    for (int k = 0; k < CRIT_NAME_N; k++) if (!(t->sd_unlocks & tank_crit_name_item(k))) memset(t->crit_name[k], 0, sizeof t->crit_name[k]);
}
static uint32_t fin_for(uint32_t body) {
    for (int i = 0; i < ROSTER_N; i++) if (ROSTER[i].color == body) return ROSTER[i].fin;
    uint32_t r = body >> 16 & 255, g = body >> 8 & 255, b = body & 255;
    if (r * 299 + g * 587 + b * 114 < 70 * 1000) {       /* a dark body (charcoal): lighter fins, or they vanish in the water */
        r += (255 - r) * 18 / 100; g += (255 - g) * 18 / 100; b += (255 - b) * 18 / 100;
    } else { r = r * 58 / 100; g = g * 58 / 100; b = b * 58 / 100; }   /* the keeper's own colour: the fin at 58% */
    return (r << 16) | (g << 8) | b;
}
uint32_t tank_fin_for(uint32_t body) { return fin_for(body); }
void tank_set_look(tank_t *t, int slot, uint32_t body, uint32_t accent) {
    if (slot < 0 || slot >= N_FISH_MAX) return;
    fish_t *f = &t->fish[slot];
    if (body)   { f->color = body; f->fin = fin_for(body); }
    if (accent) f->accent = accent;
    if (f->accent == f->color)                        /* stripes the body's own colour would vanish */
        for (int i = 0; i < LOOK_N; i++) if (LOOK_ACCENT[i] != f->color) { f->accent = LOOK_ACCENT[i]; break; }
}

/* ---- THE BODY AND FIN VALUES (0.4.3 item 10, docs/fish-creator-0.4.3.md) ------------------------------- */
const float BODY_LEN[SHAPE_N] = { 17, 21, 13 }, BODY_DEP[SHAPE_N] = { 10, 6.5f, 15 };
float tank_body_slender(float len, float dep) {
    /* straight lines between the three named bodies in the log of height / length, held at the ends */
    float r = logf(dep / len), rc = logf(10 / 17.0f), rs = logf(6.5f / 21), rb = logf(15 / 13.0f);
    float s = r < rc ? (rc - r) / (rc - rs) : -(r - rc) / (rb - rc);
    return s > 1 ? 1 : s < -1 ? -1 : s;
}
int tank_body_nearest(float len, float dep) {
    float s = tank_body_slender(len, dep);
    return s > 0.5f ? SHAPE_SLENDER : s < -0.5f ? SHAPE_BULBOUS : SHAPE_CLASSIC;
}
void tank_body(const fish_t *f, float *len, float *dep) {
    int sh = f->shape < SHAPE_N ? f->shape : 0;
    if (!tank_body_set(f)) { *len = BODY_LEN[sh]; *dep = BODY_DEP[sh]; return; }
    *len = clampf(f->body[0] / BODY_Q, BODY_LEN_MIN, BODY_LEN_MAX);
    *dep = clampf(f->body[1] / BODY_Q, BODY_DEP_MIN, BODY_DEP_MAX);
}
float tank_fin_len_min(int fins, int k) { return k == 2 && fins == FINS_CLASSIC ? 0 : FINL_MIN; }
void tank_fin_len(const fish_t *f, float fl[3]) {
    int fi = f->fins < FINS_N ? f->fins : 0;
    if (!tank_finl_set(f)) { fl[0] = fl[1] = 1; fl[2] = fi == FINS_CLASSIC ? 0 : 1; return; }
    for (int k = 0; k < 3; k++) fl[k] = clampf((f->finl[k] - 1) / FINL_Q, tank_fin_len_min(fi, k), FINL_MAX);
}
void tank_set_body(fish_t *f, float len, float dep) {
    len = clampf(len, BODY_LEN_MIN, BODY_LEN_MAX); dep = clampf(dep, BODY_DEP_MIN, BODY_DEP_MAX);
    /* the trimmed corners: the height gives way (a caller that drags one value clamps that one itself first) */
    dep = clampf(dep, BODY_AREA_MIN / len, BODY_AREA_MAX / len);
    f->body[0] = (uint8_t)(len * BODY_Q + 0.5f); f->body[1] = (uint8_t)(dep * BODY_Q + 0.5f);
    tank_body(f, &len, &dep);                            /* (the name is the SAVED values', to the tenth they are kept at) */
    f->shape = (uint8_t)tank_body_nearest(len, dep);
}
void tank_set_fin_len(fish_t *f, int k, float v) {
    if (k < 0 || k > 2) return;
    int fi = f->fins < FINS_N ? f->fins : 0;
    if (!tank_finl_set(f)) { float fl[3]; tank_fin_len(f, fl); for (int i = 0; i < 3; i++) f->finl[i] = (uint8_t)(1 + fl[i] * FINL_Q + 0.5f); }
    f->finl[k] = (uint8_t)(1 + clampf(v, tank_fin_len_min(fi, k), FINL_MAX) * FINL_Q + 0.5f);
}
void tank_clear_body(fish_t *f) { f->body[0] = f->body[1] = 0; }
void tank_clear_fin_len(fish_t *f) { f->finl[0] = f->finl[1] = f->finl[2] = 0; }
/* the feel's two inputs: where the body sits between the named three, and how long the tail is */
static void feel_of(const fish_t *f, float *sp, float *sn, float fl[3]) {
    float len, dep; tank_body(f, &len, &dep);
    float s = tank_body_slender(len, dep);
    *sp = s > 0 ? s : 0; *sn = s < 0 ? -s : 0;
    tank_fin_len(f, fl);
}

float tank_form_turn(const fish_t *f) {
    if (tank_body_set(f) || tank_finl_set(f)) {          /* the same numbers at the named points, everything between */
        float sp, sn, fl[3]; feel_of(f, &sp, &sn, fl);
        float k = 1 + (TURN_SLENDER - 1) * sp + (TURN_BULBOUS - 1) * sn;
        return k * (f->fins == FINS_VEIL ? 1 - (1 - TURN_VEIL) * fl[0] : fl[0] > 1 ? 1 - (1 - TURN_VEIL) * 0.5f * (fl[0] - 1) : 1);
    }
    float k = f->shape == SHAPE_SLENDER ? TURN_SLENDER : f->shape == SHAPE_BULBOUS ? TURN_BULBOUS : 1.0f;
    return f->fins == FINS_VEIL ? k * TURN_VEIL : k;     /* SAIL: as CLASSIC (the sail leans into the turn on the glass) */
}

int tank_gene(const fish_t *f, int g) {
    switch (g) {
    case GENE_SHAPE:   return f->shape;
    case GENE_FINS:    return f->fins;
    case GENE_PATTERN: return f->pattern;
    case GENE_BODY:    return look_index(LOOK_BODY, f->color);
    default:           return look_index(LOOK_ACCENT, f->accent);
    }
}
void tank_set_gene(tank_t *t, int slot, int g, int v) {
    if (slot < 0 || slot >= N_FISH_MAX || v < 0 || v >= tank_gene_values(g)) return;
    fish_t *f = &t->fish[slot];
    switch (g) {
    case GENE_SHAPE:   f->shape = (uint8_t)v; tank_clear_body(f); break;        /* a named body, exactly */
    case GENE_FINS:    f->fins = (uint8_t)v; tank_clear_fin_len(f); break;
    case GENE_PATTERN: f->pattern = (uint8_t)v; break;
    case GENE_BODY:    tank_set_look(t, slot, LOOK_BODY[v], 0); break;
    default:           tank_set_look(t, slot, 0, LOOK_ACCENT[v]); break;
    }
}
void tank_roll_carried(tank_t *t, int slot) {
    if (slot < 0 || slot >= N_FISH_MAX) return;
    for (int g = 0; g < GENE_N; g++) t->fish[slot].carried[g] = (uint8_t)gene_i(t, tank_gene_values(g));
}

/* the trail (0.4): how much of the fish streams behind its body - a long
 * low body and long fins trail most, a classic not at all (its springs are
 * stiff: today's fish, to the eye). A young fish wears the plain tail */
float tank_form_trail(const fish_t *f) {
    if (tank_body_set(f) || tank_finl_set(f)) {
        float sp, sn, fl[3]; feel_of(f, &sp, &sn, fl);
        float k = 0.35f * sp + 0.1f * sn;
        if (f->stage >= STAGE_ADULT) {
            k += f->fins == FINS_VEIL ? 0.55f * fl[0] : (f->fins == FINS_SAIL ? 0.35f * fl[1] : 0) + (fl[0] > 1 ? 0.275f * (fl[0] - 1) : 0);
            if (f->stage == STAGE_ELDER) k += 0.1f;
        }
        return k > 1 ? 1 : k < 0 ? 0 : k;
    }
    float k = f->shape == SHAPE_SLENDER ? 0.35f : f->shape == SHAPE_BULBOUS ? 0.1f : 0;
    if (f->stage >= STAGE_ADULT) {
        k += f->fins == FINS_VEIL ? 0.55f : f->fins == FINS_SAIL ? 0.35f : 0;
        if (f->stage == STAGE_ELDER) k += 0.1f;              /* the elder's longer tail */
    }
    return k > 1 ? 1 : k;
}

/* the body's pitch as render.c folds it: the climb or dive, facing either way */
static float fish_pitch_raw(const fish_t *f) { return atan2f(sinf(f->heading), fabsf(cosf(f->heading))); }
/* THE NOD (0.4.3; Strato 11-22: "this nodding they all seem to do ... when they are moving slowly they seem to oscillate
   up and down, pivoting on a central point of their body"). The body's pitch was the heading's, at any speed. A slow fish
   at its spot - the reef's orbit, a friend's side, the bubbles - steers after a point that circles it, so its heading
   swings through up and down while it barely moves: with the model deciding (--nod-report) 16.7 ROCKS (a turn of the
   drawn pitch back within 1.5 s of the last) a slow minute, bulbous, slender and classic alike (a short tall body shows
   the same angle more).
   STEADY A (Strato's pick of four, 11-22 - a first try that levelled slow fish "lost some personality ... like someone
   who could once smile was then filled with botox"): the fault is killed UPSTREAM of the body, the pitch itself left
   alone. The climb the body follows (pitch_q) is the heading's, low-passed - slowly at a slow swim (NOD_EASE0 a second),
   quickly at a dash - with a small dead band (NOD_DEAD: a wobble of the way is no climb), and a tilt taken may not swing
   through level to the other side within NOD_DWELL: one nod, never a see-saw. The body's spring, its trail and the
   drawing are as they were. Rocks 16.7 -> 2.7 a slow minute; kept: 61% of the pitch's travel, the same largest tilts
   (32-33 deg), a fish tilted past 8 deg 66% of the time (77% before). Modes 0 (as before: the tests' control) and 1
   (the levelled try) stay for the sim's comparisons. */
#define NOD_V0  6.0f
#define NOD_V1  40.0f
#define NOD_DEAD  0.08f     /* rad: a climb this small is no climb (mode 2, 3) */
#define NOD_DWELL 1.5f      /* s: a tilt taken may not swing through level to the other side sooner (mode 3) */
static int g_nod_mode = 3;
static float g_nod_ease0 = 0.8f;   /* NOD_EASE0, 1/s: the steadied climb's pace at a slow swim (STEADY A; B was 0.4) */
void tank_debug_nod_ease(float e) { if (e > 0) g_nod_ease0 = e; }
void tank_debug_nod_old(bool on) { g_nod_mode = on ? 0 : 3; }
void tank_debug_nod_mode(int m) { g_nod_mode = m; }
float tank_fish_pitch_level(const fish_t *f) {
    if (g_nod_mode != 1) return 1;
    float u = (f->speed_t - NOD_V0) * (1.0f / (NOD_V1 - NOD_V0));   /* (the trail's eased speed: a plunge or a stop that sets the speed at once does not snap the body) */
    u = u < 0 ? 0 : u > 1 ? 1 : u;
    return u * u * (3 - 2 * u);
}
static float nod_ease(const fish_t *f) {      /* how fast the steadied climb follows the heading's, 1/s: slow when slow */
    float u = (f->speed_t - NOD_V0) * (1.0f / (NOD_V1 - NOD_V0));
    u = u < 0 ? 0 : u > 1 ? 1 : u;
    return g_nod_ease0 + (10.0f - g_nod_ease0) * u * u * (3 - 2 * u);
}
static float fish_pitch(const fish_t *f) { return g_nod_mode >= 2 ? f->pitch_q : fish_pitch_raw(f) * tank_fish_pitch_level(f); }
float tank_fish_pitch_base(const fish_t *f) { return g_nod_mode >= 2 ? f->pitch_q : fish_pitch_raw(f) * tank_fish_pitch_level(f); }
static float nod_seed(const fish_t *f) {     /* the steadied climb a fish starts with: the heading's, past the dead band */
    const float q = fish_pitch_raw(f);
    return fabsf(q) < NOD_DEAD ? 0 : q - (q > 0 ? NOD_DEAD : -NOD_DEAD);
}
static void nod_steady(fish_t *f, float dt) {   /* THE NOD, modes 2 and 3: the climb the body follows, upstream of its spring */
    float q = fish_pitch_raw(f);
    q = fabsf(q) < NOD_DEAD ? 0 : q - (q > 0 ? NOD_DEAD : -NOD_DEAD);   /* the dead band: no tilt for a wobble of the way */
    if (g_nod_mode == 3) {
        f->pitch_hold += dt;
        const int8_t sg = q > 0.02f ? 1 : q < -0.02f ? -1 : 0;
        if (sg && f->pitch_sg && sg != f->pitch_sg && f->pitch_hold < NOD_DWELL) q = 0;   /* one nod, not a see-saw: back to level, not through it */
        else if (sg && sg != f->pitch_sg) { f->pitch_sg = sg; f->pitch_hold = 0; }
    }
    const float k = fminf(1, dt * nod_ease(f));
    f->pitch_q += (q - f->pitch_q) * k;
}

/* a spring, x toward `to` at w rad/s, z of critical damping (below 1 it
 * swings a touch past and settles: follow-through) */
static void spring(float *x, float *v, float to, float w, float z, float dt) {
    *v += (w * w * (to - *x) - 2 * z * w * *v) * dt;
    *x += *v * dt;
}

bool tank_trail_off;
void tank_fish_trail(fish_t *f, float dt) {
    float tr = tank_form_trail(f), q = fish_pitch(f);
    if (tank_trail_off) {                               /* as before the trail: rigid, the tail's yaw a tenth of a second behind */
        if (g_nod_mode >= 2) { f->pitch_q = nod_seed(f); q = f->pitch_q; }
        f->pitch_b = f->pitch_t = q; f->pitch_bv = f->pitch_tv = f->yaw_tv = 0; f->speed_t = f->speed;
        f->yaw_tail += (f->yaw - f->yaw_tail) * fminf(1, fmaxf(0, dt * 10));
        return;
    }
    if (dt > 0.25f || dt <= 0) {                        /* a long gap (a wake, a load): no swing to carry over */
        f->pitch_q = nod_seed(f); f->pitch_hold = 0; f->pitch_sg = 0; q = fish_pitch(f);
        f->pitch_b = f->pitch_t = q; f->pitch_bv = f->pitch_tv = f->yaw_tv = 0;
        f->yaw_tail = f->yaw; f->speed_t = f->speed;
        return;
    }
    /* the whole body has weight: its pitch follows the heading's a moment
     * late (never the glass's snap); the tail follows the body's, later and
     * looser the longer it is; the tail's yaw likewise */
    if (g_nod_mode >= 2) nod_steady(f, dt);
    q = fish_pitch(f);
    float wb = (30 - 10 * tr) * (g_nod_mode == 1 ? 0.2f + 0.8f * tank_fish_pitch_level(f) : 1.0f), wt = 30 - 21 * tr, zt = 0.95f - 0.35f * tr;   /* (THE NOD, mode 1: slower as it slows) */
    float wy = 20 - 13 * tr, zy = 1.0f - 0.35f * tr;
    int n = (int)(dt * 120) + 1; float h = dt / n;       /* steps of 1/120 s or less: stiff springs stay calm at 12 fps */
    for (int i = 0; i < n; i++) {
        spring(&f->pitch_b, &f->pitch_bv, q, wb, 1.0f, h);
        spring(&f->pitch_t, &f->pitch_tv, f->pitch_b, wt, zt, h);
        spring(&f->yaw_tail, &f->yaw_tv, f->yaw, wy, zy, h);
    }
    if (f->yaw_tail > 1.15f)  { f->yaw_tail = 1.15f;  f->yaw_tv = 0; }   /* past side-on: the tail sweeps a little toward the back glass */
    if (f->yaw_tail < -1.15f) { f->yaw_tail = -1.15f; f->yaw_tv = 0; }
    f->speed_t += (f->speed - f->speed_t) * fminf(1, dt * (4 - 2 * tr));
}

/* the clock's float face (tank.h tank_anim), worked out once a tick: the fish read it several times each, and the S3
 * does a double's fmod in software */
static double s_anim_of = -1; static float s_anim;
static float anim(const tank_t *t) { if (t->clock != s_anim_of) { s_anim = tank_anim(t->clock); s_anim_of = t->clock; } return s_anim; }

/* the tail beat (0.4): its phase runs on at the beat's rate a frame at a time (fish_t.beat). Drawn from the clock
 * x the rate, as it was, any change of speed slid the phase by the clock x the change: at an overnight wake's
 * 28,800 s a burst thrashed the tail for a second, and a float clock past 2^20 s froze it */
float tank_fish_beat_rate(const fish_t *f) {
    if (tank_body_set(f) || tank_finl_set(f)) {
        float sp, sn, fl[3]; feel_of(f, &sp, &sn, fl);
        float form = 1 + (BEAT_SLENDER - 1) * sp + (BEAT_BULBOUS - 1) * sn;
        float drag = f->fins == FINS_VEIL ? 1 - (1 - BEAT_VEIL) * fl[0] : fl[0] > 1 ? 1 - (1 - BEAT_VEIL) * 0.5f * (fl[0] - 1) : 1;
        return (8 + f->speed * 0.055f) * form * drag;
    }
    float form = f->shape == SHAPE_SLENDER ? BEAT_SLENDER : f->shape == SHAPE_BULBOUS ? BEAT_BULBOUS : 1.0f;
    return (8 + f->speed * 0.055f) * form * (f->fins == FINS_VEIL ? BEAT_VEIL : 1.0f);
}
static void fish_beat(fish_t *f, float dt) {
    if (dt > 0 && (f->beat += dt * tank_fish_beat_rate(f)) >= 6.2831853f) f->beat = fmodf(f->beat, 6.2831853f);   /* (a lap: fmodf only then) */
}

void tank_fish_face(fish_t *f) {
    f->facing = cosf(f->heading) < 0 ? -1 : 1;
    f->yaw = f->yaw_tail = f->facing; f->behind = 0;
#if LOOK_EYE_GLANCE
    f->look = f->look_rest = 0; f->look_on = false; f->look_face = f->facing;
#endif
    f->pitch_q = nod_seed(f); f->pitch_hold = 0; f->pitch_sg = 0;
    f->pitch_b = f->pitch_t = fish_pitch(f); f->pitch_bv = f->pitch_tv = f->yaw_tv = 0; f->speed_t = f->speed;
}

void tank_make_fish(tank_t *t, int slot, int preset, float sociable, float bold, stage_t stage) {
    fish_t *f = &t->fish[slot];
    const preset_t *p = &ROSTER[preset];
    f->preset = preset; tank_set_name(t, slot, p->name);
    f->model_name = TRAINED_NAMES[slot % N_TRAINED_NAMES];   /* names carry no signal */
    f->x = tank_randf(t, TANK_FX0 + 90, TANK_FX1 - 90); f->y = tank_randf(t, 80, TANK_BOT - 90);
    f->heading = tank_randf(t, 0, TAU); tank_fish_face(f);
    f->speed = 0; f->target_speed = 0; f->wander = f->x * 0.05f;
    f->base_size = p->size; f->size = p->size; f->turn_rate = p->turn_rate;
    f->hunger = tank_randf(t, 3, 6); f->energy = tank_randf(t, 5, 8);
    f->stress = tank_randf(t, 0, 2); f->curiosity = p->curiosity;
    f->sociable = sociable; f->bold = bold; f->lazy = p->lazy;
    f->bold0 = bold; f->sociable0 = sociable; f->drift_acc = 0;
    f->evo = 0; f->evo_offer = 0; f->evo_wait = 0; f->evo_declined = 0;   /* (0.4.3: a slot a paragon left is a plain fish's again;
                                                        0.4.4 audit r1 DW-5: and a declined one's - no wait, nothing declined) */
    f->lab = 0;                                          /* (... and a lab fish's) */
    f->stage = stage;
    f->starve_flagged = false;
    f->trust = 5.0f;
    f->goal.id = GOAL_EXPLORE; f->goal.urgency = 3; f->goal.confidence = 1; f->goal.runner_up = GOAL_COUNT;
    f->goal_age = 0; f->ask_age = 99; f->dart_timer = 0; f->dart_x = f->x; f->dart_y = f->y; f->hesitate = 0;
    f->bored = 0; f->goal_prev = GOAL_COUNT; f->zone_last = -1; f->explore_set = false; f->breather = 0;
    f->gdepth = FISH_DEPTH_FRONT; f->gdepth_want = 0xff; f->gdepth_rest = FISH_DEPTH_BEHIND; f->pdepth = FISH_DEPTH_FRONT; f->pdepth_want = 0xff;
    /* its own order of first visits - from the slot, not the tank's RNG, so a
     * seeded run (the selftests) draws the same numbers it did before */
    for (int z = 0; z < 6; z++) f->zone_seen[z] = -(float)((slot * 37 + z * 13) % 60);
    f->eaten = 0; f->eaten_player = 0; f->at_bubbles = false; f->meal_due = false; f->meal_pay_wait = 0;
    /* its own spot by the reef: bolder fish rest a little further out */
    f->rest_dx = 8 + slot * 24 + bold * 14; f->rest_dy = -slot * 9 - tank_randf(t, 0, 10);   /* a body apart (was 9 px per slot) */
    f->sig = 0xffffffffu; f->ms_bits = 0; f->ms_seen = 0;
    f->color = p->color; f->fin = p->fin; f->accent = p->accent;
    f->parent_a = f->parent_b = -1;
    f->shape = SHAPE_CLASSIC; f->fins = FINS_CLASSIC; f->pattern = PATTERN_BARS;
    tank_clear_body(f); tank_clear_fin_len(f); f->body_c[0] = f->body_c[1] = 0; f->finl_c[0] = f->finl_c[1] = f->finl_c[2] = 0;
    for (int g = 0; g < GENE_N; g++) f->carried[g] = (uint8_t)tank_gene(f, g);   /* nothing hidden until rolled or inherited */
    f->mutated = 0; f->from_b = 0; f->from_carried = 0;
    f->uid = 0; f->uid = tank_new_uid(t); f->parent_uid[0] = f->parent_uid[1] = 0;
    f->away = false; f->homeward = false; f->follow_uid = 0; f->door = DOOR_NONE; f->door_edge = 0; f->door_seen = -1e6f; f->door_refused = 0;
    f->door_sent = false; f->deported = false; f->bolt_home = false;   /* (2026-11-02: a slot a fish was GIVEN out of kept its door_sent - the next
                                                                         fish made there hovered at every open door and never asked to cross) */
    f->born_away = false;            /* (0.4.1 audit round 1, R-seam-link-progression F1: the slot a fry of ours next door left kept it -
                                        the next fish made there missed its count badge, and its first trip home owed a second welcome
                                        and paid +20 again) */
}

void tank_set_bubble_x(tank_t *t, float x) {
    /* clear of the grass corner's spot (the fish's other landmark) and of the glass;
       grass is fine - the beds cover most of the width and the default spot
       already rises through one */
    float lo = t->reef_x + 50, hi = TANK_FX1 - 30;
#ifdef TANK_P4
    /* THE BIG SCREENS (0.4.4, #help 8": "Bubbles cannot reach left edge"): the reef spot stands 192 px off the left glass
       here (0.15 of the floor; on the 1.8 it is 67), so the column may also stand left of it, as near the left glass as the
       right: anywhere but within 50 px of the spot, a drag through that band taken to its nearer side */
    if (x < lo) x = x <= t->reef_x - 50 ? fmaxf(x, TANK_FX0 + 30) : x < t->reef_x ? t->reef_x - 50 : lo;
#else
    if (x < lo) x = lo;
#endif
    if (x > hi) x = hi;
    float dx = x - t->bubble_x;
    t->bubble_x = x;
    for (int i = 0; i < MAX_BUBBLE; i++) if (t->bubble[i].column) t->bubble[i].x += dx;   /* the column moves as one */
}

static void place_near_reef(tank_t *t, fish_t *f) {
    f->x = t->reef_x + tank_randf(t, -10, 30); f->y = t->reef_y - 30 + tank_randf(t, -10, 10);
    f->heading = tank_randf(t, -0.6f, 0.6f); tank_fish_face(f);
}

void tank_new_population(tank_t *t) {
    /* two random presets */
    int a = (int)tank_randf(t, 0, ROSTER_N - 0.001f);
    int b = (int)tank_randf(t, 0, ROSTER_N - 1.001f); if (b >= a) b++;
    /* personalities rolled with a guaranteed contrast so the pair reads as
     * two characters at a glance (docs/progression-next.md, Act 1) */
    float ba, bb, sa, sb;
    do { ba = tank_randf(t, 0.1f, 0.9f); bb = tank_randf(t, 0.1f, 0.9f); } while (fabsf(ba - bb) < 0.45f);
    do { sa = tank_randf(t, 0.1f, 0.9f); sb = tank_randf(t, 0.1f, 0.9f); } while (fabsf(sa - sb) < 0.3f);
    /* both start as FRY: the founding pair grows up on the keeper's watch
     * (progression halved the stage clocks to match - 0.5/3/24 tended hours) */
    tank_make_fish(t, 0, a, sa, ba, STAGE_FRY);
    tank_make_fish(t, 1, b, sb, bb, STAGE_FRY);
    tank_roll_carried(t, 0); tank_roll_carried(t, 1);   /* the founders' secrets */
    t->n_fish = 2;
}

#define TEMPER_OWN 0.33f   /* the chance a fry rolls a trait of its own (tank_add_fish) */

int tank_add_fish(tank_t *t, int parent_a, int parent_b) {
    if (t->n_fish >= N_FISH_MAX) return -1;
    int used[ROSTER_N] = {0};
    for (int i = 0; i < t->n_fish; i++) used[t->fish[i].preset]++;
    int least = t->n_fish, free_n = 0, free_idx[ROSTER_N];   /* a kind nobody has; past six fish (the home tank's ten) */
    for (int i = 0; i < ROSTER_N; i++) if (used[i] < least) least = used[i];   /* kinds repeat: the least-worn of them */
    for (int i = 0; i < ROSTER_N; i++) if (used[i] == least) free_idx[free_n++] = i;
    if (!free_n) return -1;
    int preset = free_idx[(int)tank_randf(t, 0, free_n - 0.001f)];
    /* a parent is one of ours, or a visitor (a cross-tank fry, phase 5) */
    #define PARENT_OK(i) (((i) >= 0 && (i) < t->n_fish) || (tank_is_visitor(i) && t->vis_used[(i) - N_FISH_MAX]))
    int ia = PARENT_OK(parent_a) ? parent_a : 0;
    int ib = PARENT_OK(parent_b) ? parent_b : (t->n_fish > 1 ? 1 : 0);
    #undef PARENT_OK
    const fish_t *pa = &t->fish[ia], *pb = &t->fish[ib];
    /* temper (2026-10-29, Strato: variety, not strong biases): each trait from
     * the parents' BIRTH tempers - what drifted in them was their life, not
     * their blood - blended at a ratio of its own +-0.15, and one trait in
     * TEMPER_OWN rolled fresh in the founders' range (its own fish, like a
     * founder). It was the drifted values' average +-0.15: a bold generation
     * bred bold fry, and a family of five squeezed to the middle (spread 0.20
     * -> 0.09 in eight generations; now 0.16, no more fish at the ends than
     * the founders have - sim --selftest-temper). */
    float bold = tank_randf(t, 0, 1) < TEMPER_OWN ? tank_randf(t, 0.1f, 0.9f)
               : clampf(lerpf(pb->bold0, pa->bold0, tank_randf(t, 0, 1)) + tank_randf(t, -0.15f, 0.15f), 0.05f, 0.95f);
    float soc  = tank_randf(t, 0, 1) < TEMPER_OWN ? tank_randf(t, 0.1f, 0.9f)
               : clampf(lerpf(pb->sociable0, pa->sociable0, tank_randf(t, 0, 1)) + tank_randf(t, -0.15f, 0.15f), 0.05f, 0.95f);
    int slot = t->n_fish;
    tank_make_fish(t, slot, preset, soc, bold, STAGE_FRY);
    /* its look is the family's, not the preset's (2026-09-14; heredity 0.4).
       Which parent is "a" stays a coin on the tank's own stream, as it was
       (the genes draw on theirs, so nothing else in a seeded run moves) */
    if (tank_randf(t, 0, 1) < 0.5f) { int x = ia; ia = ib; ib = x; pa = &t->fish[ia]; pb = &t->fish[ib]; }
    fish_t *f = &t->fish[slot];
    int show[GENE_N], keep[GENE_N];
    bool show_b[GENE_N], show_c[GENE_N], keep_c[GENE_N];   /* whose copy is shown (b: parent b's), and was each copy the carried one */
    f->from_b = 0; f->from_carried = 0;
    for (int g = 0; g < GENE_N; g++) {
        /* one copy from each parent: the one it shows, or (GENE_PASS_CARRIED)
           the one it carries; the fry shows one of the two, carries the other */
        bool ca = gene_f(t) < GENE_PASS_CARRIED, cb = gene_f(t) < GENE_PASS_CARRIED;
        int va = ca ? pa->carried[g] : tank_gene(pa, g), vb = cb ? pb->carried[g] : tank_gene(pb, g);
        if (gene_f(t) < 0.5f) { show[g] = va; keep[g] = vb; if (ca) f->from_carried |= 1u << g; show_b[g] = false; show_c[g] = ca; keep_c[g] = cb; }
        else { show[g] = vb; keep[g] = va; f->from_b |= 1u << g; if (cb) f->from_carried |= 1u << g; show_b[g] = true; show_c[g] = cb; keep_c[g] = ca; }
    }
    /* a mutation: one gene shows a value neither parent shows - one neither
       carries either, when one is left */
    f->mutated = 0;
    bool force = t->mutate_next; t->mutate_next = false;
    if (force || gene_f(t) < GENE_MUTATION) {
        int g = gene_i(t, GENE_N), n = tank_gene_values(g), cand[LOOK_N], nc = 0;
        int sa = tank_gene(pa, g), sb = tank_gene(pb, g);
        for (int pass = 0; pass < 2 && !nc; pass++)
            for (int v = 0; v < n; v++)
                if (v != sa && v != sb && (pass || (v != pa->carried[g] && v != pb->carried[g]))
                    && !(g == GENE_ACCENT && LOOK_ACCENT[v] == LOOK_BODY[show[GENE_BODY]])   /* markings that match */
                    && !(g == GENE_BODY && LOOK_BODY[v] == LOOK_ACCENT[show[GENE_ACCENT]]))  /* the body would vanish */
                    cand[nc++] = v;
        if (nc) { show[g] = cand[gene_i(t, nc)]; f->mutated = (uint8_t)(g + 1); f->from_carried &= ~(1u << g); }
    }
    f->evo = 0; f->evo_offer = 0;
    tank_evo_family(t, f, pa, pb);                       /* (0.4.3) a paragon parent's part: one of its three, 3 times in 4 */
    /* the body before the markings: tank_set_look keeps them apart */
    tank_set_look(t, slot, LOOK_BODY[show[GENE_BODY]], LOOK_ACCENT[show[GENE_ACCENT]]);
    f->shape = (uint8_t)show[GENE_SHAPE]; f->fins = (uint8_t)show[GENE_FINS]; f->pattern = (uint8_t)show[GENE_PATTERN];
    for (int g = 0; g < GENE_N; g++) f->carried[g] = (uint8_t)keep[g];
    /* THE BODY AND FIN VALUES (0.4.3 item 10) ride with their gene's copy: a stretched body comes down with the
       SHAPE copy it belongs to, a fin's lengths with the FINS copy - never blended, so a family keeps its look.
       A mutation shows a named body or set, as it always has. A shown copy that has values drifts a few percent
       (the only new draws on the genes' stream: a family nobody stretched draws none, and breeds as before) */
    {   const fish_t *ps = show_b[GENE_SHAPE] ? pb : pa, *pk = show_b[GENE_SHAPE] ? pa : pb;
        memcpy(f->body,   show_c[GENE_SHAPE] ? ps->body_c : ps->body, 2);
        memcpy(f->body_c, keep_c[GENE_SHAPE] ? pk->body_c : pk->body, 2);
        ps = show_b[GENE_FINS] ? pb : pa; pk = show_b[GENE_FINS] ? pa : pb;
        memcpy(f->finl,   show_c[GENE_FINS] ? ps->finl_c : ps->finl, 3);
        memcpy(f->finl_c, keep_c[GENE_FINS] ? pk->finl_c : pk->finl, 3);
        if (f->mutated == GENE_SHAPE + 1) tank_clear_body(f);
        if (f->mutated == GENE_FINS + 1) tank_clear_fin_len(f);
        if (tank_body_set(f)) {
            float len, dep; tank_body(f, &len, &dep);
            len *= 1 + (gene_f(t) * 2 - 1) * BODY_DRIFT; dep *= 1 + (gene_f(t) * 2 - 1) * BODY_DRIFT;
            tank_set_body(f, len, dep);                  /* (the shape's name follows the body) */
        }
        if (tank_finl_set(f)) {
            float fl[3]; tank_fin_len(f, fl);
            for (int k = 0; k < 3; k++) tank_set_fin_len(f, k, fl[k] * (1 + (gene_f(t) * 2 - 1) * BODY_DRIFT));
        }
    }
    f->parent_a = (int8_t)(ia < N_FISH_MAX ? ia : -1); f->parent_b = (int8_t)(ib < N_FISH_MAX ? ib : -1);   /* (a visitor parent is no slot of this tank: its ID says who) */
    f->parent_uid[0] = pa->uid; f->parent_uid[1] = pb->uid;   /* who they are, wherever they go (after the coin swap) */
    place_near_reef(t, &t->fish[slot]);
    t->fish[slot].hunger = 4; t->fish[slot].trust = 4;
    t->n_fish++;
    return slot;
}

/* a fry from the shop (0.3.5): no parents - a free roster slot, the look it
 * was offered in, a temperament of its own (nobody's to inherit), and in at
 * the surface under the middle of the glass, as if poured from the bag */
int tank_add_bought_fry(tank_t *t, uint32_t body, uint32_t accent) {
    if (t->n_fish >= N_FISH_MAX) return -1;
    int used[ROSTER_N] = {0};
    for (int i = 0; i < t->n_fish; i++) used[t->fish[i].preset]++;
    int least = t->n_fish, free_n = 0, free_idx[ROSTER_N];   /* a kind nobody has; past six (the home tank's ten) the least-worn, */
    for (int i = 0; i < ROSTER_N; i++) if (used[i] < least) least = used[i];   /* as tank_add_fish (a bought fry was refused at seven) */
    for (int i = 0; i < ROSTER_N; i++) if (used[i] == least) free_idx[free_n++] = i;
    if (!free_n) return -1;
    int preset = free_idx[(int)tank_randf(t, 0, free_n - 0.001f)];
    int slot = t->n_fish;
    tank_make_fish(t, slot, preset, tank_randf(t, 0.1f, 0.9f), tank_randf(t, 0.1f, 0.9f), STAGE_FRY);   /* the founders' range (was 0.25..0.75) */
    tank_set_look(t, slot, body, accent);
    fish_t *f = &t->fish[slot];
    f->parent_a = f->parent_b = -1;
    f->x = TANK_W * 0.5f + tank_randf(t, -30, 30); f->y = tank_glass_top(f->x) + 30;
    f->heading = tank_randf(t, 1.2f, 1.9f); tank_fish_face(f);   /* heading down into the water */
    f->hunger = 4; f->trust = 4;
    t->n_fish++;
    return slot;
}

bool tank_remove_fish(tank_t *t, int idx) {
    if (idx < 0 || idx >= t->n_fish) return false;
    for (int i = idx; i < t->n_fish - 1; i++) {
        t->fish[i] = t->fish[i + 1];
        t->sd_paid_fish[i] = t->sd_paid_fish[i + 1];
        /* its spot by the reef is its slot's (tank_make_fish): a slot nearer,
           so the next arrival's spot is free again */
        t->fish[i].rest_dx -= 24; t->fish[i].rest_dy += 9;
    }
    t->n_fish--;
    t->sd_paid_fish[t->n_fish] = 0;
    memset(&t->fish[t->n_fish], 0, sizeof t->fish[t->n_fish]);   /* the slot it leaves keeps nothing for the next fish made there (F1) */
    for (int i = 0; i < t->n_fish; i++) {
        fish_t *f = &t->fish[i];
        if (f->parent_a == idx) f->parent_a = -1; else if (f->parent_a > idx) f->parent_a--;
        if (f->parent_b == idx) f->parent_b = -1; else if (f->parent_b > idx) f->parent_b--;
    }
    t->courting = false; t->court_a = t->court_b = -1; t->court_active = 0;   /* progression picks the pair again */
    t->spawning = false; t->spawn_danced = 0;
    t->stage_fish = -1;
    t->roster_gen++; t->roster_shift++; t->removed_slot = (int8_t)idx;
    return true;
}

void tank_init(tank_t *t, uint32_t seed) {
    t->rng = seed ? seed : 0xC0FFEE;
    t->gene_rng = (t->rng * 2654435761u) ^ 0x5bd1e995u; if (!t->gene_rng) t->gene_rng = 0x5bd1e995u;
    memset(&t->sdg, 0, sizeof t->sdg);   /* sand dollar gifts (0.4.2): none in flight, none seen - a load restores them */
    t->uid = 0; t->uid_n = 0;      /* a new tank's ID comes with its first fish (tank_ensure_ids); a load restores it */
    t->n_fish = 0;                 /* progression_boot restores or calls tank_new_population */
    /* the tank link (0.4): no visitors, no open doors, no fish due home - a
       tank on the stack starts with garbage here (2026-10-05: a selftest's
       stack tank grew a "visitor" with a garbage heading and norm_ang spun
       forever, 1 run in 10), and a re-init must not keep the last session's */
    for (int k = 0; k < N_VISIT_MAX; k++) { t->vis_used[k] = false; t->vis_pending[k] = false; t->vis_badge[k] = -1; t->fry_rolled[k] = 0; }
    t->link_badge = -1; t->deport_uid = 0; t->fry_mate = 0; t->fry_ask_at = t->fry_room_at = -1e6f; t->fry_ask_uid = 0;
    for (int h = 0; h < TANK_FRY_HOLDS; h++) { t->fry_hold[h].peer = t->fry_hold[h].parent = 0; t->fry_hold[h].until = 0; }
    t->cap_over = 0; t->vis_coming = 0;
    t->breed_a = t->breed_b = 0; t->breed_paid = 0;   /* SELECTIVE BREEDING: no pair in a new tank (a load restores one) */
    for (int i = 0; i < 6; i++) { t->bond[i].vis = t->bond[i].mate = 0; t->bond[i].s = t->bond[i].need = 0; }
    t->fry_partner = 0; t->fry_home_room = -1; t->fry_give_k = -1; t->fry_force = -1; t->fry_asked = t->fry_give_sent = false; t->fry_give_parent = 0;
    t->door_open[0] = t->door_open[1] = false;
    t->link_restore_at = 0;
    for (int i = 0; i < MAX_FOOD; i++) t->food[i].alive = false;
    t->bubble_x = BUBBLE_X_DEFAULT; t->bubble_y = TANK_BOT * 0.5f;   /* matches gen_traces.py; setup may move x */
    for (int i = 0; i < MAX_BUBBLE; i++) {
        bubble_t *b = &t->bubble[i];
        b->column = i < 10;
        b->x = b->column ? t->bubble_x + tank_randf(t, -10, 10) : tank_randf(t, TANK_FX0 + 12, TANK_FX1 - 12);
        b->y = tank_randf(t, 0, TANK_BOT);
        b->vy = tank_randf(t, 14, 30);
        b->wobble = tank_randf(t, 0, TAU);
    }
    t->reef_x   = TANK_FX0 + TANK_FW * 0.15f; t->reef_y   = TANK_BOT * 0.85f;
    t->clock = 0; t->night = false; t->light_known = false; t->idle_s = 0;
    t->light_idle_s = LIGHT_IDLE_S; t->light_auto = false; t->light_manual_off = false; t->light_tip_seen = false;
    t->tap_lit = false; t->still_hush = 0; t->press_lit = t->press_known = false;
    t->orient_lock = false; t->autofeed_off = false;
    t->screen_turned = false;
    t->light_override = false; t->light_on = true;
    t->hold_active = false; t->hold_time = 0; t->hold_approached = false;
    t->tap_count = 0; t->tap_burst_t = 99; t->startled = false;
    t->startle_cooldown = 0;
    t->feed_spot_x = -1; t->player_feedings = 0; t->feed_open = false; t->hold_approaches = 0; t->greet_timer = 0;
    t->courting = false; t->court_a = t->court_b = -1;
    t->court_cool = 30; t->court_active = 0;
    t->spawning = false; t->spawn_danced = 0; t->ui_cover = false;
    t->ravenous = false; t->trickle_off = false;
    t->stage_fish = -1; t->hold_light = false;
    t->drag_active = false; t->drag_has_prev = false; t->drag_dist = 0;
    for (int b = 0; b < VEG_BEDS_MAX; b++) {
        /* a fresh tank's canopy has a natural profile: fronds within +-0.04
           of VEG_START, seeded per slot so it's the same tank every boot */
        for (int i = 0; i < VEG_FRONDS_MAX; i++) {
            uint32_t h = (uint32_t)((b * 17 + i + 1) * 2654435761u);
            t->veg_h[b][i] = VEG_START + ((int)(h >> 8 & 255) - 128) / 128.0f * 0.04f;
        }
    }
    veg_sync(t);
    t->slash_armed = t->slash_engaged = t->slash_cut = false;
    t->slash_h = t->slash_v = 0;
    t->tool = TOOL_HAND; t->tool_idle = 0;
    for (int i = 0; i < ALGAE_CELLS; i++) t->algae[i] = 0;
    t->algae_acc = 0; t->trims = 0; t->cells_cleaned = 0;
    t->algae_colonies = 0; t->trim_px = 0;
    memset(t->crit_name, 0, sizeof t->crit_name);   /* (a new tank's critters are new animals: no names, 0.4.2) */
    t->sd_balance = t->sd_earned = 0; t->sd_unlocks = 0; t->sd_shelved = 0; t->sd_locked = 0; t->bg_now = 0;   /* (Open Water: a new tank never keeps the last one's background, 0.4.1) */
    for (int i = 0; i < N_FISH_MAX; i++) t->sd_paid_fish[i] = 0;
    t->sd_colonies_paid = t->sd_inches_paid = 0; t->sd_receipts = SD_RCPT_KNOWN;   /* (a fresh tank: nothing paid, and known - round 2) */
    t->snail_x = -1; t->snail_y = -1; t->snail_heading = 0; t->snail_cell = -1; t->snail_graze = 0;
    t->snail_grazed = 0; t->snail_sleep_acc = 0;
    t->urchin_x = -1; t->urchin_bed = t->urchin_frond = -1; t->urchin_appetite = 0; t->urchin_chew = 0;
    t->urchin_to = -1; t->urchin_rest = 0; t->urchin_grazed_px = 0; t->urchin_front = false; t->urchin_dy = 0;   /* behind, as it always was, until its first move rolls a lane */
    t->cr_x = -1; t->cr_y = 0; t->cr_tilt = 0; t->cr_facing = 1; t->cr_variant = 0; t->cr_mode = CR_REST; t->cr_mode_s = 0; t->cr_poke = 0; t->cr_eaten = 0; t->cr_fidget_kind = CR_FID_NONE; t->cr_fidget = 0; t->cr_next_fidget = 2; t->cr_shuffle_to = -1; t->cr_taps = 0; t->cr_tap_t = -100; t->cr_scurry = false; t->cr_hide = 0; t->cr_back = 0; t->cr_inn = 0; t->cr_cave = -1; t->cr_food = -1; t->cr_side = 1;
    t->cr_to = -1; t->cr_timer = 0; t->cr_gait = 0; t->cr_climb = 0; t->cr_outing = 0; t->cr_since_climb = 0; t->cr_nibble = 0; t->cr_nibble_i = 0;
    t->cr_startle_cool = 0; t->cr_find = 0; t->cr_find_cool = 0; t->cr_found = 0; t->cr_found_paid = 0; t->oc_growth = 0; t->oc_found = 0; t->oc_found_paid = 0; t->oc_fav = 0; t->oc_grow_s = 0; t->cr_show = 0; t->oc_spat_cool = 0; t->oc_visit_in = 60; t->oc_find_wait = -1; t->oc_sleep_owed = 0; tank_octopus_release(t); t->cr_was_night = false; t->cr_stood = false; t->cr_lane_front = true; t->cr_next_dig = false;
    t->cr_claim = -1; t->cr_shoo = 0; t->cr_meals = 0; t->cr_full = 0; t->shrimp_fp = -1; t->shrimp_flee = 0; t->shrimp_avoid_x = 0; t->shrimp_avoid_s = 0;
    t->sh_x = -1; t->sh_y = 0; t->sh_bed = t->sh_frond = -1; t->sh_mode = SH_DRIFT; t->sh_facing = 1;
    t->sh_akind = SH_ANCHOR_NONE; t->sh_aitem = -1; t->sh_ax = t->sh_ay = t->sh_ahw = t->sh_aref = 0; t->sh_front = t->sh_front_want = false; t->sh_obed = -1; t->sh_opost = -1; t->sh_orow = false;
    t->sh_hitched = t->sh_credited = false; t->sh_tx = t->sh_ty = 0; t->sh_stay = 0; t->sh_look = 0; t->sh_vx = t->sh_vy = 0;
    t->sh_pose = SH_POSE_BLADE; t->sh_land = 0;
    t->sh_s = 0; t->sh_hitches = 0; t->sh_trust_passed = 0;
    t->sh_eaten = 0; t->sh_snack_pay = 0; t->sh_snack_cool = 0; t->sd_snacks_paid = 0;
    t->sh_snap = -1; t->sh_snap_food = -1; t->sh_turn = 0;
    t->plant_x = 0; t->plant_z = DECOR_Z_BACK; t->plant_under = 0;
    t->castle_x = 0; t->castle_z = DECOR_Z_FRONT; t->castle_stage = 0;
    t->coral_x = 0; t->coral_z = DECOR_Z_FRONT; t->coral_rgb = 0; t->coral_growth = 0; t->coral_acc = 0;
    t->cluster_x = 0; t->cluster_z = DECOR_Z_FRONT; t->cluster_scheme = 0; t->cluster_growth = 0; t->cluster_acc = 0;
    t->tank_ms_bits = 0; t->tank_ms_seen = 0; t->ask_rr = 0; t->advisor_asks = 0;
    tank_scatter_food(t, 2);
}

#define TAP_WINDOW      0.5f    /* taps closer than this form a burst */
#define STARTLE_RADIUS  140.0f  /* fish this close to an aggressive tap bolt */
#define STARTLE_COOLDOWN 6.0f   /* calm seconds before the spook wears off */
#define HOLD_RADIUS     1000.0f /* a resting finger is seen from anywhere on the
                                 * glass (2026-09-04, was 160: a fish only came
                                 * when you held next to it, which hid the
                                 * trust tell) */
#define HOLD_ATTRACT_S  2.7f    /* hold_time before fish approach; platforms
                                 * report holds ~0.3 s in, so ≈3 s of contact */
#define HOLD_HUNGER_VETO 7.5f   /* this hungry, a fish ignores the finger */
#define SPAWN_NEAR_PX   20.0f   /* past the courtship loop's reach: a parent this close is circling in the fronds */
/* round the finger, not under it (0.3.9.3, Metalus on the pendant: "the touch and hold hides all my fish
 * under my finger"; Strato: not a defined point either - "swimming in a bit of a circular pattern around ...
 * with a bit of a buffer ... with the ability to cross over to the other side", never "consistently group to
 * the top of the finger"). The fish that come in swim a loose ring round the fingertip as one company: the
 * ring drifts one way, then back after a while; each fish keeps a little behind the one before (close enough
 * to stay nose to tail - the social warmth, SOCIAL_HOLD_GAIN), wanders in and out of its own radius, and now
 * and then one crosses to the far side and comes back. Clamped to the glass by a wall or the sand. */
#define HOLD_RING_R       64.0f  /* px from the touch point: the fingertip (~30) + a buffer + half a fish */
#define HOLD_RING_WOBBLE  10.0f  /* ... in and out of it, each fish its own */
#define HOLD_RING_W       0.07f  /* rad/s the places drift (~4 px/s: a fish shifts its spot now and then, not a lap) */
#define HOLD_RING_GAP     0.62f  /* rad between a fish and its partner (~45 px: a body apart, past the separation's push, still company) */
#define HOLD_GATHERED_PX  100.0f  /* a fish this close to a drawing finger has come to it (social warmth, 2026-10-29;
                                   0.3.9.3: the ring's outer reach, 1.2 x (R + wobble) to the side; was 45 under the fingertip) */
#define HOLD_APPROACH_FROM 140.0f /* a hold-approach must START at least this far out - past the ring:
                                 * a fish already at the finger earns nothing (0.3.9.3: was 60 / 30, under the fingertip) */
#define HOLD_APPROACH_AT   HOLD_GATHERED_PX   /* ... and come in this close: onto the ring */
#define TRUST_PER_S        0.012f /* trust a fish earns a second under a resting finger (0.3.6: was 0.02;
                                   * Strato: "a bit slower" so the seahorse's double is worth having) */
#define SEAHORSE_TRUST_X   2.0f   /* ... times this while the seahorse hangs on the finger */

bool tank_at_finger(const tank_t *t, int i) {   /* (hold_time, not hold_active: the tick consumes the
                                                   flag, and the time drops to 0 the frame the finger lifts) */
    return t->hold_time >= HOLD_ATTRACT_S
        && tank_dist(t->fish[i].x, t->fish[i].y, t->hold_x, t->hold_y) < HOLD_GATHERED_PX;
}

/* ---- hunger economy (2026-09-01) ----
 * The prototype's per-second metabolism (0.15 + 0.12*bold: fed to starving
 * in under a minute) shipped unchanged into a tank the keeper tends for a
 * few minutes at a time - and the trickle that fed the prototype's single
 * fish was scaled per FRAME, so at the device's 25 fps it dropped 2.4x fewer
 * pellets than the 60 fps sim and could never keep up with four fish: the
 * school lived at hunger 9-10, begging under the surface (Strato: "ravenous
 * too often, hovering near the top, breaking the experience").
 * Now: a meal lasts ~5-6 minutes of awake time, and the tank's own trickle is
 * HUNGER-GATED and per-second - it drops a pellet only while somebody is
 * really hungry (a few seconds' wait), so an untended tank cycles between
 * "peckish" and "just fed" on its own and never reaches the ravenous
 * threshold (8.5, progression.c) awake. Ravenous begging is once again the
 * after-sleep / long-absence event it was designed to be (tank_tick_sleep's
 * 0.8/h), and the keeper's pellets are what make a fish FULL - play, bubbles,
 * the reef, a friend: the fed-fish repertoire. The advisor sees only banded
 * hunger, so its training distribution is untouched. */
#define HUNGER_PER_S       0.010f   /* fed -> starving in ~17 min (shy fish) */
/* the breather (2026-10-21, Strato's 1.8 after a reset: "sluggish", no "first
 * rest in the seagrass"; a Discord keeper's tank the same for days): the v4
 * brain rests at NIGHT - its teacher rested a lit fish only at energy <= 1,
 * one roll in twenty - while the energy economy below (09-04) was tuned for a
 * brain that rested by day. So a lit tank ran its fish down to 0 in ten
 * minutes and kept them there, crawling at 45%, and a keeper who never turns
 * the light off never saw the seagrass badge. Physiology, like the famine's
 * begging: a spent fish ducks into the nearest canopy and hovers until it has
 * its wind back (the rest rate, ~10 s). The advisor still owns the goal. */
#define BREATHER_AT   1.0f    /* energy under this by day: a breather */
#define BREATHER_TO   4.0f    /* ... until this */
#define BREATHER_NEAR 22.0f   /* settled in the fronds within this: the wind comes back */
#define HUNGER_BOLD_PER_S  0.008f   /* bold fish burn hotter: ~9 min */
#define HUNGER_DART_PER_S  0.012f   /* play costs extra */
#define TRICKLE_HUNGER     7.5f     /* the tank feeds itself only past this (someone) */
#define TRICKLE_RATE       0.15f    /* pellets/s while the gate is open (~7 s wait) */
#define CURIOSITY_SPEND_PER_S 0.25f /* spent at the bubbles / the reef: 9 -> 3 in ~24 s */
#define CURIOSITY_SPEND_RADIUS 60.0f

/* ---- upkeep: the vegetation keeps growing, algae films the glass ----
 * Vegetation is a comfort system, not scenery: fish swim slower inside the
 * canopy and their stress (already in the advisor's schema) answers to it -
 * cover calms (a canopy is a place to hide), a tank being smothered (two
 * beds past VEG_SMOTHER) presses hard, a completely scalped tank is a mild
 * unease that lifts as soon as one tuft regrows. Rates are per real second;
 * tank_tick runs them awake, tank_tick_sleep runs them faster (an untended
 * dark tank is where the garden gets away from you). */
#define VEG_GROW_AWAKE_S    162000.0f /* nubs -> the ceiling in ~45 h awake (was 30 h
                                       * until 2026-09-23: a few hours' sleep put
                                       * every bed at the surface, every time) */
#define VEG_GROW_SLEEP_S    72000.0f  /* ~20 h of sleep (was 10 h): one night takes a
                                       * trimmed bed from a third of the glass to
                                       * two thirds, the second reaches the ceilings */
#define VEG_SWORD_GROW      1.25f     /* the sword plant grows a bit faster than the
                                       * grass (~36 h awake / ~16 h asleep) */
#define VEG_SLOW            0.60f     /* cruise speed factor inside a canopy */
#define ALGAE_STEP_AWAKE_S  240.0f    /* one film growth step per 4 min awake */
#define ALGAE_STEP_SLEEP_S  180.0f    /* (120 until 2026-09-23: a 7 h night filmed the
                                       * glass to the cap, so every morning looked the
                                       * same; now a night lands near ALGAE_DIRTY) */
#define ALGAE_COVER_CAP     0.30f     /* growth stops claiming new cells here */
#define WIPE_RADIUS      (ALGAE_CELL > 24 ? ALGAE_CELL * 0.75f : 20.0f)  /* squeegee half-width around the drag path: 20 px, or three quarters
                                                                            of a big cell (the home tank's 40 px cells, under a finger that wide) */
#define WIPE_ENGAGE_PX   18.0f  /* stroke travel before a drag starts wiping
                                 * (a rolly fingertip tap stays under this) */
#define SLASH_PX         16.0f  /* sideways travel before a stroke is scissors (a
                                 * rolly fingertip tap stays under this; one
                                 * frond pitch is 12 px, so a flick takes 1-2) */
#define SLASH_RATIO      1.5f   /* ... and it must be this much more h than v */
#define SLASH_TOOL_PX    10.0f  /* the SCISSORS picked from the toolbox: the keeper
                                 * said "cut", so a shorter stroke, merely more
                                 * sideways than not, is enough */
#define SLASH_START_PX   10.0f  /* a slash must START this close to a FROND's tip
                                 * (upward) - not the bed's box: a cleaning scrub
                                 * begun mid-glass over a tall bed used to arm the
                                 * scissors (Strato, 2026-09-04) */
#define SLASH_START_SIDE_PX 16.0f /* ... and this close to a spine SIDEWAYS: the pad
                                 * of a fingertip is ~6 mm = 75 px on this glass, so
                                 * a landing a pitch beside a bed's outer frond has
                                 * that frond under the finger (a stroke begun at
                                 * the glass, heading in, used to arm nothing) */
#define SLASH_REACH_PX    8.0f  /* the fingertip's reach past its REPORTED point: a
                                 * stroke cuts the frond up to this far beyond where
                                 * it lands and where it lifts. The touch point is
                                 * the pad's centre; the outer frond of a bed stands
                                 * 24 px from the glass and the centre stops short of
                                 * it, so "the last blade never trips" (Strato,
                                 * 2026-09-14). Two thirds of the 12 px pitch: a flick
                                 * still takes only the fronds it visibly covers. */
#define SLASH_WALL_PX       48.0f /* a frond this close to a side wall is a WALL frond ... */
#define SLASH_WALL_SIDE_PX  96.0f /* ... and a stroke that starts on no frond of its bed,
                                 * but this close to it on its OPEN side (no higher
                                 * than its tip), is aimed at it: armed, and once it
                                 * is in among the wall fronds, heading for the wall,
                                 * it runs on into the wall. No finger can stand on a
                                 * frond 19 px from the glass, or come at it from the
                                 * wall: the pad meets the bezel and its center stops
                                 * 2-4 mm short. With its neighbors mown, a bed's
                                 * outer frond stood where no stroke could begin or
                                 * end (Strato's log, 2026-10-01: 73 tries at one,
                                 * starting 29..106 px from the wall, lifting at
                                 * 39..66). A stroke that starts ON a frond of that
                                 * bed keeps the precise reach above. */

static int popcount32u(uint32_t v) { int n = 0; while (v) { n += v & 1; v >>= 1; } return n; }

/* canopy geometry: one source of truth for render, the trim hit test and the
 * in-canopy slowdown. Bed 0 is the reef bed (milestone lushness widens its
 * base, as ever); growth adds fronds (out, wider) and segments (up, toward
 * the surface). Height IS growth (2026-09-04): every bed's tallest frond
 * stands g of the way from the floor to the surface - at growth 1 it
 * touches the tank ceiling, whichever bed it is - so "85% grown" and "85%
 * of the tank's height" are the same thing for the comfort band below. At
 * VEG_NUB the fronds are ~5 segment green stubble. */
static int veg_segs(float h) { return 2 + (int)(h * (VEG_SEGS_FULL - 2)); }
/* frond pitch per bed: grass at 12 px; the sword plant's broad leaves at 14 */
static int veg_pitch(int b) { return b == 3 ? 14 : 12; }
static void veg_bed_base(const tank_t *t, int b, float *bx0, int *n) {
    int lush = popcount32u(t->tank_ms_bits); if (lush > 4) lush = 4;
    int base_n;
    if (b == 0)      { *bx0 = t->reef_x - 24 - lush * 6; base_n = 5 + lush; }
#ifdef TANK_ROUND                                          /* the bowl's floor is 358 px, not 448: the two right-hand beds keep
                                                              their place against the right glass, the reef bed gives up two fronds */
    else if (b == 1) { *bx0 = TANK_FX1 - 72; base_n = 4; }
    else if (b == 2) { *bx0 = TANK_FX1 - 170; base_n = 2; }
#elif defined(TANK_WATCH)                                  /* the watch's portrait floor is 322 px: bed 1 against the right glass, bed 2
                                                              five fronds beside it, the reef bed four fronds fewer - open sand between */
    else if (b == 1) { *bx0 = TANK_FX1 - 72; base_n = 4; }
    else if (b == 2) { *bx0 = TANK_FX1 - 146; base_n = -1; }
#elif defined(TANK_SQUARE)                                 /* the square's floor is 460 px, 12 more than the rectangle's: the two right-hand
                                                              beds keep their place against the right glass (the rectangle's 0.84 x 480
                                                              left bed 1 a frond short of the wall) */
    else if (b == 1) { *bx0 = TANK_FX1 - 72; base_n = 4; }
    else if (b == 2) { *bx0 = TANK_FX1 - 170; base_n = 2; }
#elif defined(TANK_P4)                                     /* the home tank's floor is 1280 px: the two right-hand beds keep their place
                                                              against the right glass (the rectangle's 0.84 x 1280 left bed 1 far off the wall,
                                                              out of the wall-frond gestures' reach); the reef at 0.15 of the floor, 800 px of
                                                              open sand between - more beds for the big tank are a design to come */
    else if (b == 1) { *bx0 = TANK_FX1 - 72; base_n = 4; }
    else if (b == 2) { *bx0 = TANK_FX1 - 170; base_n = 2; }
#else
    else if (b == 1) { *bx0 = TANK_W * 0.84f; base_n = 4; }
    else if (b == 2) { *bx0 = TANK_W * 0.62f; base_n = 2; }
#endif
    else             { *bx0 = tank_decor_x(t, 0) - PLANT_HALF_W; *n = 4; return; }   /* the sword plant
                                                              (2026-09-15): four broad leaves, by default on
                                                              the open floor between the reef bed's widest
                                                              reach (~199) and bed 2 (272) - the keeper's
                                                              to move (tank_decor_set) */
    /* the frond count is fixed per bed now (it used to widen with growth):
       with fronds cut one at a time, a bed's outer fronds can't be allowed
       to vanish because its MEAN height dropped */
    int nn = base_n + 6;
#ifdef TANK_ROUND
    if (b == 0) nn -= 2;
#elif defined(TANK_WATCH)
    if (b == 0) nn -= 4;
#endif
    if (nn > VEG_FRONDS_MAX) nn = VEG_FRONDS_MAX;
    while (nn > 1 && *bx0 + nn * 12 > TANK_FX1 - 8) nn--;   /* beds stop at the glass */
    *n = nn;
}
int tank_veg_beds(const tank_t *t) { return (t->sd_unlocks & SD_ITEM_PLANT) && !(t->sd_shelved & SD_ITEM_PLANT) ? VEG_BEDS_MAX : VEG_BEDS; }
static int veg_grow_beds(const tank_t *t) { return (t->sd_unlocks & SD_ITEM_PLANT) ? VEG_BEDS_MAX : VEG_BEDS; }   /* a plant on the shelf grows on (0.3.9) */
veg_kind_t tank_veg_kind(const tank_t *t, int b) { (void)t; return b == 3 ? VEG_KIND_SWORD : VEG_KIND_GRASS; }
void tank_veg_bed(const tank_t *t, int b, float *x0, float *x1, float *top_y, int *fronds) {
    float bx0; int n;
    veg_bed_base(t, b, &bx0, &n);
    float hmax = 0;
    for (int i = 0; i < n; i++) if (t->veg_h[b][i] > hmax) hmax = t->veg_h[b][i];
    if (x0) *x0 = bx0 - 6;
    if (x1) *x1 = bx0 + n * veg_pitch(b) + 6;
    if (top_y) *top_y = TANK_BOT - 16 - veg_segs(hmax) * VEG_SEG_PX - 4;
    if (fronds) *fronds = n;
}
int tank_nursery_bed(const tank_t *t) {
    int best = -1;
    for (int b = 0; b < tank_veg_beds(t); b++)
        if (t->veg_growth[b] >= VEG_NURSERY && (best < 0 || t->veg_growth[b] > t->veg_growth[best])) best = b;
    return best;
}
/* where the pair circles: low inside the nursery bed, a flat loop that weaves
 * the fronds (body centre ~14 px off the floor line) */
static void court_site(const tank_t *t, float *cx, float *cy, float *rx) {
    int b = tank_nursery_bed(t);
    if (b < 0) { *cx = t->reef_x + 26; *cy = TANK_BOT - 78; *rx = 26; return; }   /* legacy spot */
    float x0, x1; tank_veg_bed(t, b, &x0, &x1, NULL, NULL);
    *cx = (x0 + x1) * 0.5f; *cy = TANK_BOT - 16 - 14;
    float half = (x1 - x0) * 0.5f - 8; *rx = half < 16 ? 16 : half > 30 ? 30 : half;
}
void tank_court_puff(tank_t *t, int n) {
    float sx, sy, sr; court_site(t, &sx, &sy, &sr);
    for (int i = 0; i < MAX_BUBBLE && n > 0; i++) {
        if (t->bubble[i].column) continue;
        t->bubble[i].x = sx + tank_randf(t, -10, 10);
        t->bubble[i].y = sy - 6;
        n--;
    }
}
/* the courtship circle, shared by the tell's episodes and the spawning: the
 * pair weaves a low loop through the nursery on opposite sides - performed
 * rather than printed (reflex presentation; the advisor still owns both
 * goals). Down in the fronds, not mid-water: Strato (2026-09-04) - by the
 * reef it read as two friends at the bubbles. */
/* the breather's spot: low in the nearest seagrass bed with real cover, a
 * body apart per slot; with every bed shaved, the rest spot in the corner */
static void breather_spot(const tank_t *t, const fish_t *f, int idx, float *x, float *y) {
    int best = -1; float bd = 1e9f, bx = 0;
    for (int b = 0; b < tank_veg_beds(t); b++) {
        if (tank_veg_kind(t, b) != VEG_KIND_GRASS || t->veg_growth[b] < VEG_BARE) continue;
        float x0, x1; tank_veg_bed(t, b, &x0, &x1, NULL, NULL);
        float cx = (x0 + x1) * 0.5f, d = fabsf(cx - f->x);
        if (d < bd) { bd = d; best = b; bx = cx; }
    }
    if (best < 0) { *x = t->reef_x + 13 + f->rest_dx; *y = TANK_BOT - 50 + f->rest_dy; return; }
    *x = bx + (idx % 2 ? 14 : -14) + (idx / 2) * 10;
    *y = TANK_BOT - 16 - 14 - (idx % 3) * 6;
    tank_glass_clamp(x, y, 20);
}
static void court_steer(const tank_t *t, const fish_t *f, int idx, float *desired, float *speed) {
    float ph = anim(t) * 1.7f + (idx == t->court_b ? 3.14159f : 0);
    float cx, cy, rx; court_site(t, &cx, &cy, &rx);
    float wx = cx + cosf(ph) * rx, wy = cy + sinf(ph) * 6;
    float to = atan2f(wy - f->y, wx - f->x);
    *desired = norm_ang(*desired + norm_ang(to - *desired) * 0.85f);
    *speed = tank_dist(f->x, f->y, cx, cy) > 90 ? 46 : 30;
}
int tank_veg_frond(const tank_t *t, int b, int i, float *x) {
    float bx0; int n;
    veg_bed_base(t, b, &bx0, &n);
    if (x) *x = bx0 + i * veg_pitch(b);
    return veg_segs(t->veg_h[b][i]);
}
/* veg_growth[b] is the bed's mean frond height - the comfort band, the save
 * and the firmware log read it; recomputed after anything moves a frond */
static void veg_sync(tank_t *t) {
    for (int b = 0; b < VEG_BEDS_MAX; b++) {
        float bx0; int n; veg_bed_base(t, b, &bx0, &n);
        float sum = 0;
        for (int i = 0; i < n; i++) sum += t->veg_h[b][i];
        t->veg_growth[b] = sum / n;
    }
}
/* a frond slot's own number in 0..1, one per salt. A full mix: the plain
 * multiply this replaced stepped ~0.05 per frond, so every grown bed was a
 * smooth slope and not a ragged skyline (2026-10-05) */
static float veg_slot_rand(int b, int i, uint32_t salt) {
    uint32_t h = (uint32_t)(b * VEG_FRONDS_MAX + i) * 0x9E3779B9u ^ salt;
    h ^= h >> 16; h *= 0x7FEB352Du; h ^= h >> 15; h *= 0x846CA68Bu; h ^= h >> 16;
    return (float)(h >> 8) / 16777215.0f;
}
/* frond i of bed b grows toward its own ceiling: a hash of the slot spread
 * over VEG_CAP_LO..VEG_CAP_HI (a different hash than the fresh tank's start
 * profile, so a tall start does not mean a tall ceiling) */
#ifdef TANK_P4
static float g_veg_cap_scale = VEG_CAP_SCALE_P4;   /* THE BIG SCREENS' CEILING (tank.h) */
void tank_veg_cap_scale(float s) { g_veg_cap_scale = s < 0.2f ? 0.2f : s > 1.0f ? 1.0f : s; }
float tank_veg_cap_scale_now(void) { return g_veg_cap_scale; }
#endif
float tank_veg_cap(int b, int i) {
    float cap = VEG_CAP_LO + veg_slot_rand(b, i, 0x5EA62A55u) * (VEG_CAP_HI - VEG_CAP_LO);
#ifdef TANK_P4
    cap *= g_veg_cap_scale;
#endif
#if defined(TANK_ROUND) || defined(TANK_CORNER_R)          /* the bowl closes in over the outer fronds: a tip stops 12 px under the glass
                                                              (the reef bed taken at its widest, the sword plant wherever it stands);
                                                              the watch's and the square's upper corners do the same to the beds by its walls */
    if (b < 3) {
#ifdef TANK_WATCH
        float x = (b == 0 ? TANK_FX0 + TANK_FW * 0.15f - 48 : b == 1 ? TANK_FX1 - 72 : TANK_FX1 - 146) + i * 12;
#else                                                      /* (the bowl's and the square's bed spots) */
        float x = (b == 0 ? TANK_FX0 + TANK_FW * 0.15f - 48 : b == 1 ? TANK_FX1 - 72 : TANK_FX1 - 170) + i * 12;
#endif
        float room = (TANK_BOT - 16 - tank_glass_top(x) - VEG_GLASS_GAP) / (VEG_SEGS_FULL * VEG_SEG_PX);
        if (cap > room) cap = room;
    }
#endif
    return cap;
}
int tank_veg_cap_segs(int b, int i) { return veg_segs(tank_veg_cap(b, i)); }
#ifdef TANK_P4
void tank_veg_cap_clamp(tank_t *t) {
    for (int b = 0; b < VEG_BEDS_MAX; b++)
        for (int i = 0; i < VEG_FRONDS_MAX; i++) { float cap = tank_veg_cap(b, i); if (t->veg_h[b][i] > cap) t->veg_h[b][i] = cap; }
    veg_sync(t);
}
#endif
/* a bed's mean ceiling: what "full" means for it (the smother band) */
static float veg_cap_mean(const tank_t *t, int b) {
    float bx0; int n; veg_bed_base(t, b, &bx0, &n);
    float sum = 0;
    for (int i = 0; i < n; i++) sum += tank_veg_cap(b, i);
#ifdef TANK_P4
    /* THE BIG SCREENS smother at the pocket tanks' height (0.4.4, #help: "stressed when the grass is less than halfway up
       the screen"): the ceiling as it was before THE BIG SCREENS' CEILING cut it (a frame-rate cut, not a smaller tank),
       so a bed smothers at 85% of the 0.72 .. 0.95 skyline - ~0.71 of the way to the surface, where the 1.8's does - and
       not at 85% of the cut one (0.37 .. 0.48: under half). A grown bed (0.43 .. 0.57) is cover, not a smother. */
    return sum / n / g_veg_cap_scale;
#else
    return sum / n;
#endif
}
static void veg_grow(tank_t *t, float dg) {
    for (int b = 0; b < veg_grow_beds(t); b++) {
        float dgb = tank_veg_kind(t, b) == VEG_KIND_SWORD ? dg * VEG_SWORD_GROW : dg;
        for (int i = 0; i < VEG_FRONDS_MAX; i++) {
            float h = t->veg_h[b][i], cap = tank_veg_cap(b, i);
            if (h >= cap) continue;                   /* at (or staged above) its ceiling */
            float room = cap - h;                     /* the last stretch comes in slowly */
            float ease = room < VEG_CAP_TAPER ? fmaxf(0.3f, room / VEG_CAP_TAPER) : 1.0f;
            float pace = 1.0f + (veg_slot_rand(b, i, 0xF20D5u) * 2 - 1) * VEG_PACE_SPREAD;   /* its own pace: a flat cut regrows ragged */
            t->veg_h[b][i] = fminf(cap, h + dgb * pace * ease);
        }
    }
    veg_sync(t);
}
void tank_veg_sync(tank_t *t) { veg_sync(t); }
void tank_veg_set(tank_t *t, int b, float g) {
    for (int i = 0; i < VEG_FRONDS_MAX; i++) t->veg_h[b][i] = g;
    veg_sync(t);
}

/* is (x,y) inside bed b's canopy? */
/* is (x,y) within `side` px of some frond of bed b sideways, and no more than
 * `up` px above its tip? The slash arms only from here. */
static bool veg_near_frond(const tank_t *t, int b, float x, float y, float side, float up) {
    float x0, x1; int n;
    tank_veg_bed(t, b, &x0, &x1, NULL, &n);
    if (x < x0 - side || x > x1 + side) return false;
    for (int i = 0; i < n; i++) {
        float fx; int segs = tank_veg_frond(t, b, i, &fx);
        float tip = TANK_BOT - 16 - segs * VEG_SEG_PX;
        if (fabsf(x - fx) <= side && y >= tip - up) return true;
    }
    return false;
}
/* does (x,y) lie on the OPEN side of one of bed b's wall fronds, within
 * SLASH_WALL_SIDE_PX of it and no more than `up` px above its tip? -1 = a
 * frond by the left wall, +1 = by the right, 0 = no. */
static int veg_wall_frond(const tank_t *t, int b, float x, float y, float up) {
    int n; tank_veg_bed(t, b, NULL, NULL, NULL, &n);
    for (int i = 0; i < n; i++) {
        float fx; int segs = tank_veg_frond(t, b, i, &fx);
        if (y < TANK_BOT - 16 - segs * VEG_SEG_PX - up) continue;
        float d = x - fx;
        if (fx <= TANK_FX0 + SLASH_WALL_PX && d > 0 && d <= SLASH_WALL_SIDE_PX) return -1;
        if (fx >= TANK_FX1 - SLASH_WALL_PX && d < 0 && -d <= SLASH_WALL_SIDE_PX) return 1;
    }
    return 0;
}
static bool veg_inside(const tank_t *t, int b, float x, float y) {
    float x0, x1, ty;
    tank_veg_bed(t, b, &x0, &x1, &ty, NULL);
    return x >= x0 && x <= x1 && y >= ty;
}
bool tank_in_grass(const tank_t *t, float x, float y) {
    for (int b = 0; b < tank_veg_beds(t); b++)
        if (tank_veg_kind(t, b) == VEG_KIND_GRASS && t->veg_growth[b] >= VEG_BARE && veg_inside(t, b, x, y)) return true;
    return false;
}
void tank_reef_spot(const tank_t *t, float *x, float *y) {
    if (tank_decor_in(t, 4)) {                     /* the cluster stands ~75 px off the floor (more with its bloom): the
                                                      orbit, REEF_ORBIT_UP above this, rides round its crown */
        *x = tank_decor_x(t, 4); *y = TANK_BOT - 50;
    } else { *x = t->reef_x; *y = t->reef_y; }
}

/* the scissors: cut every frond whose spine the stroke segment (x0,y0)-(x1,y1)
 * crosses, to the height where it crosses (only ever DOWN, never below nubs).
 * The segment reaches SLASH_REACH_PX past its far end - the finger is a pad,
 * not a point, and the frond just ahead of the reported point at lift is
 * under it (mid-stroke the next segment crosses that frond anyway, at the
 * same height); `landing` (the retroactive first segment of a stroke) reaches
 * the same distance back past its start, for the frond under the finger as
 * it touched down. A frond in the reach is cut at the height of that end.
 * Returns the number of fronds cut. */
static int veg_cut(tank_t *t, float x0, float y0, float x1, float y1, bool landing, int wall) {
    int cuts = 0;
    float lo = x0 < x1 ? x0 : x1, hi = x0 < x1 ? x1 : x0;
    if (x1 >= x0) hi += SLASH_REACH_PX; else lo -= SLASH_REACH_PX;
    if (landing) { if (x1 >= x0) lo -= SLASH_REACH_PX; else hi += SLASH_REACH_PX; }
    if (wall < 0 && x1 < x0 && x1 <= TANK_FX0 + SLASH_WALL_PX) lo = TANK_FX0;                  /* aimed at a wall frond (SLASH_WALL_SIDE_PX) */
    if (wall > 0 && x1 > x0 && x1 >= TANK_FX1 - SLASH_WALL_PX) hi = TANK_FX1;
    float dx = x1 - x0;
    for (int b = 0; b < tank_veg_beds(t); b++) {
        float bx0; int n; veg_bed_base(t, b, &bx0, &n);
        for (int i = 0; i < n; i++) {
            float fx = bx0 + i * veg_pitch(b);
            if (fx < lo || fx > hi) continue;
            float u = fabsf(dx) > 0.001f ? clampf((fx - x0) / dx, 0, 1) : 0;
            float cy = y0 + (y1 - y0) * u;
            float hf = (TANK_BOT - 16 - cy) / ((VEG_SEGS_FULL - 1) * VEG_SEG_PX);
            if (hf < VEG_NUB) hf = VEG_NUB;
            if (hf >= t->veg_h[b][i]) continue;    /* the stroke passed above the tip */
            t->trim_px += (t->veg_h[b][i] - hf) * (VEG_SEGS_FULL - 1) * VEG_PAY_PX;   /* the inches (sand dollars) */
            t->veg_h[b][i] = hf;
            cuts++;
            int puffs = 2;                         /* cut leaves drift up */
            for (int k = 0; k < MAX_BUBBLE && puffs > 0; k++) {
                if (t->bubble[k].column) continue;
                t->bubble[k].x = fx + tank_randf(t, -4, 4);
                t->bubble[k].y = cy - tank_randf(t, 0, 6);
                puffs--;
            }
        }
    }
    if (cuts) veg_sync(t);
    return cuts;
}

/* a film cell that is on the glass: every one in the rectangle; in the bowl,
 * the ones whose centre the circle holds (the grid is the square around it) */
static bool algae_ok(int cx, int cy) {
#ifdef TANK_ROUND
    if (cx < 0 || cx >= ALGAE_COLS || cy < 0 || cy >= ALGAE_ROWS) return false;
    float dx = cx * ALGAE_CELL + ALGAE_CELL * 0.5f - TANK_RAD, dy = cy * ALGAE_CELL + ALGAE_CELL * 0.5f - TANK_RAD;
    return dx * dx + dy * dy <= (TANK_RAD - 6) * (TANK_RAD - 6);
#elif defined(TANK_CORNER_R)                               /* the watch: not the cells its round corners hide (the last column and
                                                              row hang off the frame: their centres are still on the glass) */
    float px = cx * ALGAE_CELL + ALGAE_CELL * 0.5f, py = cy * ALGAE_CELL + ALGAE_CELL * 0.5f, ccx, ccy;
    if (px > TANK_W - 1) px = TANK_W - 1;
    if (py > TANK_H - 1) py = TANK_H - 1;
    return corner_in(px, py, &ccx, &ccy) <= TANK_CORNER_R - 4;
#else
    (void)cx; (void)cy; return true;
#endif
}
int tank_algae_cells(void) {
    static int n;
    if (!n) for (int i = 0; i < ALGAE_CELLS; i++) n += algae_ok(i % ALGAE_COLS, i / ALGAE_COLS);
    return n;
}
float tank_algae_cover(const tank_t *t) {
    int covered = 0;
    for (int i = 0; i < ALGAE_CELLS; i++) covered += t->algae[i] > 0;
    return (float)covered / tank_algae_cells();
}

/* one film step: thicken a covered cell, or claim a fresh one (preferring
 * cells next to existing film, then the glass edges - the way a real tank
 * fouls from the corners in) until the dapple cap is reached */
void tank_grow_algae(tank_t *t, int steps) {
    for (int s = 0; s < steps; s++) {
        int covered = 0;
        for (int i = 0; i < ALGAE_CELLS; i++) covered += t->algae[i] > 0;
        bool claim = covered < (int)(tank_algae_cells() * ALGAE_COVER_CAP);
        for (int try = 0; try < 8; try++) {
            int cx = (int)tank_randf(t, 0, ALGAE_COLS - 0.001f);
            int cy = (int)tank_randf(t, 0, ALGAE_ROWS - 0.001f);
            uint8_t *cell = &t->algae[cy * ALGAE_COLS + cx];
            if (!algae_ok(cx, cy)) continue;
            if (*cell) { *cell = (uint8_t)(*cell > 210 ? 255 : *cell + 45); break; }
            if (!claim) continue;
            bool near = false;
            for (int dy = -1; dy <= 1 && !near; dy++)
                for (int dx = -1; dx <= 1 && !near; dx++) {
                    int nx = cx + dx, ny = cy + dy;
                    if (nx >= 0 && nx < ALGAE_COLS && ny >= 0 && ny < ALGAE_ROWS)
                        near = t->algae[ny * ALGAE_COLS + nx] > 0;
                }
            bool edge = cx == 0 || cy == 0 || cx == ALGAE_COLS - 1 || cy == ALGAE_ROWS - 1
                     || !algae_ok(cx - 1, cy) || !algae_ok(cx + 1, cy) || !algae_ok(cx, cy - 1) || !algae_ok(cx, cy + 1);
            float p = near ? 1.0f : edge ? 0.5f : 0.10f;
            if (tank_randf(t, 0, 1) < p) { *cell = 90; break; }
        }
    }
}

/* label the film's connected patches (8-neighbour): lab[i] = 1.. per cell
 * with film, 0 without; returns the patch count. A 28 x 23 grid, an
 * iterative flood fill - a few thousand steps, once per wiping frame. */
static int algae_label(const uint8_t *algae, uint8_t *lab) {
    int n = 0;
    int16_t stack[ALGAE_CELLS];
    for (int i = 0; i < ALGAE_CELLS; i++) lab[i] = 0;
    for (int i = 0; i < ALGAE_CELLS; i++) {
        if (!algae[i] || lab[i]) continue;
        if (n >= 255) break;                               /* the label is a byte; the cap is 30% cover anyway */
        n++; int sp = 0; stack[sp++] = (int16_t)i; lab[i] = (uint8_t)n;
        while (sp) {
            int c = stack[--sp], cx = c % ALGAE_COLS, cy = c / ALGAE_COLS;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    int nx = cx + dx, ny = cy + dy;
                    if (nx < 0 || nx >= ALGAE_COLS || ny < 0 || ny >= ALGAE_ROWS) continue;
                    int j = ny * ALGAE_COLS + nx;
                    if (algae[j] && !lab[j]) { lab[j] = (uint8_t)n; stack[sp++] = (int16_t)j; }
                }
        }
    }
    return n;
}
/* wipe the film in a WIPE_RADIUS band around the segment (x0,y0)-(x1,y1).
 * A patch whose last cell goes under the keeper's stroke is a COLONY removed
 * (tank_t.algae_colonies, the sand dollars' chore count, 2026-09-15). */
static void wipe_algae(tank_t *t, float x0, float y0, float x1, float y1) {
    float dx = x1 - x0, dy = y1 - y0;
    float len2 = dx * dx + dy * dy;
    uint8_t lab[ALGAE_CELLS]; int patches = -1;             /* labelled lazily: only a stroke that clears something pays the fill */
    int wiped = 0;
    for (int cy = 0; cy < ALGAE_ROWS; cy++)
        for (int cx = 0; cx < ALGAE_COLS; cx++) {
            uint8_t *cell = &t->algae[cy * ALGAE_COLS + cx];
            if (!*cell) continue;
            float px = cx * ALGAE_CELL + ALGAE_CELL * 0.5f;
            float py = cy * ALGAE_CELL + ALGAE_CELL * 0.5f;
            float u = len2 > 1 ? clampf(((px - x0) * dx + (py - y0) * dy) / len2, 0, 1) : 0;
            if (tank_dist(px, py, x0 + dx * u, y0 + dy * u) < WIPE_RADIUS) {
                if (patches < 0) patches = algae_label(t->algae, lab);
                *cell = 0;
                t->cells_cleaned++; wiped++;
            }
        }
    if (wiped && patches > 0) {
        bool alive[256] = { false };
        for (int i = 0; i < ALGAE_CELLS; i++) if (t->algae[i] && lab[i]) alive[lab[i]] = true;
        for (int p = 1; p <= patches; p++) {
            bool touched = false;                          /* only a patch this stroke reached can have gone */
            for (int i = 0; i < ALGAE_CELLS && !touched; i++) touched = lab[i] == p && !t->algae[i];
            if (touched && !alive[p]) t->algae_colonies++;
        }
    }
}

/* ---- the snail (2026-09-15, the shop's algae control) ----
 * A rule-based creature on the GLASS: it crawls toward the nearest film cell
 * and grazes it thin, cell by cell; with the glass clean it ambles along the
 * edge. The model never sees it (schema v4 is frozen) - it reaches the fish
 * the way the film does, through cover and calm. Its grazing is not the
 * keeper's chore: cells_cleaned and the colonies never count it. */
#define SNAIL_PX_S        4.0f     /* crawl toward a patch (6 was "a bit fast" - Strato) */
#define SNAIL_AMBLE_PX_S  3.0f     /* nothing to eat: the edge walk */
#define SNAIL_CRAB_GAP    34.0f    /* the crab this near ahead on the sand: it turns back (0.3.9) */
/* THE LANES (tank.h): no piece placed IN FRONT stands over [x - half, x + half] - a critter here may change its lane
   without popping through one. The pieces with a depth: the castle, the coral, the cluster, the pumpkin, the volcano, the tree. */
/* a critter in its FRONT lane stands on the front pieces' base line, DECOR_FY_FRONT (the depth scheme puts a front piece 7-8 px
   lower than the sand's middle line the critters walk). Inside a piece IN FRONT's footprint since 10-24 (Strato: "it looks like
   the crab is floating ... it's because of the castle"); on the open sand too since 0.4.3 (Strato 11-23 on the square: "the snail
   passing by the octopus ... i could see the octopus tentacles from beneath the snail"): the octopus stands nearer than the
   critters' middle line (OCTO_FLOOR_Y, its arm tips TANK_BOT - 11; - 7 in its own front lane), and a critter drawn over it must
   stand nearer still. The front lane is drawn over the octopus on the sand, so it stands lower. The drop, eased (the lane changes
   only where nothing shows it: lane_try) */
#define UR_BASE_T       7.0f    /* render.c UR_BASE: the urchin's base below URCHIN_FLOOR_Y */
#define SNAIL_SOLE_DY_T 6.0f    /* render.c SNAIL_SOLE_DY: the sole below snail_y */
/* the front lane's drop at x for a critter of half width `half` whose foot is on floor_y: down to DECOR_FY_FRONT, held up where the
   glass curves in at the floor's ends (the watch's corners: the crab would be 9 px beyond the glass at the end of its walk), never
   above its middle line. Smooth in x, so it climbs the curve as it walks */
static float front_drop(float x, float half, float floor_y) {
    float y = (float)DECOR_FY_FRONT;
    while (y > floor_y && (tank_glass_x0(y) > x - half || tank_glass_x1(y) < x + half)) y -= 1.0f;
    return y > floor_y ? y - floor_y : 0.0f;
}
static float lane_drop(bool front, float x, float half, float floor_y, float now, float dt) {
    const float to = front ? front_drop(x, half, floor_y) : 0;
    now += (to - now) * fminf(1.0f, 6.0f * dt);
    return fabsf(now - to) < 0.05f ? to : now;
}
bool tank_floor_clear(const tank_t *t, float x, float half) {
    static const int P[6] = { 2, 3, 4, 8, 9, 12 };
    for (int k = 0; k < 6; k++) {
        if (!tank_decor_in(t, P[k]) || tank_decor_z(t, P[k]) != DECOR_Z_FRONT) continue;
        if (fabsf(tank_decor_x(t, P[k]) - x) < half + tank_piece_half_w(t, P[k]) + 2) return false;
    }
    return true;
}
/* THE LANES, NEVER SEEN TO CHANGE (0.4, the layer hunt): a floor critter's lane changes only where nothing would show the jump.
   Not under a piece IN FRONT (tank_floor_clear, as since 10-24); not under another animal - the lane puts it the other side of
   it (the urchin stepping forward onto the crab, 127 -> 387 px in one frame); and in the grass only from in front of it: the
   front lane is drawn over every frond, so a critter in its back lane behind or through a bed waits for the open sand to step
   forward, and one stepping back inside a bed stays in front of the fronds (its depth then eases to its want clear of the beds,
   as it always has: the crab dropping behind the sword plant, 509 -> 153 px). who: 0 the crab, 1 the snail, 2 the urchin (itself
   is not in its way); half: its body against the pieces, ghalf: its box against the beds, top: its top. True when the lane is
   (now) the one wanted. tank_debug_pop_old(POP_OLD_LANE): the pieces alone, as before */
static uint32_t g_dbg_pop_old;
void tank_debug_pop_old(uint32_t m) { g_dbg_pop_old = m; }
static bool lane_octopus_over(const tank_t *t, float x, float half);   /* (the octopus's code, below) */
static bool lane_animal_over(const tank_t *t, int who, float x, float half, float top) {
    if (lane_octopus_over(t, x, half)) return true;   /* (0.4.3: the lane is also a height now - a step down over its arms would show) */
    if (who != 0 && tank_crit_in(t, SD_ITEM_CRAB) && t->cr_x >= 0 && fabsf(t->cr_x - x) < half + 27) return true;
    if (who != 1 && tank_snail_upright(t) && fabsf(t->snail_x - x) < half + 21) return true;
    if (who != 2 && tank_crit_in(t, SD_ITEM_URCHIN) && t->urchin_x >= 0 && fabsf(t->urchin_x - x) < half + 19) return true;
    for (int i = 0; i < N_FISH_SLOTS; i++) {
        if (!tank_swims(t, i)) continue;
        const fish_t *f = &t->fish[i];
        if (fabsf(f->x - x) < half + 34 * f->size + 6 && f->y + 26 * f->size + 6 > top) return true;
    }
    if (tank_crit_in(t, SD_ITEM_SHRIMP))
        for (int k = 0; k < t->shrimp_n; k++) if (fabsf(t->shrimp[k].x - x) < half + 12 && t->shrimp[k].y + 6 > top) return true;
    if (tank_crit_in(t, SD_ITEM_SEAHORSE) && t->sh_x >= 0 && fabsf(t->sh_x - x) < half + 20 && t->sh_y + 30 > top) return true;
    return false;
}
static bool lane_try(tank_t *t, int who, bool *lane, uint8_t *gdepth, float x, float half, float ghalf, float top, bool want) {
    if (*lane == want) return true;
    if (!tank_floor_clear(t, x, half)) return false;
    if (g_dbg_pop_old & POP_OLD_LANE) { *lane = want; return true; }
    if (lane_animal_over(t, who, x, half, top)) return false;
    if (!box_clear_beds(t, x - ghalf, x + ghalf, TANK_H)) {
        if (*lane) *gdepth = FISH_DEPTH_FRONT;       /* (stepping back in a bed: in front of the fronds, as it was drawn) */
        else if (*gdepth != FISH_DEPTH_FRONT || (who == 0 && t->cr_vmode)) return false;   /* (the crab at the volcano's depth is behind the fronds it does not hold: 0.4.2) */
    }
    *lane = want;
    return true;
}
static bool crab_floor_x(const tank_t *t, float *x);   /* the crab's code, below */
#define SNAIL_GRAZE_PER_S 45.0f    /* film units per second on a cell (a fresh 90 cell in 2 s) */
#if defined(TANK_ROUND)
#define SNAIL_SLEEP_FRAC_H 0.26f   /* the bowl films faster (a night alone 0.24, not 0.175): its own
                                    * share keeps the week under ALGAE_DIRTY there too (0.3.6) */
#else
#define SNAIL_SLEEP_FRAC_H 0.20f   /* the night shift (tank_tick_sleep): this share of the film's cells
                                    * an hour - the more film, the less it crawls between meals - so a
                                    * night ends cleaner than it would and a long absence settles under
                                    * the cap instead of on it, and there is still film to wipe (tuned
                                    * in selftest-sleep; 20 cells an hour flat was a spotless glass).
                                    * 0.12 until 0.3.6 (a night 0.12, a week 0.18 of the glass); now a
                                    * night ~0.10 and a week ~0.12, under ALGAE_DIRTY: a snail's tank
                                    * comes back from days away fit to breed, still filmed (Strato) */
#endif
#define SNAIL_MARGIN      30.0f    /* it keeps inside the visible window: the panel's corners are
                                    * rounded and the bezel curve hides the outer ~24 px (Strato,
                                    * 2026-09-15: "stuck in the bottom left corner, I can barely
                                    * see it" - the film seeds from the corners and it went there) */
#define SNAIL_REACH       16.0f    /* it grazes a cell from this close (one cell): a corner cell
                                    * under the bezel is eaten from the visible edge */
/* where the snail may stand: SNAIL_MARGIN inside the rectangle's frame; on the
 * bowl, whose glass hides nothing, 16 px inside the circle */
static void snail_clamp(float *x, float *y, float ymax) {
#if defined(TANK_ROUND) || defined(TANK_CORNER_R)
    tank_glass_clamp(x, y, 16);
    if (*y > ymax) *y = ymax;
#else
    *x = clampf(*x, SNAIL_MARGIN, TANK_W - SNAIL_MARGIN); *y = clampf(*y, SNAIL_MARGIN, ymax);
#endif
}
static int snail_nearest_cell(const tank_t *t) {
    int best = -1; float bd = 1e9f;
    for (int i = 0; i < ALGAE_CELLS; i++) {
        if (!t->algae[i]) continue;
        float cx = (i % ALGAE_COLS) * ALGAE_CELL + ALGAE_CELL * 0.5f, cy = (i / ALGAE_COLS) * ALGAE_CELL + ALGAE_CELL * 0.5f;
        float d = tank_dist(t->snail_x, t->snail_y, cx, cy);
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}
bool tank_snail_upright(const tank_t *t) { return tank_crit_in(t, SD_ITEM_SNAIL) && t->snail_x >= 0 && t->snail_cell < 0 && t->snail_y >= SNAIL_FLOOR_Y - 1; }   /* (in the water: a shelved snail on the sand is no one's neighbor, 0.4.2) */
#define SNAIL_TAP_RADIUS 48.0f     /* generous round the 32 px sprite: a fingertip on this 322 ppi
                                    * panel covers ~60 px, and the snail is small and low on the glass
                                    * (Strato, 2026-09-16: "challenging to tap the little guy" at 30;
                                    * the fish take 38 and are tested first) */
bool tank_snail_hit(const tank_t *t, float x, float y) {
    if (!tank_crit_in(t, SD_ITEM_SNAIL) || t->snail_x < 0) return false;
    return tank_dist(t->snail_x, t->snail_y, x, y) <= SNAIL_TAP_RADIUS;
}
static void snail_tick(tank_t *t, float dt) {
    if (!tank_crit_in(t, SD_ITEM_SNAIL)) return;
    if (t->snail_x < 0) tank_snail_place(t);
    if (t->snail_cell < 0 || !t->algae[t->snail_cell]) { t->snail_cell = (int16_t)snail_nearest_cell(t); t->snail_graze = 0; }
    if (t->snail_cell >= 0) {
        float cx = (t->snail_cell % ALGAE_COLS) * ALGAE_CELL + ALGAE_CELL * 0.5f;
        float cy = (t->snail_cell / ALGAE_COLS) * ALGAE_CELL + ALGAE_CELL * 0.5f;
        float tx = cx, ty = cy; snail_clamp(&tx, &ty, TANK_BOT - SNAIL_MARGIN);
        float d = tank_dist(t->snail_x, t->snail_y, tx, ty);      /* to the nearest point it may stand on */
        if (d > 3 && tank_dist(t->snail_x, t->snail_y, cx, cy) > SNAIL_REACH) {
            t->snail_heading = atan2f(ty - t->snail_y, tx - t->snail_x);
            float step = fminf(d, SNAIL_PX_S * dt);
            t->snail_x += cosf(t->snail_heading) * step; t->snail_y += sinf(t->snail_heading) * step;
        } else {                                            /* grazing: the film thins under it */
            t->snail_graze += dt;
            int v = t->algae[t->snail_cell] - (int)(SNAIL_GRAZE_PER_S * dt + 0.5f);
            t->algae[t->snail_cell] = (uint8_t)(v < 0 ? 0 : v);
            if (v <= 0) t->snail_grazed++;                  /* a cell eaten clean: its card's tally */
        }
    } else if (t->snail_y < SNAIL_FLOOR_Y - 1) {            /* clean glass: down to the floor, flat on the glass, head down.
                                                               A hair off straight down keeps the sideways facing it had
                                                               (cos's sign) for the floor walk it lands in. */
        t->snail_heading = 1.5708f + (cosf(t->snail_heading) < 0 ? 0.001f : -0.001f);
        t->snail_front = true;                              /* off the glass it stands where it was: in front of everything */
        t->snail_y = fminf(SNAIL_FLOOR_Y, t->snail_y + SNAIL_PX_S * dt);
        t->snail_dy = t->snail_y >= SNAIL_FLOOR_Y - 1 ? front_drop(t->snail_x, 17.0f, SNAIL_FLOOR_Y + SNAIL_SOLE_DY_T) : 0;   /* it stands up ON its front lane's line (audit
                                                               0.4.3 r3, R3-L27: landing on the middle line and easing down, the octopus's arms showed under its foot for 0.4 s; the
                                                               flat picture on the glass reaches lower than the upright one's sole, so the line is under it as it stands up) */
    } else {                                                /* the floor walk, upright: along the bottom, a rest now and
                                                               then, a turn at each end (the facing lives in snail_heading) */
        t->snail_dy = lane_drop(t->snail_front, t->snail_x, 17.0f, SNAIL_FLOOR_Y + SNAIL_SOLE_DY_T, t->snail_dy, dt);
        t->snail_y = SNAIL_FLOOR_Y + t->snail_dy;
        bool resting = fmod(t->clock, 24.0) < 5.0;
        if (!resting) {
            float dir = cosf(t->snail_heading) < 0 ? -1.0f : 1.0f, cx;
            if (crab_floor_x(t, &cx) && (cx - t->snail_x) * dir > 0 && fabsf(cx - t->snail_x) < SNAIL_CRAB_GAP) {   /* the crab just ahead: it turns back (Strato: they should notice each other) */
                t->snail_heading = dir > 0 ? 3.14159f : 0; dir = -dir;
            }
            t->snail_x += dir * SNAIL_AMBLE_PX_S * dt;
            bool turned = false;
            if (t->snail_x <= TANK_FX0 + SNAIL_MARGIN) { t->snail_x = TANK_FX0 + SNAIL_MARGIN; t->snail_heading = 0; turned = true; }
            if (t->snail_x >= TANK_FX1 - SNAIL_MARGIN) { t->snail_x = TANK_FX1 - SNAIL_MARGIN; t->snail_heading = 3.14159f; turned = true; }
            /* at each end it picks its lane for the walk back: in front of the IN FRONT pieces, or behind
               them (from the clock's bits, not the tank's RNG: a seeded run is the same run) */
            if (turned) lane_try(t, 1, &t->snail_front, &t->snail_gdepth, t->snail_x, 21, 22, t->snail_y - 13, ((((uint32_t)(uint64_t)(t->clock * 997.0) * 2654435761u) >> 20) % 10) < 6);   /* 60/40 in front (LANE_FRONT_ODDS), and only in the clear - never a pop (10-24) */
            if (turned) t->snail_gdepth_want = critter_depth_roll(t, t->snail_x, 0x3c1u);   /* SWIM DEPTH: and its depth against the grass for the walk */
        }
    }
    if (tank_snail_upright(t) && t->snail_cell < 0) {         /* the floor walk: the glass keeps it in on the middle line, its lane's drop under that
                                                                 (0.4.3: on the bowl and the square the glass's 16 px would hold the front lane's line up) */
        float y = SNAIL_FLOOR_Y; snail_clamp(&t->snail_x, &y, SNAIL_FLOOR_Y); t->snail_y = y + t->snail_dy;
    } else snail_clamp(&t->snail_x, &t->snail_y, SNAIL_FLOOR_Y + t->snail_dy);
}
/* asleep: the snail keeps working, coarsely - the nearest cells go, one by
 * one. tank_tick_sleep hands it the night a slice at a time, AFTER the
 * slice's film has grown, so it eats the night's film as it comes; the
 * part-cell carries over, so a nap's few minutes count too (2026-10-02: it
 * used to run once, before the night's film, on the film the keeper had
 * already left - from a clean glass a snail's tank woke exactly as dirty as
 * one without, and (int) of a short nap was no cells at all). */
static void snail_sleep(tank_t *t, float seconds) {
    if (!tank_crit_in(t, SD_ITEM_SNAIL)) return;
    if (t->snail_x < 0) tank_snail_place(t);
    int covered = 0;
    for (int i = 0; i < ALGAE_CELLS; i++) covered += t->algae[i] > 0;
    t->snail_sleep_acc += covered * (1.0f - expf(-SNAIL_SLEEP_FRAC_H * seconds / 3600.0f));
    int cells = (int)t->snail_sleep_acc;
    t->snail_sleep_acc -= cells;
    for (int k = 0; k < cells; k++) {
        int c = snail_nearest_cell(t);
        if (c < 0) break;
        t->algae[c] = 0; t->snail_grazed++;
        t->snail_x = (c % ALGAE_COLS) * ALGAE_CELL + ALGAE_CELL * 0.5f;
        t->snail_y = (c / ALGAE_COLS) * ALGAE_CELL + ALGAE_CELL * 0.5f;
        snail_clamp(&t->snail_x, &t->snail_y, TANK_BOT - SNAIL_MARGIN);
    }
    t->snail_cell = -1;
}
void tank_snail_place(tank_t *t) {
    t->snail_x = TANK_FX0 + SNAIL_MARGIN + 10; t->snail_y = SNAIL_FLOOR_Y;   /* on the floor, bottom left, facing right */
    t->snail_heading = 0; t->snail_cell = -1; t->snail_graze = 0; t->snail_front = true; t->snail_dy = 0;
    tank_floor_stand(t, SD_ITEM_SNAIL);
}

/* ---- the urchin (2026-10-02, SD_ITEM_URCHIN; tank.h has the rules) ----
 * The grass's snail. Awake its appetite fills slowly (URCHIN_AWAKE_PER_H of
 * frond height an hour, for the whole tank: about what a trimmed bed grows
 * awake, so it holds the grass where the keeper left it - the scissors
 * still bring it down; 0.30 only slowed the climb, and keepers saw an
 * urchin "on vacation", 0.3.6); with a bite's worth it crawls to the frond standing
 * tallest over URCHIN_KEEP (a near one wins a close call), chews at its foot
 * for URCHIN_CHEW_S while the frond comes down a bite and bits of leaf drift
 * up from the tip, then rests and ambles the sand. Asleep it grazes the
 * grass's height over the keep line in proportion to how much there is
 * (URCHIN_SLEEP_FRAC_H of it an hour), every frond its share, so the canopy
 * keeps its shape, only lower; a tall tank feeds it faster, so a long
 * absence settles below the ceilings instead of on them. */
#define URCHIN_PX_S          1.6f     /* tube feet: slower than the snail */
#define URCHIN_AWAKE_PER_H   0.50f    /* (0.30 until 0.3.6: 6 h awake from 0.57 climbed to 0.63; now ~flat) */
#define URCHIN_SLEEP_FRAC_H  0.35f    /* of the height over the keep line, an hour asleep (tuned in
                                       * selftest-sleep: a 7 h night from a trimmed 0.35 lands ~0.52
                                       * where it lands 0.69 alone; days away settle ~0.54, not 0.83.
                                       * 0.20 until 0.3.6: 0.57 a night, 0.64 a week) */
#define URCHIN_BITE          0.05f    /* one sitting: ~17 px off a frond on the 1.8 */
#define URCHIN_CHEW_S        14.0f
#define URCHIN_TAP_RADIUS    40.0f    /* a fingertip round a ~32 px urchin */
#define URCHIN_HALF_W        16.0f
static bool urchin_frond_ok(const tank_t *t, int b, int i) {
    if (b < 0 || b >= tank_veg_beds(t) || tank_veg_kind(t, b) != VEG_KIND_GRASS) return false;
    float bx0; int n; veg_bed_base(t, b, &bx0, &n);
    return i >= 0 && i < n;
}
static float urchin_lo(void) { return TANK_FX0 + DECOR_MARGIN + URCHIN_HALF_W; }
static float urchin_hi(void) { return TANK_FX1 - DECOR_MARGIN - URCHIN_HALF_W; }
static float urchin_frond_x(const tank_t *t, int b, int i) {
    float x; tank_veg_frond(t, b, i, &x);
    return clampf(x, urchin_lo(), urchin_hi());
}
/* the frond standing tallest over the keep line, a near one winning a close
 * call; -1 when no frond is worth a sitting */
static bool urchin_pick(tank_t *t) {
    float best = 0; int bb = -1, bi = -1;
    for (int b = 0; b < tank_veg_beds(t); b++) {
        if (tank_veg_kind(t, b) != VEG_KIND_GRASS) continue;
        float bx0; int n; veg_bed_base(t, b, &bx0, &n);
        for (int i = 0; i < n; i++) {
            float over = t->veg_h[b][i] - URCHIN_KEEP;
            if (over < URCHIN_BITE * 0.5f) continue;
            float score = over - fabsf(urchin_frond_x(t, b, i) - t->urchin_x) * 0.0004f;
            if (bb < 0 || score > best) { best = score; bb = b; bi = i; }
        }
    }
    t->urchin_bed = (int8_t)bb; t->urchin_frond = (int8_t)bi; t->urchin_chew = 0;
    return bb >= 0;
}
bool tank_urchin_chewing(const tank_t *t) { return t->urchin_frond >= 0 && t->urchin_chew > 0; }
bool tank_urchin_hit(const tank_t *t, float x, float y) {
    if (!tank_crit_in(t, SD_ITEM_URCHIN) || t->urchin_x < 0) return false;
    return tank_dist(t->urchin_x, URCHIN_FLOOR_Y + t->urchin_dy, x, y) <= URCHIN_TAP_RADIUS;
}
static void urchin_tick(tank_t *t, float dt) {
    if (!tank_crit_in(t, SD_ITEM_URCHIN)) return;
    if (t->urchin_x < 0) tank_urchin_place(t);
    t->urchin_appetite = fminf(t->urchin_appetite + URCHIN_AWAKE_PER_H / 3600.0f * dt, URCHIN_BITE * 2);
    if (t->urchin_frond >= 0 && (!urchin_frond_ok(t, t->urchin_bed, t->urchin_frond)
                                 || t->veg_h[t->urchin_bed][t->urchin_frond] <= URCHIN_KEEP + 0.005f)) {
        t->urchin_bed = t->urchin_frond = -1; t->urchin_chew = 0;      /* the keeper's scissors got there first */
    }
    if (t->urchin_frond < 0 && t->urchin_appetite >= URCHIN_BITE) urchin_pick(t);
    if (t->urchin_frond >= 0) {
        int b = t->urchin_bed, i = t->urchin_frond;
        float fx = urchin_frond_x(t, b, i), d = fx - t->urchin_x;
        if (fabsf(d) > 1.5f) {                                         /* on its way */
            t->urchin_x += (d > 0 ? 1 : -1) * fminf(fabsf(d), URCHIN_PX_S * dt);
            t->urchin_chew = 0;
            return;
        }
        float before = t->veg_h[b][i];                                 /* chewing at its foot */
        float h = fmaxf(URCHIN_KEEP, before - URCHIN_BITE / URCHIN_CHEW_S * dt);
        float eat = fminf(before - h, fmaxf(t->urchin_appetite, 0));
        t->veg_h[b][i] = before - eat;
        t->urchin_appetite -= eat;
        t->urchin_grazed_px += eat * (VEG_SEGS_FULL - 1) * VEG_PAY_PX;
        float c0 = t->urchin_chew; t->urchin_chew += dt;
        if (fmodf(c0, 1.8f) > fmodf(t->urchin_chew, 1.8f)) {           /* a bit of leaf drifts up from the tip */
            float x; int segs = tank_veg_frond(t, b, i, &x);
            for (int k = 0; k < MAX_BUBBLE; k++) {
                if (t->bubble[k].column) continue;
                t->bubble[k].x = x + tank_randf(t, -3, 3);
                t->bubble[k].y = TANK_BOT - 16 - segs * VEG_SEG_PX;
                break;
            }
        }
        veg_sync(t);
        if (t->urchin_appetite <= 0.0005f || t->veg_h[b][i] <= URCHIN_KEEP + 0.0005f) {   /* full, or down to the keep line */
            t->urchin_bed = t->urchin_frond = -1; t->urchin_chew = 0;
            t->urchin_to = -1; t->urchin_rest = tank_randf(t, 30, 70);
        }
        return;
    }
    t->urchin_dy = lane_drop(t->urchin_front, t->urchin_x, URCHIN_HALF_W, URCHIN_FLOOR_Y + UR_BASE_T, t->urchin_dy, dt);
    if (t->urchin_rest > 0) { t->urchin_rest -= dt; return; }      /* resting, its spines waving */
    if (t->urchin_to < 0) {
        t->urchin_to = tank_randf(t, urchin_lo(), urchin_hi());
        float r = tank_randf(t, 0, 1);                                                           /* the roll is always drawn: the RNG's run is the same with or without a piece */
        lane_try(t, 2, &t->urchin_front, &t->urchin_gdepth, t->urchin_x, 19, 20, URCHIN_FLOOR_Y - 17, r < LANE_FRONT_ODDS);   /* its lane for this move (a keeper's ask, 10-24), only where unseen (THE LANES, NEVER SEEN) */
        t->urchin_gdepth_want = critter_depth_roll(t, t->urchin_to, 0x3c2u);                    /* SWIM DEPTH: its depth against the grass for it */
    }
    float d = t->urchin_to - t->urchin_x;
    t->urchin_x += (d > 0 ? 1 : -1) * fminf(fabsf(d), URCHIN_PX_S * 0.7f * dt);
    if (fabsf(d) < 0.5f) { t->urchin_to = -1; t->urchin_rest = tank_randf(t, 40, 120); }
}
/* asleep: a share of the grass over the keep line, every frond in proportion
 * (see above); it wakes where the grass stands tallest */
static void urchin_sleep(tank_t *t, float seconds) {
    if (!tank_crit_in(t, SD_ITEM_URCHIN)) return;
    if (t->urchin_x < 0) tank_urchin_place(t);
    float k = 1.0f - expf(-URCHIN_SLEEP_FRAC_H * seconds / 3600.0f);
    float eaten = 0, most = 0; int mb = -1, mi = -1;
    for (int b = 0; b < tank_veg_beds(t); b++) {
        if (tank_veg_kind(t, b) != VEG_KIND_GRASS) continue;
        float bx0; int n; veg_bed_base(t, b, &bx0, &n);
        for (int i = 0; i < n; i++) {
            float over = t->veg_h[b][i] - URCHIN_KEEP;
            if (over <= 0) continue;
            t->veg_h[b][i] -= over * k; eaten += over * k;
            if (over > most) { most = over; mb = b; mi = i; }
        }
    }
    if (eaten <= 0) return;
    t->urchin_grazed_px += eaten * (VEG_SEGS_FULL - 1) * VEG_PAY_PX;
    if (mb >= 0) t->urchin_x = urchin_frond_x(t, mb, mi);
    t->urchin_bed = t->urchin_frond = -1; t->urchin_chew = 0; t->urchin_to = -1; t->urchin_rest = 0;
    veg_sync(t);
}
/* ---- the strawberry crab (0.3.9, SD_ITEM_CRAB; tank.h has the rules) ----
 * A slow crab's walk: CR_WALK_PX_S, the gait advancing with the ground
 * covered so its planted feet never slide (render: a stance sweeps 3.2 px
 * through 0.6 of a cycle). Where it stops it digs and nibbles at the sand
 * (CR_DIG) or just sits (CR_REST), for minutes. After CR_OUTING_S out in the
 * open it looks for a shelter - the castle's arch or the volcano's cave,
 * whichever is in the water (the nearer when both) - walks in and ROOSTS
 * there facing the glass (render: the front view) for CR_ROOST_S, longer
 * with the light off. A pellet resting on the floor brings it out from
 * anywhere but the flank: it walks to it and eats it over CR_EAT_S (the
 * shrimp may get there first; the crab takes what is left). A tap raises
 * its claws for CR_POKE_S (a walk stops there; a roost stays a roost). The
 * climb: once CR_CLIMB_EVERY_S have passed it takes the next walk to the
 * volcano's foot and goes up that flank to the crater rim and down again
 * (CR_CLIMB_S each way, a pause at the top), its feet on tank_volcano_half's
 * rock - the near foot, or the far one when another piece stands over the near
 * one and none over the far (0.4.2, crab_climb_side).
 * Asleep (tank_sleep) it does nothing: a boot finds it where it stopped. */
#define CR_WALK_PX_S    5.0f     /* a slow crab (Strato: "doesn't move around too much or too fast") */
#define CR_FEED_PX_S    12.0f    /* ... but with a pellet on the sand it has some pep (Strato 2026-10-24: "quicker ... less urgent than fleeing") */
#define CR_GAIT_PER_PX  1.178f   /* radians of gait per px walked: 2 pi / (3.2 px / 0.6) - the stance's sweep */
#define CR_TAP_RADIUS   44.0f    /* round its body's middle, 10 px over its feet: as generous as the snail's (48) and the urchin's (40). 28 until
                                    2026-10-24 - Strato on the 1.8: "I can't seem to tap the crab ... never when in the castle". The 1.8's panel
                                    runs out ~35 px above the picture's foot (touch_port: a finger on the floor reads y 333 at best), so a tap
                                    on the crab in a front castle (its middle at TANK_BOT - 18) read 31 px above it - outside 28, inside 44;
                                    on open sand it stands 7 px higher and the same finger landed inside. The fish are tested first (38 px). */
#define CR_POKE_S       2.2f
#define CR_TAP_GAP_S    1.2f     /* taps closer than this count together: the third sends it running */
#define CR_SCURRY_PX_S  36.0f    /* scared: to the nearer shelter at a run - the crab's fastest motion (Strato 2026-10-24: "fleeing should be the fastest"; 24 before) */
#define CR_REST_S_LO    12.0f    /* shorter than the hermit's (Strato: motionless too long), and alive meanwhile: crab_fidget */
#define CR_REST_S_HI    40.0f
#define CR_DIG_S_LO     15.0f
#define CR_DIG_S_HI     40.0f
#define CR_FIDGET_LO    2.5f     /* s between its small doings */
#define CR_FIDGET_HI    6.0f
#define CR_SNAIL_GAP    40.0f    /* the snail on the sand this near: a standoff, then it steps aside (the snail turns back at SNAIL_CRAB_GAP 34,
                                  * so the crab must notice it FIRST - 30 was never reached, 2026-10-24) */
#define CR_WALK_LO      25.0f    /* px, a short walk */
#define CR_WALK_HI      90.0f
#define CR_OUTING_S     300.0f   /* ~5 min out, then a shelter (Strato: out of the castle too long) */
#define CR_ROOST_S_LO   600.0f   /* 10..30 min roosting; halved with the light off (CR_NIGHT_OUT) */
#define CR_ROOST_S_HI   1800.0f
#define CR_EAT_S        7.0f
static void shrimp_scatter(tank_t *t, float x, float y, float radius);   /* below, with the shrimp */
#define CR_CLIMB_EVERY_S (3 * 3600.0f)
#define CR_CLIMB_S      75.0f    /* each way */
#define CR_TOP_S        25.0f
#define CR_SLOPE_W      4        /* the climb's footing and slope: the silhouette averaged this many cells either side (0.3.9.1) */
#define CR_CLIMB_EASE   12.0f    /* ... and eased toward, per second: ~95% of a change in a quarter second */
#define CR_OVER_DX      36.0f    /* a fish this near it sideways ... (Strato 10-24; 24 until 0.3.9.1) */
#define CR_OVER_DY      60.0f    /* ... and from CR_OVER_LOW under its middle (a fish down on the sand beside it, eating) to this far over it:
                                    claws up for CR_OVER_S, once per CR_OVER_COOL_S. 0.3.9 asked for a fish 0..34 px OVER its middle alone, a band
                                    fish almost never cross (2 times an hour in a lived-in sim tank; Strato never saw it on the glass) */
#define CR_OVER_LOW     14.0f
#define CR_OVER_S       1.0f
#define CR_OVER_COOL_S  20.0f
#define CR_NIGHT_OUT    3.0f     /* a night crab: outings this many times longer with the light off, roosts half as long */
#define CR_INN_S        0.6f     /* through the opening to its place inside: the den's shade comes over it in this long (cr_inn) */
#define CR_NEAR_PX      16.0f    /* this near its shelter's x: its feet ease onto the piece's own floor line */
#define VOLCANO_BASE_CELL 4.0f   /* the cone's foot (render.c VO_BASE), cell rows up from the sprite's bottom */
#define VOLCANO_TOP_CELL  100.0f /* the far rim's top (VO_TOP) */
static uint32_t cr_hash(int a, int b) {                          /* render.c's chash, the same bits */
    uint32_t h = (uint32_t)a * 73856093u ^ (uint32_t)b * 19349663u;
    h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
    return h;
}
float tank_volcano_half(float y, int s) {                        /* render.c vo_half, the same rock (sinf for its fast_sin) */
    float u = (y - VOLCANO_BASE_CELL) / (VOLCANO_TOP_CELL - VOLCANO_BASE_CELL);
    if (u < 0) u = 0;
    if (u > 1) u = 1;
    float h = 11.0f + 35.0f * powf(1 - u, 0.85f);
    float g = s < 0 ? (u - 0.32f) / 0.16f : (u - 0.58f) / 0.12f;
    h += (s < 0 ? 5.0f : 2.5f) * expf(-g * g);
    h += 1.2f * sinf(y * 0.47f + (s < 0 ? 0.3f : 2.1f)) + 0.8f * sinf(y * 0.19f + (s < 0 ? 1.7f : 0.2f));
    h += (float)((int)(cr_hash((int)y >> 2, s + 5) % 3) - 1) * 0.6f;
    return h;
}
static float crab_lo(void) { return TANK_FX0 + DECOR_MARGIN + CR_HALF_W; }
static float crab_hi(void) { return TANK_FX1 - DECOR_MARGIN - CR_HALF_W; }
/* OUT OF ITS SHELTER, IN FRONT (0.4, Strato on the square 11-04: the volcano drawn over the crab): in its shelter the crab is INSIDE
   that piece (THE CRAB'S STACK), in no lane; leaving it, the lane it walked in with held - inside a footprint a lane never changes -
   so a crab that came in by its back lane walked out of a castle IN FRONT behind every piece IN FRONT: the volcano behind the castle
   painted over it in the arch, all of it, until it was clear (and a volcano IN FRONT's own rock over it in its cave). Out of a shelter
   IN FRONT it takes the FRONT lane - out of the opening toward the glass - and the lanes' own rule holds it until it is clear of every
   piece. A shelter BEHIND keeps the back lane: the crab in it was behind every piece IN FRONT already */
static bool g_dbg_exit_lane_old;                     /* (--selftest-roost-exit's control: the lane held, as before) */
/* IN ITS SHELTER (0.4, the layer hunt): roosting, or walking in and at the opening - the castle's arch (CR_ARCH_HALF, render.c
   CASTLE_ARCH_R), the volcano's cave mouth (CR_NEAR_PX, where its feet ease onto the piece's floor). Until 0.4 the whole walk in
   counted: from the first step the crab was drawn inside its shelter wherever it was - heading for a volcano BEHIND across the
   tank, in its front lane before a coral IN FRONT, it vanished behind the coral at once (518 px -> 0). Now it walks in its lane
   to the opening and goes in there. cave < 0 with CR_SHELTER (a tap clears it before the mode changes): either opening */
#define CR_ARCH_HALF 26.0f
/* ALL OF IT WITHIN THE OPENING (0.4.3, Strato 11-22 on the 1.8: the crab "popped behind awkwardly not using the arch gate"): the
   castle's opening counted from the crab's MIDDLE at the arch's edge (CR_ARCH_HALF), so half the crab was still over the gate
   wall and its trim when it went inside - in one frame the jamb cut it in two (up to 251 of its 518 px), and its feet, off the
   piece's base line for the 10 px between there and CR_NEAR_PX, rose to the open sand's line and came back down. Now it walks in
   front of the gate until all of it is within the opening - its middle within CR_ARCH_HALF - CR_HALF_W of the arch's - and goes
   in there, whole; out the same way (the roost ends at the arch's middle). Since 0.4: main has it too */
static bool g_dbg_crab_arch_old;                    /* (--selftest-crab-walkin's control: its middle at the arch's edge, as before) */
void tank_debug_crab_arch_old(bool on) { g_dbg_crab_arch_old = on; }
static float crab_cave_x(const tank_t *t, int c);   /* below */
static bool crab_at_opening(const tank_t *t, int c) {
    return c >= 0 && tank_decor_in(t, c) && fabsf(t->cr_x - crab_cave_x(t, c)) < (c != 2 ? CR_NEAR_PX : g_dbg_crab_arch_old ? CR_ARCH_HALF : CR_ARCH_HALF - CR_HALF_W);
}
static bool crab_sheltered(const tank_t *t, int mode, int cave) {
    if (mode == CR_ROOST) return true;
    if (mode != CR_SHELTER) return false;
    if (g_dbg_exit_lane_old) return true;            /* (the control: the whole walk in, as before) */
    return cave >= 0 ? crab_at_opening(t, cave) : (crab_at_opening(t, 2) || crab_at_opening(t, 9));
}
bool tank_crab_in_shelter(const tank_t *t) { return t->cr_x >= 0 && crab_sheltered(t, t->cr_mode, t->cr_cave); }
/* the line its feet ease onto off a climb (cr_y, up +): its shelter's own floor line (a piece IN FRONT stands 7 px lower than the open
   sand); its front lane's, the front pieces' base line (Strato 10-24 in a piece's footprint; 0.4.3 on the open sand too, nearer than
   the octopus: lane_drop); else the sand's middle line */
static float crab_floor_to(const tank_t *t) {
    if (t->cr_cave >= 0 && (t->cr_mode == CR_ROOST || t->cr_mode == CR_SHELTER) && tank_decor_in(t, t->cr_cave) && fabsf(t->cr_x - tank_decor_x(t, t->cr_cave)) < CR_NEAR_PX)
        return CR_FLOOR_Y - tank_decor_fy(t, t->cr_cave);
    if ((t->cr_lane_front || t->cr_mode == CR_DIG) && !tank_crab_in_shelter(t)) return -front_drop(t->cr_x, CR_HALF_W, CR_FLOOR_Y);
    return 0;
}
void tank_debug_exit_lane_old(bool on) { g_dbg_exit_lane_old = on; }
/* THE CLIMB'S FOOT (0.4.2): on the flank the crab is in THE CRAB'S STACK with the volcano for its shelter (render.c crab_stack) - every
   piece ranked above the volcano before it, every one below behind it - and on the sand it is in its lane. The two meet at the foot, so
   the change is seen there unless nothing else stands over the crab: at a foot inside another piece's footprint (the castle raised over
   the volcano's flank, Strato's pendant) it vanished behind the castle the frame it started up and stepped back out in front of it the
   frame it came down (the 0.4.2 fix's own first cut: up to the whole crab, 546 px -> 0). The near foot as ever, but where another piece
   stands over it and none over the far one, the far foot - the rule the lanes keep (a depth changes only where nothing shows it). Both
   covered: the near one, as before. PT_CLIMB_FOOT_OLD=1 (tests): always the near foot */
static bool g_dbg_climb_foot_old;
void tank_debug_climb_foot_old(bool on) { g_dbg_climb_foot_old = on; }
static float crab_foot_x(const tank_t *t, int side) { return tank_decor_x(t, 9) + side * tank_volcano_half(VOLCANO_BASE_CELL, side) * 2.0f; }
static bool crab_foot_clear(const tank_t *t, float fx) {
    static const int P[5] = { 2, 3, 4, 8, 12 };         /* (every piece but the volcano: the sword plant is grass, its depth the crab's own) */
    for (int k = 0; k < 5; k++)
        if (tank_decor_in(t, P[k]) && fabsf(tank_decor_x(t, P[k]) - fx) < CR_HALF_W + tank_piece_half_w(t, P[k])) return false;
    return true;
}
static int crab_climb_side(const tank_t *t) {
    const int near = t->cr_x < tank_decor_x(t, 9) ? -1 : 1;
    if (g_dbg_climb_foot_old || crab_foot_clear(t, crab_foot_x(t, near)) || !crab_foot_clear(t, crab_foot_x(t, -near))) return near;
    return -near;
}
/* THE CLIMB'S FOOT, AGAINST THE GRASS (0.4.2, Strato's square: the crab on the volcano drawn over the sword plant that stands before
   it). THE VOLCANO'S DEPTH (cr_vmode): on a volcano BEHIND - and on its way there, and after, until it is out of reach of what it
   would change against - the crab is where the volcano is in the stack: UNDER every frond painted over the volcano (the seagrass;
   the sword plant ranked above it), OVER the leaves of a plant ranked below it, in the back lane's place against the pieces
   (render.c crab_grass_mask draws it so). The change from the floor's depth to the volcano's must not be SEEN, and a lush tank has
   no sand clear of every bed to make it on. So A FROND CHANGES SIDES ONLY WHILE THE CRAB IS NOT TOUCHING IT (THE HELD FRONDS,
   cr_glo..cr_ghi): taking the volcano's depth, the fronds rooted within its reach are held as its own depth had them - in front of
   the grass, under it; through it, the odd ones over it and the even ones under; behind it, over it (a plant below the volcano's
   leaves too) - every other frond is at the volcano's depth at once, and each held one is let go as the crab walks clear of it.
   A crab's width of fronds takes CR_RUNUP px of walking to let go, so a crab nearer the foot than that walks a run-up first (out
   from the volcano, or along its foot where the glass is near) and comes back. THE CLIMB NEVER STARTS WITH A FROND HELD, nor in the
   front lane: at the foot it turns for another run-up (crab_foot_wait; out of a piece IN FRONT's footprint first, where its lane cannot
   change), four at most, then gives the climb up for ten minutes -
   never a stall, never a pop. Back on the sand it keeps the volcano's depth while a leaf of a plant below the volcano is within
   reach (it would change sides), and is plainly BEHIND the grass from there. A volcano IN FRONT: nothing changes (before every
   frond); the keeper moving the volcano IN FRONT under an approaching or climbing crab (a placement page: no animal is drawn while
   it is up) sends it on to the foot and leaves it in the front lane, before the rock it is on. PT_CLIMB_GRASS_OLD=1 (tests): as before */
#define CR_REACH_SAND  45.0f     /* a frond rooted this near its middle can touch it: its half-width 27, the frond's sway and half-width 12 (render.c GL_BED_PAD), and 6 to spare (a pixel of margin let a leaf's edge through: 17 px on the square) */
#define CR_REACH_FLANK 52.0f     /* ... tilted on the flank: the sampler's radius 34 */
#define CR_RUNUP       (2 * CR_REACH_SAND + 6)   /* the walk that lets every held frond go before the foot */
#define CR_FOOT_TRIES  4
static bool crab_clear_x(const tank_t *t, float *x);  /* (below) */
static void crab_stop(tank_t *t);                    /* (below) */
static bool g_dbg_climb_depth_old;
void tank_debug_climb_depth_old(bool on) { g_dbg_climb_depth_old = on; }
static inline bool crab_volcano_back(const tank_t *t) { return !g_dbg_climb_depth_old && tank_decor_in(t, 9) && tank_decor_z(t, 9) != DECOR_Z_FRONT; }
static inline float crab_foot_to(const tank_t *t) { return clampf(crab_foot_x(t, t->cr_side), crab_lo(), crab_hi()); }
static inline bool crab_clear_of_beds(const tank_t *t) { return box_clear_beds(t, t->cr_x - 26, t->cr_x + 26, TANK_H); }
static bool crab_plant_leaf_near(const tank_t *t, float r) {   /* a leaf of a sword plant ranked BELOW the volcano within its reach: against those the two depths differ */
    if (tank_veg_beds(t) <= 3 || !tank_decor_above(t, 9, 0) || t->veg_growth[3] < VEG_BARE) return false;
    float x0, x1; tank_veg_bed(t, 3, &x0, &x1, NULL, NULL);
    return t->cr_x + r > x0 && t->cr_x - r < x1;
}
static inline bool crab_must_hold(const tank_t *t, float r) {   /* taking the volcano's depth here would show: a frond in reach changes sides */
    return !crab_clear_of_beds(t) && (t->cr_gdepth != FISH_DEPTH_BEHIND || crab_plant_leaf_near(t, r));
}
static void crab_foot_depth(tank_t *t) {             /* (on the walk to the foot, cr_cave 9 its flag) */
    if (!crab_volcano_back(t)) return;
    t->cr_gdepth_want = FISH_DEPTH_BEHIND;
    if (t->cr_lane_front) lane_try(t, 0, &t->cr_lane_front, &t->cr_gdepth, t->cr_x, CR_HALF_W, 26, CR_FLOOR_Y - t->cr_y - 34, false);
}
static float crab_runup_x(const tank_t *t) {         /* the far end of a run-up: out from the volcano, or along its foot where the glass is near */
    const float ft = crab_foot_to(t), out = clampf(ft + t->cr_side * CR_RUNUP, crab_lo(), crab_hi()), in = clampf(ft - t->cr_side * CR_RUNUP, crab_lo(), crab_hi());
    return fabsf(out - ft) >= CR_RUNUP - 1 || fabsf(out - ft) >= fabsf(in - ft) ? out : in;
}
static float crab_way_x(const tank_t *t) {           /* where to, not ready for the foot: in its front lane inside a piece IN FRONT's footprint (the lane cannot change
                                                        there), the nearest sand clear of the pieces; else a run-up */
    float x;
    if (t->cr_lane_front && !tank_floor_clear(t, t->cr_x, CR_HALF_W) && crab_clear_x(t, &x)) return x;
    return crab_runup_x(t);
}
static void crab_walk_to(tank_t *t, float x) { t->cr_to = x; if (fabsf(x - t->cr_x) > 0.5f) t->cr_facing = x > t->cr_x ? 1 : -1; }   /* (no roll: the walk goes on) */
static void crab_foot_runup(tank_t *t) {             /* (the walk to the foot begins: a run-up first, when it stands too near to let its fronds go on the way) */
    t->cr_foot_tries = 0;
    if (!crab_volcano_back(t) || !(t->cr_lane_front || crab_must_hold(t, CR_REACH_SAND))) return;
    const float ft = crab_foot_to(t), w = crab_way_x(t);
    if (fabsf(t->cr_x - ft) >= CR_RUNUP) return;      /* (far enough off already) */
    if ((t->cr_x - ft) * (w - ft) > 0 && fabsf(t->cr_x - ft) >= fabsf(w - ft)) return;   /* (... or at the glass: no further to go that way) */
    crab_walk_to(t, w);
}
/* at the foot: may it start up? At the volcano's depth, nothing held, in the back lane - else another run-up (true: walking again, or the climb given up) */
static bool crab_foot_wait(tank_t *t) {
    if (!crab_volcano_back(t) || (t->cr_vmode && !(t->cr_ghi > t->cr_glo) && !t->cr_lane_front)) return false;
    if (++t->cr_foot_tries > CR_FOOT_TRIES) {         /* (a fish that will not move on, a piece IN FRONT over all its sand: another time) */
        t->cr_foot_tries = 0; t->cr_cave = -1; t->cr_since_climb = CR_CLIMB_EVERY_S - 600.0f; crab_stop(t);
        return true;
    }
    crab_walk_to(t, crab_way_x(t));
    return true;
}
/* THE VOLCANO'S DEPTH and THE HELD FRONDS, each tick (after the crab's) */
static void crab_vdepth_tick(tank_t *t) {
    const bool in = tank_crit_in(t, SD_ITEM_CRAB) && t->cr_x >= 0, climb = in && t->cr_mode == CR_CLIMB;
    if (!in || !crab_volcano_back(t) || (!climb && (t->cr_lane_front || tank_crab_in_shelter(t)))) {   /* (no volcano BEHIND; drawn before every frond; inside its shelter) */
        t->cr_vmode = 0; t->cr_glo = t->cr_ghi = 0; return;
    }
    const bool to_foot = t->cr_mode == CR_WALK && t->cr_cave == 9, clear = crab_clear_of_beds(t);
    const float r = climb ? CR_REACH_FLANK : CR_REACH_SAND;
    if (!t->cr_vmode) {                              /* taking it up: heading for the foot, or (a tank found mid-climb) on the flank */
        if (!(climb || to_foot)) { t->cr_glo = t->cr_ghi = 0; return; }
        if (!crab_must_hold(t, r)) { t->cr_vmode = 1; t->cr_glo = t->cr_ghi = 0; if (clear || !crab_plant_leaf_near(t, r)) t->cr_gdepth = FISH_DEPTH_BEHIND; return; }
        if (!climb && lane_animal_over(t, 0, t->cr_x, CR_HALF_W, CR_FLOOR_Y - t->cr_y - 34)) return;   /* (an animal over it: it would change sides with the fronds - the lanes' rule) */
        t->cr_vmode = 1; t->cr_glo = t->cr_x - r; t->cr_ghi = t->cr_x + r;
        return;
    }
    if (t->cr_ghi > t->cr_glo) {                     /* letting the held fronds go */
        if (t->cr_x - r > t->cr_glo) t->cr_glo = t->cr_x - r;
        if (t->cr_x + r < t->cr_ghi) t->cr_ghi = t->cr_x + r;
        if (t->cr_ghi <= t->cr_glo || clear) { t->cr_glo = t->cr_ghi = 0; t->cr_gdepth = FISH_DEPTH_BEHIND; }   /* the last one: its own depth is the grass's back from here */
    }
    if (!(t->cr_ghi > t->cr_glo) && !climb && !to_foot && (clear || !crab_plant_leaf_near(t, r))) { t->cr_vmode = 0; t->cr_gdepth = FISH_DEPTH_BEHIND; }   /* back on the sand,
                                                                                  out of reach of the leaves it is over: behind the grass, the same picture */
}
static bool crab_at_front_shelter(const tank_t *t) {
    static const int SH[2] = { 2, 9 };
    for (int k = 0; k < 2; k++)
        if (tank_decor_in(t, SH[k]) && tank_decor_z(t, SH[k]) == DECOR_Z_FRONT && fabsf(tank_decor_x(t, SH[k]) - t->cr_x) < CR_HALF_W + tank_piece_half_w(t, SH[k])) return true;
    return false;
}
static void crab_mode(tank_t *t, int mode) {
    const bool was_in = crab_sheltered(t, t->cr_mode, t->cr_cave), in = crab_sheltered(t, mode, t->cr_cave);
    if (was_in && !in && mode != CR_CLIMB && !g_dbg_exit_lane_old && crab_at_front_shelter(t)) t->cr_lane_front = true;   /* (out of a shelter IN FRONT: the front lane) */
    if (t->cr_mode != mode) { t->cr_mode_s = 0; t->cr_fidget_kind = CR_FID_NONE; t->cr_fidget = 0; t->cr_next_fidget = 1.5f; t->cr_scurry = false; }
    t->cr_mode = (uint8_t)mode;
}
bool tank_crab_walking(const tank_t *t) { return t->cr_mode == CR_WALK || t->cr_mode == CR_SHELTER || t->cr_mode == CR_FEED || t->cr_mode == CR_CLIMB || t->cr_fidget_kind == CR_FID_SHUFFLE; }
/* the snail, upright on the sand (its floor walk): where; false = on the glass, or none */
static bool crab_snail_x(const tank_t *t, float *x) {
    if (!tank_crit_in(t, SD_ITEM_SNAIL) || t->snail_x < 0 || t->snail_y < SNAIL_FLOOR_Y - 1) return false;
    *x = t->snail_x; return true;
}
/* the crab on the sand (not on the volcano's flank): where; false = none / climbing (the snail's turn-back, snail_tick) */
static bool crab_floor_x(const tank_t *t, float *x) {
    if (!tank_crit_in(t, SD_ITEM_CRAB) || t->cr_x < 0 || t->cr_mode == CR_CLIMB) return false;
    *x = t->cr_x; return true;
}
bool tank_crab_hit(const tank_t *t, float x, float y) {
    if (!tank_crit_in(t, SD_ITEM_CRAB) || t->cr_x < 0) return false;
    return tank_dist(t->cr_x, CR_FLOOR_Y - t->cr_y - 10, x, y) <= CR_TAP_RADIUS;
}
/* a sand dollar held up (0.3.9.4, Dragonshadow on Discord: "The snail is in the way. I can only tap the snail ... then
   have the shrimp come over and block me. Before I can tap the coin it disappears"): while the crab holds one its tap
   comes FIRST - before the fish, the snail, the shrimp and the rest - on the crab or round the coin over its head
   (28 px over its feet; the circle reaches the 1.8's high reading of a floor tap) */
bool tank_crab_find_hit(const tank_t *t, float x, float y) {
    if (t->cr_find <= 0) return false;
    return tank_crab_hit(t, x, y) || tank_dist(t->cr_x, CR_FLOOR_Y - t->cr_y - 28, x, y) <= CR_TAP_RADIUS;
}
/* a pellet resting on the floor, the nearest; -1 = none */
static int crab_pellet(const tank_t *t) {
    int best = -1; float bd = 1e9f;
    for (int i = 0; i < MAX_FOOD; i++) {
        const food_t *p = &t->food[i];
        if (!p->alive || p->floor_s <= 0) continue;
        float d = fabsf(p->x - t->cr_x);
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}
/* the shelter it would take: the FRONTMOST of the pieces it roosts in that are in the water, by the depth scheme
   (tank_decor_above: the greater depth, then the higher rank), wherever they stand; -1 = none. Strato 2026-11-02, the
   watch: the crab "roosting in the volcano" with the castle standing in front of it - the nearer one, as it was, put it
   in a piece another covered (a volcano BEHIND: the castle IN FRONT over the crab; both IN FRONT with the castle ranked
   above: the crab in the front slot over the castle). "The crab should always choose the uppermost roosting spot."
   A new shelter joins CR_SHELTERS. */
static const int CR_SHELTERS[] = { 2, 9 };           /* the castle's arch, the volcano's cave */
static bool g_dbg_roost_nearer;                      /* (tests: the 0.3.9 pick - the nearer shelter, blind to the depth) */
void tank_debug_roost_nearer(bool on) { g_dbg_roost_nearer = on; }
static int crab_cave(const tank_t *t) {
    int best = -1;
    for (int k = 0; k < (int)(sizeof CR_SHELTERS / sizeof CR_SHELTERS[0]); k++) {
        const int c = CR_SHELTERS[k];
        if (!tank_decor_in(t, c)) continue;
        if (best < 0 || (g_dbg_roost_nearer ? fabsf(tank_decor_x(t, c) - t->cr_x) < fabsf(tank_decor_x(t, best) - t->cr_x)
                                            : tank_decor_above(t, c, best))) best = c;
    }
    return best;
}
/* where it sits in shelter c: the piece's middle, inside the walls it walks between */
static float crab_cave_x(const tank_t *t, int c) { return clampf(tank_decor_x(t, c), crab_lo(), crab_hi()); }
/* THE WALK HOME, IN ITS SHELTER'S LANE (0.4, the layer hunt): the nearest spot on the sand clear of every piece IN FRONT, where a
   lane may change. A crab heading home in the wrong lane - its front lane inside a reef cluster IN FRONT, for a castle BEHIND
   whose door the cluster stands before - had nowhere to change it and went in at the door: 528 px -> 0 in one frame. Now it
   steps out of the footprint, changes lane there, and walks back in behind the piece */
/* (a spot where its lane may change unseen on the way home: clear of every piece IN FRONT. Not the other animals: they come and
   go, and a crab waiting on the school of shrimp over its spot would never get home) */
static bool crab_clear_x(const tank_t *t, float *x) {
    for (float d = 0; d < TANK_W; d += 2)
        for (int s = -1; s <= 1; s += 2) {
            const float q = t->cr_x + s * d;
            if (q >= crab_lo() && q <= crab_hi() && tank_floor_clear(t, q, CR_HALF_W + 2)) { *x = q; return true; }
        }
    return false;
}
/* heading home to a shelter BEHIND in its front lane: into the back lane, at once where that is unseen, else a step out to the
   nearest such spot first (true: walking there, not to its door). Only this way round - a crab in its back lane heading for a
   shelter IN FRONT goes in from behind, through the arch or into the cave's dark, as it always has (the selftest's way in): a
   step out there would be a walk of a minute the wrong way and back for nothing */
static bool crab_home_lane(tank_t *t) {
    if (!t->cr_lane_front || tank_decor_z(t, t->cr_cave) == DECOR_Z_FRONT) return false;
    if (tank_floor_clear(t, t->cr_x, CR_HALF_W)) {
        if (!box_clear_beds(t, t->cr_x - 26, t->cr_x + 26, TANK_H)) t->cr_gdepth = FISH_DEPTH_FRONT;   /* (back in a bed: in front of its fronds, as it was drawn) */
        t->cr_lane_front = false;
        return false;
    }
    float x;
    if (crab_clear_x(t, &x)) { t->cr_to = x; return true; }
    return false;                                    /* (nowhere on the sand: it walks on in its lane, as before 0.4) */
}
/* a find is due (0.3.9.1): the wait is over, none held up, the light on and the keeper here (tank.h CR_FIND_PRESENT_S) */
static bool crab_find_due(const tank_t *t) {
    return t->cr_find_cool <= 0 && t->cr_find <= 0 && !t->night && t->idle_s < CR_FIND_PRESENT_S;
}
static void crab_set_walk(tank_t *t, float to, int mode) {
    float sx;
    if (mode == CR_WALK && t->cr_cave < 0 && crab_snail_x(t, &sx) && fabsf(to - sx) < CR_SNAIL_GAP) to = t->cr_x - (to - t->cr_x);   /* not onto the snail: the other way */
    t->cr_to = clampf(to, crab_lo(), crab_hi());
    if (fabsf(t->cr_to - t->cr_x) > 0.5f) t->cr_facing = t->cr_to > t->cr_x ? 1 : -1;
    /* its lane for the walk and the stop (tank.h THE LANES): rolled in the clear; a walk that will end in a dig
       takes the front lane (a dig is always in front); inside a piece's footprint the lane holds, and a dig
       that would need the other lane waits for the next stop */
    const bool dig = tank_randf(t, 0, 1) < 0.6f || crab_find_due(t); const float r = tank_randf(t, 0, 1);   /* both rolls always drawn: the RNG's run is the same with or without a piece;
                                                                                                                 a find due: a dig, always */
    t->cr_next_dig = mode == CR_WALK && t->cr_cave < 0 && dig;
    const bool to_shelter = mode == CR_SHELTER && !g_dbg_exit_lane_old && t->cr_cave >= 0 && tank_decor_in(t, t->cr_cave);
    lane_try(t, 0, &t->cr_lane_front, &t->cr_gdepth, t->cr_x, CR_HALF_W, 26, CR_FLOOR_Y - t->cr_y - 34,
             to_shelter ? tank_decor_z(t, t->cr_cave) == DECOR_Z_FRONT   /* heading home, the lane of its shelter's depth (0.4): IN FRONT, in view,
                                                                    in front, into its opening - as it comes out; BEHIND, behind the pieces IN FRONT, so a
                                                                    piece IN FRONT before the opening is passed behind, not popped through at the door (the
                                                                    layer hunt: a cluster before a castle BEHIND, 528 px -> 0) */
                                         : t->cr_next_dig || r < LANE_FRONT_ODDS);
    if (t->cr_next_dig && !t->cr_lane_front) t->cr_next_dig = false;   /* (a dig is always in front: it waits for the next stop) */
    t->cr_gdepth_want = t->cr_next_dig ? FISH_DEPTH_FRONT : critter_depth_roll(t, t->cr_x, 0x3c3u);   /* SWIM DEPTH: a dig in front, as its lane */
    crab_mode(t, mode);
}
/* going for pellet f: a shrimp of the school after it, on the sand within CR_SHOO_PX of its body's edge - claws up, the
   shrimp near it flee, the pellet is the crab's (tank.h, THE CRAB'S PELLET above). True when it shooed them. */
static bool crab_shoo(tank_t *t, int f) {
    if (!tank_crit_in(t, SD_ITEM_SHRIMP) || t->shrimp_fp != f) return false;
    for (int i = 0; i < t->shrimp_n; i++) {
        const shrimp_t *q = &t->shrimp[i];
        if (FOOD_FLOOR_Y - q->y > CR_SHOO_BAND || fabsf(q->x - t->cr_x) - CR_HALF_W > CR_SHOO_PX) continue;
        t->cr_claim = (int8_t)f; t->cr_shoo = CR_SHOO_S; t->cr_poke = CR_SHOO_POKE;
        shrimp_scatter(t, t->cr_x, FOOD_FLOOR_Y - 4, CR_HALF_W + 30);   /* the ones at it dart off tail first; the school leaves the pellet */
        t->shrimp_fp = -1;
        /* ... and keeps off: its next goal well past the crab on their side, held while the crab walks on and eats (a half-second
           dart alone sent them straight back through its shell - Strato on the square: "it did not look that way") */
        float sx = 0; for (int j = 0; j < t->shrimp_n; j++) sx += t->shrimp[j].x;
        float away = sx / t->shrimp_n >= t->cr_x ? 1.0f : -1.0f, go = tank_randf(t, CR_SHOO_AWAY_LO, CR_SHOO_AWAY_HI);
        const float zx = t->food[f].x, reach = fmaxf(CR_SHOO_AWAY_LO, CR_SHOO_ZONE_PX + 20);
        if ((away > 0 ? TANK_FX1 - 40 - fmaxf(t->cr_x, zx) : fminf(t->cr_x, zx) - (TANK_FX0 + 40)) < reach) away = -away;   /* no room that side: the other */
        t->shrimp_tx = clampf((away > 0 ? fmaxf(t->cr_x, zx) : fminf(t->cr_x, zx)) + away * fmaxf(go, CR_SHOO_ZONE_PX + 20), TANK_FX0 + 40, TANK_FX1 - 40);
        t->shrimp_avoid_side = (int8_t)away;
        t->shrimp_ty = FOOD_FLOOR_Y - tank_randf(t, 14, 30);
        t->shrimp_tt = tank_randf(t, CR_SHOO_KEEP_LO_S, CR_SHOO_KEEP_HI_S);
        t->shrimp_flee = CR_SHOO_FLEE_S;
        t->shrimp_avoid_x = t->food[f].x; t->shrimp_avoid_s = CR_SHOO_ZONE_S;
        return true;
    }
    return false;
}
/* a step toward x at a crab's pace, facing that way; true once there */
static bool crab_step(tank_t *t, float to, float dt) {
    float d = to - t->cr_x;
    if (fabsf(d) > 0.5f) t->cr_facing = d > 0 ? 1 : -1;
    float step = fminf(fabsf(d), (t->cr_scurry ? CR_SCURRY_PX_S : t->cr_mode == CR_FEED ? CR_FEED_PX_S : CR_WALK_PX_S) * dt);
    t->cr_x += (d > 0 ? 1 : -1) * step;
    t->cr_gait += step * CR_GAIT_PER_PX;
    if (t->cr_gait > 1000) t->cr_gait -= 1000;
    return fabsf(d) <= 0.5f;
}
static bool crab_advance(tank_t *t, float dt) { return crab_step(t, t->cr_to, dt); }
/* scared (three quick taps on it, or the tank's triple-tap startle anywhere: tank_startle): it runs for its shelter
   (the frontmost of the castle and the volcano, crab_cave; the nearer until 0.4), claws up, and ducks into the dark there; already in it, it backs into the dark;
   with neither in the water, away from the finger (fx). Strato 10-23 */
void tank_crab_scare(tank_t *t, float fx) {
    if (!tank_crit_in(t, SD_ITEM_CRAB) || t->cr_x < 0 || t->cr_mode == CR_CLIMB) return;
    t->cr_poke = 0; t->cr_food = -1;
    int c = crab_cave(t);
    if (c >= 0 && fabsf(t->cr_x - tank_decor_x(t, c)) < 3) {      /* already in it: it backs into the dark (10-23: a scare in the roost showed nothing) */
        t->cr_cave = (int8_t)c; crab_mode(t, CR_ROOST);
        t->cr_hide = tank_randf(t, 20, 40); if (t->cr_timer < t->cr_hide + 60) t->cr_timer = t->cr_hide + 60;
        return;
    }
    if (c >= 0) { t->cr_cave = (int8_t)c; crab_set_walk(t, tank_decor_x(t, c), CR_SHELTER); }
    else {                                                        /* nowhere to hide: away from the finger */
        float away = fx > t->cr_x ? -1.0f : 1.0f, to = t->cr_x + away * 70;
        if (to < crab_lo() || to > crab_hi()) to = t->cr_x - away * 70;
        t->cr_cave = -1; t->cr_to = clampf(to, crab_lo(), crab_hi()); crab_mode(t, CR_WALK);
    }
    t->cr_scurry = true;
}
int tank_crab_tap(tank_t *t, float fx) {
    if (!tank_crit_in(t, SD_ITEM_CRAB) || t->cr_x < 0) return 0;
    if (t->cr_find > 0) {                                             /* it holds a sand dollar up: the tap TAKES it (the ledger pays SD_CRAB_FIND) */
        t->cr_find = 0; if (t->cr_found < 65535) t->cr_found++;
        t->cr_find_cool = tank_randf(t, CR_FIND_NEXT_LO_S, CR_FIND_NEXT_HI_S);
        t->cr_poke = CR_POKE_S; t->cr_taps = 0; t->cr_tap_t = t->clock;
        tank_emit(TEV_CRAB_COIN, -1);                                 /* (the coin, 0.3.9.3) */
        return 0;
    }
    t->cr_taps = (t->clock - t->cr_tap_t <= CR_TAP_GAP_S && t->cr_tap_t <= t->clock) ? (uint8_t)(t->cr_taps + 1) : 1;
    t->cr_tap_t = t->clock;
    if (t->cr_mode == CR_CLIMB) return t->cr_taps;                   /* on the flank it holds on */
    if (t->cr_taps >= 3) { tank_crab_scare(t, fx); return t->cr_taps; }   /* three quick taps on it */
    t->cr_poke = CR_POKE_S;
    if (t->cr_mode == CR_WALK || t->cr_mode == CR_SHELTER) { t->cr_cave = -1; crab_mode(t, CR_REST); t->cr_timer = tank_randf(t, 4, 8); }   /* it stops and stands its ground */
    return t->cr_taps;
}
static void crab_stop(tank_t *t) {                             /* arrived: dig here (decided at the walk's start, with its lane), or just sit */
    if (t->cr_next_dig && t->cr_lane_front) { crab_mode(t, CR_DIG); t->cr_timer = tank_randf(t, CR_DIG_S_LO, CR_DIG_S_HI); }
    else { crab_mode(t, CR_REST); t->cr_timer = tank_randf(t, CR_REST_S_LO, CR_REST_S_HI); }
    t->cr_next_dig = false;
}
/* its small life while it rests, digs or roosts (tank.h CR_FID_*), and a step aside from the snail */
static void crab_fidget(tank_t *t, float dt) {
    float sx;
    const bool snail_near = crab_snail_x(t, &sx) && fabsf(sx - t->cr_x) < CR_SNAIL_GAP;
    if (t->cr_stood && (!snail_near && !(crab_snail_x(t, &sx) && fabsf(sx - t->cr_x) < CR_SNAIL_GAP + 10))) t->cr_stood = false;   /* the snail went: the next approach is new */
    if (t->cr_mode != CR_ROOST && !t->cr_stood && t->cr_fidget_kind != CR_FID_SHUFFLE && t->cr_fidget_kind != CR_FID_STANDOFF && snail_near) {
        t->cr_fidget_kind = CR_FID_STANDOFF; t->cr_fidget = CR_STANDOFF_S;   /* the snail is here: it notices - claws up at it first (Strato 10-24) ... */
        t->cr_poke = CR_STANDOFF_S; t->cr_facing = sx > t->cr_x ? 1 : -1;
    }
    if (t->cr_fidget_kind == CR_FID_STANDOFF) {
        t->cr_fidget -= dt;
        if (t->cr_fidget > 0) return;
        t->cr_stood = true; t->cr_fidget_kind = CR_FID_NONE;          /* once per approach: after this it holds its ground, and the snail turns back (snail_tick) */
        if (!crab_snail_x(t, &sx)) return;                            /* (it crawled onto the glass meanwhile) */
        float away = sx > t->cr_x ? -1.0f : 1.0f;                     /* ... and then it steps aside, never across it */
        float to = t->cr_x + away * (CR_SNAIL_GAP + 8 - fabsf(sx - t->cr_x));
        if (to < crab_lo() || to > crab_hi()) return;                 /* a wall behind it: it stands its ground, claws up */
        t->cr_shuffle_to = to; t->cr_fidget_kind = CR_FID_SHUFFLE; t->cr_fidget = 0;
    }
    if (t->cr_fidget_kind == CR_FID_SHUFFLE) {
        if (crab_snail_x(t, &sx) && fabsf(sx - t->cr_shuffle_to) < CR_SNAIL_GAP - 8 && fabsf(sx - t->cr_x) < fabsf(sx - t->cr_shuffle_to) + 1)
            { t->cr_fidget_kind = CR_FID_NONE; return; }                /* the snail got in the way of a shuffle: it stops short */
        if (crab_step(t, t->cr_shuffle_to, dt)) { t->cr_fidget_kind = CR_FID_NONE; t->cr_next_fidget = tank_randf(t, CR_FIDGET_LO, CR_FIDGET_HI); }
        return;
    }
    if (t->cr_fidget_kind != CR_FID_NONE) {
        t->cr_fidget -= dt;
        if (t->cr_fidget <= 0) { t->cr_fidget_kind = CR_FID_NONE; t->cr_fidget = 0; }
        return;
    }
    t->cr_next_fidget -= dt;
    if (t->cr_next_fidget > 0) return;
    t->cr_next_fidget = tank_randf(t, CR_FIDGET_LO, CR_FIDGET_HI);
    if (t->cr_mode == CR_ROOST) { t->cr_fidget_kind = CR_FID_STRETCH; t->cr_fidget = CR_STRETCH_S; t->cr_next_fidget *= 1.6f; return; }
    float r = tank_randf(t, 0, 1);
    if (t->cr_mode == CR_DIG) r = 0.4f + 0.6f * r;                    /* digging, its claw is busy: a shuffle or a turn */
    if (r < 0.40f) { t->cr_fidget_kind = CR_FID_GROOM; t->cr_fidget = CR_GROOM_S; }
    else if (r < 0.65f) {                                              /* a few steps */
        float to = t->cr_x + tank_randf(t, 3, 9) * (tank_randf(t, 0, 1) < 0.5f ? -1 : 1);
        if (crab_snail_x(t, &sx) && fabsf(to - sx) < CR_SNAIL_GAP) to = t->cr_x - (to - t->cr_x);
        t->cr_shuffle_to = clampf(to, crab_lo(), crab_hi()); t->cr_fidget_kind = CR_FID_SHUFFLE;
    } else if (r < 0.82f) t->cr_facing = (int8_t)-t->cr_facing;        /* it turns about */
    else { t->cr_fidget_kind = CR_FID_SETTLE; t->cr_fidget = CR_SETTLE_S; }
}
static float crab_walk_side(const tank_t *t);
bool octopus_in_piece(const tank_t *t, int item);   /* (below) the octopus is inside that piece's den, or partly */         /* (below, with the octopus: its walk's side, leaning away from the octopus) */
static void crab_tick(tank_t *t, float dt) {
    if (!tank_crit_in(t, SD_ITEM_CRAB)) return;
    if (t->cr_x < 0) tank_crab_place(t);
    t->cr_since_climb += dt; t->cr_mode_s += dt;
    if (t->cr_poke > 0) t->cr_poke -= dt;
    if (t->cr_full > 0) t->cr_full -= dt;
    if (t->cr_claim >= 0 && (!t->food[t->cr_claim].alive || t->cr_food != t->cr_claim || (t->cr_mode != CR_FEED && t->cr_mode != CR_EAT)))
        t->cr_claim = -1;                                             /* eaten, gone, or it went off: the shrimp may have it */
    if (t->cr_hide > 0) t->cr_hide = t->cr_mode == CR_ROOST ? t->cr_hide - dt : 0;
    {   /* backing into the dark and coming out again: a motion, never a switch (Strato 10-24, the square: "it looked more
           like a light turned off"); the hide holds it back, its end lets it forward */
        const float to = (t->cr_mode == CR_ROOST && t->cr_hide > 0) ? 1.0f : 0.0f;
        const float step = dt / (to > t->cr_back ? CR_BACK_IN_S : CR_BACK_OUT_S);
        if (t->cr_back < to) { t->cr_back += step; if (t->cr_back > to) t->cr_back = to; }
        else if (t->cr_back > to) { t->cr_back -= step; if (t->cr_back < to) t->cr_back = to; }
    }
    if (t->cr_startle_cool > 0) t->cr_startle_cool -= dt;
    if (t->cr_find <= 0 && t->cr_find_cool > 0) t->cr_find_cool = fmaxf(0, t->cr_find_cool - dt);   /* the wait for the next find (tank_tick_sleep runs it asleep) */
    if (t->cr_mode != CR_ROOST && t->cr_mode != CR_SHELTER && t->cr_mode != CR_CLIMB) t->cr_outing += dt;
    /* a night crab (Strato 10-24): the light going off brings it out of its roost soon; the light coming on
       sends it in soon (both at a crab's pace: a minute or two, never on the switch) */
    if (t->night != t->cr_was_night) {
        if (t->night && t->cr_mode == CR_ROOST && t->cr_hide <= 0) { float soon = tank_randf(t, 20, 90); if (t->cr_timer > soon) t->cr_timer = soon; }
        if (!t->night && (t->cr_mode == CR_REST || t->cr_mode == CR_DIG || t->cr_mode == CR_WALK)) {
            float left = tank_randf(t, 30, 120); if (t->cr_outing < CR_OUTING_S - left) t->cr_outing = CR_OUTING_S - left;
        }
        t->cr_was_night = t->night;
    }
    /* a fish passing over it: claws up (its own small drama, dozens of times a day) */
    if (t->cr_mode != CR_CLIMB && t->cr_startle_cool <= 0 && t->cr_poke <= 0 && t->cr_find <= 0) {
        const float my = CR_FLOOR_Y - t->cr_y - 10;
        for (int i = 0; i < t->n_fish; i++) {
            const fish_t *f = &t->fish[i];
            float dy = my - f->y;
            if (fabsf(f->x - t->cr_x) < CR_OVER_DX && dy > -CR_OVER_LOW && dy < CR_OVER_DY) { t->cr_poke = CR_OVER_S; t->cr_startle_cool = CR_OVER_COOL_S; break; }
        }
    }
    /* its feet on its shelter's own floor line (a piece IN FRONT stands 7 px lower than the open sand): eased, never a jump */
    if (t->cr_mode != CR_CLIMB) {
        const float to = crab_floor_to(t);
        t->cr_y += (to - t->cr_y) * fminf(1.0f, 6.0f * dt);
        if (fabsf(t->cr_y - to) < 0.05f) t->cr_y = to;
    }
    if (tank_crab_in_shelter(t)) { t->cr_inn += dt / CR_INN_S; if (t->cr_inn > 1) t->cr_inn = 1; } else t->cr_inn = 0;   /* (0.4.3: stepping into its shelter's shade) */
    /* food on the floor comes first (Strato: "it should come out for food when food reaches the ground") - but not
       from the dark it just ran into, and not with a sand dollar in its claw */
    if (t->cr_mode != CR_CLIMB && t->cr_mode != CR_EAT && t->cr_mode != CR_FEED && !t->cr_scurry && t->cr_hide <= 0 && t->cr_find <= 0 && t->cr_full <= 0) {   /* (full: CR_MEALS_FULL) */
        int f = crab_pellet(t);
        if (f >= 0) { t->cr_food = (int8_t)f; t->cr_cave = -1; crab_set_walk(t, t->food[f].x - CR_REACH * (t->food[f].x > t->cr_x ? 1 : -1), CR_FEED); }
    }
    switch (t->cr_mode) {
    case CR_FEED: {
        int f = t->cr_food;
        if (f < 0 || !t->food[f].alive) { t->cr_food = -1; crab_stop(t); return; }
        if (t->cr_shoo > 0) { t->cr_shoo -= dt; return; }              /* claws up at the shrimp: it stands its ground a beat */
        if (t->cr_claim != f && crab_shoo(t, f)) return;
        t->cr_to = clampf(t->food[f].x - CR_REACH * (t->food[f].x > t->cr_x ? 1 : -1), crab_lo(), crab_hi());
        if (crab_advance(t, dt) || fabsf(t->food[f].x - t->cr_x) <= CR_REACH + 2) {
            t->cr_facing = t->food[f].x > t->cr_x ? 1 : -1; crab_mode(t, CR_EAT); t->cr_timer = CR_EAT_S;
            t->cr_claim = (int8_t)f;                                   /* in its claw: not the shrimp's */
        }
        return; }
    case CR_EAT: {
        int f = t->cr_food;
        if (f < 0 || !t->food[f].alive) { t->cr_food = -1; crab_stop(t); return; }
        t->food[f].nibbled += dt; t->cr_timer -= dt;
        if (t->cr_timer <= 0) {
            t->food[f].alive = false; t->cr_food = -1; if (t->cr_eaten < 65535) t->cr_eaten++;
            if (++t->cr_meals >= CR_MEALS_FULL) { t->cr_meals = 0; t->cr_full = tank_randf(t, CR_FULL_LO_S, CR_FULL_HI_S); }   /* full a while */
            crab_stop(t);
        }
        return; }
    case CR_ROOST:
        crab_fidget(t, dt);
        t->cr_timer -= dt;
        if (crab_find_due(t) && t->cr_hide <= 0 && t->cr_timer > CR_FIND_COME_S) t->cr_timer = CR_FIND_COME_S;   /* a find due, the keeper here: it comes out to dig */
        if (t->cr_cave >= 0 && !tank_decor_in(t, t->cr_cave)) { t->cr_cave = -1; t->cr_timer = 0; }   /* the keeper took the piece away: it is on the open sand */
        else if (t->cr_cave >= 0 && t->cr_hide <= 0 && t->cr_timer > 0 && !g_dbg_roost_nearer) {        /* the frontmost changed under it (a piece bought or back from
                                                                                                           the shelf, a depth or a rank changed - a SWAP IN, too) or its
                                                                                                           piece moved: it goes over, once out of the dark */
            const int c = crab_cave(t);
            if (c != t->cr_cave || fabsf(t->cr_x - crab_cave_x(t, c)) > CR_NEAR_PX) { t->cr_cave = (int8_t)c; crab_set_walk(t, tank_decor_x(t, c), CR_SHELTER); return; }
        }
        if (t->cr_timer <= 0) { t->cr_cave = -1; t->cr_outing = 0; { const float far_ = tank_randf(t, CR_WALK_LO, CR_WALK_HI); crab_set_walk(t, t->cr_x + far_ * crab_walk_side(t), CR_WALK); } }
        return;
    case CR_SHELTER:
        if (t->cr_cave < 0 || !tank_decor_in(t, t->cr_cave)) { t->cr_cave = -1; crab_stop(t); return; }
        if (!g_dbg_roost_nearer) t->cr_cave = (int8_t)crab_cave(t);                                        /* on the way: always for the frontmost (the order may change) */
        t->cr_to = crab_cave_x(t, t->cr_cave);
        if (octopus_in_piece(t, t->cr_cave)) {                                                            /* ONE DEN, ONE ANIMAL (0.4.3): the octopus is still in it, on its
                                                                                                             way out - the crab waits at the door, outside, and goes in after */
            const float side = t->cr_x >= t->cr_to ? 1.0f : -1.0f;
            t->cr_to = clampf(t->cr_to + side * (tank_decor_half_w(t->cr_cave) * 0.5f + 34.0f), crab_lo(), crab_hi());
            (void)crab_advance(t, dt);
            return;
        }
        bool round = false;                                                                              /* (THE WALK HOME, IN ITS SHELTER'S LANE) */
        if (!(g_dbg_pop_old & POP_OLD_HOME) && !g_dbg_exit_lane_old && !tank_crab_in_shelter(t)) round = crab_home_lane(t);
        if (crab_advance(t, dt) && !round) {
            bool ran = t->cr_scurry;
            crab_mode(t, CR_ROOST); t->cr_timer = tank_randf(t, CR_ROOST_S_LO, CR_ROOST_S_HI) * (t->night ? 0.5f : 1);   /* a night crab: half as long with the light off */
            if (ran) t->cr_hide = tank_randf(t, 12, 20);              /* in at a run: it ducks into the dark a while */
        }
        return;
    case CR_CLIMB: {
        /* THE CLIMB, smoothed (0.3.9.1; Strato 2026-10-24 after a staged one on his 1.8: "still jerky ... smooth that journey
           out. Have it stop along the way and nibble the volcanic rocks"). Until then its footing, height and tilt were read off
           tank_volcano_half ROW BY ROW - every jagged boulder edge (the silhouette's 4-cell hash step, its sines) turned the whole
           crab at once. Now: the rock under it is a silhouette averaged over CR_SLOPE_W cells either side, the slope the difference
           of the two halves of that window, and footing, height and tilt all EASE toward their targets (CR_CLIMB_EASE a second).
           Three stops on the way (CR_NIBBLE_AT: two up, one down): the climb waits CR_NIBBLE_S while it turns to the rock and
           nibbles (render: the dig's pick against the rock, moss on the claw). */
        const float vx = tank_decor_x(t, 9), fy = tank_decor_fy(t, 9);
        if (!tank_decor_in(t, 9)) { t->cr_y = 0; t->cr_tilt = 0; t->cr_climb = 0; t->cr_nibble = 0; t->cr_vclimb = 0; crab_stop(t); return; }
        if (crab_volcano_back(t)) {
            if (t->cr_lane_front && !box_clear_beds(t, t->cr_x - 26, t->cr_x + 26, TANK_H)) t->cr_gdepth = FISH_DEPTH_FRONT;   /* (out of its front lane in a bed: before the fronds, as it was drawn - lane_try's way) */
            t->cr_gdepth_want = FISH_DEPTH_BEHIND; t->cr_lane_front = false; t->cr_vclimb = 1;
        }   /* (as it is drawn: THE CLIMB'S FOOT, AGAINST THE GRASS - its depth by crab_vdepth_tick) */
        else if (t->cr_vclimb) { t->cr_vclimb = 0; t->cr_lane_front = true; t->cr_gdepth = FISH_DEPTH_FRONT; t->cr_glo = t->cr_ghi = 0; t->cr_vmode = 0; }   /* (the volcano moved IN FRONT under it: the front lane, before the rock it is on) */
        const float top = CR_TOP_S / CR_CLIMB_S;
        static const float CR_NIBBLE_AT[3] = { 0.30f, 0.64f, 1.0f + 25.0f / 75.0f + 0.48f };                  /* (the last: half way down; CR_TOP_S / CR_CLIMB_S inline) */
        if (t->cr_nibble > 0) {                                                                               /* a stop: nibbling */
            t->cr_nibble -= dt;
            if (t->cr_nibble < 0) t->cr_nibble = 0;
        } else {
            t->cr_climb += dt / CR_CLIMB_S;
            if (t->cr_nibble_i < 3 && t->cr_climb >= CR_NIBBLE_AT[t->cr_nibble_i]) { t->cr_nibble = CR_NIBBLE_S; t->cr_nibble_i++; }
            if (t->cr_climb < 1 || t->cr_climb >= 1 + top) t->cr_gait += 3.0f * dt;                          /* striding up and down; still at the top and at a stop */
        }
        float up = t->cr_climb < 1 ? t->cr_climb : t->cr_climb < 1 + top ? 1 : 2 + top - t->cr_climb;
        if (up <= 0 && t->cr_climb > 1) { t->cr_y = 0; t->cr_tilt = 0; t->cr_climb = 0; t->cr_nibble = 0; t->cr_since_climb = 0; t->cr_vclimb = 0; crab_stop(t); return; }
        const float py = VOLCANO_BASE_CELL + up * (VOLCANO_TOP_CELL - 10 - VOLCANO_BASE_CELL);                /* its height in cells: the near rim, under the far rim's top */
        float lo = 0, hi = 0, all = 0;                                                                        /* the rock, smoothed: CR_SLOPE_W cells below and above */
        for (int k = 1; k <= CR_SLOPE_W; k++) { lo += tank_volcano_half(py - k, t->cr_side); hi += tank_volcano_half(py + k, t->cr_side); }
        all = (lo + hi + tank_volcano_half(py, t->cr_side)) / (2 * CR_SLOPE_W + 1); lo /= CR_SLOPE_W; hi /= CR_SLOPE_W;
        float run = (lo - hi) * 2.0f / (CR_SLOPE_W + 1); if (run < 0) run = 0;                                /* the flank's run per 2 px of rise, over the window */
        const float tx = vx + t->cr_side * all * 2.0f, ty = (CR_FLOOR_Y) - (fy - py * 2.0f), tt = atan2f(t->cr_side * 2.0f, run);
        const float a = 1 - expf(-CR_CLIMB_EASE * dt);                                                        /* the ease: most of the way in a quarter second */
        t->cr_x += (tx - t->cr_x) * a; t->cr_y += (ty - t->cr_y) * a; t->cr_tilt += (tt - t->cr_tilt) * a;
        t->cr_facing = t->cr_nibble > 0 ? -t->cr_side : (t->cr_climb < 1) ? -t->cr_side : t->cr_side;         /* up and nibbling: toward the rock; down: away */
        return; }
    case CR_DIG:
    case CR_REST:
        if (t->cr_find > 0) {                                                                                 /* holding its find up for the keeper: it stands there, glinting */
            t->cr_find -= dt;
            if (t->cr_find <= 0) { t->cr_find = 0; t->cr_find_cool = tank_randf(t, CR_FIND_MISSED_LO_S, CR_FIND_MISSED_HI_S); }   /* untaken: buried again, another chance sooner */
            return;
        }
        if (t->cr_mode == CR_DIG && crab_find_due(t)) {                                                       /* the pick comes up with a SAND DOLLAR (render: held up over the fronds) */
            float u = fmodf(t->cr_mode_s, CR_PICK_S) / CR_PICK_S;
            if (u >= 0.42f && u < 0.5f) { t->cr_find = CR_FIND_HOLD_S; t->cr_fidget_kind = CR_FID_NONE; t->cr_fidget = 0; t->cr_poke = 0; tank_emit(TEV_CRAB_FIND, -1); return; }   /* (its cue, 0.3.9.1) */
        }
        crab_fidget(t, dt);
        t->cr_timer -= dt;
        if (t->cr_mode == CR_REST && crab_find_due(t) && t->cr_timer > 4) t->cr_timer = 4;                     /* a find due: up and off to dig */
        if (t->cr_timer > 0 || t->cr_fidget_kind == CR_FID_SHUFFLE || t->cr_fidget_kind == CR_FID_STANDOFF) return;
        if (crab_find_due(t)) {                                                                               /* ... no shelter, no climb: the next walk ends in a dig */
            if (t->cr_mode == CR_DIG) { t->cr_timer = tank_randf(t, CR_DIG_S_LO, CR_DIG_S_HI); return; }     /* (a dig that missed the pick: another round) */
            { const float far_ = tank_randf(t, CR_WALK_LO, CR_WALK_HI); crab_set_walk(t, t->cr_x + far_ * crab_walk_side(t), CR_WALK); }
            return;
        }
        if (t->cr_outing >= CR_OUTING_S * (t->night ? CR_NIGHT_OUT : 1)) {                                    /* time for a shelter (a night crab stays out longer in the dark) */
            int c = crab_cave(t);
            if (c >= 0) { t->cr_cave = (int8_t)c; crab_set_walk(t, tank_decor_x(t, c), CR_SHELTER); return; }
            t->cr_outing = CR_OUTING_S * 0.5f;                                                                /* nowhere to go: look again later */
        }
        if (t->cr_since_climb >= CR_CLIMB_EVERY_S && tank_decor_in(t, 9) && tank_randf(t, 0, 1) < 0.35f) {   /* the rare climb: to a foot first */
            t->cr_side = crab_climb_side(t);                                                                  /* (the near foot, or the far one clear of the pieces: 0.4.2) */
            crab_set_walk(t, crab_foot_x(t, t->cr_side), CR_WALK);
            t->cr_cave = 9;                                                                                   /* (the climb's flag: the walk ends at the foot) */
            crab_foot_depth(t); crab_foot_runup(t);
            return;
        }
        if (t->cr_mode == CR_DIG && tank_randf(t, 0, 1) < 0.5f) { crab_mode(t, CR_REST); t->cr_timer = tank_randf(t, CR_REST_S_LO, CR_REST_S_HI); return; }
        { const float far_ = tank_randf(t, CR_WALK_LO, CR_WALK_HI); crab_set_walk(t, t->cr_x + far_ * crab_walk_side(t), CR_WALK); }
        return;
    default: {                                                                                                /* CR_WALK */
        float sx;
        if (t->cr_cave < 0 && crab_snail_x(t, &sx) && (sx - t->cr_x) * t->cr_facing > 0 && fabsf(sx - t->cr_x) < CR_SNAIL_GAP) { crab_stop(t); return; }   /* the snail ahead: it stops short */
        if (t->cr_cave == 9 && t->cr_lane_front) crab_foot_depth(t);                                          /* (the walk to a volcano BEHIND's foot: the back lane, once in the clear) */
        if (crab_advance(t, dt)) {
            if (t->cr_cave == 9 && tank_decor_in(t, 9) && t->cr_since_climb >= CR_CLIMB_EVERY_S) {            /* at the foot: up it goes */
                if (fabsf(t->cr_x - crab_foot_to(t)) > 1.0f) { crab_walk_to(t, crab_foot_to(t)); return; }   /* (the end of a run-up - or the volcano moved, or re-depthed
                                                                                                                 under it: now to the foot) */
                if (crab_foot_wait(t)) return;                                                               /* (not at the volcano's depth yet: another run-up) */
                t->cr_cave = -1; crab_mode(t, CR_CLIMB); t->cr_climb = 0; t->cr_nibble = 0; t->cr_nibble_i = 0; t->cr_facing = -t->cr_side; return;
            }
            t->cr_cave = -1; crab_stop(t);
        }
        return; }
    }
}
/* the rare climb, now (the director, the sim; Strato 2026-10-24: "let me see how it looks") */
bool tank_crab_climb(tank_t *t) {
    if (!tank_crit_in(t, SD_ITEM_CRAB) || t->cr_x < 0 || t->cr_mode == CR_CLIMB || !tank_decor_in(t, 9)) return false;
    t->cr_since_climb = CR_CLIMB_EVERY_S; t->cr_find = 0; t->cr_poke = 0; t->cr_scurry = false; t->cr_hide = 0; t->cr_nibble = 0; t->cr_nibble_i = 0;
    t->cr_side = crab_climb_side(t);
    crab_set_walk(t, crab_foot_x(t, t->cr_side), CR_WALK);
    t->cr_cave = 9;
    crab_foot_depth(t); crab_foot_runup(t);
    return true;
}
/* send it to a shelter now (the director, the sim): 2 the castle's arch, 9 the volcano's cave, -1 the frontmost
   of those in the water (crab_cave); it walks there and roosts - a named one that is not the frontmost only starts
   the walk: on the way it heads for the frontmost. false = no crab, it is climbing, or no such shelter */
bool tank_crab_roost(tank_t *t, int cave) {
    if (!tank_crit_in(t, SD_ITEM_CRAB) || t->cr_x < 0 || t->cr_mode == CR_CLIMB) return false;
    if (cave < 0) cave = crab_cave(t);
    if (cave < 0 || !tank_decor_in(t, cave)) return false;
    t->cr_cave = (int8_t)cave; t->cr_food = -1; t->cr_poke = 0;
    crab_set_walk(t, tank_decor_x(t, cave), CR_SHELTER);
    return true;
}
bool tank_crab_pellet_race(tank_t *t, float gap, int n) {
    if (!tank_crit_in(t, SD_ITEM_CRAB) || t->cr_x < 0 || t->cr_mode == CR_CLIMB) return false;
    const float dir = t->cr_x < (TANK_FX0 + TANK_FX1) * 0.5f ? 1.0f : -1.0f, px = clampf(t->cr_x + dir * gap, TANK_FX0 + 30, TANK_FX1 - 30);
    static const float DX[4] = { 0, 18, -15, 9 };                  /* a cluster, as a few feeds on one spot leave them */
    int k = -1;
    for (int j = 0, i = 0; j < (n < 1 ? 1 : n > 4 ? 4 : n); j++) {
        while (i < MAX_FOOD && t->food[i].alive) i++;
        if (i >= MAX_FOOD) break;
        food_t *p = &t->food[i];
        p->alive = true; p->from_player = false; p->x = clampf(px + DX[j] * dir, TANK_FX0 + 20, TANK_FX1 - 20); p->y = FOOD_FLOOR_Y; p->age = 0; p->floor_s = 1; p->nibbled = 0;
        if (k < 0) k = i;
    }
    if (k < 0) return false;
    if (tank_crit_in(t, SD_ITEM_SHRIMP))
        for (int i = 0; i < t->shrimp_n; i++) {                       /* the school at it, pecking */
            shrimp_t *q = &t->shrimp[i];
            q->x = px + (i - t->shrimp_n * 0.5f) * 5; q->y = FOOD_FLOOR_Y - 4; q->vx = q->vy = 0; q->dart = 0; q->facing = (int8_t)(q->x < px ? 1 : -1);
        }
    t->cr_y = 0; t->cr_tilt = 0; t->cr_cave = -1; t->cr_scurry = false; t->cr_hide = 0; t->cr_find = 0; t->cr_poke = 0; t->cr_shoo = 0;
    t->cr_claim = -1; t->cr_full = 0; t->cr_food = (int8_t)k; t->cr_facing = (int8_t)dir;
    t->cr_to = px - CR_REACH * dir; crab_mode(t, CR_FEED);
    return true;
}
/* ---- THE OCTOPUS (0.4.3, SD_ITEM_OCTOPUS; tank.h, docs/octopus.md) ----
 * octopus.c holds one body. g_oc_owner is the tank it belongs to: the first tank with an octopus in the water that ticks. A
 * second such tank ticked beside it leaves it alone - unless the owner has stopped ticking (a test's tank gone, a preview
 * closed), when it takes the body over as its own save says. NULL with the body on: the sim's forced prototype (--octopus). */
#ifdef ESP_PLATFORM
extern int64_t esp_timer_get_time(void);
#define OC_T0() const int64_t oc_t0_ = esp_timer_get_time()
#define OC_T1(i) (octo_perf_us[i] += (long)(esp_timer_get_time() - oc_t0_))
#else
#define OC_T0() ((void)0)
#define OC_T1(i) ((void)0)
#endif
static const tank_t *g_oc_owner; static int g_oc_other;
/* KEEP APART (Strato 11-22: "the crab and octopus should generally keep their distance when exploring ... soft rules"): the gap each
   tries to hold from the other out on the sand - 90 px, or less on a narrow glass (a fifth of the sand), never a wall */
/* (audit SOC-7) the piece it is in, wholly or partly: the shelter (castle, volcano) whose opening it is at - the nearest within 30 px,
   its own den on a tie (two shelters stood within 30 px of each other: it is in ONE of them, never both). -1: out on the sand */
static int octopus_piece_at(const tank_t *t) {           /* (the body, whoever steers it: the den's hand-off) */
    if (!octopus_proto_on() || octopus_inn() <= 0.0f) return -1;
    int best = -1; float bd = 30.0f; const int den = octopus_den_item();
    for (int q = 0; q < 2; q++) {
        const int c = q ? 9 : 2;
        if (!tank_decor_in(t, c)) continue;
        const float d = fabsf(octopus_x() - tank_decor_x(t, c));
        if (best < 0 ? d < 30.0f : (d < bd - 0.5f || (d <= bd + 0.5f && c == den))) { best = c; bd = d; }
    }
    return best;
}
bool octopus_in_piece(const tank_t *t, int item) { return item >= 0 && g_oc_owner == t && tank_crit_in(t, SD_ITEM_OCTOPUS) && octopus_piece_at(t) == item; }
static int g_no_apart;                               /* (tests: the keep-apart rule off, the control) */
void tank_debug_no_apart(int on) { g_no_apart = on; }
float tank_rivals_gap(void);
static float rivals_gap(void) { const float w = OCTO_XHI - OCTO_XLO, g = 0.22f * w; return g < 90.0f ? g : 90.0f; }
float tank_rivals_gap(void) { return rivals_gap(); }
/* the crab's walk's side: as it was (one draw, the same draw), but with the octopus out on the sand near it, AWAY from it on most
   draws. Nothing else of the crab's walk changes, and with no octopus nothing at all */
static float crab_walk_side(const tank_t *t) {
    const float u = tank_randf(t, 0, 1);
    float side = u < 0.5f ? -1.0f : 1.0f;
    if (!g_no_apart && g_oc_owner == t && tank_crit_in(t, SD_ITEM_OCTOPUS) && octopus_inn() < 0.02f && fabsf(octopus_x() - t->cr_x) < 2.0f * rivals_gap())
        side = (u < 0.85f) == (octopus_x() < t->cr_x) ? 1.0f : -1.0f;
    return side;
}
static bool lane_octopus_over(const tank_t *t, float x, float half) {   /* the octopus out on the sand within reach of [x - half, x + half] */
    return g_oc_owner == t && tank_crit_in(t, SD_ITEM_OCTOPUS) && octopus_proto_on() && octopus_inn() < 0.02f && fabsf(octopus_x() - x) < half + octopus_span() + 4.0f;
}
/* THE SHRIMP OVER THE OCTOPUS (audit 0.4.3 r3, R3-L28): the school at food is in front of everything (IN FRONT / IN FRONT), drawn over the
   octopus on the sand, so one down at a pellet over it stands nearer than its arms: its foot on the front pieces' base line, DECOR_FY_FRONT,
   as a floor critter's front lane does; back up to the sand's line over the 12 px past the arms' reach. Not over the octopus in its own
   front lane (drawn over the school) or in a den. Its arms' reach is octopus_reach (an arm's length: octopus_span, the widest TIP, is
   short of the arm's curl by 4-5 px). The lowest y a shrimp may swim at x */
#define SHRIMP_FOOT_DY 3.0f   /* render: a shrimp's lowest row below its y */
static float shrimp_floor_y(const tank_t *t, float x) {
    const float y = FOOD_FLOOR_Y - 1;
    if (t->shr_gdepth != FISH_DEPTH_FRONT || t->shr_pdepth != FISH_DEPTH_FRONT || g_oc_owner != t || !tank_crit_in(t, SD_ITEM_OCTOPUS) || !octopus_proto_on()
        || octopus_inn() >= 0.02f || octopus_lane_front()) return y;
    const float d = fabsf(octopus_x() - x) - octopus_reach() - 6.0f;  /* (6: the shrimp's half) */
    if (d >= 12.0f) return y;
    return y + ((float)DECOR_FY_FRONT - SHRIMP_FOOT_DY - y) * clampf(1.0f - d / 12.0f, 0, 1);
}
bool tank_octopus_live(const tank_t *t) { return octopus_proto_on() && (g_oc_owner == NULL || g_oc_owner == t); }
void tank_octopus_release(const tank_t *t) { if (g_oc_owner == t) { octopus_proto_set(0, 0, 0, 0, 0, 0); g_oc_owner = NULL; g_oc_other = 0; } }
float tank_octopus_wait_now(const tank_t *t) {
    if (g_oc_owner == t && octopus_proto_on()) return octopus_find_wait();
    if (t->oc_find_wait < 0) return -1.0f;
    return fmaxf(0.0f, t->oc_find_wait - fmaxf(0.0f, t->oc_sleep_owed));
}
void tank_octopus_place(tank_t *t) {
    float x0, x1; tank_veg_bed(t, 0, &x0, &x1, NULL, NULL);
    const float want = x1 + 170;                                      /* open sand right of the reef bed, well past the crab's spot */
    float x = clampf(want, OCTO_XLO, OCTO_XHI);
    const float half = 40.0f * (1.0f + t->oc_growth / 65535.0f);
    const bool crab = tank_crit_in(t, SD_ITEM_CRAB) && t->cr_x >= 0;
    for (int k = 0; k < 40 && (!tank_floor_clear(t, x, half) || (crab && fabsf(t->cr_x - x) < half + 30)); k++)   /* ... or the nearest sand clear of every piece and of the crab, either way */
        x = clampf(want + (k & 1 ? -1 : 1) * 14.0f * (k / 2 + 1), OCTO_XLO, OCTO_XHI);
    if (t->oc_fav != 2 && t->oc_fav != 9) t->oc_fav = tank_randf(t, 0, 1) < 0.5f ? 2 : 9;   /* its favorite opening, chosen once and kept */
    octopus_proto_set(1, t->oc_growth >> 8, x, OCTO_FLOOR_Y, OCTO_XLO, OCTO_XHI);
    octopus_set_fav(t->oc_fav);
    /* ITS NEXT FIND'S WAIT is not the body's to lose (the crab's rule, tank_crit_settle): kept across a shelving, a swap and a load
       (saved, audit PE-1); one it held up is due again at once; a save that says none (older, or a 0.4.3 dev save) starts a full
       wait - the first find's short one only for an octopus that never found one - and the sleep before this tick comes off it */
    if (t->oc_find_wait >= 0) octopus_set_find_wait(t->oc_find_wait);
    else if (t->oc_found > 0) octopus_set_find_wait(tank_randf(t, 9000.0f, 12600.0f));
    if (t->oc_sleep_owed > 0) { octopus_sleep(t->oc_sleep_owed); t->oc_sleep_owed = 0; }
    t->oc_find_wait = octopus_find_wait();
    t->oc_spat_cool = 0; t->oc_visit_in = tank_randf(t, 40.0f, 90.0f);   /* (its first look at the crab's door: soon) */
    g_oc_owner = t; g_oc_other = 0; t->oc_grow_s = 0;
}
/* it grows: fast first (the baby, size under 1.3, for OCTO_GROW_BABY_DAYS), then slower to full size at OCTO_GROW_FULL_DAYS.
   It never shrinks. Awake and asleep alike (the time runs in sleep) */
static void octopus_age(tank_t *t, float seconds) {
    if (t->oc_growth >= 65535) return;
    t->oc_grow_s += seconds;
    const int baby_end = 19661;                                       /* 0.30 of the way: size 1.3 */
    for (int pass = 0; pass < 2 && t->oc_growth < 65535; pass++) {    /* (a long sleep can cross from the fast part into the slow one: each at its own pace) */
        const bool baby = t->oc_growth < baby_end;
        const float per_s = baby ? (float)baby_end / (OCTO_GROW_BABY_DAYS * 86400.0f) : (float)(65535 - baby_end) / ((OCTO_GROW_FULL_DAYS - OCTO_GROW_BABY_DAYS) * 86400.0f);
        const int room = (baby ? baby_end : 65535) - t->oc_growth;
        int step = (int)(t->oc_grow_s * per_s);
        if (step <= 0) return;
        if (step > room) step = room;
        t->oc_grow_s -= step / per_s;
        t->oc_growth = (uint16_t)(t->oc_growth + step);
        if (step < room) return;
    }
    if (t->oc_growth >= 65535) t->oc_grow_s = 0;
}
int tank_octopus_tap(tank_t *t, float x, float y) {
    if (!octopus_proto_on() || !tank_octopus_live(t)) return 0;
    const int got = octopus_tap(x, y);
    if (got && g_oc_owner == t && t->oc_found < 65535) t->oc_found++;   /* (the ledger pays it: progression's tick) */
    return got;
}
bool tank_octopus_find_hit(const tank_t *t, float x, float y) {    /* it holds a sand dollar up and the tap is on the coin or on it: first in line, as the crab's */
    float cx, cy;
    if (!tank_crit_in(t, SD_ITEM_OCTOPUS) || g_oc_owner != t || !octopus_coin(&cx, &cy)) return false;
    return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= 26.0f * 26.0f || octopus_hit(x, y);
}
bool tank_octopus_hit(const tank_t *t, float x, float y) {         /* a tap on it, out on the sand or at its den's door (its card) */
    return tank_crit_in(t, SD_ITEM_OCTOPUS) && g_oc_owner == t && octopus_hit(x, y);
}
int tank_octopus_collect(tank_t *t) {                              /* its card's COLLECT */
    if (!tank_crit_in(t, SD_ITEM_OCTOPUS) || g_oc_owner != t) return 0;
    const int got = octopus_take();
    if (got && t->oc_found < 65535) t->oc_found++;
    return got;
}
static void octopus_step(tank_t *t, float dt) {
    const bool in = tank_crit_in(t, SD_ITEM_OCTOPUS);
    if (in) {
        octopus_age(t, dt);
        if (g_oc_owner != t) {
            if (g_oc_owner == NULL && !octopus_proto_on()) tank_octopus_place(t);
            else if (g_oc_owner != NULL && ++g_oc_other > 25) tank_octopus_place(t);   /* (its owner has stopped ticking) */
            else if (g_oc_owner == NULL) { g_oc_owner = t; g_oc_other = 0; }            /* (the sim's prototype in a tank that owns one: it is this tank's now) */
        }
        else g_oc_other = 0;
        if (g_oc_owner != t) return;
        octopus_grow(t->oc_growth >> 8);
        t->oc_find_wait = octopus_find_wait();
    }
    else {
        if (g_oc_owner == t) tank_octopus_release(t);                 /* sold, shelved */
        if (g_oc_owner != NULL || !octopus_proto_on()) return;        /* (else: the sim's forced prototype, in a tank that owns none) */
    }
    octopus_night(t->night);
    octopus_presence(t->idle_s < CR_FIND_PRESENT_S, tank_crit_in(t, SD_ITEM_CRAB) && t->cr_x >= 0 && t->cr_find > 0);
    {   /* ITS DEN. ONE DEN, ONE ANIMAL (Strato 11-22, the 1.8: "the octopus and crab are both in the castle together, overlapping
           which should never happen"). The rule that is always true: THE CRAB'S SHELTER IS THE CRAB'S, whether it is in it, walking to
           it or out on the sand - the frontmost of the castle and the volcano (crab_cave: where every roost, every scare and every walk
           home of its takes it). The octopus's den is the OTHER one; with a crab in the water and one shelter only, the octopus has no
           den and rests on the sand. No crab in the water (none, or shelved): the one it favors, else the other. When the crab's
           shelter changes under it (a piece bought, shelved, moved, re-ranked) the octopus's den changes the same tick and it comes out
           (octopus_den) before the crab has walked over. (It was: any den the crab was not in at that moment - and the crab came home.) */
        int den = -1; const int fav = octopus_fav(), ord[2] = { fav, fav == 2 ? 9 : 2 };
        const int crabs = tank_crit_in(t, SD_ITEM_CRAB) && t->cr_x >= 0 ? crab_cave(t) : -1;
        for (int k = 0; k < 2 && den < 0; k++)
            if (tank_decor_in(t, ord[k]) && ord[k] != crabs && !(tank_crit_in(t, SD_ITEM_CRAB) && t->cr_x >= 0 && t->cr_cave == ord[k])) den = ord[k];
        int clr = tank_floor_clear(t, octopus_x(), 40.0f * octopus_size());
        {   int fs = -1;                                    /* the nearest shelter IN FRONT: it keeps to its front lane, and never walks through one */
            for (int q = 0; q < 2; q++) { const int c = q ? 9 : 2; if (tank_decor_in(t, c) && tank_decor_z(t, c) == DECOR_Z_FRONT && (fs < 0 || fabsf(tank_decor_x(t, c) - octopus_x()) < fabsf(tank_decor_x(t, fs) - octopus_x()))) fs = c; }
            float clear_x = -1000.0f;                       /* the nearest sand clear of every piece IN FRONT, where it may take up its front lane */
            if (fs >= 0) {
                const float ox = octopus_x();
                for (int pass = 0; pass < 2 && clear_x < -999.0f; pass++) {
                    /* (a big octopus in a tank full of pieces IN FRONT may have no sand that clears its whole arm span: then the sand
                       that clears its BODY will do - an arm tip changes lane over a piece's foot, rather than the animal walking
                       through the castle's gate for want of a place to change) */
                    const float half = (pass ? 15.0f : 40.0f) * octopus_size() + 4.0f;
                    for (int d = 0; d <= 440 && clear_x < -999.0f; d += 6)
                        for (int sgn = -1; sgn <= 1; sgn += 2) { const float x = ox + sgn * (float)d; if (x >= OCTO_XLO && x <= OCTO_XHI && tank_floor_clear(t, x, half)) { clear_x = x; break; } }
                    if (pass && clear_x > -999.0f) clr = tank_floor_clear(t, ox, 15.0f * octopus_size());
                }
            }
            octopus_front_shelter(fs >= 0, fs >= 0 ? tank_decor_x(t, fs) : 0, fs >= 0 ? tank_decor_half_w(fs) : 0, clear_x); }
        {   const int in = octopus_piece_at(t);                /* (audit SOC-2) in a piece that is no longer to be its den: it comes out of THAT one first */
            if (in >= 0 && in != den && in == octopus_den_item()) { octopus_den_leave(); den = in; } }
        if (den >= 0) octopus_den(den, tank_decor_x(t, den), tank_decor_fy(t, den) - (den == 9 ? 12.0f : 0.0f), tank_decor_z(t, den) == DECOR_Z_FRONT, tank_decor_half_w(den), clr);   /* (the cave's floor is 6 cells up the rock) */
        else octopus_den(-1, 0, 0, 0, 0, clr);
    }
    {   /* THE CRAB AND THE OCTOPUS AT THE CRAB'S DOOR (Strato 11-22, the 1.8: "the baby octopus is trying to win back the castle but is
           not able to yet.. which makes sense.. the crab is totally unresponsive to the octopus attempts.. it should react a bit").
           A small scene, not the contest (0.4.4): now and then the octopus walks over for a look at the shelter the crab is roosting
           in; when it comes up to the door - on a visit or just passing - the crab SHOWS IT ITS CLAWS (its own claws-up, the tap's
           and the snail's standoff: no new art, no sound) and the octopus starts, backs off a step or two, and goes to its own den.
           It never goes in: that den is the crab's (above). (0.4.4: the bigger the octopus, the less it backs off.) */
        const bool crab_home = tank_crit_in(t, SD_ITEM_CRAB) && t->cr_x >= 0 && t->cr_mode == CR_ROOST && t->cr_cave >= 0 && tank_decor_in(t, t->cr_cave);
        if (t->oc_spat_cool > 0) t->oc_spat_cool -= dt;
        if (!crab_home || (octopus_idle() && !t->oc_spat_cool)) { if (!crab_home) t->oc_visiting = 0; }
        if (crab_home) {
            const float door = tank_decor_x(t, t->cr_cave), gap = octopus_x() - door, sz = octopus_size();
            const bool on_sand = octopus_idle();            /* (stopped at the door: walking by, before the castle, it is let pass) */
            if (on_sand && fabsf(gap) < OCTO_SPAT_PX + 12.0f * sz && t->oc_spat_cool <= 0 && t->cr_hide <= 0 && t->cr_find <= 0) {
                t->cr_poke = CR_POKE_S; t->cr_show = CR_SHOW_S; t->cr_facing = gap > 0 ? 1 : -1;
                octopus_backoff(gap >= 0 ? 1 : -1, 30.0f + 22.0f * sz); t->oc_visiting = 0;
                t->oc_spat_cool = OCTO_SPAT_COOL_S;
                t->oc_visit_in = tank_randf(t, OCTO_VISIT_LO_S, OCTO_VISIT_HI_S);
            }
            else if (!t->night && octopus_idle()) {
                t->oc_visit_in -= dt;
                if (t->oc_visit_in <= 0) {
                    octopus_goto(door + (gap >= 0 ? 1 : -1) * (OCTO_SPAT_PX - 6.0f + 12.0f * sz)); t->oc_visiting = 1;
                    t->oc_visit_in = tank_randf(t, OCTO_VISIT_LO_S, OCTO_VISIT_HI_S);
                }
            }
        }
    }
    {   const bool cr_out = tank_crit_in(t, SD_ITEM_CRAB) && t->cr_x >= 0 && t->cr_mode != CR_ROOST && t->cr_mode != CR_CLIMB;
        octopus_rival(cr_out && !g_no_apart ? t->cr_x : -1.0f, rivals_gap(), t->oc_visiting); }
    OC_T0(); octopus_tick(dt); OC_T1(0);
    { const int cue = octopus_cue(); if (cue & 1) tank_emit(TEV_CRAB_FIND, -1); if (cue & 2) tank_emit(TEV_CRAB_COIN, -1); }   /* the crab's own sounds */
}

void tank_crab_place(tank_t *t) {
    float x0, x1; tank_veg_bed(t, 0, &x0, &x1, NULL, NULL);       /* out on the open sand right of the reef bed (past the urchin's spot) */
    t->cr_x = clampf(x1 + 70, crab_lo(), crab_hi());
    t->cr_y = 0; t->cr_tilt = 0; t->cr_facing = 1; t->cr_mode = CR_REST; t->cr_mode_s = 0; t->cr_timer = 5; t->cr_to = -1; t->cr_gait = 0;
    t->cr_cave = -1; t->cr_food = -1; t->cr_side = 1; t->cr_climb = 0; t->cr_outing = 0; t->cr_poke = 0; t->cr_glo = t->cr_ghi = 0; t->cr_vclimb = 0; t->cr_vmode = 0; t->cr_foot_tries = 0;
    t->cr_fidget_kind = CR_FID_NONE; t->cr_fidget = 0; t->cr_next_fidget = 2; t->cr_shuffle_to = -1;
    t->cr_taps = 0; t->cr_tap_t = -100; t->cr_scurry = false; t->cr_hide = 0; t->cr_back = 0; t->cr_inn = 0;
    t->cr_startle_cool = 0; t->cr_find = 0; t->cr_find_cool = tank_randf(t, CR_FIND_FIRST_LO_S, CR_FIND_FIRST_HI_S); t->cr_was_night = t->night; t->cr_stood = false;
    t->cr_lane_front = true; t->cr_next_dig = false;
    t->cr_claim = -1; t->cr_shoo = 0; t->cr_meals = 0; t->cr_full = 0;
    tank_floor_stand(t, SD_ITEM_CRAB);
}

void tank_urchin_place(tank_t *t) {
    float x0, x1; tank_veg_bed(t, 0, &x0, &x1, NULL, NULL);       /* on the sand just right of the reef bed */
    t->urchin_x = clampf(x1 + 18, urchin_lo(), urchin_hi());
    t->urchin_front = false;
    t->urchin_bed = t->urchin_frond = -1; t->urchin_chew = 0; t->urchin_appetite = 0;
    t->urchin_to = -1; t->urchin_rest = 20;
    tank_floor_stand(t, SD_ITEM_URCHIN);
}
/* ON ITS LANE'S LINE AT ONCE (audit 0.4.3 r3, R3-L26): a floor critter set down - bought, loaded, put back from the shelf - stands on
   the line its lane's ease would bring it to, so nothing sinks or hops after it appears (the crab sank 7 px after every load; put back,
   the snail hopped 4.6 px up and down, the urchin rose 6). Call it after its x (and lane) are set; on the glass the snail is left be */
void tank_floor_stand(tank_t *t, uint32_t bit) {
    switch (bit) {
    case SD_ITEM_SNAIL:
        if (t->snail_x < 0 || t->snail_cell >= 0 || t->snail_y < SNAIL_FLOOR_Y - 1) return;
        t->snail_dy = t->snail_front ? front_drop(t->snail_x, 17.0f, SNAIL_FLOOR_Y + SNAIL_SOLE_DY_T) : 0;
        { float y = SNAIL_FLOOR_Y; snail_clamp(&t->snail_x, &y, SNAIL_FLOOR_Y); t->snail_y = y + t->snail_dy; }   /* (as the floor walk keeps it) */
        break;
    case SD_ITEM_CRAB:
        if (t->cr_x < 0 || t->cr_mode == CR_CLIMB) return;
        t->cr_y = crab_floor_to(t);
        break;
    case SD_ITEM_URCHIN:
        if (t->urchin_x < 0) return;
        t->urchin_dy = t->urchin_front ? front_drop(t->urchin_x, URCHIN_HALF_W, URCHIN_FLOOR_Y + UR_BASE_T) : 0;
        break;
    default: break;
    }
}
/* ---- the seahorse (0.3.6, SD_ITEM_SEAHORSE; tank.h has the story) ----
 * Three things it does. PERCH: its tail round an ANCHOR (tank.h: a blade, a
 * post on a decoration, or the sand) for a while, then it lets go and DRIFTs
 * to another at SH_DRIFT_PX_S - upright, slow, its dorsal fin doing the work.
 * A finger resting on the glass (the settled hold the fish answer,
 * HOLD_ATTRACT_S) makes it let go at once and swim to the finger's edge at
 * SH_SWIM_PX_S (the one hurry it has); within SH_AT_PX of the spot it is
 * HITCHED - a hitch counts once per hold, and every fish earns trust at
 * SEAHORSE_TRUST_X the base rate until the finger lifts. It lingers
 * SH_LINGER_S where the finger was, then drifts home. An anchor that goes
 * (a blade cut under SH_MIN_H, a piece moved or sold) drops it; it looks
 * again after a moment. In the dark it stays where it is. */
#define SH_DRIFT_PX_S   18.0f
#define SH_SWIM_PX_S    42.0f
#define SH_AT_PX        2.5f
#define SH_STAY_MIN     45.0f     /* on a blade (Strato 10-15: "move from spot to spot, blade to blade") */
#define SH_STAY_MAX     140.0f
#define SH_POST_STAY_MIN 60.0f    /* on a decoration */
#define SH_POST_STAY_MAX 180.0f
#define SH_TREE_P       0.4f      /* the tree's star taken this share of the picks it is free for (sh_pick: ~2 holds in 7) */
#define SH_SAND_STAY_MIN 50.0f    /* resting on the bottom, before it lifts off to look again */
#define SH_SAND_STAY_MAX 110.0f
#define SH_LINGER_S     3.0f
/* the water (Strato 10-15: "it moves to a new location and stops abruptly
 * with no easing ... it should continue to slightly drift the direction it
 * was moving due to momentum"): it swims by velocity. The fin's thrust pulls
 * the velocity toward what it wants (a cruise toward the spot, easing off
 * inside SH_EASE_PX of it) with a lag of ~SH_LAG_S, so it builds speed,
 * coasts past a stop and settles. */
#define SH_LAG_S        0.55f
#define SH_EASE_PX      34.0f
#define SH_TAP_RADIUS   26.0f
#define SH_SAND_Y       (TANK_BOT - 21.0f)   /* the coil's centre resting on the floor */
#define SH_GRIP_SWORD   0.72f                /* a sword leaf is gripped higher, where it is narrow */
typedef struct { uint8_t kind, front; int8_t bed, frond, item; float x, y, hw; } sh_cand_t;
/* THE POSTS' ROOM (0.4.4, the review of the topper: the tree's post was the 13th in a list every caller cut at 12 - dropped with the
   castle at its third stage, a grown coral, the cluster and the volcano in): every list sh_posts fills is SH_POSTS_MAX long, and the
   most it can hold - each piece's most posts, summed - must fit with room to spare. A new post: its piece's count here too */
#define SH_POSTS_MAX   16
#define SH_POSTS_WORST (4 /* the castle, stage 3 */ + 2 /* the coral, grown */ + 3 /* the cluster */ + 3 /* the volcano */ + 1 /* the tree */)
_Static_assert(SH_POSTS_WORST <= SH_POSTS_MAX, "the seahorse's posts outgrow SH_POSTS_MAX");
/* a frond it may hold: any frond tall enough. Its LANE comes from where the
 * frond is drawn: a grass bed is woven (even fronds behind the fish, odd in
 * front), the sword plant by its depth (BEHIND: all behind; AMONG: woven;
 * IN FRONT: all in front) */
static bool sh_frond_ok(const tank_t *t, int b, int i) {
    if (b < 0 || b >= tank_veg_beds(t)) return false;
    float bx0; int n; veg_bed_base(t, b, &bx0, &n);
    return i >= 0 && i < n && t->veg_h[b][i] >= SH_MIN_H;
}
/* SWIM DEPTH (0.3.9.4): is a box clear of every bed of grass / every piece? (an animal's depth changes only there: nothing pops
   through a frond or a piece). The pieces by their footprint and height (render.c's sprites) */
static bool box_clear_beds(const tank_t *t, float x0, float x1, float y1) {
    for (int b = 0; b < tank_veg_beds(t); b++) {
        if (t->veg_growth[b] < VEG_BARE) continue;
        float bx0, bx1, top; int n; tank_veg_bed(t, b, &bx0, &bx1, &top, &n);
        if (x1 > bx0 - 8 && x0 < bx1 + 8 && y1 > top) return false;
    }
    return true;
}
#define PIECE_BOX_H(t, item, h) ((item) == 2 ? (int)tank_piece_height(t, 2) + 18 : (h))   /* (the castle by its stage, 0.4.3: 164 from stage 2, as ever; the starter's 95) */
static bool box_clear_pieces(const tank_t *t, float x0, float x1, float y1) {
    static const int P[6] = { 2, 3, 4, 8, 9, 12 }, H[6] = { 164, 92, 120, 82, 208, 92 };   /* the castle, coral, reef cluster, pumpkin, volcano, tree */
    for (int k = 0; k < 6; k++) {
        if (!tank_decor_in(t, P[k])) continue;
        float cx = tank_decor_x(t, P[k]), hw = tank_piece_half_w(t, P[k]) + 4;
        if (x1 > cx - hw && x0 < cx + hw && y1 > TANK_BOT - 16 - PIECE_BOX_H(t, P[k], H[k])) return false;
    }
    return true;
}
/* ... and a change of an animal's depths (g0, p0 -> g1, p1) over the pieces: taken only where every piece the box meets stays
   before it or behind it as it was (0.3.9.7, a #help thread: "they choose to be on a layer behind the volcano while they're
   in front of the volcano. So they just poof disappear" - the grass depth waited for the beds but not for the pieces, and
   behind or through the grass is behind a piece IN FRONT, behind it is behind a piece BEHIND) */
static bool g_dbg_depth_pop_old;                     /* (tests: the 0.3.9.6 rule - the grass depth blind to the pieces) */
void tank_debug_depth_pop_old(bool on) { g_dbg_depth_pop_old = on; }
static bool pieces_keep(const tank_t *t, float x0, float x1, float y1, int g0, int p0, int g1, int p1) {
    if (g_dbg_depth_pop_old) return g0 != g1 || box_clear_pieces(t, x0, x1, y1);
    static const int P[6] = { 2, 3, 4, 8, 9, 12 }, H[6] = { 164, 92, 120, 82, 208, 92 };   /* (as box_clear_pieces) */
    for (int k = 0; k < 6; k++) {
        if (!tank_decor_in(t, P[k])) continue;
        float cx = tank_decor_x(t, P[k]), hw = tank_piece_half_w(t, P[k]) + 4;
        if (!(x1 > cx - hw && x0 < cx + hw && y1 > TANK_BOT - 16 - PIECE_BOX_H(t, P[k], H[k]))) continue;
        const int z = tank_decor_z(t, P[k]);
        if (depth_piece_cover(z, P[k] == 2, g0, p0) != depth_piece_cover(z, P[k] == 2, g1, p1)) return false;
    }
    return true;
}
/* THE WAY OUT (a held finger's call, Strato 11-01: "the fish would not be able to see my finger through the volcano"): an
   animal hidden by the pieces its box meets swims out round them before it comes to the front - never a pop through a piece */
static bool g_dbg_hold_emerge_off;                  /* (tests: 0.4's finger before the call - the depth its goal's, no way out) */
void tank_debug_hold_emerge_off(bool on) { g_dbg_hold_emerge_off = on; }
#define EXIT_N 6
static const int EXIT_P[EXIT_N] = { 2, 3, 4, 8, 9, 12 }, EXIT_H[EXIT_N] = { 164, 92, 120, 82, 208, 92 };   /* (as box_clear_pieces) */
/* ... the way round: the pieces that would hide a box (x - hw .. x + hw, down to y + hh) and meet it, as one block - out to the
   nearest of its left side, its right side and over its top, the shortest way on to wx, wy */
static bool exit_box_meets(const tank_t *t, int k, float x, float y, float hw, float hh) {
    const float cx = tank_decor_x(t, EXIT_P[k]), phw = tank_piece_half_w(t, EXIT_P[k]) + 4, ptop = TANK_BOT - 16 - PIECE_BOX_H(t, EXIT_P[k], EXIT_H[k]);
    return x + hw > cx - phw && x - hw < cx + phw && y + hh > ptop;
}
static bool g_dbg_exit_old;                          /* (tests: 0.4.3's way out - the block only the pieces the box meets now) */
void tank_debug_exit_old(bool on) { g_dbg_exit_old = on; }
static bool exit_round(const tank_t *t, float x, float y, float hw, float hh, const bool hides[EXIT_N], float wx, float wy, float *ex, float *ey) {
    const float M = 8;                               /* (a little past the edge: the box then clears at once) */
    bool in[EXIT_N];
    for (int k = 0; k < EXIT_N; k++) in[k] = hides[k] && tank_decor_in(t, EXIT_P[k]) && exit_box_meets(t, k, x, y, hw, hh);
    /* ... THE BLOCK GROWS (0.4.4, a #help thread 11-29, "Seahorse gets stuck"): two pieces closer than the box is wide, and out
       past one's edge its box met the other - the next frame's way out was back past the first, and it hung between them for
       good, turning left, right. Now a piece the box would meet at a way out joins the block, until every way out is clear of
       every piece that hides it. The block only grows, and there are six pieces: it ends in at most six rounds */
    float x0, x1, top;
    for (int r = 0; ; r++) {
        x0 = 1e9f; x1 = -1e9f; top = 1e9f;
        for (int k = 0; k < EXIT_N; k++) {
            if (!in[k]) continue;
            const float cx = tank_decor_x(t, EXIT_P[k]), phw = tank_piece_half_w(t, EXIT_P[k]) + 4, ptop = TANK_BOT - 16 - PIECE_BOX_H(t, EXIT_P[k], EXIT_H[k]);
            if (cx - phw < x0) x0 = cx - phw;
            if (cx + phw > x1) x1 = cx + phw;
            if (ptop < top) top = ptop;
        }
        if (x1 < x0 || g_dbg_exit_old || r >= EXIT_N) break;
        bool grew = false;
        for (int k = 0; k < EXIT_N; k++) {
            if (in[k] || !hides[k] || !tank_decor_in(t, EXIT_P[k])) continue;
            if (exit_box_meets(t, k, x0 - hw - M, y, hw, hh) || exit_box_meets(t, k, x1 + hw + M, y, hw, hh) || exit_box_meets(t, k, x, top - hh - M, hw, hh))
                { in[k] = true; grew = true; }
        }
        if (!grew) break;
    }
    if (x1 < x0) return false;
    float cand[3][2] = { { x0 - hw - M, y }, { x1 + hw + M, y }, { x, top - hh - M } };
    bool ok[3] = { cand[0][0] >= TANK_FX0 + hw, cand[1][0] <= TANK_FX1 - hw, cand[2][1] >= 24 };
    int best = -1; float bd = 1e9f;
    for (int c = 0; c < 3; c++) {
        if (!ok[c]) continue;
        const float d = tank_dist(x, y, cand[c][0], cand[c][1]) + tank_dist(cand[c][0], cand[c][1], wx, wy);
        if (d < bd) { bd = d; best = c; }
    }
    if (best < 0) return false;
    *ex = cand[best][0]; *ey = cand[best][1];
    return true;
}
static bool piece_exit(const tank_t *t, const fish_t *f, float wx, float wy, float *ex, float *ey) {   /* (a fish: what its depths put in front of it) */
    if (g_dbg_hold_emerge_off) return false;
    bool hides[EXIT_N];
    for (int k = 0; k < EXIT_N; k++) hides[k] = depth_piece_cover(tank_decor_z(t, EXIT_P[k]), EXIT_P[k] == 2, f->gdepth, f->pdepth) > 0;
    return exit_round(t, f->x, f->y, 34 * f->size + 6, 26 * f->size + 6, hides, wx, wy, ex, ey);
}
/* ... and a roll of its own (a hash, as the lanes': the tank's random stream untouched) */
static float depth_hash(const tank_t *t, float x, float y, uint32_t salt) {
    uint32_t h = ((uint32_t)(uint64_t)(t->clock * 997.0) ^ (uint32_t)(x * 31.0f) * 2654435761u ^ (uint32_t)(y * 17.0f) * 40503u ^ salt) * 2654435761u;
    return ((h >> 12) & 0xffff) / 65536.0f;
}
static bool sh_frond_front(const tank_t *t, int b, int i) { (void)i; return tank_bed_z(t, b) == DECOR_Z_FRONT; }
/* the coil's spot on a blade: the spine's x (no sway: the renderer adds it)
 * and part of the way up the blade from the root line */
static void sh_grip(const tank_t *t, int b, int i, float *x, float *y) {
    int segs = tank_veg_frond(t, b, i, x);
    float frac = tank_veg_kind(t, b) == VEG_KIND_SWORD ? SH_GRIP_SWORD : SH_GRIP_FRAC;
    *y = TANK_BOT - 16 - segs * frac * VEG_SEG_PX;
}
/* the POSTS: solid parts of the decorations, at any depth - a piece IN FRONT
 * puts it in its front lane. Offsets from each piece's centre on its floor
 * line, hand-placed on the geometry in render.c. */
static int sh_posts(const tank_t *t, sh_cand_t *out, int max) {
    int n = 0;
    #define POST(it, fr, px, py, phw) do { if (n < max) { out[n].kind = SH_ANCHOR_POST; out[n].front = (fr); out[n].bed = out[n].frond = -1; out[n].item = (it); out[n].x = (px); out[n].y = (py); out[n].hw = (phw); n++; } } while (0)
    if (tank_decor_in(t, 2)) {                                                           /* the towers (castle_front_row / draw_castle): the coil round
                                                                                          * each CONE just under its peak (Strato 10-15: on the tower's
                                                                                          * body it blended with the stone - "curled around the peak"),
                                                                                          * so the body stands over the roofline in open water; the
                                                                                          * crenellated tower at its merlons */
        float cx = tank_decor_x(t, 2), fy = tank_decor_fy(t, 2); bool fr = tank_decor_z(t, 2) == DECOR_Z_FRONT;   /* fy: its depth's floor line (0.3.9) */
        const int st = tank_castle_stage(t);                                             /* (0.4.3: the towers this stage has) */
        if (st >= 2) {
        POST(2, fr, cx + 39, fy - 128, 5);                                               /* the rear tower's cone (peak fy - 142): behind the wall at
                                                                                          * EITHER depth - in the castle's lane, its front row put back over
                                                                                          * it (THE PIECE'S STACK, sh_orow; 0.3.9.6 kept it in the back
                                                                                          * lane, under every piece IN FRONT) */
        POST(2, fr, cx - 48, fy - 96, 5);                                                /* the left tower's cone (peak fy - 108) */
        }
        if (st >= 3) {
        POST(2, fr, cx - 73, fy - 60, 5);                                                /* the far-left cone (peak fy - 72) */
        POST(2, fr, cx + 71, fy - 64, 10);                                               /* the far-right tower: its merlons (top fy - 70) */
        }
        if (st == 1) {                                                                   /* the starter: a turret either side of the gate, at its merlons */
        POST(2, fr, cx - 47, fy - 64, 10);
        POST(2, fr, cx + 47, fy - 64, 10);
        }
    }
    if (tank_decor_in(t, 3)) {                                                           /* the trunk (CORAL_SEGS, 2 px cells, y scale 0.88) */
        float cx = tank_decor_x(t, 3), fy = tank_decor_fy(t, 3) + 6, g = tank_coral_growth(t); bool fr = tank_decor_z(t, 3) != DECOR_Z_BACK;   /* (+6: the sprite's bottom sits 6 px under the line) */
        POST(3, fr, cx + 1, fy - 18, 6);
        if (g >= 0.6f) POST(3, fr, cx + 3, fy - 47, 5);
    }
    if (tank_decor_in(t, 4)) {                                                           /* the tube sponges (CL_TUBES, 2 px cells about x 36) */
        float cx = tank_decor_x(t, 4), fy = tank_decor_fy(t, 4) + 6; bool fr = tank_decor_z(t, 4) != DECOR_Z_BACK;
        float g = t->cluster_growth <= 0 ? 1 : t->cluster_growth > 1 ? 1 : t->cluster_growth;
        float sz = CLUSTER_SIZE_MIN + (1.0f - CLUSTER_SIZE_MIN) * g;
        POST(4, fr, cx + 33 * sz, fy - 40 * sz, 11 * sz); POST(4, fr, cx + 52 * sz, fy - 32 * sz, 10 * sz); POST(4, fr, cx + 17 * sz, fy - 27 * sz, 9 * sz);
    }
    if (tank_decor_in(t, 9)) {                                                           /* the volcano (0.3.9; render.c vo_build, 2 px cells from its
                                                                                          * floor line): the far rim of the crater - it perches over the
                                                                                          * lava, the bubbles climbing past it -, the left shoulder's ledge
                                                                                          * (the body in open water beside the flank), and the crown of the
                                                                                          * cave's arch (the body against the dark mouth) */
        float cx = tank_decor_x(t, 9), fy = tank_decor_fy(t, 9); bool fr = tank_decor_z(t, 9) == DECOR_Z_FRONT;
        POST(9, fr, cx + 8, fy - 196, 6);                                                /* the far rim (the cone's top row fy - 200) */
        POST(9, fr, cx - 78, fy - 66, 6);                                                /* the left shoulder */
        POST(9, fr, cx, fy - 58, 8);                                                     /* the cave's crown (the vault's top fy - 58) */
    }
    if (tank_decor_in(t, 12)) {                                                          /* THE FESTIVE TREE (0.4.4, Strato 11-29: "just one anchor point,
                                                                                          * around the base of the star so the seahorse can act as the
                                                                                          * 'topper' of the tree"): the coil round the top tier's tip just
                                                                                          * under the star (render.c: 2 px cells from its floor line, the
                                                                                          * star's centre on the trunk's column 38.6 cells up, radius 5.8;
                                                                                          * the tier's apex 35.6), the body standing over it as the castle's
                                                                                          * cones have it. The lights are drawn before the seahorse in both
                                                                                          * lanes (render_tank: the pieces' overlays, then the animals) */
        float cx = tank_decor_x(t, 12), fy = tank_decor_fy(t, 12); bool fr = tank_decor_z(t, 12) == DECOR_Z_FRONT;
        POST(12, fr, cx, fy - TREE_POST_DY, 4);
    }
    #undef POST
    return n;
}
/* is what it holds still there? (a piece or plant the keeper moved to another
 * depth under it keeps it: it goes with it to that lane) */
static bool sh_hold_ok(tank_t *t) {
    if (t->sh_akind == SH_ANCHOR_BLADE) {
        if (!sh_frond_ok(t, t->sh_bed, t->sh_frond)) return false;
        t->sh_front_want = sh_frond_front(t, t->sh_bed, t->sh_frond);   /* (the keeper moved its plant: coiled on it, it goes with it at once;
                                                                       on its way, as THE LANE allows - seahorse_depth) */
        if (t->sh_mode == SH_PERCH) t->sh_front = t->sh_front_want;
        return true;
    }
    if (t->sh_akind == SH_ANCHOR_POST) {
        sh_cand_t c[SH_POSTS_MAX]; int n = sh_posts(t, c, SH_POSTS_MAX);
        for (int i = 0; i < n; i++)
            if (c[i].item == t->sh_aitem && fabsf(c[i].x - t->sh_ax) < 0.01f && fabsf(c[i].y - t->sh_ay) < 0.01f) { t->sh_front_want = c[i].front != 0; if (t->sh_mode == SH_PERCH) t->sh_front = t->sh_front_want; return true; }
        return false;
    }
    return t->sh_akind == SH_ANCHOR_SAND;
}
static void sh_take(tank_t *t, const sh_cand_t *c) {
    t->sh_akind = c->kind; t->sh_bed = c->bed; t->sh_frond = c->frond; t->sh_aitem = c->item;
    t->sh_ax = c->x; t->sh_ay = c->y; t->sh_ahw = c->hw;
    t->sh_aref = c->kind == SH_ANCHOR_POST ? tank_decor_x(t, c->item) : 0;
    t->sh_front_want = c->front != 0;                                      /* its lane for this hold: taken up clear of the pieces, or as it
                                                                              settles (seahorse_depth) - not mid-hold, never through a piece */
    t->sh_tx = c->x; t->sh_ty = c->y;
    t->sh_gdepth_want = c->kind == SH_ANCHOR_BLADE ? FISH_DEPTH_THROUGH : FISH_DEPTH_FRONT;   /* SWIM DEPTH: coiled on a blade, through the grass */
}
/* an anchor to hold, from here: the NEAREST wins, a blade before a post (and
 * a taller blade a little sooner), with a little chance in it, so it hops
 * blade to blade through a bed and crosses to the next now and then (Strato
 * 10-15: after a cut "it shouldn't be out in open water for very long").
 * The sand only when there is nothing else. Never the one it is on. */
static bool g_sh_placing;                                                 /* (tank_seahorse_place: sh_pick's topper draw sits a placement out) */
#ifndef ESP_PLATFORM
static long g_sh_tree_draws;                                             /* (the sim: how often sh_pick drew for the tree - --selftest-tree K) */
long tank_debug_sh_tree_draws(void) { return g_sh_tree_draws; }
#endif
static bool sh_pick(tank_t *t, float from_x, float from_y) {
    sh_cand_t best = { 0, 0, -1, -1, -1, 0, 0, 0 }; bool have = false; float bs = 0;
    for (int b = 0; b < tank_veg_beds(t); b++) {
        float bx0; int n; veg_bed_base(t, b, &bx0, &n);
        for (int i = 0; i < n; i++) {
            if (!sh_frond_ok(t, b, i) || (t->sh_akind == SH_ANCHOR_BLADE && b == t->sh_bed && i == t->sh_frond)) continue;
            sh_cand_t c = { SH_ANCHOR_BLADE, sh_frond_front(t, b, i), (int8_t)b, (int8_t)i, -1, 0, 0, 1.5f };
            sh_grip(t, b, i, &c.x, &c.y);
            float score = -tank_dist(c.x, c.y, from_x, from_y) + 60 + (t->veg_h[b][i] - SH_MIN_H) * 90 + tank_randf(t, 0, 30) - (c.front != t->sh_front ? 15 : 0);
            if (!have || score > bs) { bs = score; best = c; have = true; }
        }
    }
    sh_cand_t posts[SH_POSTS_MAX]; int np = sh_posts(t, posts, SH_POSTS_MAX);
    for (int i = 0; i < np; i++) {
        if (t->sh_akind == SH_ANCHOR_POST && fabsf(posts[i].x - t->sh_ax) < 0.01f && fabsf(posts[i].y - t->sh_ay) < 0.01f) continue;
        float score = -tank_dist(posts[i].x, posts[i].y, from_x, from_y) + tank_randf(t, 0, 30) - (posts[i].front != t->sh_front ? 15 : 0);   /* a lane change a little later */
        if (!have || score > bs) { bs = score; best = posts[i]; have = true; }
    }
    for (int i = 0; i < np; i++) {                                         /* THE TOPPER (0.4.4 audit SH-1): a blade always outscores a post, and
                                                                              the tree's spot sits in the grass - it never took the star. So a
                                                                              tree's star is taken SH_TREE_P of the times it is free to be (never
                                                                              twice running: the hold it is on is never picked), whatever won:
                                                                              ~2 holds in 7 on the star. No tree, no draw: a tank without one
                                                                              picks exactly as before */
        if (posts[i].item != 12 || (t->sh_akind == SH_ANCHOR_POST && t->sh_aitem == 12) || g_sh_placing) continue;   /* (a placement - a load,
                                                                              the shelf - keeps the old rule: back where the scoring puts it) */
#ifndef ESP_PLATFORM
        g_sh_tree_draws++;
#endif
        if (tank_randf(t, 0, 1) < SH_TREE_P) { best = posts[i]; have = true; }
        break;
    }
    if (!have) {                                                           /* nothing: a spot on the sand near here */
        best.kind = SH_ANCHOR_SAND; best.front = t->sh_front; best.bed = best.frond = -1; best.item = -1;   /* the sand in the lane it is in */
#ifdef TANK_P4
        float off = tank_randf(t, -40, 40); off += off < 0 ? -20 : 20;   /* (the big screens) 20..60 px either way, and past the end of the floor
                                                                            the other way: a look that drew ~0 (or clamped at the wall) landed
                                                                            where it already sat and never lifted (the Tab5's selftest, 10-21) */
        if (from_x + off < TANK_FX0 + 40 || from_x + off > TANK_FX1 - 40) off = -off;
        best.x = clampf(from_x + off, TANK_FX0 + 40, TANK_FX1 - 40); best.y = SH_SAND_Y; best.hw = 0;
#else
        best.x = clampf(from_x + tank_randf(t, -60, 60), TANK_FX0 + 40, TANK_FX1 - 40); best.y = SH_SAND_Y; best.hw = 0;
#endif
    }
    sh_take(t, &best);
    return true;
}
/* anything to hold at all (a blade tall enough, a post on a piece behind)? */
static bool sh_any_hold(const tank_t *t) {
    sh_cand_t c[SH_POSTS_MAX];
    if (sh_posts(t, c, SH_POSTS_MAX) > 0) return true;
    for (int b = 0; b < tank_veg_beds(t); b++) {
        float bx0; int n; veg_bed_base(t, b, &bx0, &n);
        for (int i = 0; i < n; i++) if (sh_frond_ok(t, b, i)) return true;
    }
    return false;
}
/* a hold other than the one it has? (its stay over, with nowhere else to go
 * it keeps the one it has rather than dropping to the sand and climbing back) */
static bool sh_another_hold(const tank_t *t) {
    sh_cand_t c[SH_POSTS_MAX]; int n = sh_posts(t, c, SH_POSTS_MAX);
    for (int i = 0; i < n; i++)
        if (!(t->sh_akind == SH_ANCHOR_POST && fabsf(c[i].x - t->sh_ax) < 0.01f && fabsf(c[i].y - t->sh_ay) < 0.01f)) return true;
    for (int b = 0; b < tank_veg_beds(t); b++) {
        float bx0; int nn; veg_bed_base(t, b, &bx0, &nn);
        for (int i = 0; i < nn; i++)
            if (sh_frond_ok(t, b, i) && !(t->sh_akind == SH_ANCHOR_BLADE && b == t->sh_bed && i == t->sh_frond)) return true;
    }
    return false;
}
static float sh_stay_for(tank_t *t) {
    return t->sh_akind == SH_ANCHOR_BLADE ? tank_randf(t, SH_STAY_MIN, SH_STAY_MAX)
         : t->sh_akind == SH_ANCHOR_POST  ? tank_randf(t, SH_POST_STAY_MIN, SH_POST_STAY_MAX)
         : tank_randf(t, SH_SAND_STAY_MIN, SH_SAND_STAY_MAX);
}
void tank_seahorse_place(tank_t *t) {
    float x0, x1; tank_veg_bed(t, 0, &x0, &x1, NULL, NULL);
    t->sh_x = clampf(x1 + 30, TANK_FX0 + 30, TANK_FX1 - 30); t->sh_y = TANK_BOT - 110;
    t->sh_akind = SH_ANCHOR_NONE; t->sh_bed = t->sh_frond = -1; t->sh_aitem = -1; t->sh_mode = SH_DRIFT; t->sh_facing = 1;
    t->sh_hitched = t->sh_credited = false; t->sh_stay = 0; t->sh_vx = t->sh_vy = 0;
    t->sh_pose = SH_POSE_BLADE; t->sh_land = 0;
    g_sh_placing = true; sh_pick(t, t->sh_x, t->sh_y); g_sh_placing = false;
    t->sh_x = t->sh_tx; t->sh_y = t->sh_ty; t->sh_mode = SH_PERCH; t->sh_stay = sh_stay_for(t); t->sh_land = SH_LAND_S;
    t->sh_front = t->sh_front_want;                                /* (set down on its hold: its lane at once) */
    t->sh_obed = t->sh_akind == SH_ANCHOR_BLADE ? t->sh_bed : -1;   /* (placed on it: in its stack from the start) */
}
bool tank_seahorse_hold(tank_t *t, int b, int i) {
    if (!sh_frond_ok(t, b, i)) return false;
    sh_cand_t c = { SH_ANCHOR_BLADE, sh_frond_front(t, b, i), (int8_t)b, (int8_t)i, -1, 0, 0, 1.5f };
    sh_grip(t, b, i, &c.x, &c.y);
    sh_take(t, &c);
    t->sh_x = c.x; t->sh_y = c.y; t->sh_vx = t->sh_vy = 0; t->sh_hitched = false;
    t->sh_mode = SH_PERCH; t->sh_stay = sh_stay_for(t); t->sh_pose = SH_POSE_BLADE; t->sh_land = SH_LAND_S;
    t->sh_gdepth = t->sh_gdepth_want; t->sh_obed = (int8_t)b; t->sh_front = t->sh_front_want;
    return true;
}
bool tank_seahorse_post(tank_t *t, int item, int n) {
    sh_cand_t c[SH_POSTS_MAX]; int m = sh_posts(t, c, SH_POSTS_MAX), k = -1;
    for (int i = 0; i < m; i++) if (c[i].item == item && n-- == 0) { k = i; break; }
    if (k < 0) return false;
    sh_take(t, &c[k]);
    t->sh_x = c[k].x; t->sh_y = c[k].y; t->sh_vx = t->sh_vy = 0; t->sh_hitched = false;
    t->sh_mode = SH_PERCH; t->sh_stay = sh_stay_for(t); t->sh_pose = SH_POSE_BLADE; t->sh_land = SH_LAND_S;
    t->sh_gdepth = t->sh_gdepth_want; t->sh_front = t->sh_front_want; t->sh_obed = -1;
    t->sh_opost = (int8_t)item; t->sh_orow = item == 2 && fabsf(c[k].x - (tank_decor_x(t, 2) + 39)) < 1.0f;
    return true;
}
const char *tank_seahorse_holding(const tank_t *t) {
    if (t->sh_akind == SH_ANCHOR_BLADE) return t->sh_bed >= 0 && tank_veg_kind(t, t->sh_bed) == VEG_KIND_SWORD ? "A LEAF" : "A BLADE";
    if (t->sh_akind == SH_ANCHOR_POST) return t->sh_aitem == 2 ? "THE CASTLE" : t->sh_aitem == 3 ? "THE CORAL" : t->sh_aitem == 9 ? "THE VOLCANO" : t->sh_aitem == 12 ? "THE TREE" : "THE REEF";
    return "THE SAND";
}
bool tank_seahorse_hit(const tank_t *t, float x, float y) {
    if (!tank_crit_in(t, SD_ITEM_SEAHORSE) || t->sh_x < 0) return false;
    return tank_dist(t->sh_x + 4 * t->sh_facing, t->sh_y - SH_BODY_UP, x, y) <= SH_TAP_RADIUS;
}
float tank_seahorse_days(const tank_t *t) { return (float)(t->sh_s / 86400.0); }
/* the finger's edge: SH_HITCH_OFF px from the hold toward the middle of the
 * glass, kept inside the water */
static void sh_finger_spot(const tank_t *t, float *x, float *y) {
    float mid = (TANK_FX0 + TANK_FX1) * 0.5f;
    float dir = t->hold_x < mid ? 1.0f : -1.0f;
    *x = clampf(t->hold_x + dir * SH_HITCH_OFF, TANK_FX0 + 24, TANK_FX1 - 24);
    *y = clampf(t->hold_y, 70, TANK_BOT - 60);
}
/* a swim step: thrust toward the spot with the water's lag, coast, settle.
 * Inside SH_AT_PX it is drawn onto the spot (no snap: a pull that closes
 * the last pixels in ~0.4 s); arrived = on it, still. */
#define SH_ON_PX 0.3f
static bool sh_at(const tank_t *t) { return tank_dist(t->sh_x, t->sh_y, t->sh_tx, t->sh_ty) <= SH_ON_PX && t->sh_vx == 0 && t->sh_vy == 0; }
static void sh_move(tank_t *t, float dt, float px_s) {
    float dx = t->sh_tx - t->sh_x, dy = t->sh_ty - t->sh_y, d = sqrtf(dx * dx + dy * dy);
    if (d <= SH_AT_PX) {                                                 /* the last pixels: a pull, the thrust off */
        float k2 = 1 - expf(-dt * 9.0f);
        t->sh_x += dx * k2; t->sh_y += dy * k2; t->sh_vx *= 1 - k2; t->sh_vy *= 1 - k2;
        if (d < SH_ON_PX) { t->sh_x = t->sh_tx; t->sh_y = t->sh_ty; t->sh_vx = t->sh_vy = 0; }
        return;
    }
    float want = d < SH_EASE_PX ? px_s * d / SH_EASE_PX : px_s;          /* ease off into the spot */
    float wx = d > 0.01f ? dx / d * want : 0, wy = d > 0.01f ? dy / d * want : 0;
    float k = 1 - expf(-dt / SH_LAG_S);                                  /* the lag: speed builds and bleeds off */
    t->sh_vx += (wx - t->sh_vx) * k; t->sh_vy += (wy - t->sh_vy) * k;
    t->sh_x += t->sh_vx * dt; t->sh_y += t->sh_vy * dt;
    if (fabsf(t->sh_vx) > 4) t->sh_facing = t->sh_vx > 0 ? 1 : -1;      /* it faces the way it swims */
}
/* the hold's morph clock: up while settled on something, down once it lets go */
static void sh_land_tick(tank_t *t, float dt, bool settled) {
    t->sh_land = settled ? fminf(SH_LAND_S, t->sh_land + dt) : fmaxf(0, t->sh_land - dt);
}
/* it lets go of what it holds and heads for the next anchor */
static void sh_let_go(tank_t *t, float wait) {
    t->sh_mode = SH_DRIFT; t->sh_stay = wait;
    sh_pick(t, t->sh_x, t->sh_y);
}
/* a snack: a pellet within SH_SENSE of its head starts a SNATCH - first a
 * turn if the pellet is on its other side (a beat), then the head and neck
 * jut forward over SH_SNAP_S and the pellet is taken at the furthest point
 * if it is still within reach of the jutted snout (the snout sits ~16 px
 * ahead of the anchor and ~21 up), with the fish's eat cue. It never swims
 * for one. */
float tank_seahorse_jut(const tank_t *t) {
    if (t->sh_snap < 0) return 0;
    return SH_JUT * sinf(3.14159265f * fminf(1, t->sh_snap / SH_SNAP_S));
}
static void sh_snack(tank_t *t, float dt) {
    if (t->sh_snack_cool > 0) t->sh_snack_cool -= dt;
    if (t->sh_snap >= 0) {                                             /* a snatch under way */
        t->sh_snap += dt;
        if (t->sh_snap_food >= 0 && t->sh_snap >= SH_SNAP_AT) {        /* the head at its furthest: the bite */
            food_t *p = &t->food[t->sh_snap_food];
            float mx = t->sh_x + (16.0f + SH_JUT) * t->sh_facing, my = t->sh_y - 21.0f;
            if (p->alive && tank_dist(mx, my, p->x, p->y) <= SH_REACH + 3) {
                p->alive = false;                                      /* snapped: no fish meal, no shrimp pellet */
                t->sh_eaten++;
                if (t->sh_snack_cool <= 0) { t->sh_snack_pay++; t->sh_snack_cool = SH_SNACK_COOL_S; }
                for (int k = 0; k < MAX_BUBBLE; k++) {                 /* a bubble from the snout */
                    if (t->bubble[k].column) continue;
                    t->bubble[k].x = mx; t->bubble[k].y = my - 2;
                    break;
                }
                tank_emit(TEV_EAT, -1);                                /* the fish's eat cue, at the plain pitch */
            }
            t->sh_snap_food = -1;
        }
        if (t->sh_snap >= SH_SNAP_S) { t->sh_snap = -1; t->sh_turn = SH_SNAP_REST; }   /* back; a rest before the next */
        return;
    }
    if (t->sh_turn > 0) { t->sh_turn -= dt; if (t->sh_turn > 0) return; }
    float hx = t->sh_x + 6.0f * t->sh_facing, hy = t->sh_y - 24.0f;    /* the head's centre */
    for (int i = 0; i < MAX_FOOD; i++) {
        if (!t->food[i].alive || tank_dist(hx, hy, t->food[i].x, t->food[i].y) > SH_SENSE) continue;
        int side = t->food[i].x > t->sh_x + 2 ? 1 : t->food[i].x < t->sh_x - 2 ? -1 : t->sh_facing;
        /* a snatch only for a pellet the jutted snout will reach: one neck
         * movement per pellet taken, never a jut at a cluster drifting past.
         * The turn too (0.4.4, Strato: it flipped "only if there are food pellets falling near the seahorse, a pellet on either
         * side"): it turned to a pellet first and looked at its reach after, so a pellet on each side, both sensed and neither in
         * reach, turned it back and forth every SH_TURN_S. Now the reach is the snout's on that side, before any turn */
        float mx = t->sh_x + (16.0f + SH_JUT) * side, my = t->sh_y - 21.0f;
        if (tank_dist(mx, my, t->food[i].x, t->food[i].y) > SH_REACH + 1) continue;
        if (side != t->sh_facing) { t->sh_facing = (int8_t)side; t->sh_turn = SH_TURN_S; return; }   /* it turns to it first */
        t->sh_snap = 0; t->sh_snap_food = (int8_t)i;
        return;
    }
}
static void seahorse_depth(tank_t *t) {             /* SWIM DEPTH: drifting, its own roll (once a drift); its depth taken up clear of every bed */
    if (t->sh_mode == SH_DRIFT && !t->sh_drift_rolled) {
        float r = depth_hash(t, t->sh_x, t->sh_y, 0x5e4u);
        t->sh_gdepth_want = r < 0.2f ? FISH_DEPTH_BEHIND : r < 0.5f ? FISH_DEPTH_THROUGH : FISH_DEPTH_FRONT;
    }
    t->sh_drift_rolled = t->sh_mode == SH_DRIFT;
    const bool call = t->sh_mode == SH_HITCH && !g_dbg_hold_emerge_off;   /* a held finger's call: in sight - the front lane, in front of
                                                                      the grass (through the seagrass if it must), never through a piece */
    const uint8_t gw = call ? FISH_DEPTH_FRONT : t->sh_gdepth_want;
    if (t->sh_gdepth != gw && (call || box_clear_beds(t, t->sh_x - 20, t->sh_x + 20, t->sh_y + 30))) t->sh_gdepth = gw;
    const bool fw = call || t->sh_front_want;      /* THE LANE (0.4): clear of every piece, or as it settles on its hold */
    if (t->sh_front != fw && (t->sh_mode == SH_PERCH || box_clear_pieces(t, t->sh_x - 20, t->sh_x + 20, t->sh_y + 30))) t->sh_front = fw;
    /* THE BED'S STACK (0.3.9.7): heading for a frond, it goes behind what stands before that frond's bed - once clear of every
       piece, so it never pops through one; settled on the frond, at once (it is coiled on it: whatever hides the frond hides it) */
    const int obed = t->sh_akind == SH_ANCHOR_BLADE && t->sh_mode != SH_HITCH ? t->sh_bed : -1;
    if (t->sh_obed != obed && ((t->sh_mode == SH_PERCH && obed >= 0) || box_clear_pieces(t, t->sh_x - 20, t->sh_x + 20, t->sh_y + 30))) t->sh_obed = (int8_t)obed;
    /* THE PIECE'S STACK (0.4): heading for a post, it goes right before that piece - under what stands before it - the same way */
    const int opost = t->sh_akind == SH_ANCHOR_POST && t->sh_mode != SH_HITCH ? t->sh_aitem : -1;
    const bool orow = opost == 2 && fabsf(t->sh_ax - (tank_decor_x(t, 2) + 39)) < 1.0f;   /* (the rear tower: behind the castle's front row) */
    if ((t->sh_opost != opost || t->sh_orow != orow) && ((t->sh_mode == SH_PERCH && opost >= 0) || box_clear_pieces(t, t->sh_x - 20, t->sh_x + 20, t->sh_y + 30)))
        { t->sh_opost = (int8_t)opost; t->sh_orow = orow; }
}
static void seahorse_tick(tank_t *t, float dt) {
    if (!tank_crit_in(t, SD_ITEM_SEAHORSE)) return;
    if (t->sh_x < 0) tank_seahorse_place(t);
    t->sh_s += dt;
    seahorse_depth(t);
    sh_snack(t, dt);                                               /* in the dark too: the fish eat then (0.3.7) */
    bool finger = t->hold_active && t->hold_time >= HOLD_ATTRACT_S;
    if (finger) {                                                  /* the one thing that moves it at once */
        if (t->sh_mode != SH_HITCH) { t->sh_mode = SH_HITCH; t->sh_akind = SH_ANCHOR_NONE; t->sh_bed = t->sh_frond = -1; t->sh_hitched = false; t->sh_credited = false; }
        sh_finger_spot(t, &t->sh_tx, &t->sh_ty);
        bool hides[EXIT_N]; float ex, ey;                                   /* THE WAY OUT: behind a piece (its back lane, or the bed's stack it
                                                                          coiled in), out round it first - it cannot see the finger through it */
        for (int k = 0; k < EXIT_N; k++) hides[k] = t->sh_obed >= 0 || (!t->sh_front && tank_decor_z(t, EXIT_P[k]) == DECOR_Z_FRONT);
        const bool out = !g_dbg_hold_emerge_off && exit_round(t, t->sh_x, t->sh_y, 20, 30, hides, t->sh_tx, t->sh_ty, &ex, &ey);
        if (out) { t->sh_tx = ex; t->sh_ty = ey; }
        sh_move(t, dt, SH_SWIM_PX_S);
        bool at = !out && sh_at(t);                                    /* settled on the spot, not passing through it (nor the way out) */
        if (at && !t->sh_credited) { t->sh_credited = true; t->sh_hitches++; }
        t->sh_hitched = at;
        if (at && t->sh_pose != SH_POSE_GRIP) { t->sh_pose = SH_POSE_GRIP; t->sh_land = 0; }   /* the tail closes on the finger */
        sh_land_tick(t, dt, at);
        t->sh_facing = t->hold_x >= t->sh_x ? 1 : -1;              /* it faces the finger */
        t->sh_stay = SH_LINGER_S;
        return;
    }
    if (t->sh_mode == SH_HITCH) {                                  /* the finger lifted: a moment, then home */
        t->sh_hitched = false; t->sh_credited = false;
        sh_land_tick(t, dt, false);                                    /* it lets go of the finger */
        t->sh_stay -= dt;
        if (t->sh_stay > 0) return;
        sh_let_go(t, 0);
    }
    if (t->sh_mode == SH_PERCH) {
        if (!sh_hold_ok(t)) {                                      /* the scissors took its blade, the piece moved */
            /* a SHORT wait before it looks again: the blade's stay timer used
             * to carry over here and it hung in the water for minutes
             * (Strato 10-15: "it moved a little bit but now it looks frozen") */
            sh_let_go(t, tank_randf(t, 0.4f, 1.2f));
            return;
        }
        if (t->sh_akind == SH_ANCHOR_BLADE) {
            float gx, gy; sh_grip(t, t->sh_bed, t->sh_frond, &gx, &gy);
            if (fabsf(gy - t->sh_ay) > 3.0f || fabsf(gx - t->sh_ax) > 3.0f) {   /* the scissors took the blade down under it: not a teleport to
                                                                                  * the new grip (Strato 10-15, the watch) - it is knocked off, sinks
                                                                                  * a little and swims back to the blade's new grip */
                t->sh_ax = gx; t->sh_ay = gy; t->sh_tx = gx; t->sh_ty = gy;
                t->sh_mode = SH_DRIFT; t->sh_stay = 0; t->sh_vy = 14; t->sh_vx = 0;
                return;
            }
            t->sh_ax = gx; t->sh_ay = gy;                                   /* growth: it rides the blade */
        }
        t->sh_x = t->sh_ax; t->sh_y = t->sh_ay;
        t->sh_vx = t->sh_vy = 0;
        sh_land_tick(t, dt, true);                                     /* the tail closes round the anchor */
        if (t->sh_akind == SH_ANCHOR_SAND) {                           /* resting: a new plant or piece takes it off the bottom at once
                                                                        * (Strato 10-15: "i added a sword plant, i would have expected
                                                                        * the seahorse to move to it right away") */
            t->sh_look -= dt;
            if (t->sh_look <= 0) { t->sh_look = 2.0f; if (sh_any_hold(t)) { sh_let_go(t, 0); return; } }
        }
        /* the dark: it stays on its hold till the light (it rests like the
         * fish). Only this - the night used to stop every move, so a seahorse
         * let off the finger in the dark hung in open water where the finger
         * was until the light came on (Strato 2026-10-18); a trip home, a
         * knock-off and a new plant all still run now. */
        if (t->night) return;
        t->sh_stay -= dt;
        if (t->sh_stay <= 0) {                                     /* off to another (from the sand: a look around) */
            if (t->sh_akind != SH_ANCHOR_SAND && !sh_another_hold(t)) { t->sh_stay = sh_stay_for(t); return; }   /* the only hold there is: it stays */
            sh_let_go(t, 0);
        }
        return;
    }
    /* adrift: on its way to an anchor (a blade, a post, or a spot on the sand) */
    if (t->sh_akind != SH_ANCHOR_NONE && t->sh_akind != SH_ANCHOR_SAND && !sh_hold_ok(t)) sh_pick(t, t->sh_x, t->sh_y);
    if (t->sh_akind == SH_ANCHOR_BLADE) { sh_grip(t, t->sh_bed, t->sh_frond, &t->sh_ax, &t->sh_ay); t->sh_tx = t->sh_ax; t->sh_ty = t->sh_ay; }
    if (t->sh_stay > 0) { t->sh_stay -= dt; sh_land_tick(t, dt, false); return; }   /* the moment after a loss: it hangs, then goes */
    if (t->sh_akind == SH_ANCHOR_SAND && sh_any_hold(t)) sh_pick(t, t->sh_x, t->sh_y);   /* on its way to rest: something better turned up */
    /* OUT ROUND BEFORE ITS STACK CHANGES (0.4, the layer hunt): its lane and its stacks change only clear of every piece - or
       at once as it settles. Heading for a hold whose stack differs, its way inside the pieces, it reached the hold still in
       the old one and changed there: coiled behind the volcano in the sword plant's stack, onto a frond of the next bed, 0 ->
       395 px in one frame. Now it swims out round the pieces first (exit_round, the finger's way out), changes in the clear,
       and goes on */
    float otx = t->sh_tx, oty = t->sh_ty, ex, ey;
    bool round = false;
    if (!(g_dbg_pop_old & POP_OLD_SH) && !box_clear_pieces(t, t->sh_x - 20, t->sh_x + 20, t->sh_y + 30)) {
        const int obed = t->sh_akind == SH_ANCHOR_BLADE ? t->sh_bed : -1, opost = t->sh_akind == SH_ANCHOR_POST ? t->sh_aitem : -1;
        const bool orow = opost == 2 && fabsf(t->sh_ax - (tank_decor_x(t, 2) + 39)) < 1.0f;
        if (t->sh_front != t->sh_front_want || t->sh_obed != obed || t->sh_opost != opost || t->sh_orow != orow) {
            static const bool ALL[EXIT_N] = { true, true, true, true, true, true };
            round = exit_round(t, t->sh_x, t->sh_y, 20, 30, ALL, otx, oty, &ex, &ey);
            if (round) { t->sh_tx = ex; t->sh_ty = ey; }
        }
    }
    sh_move(t, dt, SH_DRIFT_PX_S);
    if (round) { t->sh_tx = otx; t->sh_ty = oty; }
    sh_land_tick(t, dt, false);                                        /* whatever it held, it has let go */
    if (!round && sh_at(t)) {                                                    /* the tail finds the anchor */
        t->sh_mode = SH_PERCH; t->sh_stay = sh_stay_for(t); t->sh_pose = SH_POSE_BLADE; t->sh_land = 0;
    }
}
/* ---- the shrimp school (SD_ITEM_SHRIMP; tank.h has the rules) ----
 * A loose school steering to one goal - a spot at the foot of the grass most
 * of the time, now and then out on the sand or up in open water - each shrimp
 * at its own offset from it, keeping about a body length from its neighbours
 * (Strato: "space them out a bit more so they overlap a tad less"). A pellet
 * resting on the floor becomes the goal and they crowd in to peck it. They
 * turn like the fish: a committed turn, then a settle. Tuned against the
 * 2026-09-29 mockup Strato approved. */
#define SHRIMP_CRUISE    12.0f        /* px/s */
#define SHRIMP_DART      58.0f        /* px/s, the tail-flick escape */
#define SHRIMP_FLEE_X    3.0f         /* the school's flight from the crab: 36 px/s, three times its cruise (Strato: "faster than their slow usual swim") */
#define SHRIMP_SEP_X     18.0f        /* personal space, side to side (a body and a bit) ... */
#define SHRIMP_SEP_Y     11.0f        /* ... and up and down (7 stacked them in towers on the glass) */
#define SHRIMP_TAP_R     30.0f        /* a fingertip on a shrimp: its card */
#define SHRIMP_HEAD      7.0f         /* the head's offset from the body's centre, along the facing */
static float shrimp_hash(int i, int k) {  /* a fixed 0..1 per shrimp: its place in the school (no RNG draw) */
    uint32_t h = (uint32_t)i * 2654435761u ^ (uint32_t)k * 40503u;
    h ^= h >> 13; h *= 0x5bd1e995u; h ^= h >> 15;
    return (h & 0xffff) / 65535.0f;
}
bool tank_shrimp_refusing(const tank_t *t) { return tank_algae_cover(t) > SHRIMP_REFUSE_COVER; }
static void shrimp_spawn(tank_t *t, int i, float x) {
    shrimp_t *q = &t->shrimp[i];
    memset(q, 0, sizeof *q);
    q->x = x; q->y = FOOD_FLOOR_Y - 6 - shrimp_hash(i, 3) * 14;
    q->facing = shrimp_hash(i, 4) < 0.5f ? -1 : 1; q->yaw = q->facing;
    q->ph = shrimp_hash(i, 5) * 6.28f;
}
void tank_shrimp_place(tank_t *t, int n) {
    if (n < 0) n = 0;
    if (n > SHRIMP_MAX) n = SHRIMP_MAX;
    int wide = 0; float wbest = -1, x0 = 0, x1 = 0;           /* at the foot of the widest bed, clear of the glass */
    for (int b = 0; b < tank_veg_beds(t); b++) { float a, z; tank_veg_bed(t, b, &a, &z, NULL, NULL); if (z - a > wbest) { wbest = z - a; wide = b; } }
    tank_veg_bed(t, wide, &x0, &x1, NULL, NULL);
    float cx = clampf((x0 + x1) * 0.5f, TANK_FX0 + 60, TANK_FX1 - 60);
    for (int i = 0; i < n; i++) shrimp_spawn(t, i, cx + (shrimp_hash(i, 1) - 0.5f) * (40 + n * 9));
    t->shrimp_n = (uint8_t)n;
    t->shrimp_tx = cx; t->shrimp_ty = FOOD_FLOOR_Y - 12; t->shrimp_tt = 4;
}
/* the school's next goal. Mostly the foot of the grass; now and then out on
 * the sand; and now and then a slow DRIFT UP a bed to the top of its canopy
 * (or at least SHRIMP_RISE_MIN above the floor when the grass is cut short),
 * a while up there, then back down - Strato, 2026-09-29: "you dont get to see
 * them much ... i dont want them swimming all over the tank all the time but a
 * chance for them to randomly drift up to at least the top of the sea grass".
 * About a quarter of their time goes on these trips. Never while refusing food. */
#define SHRIMP_RISE_P    0.06f         /* of the goals picked (0.10: up off the bottom ~45% of the time) */
#define SHRIMP_RISE_MIN  60.0f         /* px above the floor, at the least */
static void shrimp_goal(tank_t *t, bool refusing) {
    int beds = tank_veg_beds(t);
    float r = tank_randf(t, 0, 1);
    if (!refusing && r < SHRIMP_RISE_P && beds > 0) {              /* up the grass to the canopy */
        int b = (int)tank_randf(t, 0, beds - 0.001f);
        float x0, x1, top; tank_veg_bed(t, b, &x0, &x1, &top, NULL);
        t->shrimp_tx = x1 - x0 > 16 ? tank_randf(t, x0 + 8, x1 - 8) : (x0 + x1) * 0.5f;
        t->shrimp_ty = fminf(top + tank_randf(t, -8, 10), FOOD_FLOOR_Y - SHRIMP_RISE_MIN);
        t->shrimp_tt = tank_randf(t, 22, 32);                           /* the drift up is slow; then a while at the top */
        { float r2 = depth_hash(t, t->shrimp_tx, t->shrimp_ty, 0x5a1u);   /* SWIM DEPTH: up a bed, through it mostly */
          t->shr_gdepth_want = r2 < 0.6f ? FISH_DEPTH_THROUGH : FISH_DEPTH_FRONT; t->shr_pdepth_want = FISH_DEPTH_FRONT; }
        return;
    }
    if ((refusing || r < SHRIMP_RISE_P + 0.62f) && beds > 0) {     /* the grass: the school's cover */
        int b = (int)tank_randf(t, 0, beds - 0.001f);
        float x0, x1; tank_veg_bed(t, b, &x0, &x1, NULL, NULL);
        t->shrimp_tx = x1 - x0 > 16 ? tank_randf(t, x0 + 8, x1 - 8) : (x0 + x1) * 0.5f;
    } else t->shrimp_tx = tank_randf(t, TANK_FX0 + 40, TANK_FX1 - 40);         /* out on the sand */
    t->shrimp_ty = refusing || tank_randf(t, 0, 1) < 0.8f ? FOOD_FLOOR_Y - tank_randf(t, 12, 26)
                                                          : FOOD_FLOOR_Y - tank_randf(t, 30, 64);   /* a swim up into open water */
    t->shrimp_tt = tank_randf(t, 6, 11);
    {   /* SWIM DEPTH (0.3.9.4): at the foot of the grass, tucked in behind or through it most of the time; out on the sand and in
           open water, in front; now and then behind the pieces on the way */
        float r2 = depth_hash(t, t->shrimp_tx, t->shrimp_ty, 0x5a2u), r3 = depth_hash(t, t->shrimp_ty, t->shrimp_tx, 0x5a3u);
        bool cover = false; int nb = tank_veg_beds(t);
        for (int b = 0; b < nb && !cover; b++) { float x0, x1; tank_veg_bed(t, b, &x0, &x1, NULL, NULL); cover = t->shrimp_tx >= x0 && t->shrimp_tx <= x1; }
        t->shr_gdepth_want = !cover ? FISH_DEPTH_FRONT : r2 < 0.35f ? FISH_DEPTH_BEHIND : r2 < 0.75f ? FISH_DEPTH_THROUGH : FISH_DEPTH_FRONT;
        t->shr_pdepth_want = r3 < (cover ? 0.25f : 0.10f) ? FISH_DEPTH_BEHIND : FISH_DEPTH_FRONT;
    }
}
/* the grass's top over x: the bed under it, or the beds' average over open
 * sand. A pellet that has sunk below it is the shrimp's to take, still falling
 * or resting on the floor (Strato, 2026-09-29: "if food falls below the
 * seagrass canopy its fair game for shrimp even as its still floating downward") */
static float shrimp_canopy_y(const tank_t *t, float x) {
    float sum = 0; int nb = tank_veg_beds(t);
    for (int b = 0; b < nb; b++) {
        float x0, x1, top; tank_veg_bed(t, b, &x0, &x1, &top, NULL);
        if (x >= x0 && x <= x1) return top;
        sum += top;
    }
    return nb ? sum / nb : FOOD_FLOOR_Y;
}
static bool shrimp_food_ok(const tank_t *t, const food_t *p) {
    if (t->cr_claim >= 0 && p == &t->food[t->cr_claim]) return false;   /* the crab's (0.3.9.1): it shooed them off it, or eats it */
    if (t->shrimp_avoid_s > 0 && fabsf(p->x - t->shrimp_avoid_x) < CR_SHOO_ZONE_PX) return false;   /* ... and its neighbours: the area they were shooed from */
    return p->alive && (p->floor_s > 0 || p->y >= shrimp_canopy_y(t, p->x));
}
static void shrimp_tick(tank_t *t, float dt) {
    if (!tank_crit_in(t, SD_ITEM_SHRIMP)) return;
    if (t->shrimp_n < SHRIMP_START) tank_shrimp_place(t, SHRIMP_START);
    bool refusing = tank_shrimp_refusing(t);
    if (t->shrimp_cool > 0) t->shrimp_cool -= dt;
    int n = t->shrimp_n;
    float cx = 0, cy = 0;                                          /* the school's middle */
    for (int i = 0; i < n; i++) { cx += t->shrimp[i].x; cy += t->shrimp[i].y; }
    cx /= n; cy /= n;
    /* a newcomer: ten pellets eaten and the cooldown out - it steps out of the grass by the school */
    if (t->shrimp_food >= SHRIMP_PER_JOIN && t->shrimp_cool <= 0 && n < SHRIMP_MAX) {
        shrimp_spawn(t, n, cx + (shrimp_hash(n, 1) - 0.5f) * 20);
        t->shrimp_n = (uint8_t)++n;
        t->shrimp_food = 0; t->shrimp_cool = SHRIMP_COOLDOWN_S;
    }
    t->shrimp_tt -= dt;
    if (t->shrimp_tt <= 0) shrimp_goal(t, refusing);
    const bool flee = t->shrimp_flee > 0;                         /* running from the crab: no food, all speed (0.3.9.1) */
    if (flee) t->shrimp_flee -= dt;
    if (t->shrimp_avoid_s > 0) {                                   /* the area they were shooed from: their goals keep out of it */
        t->shrimp_avoid_s -= dt;
        const float side = t->shrimp_avoid_side, edge = t->shrimp_avoid_x + side * (CR_SHOO_ZONE_PX + 20);
        if ((t->shrimp_tx - edge) * side < 0) t->shrimp_tx = clampf(edge, TANK_FX0 + 40, TANK_FX1 - 40);   /* on the shoo's side, past the area */
    }
    int fp = -1; float best = 1e9f;                                /* the pellet in reach nearest the school */
    if (!refusing && !flee)
        for (int k = 0; k < MAX_FOOD; k++) {
            const food_t *p = &t->food[k];
            if (!shrimp_food_ok(t, p)) continue;
            float d = fabsf(p->x - cx) + fabsf(p->y - cy) * 0.5f;
            if (d < best) { best = d; fp = k; }
        }
    t->shrimp_fp = (int8_t)fp;
    {   /* SWIM DEPTH: the school's depth - in front chasing a pellet, hiding when fleeing the crab, else its goal's; taken up
           only with the whole school clear of every bed / piece */
        float bx0 = 1e9f, bx1 = -1e9f, by1 = -1e9f;
        for (int i = 0; i < n; i++) { bx0 = fminf(bx0, t->shrimp[i].x - 12); bx1 = fmaxf(bx1, t->shrimp[i].x + 12); by1 = fmaxf(by1, t->shrimp[i].y + 6); }
        uint8_t gw = fp >= 0 ? FISH_DEPTH_FRONT : flee ? FISH_DEPTH_BEHIND : t->shr_gdepth_want;
        uint8_t pw = fp >= 0 ? FISH_DEPTH_FRONT : flee ? FISH_DEPTH_BEHIND : t->shr_pdepth_want;
        if (t->shr_gdepth != gw && box_clear_beds(t, bx0, bx1, by1) && pieces_keep(t, bx0, bx1, by1, t->shr_gdepth, t->shr_pdepth, gw, t->shr_pdepth)) t->shr_gdepth = gw;
        if (t->shr_pdepth != pw && pieces_keep(t, bx0, bx1, by1, t->shr_gdepth, t->shr_pdepth, t->shr_gdepth, pw)) t->shr_pdepth = pw;
    }
    float gx = fp >= 0 ? t->food[fp].x : t->shrimp_tx;
    float gy = fp < 0 ? t->shrimp_ty : t->food[fp].floor_s > 0 ? FOOD_FLOOR_Y - 2 : t->food[fp].y;   /* on the floor, or still sinking */
    float spread = 40 + n * 9;                                    /* the school's width: 76 px for 4, 130 for 10 */
    /* the whole school fits between the side glass: a goal by the wall (a bed
       against it, a pellet in the corner) keeps them spread, not piled up on
       the glass; the ones nearest a corner pellet still reach it */
    float half = (fp >= 0 ? spread * 0.45f : spread) * 0.5f + 16;
    gx = clampf(gx, TANK_FX0 + half, TANK_FX1 - half);
    for (int i = 0; i < n; i++) {
        shrimp_t *q = &t->shrimp[i];
        q->ph += dt; q->pecking = 0;
        if (q->dart > 0) {
            q->dart -= dt;
            float k = powf(0.2f, dt); q->vx *= k; q->vy *= k;
        } else {
            float ox = (shrimp_hash(i, 1) - 0.5f) * spread, oy = (shrimp_hash(i, 2) - 0.5f) * 24;
            float tx = gx + (fp >= 0 ? ox * 0.45f : ox), ty = gy + (fp >= 0 ? 0 : oy);
            if (fp >= 0 && t->food[fp].floor_s > 0) { const float fl = shrimp_floor_y(t, q->x); if (fl > FOOD_FLOOR_Y - 1) ty = fl; }   /* (at a pellet over the octopus: on its
                                                                                   nearer line itself - its lowest row moves 3 px with its legs, so not a pixel over it) */
            float dx = tx - q->x, dy = ty - q->y, d = sqrtf(dx * dx + dy * dy) + 1e-3f;
            bool chase = fp >= 0;                                       /* food in reach: they hurry, up or down alike */
            float sp = fminf(SHRIMP_CRUISE * (flee ? SHRIMP_FLEE_X : chase ? 1.6f : 1.0f), d * 0.9f);
            float wx = dx / d * sp, wy = dy / d * sp * (chase ? 1.0f : 0.7f);
            float sx = fp >= 0 ? SHRIMP_SEP_X * 0.6f : SHRIMP_SEP_X, sy = fp >= 0 ? SHRIMP_SEP_Y * 0.6f : SHRIMP_SEP_Y;
            for (int j = 0; j < n; j++) {
                if (j == i) continue;
                float nx = (q->x - t->shrimp[j].x) / sx, ny = (q->y - t->shrimp[j].y) / sy, e = sqrtf(nx * nx + ny * ny);
                if (e < 1 && e > 0) { wx += nx / e * (1 - e) * 22; wy += ny / e * (1 - e) * 9; }
            }
            float a = fminf(1, dt * (flee ? 6.0f : 2.5f));                 /* (fleeing: up to speed at once) */
            q->vx += (wx - q->vx) * a; q->vy += (wy - q->vy) * a;
            float hx = q->x + SHRIMP_HEAD * q->facing;
            for (int k = 0; k < MAX_FOOD; k++) {                       /* a pellet at its head */
                food_t *p = &t->food[k];
                if (!shrimp_food_ok(t, p) || fabsf(p->x - hx) > 8 || fabsf(p->y - q->y) > 9) continue;
                if (refusing) {                                        /* too much algae: it turns its back on it */
                    q->facing = (int8_t)(q->x > p->x ? 1 : -1); q->behind = -0.6f;
                    q->vx = q->facing * 6.0f;
                } else if (k == fp) {
                    q->pecking = 1; q->vx *= 0.5f;
                    q->vy = p->floor_s > 0 ? q->vy * 0.5f : 8.0f;           /* a falling pellet: it sinks with it */
                    p->nibbled += dt;
                }
                break;
            }
        }
        q->x += q->vx * dt;
        q->y += q->vy * dt + sinf(q->ph * 2.1f) * dt * 1.2f;
        q->x = clampf(q->x, TANK_FX0 + 12, TANK_FX1 - 12);
        q->y = clampf(q->y, 40, (float)DECOR_FY_FRONT - SHRIMP_FOOT_DY);
        { const float fl = shrimp_floor_y(t, q->x);                     /* its lowest here: the sand's line, or nearer over the octopus (R3-L28) - */
          if (q->y > fl) q->y = fmaxf(fl, q->y - 30.0f * dt); }       /* (back up eased, 1.2 px a frame: the octopus going into its front lane or a den under it) */
#if defined(TANK_ROUND) || defined(TANK_CORNER_R)
        tank_glass_clamp(&q->x, &q->y, 10);          /* up a tall frond by the wall, the bowl closes in */
#endif
        if (q->dart <= 0) {                                             /* the committed turn */
            int8_t want = q->vx > 1.5f ? 1 : q->vx < -1.5f ? -1 : q->facing;
            if (want != q->facing) { q->behind += dt; if (q->behind > 0.35f) { q->facing = want; q->behind = -0.6f; } }
            else q->behind = fminf(0, q->behind + dt);
        }
        q->yaw += clampf(q->facing - q->yaw, -5 * dt, 5 * dt);
    }
    if (fp >= 0 && t->food[fp].nibbled >= SHRIMP_PECK_S) {             /* eaten: one toward the next shrimp */
        t->food[fp].alive = false;
        if (t->shrimp_food < SHRIMP_PER_JOIN) t->shrimp_food++;       /* stops at ten while the cooldown runs */
        t->shrimp_eaten++;
    }
}
/* asleep: nothing is eaten, so nothing joins; the cooldown runs on lived time */
static void shrimp_sleep(tank_t *t, float seconds) {
    if (!tank_crit_in(t, SD_ITEM_SHRIMP)) return;
    t->shrimp_cool = fmaxf(0, t->shrimp_cool - seconds);
}
static void shrimp_scatter(tank_t *t, float x, float y, float radius) {
    if (!tank_crit_in(t, SD_ITEM_SHRIMP)) return;
    bool any = false;
    for (int i = 0; i < t->shrimp_n; i++) {
        shrimp_t *q = &t->shrimp[i];
        float dx = q->x - x, dy = q->y - y, d = sqrtf(dx * dx + dy * dy);
        if (d >= radius) continue;
        if (d < 1) { dx = q->facing ? -q->facing : 1; dy = 0; d = 1; }
        q->dart = 0.55f; q->vx = dx / d * SHRIMP_DART; q->vy = dy / d * SHRIMP_DART * 0.7f;
        q->facing = (int8_t)(q->vx > 0 ? -1 : 1); q->yaw = q->facing;   /* tail first: they flick backward */
        q->behind = -0.8f; any = true;
    }
    if (any) t->shrimp_tt = fminf(t->shrimp_tt, 3.0f);                /* and regroup somewhere new */
}
void tank_plant_place(tank_t *t) {
    tank_veg_set(t, 3, VEG_START);                          /* a young plant; it grows from here */
}
void tank_castle_place(tank_t *t) {
    t->castle_x = 0; t->castle_z = DECOR_Z_FRONT;          /* the default spot, the fish swim through */
}
void tank_coral_place(tank_t *t) {
    t->coral_x = 0; t->coral_z = DECOR_Z_FRONT;            /* the default spot, in front of the reef bed's grass; the colour stays the keeper's */
    t->coral_growth = CORAL_START;                          /* young: it grows from here */
}
uint32_t tank_coral_rgb(const tank_t *t) { return t->coral_rgb ? t->coral_rgb : CORAL_PAL[0]; }
float    tank_coral_growth(const tank_t *t) { return t->coral_growth <= 0 ? CORAL_FULL : t->coral_growth > CORAL_FULL ? CORAL_FULL : t->coral_growth; }
static void coral_grow(tank_t *t, float seconds) {          /* the same pace awake and asleep */
    if (!(t->sd_unlocks & SD_ITEM_CORAL) || t->coral_growth <= 0 || t->coral_growth >= CORAL_FULL) return;
    t->coral_growth = fminf(CORAL_FULL, t->coral_growth + seconds / CORAL_GROW_S);
}
void tank_cluster_place(tank_t *t) {
    t->cluster_x = 0; t->cluster_z = DECOR_Z_FRONT;         /* the default spot; the look stays the keeper's */
    t->cluster_growth = CLUSTER_START + 1e-4f;              /* > 0: growing (0 in a save = full, tank_cluster_growth) */
}
void tank_pumpkin_place(tank_t *t) {
    t->pumpkin_x = 0; t->pumpkin_z = DECOR_Z_BACK;          /* the default spot, behind the grass: the glow through the blades */
}
void tank_volcano_place(tank_t *t) {
    t->volcano_x = 0; t->volcano_z = DECOR_Z_BACK;          /* the default spot, a backdrop behind the grass (0.3.9) */
}
void tank_tree_place(tank_t *t) {
    t->tree_x = 0; t->tree_z = DECOR_Z_BACK;                /* the default spot, behind the grass: its lights through the blades (0.4.4) */
}
float tank_cluster_growth(const tank_t *t) { return t->cluster_growth <= 0 ? CLUSTER_FULL : t->cluster_growth > CLUSTER_FULL ? CLUSTER_FULL : t->cluster_growth; }
int   tank_cluster_scheme(const tank_t *t) { return t->cluster_scheme < CLUSTER_SCHEME_N ? t->cluster_scheme : 0; }
void  tank_cluster_set_scheme(tank_t *t, int i) { t->cluster_scheme = (uint8_t)(i < 0 ? 0 : i >= CLUSTER_SCHEME_N ? CLUSTER_SCHEME_N - 1 : i); }
static void cluster_grow(tank_t *t, float seconds) {
    if (!(t->sd_unlocks & SD_ITEM_CLUSTER) || t->cluster_growth <= 0 || t->cluster_growth >= CLUSTER_FULL) return;
    t->cluster_growth = fminf(CLUSTER_FULL, t->cluster_growth + seconds / CLUSTER_GROW_S);
}
void     tank_coral_set_rgb(tank_t *t, uint32_t rgb) { t->coral_rgb = rgb & 0xffffff; }
/* the decor's spot and layer (see tank.h): item 0 is the plant, item 2 the castle, item 3 the coral, item 4 the cluster, item 8 the pumpkin, item 9 the volcano,
   item 12 the tree */
bool  tank_decor_placeable(int item) { return item == 0 || item == 2 || item == 3 || item == 4 || item == 8 || item == 9 || item == 12; }
/* the castle by its stage (0.4.3; render.c draw_castle's geometry): the starter's mound is 68 px either side, stage 2's the same
   6 px to the left (the tall left tower), the full castle's 92 */
float tank_piece_half_w(const tank_t *t, int item) {
    static const float HW[CASTLE_STAGES] = { 68, 74, CASTLE_HALF_W };
    return item == 2 ? HW[tank_castle_stage(t) - 1] : tank_decor_half_w(item);
}
float tank_piece_height(const tank_t *t, int item) {
    return item == 2 && tank_castle_stage(t) == 1 ? 77 : tank_decor_height(item);   /* (the turrets' merlons; from stage 2 the rear tower's peak, 142) */
}
float tank_decor_half_w(int item) { return item == 0 ? PLANT_HALF_W : item == 2 ? CASTLE_HALF_W : item == 3 ? CORAL_HALF_W : item == 4 ? CLUSTER_HALF_W : item == 8 ? PUMPKIN_HALF_W : item == 9 ? VOLCANO_HALF_W : item == 12 ? TREE_HALF_W : 0; }
/* every piece BEHIND or IN FRONT - the plant too since 0.3.9.3 (Strato: "we can let the weaving go ... either grass is
   in front or behind"): its AMONG, the fronds woven with the fish, is gone; a saved AMONG loads BEHIND */
/* ... except the sword plant since 0.4 (Strato 11-02, on the watch: BEHIND THE SEAGRASS never drew behind it - the plant
   was always over the grass): ONE depth, the back lane it is baked in with the grass loop (no frame cost), drawn over the
   seagrass. A saved IN FRONT loads BEHIND. Its order among the pieces (the ORDER arrows) stays. Behind the grass for real:
   0.4.1+ (the back passes draw bed 3 last - draw it first) */
/* ... and since 0.4.1 (Strato 11-05: "Bring back a BEHIND THE SEAGRASS choice for the sword plant") its place against the seagrass:
   IN FRONT OF THE SEAGRASS (0.4's one look, every plant planted before) or BEHIND it - both in the back lane, baked with the grass
   loop; the ORDER among the pieces stays its own */
bool  tank_plant_under(const tank_t *t) { return t->plant_under != 0; }
void  tank_plant_set_under(tank_t *t, bool under) { t->plant_under = under ? 1 : 0; }
int   tank_decor_z_count(int item) { return item == 0 ? 1 : 2; }
int   tank_decor_z_at(int item, int i) { return item == 0 || i <= 0 ? DECOR_Z_BACK : DECOR_Z_FRONT; }
int   tank_decor_z_index(int item, int z) { return item != 0 && z == DECOR_Z_FRONT ? 1 : 0; }
/* the seagrass stays BEHIND the fish, where the keeper cannot move it (Strato 0.3.9.3: a held page for the beds would bring
   back the edits the decoration LOCK just quieted, "to support something no one has asked for"); the sword plant is a piece */
int   tank_bed_z(const tank_t *t, int b) { return b == 3 && t->plant_z == DECOR_Z_FRONT ? DECOR_Z_FRONT : DECOR_Z_BACK; }
float tank_decor_x(const tank_t *t, int item) {
    if (item == 2) return t->castle_x > 0 ? t->castle_x : CASTLE_X_DEFAULT;
    if (item == 3) return t->coral_x > 0 ? t->coral_x : CORAL_X_DEFAULT;
    if (item == 4) return t->cluster_x > 0 ? t->cluster_x : CLUSTER_X_DEFAULT;
    if (item == 8) return t->pumpkin_x > 0 ? t->pumpkin_x : PUMPKIN_X_DEFAULT;
    if (item == 9) return t->volcano_x > 0 ? t->volcano_x : VOLCANO_X_DEFAULT;
    if (item == 12) return t->tree_x > 0 ? t->tree_x : TREE_X_DEFAULT;
    if (item != 0) return 0;
    return t->plant_x > 0 ? t->plant_x : PLANT_X_DEFAULT;
}
int tank_decor_z(const tank_t *t, int item) { return item == 0 ? t->plant_z : item == 2 ? t->castle_z : item == 3 ? t->coral_z : item == 4 ? t->cluster_z : item == 8 ? t->pumpkin_z : item == 9 ? t->volcano_z : item == 12 ? t->tree_z : DECOR_Z_MIDDLE; }
float tank_decor_fy(const tank_t *t, int item) { return (float)DECOR_FY(tank_decor_z(t, item)); }   /* the floor line it stands on: by its depth (0.3.9) */
float tank_decor_height(int item) { return item == 2 ? 146 : item == 3 ? 92 : item == 4 ? 120 : item == 8 ? 82 : item == 9 ? 200 : item == 12 ? 86 : 0; }   /* its highest pixel over that line */
static float decor_top(const tank_t *t, int item) {         /* the piece's highest pixel */
    if (item == 0) { float top; tank_veg_bed(t, 3, NULL, NULL, &top, NULL); return top; }
    return tank_decor_fy(t, item) - tank_piece_height(t, item);
}
int tank_decor_hit(const tank_t *t, float x, float y) {
    static const int order[7] = { 3, 0, 8, 12, 2, 4, 9 };    /* the coral, the plant, the pumpkin, the tree, the castle, the cluster, the volcano */
    for (int k = 0; k < 7; k++) {
        int item = order[k];
        if (!tank_decor_in(t, item)) continue;                    /* a piece on the shelf is not under the finger (0.3.9) */
        if (tank_decor_locked(t, item)) continue;                 /* a LOCKED piece is passed by: the hold reaches whatever is behind it, or the water (0.3.9) */
        float cx = tank_decor_x(t, item), half = tank_piece_half_w(t, item) + 8;
        if (x >= cx - half && x <= cx + half && y >= decor_top(t, item) - 8 && y <= TANK_BOT) return item;
    }
    return -1;
}
/* THE DROP IN (tank.h) */
void tank_plop(tank_t *t, int idx) {
    if (idx < 0 || idx >= N_FISH_SLOTS) return;
    fish_t *f = &t->fish[idx];
    float x = TANK_W * 0.5f + tank_randf(t, -0.18f, 0.18f) * TANK_W, y = tank_glass_top(x) + 8;
    tank_glass_clamp(&x, &y, 30); y = tank_glass_top(x) + 8;
    f->x = x; f->y = y;
    f->heading = 1.5708f + tank_randf(t, -0.25f, 0.25f);          /* straight down, a little askew */
    tank_fish_face(f);
    f->speed = 24; f->target_speed = 24;                           /* (its own swimming is slow: the plunge carries it - tank_tick) */
    t->plop_vy = 330; t->plop_y1 = y + (TANK_BOT - y) * 0.42f;     /* in fast; the water stops it two fifths of the way down */
    t->splash_x = x; t->splash_at = t->clock;
    t->shine_uid = f->uid; t->shine_until = t->clock + PLOP_SHINE_S;
    int n = 0;                                                     /* the plume: down the plunge, fat and quick */
    for (int i = 0; i < MAX_BUBBLE && n < 22; i++) {
        bubble_t *b = &t->bubble[i];
        if (b->column) continue;
        b->x = x + tank_randf(t, -16, 16); b->y = y + 6 + tank_randf(t, 0, 70);
        b->vy = tank_randf(t, 40, 95); b->wobble = tank_randf(t, 0, 6.28f);
        n++;
    }
    tank_emit(TEV_PLOP, idx);                                      /* its own sound (Strato's drop-in-water) */
}
/* a poof: a burst of bubbles where a fish was (or comes back from) - 0.4's
 * tank link, the same code here so the merge forward meets itself */
void tank_poof(tank_t *t, float x, float y) {
    int n = 0;
    for (int i = 0; i < MAX_BUBBLE && n < 12; i++) {
        bubble_t *b = &t->bubble[i];
        if (b->column) continue;
        b->x = x + tank_randf(t, -12, 12); b->y = y + tank_randf(t, -10, 10);
        b->vy = tank_randf(t, 35, 70); b->wobble = tank_randf(t, 0, 6.28f);
        n++;
    }
}
/* the shelf's plume (0.3.9): the free bubbles across the piece's footprint,
 * from its top to the floor, rising fast - the piece pops away into them */
void tank_decor_poof(tank_t *t, int item) {
    if (!tank_decor_placeable(item)) return;
    float cx = tank_decor_x(t, item), hw = tank_piece_half_w(t, item) * 0.8f, top = decor_top(t, item);
    int n = 0;
    for (int i = 0; i < MAX_BUBBLE && n < 16; i++) {
        bubble_t *b = &t->bubble[i];
        if (b->column) continue;
        b->x = cx + tank_randf(t, -hw, hw); b->y = tank_randf(t, top, TANK_BOT - 12);
        b->vy = tank_randf(t, 40, 80); b->wobble = tank_randf(t, 0, 6.28f);
        n++;
    }
}
/* ---- the critter shelf (0.4.2; tank.h SD_CRIT_BITS, CRIT_CAP) ---- */
static int g_crit_cap_test;                                      /* (tank_debug_crit_cap: 0 = CRIT_CAP) */
int  tank_crit_cap(void) { return g_crit_cap_test > 0 && g_crit_cap_test < CRIT_CAP ? g_crit_cap_test : CRIT_CAP; }
void tank_debug_crit_cap(int n) { g_crit_cap_test = n; }
int  tank_crit_count_in(const tank_t *t) {
    int n = 0;
    for (uint32_t b = 1; b && b <= SD_CRIT_BITS; b <<= 1) if ((b & SD_CRIT_BITS) && tank_crit_in(t, b)) n++;   /* (the school: one bit, one critter) */
    return n;
}
bool tank_crit_room(const tank_t *t) { return tank_crit_count_in(t) < tank_crit_cap(); }
static bool crit_spot_of(const tank_t *t, uint32_t bit, float *x, float *y) {
    switch (bit) {
    case SD_ITEM_SNAIL:    *x = t->snail_x; *y = t->snail_y; return t->snail_x >= 0;
    case SD_ITEM_URCHIN:   *x = t->urchin_x; *y = URCHIN_FLOOR_Y + t->urchin_dy - 8; return t->urchin_x >= 0;   /* (its lane's line: R3-L30) */
    case SD_ITEM_CRAB:     *x = t->cr_x; *y = CR_FLOOR_Y - t->cr_y - 10; return t->cr_x >= 0;
    case SD_ITEM_SEAHORSE: *x = t->sh_x; *y = t->sh_y - 20; return t->sh_x >= 0;
    case SD_ITEM_OCTOPUS:  if (!tank_octopus_live(t) || g_oc_owner != t) return false; *x = octopus_x(); *y = octopus_y() - 6; return true;
    case SD_ITEM_SHRIMP: {
        if (t->shrimp_n <= 0) return false;
        float sx = 0, sy = 0; for (int i = 0; i < t->shrimp_n; i++) { sx += t->shrimp[i].x; sy += t->shrimp[i].y; }
        *x = sx / t->shrimp_n; *y = sy / t->shrimp_n; return true; }
    default: return false;
    }
}
void tank_crit_poof(tank_t *t, uint32_t bit) {
    float x, y;
    if (!crit_spot_of(t, bit, &x, &y)) return;
    if (bit == SD_ITEM_SHRIMP) { tank_poof(t, x - 18, y); tank_poof(t, x + 18, y); }   /* (the school is wide: two bursts) */
    else tank_poof(t, x, y);
}
/* back from the shelf where it was: the same restore a boot gives it (progression's load - its place, then its saved spot
   and tallies over it), so whatever it was in the middle of when it left (a climb, a hold on the finger, a perch on a piece
   since shelved, a pellet it was after) is let go, and it starts again at rest on its own spot */
void tank_crit_settle(tank_t *t, uint32_t bit) {
    switch (bit) {
    case SD_ITEM_SNAIL: {                                          /* (its lane kept, and on that lane's line at once: R3-L26) */
        const float x = t->snail_x, y = t->snail_y; const bool front = t->snail_front;
        tank_snail_place(t);
        if (x > 0) { t->snail_x = x; t->snail_y = y; t->snail_front = front; }
        tank_floor_stand(t, bit);
        break; }
    case SD_ITEM_URCHIN: {
        const float x = t->urchin_x; const bool front = t->urchin_front;
        tank_urchin_place(t);
        if (x > 0) { t->urchin_x = x; t->urchin_front = front; }
        tank_floor_stand(t, bit);
        break; }
    case SD_ITEM_CRAB: {
        float x = t->cr_x, cool = t->cr_find > 0 ? 0 : t->cr_find_cool, full = t->cr_full;   /* (a find it held up: due again at once, as after a night) */
        const bool front = t->cr_lane_front;
        tank_crab_place(t);
        if (x > 0) { t->cr_x = x; t->cr_lane_front = front; }
        for (int c = 0; c < 2; c++) {                                  /* (0.4.3: never put back on top of the octopus in a den: beside its door) */
            const int item = c ? 9 : 2;
            if (tank_decor_in(t, item) && octopus_in_piece(t, item) && fabsf(t->cr_x - tank_decor_x(t, item)) < tank_decor_half_w(item) * 0.5f + 30.0f) {
                const float side = t->cr_x >= tank_decor_x(t, item) ? 1.0f : -1.0f;
                t->cr_x = clampf(tank_decor_x(t, item) + side * (tank_decor_half_w(item) * 0.5f + 34.0f), crab_lo(), crab_hi());
            }
        }
        t->cr_find_cool = cool; t->cr_full = full;                 /* (its next find's wait rested with it) */
        tank_floor_stand(t, bit);
        break; }
    case SD_ITEM_SEAHORSE: {
        float cool = t->sh_snack_cool;
        tank_seahorse_place(t);                                    /* back on a blade, as a boot puts it */
        t->sh_snack_cool = cool;
        break; }
    case SD_ITEM_OCTOPUS:
        tank_octopus_place(t);                                     /* at rest on clear sand, at its saved size; its finds and its growth kept */
        break;
    case SD_ITEM_SHRIMP:
        tank_shrimp_place(t, t->shrimp_n);                         /* the school, all of it, back in the grass */
        t->shrimp_fp = -1;
        break;
    default: break;
    }
}
/* ---- the order of the pieces (2026-10-17; tank.h) ---- */
static const int DECOR_SLOT_ITEM[DECOR_SLOTS] = { 2, 3, 4, 8, 0, 9, 12 };          /* the tie order: castle, coral, cluster, pumpkin, plant, volcano, tree */
static const uint32_t DECOR_SLOT_BIT[DECOR_SLOTS] = { SD_ITEM_CASTLE, SD_ITEM_CORAL, SD_ITEM_CLUSTER, SD_ITEM_PUMPKIN, SD_ITEM_PLANT, SD_ITEM_VOLCANO, SD_ITEM_TREE };
int  tank_decor_slot(int item) { for (int s = 0; s < DECOR_SLOTS; s++) if (DECOR_SLOT_ITEM[s] == item) return s; return -1; }
int  tank_decor_slot_item(int slot) { return slot >= 0 && slot < DECOR_SLOTS ? DECOR_SLOT_ITEM[slot] : -1; }
bool tank_decor_owned(const tank_t *t, int item) { int s = tank_decor_slot(item); return s >= 0 && (t->sd_unlocks & DECOR_SLOT_BIT[s]); }
bool tank_decor_in(const tank_t *t, int item)    { int s = tank_decor_slot(item); return s >= 0 && (t->sd_unlocks & DECOR_SLOT_BIT[s]) && !(t->sd_shelved & DECOR_SLOT_BIT[s]); }
bool tank_decor_locked(const tank_t *t, int item) { int s = tank_decor_slot(item); return s >= 0 && (t->sd_unlocks & DECOR_SLOT_BIT[s]) && (t->sd_locked & DECOR_SLOT_BIT[s]) != 0; }
static bool decor_before(const tank_t *t, int ia, int ib) {       /* a is painted before (under) b at one depth */
    int sa = tank_decor_slot(ia), sb = tank_decor_slot(ib);
    return t->decor_rank[sa] != t->decor_rank[sb] ? t->decor_rank[sa] < t->decor_rank[sb] : sa < sb;
}
int  tank_decor_rank(const tank_t *t, int item) { int s = tank_decor_slot(item); return s < 0 ? 0 : t->decor_rank[s]; }
int  tank_decor_order(const tank_t *t, int items[DECOR_SLOTS]) {
    int n = 0;
    for (int s = 0; s < DECOR_SLOTS; s++) if ((t->sd_unlocks & DECOR_SLOT_BIT[s]) && !(t->sd_shelved & DECOR_SLOT_BIT[s])) items[n++] = DECOR_SLOT_ITEM[s];   /* the shelf is not in the water (0.3.9) */
    for (int i = 1; i < n; i++) {                                 /* an insertion sort of five */
        int v = items[i], j = i;
        while (j > 0 && decor_before(t, v, items[j - 1])) { items[j] = items[j - 1]; j--; }
        items[j] = v;
    }
    return n;
}
bool tank_decor_above(const tank_t *t, int a, int b) {
    int za = tank_decor_z(t, a), zb = tank_decor_z(t, b);
    return za != zb ? za > zb : decor_before(t, b, a);
}
static void decor_normalize(tank_t *t) {                          /* ranks 1..n in the current order (ties resolved) */
    int items[DECOR_SLOTS], n = tank_decor_order(t, items);
    for (int i = 0; i < n; i++) t->decor_rank[tank_decor_slot(items[i])] = (uint8_t)(i + 1);
}
void tank_decor_raise(tank_t *t, int item) {
    int s = tank_decor_slot(item); if (s < 0) return;
    decor_normalize(t);
    int top = 0; for (int k = 0; k < DECOR_SLOTS; k++) if (t->decor_rank[k] > top) top = t->decor_rank[k];
    t->decor_rank[s] = (uint8_t)(top + 1);
}
int  tank_decor_neighbor(const tank_t *t, int item, int dir) {
    if (!tank_decor_in(t, item) || tank_decor_z(t, item) == DECOR_Z_MIDDLE) return -1;      /* the woven plant has no stack; nor has the shelf */
    int items[DECOR_SLOTS], n = tank_decor_order(t, items), at = -1;
    for (int i = 0; i < n; i++) if (items[i] == item) at = i;
    for (int i = at + dir; i >= 0 && i < n; i += dir) if (tank_decor_z(t, items[i]) == tank_decor_z(t, item)) return items[i];
    return -1;
}
bool tank_decor_shift(tank_t *t, int item, int dir) {
    int other = tank_decor_neighbor(t, item, dir);
    if (other < 0) return false;
    decor_normalize(t);
    uint8_t *a = &t->decor_rank[tank_decor_slot(item)], *b = &t->decor_rank[tank_decor_slot(other)], v = *a; *a = *b; *b = v;
    return true;
}
void tank_decor_reset(tank_t *t, int item) {
    { int s = tank_decor_slot(item); if (s >= 0) t->decor_rank[s] = 0; }
    if (item == 0) { t->plant_x = 0; t->plant_z = DECOR_Z_BACK; t->plant_under = 0; tank_veg_set(t, 3, VEG_START); }
    if (item == 2) { t->castle_x = 0; t->castle_z = DECOR_Z_FRONT; t->castle_stage = 0; }
    if (item == 3) { t->coral_x = 0; t->coral_z = DECOR_Z_FRONT; t->coral_rgb = 0; t->coral_growth = 0; t->coral_acc = 0; }
    if (item == 4) { t->cluster_x = 0; t->cluster_z = DECOR_Z_FRONT; t->cluster_scheme = 0; t->cluster_growth = 0; t->cluster_acc = 0; }
    if (item == 8) tank_pumpkin_place(t);
    if (item == 9) tank_volcano_place(t);
    if (item == 12) tank_tree_place(t);
}
void tank_decor_set(tank_t *t, int item, float x, int z) {
    if (!tank_decor_placeable(item)) return;
    float half = tank_piece_half_w(t, item), lo = TANK_FX0 + DECOR_MARGIN + half, hi = TANK_FX1 - DECOR_MARGIN - half;
    if (x < lo) x = lo;
    if (x > hi) x = hi;
    if (z < 0) z = 0;
    if (z >= DECOR_Z_N) z = DECOR_Z_N - 1;
    uint8_t z2 = (uint8_t)(z == DECOR_Z_BACK ? DECOR_Z_BACK : DECOR_Z_FRONT);   /* no AMONG for these */
    if (item == 2) { t->castle_x = x; t->castle_z = z2; return; }
    if (item == 3) { t->coral_x = x; t->coral_z = z2; return; }
    if (item == 4) { t->cluster_x = x; t->cluster_z = z2; return; }
    if (item == 8) { t->pumpkin_x = x; t->pumpkin_z = z2; return; }
    if (item == 9) { t->volcano_x = x; t->volcano_z = z2; return; }
    if (item == 12) { t->tree_x = x; t->tree_z = z2; return; }
    (void)z; t->plant_x = x; t->plant_z = DECOR_Z_BACK;   /* one depth (0.4): an old AMONG or IN FRONT loads BEHIND */
}

void tank_touch_hold(tank_t *t, float x, float y) {
    tank_handled(t);
    if (t->tool != TOOL_HAND) return;            /* a tool in hand: the glass takes its strokes and nothing else (2026-10-04) */
    t->hold_active = true; t->hold_x = x; t->hold_y = y;
}

void tank_touch_drag(tank_t *t, float x, float y) {
    tank_handled(t);
    t->drag_active = true;
    if (!t->drag_has_prev) {
        /* stroke start: a slash must BEGIN on a plant - within SLASH_START_PX
         * of an actual frond (beside its spine, no higher than its tip). A
         * cleaning scrub that starts mid-glass, even straight above a tall
         * bed, and then works down through the grass arms nothing: it keeps
         * wiping algae and the fronds stand. */
        t->slash_armed = t->tool == TOOL_SCISSORS;   /* the scissors: any stroke (below) */
        for (int b = 0; b < tank_veg_beds(t) && !t->slash_armed; b++)
            t->slash_armed = veg_near_frond(t, b, x, y, SLASH_START_SIDE_PX, SLASH_START_PX);
        /* ... or beside a wall frond, on no frond of that frond's own bed
         * (SLASH_WALL_SIDE_PX; another bed's canopy under the finger does
         * not make the stroke any less aimed at the wall) */
        t->slash_wall = 0;
        for (int b = 0; b < tank_veg_beds(t) && !t->slash_wall; b++)
            if (!veg_near_frond(t, b, x, y, SLASH_START_SIDE_PX, SLASH_START_PX))
                t->slash_wall = (int8_t)veg_wall_frond(t, b, x, y, SLASH_START_PX);
        if (t->slash_wall) t->slash_armed = true;
        if (t->tool != TOOL_SCISSORS) { t->slash_armed = false; t->slash_wall = 0; }   /* only the scissors cut (0.4.2: no bare-finger slash - the LOCK sunset) */
        t->slash_engaged = t->slash_cut = false; t->wipe_sounded = false;
        t->slash_x0 = x; t->slash_y0 = y; t->slash_h = t->slash_v = 0;
    }
    if (t->drag_has_prev) {
        float sdx = x - t->drag_px, sdy = y - t->drag_py;
        t->drag_dist += tank_dist(x, y, t->drag_px, t->drag_py);
        bool wipes = t->tool == TOOL_SPONGE;   /* only the sponge wipes (0.4.2: no bare-finger wipe - the LOCK sunset) */
        if (wipes && t->drag_dist >= WIPE_ENGAGE_PX) {   /* a real stroke, not a tap */
            wipe_algae(t, t->drag_px, t->drag_py, x, y);
            if (!t->wipe_sounded) { t->wipe_sounded = true; tank_emit(TEV_WIPE, -1); }
        }
        /* the slash (2026-09-04, per frond): an armed stroke becomes scissors
         * once it has travelled SLASH_PX sideways, mostly sideways - deliberate
         * work, so a tap or a missed poke at a fish never shears the garden.
         * From then on every sideways segment cuts the fronds it crosses at
         * the height it crosses them (the travel before engagement is cut
         * retroactively as one straight segment from the stroke start), so
         * a flick takes one or two fronds at the finger's height and a sweep
         * along the floor mows the bed to nubs. */
        if (t->slash_armed) {
            t->slash_h += fabsf(sdx); t->slash_v += fabsf(sdy);
            int cuts = 0;
            if (!t->slash_engaged) {
                if (t->tool == TOOL_SCISSORS ? t->slash_h >= SLASH_TOOL_PX && t->slash_h > t->slash_v
                                             : t->slash_h >= SLASH_PX && t->slash_h > SLASH_RATIO * t->slash_v) {
                    t->slash_engaged = true;
                    cuts += veg_cut(t, t->slash_x0, t->slash_y0, x, y, true, t->slash_wall);
                }
            } else if (fabsf(sdx) >= fabsf(sdy))   /* only the sideways segments cut */
                cuts += veg_cut(t, t->drag_px, t->drag_py, x, y, false, t->slash_wall);
            if (cuts) tank_emit(TEV_SNIP, -1);
            if (cuts && !t->slash_cut) { t->slash_cut = true; t->trims++; }
        }
    }
    t->drag_px = x; t->drag_py = y; t->drag_has_prev = true;
    t->tool_idle = 0;
}

void tank_set_tool(tank_t *t, int tool) {
    t->tool = (uint8_t)(tool == TOOL_SPONGE || tool == TOOL_SCISSORS || tool == TOOL_BREED ? tool : TOOL_HAND);
    t->tool_idle = 0;
}

bool tank_stroking(const tank_t *t) { return t->drag_has_prev && t->drag_dist >= WIPE_ENGAGE_PX; }

void tank_feed(tank_t *t, float x, int n) {
    tank_handled(t);
    x = clampf(x, TANK_FX0 + 25, TANK_FX1 - 25);
    int dropped = 0;
    for (int i = 0; i < MAX_FOOD && n > 0; i++) {
        if (t->food[i].alive) continue;
        t->food[i].alive = true; t->food[i].from_player = true;
        t->food[i].x = clampf(x + tank_randf(t, -14, 14), TANK_FX0 + 20, TANK_FX1 - 20);
        t->food[i].y = tank_glass_top(t->food[i].x) + tank_randf(t, 6, 18);
        t->food[i].age = 0; t->food[i].floor_s = 0; t->food[i].nibbled = 0;
        n--; dropped++;
    }
    if (dropped) tank_emit(TEV_FEED, -1);        /* the plink is for pellets, not for the tap (a full tank drops none) */
    t->feed_spot_x = t->feed_spot_x < 0 ? x : t->feed_spot_x + (x - t->feed_spot_x) * 0.3f;
    t->feed_open = true;                         /* a meal once somebody eats from it */
}

/* the triple tap: fish near it bolt (stress, a little trust lost) and the
 * shrimp scatter - from the water or from the school alike */
/* a visitor spooked by the keeper (the triple tap, or a tap while the
   spook lasts) high-tails it home: its door, at a flight's speed */
static void spook_visitors(tank_t *t, float x, float y) {
    for (int i = N_FISH_MAX; i < N_FISH_SLOTS; i++)
        if (tank_swims(t, i) && tank_dist(t->fish[i].x, t->fish[i].y, x, y) < STARTLE_RADIUS * 1.6f) {
            fish_t *f = &t->fish[i];
            f->homeward = f->bolt_home = true; f->hesitate = 0;
        }
}
static void tank_startle(tank_t *t, float x, float y) {
    tank_emit(TEV_SPOOK, -1);
    t->startled = true; t->startle_x = x; t->startle_y = y; t->startle_cooldown = STARTLE_COOLDOWN;
    for (int i = 0; i < N_FISH_SLOTS; i++) {
        if (!tank_swims(t, i)) continue;
        fish_t *f = &t->fish[i];
        if (tank_dist(f->x, f->y, x, y) < STARTLE_RADIUS) {
            f->stress = fminf(10, f->stress + 2.5f);
            f->trust = fmaxf(0, f->trust - 0.4f);
        }
    }
    spook_visitors(t, x, y);
    shrimp_scatter(t, x, y, STARTLE_RADIUS);
    tank_crab_scare(t, x);                       /* the crab feels the knock anywhere on the glass: it runs for cover (0.3.9) */
}
bool tank_shrimp_hit(const tank_t *t, float x, float y) {
    if (!tank_crit_in(t, SD_ITEM_SHRIMP)) return false;
    for (int i = 0; i < t->shrimp_n; i++)
        if (tank_dist(t->shrimp[i].x, t->shrimp[i].y, x, y) <= SHRIMP_TAP_R) return true;
    return false;
}
int tank_shrimp_tap(tank_t *t, float x, float y) {
    tank_handled(t);
    if (t->shrimp_tap_t > TAP_WINDOW) t->shrimp_taps = 0;
    if (t->shrimp_taps < 255) t->shrimp_taps++;
    t->shrimp_tap_t = 0;
    if (t->shrimp_taps == 3) tank_startle(t, x, y);
    return t->shrimp_taps;
}
void tank_touch_tap(tank_t *t, float x, float y) {
    tank_handled(t);
    if (t->tool != TOOL_HAND) return;            /* a tool in hand: no feed, no light, no startle - DONE first (2026-10-04) */
    if (y - tank_glass_top(x) < FEED_ZONE_Y) { tank_feed(t, x, 3); return; }     /* surface tap = feed (the bowl's surface is its top glass) */
    if (t->tap_burst_t > TAP_WINDOW) t->tap_count = 0;
    t->tap_count++; t->tap_burst_t = 0; t->tap_x = x; t->tap_y = y;
    if (t->tap_count == 1) t->tap_lit = t->press_known ? t->press_lit : !t->night;   /* (0.4.4) the light before this burst's first PRESS */
    t->press_known = false;
    tank_emit(TEV_TAP, -1);
    if (t->startled) {                              /* chasing: keep them spooked */
        t->startle_x = x; t->startle_y = y; t->startle_cooldown = STARTLE_COOLDOWN;
        for (int i = 0; i < N_FISH_SLOTS; i++) if (tank_swims(t, i)) t->fish[i].stress = fminf(10, t->fish[i].stress + 0.6f);
        spook_visitors(t, x, y);
        shrimp_scatter(t, x, y, STARTLE_RADIUS);
    } else if (t->tap_count >= 3) tank_startle(t, x, y);   /* aggressive: engage */
}

/* per-frame bookkeeping for the touch state machine */
static void touch_tick(tank_t *t, float dt) {
    t->tap_burst_t += dt;
    t->shrimp_tap_t += dt;
    if (t->still_hush > 0) t->still_hush -= dt;
    /* two taps then a pause: the light (MANUAL, the default; in settings'
       AUTO the idle rule owns it - 2026-09-15: the old always-on override
       rode in the save and froze a tank in permanent day) */
    if (!t->startled && t->tap_count == 2 && t->tap_burst_t > TAP_WINDOW) {
        if (!t->light_auto) {
            t->light_manual_off = !t->light_manual_off;
            if (t->light_manual_off) t->light_tip_seen = true;   /* the first time: the notice says what happened (2026-10-03) */
        } else if (t->tap_lit) {                    /* (0.4.4, abumaia) AUTO: out at once - the idle rule's own dark, so the cue, the kept
                                                       light and the dark-holds-notices rule all see it; the next touch lights it as ever.
                                                       A dark tank's taps only wake it. No LIGHTS OUT notice: its words are MANUAL's */
            t->idle_s = (float)t->light_idle_s + 1;
            t->still_hush = STILL_HUSH_S;
        }
        t->tap_count = 0;
    }
    if (t->tap_count >= 3 && t->tap_burst_t > TAP_WINDOW) t->tap_count = 0;
    if (t->startled) {
        t->startle_cooldown -= dt;
        if (t->startle_cooldown <= 0) { t->startled = false; t->tap_count = 0; }
    }
    if (t->hold_active) {                           /* calm presence earns trust */
        float was = t->hold_time;
        t->hold_time += dt;
        bool draw_begins = was < HOLD_ATTRACT_S && t->hold_time >= HOLD_ATTRACT_S;
        if (draw_begins) {                          /* the ring starts on the side the company comes from, and either way */
            float sx = 0, sy = 0;
            for (int i = 0; i < t->n_fish; i++) { sx += t->fish[i].x - t->hold_x; sy += t->fish[i].y - t->hold_y; }
            t->hold_ph = atan2f(sy, sx); t->hold_dir = tank_randf(t, 0, 1) < 0.5f ? -1 : 1; t->hold_turn_s = tank_randf(t, 12, 26);
        } else if (t->hold_time > HOLD_ATTRACT_S) {
            t->hold_ph = norm_ang(t->hold_ph + t->hold_dir * HOLD_RING_W * dt);
            if ((t->hold_turn_s -= dt) <= 0) { t->hold_dir = (int8_t)-t->hold_dir; t->hold_turn_s = tank_randf(t, 12, 26); }   /* a while one way, then back */
        }
        for (int i = 0; i < t->n_fish; i++) {
            fish_t *f = &t->fish[i];
            if (f->away) continue;
            float d = tank_dist(f->x, f->y, t->hold_x, t->hold_y);
            if (d < HOLD_RADIUS) {
                /* 0.3.6: the base rate is slower than it was (0.02/s, 2026-09-04
                 * .. 0.3.5) and a hitched seahorse doubles it - "twice as fast"
                 * on its shop row. What it adds over the base is its tally. */
                float rate = TRUST_PER_S * (t->sh_hitched ? SEAHORSE_TRUST_X : 1.0f);
                float was_t = f->trust;
                f->trust = fminf(10, f->trust + dt * rate);
                if (t->sh_hitched) t->sh_trust_passed += fmaxf(0, (f->trust - was_t) - fminf(10 - was_t, dt * TRUST_PER_S));
            }
            /* a hold-approach = a fish that was out in the tank when the
             * settled hold began its draw and then came all the way in.
             * Per FISH (2026-09-15: it was gated on the per-hold flag below,
             * so only the first arrival - always the fastest, highest-trust
             * pair - could ever get it; the other two came in hold after
             * hold and were never credited), and only for a fish that
             * actually travelled (same day: a fish already sitting under the
             * finger used to be credited at 1.5 s without moving). The
             * tank's hold_approaches counter still counts the hold once. */
            if (draw_begins) f->hold_far = d >= HOLD_APPROACH_FROM;
            if (f->hold_far && d < HOLD_APPROACH_AT) {
                if (!(f->ms_bits & MS_FIRST_HOLD_APPROACH)) { f->ms_bits |= MS_FIRST_HOLD_APPROACH; t->ms_new = true; }   /* (SB-1: saved at once) */
                if (!t->hold_approached) { t->hold_approached = true; t->hold_approaches++; tank_emit(TEV_INVESTIGATE, i); }
            }
        }
    } else {
        t->hold_time = 0; t->hold_approached = false;
        for (int i = 0; i < t->n_fish; i++) t->fish[i].hold_far = false;
    }
    if (t->greet_timer > 0) t->greet_timer -= dt;
    /* courtship episodes: while progression says an arrival is close, the
     * pair circles the reef for a few seconds every minute or so - frequent
     * enough to notice across a couple of check-ins, rare enough to feel
     * like something glimpsed rather than an indicator */
    if (t->spawning && t->court_a >= 0 && t->court_b >= 0) {
        /* the spawning (2026-09-24): no episode clock - the pair circles in
         * the grass until the fry comes, lit or dark. The clock that counts
         * is the time BOTH spend in the fronds (a parent still swimming down,
         * or begging, holds it); the bubbles mark their arrival. */
        float sx, sy, sr; court_site(t, &sx, &sy, &sr);
        const fish_t *a = &t->fish[t->court_a], *b = &t->fish[t->court_b];
        if (tank_dist(a->x, a->y, sx, sy) < sr + SPAWN_NEAR_PX && tank_dist(b->x, b->y, sx, sy) < sr + SPAWN_NEAR_PX) {
            if (t->spawn_danced == 0) tank_court_puff(t, 2);
            t->spawn_danced += dt;
        }
        t->court_active = 0;
    } else if (t->courting && !t->night) {
        if (t->court_active > 0) t->court_active -= dt;
        else if ((t->court_cool -= dt) <= 0) {
            t->court_active = tank_randf(t, 6, 9);
            t->court_cool = tank_randf(t, 40, 90);
            tank_court_puff(t, 2);                  /* a flirt of bubbles, from the grass */
        }
    } else t->court_active = 0;
    /* a tool nobody has used for a while goes back in the box */
    if (t->tool && !t->drag_active && (t->tool_idle += dt) > TOOL_IDLE_S) t->tool = TOOL_HAND;
    /* a lifted finger ends the wipe/slash stroke (platform re-asserts while down) */
    if (!t->drag_active) {
        t->drag_has_prev = false; t->drag_dist = 0;
        t->slash_armed = t->slash_engaged = t->slash_cut = false;
        t->slash_h = t->slash_v = 0;
    }
    t->drag_active = false;
}

void tank_handled(tank_t *t) { t->idle_s = 0; t->still_hush = 0; }
void tank_moved(tank_t *t) { if (t->still_hush <= 0) tank_handled(t); }
void tank_touch_press(tank_t *t) { t->press_lit = !t->night; t->press_known = true; }

void tank_toggle_light(tank_t *t) {
    /* the first toggle takes over from the idle rule AND flips the light
       (the on/off cue comes from tank_tick, where the flip lands) */
    if (!t->light_override) { t->light_override = true; t->light_on = t->night; }
    else t->light_on = !t->light_on;
}

void tank_light_auto(tank_t *t) { t->light_override = false; }
bool tank_light_off(const tank_t *t) {       /* (0.4.2) tank.h: night, or a boot's dark before its first tick */
    return t->night || (!t->light_override && !t->hold_light && !t->light_auto && t->light_manual_off);
}

bool tank_light_off_kept(const tank_t *t) {  /* (tank.h) tank_tick's rule for night, without hold_light */
    return t->light_override ? !t->light_on : t->light_auto ? t->idle_s > (float)t->light_idle_s : t->light_manual_off;
}

/* the worn tank's way up (tank.h) */
bool tank_screen_turned(const tank_t *t) { return TANK_WORN && t->screen_turned; }
void tank_screen_set(tank_t *t, bool turned) { t->screen_turned = TANK_WORN && turned; }
int tank_orient(tank_t *t, int live_q) {
    if (!t->orient_lock) t->orient_q = (uint8_t)TANK_QUARTER(live_q);
    return t->orient_q;
}
void tank_quarter_from_upright(int q, float *x, float *y) {
    float ux = *x, uy = *y;
    switch (TANK_QUARTER(q)) {
    case 1: *x = uy; *y = TANK_W - 1 - ux; break;             /* turned clockwise: the glass's left edge is the picture's floor */
    case 2: *x = TANK_W - 1 - ux; *y = TANK_H - 1 - uy; break;
    case 3: *x = TANK_H - 1 - uy; *y = ux; break;
    default: break;
    }
}
void tank_quarter_to_upright(int q, float *x, float *y) {
    float tx = *x, ty = *y;
    switch (TANK_QUARTER(q)) {
    case 1: *x = TANK_W - 1 - ty; *y = tx; break;
    case 2: *x = TANK_W - 1 - tx; *y = TANK_H - 1 - ty; break;
    case 3: *x = ty; *y = TANK_H - 1 - tx; break;
    default: break;
    }
}
void tank_orient_lock(tank_t *t, bool lock) { t->orient_lock = lock; }

const int LIGHT_IDLE_CHOICES[LIGHT_IDLE_N] = { 5, 15, 30, 60, 180, 300, 600, 1800 };
int tank_light_choice(const tank_t *t) {
    if (!t->light_auto) return 0;
    int best = 0;
    for (int i = 1; i < LIGHT_IDLE_N; i++)
        if (abs(LIGHT_IDLE_CHOICES[i] - t->light_idle_s) < abs(LIGHT_IDLE_CHOICES[best] - t->light_idle_s)) best = i;
    return best + 1;
}
void tank_light_choice_set(tank_t *t, int choice) {
    if (choice < 0) choice = 0;
    if (choice > LIGHT_IDLE_N) choice = LIGHT_IDLE_N;
    t->light_auto = choice > 0;
    if (choice > 0) t->light_idle_s = LIGHT_IDLE_CHOICES[choice - 1];
    t->light_manual_off = false;
}

void tank_scatter_food(tank_t *t, int n) {
    for (int i = 0; i < MAX_FOOD && n > 0; i++) {
        if (t->food[i].alive) continue;
        t->food[i].alive = true; t->food[i].from_player = false;
        t->food[i].x = tank_randf(t, TANK_FX0 + 25, TANK_FX1 - 25);
        t->food[i].y = tank_glass_top(t->food[i].x) + tank_randf(t, 6, 20);
        t->food[i].age = 0; t->food[i].floor_s = 0; t->food[i].nibbled = 0;
        n--;
    }
}

/* see tank.h: dark-screen physiology only, rates per real hour of sleep */
#define SLEEP_HUNGER_PER_H 0.8f    /* fed -> ravenous over ~7 h of sleep */
#define SLEEP_ENERGY_PER_H 2.0f
#define SLEEP_STRESS_PER_H 2.0f
#define SLEEP_SLICE_S      300.0f  /* the night's growth and grazing interleave at this grain */
void tank_tick_sleep(tank_t *t, float seconds) {
    if (seconds <= 0) return;
    float h = seconds / 3600.0f;
    t->clock += seconds;
    for (int i = 0; i < t->n_fish; i++) {
        fish_t *f = &t->fish[i];
        if (f->away) continue;                              /* (living its night next door) */
        f->hunger = clampf(f->hunger + SLEEP_HUNGER_PER_H * h, 0, 10);
        f->energy = clampf(f->energy + SLEEP_ENERGY_PER_H * h, 0, 10);
        f->stress = clampf(f->stress - SLEEP_STRESS_PER_H * h, 0, 10);
        f->speed = 0; f->target_speed = 0; f->bored = 0; f->breather = 0;  /* a night's sleep is a fresh start */
        f->goal_age += seconds; f->ask_age += seconds;  /* wake re-asks the advisor at once */
    }
    t->idle_s = 0; t->still_hush = 0;                   /* the wake press is handling: lights up */
    for (int i = 0; i < MAX_FOOD; i++)                  /* overnight pellets go stale */
        if (t->food[i].alive && (t->food[i].age += seconds) > 45) t->food[i].alive = false;
    coral_grow(t, seconds);
    cluster_grow(t, seconds);
    shrimp_sleep(t, seconds);
    if (tank_crit_in(t, SD_ITEM_SEAHORSE)) { t->sh_s += seconds; t->sh_snack_cool = fmaxf(0, t->sh_snack_cool - seconds); }   /* days with the keeper run through the night */
    if (tank_crit_in(t, SD_ITEM_CRAB)) t->cr_full = fmaxf(0, t->cr_full - seconds);   /* hungry again by the morning */
    if (tank_crit_in(t, SD_ITEM_OCTOPUS)) { octopus_age(t, seconds); if (g_oc_owner == t) octopus_sleep(seconds); else t->oc_sleep_owed += seconds; }   /* THE OCTOPUS grows through the night; its find's wait runs too */
    if (tank_crit_in(t, SD_ITEM_CRAB)) {                 /* the crab's next find: its wait runs asleep too; one held up when the tank slept is due again at the wake */
        if (t->cr_find > 0) { t->cr_find = 0; t->cr_find_cool = 0; }
        else t->cr_find_cool = fmaxf(0, t->cr_find_cool - seconds);
    }
    /* the garden grows fastest in a dark, untended tank: waking to a taller
     * canopy and film on the glass is the morning chore. The night is lived
     * a SLEEP_SLICE_S at a time - the grass and the film grow, then the
     * snail and the urchin eat into what grew (2026-10-02: one pass for the
     * whole night let the snail eat only the film from before it, and the
     * night's growth all landed after) - the same whether the span comes in
     * one call (a boot after a power-off) or many (the naps). */
    for (float left = seconds; left > 0; left -= SLEEP_SLICE_S) {
        float dt = left < SLEEP_SLICE_S ? left : SLEEP_SLICE_S;
        veg_grow(t, dt / VEG_GROW_SLEEP_S);
        /* film steps go through the same accumulator the awake tick uses:
         * (int)(30 / 120) is 0 - the truncation that had quietly stopped every
         * bit of algae from forming overnight (2026-09-04). Nothing is banked
         * past the slice: the awake tick once paid a long sleep's overflow out
         * a step per frame, film refilling under the keeper's wipe (2026-09-29). */
        t->algae_acc += dt;
        int steps = (int)(t->algae_acc / ALGAE_STEP_SLEEP_S);
        t->algae_acc -= steps * ALGAE_STEP_SLEEP_S;
        tank_grow_algae(t, steps);
        snail_sleep(t, dt);
        urchin_sleep(t, dt);
    }
}

/* the schema's 3 x 2 zone grid (advisor_core.c encodes the same), 0..5 */
static int zone_of(float x, float y) {
    int col = (int)(x / (TANK_W / 3.0f)); if (col > 2) col = 2; if (col < 0) col = 0;
    int row = (int)(y / (TANK_BOT / 2.0f)); if (row > 1) row = 1; if (row < 0) row = 0;
    return row * 3 + col;
}

/* ---- goal → target point + cruise speed (prototype targetForGoal, x0.55) ---- */
typedef struct { float x, y, speed; bool valid; } target_t;

/* `goal` is normally f->goal.id; the hesitation glance asks for the runner-up's
 * target, in which case nothing is mutated (no dart burst is started). */
/* ---- the tank link's doors (0.4, docs/tank-link-0.4.md) ----
 * A visit is EXPLORE resolving its destination, never a goal of its own: the
 * model still decides. A home fish exploring counts a linked neighbor as a
 * zone, stale until it has been there (door_seen), so an explorer heads for an
 * open door now and then; a visitor's explorations lean more and more toward
 * its home door the longer it is away (DOOR_HOME_PULL_*). The tank link
 * (tank_link.c) does the rest at the glass. */
#define DOOR_STALE_S        45.0f   /* a neighbor visited this recently is not stale */
#define DOOR_HOME_PULL_S    45.0f   /* a visitor's pull home starts after this long ... */
#define DOOR_HOME_FULL_S    300.0f  /* ... and is certain this long after that (5 min) */
#define DOOR_REACH_PX       30.0f   /* at the glass: asks (home) / passes (a visitor going home) */
#define DOOR_BOLT_SPEED     85.0f   /* px/s for its door, spooked: a flight (a startled fish bolts 55-90) */
#define DOOR_SWIM_SPEED     38.0f   /* px/s through the doorway: ~44 px from asking to gone in ~1.2 s */
static float door_glass_x(int e) { return e == 0 ? tank_glass_x0(DOOR_Y) : tank_glass_x1(DOOR_Y); }
static bool door_choose(tank_t *t, fish_t *f, int idx) {
    float p = 0; int e = -1;
    if (f->door != DOOR_NONE) return false;                     /* in a doorway already: that is decided (2026-10-05: explore picked again under a PASSING fish and turned it round, 9 of 25 accepted crossings on the boards) */
    if (tank_is_visitor(idx)) {                                 /* home: the door it came in by */
        int k = idx - N_FISH_MAX, de = f->door_edge;
        if (!t->door_open[de]) return false;
        if (t->courting && (idx == t->court_a || idx == t->court_b) && !f->homeward) return false;   /* courting here: home can wait */
        float away = (float)(t->clock - t->vis_since[k]);
        p = clampf((away - DOOR_HOME_PULL_S) / DOOR_HOME_FULL_S, 0, 1); e = de;
    } else {
        for (int k = 0; k < 2; k++) {
            if (!t->door_open[k] || t->clock < f->door_refused || t->clock - f->door_seen < DOOR_STALE_S) continue;
            float pk = 0.45f + f->curiosity * 0.03f;            /* the stalest place there is: a good chance, more for the curious */
            if (e < 0 || (xr(t) & 1)) { e = k; p = pk; }
        }
    }
    if (e < 0 || tank_randf(t, 0, 1) >= p) return false;
    f->door = DOOR_HEADING; f->door_edge = (int8_t)e;
    return true;
}
static target_t door_target(const tank_t *t, const fish_t *f) {
    float gx = door_glass_x(f->door_edge), in = f->door_edge == 0 ? 22 : -22;
    target_t tg = { gx + in, DOOR_Y + sinf(f->wander) * DOOR_BAND_H * 0.2f, 30, true };
    (void)t; return tg;
}

#ifdef TANK_P4
/* THE HOME TANK'S PACE (0.4.3; Strato 11-21 on the 10.1: "with the larger screens, the fish move pretty slowly ...
   especially when the user taps and holds and the fish are far, they swim toward the finger too slowly ... the fish
   would be able to see the bigger environment in real life and feel more comfortable picking up speed"). Every speed
   here is the pocket tanks' px/s, and this water is three of them wide: a cruise that crossed the 1.8 in 20 s took a
   minute here. So a fish with far to go picks up its pace with the distance and eases back to the pocket's own speed
   as it nears: speed x (1 + k x smooth((d - near) / (far - near))). What it does is still the model's; a rest, a
   hover at the grass, a place at the finger, a hesitation are all NEAR and stay as slow as they were. The flights
   (a startle, a dart, the famine's dash, a bolt for a door) are fast already and are left alone.
   The energy a swim costs is counted at the pocket's speed (g_pace_now), so the home tank's fish tire no sooner. */
#define PACE_NEAR       120.0f   /* px: nearer than this, the pocket's speed */
#define PACE_FAR        480.0f   /* px: the full pace from here out */
#define PACE_K_CRUISE   1.3f     /* a goal's swim (explore, home to rest, to a friend, a door): up to 2.3x */
#define PACE_K_TIRED    0.6f     /* home to rest, to the fronds for a breather: up to 1.6x - a tired swim stays a tired swim */
#define PACE_K_FOOD     0.6f     /* to a pellet: up to 1.6x, never past the famine's dash */
#define PACE_FOOD_MAX   115.0f
#define PACE_K_HOLD     1.6f     /* to a held finger: up to 2.6x */
#define PACE_HOLD_NEAR  170.0f   /* (where the pocket's far swim tops out) */
#define PACE_HOLD_FAR   650.0f
#define PACE_HOLD_MAX   110.0f
#define PACE_GLANCE_S   0.5f     /* the glance: the longest wait before one ... */
#define PACE_GLANCE_V0  14.0f    /* ... none at this speed or under (the pocket's own), */
#define PACE_GLANCE_V1  36.0f    /* all of it from this speed up */
static bool  g_pace_on = true;                 /* (the director's `pace off`: the pocket's speeds, to compare on the glass) */
void tank_big_look(bool part_turn) { tank_debug_look_old(part_turn); }   /* (the director's `look on`: THE LOOK BACK, SIDE-ON's control) */
bool tank_big_look_on(void) { return tank_debug_look_old_on(); }
static float g_pace_now[N_FISH_SLOTS];         /* this tick's factor for each fish (1 = the pocket's speed) */
void tank_big_pace(bool on) { g_pace_on = on; }
bool tank_big_pace_on(void) { return g_pace_on; }
static bool big_glance_kept(const tank_t *t, int idx) {   /* where the pocket's glance is part of how a fish keeps its place: left as it is */
    const fish_t *f = &t->fish[idx];
    if (f->hold_call) return true;                                                /* answering a finger: its place on the ring is kept by the glance */
    if ((t->courting || t->spawning || t->court_active > 0) && (idx == t->court_a || idx == t->court_b)) return true;   /* a courtship's circle */
    if (f->door == DOOR_HEADING || f->door == DOOR_ASKED || f->door == DOOR_PASSING) return true;   /* a doorway: the link's own timing */
    return false;
}
float tank_big_glance_wait(const tank_t *t, int idx) {   /* s the way must lie behind before this fish glances (0 = at once, the pocket's) */
    if (!g_pace_on || idx < 0 || idx >= N_FISH_SLOTS) return 0;
    const fish_t *f = &t->fish[idx];
    if (big_glance_kept(t, idx)) return 0;
    return PACE_GLANCE_S * clampf((f->speed - PACE_GLANCE_V0) / (PACE_GLANCE_V1 - PACE_GLANCE_V0), 0, 1);
}
static float big_pace(float d, float near, float far, float k) {
    if (!g_pace_on || d <= near) return 1;
    float u = d >= far ? 1 : (d - near) / (far - near);
    return 1 + k * u * u * (3 - 2 * u);
}
#endif
static target_t target_for_goal(tank_t *t, int idx, goal_id_t goal, bool glance) {
    fish_t *f = &t->fish[idx];
    const float tm = anim(t);
    target_t tg = {
        f->x + cosf(f->heading + sinf(f->wander) * 0.8f) * 50,
        f->y + sinf(f->heading + cosf(f->wander * 0.7f) * 0.45f) * 39,
        lerpf(12, 23, f->bold) * (1 - f->lazy * 0.35f), true,
    };
    if (!glance && (f->door == DOOR_HEADING || f->door == DOOR_ASKED)) return door_target(t, f);   /* on its way to a door */
    switch (goal) {
    case GOAL_SEEK_FOOD: {
        float d; int i = tank_nearest_food(t, f, &d);
        if (i >= 0) {
            /* hunger governs pursuit aggression regardless of which brain set
             * the goal: a peckish fish saunters (~0.75x), a starving one
             * charges (~1.3x) and barely brakes on approach */
            float h = clampf(f->hunger / 10.0f, 0, 1);
            float slow = clampf(d / 60, 0.4f + h * 0.35f, 1);
            tg.x = t->food[i].x; tg.y = t->food[i].y;
            tg.speed = lerpf(29, 62, f->bold) * slow * (0.75f + h * 0.55f);
            return tg;   /* skip the margin clamp: pellets rest at the floor */
        }
        tg.valid = false;
        break;
    }
    case GOAL_FLEE_SHADOW: {
        /* the roaming shadow was removed 2026-09-13; the token stays in the
         * frozen schema (the state line always reads `shadow none`, which the
         * model was trained on). If it still says flee, the fish bolts away
         * from the surface centre - the old no-shadow fallback. */
        float sx = TANK_W * 0.5f, sy = -60;
        float away = atan2f(f->y - sy, f->x - sx);
        tg.x = f->x + cosf(away) * 105; tg.y = f->y + sinf(away) * 83;
        tg.speed = lerpf(51, 83, f->bold);
        break;
    }
    case GOAL_VISIT_BUBBLES:
        /* each visitor keeps its own lane: a per-fish phase and radius, so
         * four fish orbit the column instead of stacking on one point */
        tg.x = t->bubble_x + sinf(tm * 1.2f + f->wander + idx * 1.9f) * (26 + idx * 6);
        tg.y = t->bubble_y - 74 + cosf(tm * 0.8f + f->wander + idx * 1.3f) * (34 + idx * 6);
        tg.speed = 23;
        break;
    case GOAL_FOLLOW_FRIEND: {
        float d; int i = tank_nearest_friend(t, idx, &d);
        if (i >= 0) {
            const fish_t *fr = &t->fish[i];
            float ang = atan2f(f->y - fr->y, f->x - fr->x) + sinf(tm + f->wander) * 0.35f;
            tg.x = fr->x + cosf(ang) * 54; tg.y = fr->y + sinf(ang) * 34;   /* a body length off, not on top */
            tg.speed = clampf(d - 40, 10, 42);
        } else tg.valid = false;
        break;
    }
    case GOAL_REST:
        tg.x = t->reef_x + 13 + f->rest_dx;
        tg.y = TANK_BOT - 50 + f->rest_dy;
        tg.speed = 6 + f->bold * 4;
        break;
    case GOAL_DART_PLAY:
        if (glance) { tg.valid = false; break; }
        if (f->dart_timer <= 0) {
            rand_water(t, 38, 40, TANK_BOT - 64, &f->dart_x, &f->dart_y);
            f->dart_timer = tank_randf(t, 0.8f, 1.5f);
        }
        tg.x = f->dart_x; tg.y = f->dart_y;
        tg.speed = lerpf(65, 95, f->bold);
        break;
    case GOAL_INSPECT_REEF: {
        float rx, ry; tank_reef_spot(t, &rx, &ry);   /* the reef cluster, once there is one */
        tg.x = rx + sinf(tm * 0.65f + f->wander + idx * 1.7f) * (39 + idx * 4);
        tg.y = ry - REEF_ORBIT_UP + cosf(tm * 0.8f + f->wander + idx * 1.1f) * (15 + idx * 4);
        tg.speed = 15 + f->curiosity * 1.7f;
        break;
    }
    case GOAL_EXPLORE: {
        /* a destination, not a drift (2026-09-14). Before this, explore was
         * the wander target above - 50 px ahead of the nose with a wobble -
         * a random walk that never left the neighbourhood, so an explore
         * decision looked like idling (Strato: "they don't explore the tank
         * very much"). Now the fish picks the zone it has seen least recently
         * (one of the two stalest, so two explorers don't take the same line),
         * cruises to a point inside it, and on arrival picks the next. The
         * model still owns the goal; this is the reflex layer resolving the
         * concrete target, as it does for every other goal. */
        if (glance) { if (!f->explore_set) tg.valid = false; else { tg.x = f->explore_x; tg.y = f->explore_y; } break; }
        if (!f->explore_set || tank_dist(f->x, f->y, f->explore_x, f->explore_y) < 26) {
            if (door_choose(t, f, idx)) { f->explore_set = false; return door_target(t, f); }   /* next door, this time */
            int cur = zone_of(f->x, f->y), best = -1, second = -1;
            for (int z = 0; z < 6; z++) {
                if (z == cur) continue;
                if (best < 0 || f->zone_seen[z] < f->zone_seen[best]) { second = best; best = z; }
                else if (second < 0 || f->zone_seen[z] < f->zone_seen[second]) second = z;
            }
            int z = (second >= 0 && (xr(t) % 3) == 0) ? second : best;
            int col = z % 3, row = z / 3;
            f->explore_x = tank_randf(t, col * (TANK_W / 3.0f) + 40, (col + 1) * (TANK_W / 3.0f) - 40);
            f->explore_y = tank_randf(t, row * (TANK_BOT / 2.0f) + 42, (row + 1) * (TANK_BOT / 2.0f) - 40);
#if defined(TANK_ROUND) || defined(TANK_CORNER_R)
            tank_glass_clamp(&f->explore_x, &f->explore_y, 44);   /* a zone's corner is outside the bowl */
#endif
            f->explore_set = true;
        }
        /* the wander wobble bends the line so it reads as a swim, not a bee-line */
        tg.x = f->explore_x + sinf(f->wander) * 18;
        tg.y = f->explore_y + cosf(f->wander * 0.7f) * 12;
        break;
    }
    default: if (glance) tg.valid = false; break;
    }
    float m = 23;
#ifdef TANK_ROUND
    tank_glass_clamp(&tg.x, &tg.y, m + 4);
#else
    tg.x = clampf(tg.x, m, TANK_W - m);
    tg.y = clampf(tg.y, m + 9, TANK_H - m);
    corner_clamp(&tg.x, &tg.y, m + 4);
#endif
    return tg;
}

static float wall_avoidance(const fish_t *f, bool *hit) {
    const float m = 34;
    float vx = 0, vy = 0;
#ifdef TANK_ROUND                                          /* the bowl: away from the glass along its radius, and up off the floor */
    float dx = f->x - TANK_RAD, dy = f->y - TANK_RAD, d = sqrtf(dx * dx + dy * dy), gap = TANK_RAD - d;
    if (gap < m && d > 1) { float p = 1 - (gap < 0 ? 0 : gap) / m; vx -= dx / d * p; vy -= dy / d * p; }
    if (f->y > TANK_BOT - m) vy -= 1 - (TANK_BOT - f->y) / m;
#else
    if (f->x < m)          vx += 1 - f->x / m;
    if (f->x > TANK_W - m) vx -= 1 - (TANK_W - f->x) / m;
    if (f->y < m + 6)      vy += 1 - (f->y - 6) / m;
    if (f->y > TANK_H - m) vy -= 1 - (TANK_H - f->y) / m;
#ifdef TANK_CORNER_R                                       /* the watch: in a corner the arc is nearer than either straight wall */
    { float cx, cy, d = corner_in(f->x, f->y, &cx, &cy), gap = TANK_CORNER_R - d;
      if (d > 1 && gap < m) { float p = 1 - (gap < 0 ? 0 : gap) / m; vx -= (f->x - cx) / d * p; vy -= (f->y - cy) / d * p; } }
#endif
#endif
    *hit = (vx != 0 || vy != 0);
    return *hit ? atan2f(vy, vx) : 0;
}

static void eat_nearby_food(tank_t *t, fish_t *f) {
    for (int i = 0; i < MAX_FOOD; i++) {
        if (!t->food[i].alive) continue;
        if (tank_dist(f->x, f->y, t->food[i].x, t->food[i].y) < 12 * f->size + 4) {
            t->food[i].alive = false;
            f->hunger = clampf(f->hunger - 4.3f, 0, 10);
            f->energy = clampf(f->energy + 1.0f, 0, 10);
            f->curiosity = clampf(f->curiosity + 0.5f, 0, 10);   /* was 0.8: a trickle burst
                                                                     re-synced the school's curiosity */
            f->eaten++;
            tank_emit(TEV_EAT, (int)(f - t->fish));
            if (t->food[i].from_player) {
                if (!tank_is_visitor((int)(f - t->fish))) { f->eaten_player++; f->ms_bits |= MS_FIRST_MEAL_FROM_YOU; f->meal_due = true; }   /* (a visitor's keeper is elsewhere: no badge, no pay) */
                if (t->feed_open) { t->player_feedings++; t->feed_open = false; }   /* the gesture became a meal */
            }
            /* post-meal reflex from the prototype */
            if (f->hunger < 2.2f && f->goal.id == GOAL_SEEK_FOOD)
                f->goal.id = (xr(t) & 1) ? GOAL_VISIT_BUBBLES : GOAL_EXPLORE;
            return;   /* one bite per frame: a fish in a cloud of pellets takes
                         them one at a time, so a tank-mate gets a look in */
        }
    }
}

/* a point on the loose ring round a held finger (HOLD_RING_*): wider than tall (a fish swims mostly level),
 * and by a wall or the sand the ring folds onto the open side - smoothly, so a place never jumps across */
static void hold_ring_point(const tank_t *t, float ph, float r, float *x, float *y) {
    float room[4];                                   /* how far the ring may reach: right, down, left, up */
    for (int s = 0; s < 4; s++) {
        float px = t->hold_x + (s == 0 ? r * 1.2f : s == 2 ? -r * 1.2f : 0), py = t->hold_y + (s == 1 ? r * 0.85f : s == 3 ? -r * 0.85f : 0);
        float cx = px, cy = py; tank_glass_clamp(&cx, &cy, 22);
        room[s] = (s & 1) ? fabsf(cy - t->hold_y) : fabsf(cx - t->hold_x);
    }
    float c = cosf(ph), s = sinf(ph);
    if (room[2] < 45 && room[0] >= 45) c = fabsf(c);
    else if (room[0] < 45 && room[2] >= 45) c = -fabsf(c);
    if (room[3] < 40 && room[1] >= 40) s = fabsf(s);
    else if (room[1] < 40 && room[3] >= 40) s = -fabsf(s);
    *x = t->hold_x + c * (c >= 0 ? room[0] : room[2]);
    *y = t->hold_y + s * (s >= 0 ? room[1] : room[3]);
    tank_glass_clamp(x, y, 22);
}
/* SWIM DEPTH (0.3.9.4, docs/swim-depth.md; Strato: the goal and the temperament choose it, no new model): how a
   fish carries out its goal against the back grass. Resting it tucks into the grass (mysiak: "Maybe they could hide
   at least while resting"), inspecting it weaves through, fleeing it hides; it feeds and plays at the bubbles in
   front, where the keeper sees it; exploring mostly in front. A shy fish hides more */
static float depth_roll(const tank_t *t, const fish_t *f, uint32_t salt) {   /* (its own hash, as the lanes': the tank's random stream untouched) */
    uint32_t h = ((uint32_t)(uint64_t)(t->clock * 997.0) ^ (uint32_t)(f->x * 31.0f) * 2654435761u ^ (uint32_t)(f->y * 17.0f) * 40503u ^ salt) * 2654435761u;
    return ((h >> 12) & 0xffff) / 65536.0f;
}
static uint8_t depth_pick(tank_t *t, const fish_t *f, goal_id_t g) {
    (void)t;
    float shy = 1.0f - clampf(f->bold, 0, 1), r = depth_roll(t, f, 0x9e37u), pb, pt;   /* behind, through: the rest IN FRONT */
    switch (g) {
    case GOAL_REST:          pb = 0.30f + 0.25f * shy; pt = 0.45f; break;
    case GOAL_INSPECT_REEF:  pb = 0.15f + 0.15f * shy; pt = 0.55f; break;
    case GOAL_FLEE_SHADOW:   pb = 0.85f; pt = 0.15f; break;
    case GOAL_DART_PLAY:     pb = 0.05f; pt = 0.45f; break;
    case GOAL_EXPLORE: case GOAL_FOLLOW_FRIEND: pb = 0.05f + 0.15f * shy; pt = 0.15f + 0.10f * shy; break;
    default:                 return FISH_DEPTH_FRONT;
    }
    return r < pb ? FISH_DEPTH_BEHIND : r < pb + pt ? FISH_DEPTH_THROUGH : FISH_DEPTH_FRONT;
}
/* ... and against the pieces (phase 2): behind them only in passing - fleeing, poking round the reef, now and then
   exploring; never at rest, never feeding (Strato's D2: a fish behind the castle vanishes, the kids must find it) */
static uint8_t pdepth_pick(tank_t *t, const fish_t *f, goal_id_t g) {
    float shy = 1.0f - clampf(f->bold, 0, 1), r = depth_roll(t, f, 0x7f4au), pb;
    switch (g) {
    case GOAL_FLEE_SHADOW:   pb = 0.85f; break;
    case GOAL_INSPECT_REEF:  pb = 0.40f + 0.20f * shy; break;
    case GOAL_EXPLORE: case GOAL_FOLLOW_FRIEND: pb = 0.15f + 0.25f * shy; break;
    case GOAL_DART_PLAY:     pb = 0.20f; break;
    default:                 return FISH_DEPTH_FRONT;   /* REST, SEEK_FOOD, VISIT_BUBBLES */
    }
    return r < pb ? FISH_DEPTH_BEHIND : FISH_DEPTH_FRONT;
}
/* ... its depths changed to g, p, every piece it is on stays before or behind it as it was (pieces_keep) */
static bool fish_pieces_keep(const tank_t *t, const fish_t *f, int g, int p) {
    float hw = 34 * f->size + 6, hh = 26 * f->size + 6;
    return pieces_keep(t, f->x - hw, f->x + hw, f->y + hh, f->gdepth, f->pdepth, g, p);
}
/* ... clear of every bed of back grass (a frond would pop over or off it if the depth changed here) */
static bool grass_clear(const tank_t *t, const fish_t *f) {
    float hw = 34 * f->size + 6, hh = 26 * f->size + 6;
    for (int b = 0; b < tank_veg_beds(t); b++) {
        if (t->veg_growth[b] < VEG_BARE) continue;   /* (every bed: the sword plant IN FRONT too, 0.3.9.4) */
        float x0, x1, top; int n; tank_veg_bed(t, b, &x0, &x1, &top, &n);
        if (f->x + hw > x0 - 8 && f->x - hw < x1 + 8 && f->y + hh > top) return false;
    }
    return true;
}
/* THE LOOK BACK, SIDE-ON (0.4.3; Strato 11-22, the pocket boards: "the fish are doing the jitter thing ... they turn
   to the glass four or five times in rapid sequence"; then, choosing: "i think we should ditch the 'look' completely
   i dont think it adds much value"). The glance - a part turn of the body toward the glass while the way lies behind
   a fish and its turn is not committed - began the tick the way fell behind and ended the tick it came back, at the
   full turn's rate, and again the moment the way swung behind once more. The rules advisor never showed how often:
   the MODEL keeps fish beside a friend, at the bubbles and the reef, and after food with none in the water - pastimes
   whose point swings round the fish - and with it deciding (--look-report, the 1.8) a fish made 5 to 5.5 part turns
   a minute, in bursts of three or more 0.3 to 0.5 times a fish-minute, up to 25 in a row; main (0.4.2) and 0.4.3
   alike to the last digit (it is 0.3.9's glance); the moving eyes, which slid back with every one, made it read.
   Now, while the way lies behind and the turn is not committed, the body stays SIDE-ON and the swim eases (LOOK_EASE);
   a way that stays behind commits its turn as it always did, once, all the way round. The big screens' rule
   (home-043, THE LOOK BACK, SIDE-ON): ONE rule for every board. The glance stays, exactly as it was, where it has its
   own reason (glance_kept): a reflex's own swim (a finger's ring, a fry's body, a greeting, the famine, a fright - not
   the breather's, only a slow swim to its fronds), a fish answering a finger, a doorway, a courting pair. The eye
   holds ahead meanwhile (the MOVING EYES block). LOOK_EYE_GLANCE (tank.h) 1: the eye alone makes a look now and then
   - after LOOK_DWELL behind, eased out and back, then none for LOOK_REST - where the body no longer does. */
#define LOOK_EASE   0.45f    /* the swim while the way is behind and the body side-on (the glance's: 0.6) */
#if LOOK_EYE_GLANCE
#define LOOK_DWELL  0.25f    /* s the way lies behind before the eye's look begins */
#define LOOK_IN     0.35f    /* s to ease out, */
#define LOOK_OUT    0.45f    /* and back */
#define LOOK_REST   12.0f     /* s after a look, or a turn, before the next (5 s read busy with five fish: 4.75 looks a fish-minute, 12 s: 1.7) */
#endif
static bool g_look_old, g_gaze_hold_off;
void tank_debug_gaze_hold_off(bool on) { g_gaze_hold_off = on; }   /* (the eye's control: it looks back at a way behind, as it did) */
void tank_debug_look_old(bool on) { g_look_old = on; }
bool tank_debug_look_old_on(void) { return g_look_old; }
static bool glance_kept(const tank_t *t, const fish_t *f, int idx, bool reflex_swim, bool through) {
    return g_look_old || reflex_swim || through || f->hold_call ||
           f->door == DOOR_HEADING || f->door == DOOR_ASKED || f->door == DOOR_PASSING ||
           ((t->spawning || t->court_active > 0) && (idx == t->court_a || idx == t->court_b));   /* (the circling, not the days of `courting`) */
}

static void update_fish(tank_t *t, int idx, float dt) {
    fish_t *f = &t->fish[idx];
    /* drives (prototype rates, speed rescaled by the same 0.55) */
    f->hunger    = clampf(f->hunger + dt * (HUNGER_PER_S + f->bold * HUNGER_BOLD_PER_S +
                          (f->goal.id == GOAL_DART_PLAY ? HUNGER_DART_PER_S : 0)), 0, 10);
    /* curiosity: exploring feeds it (prototype) and - new 2026-09-01 -
     * satisfying it SPENDS it: a fish that has reached the bubbles or the
     * reef uses curiosity up there, the way rest restores energy and a meal
     * drops hunger. Before this a fed fish had no sink at all (+0.8 per
     * pellet, nothing ever took it back), so after days the whole school sat
     * at curiosity 9 and the advisor - reading "fed, calm, curious" exactly
     * as trained - parked all four at the bubble column for good. The model
     * still owns the goal; it just sees an honest drive, and the curiosity
     * band is in the re-ask signature so it gets to react. */
    {
        float dc = f->goal.id == GOAL_EXPLORE ? 0.08f : -0.025f;
        if (f->goal.id == GOAL_VISIT_BUBBLES || f->goal.id == GOAL_INSPECT_REEF) {
            bool bub = f->goal.id == GOAL_VISIT_BUBBLES;
            float sx = t->bubble_x, sy = t->bubble_y - 74;
            if (!bub) { tank_reef_spot(t, &sx, &sy); sy -= REEF_ORBIT_UP; }
            bool at = tank_dist(f->x, f->y, sx, sy) < CURIOSITY_SPEND_RADIUS;
            if (at) dc = -CURIOSITY_SPEND_PER_S;
            if (bub && at && !f->at_bubbles) tank_emit(TEV_BUBBLES, idx);   /* arrival at the column: the play cue */
            f->at_bubbles = bub && at;
        } else f->at_bubbles = false;
        f->curiosity = clampf(f->curiosity + dt * dc, 0, 10);
    }
    f->stress    = clampf(f->stress - dt * (f->goal.id == GOAL_REST ? 0.48f : 0.18f), 0, 10);
    /* energy: the prototype's per-second drain (full to empty in ~3 min of
     * cruising) kept the school at energy ~3 - permanently tired, so the
     * advisor never had a fish fit enough to dart and read every content
     * fish as "relaxed": bubbles, reef, follow (2026-09-01 census). Now a
     * fish cruises ~10 min on a full tank and a rest refills it in ~35 s. */
    bool settled = false;                        /* a breather, settled in the fronds */
    if (f->breather > 0) { float bx, by; breather_spot(t, f, idx, &bx, &by); settled = tank_dist(f->x, f->y, bx, by) < BREATHER_NEAR; }
    f->energy    = clampf(f->energy + dt * ((f->goal.id == GOAL_REST || settled) ? 0.30f
#ifdef TANK_P4
                          : -0.012f - f->speed / (g_pace_now[idx] > 1 ? g_pace_now[idx] : 1) / 4000.0f), 0, 10);   /* (THE HOME TANK'S PACE: the pocket's cost) */
#else
                          : -0.012f - f->speed / 4000.0f), 0, 10);
#endif
    /* the breather (see BREATHER_AT): in when spent by day, out with the wind
       back, never over a flight, the famine's begging or the night's own rest */
    bool on_door_duty = f->door != DOOR_NONE || f->homeward || f->bolt_home || f->deported;   /* the tank link (0.4): a doorway is decided; a breather waits */
    if (f->breather > 0) {
        if (f->energy >= BREATHER_TO || t->night || f->goal.id == GOAL_FLEE_SHADOW || (t->ravenous && f->hunger > 6.5f) || on_door_duty) f->breather = 0;
        else f->breather += dt;
    } else if (!t->night && f->energy < BREATHER_AT && f->goal.id != GOAL_FLEE_SHADOW && !(t->ravenous && f->hunger > 6.5f) && !on_door_duty)
        { f->breather = dt; f->gdepth_rest = depth_pick(t, f, GOAL_REST) == FISH_DEPTH_THROUGH ? FISH_DEPTH_THROUGH : FISH_DEPTH_BEHIND; }
    /* SWIM DEPTH: its depth taken up in the clear of every bed (a breather hides at its own); the first one at once
       (a start: the boot show brings the fish in) - and either one only where no piece it is on would pop (0.3.9.7) */
    if (f->gdepth_want == 0xff) { f->gdepth_want = depth_pick(t, f, f->goal.id); if (fish_pieces_keep(t, f, f->gdepth_want, f->pdepth)) f->gdepth = f->gdepth_want; }
    { uint8_t want = f->hold_call ? FISH_DEPTH_FRONT : f->breather > 0 ? f->gdepth_rest : f->gdepth_want;   /* (a finger's call: in sight - through the
                                                                         seagrass if it must, never through a piece) */
      if (f->gdepth != want && (f->hold_call || grass_clear(t, f)) && fish_pieces_keep(t, f, want, f->pdepth)) f->gdepth = want; }
    if (f->pdepth_want == 0xff) { f->pdepth_want = pdepth_pick(t, f, f->goal.id); if (fish_pieces_keep(t, f, f->gdepth, f->pdepth_want)) f->pdepth = f->pdepth_want; }
    { uint8_t want = f->hold_call || f->breather > 0 || f->goal.id == GOAL_REST ? FISH_DEPTH_FRONT : f->pdepth_want;
      if (f->pdepth != want && fish_pieces_keep(t, f, f->gdepth, want)) f->pdepth = want; }
    /* a canopy is a place to hide: a fish inside one calms faster (below) */
    bool hidden = false;
    for (int b = 0; b < tank_veg_beds(t) && !hidden; b++)
        hidden = t->veg_growth[b] >= VEG_BARE && veg_inside(t, b, f->x, f->y);
    /* vegetation comfort (2026-09-04 rework: fish LIKE cover). Three regimes,
     * each seeking its own equilibrium against the natural decay above:
     *  - SMOTHERED: the second-tallest bed past VEG_SMOTHER (85% of the way to
     *    its own ceiling, tank_veg_cap - since 2026-09-23 a bed stops short of
     *    the surface) - at least two beds crowding their ceilings - is the tank
     *    being overrun: real stress, ramping from nothing at 85% to the full
     *    press at 100% (settles ~6-7 with every bed at its ceiling). One bed
     *    at the ceiling is just a good hiding place, never a stressor.
     *  - BARE: no bed past VEG_BARE - nowhere to hide - is a mild unease
     *    (settles ~1.3) that lifts the moment one tuft regrows.
     *  - otherwise COVER CALMS: stress decays faster the more canopy there is
     *    (up to +0.18/s, doubling the base rate, at a tank full of grass), and
     *    faster again for a fish tucked inside a canopy. */
    {
        float g1 = 0, g2 = 0, gmean = 0;               /* tallest, second tallest */
        int nb = tank_veg_beds(t);
        for (int b = 0; b < nb; b++) {
            float g = t->veg_growth[b];
            gmean += g / nb;                          /* cover calms by real height */
            g /= veg_cap_mean(t, b);                  /* the smother band by fullness */
            if (g > g1) { g2 = g1; g1 = g; } else if (g > g2) g2 = g;
        }
        float over = (g2 - VEG_SMOTHER) / (1.0f - VEG_SMOTHER);
        if (over > 0)
            f->stress = clampf(f->stress + fminf(1, over) * 0.15f * (8.0f - f->stress) * dt, 0, 10);
        else if (g1 < VEG_BARE)
            f->stress = clampf(f->stress + 0.15f * (2.5f - f->stress) * dt, 0, 10);
        else
            f->stress = clampf(f->stress - dt * (0.18f * gmean + (hidden ? 0.18f : 0)), 0, 10);
    }

    f->wander += dt * (0.65f + f->curiosity * 0.04f) + sinf(anim(t) + f->x * 0.01f) * dt * 0.12f;
    if (f->wander >= 62.831853f) f->wander = fmodf(f->wander, 62.831853f);   /* (20 pi: its every multiple is tenths - the lap is seamless;
                                                                                summed for days, a float stopped adding at ~8-12 days and the fish circled) */
    if (f->dart_timer > 0) f->dart_timer -= dt;
    f->goal_age += dt; f->ask_age += dt;
    /* boredom: the same pastime goes stale (a minute to the top); a meal or a
     * night's rest is never boring. A zone the fish has not seen for a while
     * is a small relief - so a real explore across the tank roughly pays for
     * itself, while an orbit at the bubble column or a tail-chase behind a
     * friend only accrues. (A zone boundary under the orbit gives nothing:
     * the zone has to be BORED_ZONE_STALE_S stale.) The new-goal relief is in
     * tank_tick where goals change. The band is in state_signature, so a fish
     * crossing into "bored" is re-asked - and the v4 model reads the value. */
    {
        goal_id_t g = f->goal.id;
        bool leisure = g == GOAL_VISIT_BUBBLES || g == GOAL_FOLLOW_FRIEND || g == GOAL_INSPECT_REEF ||
                       g == GOAL_DART_PLAY || g == GOAL_EXPLORE || (g == GOAL_REST && !t->night);
        f->bored = clampf(f->bored + dt * (leisure ? BORED_PER_S : -BORED_RELIEF_PER_S), 0, 10);
        int z = zone_of(f->x, f->y);
        if (z != f->zone_last) {
            if (f->zone_last >= 0 && t->clock - f->zone_seen[z] > BORED_ZONE_STALE_S)
                f->bored = clampf(f->bored - BORED_NEW_ZONE, 0, 10);
            f->zone_last = (int8_t)z;
        }
        f->zone_seen[z] = t->clock;
    }

    /* the doors: a visitor told home heads for its door; at the glass a home
       fish asks (tank_link offers it next door), a visitor going home passes */
    /* a parent following its fry home (phase 5): behind it while it is still
       here, then the door - never ahead of it */
    int follow = -1;
    if (f->follow_uid) {
        for (int k = 0; k < N_VISIT_MAX && follow < 0; k++)
            if (t->vis_used[k] && t->fish[N_FISH_MAX + k].uid == f->follow_uid) follow = N_FISH_MAX + k;
        if (follow < 0) f->follow_uid = 0;               /* through: now its own turn */
        else if (f->door == DOOR_HEADING) f->door = DOOR_NONE;
    }
    if (f->homeward && follow < 0 && f->door == DOOR_NONE && t->door_open[f->door_edge]) f->door = DOOR_HEADING;
    if ((f->door == DOOR_HEADING || f->door == DOOR_ASKED) && !t->door_open[f->door_edge]) f->door = DOOR_NONE;   /* the door closed */
    if (f->door == DOOR_HEADING && fabsf(f->x - door_glass_x(f->door_edge)) < DOOR_REACH_PX && fabsf(f->y - DOOR_Y) < DOOR_BAND_H / 2)
        f->door = tank_is_visitor(idx) ? DOOR_PASSING : DOOR_ASKED;
    if (f->door == DOOR_ENTERING && fabsf(f->x - door_glass_x(f->door_edge)) > 46) f->door = DOOR_NONE;   /* in: a fish of this tank's water again */
    if (f->door == DOOR_PASSING && f->speed < 20) f->speed = 20;   /* accepted: off it goes (it may be hovering, facing in) */
    bool through = f->door == DOOR_PASSING || f->door == DOOR_ENTERING;

    target_t tg = target_for_goal(t, idx, f->goal.id, false);
    /* fish prefer shallow climb/dive angles while cruising; full vertical
     * agility stays available for urgent goals */
    bool agile = f->goal.id == GOAL_FLEE_SHADOW || f->goal.id == GOAL_DART_PLAY;
    float desired = atan2f((tg.y - f->y) * (agile ? 1.0f : 0.72f), tg.x - f->x);
    if (through) {                                          /* straight through the doorway: out, or in */
        bool out = f->door == DOOR_PASSING;
        bool left = f->door_edge == 0;
        desired = (out == left) ? 3.14159265f : 0.0f;
        desired += (DOOR_Y - f->y) * 0.004f;                /* (a little toward the band's middle) */
        /* a fish swims the way it FACES, and its facing changes only by a
           committed turn: one hovering at the door facing in would swim on
           in, whatever the heading says (2026-10-05: accepted fish on the
           boards turned back). Through a doorway the turn is committed at
           once - the U-turn shows, then the swim follows. */
        int8_t want = (out == left) ? -1 : 1;
        if (f->facing != want) { f->facing = want; f->behind = -1.3f; }   /* (update_fish's TURN_SETTLE) */
    }
    /* final food approach: let the fish dip to the floor for the pellet
     * instead of hovering above it on wall-avoidance (the "staring" bug) */
    bool final_approach = f->goal.id == GOAL_SEEK_FOOD &&
                          tank_dist(f->x, f->y, tg.x, tg.y) < 40;
    bool hit; float push = wall_avoidance(f, &hit);
    if (through) hit = false;                               /* the open door is no wall */
    /* nor on the way to it: in the doorway band the glass's push (34 px) held a fish
       off past the door's reach (30 px) - slow ones crept in, a swimming one never did
       (2026-10-05, a spooked visitor circled its door on every board) */
    if (f->door == DOOR_HEADING && fabsf(f->x - door_glass_x(f->door_edge)) < 60 && fabsf(f->y - DOOR_Y) < DOOR_BAND_H / 2) hit = false;
    if (hit && !final_approach)
        desired = norm_ang(desired + norm_ang(push - desired) * 0.62f);

    /* hesitation: a low-confidence decision is shown, not hidden - the fish
     * hovers and glances between its new target and the runner-up's for a
     * moment before committing. Never for flight or high urgency. */
    float hes_speed = -1;
    bool glance = false; float glance_x = 0, glance_y = 0;      /* (MOVING EYES: the runner-up's place, while the body glances at it) */
    if (f->hesitate > 0) {
        f->hesitate -= dt;
        target_t alt = f->goal.runner_up < GOAL_COUNT
                     ? target_for_goal(t, idx, f->goal.runner_up, true) : (target_t){0, 0, 0, false};
        float phase = sinf(anim(t) * 5.0f + f->wander);
        if (alt.valid && phase < 0) { desired = atan2f((alt.y - f->y) * 0.72f, alt.x - f->x); glance = true; glance_x = alt.x; glance_y = alt.y; }
        hes_speed = 5;
    }

    /* touch: spooked fish bolt from the tap site; trusting fish drift to a
     * resting finger (reflex-layer, independent of the advisor's goal) */
    float touch_speed = -1;
#ifdef TANK_P4
    float pace_reflex = 1;                       /* THE HOME TANK'S PACE: the factor a reflex below gave its own swim */
#endif
    bool breather_swim = false;                  /* (THE LOOK BACK, SIDE-ON: the breather's swim is no reflex's - it keeps the body side-on) */
    bool ringing = false;                        /* on the ring round a held finger (HOLD_RING_*): turns at its ends come quickly */
    bool paddling = false; float pad_x = 0, pad_y = 0;   /* ... and near its place there: nose on the finger, fins to the place */
    f->hold_call = false;                                   /* (set again below while it answers a held finger) */
    if (follow >= 0) {                                      /* a body behind its fry, as fast as it goes */
        const fish_t *g = &t->fish[follow];
        float bx = g->x - cosf(g->heading) * 26, by = g->y - sinf(g->heading) * 12;
        desired = atan2f(by - f->y, bx - f->x);
        float d = tank_dist(f->x, f->y, bx, by);
        touch_speed = clampf(g->speed * (d > 30 ? 1.15f : 0.95f), 20, 95);
    } else if (f->deported && f->door == DOOR_HEADING) {
        touch_speed = fabsf(f->x - door_glass_x(f->door_edge)) > 70 ? 55 : DOOR_SWIM_SPEED;   /* sent home: briskly, not in fright */
    } else if (f->bolt_home && f->door == DOOR_HEADING) {
        /* spooked: for its door, not away from the finger (the door's line is the target); flat out
           across the tank, braking to the doorway's swim for the last stretch (at 85 px/s it circled
           the gap on the watch's narrow glass, 2026-10-05) */
        touch_speed = fabsf(f->x - door_glass_x(f->door_edge)) > 70 ? DOOR_BOLT_SPEED : DOOR_SWIM_SPEED;
    } else if (t->startled && f->goal.id != GOAL_FLEE_SHADOW) {
        float d = tank_dist(f->x, f->y, t->startle_x, t->startle_y);
        if (d < STARTLE_RADIUS * 1.6f) {
            float away = atan2f(f->y - t->startle_y, f->x - t->startle_x);
            desired = norm_ang(desired + norm_ang(away - desired) * 0.85f);
            touch_speed = lerpf(55, 90, f->bold);
        }
    } else if (idx == t->stage_fish) {
        /* on stage (setup): a lazy figure-of-eight round the page's clear
         * spot, turning at each end so both flanks show; a fish far from it
         * cruises over first. Above every other presentation: the keeper is
         * looking at THIS fish. */
        float ph = anim(t) * 1.1f + f->wander;
        float wx = t->stage_x + cosf(ph) * 24, wy = t->stage_y + sinf(ph * 2) * 6;
        float to = atan2f(wy - f->y, wx - f->x);
        desired = norm_ang(desired + norm_ang(to - desired) * 0.85f);
        touch_speed = tank_dist(f->x, f->y, t->stage_x, t->stage_y) > 80 ? 44 : 20;
    } else if (t->spawning && (idx == t->court_a || idx == t->court_b) &&
               f->goal.id != GOAL_FLEE_SHADOW && !(t->ravenous && f->hunger > 6.5f)) {
        /* the spawning (2026-09-24): the courtship that ends in a fry. It
         * outranks a resting finger and the greeting - this is the moment the
         * keeper is here for - and hunger short of the famine doesn't veto
         * it; a starving parent still begs first (feed it, it comes back). */
        court_steer(t, f, idx, &desired, &touch_speed);
    } else if (t->hold_active && t->hold_time >= HOLD_ATTRACT_S &&
               f->goal.id != GOAL_FLEE_SHADOW && f->trust >= 4.0f &&
               f->hunger < HOLD_HUNGER_VETO) {
        /* only a settled hold (~3 s of contact) draws fish in - quick taps and
         * card-taps never twitch the school - and a strongly hungry fish has
         * better things to do than visit a finger */
        float d = tank_dist(f->x, f->y, t->hold_x, t->hold_y);
        if (d < HOLD_RADIUS) {
            f->hold_call = !g_dbg_hold_emerge_off;
            float w = (f->trust - 4.0f) / 6.0f;          /* 0..1 with trust */
            /* its place on the loose ring (HOLD_RING_*): a little behind the fish before it, its own drift
             * along and in and out, and now and then the far side (the sine gate: ~1 minute in 8) */
            /* in pairs (four fish or more: two pairs either side of the finger, so it is surrounded and every
             * fish has its company); each its own slow sway along the ring and in and out */
            int rank = 0, m = 0;
            for (int i = 0; i < t->n_fish; i++) if (t->fish[i].trust >= 4.0f && t->fish[i].hunger < HOLD_HUNGER_VETO) { m++; if (i < idx) rank++; }
            int groups = m >= 4 ? m / 2 : 1, g = rank / 2 < groups - 1 ? rank / 2 : groups - 1, k = rank - g * 2;
            if (groups == 1) k = rank;
            float ph = t->hold_ph + g * 6.2832f / groups - t->hold_dir * k * HOLD_RING_GAP + 0.15f * sinf(anim(t) * 0.17f + f->wander * 4.1f);
            bool crossing = sinf(anim(t) * 0.11f + f->wander * 6.3f + idx * 1.7f) > 0.93f;
            if (crossing) ph += 3.14159f;
            float r = HOLD_RING_R + HOLD_RING_WOBBLE * sinf(anim(t) * 0.23f + f->wander * 5.3f + idx);
            float wx, wy; hold_ring_point(t, ph, r, &wx, &wy);   /* its place */
            /* the way there: round the ring, never under the fingertip - a place more than ~50 degrees on is
             * reached by the ring itself (the crossing excepted: that one swims straight over) */
            float fa = atan2f((f->y - t->hold_y) / 0.85f, (f->x - t->hold_x) / 1.2f);
            float dph = norm_ang(atan2f((wy - t->hold_y) / 0.85f, (wx - t->hold_x) / 1.2f) - fa);
            if (!crossing && fabsf(dph) >= 0.9f) hold_ring_point(t, fa + (dph > 0 ? 0.9f : -0.9f), r, &wx, &wy);
            float ds = tank_dist(f->x, f->y, wx, wy), to = atan2f(wy - f->y, wx - f->x);
            float ex, ey;
            if (piece_exit(t, f, wx, wy, &ex, &ey)) {    /* hidden by a piece (behind the volcano, the castle): out round its nearest side
                                                            first - it cannot see the finger through it - and in front there (Strato 11-01) */
                desired = norm_ang(desired + norm_ang(atan2f(ey - f->y, ex - f->x) - desired) * 0.85f);
                touch_speed = lerpf(18, 30, w);
            } else if (d > HOLD_RING_R + 50) {           /* far fish cross the tank at a cruise, not a drift, to their side of it */
                desired = norm_ang(desired + norm_ang(to - desired) * (0.5f + 0.45f * w));
                float far = d > 170 ? 1.0f : (d - HOLD_RING_R) / 112.0f;
                touch_speed = lerpf(14, 30, w) + far * lerpf(10, 20, w);
#ifdef TANK_P4
                { const float b0 = touch_speed;                         /* THE HOME TANK'S PACE */
                  touch_speed = fminf(b0 * big_pace(d, PACE_HOLD_NEAR, PACE_HOLD_FAR, PACE_K_HOLD), fmaxf(b0, PACE_HOLD_MAX)); pace_reflex = touch_speed / b0; }
#endif
            } else {                                     /* at the finger: its attention stays on it (Strato, 0.3.9.3 on the glass:
                                                            "if it swam past it would quickly turn around back to where it was
                                                            focusing its attention") - a short swim to its place when it has
                                                            slipped, then it faces the finger again and hangs there */
                ringing = true;
                if (ds > 45) {                           /* far from its place (the far side, a crossing): a quick swim */
                    desired = norm_ang(desired + norm_ang(to - desired) * 0.8f);
                    touch_speed = 22;
                } else {                                 /* near it: the nose stays on the finger, the fins do the moving */
                    float tf = atan2f(t->hold_y - f->y, t->hold_x - f->x);
                    desired = norm_ang(desired + norm_ang(tf - desired) * 0.9f);
                    touch_speed = clampf((d - r) * 0.3f, 0, 3);
                    paddling = true; pad_x = wx; pad_y = wy;
                }
            }
        }
    } else if (t->greet_timer > 0 && f->trust >= 7.0f && f->goal.id != GOAL_FLEE_SHADOW &&
               f->goal.id != GOAL_SEEK_FOOD) {
        /* light-on greeting: trusting fish come up front to see who's there */
        float gx = TANK_W * 0.5f + (idx - t->n_fish * 0.5f) * 34, gy = 70;
        float d = tank_dist(f->x, f->y, gx, gy);
        if (d > 24) {
            float to = atan2f(gy - f->y, gx - f->x);
            desired = norm_ang(desired + norm_ang(to - desired) * 0.7f);
            touch_speed = 26;
#ifdef TANK_P4
            pace_reflex = big_pace(d, PACE_NEAR, PACE_FAR, PACE_K_CRUISE); touch_speed *= pace_reflex;
#endif
        } else touch_speed = 5;
    } else if (t->ravenous && f->goal.id != GOAL_FLEE_SHADOW && f->hunger > 6.5f) {
        /* starving tank: reflex presentation of the famine, like the greet/
         * hold overrides above - the advisor still owns the goal. Two phases:
         * empty water = beg where meals come from (quick darts back and forth
         * under the feed spot, unmistakably "feed me"); live pellets = the
         * DASH - a real starving fish bolts the moment food hits the water,
         * it doesn't wait to think it over (the advisor's seek_food arrives
         * seconds later and takes back a fish that is already eating). A fish
         * that has eaten (hunger <= 6.5) drops out of the frenzy at once. */
        float fd; int fi = tank_nearest_food(t, f, &fd);
        if (fi >= 0) {
            float to = atan2f(t->food[fi].y - f->y, t->food[fi].x - f->x);
            desired = norm_ang(desired + norm_ang(to - desired) * 0.92f);
            touch_speed = fd > 14 ? lerpf(85, 115, clampf(f->hunger / 10.0f, 0, 1)) : 30;
        } else {
            float spot = t->feed_spot_x >= 0 ? t->feed_spot_x : TANK_W * 0.5f;
            if ((f->beg += dt * (1.6f + f->bold * 0.9f)) >= 6.2831853f) f->beg = fmodf(f->beg, 6.2831853f);   /* (its own phase: a bold that drifts never jumps it) */
            float wx = spot + sinf(f->beg + idx * 2.1f) * (34 + idx * 6);
            float wy = 30 + idx * 4 + sinf(anim(t) * 3.1f + f->wander) * 6;
            float to = atan2f(wy - f->y, wx - f->x);
            desired = norm_ang(desired + norm_ang(to - desired) * 0.85f);
            touch_speed = tank_dist(f->x, f->y, wx, wy) > 18
                        ? lerpf(40, 68, clampf(f->hunger / 10.0f, 0, 1)) : 22;
        }
    } else if (f->breather > 0) {
        /* the breather: to the fronds at a tired cruise, then a hover (the
         * canopy's own slowing below keeps it gentle); the goal stays */
        float bx, by; breather_spot(t, f, idx, &bx, &by);
        float d = tank_dist(f->x, f->y, bx, by);
        if (d > 10) { float to = atan2f(by - f->y, bx - f->x); desired = norm_ang(desired + norm_ang(to - desired) * 0.85f); }
        touch_speed = d > BREATHER_NEAR ? 18 : 3;
#ifdef TANK_P4
        pace_reflex = big_pace(d, PACE_NEAR, PACE_FAR, PACE_K_TIRED); touch_speed *= pace_reflex;
#endif
        breather_swim = true;
    } else if (t->court_active > 0 && !t->ravenous &&
               (idx == t->court_a || idx == t->court_b) &&
               f->goal.id != GOAL_FLEE_SHADOW && f->hunger < HOLD_HUNGER_VETO) {
        /* the tell: an episode of the courtship circle, the arrival close */
        court_steer(t, f, idx, &desired, &touch_speed);
    }

    /* separation - personal space. Fish are ~40 px long; the old 16 px
     * radius let four content fish stack on one landmark like a pile of
     * cards (2026-09-01). Now a body length, weighted by how close they are;
     * a fleeing fish keeps its line. */
    if (f->goal.id != GOAL_FLEE_SHADOW && !paddling)   /* (a fish paddling at the finger keeps its nose on it: its place is a body apart already) */
        for (int i = 0; i < N_FISH_SLOTS; i++) {
            if (i == idx || !tank_swims(t, i)) continue;
            float d = tank_dist(f->x, f->y, t->fish[i].x, t->fish[i].y), r = 36 * f->size;
            if (d < r) {
                float away = atan2f(f->y - t->fish[i].y, f->x - t->fish[i].x);
                desired = norm_ang(desired + norm_ang(away - desired) * (0.35f + 0.5f * (1 - d / r)));
            }
        }

    /* urgency scales cruise speed a touch (0..9 → 0.8..1.25) */
    float ugain = 0.8f + f->goal.urgency * 0.05f;
    /* a U-turn is a YAW (2026-09-29): a fish whose way lies behind it no longer
     * loops over through vertical and rolls flat - it turns round where it is,
     * toward the glass. (A YouTube viewer on the old roll: "that looks bad".)
     * It swims on one SIDE (facing) and changes side only by a committed turn:
     * the way must stay behind it for a moment - ~2 s hovering (3 at its
     * spot), a third of a second cruising, at once when it matters (a dash,
     * a startle, darting play) - and a turn is followed by ~1.3 s of settling. Until it commits
     * it glances back (a part turn) and eases off, steering on its own side:
     * the way mirrored across vertical, its climb or dive kept. Strato, the
     * same night, on the first cut (a turn the moment the way fell behind):
     * "too much time in a vertical position or flip flopping back and forth" -
     * 21 flips a fish-minute, 34 at the bubble column, where the lane swings
     * side to side every ~5 s. */
    const float BEHIND_BAND  = 0.15f;    /* |cos| past vertical before the way is "behind" */
    const float TURN_SETTLE  = 1.3f;     /* s after a turn before the next can begin */
    if (!f->facing) f->facing = cosf(f->heading) < 0 ? -1 : 1;
    /* through a doorway nothing else steers (2026-10-05: on the boards an
       accepted fish was pulled back by a reflex laid over its heading - a
       hesitation's glance, the courtship, a finger - and missed the window):
       the door's line and side again, last, before the side is decided */
    if (through) {
        bool out = f->door == DOOR_PASSING, left = f->door_edge == 0;
        desired = ((out == left) ? 3.14159265f : 0.0f) + (DOOR_Y - f->y) * 0.004f;
        int8_t want = (out == left) ? -1 : 1;
        if (f->facing != want) { f->facing = want; f->behind = -1.3f; }
        touch_speed = -1; hes_speed = -1;
    }
    bool urgent = agile || (t->ravenous && f->hunger > 6.5f) || (t->startled && touch_speed >= 55) || f->bolt_home || follow >= 0;
    /* a breather settled in its fronds has nowhere to go: it hovers on the side it came in on (0.3.9.3, the
     * square's "fish spinning in the corner" - within 10 px of its spot the steering let go, the old way lay
     * behind it, and it turned, drifted off, steered back and turned again: ~30 turns in 100 s) */
    bool behind = !(settled && f->breather > 0) && cosf(desired) * f->facing < -BEHIND_BAND;
    if (behind) f->behind += dt;
    else f->behind = f->behind > 0 ? 0 : fminf(0, f->behind + dt);
    /* hanging about its spot (the goal's point within ~30 px) a fish is in
     * no hurry: the lane swinging past it is a glance, not a turn */
    bool at_spot = tg.valid && tank_dist(f->x, f->y, tg.x, tg.y) < 30;
    float commit = urgent ? 0 : ringing ? 0.2f    /* at the finger: a fish that slipped past turns back to it at once */
                 : lerpf(2.0f, 0.3f, clampf((f->speed - 10) * (1 / 25.0f), 0, 1)) + (at_spot ? 1.2f : 0);
    if (behind && f->behind >= commit) {
        f->facing = (int8_t)-f->facing;
        f->heading = norm_ang(3.14159f - f->heading);   /* the climb or dive kept */
        f->behind = urgent ? 0 : -TURN_SETTLE;
#if LOOK_EYE_GLANCE
        f->look_on = false; f->look = 0; f->look_rest = LOOK_REST; f->look_face = f->facing;   /* the turn is the movement: no look out of it */
#endif
    }
#ifdef TANK_P4
    /* THE HOME TANK'S PACE, the glance: a fish in a hurry does not look back. The glance - a part turn toward the glass
       and the swim eased to 60% for as long as the way lies behind and the turn is not committed - was made for a
       fish idling at 10 - 20 px/s. At this water's pace a blip of the way (a neighbor passed at speed, a wall's push,
       a lane that swings) made a swimming fish pivot toward the glass for a moment and check its stride: Strato on
       the 10.1, 11-21, "the jitter ... its that movement when the fish pivots toward the screen for a moment"; the
       sim counted twice the glances that come to nothing (1.4 -> 2.7 a fish-minute). So the faster it swims, the
       longer the way must stay behind before it glances: nothing under 14 px/s (the pocket's own hover), half a
       second from 36 px/s - by when a way that is really behind has committed its turn (0.3 s cruising) and the
       fish turns once, properly. Not a fish answering a finger, in a courtship or at a doorway: there the glance
       is part of how it keeps its place (without it a called fish sat under the fingertip - the Tab5's hold test -
       and the linked tanks' cross fry stopped - the r2 soak). */
    bool glancing = f->behind > tank_big_glance_wait(t, idx);
    /* THE LOOK BACK, SIDE-ON (11-21, Strato again, the wait above flashed: "Still there"). The wait was measured with
       the rules deciding, and the rules send a fish exploring six minutes in ten. The MODEL keeps it at the bubbles,
       the reef, a friend's side, or after food with none in the water - pastimes whose point swings round the fish -
       and there the way falls behind it over and over: with the model in --turn-report a fish made 8 to 9 part
       turns toward the glass a minute that came to nothing and was off side-on 23% of the time, the pocket's speeds
       and this pace alike. On a 10-inch glass that reads as a fish jittering. So here the look back keeps the body
       side-on: the swim eases (more than the pocket's 60%, for the part turn's own brake is gone) and nothing
       pivots; a way that stays behind commits its turn as it always did, once, all the way round. The finger's
       ring, a courtship and a doorway keep the pocket's glance (big_glance_kept), and so does any reflex that sets
       the swim itself: without it a fish called on the Tab5 sat under the fingertip 18% of the time (--selftest-hold). */
#else
    bool glancing = f->behind > 0;       /* the way is behind, the turn not yet committed */
#endif
    /* THE LOOK BACK, SIDE-ON (above update_fish) */
    const bool look_kept = glance_kept(t, f, idx, touch_speed >= 0 && !breather_swim, through);
    const bool side_on = glancing && !look_kept;     /* the way behind, no glance: the body side-on, the eye ahead */
#if !LOOK_EYE_GLANCE
    (void)side_on;
#endif
#if LOOK_EYE_GLANCE
    if (f->look_face != f->facing) {     /* the side changed outside the turn above (the glass's own turn, a doorway): no look out of it */
        f->look_face = f->facing; f->look_on = false; f->look = 0; f->look_rest = LOOK_REST;
    }
    if (look_kept) { if (f->look > 0) f->look_rest = LOOK_REST; f->look_on = false; f->look = 0; }   /* (a look cut short still rests) */
    if (f->look_on) { if (f->look >= 1) { f->look_on = false; f->look_rest = LOOK_REST; } }   /* out, then straight back */
    else {
        if (f->look_rest > 0) f->look_rest -= dt;
        if (side_on && f->behind >= LOOK_DWELL && f->look_rest <= 0 && f->look <= 0) f->look_on = true;
    }
    f->look = clampf(f->look + (f->look_on ? dt / LOOK_IN : -dt / LOOK_OUT), 0, 1);
#endif
    if (cosf(desired) * f->facing < 0)   /* on its own side until it turns */
        desired = atan2f(sinf(desired), f->facing * fabsf(cosf(desired)));
    float turn_rate = f->turn_rate * tank_form_turn(f);  /* its form's feel (0.4); exactly f->turn_rate for a classic */
    float turn = clampf(norm_ang(desired - f->heading), -turn_rate * dt, turn_rate * dt);
    f->heading = norm_ang(f->heading + turn);
    /* the yaw follows the side: a full turn in ~0.5 s at mira's turn rate
     * (bolt 0.4, nori 0.7), quicker with urgency; a glance is 40% of one.
     * The tail follows the head a beat behind (tank_fish_trail) */
    float hc = cosf(f->heading);
    float face = f->facing * (glancing && look_kept ? 0.6f : 1.0f);
    float yrate = turn_rate * 1.2f * (1 + f->goal.urgency * 0.06f) * dt;
    f->yaw += clampf(face - f->yaw, -yrate, yrate);
    float want = touch_speed >= 0 ? touch_speed : hes_speed >= 0 ? hes_speed : tg.speed * ugain;
#ifdef TANK_P4
    {   /* THE HOME TANK'S PACE: a goal's own swim, by how far its point is (the reflexes above set theirs; the flights are left) */
        const float base = want;
        const bool doorward = f->door == DOOR_HEADING || f->door == DOOR_ASKED;   /* (to a doorway: the pocket's swim - a visit's length is the link's own
                                                                                     timing, and a quicker way home made visits short: the r2 soak's cross fry
                                                                                     fell from 6 to 1 in 12 runs on the Tab5) */
        if (touch_speed < 0 && hes_speed < 0 && tg.valid && !agile && !through && !doorward) {
            const float gd = tank_dist(f->x, f->y, tg.x, tg.y);
            if (f->goal.id == GOAL_SEEK_FOOD)
                want = fminf(want * big_pace(gd, PACE_NEAR, PACE_FAR, PACE_K_FOOD), fmaxf(want, PACE_FOOD_MAX));
            else want *= big_pace(gd, PACE_NEAR, PACE_FAR, f->goal.id == GOAL_REST ? PACE_K_TIRED : PACE_K_CRUISE);
        }
        g_pace_now[idx] = touch_speed >= 0 ? pace_reflex : base > 0 ? want / base : 1;
    }
#endif
    f->target_speed = want * (f->energy < 1.2f && f->breather <= 0 ? 0.45f : 1) * (!glancing ? 1 : look_kept ? 0.6f : LOOK_EASE);
    if (through) f->target_speed = f->bolt_home ? DOOR_BOLT_SPEED : DOOR_SWIM_SPEED;        /* through a doorway at a swim, never a dawdle (the hand-off waits LINK_CROSS_MS) */
    /* swimming through a canopy is slow going (a fleeing fish crashes through) */
    if (f->goal.id != GOAL_FLEE_SHADOW)
        for (int b = 0; b < tank_veg_beds(t); b++)
            if (veg_inside(t, b, f->x, f->y)) { f->target_speed *= VEG_SLOW; break; }
    f->speed = lerpf(f->speed, f->target_speed, clampf(dt * 2.6f, 0, 1));
    /* the swim follows the facing: side-on it is the heading's own, and as
     * the fish turns head-on its level travel crosses zero and it brakes to
     * 40%. Only a LEVEL turn: steep, the heading steers as it always did (a
     * diver's small corrections at the pellet don't wait on a flip) */
    float ahc = fabsf(hc), w = clampf((ahc - 0.2f) * (1 / 0.4f), 0, 1);
    float brake = 1 - 0.6f * (1 - fabsf(f->yaw)) * ahc * w;
    f->x += (hc + (f->yaw * ahc - hc) * w) * f->speed * brake * dt;
    f->y += sinf(f->heading) * f->speed * brake * dt + sinf(anim(t) * 1.4f + f->wander) * dt * 1.7f;
    if (paddling) {                              /* to its place at the finger without turning: a fin's few px a second */
        float px = pad_x - f->x, py = pad_y - f->y, pd = sqrtf(px * px + py * py);
        if (pd > 1) { float v = fminf(pd * 0.9f, 9.0f) * dt / pd; f->x += px * v; f->y += py * v; }
    }

    /* hard bounds. The side glass mirrors a heading only while it points
     * INTO the glass: the facing lags the mirror, and a second bounce on the
     * next frame would send the fish back into the glass */
    float m = 15 * f->size;
    if (through) {                                         /* in an open doorway: no glass, only the band's height */
        f->y = clampf(f->y, DOOR_Y - DOOR_BAND_H / 2 + m, DOOR_Y + DOOR_BAND_H / 2 - m);
    } else {
#ifdef TANK_ROUND                                          /* the bowl's glass: back onto the circle m inside it, the heading mirrored
                                                              in the glass while it points out, the body turned to swim back in */
    { float dx = f->x - TANK_RAD, dy = f->y - TANK_RAD, d = sqrtf(dx * dx + dy * dy), lim = TANK_RAD - m;
      if (d > lim && d > 1) {
          float nx = dx / d, ny = dy / d;
          f->x = TANK_RAD + nx * lim; f->y = TANK_RAD + ny * lim;
          float hx = cosf(f->heading), hy = sinf(f->heading), out = hx * nx + hy * ny;
          if (out > 0) {
              hx -= 2 * out * nx; hy -= 2 * out * ny; f->heading = atan2f(hy, hx);
              if (nx < -0.5f && f->facing < 0) { f->facing = 1; f->behind = -TURN_SETTLE; }
              if (nx > 0.5f && f->facing > 0)  { f->facing = -1; f->behind = -TURN_SETTLE; }
          }
      }
      if (f->y > TANK_BOT - m) { f->y = TANK_BOT - m; f->heading = -f->heading; } }
#else
    if (f->x < m)          { f->x = m;          if (cosf(f->heading) < 0) f->heading = norm_ang(3.14159f - f->heading);
                                                if (f->facing < 0) { f->facing = 1; f->behind = -TURN_SETTLE; } }
    if (f->x > TANK_W - m) { f->x = TANK_W - m; if (cosf(f->heading) > 0) f->heading = norm_ang(3.14159f - f->heading);
                                                if (f->facing > 0) { f->facing = -1; f->behind = -TURN_SETTLE; } }
    if (f->y < m)          { f->y = m;          f->heading = -f->heading; }
    if (f->y > TANK_H - m) { f->y = TANK_H - m; f->heading = -f->heading; }
#ifdef TANK_CORNER_R                                       /* the watch's corners: back onto the arc m inside it, the heading mirrored
                                                              in the glass while it points out (the bowl's rule, a corner at a time) */
    { float cx, cy, d = corner_in(f->x, f->y, &cx, &cy), lim = TANK_CORNER_R - m;
      if (d > lim && d > 1) {
          float nx = (f->x - cx) / d, ny = (f->y - cy) / d;
          f->x = cx + nx * lim; f->y = cy + ny * lim;
          float hx = cosf(f->heading), hy = sinf(f->heading), out = hx * nx + hy * ny;
          if (out > 0) {
              hx -= 2 * out * nx; hy -= 2 * out * ny; f->heading = atan2f(hy, hx);
              if (nx < -0.5f && f->facing < 0) { f->facing = 1; f->behind = -TURN_SETTLE; }
              if (nx > 0.5f && f->facing > 0)  { f->facing = -1; f->behind = -TURN_SETTLE; }
          }
      } }
#endif
#endif
    }

    {   /* MOVING EYES (0.4.3 item 19, Strato: "it should focus on whatever the intent for the fish is in any given moment"):
           the eye looks at what the fish is after - its goal's place, the finger it answers, the runner-up while it hesitates -
           and glides there. Where the swim is led somewhere else (its fry, a door, a courtship, a fright: `desired` points well
           off the goal's place) it looks where it means to swim. */
        float lx = tg.x, ly = tg.y; bool aim = true, plain = false;
        if (f->hold_call && t->hold_active) { lx = t->hold_x; ly = t->hold_y; }
        else if (glance) { lx = glance_x; ly = glance_y; }
        else if (f->goal.id == GOAL_REST) aim = false;
        else if (cosf(desired - atan2f(ly - f->y, lx - f->x)) < 0.5f) { lx = f->x + cosf(desired) * 100; ly = f->y + sinf(desired) * 100; }
        else plain = true;               /* (its goal's own place: THE LOOK BACK, SIDE-ON's eye, below) */
        const int8_t side = f->yaw >= 0 ? 1 : -1;
        const bool turned = f->gaze_side && side != f->gaze_side;
        f->gaze_side = side;
        float gx = (lx - f->x) * side, gy = ly - f->y; const float d = sqrtf(gx * gx + gy * gy);
        if (!aim || d < 10) { gx = 0.45f + 0.35f * sinf(anim(t) * 0.7f + f->wander); gy = 0.3f * sinf(anim(t) * 0.43f + f->wander * 1.7f); }   /* no aim: a slow look about */
        else { gx /= d; gy /= d; if (gx < -0.45f) gx = -0.45f; }      /* (a glance back, never a stare: the eye leads a turn, the body follows) */
        if (side_on && aim && d >= 10 && plain && gx < 0 && !g_gaze_hold_off) {
            /* THE LOOK BACK, SIDE-ON: while its goal's place lies behind and the body holds its side (no turn committed,
               no glance of its own) the eye HOLDS AHEAD along its heading. A committed turn still leads with the eye;
               the finger, a hesitation's look at the runner-up and a swim led elsewhere look where they always did */
            gx = 0.9f; gy = clampf(sinf(f->heading), -0.4f, 0.4f);
        }
#if LOOK_EYE_GLANCE
        if (f->look > 0 && f->behind >= 0 && tg.valid && aim && plain && !g_gaze_hold_off) {   /* (its goal's own place: not a finger, a runner-up, a swim led elsewhere) */
            /* ... and now and then the EYE ALONE looks back at it (Strato 11-22: the body's look "doesnt add much value";
               the eye's "sounds worth exploring"): after LOOK_DWELL behind, out over LOOK_IN and straight back over
               LOOK_OUT, then none for LOOK_REST - eased from ahead to its goal's place, never past the clamp */
            float bx = (tg.x - f->x) * side, by = tg.y - f->y; const float bd = sqrtf(bx * bx + by * by);
            if (bd > 1) { bx /= bd; by /= bd; } else { bx = -0.45f; by = 0; }
            if (bx < -0.45f) bx = -0.45f;
            const float ax = 0.9f, ay = clampf(sinf(f->heading), -0.4f, 0.4f), u = f->look * f->look * (3 - 2 * f->look);
            gx = ax + (bx - ax) * u; gy = ay + (by - ay) * u;
        }
#endif
        if (turned) {
            /* out of a turn the eye is on the new heading: as the body swings past head-on its frame mirrors, and a glance back
               at what it turned for is now a look ahead at it - or it came out of every turn looking behind, then slid forward
               (Strato on the clip: "they are sometimes looking behind them after the turn ... a fish would be looking the
               direction its going especially a new heading"). Head-on the eye's travel is drawn at nothing: no step shows */
            f->gaze_x = fmaxf(fabsf(f->gaze_x), 0.3f);
            const float m = sqrtf(f->gaze_x * f->gaze_x + f->gaze_y * f->gaze_y);
            if (m > 1) { f->gaze_x /= m; f->gaze_y /= m; }           /* (still inside its circle) */
        } else {
            const float k = 1.0f - expf(-dt * 7.0f);
            f->gaze_x += (gx - f->gaze_x) * k; f->gaze_y += (gy - f->gaze_y) * k;
        }
        if (f->gaze_x == 0 && f->gaze_y == 0) f->gaze_x = 0.001f;                /* (both 0 means never set: render.c) */
    }
    tank_fish_trail(f, dt);                      /* last: the body and its tail follow where the swim went */
    fish_beat(f, dt);
    eat_nearby_food(t, f);
}

/* Coarse state signature (the browser prototype's "blunt" gate): banded
 * drives plus bucketed sightings. Excludes clock bearings and exact drive
 * digits, which only steer - a change here is a reason to re-decide. */
static int band3(float v) { return v < 3.5f ? 0 : v < 7 ? 1 : 2; }
static uint32_t state_signature(const tank_t *t, int idx) {
    const fish_t *f = &t->fish[idx];
    /* 2026-09-11 (the battery pass): the device's LLM core was saturated by
     * this gate, not by the idle ceiling - measured in the sim at 25 fps,
     * 2 fish: food distance flipped 6.3x per fish-minute (every bucket a
     * sinking pellet crossed), the (since removed) roaming shadow's distance
     * 5.8x, the wall flag 4x, against 0.4 for hunger. So the twitchy fields
     * are now events:
     *  food   - only for a fish that could want it (not full): none / in the
     *           tank / within reach. A pellet appearing, or coming close, is a
     *           reason to re-decide; its every metre of sinking is not.
     *  wall   - dropped: it is steering, and the state line still says
     *           near/clear whenever a decision is made for another reason.
     * The model sees the exact distances in its state line either way; this
     * only decides WHEN it is asked. */
    float fd = 1e9f; int fi = tank_nearest_food(t, f, &fd);
    int food = (fi < 0 || band3(f->hunger) == 0) ? 0 : fd < 70 ? 2 : 1;
    return (uint32_t)band3(f->hunger) | (uint32_t)band3(f->energy) << 2 | (uint32_t)band3(f->stress) << 4
         | (uint32_t)food << 6
         | (uint32_t)t->night << 10 | (uint32_t)band3(f->curiosity) << 11
         | (uint32_t)band3(f->bored) << 13;      /* a fish going stale is asked again (2026-09-14) */
}

void tank_tick(tank_t *t, float dt, advisor_fn advise) {
    t->clock += dt;
    /* the light: on while the device is handled, off LIGHT_IDLE_S after the
     * last touch or movement (tank_handled) - a tank left on the desk goes
     * dark and the fish sleep. A setup page or a prompt holds it on; the
     * director's / sim's manual override wins over both. */
    t->idle_s += dt;
    bool was_night = t->night;
    t->night = t->light_override ? !t->light_on
             : t->hold_light ? false
             : !t->light_auto ? t->light_manual_off              /* MANUAL (default): the double-tap's state */
             : t->idle_s > (float)t->light_idle_s;                      /* AUTO: the idle rule */
    /* (0.4.3) the first tick since tank_init only learns the light the load left: tank_init's night = false
       is no light the keeper saw, so a dark tank's boot, wake or swap is not a lights-out (C1704's 1.8 played
       the cue at every boot; sim --selftest-boot-light) */
    if (t->night != was_night && t->light_known) tank_emit(t->night ? TEV_LIGHT_OFF : TEV_LIGHT_ON, -1);
    t->light_known = true;

    touch_tick(t, dt);

    /* food sinks, settles, decays */
    int live_food = 0;
    for (int i = 0; i < MAX_FOOD; i++) {
        food_t *p = &t->food[i];
        if (!p->alive) continue;
        live_food++;
        p->age += dt;
        if (p->y < FOOD_FLOOR_Y) {
            p->y += FOOD_SINK_PX_S * dt;
            p->x += sinf(p->age * 1.5f) * dt * 2;
        } else p->floor_s += dt;                        /* resting on the floor (FOOD_FLOOR_S) */
        if (p->floor_s > 0 ? p->floor_s > FOOD_FLOOR_S : p->age > FOOD_LIFE_S) p->alive = false;
    }
    /* the tank's own trickle keeps fish alive when nobody is home (never
     * ruined by absence); the keeper's pellets are what progression counts.
     * Hunger-gated (see the hunger economy notes above): a pellet only when
     * somebody is really hungry, at a per-SECOND rate, so it's the same tank
     * at 25 fps and 60 fps and it never over-feeds a school that isn't asking.
     * While the tank is ravenous-begging it holds off, so the keeper's first
     * pellets are the event that ends the wait (progression re-arms it) -
     * but once the keeper HAS fed this episode it helps again: a quick fish
     * can gobble every pellet, and the slow one shouldn't beg out the whole
     * give-up valve for it. */
    float hungriest = 0;
    for (int i = 0; i < N_FISH_SLOTS; i++)
        if (tank_swims(t, i) && t->fish[i].hunger > hungriest) hungriest = t->fish[i].hunger;
    bool hold = (t->ravenous && !t->ravenous_fed) || t->trickle_off || t->autofeed_off;   /* (AUTO FEED off: the keeper's alone, 0.3.2) */
    if (!hold && live_food < 2 && hungriest >= TRICKLE_HUNGER &&
        tank_randf(t, 0, 1) < TRICKLE_RATE * dt)
        tank_scatter_food(t, 1);

    /* upkeep: the garden gets away from an idle keeper, slowly */
    veg_grow(t, dt / VEG_GROW_AWAKE_S);
    t->coral_acc += dt;                                     /* by the minute: see tank_t.coral_acc */
    if (t->coral_acc >= 60) { coral_grow(t, t->coral_acc); t->coral_acc = 0; }
    t->cluster_acc += dt;
    if (t->cluster_acc >= 60) { cluster_grow(t, t->cluster_acc); t->cluster_acc = 0; }
    t->algae_acc += dt;
    if (t->algae_acc >= ALGAE_STEP_AWAKE_S) {
        t->algae_acc = 0;                                   /* one step per 4 min, never a backlog */
        tank_grow_algae(t, 1);
    }
    snail_tick(t, dt);
    urchin_tick(t, dt);
    crab_tick(t, dt);
    seahorse_tick(t, dt);
    shrimp_tick(t, dt);
    if (t->cr_show > 0) t->cr_show -= dt;
    octopus_step(t, dt);                                    /* THE OCTOPUS (0.4.3): the keeper's, or the sim's forced prototype */
    {   /* SWIM DEPTH phase 3c: the floor critters take up their depth against the grass clear of every bed (as the lanes: never a pop) */
        if (t->snail_gdepth != t->snail_gdepth_want && box_clear_beds(t, t->snail_x - 22, t->snail_x + 22, TANK_H)) t->snail_gdepth = t->snail_gdepth_want;
        if (t->urchin_gdepth != t->urchin_gdepth_want && box_clear_beds(t, t->urchin_x - 20, t->urchin_x + 20, TANK_H)) t->urchin_gdepth = t->urchin_gdepth_want;
        crab_vdepth_tick(t);                                /* (THE VOLCANO'S DEPTH, 0.4.2: the crab heading for a volcano BEHIND, on it, back from it) */
        if (t->cr_gdepth != t->cr_gdepth_want && box_clear_beds(t, t->cr_x - 26, t->cr_x + 26, TANK_H)) t->cr_gdepth = t->cr_gdepth_want;
    }

    /* bubbles rise */
    for (int i = 0; i < MAX_BUBBLE; i++) {
        bubble_t *b = &t->bubble[i];
        b->wobble += dt * 2.5f;
        b->y -= b->vy * dt;
        b->x += sinf(b->wobble) * dt * (b->column ? 9 : 4);
        if (b->y < -6) {
            b->y = TANK_BOT + tank_randf(t, 4, 24);
            b->x = b->column ? t->bubble_x + tank_randf(t, -10, 10)
                             : tank_randf(t, TANK_FX0 + 12, TANK_FX1 - 12);
        }
    }

    /* advisor: polled every frame (async decisions land the moment they're
     * ready). A (re)decision is REQUESTED need-based, not on a fixed cadence:
     * the coarse signature changed and ADVISOR_MIN_INTERVAL passed, or the
     * idle ceiling hit, or something urgent (starving with food in view).
     * Effective cadence therefore scales with how much is
     * happening, not with how many fish live here. The start index rotates
     * so no slot is structurally favoured when several fish ask at once. */
    if (advise && t->n_fish > 0) {
        for (int k = 0; k < N_FISH_SLOTS; k++) {
            int i = (t->ask_rr + k) % N_FISH_SLOTS;           /* every swimmer, visitors too (their host decides for them) */
            if (!tank_swims(t, i)) continue;
            fish_t *f = &t->fish[i];
            uint32_t sig = state_signature(t, i);
            /* prototype's urgent path: starving with food in view gets
             * asked NOW instead of waiting its turn */
            bool urgent = f->hunger > 8.0f && f->goal.id != GOAL_SEEK_FOOD &&
                          f->goal_age > 0.8f && tank_nearest_food(t, f, 0) >= 0;
            bool changed = sig != f->sig && f->ask_age > ADVISOR_MIN_INTERVAL;
            bool idle = f->ask_age > ADVISOR_IDLE_CEILING;
            bool want = changed || idle || (urgent && f->ask_age > 0.5f);
            goal_t g = advise(t, i, want);
            if (want) {            /* async advisors queue it; rules answer now */
                f->sig = sig; f->ask_age = 0; t->advisor_asks++;
                t->ask_rr = (i + 1) % N_FISH_SLOTS;
            }
            if (g.id < GOAL_COUNT && g.id != f->goal.id) {
                /* a genuinely new pastime relieves boredom; bouncing back to
                 * the one just left (bubbles -> friend -> bubbles) does not */
                if (g.id != f->goal_prev) f->bored = clampf(f->bored - BORED_NEW_GOAL, 0, 10);
                f->goal_prev = f->goal.id;
                if (g.id == GOAL_EXPLORE) f->explore_set = false;   /* pick a fresh destination */
                if (f->door == DOOR_HEADING || f->door == DOOR_ASKED) f->door = DOOR_NONE;   /* the model changed its mind: no visit (one already passing goes on) */
                f->goal = g;
                f->goal_age = 0;
                f->gdepth_want = depth_pick(t, f, g.id);   /* SWIM DEPTH: how it goes about it */
                f->pdepth_want = pdepth_pick(t, f, g.id);
                /* visible deliberation, scaled by how torn the advisor was */
                bool calm = g.id != GOAL_FLEE_SHADOW && g.urgency < 8 && g.confidence < 0.6f;
                f->hesitate = calm ? (0.6f - g.confidence) * 2.5f : 0;
            } else if (g.id == f->goal.id) {
                f->goal.urgency = g.urgency;
                f->goal.confidence = g.confidence; f->goal.runner_up = g.runner_up;
            }
        }
    }

    /* Starvation instrument (was a TEMPORARY survival-reflex override; retired
     * 2026-08-21 after the retrained model chose seek_food on 92% of starving
     * states with defensible misses - per Strato: the LLM owns decisions).
     * Counts moments a starving fish ignores available food for >4s. Pure
     * diagnostic, never changes a goal. */
    for (int i = 0; i < N_FISH_SLOTS; i++) {
        if (!tank_swims(t, i)) continue;
        fish_t *f = &t->fish[i];
        if (f->hunger > 8.5f && f->goal.id != GOAL_SEEK_FOOD &&
            f->goal.id != GOAL_FLEE_SHADOW && f->goal_age > 4.0f &&
            !f->starve_flagged && tank_nearest_food(t, f, 0) >= 0) {
            f->starve_flagged = true;          /* count once per episode */
            tank_reflex_overrides++;
        }
        if (f->goal.id == GOAL_SEEK_FOOD || f->hunger < 8.0f) f->starve_flagged = false;
    }

    for (int i = 0; i < N_FISH_SLOTS; i++) if (tank_swims(t, i)) update_fish(t, i, dt);
    /* THE DROP IN's plunge (tank.h): a damped spring pulls the falling fish to rest at its depth - in fast, slowing, a
       small bob back up as the water lifts it - with a bubble shaken loose behind it now and then. Then it is its own */
    if (t->shine_uid && t->clock - t->splash_at < PLOP_PLUNGE_S && dt > 0) {
        for (int i = 0; i < t->n_fish; i++) {
            fish_t *f = &t->fish[i];
            if (f->uid != t->shine_uid) continue;
            const float step = dt > 0.05f ? 0.05f : dt;
            t->plop_vy += (-26.0f * (f->y - t->plop_y1) - 6.5f * t->plop_vy) * step;
            f->y += t->plop_vy * step;
            if (t->plop_vy > 40 && tank_randf(t, 0, 1) < step * 14)
                for (int b = 0; b < MAX_BUBBLE; b++) if (!t->bubble[b].column && t->bubble[b].y < tank_glass_top(t->bubble[b].x) + 2) {   /* (one that has left the water) */
                    t->bubble[b].x = f->x + tank_randf(t, -6, 6); t->bubble[b].y = f->y - 6; t->bubble[b].vy = tank_randf(t, 40, 80); t->bubble[b].wobble = tank_randf(t, 0, 6.28f); break; }
            break;
        }
    }
    for (int k = 0; k < N_VISIT_MAX; k++) if (t->vis_used[k]) t->vis_age[k] += dt;   /* a visitor grows here as it would at home */

    /* consume the hold AFTER the fish have seen it (the platform re-asserts
     * every frame the finger stays down). Clearing it at the top of the tick
     * was the old bug that kept the drift-to-finger reflex from ever firing. */
    t->hold_active = false;
}

/* THE PARAGON'S PARTS (0.4.3): the keeper's names */
const char *tank_evo_name(int part) {
    static const char *const N[EVO_N] = { "", "GLOW LURE", "CROWN HUMP", "WHISKERS", "HORN", "SWORD TAIL", "TAIL THREADS",
        "BANNER FIN", "FEELERS", "BACK SPINES", "BIG EYES", "NEON STRIPE", "BELLY LIGHTS", "BUMPY CAP", "BIG LIPS",
        "GILL PLUMES", "SPIKES", "ARMOR", "EYE TUFTS", "FINLETS" };
    return part > 0 && part < EVO_N ? N[part] : "";
}

/* what a part leans toward (docs/elder-plus-0.4.3.md, "Family lines"). A fish's traits: */
enum { EVT_LONG = 1, EVT_DEEP = 2, EVT_BOLD = 4, EVT_SHY = 8, EVT_SOCIAL = 16, EVT_F_CLASSIC = 32, EVT_F_VEIL = 64,
       EVT_F_SAIL = 128, EVT_MASK = 256, EVT_PLAIN = 512, EVT_BANDED = 1024 };
static unsigned evo_traits(const fish_t *f) {
    unsigned m = 0;
    if (f->shape == SHAPE_SLENDER) m |= EVT_LONG;        /* (the creator's continuous bodies, item 10: a length and a depth threshold here) */
    if (f->shape == SHAPE_BULBOUS) m |= EVT_DEEP;
    if (f->bold0 > 0.6f) m |= EVT_BOLD;
    if (f->bold0 < 0.4f) m |= EVT_SHY;
    if (f->sociable0 > 0.6f) m |= EVT_SOCIAL;
    m |= f->fins == FINS_VEIL ? EVT_F_VEIL : f->fins == FINS_SAIL ? EVT_F_SAIL : EVT_F_CLASSIC;
    if (f->pattern == PATTERN_MASK) m |= EVT_MASK | EVT_BANDED;
    if (f->pattern == PATTERN_EYEBAND) m |= EVT_BANDED;
    if (f->pattern != PATTERN_BARS) m |= EVT_PLAIN;      /* no bars to fight a stripe or a row of plates */
    return m;
}
int tank_evo_weight(const fish_t *f, int part) {
    static const uint16_t LEAN[EVO_N][2] = {
        [EVO_LURE] = { EVT_BOLD, EVT_DEEP }, [EVO_HUMP] = { EVT_DEEP, EVT_MASK }, [EVO_WHISKERS] = { EVT_LONG, EVT_SHY },
        [EVO_HORN] = { EVT_LONG, EVT_BOLD }, [EVO_SWORD] = { EVT_F_CLASSIC, EVT_LONG }, [EVO_THREADS] = { EVT_F_VEIL, 0 },
        [EVO_BANNER] = { EVT_F_SAIL, EVT_DEEP }, [EVO_FEELERS] = { EVT_F_VEIL, EVT_SOCIAL }, [EVO_SPINES] = { EVT_F_CLASSIC, EVT_BOLD },
        [EVO_BIGEYES] = { EVT_SHY, EVT_DEEP }, [EVO_NEON] = { EVT_LONG, EVT_PLAIN }, [EVO_LIGHTS] = { EVT_LONG, EVT_SHY },
        [EVO_CAP] = { EVT_DEEP, EVT_SOCIAL }, [EVO_LIPS] = { EVT_DEEP, EVT_SOCIAL }, [EVO_PLUMES] = { EVT_LONG, EVT_F_VEIL },
        [EVO_SPIKES] = { EVT_DEEP | EVT_F_CLASSIC, 0 },   /* both at once: big fins hide them */
        [EVO_ARMOR] = { EVT_LONG, EVT_PLAIN }, [EVO_TUFTS] = { EVT_SHY, EVT_BANDED }, [EVO_FINLETS] = { EVT_LONG, EVT_F_CLASSIC } };
    if (part <= EVO_NONE || part >= EVO_N) return 0;
    unsigned m = evo_traits(f); int w = 1;
    for (int k = 0; k < 2; k++) if (LEAN[part][k] && (m & LEAN[part][k]) == LEAN[part][k]) w += 2;
    return w;
}
void tank_evo_fit(fish_t *f) {
    if (f->stage >= STAGE_ELDER) return;
    f->evo = 0; f->evo_wait = 0; f->evo_declined = 0;    /* (a wait is an elder's: below it there is nothing to wait for) */
    f->evo_offer &= (uint16_t)0x3ff;                     /* (places 0 and 1: the family's, at most two parents) */
}
bool tank_evo_ready(const fish_t *f) {
    return f->stage >= STAGE_ELDER && !f->evo && evo_offer_at(f->evo_offer, 0) && evo_offer_at(f->evo_offer, 1) && evo_offer_at(f->evo_offer, 2);
}
static bool evo_offered(uint16_t o, int part) { return evo_offer_at(o, 0) == part || evo_offer_at(o, 1) == part || evo_offer_at(o, 2) == part; }
/* (DW-2) a part this place may draw: not in the three already, and - while `out` holds the three just declined - not one of them */
static bool evo_may(const fish_t *f, uint16_t out, int p) { return !evo_offered(f->evo_offer, p) && !(out && evo_offered(out, p)); }
void tank_evo_roll(tank_t *t, fish_t *f) {
    for (int k = 0; k < 3; k++) {
        if (evo_offer_at(f->evo_offer, k)) continue;
        uint16_t out = f->evo_declined; int total = 0;
        for (int pass = 0; pass < 2 && total <= 0; pass++, out = 0) {    /* (too few others left: the declined may come again) */
            total = 0;
            for (int p = 1; p < EVO_N; p++) if (evo_may(f, out, p)) total += tank_evo_weight(f, p);
            if (total > 0) break;
        }
        if (total <= 0) return;
        float r = tank_randf(t, 0, (float)total - 0.001f); int pick = 0;
        for (int p = 1; p < EVO_N && !pick; p++) {
            if (!evo_may(f, out, p)) continue;
            r -= tank_evo_weight(f, p);
            if (r < 0) pick = p;
        }
        if (!pick) for (int p = EVO_N - 1; p >= 1 && !pick; p--) if (evo_may(f, out, p)) pick = p;
        f->evo_offer |= (uint16_t)(pick << (5 * k));
    }
    if (tank_evo_ready(f)) f->evo_declined = 0;                          /* (the next three are out: the declined are forgotten) */
}
/* (DW-2) the three as one number: parts a < b < c, 1..19 -> 1 + (a-1) + C(b-1,2) + C(c-1,3) (1..969); anything else 0 */
int tank_evo_trio_code(uint16_t three) {
    int v[3] = { evo_offer_at(three, 0), evo_offer_at(three, 1), evo_offer_at(three, 2) };
    for (int i = 0; i < 2; i++) for (int j = 0; j < 2 - i; j++) if (v[j] > v[j + 1]) { int x = v[j]; v[j] = v[j + 1]; v[j + 1] = x; }
    if (v[0] < 1 || v[0] == v[1] || v[1] == v[2] || v[2] >= EVO_N) return 0;
    const int a = v[0] - 1, b = v[1] - 1, c = v[2] - 1;
    return 1 + a + b * (b - 1) / 2 + c * (c - 1) * (c - 2) / 6;
}
uint16_t tank_evo_trio_three(int code) {
    for (int c = 3; c < EVO_N && code > 0; c++) for (int b = 2; b < c; b++) for (int a = 1; a < b; a++) {
        const uint16_t w = (uint16_t)(a | b << 5 | c << 10);
        if (tank_evo_trio_code(w) == code) return w;
    }
    return 0;
}
void tank_evo_family(tank_t *t, fish_t *fry, const fish_t *pa, const fish_t *pb) {
    const fish_t *par[2] = { pa, pb != pa ? pb : NULL };
    for (int w = 0, k = 0; w < 2 && k < 3; w++) {
        const fish_t *q = par[w];
        if (!q || q->evo == EVO_NONE || q->evo >= EVO_N) continue;      /* (the tank's stream is only drawn on for a paragon parent) */
        bool have = evo_offered(fry->evo_offer, q->evo);                 /* both parents wear the same part: two rolls for the one place */
        if (tank_randf(t, 0, 100) >= EVO_FAMILY_PCT || have) continue;
        while (k < 3 && evo_offer_at(fry->evo_offer, k)) k++;
        if (k < 3) fry->evo_offer |= (uint16_t)(q->evo << (5 * k));
    }
}
uint16_t tank_evo_pack(const fish_t *f) {
    if (f->evo) return (uint16_t)((f->evo & 31) | 31u << 5 | 31u << 10);
    if (f->evo_wait > 0) {                                                /* DECLINED (0.4.4): the wait, rounded up - a restart never shortens it */
        double st = ceil(f->evo_wait / EVO_WAIT_STEP_S);
        int n = st < 1 ? 1 : st > EVO_WAIT_STEPS_MAX ? EVO_WAIT_STEPS_MAX : (int)st;
        return (uint16_t)(EVO_WAIT_MARK | n << 5);
    }
    return f->evo_offer;
}
void tank_evo_unpack(fish_t *f, uint16_t w) {
    f->evo = 0; f->evo_offer = 0; f->evo_wait = 0; f->evo_declined = 0;   /* (the declined three: the save's, not the word's) */
    if ((w & 31) == EVO_WAIT_MARK && !(w & EVO_SHOWN)) {                  /* DECLINED (0.4.4): waiting, nothing on offer */
        int n = w >> 5 & 0x3ff;
        if (n > EVO_WAIT_STEPS_MAX) n = EVO_WAIT_STEPS_MAX;
        f->evo_wait = (double)n * EVO_WAIT_STEP_S;
        return;
    }
    if ((w >> 5 & 31) == 31 && (w >> 10 & 31) == 31) {
        if ((w & 31) && (w & 31) != 31) f->evo = (uint8_t)(w & 31);     /* (a part a later release added: kept, drawn as none here) */
        return;
    }
    for (int k = 0; k < 3; k++) {                                         /* a part this build does not know, or one twice: that place rolls again */
        int p = evo_offer_at(w, k);
        if (p > 0 && p < EVO_N && !evo_offered(f->evo_offer, p)) f->evo_offer |= (uint16_t)(p << (5 * k));
    }
    if (w & EVO_SHOWN) f->evo_offer |= EVO_SHOWN;
}
