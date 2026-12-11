#include "progression.h"
#include "sdgift.h"
#include "backgrounds.h"
#include "setup.h"
#include "render.h"
#include "notice.h"
#include "collection.h"
#include "gift.h"
#include "swap.h"
#include "tank_events.h"
#include "version.h"
#include "shelf.h"
#include "tank_link.h"
#include "update.h"                              /* (net_port_creds_forget: ERASE EVERYTHING's ALSO FORGET WI-FI) */
#include <stddef.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define SAVE_MAGIC 0x50544b32u   /* "PTK2" (PTK1 saves are 4-fish, pre-population: start fresh) */
#define RAVENOUS_GIVE_UP_S 150.0f  /* begging window before the fish give up */
/* AUTO FEED off (0.3.2): nobody dies, but a fish left starving (hunger at
 * STARVE_HUNGER or worse) in a lit, awake tank for longer than the grace
 * loses trust, slowly, down to a floor a few feedings and holds win back. */
#define STARVE_HUNGER      8.5f
#define STARVE_GRACE_S     300.0f
#define STARVE_TRUST_PER_S (1.0f / 1200.0f)   /* a point of trust per 20 min */
#define STARVE_TRUST_FLOOR 2.0f
#define SAVE_HEARTBEAT_S 600.0f
#define SAVE_MIN_GAP_S   30.0f

const char *const MS_NAMES[MS_FISH_COUNT] = {
    "arrived", "first meal from you", "first hold-approach", "first dart", "first bubbles",
    "(inspected)", "(retired)", "(retired)", "first follow",
    "reached juv", "reached adult", "reached elder",
    "first rest in the seagrass",
};
const char *const TMS_NAMES[TMS_COUNT] = {
    "a pair", "a trio", "a quartet", "a quintet", "(retired)",   /* (bit 4: the sextet until 0.4.1) */
    "first full night's sleep", "first play session", "the tank changed someone", "first feeding",
    "first trimming", "first glass cleaning", "a school of ten shrimp",
    "first visit to the reef",
    "first mutation",                    /* 0.4 (heredity) */
    "first fish sold",
    "first seahorse feeding",            /* 0.3.6 */
    "first sand dollar dug up",          /* 0.3.9: the crab's first find, taken - every find after it pays double */
};

/* the save keeps 644 film cells - the rectangle's 28 x 23 grid, frozen by the
 * layout lock below. A build with another grid (the bowl's 26 x 22) saves its
 * own cells into the front of the same array: the layout never moves. */
#define ALGAE_SAVE 644
_Static_assert(ALGAE_CELLS <= ALGAE_SAVE, "the film grid outgrew the 644 cells the save keeps");

typedef struct {
    uint8_t preset, stage;
    /* evo_spare (0.4.4 audit r1, DW-1 / DW-2; the row's pad until then - every build wrote it 0, none read it): a declined
       fish's extras beside its paragon word - bits 0..5 the wait's carry (EVO_WAIT_CARRY_S units the step's rounding added),
       bits 6..15 the three it declined (tank_evo_trio_code). Read only with that fish's word (by its uid's row) */
    uint16_t evo_spare;
    float size, trust, bold, sociable, bold0, sociable0, hunger, energy, stress, curiosity;
    float age_s, rest_dx, rest_dy;
    int32_t eaten, eaten_player;
    uint32_t ms_bits;
} fish_save_t;

/* THE SAVE'S FISH (0.4.3). Every per-fish array of save_t is SAVE_HEAD_FISH wide - the six slots every pocket tank has
 * (N_FISH_MAX there) and every save since the first has held. THE BIG SCREENS (TANK_P4: the 10.1, the Tab5) hold ten
 * (POP_CAP 10, N_FISH_MAX 11): fish 7..11 live in THE FISH TAIL, P4 builds only, past the room kept for the pocket
 * tanks' next fields (save_t, below). Every per-fish field is read and written through SVF(sv, field, slot), and the
 * three per-slot bit rows through sv_bit / sv_bit_set: on a pocket tank they are the head's arrays and bytes, as ever. */
#define SAVE_HEAD_FISH 6
#define SAVE_TAIL_FISH (N_FISH_MAX - SAVE_HEAD_FISH)
_Static_assert(SAVE_TAIL_FISH >= 0, "the save's head holds six fish");
#define SAVE_MAIN_END   2320            /* where the fields every board has end today: a new field moves this up by its size
                                           (0.4.3: the paragon, the stretch values, the castle's stage, the octopus, 2200..2303;
                                           0.4.4: the octopus's mound reserved 2304..2307, the festive tree 2308..2319) */
#define SAVE_P4_TAIL_AT 2560            /* the big screens' fish tail, for good: 240 B of room for the fields to come before it */
#define SAVE_P4_MAGIC   0x30315450u     /* "PT10" */
typedef struct {
    uint32_t magic;
    int64_t  saved_unix;
    float    clock;
    bool     light_override, light_on, arrival_pending;
    uint8_t  n_fish;
    float    feed_spot_x;
    int32_t  player_feedings, hold_approaches;
    uint32_t tank_ms_bits;
    fish_save_t fish[SAVE_HEAD_FISH];
    /* ---- upkeep tail (2026-08-30). Fields only ever APPEND here: boot falls
     * back to loading the prefix above from an older PTK2 save; the zeroed
     * tail then reads as clean glass and default vegetation (0 is not a legal
     * growth - the floor is VEG_NUB - so restore treats it as "keep the
     * fresh-tank default"). ---- */
    float    veg_growth[VEG_BEDS];
    uint8_t  algae[ALGAE_SAVE];
    int32_t  trims, cells_cleaned;
    /* per-frond heights (2026-09-04); an older save (no tail, or zeros)
     * seeds every frond from its bed's veg_growth */
    float    veg_h[VEG_BEDS][VEG_FRONDS_MAX];
    /* identity tail (2026-09-13, first-run setup): the keeper's names and
     * colours per fish - an empty name / a zero colour = the preset's - and
     * whether the setup flow still owes the keeper a visit. Older saves read
     * zeros: preset looks, setup done. */
    uint8_t  setup_pending, pad_id[3];
    char     names[SAVE_HEAD_FISH][FISH_NAME_MAX + 1];
    uint32_t body[SAVE_HEAD_FISH], accent[SAVE_HEAD_FISH];
    float    bubble_x;                   /* the keeper's bubble column (0 = the default spot) */
    /* seen-milestones tail (2026-09-13, the milestones page): what the
     * keeper has already looked at, so a badge earned since wears a ring.
     * Older saves read zeros: everything earned shows as new once. */
    uint32_t ms_seen[SAVE_HEAD_FISH], tank_ms_seen;
    /* family tail (2026-09-14, the birth flow): each fish's parents and the
     * arrival still owed its welcome, all as slot + 1 so an older save's
     * zeros read as "none". */
    uint8_t  newborn_p1, parent_p1[SAVE_HEAD_FISH][2], pad_fam[3];
    /* drift-pressure tail (2026-09-15, the CHANGE gate): older saves read
     * zeros, and the youngest simply starts earning it from this build on */
    float    drift_acc[SAVE_HEAD_FISH];
    /* light settings tail (2026-09-15, the settings page): 0 seconds = the
     * default (older saves); auto 0 = MANUAL, the double-tap (the default) */
    uint16_t light_idle_s; uint8_t light_auto, light_manual_off;   /* auto 0 = MANUAL, the default */
    /* sand dollar tail (2026-09-15, the shop): the balance, the lifetime
     * total, the unlocks, the paid ledger, the two chore counters, the snail's
     * spot and the sword plant's leaves. Older saves read zeros: no dollars,
     * nothing bought, nothing paid - and the ledger then pays what the tank
     * already earned on the first tick, once. */
    int32_t  sd_balance, sd_earned;
    uint32_t sd_unlocks;
    uint32_t sd_paid_fish[SAVE_HEAD_FISH];
    int32_t  sd_colonies_paid, sd_inches_paid;
    int32_t  algae_colonies;
    float    trim_px;
    float    snail_x, snail_y;           /* 0 = not placed yet */
    float    veg_h3[VEG_FRONDS_MAX];     /* bed 3: zeros = VEG_START when it is bought */
    /* placement tail (2026-09-16, the placement page): the plant's centre x
     * (0 = the default spot) and its layer + 1 (0 = MIDDLE, an older save) */
    float    plant_x;
    uint8_t  plant_z1, plant_under, pad_place[2];   /* plant_under (0.4.1): 1 = the sword plant BEHIND THE SEAGRASS; 0 = IN FRONT (every save before) */
    /* the snail's tally (2026-09-16, its card): cells grazed clean, lifetime.
     * Older saves read 0 - it starts counting from this build on. */
    int32_t  snail_grazed;
    /* the castle's spot (2026-09-16): its centre x (0 = the default) and its
     * layer + 1 (0 = FRONT, an older save or one that never placed it) */
    float    castle_x;
    uint8_t  castle_z1, pad_castle[3];
    /* the coral (2026-09-23): its centre x (0 = the default), its layer + 1
     * (0 = MIDDLE, a save that never placed it) and its colour (0 = the
     * palette's first). Older saves read zeros: no coral until it is bought. */
    float    coral_x;
    uint8_t  coral_z1, pad_coral[3];
    uint32_t coral_rgb;
    float    coral_growth;               /* CORAL_START..1 (0 = a save from before it grew: full) */
    /* the reef cluster (2026-09-24): its centre x (0 = the default), its
     * layer + 1, its look, its growth (0 = full). Older saves: no cluster. */
    float    cluster_x;
    uint8_t  cluster_z1, cluster_scheme;
    /* the fry for sale (0.3.5): the offer's seed (0 = none drawn yet). In
     * the cluster's padding, zeros in every older save; free on main. */
    uint16_t fry_seed;
    float    cluster_growth;
    /* the shrimp school (2026-09-29): how many (0 = an older save, or none
     * bought), the pellets eaten toward the next, the seconds before another
     * may join. Positions are not saved: a load puts them in the grass. */
    uint8_t  shrimp_n, shrimp_food;
    uint16_t fry_age_min;                /* the fry offer's age, tank minutes (0.3.5, the shrimp's padding) */
    float    shrimp_cool;
    int32_t  shrimp_eaten;               /* pellets eaten, lifetime (its card): in the tail's padding, so still 1664 B */
    /* the release that wrote it (2026-09-29, version.h PT_RELEASE_NUM:
     * 0x000200 = 0.2.0); 0 = a build from before release numbers */
    uint32_t saved_release;
    /* the meals a tank that sold a fish owes before its next fry (2026-10-01,
     * progression_sell_fish): player_feedings must reach this. 0 = no fish
     * was ever sold (every older save; it sat in the struct's tail padding,
     * which every build wrote as zeros - still 1672 B). */
    int32_t  sale_meals_need;
    /* a worn tank's way up (2026-10-02, the watch: tank_screen_*): settings
     * SCREEN, 1 = TURNED. Older saves (and every other board) read 0: NORMAL. */
    uint8_t  screen_turned;
    /* 0.3.2's two settings, in what was screen_turned's padding (every build
     * wrote it as zeros, so older saves read the defaults; still 1688 B, and
     * nothing moves for 0.4's tails after it): orient - bit 0 = ROTATION
     * locked, bit 1 = the locked way up is turned over (tank_orient);
     * autofeed_off - 1 = AUTO FEED off. */
    uint8_t  orient, autofeed_off, pad_screen;
    /* the urchin (2026-10-02): its x on the floor (0 = not placed yet: it
     * starts by the reef bed) and the grass it has eaten, lifetime, in the
     * trim's px (its card). Older saves read zeros. */
    float    urchin_x;
    float    urchin_grazed_px;
    /* the lights-out notice (2026-10-03): 1 = a double-tap has turned the
     * light off once and the keeper was told how. In the tail's padding,
     * which every build wrote as zeros - still 1688 B; older saves read 0
     * and get the notice once. */
    uint8_t  light_tip_seen;
    /* the toolbox's LOCK (0.3.5): 1 = bare fingers never wipe or cut. In
     * light_tip_seen's padding, which every build wrote as zeros - still
     * 1688 B; older saves read 0, unlocked. 0.4.2 sunset the LOCK: ignored
     * on load, always written 1 (an older build then keeps the rule). */
    uint8_t  tools_locked;
    uint8_t  fry_sold, sd_receipts;      /* the fry offer's blanks, bit k = fry k bought (0.3.5); the starting set's receipts
                                            (0.4.1, tank_t.sd_receipts) in what was pad_tip - zeros in every older save */
    /* the genes (0.4, heredity): per fish, [GS_HAS] 1 = written by 0.4+ (an
     * older save reads 0: its fish keep the look they have - every one
     * CLASSIC / CLASSIC / BARS - and the copies they carry are rolled once,
     * at that load), the shown shape / fins / pattern, the five carried
     * copies (GENE_*), the gene that mutated at its birth + 1, and the
     * from_b / from_carried bits. The shown colours stay in body / accent. */
    uint8_t  genes[SAVE_HEAD_FISH][12];
    /* identity (0.4, the tank link's layout): the tank's ID, each fish's, and
     * its two parents'. Zero = not saved (a pre-0.4 save): the load hands out
     * fresh IDs and takes the parents' from their slots (tank_ensure_ids) -
     * a parent sold before that first load is a slot no more, so its child's
     * parent_uid stays 0. */
    uint32_t tank_uid, fish_uid[SAVE_HEAD_FISH], parent_uid[SAVE_HEAD_FISH][2];
    /* who each fish is (0.4, 2026-10-05), so the genes and IDs above find
     * their fish after a rollback: a hash of what a fish is for life - its
     * kind and its birth temper (fish_print: preset, bold0, sociable0, set
     * by tank_make_fish and never changed; a fry takes a kind no living fish
     * has). An OLDER build keeps this tail and writes its own head under it
     * (newer_keep): it may sell a fish (the rest move down a slot) or breed a
     * fry into a slot whose tail is a sold fish's, so the load matches tail
     * to fish by print, not by slot (tail_slot). 0 = not saved (a 0.4 dev
     * save from before the prints, or an empty slot): that slot's tail is
     * taken as its fish's, as it was written. */
    uint32_t fish_print[SAVE_HEAD_FISH];
    /* the tank link (0.4, docs/tank-link-0.4.md): bit i = fish i was next door
     * when this was saved. Read back through tail_slot like the genes; a boot
     * that finds one brings it home from bubbles LINK_RESTORE_MS later (the
     * host may still hold it on its last lease). link_born_away (0.4.1, audit
     * P5; pad_link[0] until then, written 0): bit i = fish i is one of ours
     * born next door, still owed its welcome (fish_t.born_away) - only with
     * its link_away bit. */
    uint8_t  link_away, link_born_away, pad_link[2];
    /* 0.3.6 wrote 176 zero bytes here (1688..1863) and put the seahorse at
     * 1864: the 0.4 tail above is exactly that span, so a 0.3.x save loads
     * here as a tank without genes (as every older save does) and a 0.4
     * save loads on 0.3.x with its tail kept (the rollback below). */
    /* the seahorse (0.3.6): its seconds with the keeper, awake and asleep
     * (its card: days), its hitches and the trust it passed on. Older saves
     * (and main's) read zeros: a fresh count, which is right - they had none. */
    float    sh_s;
    int32_t  sh_hitches;
    float    sh_trust_passed;
    /* its snacks (0.3.6, later the same day): the count, the earning count,
     * the pay ledger, the cooldown. sh_eaten took pad_sh's place (zeros in
     * every 1880 save: a fresh count); the rest grew the save to 1892. */
    int32_t  sh_eaten;
    int32_t  sh_snack_pay, sd_snacks_paid;
    float    sh_snack_cool;
    /* the pumpkin lantern (0.3.6, the seasonal piece): its spot (0 = the
     * default) and its depth + 1 (0 = never placed: BEHIND). Older saves
     * read zeros. */
    float    pumpkin_x;
    uint8_t  pumpkin_z1, pad_pk[3];
    /* the order of the pieces (0.3.6, later the same day): a rank per slot
     * (castle, coral, cluster, pumpkin, plant). Older saves read zeros: the
     * old fixed order. */
    uint8_t  decor_rank[5], pad_rank[3];
    /* the decoration shelf (0.3.9): the owned placeable pieces put away.
     * Older saves read zero (everything in the tank); an older firmware
     * ignores it and the shelved piece stands in the tank at its kept spot. */
    uint32_t sd_shelved;
    /* the bubble volcano (0.3.9): its spot (0 = the default), its depth + 1
     * (0 = never placed: BEHIND), its rank among the pieces (the sixth slot:
     * decor_rank above holds five). Older saves read zeros. */
    float    volcano_x;
    uint8_t  volcano_z1, volcano_rank, pad_vo[2];
    /* LOCKED pieces (0.3.9): the owned placeable pieces a held finger passes
     * by. Older saves read zero (nothing locked); an older firmware ignores it. */
    uint32_t sd_locked;
    /* the strawberry crab (0.3.9): its x on the floor (0 = not placed yet) and
     * its seed pattern, and the pellets it has found (its card). Older saves
     * read zeros: a crab at its first spot, pattern 0, none found. */
    float    cr_x;
    uint8_t  cr_variant, pad_cr;
    uint16_t cr_eaten;
    uint16_t cr_found, cr_found_paid;   /* its sand dollar finds, and the ledger's count of them (0.3.9, in the old padding: sizeof stays 1936) */
    /* the crab's wait for its next find (0.3.9.1): seconds of lived time + 1,
     * so an older save's zero reads "never written" - the first-find window
     * again, a find soon for every keeper who updates. Until then a boot
     * started the wait again at 2-4 h of awake time. */
    uint32_t cr_find_wait;
    /* the world this tank was laid out in (0.3.9.3): its glass and its floor's
     * span, in its own px, and its film grid. A tank that moves to another
     * board (that board's version installed over the 1.8's, which runs on
     * every board) is laid out again in proportion: a castle 80% of the way
     * across stays 80% across. Older saves read zeros (see load_save). */
    uint16_t lay_w, lay_h, lay_fx0, lay_fx1;
    uint8_t  lay_cols, lay_rows, pad_lay[2];
    /* the seahorse's time with the keeper in whole seconds + 1 (0.4; 0 = an older save): sh_s at 1864 is a float,
     * which stops adding a frame at ~12 days - it is still written, for a rollback to read */
    uint32_t sh_secs;
    /* THE BACKGROUND (0.4.1, backgrounds.h): the one this tank shows (0 = Open Water; an older save reads it) */
    uint8_t  bg_now, pad_bg[3];
    /* THE SHELF'S MARKERS (0.4.1 audit round 2, Strato's "Marker now"; FIX-saves2.md): the marker of the last NEW TANK
     * journal, REMOVE journal and swap carry this save paid or applied (SHELF_MARK_*; 0 none). A record reads "paid" /
     * "applied" exactly when its marker is the save's - never by the wallet's figure. Zeros in every older save */
    uint32_t shelf_mark[3];
    /* THE CRITTERS' NAMES (0.4.2): the keeper's name for the snail, the urchin, the crab and the seahorse (CRIT_NAME_*),
     * lowercase, "" = none (the card reads the species). Display only: never the model's. Zeros in every older save */
    char     crit_name[4][FISH_NAME_MAX + 1];             /* (the four of 0.4.2: the snail, the urchin, the crab, the seahorse - the octopus's is oc_name, below) */
    /* SELECTIVE BREEDING (0.4.2): the pair the keeper picked for the next fry (fish uids, 0 = none) and what was paid
     * (the refund). Zeros in every older save */
    uint32_t breed_a, breed_b;
    uint16_t breed_paid; uint8_t pad_breed[2];
    /* SAND DOLLAR GIFTS (0.4.2, sdgift.h): the gift in flight (OUT), the giving count, the gifts taken (SEEN) - saved in the
       same write as sd_balance, the exactly-once rule. Zeros in every older save (nothing in flight, nothing seen) */
    sdg_book_t sdg;
    /* ITS STORY (0.4.2): each fish's seconds alive + 1 (0 = an older save: its grown age, a lower bound), the tank a
       gift came from (its home's uid; 0 = here), and whose they are (the fish's uid): read back by uid, not by slot or
       print - an older build (a rollback) moves its fish and writes their prints anew, never this tail */
    uint32_t lived_s1[SAVE_HEAD_FISH], from_tank[SAVE_HEAD_FISH], story_uid[SAVE_HEAD_FISH];
    /* OWED CARDS (0.4.2, audit PW2-2 / PW2-3; notice.h): the cards still to be said when it was saved - the tank badges
       (TMS_*), each fish slot's badges (MS_*, by the head's slot: written in the same save as fish[]), a stage card per slot
       (bit i) - and owed_check, the head they were written with (owed_sig: its release and its clock). They count only
       when owed_check is the head's: a save an older build rewrote (a rollback keeps this tail as it was, under a head it
       changed) owes nothing. Zeros in every older save: nothing owed */
    uint32_t owed_check, owed_tms;
    uint16_t owed_ms[SAVE_HEAD_FISH];
    uint8_t  owed_stage, pad_owed[3];
    /* THE PARAGON (0.4.3): each fish's word (tank_evo_pack: the three it is offered, or the part it kept), read back by
       its uid through story_uid's own slot j - an older build (a rollback) keeps this tail as it was. Zeros in every
       older save: not evolved, nothing rolled */
    uint16_t evo_w[SAVE_HEAD_FISH]; uint8_t pad_evo[4];
    /* THE BODY AND FIN VALUES (0.4.3 item 10): each fish's ten bytes (passport_stretch_from: body, body_c, finl, finl_c),
       read back by its uid through story_uid's own slot j, as the paragon's word is. Zeros in every older save: a named
       body, the set's own fins - every fish as it was. (2216..2279, docs/release-0.4.3.md "Save bytes: who appends where") */
    uint8_t stretch[SAVE_HEAD_FISH][PASSPORT_STRETCH]; uint8_t pad_stretch[4];
    /* THE CASTLE'S STAGE (0.4.3, Strato 11-21): 1..3, the stages bought (tank_t.castle_stage). Zero in every older save: a
       castle owned there loads as stage 1, the starter (his word: owners of the old castle start at the first stage) */
    uint8_t  castle_stage, pad_stage[3];
    /* THE OCTOPUS'S NEXT FIND (0.4.3, audit PE-1): 1 + the seconds of lived time left on its wait (the crab's cr_find_wait rule:
       one held up at the save is due again at the load, 1 + 0). Zero in every older save and in a 0.4.3 dev save (this was pad):
       not said - the load's fallback, a full wait. In the castle's pad, so the save stays 2304 (2304..2307: the 0.4.4 mound) */
    uint32_t oc_find_wait;
    /* THE OCTOPUS (0.4.3): its growth (0 the baby .. 65535 the adult), its finds taken and the ledger's count of them (the crab's
       pattern), the opening it favors. Zeros in every older save: none owned there, and one bought starts as a baby */
    uint16_t oc_growth, oc_found, oc_found_paid;
    uint8_t  oc_fav, oc_owned;
   /* oc_owned: 1 while one is owned - an older build masks bit 22 off sd_unlocks and saves it so, but keeps these
                                    bytes as they were: back on this build the octopus is still the keeper's (bought stays bought) */
    char     oc_name[FISH_NAME_MAX + 1];                  /* THE OCTOPUS'S NAME (0.4.3, Strato 11-22: "the octopus needs to be nameable"): as the four above, 7 letters */
    /* RESERVED (0.4.4): the octopus's mound - 2304..2307, kept for it by the 0.4.4 plan. Written zero here, never read */
    uint8_t  rsv_oc_mound[4];
    /* THE FESTIVE TREE (0.4.4, docs/festive-tree.md): its spot (0 = the default), its depth + 1 (0 = never placed: BEHIND), its
       rank among the pieces (the seventh slot: decor_rank and volcano_rank hold six), and its own record of what the keeper has
       (TREE_OWNED / _SHELVED / _LOCKED): an older build masks bit 23 off sd_unlocks, sd_shelved and sd_locked and saves them so,
       but keeps these bytes as they were (the newer tail) - back on this build the tree is still theirs, where they left it
       (bought stays bought, the octopus's oc_owned rule). Zeros in every older save: no tree */
    float    tree_x;
    uint8_t  tree_z1, tree_rank, tree_has, pad_tree[5];             /* (pad_tree: to the struct's 8-byte alignment - written zero, free) */
#ifdef TANK_P4
    /* ---- THE BIG SCREENS' FISH TAIL (0.4.3; P4 builds only - a pocket tank's save ends above) ----
     * p4_room: the room the pocket tanks' NEXT fields will take (they append at SAVE_MAIN_END, on every board: this
     * array shrinks by what they add, so the tail below never moves). A build that does not know a field yet keeps
     * the room's bytes as it found them and writes them back (s_p4_room), as newer_tail does past the end.
     * Then p4_magic (SAVE_P4_MAGIC: the tail is this layout - a pocket tank's save, or an older home-tank build's,
     * has none), and fish 7..11: every per-fish field of the head, in the same form, for slots SAVE_HEAD_FISH.. */
    uint8_t  p4_room[SAVE_P4_TAIL_AT - SAVE_MAIN_END];
    uint32_t p4_magic;
    fish_save_t fish_t[SAVE_TAIL_FISH];
    char     names_t[SAVE_TAIL_FISH][FISH_NAME_MAX + 1];
    uint32_t body_t[SAVE_TAIL_FISH], accent_t[SAVE_TAIL_FISH];
    uint32_t ms_seen_t[SAVE_TAIL_FISH];
    float    drift_acc_t[SAVE_TAIL_FISH];
    uint32_t sd_paid_fish_t[SAVE_TAIL_FISH];
    uint32_t fish_uid_t[SAVE_TAIL_FISH], parent_uid_t[SAVE_TAIL_FISH][2];
    uint32_t fish_print_t[SAVE_TAIL_FISH];
    uint32_t lived_s1_t[SAVE_TAIL_FISH], from_tank_t[SAVE_TAIL_FISH], story_uid_t[SAVE_TAIL_FISH];
    uint8_t  genes_t[SAVE_TAIL_FISH][12];
    uint16_t owed_ms_t[SAVE_TAIL_FISH];
    uint8_t  parent_p1_t[SAVE_TAIL_FISH][2];
    uint16_t link_away_t, link_born_away_t, owed_stage_t;   /* bit k = slot SAVE_HEAD_FISH + k (the head's: link_away, link_born_away, owed_stage) */
    uint8_t  pad_p4[2];
    uint16_t evo_w_t[SAVE_TAIL_FISH]; uint8_t pad_evo_t[2];                     /* THE PARAGON's word, fish 7..11 (0.4.3) */
    uint8_t  stretch_t[SAVE_TAIL_FISH][PASSPORT_STRETCH]; uint8_t pad_stretch_t[2];   /* THE BODY AND FIN VALUES, fish 7..11 */
#endif
    /* never a field: where this build's fields end and a newer build's tail
     * begins (SAVE_FIELDS_END; new fields go above it) */
    uint8_t  newer_tail[];
} save_t;
enum { GS_HAS, GS_SHAPE, GS_FINS, GS_PATTERN, GS_CARRIED, GS_MUTATED = GS_CARRIED + GENE_N, GS_FROM_B, GS_FROM_CARRIED, GS_N };
_Static_assert(GS_N <= 12, "the genes tail holds 12 bytes a fish");
/* the smallest PTK2 save (pre-upkeep, 2026-08-30): anything shorter is not
 * ours. Every later build wrote sizeof(save_t) of its day - 448, 1112, 1304,
 * 1408, 1440, 1456 ... - and load_save takes ANY such length, so a tail only
 * ever appends and never needs its size recorded here. (Until 2026-09-14 the
 * load walked a fixed list of tail offsets; the seen-masks build's 1440 was
 * 1436 padded to the int64's alignment, no offset matched, and the birth-flow
 * flash replaced a live tank with two fry.) */
#define SAVE_CORE_SIZE   offsetof(save_t, veg_growth)
/* the one field ever added MID-struct: bubble_x (2026-09-14) went in ahead of
 * the seen masks, and the browser installer's first builds (public 09-13 ..
 * 09-14) had already written saves without it - 1432 bytes, the masks
 * starting where bubble_x now sits. load_save slides them into place, so a
 * tank kept since the first install updates clean (its badges stay seen and
 * the bubble column stays put). Never add a field mid-struct again. */
#define SAVE_PRE_BUBBLE_SIZE 1432
_Static_assert(offsetof(save_t, ms_seen) == offsetof(save_t, bubble_x) + sizeof(float),
               "the pre-bubble migration expects the seen masks right after bubble_x");
_Static_assert(offsetof(save_t, bubble_x) + sizeof(((save_t *)0)->ms_seen) + sizeof(uint32_t) == SAVE_PRE_BUBBLE_SIZE,
               "the pre-bubble migration expects the 1432-byte layout's masks to end at 1432");

/* ---- SAVE LAYOUT LOCK (2026-09-29): a new field goes at the END of save_t
 * with its own assert here; never edit an existing line here. ----
 * Every tank on a keeper's board is read back through these offsets after a
 * browser update, so they are frozen: a failing assert means the change just
 * moved (scrambled) every saved tank - put the field at the end instead. The
 * array bounds are in here too (N_FISH_MAX, VEG_BEDS, VEG_FRONDS_MAX,
 * ALGAE_CELLS, FISH_NAME_MAX): growing one shifts everything after it, so a
 * bigger bound needs a new tail, not a bigger array. The numbers hold on both
 * builds: no pointers or longs, int64_t aligns to 8 and bool is 1 byte on the
 * device's xtensa gcc and on the 64-bit sim alike (both compilers measured
 * the same 1656 bytes, 2026-09-29). The sizes older builds wrote, all still
 * loadable: 448, 1112, 1304, 1408, 1432 (pre-bubble), 1440, 1456, 1480, 1608,
 * 1616, 1624, 1640, 1656 - sim/testdata/saves holds them. */
_Static_assert(SAVE_MAGIC == 0x50544b32u, "SAVE LAYOUT LOCK: a new magic = every saved tank starts fresh");
_Static_assert(sizeof SAVE_NVS_NS == 5 && sizeof SAVE_NVS_KEY == 5, "SAVE LAYOUT LOCK: the NVS namespace / key are \"tank\" / \"save\"");
#define SAVE_AT(f, off) _Static_assert(offsetof(save_t, f) == (off), "SAVE LAYOUT LOCK: save_t." #f " moved")
#define FISH_AT(f, off) _Static_assert(offsetof(fish_save_t, f) == (off), "SAVE LAYOUT LOCK: fish_save_t." #f " moved")
FISH_AT(preset, 0); FISH_AT(stage, 1); FISH_AT(evo_spare, 2); FISH_AT(size, 4); FISH_AT(trust, 8);
FISH_AT(bold, 12); FISH_AT(sociable, 16); FISH_AT(bold0, 20); FISH_AT(sociable0, 24);
FISH_AT(hunger, 28); FISH_AT(energy, 32); FISH_AT(stress, 36); FISH_AT(curiosity, 40);
FISH_AT(age_s, 44); FISH_AT(rest_dx, 48); FISH_AT(rest_dy, 52);
FISH_AT(eaten, 56); FISH_AT(eaten_player, 60); FISH_AT(ms_bits, 64);
_Static_assert(sizeof(fish_save_t) == 68, "SAVE LAYOUT LOCK: fish_save_t is frozen (a new per-fish field = a new save_t tail array)");
SAVE_AT(magic, 0); SAVE_AT(saved_unix, 8); SAVE_AT(clock, 16);
SAVE_AT(light_override, 20); SAVE_AT(light_on, 21); SAVE_AT(arrival_pending, 22); SAVE_AT(n_fish, 23);
SAVE_AT(feed_spot_x, 24); SAVE_AT(player_feedings, 28); SAVE_AT(hold_approaches, 32); SAVE_AT(tank_ms_bits, 36);
SAVE_AT(fish, 40);                                             /* 6 x 68 */
SAVE_AT(veg_growth, 448); SAVE_AT(algae, 460); SAVE_AT(trims, 1104); SAVE_AT(cells_cleaned, 1108);   /* upkeep, 08-30 */
SAVE_AT(veg_h, 1112);                                          /* fronds, 09-04 */
SAVE_AT(setup_pending, 1304); SAVE_AT(pad_id, 1305); SAVE_AT(names, 1308);                            /* identity, 09-13 */
SAVE_AT(body, 1356); SAVE_AT(accent, 1380); SAVE_AT(bubble_x, 1404);
SAVE_AT(ms_seen, 1408); SAVE_AT(tank_ms_seen, 1432);           /* seen masks, 09-13 */
SAVE_AT(newborn_p1, 1436); SAVE_AT(parent_p1, 1437); SAVE_AT(pad_fam, 1449);                          /* family, 09-14 */
SAVE_AT(drift_acc, 1452);                                      /* drift, 09-15 */
SAVE_AT(light_idle_s, 1476); SAVE_AT(light_auto, 1478); SAVE_AT(light_manual_off, 1479);              /* light, 09-15 */
SAVE_AT(sd_balance, 1480); SAVE_AT(sd_earned, 1484); SAVE_AT(sd_unlocks, 1488); SAVE_AT(sd_paid_fish, 1492);   /* shop, 09-15 */
SAVE_AT(sd_colonies_paid, 1516); SAVE_AT(sd_inches_paid, 1520); SAVE_AT(algae_colonies, 1524);
SAVE_AT(trim_px, 1528); SAVE_AT(snail_x, 1532); SAVE_AT(snail_y, 1536); SAVE_AT(veg_h3, 1540);
SAVE_AT(plant_x, 1604); SAVE_AT(plant_z1, 1608); SAVE_AT(plant_under, 1609); SAVE_AT(pad_place, 1610);                            /* placement, 09-16 */
SAVE_AT(snail_grazed, 1612);
SAVE_AT(castle_x, 1616); SAVE_AT(castle_z1, 1620); SAVE_AT(pad_castle, 1621);                         /* castle, 09-16 */
SAVE_AT(coral_x, 1624); SAVE_AT(coral_z1, 1628); SAVE_AT(pad_coral, 1629); SAVE_AT(coral_rgb, 1632);  /* coral, 09-23 */
SAVE_AT(coral_growth, 1636);
SAVE_AT(cluster_x, 1640); SAVE_AT(cluster_z1, 1644); SAVE_AT(cluster_scheme, 1645);                   /* reef cluster, 09-24 */
SAVE_AT(fry_seed, 1646); SAVE_AT(cluster_growth, 1648);                                                 /* (1646: pad_cluster until 0.3.5's fry seed) */
/* (the next field: SAVE_AT(its_name, 1652 or its type's alignment past it);) */
_Static_assert(sizeof(save_t) >= 1656, "SAVE LAYOUT LOCK: save_t only ever grows");
SAVE_AT(shrimp_n, 1652); SAVE_AT(shrimp_food, 1653); SAVE_AT(fry_age_min, 1654); SAVE_AT(shrimp_cool, 1656);   /* shrimp, 09-29 (1654: pad_shrimp until 0.3.5's fry clock) */
SAVE_AT(shrimp_eaten, 1660);
_Static_assert(sizeof(save_t) >= 1664, "SAVE LAYOUT LOCK: save_t only ever grows");
SAVE_AT(saved_release, 1664);                                                                          /* release stamp, 09-29 (0.2.0) */
_Static_assert(sizeof(save_t) >= 1672, "SAVE LAYOUT LOCK: save_t only ever grows");
SAVE_AT(sale_meals_need, 1668);                                                                        /* a fish sold, 10-01 */
_Static_assert(sizeof(save_t) >= 1672, "SAVE LAYOUT LOCK: save_t only ever grows");
SAVE_AT(screen_turned, 1672); SAVE_AT(orient, 1673); SAVE_AT(autofeed_off, 1674); SAVE_AT(pad_screen, 1675);                  /* the watch's way up, 10-02 */
_Static_assert(sizeof(save_t) >= 1680, "SAVE LAYOUT LOCK: save_t only ever grows");
SAVE_AT(urchin_x, 1676); SAVE_AT(urchin_grazed_px, 1680);                                              /* the urchin, 10-02 */
_Static_assert(sizeof(save_t) >= 1688, "SAVE LAYOUT LOCK: save_t only ever grows");
SAVE_AT(light_tip_seen, 1684); SAVE_AT(tools_locked, 1685); SAVE_AT(fry_sold, 1686); SAVE_AT(sd_receipts, 1687);   /* the lights-out notice, 10-03; the toolbox's LOCK and the fry's blanks, 0.3.5 */
_Static_assert(sizeof(save_t) >= 1688, "SAVE LAYOUT LOCK: save_t only ever grows");
SAVE_AT(genes, 1688);                                                                                  /* the genes, 0.4 */
_Static_assert(sizeof(save_t) >= 1760, "SAVE LAYOUT LOCK: save_t only ever grows");
SAVE_AT(tank_uid, 1760); SAVE_AT(fish_uid, 1764); SAVE_AT(parent_uid, 1788);                          /* identity, 0.4 (the tank link) */
_Static_assert(sizeof(save_t) >= 1840, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 1836 of fields, padded to 8 */
/* (the next field: SAVE_AT(its_name, 1836 or its type's alignment past it);) */
SAVE_AT(fish_print, 1836);                                                                             /* who each fish is, 0.4 (rollbacks) */
_Static_assert(sizeof(save_t) >= 1864, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 1860 of fields, padded to 8 */
SAVE_AT(link_away, 1860); SAVE_AT(link_born_away, 1861); SAVE_AT(pad_link, 1862);                    /* fish next door, 0.4 (the tank link); born there, 0.4.1 */
_Static_assert(sizeof(save_t) >= 1864, "SAVE LAYOUT LOCK: save_t only ever grows");
SAVE_AT(sh_s, 1864); SAVE_AT(sh_hitches, 1868); SAVE_AT(sh_trust_passed, 1872); SAVE_AT(sh_eaten, 1876);  /* the seahorse, 0.3.6 (1876: pad_sh until its snacks) */
_Static_assert(sizeof(save_t) >= 1880, "SAVE LAYOUT LOCK: save_t only ever grows");
SAVE_AT(sh_snack_pay, 1880); SAVE_AT(sd_snacks_paid, 1884); SAVE_AT(sh_snack_cool, 1888);               /* its snacks, 0.3.6 */
_Static_assert(sizeof(save_t) >= 1896, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 1892 of fields, padded to 8 */
SAVE_AT(pumpkin_x, 1892); SAVE_AT(pumpkin_z1, 1896); SAVE_AT(pad_pk, 1897);                            /* the pumpkin lantern, 0.3.6 */
_Static_assert(sizeof(save_t) >= 1904, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 1900 of fields, padded to 8 */
SAVE_AT(decor_rank, 1900); SAVE_AT(pad_rank, 1905);                                                    /* the pieces' order, 0.3.6 */
_Static_assert(sizeof(save_t) >= 1912, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 1908 of fields, padded to 8 */
SAVE_AT(sd_shelved, 1908);                                                                             /* the decoration shelf, 0.3.9 (main's 0.4 tail must reserve 1908) */
_Static_assert(sizeof(save_t) >= 1912, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 1908 of fields, padded to 8 */
SAVE_AT(volcano_x, 1912); SAVE_AT(volcano_z1, 1916); SAVE_AT(volcano_rank, 1917); SAVE_AT(pad_vo, 1918);  /* the bubble volcano, 0.3.9 */
_Static_assert(sizeof(save_t) >= 1920, "SAVE LAYOUT LOCK: save_t only ever grows");
SAVE_AT(sd_locked, 1920);                                                                              /* the LOCK on a piece, 0.3.9 (main's 0.4 tail must reserve 1908..1935: the shelf, the volcano, the lock, the crab) */
_Static_assert(sizeof(save_t) >= 1928, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 1924 of fields, padded to 8 */
SAVE_AT(cr_x, 1924); SAVE_AT(cr_variant, 1928); SAVE_AT(pad_cr, 1929); SAVE_AT(cr_eaten, 1930);         /* the strawberry crab, 0.3.9 */
SAVE_AT(cr_found, 1932); SAVE_AT(cr_found_paid, 1934);                                                 /* its finds, 0.3.9 (the padding of the same day) */
_Static_assert(sizeof(save_t) >= 1936, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 1936 of fields */
SAVE_AT(cr_find_wait, 1936);                                                                           /* the wait for its next find, 0.3.9.1 (main's 0.4 tail must reserve 1936..1939) */
_Static_assert(sizeof(save_t) >= 1944, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 1940 of fields, padded to 8 */
SAVE_AT(lay_w, 1940); SAVE_AT(lay_h, 1942); SAVE_AT(lay_fx0, 1944); SAVE_AT(lay_fx1, 1946);            /* the world it was laid out in, 0.3.9.3 (main's 0.4 tail must reserve 1940..1951) */
SAVE_AT(lay_cols, 1948); SAVE_AT(lay_rows, 1949); SAVE_AT(pad_lay, 1950);                              /* (main's 0.4 tail must reserve 1940..1951) */
_Static_assert(sizeof(save_t) >= 1952, "SAVE LAYOUT LOCK: save_t only ever grows");
SAVE_AT(sh_secs, 1952);                                                                                 /* the seahorse's days, precise, 0.4 */
_Static_assert(sizeof(save_t) >= 1960, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 1956 of fields, padded to 8 */
SAVE_AT(bg_now, 1956); SAVE_AT(pad_bg, 1957);                                                          /* the background, 0.4.1 */
_Static_assert(sizeof(save_t) >= 1960, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 1960 of fields */
SAVE_AT(shelf_mark, 1960);                                                                             /* the shelf's markers, 0.4.1 round 2 */
_Static_assert(sizeof(save_t) >= 1976, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 1972 of fields, padded to 8 */
SAVE_AT(crit_name, 1972);                                                                              /* the critters' names, 0.4.2 */
_Static_assert(CRIT_NAME_OCTOPUS == 4 && CRIT_NAME_N == 5 && FISH_NAME_MAX == 7, "SAVE LAYOUT LOCK: crit_name is 4 x 8 bytes, the octopus's name 8 more at 2296");
_Static_assert(sizeof(save_t) >= 2008, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 2004 of fields, padded to 8 */
SAVE_AT(breed_a, 2004); SAVE_AT(breed_b, 2008); SAVE_AT(breed_paid, 2012); SAVE_AT(pad_breed, 2014);   /* SELECTIVE BREEDING, 0.4.2 */
SAVE_AT(sdg, 2016);                                                                                    /* sand dollar gifts, 0.4.2 */
_Static_assert(sizeof(sdg_book_t) == 88 && sizeof(sdg_entry_t) == 12 && SDG_SEEN_N == 6, "SAVE LAYOUT LOCK: sdg is 88 bytes");
_Static_assert(sizeof(save_t) >= 2104, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 2104 of fields */
SAVE_AT(lived_s1, 2104); SAVE_AT(from_tank, 2128); SAVE_AT(story_uid, 2152);                          /* ITS STORY, 0.4.2 */
_Static_assert(SAVE_HEAD_FISH == 6, "SAVE LAYOUT LOCK: lived_s1 / from_tank / story_uid are 6 x 4 bytes");
_Static_assert(sizeof(save_t) >= 2176, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 2176 of fields */
/* (the next field: SAVE_AT(its_name, 2176 or its type's alignment past it);) */
SAVE_AT(owed_check, 2176); SAVE_AT(owed_tms, 2180); SAVE_AT(owed_ms, 2184); SAVE_AT(owed_stage, 2196); SAVE_AT(pad_owed, 2197);   /* OWED CARDS, 0.4.2 */
_Static_assert(SAVE_HEAD_FISH == 6, "SAVE LAYOUT LOCK: owed_ms is 6 x 2 bytes");
SAVE_AT(evo_w, 2200); SAVE_AT(pad_evo, 2212);                                                           /* THE PARAGON, 0.4.3 */
_Static_assert(sizeof(save_t) >= 2216, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 2216 of fields */
SAVE_AT(stretch, 2216); SAVE_AT(pad_stretch, 2276);                                                     /* THE BODY AND FIN VALUES, 0.4.3 */
_Static_assert(SAVE_HEAD_FISH == 6 && PASSPORT_STRETCH == 10, "SAVE LAYOUT LOCK: stretch is 6 x 10 bytes");
SAVE_AT(castle_stage, 2280); SAVE_AT(pad_stage, 2281); SAVE_AT(oc_find_wait, 2284);                    /* THE CASTLE'S STAGE; THE OCTOPUS'S NEXT FIND, 0.4.3 */
SAVE_AT(oc_growth, 2288); SAVE_AT(oc_found, 2290); SAVE_AT(oc_found_paid, 2292); SAVE_AT(oc_fav, 2294); SAVE_AT(oc_owned, 2295);   /* THE OCTOPUS, 0.4.3 */
SAVE_AT(oc_name, 2296);                                                                                /* THE OCTOPUS'S NAME, 0.4.3 */
SAVE_AT(rsv_oc_mound, 2304);                                                                           /* RESERVED: the octopus's mound, 0.4.4 */
SAVE_AT(tree_x, 2308); SAVE_AT(tree_z1, 2312); SAVE_AT(tree_rank, 2313); SAVE_AT(tree_has, 2314); SAVE_AT(pad_tree, 2315);   /* THE FESTIVE TREE, 0.4.4 */
_Static_assert(sizeof(save_t) >= 2320, "SAVE LAYOUT LOCK: save_t only ever grows");   /* 2320 of fields */
/* (the next field: SAVE_AT(its_name, 2320), and SAVE_MAIN_END moves up by its size; pad_stage's three bytes and pad_tree's five (2315..2319) are written 0 and free) */
enum { TREE_OWNED = 1, TREE_SHELVED = 2, TREE_LOCKED = 4 };   /* save_t.tree_has */
static inline bool tree_had(uint8_t h) {   /* a tree, EXACTLY as a save writes one (0.4.4 audit TR-1: owned with its shelf's and its lock's bits,
                                              1 / 3 / 5 / 7) - any other byte is damage and no tree, as the octopus's byte must be exactly 1 */
    return (h & TREE_OWNED) && !(h & ~(TREE_OWNED | TREE_SHELVED | TREE_LOCKED));
}
/* A ROLLBACK keeps the newer build's tail (2026-10-05): a save longer than
 * this build's fields loads its head, and every save writes the bytes past
 * SAVE_FIELDS_END back as they were - so the update back up finds its tail
 * (0.4's genes and IDs, or whatever comes next) where it left it, under a
 * head the older build kept living. Builds before this one (0.3.2 and
 * older) load the head but drop the tail. A tail is written by the newer
 * build and read back under an OLDER build's head: anything in it that
 * belongs to a fish slot must find its fish by save_t.fish_print, and
 * anything else must still make sense if the older build changed the head. */
#define SAVE_FIELDS_END offsetof(save_t, newer_tail)
_Static_assert(SAVE_FIELDS_END >= 1952 && SAVE_FIELDS_END <= sizeof(save_t), "SAVE LAYOUT LOCK: newer_tail is the end of save_t's fields");
/* THE BIG SCREENS' FISH TAIL: where the pocket tanks' fields end today, and where the tail stands for good */
#ifdef TANK_P4
_Static_assert(offsetof(save_t, p4_room) == SAVE_MAIN_END, "SAVE LAYOUT LOCK: a new field goes above p4_room - move SAVE_MAIN_END up by its size, nothing else");
SAVE_AT(p4_magic, 2560); SAVE_AT(fish_t, 2564); SAVE_AT(names_t, 2904); SAVE_AT(body_t, 2944); SAVE_AT(accent_t, 2964); SAVE_AT(ms_seen_t, 2984);
SAVE_AT(drift_acc_t, 3004); SAVE_AT(sd_paid_fish_t, 3024); SAVE_AT(fish_uid_t, 3044); SAVE_AT(parent_uid_t, 3064); SAVE_AT(fish_print_t, 3104);
SAVE_AT(lived_s1_t, 3124); SAVE_AT(from_tank_t, 3144); SAVE_AT(story_uid_t, 3164); SAVE_AT(genes_t, 3184); SAVE_AT(owed_ms_t, 3244);
SAVE_AT(parent_p1_t, 3254); SAVE_AT(link_away_t, 3264); SAVE_AT(link_born_away_t, 3266); SAVE_AT(owed_stage_t, 3268); SAVE_AT(pad_p4, 3270);
SAVE_AT(evo_w_t, 3272); SAVE_AT(pad_evo_t, 3282); SAVE_AT(stretch_t, 3284); SAVE_AT(pad_stretch_t, 3334);   /* THE PARAGON, THE BODY AND FIN VALUES: fish 7..11 (0.4.3) */
_Static_assert(SAVE_TAIL_FISH == 5 && SAVE_FIELDS_END == 3336, "SAVE LAYOUT LOCK: the fish tail is five fish, 776 bytes at 2560");
/* (the tail's next field: SAVE_AT(its_name, 3336); a new PER-FISH field needs its _t twin here, and SVF at every use) */
#else
_Static_assert(SAVE_FIELDS_END == SAVE_MAIN_END, "SAVE LAYOUT LOCK: a new field - move SAVE_MAIN_END up by its size: the big screens' fish tail stands past it, at SAVE_P4_TAIL_AT");
#endif
_Static_assert(SAVE_MAIN_END <= SAVE_P4_TAIL_AT, "the pocket tanks' fields reached the big screens' fish tail: the save needs a new plan (docs/home-tank-0.4.3.md)");
#ifdef TANK_P4
#define SVF(sv, f, i)   (*((i) < SAVE_HEAD_FISH ? &(sv).f[(i)] : &(sv).f##_t[(i) - SAVE_HEAD_FISH]))
#define sv_bit(sv, f, i)     ((i) < SAVE_HEAD_FISH ? ((sv).f >> (i) & 1) != 0 : ((sv).f##_t >> ((i) - SAVE_HEAD_FISH) & 1) != 0)
#define sv_bit_set(sv, f, i) do { if ((i) < SAVE_HEAD_FISH) (sv).f |= (uint8_t)(1u << (i)); else (sv).f##_t |= (uint16_t)(1u << ((i) - SAVE_HEAD_FISH)); } while (0)
#else
#define SVF(sv, f, i)   ((sv).f[(i)])
#define sv_bit(sv, f, i)     (((sv).f >> (i) & 1) != 0)
#define sv_bit_set(sv, f, i) ((sv).f |= (uint8_t)(1u << (i)))
#endif
#define SAVE_KEEP_MAX   8192         /* a longer blob than this is not a save of ours: its head loads, no tail is kept */
/* NVS budget: the save is one blob in the nvs partition (0x9000, 0x6000 =
 * 6 pages of 4096 B; tools/make_installer.py pins the row). A page is 126
 * entries of 32 B, and NVS keeps one page free for its garbage collection:
 * 5 x 126 = 630 entries usable. A blob costs an entry per 32 B, a header per
 * chunk (a chunk stays on one page) and an index entry, and nvs_set_blob
 * writes the new copy before it erases the old - on top of the director's
 * parked "bk" copy, three at once at worst. At 4000 B (a page's worth) that
 * is 3 x ~128 = ~390 entries, plus ~10 for the settings, "bat"/"hist" and
 * the batlog's "bed": under 2/3 of the 630, so GC always has room. Past it,
 * saves can start failing for space, and any nvs_flash_init error makes
 * main.c ERASE the partition. 2320 B today (0.4.3: the paragon 2200, the creator's stretch 2216, the
 * castle's stage 2280, the octopus 2288 and its name 2296..2303, past 0.4.2's tails; the list is in
 * docs/release-0.4.3.md, "Save bytes: who appends where"; 0.4.4: the octopus's mound 2304..2307 (reserved), the festive
 * tree 2308..2319; ~73 entries a copy): 1680 B of headroom. A
 * rolled-back tank writes the newer build's length instead (SAVE_FIELDS_END).
 * MY TANKS holds the save in a slot of SHELF_SAVE_MAX (3840, shelf.h), under the 4000 the NVS math allows: that is the
 * budget. A longer save cannot go on the shelf (a rolled-back tank's newer save: shelf_swap refuses it). */
#define SAVE_NVS_BUDGET SHELF_SAVE_MAX
_Static_assert(SAVE_NVS_BUDGET <= 4000, "the shelf's slot outgrew the NVS budget - see the math above");
_Static_assert(sizeof(save_t) <= SAVE_NVS_BUDGET, "the save outgrew its budget (the NVS math above, a MY TANKS slot)");
_Static_assert(SAVE_KEEP_MAX >= SAVE_NVS_BUDGET, "a save of ours is always kept whole");

/* OWED CARDS (0.4.2): the head a record was written with - its release and its clock (the tank's seconds: every tick and
   every slept span moves it, so a head another build wrote since has another). Not the wall-clock stamp: a SWAP IN and a
   restore restamp that one, and the record must go with its tank onto the shelf and back. Never 0 for a real head (the
   tag), so an older save's zeros owe nothing */
static uint32_t owed_mix(uint32_t h) { h ^= h >> 16; h *= 0x85ebca6bu; h ^= h >> 13; h *= 0xc2b2ae35u; h ^= h >> 16; return h; }   /* (a bijection) */
static uint32_t owed_sig(const save_t *sv) {   /* (the two fields mixed in turn, never XORed side by side: a change in one can't
                                                  be cancelled by a matching change in the other's bits) */
    uint32_t c; memcpy(&c, &sv->clock, sizeof c);
    return owed_mix(owed_mix(sv->saved_release ^ 0x4f574544u) + c) | 1u;   /* ("OWED") */
}

float progression_time_scale = 1.0f;

/* seconds of tended life per fish. A double (0.3.5): a float summed a frame
 * at a time rounds every step once it passes ~36 h (its step is 1/64 s
 * there, 1/32 past ~73 h) - with elder at 96 h it came anywhere from 89 h
 * to 105 h depending on the frame rate. The save keeps a float, once. */
static double s_age[N_FISH_MAX];
/* ITS STORY (0.4.2): seconds alive per fish - every second awake and asleep, in full, next door too (s_age counts sleep
 * at SLEEP_GROWTH_FRAC) - and the tank a gift came from (its passport's home; 0 = born or bought here). Saved in the
 * tail (lived_s1, from_tank); a fish from an older save starts at its grown age, a lower bound. They move with their
 * fish as s_age does. */
static double   s_lived[N_FISH_MAX];
static uint32_t s_from[N_FISH_MAX];
/* (0.4.3 audit r2, R2-L9) ITS STORY of a fish of ours that left by GIVE or SWAP, newest first: if the same fish comes back to
   this tank with our own passport (a swap's ABORT, a gift restored from bubbles) it keeps its FROM and lived time exactly as
   it left. Saved in the ITS STORY rows no fish uses (rows n_fish..5: its story_uid, lived_s1, from_tank); every reader matches
   those rows by a fish's uid, so an older build, or this one, never takes one for a fish here - no save growth */
typedef struct { uint32_t uid, from; double lived; } gone_t;
static gone_t s_gone[N_FISH_MAX];
static uint32_t s_loaded_release;    /* the release that wrote the save this boot loaded (0 = older / none) */
static int64_t  s_loaded_unix;       /* ... and its wall-clock stamp (0 = none) */
static uint8_t *s_newer;             /* a newer build's save tail, kept for every save (newer_keep; NULL = none) */
static size_t   s_newer_n;
static float s_since_save, s_dirty_since;
static bool  s_dirty;
static bool  s_ravenous;             /* begging/frenzy active until everyone's fed / give-up */
static float s_ravenous_t;           /* seconds spent begging (dash time excluded) */
static int   s_rav_feedings0;        /* player_feedings when the episode began (tank.ravenous_fed) */
static bool  s_gave_up;              /* AUTO FEED off: they begged, nobody came, nothing fell - no more begging
                                        until the keeper feeds (s_gave_feedings0) or someone is no longer starving */
static int   s_gave_feedings0;
static float s_starve_s[N_FISH_MAX]; /* seconds each fish has been starving in a lit tank with AUTO FEED off */
static bool  s_arrival_pending;
static float s_spawn_in = -1;        /* seconds until the spawning starts (-1 = not counting) */
static bool  s_prev_night;
static bool  s_booted;
static uint32_t s_wake_tms;          /* (0.4.2, audit PR-2) the tank badges this boot's wake earned in its slept span - owed to the
                                        boot's notice_sync (progression_wake_badges_take), dropped at the first tick (the boot is over) */
static uint32_t s_wake_said;         /* (0.4.2, PR-2's review) the same badges, until their notice is up on the glass: then saved at
                                        once (at the tick's end, with the other saves). The wake only marks the save dirty, and the
                                        coalesced save lands ~30 s on - a power cut before it re-lived the night from the old save and
                                        chimed the badge AGAIN. Saved when it shows, not at the first tick, so a cut under the boot show
                                        still owes it to the next boot - unless another save has put the badge on the flash first (a
                                        SWAP IN's carry, a fry born at the wake, the 30 s coalesce while a page holds the notice): then
                                        it is kept and never said, as every badge was before 0.4.2 */
/* (0.4.2, Discord D-5 "After sleep fish grow up without notice") the fish that grew up in this boot's slept span, by uid,
   with the stage they had before it: owed to the boot's notice_sync, which leaves their old stage in place, so the first
   notice_tick says "<NAME> IS NOW A JUVENILE" with its chime, as it does awake. Taken by the sync or dropped at the first tick,
   as s_wake_tms. (Their power-cut rule is any stage card's: saved once it is up, progression_tick) */
typedef struct { uint32_t uid; stage_t from; } wake_grew_t;
static wake_grew_t s_wake_grew[N_FISH_MAX];
static int         s_wake_grew_n;
/* OWED CARDS (0.4.2, audit PW2-2 / PW2-3; notice.h): what the loaded save still owed (by the uid of the fish in each of its
   slots), until notice_sync takes it (progression_owed_take); the tank's generation (a new one at every load and fresh
   tank: the notice queue is this tank's only once a sync took the same one); whether the save on the flash owes any card;
   and what THIS BOOT restored from it, by the uid in each slot - owed from an earlier start: that card coming up saves at
   once (a power cut can't say it a start later again); one only queued when an ordinary save came marks the save dirty */
static notice_owed_t s_owed_ld, s_owed_fl;
static uint32_t      s_owed_uid[N_FISH_MAX], s_owed_fl_uid[N_FISH_MAX];
static bool          s_owed_ld_on;
static unsigned      s_gen;
static bool          s_owed_flash;
static bool  s_setup_pending;        /* the first-run flow still owed (setup.c) */
/* the fish here and the places held for gifts we said yes to (ARRIVING notes) and for fry of ours courting next door
   (tank_t.fry_hold): every count against the cap is this one (the 11-02 sweep: births counted only the fish here and
   took a held place - a sixth fish, then the gift stalled; 11-03: a fry's yes held nothing, the same sixth fish). A GIVEN
   note holds its place too until the gift settles: GIVEN_LOST brings the fish back (11-03 rc: the giver refilled to five
   while the note was out, and the restore made a sixth) */
static bool fish_here(const tank_t *t, uint32_t uid) { for (int i = 0; i < t->n_fish; i++) if (t->fish[i].uid == uid) return true; return false; }
static bool fish_here_v(const void *t, uint32_t uid) { return fish_here((const tank_t *)t, uid); }
static int fish_held(const tank_t *t) {
    const gift_book_t *g = gift_of(t);
    int n = t->n_fish;
    if (g) for (int k = 0; k < g->n_given; k++) n += gift_note_live(&g->given[k]) || !fish_here(t, g->given[k].uid);   /* (a BACK note beside
                                                                                     its fish is that fish, counted once - 0.4.1) */
    if (g) for (int k = 0; k < g->n_arr; k++) n += !fish_here(t, g->arriving[k].uid);   /* (... and an ARRIVING note beside its fish, alive
                                                                                     here, its save not landed yet: 0.4.1) */
    for (int h = 0; h < TANK_FRY_HOLDS; h++) n += t->fry_hold[h].peer != 0;
    n += swap_held_places(swap_of(t), t->uid, fish_here_v, t);   /* FISH SWAP (0.4.3): b's place while a's note waits for it */
    return n;
}
int progression_fish_held(const tank_t *t) { return fish_held(t); }
/* THE CAP's guard (Strato 2026-11-03: at most POP_CAP fish, never more, on every path): a compare at every path that
   adds a fish and once a tick (here and tank_link_tick). The platform's hook says it (the sim fails the running
   selftest, the device logs once); nothing is taken from the keeper here */
void (*progression_cap_hook)(const tank_t *t, int held, const char *file, int line, const char *path);
void progression_cap_check_at(const tank_t *t, const char *file, int line, const char *path) {
    int held = fish_held(t);
    if (held > POP_CAP && held > t->cap_over && progression_cap_hook) progression_cap_hook(t, held, file, line, path);
}
/* a yes from the fry's home that still stands: heard lately (tank_link asks again every TANK_LINK_FRY_ASK_S), so the
   place it holds is still held when the fry gets there */
static bool fry_home_yes(const tank_t *t) { return t->fry_home_room == 1 && t->clock - t->fry_room_at <= TANK_LINK_FRY_FRESH_S; }
static int   s_newborn = -1;         /* the arrival still owed its birth flow (setup.c), or -1 */
/* ... and the ones after it (2026-10-05: a fry from next door arrived while
   another's welcome was up - the one slot was overwritten, and the done of
   the first dropped the second). Not saved: a reboot keeps the first */
static int8_t s_newborn_q[N_FISH_MAX]; static int s_newborn_qn;
static void owe_birth(int slot) {
    if (s_newborn < 0) { s_newborn = slot; return; }
    if (slot == s_newborn) return;
    for (int i = 0; i < s_newborn_qn; i++) if (s_newborn_q[i] == slot) return;
    if (s_newborn_qn < N_FISH_MAX) s_newborn_q[s_newborn_qn++] = (int8_t)slot;
}
static int   s_sd_pending;           /* dollars awarded and not yet shown (the toast) */
/* THE TRAVEL BOWL (0.4.2, docs/move-fish-0.4.2.md; the code is far below): what the board's `move` record says, kept
   here so nothing reads the flash in a frame - who waits (or is on its way in), its name and kind. ~28 bytes */
enum { MOVE_NONE, MOVE_OUT, MOVE_IN };
static struct { uint8_t state, kind; bool known, offered, mine; uint32_t uid, dst_shelf, dst_uid; char name[FISH_NAME_MAX + 1]; } s_bowl;
enum { SHELF_MARK_BUY, SHELF_MARK_RM, SHELF_MARK_CARRY };
static uint32_t s_mark[3];                 /* save_t.shelf_mark: loaded and saved with the tank; carried through a reset */
static bool    s_carry_seen;              /* the boot found a swap's carry (applied at the wake, or already applied): swap_carry ends it */
static bool    s_marks_known;             /* the markers came from a loaded save, or a reset journal: the shelf may settle by them */
/* a fresh marker for a shelf record of `kind`: never 0, never the save's own (so a record reads "not paid" until the save
   that pays it lands). The platform's entropy (esp_random on the boards); without it (the selftests) a mix of a counter
   that never restarts in the process, the clock and the old marker */
static uint32_t new_mark(int kind) {
    static uint32_t n;
    for (;;) {
        uint32_t z;
        if (tank_entropy) z = tank_entropy();
        else {
            uint64_t x = ((uint64_t)++n * 0x9E3779B97F4A7C15ull) ^ ((uint64_t)clock_port_now_unix() << 20) ^ s_mark[kind] ^ ((uint64_t)kind << 40);
            x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull; x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
            z = (uint32_t)(x ^ (x >> 31));
        }
        if (z && z != s_mark[kind]) return z;
    }
}
static int32_t s_sale_need;               /* player_feedings the next fry waits for since a fish was sold or given (0 = none) */
static bool    s_sold_before_035;         /* the save loaded: a 0.3.4 or older tank's sale (its fry wait saved), never marked */
static uint16_t s_fry_seed;               /* the fry offer (progression_fry_*): its seed, 0 = none drawn */
static double   s_fry_age;                /* ... its age in tank seconds (a double, as s_age) */
static uint8_t  s_fry_sold;               /* ... bit k = fry k bought */

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static void mark_dirty(void) { if (!s_dirty) { s_dirty = true; s_dirty_since = 0; } }
bool progression_dirty(void) { return s_dirty; }

float progression_age_s(const tank_t *t, int idx) { (void)t; return idx >= 0 && idx < N_FISH_MAX ? (float)s_age[idx] : 0; }
double progression_lived_s(const tank_t *t, int idx) { return idx >= 0 && idx < t->n_fish ? s_lived[idx] : 0; }
uint32_t progression_fish_from(const tank_t *t, const fish_t *f) {
    long i = f - t->fish;
    return i >= 0 && i < t->n_fish ? s_from[i] : 0;
}
bool  progression_arrival_pending(void) { return s_arrival_pending; }
bool  progression_setup_pending(void)   { return s_setup_pending; }
void  progression_setup_done(tank_t *t) { s_setup_pending = false; progression_save(t); }
int   progression_newborn(void)         { return s_newborn; }
uint32_t progression_loaded_release(void) { return s_loaded_release; }
int64_t  progression_loaded_unix(void) { return s_loaded_unix; }
void  progression_newborn_done(tank_t *t) {
    s_newborn = -1;
    while (s_newborn_qn > 0 && s_newborn < 0) {                       /* the next one owed, if it is still a fish here */
        int nb = s_newborn_q[0];
        for (int i = 1; i < s_newborn_qn; i++) s_newborn_q[i - 1] = s_newborn_q[i];
        s_newborn_qn--;
        if (nb >= 0 && nb < t->n_fish) s_newborn = nb;
    }
    progression_save(t);
}

static void set_ms(fish_t *f, uint32_t bit) { if (!(f->ms_bits & bit)) { f->ms_bits |= bit; mark_dirty(); } }
/* DECLINED (0.4.4 audit r1): the fish row's evo_spare. DW-1: the paragon word saves the wait in steps rounded up, so each
   load used to restart it on a step - every awake stretch under a step between two power-offs was lost, and short glances
   never ran a wait down. The carry is what the rounding added, in units, rounded down: read back, the wait is the one saved
   or at most one unit (< 5 s) longer - never shorter, a restart never shortens it. DW-2: the three declined, until the roll */
static uint16_t evo_spare(const fish_t *f, uint16_t w) {      /* w: its word, tank_evo_pack's (the wait's step, rounded up) */
    unsigned c = 0;
    if ((w & 31) == EVO_WAIT_MARK && !(w & EVO_SHOWN)) {
        const double over = (double)(w >> 5 & 0x3ff) * EVO_WAIT_STEP_S - f->evo_wait;
        if (over > 0) { c = (unsigned)(over / EVO_WAIT_CARRY_S); if (c > 63) c = 63; }   /* (rounded down: a cast, not floor) */
    }
    return (uint16_t)(c | (unsigned)tank_evo_trio_code(f->evo_declined) << 6);
}
static void evo_spare_to(fish_t *f, uint16_t sp) {
    if (f->evo) return;
    if (f->evo_wait > 0) f->evo_wait -= (sp & 63) * EVO_WAIT_CARRY_S;   /* (a step is 64 units: it stays above 0) */
    if (!tank_evo_ready(f)) f->evo_declined = tank_evo_trio_three(sp >> 6);
}
/* ---- sand dollars ---- */
const sd_item_t SD_ITEMS[SD_ITEM_COUNT] = {
    { SD_ITEM_PLANT, "SWORD PLANT", "BROAD, VERTICAL LEAVES", "MORE COVER FOR YOUR CRITTERS", SD_PRICE_PLANT },   /* Strato's words (2026-09-16); the second line is 28 chars, the shop modal is 352 wide for it */
    { SD_ITEM_SNAIL, "SNAIL",       "GRAZES THE GLASS CLEAN,",   "EVEN WHILE THE TANK SLEEPS",  SD_PRICE_SNAIL },
    { SD_ITEM_CASTLE, "CASTLE",     "A STONE GATE AND TWO TURRETS", "WITH A DEN FOR A CRAB",    SD_PRICE_CASTLE },   /* 2026-09-16; 0.4.3: in stages (SD_STAGED below) - these are the starter's words, its price the starter's */
    { SD_ITEM_CORAL,  "CORAL",      "A BRANCHING REEF CORAL,",   "GROWS FOR WEEKS, YOUR COLOR", SD_PRICE_CORAL },    /* 2026-09-23 */
    { SD_ITEM_CLUSTER, "REEF CLUSTER", "A MATURE REEF ON A ROCK,", "FILLS OUT, THEN IT BLOOMS",  SD_PRICE_CLUSTER },  /* 2026-09-24: the dearest; three looks on its page */
    { SD_ITEM_SHRIMP,  "SHRIMP",    "A SCHOOL OF CHERRY SHRIMP", "THEY EAT SCRAPS AND MULTIPLY", SD_PRICE_SHRIMP },
    { SD_ITEM_URCHIN,  "SEA URCHIN", "NIBBLES THE TALL GRASS,",  "EVEN WHILE THE TANK SLEEPS",  SD_PRICE_URCHIN },  /* 2026-10-02: the episode 5 promise, a resident like the snail */  /* 2026-09-29: a resident, like the snail; Strato: "should mention that they multiply" (28 chars, as the plant's) */
    { SD_ITEM_SEAHORSE, "SEAHORSE",  "HOLDS ON TO YOUR FINGER,",  "FISH TRUST YOU TWICE AS FAST", SD_PRICE_SEAHORSE },  /* 0.3.6: the tame one (28 chars, as the plant's) */
    { SD_ITEM_PUMPKIN, "PUMPKIN",    "GLOWS WHEN THE LIGHTS GO OUT", "FOR OCTOBER, YOURS TO KEEP", SD_PRICE_PUMPKIN },  /* 0.3.6: the seasonal lantern (Strato 10-17) */
    { SD_ITEM_VOLCANO, "VOLCANO",    "A CONE OF ROCK AND LAVA,",    "GLOWING BUBBLES RISE FROM IT", SD_PRICE_VOLCANO },  /* 0.3.9: DonB's bubble volcano (28 chars, as the plant's) */
    { SD_ITEM_CRAB,    "STRAWBERRY CRAB", "DIGS UP SAND DOLLARS,",      "NAPS IN THE CASTLE OR CAVE", SD_PRICE_CRAB },  /* 0.3.9: the strawberry crab (Vulcanite's crab, Strato's strawberry sheets) */
    { SD_ITEM_OCTOPUS, "OCTOPUS",         "STARTS SMALL AND GROWS UP,", "FINDS SAND DOLLARS, HIDES",  SD_PRICE_OCTOPUS },  /* 0.4.3 (docs/octopus.md): its bit is 22, its row 11 */
    { SD_ITEM_TREE,    "FESTIVE TREE",  "ITS LIGHTS TWINKLE AND GLOW", "FOR DECEMBER, YOURS TO KEEP", SD_PRICE_TREE },  /* 0.4.4 (docs/festive-tree.md): its bit is 23, its row 12; words and icon approved by Strato 11-25 */
};
/* the pumpkin's season (0.3.6; Strato 2026-10-17: "it can remain on their
 * board until they upgrade ... whatever release comes after oct 31 will
 * remove the pumpkin"): no date check - SD_PUMPKIN_IN_SHOP says whether
 * this build sells it; a keeper who has one keeps it (and its shop row, to
 * MOVE or SELL it) whatever the build */
bool progression_pumpkin_offered(const tank_t *t) {
    return (t->sd_unlocks & SD_ITEM_PUMPKIN) || SD_PUMPKIN_IN_SHOP;
}
/* the tree's season (0.4.4): the pumpkin's rule - SD_TREE_IN_SHOP, never a date; an owner keeps it and its row */
bool progression_tree_offered(const tank_t *t) {
    return (t->sd_unlocks & SD_ITEM_TREE) || SD_TREE_IN_SHOP;
}
/* A FIND'S LEDGER as loaded (audit PE-5): the save's paid count is never above its found count, and never more than one behind it.
   An honest save is at most one behind (a coin taken, the save before the next tick's pay); a damaged one (found 65535, paid 0)
   would pay every find it claims in one tick - 327,675 sand dollars from the octopus. One behind is still paid (the crab's
   first find, its badge); the rest is not money the tank earned */
static uint16_t found_paid_loaded(uint16_t found, uint16_t paid) {
    if (paid > found) return found;
    return found - paid > 1 ? (uint16_t)(found - 1) : paid;
}
static void sd_award(tank_t *t, int n) {
    if (n <= 0) return;
    t->sd_balance += n; t->sd_earned += n; s_sd_pending += n;
    mark_dirty();
}
void progression_sd_toast(int n) { if (n > 0) s_sd_pending += n; }   /* the toast alone: money that moved by other means (0.4.2 gifts) */
int  progression_sd_take_award(void) { int n = s_sd_pending; s_sd_pending = 0; return n; }
void progression_sd_grant(tank_t *t, int n) {
    if (n >= 0) sd_award(t, n);
    else { t->sd_balance += n; if (t->sd_balance < 0) t->sd_balance = 0; mark_dirty(); }
}
/* the ledger against the tank: anything earned and not yet paid is paid now.
 * Runs every tick, so it is also the back pay for a save from before the
 * shop (paid bits all zero: the stages and the trust it already has, the
 * hundreds its counters already passed - once). MEALS are the exception: a
 * meal pays as it happens, so the count is adopted, not back-paid. */
static void rcpt_trust(tank_t *t) {          /* a full trust paid: one of the two a reset will not pay again (0.4.1) */
    unsigned n = SD_RCPT_TRUST(t->sd_receipts);
    if (n < 2) t->sd_receipts = (uint8_t)((t->sd_receipts & ~(3u << SD_RCPT_TRUST_SH)) | (n + 1) << SD_RCPT_TRUST_SH);
}
static void sd_tick(tank_t *t) {
    for (int i = 0; i < t->n_fish; i++) {
        fish_t *f = &t->fish[i]; uint32_t *paid = &t->sd_paid_fish[i];
        if ((f->ms_bits & MS_REACHED_JUV)   && !(*paid & SD_PAID_JUV))   { *paid |= SD_PAID_JUV;   sd_award(t, SD_STAGE_JUV); }
        if ((f->ms_bits & MS_REACHED_ADULT) && !(*paid & SD_PAID_ADULT)) { *paid |= SD_PAID_ADULT; sd_award(t, SD_STAGE_ADULT); }
        if ((f->ms_bits & MS_REACHED_ELDER) && !(*paid & SD_PAID_ELDER)) { *paid |= SD_PAID_ELDER; sd_award(t, SD_STAGE_ELDER); }
        if (f->trust >= 10.0f && !(*paid & SD_PAID_TRUST))               { *paid |= SD_PAID_TRUST; sd_award(t, SD_TRUST); rcpt_trust(t); }
    }
    for (int i = 0; i < t->n_fish; i++) {        /* a meal pays per fish, once per its own gap (0.3.9) */
        fish_t *f = &t->fish[i];
        if (f->meal_due && f->meal_pay_wait <= 0) { sd_award(t, SD_MEAL); f->meal_pay_wait = SD_MEAL_GAP_S; }
        f->meal_due = false;
    }
    int32_t hund = t->algae_colonies / SD_CHORE_EVERY;
    if (hund > t->sd_colonies_paid) { sd_award(t, SD_CHORE * (hund - t->sd_colonies_paid)); t->sd_colonies_paid = hund; }
    hund = (int32_t)(t->trim_px / (PX_PER_CM * SD_TRIM_CM));
    if (hund > t->sd_inches_paid) { sd_award(t, SD_CHORE * (hund - t->sd_inches_paid)); t->sd_inches_paid = hund; t->sd_receipts |= SD_RCPT_GRASS; }
    if (t->sh_snack_pay > t->sd_snacks_paid) { sd_award(t, SD_SNACK * (t->sh_snack_pay - t->sd_snacks_paid)); t->sd_snacks_paid = t->sh_snack_pay; }   /* the seahorse's snack (0.3.6) */
    while (t->oc_found > t->oc_found_paid) { t->oc_found_paid++; sd_award(t, SD_OCTO_FIND); }   /* THE OCTOPUS's sand dollar, taken (0.4.3): 5 each */
    while (t->cr_found > t->cr_found_paid) {    /* the crab's sand dollar, taken (0.3.9): the first pays SD_CRAB_FIND and earns the badge, every one after it double */
        t->cr_found_paid++; sd_award(t, t->cr_found_paid == 1 ? SD_CRAB_FIND : SD_CRAB_FIND_AGAIN);
    }
}
/* ---- a piece in stages (0.4.3; progression.h) ---- */
typedef struct { int item, n; int price[CASTLE_STAGES]; const char *words[CASTLE_STAGES][2]; } sd_staged_t;
static const sd_staged_t SD_STAGED[] = {
    { 2, CASTLE_STAGES, { SD_PRICE_CASTLE, SD_PRICE_CASTLE_2, SD_PRICE_CASTLE_3 },
      { { "A STONE GATE AND TWO TURRETS", "WITH A DEN FOR A CRAB" },          /* (<= 28 chars a line: the modal is 352 wide) */
        { "TALLER TOWERS, WITH LIGHTS", "THAT GLOW IN THE DARK" },
        { "TWO MORE TOWERS, AND TORCHES", "BY THE GATE" } } },
};
static const sd_staged_t *staged(int item) {
    for (size_t k = 0; k < sizeof SD_STAGED / sizeof SD_STAGED[0]; k++) if (SD_STAGED[k].item == item) return &SD_STAGED[k];
    return NULL;
}
static uint8_t *stage_of(tank_t *t, int item) { return item == 2 ? &t->castle_stage : NULL; }   /* (where a staged piece's stage lives in the tank) */
int progression_stages(int item) { const sd_staged_t *g = staged(item); return g ? g->n : 1; }
int progression_stage(const tank_t *t, int item) {
    if (item < 0 || item >= SD_ITEM_COUNT || !(t->sd_unlocks & SD_ITEMS[item].bit)) return 0;
    return item == 2 ? (t->castle_stage >= 1 && t->castle_stage <= CASTLE_STAGES ? t->castle_stage : 1) : 1;   /* (no stage said - a tank built by hand, never the shop's or a
                                                                 load's: the starter here, as a load reads it; the picture's is tank_castle_stage) */
}
int progression_stage_price(int item, int stage) {
    if (item < 0 || item >= SD_ITEM_COUNT) return 0;
    const sd_staged_t *g = staged(item);
    if (!g) return stage == 1 ? SD_ITEMS[item].price : 0;
    return stage >= 1 && stage <= g->n ? g->price[stage - 1] : 0;
}
int progression_next_price(const tank_t *t, int item) { return progression_stage_price(item, progression_stage(t, item) + 1); }
const char *progression_stage_words(int item, int stage, int line) {
    if (item < 0 || item >= SD_ITEM_COUNT) return "";
    const sd_staged_t *g = staged(item);
    if (!g || stage < 1 || stage > g->n) return line ? SD_ITEMS[item].words2 : SD_ITEMS[item].words;
    return g->words[stage - 1][line ? 1 : 0];
}
static int spent_on(int item, int stages) {               /* what the first `stages` stages cost together */
    int v = 0;
    for (int k = 1; k <= stages; k++) v += progression_stage_price(item, k);
    return v;
}
int progression_sell_value(int item) { return item < 0 || item >= SD_ITEM_COUNT ? 0 : SD_ITEMS[item].price * SD_SELL_PCT / 100; }   /* (a piece as bought: a staged one's first stage) */
int progression_sell_value_of(const tank_t *t, int item) { return item < 0 || item >= SD_ITEM_COUNT ? 0 : spent_on(item, progression_stage(t, item)) * SD_SELL_PCT / 100; }
bool progression_sell(tank_t *t, int item) {
    if (item < 0 || item >= SD_ITEM_COUNT || !tank_decor_placeable(item)) return false;   /* the snail stays */
    const sd_item_t *it = &SD_ITEMS[item];
    if (!(t->sd_unlocks & it->bit)) return false;
    int back = progression_sell_value_of(t, item);         /* (before the bit goes: a staged piece pays for the stages it has, and all of it leaves) */
    t->sd_unlocks &= ~it->bit; t->sd_shelved &= ~it->bit; t->sd_locked &= ~it->bit;   /* sold from the tank or from the shelf alike; a sold piece's lock goes with it */
    t->sd_balance += back; s_sd_pending += back;
    tank_decor_reset(t, item);                             /* (its stage too: a later purchase starts at the first) */
    mark_dirty(); progression_save(t);
    return true;
}
/* ---- the decoration shelf (0.3.9) ---- */
/* ---- the critter shelf (0.4.2; tank.h SD_CRIT_BITS): a critter goes into its own jar on the shelf and RESTS there (its
   tick, its night, its pay all read tank_crit_in), its spot and counts kept; PUT BACK brings it back where it was, if there
   is room (CRIT_CAP). Both with a poof. ---- */
static bool crit_shelve(tank_t *t, uint32_t bit) {
    if (!(t->sd_unlocks & bit) || (t->sd_shelved & bit)) return false;
    tank_crit_poof(t, bit);                                /* it pops away where it is */
    tank_crit_settle(t, bit);                              /* (what it was in the middle of let go: a hold on the finger, a climb, a pellet) */
    t->sd_shelved |= bit;
    mark_dirty(); progression_save(t);                     /* the shelf sticks at once */
    return true;
}
static bool crit_unshelve(tank_t *t, uint32_t bit) {
    if (!(t->sd_unlocks & bit) || !(t->sd_shelved & bit) || !tank_crit_room(t)) return false;   /* (five in the water: shelve one first) */
    t->sd_shelved &= ~bit;
    tank_crit_settle(t, bit);                              /* where it was, at rest */
    tank_crit_poof(t, bit);                                /* ... and it pops back in */
    mark_dirty(); progression_save(t);
    return true;
}
bool progression_shelve(tank_t *t, int item) {
    if (item >= 0 && item < SD_ITEM_COUNT && (SD_ITEMS[item].bit & SD_CRIT_BITS)) return crit_shelve(t, SD_ITEMS[item].bit);
    if (item < 0 || item >= SD_ITEM_COUNT || !tank_decor_placeable(item)) return false;
    const sd_item_t *it = &SD_ITEMS[item];
    if (!(t->sd_unlocks & it->bit) || (t->sd_shelved & it->bit)) return false;
    tank_decor_poof(t, item);                              /* it pops away into a plume of bubbles (Strato 2026-10-19) */
    t->sd_shelved |= it->bit;
    { int s = tank_decor_slot(item); if (s >= 0) t->decor_rank[s] = 0; }   /* it leaves the stack; the others close up */
    mark_dirty(); progression_save(t);                     /* the shelf sticks at once, like a sale */
    return true;
}
bool progression_unshelve(tank_t *t, int item) {
    if (item >= 0 && item < SD_ITEM_COUNT && (SD_ITEMS[item].bit & SD_CRIT_BITS)) return crit_unshelve(t, SD_ITEMS[item].bit);
    if (item < 0 || item >= SD_ITEM_COUNT || !tank_decor_placeable(item)) return false;
    const sd_item_t *it = &SD_ITEMS[item];
    if (!(t->sd_unlocks & it->bit) || !(t->sd_shelved & it->bit)) return false;
    t->sd_shelved &= ~it->bit;
    tank_decor_raise(t, item);                             /* back on top of its depth, as a purchase lands (2026-10-17) */
    mark_dirty(); progression_save(t);
    return true;
}
/* ---- the LOCK on a piece (0.3.9) ---- */
bool progression_lock(tank_t *t, int item, bool on) {
    if (item < 0 || item >= SD_ITEM_COUNT || !tank_decor_placeable(item)) return false;
    const sd_item_t *it = &SD_ITEMS[item];
    if (!(t->sd_unlocks & it->bit)) return false;
    if (((t->sd_locked & it->bit) != 0) == on) return false;
    if (on) t->sd_locked |= it->bit; else t->sd_locked &= ~it->bit;
    mark_dirty(); progression_save(t);                     /* the lock sticks at once, like the shelf */
    return true;
}
/* a fish left and the slots above it moved down (tank_remove_fish: a sale, a gift): everything that names a fish by its
   slot follows its fish, and what named the one that left lets go (the 11-02 sweep: a gift leaving mid-welcome, mid-rename
   or under a queued notice renamed, sold or welcomed the WRONG fish) - the welcome owed and its queue here, the setup page's
   fish (a birth flow, a rename and its CANCEL), the keeper page's card and its armed SELL, the queued notices */
/* a parent leaving (sold, given): its name goes into the KIN book, so its fry here still name it on their FAMILY and
   ITS STORY pages (0.4.2; only its slot named it before - "?" after it left). The book keeps it while a fish here is
   its fry (kin_parent_here) */
static void kin_parent_leaving(const tank_t *t, int idx) {
    const fish_t *p = &t->fish[idx];
    for (int i = 0; i < t->n_fish; i++) {
        const fish_t *c = &t->fish[i];
        if (i == idx) continue;
        if (c->parent_a == idx || c->parent_b == idx || (p->uid && (c->parent_uid[0] == p->uid || c->parent_uid[1] == p->uid))) {
            kin_learn(p->uid, p->name, p->color, p->bold, p->sociable); return; }
    }
}
static const tank_t *s_kin_tank;                 /* (the tank booted: whose fry's parents the KIN book keeps) */
static bool kin_parent_here(uint32_t uid) {
    const tank_t *t = s_kin_tank;
    if (!t || !uid) return false;
    for (int i = 0; i < t->n_fish; i++) if (t->fish[i].parent_uid[0] == uid || t->fish[i].parent_uid[1] == uid) return true;
    return false;
}
static void fish_removed(tank_t *t, int idx) {
    if (s_newborn == idx) s_newborn = -1; else if (s_newborn > idx) s_newborn--;
    int n = 0;
    for (int i = 0; i < s_newborn_qn; i++) { int q = s_newborn_q[i]; if (q == idx) continue; s_newborn_q[n++] = (int8_t)(q > idx ? q - 1 : q); }
    s_newborn_qn = n;
    while (s_newborn < 0 && s_newborn_qn > 0) {         /* (the one owed left: the next in the queue) */
        int nb = s_newborn_q[0];
        for (int i = 1; i < s_newborn_qn; i++) s_newborn_q[i - 1] = s_newborn_q[i];
        s_newborn_qn--;
        if (nb >= 0 && nb < t->n_fish) s_newborn = nb;
    }
    setup_fish_removed(t, idx);
    render_fish_removed(idx);
    notice_fish_removed_of(t, idx);
}
/* ---- a fish sold (2026-10-01) ---- */
int progression_fish_value(const tank_t *t, int fish) {
    static const int worth[4] = { SD_FISH_FRY, SD_FISH_JUV, SD_FISH_ADULT, SD_FISH_ELDER };
    if (fish < 0 || fish >= t->n_fish) return 0;
    return (t->fish[fish].evo ? SD_FISH_PARAGON : worth[t->fish[fish].stage & 3]) * (t->fish[fish].ms_bits & MS_CROSSBRED ? 2 : 1);   /* a cross-tank fry: double (Strato 2026-10-05) */
}
/* fish of ours already on their way out but `except` - a GIVE confirmed, asked next door, accepted and swimming
   out: gone for the keeper's count (the 11-02 sweep: 3 fish, F given and swimming, G sold = ONE fish left) */
static int gifts_in_flight(const tank_t *t, int except) {
    const gift_book_t *g = gift_of(t);
    if (!g) return 0;
    const uint32_t u[4] = { g->want_uid, g->wait_uid, g->asking_uid, g->leaving_uid };
    int n = 0;
    for (int i = 0; i < t->n_fish; i++) {
        if (i == except) continue;
        for (int k = 0; k < 4; k++) if (u[k] && t->fish[i].uid == u[k]) { n++; break; }
    }
    return n;
}
bool progression_keeps_two(const tank_t *t, int fish) {   /* `fish` may go and the last pair still stays (the gifts on their way out gone) */
    return fish >= 0 && fish < t->n_fish && t->n_fish - gifts_in_flight(t, fish) > FISH_KEEP_MIN;
}
/* a fry still owed its welcome (the one up next, or one queued behind it). It holds ITSELF, never the other fish
   (0.4.2, Strato on the watch: SELL on another fish said LIGHT ON TO NAME THE FRY - "why does the other fry's name have
   anything to do with selling the other fish?"). Until 0.4.2 a welcome owed held every sale and gift: it opened within
   seconds then, and in a dark tank it now waits for the light. The slots follow their fish when one leaves (fish_removed) */
bool progression_welcome_owed(const tank_t *t, int fish) {
    if (fish < 0 || fish >= t->n_fish) return false;
    if (fish == s_newborn) return true;
    for (int i = 0; i < s_newborn_qn; i++) if (s_newborn_q[i] == fish) return true;
    return false;
}
static bool keeper_may_part(const tank_t *t, int fish) {   /* the keeper's own rules for selling or giving: the last pair stays, its own welcome first */
    const gift_book_t *g = gift_of(t);                     /* (a fish being given is not for sale meanwhile) */
    if (g && fish >= 0 && fish < t->n_fish && (t->fish[fish].uid == g->asking_uid || t->fish[fish].uid == g->leaving_uid)) return false;
    if (s_bowl.state && fish >= 0 && fish < t->n_fish && t->fish[fish].uid == s_bowl.uid) return false;   /* (the travel bowl's record stands for it: 0.4.2) */
    if (fish >= 0 && fish < t->n_fish && swap_holds(swap_of(t), t->fish[fish].uid)) return false;   /* (in a swap: 0.4.3) */
    return progression_keeps_two(t, fish) && !progression_welcome_owed(t, fish);
}
bool progression_fish_sellable(const tank_t *t, int fish) {
    /* ... and it is HERE: a fish next door swims on in that tank - sold, it went on visiting there, gone only at the door
       home (2026-11-02). It can be given where it is (progression_fish_givable) */
    return keeper_may_part(t, fish) && !t->fish[fish].away;
}
static void set_tms(tank_t *t, uint32_t bit);   /* (below) */
static void fry_age(tank_t *t, float seconds);
static void fry_partner_clear(tank_t *t);
/* a fish that left (sold, given): every visitor's time together with it starts over, and a pair it was in is let go -
   tank_link then tells the visitor's home, which stops holding a place for a fry that cannot come (0.4.1 audit round 1,
   R-link F1 = R-progression F5: the bond froze, the pair stuck, and the home showed THE TANK IS FULL at four fish) */
static void mate_left(tank_t *t, uint32_t uid) {
    if (!uid) return;
    for (int i = 0; i < 6; i++) if (t->bond[i].vis && t->bond[i].mate == uid) { t->bond[i].mate = 0; t->bond[i].s = 0; }
    if (t->fry_mate == uid) fry_partner_clear(t);
}
bool progression_sell_fish(tank_t *t, int fish) {
    if (!progression_fish_sellable(t, fish)) return false;
    int worth = progression_fish_value(t, fish);
    uint32_t uid = t->fish[fish].uid;
    kin_parent_leaving(t, fish);
    if (!tank_remove_fish(t, fish)) return false;
    fish_removed(t, fish);
    mate_left(t, uid);
    for (int i = fish; i < t->n_fish; i++) { s_age[i] = s_age[i + 1]; s_starve_s[i] = s_starve_s[i + 1]; s_lived[i] = s_lived[i + 1]; s_from[i] = s_from[i + 1]; }   /* the clocks move down with their fish */
    s_age[t->n_fish] = 0; s_starve_s[t->n_fish] = 0; s_lived[t->n_fish] = 0; s_from[t->n_fish] = 0;
    /* the slot it leaves is earned again by care, not handed back: a fry
       already on its way is called off, and the next one waits for
       SELL_FRY_MEALS more meals (care_gates) - every other gate was met long
       ago in a grown tank, so without this the fry would be in the grass
       within the minute */
    s_arrival_pending = false; s_spawn_in = -1;
    s_sale_need = t->player_feedings + SELL_FRY_MEALS;
    set_tms(t, TMS_FIRST_SALE);                            /* the first sale opens the shop's fry (0.3.5) */
    fry_age(t, 0);                                         /* ... and draws the first three */
    sd_award(t, worth);
    tank_emit(TEV_CONFIRM, -1);
    progression_save(t);                                   /* a sale sticks at once */
    return true;
}
bool progression_buy(tank_t *t, int item) {
    if (item < 0 || item >= SD_ITEM_COUNT) return false;
    const sd_item_t *it = &SD_ITEMS[item];
    if (t->sd_unlocks & it->bit) {                         /* owned: a staged piece's next stage (0.4.3), or nothing */
        uint8_t *st = stage_of(t, item);
        const int have = progression_stage(t, item), price = progression_stage_price(item, have + 1);
        if (!st || have >= progression_stages(item) || t->sd_balance < price) return false;
        t->sd_balance -= price; *st = (uint8_t)(have + 1);
        if (tank_decor_placeable(item)) tank_decor_set(t, item, tank_decor_x(t, item), tank_decor_z(t, item));   /* (a wider stage: back inside the glass's margin) */
        mark_dirty(); progression_save(t);                 /* an upgrade sticks at once; the piece stays where it stands, on the shelf too */
        return true;
    }
    if (t->sd_balance < it->price) return false;
    if (it->bit == SD_ITEM_PUMPKIN && !progression_pumpkin_offered(t)) return false;   /* out of season */
    if (it->bit == SD_ITEM_TREE && !progression_tree_offered(t)) return false;         /* (the tree's season, 0.4.4) */
    if ((it->bit & SD_CRIT_BITS) && !tank_crit_room(t)) return false;   /* CRIT_CAP critters in the water: shelve one first (0.4.2) */
    t->sd_balance -= it->price; t->sd_unlocks |= it->bit;
    if (it->bit == SD_ITEM_PLANT) tank_plant_place(t);
    if (it->bit == SD_ITEM_SNAIL) tank_snail_place(t);
    if (it->bit == SD_ITEM_CASTLE) { tank_castle_place(t); t->castle_stage = 1; }   /* the starter (0.4.3) */
    if (it->bit == SD_ITEM_CORAL) tank_coral_place(t);
    if (it->bit == SD_ITEM_CLUSTER) tank_cluster_place(t);
    if (it->bit == SD_ITEM_SHRIMP) { tank_shrimp_place(t, SHRIMP_START); t->shrimp_food = 0; t->shrimp_cool = 0; }
    if (it->bit == SD_ITEM_URCHIN) tank_urchin_place(t);
    if (it->bit == SD_ITEM_SEAHORSE) { tank_seahorse_place(t); t->sh_s = 0; t->sh_hitches = 0; t->sh_trust_passed = 0; }
    if (it->bit == SD_ITEM_PUMPKIN) tank_pumpkin_place(t);
    if (it->bit == SD_ITEM_VOLCANO) tank_volcano_place(t);
    if (it->bit == SD_ITEM_TREE) tank_tree_place(t);
    if (it->bit == SD_ITEM_CRAB) { t->cr_variant = (uint8_t)(tank_randf(t, 0, 255.999f)); tank_crab_place(t); }
    if (it->bit == SD_ITEM_OCTOPUS) { t->oc_growth = 0; t->oc_found = 0; t->oc_found_paid = 0; t->oc_fav = 0; t->oc_find_wait = -1; t->oc_sleep_owed = 0; tank_octopus_place(t); }   /* it arrives as a baby */   /* its seed pattern is drawn once, at the sale */
    if (tank_decor_placeable(item)) tank_decor_raise(t, item);   /* the piece placed last goes on top (2026-10-17) */
    progression_save(t);                                   /* a purchase sticks at once */
    return true;
}
bool progression_bg_buy(tank_t *t, int bg) {
    if (bg <= BG_OPEN || bg >= BG_N || (t->sd_unlocks & SD_ITEM_BG(bg)) || t->sd_balance < SD_PRICE_BG) return false;
    t->sd_balance -= SD_PRICE_BG; t->sd_unlocks |= SD_ITEM_BG(bg); t->bg_now = (uint8_t)bg;
    progression_save(t);                                   /* a purchase sticks at once */
    return true;
}
bool progression_bg_use(tank_t *t, int bg) {
    if (bg < BG_OPEN || bg >= BG_N || (bg != BG_OPEN && !(t->sd_unlocks & SD_ITEM_BG(bg)))) return false;
    if (t->bg_now != bg) { t->bg_now = (uint8_t)bg; progression_save(t); }
    return true;
}
/* ---- SELECTIVE BREEDING (0.4.2; docs/release-0.4.2.md item 10) ---- */
bool progression_breed_owned(const tank_t *t) { return (t->sd_unlocks & SD_ITEM_BREED) != 0; }
bool progression_breed_buy(tank_t *t) {
    if (progression_breed_owned(t) || t->sd_balance < SD_PRICE_BREED) return false;
    t->sd_balance -= SD_PRICE_BREED; t->sd_unlocks |= SD_ITEM_BREED;
    progression_save(t);                                   /* a purchase sticks at once */
    return true;
}
/* ---- THE FISH LAB (0.4.3 item 10) ---- */
bool progression_lab_owned(const tank_t *t) { return (t->sd_unlocks & SD_ITEM_LAB) != 0; }
bool progression_lab_buy(tank_t *t) {
    if (progression_lab_owned(t) || t->sd_balance < SD_PRICE_LAB) return false;
    t->sd_balance -= SD_PRICE_LAB; t->sd_unlocks |= SD_ITEM_LAB;
    progression_save(t);                                   /* a purchase sticks at once */
    return true;
}
int progression_lab_why(const tank_t *t) {
    if (!progression_lab_owned(t)) return LAB_NOT_OWNED;
    if (!progression_fry_room(t)) return LAB_FULL;        /* (no place for a fry) */
    if (s_newborn >= 0) return LAB_WELCOME;                /* (0.4.3 audit r1 PE-3) room, but a fry is still owed its welcome: said so, as the
                                                              shop's fry card says it - never TANK FULL */
    return t->sd_balance < SD_PRICE_LAB_FRY ? LAB_SHORT : LAB_OK;
}
bool progression_from_lab(const tank_t *t, int fish) { return fish >= 0 && fish < t->n_fish && s_from[fish] == STORY_FROM_LAB; }
static int breed_find(const tank_t *t, uint32_t uid) {   /* one of ours by uid, here or next door, or -1 */
    for (int i = 0; i < t->n_fish; i++) if (uid && t->fish[i].uid == uid) return i;
    return -1;
}
static bool breed_set(const tank_t *t) { return t->breed_a && t->breed_b; }
int progression_breed_slot(const tank_t *t, int k) {
    int i = breed_find(t, k ? t->breed_b : t->breed_a);
    return i >= 0 && !t->fish[i].away ? i : -1;
}
static void breed_clear(tank_t *t) { t->breed_a = t->breed_b = 0; t->breed_paid = 0; mark_dirty(); }
static void breed_refund(tank_t *t) {                     /* back in the wallet with the +N toast - never counted as earned */
    int n = t->breed_paid;
    breed_clear(t);
    if (n > 0) { t->sd_balance += n; s_sd_pending += n; }
}
bool progression_breed_pair(tank_t *t, int a, int b) {
    if (!progression_breed_owned(t) || breed_set(t) || a == b || a < 0 || b < 0 || a >= t->n_fish || b >= t->n_fish) return false;
    const fish_t *fa = &t->fish[a], *fb = &t->fish[b];
    if (fa->away || fb->away || fa->born_away || fb->born_away || !fa->uid || !fb->uid) return false;   /* (both here, ours, home) */
    if (t->sd_balance < SD_PRICE_PAIR) return false;
    t->sd_balance -= SD_PRICE_PAIR; t->breed_a = fa->uid; t->breed_b = fb->uid; t->breed_paid = SD_PRICE_PAIR;
    progression_save(t);
    return true;
}
bool progression_breed_unpair(tank_t *t) {
    if (!breed_set(t)) return false;
    breed_refund(t); progression_save(t);
    return true;
}
int progression_breed_state(const tank_t *t, int *young) {
    if (young) *young = -1;
    if (!breed_set(t)) return BREED_NONE;
    int a = breed_find(t, t->breed_a), b = breed_find(t, t->breed_b);
    if (a < 0 || b < 0) return BREED_NONE;                 /* (gone: the tick refunds it) */
    if (t->fish[a].stage < STAGE_ADULT || t->fish[b].stage < STAGE_ADULT) {
        if (young) *young = t->fish[a].stage < STAGE_ADULT ? a : b;
        return BREED_WAITING;
    }
    return progression_fish_held(t) >= POP_CAP ? BREED_FULL : BREED_READY;
}
int progression_breed_waits_for(const tank_t *t, bool *away, int *also) {
    if (away) *away = false;
    if (also) *also = -1;
    if (!breed_set(t)) return -1;
    int a = breed_find(t, t->breed_a), b = breed_find(t, t->breed_b);
    if (a < 0 || b < 0) return -1;                         /* (gone: the tick refunds it) */
    if (t->fish[a].away || t->fish[b].away) {
        if (away) *away = true;
        if (also && t->fish[a].away && t->fish[b].away) *also = b;
        return t->fish[a].away ? a : b;
    }
    if (t->fish[a].stage < STAGE_ADULT) return a;
    if (t->fish[b].stage < STAGE_ADULT) return b;
    return -1;
}
/* a pair whose fish is no longer ours (sold, given away, gone for good): undone, refunded. A fish next door is still
   ours - the pair and its fry wait for it (pick_parents, do_arrival) */
static void breed_check(tank_t *t) {
    if (breed_set(t) && (breed_find(t, t->breed_a) < 0 || breed_find(t, t->breed_b) < 0)) { breed_refund(t); progression_save(t); }
}
void progression_breed_check(tank_t *t) { breed_check(t); }   /* (the selftests: what each tick does, without a booted progression) */
const char *const *progression_sd_earn_lines(void) {
    static char lines[SD_EARN_LINES][30]; static const char *ptr[SD_EARN_LINES + 1]; static bool made;
    if (!made) {
        /* <= 25 chars each: the modal is 336 px wide at scale 2 */
        snprintf(lines[0], 30, "+%d  EACH FISH YOU FEED", SD_MEAL);
        snprintf(lines[1], 30, "+%d/%d/%d  A FISH GROWS UP", SD_STAGE_JUV, SD_STAGE_ADULT, SD_STAGE_ELDER);
        snprintf(lines[2], 30, "+%d  A NEW FRY IS BORN", SD_BIRTH);
        snprintf(lines[3], 30, "+%d  A FISH FULLY TRUSTS", SD_TRUST);
        snprintf(lines[4], 30, "+%d  %d ALGAE COLONIES", SD_CHORE, SD_CHORE_EVERY);
        snprintf(lines[5], 30, "+%d  %d CM OF GRASS CUT", SD_CHORE, SD_TRIM_CM);
        snprintf(lines[6], 30, "+%d  THE SEAHORSE SNACKS", SD_SNACK);
        snprintf(lines[7], 30, "+%d/%d  THE CRAB DIGS ONE UP", SD_CRAB_FIND, SD_CRAB_FIND_AGAIN);   /* the first, then every one after (the badge's reward) */
        for (int i = 0; i < SD_EARN_LINES; i++) ptr[i] = lines[i];
        ptr[SD_EARN_LINES] = NULL; made = true;
    }
    return ptr;
}
static void set_tms(tank_t *t, uint32_t bit) { if (!(t->tank_ms_bits & bit)) { t->tank_ms_bits |= bit; mark_dirty(); } }

/* the stage the age has earned. Only the director's set_age (`down`) takes
 * one away: a fish grown up under shorter stage times (0.3.4 and before)
 * keeps its stage on the longer ones and grows on from there. */
static void apply_stage(fish_t *f, double age, bool down) {
    stage_t st = age >= STAGE_ELDER_AGE ? STAGE_ELDER : age >= STAGE_ADULT_AGE ? STAGE_ADULT
               : age >= STAGE_JUV_AGE ? STAGE_JUV : STAGE_FRY;
    if (st < f->stage && !down) st = f->stage;
    if (st != f->stage) { f->stage = st; mark_dirty(); }         /* silent surprise */
    if (st >= STAGE_JUV)   set_ms(f, MS_REACHED_JUV);
    if (st >= STAGE_ADULT) set_ms(f, MS_REACHED_ADULT);
    if (st >= STAGE_ELDER) set_ms(f, MS_REACHED_ELDER);
}

/* size: base by stage, plus a meal-fed bonus; never shrinks below stage base */
static void apply_growth(fish_t *f) {
    static const float stage_scale[4] = { 0.55f, 0.78f, 1.04f, 1.23f };  /* elder +14% (2026-08-30) */
    float fed = 1.0f + clampf(f->eaten / 60.0f, 0, 1) * 0.18f;
    f->size = f->base_size * stage_scale[f->stage] * fed;
}

static const uint32_t POP_TMS[N_FISH_MAX + 1] = { 0, 0, TMS_PAIR, TMS_TRIO, TMS_QUARTET, TMS_QUINTET, 0 };   /* (six: no badge - P2) */
/* every count the tank has reached, up to the fish it has now (0.4.1, Bananna on Discord 11-04: a square with five fish
   showed no "first mutation" slot - its third fish came as a gift, and a gift marked no count, so the tank never had
   its trio and the badge that waits for it never showed). Every arrival marks through here: a birth, a fry bought,
   a gift, a gift coming back from bubbles - and a save loads through it, so a tank that missed a count before gets
   it back quietly at the boot (notice_sync follows the load) */
static void pop_marks(tank_t *t) {
    int n = 0;                                     /* (a fry of ours born next door counts once it is home: its welcome
                                                      says it - progression_fry_home; 0.4.1 audit P4) */
    for (int i = 0; i < t->n_fish; i++) n += !t->fish[i].born_away;
    for (int k = 2; k <= n && k <= N_FISH_MAX; k++) if (POP_TMS[k]) set_tms(t, POP_TMS[k]);
}

/* the parents: the two most trusting grown fish - or, with fewer than two
 * grown (at two fish no stage is gated), the most trusting of the rest fill
 * in, so there is always a pair to court (2026-09-24: the spawning needs
 * two fish in the grass; tank_add_fish already fell back to fish 0 and 1) */
static float parent_rank(const fish_t *f) { return (f->stage >= STAGE_ADULT ? 100.0f : 0.0f) + f->trust; }
static int slot_of_uid(const tank_t *t, uint32_t uid) {   /* one of ours, here (not next door), or -1 */
    for (int i = 0; i < t->n_fish; i++) if (uid && t->fish[i].uid == uid && !t->fish[i].away) return i;
    return -1;
}
static int partner_slot(const tank_t *t) {             /* the visitor picked to court here (cross-tank fry), or -1 */
    if (!t->fry_partner) return -1;
    for (int k = 0; k < N_VISIT_MAX; k++)
        if (t->vis_used[k] && t->fish[N_FISH_MAX + k].uid == t->fry_partner && !t->fish[N_FISH_MAX + k].homeward) return N_FISH_MAX + k;
    return -1;
}
static void pick_parents(const tank_t *t, int *pa, int *pb) {
    if (breed_set(t)) {                                      /* SELECTIVE BREEDING (0.4.2): the keeper's pair, over every other pick and
                                                                any visitor's - once both are here and grown. Until then nobody: never a
                                                                stand-in (a birth waits staged: forced, at a wake, a parent growing or next door) */
        int x = progression_breed_slot(t, 0), y = progression_breed_slot(t, 1);
        bool grown = x >= 0 && y >= 0 && t->fish[x].stage >= STAGE_ADULT && t->fish[y].stage >= STAGE_ADULT;
        *pa = grown ? x : -1; *pb = grown ? y : -1;
        return;
    }
    int a = -1, b = -1;
    for (int i = 0; i < t->n_fish; i++) {
        if (t->fish[i].away) continue;                       /* (a fish next door courts nobody here) */
        float r = parent_rank(&t->fish[i]);
        if (a < 0 || r > parent_rank(&t->fish[a])) { b = a; a = i; }
        else if (b < 0 || r > parent_rank(&t->fish[b])) b = i;
    }
    int v = partner_slot(t);                                 /* a visitor courts our best (phase 5) - or the one it grew close to */
    if (v >= 0 && tank_link_cross_waits(t)) { *pa = a; *pb = -1; return; }   /* its fry has no visitor place to swim home in: nobody
                                                                courts for it until one opens (0.4.1 audit round 2, R2L-1: the coin's
                                                                visitor danced every ~30 s and no fry came) */
    if (v >= 0 && a >= 0) {
        int m = slot_of_uid(t, t->fry_mate);
        if (m >= 0) a = m;
        b = v;
    }
    *pa = a; *pb = b;
}
/* cross-tank fry (phase 5, Strato 2026-10-05): every visitor that has been
 * here a minute gets one coin per birth - heads, it is the one to court our
 * best. Its home is asked for room (tank_link); at the birth, both with room
 * = a coin for whose fry it is. */
#define FRY_PARTNER_AFTER_S 60.0f
#define FRY_PARTNER_ODDS    0.5f
static void fry_partner_roll(tank_t *t) {
    if (breed_set(t)) return;                                 /* SELECTIVE BREEDING: the keeper's pair wins - no visitor partner while it is set */
    if (t->fry_partner && partner_slot(t) < 0) { t->fry_partner = 0; t->fry_mate = 0; t->fry_home_room = -1; t->fry_asked = false; }   /* it left (its time together stays) */
    for (int k = 0; k < N_VISIT_MAX; k++) {
        const fish_t *f = &t->fish[N_FISH_MAX + k];
        if (!t->vis_used[k] || f->homeward || t->clock - t->vis_since[k] < FRY_PARTNER_AFTER_S) continue;
        bool rolled = false; int freek = -1;
        for (int j = 0; j < N_VISIT_MAX; j++) { if (t->fry_rolled[j] == f->uid) rolled = true; if (!t->fry_rolled[j] && freek < 0) freek = j; }
        if (rolled || freek < 0) continue;
        if (!s_arrival_pending) continue;                     /* the coin is for OUR fry, staged: otherwise the partner it makes would be
                                                                 nobody's and would block time together (on the boards, 2026-10-06) */
        t->fry_rolled[freek] = f->uid;
        if (!t->fry_partner && tank_randf(t, 0, 1) < FRY_PARTNER_ODDS) { t->fry_partner = f->uid; t->fry_home_room = -1; t->fry_asked = false; }
    }
}
/* time together: each visitor here, beside one of ours (BOND_NEAR_PX), builds
   time with it; a goal of its own (5-10 min, random), kept across visits
   while the tank is awake. At the goal the pair is the next fry's: they court
   when the light checklist is met (cross_ready) */
#define BOND_NEAR_PX 120.0f
#define BOND_FAR_RATE 0.3f                                   /* in the tank together, not side by side: time still builds, slower */
#define BOND_MIN_S   300.0f
#define BOND_MAX_S   600.0f
#define BOND_SWITCH_S 60.0f                                  /* a visitor's first minute: it may still pick another fish of ours */
static int bond_slot(tank_t *t, uint32_t vis, bool make) {
    int worst = -1;
    for (int i = 0; i < 6; i++) {
        if (t->bond[i].vis == vis && vis) return i;
        if (!make) continue;
        bool here = false;
        for (int k = 0; k < N_VISIT_MAX; k++) here |= t->vis_used[k] && t->fish[N_FISH_MAX + k].uid == t->bond[i].vis;
        if (here && t->bond[i].vis) continue;                 /* (never a visitor that is here) */
        if (worst < 0 || !t->bond[i].vis || (t->bond[worst].vis && t->bond[i].s < t->bond[worst].s)) worst = i;
    }
    if (!make || worst < 0) return -1;
    t->bond[worst].vis = vis; t->bond[worst].mate = 0; t->bond[worst].s = 0;
    t->bond[worst].need = tank_randf(t, BOND_MIN_S, BOND_MAX_S);
    return worst;
}
static void bond_tick(tank_t *t, float dt) {
    for (int k = 0; k < N_VISIT_MAX; k++) {
        if (!t->vis_used[k]) continue;
        const fish_t *v = &t->fish[N_FISH_MAX + k];
        if (v->homeward || v->stage < STAGE_JUV) continue;  /* (a fry swimming home grows close to nobody) */
        int m = -1; float md = BOND_NEAR_PX;
        for (int i = 0; i < t->n_fish; i++) {
            if (t->fish[i].away || t->fish[i].stage < STAGE_JUV) continue;
            float d = tank_dist(v->x, v->y, t->fish[i].x, t->fish[i].y);
            if (d < md) { md = d; m = i; }
        }
        int b = bond_slot(t, v->uid, m >= 0);
        if (b < 0) continue;
        if (m >= 0 && (!t->bond[b].mate || (t->bond[b].mate != t->fish[m].uid && t->bond[b].s < BOND_SWITCH_S))) t->bond[b].mate = t->fish[m].uid;
        if (m >= 0 && t->bond[b].mate == t->fish[m].uid) t->bond[b].s += dt;          /* side by side */
        else if (slot_of_uid(t, t->bond[b].mate) >= 0) t->bond[b].s += dt * BOND_FAR_RATE;   /* the same water */
        if (t->bond[b].s >= t->bond[b].need && !t->fry_partner && !breed_set(t)) {   /* close: the pair is the next fry's (not over a keeper's pair) */
            t->fry_partner = v->uid; t->fry_mate = t->bond[b].mate; t->fry_home_room = -1; t->fry_asked = false;
        }
    }
}
/* the time-together pair courts when: both here, the glass clean, a nursery
   bed, and room for the fry in one of the two tanks (ours, or its home's -
   asked by tank_link) */
static bool cross_ready(const tank_t *t) {
    if (breed_set(t)) return false;                          /* SELECTIVE BREEDING: the keeper's pair first */
    if (!t->fry_mate || partner_slot(t) < 0 || slot_of_uid(t, t->fry_mate) < 0) return false;
    if (tank_algae_cover(t) > ALGAE_DIRTY || tank_nursery_bed(t) < 0 || t->n_fish >= N_FISH_MAX) return false;
    if (tank_link_cross_waits(t)) return false;             /* (no visitor place for its fry: it waits quietly - round 2, R2-4) */
    return fish_held(t) < POP_CAP || fry_home_yes(t);
}
float progression_bond(const tank_t *t, uint32_t vis, uint32_t *mate) {   /* the passport's line: 0..1 */
    for (int i = 0; i < 6; i++)
        if (t->bond[i].vis == vis && vis && t->bond[i].need > 0) { if (mate) *mate = t->bond[i].mate; float f = t->bond[i].s / t->bond[i].need; return f > 1 ? 1 : f; }
    if (mate) *mate = 0;
    return 0;
}
static void fry_partner_clear(tank_t *t) {
    for (int i = 0; i < 6; i++)                              /* the pair that just had it starts over (a new goal) */
        if (t->fry_partner && t->bond[i].vis == t->fry_partner) { t->bond[i].s = 0; t->bond[i].need = tank_randf(t, BOND_MIN_S, BOND_MAX_S); }
    t->fry_partner = 0; t->fry_mate = 0; t->fry_home_room = -1; t->fry_asked = false;
    for (int k = 0; k < N_VISIT_MAX; k++) t->fry_rolled[k] = 0;
}
/* a new fish of this tank: its clock, badge, ledger, the tank's count, the
 * birth flow and the birth's sand dollars (an arrival here, a cross-tank fry
 * kept here, one of ours born next door) */
/* a fry of this tank born with something neither parent shows (0.4): FIRST MUTATION - born here, or one of ours born
   next door once it is home (progression_fry_home; Strato 11-05). A mutated gift never earns it (0.4.1 audit P3: the
   tick lit it for any fish with `mutated`). Its notice waits for the birth flow, as every notice does */
static void mutation_born(tank_t *t, int slot) { if (t->fish[slot].mutated) set_tms(t, TMS_FIRST_MUTATION); }
static uint32_t s_newest_uid;                   /* (progression_newest) */
static void newest(const tank_t *t, int slot) { s_newest_uid = slot >= 0 && slot < t->n_fish ? t->fish[slot].uid : 0; }
static void arrived(tank_t *t) { t->roster_gen++; }   /* (no slot shifted: roster_shift and removed_slot stay - R-seam F5) */   /* the roster grew (tank.h: -1, an arrival): EVERY
                                                   arrival ticks it - a birth, a fry bought, kept or born next door, a gift
                                                   - so an open fish card and the advisor see the same (0.4.1 audit P7) */
static void new_fish(tank_t *t, int slot) {     /* its clock, badge and ledger: a new fish of ours, here or still next door */
    arrived(t);
    s_age[slot] = 0; s_lived[slot] = 0; s_from[slot] = 0;
    t->fish[slot].ms_bits |= MS_ARRIVED;
    t->sd_paid_fish[slot] = 0;               /* a new ledger for the new fish */
    mark_dirty();
}
static void welcome_birth(tank_t *t, int slot) {
    new_fish(t, slot);
    newest(t, slot);
    pop_marks(t);
    sd_award(t, SD_BIRTH);
}

/* the arrival itself: a fry in the nursery grass, traits inherited from the
 * parents; the stage clock starts from zero */
static void do_arrival(tank_t *t) {
    int a, b;
    breed_check(t);
    /* SELECTIVE BREEDING: a parent next door at the birth - the pair WAITS, as it does awake (0.4.2 audit round 2, SLP-1:
       a refund here undid the pair at a lit wake and a forced birth, the two callers that do not come through the
       courting, and the fry was two other fish's). pick_parents gives nobody, so the fry stays staged below; only
       breed_check (a pair fish no longer ours) and UNPAIR undo a pair */
    bool bred = breed_set(t);                                /* (the pair's fry: one payment, one fry - cleared at the birth) */
    pick_parents(t, &a, &b);
    /* two parents HERE, or it waits (staged): 2026-10-05 on the boards, both of
       the 1.8's fish were next door and a forced birth fell back to slots 0
       and 1 - a fry of two fish that were not in the tank. The courtship
       already needs a pair; a forced birth and a wake's staged birth did not */
    if (a < 0 || b < 0) { s_arrival_pending = true; s_spawn_in = -1; t->spawning = false; t->spawn_danced = 0; return; }
    /* full (THE CAP, 2026-11-03): a fry of two of ours is called off, as the shop's last fry calls off a staged one. The
       gates stage none at the cap; a place taken since the staging (a gift said yes to, a fry's place held for next
       door) or a forced birth (the director, the tests) came here and made a sixth fish */
    if (!tank_is_visitor(b) && fish_held(t) >= POP_CAP) { s_arrival_pending = false; s_spawn_in = -1; t->spawning = false; t->spawn_danced = 0; return; }
    /* a visitor parent (phase 5): whose fry? Both with room = a coin; only
       ours = ours (we have room: the gates staged it). Its home's room is a
       yes that still stands - a place it HOLDS for the fry while we ask
       (2026-11-03, the cap) - and it also needs a place here for the fry
       while it swims home, and the door open */
    bool cross = tank_is_visitor(b), to_home = false;
    int k2 = -1, kp = cross ? b - N_FISH_MAX : -1;
    if (cross) {
        for (int k = 0; k < N_VISIT_MAX && k2 < 0; k++) if (!t->vis_used[k] && !t->vis_pending[k]) k2 = k;
        bool home_yes = fry_home_yes(t) && t->door_open[t->fish[b].door_edge];
        bool home_ok = home_yes && k2 >= 0 && tank_link_fry_place(t);
        bool ours_ok = fish_held(t) < POP_CAP;
        if (!home_ok && !ours_ok) { s_spawn_in = -1; t->spawning = false; t->spawn_danced = 0; return; }   /* no room either side: it waits */
        if (home_yes && !home_ok) { s_spawn_in = -1; t->spawning = false; t->spawn_danced = 0; return; }   /* its home has room, but the fry would
                                       swim home as a third visitor (0.4.1: two visitor places, 7 swimming at most): it waits for a place - the
                                       coin stays fair, never ours because the tank is crowded */
        to_home = home_ok && (!ours_ok || (t->fry_force >= 0 ? t->fry_force == 1 : tank_randf(t, 0, 1) < 0.5f));
        t->fry_force = -1;
    }
    uint32_t parent_uid = cross ? t->fish[b].uid : 0;
    if (cross) collection_fry(parent_uid);
    int slot = tank_add_fish(t, a, b);
    if (bred && slot >= 0) breed_clear(t);
    s_arrival_pending = false;
    s_spawn_in = -1; t->spawning = false; t->spawn_danced = 0;
    fry_partner_clear(t);
    if (slot < 0) return;
    int nb = tank_nursery_bed(t);            /* born in the grass it was courted in */
    if (nb >= 0) {
        float x0, x1; tank_veg_bed(t, nb, &x0, &x1, NULL, NULL);
        t->fish[slot].x = (x0 + x1) * 0.5f; t->fish[slot].y = TANK_BOT - 16 - 18;
    }
    t->fish[slot].ms_bits = cross ? MS_CROSSBRED : 0;
    if (to_home) {                           /* its home's: it waits in a visitor's place until its home says yes (tank_link) */
        fish_t *g = &t->fish[N_FISH_MAX + k2];
        *g = t->fish[slot];
        t->n_fish--; t->sd_paid_fish[slot] = 0;
        t->vis_pending[k2] = true; t->vis_home[k2] = t->vis_home[kp]; t->vis_age[k2] = 0;
        t->vis_since[k2] = t->clock; t->vis_badge[k2] = t->vis_badge[kp];
        memcpy(t->vis_home_name[k2], t->vis_home_name[kp], sizeof t->vis_home_name[k2]);
        g->door_edge = t->fish[N_FISH_MAX + kp].door_edge; g->door = DOOR_NONE;
        t->fry_give_k = (int8_t)k2; t->fry_give_sent = false; t->fry_give_parent = parent_uid;
        progression_cap_check(t, "do_arrival: a fry for its home");
        return;
    }
    owe_birth(slot);                         /* owed its welcome: the birth flow (setup.c) */
    welcome_birth(t, slot);
    mutation_born(t, slot);
    progression_save(t);                     /* (saved at once, as a fry from next door: a cut in the 30 s coalesce lost it and
                                                the welcome perhaps up - 0.4.1 audit round 1, R-link F5) */
    progression_cap_check(t, "do_arrival: a birth here");
}
/* host: the fry's home said no (or the hand-off could not start, or the radio
   went down first): it is ours - when there is room. THE LAST RESORT (2026-11-03,
   the cap: it was kept as a sixth fish, or at six dropped without a word): no
   room here either and the birth is undone. The fry waited in a hidden place and
   was never on the glass, so nothing the keeper saw goes; the pair stays the
   pair and courts again when one of the two tanks has room. With its home's
   place held (tank_link) this is a radio's bad moment, never the way it goes */
void progression_fry_kept(tank_t *t, int k) {
    if (k < 0 || k >= N_VISIT_MAX || !t->vis_pending[k]) return;
    t->vis_pending[k] = false;
    if (fish_held(t) >= POP_CAP || t->n_fish >= N_FISH_MAX) {
        const fish_t *fry = &t->fish[N_FISH_MAX + k];
        uint32_t vis = t->fry_give_parent, mate = fry->parent_uid[0] == vis ? fry->parent_uid[1] : fry->parent_uid[0];
        collection_fry_undo(vis);
        if (vis && !t->fry_partner) { t->fry_partner = vis; t->fry_mate = mate; t->fry_home_room = -1; t->fry_asked = false; }   /* (gone: fry_partner_roll lets go) */
        return;
    }
    int slot = t->n_fish++;
    s_lived[slot] = 0; s_from[slot] = 0;     /* (born here: ITS STORY's clock starts now) */
    t->fish[slot] = t->fish[N_FISH_MAX + k];
    t->fish[slot].homeward = t->fish[slot].bolt_home = false; t->fish[slot].door = DOOR_NONE;
    owe_birth(slot);
    welcome_birth(t, slot);
    mutation_born(t, slot);                  /* (born here, in our grass: the host's) */
    progression_save(t);                     /* (at once: it waited in a hidden place no save holds - R-link F5) */
    progression_cap_check(t, "progression_fry_kept");
}
/* home: one of ours, born next door (LEV_FRY_IN) - away there, swimming home */
int progression_fry_adopt(tank_t *t, const passport_t *pp, int edge) {
    if (!progression_fry_room(t)) return -1;
    int slot = t->n_fish;
    tank_make_fish(t, slot, pp->preset, pp->sociable, pp->bold, STAGE_FRY);
    fish_t *f = &t->fish[slot];
    passport_to_fish(pp, f);
    f->away = true; f->door = DOOR_NONE; f->door_edge = (int8_t)edge; f->born_away = true;
    f->homeward = f->bolt_home = false;
    /* a newborn, whatever the passport says (0.4.2, LK-1): an honest host sends FRY the tick the fry is born (0.4.0 the
       same), so this is what it sends anyway - a modified one sent elders, paid here as three stages and full trust */
    f->stage = STAGE_FRY; f->ms_bits = MS_CROSSBRED; f->ms_seen = 0;   /* (nothing earned yet but its birth between two tanks) */
    tank_evo_fit(f);                                 /* (SLB-4: a newborn wears no part and is never READY - a family place stays) */
    f->lab = 0;                                      /* (born, not made) */
    f->eaten = f->eaten_player = 0;
    if (f->trust > 4.0f) f->trust = 4.0f;            /* (a newborn's, tank_add_fish's) */
    apply_growth(f);
    t->n_fish++;
    new_fish(t, slot);                       /* (nothing said yet - its count, its sand dollars and its welcome wait for
                                                it to come home: progression_fry_home; 0.4.1 audit P4) */
    progression_cap_check(t, "progression_fry_adopt");
    progression_save(t);                     /* (saved at once, as a gift: the host has handed it over - 11-03 rc) */
    return slot;
}
int progression_fry_room(const tank_t *t) {
    return fish_held(t) < POP_CAP && fish_held(t) < N_FISH_MAX;   /* (a gift we said yes to holds its place) */
}
/* ---- GIVE (tank link phase 6; gift.h, link.h) ---- */
/* FISH SWAP (0.4.3): the keeper's own rules for a swap - a sale's, but the count stays (one for one: no last pair to keep).
   Where it swims (home, or visiting the partner - never a third tank) is tank_link's to say. Its own swap holding it is no bar */
bool progression_fish_swappable(const tank_t *t, int fish) {
    if (fish < 0 || fish >= t->n_fish) return false;
    const fish_t *f = &t->fish[fish];
    const gift_book_t *g = gift_of(t);
    if (g && (f->uid == g->asking_uid || f->uid == g->leaving_uid || f->uid == g->wait_uid)) return false;
    if (s_bowl.state && f->uid == s_bowl.uid) return false;
    return !f->born_away && !progression_welcome_owed(t, fish);   /* (where it swims - home, next door - is tank_link's: sw_where, Strato 11-22) */
}
bool progression_fish_needs_new(const tank_t *t, int fish) {
    if (fish < 0 || fish >= t->n_fish) return false;
    const fish_t *f = &t->fish[fish];
    return f->evo || tank_evo_ready(f) || (f->evo_offer & 0x3ffu)   /* (a family place too: a paragon parent's part, audit r2 R2-L3) */
        || f->evo_wait > 0                                           /* (0.4.4 audit r1 DW-3: its wait - older tanks drop it, READY at once) */
        || f->lab || s_from[fish] == STORY_FROM_LAB || tank_body_set(f) || tank_finl_set(f)
        || (f->body_c[0] && f->body_c[1]) || (f->finl_c[0] && f->finl_c[1] && f->finl_c[2]);   /* (carried values too: its young would lose them) */
}
bool progression_fish_givable(const tank_t *t, int fish) {   /* the keeper's own rules, a sale's: the last pair stays, a welcome owed
                                                                first. Where the fish swims is not one (2026-11-01, Strato): next door
                                                                it is given where it is, in a doorway the gift waits (tank_link) */
    /* ... and never a fry of ours born next door before it is home: no tank would welcome it or pay its birth (0.4.1 audit
       round 1, R-seam-link-progression F4) - its welcome is owed, as an owed welcome already blocks a sale or a GIVE */
    return keeper_may_part(t, fish) && !t->fish[fish].born_away;
}
/* one of ours, gone next door for good: out of the tank and its clocks, no
   sand dollars (a gift), and the slot earned again by care as after a sale */
static bool fish_out_as(tank_t *t, int fish, bool sale);
static bool fish_out(tank_t *t, int fish) { return fish_out_as(t, fish, true); }
/* sale: a sale's books too - a staged fry called off, the fry wait started over (the slot earned again by care). A SWAP's
   departure runs none of them: one fish goes, one comes, the count never moves (0.4.3 audit r1, LK-8) */
static bool fish_out_as(tank_t *t, int fish, bool sale) {      /* (all of it but the save: the travel bowl's boot takes a fish out before the night is lived) */
    if (fish < 0 || fish >= t->n_fish) return false;
    uint32_t uid = t->fish[fish].uid;
    kin_parent_leaving(t, fish);
    if (!tank_remove_fish(t, fish)) return false;
    fish_removed(t, fish);
    mate_left(t, uid);
    for (int i = fish; i < t->n_fish; i++) { s_age[i] = s_age[i + 1]; s_starve_s[i] = s_starve_s[i + 1]; s_lived[i] = s_lived[i + 1]; s_from[i] = s_from[i + 1]; }
    s_age[t->n_fish] = 0; s_starve_s[t->n_fish] = 0; s_lived[t->n_fish] = 0; s_from[t->n_fish] = 0;
    if (sale) { s_arrival_pending = false; s_spawn_in = -1; s_sale_need = t->player_feedings + SELL_FRY_MEALS; }
    mark_dirty();
    return true;
}
int32_t progression_dbg_sale_need(void) { return s_sale_need; }   /* (the selftests, the seam's and the swap's: the fry wait's mark - LK-8) */
static void gone_drop(int k) { for (; k < N_FISH_MAX - 1; k++) s_gone[k] = s_gone[k + 1]; memset(&s_gone[N_FISH_MAX - 1], 0, sizeof s_gone[0]); }
static int gone_find(uint32_t uid) { for (int k = 0; k < N_FISH_MAX && uid; k++) if (s_gone[k].uid == uid) return k; return -1; }
static bool gone_pending(const tank_t *t, uint32_t uid) {   /* (R3-L13) its fish can still come back: a GIVEN note, or a swap note of
                                                       this tank that sent it and can still bring it back (ABORT, BACK, GAVE-UP's day). Once the gift
                                                       or swap is final its note is gone and the story note ranks below */
    if (!uid) return false;
    if (gift_given_has(gift_of(t), uid)) return true;
    const swap_book_t *b = swap_of(t);
    if (!b) return false;
    if (b->out.st != SO_OFF && b->out.a.uid == uid) return true;
    for (int k = 0; k < SWAP_NOTES; k++)
        if (b->notes[k].st != SWN_NONE && b->notes[k].st != SWN_GAVEUP && b->notes[k].tank == t->uid && b->notes[k].out.uid == uid
            && !(b->notes[k].role == SWAP_ROLE_R && b->notes[k].applied)) return true;   /* (R's b, once applied, is gone for good; a GAVE-UP
                                                       note's a is home already: if it leaves again, its own gift or swap note says so) */
    return false;
}
static void gone_note(const tank_t *t, int fish) {   /* (R2-L9) it leaves: its story kept, newest first */
    if (fish < 0 || fish >= t->n_fish) return;
    const uint32_t uid = t->fish[fish].uid;
    int k = gone_find(uid); if (k >= 0) gone_drop(k);
    if (s_gone[N_FISH_MAX - 1].uid)                  /* (R3-L13) full: the oldest note whose fish is gone for good makes room, never one that may come back */
        for (int j = N_FISH_MAX - 1; j >= 0; j--) if (!gone_pending(t, s_gone[j].uid)) { gone_drop(j); break; }
    memmove(&s_gone[1], &s_gone[0], sizeof s_gone[0] * (N_FISH_MAX - 1));
    s_gone[0].uid = uid; s_gone[0].from = s_from[fish]; s_gone[0].lived = s_lived[fish];
}
bool progression_swap_out(tank_t *t, int fish) {     /* FISH SWAP (0.4.3): out for good, a sale's books not run (LK-8) */
    gone_note(t, fish);
    if (!fish_out_as(t, fish, false)) return false;
    progression_save(t);
    return true;
}
static bool give_out_as(tank_t *t, int fish, bool note) {
    if (note) gone_note(t, fish);                   /* (R2-L9: a GIVE may come back; the travel bowl's record carries its own story) */
    if (!fish_out(t, fish)) return false;
    progression_save(t);
    return true;
}
bool progression_give_out(tank_t *t, int fish) { return give_out_as(t, fish, true); }
static void bowl_know(void);
/* a gift from next door, ours from now on: the fish its passport says, at its
   age, its stage and badges kept - and every stage it has already reached,
   and its trust bonus, counted as paid here, so a fish given back and forth
   mints no sand dollars */
/* (0.4.3 audit r1, SLP-3) a gift's age without its stage: the stage the age earns comes by the next tick, so the notices see it
   come in at the stage it came with and say the step - a card, as one of ours growing up - and the step is paid by sd_tick */
static uint32_t s_rise_hold[N_FISH_MAX];
#define GIFT_RISE_SLACK_S 3600.0           /* a visit is minutes (DOOR_HOME_FULL_S): an hour's age past a step is one reached as a visitor */
static void age_held(tank_t *t, int idx, float seconds) {
    if (idx < 0 || idx >= t->n_fish) return;
    s_age[idx] = seconds < 0 ? 0 : seconds;
    if (s_lived[idx] < s_age[idx]) s_lived[idx] = s_age[idx];
    apply_growth(&t->fish[idx]);
    for (int k = 0; k < N_FISH_MAX; k++) if (!s_rise_hold[k] || k == N_FISH_MAX - 1) { s_rise_hold[k] = t->fish[idx].uid; break; }
    mark_dirty();
}
static bool rise_held(uint32_t uid) {             /* once: the tick that skips the stage takes the hold */
    for (int k = 0; k < N_FISH_MAX && uid; k++) if (s_rise_hold[k] == uid) { s_rise_hold[k] = 0; return true; }
    return false;
}
int progression_gift_adopt(tank_t *t, const passport_t *pp) {
    if (t->n_fish >= N_FISH_MAX) return -1;               /* (the place was held when we said yes: only the hard cap stops it) */
    bowl_know();
    if (s_bowl.state && s_bowl.uid == pp->uid) return -1; /* (0.4.2) the travel bowl holds this very fish (a copy a lost GIVE left on another
                                                             board): never a second one here - its note waits, as with no room */
    gift_book_t *g = gift_of(t);                   /* one of ours given before, here again (GIVEN_LOST, or given back through a third
                                                      tank): its GIVEN notes say BACK on the flash BEFORE the fish is saved, so a cut
                                                      after the save never has the boot take it out again (0.4.1). Not on the flash:
                                                      the note still holds it - no fish now (the next meeting asks again) */
    if (g && gift_given_has(g, pp->uid) && !gift_given_back(g, pp->uid, pp)) return -1;
    int slot = t->n_fish;
    tank_make_fish(t, slot, pp->preset, pp->sociable, pp->bold, (stage_t)(pp->stage & 3));
    fish_t *f = &t->fish[slot];
    passport_to_fish(pp, f);
    f->away = false; f->homeward = f->bolt_home = false; f->door = DOOR_NONE; f->born_away = false;
    progression_came_in(f);
    f->drift_acc = 0;                              /* (its CHANGE starts here: pressure from its first tank is not change made here, F7) */
    t->n_fish++;
    s_age[slot] = 0; s_starve_s[slot] = 0; s_lived[slot] = 0;
    s_from[slot] = f->lab ? STORY_FROM_LAB : pp->home_tank;   /* (ITS STORY's FROM: its home waters; ours if it was ours; THE LAB for a lab
                                                      fish wherever it goes - the travel bowl's way, 0.4.3 audit r1 SLB-2) */
    /* (0.4.3 audit r1, SLP-3) what is paid is what the passport says its tanks reached: a stage it reached as a visitor here, then
       kept where it swims, is this tank's to pay and say - its home never saw it. Its age goes in now; the stage it earned is
       applied by the tick after this one (rise_hold), once the cards have taken it in at the stage it came with */
    const uint32_t came = f->ms_bits;
    age_held(t, slot, pp->age_s);
    {   int k = gone_find(pp->uid);               /* (R2-L9) one of ours back with our own passport: ITS STORY as it left */
        if (k >= 0 && pp->home_tank == t->uid) {
            s_from[slot] = f->lab ? STORY_FROM_LAB : s_gone[k].from;
            if (s_gone[k].lived > s_lived[slot]) s_lived[slot] = s_gone[k].lived;
        }
        if (k >= 0) gone_drop(k);                 /* (here again either way: the note has done its work) */
    }
    uint32_t paid = 0;
    if (came & MS_REACHED_JUV) paid |= SD_PAID_JUV;
    if (came & MS_REACHED_ADULT) paid |= SD_PAID_ADULT;
    if (came & MS_REACHED_ELDER) paid |= SD_PAID_ELDER;
    {   /* ... but only the ONE step after the stage it came at, and only if its age crossed it within a visit's time (a stage
           reached as a visitor here): any other step its age gives is counted paid, as before - a modified sender's FRY
           4e9 s old mints nothing (the review of 11-22; LK-1's rule for a fry) */
        static const double AGE_AT[4] = { 0, STAGE_JUV_AGE, STAGE_ADULT_AGE, STAGE_ELDER_AGE };
        static const uint32_t BIT[4] = { 0, SD_PAID_JUV, SD_PAID_ADULT, SD_PAID_ELDER };
        const int st = pp->stage & 3;
        for (int s = 1; s < 4; s++)
            if (s <= st                                 /* (a step at or below its stage is its tanks', mark or no mark: a passport with a
                                                           stage and no REACHED marks minted every step below on the next tick - audit r2, R2-L1) */
                || (pp->age_s >= AGE_AT[s] && !(s == st + 1 && pp->age_s - AGE_AT[s] <= GIFT_RISE_SLACK_S))) paid |= BIT[s];
    }
    paid |= SD_PAID_TRUST;                         /* (always: its trust bonus is its first tank's - one given at 9.6 and
                                                      tapped to 10 here, back and forth, minted it every trip, 11-03 rc) */
    t->sd_paid_fish[slot] = paid;
    arrived(t); newest(t, slot);
    pop_marks(t);                                  /* the tank grew: its count, as a birth's (a gift marked none until 0.4.1) */
    progression_save(t);                           /* (its BACK notes go once this lands: gift_settle - a save the flash refused keeps
                                                      them until one does. An old GIVEN note left out took the fish out at the next
                                                      boot, and fish_held counted it twice; 0.4 rc round two) */
    return slot;
}
/* a fish come in from another tank (a gift, one of ours home from a visit): drift it gained there is no change made here
   (R-progression F1) - marked, until it settles back */
/* the youngest fish of ours, by its age (0.4.1 audit round 1, R-progression F7 + P15): GROW's "THE YOUNGEST FISH MUST GROW
   UP" and CHANGE read the last slot, and a gifted adult there met both. Wherever it is (round 2, R2-2: one next door was
   left out, so its visit met GROW and staged a fry): a fish next door keeps the age it left with (it ages there, and its
   passport brings that home), never older than it is. Visitors are never in the loop. Ties: the later slot */
int progression_youngest(const tank_t *t) {
    int y = -1;
    for (int i = 0; i < t->n_fish; i++) if (y < 0 || s_age[i] <= s_age[y]) y = i;
    return y >= 0 ? y : t->n_fish - 1;
}
/* the fish whose arrival made the tank's latest count (a population notice's picture, R-progression F3: a fry of ours
   home from next door is not in the last slot when a gift came meanwhile). RAM: unknown after a boot, the last slot */
int progression_newest(const tank_t *t) {
    for (int i = 0; i < t->n_fish; i++) if (s_newest_uid && t->fish[i].uid == s_newest_uid) return i;
    return t->n_fish - 1;
}
void progression_came_in(fish_t *f) {
    f->ms_bits &= ~MS_CAME_CHANGED;
    if (fabsf(f->bold - f->bold0) >= 0.11f || fabsf(f->sociable - f->sociable0) >= 0.11f) f->ms_bits |= MS_CAME_CHANGED;
}
/* a fish here whose GIVEN notes say BACK: on the flash now (a save just landed), so the notes go (0.4.1) */
static void gift_settle(tank_t *t) {
    gift_book_t *g = gift_of(t);
    if (!g) return;
    for (int k = 0; k < g->n_given; )
        if (g->given[k].back && fish_here(t, g->given[k].uid)) gift_given_drop(g, g->given[k].uid, g->given[k].nonce); else k++;
}
/* ---- THE TRAVEL BOWL (0.4.2 item 14, docs/move-fish-0.4.2.md): a fish moved between the tanks of ONE board ----
 * One board-wide holding place for one fish: MOVE on its card puts it in, the keeper swaps tanks in MY TANKS as ever, and
 * LET IN lets it into whichever tank is on the glass. GIVE's two ends without the radio: out as progression_give_out,
 * in as a gift comes - but no gift note, no RECEIVED entry, no visitor collected, no sand dollars either way, no birth
 * flow. TIME DOES NOT PASS in the bowl: the fish comes out as it went in.
 *
 * THE RECORD is the frame's `move` (shelf.h: the board's, as `swap` / `carry` / `reset` / `wipe`; ERASE EVERYTHING
 * deletes it, a RESET THIS TANK and a REMOVE do not - it is addressed to no tank). It holds the fish's passport (who it
 * is: IDs, name, look, genes, stage - the wire's bytes, checked as a passport is) and, EXACT, what a passport rounds or
 * lacks: its drives and temper, its meals and badges, its age and lived time, its sand dollar ledger (sd_paid_fish), FROM,
 * its kind, and its two parents' KIN entries (taught to the tank it arrives in, so FAMILY names them).
 *
 * THE JOURNAL (as GIVEN / BACK):
 *   OUT  1. the record {OUT} written (refused: nothing happened)  2. the fish out of the tank, saved.
 *        At any boot a fish with that ID in the loaded save is taken out: the record wins.
 *   IN   1. room and kind checked  2. the record rewritten {IN, this tank} (refused: nothing happened)  3. its parents
 *        into the KIN book, the fish made, saved  4. the record deleted (by the save that lands: bowl_settle).
 *        At a boot with {IN}: the fish is in the save - the record goes; it is not - it is made from the record.
 * A SWAP IN only ever starts from a save that landed (main.c shelf_swap_in), so a tank on the shelf never holds a fish
 * the bowl holds too. While a record stands that fish is not sold, given or moved (keeper_may_part).
 * No power cut and no single refused write, at any step, leaves two of the fish or none. */
#define MOVE_MAGIC 0x45564f4du                     /* "MOVE" */
typedef struct { uint32_t uid; char name[FISH_NAME_MAX + 1]; uint32_t color; float bold, sociable; } move_kin_t;
typedef struct {
    uint32_t magic;
    uint8_t  ver, state, kind, pp_len;             /* state MOVE_OUT / MOVE_IN; kind: PASSPORT_KIND_* */
    uint32_t dst_shelf, dst_uid;                   /* IN: the tank it is let into - its shelf ID and its own (a shelf ID is used again
                                                      after a REMOVE: both must match, or the fish waits in the bowl again) */
    uint8_t  pp[PASSPORT_V2_BYTES + 2];            /* (0.4.3: v3's 112 bytes fill it exactly; passport_write_v3) */
    _Static_assert(PASSPORT_V3_BYTES <= PASSPORT_V2_BYTES + 2, "MOVE RECORD LOCK: the passport's room is 112 bytes");            /* its passport, as passport_write wrote it */
    float    hunger, energy, stress, curiosity, bored, trust, sociable, bold, lazy, bold0, sociable0, drift_acc, size, starve_s;
    int32_t  eaten, eaten_player;
    uint32_t ms_bits, ms_seen, sd_paid, from_tank;
    double   age_s, lived_s;
    move_kin_t kin[2];                             /* its parents, as the tank it left knew them (uid 0: none known) */
    uint32_t crc, pad;
    /* (0.4.3 item 10) past the record 0.4.2 wrote: the fish's body and fin values, which its 112-byte passport has no
       room for, under a check of their own. A record of the old 280 bytes reads as it did: no values */
    uint8_t  stretch[PASSPORT_STRETCH], pad2[2];
    uint32_t crc2;
} move_rec_t;
#define MOVE_REC_V1 280
_Static_assert(offsetof(move_rec_t, stretch) == MOVE_REC_V1 && sizeof(move_rec_t) == 296, "the travel bowl's record: its layout is on the flash");
static uint32_t move_crc2(const move_rec_t *r) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < PASSPORT_STRETCH; i++) { h ^= r->stretch[i]; h *= 16777619u; }
    return h ^ r->crc;                             /* (of this record: never another fish's values under this one) */
}
static uint32_t move_crc(const move_rec_t *r) {
    uint32_t h = 2166136261u; const uint8_t *b = (const uint8_t *)r;
    for (size_t i = 0; i < offsetof(move_rec_t, crc); i++) { h ^= b[i]; h *= 16777619u; }
    return h;
}
static int s_bowl_type = -1;                       /* (tests: the tank on the glass read as this type; -1 = its own) */
void progression_debug_bowl_type(int type) { s_bowl_type = type; }
/* what a tank type takes in (the species check, 0.4.2): a fish tank takes reef fish; the jelly tank nothing; a type this
   build does not know, nothing */
static bool tank_accepts(int type, int kind) { return type == SHELF_TYPE_FISH && kind == PASSPORT_KIND_FISH; }
static bool bowl_read(move_rec_t *r, passport_t *pp) {
    size_t got = 0;
    memset(r, 0, sizeof *r);
    if (!shelf_port_frame_get("move", r, sizeof *r, &got) || (got != sizeof *r && got != MOVE_REC_V1) || r->magic != MOVE_MAGIC || r->crc != move_crc(r)) return false;
    if (r->state != MOVE_OUT && r->state != MOVE_IN) return false;
    if (got != sizeof *r || r->crc2 != move_crc2(r)) { memset(r->stretch, 0, sizeof r->stretch); }   /* (0.4.2's record, or values that do not check: none) */
    passport_t p;
    if (!passport_read(&p, r->pp, r->pp_len)) return false;
    memcpy(p.stretch, r->stretch, sizeof p.stretch);
    if (pp) *pp = p;
    return true;
}
static void bowl_none(void) { bool off = s_bowl.offered; memset(&s_bowl, 0, sizeof s_bowl); s_bowl.known = true; s_bowl.offered = off; }
static void bowl_cache(const move_rec_t *r, const passport_t *pp) {
    s_bowl.state = r->state; s_bowl.kind = r->kind; s_bowl.uid = pp->uid; s_bowl.dst_shelf = r->dst_shelf; s_bowl.dst_uid = r->dst_uid; s_bowl.known = true;
    memcpy(s_bowl.name, pp->name, sizeof s_bowl.name); s_bowl.name[FISH_NAME_MAX] = 0;
}
static bool s_wipe_open;                           /* (ERASE EVERYTHING's journal stands - below) */
static void bowl_load(void) {                      /* the flash read: a boot, and the first ask of a tank that never booted here */
    move_rec_t r; passport_t pp;
    if (!s_wipe_open && bowl_read(&r, &pp)) bowl_cache(&r, &pp); else bowl_none();
}
static void bowl_know(void) { if (!s_bowl.known) bowl_load(); }
static bool bowl_write(move_rec_t *r, const passport_t *pp) {
    r->crc = move_crc(r); r->crc2 = move_crc2(r);
    if (!shelf_port_frame_set("move", r, sizeof *r)) return false;
    bowl_cache(r, pp);
    return true;
}
static bool bowl_drop(void) { if (!shelf_port_frame_del("move")) return false; bowl_none(); return true; }
/* an IN that cannot be finished here (its tank gone, or another under its shelf ID; no place at all): the fish waits in
   the bowl again. Refused: the record stays IN, and every boot tries this again - never a fish made in the wrong tank */
static bool bowl_back_out(move_rec_t *r, const passport_t *pp) {
    r->state = MOVE_OUT; r->dst_shelf = 0; r->dst_uid = 0;
    if (!bowl_write(r, pp)) return false;
    s_bowl.mine = false;
    return true;
}
/* a gift note of this tank's for the fish (GIVEN - live or BACK - or ARRIVING): the notes settle it at this tank's boot
   (gift_boot), so while one stands the bowl neither takes the fish from here nor lets it in here */
static bool gift_noted(const tank_t *t, uint32_t uid) {
    const gift_book_t *g = gift_of(t);
    if (!g || !uid) return false;
    for (int k = 0; k < g->n_given; k++) if (g->given[k].uid == uid) return true;
    for (int k = 0; k < g->n_arr; k++) if (g->arriving[k].uid == uid) return true;
    return false;
}
bool progression_bowl_has(void) { bowl_know(); return s_bowl.state == MOVE_OUT; }
const char *progression_bowl_name(void) { bowl_know(); return s_bowl.state ? s_bowl.name : ""; }
uint32_t progression_bowl_uid(void) { bowl_know(); return s_bowl.state ? s_bowl.uid : 0; }
bool progression_bowl_passport(passport_t *pp) { move_rec_t r; return bowl_read(&r, pp); }
/* may this fish go into the bowl (BOWL_OK), or why not */
int progression_move_why(const tank_t *t, int fish) {
    bowl_know();
    if (fish < 0 || fish >= t->n_fish) return BOWL_NO_FISH;          /* (a visitor is never one of ours) */
    if (s_wipe_open) return BOWL_NO_WRITE;                           /* ERASE EVERYTHING still owed: its retry deletes the bowl's record */
    const fish_t *f = &t->fish[fish];
    const gift_book_t *g = gift_of(t);
    if (f->away || f->born_away || f->door >= DOOR_ASKED) return BOWL_NO_AWAY;   /* next door, at a door, a fry of ours not home yet */
    if (g && (f->uid == g->want_uid || f->uid == g->wait_uid || f->uid == g->asking_uid || f->uid == g->leaving_uid)) return BOWL_NO_GIVING;
    if (gift_noted(t, f->uid)) return BOWL_NO_GIVING;                /* a gift note of it not settled yet (back from a lost GIVE, just received) */
    if (swap_holds(swap_of(t), f->uid)) return BOWL_NO_SWAP;       /* in a swap, or a swap note will take it out (0.4.3 audit r1, LK-7) */
    if (progression_welcome_owed(t, fish)) return BOWL_NO_FRY_NAME;
    if (!progression_keeps_two(t, fish)) return BOWL_NO_LAST_TWO;
    if (s_bowl.state) return BOWL_NO_BUSY;
    return BOWL_OK;
}
int progression_move_out(tank_t *t, int fish) {
    int why = progression_move_why(t, fish);
    if (why != BOWL_OK) return why;
    const fish_t *f = &t->fish[fish];
    move_rec_t r; memset(&r, 0, sizeof r);
    passport_t pp; passport_from_fish(&pp, f, t->uid, (float)s_age[fish]);
    pp.kind = PASSPORT_KIND_FISH;
    r.magic = MOVE_MAGIC; r.ver = 1; r.state = MOVE_OUT; r.kind = pp.kind;
    r.pp_len = (uint8_t)passport_write_v3(&pp, r.pp, sizeof r.pp);
    memcpy(r.stretch, pp.stretch, sizeof r.stretch);
    r.hunger = f->hunger; r.energy = f->energy; r.stress = f->stress; r.curiosity = f->curiosity; r.bored = f->bored; r.trust = f->trust;
    r.sociable = f->sociable; r.bold = f->bold; r.lazy = f->lazy; r.bold0 = f->bold0; r.sociable0 = f->sociable0;
    r.drift_acc = f->drift_acc; r.size = f->size; r.starve_s = s_starve_s[fish];
    r.eaten = f->eaten; r.eaten_player = f->eaten_player; r.ms_bits = f->ms_bits; r.ms_seen = f->ms_seen;
    r.sd_paid = t->sd_paid_fish[fish];
    /* FROM, as its story has it: the tank a gift came from, else this one (a fry from the shop or born next door says so
       by its own mark, wherever it lives) */
    r.from_tank = s_from[fish] ? s_from[fish] : (f->ms_bits & (MS_BOUGHT | MS_CROSSBRED)) ? 0 : t->uid;
    r.age_s = s_age[fish]; r.lived_s = s_lived[fish];
    for (int w = 0; w < 2; w++) {                  /* its parents: one of ours here, else as the KIN book has them */
        uint32_t uid = f->parent_uid[w]; int slot = w ? f->parent_b : f->parent_a;
        const fish_t *q = slot >= 0 && slot < t->n_fish ? &t->fish[slot] : NULL;
        for (int i = 0; i < t->n_fish && !q && uid; i++) if (t->fish[i].uid == uid) q = &t->fish[i];
        const kin_t *k = q ? NULL : kin_find(uid);
        move_kin_t *m = &r.kin[w];
        if (q) { m->uid = q->uid; memcpy(m->name, q->name, sizeof m->name); m->color = q->color; m->bold = q->bold; m->sociable = q->sociable; }
        else if (k) { m->uid = k->uid; memcpy(m->name, k->name, sizeof m->name); m->color = k->color; m->bold = k->bold; m->sociable = k->sociable; }
    }
    if (!r.pp_len || !passport_read(&pp, r.pp, r.pp_len)) return BOWL_NO_WRITE;   /* (the record must read back: never a fish out on a record no boot can read) */
    if (!bowl_write(&r, &pp)) return BOWL_NO_WRITE;                               /* 1. refused: nothing has happened */
    s_bowl.offered = true;                         /* (the keeper just put it there: no card about it until the next start) */
    give_out_as(t, fish, false);                   /* 2. out of the tank and its clocks, saved (a save refused: tried again as any; the record wins at a boot) */
    tank_emit(TEV_CONFIRM, -1);
    return BOWL_OK;
}
/* may the fish in the bowl be let into this tank (BOWL_OK), or why not - from what is kept in RAM, any frame */
int progression_bowl_why(const tank_t *t) {
    bowl_know();
    if (s_bowl.state != MOVE_OUT) return BOWL_NO_FISH;
    if (s_wipe_open) return BOWL_NO_WRITE;
    const int type = s_bowl_type >= 0 ? s_bowl_type : progression_is_jelly() ? SHELF_TYPE_JELLY : shelf_now()->type;
    if (!tank_accepts(type, s_bowl.kind)) return BOWL_NO_KIND;
    if (fish_here(t, s_bowl.uid)) return BOWL_NO_FISH;
    if (swap_noted(swap_of(t), s_bowl.uid, t->uid)) return BOWL_NO_NOTE;   /* a swap note of this tank that will still move it: it would undo the move (LK-7) */
        if (gift_noted(t, s_bowl.uid)) return BOWL_NO_NOTE;              /* this tank gave it away (or is being given it): its notes would undo the move at the next boot */
    if (!progression_fry_room(t)) return BOWL_NO_FULL;
    return BOWL_OK;
}
static int bowl_adopt(tank_t *t, const move_rec_t *r, const passport_t *pp) {
    if (t->n_fish >= N_FISH_MAX) return -1;
    for (int w = 0; w < 2; w++) {                  /* its parents into this tank's KIN book, unless they live here */
        const move_kin_t *m = &r->kin[w];
        if (m->uid && !fish_here(t, m->uid)) { char nm[FISH_NAME_MAX + 1]; memcpy(nm, m->name, sizeof nm); nm[FISH_NAME_MAX] = 0; kin_learn(m->uid, nm, m->color, m->bold, m->sociable); }
    }
    kin_flush();
    int slot = t->n_fish;
    tank_make_fish(t, slot, pp->preset, r->sociable, r->bold, (stage_t)(pp->stage & 3));
    fish_t *f = &t->fish[slot];
    passport_to_fish(pp, f);
    f->hunger = r->hunger; f->energy = r->energy; f->stress = r->stress; f->curiosity = r->curiosity; f->bored = r->bored; f->trust = r->trust;
    f->sociable = r->sociable; f->bold = r->bold; f->lazy = r->lazy; f->bold0 = r->bold0; f->sociable0 = r->sociable0;
    f->drift_acc = r->drift_acc; if (r->size >= 0.2f && r->size <= 4.0f) f->size = r->size;
    f->eaten = r->eaten; f->eaten_player = r->eaten_player;
    f->ms_bits = r->ms_bits & ~MS_RETIRED_MASK; f->ms_seen = r->ms_seen & f->ms_bits;
    f->away = false; f->homeward = f->bolt_home = false; f->door = DOOR_NONE; f->born_away = false;
    for (int i = 0; i < slot; i++) {               /* a parent living here: its slot, as a fish born here has it */
        if (f->parent_uid[0] && t->fish[i].uid == f->parent_uid[0]) f->parent_a = (int8_t)i;
        if (f->parent_uid[1] && t->fish[i].uid == f->parent_uid[1]) f->parent_b = (int8_t)i;
    }
    f->meal_due = false; f->meal_pay_wait = SD_MEAL_GAP_S;   /* (its meal wait starts full, as a boot's: a trip through the bowl never pays a meal twice) */
    t->n_fish++;
    s_age[slot] = r->age_s; s_starve_s[slot] = r->starve_s; s_lived[slot] = r->lived_s; s_from[slot] = r->from_tank;
    t->fish[slot].lab = r->from_tank == STORY_FROM_LAB;   /* (SLB-2: a lab fish's passport says so from here too) */
    t->sd_paid_fish[slot] = r->sd_paid;            /* its ledger exactly: what was paid is paid, what was not is still to earn - once */
    arrived(t); newest(t, slot);
    pop_marks(t);                                  /* the tank grew: its count, as a gift's. A badge is one bit, set once, and pays nothing */
    mark_dirty();
    return slot;
}
int progression_bowl_let_in(tank_t *t) {
    int why = progression_bowl_why(t);
    if (why != BOWL_OK) return why;
    move_rec_t r; passport_t pp;
    if (!bowl_read(&r, &pp) || r.state != MOVE_OUT) return BOWL_NO_WRITE;
    r.state = MOVE_IN; r.dst_shelf = shelf_now()->id; r.dst_uid = t->uid;
    if (!bowl_write(&r, &pp)) return BOWL_NO_WRITE;                               /* 2. refused: nothing has happened */
    s_bowl.mine = true;
    if (bowl_adopt(t, &r, &pp) < 0)                /* (room was checked: never) back to OUT, the fish still in the bowl */
        return bowl_back_out(&r, &pp) ? BOWL_NO_FULL : BOWL_NO_WRITE;
    progression_cap_check(t, "progression_bowl_let_in");
    tank_emit(TEV_CONFIRM, -1);
    progression_save(t);                           /* 3 + 4: the save, and the record gone once it has landed (bowl_settle) */
    return BOWL_OK;
}
/* a save just landed with the fish in it: the record goes (refused: at the next save that lands, or the boot) */
static void bowl_settle(tank_t *t) {
    if (s_bowl.state == MOVE_IN && s_bowl.mine && fish_here(t, s_bowl.uid)) bowl_drop();
}
/* a boot, in two parts. BEFORE the time away is lived: the record is read, and with {OUT} the record wins - a save from
   before the fish left still has it, and it goes out before the night can grow it and pay a stage here that its frozen
   ledger would pay again later. No save here (the wake has the night still to live): the tank is dirty, and until a save
   lands every boot does this again */
static void bowl_boot_out(tank_t *t) {
    bowl_load();
    s_bowl.offered = false; s_bowl.mine = false;
    if (s_bowl.state != MOVE_OUT) return;
    for (int i = 0; i < t->n_fish; i++) if (t->fish[i].uid == s_bowl.uid) { fish_out(t, i); break; }
}
/* ... and AFTER it (the bowl's fish lives none of it): an {IN} finished. Its tank is the one whose shelf ID AND own ID the
   record names; anything else and the fish waits in the bowl again (bowl_back_out) */
static void bowl_boot_in(tank_t *t) {
    if (s_bowl.state != MOVE_IN) return;
    move_rec_t r; passport_t pp;
    if (s_bowl.dst_shelf != shelf_now()->id) {     /* on its way into another tank: that tank's boot settles it (it was saved with
                                                      the fish before a swap could start). A tank no longer on the board: the fish
                                                      waits again - a NEW TANK may wear the old shelf ID */
        bool there = false;
        for (int i = 0; i < shelf_count(); i++) there |= shelf_get(i)->id == s_bowl.dst_shelf;
        if (!there && bowl_read(&r, &pp)) bowl_back_out(&r, &pp);
        return;
    }
    if (fish_here(t, s_bowl.uid)) { s_bowl.mine = true; bowl_drop(); return; }
    if (!bowl_read(&r, &pp)) return;
    if (s_bowl.dst_uid != t->uid) { bowl_back_out(&r, &pp); return; }   /* another tank under this shelf ID (a NEW TANK after a REMOVE; a
                                                      reset; a fresh tank never saved): not the one it was let into */
    s_bowl.mine = true;
    if (bowl_adopt(t, &r, &pp) < 0) { bowl_back_out(&r, &pp); return; }   /* (no place at all: it waits in the bowl) */
    progression_save(t);
}
/* the card's answers, taken by the tick (render's taps hold a const tank) */
static uint8_t s_bowl_ask; static uint32_t s_bowl_ask_uid; static int s_bowl_said = -1;
void progression_bowl_ask(int what, uint32_t uid) { s_bowl_ask = (uint8_t)what; s_bowl_ask_uid = uid; s_bowl_said = -1; }
int  progression_bowl_answer(void) { if (s_bowl_ask) return -1; int a = s_bowl_said; s_bowl_said = -1; return a; }
bool progression_bowl_asked(void) { return s_bowl_ask != 0; }
static void bowl_tick(tank_t *t) {
    if (!s_bowl_ask) return;
    int what = s_bowl_ask; s_bowl_ask = 0;
    if (what == BOWL_ASK_IN) { s_bowl_said = s_bowl.uid == s_bowl_ask_uid ? progression_bowl_let_in(t) : BOWL_NO_FISH; return; }
    int fish = -1;
    for (int i = 0; i < t->n_fish; i++) if (t->fish[i].uid == s_bowl_ask_uid) fish = i;
    s_bowl_said = progression_move_out(t, fish);
}
/* the IS WAITING card comes by itself once a start (notice.c brings it when nothing else is up and the light is on) */
bool progression_bowl_offer_due(void) { bowl_know(); return s_bowl.state == MOVE_OUT && !s_bowl.offered; }
void progression_bowl_offered(void) { s_bowl.offered = true; }
void progression_bowl_reoffer(void) { s_bowl.offered = false; }   /* (the card stepped aside for a notice that can't wait) */
void progression_debug_bowl_kind(int kind) {       /* (tests: the fish in the bowl as another kind of creature) */
    move_rec_t r; passport_t pp;
    if (!bowl_read(&r, &pp)) return;
    r.kind = (uint8_t)kind; bowl_write(&r, &pp);
}

/* NEW TANK (MY TANKS' library, 0.4.1): the wallet saved as it stands (shelf_buy's journal holds what the flash has), then
   the journal, the slot, the price taken and saved, the journal gone - shelf.h. -1: nothing bought, nothing paid */
typedef struct { tank_t *t; int delta, kind; uint32_t mark; } pay_ctx_t;
static bool shelf_pay(void *ctx) {             /* the wallet moved by delta and saved WITH the journal's marker - the one save that
                                                  pays it (a price < 0, a refund > 0; round 2, "Marker now") */
    pay_ctx_t *b = ctx;
    uint32_t was = s_mark[b->kind];
    b->t->sd_balance += b->delta; s_mark[b->kind] = b->mark;
    if (progression_save(b->t)) return true;
    b->t->sd_balance -= b->delta; s_mark[b->kind] = was;   /* (refused: both as they were - the shelf undoes its half) */
    return false;
}
int progression_buy_tank(tank_t *t, int price, int64_t now_unix) {
    if (price <= 0 || t->sd_balance < price || !progression_save(t)) return -1;
    pay_ctx_t b = { t, -price, SHELF_MARK_BUY, new_mark(SHELF_MARK_BUY) };
    return shelf_buy(0, now_unix, price, b.mark, shelf_pay, &b);
}
int progression_get_xt(tank_t *t, int type, int64_t now_unix) {
    const int price = shelf_xt_price(type);
    if (price < 0 || t->sd_balance < price) return -1;
    int i;
    if (price == 0) i = shelf_new_kind(type, 0, now_unix);      /* (paid before: no wallet write, so no journal) */
    else {
        if (!progression_save(t)) return -1;
        pay_ctx_t b = { t, -price, SHELF_MARK_BUY, new_mark(SHELF_MARK_BUY) };
        i = shelf_buy(type, now_unix, price, b.mark, shelf_pay, &b);
    }
    if (i >= 0) shelf_type_paid_set(type);                      /* (refused or cut here: shelf_paid_note, at the next boot and before any REMOVE - the
                                                                   tank is on the board, so the kind reads paid again before it can leave) */
    return i;
}
/* REMOVE (MORE on a shelved tank's card, 0.4.1): its pieces' worth paid and saved, then the tank erased - shelf.h
   shelf_remove_paid. The refund, or -1 (the flash refused: nothing removed, nothing paid) */
int progression_remove_tank(tank_t *t, int i) {
    shelf_paid_note();                             /* (0.4.2: a kind on the board is paid for - written before its tank can go) */
    int refund = shelf_refund_value(i, NULL);
    if (!progression_save(t)) return -1;
    pay_ctx_t b = { t, refund, SHELF_MARK_RM, new_mark(SHELF_MARK_RM) };
    return shelf_remove_paid(i, refund, b.mark, shelf_pay, &b) ? refund : -1;
}
/* the boot after a SWAP IN, at the wake (progression_wake, right after the save loads and before a staged fry is born): the
   wallet and the board's settings the swap carried, given to the tank that came in - and its marker with them, so the
   first save that lands has the carry applied. A carry whose marker the loaded save already has was applied before (a boot
   after its delete was refused or cut): not given again. The fry born after it pays on top of the carried wallet and is
   saved at once, with the marker (round 2: X5 by the order, R3 gone) */
static void wake_carry(tank_t *t) {
    progression_carry_t c;
    s_carry_seen = shelf_peek_carry(&c, sizeof c);
    if (!s_carry_seen || (c.mark && c.mark == s_mark[SHELF_MARK_CARRY])) return;
    progression_carry_give(t, &c);
    s_mark[SHELF_MARK_CARRY] = c.mark;
}
/* ... and once the boot's settles are done (main.c's order): saved, and the carry let go once that save has landed (0.4.1
   audit round 1, R-saves S1). A refused save or delete leaves the carry - the marker reads it at the next boot. false: none */
bool progression_swap_carry(tank_t *t) {
    if (!s_carry_seen) return false;
    s_carry_seen = false;
    if (progression_save(t)) shelf_carry_done();
    return true;
}
void progression_shelf_settle(tank_t *t) {   /* the boot: a NEW TANK or a REMOVE a power cut stopped half way, settled by the markers the
                                                save carries - never the wallet's figure (round 2) */
    if (!s_marks_known) return;              /* (no save loaded - one that would not read - and no reset journal gave them: the
                                                journals wait for a boot that loads one; the board blocks this one's saves meanwhile.
                                                Read against zeros they settled "not paid": a paid tank erased, a removed one back
                                                with its refund - round 3 review R1) */
    int back = shelf_buy_settle(s_mark[SHELF_MARK_BUY], t->sd_balance);
    if (back > 0) { t->sd_balance += back; s_mark[SHELF_MARK_BUY] = 0; progression_save(t); }   /* (the price back and the marker
                                                cleared in one save: a journal left after it reads "not paid" - never a second refund) */
    shelf_remove_settle(s_mark[SHELF_MARK_RM], t->sd_balance);
}
/* a boot: what the notes settle before the link is up - a fish with a GIVEN
   note was given (the note wins), an ARRIVING gift already alive here was
   received */
static void gift_boot(tank_t *t) {
    gift_book_t *g = gift_of(t);
    if (!g) return;
    gift_load(g);
    /* a BACK note is the fish (0.4.1): the save has it - the note goes; the save has not - it is made from the note (its
       save drops the note; a save the flash refuses leaves it BACK beside the fish, settled by the next save that lands) */
    for (int k = 0; k < g->n_given; )
        if (g->given[k].back && fish_here(t, g->given[k].uid)) gift_given_drop(g, g->given[k].uid, g->given[k].nonce); else k++;
    passport_t back[GIFT_NOTES]; int nb = 0;
    for (int k = 0; k < g->n_given; k++) {
        bool seen = false;
        for (int j = 0; j < nb; j++) seen |= back[j].uid == g->given[k].uid;
        if (g->given[k].back && !seen) back[nb++] = g->given[k].pp;
    }
    for (int j = 0; j < nb; j++) progression_gift_adopt(t, &back[j]);   /* (no room: the note waits, holding its place) */
    for (int k = 0; k < g->n_given; k++)
        if (!g->given[k].back)
            for (int i = 0; i < t->n_fish; i++) if (t->fish[i].uid == g->given[k].uid) { progression_give_out(t, i); break; }
    for (int k = 0; k < g->n_arr; ) {
        bool here = false;
        for (int i = 0; i < t->n_fish; i++) here |= t->fish[i].uid == g->arriving[k].uid;
        if (here) gift_received(g, g->arriving[k].uid, g->arriving[k].nonce); else k++;
    }
}
/* home: a fry born next door is here - its birth flow now. progression_fry_welcome is all of it but the save (0.4.2,
   T1-F1: the link's paths save once a tick, tank_link_tick, whoever came home and in whatever order); true = it was one */
bool progression_fry_welcome(tank_t *t, int slot) {
    if (slot < 0 || slot >= t->n_fish || !t->fish[slot].born_away) return false;
    t->fish[slot].born_away = false;
    newest(t, slot);                         /* (its count's picture: this fry - F3) */
    mutation_born(t, slot);                  /* (one of ours, born with something new: FIRST MUTATION now it is home - Strato,
                                                R-seam-keeper-sees S1) */
    pop_marks(t);                            /* the tank's count, and the birth's sand dollars, now it is here (audit P4) */
    sd_award(t, SD_BIRTH);
    owe_birth(slot);
    return true;
}
void progression_fry_home(tank_t *t, int slot) {
    if (progression_fry_welcome(t, slot))
        progression_save(t);                 /* (saved at once, as a birth here and a fry kept: a cut in the 30 s coalesce found it
                                                next door again at the boot - home from bubbles, its birth flow and count again;
                                                0.4.1 audit round 2, N1-fry) */
}

/* ---- fry for sale (0.3.5) ---- */
/* 0.4's nine colors (main: LOOK_COLORS, in its order), so a bought fry's
 * look snaps to a genome there exactly. The body comes from the first
 * eight - charcoal is a marking only on 0.3.x, whose fin rule would draw a
 * charcoal fish's fins black. */
static const uint32_t FRY_COLORS[9] = { 0x38dcc7, 0xff725c, 0x78d67d, 0xa799ff, 0xffd166, 0xf48fb1, 0x4da3ff, 0xe8f1f2, 0x23262c };
#define FRY_BODY_N 8
static uint32_t fry_hash(uint32_t x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return x; }
bool progression_fry_for_sale(const tank_t *t) { return (t->tank_ms_bits & TMS_FIRST_SALE) != 0; }
bool progression_fry_room_to_buy(const tank_t *t) { return progression_fry_room(t) && s_newborn < 0; }   /* ... and no welcome owed (the shop, 0.3.5) */
int  progression_fry_left(void) { int n = 0; for (int k = 0; k < FRY_OFFER_N; k++) n += !(s_fry_sold >> k & 1); return n; }
float progression_fry_new_in_s(void) { double s = FRY_OFFER_S - s_fry_age; return s > 0 ? (float)s : 0; }
void progression_fry_offer(int k, fry_offer_t *o) {
    /* three different bodies: the seed shuffles the eight and the first three are the offer */
    uint32_t h = fry_hash(s_fry_seed * 2654435761u + 0x5eed);
    int order[FRY_BODY_N];
    for (int i = 0; i < FRY_BODY_N; i++) order[i] = i;
    for (int i = FRY_BODY_N - 1; i > 0; i--) { h = fry_hash(h + (uint32_t)i); int j = (int)(h % (uint32_t)(i + 1)), x = order[i]; order[i] = order[j]; order[j] = x; }
    if (k < 0 || k >= FRY_OFFER_N) k = 0;
    uint32_t body = FRY_COLORS[order[k]];
    int a = (int)(fry_hash(h ^ (0xacce5u * (uint32_t)(k + 1))) % 9u);
    if (FRY_COLORS[a] == body) a = (a + 1) % 9;              /* markings the body's own colour would vanish */
    o->body = body; o->accent = FRY_COLORS[a]; o->sold = (s_fry_sold >> k & 1) != 0;
    {   /* ITS FORM (0.4, 11-01, Strato: the shop's fry were all CLASSIC / CLASSIC / BARS - genetics never reached it): the three bodies,
           one each (shuffled by the seed, as the colors are); fins and pattern its own roll, even odds. The seed is saved: the same three */
        uint32_t hs = fry_hash(s_fry_seed * 40503u + 0xb0d1u); int sh[SHAPE_N];
        for (int i = 0; i < SHAPE_N; i++) sh[i] = i;
        for (int i = SHAPE_N - 1; i > 0; i--) { hs = fry_hash(hs + (uint32_t)i); int j = (int)(hs % (uint32_t)(i + 1)), x = sh[i]; sh[i] = sh[j]; sh[j] = x; }
        uint32_t g = fry_hash(fry_hash(h ^ (0x6e5e5u * (uint32_t)(k + 7))) + 0x9e37u);
        o->shape = (uint8_t)sh[k % SHAPE_N]; o->fins = (uint8_t)((g >> 4) % FINS_N); o->pattern = (uint8_t)((g >> 12) % PATTERN_N);
    }
}
void progression_fry_roll(tank_t *t) {
    s_fry_seed = (uint16_t)(1 + (int)tank_randf(t, 0, 65534.99f));   /* never 0: 0 = none drawn */
    s_fry_age = 0; s_fry_sold = 0;
    mark_dirty();
}
/* the offer's clock: tank time, awake or asleep, while the shop sells fry */
static void fry_age(tank_t *t, float seconds) {
    if (!progression_fry_for_sale(t)) return;
    if (!s_fry_seed) { progression_fry_roll(t); return; }    /* the first sale: the first three */
    s_fry_age += seconds;
    if (s_fry_age >= FRY_OFFER_S) progression_fry_roll(t);    /* a week away is one fresh three */
}
void progression_fry_open(tank_t *t) { set_tms(t, TMS_FIRST_SALE); fry_age(t, 0); }
bool progression_buy_fry(tank_t *t, int k) {
    if (!progression_fry_for_sale(t) || !s_fry_seed || k < 0 || k >= FRY_OFFER_N || (s_fry_sold >> k & 1) ||
        !progression_fry_room_to_buy(t) || t->sd_balance < SD_PRICE_FRY) return false;
    fry_offer_t o; progression_fry_offer(k, &o);
    int slot = tank_add_bought_fry(t, o.body, o.accent);
    if (slot < 0) return false;
    t->fish[slot].shape = o.shape; t->fish[slot].fins = o.fins; t->fish[slot].pattern = o.pattern;   /* the form it was sold with */
    tank_roll_carried(t, slot);                    /* ... and copies it carries, a founder's roll: its fry may surprise */
    t->sd_balance -= SD_PRICE_FRY;
    s_fry_sold |= (uint8_t)(1u << k);
    s_age[slot] = 0; s_starve_s[slot] = 0; s_lived[slot] = 0; s_from[slot] = 0;
    t->fish[slot].ms_bits = MS_ARRIVED | MS_BOUGHT;   /* (FAMILY's THE SHOP: audit P10) */
    t->sd_paid_fish[slot] = 0;                     /* its stages pay; no birth dollars - it was bought */
    arrived(t); newest(t, slot);
    apply_growth(&t->fish[slot]);
    pop_marks(t);
    if (fish_held(t) >= POP_CAP) { s_arrival_pending = false; s_spawn_in = -1; t->spawning = false; t->spawn_danced = 0; }   /* the last slot: a staged fry is called off */
    s_newborn = slot;                              /* owed its welcome: the birth flow (setup.c) */
    progression_save(t);
    progression_cap_check(t, "progression_buy_fry");
    return true;
}

int progression_lab_pour(tank_t *t, const fish_t *recipe) {
    if (progression_lab_why(t) != LAB_OK) return -1;
    const fish_t r = *recipe;                      /* (the pages' fish may stand in the very slot the fry takes) */
    int slot = tank_add_bought_fry(t, r.color, r.accent);
    if (slot < 0) return -1;
    fish_t *f = &t->fish[slot];
    f->shape = r.shape < SHAPE_N ? r.shape : 0; f->fins = r.fins < FINS_N ? r.fins : 0; f->pattern = r.pattern < PATTERN_N ? r.pattern : 0;
    {   uint8_t s[PASSPORT_STRETCH]; fish_t tmp = r; memset(tmp.body_c, 0, 2); memset(tmp.finl_c, 0, 3);   /* what it shows, checked as a passport's is */
        passport_stretch_from(s, &tmp); const uint8_t keep = f->carried[GENE_SHAPE]; passport_stretch_to(s, f); f->carried[GENE_SHAPE] = keep; }
    tank_roll_carried(t, slot);                    /* what it carries is the tank's secret: a founder's roll, named copies */
    if (r.name[0]) tank_set_name(t, slot, r.name);
    t->sd_balance -= SD_PRICE_LAB_FRY;
    s_age[slot] = 0; s_starve_s[slot] = 0; s_lived[slot] = 0; s_from[slot] = STORY_FROM_LAB;
    f->lab = 1;                                    /* (and on its passport: SLB-2) */
    f->ms_bits = MS_ARRIVED | MS_BOUGHT;           /* (no parents, as a bought fry: FAMILY reads THE FISH LAB by its FROM) */
    t->sd_paid_fish[slot] = 0;                     /* its stages pay; no birth dollars */
    arrived(t); newest(t, slot);
    apply_growth(f);
    pop_marks(t);
    if (fish_held(t) >= POP_CAP) { s_arrival_pending = false; s_spawn_in = -1; t->spawning = false; t->spawn_danced = 0; }   /* the last place: a staged fry is called off */
    tank_plop(t, slot);                            /* in from the top: the splash, the plume, its sound - and it shines for a while */
    progression_save(t);                           /* (no welcome owed: the drop is its welcome, its name is given) */
    progression_cap_check(t, "progression_lab_pour");
    return slot;
}

/* care gates (docs/progression-next.md, Act 2): never time alone.
 * Counted, not just checked, so the tank can TELL when it's close: one
 * condition shy of an arrival, the parents-to-be start courting - and the
 * milestones page can LIST them (progression_next_fry, 2026-09-14). One
 * table serves both: `have` / `need` are the numbers behind the words. */
typedef struct { int kind; float have, need, frac; bool met; } gate_t;
#define CARE_GATES_MAX 4                 /* the population's three + the glass */
static int care_gates(const tank_t *t, gate_t g[CARE_GATES_MAX]) {
    float min_trust = 10;
    for (int i = 0; i < t->n_fish; i++)
        if (t->fish[i].trust < min_trust) min_trust = t->fish[i].trust;
    int last = progression_youngest(t);            /* (the youngest by age, not the last slot - P15) */
    float age = last >= 0 ? (float)s_age[last] : 0;
    int n = 0;
    /* the MEALS gate after a sale: the table's count, or the meals owed since
       the fish was sold, whichever is further off */
#define MEALS(tbl) ((float)((tbl) > s_sale_need ? (tbl) : s_sale_need))
#define GATE(k, h, nd, m) do { g[n].kind = (k); g[n].have = (h); g[n].need = (nd); g[n].met = (m); \
        g[n].frac = g[n].met ? 1.0f : (nd) > 0 ? (h) / (nd) : 0; if (g[n].frac > 1) g[n].frac = 1; n++; } while (0)
    switch (t->n_fish) {
    case 2:
        GATE(FRY_REQ_TRUST, min_trust, 6.0f, min_trust >= 6.0f);
        GATE(FRY_REQ_FEED, (float)t->player_feedings, MEALS(12), t->player_feedings >= MEALS(12));
        GATE(FRY_REQ_HOLD, (float)t->hold_approaches, 1, t->hold_approaches >= 1);
        break;
    case 3:
        /* 2026-09-15 (Strato): MEALS and CHANGE were one "40 meals OR someone
         * drifted 0.11" row - and the parents had always drifted long before,
         * so it was dead weight. Now three rows, and CHANGE is the YOUNGEST
         * fish's accumulated drift pressure (tank.h drift_acc): the same
         * ~26 lit minutes fed and calm, and impossible to soft-lock for a fry
         * born on a trait clamp (inheritance puts them there). */
        GATE(FRY_REQ_GROW, age, (float)STAGE_JUV_AGE, t->fish[last].stage >= STAGE_JUV);
        GATE(FRY_REQ_FEED, (float)t->player_feedings, MEALS(40), t->player_feedings >= MEALS(40));
        GATE(FRY_REQ_CHANGE, t->fish[last].drift_acc, DRIFT_CHANGE, t->fish[last].drift_acc >= DRIFT_CHANGE);
        break;
    case 4:
        GATE(FRY_REQ_GROW, age, (float)STAGE_ADULT_AGE, t->fish[last].stage >= STAGE_ADULT);
        GATE(FRY_REQ_FEED, (float)t->player_feedings, MEALS(80), t->player_feedings >= MEALS(80));
        GATE(FRY_REQ_TRUST, min_trust, 7.0f, min_trust >= 7.0f);
        break;
    default:
        GATE(FRY_REQ_GROW, age, (float)STAGE_ADULT_AGE, t->fish[last].stage >= STAGE_ADULT);
        GATE(FRY_REQ_FEED, (float)t->player_feedings, MEALS(140), t->player_feedings >= MEALS(140));
        GATE(FRY_REQ_TRUST, min_trust, 8.0f, min_trust >= 8.0f);
        break;
    }
    /* and a clean tank (Strato, 2026-09-16: "fish should not be able to
     * breed in a dirty tank. Some algae is OK but if a certain percentage of
     * glass crosses a threshold it will prevent new fries from spawning
     * unless cleaned"): film on no more than ALGAE_DIRTY of the glass. A
     * care gate like the others, so the parents court while only the glass
     * holds them back, and the checklist lists it. The bar reads the other
     * way from the rest - empty at the growth cap, full at the threshold -
     * so it fills as the keeper wipes. Note the staged fry is NOT held by
     * the glass at the light-on that brings it: a night's sleep films ~25%
     * of the glass, so a fry conceived clean would otherwise never land on
     * a morning (do_arrival waits for the nursery only). */
    {
        float cover = tank_algae_cover(t);
        GATE(FRY_REQ_GLASS, cover, ALGAE_DIRTY, cover <= ALGAE_DIRTY);
        if (!g[n - 1].met) {
            float frac = 1.0f - (cover - ALGAE_DIRTY) / ALGAE_DIRTY;
            g[n - 1].frac = frac < 0 ? 0 : frac > 1 ? 1 : frac;
        }
    }
#undef GATE
#undef MEALS
    return n;
}
static void arrival_conditions(const tank_t *t, int *met, int *total) {
    gate_t g[CARE_GATES_MAX];
    *total = care_gates(t, g); *met = 0;
    for (int i = 0; i < *total; i++) *met += g[i].met;
}

/* how each gate is moved - the words behind the HOW? button */
static const char *const TIP_TRUST[]  = { "REST A FINGER ON THE GLASS", "AND KEEP IT STILL. EVERY", "FISH EARNS TRUST WHILE IT", "RESTS THERE. 3 QUICK TAPS", "SCARE THEM AND COST TRUST.", NULL };
static const char *const TIP_FEED[]   = { "TAP THE WATER AT THE TOP", "OF THE TANK TO DROP FOOD.", "A FEEDING COUNTS AS A MEAL", "ONCE A FISH EATS FROM IT.", NULL };
static const char *const TIP_HOLD[]   = { "REST A FINGER ON THE GLASS", "FOR A FEW SECONDS. A FISH", "THAT TRUSTS YOU SWIMS OVER", "AND STAYS. FEED FIRST: A", "HUNGRY FISH WON'T COME.", NULL };
static const char *const TIP_GROW[]   = { "FISH GROW WITH TIME,", "SLOWER WHEN THE TANK IS", "IN SLEEP MODE.", NULL };
static const char *const TIP_CHANGE[] = { "FISH PERSONALITIES WILL", "NATURALLY DRIFT AS THEY", "INTERACT WITH THE WORLD.", NULL };   /* Strato: intentionally vague */
static const char *const TIP_GRASS[]  = { "GRASS REGROWS ON ITS OWN,", "FASTEST WHILE THE TANK", "SLEEPS.", NULL };
static const char *const TIP_GLASS[]  = { "WIPE THE GLASS WITH THE", "SPONGE UNDER A FISH'S CARD.", "UNLOCKABLE CRITTERS CAN", "HELP KEEP IT CLEAN.", NULL };   /* Strato's words; 0.4.2: only the sponge wipes */
const char *const *progression_fry_tip(int kind) {
    switch (kind) {
    case FRY_REQ_TRUST:  return TIP_TRUST;
    case FRY_REQ_FEED:   return TIP_FEED;
    case FRY_REQ_HOLD:   return TIP_HOLD;
    case FRY_REQ_GROW:   return TIP_GROW;
    case FRY_REQ_CHANGE: return TIP_CHANGE;
    case FRY_REQ_GLASS:  return TIP_GLASS;
    default:             return TIP_GRASS;
    }
}

/* the checklist, in words. No %f: the device's printf may be the nano one. */
static const char *const STAGE_WORDS[4] = { "A FRY", "A JUVENILE", "AN ADULT", "AN ELDER" };
int progression_next_fry(const tank_t *t, fry_req_t out[FRY_REQ_MAX], bool *staged) {
    if (staged) {
        *staged = s_arrival_pending;
        if (*staged && breed_set(t)) {                       /* SELECTIVE BREEDING (0.4.2 audit round 2, SPS-1): a set pair that cannot court
                                                                yet (a parent growing up, or next door) holds the staged fry back - the
                                                                page must not say ON ITS WAY. No pair set: as it was */
            int a, b; pick_parents(t, &a, &b);
            if (a < 0 || b < 0) *staged = false;
        }
    }
    if (fish_held(t) >= POP_CAP || fish_held(t) >= N_FISH_MAX || t->n_fish < 2) return 0;
    gate_t g[CARE_GATES_MAX];
    int n = care_gates(t, g);
    for (int i = 0; i < n; i++) {
        fry_req_t *r = &out[i];
        memset(r, 0, sizeof *r);
        r->kind = g[i].kind; r->frac = g[i].frac; r->met = g[i].met;
        int have = (int)g[i].have, need = (int)g[i].need;
        switch (g[i].kind) {
        case FRY_REQ_TRUST:
            snprintf(r->title, sizeof r->title, "TRUST");
            snprintf(r->words, sizeof r->words, "ALL FISH MUST HAVE TRUST");
            snprintf(r->words2, sizeof r->words2, "OF AT LEAST %d OUT OF 10", need);
            if (r->met) snprintf(r->progress, sizeof r->progress, "EVERY FISH DOES");
            else { int tenths = (int)(g[i].have * 10 + 0.5f);
                   snprintf(r->progress, sizeof r->progress, "LOWEST NOW %d.%d", tenths / 10, tenths % 10); }
            break;
        case FRY_REQ_FEED:
            snprintf(r->title, sizeof r->title, "MEALS");
            snprintf(r->words, sizeof r->words, "FEED THE FISH AT LEAST");
            snprintf(r->words2, sizeof r->words2, "%d TIMES IN ALL", need);
            if (r->met) snprintf(r->progress, sizeof r->progress, "DONE");
            else snprintf(r->progress, sizeof r->progress, "%d OF %d SO FAR", have, need);
            break;
        case FRY_REQ_HOLD:
            snprintf(r->title, sizeof r->title, "HOLD");
            snprintf(r->words, sizeof r->words, "REST A FINGER ON THE GLASS");
            snprintf(r->words2, sizeof r->words2, "UNTIL A FISH SWIMS TO IT");
            snprintf(r->progress, sizeof r->progress, r->met ? "DONE" : "NOT YET");
            break;
        case FRY_REQ_GROW: {
            const fish_t *f = &t->fish[progression_youngest(t)];
            snprintf(r->title, sizeof r->title, "GROW");
            snprintf(r->words, sizeof r->words, "THE YOUNGEST FISH MUST");
            snprintf(r->words2, sizeof r->words2, need >= STAGE_ADULT_AGE ? "GROW INTO AN ADULT" : "GROW INTO A JUVENILE");
            snprintf(r->progress, sizeof r->progress, "%s IS %s", f->name, STAGE_WORDS[f->stage & 3]);
            break; }
        case FRY_REQ_CHANGE: {
            const fish_t *f = &t->fish[progression_youngest(t)];
            snprintf(r->title, sizeof r->title, "CHANGE");
            snprintf(r->words, sizeof r->words, "%s'S PERSONALITY", f->name);
            snprintf(r->words2, sizeof r->words2, "MUST START TO SHIFT");
            if (r->met) snprintf(r->progress, sizeof r->progress, "DONE");
            else snprintf(r->progress, sizeof r->progress, "%d%% THERE", (int)(r->frac * 100 + 0.5f));
            break; }
        case FRY_REQ_GLASS: {
            int pct = (int)(g[i].have * 100 + 0.5f), limit = (int)(ALGAE_DIRTY * 100 + 0.5f);
            snprintf(r->title, sizeof r->title, "GLASS");
            snprintf(r->words, sizeof r->words, "NO MORE THAN %d%%", limit);          /* Strato's words, 2026-09-16 */
            snprintf(r->words2, sizeof r->words2, "ALGAE COVERAGE");
            if (r->met) snprintf(r->progress, sizeof r->progress, "CURRENTLY CLEAN ENOUGH");
            else snprintf(r->progress, sizeof r->progress, "%d%% COVERED NOW", pct);
            break; }
        }
    }
    /* and the nursery: every arrival needs grass to be born in */
    {
        fry_req_t *r = &out[n++];
        memset(r, 0, sizeof *r);
        float best = 0;
        for (int b = 0; b < VEG_BEDS; b++) if (t->veg_growth[b] > best) best = t->veg_growth[b];
        r->kind = FRY_REQ_GRASS; r->met = tank_nursery_bed(t) >= 0;
        r->frac = r->met ? 1.0f : best / VEG_NURSERY;
        snprintf(r->title, sizeof r->title, "GRASS");
        snprintf(r->words, sizeof r->words, "ONE GRASS BED MUST GROW");
        snprintf(r->words2, sizeof r->words2, "TALL ENOUGH TO HIDE IN");
        if (r->met) snprintf(r->progress, sizeof r->progress, "A NURSERY BED IS READY");
        else snprintf(r->progress, sizeof r->progress, "TALLEST BED %d%% THERE", (int)(r->frac * 100 + 0.5f));
    }
    return n;
}

static bool arrival_earned(const tank_t *t) {
    if (fish_held(t) >= POP_CAP || fish_held(t) >= N_FISH_MAX) return false;
    if (progression_breed_state(t, NULL) == BREED_WAITING) return false;   /* SELECTIVE BREEDING: a parent still growing - nothing staged */
    if (tank_nursery_bed(t) < 0) return false;   /* no grass to be born in */
    int met, total;
    arrival_conditions(t, &met, &total);
    return met == total;
}

void progression_force_arrival(tank_t *t) { s_arrival_pending = true; do_arrival(t); }
/* (0.4.2, Bananna's 5 am fry) the light off pauses breeding, as the manual says: no dance, no birth.
   At a boot t->night is not computed yet (tank_init leaves it false), so the keeper's double-tap
   state, restored from the save, counts too. A fry owed at a dark wake waits for the light. */
static bool light_off_now(const tank_t *t) { return tank_light_off(t); }   /* (tank.h: shared with the welcome and the notices) */
void progression_woke(tank_t *t) { if (s_arrival_pending && !light_off_now(t)) do_arrival(t); }
void progression_stage_arrival(tank_t *t) { (void)t; if (!s_arrival_pending) { s_arrival_pending = true; mark_dirty(); } }

#ifdef TANK_P4
static uint8_t s_p4_room[SAVE_P4_TAIL_AT - SAVE_MAIN_END];   /* save_t.p4_room as it was loaded: written back by every save */
static bool s_p4_moved;                                      /* this load moved an October save's fish tail: saved soon in today's layout */
static void newer_drop(void) { free(s_newer); s_newer = NULL; s_newer_n = 0; memset(s_p4_room, 0, sizeof s_p4_room); s_p4_moved = false; }
/* AN OCTOBER HOME-TANK SAVE (branches home-tank / home-family, 2026-10-20..21, never released: Strato's 10.1 and Tab5).
 * It kept fish 7..15 in a tail at 1912 - where 0.3.9 to 0.4.2 since put the shelf, the volcano, the lock, the crab, the
 * backgrounds, the gifts, the stories - then (home-family) the fish's owners at 3052 and the bank at 3112: 3056, 3112 or
 * 3120 bytes, stamped 0.4.0 (the dev line of the day). Read here once: the head as the 0.3.8.1 save it is (everything from 1912 up zeros, an older
 * save's defaults), its fish past the sixth into today's tail. Owners and the bank are the companion release's: dropped. */
typedef struct {
    fish_save_t fish[9]; char names[9][FISH_NAME_MAX + 1]; uint32_t body[9], accent[9], ms_seen[9];
    uint8_t parent_p1[9][2], pad_fam[2]; float drift_acc[9]; uint32_t sd_paid_fish[9]; uint8_t genes[9][12];
    uint32_t fish_uid[9], parent_uid[9][2], fish_print[9]; uint16_t link_away; uint8_t pad[2];
} p4_oct_tail_t;
#define P4_OCT_TAIL_AT 1912
_Static_assert(sizeof(p4_oct_tail_t) == 3052 - P4_OCT_TAIL_AT && offsetof(p4_oct_tail_t, names) == 2524 - P4_OCT_TAIL_AT && offsetof(p4_oct_tail_t, parent_p1) == 2704 - P4_OCT_TAIL_AT
               && offsetof(p4_oct_tail_t, genes) == 2796 - P4_OCT_TAIL_AT && offsetof(p4_oct_tail_t, fish_print) == 3012 - P4_OCT_TAIL_AT && offsetof(p4_oct_tail_t, link_away) == 3048 - P4_OCT_TAIL_AT,
               "the October home-tank save's fish tail, as branch home-tank 35b048b laid it out");
_Static_assert(sizeof(save_t) >= 3120, "an October home-tank save is read whole into save_t");
static void p4_save_fix(save_t *sv, size_t *got) {
    if (sv->magic != SAVE_MAGIC) return;
    if (*got >= 3052 && *got <= 3120 && sv->saved_release < 0x00040300u && sv->p4_magic != SAVE_P4_MAGIC) {
        static p4_oct_tail_t o;
        memcpy(&o, (const uint8_t *)sv + P4_OCT_TAIL_AT, sizeof o);
        memset((uint8_t *)sv + P4_OCT_TAIL_AT, 0, sizeof *sv - P4_OCT_TAIL_AT);
        for (int k = 0; k < SAVE_TAIL_FISH && k < 9; k++) {
            sv->fish_t[k] = o.fish[k]; memcpy(sv->names_t[k], o.names[k], sizeof sv->names_t[k]);
            sv->body_t[k] = o.body[k]; sv->accent_t[k] = o.accent[k]; sv->ms_seen_t[k] = o.ms_seen[k];
            sv->parent_p1_t[k][0] = o.parent_p1[k][0]; sv->parent_p1_t[k][1] = o.parent_p1[k][1];
            sv->drift_acc_t[k] = o.drift_acc[k]; sv->sd_paid_fish_t[k] = o.sd_paid_fish[k]; memcpy(sv->genes_t[k], o.genes[k], sizeof sv->genes_t[k]);
            sv->fish_uid_t[k] = o.fish_uid[k]; sv->parent_uid_t[k][0] = o.parent_uid[k][0]; sv->parent_uid_t[k][1] = o.parent_uid[k][1];
            sv->fish_print_t[k] = o.fish_print[k];
        }
        sv->link_away_t = (uint16_t)(o.link_away & ((1u << SAVE_TAIL_FISH) - 1));
        printf("save: an October home-tank save (%u bytes, %d fish): its fish past the sixth moved to the fish tail\n", (unsigned)*got, (int)sv->n_fish);
        if (sv->n_fish > N_FISH_MAX) { printf("save: it held %d fish - this tank holds %d: the last %d are not loaded\n", (int)sv->n_fish, N_FISH_MAX, (int)sv->n_fish - N_FISH_MAX); sv->n_fish = N_FISH_MAX; }
        sv->p4_magic = SAVE_P4_MAGIC; *got = sizeof *sv; s_p4_moved = true;
    } else if (sv->p4_magic != SAVE_P4_MAGIC && *got > SAVE_P4_TAIL_AT) {   /* (a longer save with no fish tail in it - a pocket tank's of some later release: none read) */
        memset((uint8_t *)sv + SAVE_P4_TAIL_AT, 0, sizeof *sv - SAVE_P4_TAIL_AT);
        if (*got > SAVE_P4_TAIL_AT) *got = SAVE_P4_TAIL_AT;
    }
}
#else
static void newer_drop(void) { free(s_newer); s_newer = NULL; s_newer_n = 0; }
#endif

/* a newer build's save (a rollback): the bytes past this build's fields are
   kept for every save to write back (see SAVE_FIELDS_END). got is the stored
   length; sv holds its head. Zeros are every tail's defaults, so a tail of
   zeros - our own padding - is not kept. */
static void newer_keep(const save_t *sv, size_t got) {
    size_t n = got - SAVE_FIELDS_END;
    if (got > SAVE_KEEP_MAX || !(s_newer = malloc(n))) return;   /* the head loads all the same */
    bool ok = true;
    if (got <= sizeof *sv) memcpy(s_newer, (const uint8_t *)sv + SAVE_FIELDS_END, n);
    else {                                         /* past save_t: read the blob whole */
        uint8_t *all = malloc(got); size_t again = 0;
        ok = all && persist_port_load(all, got, &again) && again == got;
        if (ok) memcpy(s_newer, all + SAVE_FIELDS_END, n);
        free(all);
    }
    bool any = false;
    for (size_t i = 0; ok && i < n && !any; i++) any = s_newer[i] != 0;
    if (!any) { newer_drop(); return; }
    s_newer_n = n;
    printf("save: a newer build's %u-byte save - its last %u bytes kept for every save\n", (unsigned)got, (unsigned)n);
}

/* who a fish is for life (save_t.fish_print): its kind and its birth temper */
static uint32_t fish_print(int preset, float bold0, float sociable0) {
    uint32_t b, s, h = 2166136261u;
    memcpy(&b, &bold0, 4); memcpy(&s, &sociable0, 4);
    h = (h ^ (uint32_t)preset) * 16777619u; h = (h ^ b) * 16777619u; h = (h ^ s) * 16777619u;
    return h ? h : 1;                              /* 0 = no print */
}

/* where fish i's genes and IDs sit in the save's 0.4 tail: wherever its
   print is (an older build may have moved it, save_t.fish_print), else its
   own slot if that has no print (written before the prints, or a slot the
   tail never filled: zeros, rolled at this load); -1 = its slot is another
   fish's (a fry an older build bred where a sold fish was: rolled too) */
static int tail_slot(const save_t *sv, int i, uint32_t *used) {
    const fish_save_t *s = &SVF(*sv, fish, i);
    uint32_t p = fish_print(s->preset, s->bold0, s->sociable0);
    for (int k = 0; k < N_FISH_MAX; k++) {
        int j = (i + k) % N_FISH_MAX;               /* its own slot first */
        if (SVF(*sv, fish_print, j) == p && !(*used & 1u << j)) { *used |= 1u << j; return j; }
    }
    return SVF(*sv, fish_print, i) ? -1 : i;
}

static bool s_jelly;                 /* the tank on the glass is a JELLY TANK (docs/jelly-tank-0.6.md, the crew release): its save
                                        is an empty tank - the wallet and the board's settings, no fish, no welcome */
void progression_set_jelly(bool on) { s_jelly = on; }
bool progression_is_jelly(void) { return s_jelly; }
void progression_fresh(tank_t *t) {
    newer_drop();                    /* a new tank: no older save's tail goes with it */
    s_gen++; s_owed_ld_on = false; memset(&s_owed_fl, 0, sizeof s_owed_fl);   /* (OWED CARDS, 0.4.2) a new tank owes nothing; the queue is the old tank's until a sync */
    memset(s_mark, 0, sizeof s_mark); s_marks_known = false;   /* (and no shelf markers - a reset puts the old tank's back: its journal carries them) */
    if (!s_jelly) tank_new_population(t);   /* a new tank: two FRY, contrasting -
                                      * the keeper watches them grow up (a jelly tank: none) */
    for (int i = 0; i < N_FISH_MAX; i++) { s_age[i] = 0; s_lived[i] = 0; s_from[i] = 0; }
    memset(s_gone, 0, sizeof s_gone);
    t->tank_ms_bits = s_jelly ? 0 : TMS_PAIR;
    for (int i = 0; i < t->n_fish; i++) { t->fish[i].ms_bits = MS_ARRIVED; apply_growth(&t->fish[i]); }
    s_arrival_pending = false; s_spawn_in = -1; s_prev_night = t->night;
    s_ravenous = false; s_ravenous_t = 0; s_gave_up = false;
    for (int i = 0; i < N_FISH_MAX; i++) s_starve_s[i] = 0;
    s_setup_pending = !s_jelly;      /* a new tank: welcome, names, colours (a jelly tank: none) */
    s_newborn = -1; s_newborn_qn = 0;
    s_sd_pending = 0;                         /* a fresh ledger (tank_init zeroed the tank's) */
    s_sale_need = 0; s_sold_before_035 = false;
    s_fry_seed = 0; s_fry_age = 0; s_fry_sold = 0;
    s_booted = true;
    mark_dirty();
}

/* THE RESET FARM (0.4.1, progression.h SD_RCPT_*): what the tank's starting set has paid - its receipts, and an older
   save's own ledger (its grass paid at least once; its fish paid full trust) */
/* a save from before 0.4.1 has no receipts byte (pad_tip, zero): what its ledger shows paid stands in, folded in ONCE at
   its load - the grass paid, and the fish whose full trust is marked paid (two at most). From 0.4.1 on the byte is the
   truth (sd_tick marks what really paid): a gift's ledger says SD_PAID_TRUST with nothing paid here, and counted at every
   reset it made the new pair's trust pay short (0.4.1 audit round 1, R-progression F2 / R-seam-saves F1) */
static uint8_t receipts_fold(const tank_t *t, uint32_t release) {
    uint8_t r = t->sd_receipts;
    if (t->sd_inches_paid > 0) r |= SD_RCPT_GRASS;
    unsigned n = SD_RCPT_TRUST(r), m = 0;
    for (int i = 0; i < t->n_fish; i++) {         /* every fish whose trust bonus is marked paid - but a gift, marked paid at any trust and
                                                     never paid here (round 2, R2P-2): gifts came with 0.4.0, and a 0.4.0 save tells one
                                                     by its RECEIVED note (the last 16 a tank took in). Never by its trust now: trust
                                                     falls with a tap or hunger, and a pair really paid read as unpaid (review F1) */
        if (!(t->sd_paid_fish[i] & SD_PAID_TRUST)) continue;
        if (release >= 0x00040000u && gift_saved_received(t->fish[i].uid)) continue;
        m++;
    }
    if (m > n) n = m > 2 ? 2 : m;
    return (uint8_t)((r & SD_RCPT_GRASS) | n << SD_RCPT_TRUST_SH);
}
static uint8_t receipts_of(const tank_t *t) { return t->sd_receipts; }
/* a fresh tank made by a reset: its starting set paid already, as the receipts say - its starting grass is owed before
   any cut pays (trim_px starts that far below zero; the grass that grows back pays), its pair's full trust is paid; and
   its fish's first meal waits, as after any boot */
static void reset_fresh(tank_t *t, uint8_t r) {
    t->sd_receipts = r;
    if (r & SD_RCPT_GRASS) {
        float px = 0;
        for (int b = 0; b < tank_veg_beds(t); b++) {
            if (tank_veg_kind(t, b) != VEG_KIND_GRASS) continue;
            int n; float x0, x1; tank_veg_bed(t, b, &x0, &x1, NULL, &n);
            for (int i = 0; i < n && i < VEG_FRONDS_MAX; i++) px += fmaxf(0, t->veg_h[b][i] - VEG_NUB) * (VEG_SEGS_FULL - 1) * VEG_PAY_PX;
        }
        t->trim_px = -px;
    }
    for (int k = 0; k < (int)SD_RCPT_TRUST(r) && k < t->n_fish; k++) t->sd_paid_fish[k] |= SD_PAID_TRUST;
    for (int i = 0; i < t->n_fish; i++) t->fish[i].meal_pay_wait = SD_MEAL_GAP_S;
}
/* the reset's journal (0.4.1): the old tank was wiped, then the new one saved - a power cut between booted a fresh tank
   with an EMPTY wallet (the wallet rode in RAM). Now the new tank is made in RAM first, then `reset` in the frame (the two
   tank IDs, the carry, the receipts), then the wipe, the save, the journal gone; the boot finishes one cut short */
#define RESET_MAGIC 0x54535250u                     /* "PRST" */
typedef struct { uint32_t magic, old_uid, new_uid, shelf_id; progression_carry_t carry; uint8_t receipts, pad[3]; uint32_t marks[3]; } reset_j_t;
static void reset_settle(tank_t *t, bool loaded) {
    reset_j_t j; size_t got = 0;
    if (!shelf_port_frame_get("reset", &j, sizeof j, &got) || got != sizeof j || j.magic != RESET_MAGIC) return;
    if (!loaded && shelf_now()->id == j.shelf_id) {   /* no save, the same place on the shelf: the old tank wiped, the new one never
                                                       saved - this fresh tank is it (by the save, not its ID: a fresh tank's ID can
                                                       repeat). A save loaded is never wiped here, whoever's it is */
        persist_port_erase(); collection_reset(); gift_clear(gift_of(t)); swap_reset(swap_of(t), j.old_uid);   /* (whatever of the old tank's books the cut left) */
        progression_carry_give(t, &j.carry);
        memcpy(s_mark, j.marks, sizeof s_mark); s_marks_known = true;   /* (the shelf's markers stay with the place, as the wallet does - round 2) */
        reset_fresh(t, j.receipts);
        if (!progression_save(t)) return;           /* (refused: the next boot again) */
    }                                               /* (a save: the old tank whole - the reset never began - or the new one, it finished) */
    shelf_port_frame_del("reset");
}
/* the keeper's reset (BOOT 5 s + a tap): the tank on the glass only (D13,
   the tank switcher) - the shelf, the wallet and the board's settings stay */
void progression_reset(tank_t *t, uint32_t seed) {
    breed_refund(t);                 /* SELECTIVE BREEDING: the parents go with the tank, so the pair's 50 comes back (into the wallet that stays) */
    reset_j_t j; memset(&j, 0, sizeof j);
    s_wake_tms = 0; s_wake_said = 0; /* (0.4.2) the old tank's wake owes the new one nothing */
    s_wake_grew_n = 0;
    t->sd_balance += sdg_out_amount(&t->sdg);   /* sand dollars still on their way (0.4.2): the new tank can never settle them - back
                                                   into the wallet the reset carries (Strato 11-08: nothing is lost) */
    j.magic = RESET_MAGIC; j.old_uid = t->uid; j.receipts = receipts_of(t);
    progression_carry_take(t, &j.carry);
    memcpy(j.marks, s_mark, sizeof j.marks);   /* the shelf's markers stay with the place, as the wallet does: a NEW TANK paid just
                                                  before, its journal left, still reads paid after the reset (round 2) */
    render_give_modal_close();       /* the old tank's GIVE modal (the evening sweep: CANNOT BE GIVEN RIGHT NOW over the new one) */
    if (s_bowl.state == MOVE_IN && s_bowl.mine) bowl_drop();   /* (a fish let in whose record a refused write left: it goes with this tank - 0.4.2) */
    tank_init(t, seed);
    progression_fresh(t);
    progression_carry_give(t, &j.carry);
    memcpy(s_mark, j.marks, sizeof s_mark); s_marks_known = true;
    tank_ensure_ids(t);              /* a new tank: a new tank ID (tank_init cleared the old one) */
    reset_fresh(t, j.receipts);
    j.new_uid = t->uid; j.shelf_id = shelf_now()->id;
    shelf_port_frame_set("reset", &j, sizeof j);   /* (refused: as before 0.4.1 - only a cut in the next moment costs the wallet) */
    persist_port_erase(); collection_reset(); gift_clear(gift_of(t)); swap_reset(swap_of(t), j.old_uid);   /* (the old tank's note: its ID, not the new one's) */
    if (progression_save(t)) shelf_port_frame_del("reset");
}

/* ERASE EVERYTHING (progression.h). The order: the journal; then stage 1's work - the shelf (shelf_erase_all), the reset's
   own journal, the NVS rescue copy, the Wi-Fi if asked - and only when ALL of it is done, stage 2 in the journal; the tank
   on the glass and its books erased; the fresh tank saved; the journal gone.
   THE RULE for a write the board REFUSES (not a power cut): the journal is deleted only at stage 2, with the glass's old
   save and books erased and the fresh tank saved. Until then it stands, and what is owed is tried again before every
   save of the tank (progression_save) and at every boot (shelf_boot, wipe_settle). The tank runs meanwhile - a boot never
   waits on it and never makes the fresh tank twice (its ID is in the journal) - and MY TANKS takes no action while the
   shelf's part is owed (shelf_tidy), so the retry can never erase a tank made since */
/* (s_wipe_open: declared above the travel bowl) the journal stands: s_wipe_j is its copy */
static bool s_wipe_glass;            /* ... and the glass's old save and books are still to erase */
static bool s_wipe_seen;             /* this boot found the journal (progression_erase_settled_take) */
static shelf_wipe_j_t s_wipe_j;
static void wipe_fresh(tank_t *t, uint32_t seed, const shelf_wipe_j_t *j) {
    s_wake_tms = 0; s_wake_said = 0; s_wake_grew_n = 0;
    render_give_modal_close();
    s_jelly = false;                 /* (the board's one tank is a fish tank again) */
    tank_init(t, seed);
    progression_fresh(t);
    tank_screen_set(t, j->turned != 0);
    t->orient_lock = j->olock != 0; t->orient_q = t->orient_lock ? (uint8_t)TANK_QUARTER(j->oq) : 0;
    t->light_idle_s = j->light_idle_s ? j->light_idle_s : LIGHT_IDLE_S;   /* LIGHTS OUT: the board's, as the carry has it */
    t->light_auto = j->light_auto != 0;
    t->uid = j->new_uid;             /* the ID the journal names: the boot knows this save as the wipe's own */
    tank_ensure_ids(t);
}
static bool wipe_stage1(void) {      /* true = at stage 2 (now, or already) */
    shelf_wipe_j_t *j = &s_wipe_j;
    if (j->stage >= 2) return true;
    bool ok = shelf_erase_all();
    if (!shelf_port_frame_del("reset")) ok = false;
    if (!persist_port_rescue_erase()) ok = false;
    if (j->wifi && !net_port_creds_forget()) ok = false;   /* (refused: the ticked box is never let go - stage 1 stands) */
    if (!ok) return false;
    j->stage = 2;
    if (!shelf_port_frame_set("wipe", j, sizeof *j)) { j->stage = 1; return false; }
    return true;
}
static void wipe_glass(tank_t *t) {  /* the old tank's save and books off the glass */
    if (!s_wipe_glass) return;
    if (!persist_port_erase()) return;
    collection_reset(); gift_clear(gift_of(t)); swap_reset(swap_of(t), 0);   /* (ERASE EVERYTHING: any note, every tank's) */
    s_wipe_glass = false;
}
static bool save_tank(tank_t *t);    /* (below: the save itself) */
/* the boot (progression_wake, after the load): true = the tank on the glass was made fresh here */
static bool wipe_settle(tank_t *t, bool loaded) {
    size_t got = 0;
    s_wipe_open = false; s_wipe_glass = false; s_wipe_seen = false;
    if (!shelf_port_frame_get("wipe", &s_wipe_j, sizeof s_wipe_j, &got) || got != sizeof s_wipe_j || s_wipe_j.magic != SHELF_WIPE_MAGIC) return false;
    s_wipe_open = true; s_wipe_seen = true;
    const bool remake = !(loaded && t->uid == s_wipe_j.new_uid);   /* (the fresh tank's own save: only the rest is owed) */
    if (remake) {
        wipe_fresh(t, s_wipe_j.new_uid ^ (uint32_t)clock_port_now_unix() ^ 0x5EEDu, &s_wipe_j); gift_boot(t); tank_link_swap_boot(t);
        s_wipe_glass = true;
        progression_save(t);         /* (stage 1's work, the glass, the fresh save, the journal) */
    } else if (wipe_stage1() && shelf_port_frame_del("wipe")) s_wipe_open = false;   /* (never a save here: the wake has the night still to live) */
    return remake;
}
bool progression_erase_pending(void) {
    shelf_wipe_j_t j; size_t got = 0;
    return shelf_port_frame_get("wipe", &j, sizeof j, &got) && got == sizeof j && j.magic == SHELF_WIPE_MAGIC;
}
bool progression_blob_is_save(const void *blob, size_t len) {
    uint32_t magic; if (len < sizeof magic) return false;
    memcpy(&magic, blob, sizeof magic); return magic == SAVE_MAGIC;
}
bool progression_erase_settled_take(void) { bool s = s_wipe_seen; s_wipe_seen = false; return s; }
bool progression_erase_all(tank_t *t, uint32_t seed, bool forget_wifi, void (*committed)(void)) {
    shelf_wipe_j_t j; memset(&j, 0, sizeof j);
    j.magic = SHELF_WIPE_MAGIC; j.stage = 1; j.wifi = forget_wifi;
    j.turned = t->screen_turned; j.olock = t->orient_lock; j.oq = t->orient_q;
    j.light_auto = t->light_auto; j.light_idle_s = (uint16_t)t->light_idle_s;
    j.new_uid = tank_new_uid(t);     /* (never the old tank's: tank_new_uid skips it) */
    if (!shelf_port_frame_set("wipe", &j, sizeof j)) return false;   /* refused: nothing has been touched */
    if (committed) committed();      /* (the platform's goodbyes - the link down - only once the erase is certain) */
    s_wipe_j = j; s_wipe_open = true; s_wipe_glass = true;
    bowl_none();                     /* (the travel bowl's fish goes with the board: its record is one of the shelf's, shelf_erase_all) */
    wipe_fresh(t, seed, &j);
    progression_save(t);
    return true;
}

static void set_age(tank_t *t, int idx, float seconds, bool down) {
    if (idx < 0 || idx >= t->n_fish) return;
    s_age[idx] = seconds < 0 ? 0 : seconds;
    if (down || s_lived[idx] < s_age[idx]) s_lived[idx] = s_age[idx];   /* (lived is never less than grown; set down: the same) */
    apply_stage(&t->fish[idx], s_age[idx], down);
    apply_growth(&t->fish[idx]);
    mark_dirty();
}
void progression_set_age(tank_t *t, int idx, float seconds) { set_age(t, idx, seconds, true); }
void progression_age_from_passport(tank_t *t, int idx, float seconds) { set_age(t, idx, seconds, false); }
/* one of ours home from next door (0.4.2, LK-1): the age its host says, but never more than the time it has lived -
   s_lived runs on while it is away (progression_tick, progression_slept), the host's clock for it (vis_age) only while
   it is there (a visit is 5 min or so: DOOR_HOME_FULL_S). VISIT_AGE_SLACK_S covers a host that kept it on its lease while
   we were cut off (LINK_LEASE_HEARD_MS + LIFE: 8 s), and caps what a modified host can add a trip. One sent a fry home
   4e9 s old: an elder, its three stages paid */
#define VISIT_AGE_SLACK_S 120.0
void progression_age_from_visit(tank_t *t, int idx, float seconds) {
    if (idx < 0 || idx >= t->n_fish) return;
    const double most = s_lived[idx] + VISIT_AGE_SLACK_S;
    set_age(t, idx, seconds > most ? (float)most : seconds, false);   /* (the wire's age is a whole u32: never a NaN) */
}

/* A tank laid out on another board's world (0.3.9.3): the 1.8's image runs on
 * every board, so a keeper can live on a watch in the 1.8's 448 px world, then
 * install the watch's own version (322 px of floor). Every spot on the floor
 * moves in proportion to the floor (a castle 80% of the way across stays 80%
 * across; the pieces' own clamps still hold them off the glass), the film is
 * resampled onto this grid, and the snail starts again where a new snail
 * would (it lives on the glass, which has another shape here).
 *
 * A save from before 0.3.9.3 has no world. Only the 1.8's image runs on other
 * boards, so on any other board's version an older save with a spot past this
 * floor came from the 1.8's world; anything else loads as it always did. */
static bool lay_spot(float x) { return x > 0 && (x < TANK_FX0 || x > TANK_FX1); }
/* a frond height (or an old save's bed height) as a save gives it: VEG_NUB..1 comes back bit for bit, anything else - a
 * damaged or hand-edited save - as the nearest of the two (0.4.2 audit S1 / S2-1: 1e30 walked the seahorse's box off the
 * glass and the draw never returned, at every boot). Compared as BITS: the firmware is built -ffast-math, where a float
 * compare may pass a NaN; a float from +0 up sorts as its bits do, and a negative, a NaN or an infinity falls outside */
static float veg_h_loaded(float h) {
    const float flo = VEG_NUB, fhi = 1.0f;
    uint32_t u, lo, hi; memcpy(&u, &h, sizeof u); memcpy(&lo, &flo, sizeof lo); memcpy(&hi, &fhi, sizeof hi);
    if (u >= lo && u <= hi) return h;
    return u > hi && u <= 0x7F800000u ? fhi : flo;   /* too tall (to +infinity): the top; too short, negative, not a number: the stubble */
}
static void relayout(tank_t *t, save_t *sv) {
    if (!sv->lay_w && strcmp(PT_BOARD, "amoled18") != 0 &&
        (lay_spot(sv->bubble_x) || lay_spot(sv->feed_spot_x) || lay_spot(sv->plant_x) || lay_spot(sv->castle_x) ||
         lay_spot(sv->coral_x) || lay_spot(sv->cluster_x) || lay_spot(sv->pumpkin_x) || lay_spot(sv->volcano_x) || lay_spot(sv->tree_x) ||
         lay_spot(sv->urchin_x) || lay_spot(sv->cr_x))) {
        sv->lay_w = 448; sv->lay_h = 368; sv->lay_fx0 = 0; sv->lay_fx1 = 448;   /* the 1.8's world (tank.h's rectangle) */
        sv->lay_cols = 448 / 16; sv->lay_rows = 368 / 16;
    }
    if (!sv->lay_w || sv->lay_fx1 <= sv->lay_fx0 ||
        (sv->lay_w == TANK_W && sv->lay_h == TANK_H && sv->lay_fx0 == TANK_FX0 && sv->lay_fx1 == TANK_FX1)) return;
    const float k = (float)TANK_FW / (sv->lay_fx1 - sv->lay_fx0);
    float *spots[] = { &sv->bubble_x, &sv->feed_spot_x, &sv->plant_x, &sv->castle_x, &sv->coral_x, &sv->cluster_x,
                       &sv->pumpkin_x, &sv->volcano_x, &sv->tree_x, &sv->urchin_x, &sv->cr_x };
    for (size_t i = 0; i < sizeof spots / sizeof spots[0]; i++)
        if (*spots[i] > 0) *spots[i] = fmaxf(1, TANK_FX0 + (*spots[i] - sv->lay_fx0) * k);   /* 0 = never placed: stays 0 */
    sv->snail_x = sv->snail_y = 0;
    int sc = sv->lay_cols, sr = sv->lay_rows;
    if (sc > 0 && sr > 0 && sc * sr <= ALGAE_SAVE && (sc != ALGAE_COLS || sr != ALGAE_ROWS)) {   /* through the tank's own grid: no second copy on the stack */
        for (int y = 0; y < ALGAE_ROWS; y++) for (int x = 0; x < ALGAE_COLS; x++)
            t->algae[y * ALGAE_COLS + x] = sv->algae[(y * sr / ALGAE_ROWS) * sc + x * sc / ALGAE_COLS];
        memcpy(sv->algae, t->algae, ALGAE_CELLS);
    }
}

/* restore the saved tank into t; false = no usable save (t untouched).
 * *saved_unix gets the save's wall-clock stamp (0 if unknown). */
static bool load_save(tank_t *t, int64_t *saved_unix) {
    save_t sv; memset(&sv, 0, sizeof sv);
    *saved_unix = 0; s_loaded_release = 0; s_loaded_unix = 0; s_sold_before_035 = false;
    s_gen++; s_owed_ld_on = false; s_owed_flash = false; memset(&s_owed_fl, 0, sizeof s_owed_fl);   /* (OWED CARDS, 0.4.2) another tank (or the same one again): owed only what it loads */
    /* an older build's shorter save fills a prefix; the zeroed rest reads as
     * every later tail's defaults (see the tail comments in save_t) */
    /* a NEWER build's longer save (a rollback) loads its head - tails only
     * append - and keeps the rest for every save to write back (newer_keep) */
    size_t got = 0;
    newer_drop();
    bool loaded = persist_port_load(&sv, sizeof sv, &got) && got >= SAVE_CORE_SIZE;
#ifdef TANK_P4
    if (loaded) p4_save_fix(&sv, &got);            /* (an October home-tank save's fish tail; the room kept) */
#endif
    if (!loaded || sv.magic != SAVE_MAGIC || sv.n_fish > N_FISH_MAX) return false;
#ifdef TANK_P4
    if (s_jelly ? sv.n_fish != 0 : sv.n_fish < 2 && !s_p4_moved) return false;   /* (... an October home tank emptied by its family: kept, below) */
#else
    if (s_jelly ? sv.n_fish != 0 : sv.n_fish < 2) return false;   /* (a jelly tank's save is an empty tank: none; a fish tank's, two at least) */
#endif
    if (got > SAVE_FIELDS_END) newer_keep(&sv, got);
#ifdef TANK_P4
    memcpy(s_p4_room, sv.p4_room, sizeof s_p4_room);   /* (the room kept: only from a save that loads, as newer_keep) */
#endif
    if (got == SAVE_PRE_BUBBLE_SIZE) {         /* the first public installer's layout: see SAVE_PRE_BUBBLE_SIZE */
        memmove(&sv.ms_seen, &sv.bubble_x, sizeof sv.ms_seen + sizeof sv.tank_ms_seen);
        sv.bubble_x = 0;                       /* = the default column */
    }
    relayout(t, &sv);                          /* another board's world: in proportion (0.3.9.3) */
    *saved_unix = sv.saved_unix; s_loaded_unix = sv.saved_unix;
    s_loaded_release = sv.saved_release;
    t->n_fish = 0;
    bool upgraded = false;                    /* a fish from before 0.4: its genes / IDs made up at this load */
    uint32_t tail_used = 0; bool any_away = false;
    for (int i = 0; i < sv.n_fish; i++) {
        const fish_save_t *s = &SVF(sv, fish, i);
        tank_make_fish(t, i, s->preset % tank_roster_count(), s->sociable, s->bold, (stage_t)(s->stage & 3));
        fish_t *f = &t->fish[i];
        f->trust = s->trust; f->bold0 = s->bold0; f->sociable0 = s->sociable0;
        f->hunger = s->hunger; f->energy = s->energy; f->stress = s->stress; f->curiosity = s->curiosity;
        f->eaten = s->eaten; f->eaten_player = s->eaten_player;
        f->ms_bits = s->ms_bits & ~MS_RETIRED_MASK;   /* the shadow milestones, gone with it */
        f->ms_seen = SVF(sv, ms_seen, i) & f->ms_bits;
        f->rest_dx = s->rest_dx; f->rest_dy = s->rest_dy;
        f->drift_acc = SVF(sv, drift_acc, i);
        s_age[i] = s->age_s;
        s_lived[i] = s->age_s; s_from[i] = 0;    /* (an older save: lived from its grown age; the tail's, below) */
        t->n_fish = i + 1;
        if (SVF(sv, names, i)[0]) { SVF(sv, names, i)[FISH_NAME_MAX] = 0; tank_set_name(t, i, SVF(sv, names, i)); }
        tank_set_look(t, i, SVF(sv, body, i), SVF(sv, accent, i));        /* zeros keep the preset's */
        f->parent_a = (int8_t)(SVF(sv, parent_p1, i)[0] - 1); f->parent_b = (int8_t)(SVF(sv, parent_p1, i)[1] - 1);   /* 0 = none = -1 */
        if (f->parent_a >= sv.n_fish) f->parent_a = -1;
        if (f->parent_b >= sv.n_fish) f->parent_b = -1;
        int ts = tail_slot(&sv, i, &tail_used);  /* its genes and IDs: by its print (an older build may have moved it) */
        static const uint8_t no_genes[12];
        const uint8_t *gs = ts >= 0 ? SVF(sv, genes, ts) : no_genes;
        if (gs[GS_HAS]) {
            f->shape = gs[GS_SHAPE] < SHAPE_N ? gs[GS_SHAPE] : 0;
            f->fins = gs[GS_FINS] < FINS_N ? gs[GS_FINS] : 0;
            f->pattern = gs[GS_PATTERN] < PATTERN_N ? gs[GS_PATTERN] : 0;
            for (int g = 0; g < GENE_N; g++) f->carried[g] = gs[GS_CARRIED + g] < tank_gene_values(g) ? gs[GS_CARRIED + g] : 0;
            f->mutated = gs[GS_MUTATED] <= GENE_N ? gs[GS_MUTATED] : 0;
            f->from_b = gs[GS_FROM_B]; f->from_carried = gs[GS_FROM_CARRIED];
        } else { tank_roll_carried(t, i); upgraded = true; }   /* a fish from before 0.4: the same look, a secret from now on */
        if (ts >= 0 && SVF(sv, fish_uid, ts)) { f->uid = SVF(sv, fish_uid, ts); f->parent_uid[0] = SVF(sv, parent_uid, ts)[0]; f->parent_uid[1] = SVF(sv, parent_uid, ts)[1]; }
        else upgraded = true;
        for (int j = 0; j < N_FISH_MAX && f->uid; j++)   /* ITS STORY (0.4.2): by its uid (a rollback may have moved it) */
            if (SVF(sv, story_uid, j) == f->uid && SVF(sv, lived_s1, j)) {
                s_lived[i] = SVF(sv, lived_s1, j) - 1.0; if (s_lived[i] < s_age[i]) s_lived[i] = s_age[i];
                s_from[i] = SVF(sv, from_tank, j); f->lab = s_from[i] == STORY_FROM_LAB; break;
            }
        f->evo = 0; f->evo_offer = 0; f->evo_wait = 0;   /* (DECLINED, 0.4.4: an older save waits for nothing) */
        for (int j = 0; j < N_FISH_MAX && f->uid; j++)   /* THE PARAGON (0.4.3): by its uid too */
            if (SVF(sv, story_uid, j) == f->uid) { tank_evo_unpack(f, SVF(sv, evo_w, j)); evo_spare_to(f, SVF(sv, fish, j).evo_spare); break; }
        tank_evo_fit(f);                             /* (SV-5: below the paragon stage, no part and never READY) */
        { static const uint8_t none[PASSPORT_STRETCH]; passport_stretch_to(none, f); }
        for (int j = 0; j < N_FISH_MAX && f->uid; j++)   /* THE BODY AND FIN VALUES (0.4.3 item 10): by its uid too */
            if (SVF(sv, story_uid, j) == f->uid) { passport_stretch_to(SVF(sv, stretch, j), f); break; }
        if (ts >= 0 && sv_bit(sv, link_away, ts)) { f->away = true; any_away = true; }   /* next door when it was saved */
        f->born_away = f->away && ts >= 0 && sv_bit(sv, link_born_away, ts);           /* ... born there, its welcome owed (P5) */
    }
    memset(s_gone, 0, sizeof s_gone);         /* (R2-L9) the rows whose uid no fish here wears: those that left (R3-L13: the saved order, those that may come back first) */
    for (int j = 0, k = 0; j < N_FISH_MAX; j++) {
        if (!SVF(sv, story_uid, j) || !SVF(sv, lived_s1, j)) continue;
        bool here = false; for (int i = 0; i < sv.n_fish && !here; i++) here = t->fish[i].uid == SVF(sv, story_uid, j);
        if (here || gone_find(SVF(sv, story_uid, j)) >= 0) continue;
        s_gone[k].uid = SVF(sv, story_uid, j); s_gone[k].from = SVF(sv, from_tank, j); s_gone[k].lived = SVF(sv, lived_s1, j) - 1.0; k++;
    }
    if (any_away) t->link_restore_at = t->clock + LINK_BOOT_RESTORE_S;   /* home from bubbles once the host's lease is surely over */
    if (sv.tank_uid) t->uid = sv.tank_uid;
    tank_ensure_ids(t);                       /* a pre-0.4 save: fresh IDs, the parents' from their slots */
    s_setup_pending = sv.setup_pending != 0;
#ifdef TANK_P4
    if (s_p4_moved && !s_jelly && t->n_fish < 2) {   /* AN OCTOBER HOME TANK WITH NO FISH: its family moved them to their pocket tank (the
                                                        companion build let a paired home tank stand empty). The tank is kept - its name, its
                                                        sand dollars, what it bought, its grass - and starts again as a new tank does: two
                                                        fry, the first-run flow to name them */
        printf("save: the October home tank held %d fish (its family took them along): kept, with two new fry to name\n", t->n_fish);
        if (t->n_fish == 0) tank_new_population(t);
        while (t->n_fish < 2 && tank_add_fish(t, 0, 0) >= 0) {}
        for (int i = sv.n_fish; i < t->n_fish && i < N_FISH_MAX; i++) { s_age[i] = 0; s_lived[i] = 0; s_from[i] = 0; t->sd_paid_fish[i] = 0;
                                                                         t->fish[i].parent_a = t->fish[i].parent_b = -1; t->fish[i].parent_uid[0] = t->fish[i].parent_uid[1] = 0; }   /* (nobody's fry) */
        tank_ensure_ids(t);
        s_setup_pending = true;
    }
#endif
    s_newborn = sv.newborn_p1 && sv.newborn_p1 <= sv.n_fish ? sv.newborn_p1 - 1 : -1; s_newborn_qn = 0;
    if (s_newborn >= 0 && sv.saved_release >= 0x00030500u && sv.saved_release < 0x00040100u) {
                                                   /* a shop fry bought before 0.4.1 (0.3.5..0.4.0: the shop's fry, no mark
                                                      yet), still owed its welcome: its mark (P10). A fish owed its welcome with
                                                      no parent at all was bought - in those releases a parent was never sold
                                                      while a welcome was owed (0.4.2 lets it go); an older save may have no parents saved at all */
        fish_t *nf = &t->fish[s_newborn];
        if (nf->parent_a < 0 && nf->parent_b < 0 && !nf->parent_uid[0] && !nf->parent_uid[1] && !(nf->ms_bits & MS_CROSSBRED)) nf->ms_bits |= MS_BOUGHT;
    }
    if (sv.bubble_x > 0) tank_set_bubble_x(t, sv.bubble_x);
    t->light_idle_s = sv.light_idle_s ? sv.light_idle_s : LIGHT_IDLE_S;
    t->light_auto = sv.light_auto != 0;
    t->light_manual_off = !t->light_auto && sv.light_manual_off != 0;
    t->light_tip_seen = sv.light_tip_seen != 0;
    tank_screen_set(t, sv.screen_turned != 0);
    t->orient_lock = (sv.orient & 1) != 0; if (t->orient_lock) t->orient_q = (uint8_t)TANK_QUARTER(((sv.orient & 2) ? 2 : 0) | ((sv.orient & 4) ? 1 : 0));   /* 4: on a side (0.3.9.3; an older build reads the turned-over half) */
    t->autofeed_off = sv.autofeed_off != 0;
    t->light_override = false; t->light_on = true;   /* never restored (2026-09-15): a saved
                                                      * override once froze a tank in permanent day */
    t->feed_spot_x = sv.feed_spot_x; t->player_feedings = sv.player_feedings;
    t->hold_approaches = sv.hold_approaches; t->tank_ms_bits = sv.tank_ms_bits & ~TMS_RETIRED_4;   /* (an older six-fish tank's sextet: gone) */
    t->tank_ms_seen = sv.tank_ms_seen & t->tank_ms_bits;
    pop_marks(t);                                  /* a count a gift never marked (before 0.4.1): back, quietly */
    for (int b = 0; b < VEG_BEDS; b++) {
        if (sv.veg_h[b][0] > 0)
            for (int i = 0; i < VEG_FRONDS_MAX; i++) t->veg_h[b][i] = veg_h_loaded(sv.veg_h[b][i]);
        else if (sv.veg_growth[b] > 0) tank_veg_set(t, b, veg_h_loaded(sv.veg_growth[b]));
    }
    tank_veg_sync(t);
    memcpy(t->algae, sv.algae, ALGAE_CELLS);
    t->trims = sv.trims; t->cells_cleaned = sv.cells_cleaned;
    /* the sand dollar tail (zeros for an older save: the ledger back-pays) */
    t->sd_balance = sv.sd_balance; t->sd_earned = sv.sd_earned; t->sd_unlocks = sv.sd_unlocks & (SD_ITEM_ALL_BITS | SD_BG_BITS | SD_ITEM_BREED | SD_ITEM_LAB);   /* (the backgrounds' bits, 0.4.1; SELECTIVE BREEDING, 0.4.2; THE FISH LAB, 0.4.3) */
    if (sv.oc_owned == 1) t->sd_unlocks |= SD_ITEM_OCTOPUS;   /* (THE OCTOPUS, 0.4.3: owned by its own byte too - a rollback's save dropped its bit, not its bytes) */
    if (tree_had(sv.tree_has)) {                   /* (THE FESTIVE TREE, 0.4.4: likewise - and its shelf and its lock, which a rollback's masks dropped too) */
        t->sd_unlocks |= SD_ITEM_TREE;
        if (sv.tree_has & TREE_SHELVED) sv.sd_shelved |= SD_ITEM_TREE;
        if (sv.tree_has & TREE_LOCKED) sv.sd_locked |= SD_ITEM_TREE;
    }
    t->sd_shelved = sv.sd_shelved & t->sd_unlocks & (SD_DECOR_BITS | SD_CRIT_BITS);   /* (the critters too, 0.4.2: an older build masks them off - a rollback finds them in the water, nothing lost) */
    t->bg_now = sv.bg_now < BG_N ? sv.bg_now : BG_OPEN;   /* the background (0.4.1) */   /* the shelf (0.3.9): only owned, placeable pieces are ever on it */
    t->sd_locked = sv.sd_locked & t->sd_unlocks & SD_DECOR_BITS;     /* the locks (0.3.9): the same bits */
    for (int i = 0; i < N_FISH_MAX; i++) t->sd_paid_fish[i] = i < t->n_fish ? SVF(sv, sd_paid_fish, i) : 0;
    t->sd_colonies_paid = sv.sd_colonies_paid; t->sd_inches_paid = sv.sd_inches_paid; t->sd_receipts = sv.sd_receipts;
    for (int k = 0; k < 3; k++) s_mark[k] = sv.shelf_mark[k];   /* (the shelf's markers: zeros in an older save) */
    for (int k = 0; k < 4; k++) { char nm[FISH_NAME_MAX + 1]; memcpy(nm, sv.crit_name[k], FISH_NAME_MAX); nm[FISH_NAME_MAX] = 0; tank_set_crit_name(t, k, nm); }
    { char nm[FISH_NAME_MAX + 1]; memcpy(nm, sv.oc_name, FISH_NAME_MAX); nm[FISH_NAME_MAX] = 0; tank_set_crit_name(t, CRIT_NAME_OCTOPUS, sv.oc_owned == 1 || (sv.sd_unlocks & SD_ITEM_OCTOPUS) ? nm : ""); }
    tank_crit_names_owned(t);                     /* the critters' names (0.4.2): "" in an older save; none for a critter not owned */
    t->breed_a = sv.breed_a; t->breed_b = sv.breed_b; t->breed_paid = sv.breed_paid;   /* SELECTIVE BREEDING (0.4.2): none in an older save */
    if (!(t->sd_unlocks & SD_ITEM_BREED) || !t->breed_a || !t->breed_b || t->breed_a == t->breed_b) { t->breed_a = t->breed_b = 0; t->breed_paid = 0; }
    if (t->breed_paid > SD_PRICE_PAIR) t->breed_paid = SD_PRICE_PAIR;   /* (a damaged save never refunds more than a pair costs) */
    t->sdg = sv.sdg;                              /* sand dollar gifts (0.4.2): zeros in an older save */
    if (t->sdg.out.amount > SDG_MAX_GIFT) t->sdg.out.amount = SDG_MAX_GIFT;   /* (a damaged save never gives back more than a gift can hold: S2-6) */
    s_marks_known = true;
    if (!(t->sd_receipts & SD_RCPT_KNOWN)) {      /* not yet the truth: an older save's ledger folded in - once, keyed on the byte, not the
                                                     release (a crew early build's 0.4.0.201 save folded at every load: round 2, R2-5) -
                                                     or a 0.4.1 save taken as it is */
        if (sv.saved_release < 0x00040100u) t->sd_receipts = receipts_fold(t, sv.saved_release);
        t->sd_receipts |= SD_RCPT_KNOWN;
    }
    t->algae_colonies = sv.algae_colonies; t->trim_px = sv.trim_px;
    if (sv.snail_x > 0) { t->snail_x = sv.snail_x; t->snail_y = sv.snail_y;
        if (sv.snail_y > SNAIL_FLOOR_Y + 0.5f) t->snail_front = true;   /* (saved on its front lane's line, 0.4.3) */
        tank_floor_stand(t, SD_ITEM_SNAIL);                     /* on its lane's line at once: never a sink or a hop up and down (R3-L26) */
    }
    t->snail_grazed = sv.snail_grazed;
    if (t->sd_unlocks & SD_ITEM_PLANT) {
        if (sv.veg_h3[0] > 0) for (int i = 0; i < VEG_FRONDS_MAX; i++) t->veg_h[3][i] = veg_h_loaded(sv.veg_h3[i]);
        else tank_plant_place(t);
        tank_veg_sync(t);
    }
#ifdef TANK_P4
    tank_veg_cap_clamp(t);                         /* THE BIG SCREENS' CEILING (tank.h): a tank saved taller comes down to it */
#endif
    if (sv.plant_x > 0) tank_decor_set(t, 0, sv.plant_x, sv.plant_z1 ? sv.plant_z1 - 1 : DECOR_Z_MIDDLE);
    tank_plant_set_under(t, sv.plant_under == 1);   /* (0.4.1: a pad byte before, written 0 - IN FRONT, the look every older plant had) */
    /* THE CASTLE'S STAGE (0.4.3) before its spot: the clamp is the stage's. A castle from before 0.4.3 (no stage said) is the starter */
    t->castle_stage = !(t->sd_unlocks & SD_ITEM_CASTLE) ? 0 : (sv.castle_stage >= 1 && sv.castle_stage <= CASTLE_STAGES) ? sv.castle_stage : 1;
    tank_octopus_release(t);                               /* THE OCTOPUS (0.4.3): this tank's body let go - its next tick takes it up as saved here */
    t->oc_grow_s = 0; t->oc_find_wait = -1; t->oc_sleep_owed = 0;
    if (t->sd_unlocks & SD_ITEM_OCTOPUS) {
        t->oc_growth = sv.oc_growth; t->oc_found = sv.oc_found; t->oc_found_paid = found_paid_loaded(sv.oc_found, sv.oc_found_paid); t->oc_fav = sv.oc_fav == 2 || sv.oc_fav == 9 ? sv.oc_fav : 0;
        if (sv.oc_find_wait) t->oc_find_wait = fminf((float)(sv.oc_find_wait - 1), OC_FIND_WAIT_MAX_S);   /* its saved wait (audit PE-1); none said: tank_octopus_place's full one */
    }
    else { t->oc_growth = 0; t->oc_found = 0; t->oc_found_paid = 0; t->oc_fav = 0; }
    if (tank_crit_in(t, SD_ITEM_OCTOPUS) && tank_crit_count_in(t) > tank_crit_cap()) t->sd_shelved |= SD_ITEM_OCTOPUS;   /* (back from a rollback that had filled the water
                                                              without it: it waits on the shelf, never a sixth in the water) */
    if (sv.castle_x > 0) tank_decor_set(t, 2, sv.castle_x, sv.castle_z1 ? sv.castle_z1 - 1 : DECOR_Z_FRONT);
    if (sv.coral_x > 0) tank_decor_set(t, 3, sv.coral_x, sv.coral_z1 ? sv.coral_z1 - 1 : DECOR_Z_FRONT);   /* (an AMONG save reads as FRONT) */
    if (sv.coral_rgb) tank_coral_set_rgb(t, sv.coral_rgb);
    t->coral_growth = sv.coral_growth > 0 ? sv.coral_growth : 0;   /* 0 = full (tank_coral_growth) */
    if (sv.cluster_x > 0) tank_decor_set(t, 4, sv.cluster_x, sv.cluster_z1 ? sv.cluster_z1 - 1 : DECOR_Z_FRONT);
    tank_cluster_set_scheme(t, sv.cluster_scheme);
    t->cluster_growth = sv.cluster_growth > 0 ? sv.cluster_growth : 0;
    tank_pumpkin_place(t);                            /* the lantern's spot and depth (0.3.6) */
    if (sv.pumpkin_z1 == DECOR_Z_FRONT + 1) t->pumpkin_z = DECOR_Z_FRONT;
    if (sv.pumpkin_x > 0) tank_decor_set(t, 8, sv.pumpkin_x, t->pumpkin_z);
    memcpy(t->decor_rank, sv.decor_rank, sizeof sv.decor_rank);   /* the pieces' order (zeros = the old fixed one) */
    t->decor_rank[5] = sv.volcano_rank;
    tank_volcano_place(t);                            /* the volcano's spot and depth (0.3.9) */
    if (sv.volcano_z1 == DECOR_Z_FRONT + 1) t->volcano_z = DECOR_Z_FRONT;
    if (sv.volcano_x > 0) tank_decor_set(t, 9, sv.volcano_x, t->volcano_z);
    t->decor_rank[6] = sv.tree_rank;
    tank_tree_place(t);                               /* the tree's spot and depth (0.4.4) */
    if (sv.tree_z1 == DECOR_Z_FRONT + 1) t->tree_z = DECOR_Z_FRONT;
    if (sv.tree_x > 0) tank_decor_set(t, 12, sv.tree_x, t->tree_z);
    if (t->sd_unlocks & SD_ITEM_SHRIMP) {             /* the school back in the grass, its count and its progress */
        tank_shrimp_place(t, sv.shrimp_n >= SHRIMP_START ? sv.shrimp_n : SHRIMP_START);
        t->shrimp_food = sv.shrimp_food <= SHRIMP_PER_JOIN ? sv.shrimp_food : SHRIMP_PER_JOIN;
        t->shrimp_cool = sv.shrimp_cool > 0 && sv.shrimp_cool <= SHRIMP_COOLDOWN_S ? sv.shrimp_cool : 0;
        t->shrimp_eaten = sv.shrimp_eaten > 0 ? sv.shrimp_eaten : 0;
    } else { t->shrimp_n = 0; t->shrimp_eaten = 0; }
    if (t->sd_unlocks & SD_ITEM_URCHIN) {             /* back where it was on the floor, its tally */
        tank_urchin_place(t);
        if (sv.urchin_x > 0) t->urchin_x = sv.urchin_x;
        tank_floor_stand(t, SD_ITEM_URCHIN);
        t->urchin_grazed_px = sv.urchin_grazed_px > 0 ? sv.urchin_grazed_px : 0;
    } else { t->urchin_x = -1; t->urchin_grazed_px = 0; }
    if (t->sd_unlocks & SD_ITEM_CRAB) {             /* back where it stopped, with its seeds and its finds */
        t->cr_variant = sv.cr_variant; t->cr_eaten = sv.cr_eaten;
        tank_crab_place(t);
        if (sv.cr_x > 0) t->cr_x = sv.cr_x;
        tank_floor_stand(t, SD_ITEM_CRAB);              /* (on its front lane's line at once: it sank 7 px after every load, R3-L26) */
        t->cr_found = sv.cr_found; t->cr_found_paid = found_paid_loaded(sv.cr_found, sv.cr_found_paid);
        t->cr_find_cool = sv.cr_find_wait ? (float)(sv.cr_find_wait - 1) : tank_randf(t, CR_FIND_FIRST_LO_S, CR_FIND_FIRST_HI_S);   /* the saved wait (0.3.9.1); an older save: soon */
    } else t->cr_x = -1;
    if (t->sd_unlocks & SD_ITEM_SEAHORSE) {           /* back on a blade, its tally */
        tank_seahorse_place(t);
        t->sh_s = sv.sh_s > 0 ? sv.sh_s : 0;
        if (sv.sh_secs > 1 && sv.sh_secs - 1.0 > t->sh_s) t->sh_s = sv.sh_secs - 1.0;   /* (the float, if a rollback ran on past these) */
        t->sh_hitches = sv.sh_hitches > 0 ? sv.sh_hitches : 0;
        t->sh_trust_passed = sv.sh_trust_passed > 0 ? sv.sh_trust_passed : 0;
        t->sh_eaten = sv.sh_eaten > 0 ? sv.sh_eaten : 0;
        t->sh_snack_pay = sv.sh_snack_pay > 0 ? sv.sh_snack_pay : 0;
        t->sd_snacks_paid = sv.sd_snacks_paid > 0 ? sv.sd_snacks_paid : 0;
        t->sh_snack_cool = sv.sh_snack_cool > 0 && sv.sh_snack_cool <= SH_SNACK_COOL_S ? sv.sh_snack_cool : 0;
    } else { t->sh_x = -1; t->sh_s = 0; t->sh_hitches = 0; t->sh_trust_passed = 0; t->sh_eaten = 0; t->sh_snack_pay = 0; t->sd_snacks_paid = 0; t->sh_snack_cool = 0; }
    s_sd_pending = 0;
    s_arrival_pending = sv.arrival_pending; s_spawn_in = -1;
    s_sale_need = sv.sale_meals_need > 0 ? sv.sale_meals_need : 0;
    s_sold_before_035 = s_sale_need > 0 && sv.saved_release < 0x00030500u;   /* (PT_RELEASE_NUM's 0.3.5; no GIVE before 0.4) */
    s_fry_seed = sv.fry_seed; s_fry_age = sv.fry_age_min * 60.0f; s_fry_sold = sv.fry_sold & ((1u << FRY_OFFER_N) - 1);
    s_prev_night = t->night;
    /* what this load made up (a pre-0.4 tank's secrets and IDs) is saved at
       the next save window (SAVE_MIN_GAP_S), not the heartbeat's 10 min: a
       reboot before then would roll them again (2026-10-04: three flashes in
       ten minutes did, on Strato's 1.8) */
    if (upgraded || !sv.tank_uid) mark_dirty();
#ifdef TANK_P4
    if (s_p4_moved) mark_dirty();                  /* (an October save: written in today's layout at the next save window) */
#endif
    t->cap_over = (int8_t)(t->n_fish > POP_CAP ? t->n_fish : 0);   /* (over the cap from an older build: kept, the guard allows it) */
    /* OWED CARDS (0.4.2): the cards it still owed, by the uid of the fish in each slot (the slots are the head's: written in
       the same save). Only from a save whose head this record went with (owed_check): a rollback's older build rewrote the
       head under this tail, and what it owed then may have been said since. Each one still earned
       (notice_sync checks it again against the tank it syncs) */
    memset(&s_owed_ld, 0, sizeof s_owed_ld); memset(s_owed_uid, 0, sizeof s_owed_uid);
    if (sv.owed_check && sv.owed_check == owed_sig(&sv)) {
        s_owed_ld.tms = sv.owed_tms & t->tank_ms_bits;   /* (notice_sync drops the silent ones) */
        for (int i = 0; i < t->n_fish && i < N_FISH_MAX; i++) {
            if (!t->fish[i].uid) continue;
            s_owed_uid[i] = t->fish[i].uid;
            s_owed_ld.ms[i] = (uint16_t)(SVF(sv, owed_ms, i) & t->fish[i].ms_bits);
            if (sv_bit(sv, owed_stage, i) && t->fish[i].stage > STAGE_FRY) s_owed_ld.stage |= (notice_stage_bits_t)(1u << i);
        }
        bool any = s_owed_ld.tms || s_owed_ld.stage;
        for (int i = 0; i < N_FISH_MAX; i++) any = any || s_owed_ld.ms[i];
        s_owed_ld_on = any;
    }
    s_owed_flash = s_owed_ld_on; s_owed_fl = s_owed_ld; memcpy(s_owed_fl_uid, s_owed_uid, sizeof s_owed_fl_uid);
    return true;
}

/* A cold boot lives the absence exactly as a deep-sleep wake does
   (2026-09-16). It used to restore the save and pin everyone at hunger 9.6
   after an hour away - "the one offline rule" - while only the deep-sleep
   wake simulated the span; so the morning after a cell died in the night
   (a PMIC power-off, hence a cold boot) came up with no algae, no growth
   and no night credited. Now every boot with a clock and a save is a wake;
   a long night ends in ravenous begging by itself (hunger +0.8/h crosses
   the begging line in progression_tick). Without a clock nothing can be
   simulated and the tank simply resumes. Returns the hours lived through,
   -1 for none (no save, no clock). */
float progression_boot(tank_t *t) {
    return progression_wake(t, clock_port_now_unix());
}

void progression_settings_changed(void) { mark_dirty(); }

void progression_carry_take(const tank_t *t, progression_carry_t *c) {
    memset(c, 0, sizeof *c);
    c->mark = new_mark(SHELF_MARK_CARRY);   /* (the swap's: the save that applies it will carry it - a reset's carry never reads it) */
    c->sd_balance = t->sd_balance;
    c->light_idle_s = (uint16_t)t->light_idle_s; c->light_auto = t->light_auto; c->light_tip_seen = t->light_tip_seen;
    c->screen_turned = t->screen_turned; c->orient_lock = t->orient_lock; c->orient_q = t->orient_q;
    c->shared = (uint8_t)(((t->sd_unlocks & SD_ITEM_BREED) ? CARRY_BREED : 0) | ((t->sd_unlocks & SD_ITEM_LAB) ? CARRY_LAB : 0));   /* SELECTIVE BREEDING is the board's: it goes to every tank */
}
void progression_carry_give(tank_t *t, const progression_carry_t *c) {
    t->sd_balance = c->sd_balance;
    t->light_idle_s = c->light_idle_s ? c->light_idle_s : LIGHT_IDLE_S;
    t->light_auto = c->light_auto != 0; if (t->light_auto) t->light_manual_off = false;
    t->light_tip_seen = c->light_tip_seen != 0;
    tank_screen_set(t, c->screen_turned != 0);
    t->orient_lock = c->orient_lock != 0; t->orient_q = t->orient_lock ? (uint8_t)TANK_QUARTER(c->orient_q) : 0;
    if (c->shared & CARRY_LAB) t->sd_unlocks |= SD_ITEM_LAB;       /* THE FISH LAB (0.4.3): the board's too */
    if (c->shared & CARRY_BREED) t->sd_unlocks |= SD_ITEM_BREED;   /* (never cleared by a carry without it: a tank that has it keeps it) */
    mark_dirty();
}
bool progression_blob_set_saved_unix(void *blob, size_t len, int64_t unix) {
    if (len < offsetof(save_t, saved_unix) + sizeof(int64_t)) return false;
    uint32_t magic; memcpy(&magic, blob, sizeof magic);
    if (magic != SAVE_MAGIC) return false;
    memcpy((uint8_t *)blob + offsetof(save_t, saved_unix), &unix, sizeof unix);
    return true;
}

int64_t progression_blob_saved_unix(const void *blob, size_t len) {   /* (0.4.4) the boot's clock check: before anything loads */
    if (len < SAVE_CORE_SIZE) return 0;
    uint32_t magic; memcpy(&magic, blob, sizeof magic);
    if (magic != SAVE_MAGIC) return 0;
    int64_t u; memcpy(&u, (const uint8_t *)blob + offsetof(save_t, saved_unix), sizeof u);
    return u;
}

int progression_blob_breed_paid(const void *blob, size_t len) {   /* a shelved tank's paid pair (REMOVE pays it back) */
    if (len < offsetof(save_t, breed_paid) + sizeof(uint16_t) || !(progression_blob_unlocks(blob, len) & SD_ITEM_BREED)) return 0;
    uint16_t n; uint32_t a, b;
    memcpy(&n, (const uint8_t *)blob + offsetof(save_t, breed_paid), sizeof n);
    memcpy(&a, (const uint8_t *)blob + offsetof(save_t, breed_a), sizeof a); memcpy(&b, (const uint8_t *)blob + offsetof(save_t, breed_b), sizeof b);
    if (!a || !b || a == b) return 0;
    return n > SD_PRICE_PAIR ? SD_PRICE_PAIR : n;
}
bool progression_blob_sd_restamp(void *blob, size_t len) {
    if (len < offsetof(save_t, sdg) + sizeof(sdg_book_t)) return false;
    uint32_t magic; memcpy(&magic, blob, sizeof magic);
    if (magic != SAVE_MAGIC) return false;
    sdg_book_t b; memcpy(&b, (const uint8_t *)blob + offsetof(save_t, sdg), sizeof b);
    if (!sdg_out_restamp(&b)) return false;
    memcpy((uint8_t *)blob + offsetof(save_t, sdg), &b, sizeof b);
    return true;
}
int64_t progression_clock_rebase(tank_t *t, int64_t to_unix) {
    /* where the old clock stands: the clock itself, or - a clockless cold boot, the seed not yet made (main.c seeds after
       the rebase) - the loaded save's stamp, where the seed would have resumed it */
    int64_t was = clock_port_now_unix(); if (was <= 0) was = s_loaded_unix;
    (void)sdg_out_restamp(&t->sdg);           /* (whatever the jump: its day starts over at the next look) */
    if (was <= 0 || to_unix <= 0) return 0;
    const int64_t d = to_unix - was;
    swap_rebase(d, to_unix);                 /* (the swap notes' stamps: the day apart lives nothing for the jump - 0.4.3 review r2) */
    shelf_rebase(d, to_unix);
    return d > -SHELF_REBASE_MIN_S && d < SHELF_REBASE_MIN_S ? 0 : d;
}
int progression_blob_sd_out(const void *blob, size_t len) {   /* a stored tank's sand dollars in flight (0.4.2): a REMOVE gives them back */
    if (len < offsetof(save_t, sdg) + sizeof(sdg_book_t)) return 0;
    uint32_t magic; memcpy(&magic, blob, sizeof magic);
    if (magic != SAVE_MAGIC) return 0;
    sdg_book_t b; memcpy(&b, (const uint8_t *)blob + offsetof(save_t, sdg), sizeof b);
    int n = sdg_out_amount(&b);
    return n < 0 ? 0 : n > SDG_MAX_GIFT ? SDG_MAX_GIFT : n;
}
int progression_blob_castle_stage(const void *blob, size_t len) {
    if (!(progression_blob_unlocks(blob, len) & SD_ITEM_CASTLE)) return 0;
    uint8_t st = 0;
    if (len >= offsetof(save_t, castle_stage) + 1) st = ((const uint8_t *)blob)[offsetof(save_t, castle_stage)];
    return st >= 1 && st <= CASTLE_STAGES ? st : 1;        /* (as the load: a castle from before 0.4.3 is the starter) */
}
uint32_t progression_blob_tank_uid(const void *blob, size_t len) {   /* a shelved tank's ID (MY TANKS' REMOVE: its swap notes go - 0.4.3) */
    uint32_t u = 0;
    if (!blob || len < offsetof(save_t, tank_uid) + sizeof u) return 0;
    memcpy(&u, (const uint8_t *)blob + offsetof(save_t, tank_uid), sizeof u);
    return u;
}
uint32_t progression_blob_unlocks(const void *blob, size_t len) {
    if (len < offsetof(save_t, sd_unlocks) + sizeof(uint32_t)) return 0;
    uint32_t magic, u; memcpy(&magic, blob, sizeof magic);
    if (magic != SAVE_MAGIC) return 0;
    memcpy(&u, (const uint8_t *)blob + offsetof(save_t, sd_unlocks), sizeof u);
    if (len > offsetof(save_t, oc_owned) && ((const uint8_t *)blob)[offsetof(save_t, oc_owned)] == 1) u |= SD_ITEM_OCTOPUS;   /* (as the load: owned by its own byte too) */
    if (len > offsetof(save_t, tree_has) && tree_had(((const uint8_t *)blob)[offsetof(save_t, tree_has)])) u |= SD_ITEM_TREE;   /* (the festive tree's the same, 0.4.4:
                                                                                         a tank on the shelf sold whole counts it in its refund and its pieces) */
    return u;
}

void progression_slept(tank_t *t, float seconds) {
    if (seconds <= 0) return;
    tank_tick_sleep(t, seconds);
    for (int i = 0; i < t->n_fish; i++)       /* the meal pay's wait runs through sleep */
        t->fish[i].meal_pay_wait = fmaxf(0, t->fish[i].meal_pay_wait - seconds);
    fry_age(t, seconds);                      /* the fry offer ages asleep too, in full */
    for (int i = 0; i < t->n_fish; i++) {     /* and they grew, slowly, in the dark */
        s_lived[i] += seconds;                 /* (alive all of it, next door too) */
        if (t->fish[i].away) continue;
        s_age[i] += seconds * SLEEP_GROWTH_FRAC;
        apply_stage(&t->fish[i], s_age[i], false); apply_growth(&t->fish[i]);
    }
    /* the tank milestone (2026-09-15, was "first quiet night" - every fish
       resting under the old day/night cycle): one unbroken stretch of device
       sleep as long as a night. The cap keeps a week's absence a single span. */
    if (seconds >= FULL_NIGHT_S) set_tms(t, TMS_FIRST_FULL_NIGHT);
    mark_dirty();
}

float progression_wake(tank_t *t, int64_t now_unix) {
    int64_t saved_unix;
    s_booted = true;
    s_wake_tms = 0; s_wake_said = 0;         /* (each wake owes only its own span's) */
    s_wake_grew_n = 0;
    s_kin_tank = t; kin_set_keep(kin_parent_here);   /* (the KIN book keeps this tank's fry's parents: ITS STORY, 0.4.2) */
    collection_load();
    const bool loaded = load_save(t, &saved_unix);
    if (wipe_settle(t, loaded)) { bowl_load(); s_bowl.offered = false; return -1; }   /* ERASE EVERYTHING cut short: finished here - a fresh tank, as a new board's (its bowl empty) */
    if (!loaded) { progression_fresh(t); tank_ensure_ids(t); wake_carry(t); gift_boot(t); tank_link_swap_boot_fresh(t); reset_settle(t, false); bowl_boot_out(t); bowl_boot_in(t); return -1; }
    wake_carry(t);                           /* (a SWAP IN's carry, before anything this wake pays: round 2) */
    gift_boot(t); tank_link_swap_boot(t);
    reset_settle(t, true);
    bowl_boot_out(t);                        /* the travel bowl (0.4.2): its record wins, before the night is lived */
    for (int i = 0; i < t->n_fish; i++) t->fish[i].meal_pay_wait = SD_MEAL_GAP_S;   /* (0.4.1) a boot starts each fish's meal wait
                                                       FULL - the time away runs it down below (a night, a power cut): a quick
                                                       power-cycle paid every fish's meal again (the reset farm's little brother) */
    float slept = -1;
    if (now_unix > 0 && saved_unix > 0 && now_unix > saved_unix) {
        int64_t span = now_unix - saved_unix;
        if (span > PROGRESSION_SLEEP_CAP_S) span = PROGRESSION_SLEEP_CAP_S;
        const uint32_t had = t->tank_ms_bits;    /* (0.4.2, PR-2) the save's badges: old, never said again */
        wake_grew_t was[N_FISH_MAX]; int nwas = 0;   /* (0.4.2, D-5) each fish's stage before the night */
        for (int i = 0; i < t->n_fish && i < N_FISH_MAX; i++) if (t->fish[i].uid) was[nwas++] = (wake_grew_t){ t->fish[i].uid, t->fish[i].stage };
        progression_slept(t, (float)span);
        s_wake_tms = t->tank_ms_bits & ~had;     /* ... and what the span itself earned - FIRST FULL NIGHT'S SLEEP, the one tank
                                                    badge a board only ever earns across a boot (its in-place nap is the grace,
                                                    20 / 60 min): owed to the boot's notice_sync, which adopts everything else.
                                                    Only the span: a fry born at the wake (progression_woke), a gift settled, a
                                                    carry given stay the sync's, as before. Fish badge bits are never
                                                    owed; a fish's stage in the night is (D-5, below) */
        s_wake_said = s_wake_tms;                /* (saved once its notice is up: progression_tick) */
        for (int k = 0; k < nwas; k++)           /* (0.4.2, D-5) ... and the fish the span grew up: owed their card (by uid: a
                                                    slot can move in the span; a fish gone has none) */
            for (int i = 0; i < t->n_fish; i++)
                if (t->fish[i].uid == was[k].uid && t->fish[i].stage > was[k].from) {
                    s_wake_grew[s_wake_grew_n++] = was[k]; break; }
        slept = span / 3600.0f;
    }
    bowl_boot_in(t);                         /* ... and a LET IN finished after it: the bowl's fish lived none of the time away */
    progression_woke(t);                     /* a fry staged before the sleep: born at the wake */
    return slept;
}

bool progression_near_friend(const tank_t *t, int i) {
    float d; int j = tank_nearest_friend(t, i, &d);
    return j >= 0 && d < SOCIAL_NEAR_PX * (t->fish[i].size + t->fish[j].size);
}
bool progression_finger_company(const tank_t *t, int i) {
    if (!tank_at_finger(t, i)) return false;
    for (int j = 0; j < t->n_fish; j++)
        if (j != i && tank_at_finger(t, j) &&
            tank_dist(t->fish[i].x, t->fish[i].y, t->fish[j].x, t->fish[j].y) < SOCIAL_NEAR_PX * SOCIAL_RING_X * (t->fish[i].size + t->fish[j].size))
            return true;
    return false;
}

uint32_t progression_wake_badges_take(void) { uint32_t b = s_wake_tms; s_wake_tms = 0; return b; }

int progression_wake_grew_take(const tank_t *t, stage_t from[N_FISH_MAX]) {
    int n = 0;
    for (int i = 0; i < N_FISH_MAX; i++) from[i] = t->fish[i].stage;
    for (int k = 0; k < s_wake_grew_n; k++)
        for (int i = 0; i < t->n_fish; i++)
            if (t->fish[i].uid == s_wake_grew[k].uid) { if (t->fish[i].stage > s_wake_grew[k].from) { from[i] = s_wake_grew[k].from; n++; } break; }
    s_wake_grew_n = 0;
    return n;
}

/* OWED CARDS (0.4.2): the loaded save's, by slot as the tank is now (found by uid: the wake can move a slot - a gift settled,
   a sale's carry) */
static void owed_loaded(const tank_t *t, notice_owed_t *o) {
    memset(o, 0, sizeof *o);
    if (!s_owed_ld_on) return;
    o->tms = s_owed_ld.tms;
    for (int k = 0; k < N_FISH_MAX; k++) {
        if (!s_owed_uid[k]) continue;
        for (int i = 0; i < t->n_fish && i < N_FISH_MAX; i++)
            if (t->fish[i].uid == s_owed_uid[k]) {
                o->ms[i] |= s_owed_ld.ms[k];
                if (s_owed_ld.stage >> k & 1) o->stage |= (notice_stage_bits_t)(1u << i);
                break;
            }
    }
}
static bool owed_boot_take(const tank_t *t, const notice_t *n) {   /* the card up was restored at this boot: true once, and forgotten */
    if (n->kind == NOTICE_TANK_MILESTONE) { bool b = (s_owed_fl.tms & n->bit) != 0; s_owed_fl.tms &= ~n->bit; return b; }
    if ((n->kind != NOTICE_MILESTONE && n->kind != NOTICE_STAGE) || n->fish < 0 || n->fish >= t->n_fish) return false;
    for (int k = 0; k < N_FISH_MAX; k++)
        if (s_owed_fl_uid[k] && s_owed_fl_uid[k] == t->fish[n->fish].uid) {
            bool b;
            if (n->kind == NOTICE_STAGE) { b = (s_owed_fl.stage >> k & 1) != 0; s_owed_fl.stage &= (notice_stage_bits_t)~(1u << k); }
            else { b = (s_owed_fl.ms[k] & n->bit) != 0; s_owed_fl.ms[k] &= (uint16_t)~n->bit; }
            return b;
        }
    return false;
}
void progression_owed_take(const tank_t *t, notice_owed_t *o, unsigned *gen) {
    owed_loaded(t, o);
    s_owed_ld_on = false;
    *gen = s_gen;
}
/* what a save writes as owed: the notice queue's account once a sync took this tank (notice_owed_pack); before that (a save
   inside the boot, ahead of notice_sync: a reset's settle, a swap's carry, a coalesced save), what the load still owed plus
   what this wake's span earned - both still waiting for the sync */
static void owed_now(const tank_t *t, notice_owed_t *o) {
    if (notice_owed_pack(t, s_gen, o)) return;
    owed_loaded(t, o);
    o->tms |= s_wake_tms;
    for (int k = 0; k < s_wake_grew_n; k++)
        for (int i = 0; i < t->n_fish && i < N_FISH_MAX; i++)
            if (t->fish[i].uid == s_wake_grew[k].uid) { if (t->fish[i].stage > s_wake_grew[k].from) o->stage |= (notice_stage_bits_t)(1u << i); break; }
}

void progression_tick(tank_t *t, float dt) {
    s_wake_tms = 0;                          /* (0.4.2) the boot is over: a later notice_sync (a reset, a restore) owes nothing */
    s_wake_grew_n = 0;                       /* (D-5: the same for the night's stages) */
    if (!s_booted) return;
    bowl_tick(t);                            /* the travel bowl's card answered (0.4.2) */
    bool wake_seen = false;                  /* (0.4.2) the wake's badge is on the glass: saved this tick, so a cut can't say it twice */
    if (s_wake_said) {
        const notice_t *n = notice_current();
        if (n && n->kind == NOTICE_TANK_MILESTONE && (n->bit & s_wake_said)) { s_wake_said &= ~n->bit; mark_dirty(); wake_seen = true; }
    }
    {   /* (0.4.2, D-5) a stage card on the glass - a night's or one grown awake - is saved this tick, its first frame up: a
           power cut can't then re-live the growth from an older save and say the card again (a night's card; or an awake
           one cut inside the 30 s coalesce and kept off a few minutes, its growth lived again by the boot's span). A cut
           before it showed still owes a night's card; another save first (the night badge's, an earlier card's) keeps it
           unsaid, as every notice before 0.4.2 */
        const notice_t *n = notice_current();
        if (n && n->kind == NOTICE_STAGE && n->age == 0 && !notice_came_back()) { mark_dirty(); wake_seen = true; }   /* (0.4.2: one back from
                                                under a page was saved when it first came) */
    }
    {   /* (0.4.2, OWED CARDS) a card just came up (or came back). Restored from the flash at this boot (owed from an earlier
           start): saved this tick - a power cut can't say it again a start later. Otherwise, while the flash owes cards (one
           only queued when an ordinary save came): the save marked dirty, the normal save (its 30 s gap) clears it - a cut in
           that gap may say it once more at the next start (accepted: no write a card in ordinary play) */
        const notice_t *n = notice_current();
        if (n && n->since == 0 && (n->kind == NOTICE_TANK_MILESTONE || n->kind == NOTICE_MILESTONE || n->kind == NOTICE_STAGE)) {
            if (owed_boot_take(t, n)) { mark_dirty(); wake_seen = true; }
            else if (s_owed_flash) mark_dirty();
        }
    }
    progression_cap_check(t, "progression_tick");   /* (any path, once a tick: a compare) */
    if (t->cap_over && fish_held(t) < t->cap_over) t->cap_over = (int8_t)(fish_held(t) > POP_CAP ? fish_held(t) : 0);   /* (an older save's extra fish, gone: the cap again) */
    breed_check(t);                                          /* SELECTIVE BREEDING: a pair whose fish left is refunded (a compare) */
    if (t->ms_new) { t->ms_new = false; mark_dirty(); }          /* (0.4.4 audit r1 SB-1: a badge tank.c gave - saved as set_ms saves) */
    float aged = dt * progression_time_scale;                    /* growth: every awake second, lit or not */
    float tended = t->night ? 0 : aged;                          /* drift: pressure only while lit and lived-in */
    int n_dart = 0; bool changed_someone = false, reef_visit = false;
    for (int i = 0; i < t->n_fish; i++) {
        fish_t *f = &t->fish[i];
        s_lived[i] += aged;                                  /* (alive next door too) */
        if (f->away) continue;                               /* it grows next door: its passport's age comes back with it */
        s_age[i] += aged;
        if (!rise_held(f->uid)) apply_stage(f, s_age[i], false);   /* (SLP-3: a gift's stage waits one tick for its card) */
        apply_growth(f);
        /* THE PARAGON (0.4.3): old enough, at home, the light on, not hungry - its three are rolled, once (the card and the
           fish card's EVOLVE follow from tank_evo_ready) */
        /* DECLINED (0.4.4): the wait after NONE runs on the same awake seconds (at home; never in sleep: progression_slept
           leaves it) - its end is saved, then the roll above waits for the light and a meal as the first one did */
        if (f->evo_wait > 0 && (f->evo || f->stage != STAGE_ELDER)) f->evo_wait = 0;
        if (f->evo_wait > 0) { f->evo_wait -= aged; if (f->evo_wait <= 0) { f->evo_wait = 0; mark_dirty(); } }
        if (f->stage == STAGE_ELDER && !f->evo && f->evo_wait <= 0 && s_age[i] >= EVO_AGE && !tank_evo_ready(f)
            && !tank_light_off(t) && f->hunger < EVO_HUNGER_MAX) { tank_evo_roll(t, f); mark_dirty(); }
        /* trait drift, slow: calm + fed -> bolder; startled -> shyer; and it
         * settles back toward the temper it was born with (2026-10-29: calm +
         * fed is most of a tended tank's day and stress > 7 almost never comes
         * since the shadow went, so every fish ran to 0.95 within a lit day).
         * The CHANGE gate's pressure keeps its old pace: it measures the
         * experience, not how far the trait got to move. */
        float k = tended / (DRIFT_HOURS * 3600.0f);          /* full unit per DRIFT_HOURS of pressure */
        float pressure = 0;                                   /* what the traits WANTED to move, before the clamps */
        if (f->stress > 7) { f->bold = clampf(f->bold - k, 0.05f, 0.95f); pressure += k; }
        else if (f->hunger < 4 && f->stress < 2) { f->bold = clampf(f->bold + k * BOLD_CALM_GAIN, 0.05f, 0.95f); pressure += k * 0.5f; }
        f->bold += (f->bold0 - f->bold) * k * TRAIT_SETTLE;
        /* social (2026-10-29, Discord: every keeper's fish went SOLO): company
         * warms a fish - following a friend, and every second spent nose to
         * tail with one (at the food, in the grass, gathered at the keeper's
         * finger: a hold is how a keeper brings a shy tank together) - and it
         * settles back toward the temper it was born with. Exploring used to
         * cool it, and the model only follows with a very social fish (7-9),
         * so a middling fish never got the warmth back and sank to the floor;
         * a social one ran to the ceiling. */
        float warm = (f->goal.id == GOAL_FOLLOW_FRIEND ? SOCIAL_FOLLOW_GAIN : 0)
                   + (progression_finger_company(t, i) ? SOCIAL_HOLD_GAIN : progression_near_friend(t, i) ? SOCIAL_NEAR_GAIN : 0);
        if (warm > 0) { f->sociable = clampf(f->sociable + k * warm, 0.05f, 0.95f); pressure += k * warm; }
        f->sociable += (f->sociable0 - f->sociable) * k * TRAIT_SETTLE;
        f->drift_acc += pressure;
        if (fabsf(f->bold - f->bold0) >= 0.11f || fabsf(f->sociable - f->sociable0) >= 0.11f) { if (!(f->ms_bits & MS_CAME_CHANGED)) changed_someone = true; }
        else if (f->ms_bits & MS_CAME_CHANGED) { f->ms_bits &= ~MS_CAME_CHANGED; mark_dirty(); }   /* (settled back: its own again) */

        /* milestones: firsts the fish chose to do */
        if (f->goal.id == GOAL_DART_PLAY && f->goal_age > 1.0f) set_ms(f, MS_FIRST_DART);
        if (f->goal.id == GOAL_VISIT_BUBBLES && tank_dist(f->x, f->y, t->bubble_x, t->bubble_y) < 90) set_ms(f, MS_FIRST_BUBBLES);
        if (f->goal.id == GOAL_INSPECT_REEF) {               /* its landmark: the reef cluster once there is one */
            float rx, ry; tank_reef_spot(t, &rx, &ry);
            if (tank_dist(f->x, f->y, rx, ry) < 90) {
                set_ms(f, MS_INSPECTED);                      /* no badge (0.3.0): it reveals the curiosity slider */
                if (tank_decor_in(t, 4)) reef_visit = true;          /* (a cluster on the shelf is no landmark) */
            }
        }
        /* the seagrass: resting inside a canopy, or tucked into one while
           rattled - the grass as the place to be safe (2026-10-02, in the
           badge slot "first reef" had) */
        if (((f->goal.id == GOAL_REST && f->goal_age > 2.0f) || f->stress >= 5.0f || f->breather > 2.0f) && tank_in_grass(t, f->x, f->y))
            set_ms(f, MS_FIRST_GRASS);
        if (f->goal.id == GOAL_FOLLOW_FRIEND && f->goal_age > 2.0f) set_ms(f, MS_FIRST_FOLLOW);
        if (f->goal.id == GOAL_DART_PLAY) n_dart++;
    }
    if (n_dart >= 2) set_tms(t, TMS_FIRST_PLAY_SESSION);
    if (changed_someone) set_tms(t, TMS_CHANGED_SOMEONE);
    if (t->player_feedings > 0) set_tms(t, TMS_FIRST_FEEDING);
    /* upkeep milestones + event saves (a chore done deserves to stick) */
    static int32_t s_prev_trims, s_prev_cleaned;
    if (t->trims > 0) set_tms(t, TMS_FIRST_TRIM);
    if (t->algae_colonies > 0) set_tms(t, TMS_FIRST_CLEANING);   /* the first colony wiped away, as the first cut is the first trimming
                                                                    (0.3.2; it was 30 cells, hours of film on a new tank) */
    if (tank_crit_in(t, SD_ITEM_SHRIMP) && t->shrimp_n >= SHRIMP_MAX) set_tms(t, TMS_FULL_SCHOOL);
    if (tank_crit_in(t, SD_ITEM_SEAHORSE) && t->sh_eaten > 0) set_tms(t, TMS_SEAHORSE_FED);   /* its first snack (0.3.6) */
    if (tank_crit_in(t, SD_ITEM_CRAB) && t->cr_found > 0) set_tms(t, TMS_CRAB_FIND);         /* the crab's first find, taken (0.3.9) */
    if (reef_visit) set_tms(t, TMS_FIRST_REEF);  /* a fish chose to look at the reef cluster */
    /* (FIRST MUTATION: set at a birth here - mutation_born - not by any fish that has one: a mutated gift, or one of
       ours born next door, earned it for the tank that took it in, audit P3) */
    /* a tank that sold a fish before 0.3.5: its badge, and the fry - once, from the save's release (0.4.1 audit P1: any
       wait counted here, and a GIVE's wait for the next fry earned FIRST FISH SOLD and opened the shop's fry) */
    if (s_sold_before_035) { s_sold_before_035 = false; set_tms(t, TMS_FIRST_SALE); }
    fry_age(t, aged);
    if (t->trims != s_prev_trims || t->cells_cleaned != s_prev_cleaned) {
        s_prev_trims = t->trims; s_prev_cleaned = t->cells_cleaned;
        mark_dirty();
    }
    for (int i = 0; i < t->n_fish; i++) if (t->fish[i].meal_pay_wait > 0) t->fish[i].meal_pay_wait -= dt;
    sd_tick(t);                                  /* the sand dollars owed for all of the above */

    /* ravenous: a starving tank with empty water begs at the surface (tank.c
     * renders the wait; the trickle holds off so the keeper's pellets are the
     * event). Entered at boot after a long absence, or live whenever everyone
     * is starving - waking from device sleep lands here naturally. If nobody
     * comes, after a while the fish give up and the tank feeds itself. */
    int any_food = 0; for (int i = 0; i < MAX_FOOD; i++) any_food |= t->food[i].alive;
    if (!s_ravenous && !any_food && t->n_fish > 0) {
        float mn = 10;
        for (int i = 0; i < t->n_fish; i++) if (!t->fish[i].away && t->fish[i].hunger < mn) mn = t->fish[i].hunger;
        if (s_gave_up && (!t->autofeed_off || mn < 8.5f || t->player_feedings != s_gave_feedings0)) s_gave_up = false;
        if (mn >= 8.5f && !s_gave_up) { s_ravenous = true; s_ravenous_t = 0; s_rav_feedings0 = t->player_feedings; }
    }
    if (s_ravenous) {
        if (!any_food) s_ravenous_t += dt;    /* the wait; a dash for live pellets isn't giving up */
        float mx = 0;
        for (int i = 0; i < t->n_fish; i++) if (!t->fish[i].away && t->fish[i].hunger > mx) mx = t->fish[i].hunger;
        if (mx < 7.0f) s_ravenous = false;                    /* everyone got a bite */
        else if (s_ravenous_t > RAVENOUS_GIVE_UP_S) {         /* nobody came: back to life */
            s_ravenous = false;
            if (!t->autofeed_off) tank_scatter_food(t, 2);    /* so it doesn't re-trigger at once */
            else { s_gave_up = true; s_gave_feedings0 = t->player_feedings; }   /* AUTO FEED off: nothing falls; they
                                                                 stop begging and go hungry until the keeper feeds */
        }
    }
    /* AUTO FEED off: going hungry costs trust (the constants' note above) */
    for (int i = 0; i < t->n_fish; i++) {
        fish_t *f = &t->fish[i];
        if (!t->autofeed_off || f->hunger < STARVE_HUNGER || f->away) { s_starve_s[i] = 0; continue; }
        if (t->night) continue;                               /* dark: they rest; the count holds */
        s_starve_s[i] += dt;
        if (s_starve_s[i] > STARVE_GRACE_S && f->trust > STARVE_TRUST_FLOOR)
            f->trust = fmaxf(STARVE_TRUST_FLOOR, f->trust - STARVE_TRUST_PER_S * dt);
    }
    /* tank.c picks the presentation: empty water = beg at the surface; live
     * pellets = feeding-frenzy dash (real starving fish DART at fresh food) */
    t->ravenous = s_ravenous;
    t->ravenous_fed = s_ravenous && t->player_feedings != s_rav_feedings0;

    /* the courtship tell: one condition shy of an arrival (or one staged),
     * the parents-to-be pair up - tank.c stages the episodes. The pair is
     * the one do_arrival will name (pick_parents). */
    fry_partner_roll(t);
    bond_tick(t, dt);
    collection_tick(t, dt);
    t->courting = false; t->court_a = t->court_b = -1;
    if (fish_held(t) < POP_CAP && fish_held(t) < N_FISH_MAX && tank_nursery_bed(t) >= 0) {
        /* ... and only with a nursery: a bed tall enough to hide in. Shave
         * every bed and the courting stops until one regrows. */
        int met, total;
        arrival_conditions(t, &met, &total);
        if (s_arrival_pending || met >= total - 1) {
            int a, b;
            pick_parents(t, &a, &b);
            if (a >= 0 && b >= 0) { t->courting = true; t->court_a = (int8_t)a; t->court_b = (int8_t)b; }
        }
    }
    bool cross_due = cross_ready(t);                         /* time together: the pair courts, our checklist or not */
    if (!t->courting && cross_due) {
        int a, b;
        pick_parents(t, &a, &b);
        if (a >= 0 && tank_is_visitor(b)) { t->courting = true; t->court_a = (int8_t)a; t->court_b = (int8_t)b; }
    }

    /* light-on: greet (the light no longer brings the fry) */
    bool light_on_edge = s_prev_night && !t->night;
    if (s_prev_night != t->night) mark_dirty();
    s_prev_night = t->night;
    if (light_on_edge) t->greet_timer = 6.0f;
    if (!s_arrival_pending && arrival_earned(t)) { s_arrival_pending = true; mark_dirty(); }

    /* the spawning (progression.h): a staged fry is born on its own, a
     * little after the last gate closed, while the keeper can see it. The
     * wait counts real awake seconds (not progression_time_scale) and pauses
     * under a page and with the light off (0.4.2: nothing is born in the
     * dark, as the manual says); a dance cut short (a page, the light, the
     * grass shaved) starts over with a fresh wait. */
    if (!(s_arrival_pending || cross_due) || !t->courting || t->ui_cover || light_off_now(t)) {
        if (t->spawning) s_spawn_in = -1;
        t->spawning = false; t->spawn_danced = 0;
    } else if (!t->spawning) {
        if (s_spawn_in < 0) s_spawn_in = tank_randf(t, SPAWN_WAIT_MIN_S, SPAWN_WAIT_MAX_S);
        if ((s_spawn_in -= dt) <= 0) { s_spawn_in = -1; t->spawning = true; t->spawn_danced = 0; }
    } else if (t->spawn_danced >= SPAWN_DANCE_S) {
        do_arrival(t);                       /* between them, in the fronds */
        tank_court_puff(t, 3);
    }

    /* saves: coalesced event saves + heartbeat */
    s_since_save += dt; if (s_dirty) s_dirty_since += dt;
    if (wake_seen || (s_dirty && s_since_save >= SAVE_MIN_GAP_S) || s_since_save >= SAVE_HEARTBEAT_S)
        progression_save(t);                 /* (wake_seen: after this tick's pay, as every save in the tick) */
}

bool progression_save(tank_t *t) {
    if (!s_wipe_open) return save_tank(t);
    /* ERASE EVERYTHING not finished (above): what is owed first, the fresh tank's save only over an erased glass, and the
       journal gone only when all of it is done */
    const bool staged = wipe_stage1();
    wipe_glass(t);
    if (s_wipe_glass) return false;                    /* (the old tank's books still there: no fresh save beside them - the next save again) */
    const bool ok = save_tank(t);
    if (ok && staged && shelf_port_frame_del("wipe")) s_wipe_open = false;
    return ok;
}
static bool save_tank(tank_t *t) {
    shelf_tidy();                                      /* (a journal or carry a refused write left: gone BEFORE the wallet moves on the flash
                                                          - a boot never reads it against a wallet the keeper changed since, R-saves S2/S3/S8) */
    kin_flush();                                       /* (the KIN book's waiting change, with the tank's: sleep, a SWAP IN, a sale) */
    save_t sv; memset(&sv, 0, sizeof sv);
    sv.magic = SAVE_MAGIC; sv.saved_unix = clock_port_now_unix(); sv.clock = (float)t->clock;
    sv.saved_release = PT_RELEASE_NUM;
    sv.sale_meals_need = s_sale_need;
    sv.fry_seed = s_fry_seed; sv.fry_sold = s_fry_sold;
    sv.fry_age_min = (uint16_t)(s_fry_age / 60 < 65535 ? s_fry_age / 60 : 65535);
    /* light_override / light_on stay zero in the save (2026-09-15) */
    sv.light_idle_s = (uint16_t)t->light_idle_s; sv.light_auto = t->light_auto; sv.light_manual_off = t->light_manual_off;
    sv.light_tip_seen = t->light_tip_seen;
    sv.tools_locked = 1;                 /* the LOCK sunset (0.4.2): always shut - an older build reads the same rule */
    sv.screen_turned = t->screen_turned;
    sv.orient = (uint8_t)(t->orient_lock ? 1 | ((t->orient_q & 2) ? 2 : 0) | ((t->orient_q & 1) ? 4 : 0) : 0);
    sv.autofeed_off = t->autofeed_off;
    sv.arrival_pending = s_arrival_pending; sv.n_fish = (uint8_t)t->n_fish;
    sv.feed_spot_x = t->feed_spot_x; sv.player_feedings = t->player_feedings;
    sv.hold_approaches = t->hold_approaches; sv.tank_ms_bits = t->tank_ms_bits;
    sv.tank_ms_seen = t->tank_ms_seen;
    for (int b = 0; b < VEG_BEDS; b++) {
        sv.veg_growth[b] = t->veg_growth[b];
        for (int i = 0; i < VEG_FRONDS_MAX; i++) sv.veg_h[b][i] = t->veg_h[b][i];
    }
    memcpy(sv.algae, t->algae, ALGAE_CELLS);
    sv.trims = t->trims; sv.cells_cleaned = t->cells_cleaned;
    sv.sd_balance = t->sd_balance; sv.sd_earned = t->sd_earned; sv.sd_unlocks = t->sd_unlocks; sv.sd_shelved = t->sd_shelved; sv.sd_locked = t->sd_locked;
    for (int i = 0; i < N_FISH_MAX; i++) SVF(sv, sd_paid_fish, i) = t->sd_paid_fish[i];
    sv.sd_colonies_paid = t->sd_colonies_paid; sv.sd_inches_paid = t->sd_inches_paid; sv.sd_receipts = t->sd_receipts;
    for (int k = 0; k < 3; k++) sv.shelf_mark[k] = s_mark[k];
    tank_crit_names_owned(t);                         /* the critters' names (0.4.2): a name goes with its critter */
    memcpy(sv.crit_name, t->crit_name, sizeof sv.crit_name);
    memcpy(sv.oc_name, t->crit_name[CRIT_NAME_OCTOPUS], sizeof sv.oc_name);
    sv.breed_a = t->breed_a; sv.breed_b = t->breed_b; sv.breed_paid = t->breed_paid;   /* SELECTIVE BREEDING (0.4.2) */
    sv.sdg = t->sdg;                                  /* sand dollar gifts (0.4.2): with the balance, in one write */
    sv.algae_colonies = t->algae_colonies; sv.trim_px = t->trim_px;
    sv.snail_x = t->snail_x > 0 ? t->snail_x : 0; sv.snail_y = t->snail_y > 0 ? t->snail_y : 0;
    sv.snail_grazed = t->snail_grazed;
    for (int i = 0; i < VEG_FRONDS_MAX; i++) sv.veg_h3[i] = (t->sd_unlocks & SD_ITEM_PLANT) ? t->veg_h[3][i] : 0;
    sv.plant_x = t->plant_x > 0 ? t->plant_x : 0; sv.plant_z1 = (uint8_t)(t->plant_z + 1); sv.plant_under = tank_plant_under(t) ? 1 : 0;
    sv.castle_x = t->castle_x > 0 ? t->castle_x : 0; sv.castle_z1 = (uint8_t)(t->castle_z + 1);
    sv.castle_stage = (t->sd_unlocks & SD_ITEM_CASTLE) && t->castle_stage <= CASTLE_STAGES ? t->castle_stage : 0;   /* (0.4.3; none said stays none: the load's starter) */
    if (t->sd_unlocks & SD_ITEM_OCTOPUS) {   /* (0.4.3; none owned: zeros) */
        sv.oc_growth = t->oc_growth; sv.oc_found = t->oc_found; sv.oc_found_paid = t->oc_found_paid; sv.oc_fav = t->oc_fav; sv.oc_owned = 1;
        const float w = tank_octopus_wait_now(t);   /* its next find's wait (audit PE-1): one held up is 0, due again at the load */
        sv.oc_find_wait = w < 0 ? 0u : 1u + (uint32_t)fminf(w, OC_FIND_WAIT_MAX_S);
    }
    sv.coral_x = t->coral_x > 0 ? t->coral_x : 0; sv.coral_z1 = (uint8_t)(t->coral_z + 1); sv.coral_rgb = t->coral_rgb;
    sv.coral_growth = t->coral_growth;
    sv.cluster_x = t->cluster_x > 0 ? t->cluster_x : 0; sv.cluster_z1 = (uint8_t)(t->cluster_z + 1); sv.cluster_scheme = t->cluster_scheme;
    sv.cluster_growth = t->cluster_growth;
    sv.pumpkin_x = t->pumpkin_x > 0 ? t->pumpkin_x : 0; sv.pumpkin_z1 = (uint8_t)(t->pumpkin_z + 1);
    memcpy(sv.decor_rank, t->decor_rank, sizeof sv.decor_rank);
    sv.volcano_rank = t->decor_rank[5];
    sv.volcano_x = t->volcano_x > 0 ? t->volcano_x : 0; sv.volcano_z1 = (uint8_t)(t->volcano_z + 1);
    if (t->sd_unlocks & SD_ITEM_TREE) {               /* the tree (0.4.4; none owned: zeros) */
        sv.tree_x = t->tree_x > 0 ? t->tree_x : 0; sv.tree_z1 = (uint8_t)(t->tree_z + 1); sv.tree_rank = t->decor_rank[6];
        sv.tree_has = (uint8_t)(TREE_OWNED | ((t->sd_shelved & SD_ITEM_TREE) ? TREE_SHELVED : 0) | ((t->sd_locked & SD_ITEM_TREE) ? TREE_LOCKED : 0));
    }
    sv.shrimp_n = (t->sd_unlocks & SD_ITEM_SHRIMP) ? t->shrimp_n : 0; sv.shrimp_food = t->shrimp_food;
    sv.shrimp_cool = t->shrimp_cool > 0 ? t->shrimp_cool : 0; sv.shrimp_eaten = t->shrimp_eaten;
    sv.urchin_x = (t->sd_unlocks & SD_ITEM_URCHIN) && t->urchin_x > 0 ? t->urchin_x : 0;
    sv.urchin_grazed_px = t->urchin_grazed_px > 0 ? t->urchin_grazed_px : 0;
    sv.cr_x = (t->sd_unlocks & SD_ITEM_CRAB) && t->cr_x > 0 ? t->cr_x : 0; sv.cr_variant = t->cr_variant; sv.cr_eaten = t->cr_eaten;
    sv.cr_found = t->cr_found; sv.cr_found_paid = t->cr_found_paid;
    sv.cr_find_wait = 1u + (t->cr_find > 0 ? 0u : (uint32_t)fmaxf(0, t->cr_find_cool));   /* one held up: due again at the next load */
    sv.lay_w = TANK_W; sv.lay_h = TANK_H; sv.lay_fx0 = TANK_FX0; sv.lay_fx1 = TANK_FX1;   /* this board's world (0.3.9.3) */
    sv.lay_cols = ALGAE_COLS; sv.lay_rows = ALGAE_ROWS;
    sv.bg_now = t->bg_now;                            /* the background (0.4.1) */
    if (t->sd_unlocks & SD_ITEM_SEAHORSE) {
        sv.sh_s = t->sh_s > 0 ? (float)t->sh_s : 0; sv.sh_secs = 1u + (uint32_t)(t->sh_s > 0 ? t->sh_s : 0); sv.sh_hitches = t->sh_hitches; sv.sh_trust_passed = t->sh_trust_passed;
        sv.sh_eaten = t->sh_eaten; sv.sh_snack_pay = t->sh_snack_pay; sv.sd_snacks_paid = t->sd_snacks_paid; sv.sh_snack_cool = t->sh_snack_cool > 0 ? t->sh_snack_cool : 0;
    }
    sv.setup_pending = s_setup_pending;
    sv.newborn_p1 = (uint8_t)(s_newborn >= 0 && s_newborn < t->n_fish ? s_newborn + 1 : 0);
    sv.bubble_x = t->bubble_x;
    for (int i = 0; i < t->n_fish; i++) {
        const fish_t *f = &t->fish[i]; fish_save_t *s = &SVF(sv, fish, i);
        if (strcmp(f->name, tank_roster_name(f->preset))) memcpy(SVF(sv, names, i), f->name, FISH_NAME_MAX + 1);
        SVF(sv, body, i) = f->color; SVF(sv, accent, i) = f->accent;      /* the preset's too: harmless, exact */
        SVF(sv, parent_p1, i)[0] = (uint8_t)(f->parent_a + 1); SVF(sv, parent_p1, i)[1] = (uint8_t)(f->parent_b + 1);
        s->preset = (uint8_t)f->preset; s->stage = (uint8_t)f->stage;
        s->size = f->size; s->trust = f->trust; s->bold = f->bold; s->sociable = f->sociable;
        s->bold0 = f->bold0; s->sociable0 = f->sociable0;
        s->hunger = f->hunger; s->energy = f->energy; s->stress = f->stress; s->curiosity = f->curiosity;
        s->age_s = (float)s_age[i]; s->rest_dx = f->rest_dx; s->rest_dy = f->rest_dy;
        s->eaten = f->eaten; s->eaten_player = f->eaten_player; s->ms_bits = f->ms_bits;
        SVF(sv, ms_seen, i) = f->ms_seen;
        SVF(sv, drift_acc, i) = f->drift_acc;
        uint8_t *gs = SVF(sv, genes, i);
        gs[GS_HAS] = 1; gs[GS_SHAPE] = f->shape; gs[GS_FINS] = f->fins; gs[GS_PATTERN] = f->pattern;
        for (int g = 0; g < GENE_N; g++) gs[GS_CARRIED + g] = f->carried[g];
        gs[GS_MUTATED] = f->mutated; gs[GS_FROM_B] = f->from_b; gs[GS_FROM_CARRIED] = f->from_carried;
        SVF(sv, fish_uid, i) = f->uid; SVF(sv, parent_uid, i)[0] = f->parent_uid[0]; SVF(sv, parent_uid, i)[1] = f->parent_uid[1];
        SVF(sv, lived_s1, i) = s_lived[i] < 4e9 ? (uint32_t)s_lived[i] + 1 : 4000000001u; SVF(sv, from_tank, i) = s_from[i]; SVF(sv, story_uid, i) = f->uid; SVF(sv, evo_w, i) = tank_evo_pack(f); s->evo_spare = evo_spare(f, SVF(sv, evo_w, i)); passport_stretch_from(SVF(sv, stretch, i), f);   /* ITS STORY (0.4.2) */
        SVF(sv, fish_print, i) = fish_print(f->preset, f->bold0, f->sociable0);
        if (f->away) sv_bit_set(sv, link_away, i);
        if (f->away && f->born_away) sv_bit_set(sv, link_born_away, i);
    }
    for (int pass = 0, r = t->n_fish; pass < 2; pass++)   /* (R2-L9) the rows no fish uses: those that left. (R3-L13) first the fish that may
                                                       still come back, then those gone for good, each newest first */
        for (int k = 0; r < N_FISH_MAX && k < N_FISH_MAX; k++) {
            if (!s_gone[k].uid || gone_pending(t, s_gone[k].uid) != (pass == 0)) continue;
            SVF(sv, story_uid, r) = s_gone[k].uid; SVF(sv, from_tank, r) = s_gone[k].from;
            SVF(sv, lived_s1, r) = s_gone[k].lived < 4e9 ? (uint32_t)s_gone[k].lived + 1 : 4000000001u; r++;
        }
#ifdef TANK_P4
    sv.p4_magic = SAVE_P4_MAGIC; memcpy(sv.p4_room, s_p4_room, sizeof sv.p4_room);   /* THE FISH TAIL's mark; the room as it was loaded */
#endif
    sv.tank_uid = t->uid;
    bool owes = false;
    {   notice_owed_t o; owed_now(t, &o);                              /* OWED CARDS (0.4.2): what is still to be said, by the slots just written */
        const int nf = t->n_fish < N_FISH_MAX ? t->n_fish : N_FISH_MAX;
        sv.owed_tms = o.tms;
        for (int i = 0; i < nf; i++) if (o.stage >> i & 1) sv_bit_set(sv, owed_stage, i);
        owes = sv.owed_tms || o.stage & ((1u << nf) - 1);
        for (int i = 0; i < nf; i++) { SVF(sv, owed_ms, i) = o.ms[i]; owes = owes || o.ms[i]; }
        if (owes) sv.owed_check = owed_sig(&sv);   /* (nothing owed: all zeros, as an older save) */
    }
    const void *out = &sv; size_t out_n = sizeof sv; uint8_t *joined = NULL;
    if (s_newer && (joined = malloc(SAVE_FIELDS_END + s_newer_n))) {   /* a newer build's tail, as it left it */
        memcpy(joined, &sv, SAVE_FIELDS_END); memcpy(joined + SAVE_FIELDS_END, s_newer, s_newer_n);
        out = joined; out_n = SAVE_FIELDS_END + s_newer_n;
    }                                              /* (no memory for it: the tank is saved, the tail at the next save) */
    bool saved = persist_port_save(out, out_n);
    free(joined);
    if (!saved) {
        if (!s_dirty) { s_dirty = true; s_dirty_since = 0; }
        s_since_save = 0;                         /* retry after SAVE_MIN_GAP_S */
        return false;
    }
    s_since_save = 0; s_dirty = false; s_dirty_since = 0;
    s_owed_flash = owes;                          /* (OWED CARDS: the flash owes cards) */
    gift_settle(t);
    bowl_settle(t);
    return true;
}

void progression_ack_milestones(tank_t *t) {
    bool changed = false;
    for (int i = 0; i < t->n_fish; i++)
        if (t->fish[i].ms_seen != t->fish[i].ms_bits) { t->fish[i].ms_seen = t->fish[i].ms_bits; changed = true; }
    /* the tank's: only the badges the page drew (a page the keeper never flipped to keeps its rings - 0.4.1 audit round 1,
       R-seam-keeper-sees S6), and every bit with no badge at all (the counts) */
    uint32_t seen = t->tank_ms_seen | (t->tank_ms_bits & (render_milestones_tank_shown() | ~render_tank_badge_bits()));
    if (t->tank_ms_seen != seen) { t->tank_ms_seen = seen; changed = true; }
    if (changed) mark_dirty();
}
#ifdef PT_SEAM
/* (0.4.1 audit harness, --selftest-seam: the clocks it checks across the doors) */
float   progression_dbg_starve(int i) { return i >= 0 && i < N_FISH_MAX ? s_starve_s[i] : 0; }
#endif

/* THE PARAGON (0.4.3) */
bool progression_evo_sparkle(const tank_t *t, int idx) {
    if (idx < 0 || idx >= t->n_fish) return false;
    const fish_t *f = &t->fish[idx];
    return f->stage == STAGE_ELDER && !f->evo && !f->away && !tank_evo_ready(f)
        && s_age[idx] >= EVO_AGE - EVO_SPARKLE_S         /* (past EVO_AGE too: waiting for the light or its meal, still sparkling) */
        && f->evo_wait <= EVO_SPARKLE_S;                 /* (DECLINED, 0.4.4, Strato 11-28: no sparkle while it waits, only its last hour) */
}
/* DECLINED (0.4.4, Strato 11-25 / 11-28): none of the three - a random wait of EVO_DECLINE_MIN_S..EVO_DECLINE_MAX_S awake
   seconds, drawn once from the tank's own stream and saved at once with the choice (as KEEP is): a restart, a power cut or a
   load reads the wait back from the paragon word, never draws again */
bool progression_evo_decline(tank_t *t, int idx) {
    if (idx < 0 || idx >= t->n_fish) return false;
    fish_t *f = &t->fish[idx];
    if (!tank_evo_ready(f) || f->away) return false;             /* (as KEEP: only at home, TP-7) */
    if (f->door == DOOR_ASKED || f->door == DOOR_PASSING) return false;   /* (as KEEP: not in the doorway, R2-L2) */
    f->evo_wait = EVO_DECLINE_MIN_S + (double)tank_randf(t, 0, 1) * (EVO_DECLINE_MAX_S - EVO_DECLINE_MIN_S);
    f->evo_declined = f->evo_offer & 0x7fffu;                    /* (DW-2, Strato 11-30: the next three leave these out - tank_evo_roll) */
    f->evo_offer = 0;                                            /* the next offer: a fresh roll of three, none of these */
    mark_dirty(); progression_save(t);
    return true;
}
double progression_evo_wait_s(const tank_t *t, int idx) { return idx >= 0 && idx < t->n_fish ? t->fish[idx].evo_wait : 0; }
bool progression_evo_keep(tank_t *t, int idx, int place) {
    if (idx < 0 || idx >= t->n_fish || place < 0 || place > 2) return false;
    fish_t *f = &t->fish[idx];
    if (!tank_evo_ready(f)) return false;
    if (f->away) return false;                     /* (0.4.3 audit r1, TP-7: kept only at home - next door its host's copy is the one
                                                      that travels; it stays READY with the same three until it is back) */
    if (f->door == DOOR_ASKED || f->door == DOOR_PASSING) return false;   /* (audit r2, R2-L2: the doorway too - its offer
                                                      went with the passport as it was, and that copy is the one a SWAP or GIVE there sends. Not a door_sent left over at
                                                      home, door NONE: the review of 11-23) */
    f->evo = (uint8_t)evo_offer_at(f->evo_offer, place); f->evo_offer = 0;
    mark_dirty(); progression_save(t);                     /* a choice sticks at once, as a purchase (0.4.3 audit r1 SV-3: a cut 1 s after KEEP;
                                                              dirty too: a save refused mid-ERASE still owes it) */
    return true;
}
void progression_evo_shown(tank_t *t, int idx) {
    if (idx < 0 || idx >= t->n_fish) return;
    if (tank_evo_ready(&t->fish[idx]) && !(t->fish[idx].evo_offer & EVO_SHOWN)) { t->fish[idx].evo_offer |= EVO_SHOWN; mark_dirty(); }   /* (never on a fish that has chosen) */
}
