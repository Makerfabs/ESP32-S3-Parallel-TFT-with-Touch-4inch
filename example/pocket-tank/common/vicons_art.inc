/* vicons_art.inc - the eleven fish-card icons as shapes (included by vicons.c; the format is described there).
 * Coordinates are on the old icon's own pixel grid: 0..24 for the needs, 0..16 for the traits. */

/* HUNGER: a food pellet, lit from the top left, three crumbs. Its side is ONE outline round the top and bottom rims
   (11-27, Strato: the side's two shapes, each with its own straight bands, left a line halfway across), shaded along
   that outline: lit on the left, darker toward the bottom right, every band a curve parallel to the rim */
static const uint8_t vi_hunger[] = {
    HEAD(0x21141f, 0.75, 255, 0.7, 110),
    VI_POLY | VI_SIL | VI_D, 38, Q(0.76), Q(12.54), Q(0.80), Q(12.05), Q(1.09), Q(11.07), Q(1.62), Q(10.10), Q(2.38), Q(9.17), Q(3.34), Q(8.30), Q(4.49), Q(7.53), Q(5.78), Q(6.88), Q(7.17), Q(6.36), Q(8.63), Q(6.00), Q(10.10), Q(5.80), Q(11.54), Q(5.77), Q(12.92), Q(5.91), Q(14.18), Q(6.22), Q(15.29), Q(6.69), Q(16.21), Q(7.30), Q(16.92), Q(8.03), Q(17.40), Q(8.87), Q(17.63), Q(9.78), Q(17.84), Q(15.46), Q(17.80), Q(15.95), Q(17.51), Q(16.93), Q(16.98), Q(17.90), Q(16.22), Q(18.83), Q(15.26), Q(19.70), Q(14.11), Q(20.47), Q(12.82), Q(21.12), Q(11.43), Q(21.64), Q(9.97), Q(22.00), Q(8.50), Q(22.20), Q(7.06), Q(22.23), Q(5.68), Q(22.09), Q(4.42), Q(21.78), Q(3.31), Q(21.31), Q(2.39), Q(20.70), Q(1.68), Q(19.97), Q(1.20), Q(19.13), Q(0.97), Q(18.22),
        C(0xf0904e), C(0x863826), 0x45,
    VI_ELL | VI_SIL | VI_R, Q(9.2), Q(11.4), Q(8.6), Q(5.4), (uint8_t)-14, C(0xffc472),                       /* the top face, its lit rim */
    VI_ELL | VI_R, Q(9.8), Q(11.4), Q(7.6), Q(4.5), (uint8_t)-14, C(0xe27e3e),
    VI_ELL | VI_R, Q(9.6), Q(11.2), Q(4.8), Q(2.6), (uint8_t)-14, C(0xf39a50),                                 /* its ring */
    VI_ELL | VI_R, Q(9.9), Q(11.4), Q(3.4), Q(1.6), (uint8_t)-14, C(0xdd7a3b),
    VI_ELL, Q(15.6), Q(10.4), Q(0.9), Q(1.1), C(0xffbd6e),
    VI_ELL | VI_SIL, Q(18.0), Q(3.0), Q(1.2), Q(1.2), C(0xf28b41),                                             /* crumbs */
    VI_ELL, Q(17.7), Q(2.6), Q(0.6), Q(0.6), C(0xf6af64),
    VI_ELL | VI_SIL, Q(21.4), Q(8.2), Q(1.3), Q(1.4), C(0xd8723a),
    VI_ELL, Q(21.0), Q(7.6), Q(0.6), Q(0.6), C(0xfdb05f),
    VI_ELL | VI_SIL, Q(20.4), Q(20.2), Q(1.2), Q(1.1), C(0xe47c3c),
    VI_ELL, Q(20.0), Q(19.7), Q(0.6), Q(0.5), C(0xf5a050),
    0 };

/* ENERGY: a lightning bolt, light along its upper edges, orange along its lower ones */
static const uint8_t vi_energy[] = {
    HEAD(0x08123c, 0.75, 255, 0.7, 90),
    VI_POLY | VI_SIL, 9, Q(12), Q(1), Q(19.5), Q(1), Q(13.6), Q(8.8), Q(20), Q(8.8), Q(20), Q(10.6), Q(7.5), Q(23.5),
        Q(5.6), Q(23.5), Q(10.4), Q(13), Q(3.6), Q(13), C(0xffd709),
    VI_LINE, Q(12.3), Q(1.6), Q(4.5), Q(12.2), Q(1.3), C(0xfff38a),                          /* the lit edge */
    VI_LINE, Q(12.5), Q(1.5), Q(18.6), Q(1.5), Q(1.0), C(0xc9bb55),
    VI_LINE, Q(10.6), Q(14.0), Q(6.6), Q(22.6), Q(1.1), C(0xf3e550),
    VI_LINE, Q(18.9), Q(1.6), Q(13.4), Q(8.6), Q(1.0), C(0xf99a04),                          /* the shaded edges */
    VI_LINE, Q(19.4), Q(10.6), Q(7.6), Q(22.6), Q(1.2), C(0xe88a07),
    VI_LINE, Q(4.4), Q(12.5), Q(10.0), Q(12.5), Q(1.0), C(0xe28908),
    0 };

/* STRESS: a racing pulse, orange in a red line, and four sparks round it */
static const uint8_t vi_stress[] = {
    HEAD(0x3c0326, 0.6, 235, 0.6, 90),
    VI_LINE | VI_SIL, Q(0.6), Q(15.6), Q(3.6), Q(15.4), Q(2.0), C(0xd8352a),
    VI_LINE | VI_SIL, Q(3.6), Q(15.4), Q(5.4), Q(13.2), Q(2.0), C(0xd8352a),
    VI_LINE | VI_SIL, Q(5.4), Q(13.2), Q(7.4), Q(16.8), Q(2.0), C(0xd8352a),
    VI_LINE | VI_SIL, Q(7.4), Q(16.8), Q(12.4), Q(2.8), Q(2.2), C(0xd8352a),
    VI_LINE | VI_SIL, Q(12.4), Q(2.8), Q(13.9), Q(20.8), Q(2.2), C(0xd8352a),
    VI_LINE | VI_SIL, Q(13.9), Q(20.8), Q(18.4), Q(12.8), Q(2.0), C(0xd8352a),
    VI_LINE | VI_SIL, Q(18.4), Q(12.8), Q(20.6), Q(15.4), Q(2.0), C(0xd8352a),
    VI_LINE | VI_SIL, Q(20.6), Q(15.4), Q(23.4), Q(15.6), Q(2.0), C(0xd8352a),
    VI_LINE, Q(8.0), Q(15.4), Q(12.3), Q(3.8), Q(1.0), C(0xff7a24),                          /* the hot core */
    VI_LINE, Q(12.7), Q(4.8), Q(13.7), Q(18.8), Q(1.0), C(0xff6a1f),
    VI_LINE, Q(14.5), Q(19.0), Q(18.2), Q(13.8), Q(1.0), C(0xff6a1f),
    VI_LINE, Q(1.0), Q(15.2), Q(4.2), Q(14.6), Q(0.9), C(0xf2602a),
    VI_LINE | VI_A, Q(4.6), Q(7.6), Q(7.2), Q(9.6), Q(1.3), C(0xf23a18), 220,                /* sparks */
    VI_LINE | VI_A, Q(19.6), Q(7.3), Q(17.8), Q(9.6), Q(1.3), C(0xf03418), 220,
    VI_LINE | VI_A, Q(5.0), Q(18.4), Q(5.0), Q(20.6), Q(1.4), C(0xe8361c), 220,
    VI_LINE | VI_A, Q(17.6), Q(19.5), Q(19.8), Q(20.8), Q(1.3), C(0xe8361c), 220,
    0 };

/* TRUST: a heart, pink and lit at the top left, deep red to its point. ONE outline (11-27, Strato: where the lobe met
   the V a few pixels stuck out): both lobes as arcs, the sides straight lines TANGENT to them, mirror-symmetric about
   x = 12; the shading follows the outline (a lit rim up and left, a deep rim down and right) */
static const uint8_t vi_trust[] = {
    HEAD(0x2a0132, 0.75, 255, 0.7, 100),
    VI_POLY | VI_SIL | VI_D, 28, Q(2.11), Q(10.32), Q(1.32), Q(9.00), Q(0.93), Q(7.51), Q(0.98), Q(5.97), Q(1.46), Q(4.50), Q(2.32), Q(3.23), Q(3.51), Q(2.25), Q(4.92), Q(1.64), Q(6.45), Q(1.45), Q(7.97), Q(1.70), Q(9.36), Q(2.36), Q(10.51), Q(3.38), Q(11.33), Q(4.68), Q(12.00), Q(6.50), Q(12.67), Q(4.68), Q(13.49), Q(3.38), Q(14.64), Q(2.36), Q(16.03), Q(1.70), Q(17.55), Q(1.45), Q(19.08), Q(1.64), Q(20.49), Q(2.25), Q(21.68), Q(3.23), Q(22.54), Q(4.50), Q(23.02), Q(5.97), Q(23.07), Q(7.51), Q(22.68), Q(9.00), Q(21.89), Q(10.32), Q(12.00), Q(22.60),
        C(0xff7f77), C(0xdf0f40), 0x34,
    VI_ELL, Q(4.7), Q(6.4), Q(0.9), Q(2.2), C(0xfefcfc),                                     /* the shine */
    VI_ELL, Q(17.2), Q(4.1), Q(1.3), Q(0.8), C(0xffc3c3),
    0 };

/* SHY: a small teal fish hiding behind a frond */
static const uint8_t vi_shy[] = {
    HEAD(0x02101f, 0.6, 235, 0.5, 90),
    VI_ELL | VI_SIL, Q(11.2), Q(8.0), Q(2.8), Q(2.4), C(0x18c8c0),                          /* the fish */
    VI_POLY | VI_SIL, 3, Q(13.2), Q(8.0), Q(15.0), Q(6.2), Q(15.0), Q(9.8), C(0x0a8a8c),
    VI_ELL, Q(11.4), Q(6.8), Q(1.6), Q(0.8), C(0x2ce1d4),
    VI_ELL, Q(10.2), Q(8.0), Q(0.9), Q(0.9), C(0xe5efe8),
    VI_ELL, Q(10.4), Q(8.3), Q(0.5), Q(0.5), C(0x150623),
    VI_POLY | VI_SIL | VI_V, 5, Q(4.0), Q(4.0), Q(5.6), Q(9.0), Q(5.4), Q(15.6), Q(2.0), Q(15.6), Q(2.2), Q(9.4),   /* the frond: three blades */
        C(0x6cc014), C(0x245e26), 3,
    VI_POLY | VI_SIL | VI_V, 5, Q(6.6), Q(0.4), Q(8.6), Q(6.0), Q(8.4), Q(15.6), Q(4.4), Q(15.6), Q(4.8), Q(6.0),
        C(0x8bd616), C(0x2a7024), 4,
    VI_POLY | VI_SIL, 4, Q(0.6), Q(6.6), Q(3.6), Q(8.4), Q(3.2), Q(10.6), Q(0.8), Q(9.4), C(0x62bd13),
    VI_POLY | VI_SIL, 4, Q(0.4), Q(11.6), Q(3.4), Q(12.0), Q(3.0), Q(14.2), Q(0.8), Q(13.4), C(0x3d9a1c),
    VI_POLY | VI_SIL, 4, Q(8.2), Q(10.0), Q(10.2), Q(11.4), Q(9.8), Q(13.4), Q(8.2), Q(13.6), C(0x399a1d),
    VI_LINE, Q(6.6), Q(2.0), Q(6.4), Q(14.8), Q(0.7), C(0x3f8a22),                           /* the tall blade's rib */
    0 };

/* BOLD: an orange fish dashing to the right, three yellow streaks behind it */
static const uint8_t vi_bold[] = {
    HEAD(0x1a0c1e, 0.6, 235, 0.5, 90),
    /* fins, grown from the body and swept back (as SOLO's, 11-27) */
    VI_POLY | VI_SIL | VI_D, 6, Q(13.6), Q(5.2), Q(12.6), Q(3.0), Q(10.8), Q(2.0), Q(8.8), Q(2.0), Q(8.0), Q(3.0), Q(8.6), Q(5.4),
        C(0xe84a14), C(0xa81410), 3,
    VI_POLY | VI_SIL | VI_D, 6, Q(11.2), Q(10.6), Q(10.4), Q(12.8), Q(9.0), Q(14.0), Q(8.0), Q(13.6), Q(8.4), Q(11.6), Q(8.8), Q(10.6),
        C(0xd02010), C(0x8c1010), 3,
    VI_POLY | VI_SIL, 4, Q(7.6), Q(8.0), Q(4.4), Q(5.6), Q(4.4), Q(11.4), Q(7.6), Q(9.0), C(0xc81810),     /* the tail */
    VI_ELL | VI_SIL | VI_D, Q(11.0), Q(8.0), Q(4.4), Q(3.4), C(0xff6a12), C(0xd81810), 3,
    VI_ELL, Q(10.8), Q(6.8), Q(2.6), Q(1.0), C(0xff4d00),
    VI_ELL, Q(12.6), Q(7.8), Q(1.1), Q(1.2), C(0xf3d0c0),                                    /* the eye */
    VI_ELL, Q(12.9), Q(8.1), Q(0.5), Q(0.6), C(0x2a3448),
    VI_ELL | VI_SIL, Q(2.2), Q(5.6), Q(1.1), Q(0.8), C(0xb4a018),                           /* the streaks */
    VI_ELL | VI_SIL, Q(2.0), Q(8.6), Q(1.1), Q(0.8), C(0xa89618),
    VI_ELL | VI_SIL, Q(2.2), Q(11.6), Q(1.1), Q(0.8), C(0x9c8a14),
    0 };

/* SOLO: one blue fish, on its own */
static const uint8_t vi_solo[] = {
    HEAD(0x061130, 0.6, 240, 0.5, 90),
    /* fins (11-27, Strato: "the solo fish fins look wrong"): each grows out of the body - its base runs inside the body,
       which is painted over it - and sweeps back toward the tail; the lower one sits behind the middle */
    VI_POLY | VI_SIL | VI_D, 7, Q(12.4), Q(4.8), Q(11.2), Q(2.6), Q(9.6), Q(1.6), Q(7.2), Q(1.2), Q(6.0), Q(1.8), Q(6.4), Q(3.4),
        Q(6.8), Q(5.0), C(0x86ace0), C(0x3a5c9c), 3,
    VI_POLY | VI_SIL | VI_D, 6, Q(9.6), Q(10.8), Q(8.6), Q(13.2), Q(6.8), Q(14.4), Q(5.6), Q(14.0), Q(6.0), Q(12.0), Q(6.4), Q(10.6),
        C(0x5a80bc), C(0x2a4a86), 3,
    VI_POLY | VI_SIL | VI_D, 5, Q(5.4), Q(8.0), Q(1.0), Q(4.4), Q(2.6), Q(8.0), Q(1.0), Q(11.6), Q(5.4), Q(9.4), C(0x6a91c8), C(0x2a4a86), 2,
    VI_ELL | VI_SIL | VI_D, Q(9.6), Q(7.8), Q(5.6), Q(4.0), C(0x82a8d8), C(0x3a5ea0), 4,
    VI_ELL, Q(12.0), Q(7.5), Q(1.2), Q(1.4), C(0xc7cbd1),                                    /* the eye */
    VI_ELL, Q(12.4), Q(7.9), Q(0.6), Q(0.8), C(0x25252f),
    0 };

/* SOCIAL: two fish swimming together, teal and orange */
static const uint8_t vi_social[] = {
    HEAD(0x01101f, 0.6, 240, 0.5, 90),
    VI_POLY | VI_SIL | VI_D, 6, Q(13.8), Q(5.0), Q(13.0), Q(3.0), Q(11.6), Q(2.4), Q(10.0), Q(2.6), Q(9.6), Q(3.6), Q(10.2), Q(5.2),   /* the orange fish */
        C(0xe8501a), C(0xa02410), 3,
    VI_POLY | VI_SIL | VI_D, 6, Q(12.6), Q(10.8), Q(11.8), Q(12.6), Q(10.6), Q(13.2), Q(9.8), Q(12.8), Q(10.0), Q(11.4), Q(10.4), Q(10.6),
        C(0xc8300e), C(0x8a2210), 3,
    VI_ELL | VI_SIL | VI_D, Q(12.2), Q(8.0), Q(3.6), Q(3.4), C(0xffa346), C(0xe61e06), 3,
    VI_ELL, Q(13.4), Q(7.8), Q(0.9), Q(1.1), C(0xe7d2c7),
    VI_ELL, Q(13.6), Q(8.1), Q(0.45), Q(0.6), C(0x000933),
    /* the teal fish. Its ring against the orange one is painted first (the body with an invisible fill), THEN its fins
       and tail over it, then the body - so no ring cuts across a fin's base (11-27: that ring made the notch) */
    VI_ELL | VI_SEP | VI_A, Q(6.0), Q(7.8), Q(3.8), Q(3.4), C(0x000000), 0,
    VI_POLY | VI_SIL | VI_D, 6, Q(7.4), Q(5.0), Q(6.8), Q(3.0), Q(5.4), Q(2.2), Q(3.8), Q(2.4), Q(3.4), Q(3.6), Q(4.0), Q(5.2),
        C(0x22c8c8), C(0x01708a), 3,
    VI_POLY | VI_SIL | VI_D, 6, Q(6.6), Q(10.6), Q(5.8), Q(12.6), Q(4.4), Q(13.6), Q(3.4), Q(13.2), Q(3.8), Q(11.4), Q(4.2), Q(10.4),
        C(0x10a8b0), C(0x016478), 3,
    VI_POLY | VI_SIL, 5, Q(3.6), Q(8.0), Q(0.4), Q(5.6), Q(1.8), Q(8.0), Q(0.4), Q(10.6), Q(3.6), Q(9.0), C(0x0a8a96),
    VI_ELL | VI_SIL | VI_D, Q(6.0), Q(7.8), Q(3.8), Q(3.4), C(0x41e3d8), C(0x00a6b0), 3,
    VI_ELL, Q(7.6), Q(7.8), Q(0.9), Q(1.1), C(0x63e8df),
    VI_ELL, Q(7.8), Q(8.1), Q(0.45), Q(0.6), C(0x00001b),
    0 };

/* CAUTIOUS: a fish's thought, held back - a round bubble, a small one below it */
static const uint8_t vi_cautious[] = {
    HEAD(0x00001a, 0.6, 245, 0.5, 90),
    VI_ELL | VI_SIL | VI_D, Q(10.0), Q(4.9), Q(5.0), Q(4.7), C(0xd8f4ff), C(0x96b4cf), 3,
    VI_ELL | VI_D, Q(10.5), Q(5.6), Q(3.0), Q(2.7), C(0x44abff), C(0x0068e0), 3,
    VI_ELL, Q(8.8), Q(3.8), Q(1.2), Q(0.8), C(0xfffffd),
    VI_ELL | VI_SIL, Q(2.8), Q(13.2), Q(1.3), Q(1.3), C(0x6e7e98),
    VI_ELL, Q(2.7), Q(13.1), Q(0.7), Q(0.7), C(0xf2f8ff),
    0 };

/* CURIOUS: a wide-open eye and a spark of interest */
static const uint8_t vi_curious[] = {
    HEAD(0x0a0f26, 0.6, 235, 0.5, 90),
    VI_ELL | VI_SIL, Q(6.6), Q(10.2), Q(6.2), Q(5.2), C(0xaaaab0),
    VI_ELL, Q(6.5), Q(10.0), Q(5.4), Q(4.6), C(0xf7f7f0),
    VI_ELL | VI_D, Q(6.8), Q(10.2), Q(3.6), Q(3.6), C(0x8db2ef), C(0x0050e0), 3,
    VI_ELL, Q(7.0), Q(10.4), Q(1.8), Q(1.9), C(0x00103c),
    VI_ELL, Q(5.4), Q(8.6), Q(0.8), Q(0.8), C(0xf2f2ec),
    VI_POLY | VI_SIL, 8, Q(12.5), Q(0.4), Q(13.2), Q(2.3), Q(15.4), Q(3.0), Q(13.2), Q(3.7), Q(12.5), Q(5.6),       /* the spark */
        Q(11.8), Q(3.7), Q(9.6), Q(3.0), Q(11.8), Q(2.3), C(0xe8c40c),
    VI_ELL, Q(12.5), Q(3.0), Q(0.8), Q(0.8), C(0xfff064),
    0 };

/* UNKNOWN: a question mark, for a trait the keeper has not seen yet */
static const uint8_t vi_unknown[] = {
    HEAD(0x0a1532, 0.6, 235, 0.5, 80),
    VI_LINE | VI_SIL, Q(4.2), Q(4.6), Q(6.0), Q(2.2), Q(2.4), C(0x5a779e),
    VI_LINE | VI_SIL, Q(6.0), Q(2.2), Q(9.6), Q(2.0), Q(2.4), C(0x5a779e),
    VI_LINE | VI_SIL, Q(9.6), Q(2.0), Q(11.0), Q(4.2), Q(2.4), C(0x5a779e),
    VI_LINE | VI_SIL, Q(11.0), Q(4.2), Q(10.4), Q(6.0), Q(2.4), C(0x5a779e),
    VI_LINE | VI_SIL, Q(10.4), Q(6.0), Q(8.0), Q(8.0), Q(2.4), C(0x5a779e),
    VI_LINE | VI_SIL, Q(8.0), Q(8.0), Q(7.8), Q(9.8), Q(2.4), C(0x5a779e),
    VI_LINE, Q(5.4), Q(2.4), Q(9.4), Q(1.8), Q(0.9), C(0x738fb3),                            /* its light */
    VI_ELL | VI_SIL, Q(7.9), Q(12.9), Q(1.5), Q(1.4), C(0x6784ad),
    VI_ELL, Q(7.5), Q(12.5), Q(0.6), Q(0.5), C(0x8aa3c4),
    0 };

const vicon_t vicon_hunger = { 24, vi_hunger }, vicon_energy = { 24, vi_energy }, vicon_stress = { 24, vi_stress },
              vicon_trust = { 24, vi_trust };
const vicon_t vicon_shy = { 16, vi_shy }, vicon_bold = { 16, vi_bold }, vicon_solo = { 16, vi_solo },
              vicon_social = { 16, vi_social }, vicon_cautious = { 16, vi_cautious }, vicon_curious = { 16, vi_curious },
              vicon_unknown = { 16, vi_unknown };
