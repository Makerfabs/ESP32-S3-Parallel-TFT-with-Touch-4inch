/* director.c — serial console for staging scenarios (see director.h).
 * RX only through the USB-Serial-JTAG driver; the log keeps its polled
 * (no-driver) write path so an unattended tank never blocks on a host that
 * isn't reading. Called from the tank task, so no locking. */
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <math.h>
#include <ctype.h>
#include "sdkconfig.h"
#include "esp_log.h"
#include "progression.h"
#include "octopus.h"
#include "backgrounds.h"
#include "setup.h"
#include "director.h"
#include "blackbox.h"
#include "i2c_guard.h"
#include "update.h"
#include "wifi_nets.h"
#include "version.h"
#include "esp_ota_ops.h"
const char *net_port_manifest_url(void);
bool net_port_set_manifest_url(const char *url);
#include "touch_port.h"
#include "advanced.h"
#include "battery_port.h"
#include "display_port.h"
#include "board_pins.h"
#include "driver/gpio.h"
#include "brightness.h"
#include "batlog.h"
#include "codec_port.h"
#include "audio_port.h"
#include "imu_port.h"
#include "link_spike.h"
#include "link_dev.h"
#include "update_mode.h"
#ifdef CONFIG_POCKET_TANK_RADIO_HOSTED
#include "radio_hosted.h"
#endif
#include "audio.h"
#include "notice.h"
#include "esp_timer.h"
#include "esp_attr.h"
#include "esp_system.h"
#include "nvs.h"
#include "collection.h"
#include "shelf.h"
#include "render.h"
#include "esp_random.h"
#include "gift.h"
#ifdef TANK_P4
#include "backlight_map.h"   /* `bldty` (0.4.4) */
#endif
/* the console's wire: the USB serial port on the S3 boards; UART0 (the CH343
 * bridge) on the P4 home tank, whose native USB is not wired to a port
 * (CONFIG_POCKET_TANK_CONSOLE_UART, 2026-10-12). CON_OK = there is one. */
#if CONFIG_POCKET_TANK_CONSOLE_UART
#include "driver/uart.h"
#define CON_OK 1
static bool con_install(void) { return uart_driver_install(UART_NUM_0, 1024, 0, 0, NULL, 0) == ESP_OK; }
__attribute__((unused)) static int con_write(const uint8_t *p, int n, int wait_ms) { (void)wait_ms; return uart_write_bytes(UART_NUM_0, p, n); }
static int  con_read(uint8_t *p, int n) { return uart_read_bytes(UART_NUM_0, p, n, 0); }
#elif CONFIG_SOC_USB_SERIAL_JTAG_SUPPORTED
#include "driver/usb_serial_jtag.h"
#define CON_OK 1
static bool con_install(void) { usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT(); return usb_serial_jtag_driver_install(&cfg) == ESP_OK; }
__attribute__((unused)) static int con_write(const uint8_t *p, int n, int wait_ms) { return usb_serial_jtag_write_bytes(p, n, pdMS_TO_TICKS(wait_ms)); }
static int  con_read(uint8_t *p, int n) { return usb_serial_jtag_read_bytes(p, n, 0); }
#else
#define CON_OK 0
#endif
/* (0.4.4) IMPROV, the install pages' Wi-Fi handshake: not on the big screens' radio images. Their install page never asks
   (make_crew_big.py: new_install_improv_wait_time 0 - ESP Web Tools then opens no Improv client at all), Wi-Fi is set up
   on the tank (SETTINGS > UPDATES > WI-FI), and provisioning mode only held a new install's first boot on a dark glass
   for 8 s waiting for a page that never asks. The console (`wifi set` included) is unchanged; con_write is marked unused
   above because only Improv writes to it. */
#ifdef CONFIG_POCKET_TANK_RADIO_HOSTED
#define DIR_IMPROV 0
#else
#define DIR_IMPROV 1
#endif

static const char *TAG = "director";
static void *pk_alloc(size_t n) { return heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }   /* (pkcheck's scratch frame) */
static void pk_free(void *p) { heap_caps_free(p); }

/* the real tank's save, parked while a staged tank (fresh / stages) lives in
 * its place: NVS blob "bk" beside progression's "save" in namespace "tank".
 * The staged tank autosaves over "save" like any other; `restore` copies "bk"
 * back and reboots progression from it. */
static bool nvs_copy(const char *from, const char *to) {
    nvs_handle_t h; if (nvs_open("tank", NVS_READWRITE, &h) != ESP_OK) return false;
    size_t len = 0; bool ok = false;
    if (nvs_get_blob(h, from, NULL, &len) == ESP_OK && len > 0) {
        void *buf = malloc(len);
        if (buf && nvs_get_blob(h, from, buf, &len) == ESP_OK &&
            nvs_set_blob(h, to, buf, len) == ESP_OK && nvs_commit(h) == ESP_OK) ok = true;
        free(buf);
    }
    nvs_close(h); return ok;
}
static bool nvs_has(const char *key) {
    nvs_handle_t h; if (nvs_open("tank", NVS_READONLY, &h) != ESP_OK) return false;
    size_t len = 0; bool ok = nvs_get_blob(h, key, NULL, &len) == ESP_OK && len > 0;
    nvs_close(h); return ok;
}
static void nvs_drop(const char *key) {
    nvs_handle_t h; esp_err_t e = nvs_open("tank", NVS_READWRITE, &h);
    if (e == ESP_OK) { e = nvs_erase_key(h, key); if (e == ESP_OK) e = nvs_commit(h); nvs_close(h); }
    if (e != ESP_OK) ESP_LOGW(TAG, "drop %s failed: %s", key, esp_err_to_name(e));
    else if (nvs_has(key)) ESP_LOGW(TAG, "drop %s: still there after the erase", key);
}
/* the tank's own BOOKS beside its save (0.4): the visitor collection, the KIN book, the gift notes - blobs of their
 * own, so a stash of the save alone left them live and a staged tank's visitors, kin and gifts landed in the real
 * tank's books (2026-11-02, the travel tests). `stash` parks them with the save, `restore` brings them back;
 * `books park` parks them alone (for a stash made before this build) and `books back` returns them. */
static const char *const BOOK_KEY[3] = { COLL_NVS_KEY, KIN_NVS_KEY, GIFT_NVS_KEY };
static const char *const BOOK_BK[3] = { "bkvis", "bkkin", "bkgft" };
static void nvs_quiet_erase(const char *key) {
    nvs_handle_t h; if (nvs_open("tank", NVS_READWRITE, &h) != ESP_OK) return;
    if (nvs_erase_key(h, key) == ESP_OK) nvs_commit(h);
    nvs_close(h);
}
static bool books_parked(void) {
    nvs_handle_t h; uint8_t v = 0;
    if (nvs_open("tank", NVS_READONLY, &h) == ESP_OK) { if (nvs_get_u8(h, "bkbooks", &v) != ESP_OK) v = 0; nvs_close(h); }
    return v != 0;
}
static void books_mark(bool on) {
    nvs_handle_t h; if (nvs_open("tank", NVS_READWRITE, &h) != ESP_OK) return;
    if (on) nvs_set_u8(h, "bkbooks", 1); else nvs_erase_key(h, "bkbooks");
    nvs_commit(h); nvs_close(h);
}
static bool books_park(tank_t *t) {
    if (books_parked()) { ESP_LOGI(TAG, "books: already parked"); return true; }
    collection_flush();                          /* (the time here counted since the last save) */
    for (int k = 0; k < 3; k++) if (nvs_has(BOOK_KEY[k]) && !nvs_copy(BOOK_KEY[k], BOOK_BK[k])) { ESP_LOGW(TAG, "books: parking %s FAILED - nothing moved", BOOK_KEY[k]); return false; }
    for (int k = 0; k < 3; k++) nvs_quiet_erase(BOOK_KEY[k]);
    books_mark(true);
    uint32_t id = shelf_now()->id;               /* the visitor book (pages 2..10, a slot in storage): parked by its owner's top bit */
    int nb = id ? shelf_book_rekey(id, id | SHELF_BOOK_PARKED) : 0;
    collection_load(); gift_load(gift_of(t));   /* the staged tank starts with empty books */
    ESP_LOGI(TAG, "books parked: visitors %s, kin %s, gifts %s, visitor book %s (restore / books back brings them back)",
             nvs_has(BOOK_BK[0]) ? "yes" : "none", nvs_has(BOOK_BK[1]) ? "yes" : "none", nvs_has(BOOK_BK[2]) ? "yes" : "none", nb ? "yes" : "none");
    return true;
}
static bool books_back(void) {                    /* (before the save they belong with is booted: its gift notes settle against it) */
    if (!books_parked()) return false;
    for (int k = 0; k < 3; k++) {
        if (nvs_has(BOOK_BK[k])) { if (!nvs_copy(BOOK_BK[k], BOOK_KEY[k])) { ESP_LOGW(TAG, "books: %s back FAILED - left parked", BOOK_KEY[k]); return false; } }
        else nvs_quiet_erase(BOOK_KEY[k]);
    }
    for (int k = 0; k < 3; k++) nvs_quiet_erase(BOOK_BK[k]);
    books_mark(false);
    uint32_t id = shelf_now()->id;               /* the staged tank's visitor book (a coll fill) goes; the real one comes back */
    if (id) { shelf_book_forget(id); shelf_book_rekey(id | SHELF_BOOK_PARKED, id); }
    ESP_LOGI(TAG, "books back: the real tank's visitors, kin, gift notes and visitor book");
    return true;
}
static bool stash(tank_t *t) {
    progression_save(t);
    bool ok = nvs_copy("save", "bk");
    ESP_LOGI(TAG, "%s", ok ? "real tank stashed (restore brings it back)" : "STASH FAILED - not touching the tank");
    if (ok) books_park(t);
    return ok;
}
/* a staged tank replaces the live one: park the real save first unless a
 * stash is already parked (a second staging must not overwrite it) */
int64_t director_finger_until_us; float director_finger_x, director_finger_y; bool director_notice_hold;   /* (the `finger` command: touch_port_ft3168.c reads it) */
/* a STAGED tank's fish are named TEST1.. so none can be mistaken for a fish of the parked real tank (11-22: a staged SOL on the
   board whose real tank holds a sol) */
static void stage_names(tank_t *t) {
    for (int i = 0; i < t->n_fish; i++) { char nm[FISH_NAME_MAX + 1]; snprintf(nm, sizeof nm, "TEST%u", (unsigned)(i + 1) % 100u); tank_set_name(t, i, nm); }
}
static bool stage_guard(tank_t *t) {
    if (nvs_has("bk")) { ESP_LOGI(TAG, "stash already parked; staging over the current tank"); return true; }
    return stash(t);
}
/* a courtship / arrival scene needs room under the cap: the newest fish steps
 * out of the STAGED tank (the parked one keeps it) */
static void make_room(tank_t *t) {
    if (progression_fish_held(t) < POP_CAP) return;   /* (a place held for a gift or a fry next door counts: THE CAP) */
    t->n_fish--;
    ESP_LOGI(TAG, "tank at the cap: %s steps out for the scene (the parked tank keeps it)", t->fish[t->n_fish].name);
}
static const float STAGE_AGE[4] = { 0, STAGE_JUV_AGE + 60, STAGE_ADULT_AGE + 60, STAGE_ELDER_AGE + 60 };
static int stage_of(const char *s) {
    for (int i = 0; i < 4; i++) if (!strcasecmp(s, STAGE_NAMES[i])) return i;
    if (!strcasecmp(s, "juvenile")) return STAGE_JUV;
    return -1;
}
static bool s_ok;
static char s_line[96];
static int  s_len;

static int find_fish(const tank_t *t, const char *s) {
    if (!s) return -1;
    if (isdigit((unsigned char)s[0])) { int i = atoi(s); return i >= 0 && i < t->n_fish ? i : -1; }
    for (int i = 0; i < t->n_fish; i++)
        if (!strcasecmp(t->fish[i].name, s)) return i;
    return -1;
}

static float *drive_of(fish_t *f, const char *s) {
    if (!strcmp(s, "hunger"))    return &f->hunger;
    if (!strcmp(s, "energy"))    return &f->energy;
    if (!strcmp(s, "stress"))    return &f->stress;
    if (!strcmp(s, "curiosity")) return &f->curiosity;
    if (!strcmp(s, "trust"))     return &f->trust;
    return NULL;
}

static void clear_pellets(tank_t *t) {
    for (int i = 0; i < MAX_FOOD; i++) t->food[i].alive = false;
}

/* ids (0.4): who everyone is - the tank's ID; each fish's ID, its parents by
   ID (and by name when they live here: "gone" = sold, or another tank's;
   "-" = a founder), and its genes - shown / carried, a mutation (internal: a
   debug print, never on a card - the tank link's ask) */
static const char *parent_name(const tank_t *t, uint32_t uid) {
    if (!uid) return "-";
    for (int i = 0; i < t->n_fish; i++) if (t->fish[i].uid == uid) return t->fish[i].name;
    return "gone";
}
static void show_ids(const tank_t *t) {
    ESP_LOGI(TAG, "tank %08lx | %d fish", (unsigned long)t->uid, t->n_fish);
    for (int i = 0; i < t->n_fish; i++) {
        const fish_t *f = &t->fish[i];
        ESP_LOGI(TAG, "%d %-7s %08lx | parents %08lx (%s) %08lx (%s)", i, f->name, (unsigned long)f->uid,
                 (unsigned long)f->parent_uid[0], parent_name(t, f->parent_uid[0]), (unsigned long)f->parent_uid[1], parent_name(t, f->parent_uid[1]));
        ESP_LOGI(TAG, "  shows %s / %s / %s, body %d markings %d | carries %s / %s / %s, body %d markings %d%s%s",
                 SHAPE_NAMES[f->shape % SHAPE_N], FINS_NAMES[f->fins % FINS_N], PATTERN_NAMES[f->pattern % PATTERN_N],
                 tank_gene(f, GENE_BODY), tank_gene(f, GENE_ACCENT),
                 SHAPE_NAMES[f->carried[GENE_SHAPE] % SHAPE_N], FINS_NAMES[f->carried[GENE_FINS] % FINS_N], PATTERN_NAMES[f->carried[GENE_PATTERN] % PATTERN_N],
                 f->carried[GENE_BODY], f->carried[GENE_ACCENT],
                 f->mutated ? " | MUTATION: " : "", f->mutated ? GENE_NAMES[(f->mutated - 1) % GENE_N] : "");
    }
}
static void show_state(const tank_t *t) {
    for (int i = 0; i < t->n_fish; i++) {
        const fish_t *f = &t->fish[i];
        ESP_LOGI(TAG, "%d %-6s %-5s age %.1fh size %.2f hunger %.1f energy %.1f stress %.1f curiosity %.1f trust %.1f social %.3f (born %.2f) bold %.3f (born %.2f) ms %03x  %s at %.0f,%.0f",
                 i, f->name, STAGE_NAMES[f->stage], progression_age_s(t, i) / 3600.0f, f->size,
                 f->hunger, f->energy, f->stress, f->curiosity, f->trust, f->sociable, f->sociable0, f->bold, f->bold0, (unsigned)f->ms_bits,
                 GOAL_NAMES[f->goal.id], f->x, f->y);
        if (f->evo || f->evo_offer)                  /* THE PARAGON (0.4.3): what it wears, or the three it is offered */
            ESP_LOGI(TAG, "%d %-6s paragon: %s%s | offered %s / %s / %s%s", i, f->name, f->evo ? "wears " : "not evolved", f->evo ? tank_evo_name(f->evo) : "",
                     tank_evo_name(evo_offer_at(f->evo_offer, 0)), tank_evo_name(evo_offer_at(f->evo_offer, 1)), tank_evo_name(evo_offer_at(f->evo_offer, 2)),
                     f->evo_offer & EVO_SHOWN ? " (shown)" : "");
    }
    int pellets = 0, cells = 0;
    for (int i = 0; i < MAX_FOOD; i++) pellets += t->food[i].alive;
    for (int i = 0; i < ALGAE_CELLS; i++) cells += t->algae[i] > 0;
    ESP_LOGI(TAG, "pellets %d | trickle %s | ravenous %d | %s%s idle %.0fs | veg %.2f %.2f %.2f | algae cells %d/%d | courting %s%s%s%s | arrival %s",
             pellets, t->trickle_off ? "OFF" : t->autofeed_off ? "off (AUTO FEED off)" : "on", (int)t->ravenous,
             t->night ? "night" : "day", t->light_override ? " (manual)" : t->orient_lock ? " (rotation locked)" : "",
             t->idle_s,
             t->veg_growth[0], t->veg_growth[1], t->veg_growth[2], cells, ALGAE_CELLS,
             t->courting ? t->fish[t->court_a].name : "no", t->courting ? "+" : "",
             t->courting ? t->fish[t->court_b].name : "", t->spawning ? " (SPAWNING)" : t->court_active > 0 ? " (circling)" : "",
             progression_arrival_pending() ? "staged" : "-");
    /* (what is owned: every SD_ITEMS row - 0.4.4, the volcano, the crab, the octopus and the pumpkin were missing and misled a checklist) */
    ESP_LOGI(TAG, "sand dollars %d (earned %d) | shop:%s%s%s%s%s%s%s%s%s%s%s%s%s%s | colonies %d | %.0f cm trimmed",
             (int)t->sd_balance, (int)t->sd_earned, t->sd_unlocks & SD_ITEM_PLANT ? " plant" : "", t->sd_unlocks & SD_ITEM_SNAIL ? " snail" : "",
             t->sd_unlocks & SD_ITEM_CASTLE ? " castle" : "", t->sd_unlocks & SD_ITEM_CORAL ? " coral" : "", t->sd_unlocks & SD_ITEM_CLUSTER ? " cluster" : "",
             t->sd_unlocks & SD_ITEM_SHRIMP ? " shrimp" : "", t->sd_unlocks & SD_ITEM_URCHIN ? " urchin" : "", t->sd_unlocks & SD_ITEM_SEAHORSE ? " seahorse" : "",
             t->sd_unlocks & SD_ITEM_PUMPKIN ? " pumpkin" : "", t->sd_unlocks & SD_ITEM_VOLCANO ? " volcano" : "", t->sd_unlocks & SD_ITEM_CRAB ? " crab" : "",
             t->sd_unlocks & SD_ITEM_OCTOPUS ? " octopus" : "", t->sd_unlocks & SD_ITEM_TREE ? " tree" : "", (t->sd_unlocks & SD_ITEM_ALL_BITS) ? "" : " -", (int)t->algae_colonies, t->trim_px / PX_PER_CM);
    if (t->sd_shelved)                                  /* the decoration shelf (0.3.9): owned, out of the water, growing on; the critters resting (0.4.2) */
        ESP_LOGI(TAG, "on the shelf:%s%s%s%s%s%s%s%s%s%s%s%s%s", t->sd_shelved & SD_ITEM_PLANT ? " plant" : "", t->sd_shelved & SD_ITEM_CASTLE ? " castle" : "",
                 t->sd_shelved & SD_ITEM_CORAL ? " coral" : "", t->sd_shelved & SD_ITEM_CLUSTER ? " cluster" : "", t->sd_shelved & SD_ITEM_PUMPKIN ? " pumpkin" : "",
                 t->sd_shelved & SD_ITEM_VOLCANO ? " volcano" : "", t->sd_shelved & SD_ITEM_SNAIL ? " snail" : "", t->sd_shelved & SD_ITEM_SHRIMP ? " shrimp" : "",
                 t->sd_shelved & SD_ITEM_URCHIN ? " urchin" : "", t->sd_shelved & SD_ITEM_SEAHORSE ? " seahorse" : "", t->sd_shelved & SD_ITEM_CRAB ? " crab" : "",
                 t->sd_shelved & SD_ITEM_OCTOPUS ? " octopus" : "", t->sd_shelved & SD_ITEM_TREE ? " tree" : "");
    if (t->sd_locked)                                   /* LOCKED pieces (0.3.9): a held finger passes them by */
        ESP_LOGI(TAG, "locked in place:%s%s%s%s%s%s%s", t->sd_locked & SD_ITEM_PLANT ? " plant" : "", t->sd_locked & SD_ITEM_CASTLE ? " castle" : "",
                 t->sd_locked & SD_ITEM_CORAL ? " coral" : "", t->sd_locked & SD_ITEM_CLUSTER ? " cluster" : "", t->sd_locked & SD_ITEM_PUMPKIN ? " pumpkin" : "",
                 t->sd_locked & SD_ITEM_VOLCANO ? " volcano" : "", t->sd_locked & SD_ITEM_TREE ? " tree" : "");
    if (tank_crit_in(t, SD_ITEM_URCHIN))                 /* where it is, what it is after */
        ESP_LOGI(TAG, "urchin at x %.0f | %s | appetite %.3f | %.0f cm grazed so far (keeps the grass over %.2f)", t->urchin_x,
                 tank_urchin_chewing(t) ? "chewing" : t->urchin_frond >= 0 ? "off to the tall grass" : t->urchin_rest > 0 ? "resting" : "ambling",
                 t->urchin_appetite, t->urchin_grazed_px / PX_PER_CM, (double)URCHIN_KEEP);
    if (tank_crit_in(t, SD_ITEM_SEAHORSE))               /* where it is, what it is doing, its tally */
        ESP_LOGI(TAG, "seahorse at %.0f,%.0f | %s | %.2f days with you, %d hitches, +%.2f trust passed on | %d pellets snapped (%d paid; next pays in %.0f s)", t->sh_x, t->sh_y,
                 t->sh_hitched ? "on the finger" : t->sh_mode == SH_HITCH ? "swimming to the finger" : t->sh_mode == SH_PERCH ? tank_seahorse_holding(t) : "adrift",
                 tank_seahorse_days(t), (int)t->sh_hitches, t->sh_trust_passed, (int)t->sh_eaten, (int)t->sd_snacks_paid, t->sh_snack_cool > 0 ? t->sh_snack_cool : 0);
    if (tank_crit_in(t, SD_ITEM_SNAIL)) {                /* where it is, what it is after */
        int c = t->snail_cell, cells = 0; for (int i = 0; i < ALGAE_CELLS; i++) cells += t->algae[i] > 0;
        ESP_LOGI(TAG, "snail at %.0f,%.0f heading %.0f deg | %s cell %d at %d,%d (film %d) | %d cells on the glass | %d grazed so far", t->snail_x, t->snail_y,
                 t->snail_heading * 57.3f, c >= 0 ? "after" : "no target,", c, c >= 0 ? (c % ALGAE_COLS) * ALGAE_CELL + 8 : -1,
                 c >= 0 ? (c / ALGAE_COLS) * ALGAE_CELL + 8 : -1, c >= 0 ? t->algae[c] : 0, cells, (int)t->snail_grazed);
    }
    for (int b = 0; b < tank_veg_beds(t); b++) {   /* per-frond heights: which blades a sweep left standing */
        char row[VEG_FRONDS_MAX * 5 + 1]; int len = 0, n; float x0, f0, f1;
        tank_veg_bed(t, b, &x0, NULL, NULL, &n);
        tank_veg_frond(t, b, 0, &f0); tank_veg_frond(t, b, 1, &f1);     /* the pitch: 12, the sword plant's 14 */
        for (int i = 0; i < n && len < (int)sizeof row - 5; i++) len += snprintf(row + len, sizeof row - len, " %.2f", t->veg_h[b][i]);
        ESP_LOGI(TAG, "bed %d %s (x from %.0f, pitch %.0f):%s", b, b == 3 ? "leaves" : "fronds", x0 + 6, f1 - f0, row);
    }
    if (t->sd_unlocks & SD_ITEM_PLANT)
        ESP_LOGI(TAG, "plant placed: centre x %.0f (%s), depth %s", tank_decor_x(t, 0), t->plant_x > 0 ? "the keeper's" : "the default",
                 tank_plant_under(t) ? "BEHIND THE SEAGRASS (0.4.1)" : "IN FRONT OF THE SEAGRASS");
    if (t->sd_unlocks & SD_ITEM_CASTLE)
        ESP_LOGI(TAG, "castle stage %d of %d, placed: centre x %.0f (%s), %s", tank_castle_stage(t), CASTLE_STAGES, tank_decor_x(t, 2), t->castle_x > 0 ? "the keeper's" : "the default",
                 t->castle_z == DECOR_Z_BACK ? "BEHIND the grass" : "IN FRONT of the grass (the fish swim through)");
    if (t->sd_unlocks & SD_ITEM_CORAL)
        ESP_LOGI(TAG, "coral placed: centre x %.0f (%s), %s, colour %06x, growth %.2f of %.2f (%s)", tank_decor_x(t, 3), t->coral_x > 0 ? "the keeper's" : "the default",
                 t->coral_z == DECOR_Z_BACK ? "BEHIND" : t->coral_z == DECOR_Z_FRONT ? "IN FRONT" : "AMONG the grass", (unsigned)tank_coral_rgb(t),
                 tank_coral_growth(t), CORAL_FULL, tank_coral_growth(t) >= CORAL_FULL ? "the crown is out" : tank_coral_growth(t) >= 1 ? "the fan is complete, the crown coming" : "growing");
    if (t->sd_unlocks & SD_ITEM_CLUSTER)
        ESP_LOGI(TAG, "reef cluster placed: centre x %.0f (%s), %s, look %s, growth %.2f of %.0f (%s)", tank_decor_x(t, 4), t->cluster_x > 0 ? "the keeper's" : "the default",
                 t->cluster_z == DECOR_Z_BACK ? "BEHIND" : t->cluster_z == DECOR_Z_FRONT ? "IN FRONT" : "AMONG the grass", CLUSTER_SCHEMES[tank_cluster_scheme(t)].name,
                 tank_cluster_growth(t), CLUSTER_FULL, tank_cluster_growth(t) >= CLUSTER_FULL ? "in full bloom" : tank_cluster_growth(t) >= 1 ? "full size, blooming" : "filling out");
    ESP_LOGI(TAG, "nursery bed %d (a bed >= %.2f) | parked real tank: %s", tank_nursery_bed(t), (double)VEG_NURSERY,
             nvs_has("bk") ? "YES (restore)" : "no (this IS the real tank)");
    float bf; bool chg;
    if (battery_port_read(&bf, &chg)) {
        int st = battery_port_state();
        ESP_LOGI(TAG, "battery %.0f%% %s, VBAT %d mV | brightness %d/255 (level %d%%)", bf * 100,
                 st == BAT_CHARGING ? "charging" : st == BAT_FULL ? "on the cable, full" : st == BAT_PLUGGED ? "on the cable, not charging" : "on battery",
                 battery_port_vbat_mv(), display_port_brightness(), brightness_level());
    }
    device_battery_log();
#ifdef CONFIG_POCKET_TANK_RADIO_HOSTED
    radio_hosted_report();                              /* the big screens' radio chip as last seen (NVS; the help page's tank check sends `state`) */
#endif
}

static void help(void) {   /* the list lives on the computer since 0.4.2 (the app's room): tools/director_help.txt */
    ESP_LOGI(TAG, "help: the command list is in tools/director_help.txt - run tools/director.py help");
}

/* `wifi set ssid=<name> pass=<secret>`: the raw line, since a name or a
 * passphrase may hold spaces (everything after "pass=" is the passphrase).
 * 0.4.2: it ADDS (up to three are kept, common/wifi_nets.h; a name already
 * saved takes the new passphrase; a fourth takes the place of the one used
 * longest ago - the port's log line names it) */
static void wifi_set_raw(const char *args) {
    const char *sp = strstr(args, "ssid="), *pp = strstr(args, " pass=");
    if (!sp) { ESP_LOGW(TAG, "wifi set ssid=<name> pass=<secret> (pass= may be left out for an open network)"); return; }
    char ssid[NET_SSID_MAX + 1] = "", pass[NET_PASS_MAX + 1] = "", gone[NET_SSID_MAX + 1] = "";
    const char *s0 = sp + 5, *s1 = pp && pp > s0 ? pp : s0 + strlen(s0);
    wifi_name_arg(ssid, s0, (int)(s1 - s0));                 /* the spaces round the name go (as `wifi forget` reads it), the ones inside stay */
    if (pp) snprintf(pass, sizeof pass, "%s", pp + 6);
    if (!ssid[0]) { ESP_LOGW(TAG, "wifi set: empty name"); return; }
    const bool full = net_port_creds_replaces(ssid, gone);   /* three saved and this is a fourth: said here too */
    if (net_port_creds_set(ssid, pass) && full) ESP_LOGW(TAG, "wifi set: three were saved - %s REPLACED %s (the one used longest ago)", ssid, gone);
}
#if DIR_IMPROV
static void imp_dump(void);
#endif
/* rpasstest's pin (0.4, #help "Shrimp shadows?"): the school held swaying across the crab's spot at a depth, every frame (-1: off) */
static int s_rp_pin = -1, s_rp_pdep = 0; static float s_rp_ph;
static void rp_pin(tank_t *t) {
    if (s_rp_pin < 0 || !t || !tank_crit_in(t, SD_ITEM_SHRIMP) || t->cr_x < 0) return;
    s_rp_ph += 0.035f;
    const float sx = t->cr_x + 26.0f * sinf(s_rp_ph), dir = cosf(s_rp_ph), feet = CR_FLOOR_Y - t->cr_y;
    t->shr_gdepth = t->shr_gdepth_want = (uint8_t)s_rp_pin; t->shr_pdepth = t->shr_pdepth_want = (uint8_t)s_rp_pdep;
    for (int k = 0; k < t->shrimp_n; k++) {
        shrimp_t *q = &t->shrimp[k];
        q->x = sx + (k % 5 - 2) * 9.0f; q->y = feet - 10.0f + (k / 5) * 8.0f - 4.0f + 2.0f * sinf(s_rp_ph * 3 + k);
        q->vx = q->vy = 0; q->dart = 0; q->pecking = 0; q->facing = dir >= 0 ? 1 : -1;
    }
}
static void run(tank_t *t, char *line) {
    if (!strncmp(line, "wifi set ", 9)) { wifi_set_raw(line + 9); return; }
    if (!strncmp(line, "wifi forget", 11) && (!line[11] || line[11] == ' ')) {
        /* `wifi forget <name>` / `wifi forget ssid=<name>`: that one (the raw line: a name may hold spaces);
           `wifi forget all`: every one. No name is NOT "all" (review: a line of trailing spaces forgot everything) -
           a network that is itself named "all" is forgotten with ssid=all */
        char name[NET_SSID_MAX + 1]; const char *p = line + 11; while (*p == ' ') p++;
        const bool by_key = !strncmp(p, "ssid=", 5);
        if (by_key) p += 5;
        wifi_name_arg(name, p, (int)strlen(p));
        if (!name[0]) ESP_LOGW(TAG, "wifi forget <name> (one; wifi lists them) | wifi forget all (every saved network)");
        else if (!by_key && !strcmp(name, "all")) net_port_creds_forget();
        else if (!net_port_creds_forget_one(name)) ESP_LOGW(TAG, "wifi forget: no saved network is named %s (wifi lists them; wifi forget all forgets every one)", name);
        return;
    }
#if DIR_IMPROV
    if (!strcmp(line, "improv")) { imp_dump(); return; }     /* the handshake's flight recorder */
#endif
    if (!strncmp(line, "ota tap ", 8)) {                     /* update mode, hands-free: a tap at (x, y) in tank coordinates */
        float x = 0, y = 0;
        if (sscanf(line + 8, "%f %f", &x, &y) == 2 && update_active()) {
            int h = update_hit(x, y);
            update_touch(x, y, true); update_touch(x, y, false);
            ESP_LOGI(TAG, "ota tap %.0f,%.0f -> %s (page %d now)", x, y, update_hit_name(h), update_page());
        } else ESP_LOGW(TAG, "ota tap <x> <y> (update mode only)");
        return;
    }
    if (!strncmp(line, "ota url ", 8)) {                     /* the manifest to check (the test channel); "default" = the release channel */
        const char *u = line + 8; while (*u == ' ') u++;
        bool ok = net_port_set_manifest_url(strcmp(u, "default") ? u : NULL);
        ESP_LOGI(TAG, "ota url %s: %s", ok ? "set" : "NOT set", net_port_manifest_url());
        return;
    }
    char *argv[8]; int argc = 0;                             /* (8 since 0.4.2: `wheel hold <ms> reach <px> slop <px>` is 7) */
    for (char *tok = strtok(line, " \t"); tok && argc < 8; tok = strtok(NULL, " \t")) argv[argc++] = tok;
    if (!argc) return;
    for (char *p = argv[0]; *p; p++) *p = (char)tolower((unsigned char)*p);
    const char *c = argv[0];
    if (!t && strcmp(c, "wifi") && strcmp(c, "ota") && strcmp(c, "help")) {   /* update mode: no tank to command */
        ESP_LOGW(TAG, "update mode: only wifi / ota / help (ota tap <x> <y>, ota page)"); return; }
    if (!strcmp(c, "help")) help();
    else if (!strcmp(c, "state")) show_state(t);
    else if (!strcmp(c, "ids")) show_ids(t);
    else if (!strcmp(c, "wifi")) {                            /* the saved networks, in the order they are tried (docs/OTA.md; three since 0.4.2) */
        const wifi_nets_t *w = net_port_nets();
        if (!w->n) ESP_LOGI(TAG, "no network saved (wifi set ssid=<name> pass=<secret>, or the wizard on the glass)");
        else ESP_LOGI(TAG, "networks: %d of %d saved, in the order they are tried (wifi set adds | wifi forget <name> | wifi forget all)", w->n, WIFI_NETS_MAX);
        for (int i = 0; i < w->n; i++) {
            char ch[24] = ""; if (w->net[i].chan) snprintf(ch, sizeof ch, ", channel %d", w->net[i].chan);
            ESP_LOGI(TAG, "  %d %s (%s%s%s)", i + 1, w->net[i].ssid, w->net[i].pass[0] ? "with a password" : "open",
                     !w->net[i].joined ? ", never joined" : i == 0 ? ", last used" : ", used before", ch);
        }
    } else if (!strcmp(c, "minnows") || !strcmp(c, "piranha")) {   /* THE MINNOWS / THE PIRANHA TANK on the glass (0.4.2): main.c device_xt_cmd */
        device_xt_cmd(argc, argv);
    } else if (!strcmp(c, "shelf")) {                         /* shelf: as BOOT twice; shelf list|new|swap|pause|dormant|name|remove: stage MY TANKS (b-roll) */
        if (argc < 2) device_shelf_toggle(); else device_shelf_cmd(argc - 1, argv + 1);
    } else if (!strcmp(c, "depth")) {                        /* SWIM DEPTH (0.3.9.4): `depth` the fish's; `depth <i> front|behind|through [bed]` sets
                                                                 one now (staging: no clear-of-the-grass wait), `bed` puts it in the first bed's middle */
        static const char *DN[3] = { "front", "behind", "through" };
        if (!t) return;
        if (argc >= 3) {
            int i = argv[1][0] == 'v' ? N_FISH_MAX + atoi(argv[1] + 1) : atoi(argv[1]);   /* (v<k>: visitor k, 0.4) */
            int d = !strcmp(argv[2], "behind") ? FISH_DEPTH_BEHIND : !strcmp(argv[2], "through") ? FISH_DEPTH_THROUGH : FISH_DEPTH_FRONT;
            if ((i >= 0 && i < t->n_fish) || (i >= N_FISH_MAX && i < N_FISH_SLOTS && t->vis_used[i - N_FISH_MAX])) {
                fish_t *f = &t->fish[i]; f->gdepth = f->gdepth_want = f->gdepth_rest = (uint8_t)d;
                if (argc >= 4 && !strcmp(argv[3], "bed")) {
                    float x0, x1, top; int n; tank_veg_bed(t, 0, &x0, &x1, &top, &n);
                    f->x = (x0 + x1) / 2; f->y = top + (TANK_BOT - 16 - top) * 0.45f; f->speed = f->target_speed = 0;
                }
            }
        }
        for (int i = 0; i < t->n_fish; i++) ESP_LOGI(TAG, "depth: %d %s grass %s (wants %s), pieces %s (wants %s) at %.0f,%.0f", i, t->fish[i].name, DN[t->fish[i].gdepth % 3],
                                                     t->fish[i].gdepth_want < 3 ? DN[t->fish[i].gdepth_want] : "-", DN[t->fish[i].pdepth % 3],
                                                     t->fish[i].pdepth_want < 3 ? DN[t->fish[i].pdepth_want] : "-", t->fish[i].x, t->fish[i].y);
        for (int k = 0; k < N_VISIT_MAX; k++) if (t->vis_used[k]) { const fish_t *f = &t->fish[N_FISH_MAX + k];   /* visitors (0.4): v<k> */
            ESP_LOGI(TAG, "depth: v%d %s (visiting) grass %s (wants %s), pieces %s (wants %s) at %.0f,%.0f", k, f->name, DN[f->gdepth % 3],
                     f->gdepth_want < 3 ? DN[f->gdepth_want] : "-", DN[f->pdepth % 3], f->pdepth_want < 3 ? DN[f->pdepth_want] : "-", f->x, f->y); }
        ESP_LOGI(TAG, "depth: shrimp %s / %s, seahorse %s, crab %s, snail %s, urchin %s (against the grass; the shrimp's second: the pieces)",
                 DN[t->shr_gdepth % 3], DN[t->shr_pdepth % 3], DN[t->sh_gdepth % 3], DN[t->cr_gdepth % 3], DN[t->snail_gdepth % 3], DN[t->urchin_gdepth % 3]);
        if (argc >= 3 && !strcmp(argv[1], "critters")) {      /* `depth critters front|behind|through`: every critter now (staging) */
            uint8_t d = !strcmp(argv[2], "behind") ? FISH_DEPTH_BEHIND : !strcmp(argv[2], "through") ? FISH_DEPTH_THROUGH : FISH_DEPTH_FRONT;
            t->shr_gdepth = t->shr_gdepth_want = t->sh_gdepth = t->sh_gdepth_want = d;
            t->cr_gdepth = t->cr_gdepth_want = t->snail_gdepth = t->snail_gdepth_want = t->urchin_gdepth = t->urchin_gdepth_want = d;
            ESP_LOGI(TAG, "depth: every critter %s the grass", argv[2]);
        }
    } else if (!strcmp(c, "pkcheck")) {                      /* pkcheck [item]: does the grass loop hold grass over a piece's body? (8 = the pumpkin) */
        int item = argc > 1 ? atoi(argv[1]) : 8, b = 0, f = 0;
        int worst = render_debug_piece_grass(item, &b, &f, pk_alloc, pk_free);
        ESP_LOGI(TAG, "pkcheck: item %d - the loop holds grass on its body in %d bands and %d fine moments, at worst %d px (-1: no such piece / no loop)", item, b, f, worst);
    } else if (!strcmp(c, "depthoff")) {                     /* depthoff on|off: SWIM DEPTH off (every animal in front, as before 0.3.9.4) - the A/B */
        render_depth_off(argc > 1 && !strcmp(argv[1], "on"));
        ESP_LOGI(TAG, "depthoff: swim depth %s", argc > 1 && !strcmp(argv[1], "on") ? "OFF - every animal in front, as before" : "on");
    } else if (!strcmp(c, "pdepth")) {                       /* SWIM DEPTH phase 2: `pdepth <i> front|behind [x]` - against the pieces, now (staging);
                                                                 x: put it there, at the pieces' middle height */
        if (!t || argc < 3) return;
        int i = atoi(argv[1]);
        if (i < 0 || i >= t->n_fish) return;
        fish_t *f = &t->fish[i]; f->pdepth = f->pdepth_want = !strcmp(argv[2], "behind") ? FISH_DEPTH_BEHIND : FISH_DEPTH_FRONT;
        if (argc >= 4) { f->x = (float)atof(argv[3]); f->y = TANK_BOT - 70; f->speed = f->target_speed = 0; }
        ESP_LOGI(TAG, "pdepth: %d %s %s the pieces at %.0f,%.0f", i, f->name, f->pdepth ? "behind" : "in front of", f->x, f->y);
    } else if (!strcmp(c, "poptest")) {                      /* poptest <i> [old|new] [castle|coral|cluster|pumpkin|volcano]: the pop (0.3.9.7, #help
                                                                 "poof disappear") - fish i on the piece (the volcano by default), in sight of it (in front
                                                                 of the grass; behind the pieces for one BEHIND, in front for one IN FRONT), wanting behind
                                                                 the grass. old: 0.3.9.6's rule, it goes at once (the pop); new: it stays in sight until it
                                                                 is off the piece */
        if (!t || argc < 2) return;
        static const char *PN[] = { "castle", "coral", "cluster", "pumpkin", "volcano", "tree" };
        static const int PI[] = { 2, 3, 4, 8, 9, 12 }, PY[] = { 40, 40, 50, 40, 90, 44 };   /* (its body's height above the sand) */
        int i = atoi(argv[1]), k = 4;
        for (int q = 0; argc >= 4 && q < 6; q++) if (!strcmp(argv[3], PN[q])) k = q;
        if (argc >= 3) tank_debug_depth_pop_old(!strcmp(argv[2], "old"));   /* (first: a `poptest <i> new` that fails still leaves the new rule) */
        if (i < 0 || i >= t->n_fish || !tank_decor_in(t, PI[k])) { ESP_LOGW(TAG, "poptest: no fish %d or no %s", i, PN[k]); return; }
        const int z = tank_decor_z(t, PI[k]);
        fish_t *f = &t->fish[i];
        /* the spot: on the piece's body (the most of it under the fish's box) and clear of every bed of grass - where the grass
           depth may change at all (tank.c grass_clear), so where 0.3.9.6's rule popped */
        const float hw = 34 * f->size + 6, hh = 26 * f->size + 6, phw = tank_piece_half_w(t, PI[k]), pcx = tank_decor_x(t, PI[k]);
        int best = 0; float bx = pcx, by = DECOR_FY(z) - PY[k];
        for (float y = DECOR_FY(z) - 10; y > DECOR_FY(z) - 220; y -= 6)
            for (float x = pcx - phw; x <= pcx + phw; x += 6) {
                bool clear = true;
                for (int q = 0; q < tank_veg_beds(t) && clear; q++) {
                    if (t->veg_growth[q] < VEG_BARE) continue;
                    float x0, x1, top; int n; tank_veg_bed(t, q, &x0, &x1, &top, &n);
                    if (x + hw > x0 - 8 && x - hw < x1 + 8 && y + hh > top) clear = false;
                }
                if (!clear) continue;
                int on = 0;
                for (int dy = -12; dy <= 12; dy += 4) for (int dx = -24; dx <= 24; dx += 4) on += render_piece_covers(PI[k], (int)(x + dx), (int)(y + dy));
                if (on > best) { best = on; bx = x; by = y; }
            }
        if (!best) ESP_LOGW(TAG, "poptest: no spot on the %s clear of the grass - the grass's own guard holds there (no pop to show)", PN[k]);
        f->x = bx; f->y = by; f->speed = f->target_speed = 0;
        f->gdepth = FISH_DEPTH_FRONT; f->pdepth = f->pdepth_want = z == DECOR_Z_FRONT ? FISH_DEPTH_FRONT : FISH_DEPTH_BEHIND;
        f->gdepth_want = f->gdepth_rest = FISH_DEPTH_BEHIND;
        ESP_LOGI(TAG, "poptest: %d %s on the %s (%s) at %.0f,%.0f wanting behind the grass, the %s rule", i, f->name, PN[k], z == DECOR_Z_FRONT ? "IN FRONT" : "BEHIND",
                 f->x, f->y, argc >= 3 && !strcmp(argv[2], "old") ? "OLD (0.3.9.6)" : "new");
    } else if (!strcmp(c, "holdtest")) {                     /* holdtest [old|new] [castle|coral|cluster|pumpkin|volcano]: every fish hidden behind the
                                                                 piece (the volcano by default), calm and trusting - then hold a finger on it (0.4, Strato
                                                                 11-01). new: they come out round its nearest side, take the front, come to the finger;
                                                                 old: no call - they come behind it */
        if (!t) return;
        static const char *PN[] = { "castle", "coral", "cluster", "pumpkin", "volcano", "tree" };
        static const int PI[] = { 2, 3, 4, 8, 9, 12 }, PY[] = { 40, 40, 50, 40, 90, 44 };
        int k = 4;
        for (int q = 0; argc >= 3 && q < 6; q++) if (!strcmp(argv[2], PN[q])) k = q;
        if (argc >= 2) tank_debug_hold_emerge_off(!strcmp(argv[1], "old"));
        if (!tank_decor_in(t, PI[k])) { ESP_LOGW(TAG, "holdtest: no %s", PN[k]); return; }
        const int z = tank_decor_z(t, PI[k]);
        const float cx = tank_decor_x(t, PI[k]), cy = DECOR_FY(z) - PY[k];
        for (int i = 0; i < t->n_fish; i++) {
            fish_t *f = &t->fish[i];
            f->x = cx - 30 + 20 * i; f->y = cy + (i & 1 ? 18 : -14); f->speed = f->target_speed = 0;
            f->hunger = 2; if (f->trust < 6) f->trust = 6;
            f->gdepth = f->gdepth_want = f->gdepth_rest = z == DECOR_Z_FRONT ? FISH_DEPTH_FRONT : FISH_DEPTH_BEHIND;
            f->pdepth = f->pdepth_want = FISH_DEPTH_BEHIND;
        }
        const bool sh = tank_crit_in(t, SD_ITEM_SEAHORSE) && t->sh_x >= 0 && z == DECOR_Z_FRONT;   /* (its back lane: behind a piece IN FRONT) */
        if (sh) {
            t->sh_mode = SH_DRIFT; t->sh_akind = SH_ANCHOR_NONE; t->sh_bed = t->sh_frond = -1; t->sh_stay = 2.0f;
            t->sh_x = cx + 34; t->sh_y = cy + 8; t->sh_tx = t->sh_x; t->sh_ty = t->sh_y; t->sh_vx = t->sh_vy = 0;
            t->sh_front = t->sh_front_want = false; t->sh_gdepth = t->sh_gdepth_want = FISH_DEPTH_BEHIND; t->sh_obed = -1;
        }
        ESP_LOGI(TAG, "holdtest: %d fish%s behind the %s (%s) at %.0f,%.0f - hold a finger on it; the %s finger", t->n_fish, sh ? " and the seahorse" : "", PN[k], z == DECOR_Z_FRONT ? "IN FRONT" : "BEHIND",
                 cx, cy, argc >= 2 && !strcmp(argv[1], "old") ? "OLD (no call)" : "new");
    } else if (!strcmp(c, "rpasstest")) {                    /* rpasstest [old|new|off] [front|through|behind] [pfront|pbehind]: the crab roosting in the castle (0.4, #help
                                                                 "Shrimp shadows?") - the school pinned swaying across its spot at that depth (default through the grass, in
                                                                 front of the pieces). old: the put-back as before (a piece behind the shrimp comes back from the scene over
                                                                 the crab: holes); new: the crab stays. off: the school let go */
        if (!t) return;
        if (argc >= 2 && !strcmp(argv[1], "off")) { s_rp_pin = -1; render_debug_roost_pass_old(false); ESP_LOGI(TAG, "rpasstest: off, the school let go"); return; }
        if (!tank_decor_in(t, 2) || !tank_crit_in(t, SD_ITEM_CRAB) || !tank_crit_in(t, SD_ITEM_SHRIMP) || t->shrimp_n == 0) { ESP_LOGW(TAG, "rpasstest: needs the castle, the crab and the shrimp"); return; }
        render_debug_roost_pass_old(argc >= 2 && !strcmp(argv[1], "old"));
        s_rp_pin = FISH_DEPTH_THROUGH; s_rp_pdep = FISH_DEPTH_FRONT;
        for (int a = 2; a < argc; a++) {
            if (!strcmp(argv[a], "front")) s_rp_pin = FISH_DEPTH_FRONT; else if (!strcmp(argv[a], "behind")) s_rp_pin = FISH_DEPTH_BEHIND; else if (!strcmp(argv[a], "through")) s_rp_pin = FISH_DEPTH_THROUGH;
            else if (!strcmp(argv[a], "pbehind")) s_rp_pdep = FISH_DEPTH_BEHIND; else if (!strcmp(argv[a], "pfront")) s_rp_pdep = FISH_DEPTH_FRONT;
        }
        const bool in = t->cr_mode == CR_ROOST && t->cr_cave == 2;
        if (!in) tank_crab_roost(t, 2);
        static const char *DN[3] = { "in front of", "behind", "through" };
        ESP_LOGI(TAG, "rpasstest: the %s put-back, %d shrimp pinned %s the grass, %s the pieces, across the crab at x %.0f (%s; castle %s)", argc >= 2 && !strcmp(argv[1], "old") ? "OLD" : "new",
                 t->shrimp_n, DN[s_rp_pin % 3], s_rp_pdep == FISH_DEPTH_BEHIND ? "behind" : "in front of", t->cr_x, in ? "roosting in the castle" : "sent to the castle to roost",
                 tank_decor_z(t, 2) == DECOR_Z_FRONT ? "IN FRONT" : "BEHIND");
    } else if (!strcmp(c, "keeptest")) {                     /* keeptest <i> front|through|behind [old|new]: the castle's keep (0.3.9.7, #help "Castle
                                                                 Tower Oddness") - fish i held on the rear tower at that depth against the grass (in front
                                                                 of the pieces). old: 0.3.9.6's castle (the front row alone over a fish behind the grass:
                                                                 it shows over the tower with fronds over it); new: behind the whole castle */
        if (!t || argc < 3) return;
        if (argc >= 4) render_debug_castle_row_only(!strcmp(argv[3], "old"));
        int i = atoi(argv[1]);
        if (i < 0 || i >= t->n_fish || !tank_decor_in(t, 2)) { ESP_LOGW(TAG, "keeptest: no fish %d or no castle", i); return; }
        const uint8_t d = !strcmp(argv[2], "behind") ? FISH_DEPTH_BEHIND : !strcmp(argv[2], "through") ? FISH_DEPTH_THROUGH : FISH_DEPTH_FRONT;
        const int z = tank_decor_z(t, 2);
        fish_t *f = &t->fish[i];
        f->x = tank_decor_x(t, 2) + 39; f->y = DECOR_FY(z) - 100; f->speed = f->target_speed = 0;
        f->gdepth = f->gdepth_want = f->gdepth_rest = d; f->pdepth = f->pdepth_want = FISH_DEPTH_FRONT;
        ESP_LOGI(TAG, "keeptest: %d %s on the castle's rear tower (castle %s) at %.0f,%.0f, %s the grass, the %s castle", i, f->name, z == DECOR_Z_FRONT ? "IN FRONT" : "BEHIND",
                 f->x, f->y, argv[2], argc >= 4 && !strcmp(argv[3], "old") ? "OLD (0.3.9.6)" : "new");
    } else if (!strcmp(c, "touchlock")) { device_touch_lock(argc > 1 ? !strcmp(argv[1], "on") : -1);   /* THE TOUCH LOCK, as MY TANKS's padlock */
    } else if (!strcmp(c, "ota")) {                           /* update mode and its channel */
        const esp_partition_t *run = esp_ota_get_running_partition(), *boot = esp_ota_get_boot_partition();
        if (argc > 1 && !strcmp(argv[1], "check")) { if (!t) { ESP_LOGW(TAG, "already in update mode"); return; }
                                                      ESP_LOGI(TAG, "ota check: saving, restarting into update mode"); device_update_check(); return; }
        if (argc > 1 && !strcmp(argv[1], "calib")) { update_debug_calib(); ESP_LOGI(TAG, "ota calib: nine crosshairs, a press each (the log fits the mapping)"); return; }
        if (argc > 2 && !strcmp(argv[1], "flip")) {            /* update mode never reads the IMU: the crosshairs with the board the other way up */
            if (t) { ESP_LOGW(TAG, "ota flip: update mode only (the tank turns with the IMU)"); return; }
            bool inv = !strcmp(argv[2], "on"); update_mode_hold_way(inv ? 2 : 0);
            ESP_LOGI(TAG, "ota flip %s: the picture is %s", inv ? "on" : "off", inv ? "turned over" : "upright"); return; }
        if (argc > 1 && !strcmp(argv[1], "kbd")) { update_debug_keyboard(); ESP_LOGI(TAG, "ota kbd: the keyboard page (calibration; the saved network is untouched)"); return; }
        if (argc > 1 && !strcmp(argv[1], "page")) { ESP_LOGI(TAG, "update mode: %s, page %d, %d characters typed", update_active() ? "active" : "not active", update_page(), (int)strlen(update_typed())); return; }   /* never the text: it may be the saved passphrase */
        ESP_LOGI(TAG, "v%s %s (build %s) running from %s, next boot %s | manifest %s | ota check (= CHECK FOR UPDATES) | ota url <url>|default",
                 PT_RELEASE, PT_RELEASE_STAGE, version_port_string(), run ? run->label : "?", boot ? boot->label : "?", net_port_manifest_url());
    }
#ifdef CONFIG_POCKET_TANK_RADIO_HOSTED
    else if (!strcmp(c, "radio")) radio_hosted_cmd(t, argc, argv);   /* the home tank's radio chip (radio_hosted.h) */
#endif
    else if (!strcmp(c, "link")) {                           /* the tank link (docs/tank-link-0.4.md): link_dev.c; the phase 0 spike */
        if (argc > 1 && !strcmp(argv[1], "spike")) {
            if (argc > 2 && !strcmp(argv[2], "on")) link_spike_on(argc > 3 ? atoi(argv[3]) : 2, argc > 4 ? atoi(argv[4]) : 0, 1);
            else if (argc > 2 && !strcmp(argv[2], "off")) link_spike_off();
            else if (argc > 3 && !strcmp(argv[2], "rate")) link_spike_rate(atoi(argv[3]), argc > 4 ? atoi(argv[4]) : 0);
            else ESP_LOGI(TAG, "link spike on [hz=2] [bytes] | link spike rate <hz> [bytes] | link spike off  (radio %s)", link_spike_is_on() ? "ON" : "off");
        } else link_dev_cmd(t, argc, argv);
    }
    else if (!strcmp(c, "hungry")) {
        int n = argc > 1 ? atoi(argv[1]) : t->n_fish;
        float lvl = argc > 2 ? atof(argv[2]) : 9.0f;
        if (n > t->n_fish) n = t->n_fish;
        for (int i = 0; i < n; i++) t->fish[i].hunger = lvl;
        clear_pellets(t);
        t->trickle_off = true;
        ESP_LOGI(TAG, "%d fish at hunger %.1f, pellets cleared, trickle held (feed / fed / trickle on releases)", n, lvl);
        show_state(t);
    } else if (!strcmp(c, "fed")) {
        float lvl = argc > 1 ? atof(argv[1]) : 1.0f;
        for (int i = 0; i < t->n_fish; i++) t->fish[i].hunger = lvl;
        t->trickle_off = false;
        ESP_LOGI(TAG, "everyone at hunger %.1f, trickle on", lvl);
    } else if (!strcmp(c, "set") && argc >= 3) {
        float lvl = atof(argv[2]);
        int who = argc > 3 ? find_fish(t, argv[3]) : -1;
        if (argc > 3 && who < 0) { ESP_LOGW(TAG, "no fish '%s'", argv[3]); return; }
        int hit = 0;
        for (int i = 0; i < t->n_fish; i++) {
            if (who >= 0 && i != who) continue;
            float *d = drive_of(&t->fish[i], argv[1]);
            if (!d) { ESP_LOGW(TAG, "no drive '%s'", argv[1]); return; }
            *d = lvl < 0 ? 0 : lvl > 10 ? 10 : lvl; hit++;
        }
        ESP_LOGI(TAG, "%s = %.1f for %d fish", argv[1], lvl, hit);
    } else if (!strcmp(c, "feed")) {
        int n = argc > 1 ? atoi(argv[1]) : 3;
        float x = argc > 2 ? atof(argv[2]) : (t->feed_spot_x >= 0 ? t->feed_spot_x : TANK_W * 0.5f);
        t->trickle_off = false;
        tank_feed(t, x, n);
        ESP_LOGI(TAG, "%d pellets at x %.0f (keeper feeding #%d), trickle on", n, x, t->player_feedings);
    } else if (!strcmp(c, "trickle") && argc > 1) {
        t->trickle_off = !strcmp(argv[1], "off");
        ESP_LOGI(TAG, "trickle %s", t->trickle_off ? "OFF" : "on");
    } else if (!strcmp(c, "pellets")) {
        clear_pellets(t); ESP_LOGI(TAG, "pellets cleared");
    } else if (!strcmp(c, "algae") && argc > 1) {
        if (!strcmp(argv[1], "clear")) { memset(t->algae, 0, sizeof t->algae); ESP_LOGI(TAG, "glass clean"); }
        else { int s = atoi(argv[1]); tank_grow_algae(t, s); ESP_LOGI(TAG, "algae +%d steps", s); }
    } else if (!strcmp(c, "veg") && argc > 2) {
        float g = atof(argv[2]);
        if (!strcmp(argv[1], "all")) for (int b = 0; b < tank_veg_beds(t); b++) tank_veg_set(t, b, g);
        else { int b = atoi(argv[1]); if (b >= 0 && b < tank_veg_beds(t)) tank_veg_set(t, b, g); }
        ESP_LOGI(TAG, "veg %s -> %.2f", argv[1], g);
#ifdef TANK_P4
    } else if (!strcmp(c, "p4x")) {                  /* p4x <mask>: the render bench's switches (render.c g_p4_x) */
        extern void render_debug_p4x(int m); render_debug_p4x(argc > 1 ? atoi(argv[1]) : 0);
        ESP_LOGI(TAG, "p4x %d", argc > 1 ? atoi(argv[1]) : 0);
    } else if (!strcmp(c, "vegcap")) {               /* vegcap [scale]: the big screens' grass ceiling (tank.h), the tank brought down to it */
        if (argc > 1) { tank_veg_cap_scale((float)atof(argv[1])); tank_veg_cap_clamp(t); }
        ESP_LOGI(TAG, "vegcap: ceilings x %.2f (%.2f .. %.2f of the full height)", tank_veg_cap_scale_now(), VEG_CAP_LO * tank_veg_cap_scale_now(), VEG_CAP_HI * tank_veg_cap_scale_now());
#endif
    } else if (!strcmp(c, "light")) {
        tank_toggle_light(t); ESP_LOGI(TAG, "light %s (manual)", t->light_on ? "on" : "off");
    } else if (!strcmp(c, "auto")) {
        tank_light_auto(t); ESP_LOGI(TAG, "light back on the idle rule");
    } else if (!strcmp(c, "sleep") && argc > 1) {
        float h = atof(argv[1]);
        progression_slept(t, h * 3600.0f);      /* growth + the full-night badge, as a real wake would */
        ESP_LOGI(TAG, "slept %.1f h", h);
        show_state(t);
    } else if (!strcmp(c, "imu")) {             /* a short trace of raw polls: is the table really still? */
        int n = argc > 1 ? atoi(argv[1]) : 8; if (n < 1) n = 1; if (n > 40) n = 40;
        for (int i = 0; i < n; i++) {               /* (the console runs in the tank task: poll here, the task is blocked) */
            imu_port_poll(esp_timer_get_time());
            int16_t a[3]; int m; imu_port_last(a, &m);
            ESP_LOGI(TAG, "imu poll: g=[%6d %6d %6d] motion %5d %s", a[0], a[1], a[2], m, imu_port_moving() ? "MOVING" : "still");
            vTaskDelay(pdMS_TO_TICKS(250));
        }
    } else if (!strcmp(c, "turn")) {            /* on a side (0.3.9.3): turn [0-3 | madctl <hex> | gap <x> <y> | sign] */
        if (argc > 1 && argv[1][0] >= '0' && argv[1][0] <= '3' && !argv[1][1]) {
            imu_port_seed_quarter(argv[1][0] - '0');   /* as if the IMU said so: it holds lying flat, a real turn takes over */
        } else if (argc > 2 && !strcmp(argv[1], "madctl")) display_port_side_tune((int)strtol(argv[2], NULL, 16), -1, -1);
        else if (argc > 3 && !strcmp(argv[1], "gap")) display_port_side_tune(-1, atoi(argv[2]), atoi(argv[3]));
        else if (argc > 1 && !strcmp(argv[1], "sign")) imu_port_side_sign_flip();
        else if (argc > 2 && !strcmp(argv[1], "probe")) { display_port_probe(!strcmp(argv[2], "on")); ESP_LOGI(TAG, "turn probe %s", argv[2]); }
        int m, gx, gy; bool on; display_port_side_info(&m, &gx, &gy, &on);
        ESP_LOGI(TAG, "turn: the IMU says %d, the picture shows %d%s | sides %s, side MADCTL 0x%02x, gap %d,%d", imu_port_quarter(), t->orient_q,
                 t->orient_lock ? " (ROTATION locked)" : "", display_port_quarters() ? "on" : "off (not this build's own board)", m, gx, gy);
    } else if (!strcmp(c, "screen")) {          /* a worn tank's way up (tank.h tank_screen_*): screen [normal|turned] */
        if (argc > 1) { tank_screen_set(t, !strcmp(argv[1], "turned")); progression_settings_changed(); }
        ESP_LOGI(TAG, "screen: %s%s", tank_screen_turned(t) ? "TURNED" : "NORMAL", TANK_WORN ? "" : " - not a worn build: never turned");
    } else if (!strcmp(c, "settings")) {
        bool on = argc < 2 || strcmp(argv[1], "off");
        touch_port_show_settings(on); ESP_LOGI(TAG, "settings page %s", on ? "up (CLOSE ends it)" : "closed");
#ifdef TANK_P4
    } else if (!strcmp(c, "look")) {            /* the big screens (0.4.3): THE LOOK BACK, SIDE-ON - look [on|off]; on = the pocket's part turn toward the glass, to compare */
        if (argc > 1) tank_big_look(strcmp(argv[1], "on") == 0);
        ESP_LOGI(TAG, "look: %s", tank_big_look_on() ? "the pocket's part turn (on)" : "side-on (off)");
    } else if (!strcmp(c, "pace")) {            /* the big screens (0.4.3): THE HOME TANK'S PACE - pace [on|off]; off = the pocket's speeds, to compare on the glass */
#ifdef TANK_P4
        if (argc > 1) tank_big_pace(strcmp(argv[1], "off") != 0);
        ESP_LOGI(TAG, "pace: %s", tank_big_pace_on() ? "the home tank's (on)" : "the pocket's speeds (off)");
#else
        ESP_LOGW(TAG, "pace: the big screens only");
#endif
    } else if (!strcmp(c, "updates")) {         /* the big screens (0.4.3): the UPDATES page up without a tap - updates [off] */
        touch_port_show_updates(!(argc > 1 && !strcmp(argv[1], "off")));
        ESP_LOGI(TAG, "updates: the page %s", touch_port_updates() ? "up" : "down");
#endif
    } else if (!strcmp(c, "advanced")) {        /* the hidden ADVANCED page (0.3.9.2) without the BOOT chord: advanced [off] */
        bool on = argc < 2 || strcmp(argv[1], "off");
        if (on) touch_port_open_advanced(); else adv_close();
        ESP_LOGI(TAG, "advanced page %s | battery %d mAh -> %d mA (the board's own %d mAh) | touch %s", on ? "up (BACK ends it)" : "closed",
                 adv_cell(), adv_charge_ma(adv_cell()), ADV_CELL_STOCK, touch_fit_is_none(adv_touch_fit()) ? "the board's own map" : "the keeper's map");
    } else if (!strcmp(c, "milestones")) {
        bool on = argc < 2 || strcmp(argv[1], "off");
        touch_port_show_milestones(on); ESP_LOGI(TAG, "milestones page %s", on ? "up (CLOSE button ends it)" : "closed");
    } else if (!strcmp(c, "shop")) {                 /* the sand dollar page */
        bool on = argc < 2 || strcmp(argv[1], "off");
        touch_port_show_shop(on); ESP_LOGI(TAG, "shop page %s", on ? "up (CLOSE ends it)" : "closed");
#ifdef TANK_P4
    } else if (!strcmp(c, "bigshop")) {              /* bigshop <area 0-2> <row code> [earn]: THE BIG SCREENS' UPGRADES PAGE up on that area, that row picked */
        touch_port_show_shop(true);
        render_big_shop_pick(t, argc > 1 ? atoi(argv[1]) : 0, argc > 2 ? atoi(argv[2]) : -99, argc > 3);
        ESP_LOGI(TAG, "the UPGRADES page: area %d, row %d", argc > 1 ? atoi(argv[1]) : 0, argc > 2 ? atoi(argv[2]) : -99);
#endif
    } else if (!strcmp(c, "fry")) {                  /* fry [open|roll|buy <0-2>]: the shop's fry (0.3.5) */
        if (argc > 1 && !strcmp(argv[1], "open")) progression_fry_open(t);
        else if (argc > 1 && !strcmp(argv[1], "roll")) progression_fry_roll(t);
        else if (argc > 2 && !strcmp(argv[1], "buy")) {
            if (progression_buy_fry(t, atoi(argv[2]))) ESP_LOGI(TAG, "fry %d bought: the welcome opens", atoi(argv[2]));
            else ESP_LOGW(TAG, "fry %d refused: not for sale, bought, no room (%d of %d fish), a welcome owed, or %d < %d",
                          atoi(argv[2]), t->n_fish, POP_CAP, (int)t->sd_balance, SD_PRICE_FRY);
        }
        ESP_LOGI(TAG, "fry: %s | %d left, a fresh three in %.1f h | room %s | balance %d", progression_fry_for_sale(t) ? "FOR SALE" : "not yet (sell a fish, or `fry open`)",
                 progression_fry_left(), progression_fry_new_in_s() / 3600, progression_fry_room_to_buy(t) ? "yes" : "no", (int)t->sd_balance);
        for (int k = 0; k < FRY_OFFER_N; k++) { fry_offer_t o; progression_fry_offer(k, &o);
            ESP_LOGI(TAG, "  fry %d: body %06x markings %06x%s", k, (unsigned)o.body, (unsigned)o.accent, o.sold ? " - SOLD" : ""); }
    } else if (!strcmp(c, "dollars")) {              /* dollars [n]: grant n (negative takes), or just the balance */
        if (argc > 1) progression_sd_grant(t, atoi(argv[1]));
        ESP_LOGI(TAG, "sand dollars %d (earned %d) | colonies %d | %.0f cm trimmed", (int)t->sd_balance, (int)t->sd_earned,
                 (int)t->algae_colonies, t->trim_px / PX_PER_CM);
    } else if (!strcmp(c, "nest")) {                 /* nest [buy | pair <a> <b> | cancel]: SELECTIVE BREEDING (0.4.2) - the unlock, a pair (fish slots,
                                                        paid as the card pays), its refund; bare: where it stands */
        static const char *const ST[] = { "no pair", "WAITING for a parent to grow up", "the tank is FULL - a fry needs room", "READY - the next fry is theirs" };
        if (argc > 1 && !strcmp(argv[1], "buy")) {
            if (progression_breed_buy(t)) ESP_LOGI(TAG, "SELECTIVE BREEDING unlocked, %d sand dollars left (the BREEDING tool is in the wheel)", (int)t->sd_balance);
            else ESP_LOGW(TAG, "SELECTIVE BREEDING refused: %s", progression_breed_owned(t) ? "already owned" : "short of 1000");
        } else if (argc > 3 && !strcmp(argv[1], "pair")) {
            int a = atoi(argv[2]), b = atoi(argv[3]);
            if (progression_breed_pair(t, a, b)) ESP_LOGI(TAG, "paired %s + %s for %d, %d left", t->fish[a].name, t->fish[b].name, SD_PRICE_PAIR, (int)t->sd_balance);
            else ESP_LOGW(TAG, "pair refused: not owned, a pair already set, not two fish of ours here, or short of %d", SD_PRICE_PAIR);
        } else if (argc > 1 && !strcmp(argv[1], "cancel")) {
            if (progression_breed_unpair(t)) ESP_LOGI(TAG, "unpaired: refunded, %d sand dollars", (int)t->sd_balance);
            else ESP_LOGW(TAG, "no pair to cancel");
        } else if (argc > 1) ESP_LOGW(TAG, "nest [buy | pair <a> <b> | cancel]");
        int young, st = progression_breed_state(t, &young), a = progression_breed_slot(t, 0), b = progression_breed_slot(t, 1);
        ESP_LOGI(TAG, "SELECTIVE BREEDING %s | pair %s + %s (paid %d) | %s%s%s", progression_breed_owned(t) ? "owned" : "not owned",
                 a >= 0 ? t->fish[a].name : t->breed_a ? "(next door)" : "-", b >= 0 ? t->fish[b].name : t->breed_b ? "(next door)" : "-",
                 (int)t->breed_paid, ST[st], young >= 0 ? ": " : "", young >= 0 ? t->fish[young].name : "");
    } else if (!strcmp(c, "buy") && argc > 1) {      /* buy plant|snail|...|shrimp: the shop's sale, at the price */
        int item = !strcmp(argv[1], "plant") ? 0 : !strcmp(argv[1], "snail") ? 1 : !strcmp(argv[1], "castle") ? 2 : !strcmp(argv[1], "coral") ? 3 : !strcmp(argv[1], "cluster") ? 4 : !strcmp(argv[1], "shrimp") ? 5 : !strcmp(argv[1], "urchin") ? 6 : !strcmp(argv[1], "seahorse") ? 7 : !strcmp(argv[1], "pumpkin") ? 8 : !strcmp(argv[1], "volcano") ? 9 : !strcmp(argv[1], "crab") ? 10 : !strcmp(argv[1], "octopus") ? 11 : !strcmp(argv[1], "tree") ? 12 : -1;
        if (item < 0) ESP_LOGW(TAG, "buy plant|snail|castle|coral|cluster|shrimp|urchin|seahorse|pumpkin|volcano|crab|octopus|tree");
        else if (progression_buy(t, item)) ESP_LOGI(TAG, "%s unlocked, %d sand dollars left%s", SD_ITEMS[item].name, (int)t->sd_balance,
                                                    tank_decor_placeable(item) ? " (`place` opens the placement page)" : "");
        else ESP_LOGW(TAG, "%s refused: owned, not sold by this build, or %d < %d", SD_ITEMS[item].name, (int)t->sd_balance, SD_ITEMS[item].price);
    } else if (!strcmp(c, "octopus")) {              /* octopus [grow <0..255> | walk [l|r] | flee [l|r] | home | out | match | find | rest]: THE OCTOPUS (0.4.3) - its size, a walk, a jet, to its den, out of it, camouflage now, a find now */
        static const char *const M[] = { "resting", "crawling", "gathering", "jetting" };
        if (!tank_crit_in(t, SD_ITEM_OCTOPUS) || !tank_octopus_live(t)) ESP_LOGW(TAG, "no octopus in the tank (`buy octopus`)");
        else {
            const int dir = argc > 2 && argv[2][0] == 'l' ? -1 : 1;
            if (argc > 2 && !strcmp(argv[1], "grow")) { int g = atoi(argv[2]); g = g < 0 ? 0 : g > 255 ? 255 : g; t->oc_growth = (uint16_t)(g * 257); octopus_cmd(0, 0); }
            else if (argc > 1 && !strcmp(argv[1], "walk")) octopus_cmd(1, dir);
            else if (argc > 1 && !strcmp(argv[1], "flee")) octopus_cmd(2, dir);
            else if (argc > 1 && !strcmp(argv[1], "home")) octopus_cmd(3, 0);
            else if (argc > 1 && !strcmp(argv[1], "out")) octopus_cmd(4, 0);
            else if (argc > 1 && !strcmp(argv[1], "match")) octopus_cmd(5, 0);
            else if (argc > 1 && !strcmp(argv[1], "find")) octopus_cmd(6, 0);
            else if (argc > 1 && !strcmp(argv[1], "rest")) { octopus_cmd(0, 0); octopus_think(1); }
            else if (argc > 1 && !strcmp(argv[1], "hold")) { octopus_cmd(0, 0); octopus_think(0); }
            else if (argc > 2 && !strcmp(argv[1], "sack")) { extern void octo_debug_sack_cache(int); octo_debug_sack_cache(!strcmp(argv[2], "on")); ESP_LOGI(TAG, "octopus: the sack's kept shapes %s", !strcmp(argv[2], "on") ? "on" : "off (drawn fresh every picture: the A/B)"); }   /* at rest where it is, its wandering off (rest gives it back) */
            else if (argc > 1 && !strcmp(argv[1], "perf")) {       /* its cost a frame since the last `octopus perf` */
                const long f = octo_perf_us[3] > 0 ? octo_perf_us[3] : 1;
                ESP_LOGI(TAG, "octopus perf: %ld frames | render core: tick %.2f ms + build %.2f ms + draw %.2f ms + wait for core 1 %.2f ms a frame | core 1: raster %.2f ms a frame", octo_perf_us[3],
                         octo_perf_us[0] / 1000.0 / f, octo_perf_us[1] / 1000.0 / f, octo_perf_us[2] / 1000.0 / f, octo_perf_us[5] / 1000.0 / f, octo_perf_us[4] / 1000.0 / f);
                octo_perf_us[0] = octo_perf_us[1] = octo_perf_us[2] = octo_perf_us[3] = octo_perf_us[4] = octo_perf_us[5] = 0;
            }
            ESP_LOGI(TAG, "octopus: %s at x %.0f, size %.2f (growth %u/65535), den %d (in %.2f), matched %.2f, %u found (%u paid), a find %s, %d pictures built",
                     M[octopus_mode() & 3], octopus_x(), octopus_size(), (unsigned)t->oc_growth, octopus_den_item(), octopus_inn(), octopus_camo(),
                     (unsigned)t->oc_found, (unsigned)t->oc_found_paid, octopus_find_left() > 0 ? "held up" : octopus_digging() > 0 ? "being dug" : "not up", octopus_builds());
        }
    } else if (!strcmp(c, "crab")) {                 /* crab [x <px> | roost [castle|volcano] | out [old|new] | tap | scare]: the strawberry crab (0.3.9) - set it down, send it to roost now, end the roost, poke it, scare it */
        static const char *const M[] = { "resting", "walking", "digging", "heading for a shelter", "roosting", "going for food", "eating", "climbing" };   /* (climbing + cr_nibble: nibbling the rock) */
        if (!tank_crit_in(t, SD_ITEM_CRAB) || t->cr_x < 0) ESP_LOGW(TAG, "no crab in the tank (`buy crab`)");
        else {
            if (argc > 2 && !strcmp(argv[1], "x")) { t->cr_x = (float)atof(argv[2]); t->cr_y = 0; t->cr_tilt = 0; t->cr_mode = CR_REST; t->cr_mode_s = 0; t->cr_timer = 20; t->cr_cave = -1; }
            else if (argc > 1 && !strcmp(argv[1], "roost")) {
                int cave = argc > 2 ? (!strcmp(argv[2], "castle") ? 2 : !strcmp(argv[2], "volcano") ? 9 : -1) : -1;
                if (!tank_crab_roost(t, cave)) ESP_LOGW(TAG, "crab: no %s in the water to roost in (or it is climbing)", argc > 2 ? argv[2] : "castle or volcano");
            } else if (argc > 1 && !strcmp(argv[1], "out")) {      /* crab out [old|new]: the roost ends now, as if it came in by its BACK lane (0.4: out of a shelter IN
                                                                 FRONT the front lane; old: the lane held - behind the volcano in the arch) */
                if (t->cr_mode != CR_ROOST) ESP_LOGW(TAG, "crab out: it is not roosting (`crab roost castle` first)");
                else { tank_debug_exit_lane_old(argc > 2 && !strcmp(argv[2], "old")); t->cr_lane_front = false; t->cr_hide = 0; t->cr_timer = 0.01f;
                       ESP_LOGI(TAG, "crab out: the roost ends, in by its back lane - the %s rule", argc > 2 && !strcmp(argv[2], "old") ? "OLD (lane held)" : "new (front lane out)"); }
            } else if (argc > 1 && !strcmp(argv[1], "tap")) tank_crab_tap(t, t->cr_x + 20);
            else if (argc > 1 && !strcmp(argv[1], "climb")) { if (!tank_crab_climb(t)) ESP_LOGW(TAG, "crab: no volcano in the water to climb (or no crab, or it is climbing)"); }
            else if (argc > 1 && !strcmp(argv[1], "scare")) tank_crab_scare(t, t->cr_x + 20);
            else if (argc > 1 && !strcmp(argv[1], "shoo")) { if (!tank_crab_pellet_race(t, argc > 2 ? (float)atof(argv[2]) : 45.0f, argc > 3 ? atoi(argv[3]) : 1)) ESP_LOGW(TAG, "crab: no room for a pellet (or it is climbing)"); }   /* 0.3.9.1: the race for a pellet */
            else if (argc > 1 && !strcmp(argv[1], "find")) { t->cr_find_cool = 0; t->cr_y = 0; t->cr_tilt = 0; t->cr_cave = -1; t->cr_mode = CR_DIG; t->cr_mode_s = 0; t->cr_timer = 60; t->cr_find = 0; tank_handled(t); }   /* the next pick comes up with it (0.3.9.1: the keeper "here"; the light must be on) */
            ESP_LOGI(TAG, "crab: %s at x %.0f (floor %.0f..%.0f), facing %s%s%s", t->cr_mode == CR_CLIMB && t->cr_nibble > 0 ? "climbing, nibbling the rock" : t->cr_mode < 8 ? M[t->cr_mode] : "?", t->cr_x, (double)TANK_FX0, (double)TANK_FX1,
                     t->cr_facing > 0 ? "right" : "left", t->cr_cave == 2 ? ", the castle" : t->cr_cave == 9 ? ", the volcano" : "", t->cr_find > 0 ? ", HOLDING A SAND DOLLAR (tap it)" : t->cr_poke > 0 ? ", claws up" : t->cr_scurry ? ", running" : t->cr_hide > 0 ? ", hiding in the dark" : "");
            if (t->cr_full > 0) ESP_LOGI(TAG, "crab: full - fallen pellets do not tempt it for %.0f s more", t->cr_full);
            ESP_LOGI(TAG, "crab: %u pellets found, %u sand dollars dug up (%u paid), next find due in %.0f min of lived time (then it waits for the keeper: the light on, a touch in the last 5 min)", (unsigned)t->cr_eaten, (unsigned)t->cr_found, (unsigned)t->cr_found_paid, t->cr_find_cool / 60);
            if (tank_decor_in(t, 2)) ESP_LOGI(TAG, "crab: the castle's arch is at x %.0f", tank_decor_x(t, 2));
            if (tank_decor_in(t, 9)) ESP_LOGI(TAG, "crab: the volcano's cave is at x %.0f", tank_decor_x(t, 9));
        }
    } else if (!strcmp(c, "order")) {                 /* order [plant|castle|coral|cluster|pumpkin forward|back]: the pieces' stack, back to front; a step moves one */
        if (argc > 2) {
            int item = !strcmp(argv[1], "plant") ? 0 : !strcmp(argv[1], "castle") ? 2 : !strcmp(argv[1], "coral") ? 3 : !strcmp(argv[1], "cluster") ? 4 : !strcmp(argv[1], "pumpkin") ? 8 : !strcmp(argv[1], "volcano") ? 9 : !strcmp(argv[1], "tree") ? 12 : -1;
            if (item < 0) { ESP_LOGW(TAG, "order plant|castle|coral|cluster|pumpkin|volcano|tree forward|back"); return; }
            if (tank_decor_shift(t, item, !strcmp(argv[2], "back") ? -1 : 1)) progression_save(t);
            else ESP_LOGW(TAG, "%s: nothing to pass that way at its depth", SD_ITEMS[item].name);
        }
        int items[DECOR_SLOTS], n = tank_decor_order(t, items); char line[160] = ""; size_t l = 0;
        for (int i = 0; i < n; i++) l += snprintf(line + l, sizeof line - l, "%s%s (%s, rank %d)", i ? " < " : "", SD_ITEMS[items[i]].name,
                                                    tank_decor_z(t, items[i]) == DECOR_Z_BACK ? "behind" : tank_decor_z(t, items[i]) == DECOR_Z_FRONT ? "in front" : "among", tank_decor_rank(t, items[i]));
        ESP_LOGI(TAG, "order, back to front: %s", n ? line : "(no pieces)");
    } else if (!strcmp(c, "shot")) {                  /* shot <x0> <y0> <w> <h>: the last frame's pixels in that box, a row a line as RGB565 hex (tools: a
                                                         picture of what the glass shows, for a look the sim cannot stage - 0.3.9.4, the pumpkin's edges) */
        const uint16_t *f = device_last_frame();
        int x0 = argc > 1 ? atoi(argv[1]) : 0, y0 = argc > 2 ? atoi(argv[2]) : 0, w = argc > 3 ? atoi(argv[3]) : 120, hh = argc > 4 ? atoi(argv[4]) : 120;
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (w > 200) w = 200;
        if (x0 + w > TANK_W) w = TANK_W - x0;
        if (y0 + hh > TANK_H) hh = TANK_H - y0;
        if (!f || w <= 0 || hh <= 0) { ESP_LOGW(TAG, "shot: no frame yet, or an empty box"); return; }
        static char line[4 * 200 + 1];
        printf("\nshot %d %d %d %d\n", x0, y0, w, hh);    /* (a newline first: a log line the shot cuts into would hide the header) */
        for (int y = y0; y < y0 + hh; y++) {
            for (int x = 0; x < w; x++) { uint16_t v = f[y * TANK_W + x0 + x]; snprintf(line + 4 * x, 5, "%04x", (unsigned)((v >> 8) | (v << 8)) & 0xffffu); }   /* (the frame is byte-swapped for the panel) */
            printf("shotrow %d %s\n", y, line);
            if ((y & 7) == 7) { vTaskDelay(1); device_wdt_feed(); }   /* ~70 ms a row: a tall box never trips the watchdog */
        }
        printf("shot end\n");
    } else if (!strcmp(c, "glcheck")) {               /* glcheck: every baked moment of the grass loop against its neighbours - a pixel that differs from BOTH
                                                         while they agree with each other is a flicker (the 0.3.9.6 soak: "dark vertical lines up the fronds") */
        const int nf = render_grass_loop_n();
        int pn, pb, prow; int64_t pus; render_grass_loop_prof(&pn, &pb, &pus, &prow);
        if (nf < 3 || prow <= 0) { ESP_LOGW(TAG, "glcheck: no loop (%d moments, %d rows)", nf, prow); return; }
        const size_t pxb = (size_t)TANK_W * prow * 2, mkb = (size_t)prow * 32 * 4;
        uint16_t *b[3] = {0}; uint32_t *mk = heap_caps_malloc(mkb, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        for (int i = 0; i < 3; i++) b[i] = heap_caps_malloc(pxb, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        int *colh = heap_caps_calloc(TANK_W, sizeof(int), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);   /* (PSRAM, only while it runs: 1.8 KB of
                                                                    internal RAM held for a console tool, 2026-11-01) */
        int modh[32] = {0}; int y0 = 0, rows = 0, bad = 0; long tfl = 0, tsw = 0;
        if (!colh || !mk || !b[0] || !b[1] || !b[2]) { ESP_LOGW(TAG, "glcheck: no memory for 3 x %u KB (psram %u KB free)", (unsigned)(pxb / 1024), (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024)); goto gl_done; }
        if (!render_grass_loop_dump(nf - 1, b[0], mk, &y0, &rows) || !render_grass_loop_dump(0, b[1], mk, &y0, &rows) || rows != prow) { ESP_LOGW(TAG, "glcheck: a moment not baked (rows %d of %d)", rows, prow); goto gl_done; }
        for (int j = 0; j < nf; j++) {                /* b[j % 3] = moment j-1, b[(j+1) % 3] = j, b[(j+2) % 3] <- j+1 */
            const uint16_t *pv = b[j % 3], *cu = b[(j + 1) % 3]; uint16_t *nx = b[(j + 2) % 3];
            if (!render_grass_loop_dump((j + 1) % nf, nx, mk, &y0, &rows)) { ESP_LOGW(TAG, "glcheck: moment %d not baked", (j + 1) % nf); goto gl_done; }
            long fl = 0, sw = 0; int fx = -1, fy = -1, lx = -1, ly = -1;
            for (int r = 0; r < rows; r++) for (int x = 0; x < TANK_W; x++) {
                const size_t i = (size_t)r * TANK_W + x;
                if (cu[i] != nx[i]) sw++;
                if (cu[i] != pv[i] && cu[i] != nx[i] && pv[i] == nx[i]) { if (!fl) { fx = x; fy = y0 + r; } lx = x; ly = y0 + r; fl++; colh[x]++; modh[x & 31]++; }
            }
            tfl += fl; tsw += sw;
            if (fl) { bad++; if (bad <= 16) ESP_LOGI(TAG, "glcheck: moment %2d: %ld flicker px (%d,%d .. %d,%d), %ld px of sway to the next", j, fl, fx, fy, lx, ly, sw); }
            vTaskDelay(1);
        }
        ESP_LOGI(TAG, "glcheck: %d moments, band %d rows from %d: %ld flicker px in %d moments, sway %ld px a step on average", nf, rows, y0, tfl, bad, tsw / nf);
        { char line[200]; int o = 0; for (int m = 0; m < 32 && o < 180; m++) if (modh[m]) o += snprintf(line + o, sizeof line - o, " %d:%d", m, modh[m]); ESP_LOGI(TAG, "glcheck: flicker x mod 32 ->%s", o ? line : " none"); }
        for (int t = 0; t < 8; t++) { int bx = -1; for (int x = 0; x < TANK_W; x++) if (colh[x] > (bx < 0 ? 0 : colh[bx])) bx = x; if (bx < 0) break; ESP_LOGI(TAG, "glcheck: column %d: %d flicker px", bx, colh[bx]); colh[bx] = 0; }
    gl_done:
        free(mk); free(colh); for (int i = 0; i < 3; i++) free(b[i]);
    } else if (!strcmp(c, "rim")) {                   /* rim on|off: a piece's contact shadow falling on the fronds painted over its rim (0.3.9.4) - the look's A/B (not saved) */
        static bool rim_off;
        if (argc > 1) { rim_off = !strcmp(argv[1], "off"); render_debug_rim_off(rim_off); }
        ESP_LOGI(TAG, "rim shade: %s", rim_off ? "OFF - the fronds bright over a piece's shadow, as before 0.3.9.4" : "on - a piece's shadow falls on the fronds behind it");
    } else if (!strcmp(c, "bg")) {                    /* bg [0-7]: THE BACKGROUND (0.4.1) - stage one on the glass (saved; owned or not), or list them */
        if (argc > 1) { int b = atoi(argv[1]); if (b < 0 || b >= BG_N) { ESP_LOGW(TAG, "bg: 0..%d", BG_N - 1); return; } t->bg_now = (uint8_t)b; progression_save(t); }
        for (int b = 0; b < BG_N; b++) ESP_LOGI(TAG, "bg %d %s%s", b, bg_name(b), b == t->bg_now ? "  <- the tank's" : "");
        ESP_LOGI(TAG, "bg: the tank rebuilds on the next frame (the scene, then the grass loop in slices)");
    } else if (!strcmp(c, "tree")) {                  /* tree [on|off]: the festive tree drawn and lit or not (not saved) - the frame-rate A/B; and its season (0.4.4) */
        if (argc > 1) render_set_tree_hidden(!strcmp(argv[1], "off"));
        int all, frame; all = render_tree_px(&frame, NULL);
        ESP_LOGI(TAG, "tree: %s, %s | %s | %d px, its lights redraw %d a frame at most | the display line every 10 s has the fps and the render ms",
                 (t->sd_unlocks & SD_ITEM_TREE) ? ((t->sd_shelved & SD_ITEM_TREE) ? "on the shelf" : "in the tank") : "not bought",
                 render_tree_hidden() ? "HIDDEN - not drawn, no light" : "drawn", SD_TREE_IN_SHOP ? "this build sells it" : "this build does not sell it", all, frame);
    } else if (!strcmp(c, "pumpkin")) {               /* pumpkin [on|off]: drawn and lit or not (not saved) - the frame-rate A/B; and its season */
        if (argc > 1) render_set_pumpkin_hidden(!strcmp(argv[1], "off"));
        ESP_LOGI(TAG, "pumpkin: %s, %s | %s | the display line every 10 s has the fps and the render ms",
                 (t->sd_unlocks & SD_ITEM_PUMPKIN) ? "in the tank" : "not bought", render_pumpkin_hidden() ? "HIDDEN - not drawn, no light" : "drawn",
                 SD_PUMPKIN_IN_SHOP ? "this build sells it" : "this build does not sell it");
    } else if (!strcmp(c, "seahorse") && argc > 2 && !strcmp(argv[1], "hold")) {   /* seahorse hold plant|grass [x]: coiled on that bed's frond
                                                                                          nearest x (0.3.9.7: THE BED'S STACK - staged on the glass) */
        if (!tank_crit_in(t, SD_ITEM_SEAHORSE)) { ESP_LOGW(TAG, "no seahorse in the tank (`buy seahorse`)"); return; }
        const bool plant = !strcmp(argv[2], "plant"); const float want = argc > 3 ? (float)atof(argv[3]) : TANK_W * 0.5f;
        int bb = -1, bi = -1; float bd = 1e9f;
        for (int b = plant ? 3 : 0; b < (plant ? 4 : 3) && b < tank_veg_beds(t); b++) {
            int n; tank_veg_bed(t, b, NULL, NULL, NULL, &n);
            for (int i = 0; i < n; i++) { float fx; if (tank_veg_frond(t, b, i, &fx) <= 0 || t->veg_h[b][i] < SH_MIN_H) continue; float d = fabsf(fx - want); if (d < bd) { bd = d; bb = b; bi = i; } }
        }
        if (bb < 0 || !tank_seahorse_hold(t, bb, bi)) { ESP_LOGW(TAG, "seahorse hold: no %s frond tall enough", plant ? "sword plant" : "seagrass"); return; }
        ESP_LOGI(TAG, "seahorse holding frond %d of bed %d at %.0f,%.0f | lane %s | the bed's stack: bed %d", bi, bb, t->sh_x, t->sh_y, t->sh_front ? "FRONT" : "BACK", (int)t->sh_obed);
    } else if (!strcmp(c, "postshot")) {                     /* postshot [old|new]: a keeper's pendant (0.4, 11-01 "seahorse is holding on to the castle"):
                                                                 the volcano IN FRONT, the castle IN FRONT before it (ranked over it, its rear tower on the
                                                                 volcano), the seahorse coiled on the rear tower's cone, held there. new: drawn over the
                                                                 volcano, under the castle's front row (THE PIECE'S STACK); old: the back lane, under the
                                                                 volcano, as the keeper saw it */
        if (!t || !tank_crit_in(t, SD_ITEM_SEAHORSE) || !tank_decor_owned(t, 2) || !tank_decor_owned(t, 9)) { ESP_LOGW(TAG, "postshot: needs the seahorse, the castle and the volcano"); return; }
        if (!tank_decor_in(t, 2) || !tank_decor_in(t, 9)) { ESP_LOGW(TAG, "postshot: the castle or the volcano is on the shelf"); return; }
        const bool old = argc > 1 && !strcmp(argv[1], "old");
        const float vx = (TANK_FX0 + TANK_FX1) * 0.5f + 20;
        tank_decor_set(t, 9, vx, DECOR_Z_FRONT); tank_decor_set(t, 2, vx - 60, DECOR_Z_FRONT);
        t->decor_rank[tank_decor_slot(2)] = 2; t->decor_rank[tank_decor_slot(9)] = 1;
        render_debug_seahorse_stack_off(old);
        if (!tank_seahorse_post(t, 2, 0)) { ESP_LOGW(TAG, "postshot: no rear tower post"); return; }
        if (old) t->sh_front = t->sh_front_want = false;
        t->sh_stay = 120;
        ESP_LOGI(TAG, "postshot: the seahorse on the castle's rear tower at %.0f,%.0f over the volcano, lane %s, the %s drawing", t->sh_x, t->sh_y, t->sh_front ? "FRONT" : "BACK", old ? "OLD" : "new");
    } else if (!strcmp(c, "seahorse") && argc > 1) {  /* seahorse on|off: drawn or not (it still lives; not saved) - the frame-rate A/B */
        t->sh_hidden = !strcmp(argv[1], "off");
        ESP_LOGI(TAG, "seahorse %s (the display line every 10 s has the fps and the render ms)", t->sh_hidden ? "HIDDEN - not drawn" : "drawn");
    } else if (!strcmp(c, "coral") && argc > 1) {    /* coral <0..7|rrggbb> (its colour) | coral grow <0.12..1.25> (its growth, staged; 1 = the fan, 1.25 = the crown) */
        if (!(t->sd_unlocks & SD_ITEM_CORAL)) { ESP_LOGW(TAG, "no coral in the tank (`buy coral`)"); return; }
        if (!strcmp(argv[1], "grow") && argc > 2) {
            float g = (float)atof(argv[2]); if (g < CORAL_START) g = CORAL_START; if (g > CORAL_FULL) g = CORAL_FULL;
            t->coral_growth = g; progression_save(t);
            ESP_LOGI(TAG, "coral growth %.2f (a month to 1.00, the crown by %.2f), saved", g, CORAL_FULL); return;
        }
        uint32_t rgb = strlen(argv[1]) >= 6 ? (uint32_t)strtoul(argv[1], NULL, 16) : CORAL_PAL[atoi(argv[1]) < 0 ? 0 : atoi(argv[1]) >= CORAL_N ? CORAL_N - 1 : atoi(argv[1])];
        tank_coral_set_rgb(t, rgb); progression_save(t);
        ESP_LOGI(TAG, "coral colour %06x, saved", (unsigned)tank_coral_rgb(t));
    } else if (!strcmp(c, "fish")) {                 /* fish | fish card <n> | fish rename <n> [name] | fish sell <n>: the milestones card's buttons */
        int n = argc > 2 ? atoi(argv[2]) : -1;
        if (argc > 2 && (n < 0 || n >= t->n_fish)) { ESP_LOGW(TAG, "fish %d: the tank has 0..%d", n, t->n_fish - 1); return; }
        if (argc > 2 && !strcmp(argv[1], "card")) { touch_port_show_milestones(true); render_milestones_show_fish(t, n); ESP_LOGI(TAG, "%s's card up", t->fish[n].name); }
        else if (argc > 3 && !strcmp(argv[1], "rename")) { tank_set_name(t, n, argv[3]); progression_save(t); ESP_LOGI(TAG, "fish %d is %s now, saved", n, t->fish[n].name); }
        else if (argc > 2 && !strcmp(argv[1], "rename")) { touch_port_dismiss(); setup_begin_rename(t, n); ESP_LOGI(TAG, "renaming %s: the wheel is up (CANCEL / DONE)", t->fish[n].name); }
        else if (argc > 2 && !strcmp(argv[1], "sell")) {
            int worth = progression_fish_value(t, n); char nm[FISH_NAME_MAX + 1]; snprintf(nm, sizeof nm, "%s", t->fish[n].name);
            if (progression_sell_fish(t, n)) ESP_LOGI(TAG, "%s sold for %d: %d fish left, balance %d", nm, worth, t->n_fish, (int)t->sd_balance);
            else ESP_LOGW(TAG, "%s stays: the tank keeps %d fish, and a fry owed its welcome holds every sale", nm, FISH_KEEP_MIN);
        } else {
            for (int i = 0; i < t->n_fish; i++)
                ESP_LOGI(TAG, "fish %d: %s, %s, trust %.1f, worth %d%s", i, t->fish[i].name, STAGE_NAMES[t->fish[i].stage & 3], t->fish[i].trust,
                         progression_fish_value(t, i), progression_fish_sellable(t, i) ? "" : " (not for sale)");
            fry_req_t rq[FRY_REQ_MAX]; bool staged; int k = progression_next_fry(t, rq, &staged);
            for (int i = 0; i < k; i++) ESP_LOGI(TAG, "next fry: %s - %s %s (%s)%s", rq[i].title, rq[i].words, rq[i].words2, rq[i].progress, rq[i].met ? " MET" : "");
        }
    } else if (!strcmp(c, "sell") && argc > 1) {     /* sell plant|castle|coral|cluster: the sale back at 20% (never the snail) */
        int item = !strcmp(argv[1], "plant") ? 0 : !strcmp(argv[1], "castle") ? 2 : !strcmp(argv[1], "coral") ? 3 : !strcmp(argv[1], "cluster") ? 4 : !strcmp(argv[1], "pumpkin") ? 8 : !strcmp(argv[1], "volcano") ? 9 : !strcmp(argv[1], "tree") ? 12 : -1;
        if (item < 0) ESP_LOGW(TAG, "sell plant|castle|coral|cluster|pumpkin|volcano|tree (the snail stays)");
        else { const int back = progression_sell_value_of(t, item);   /* (before the sale: a staged piece pays for the stages it has) */
               if (progression_sell(t, item)) ESP_LOGI(TAG, "%s sold back for %d, balance %d", SD_ITEMS[item].name, back, (int)t->sd_balance);
               else ESP_LOGW(TAG, "%s: not in the tank", SD_ITEMS[item].name); }
    } else if ((!strcmp(c, "shelve") || !strcmp(c, "unshelve")) && argc > 1) {   /* shelve|unshelve plant|castle|coral|cluster|pumpkin: the decoration shelf (0.3.9) */
        int item = !strcmp(argv[1], "plant") ? 0 : !strcmp(argv[1], "castle") ? 2 : !strcmp(argv[1], "coral") ? 3 : !strcmp(argv[1], "cluster") ? 4 : !strcmp(argv[1], "pumpkin") ? 8 : !strcmp(argv[1], "volcano") ? 9 : !strcmp(argv[1], "tree") ? 12
                 : !strcmp(argv[1], "snail") ? 1 : !strcmp(argv[1], "shrimp") ? 5 : !strcmp(argv[1], "urchin") ? 6 : !strcmp(argv[1], "seahorse") ? 7 : !strcmp(argv[1], "crab") ? 10 : !strcmp(argv[1], "octopus") ? 11 : -1;   /* (the critters, 0.4.2) */
        bool off = !strcmp(c, "shelve"), crit = item >= 0 && (SD_ITEMS[item].bit & SD_CRIT_BITS);
        if (item < 0) ESP_LOGW(TAG, "%s plant|castle|coral|cluster|pumpkin|volcano|tree|snail|shrimp|urchin|seahorse|crab|octopus", c);
        else if (off ? progression_shelve(t, item) : progression_unshelve(t, item))
            ESP_LOGI(TAG, "%s %s (kept as it is%s)", SD_ITEMS[item].name, off ? "on the shelf" : crit ? "back in the tank where it was" : "back in the tank, on top of its depth",
                     off && (item == 0 || item == 3 || item == 4) ? ", still growing" : off && crit ? ", resting" : "");
        else ESP_LOGW(TAG, "%s: %s", SD_ITEMS[item].name, off ? "not in the tank" : crit && !tank_crit_room(t) ? "no room - five critters in the tank" : "not on the shelf");
    } else if ((!strcmp(c, "lock") || !strcmp(c, "unlock")) && argc > 1) {   /* lock|unlock plant|castle|coral|cluster|pumpkin|volcano: the LOCK on a piece (0.3.9) */
        int item = !strcmp(argv[1], "plant") ? 0 : !strcmp(argv[1], "castle") ? 2 : !strcmp(argv[1], "coral") ? 3 : !strcmp(argv[1], "cluster") ? 4 : !strcmp(argv[1], "pumpkin") ? 8 : !strcmp(argv[1], "volcano") ? 9 : !strcmp(argv[1], "tree") ? 12 : -1;
        bool on = !strcmp(c, "lock");
        if (item < 0) ESP_LOGW(TAG, "%s plant|castle|coral|cluster|pumpkin|volcano|tree", c);
        else if (progression_lock(t, item, on)) ESP_LOGI(TAG, "%s %s (a held finger %s)", SD_ITEMS[item].name, on ? "LOCKED in place" : "unlocked", on ? "passes it by; its page opens from the shop's MOVE" : "opens its page again");
        else ESP_LOGW(TAG, "%s: %s", SD_ITEMS[item].name, tank_decor_owned(t, item) ? (on ? "already locked" : "not locked") : "not owned");
    } else if (!strcmp(c, "cluster") && argc > 1) {  /* cluster look <0-2> | cluster grow <0..2> (1 = full size, 2 = every tentacle) */
        if (!(t->sd_unlocks & SD_ITEM_CLUSTER)) { ESP_LOGW(TAG, "no cluster in the tank (`buy cluster`)"); return; }
        if (!strcmp(argv[1], "look") && argc > 2) { tank_cluster_set_scheme(t, atoi(argv[2])); progression_save(t); ESP_LOGI(TAG, "cluster look %s, saved", CLUSTER_SCHEMES[tank_cluster_scheme(t)].name); }
        else if (!strcmp(argv[1], "grow") && argc > 2) {
            float g = (float)atof(argv[2]); if (g < CLUSTER_START + 1e-4f) g = CLUSTER_START + 1e-4f; if (g > CLUSTER_FULL) g = CLUSTER_FULL;
            t->cluster_growth = g; progression_save(t); ESP_LOGI(TAG, "cluster growth %.2f (1 = full size, %.0f = every tentacle), saved", g, CLUSTER_FULL); }
        else ESP_LOGW(TAG, "cluster look <0-2> | cluster grow <g>");
#ifdef TANK_P4
    } else if (!strcmp(c, "touch") && argc > 1 && !strcmp(argv[1], "gt")) {   /* the GT911's raw registers, ten reads */
        extern void touch_port_gt911_dump(void); touch_port_gt911_dump();
    } else if (!strcmp(c, "p4")) {                   /* p4 <mask>: the home tank's display bisect (display_port_jd9365.c) - 1 no flush, 2 no switch, 4 no PPA, 8 no scene DMA */
        extern void display_port_p4_debug(int mask); extern void device_p4_prefetch(bool on);
        int m = argc > 1 ? atoi(argv[1]) : 0;
        display_port_p4_debug(m & ~8); device_p4_prefetch(!(m & 8));
        { extern void setup_p4_band_wide(bool on); setup_p4_band_wide(m & 2048); }   /* 2048: the setup flow's bands across the whole glass again (the old look) */
#endif
    } else if (!strcmp(c, "place")) {                /* place [plant|castle|coral|cluster|pumpkin|volcano|tree] [x [behind|among|front]]: the piece's spot; no x = the page;
                                                        the plant: place plant <x> [under|over] - BEHIND / IN FRONT OF THE SEAGRASS (0.4.1) */
        int item = 0, a = 1;
        if (argc > 1 && !strcmp(argv[1], "castle")) { item = 2; a = 2; }
        else if (argc > 1 && !strcmp(argv[1], "coral")) { item = 3; a = 2; }
        else if (argc > 1 && !strcmp(argv[1], "cluster")) { item = 4; a = 2; }
        else if (argc > 1 && !strcmp(argv[1], "pumpkin")) { item = 8; a = 2; }
        else if (argc > 1 && !strcmp(argv[1], "volcano")) { item = 9; a = 2; }
        else if (argc > 1 && !strcmp(argv[1], "tree")) { item = 12; a = 2; }
        else if (argc > 1 && !strcmp(argv[1], "plant")) { a = 2; }
        const char *what = item == 2 ? "castle" : item == 3 ? "coral" : item == 4 ? "cluster" : item == 8 ? "pumpkin" : item == 9 ? "volcano" : item == 12 ? "tree" : "plant";
        if (!tank_decor_owned(t, item)) { ESP_LOGW(TAG, "no %s in the tank (`buy %s`)", what, what); return; }
        if (!tank_decor_in(t, item)) { ESP_LOGW(TAG, "the %s is on the shelf (`unshelve %s`)", what, what); return; }
        if (argc <= a) { touch_port_show_shop(false); setup_begin_place(t, item); ESP_LOGI(TAG, "placement page up (drag on the glass, DEPTH, DONE)"); return; }
        int z = tank_decor_z(t, item);
        if (item == 0) {                             /* (the plant has one depth among the pieces; its seagrass place instead) */
            if (argc > a + 1) tank_plant_set_under(t, !strcmp(argv[a + 1], "under") || !strcmp(argv[a + 1], "behind"));
            tank_decor_set(t, 0, (float)atof(argv[a]), z); progression_save(t);
            ESP_LOGI(TAG, "plant at x %.0f, %s, saved", tank_decor_x(t, 0), tank_plant_under(t) ? "BEHIND THE SEAGRASS" : "IN FRONT OF THE SEAGRASS");
            return;
        }
        if (argc > a + 1) z = !strcmp(argv[a + 1], "behind") || !strcmp(argv[a + 1], "back") ? DECOR_Z_BACK : !strcmp(argv[a + 1], "front") ? DECOR_Z_FRONT : DECOR_Z_MIDDLE;
        tank_decor_set(t, item, (float)atof(argv[a]), z); progression_save(t); z = tank_decor_z(t, item);
        ESP_LOGI(TAG, "%s at x %.0f, %s, saved", what, tank_decor_x(t, item),
                 item == 2 || item == 9 ? (z == DECOR_Z_BACK ? "BEHIND the grass" : "IN FRONT of the grass") : z == DECOR_Z_BACK ? "BEHIND the fish" : z == DECOR_Z_FRONT ? "IN FRONT of the fish" : "AMONG the fish");
    } else if (!strcmp(c, "charge")) {               /* charge [mA]: the charger live - a current tried (not saved), what the chip and the source say */
        if (argc > 1 && (!strcasecmp(argv[1], "off") || !strcasecmp(argv[1], "on")))   /* charge off|on: the charger's enable (the stop reason's proof) */
            ESP_LOGI(TAG, "charger %s: %s%s", argv[1], battery_port_set_charger(!strcasecmp(argv[1], "on")) ? "set" : "REFUSED",
                     !strcasecmp(argv[1], "off") ? " - it STAYS off through a restart: send `charge on` when done" : "");
        else if (argc > 1 && (argv[1][0] < '0' || argv[1][0] > '9')) ESP_LOGW(TAG, "charge [mA] | charge off | charge on");   /* (a word is not 0 mA) */
        else if (argc > 1) ESP_LOGI(TAG, "charge current %s mA: %s", argv[1], battery_port_set_charge_ma(atoi(argv[1])) ? "set (until the next boot)" : "REFUSED");
        battery_port_charge_report();
    } else if (!strcmp(c, "panelrail")) {           /* panelrail off: the watch's ALDO2 cut behind the pin (0.4.2 item 7's test); the 10 s check heals it */
        if (argc > 1 && !strcmp(argv[1], "off")) display_port_panel_rail_test_off();
        ESP_LOGI(TAG, "panelrail: %lu heal%s since boot", (unsigned long)display_port_panel_heals(), display_port_panel_heals() == 1 ? "" : "s");
    } else if (!strcmp(c, "pmic")) {
        if (argc > 2 && (!strcmp(argv[1], "on") || !strcmp(argv[1], "off")))
            ESP_LOGI(TAG, "rail %s %s: %s", argv[2], argv[1], battery_port_set_rail(argv[2], !strcmp(argv[1], "on")) ? "ok" : "REFUSED");
        else if (argc > 1 && !strcmp(argv[1], "trim")) battery_port_trim_rails();
        else battery_port_dump();
    } else if (!strcmp(c, "grasscache")) {           /* grasscache [0|1] [ms]: the back grass from a cached scene, rebuilt every ms (2026-10-24, not saved) */
        if (argc > 1) render_set_grass_cache_on(atoi(argv[1]) != 0, argc > 2 ? atoi(argv[2]) : 0);
        ESP_LOGI(TAG, "grasscache: %s, every %d ms", render_grass_cache_on() ? "ON" : "off", render_grass_cache_ms());
#ifdef TANK_P4
    } else if (!strcmp(c, "split")) {                /* split [on|off]: THE GRASS ON TWO CORES (p4-perf 0.4.3) - the A/B; not saved */
        if (argc > 1) render_split_on(strcmp(argv[1], "off") != 0);
        ESP_LOGI(TAG, "split: the back grass on %s (last split at x %d)", render_split_is_on() ? "TWO cores" : "one core", render_split_x());
#endif
    } else if (!strcmp(c, "gfx")) {                  /* gfx [low|medium|high]: GRAPHICS' QUALITY, saved as the GRAPHICS page saves it (main's settings handler); the render takes it up at its next frame */
        if (argc > 1) { const int was = render_gfx_level(); render_set_gfx_level(!strcmp(argv[1], "low") || !strcmp(argv[1], "1") ? RENDER_GFX_LOW : !strcmp(argv[1], "medium") || !strcmp(argv[1], "2") ? RENDER_GFX_MEDIUM : RENDER_GFX_HIGH);
                        touch_port_push_setting(SET_TAP_GFX, render_gfx_level()); if (render_gfx_page() && was != render_gfx_level()) render_gfx_owe(t); }   /* (saved by main, as the page's tap is: the page then shows what is stored) */
        ESP_LOGI(TAG, "gfx: %s%s", render_gfx_name(), argc > 1 ? " (saved, as the GRAPHICS page saves it)" : "");
    } else if (!strcmp(c, "vignette")) {             /* vignette [on|off]: the VIGNETTE, saved as the GRAPHICS page saves it; the render takes it up at its next frame */
        if (argc > 1) { const bool was = render_vignette(); render_set_vignette(strcmp(argv[1], "off") && strcmp(argv[1], "0")); touch_port_push_setting(SET_TAP_VIG, render_vignette());
                        if (render_gfx_page() && was != render_vignette()) render_gfx_owe(t); }   /* (the GRAPHICS page up, as `gfxpage` puts it: ONE MOMENT, as its tap gives - the bench's way to time it) */
        ESP_LOGI(TAG, "vignette: %s%s", render_vignette() ? "ON" : "OFF", argc > 1 ? " (saved, as the GRAPHICS page saves it)" : "");
    } else if (!strcmp(c, "gfxpage")) {              /* gfxpage [off]: the settings page up on its GRAPHICS face (BACK, then CLOSE, end it); off: the settings page itself */
        bool on = argc < 2 || strcmp(argv[1], "off");
        touch_port_show_settings(true); render_gfx_page_show(on);
        ESP_LOGI(TAG, "settings page up%s | quality %s, vignette %s", on ? " on its GRAPHICS page" : "", render_gfx_name(), render_vignette() ? "ON" : "OFF");
    } else if (!strcmp(c, "grassloop")) {            /* grassloop [on|off]: the back grass from the loop (0.3.9.3, render.c THE GRASS LOOP; not saved) */
        if (argc > 1) device_grass_loop_on(!strcmp(argv[1], "on"));   /* (under the render lock: a core-1 slice may be mid-bake) */
        ESP_LOGI(TAG, "grassloop: %s", render_grass_loop_is_on() ? "ON" : "off");
#ifndef TANK_P4   /* (the big screens keep no black box in 0.4.3: blackbox.h) */
    } else if (!strcmp(c, "blackbox")) {             /* blackbox [all] | blackbox recover | blackbox test rwdt|panic: THE BLACK BOX (0.4.3, blackbox.h) */
        if (argc > 2 && !strcmp(argv[1], "test")) device_blackbox_test(argv[2]);
        else if (argc > 1 && !strcmp(argv[1], "recover")) ESP_LOGI(TAG, "I2C bus recovery by hand: the PMIC read %s", i2c_guard_recover("by hand (director)") ? "answered" : "failed (or a line is still held: the recovery's line says)");
        else blackbox_print(argc > 1 && !strcmp(argv[1], "all"));
#if PT_I2C_FAULT
    } else if (!strcmp(c, "i2cfault")) {             /* i2cfault sda|scl MS [ADDR [DELAY_US [SKIP]]] | i2cfault probe ADDR: a bus line held low (bench builds only, docs/i2c-044-bench.md) */
        if (argc > 2 && !strcmp(argv[1], "probe")) i2c_guard_fault_probe((uint8_t)strtol(argv[2], NULL, 0));
        else if (argc > 2) i2c_guard_fault(!strcmp(argv[1], "sda"), atoi(argv[2]), argc > 3 ? (uint8_t)strtol(argv[3], NULL, 0) : 0, argc > 4 ? atoi(argv[4]) : 0, argc > 5 ? atoi(argv[5]) : 0);
        else ESP_LOGI(TAG, "i2cfault sda|scl MS [ADDR [DELAY_US [SKIP]]] | i2cfault probe ADDR");
#endif
#else
    } else if (!strcmp(c, "blackbox")) {             /* (0.4.4, the big screens) the run before's breadcrumb (blackbox_p4.c) */
        blackbox_print(false);
#endif
    } else if (!strcmp(c, "wdt")) {                  /* wdt [hang]: THE WATCHDOG (0.4) - the longest the tank task went unfed; `wdt hang` hangs it (the chip restarts) */
        device_wdt(argc > 1 && !strcmp(argv[1], "hang"));
    } else if (!strcmp(c, "bakecap")) {              /* bakecap [MS]: the grass bake's share of core 1 within one decision (0 = none; not saved) */
        device_bake_cap(argc > 1 ? atoi(argv[1]) : -1);
    } else if (!strcmp(c, "stacks")) {               /* stacks: each task's stack never used (tank, bake, advisor), the heaps */
        device_stacks();
    } else if (!strcmp(c, "psramhold")) {            /* psramhold KB|0: PSRAM held back in 256 KB pieces, as a boot holds it (0.4: the grass loop's retry, tried by hand) */
        static void *held[48]; static int nheld;
        int want = argc > 1 ? atoi(argv[1]) / 256 : -1;
        if (want >= 0) {
            while (nheld > want) heap_caps_free(held[--nheld]);
            while (nheld < want && nheld < 48 && (held[nheld] = heap_caps_malloc(256 * 1024, MALLOC_CAP_SPIRAM))) nheld++;
        }
        ESP_LOGI(TAG, "psramhold: %d KB held, %u KB free", nheld * 256, (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));
    } else if (!strcmp(c, "vegthin")) {              /* vegthin 0|1: a COST PROBE - every third grass frond not drawn (the tank still has it) */
        extern int g_veg_thin; if (argc > 1) g_veg_thin = atoi(argv[1]);
        ESP_LOGI(TAG, "vegthin: %d", g_veg_thin);
    } else if (!strcmp(c, "vegstep")) {              /* vegstep [1|2]: the grass row by row, or in row pairs (2026-10-24, not saved) */
        if (argc > 1) render_set_veg_step(atoi(argv[1]));
        ESP_LOGI(TAG, "vegstep: %d (%s)", render_veg_step(), render_veg_step() == 2 ? "row pairs: ~half the spans" : "row by row");
    } else if (!strcmp(c, "vegbench")) {             /* vegbench: a bed's fronds 20x, with and without the stores (CPU vs PSRAM) */
        uint16_t *buf = heap_caps_malloc((size_t)TANK_W * TANK_H * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!buf) { ESP_LOGW(TAG, "vegbench: no RAM"); return; }
        for (int b = 0; b < tank_veg_beds(t); b++) { int64_t fu, du[3]; int sp; render_veg_bench(t, buf, b, esp_timer_get_time, &fu, du, &sp);
            ESP_LOGI(TAG, "vegbench: bed %d: %d spans: full %.2f us/span | no stores %.2f | no stores, no vignette %.2f | no span_final at all %.2f", b, sp, sp ? fu / (float)sp : 0, sp ? du[0] / (float)sp : 0, sp ? du[1] / (float)sp : 0, sp ? du[2] / (float)sp : 0); }
        free(buf);
    } else if (!strcmp(c, "membench")) {             /* membench: what a store costs in PSRAM vs internal RAM (2026-10-23: is the grass pixel-bound?) */
        uint16_t *ps = heap_caps_malloc(512 * 1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT), *in = heap_caps_malloc(8 * 1024, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);   /* (internal RAM is tight: 8 KB) */
        if (!ps || !in) { ESP_LOGW(TAG, "membench: no RAM"); free(ps); free(in); return; }
        volatile uint16_t *vp = ps, *vi = in; int64_t t0, t1; uint32_t sum = 0;
        t0 = esp_timer_get_time(); for (int i = 0; i < 65536; i++) vp[i] = (uint16_t)i; t1 = esp_timer_get_time();
        ESP_LOGI(TAG, "membench: 64k sequential 16-bit stores to PSRAM: %lld us", t1 - t0);
        t0 = esp_timer_get_time(); for (int i = 0; i < 65536; i++) vp[(i * 331) & 0x3ffff] = (uint16_t)i; t1 = esp_timer_get_time();
        ESP_LOGI(TAG, "membench: 64k scattered 16-bit stores to PSRAM (a line each): %lld us", t1 - t0);
        t0 = esp_timer_get_time(); for (int i = 0; i < 16384; i++) { uint32_t o = (i * 331) & 0x3fffc; vp[o] = 1; vp[o + 1] = 2; vp[o + 2] = 3; vp[o + 3] = 4; } t1 = esp_timer_get_time();
        ESP_LOGI(TAG, "membench: 16k scattered 4-px spans to PSRAM (64k stores): %lld us", t1 - t0);
        t0 = esp_timer_get_time(); for (int i = 0; i < 65536; i++) sum += vp[(i * 331) & 0x3ffff]; t1 = esp_timer_get_time();
        ESP_LOGI(TAG, "membench: 64k scattered 16-bit loads from PSRAM: %lld us (%u)", t1 - t0, (unsigned)sum);
        t0 = esp_timer_get_time(); for (int i = 0; i < 65536; i++) sum += vp[i]; t1 = esp_timer_get_time();
        ESP_LOGI(TAG, "membench: 64k sequential 16-bit loads from PSRAM: %lld us (%u)", t1 - t0, (unsigned)sum);
        t0 = esp_timer_get_time(); for (int i = 0; i < 65536; i++) vi[(i * 331) & 0xfff] = (uint16_t)i; t1 = esp_timer_get_time();
        ESP_LOGI(TAG, "membench: 64k scattered 16-bit stores to internal RAM: %lld us", t1 - t0);
        t0 = esp_timer_get_time(); for (int i = 0; i < 16384; i++) { uint32_t o = (i * 331) & 0xffc; vi[o] = 1; vi[o + 1] = 2; vi[o + 2] = 3; vi[o + 3] = 4; } t1 = esp_timer_get_time();
        ESP_LOGI(TAG, "membench: 16k scattered 4-px spans to internal RAM: %lld us", t1 - t0);
        free(ps); free(in);
    } else if (!strcmp(c, "bright") && argc > 1) {
        int v = atoi(argv[1]); if (v < 0) v = 0; if (v > 255) v = 255;
        display_port_set_brightness((uint8_t)v);
        ESP_LOGI(TAG, "brightness %d/255", v);
#ifdef TANK_P4
    } else if (!strcmp(c, "bldty") && argc > 1) {   /* the big screens: raw LED duty 0..1023, no floor (0.4.4) - the threshold's measure */
        display_port_backlight_raw(atoi(argv[1]));
        ESP_LOGI(TAG, "backlight duty %d/1023 (floor %u; the slider or the light puts the level back)", atoi(argv[1]), (unsigned)BL_FLOOR);
#endif
    } else if (!strcmp(c, "clock")) {
        device_clock_log();
    } else if (!strcmp(c, "sleepcfg")) {
        int m = device_sleep_cfg(argc > 1 ? atoi(argv[1]) : -1);
        ESP_LOGI(TAG, "sleepcfg %d: the deep sleep turns off%s%s%s%s%s (1 touch chip asleep, 2 panel deep standby, 4 IMU clock, 8 QSPI lines held low; 0 = as the first night)",
                 m, m & 1 ? " +touch" : "", m & 2 ? " +panel" : "", m & 4 ? " +imu" : "", m & 8 ? " +qspi held low" : "", m ? "" : " nothing extra");
    } else if (!strcmp(c, "deepsleep")) {
        int n = argc > 1 ? atoi(argv[1]) : 0;
        ESP_LOGI(TAG, "%s - the USB port vanishes until the wake", n > 0 ? "5 s grace, then deep sleep with the timer" : "the keeper's sleep: the grace, then power-off (the PWR key boots it)");
        vTaskDelay(pdMS_TO_TICKS(50));
        device_sleep(n);
#if defined(TANK_P4) && !defined(TANK_TAB5_HW) && defined(TANK_POWER_BENCH)   /* (bench builds only: PT_POWER_BENCH=1) */
    } else if (!strcmp(c, "p4sleep") && argc > 1) {   /* (0.4.4 bench) p4sleep deep S | light [S] [keepc6]: the Waveshare boards' sleep, measured */
        extern void device_p4_sleep(bool deep, int secs, bool keep_c6);
        const bool deep = !strcmp(argv[1], "deep");
        device_p4_sleep(deep, argc > 2 ? atoi(argv[2]) : 0, (argc > 3 && !strcmp(argv[3], "keepc6")) || (argc > 2 && !strcmp(argv[2], "keepc6")));
#endif
#if defined(TANK_TAB5_HW) && defined(TANK_POWER_BENCH)
    } else if (!strcmp(c, "tab5off")) {                /* (0.4.4) the Tab5 switched off by its power controller; N > 0: the clock chip's alarm wakes it in N min */
        extern void device_tab5_off(int minutes);
        device_tab5_off(argc > 1 ? atoi(argv[1]) : 0);
#endif
    } else if (!strcmp(c, "keytime")) {
        int n = argc > 1 ? atoi(argv[1]) : 15; if (n < 1) n = 1; if (n > 60) n = 60;
        battery_port_key_trace(n);
    } else if (!strcmp(c, "pwrpin")) {               /* the round board's PWR-key sense line (GPIO 3): its level for N s, a line per change */
        const int sense = board_pwr_sense_pin();
        if (sense < 0) { ESP_LOGI(TAG, "pwrpin: this board has no PWR sense line"); return; }
        int n = argc > 1 ? atoi(argv[1]) : 10; if (n < 1) n = 1; if (n > 60) n = 60;
        gpio_config_t in = { .pin_bit_mask = 1ULL << sense, .mode = GPIO_MODE_INPUT };
        gpio_config(&in);
        int last = gpio_get_level(sense), boot = gpio_get_level(GPIO_NUM_0), changes = 0; int64_t t0 = esp_timer_get_time(), tl = t0;
        ESP_LOGI(TAG, "pwrpin: GPIO %d reads %d at rest, BOOT (GPIO 0) %d - press either key in the next %d s (nothing sleeps)", sense, last, boot, n);
        while (esp_timer_get_time() - t0 < (int64_t)n * 1000000) {
            int v = gpio_get_level(sense), b = gpio_get_level(GPIO_NUM_0); int64_t now = esp_timer_get_time();
            if (v != last) { ESP_LOGI(TAG, "pwrpin: sense %d -> %d after %d ms", last, v, (int)((now - tl) / 1000)); last = v; tl = now; changes++; }
            if (b != boot) { ESP_LOGI(TAG, "pwrpin: BOOT key %s (t %d ms)", b ? "released" : "PRESSED", (int)((now - t0) / 1000)); boot = b; }
            int k = battery_port_key_poll();             /* the presses it watches are not sleep presses */
            if (k) ESP_LOGI(TAG, "pwrpin: the PMIC saw a %s PWR press (t %d ms)", k == 2 ? "long" : "short", (int)((now - t0) / 1000));
            vTaskDelay(pdMS_TO_TICKS(2));
        }
        while (battery_port_key_poll()) { }
        ESP_LOGI(TAG, "pwrpin: over, %d changes, reads %d", changes, last);
    } else if (!strcmp(c, "poweroff")) {
        ESP_LOGI(TAG, "power-off now (the PWR key or USB boots it) - the USB port vanishes");
        vTaskDelay(pdMS_TO_TICKS(50));
        device_poweroff();
    } else if (!strcmp(c, "snd")) {
        /* snd <cue> [pitch_q8] | snd off|quiet|normal | snd vol <0..100> | snd stop <cue> | snd list | snd settle <codec ms> <amp ms> | snd idle <s> */
        if (argc < 2 || !strcmp(argv[1], "list")) {
            ESP_LOGI(TAG, "audio %s, volume %d%% (0 off), imu motion %d (%s)", audio_port_state(), audio_port_volume(), imu_port_motion(), imu_port_moving() ? "moving" : "still");
            for (int i = 0; i < SND_COUNT; i++)
                ESP_LOGI(TAG, "  %-13s %s%s", SND_CUES[i].name, SND_CUES[i].n_var ? "ready" : "deferred", SND_CUES[i].loop ? " (loop)" : "");
        } else if (!strcmp(argv[1], "off") || !strcmp(argv[1], "quiet") || !strcmp(argv[1], "normal")) {
            audio_port_set_volume(audio_volume_from_level(!strcmp(argv[1], "off") ? 0 : !strcmp(argv[1], "quiet") ? 1 : 2));
        } else if (!strcmp(argv[1], "vol") && argc > 2) {
            audio_port_set_volume(atoi(argv[2]));
        } else if (!strcmp(argv[1], "stop") && argc > 2) {
            int id = audio_cue_by_name(argv[2]); if (id >= 0) audio_port_stop(id); else ESP_LOGW(TAG, "no cue %s", argv[2]);
        } else if (!strcmp(argv[1], "settle") && argc > 3) {
            audio_port_tune(atoi(argv[2]), atoi(argv[3]), 0); ESP_LOGI(TAG, "snd settle %s %s", argv[2], argv[3]);
        } else if (!strcmp(argv[1], "idle") && argc > 2) {          /* 0 = warm while awake, N = auto-off after N s of silence */
            audio_port_tune(-1, -1, atoi(argv[2])); ESP_LOGI(TAG, "snd idle %s", argv[2]);
        } else if (!strcmp(argv[1], "battery")) {
            notice_low_battery(); ESP_LOGI(TAG, "low-battery notice queued");
        } else {
            int id = audio_cue_by_name(argv[1]);
            if (id < 0) { ESP_LOGW(TAG, "no cue %s (snd list)", argv[1]); return; }
            audio_port_play(id, argc > 2 ? atoi(argv[2]) : AUDIO_PITCH_ONE);
            ESP_LOGI(TAG, "snd %s%s", argv[1], SND_CUES[id].n_var ? "" : " (deferred: silent)");
        }
    } else if (!strcmp(c, "crew")) {                          /* the Hatchery Crew (0.4.1): this board's code and the last crew answer */
        char code[NET_CODE_LEN + 1];
        if (net_port_board_code(code)) ESP_LOGI(TAG, "crew: board code %s, %s", code, net_port_crew() ? "HATCHERY CREW" : "not crew (or never asked)");
        else ESP_LOGW(TAG, "crew: no board code (the store would not take it)");
    } else if (!strcmp(c, "codec")) {
        codec_port_dump();
    } else if (!strcmp(c, "batlog")) {
        if (argc > 1 && !strcmp(argv[1], "clear")) { batlog_clear(); ESP_LOGI(TAG, "battery log cleared"); }
        else batlog_print();
    } else if (!strcmp(c, "level") && argc > 1) {
        if (!brightness_set_level(atoi(argv[1]))) ESP_LOGW(TAG, "level is 5 .. 100 in steps of 5");
    } else if (!strcmp(c, "bowl")) {
        /* THE TRAVEL BOWL (0.4.2, docs/move-fish-0.4.2.md): `bowl` says who waits; `bowl put <fish>` puts a fish in it (the
           keeper's own rules: the answer says why not); `bowl in` lets it into the tank on the glass; `bowl card` brings up
           <NAME> IS WAITING; `bowl ask <fish>` the card MOVE opens for it (or why it stays) */
        static const char *const WHY[] = { "done", "no such fish / the bowl is empty", "THE LAST TWO FISH STAY", "the fry is not named yet", "THE BOWL HAS another fish",
                                           "it is next door or at a door", "it is being given", "THIS TANK IS FULL", "it CAN'T LIVE HERE (the wrong habitat)", "the flash refused the write",
                                           "this tank's gift or swap note still stands", "it is in a swap" };
        _Static_assert(sizeof WHY / sizeof WHY[0] == BOWL_NO_SWAP + 1, "a line for every BOWL_NO_*");
        if (argc < 2) { ESP_LOGI(TAG, "bowl: %s%s", progression_bowl_uid() ? progression_bowl_name() : "empty", progression_bowl_has() ? " is waiting" : progression_bowl_uid() ? " (on its way into a tank: settles at that tank's next save or boot)" : ""); return; }
        if (!strcasecmp(argv[1], "put") && argc > 2) {
            int who = find_fish(t, argv[2]); if (who < 0) { ESP_LOGW(TAG, "no fish '%s'", argv[2]); return; }
            int r = progression_move_out(t, who); ESP_LOGI(TAG, "bowl put %s: %s", argv[2], WHY[r]);
        } else if (!strcasecmp(argv[1], "in")) { int r = progression_bowl_let_in(t); ESP_LOGI(TAG, "bowl in: %s", WHY[r]); }
        else if (!strcasecmp(argv[1], "card")) { render_bowl_card(t); ESP_LOGI(TAG, "bowl card: %s", progression_bowl_has() ? "up" : "the bowl is empty"); }
        else if (!strcasecmp(argv[1], "ask") && argc > 2) {
            int who = find_fish(t, argv[2]); if (who < 0) { ESP_LOGW(TAG, "no fish '%s'", argv[2]); return; }
            render_move_tap(t, who); ESP_LOGI(TAG, "bowl ask %s: %s", argv[2], WHY[progression_move_why(t, who)]);
        } else ESP_LOGW(TAG, "bowl | bowl put <fish> | bowl in | bowl card | bowl ask <fish>");
    } else if (!strcmp(c, "reset")) {
        if (argc < 2) { touch_port_confirm_open(); return; }
        /* (0.4.2) the prompt's pages, staged by name: `reset choose | tank | erase [wifi] | hold [wifi] [PCT]` - PCT: the hold's
           bar drawn that full (a picture: it never erases; a finger on the glass takes the hold over). `reset yes` is RESET
           THIS TANK's YES, as always; ERASE EVERYTHING has no command: it is only ever the hold on the glass */
        int pg = !strcasecmp(argv[1], "choose") ? RESET_PG_CHOOSE : !strcasecmp(argv[1], "tank") ? RESET_PG_TANK
               : !strcasecmp(argv[1], "erase") ? RESET_PG_ERASE : !strcasecmp(argv[1], "hold") ? RESET_PG_HOLD : !strcasecmp(argv[1], "refused") ? RESET_PG_REFUSED
               : !strcasecmp(argv[1], "erasing") ? RESET_PG_ERASING : 0;   /* (erasing: the page alone, never armed - nothing is erased; a tap, `reset no` or its 20 s take it down) */
        if (pg) {
            touch_port_confirm_open_page(pg);
            for (int a = 2; a < argc; a++) {
                if (!strcasecmp(argv[a], "wifi")) render_reset_set_wifi(true);
                else if (pg == RESET_PG_HOLD) { int pct = atoi(argv[a]); render_reset_set_hold((pct < 0 ? 0 : pct > 95 ? 95 : pct) / 100.0f); }
            }
            ESP_LOGI(TAG, "reset prompt: page %s staged%s", argv[1], render_reset_wifi() ? " (ALSO FORGET WI-FI ticked)" : "");
            return;
        }
        int ans = !strcasecmp(argv[1], "yes") ? 1 : !strcasecmp(argv[1], "no") ? -1 : 0;
        if (!ans) { ESP_LOGW(TAG, "reset [yes|no|choose|tank|erase [wifi]|hold [wifi] [PCT]|refused|erasing]"); return; }
        if (!touch_port_confirm_answer(ans)) ESP_LOGW(TAG, "no reset prompt is up (`reset` first)");
        else ESP_LOGI(TAG, "reset prompt: %s", ans > 0 ? "YES - the tank task wipes it this frame" : "NO");
#ifdef TANK_P4                                   /* (the big screens' bench: an overlay on cue, a staged tank of swimmers) */
    } else if (!strcmp(c, "card")) {                 /* card <fish|idx>|off: a fish's stats card up, as a tap on it (the bench: an overlay on cue) */
        int who = argc > 1 && strcmp(argv[1], "off") ? find_fish(t, argv[1]) : -1;
        touch_port_select(who, esp_timer_get_time());
        ESP_LOGI(TAG, "stats card %s%s", who >= 0 ? "up: " : "down", who >= 0 ? t->fish[who].name : "");
#endif
    } else if (!strcmp(c, "setup")) {
#ifdef TANK_P4
        if (argc > 1 && (!strcmp(argv[1], "next") || !strcmp(argv[1], "back"))) {     /* a page on, or back, as a tap on NEXT / BACK (the bench) */
            if (!setup_active()) { ESP_LOGW(TAG, "no setup flow is up (`setup` first)"); return; }
            setup_activate(t, argv[1][0] == 'n' ? SETUP_HIT_NEXT : SETUP_HIT_BACK);
            ESP_LOGI(TAG, "setup: page %d%s", setup_page(), setup_active() ? "" : " (the flow is over)");
        } else
#endif
        if (argc > 1 && !strcmp(argv[1], "off")) { setup_cancel(t); ESP_LOGI(TAG, "setup panel dropped%s", progression_setup_pending() || progression_newborn() >= 0 ? " (still owed: it returns at the next boot)" : ""); }
        else if (argc > 1 && !strcmp(argv[1], "done")) {   /* setup done: every welcome owed given, as if named on the glass (staging) */
            setup_cancel(t); int n = 0;
            while (progression_newborn() >= 0 && n < N_FISH_MAX) { progression_newborn_done(t); n++; }
            progression_save(t); ESP_LOGI(TAG, "setup: %d welcome(s) owed given; none owed now", n);
        }
        else { setup_begin(t); ESP_LOGI(TAG, "setup: welcome page up (tap through on the glass)"); }
    } else if (!strcmp(c, "battery")) {              /* battery <pct> [charging|full|plugged]|real|page [off]: a staged gauge, the page */
        if (argc > 1 && !strcmp(argv[1], "page")) {
            bool on = !(argc > 2 && !strcmp(argv[2], "off"));
            touch_port_show_battery(on); ESP_LOGI(TAG, "battery page %s", on ? "up (any tap closes it; 30 s by itself)" : "closed");
        } else if (argc > 1 && strcmp(argv[1], "real")) {
            int st = argc > 2 ? (!strcmp(argv[2], "charging") ? BAT_CHARGING : !strcmp(argv[2], "full") ? BAT_FULL : !strcmp(argv[2], "plugged") ? BAT_PLUGGED : BAT_ON_BATTERY) : BAT_ON_BATTERY;
            device_fake_battery(atoi(argv[1]), st);
            ESP_LOGI(TAG, "gauge STAGED at %d%% %s (`battery real` ends it)", atoi(argv[1]),
                     st == BAT_CHARGING ? "CHARGING: the bolt, the sweep, the pill for a few seconds" : st == BAT_FULL ? "on the cable, FULL: the bolt, still"
                     : st == BAT_PLUGGED ? "on the cable, NOT CHARGING: the gray bolt" : "on battery (10 or less: the notice, the cue, the pill stays up)");
        } else if (argc > 1) { device_fake_battery(-1, BAT_ON_BATTERY); ESP_LOGI(TAG, "the real gauge (battery <pct> [charging|full|plugged] stages one)"); }
        else device_battery_log();
    } else if (!strcmp(c, "kbd")) {                  /* the name page's rejected designs, to be shown: kbd wheel|grid|pages */
        if (argc > 1) setup_set_keyboard(!strcmp(argv[1], "grid") ? SETUP_KBD_GRID : !strcmp(argv[1], "pages") ? SETUP_KBD_PAGES : SETUP_KBD_WHEEL);
        ESP_LOGI(TAG, "name page: %s", setup_keyboard() == SETUP_KBD_GRID ? "GRID (the first cut: 7 x 4 keys on a panel)" :
                 setup_keyboard() == SETUP_KBD_PAGES ? "PAGES (the second: half the alphabet, big keys)" : "the letter wheel");
    } else if (!strcmp(c, "wheel")) {                /* THE WHEEL'S FEEL (0.4.2, setup.c): wheel [hold <ms>] [reach <px>|row] [slop <px>] - tried on the glass */
        for (int a = 1; a < argc; a += 2) {
            const char *v = a + 1 < argc ? argv[a + 1] : NULL;
            bool num = v && v[0] >= '0' && v[0] <= '9';
            if (!strcmp(argv[a], "hold") && num) setup_wheel_tune(atoi(v), -1, -1);
            else if (!strcmp(argv[a], "reach") && (num || (v && !strcmp(v, "row")))) setup_wheel_tune(-1, num ? atoi(v) : 999, -1);
            else if (!strcmp(argv[a], "slop") && num) setup_wheel_tune(-1, -1, atoi(v));
            else ESP_LOGW(TAG, "wheel: '%s %s' not taken (wheel [hold <ms>] [reach <px>|row] [slop <px>])", argv[a], v ? v : "");
        }
        int hold, reach, slop; setup_wheel_tuning(&hold, &reach, &slop);
        if (reach >= 999) ESP_LOGI(TAG, "wheel: hold %d ms (the whole row), slop %d px", hold, slop);
        else ESP_LOGI(TAG, "wheel: hold %d ms (reach %d px into a neighbour), slop %d px", hold, reach, slop);
    } else if (!strcmp(c, "view")) {                 /* the round board: view fit|full - the frame at 4/5 inside the circle, or px for px with the corners cropped */
        if (!board_is_round()) { ESP_LOGI(TAG, "view: not the round board"); return; }
        if (argc > 1) display_port_set_view(!strcmp(argv[1], "full") ? DISPLAY_VIEW_FULL : DISPLAY_VIEW_FIT);
        ESP_LOGI(TAG, "view: %s", display_port_view() == DISPLAY_VIEW_FULL ? "FULL (px for px, the circle crops the corners)" : "FIT (4/5, the whole frame inside the circle)");
    } else if (!strcmp(c, "madctl")) {               /* the square: madctl <hex> - the panel's orientation register, tried live (00 60 A0 C0 ...) */
        if (!board_is_square()) { ESP_LOGI(TAG, "madctl: not the square"); return; }
        if (argc > 1) display_port_set_madctl((uint8_t)strtol(argv[1], NULL, 16));
        ESP_LOGI(TAG, "madctl: 0x%02x", display_port_madctl());
    } else if (!strcmp(c, "touch")) {
        if (argc > 2 && !strcmp(argv[1], "bias")) touch_port_set_bias(atoi(argv[2]));
        if (argc > 2 && !strcmp(argv[1], "mirror")) touch_port_set_mirror(atoi(argv[2]));   /* the CST92xx boards: bit 0 x, bit 1 y, bit 2 swap */
        if (argc > 2 && !strcmp(argv[1], "log")) { touch_port_set_log(!strcmp(argv[2], "on")); ESP_LOGI(TAG, "touch log %s (a line per press, at its release)", argv[2]); }
        if (argc > 2 && !strcmp(argv[1], "lift")) touch_port_set_lift(atoi(argv[2]), -1);
        if (argc > 2 && !strcmp(argv[1], "said")) touch_port_set_lift(0, !strcmp(argv[2], "on"));
        ESP_LOGI(TAG, "touch bias %d px (reported y - %d)", touch_port_bias(), touch_port_bias());
        if (board_is_round() || board_is_square()) ESP_LOGI(TAG, "touch lift: %d ms of silence, a \"no finger\" report lifts at once: %s; mirror %d (bit 0 x, bit 1 y, bit 2 swap)", touch_port_lift_ms(), touch_port_lift_said() ? "on" : "off", touch_port_mirror());
        int x0, x1, y0, y1; touch_port_raw_seen(&x0, &x1, &y0, &y1);
        if (x1 >= x0) ESP_LOGI(TAG, "touch raw seen since boot: x %d..%d of 0..%d, y %d..%d of 0..%d (scrub the four walls first: the stroke's reach assumes the full span)", x0, x1, TANK_W - 1, y0, y1, TANK_H - 1);
    } else if (!strcmp(c, "name") && argc > 2) {
        int who = find_fish(t, argv[1]); if (who < 0) { ESP_LOGW(TAG, "no fish '%s'", argv[1]); return; }
        tank_set_name(t, who, argv[2]); progression_save(t);
        ESP_LOGI(TAG, "fish %d is now %s (saved)", who, t->fish[who].name);
    } else if (!strcmp(c, "save")) {
        progression_save(t); ESP_LOGI(TAG, "saved");
    } else if (!strcmp(c, "lab")) {               /* lab [buy|open|close|page body|fins|colors|name|tube|pour|wiggle on|off|live on|off]: THE FISH LAB (0.4.3) */
        const char *a = argc > 1 ? argv[1] : "show", *b = argc > 2 ? argv[2] : "";
        if (!strcmp(a, "buy")) { t->sd_unlocks |= SD_ITEM_LAB; progression_save(t); ESP_LOGI(TAG, "lab: unlocked (no sand dollars taken)"); }
        else if (!strcmp(a, "open")) { touch_port_show_shop(false); touch_port_show_milestones(false); setup_begin_lab(t);
                                       ESP_LOGI(TAG, "lab: %s", setup_is_lab() ? "open on BODY" : "not opened (not owned, a page is up, or no room)"); }
        else if (!strcmp(a, "close")) { if (setup_is_lab()) setup_cancel(t); ESP_LOGI(TAG, "lab: closed, nothing spent"); }
        else if (!strcmp(a, "page")) {
            static const char *const PG[5] = { "body", "fins", "colors", "name", "tube" };
            int k = 0; while (k < 5 && strcmp(b, PG[k])) k++;
            if (k == 5 || !setup_is_lab()) ESP_LOGW(TAG, "lab page body|fins|colors|name|tube (with the lab open)");
            else { setup_lab_goto(t, SETUP_PG_LAB_BODY + k); ESP_LOGI(TAG, "lab: page %s", PG[k]); }
        }
        else if (!strcmp(a, "pour")) { const int n = t->n_fish; if (setup_is_lab()) { setup_lab_goto(t, SETUP_PG_LAB_TUBE); setup_activate(t, SETUP_HIT_POUR); }
                                       ESP_LOGI(TAG, "lab: %s", t->n_fish > n ? "the fry dropped in" : "no fry (the lab shut, no room, or short of a fry)"); }
        else if (!strcmp(a, "wiggle")) { setup_debug_lab_wiggle(!strcmp(b, "on")); ESP_LOGI(TAG, "lab: a handle %s", !strcmp(b, "on") ? "dragged to and fro by itself" : "at rest"); }
        else if (!strcmp(a, "live")) { setup_debug_lab_live(!strcmp(b, "on")); ESP_LOGI(TAG, "lab: %s", !strcmp(b, "on") ? "over the LIVE TANK, whole every frame (as first built)" : "the black page, held"); }
        else { int bn, wn; render_lab_page_counts(&bn, &wn);
               ESP_LOGI(TAG, "lab: %s, %s%s | frames: %d the boxes alone, %d whole", progression_lab_owned(t) ? "owned" : "not owned", setup_is_lab() ? "open" : "shut",
                        setup_lab_black() ? " (black page)" : "", bn, wn); }
    } else if (!strcmp(c, "stash")) {
        if (nvs_has("bk")) { ESP_LOGW(TAG, "a stash is already parked - `restore` first (a second stash would overwrite the real tank)"); return; }
        stash(t);
    } else if (!strcmp(c, "coll")) {              /* coll fill <n> | page <n> | show: the VISITOR COLLECTION's pages (0.4) */
        const char *a = argc > 1 ? argv[1] : "show";
        if (!strcmp(a, "fill") && argc > 2) {       /* n made-up visitors (0..120): the real tank's books parked first, `books back` / restore returns them */
            if (!books_parked() && !books_park(t)) return;
            int n = collection_stage(atoi(argv[2]), (uint32_t)esp_random());
            ESP_LOGI(TAG, "coll: %d staged, %d page%s, %s (the real collection is parked: `books back` brings it back)",
                     n, collection_pages(), collection_pages() == 1 ? "" : "s", collection_full() ? "FULL" : "room for more");
        } else if (!strcmp(a, "page") && argc > 2) {   /* the page up, on page n (1-based) */
            touch_port_show_collection(true); render_collection_leave(); render_collection_set_page(atoi(argv[2]) - 1);
            ESP_LOGI(TAG, "coll: page %d of %d up", render_collection_page() + 1, collection_pages());
        } else if (!strcmp(a, "close")) { touch_port_show_collection(false); }
        else ESP_LOGI(TAG, "coll: %d collected, %d page%s, %s, %d visitor book%s on the board%s", collection_count(), collection_pages(),
                      collection_pages() == 1 ? "" : "s", collection_full() ? "FULL" : "room for more", shelf_book_count(),
                      shelf_book_count() == 1 ? "" : "s", books_parked() ? " (the real books PARKED)" : "");
    } else if (!strcmp(c, "books")) {             /* books park | back | show: the tank's visitors, kin and gift notes (0.4) */
        const char *a = argc > 1 ? argv[1] : "show";
        if (!strcmp(a, "park")) books_park(t);
        else if (!strcmp(a, "back")) { if (books_back()) { collection_load(); gift_load(gift_of(t)); } else ESP_LOGI(TAG, "books: none parked"); }
        else ESP_LOGI(TAG, "books: %s | live: visitors %s, kin %s, gifts %s", books_parked() ? "PARKED" : "not parked",
                      nvs_has(BOOK_KEY[0]) ? "yes" : "none", nvs_has(BOOK_KEY[1]) ? "yes" : "none", nvs_has(BOOK_KEY[2]) ? "yes" : "none");
    } else if (!strcmp(c, "restore")) {
        if (!nvs_has("bk")) { ESP_LOGW(TAG, "nothing stashed"); return; }
        if (setup_active()) setup_cancel(t);         /* a page left up (the placement page) would outlive the tank it was about */
        touch_port_show_shop(false); touch_port_show_milestones(false); touch_port_show_settings(false);
        if (!nvs_copy("bk", "save")) { ESP_LOGW(TAG, "restore copy failed"); return; }
        nvs_drop("bk");
        books_back();
        tank_init(t, (uint32_t)esp_timer_get_time() ^ 0xC0FFEEu);
        progression_boot(t);
        collection_load();
        /* THE TRAVEL BOWL (0.4.2): a stash is a copy of the tank as it was. A fish MOVEd out of it since lives in another
           tank now, and the restore just brought its old copy back - two of it (the bowl's own fish is safe: its record
           wins at the boot above). The director cannot see the other tanks: said loudly, every time */
        ESP_LOGW(TAG, "RESTORE AND THE TRAVEL BOWL: if a fish was MOVEd out of this tank after `stash`, it is now here AND in the tank it moved to - sell one, or do not restore across a move");
        ESP_LOGI(TAG, "real tank restored (%d fish)%s", t->n_fish,
                 t->ravenous ? " - parked over an hour, so it woke ravenous: `fed` if unwanted" : "");
        show_state(t);
    } else if (!strcmp(c, "fresh")) {
        if (!stage_guard(t)) return;
        tank_init(t, (uint32_t)esp_timer_get_time() ^ 0xC0FFEEu);
        progression_fresh(t);
        tank_ensure_ids(t);              /* a new tank's ID (tank_init cleared it; its fish have theirs) */
        progression_setup_done(t);       /* a staged scene, not a keeper's new tank: no welcome (`setup` cues it) */
        ESP_LOGI(TAG, "fresh tank: %s + %s, both fry", t->fish[0].name, t->fish[1].name);
        show_state(t);
#ifdef TANK_P4
    } else if (!strcmp(c, "fill")) {
        /* fill [n]: a STAGED tank with n swimmers (default every slot: N_FISH_MAX home fish
           + N_VISIT_MAX stand-in visitors), all adult - the frame-rate test for the home
           tank's cap (docs/home-tank-pages.md, "Ten fish on the P4"). The visitors are
           local stand-ins (no radio): vis_used + a made-up home tank, drawn and decided
           for like real ones. Nothing of the visitors is saved; `restore` brings the real tank back. */
        int n = argc > 1 ? atoi(argv[1]) : N_FISH_SLOTS;
        if (n < 2) n = 2;
        if (n > N_FISH_SLOTS) n = N_FISH_SLOTS;
        if (!stage_guard(t)) return;
        tank_init(t, (uint32_t)esp_timer_get_time() ^ 0xC0FFEEu);
        progression_fresh(t);
        tank_ensure_ids(t);
        progression_setup_done(t);
        while (t->n_fish < N_FISH_MAX && t->n_fish < n) {
            int slot = tank_add_fish(t, 0, 1);
            if (slot < 0) break;
            tank_ensure_ids(t);
        }
        for (int i = 0; i < t->n_fish; i++) progression_set_age(t, i, STAGE_AGE[STAGE_ADULT]);
        stage_names(t);
        int vis = 0;
        for (int k = 0; k < N_VISIT_MAX && t->n_fish + vis < n; k++) {
            int slot = N_FISH_MAX + k;
            tank_make_fish(t, slot, k % 4, 0.3f + 0.15f * k, 0.25f + 0.15f * k, STAGE_ADULT);
            fish_t *f = &t->fish[slot];
            f->size = f->base_size;                      /* an adult's size (the stage clocks are progression's, not a visitor's) */
            snprintf(f->name, sizeof f->name, "VIS%d", k + 1);
            t->vis_used[k] = true; t->vis_pending[k] = false;
            t->vis_home[k] = 0xC0FFEE00u + (uint32_t)k; t->vis_age[k] = STAGE_AGE[STAGE_ADULT]; t->vis_since[k] = t->clock; t->vis_badge[k] = (int8_t)(k % 4);
            vis++;
        }
        ESP_LOGI(TAG, "fill: %d home fish + %d stand-in visitors = %d swimmers, all adult (restore brings the real tank back)", t->n_fish, vis, t->n_fish + vis);
        show_state(t);
#endif
    } else if (!strcmp(c, "notices")) {             /* notices hold|on: the frame-rate tests hold every notice card back - the same hold a page over the tank
                                                        gives them (notice_tick's `blocked`): the one up steps aside and comes back, the queue and the owed
                                                        cards wait, nothing is said or lost; `notices on` lets them come again */
        director_notice_hold = argc > 1 && !strcmp(argv[1], "hold");
        ESP_LOGI(TAG, "notices: %s (%d queued)", director_notice_hold ? "HELD (every card waits)" : "on", notice_pending());
    } else if (!strcmp(c, "finger")) {               /* finger <s> [x y]: a finger held on the glass for s seconds (the touch port feeds it: the frame-rate
                                                        tests' ten fish ringing it, 0.4.3); finger 0 lifts it */
        const float secs = argc > 1 ? (float)atof(argv[1]) : 30;
        director_finger_x = argc > 3 ? (float)atof(argv[2]) : TANK_W * 0.5f; director_finger_y = argc > 3 ? (float)atof(argv[3]) : TANK_H * 0.45f;
        director_finger_until_us = esp_timer_get_time() + (int64_t)(secs * 1e6f);
        ESP_LOGI(TAG, "finger: held at %.0f, %.0f for %.0f s", director_finger_x, director_finger_y, secs);
    } else if (!strcmp(c, "worst")) {                /* worst: a STAGED tank (the real one parked) with every piece and critter this build sells, out IN
                                                        FRONT and spread, the castle at its last stage, the full shrimp school, the grass at its ceiling,
                                                        pellets in the water - the frame-rate stress test (0.4.3, Strato 11-22); `fill 10` and `evo` first */
        if (!stage_guard(t)) return;
        t->sd_unlocks |= SD_ITEM_PLANT | SD_ITEM_SNAIL | SD_ITEM_CASTLE | SD_ITEM_CORAL | SD_ITEM_CLUSTER | SD_ITEM_SHRIMP | SD_ITEM_URCHIN |
                         SD_ITEM_SEAHORSE | SD_ITEM_PUMPKIN | SD_ITEM_VOLCANO | SD_ITEM_CRAB;
        stage_names(t);
        t->sd_shelved = 0; t->castle_stage = CASTLE_STAGES;
        tank_plant_place(t); tank_snail_place(t); tank_castle_place(t); tank_coral_place(t); tank_cluster_place(t); tank_pumpkin_place(t);
        tank_volcano_place(t); tank_urchin_place(t); tank_crab_place(t); tank_seahorse_place(t); tank_shrimp_place(t, SHRIMP_MAX);
        static const int ITEMS[6] = { 0, 2, 3, 4, 8, 9 };   /* plant, castle, coral, cluster, pumpkin, volcano: spread across the glass, in front */
        for (int k = 0; k < 6; k++) tank_decor_set(t, ITEMS[k], TANK_W * (0.09f + 0.164f * k), ITEMS[k] == 0 ? DECOR_Z_FRONT : DECOR_Z_FRONT);
        tank_coral_set_rgb(t, CORAL_PAL[7]); t->coral_growth = CORAL_FULL; t->cluster_growth = CLUSTER_FULL;
        for (int b = 0; b < tank_veg_beds(t); b++) tank_veg_set(t, b, 1.0f);
#ifdef TANK_P4
        tank_veg_cap_clamp(t);                       /* the big screens' ceiling (tank.h has it on TANK_P4 only); a pocket tank's beds stop at 1.0 */
#endif
        t->trickle_off = false; tank_feed(t, TANK_W * 0.5f, 6);
        ESP_LOGI(TAG, "worst: every piece and critter out, in front, castle stage %d, %d shrimp, grass at its ceiling, pellets in (restore brings the real tank back)",
                 tank_castle_stage(t), SHRIMP_MAX);
        show_state(t);
    } else if (!strcmp(c, "stages")) {
        if (!stage_guard(t)) return;
        int n = t->n_fish < 4 ? t->n_fish : 4;
        for (int i = 0; i < n; i++) progression_set_age(t, i, STAGE_AGE[4 - n + i]);
        ESP_LOGI(TAG, "one fish per stage");
        show_state(t);
    } else if (!strcmp(c, "stage") && argc > 2) {
        int st = stage_of(argv[2]);
        if (st < 0) { ESP_LOGW(TAG, "stage is fry|juv|adult|elder"); return; }
        if (!stage_guard(t)) return;
        if (!strcmp(argv[1], "all")) for (int i = 0; i < t->n_fish; i++) progression_set_age(t, i, STAGE_AGE[st]);
        else { int who = find_fish(t, argv[1]); if (who < 0) { ESP_LOGW(TAG, "no fish '%s'", argv[1]); return; }
               progression_set_age(t, who, STAGE_AGE[st]); }
        show_state(t);
    } else if (!strcmp(c, "overgrown")) {
        if (!stage_guard(t)) return;
        for (int b = 0; b < VEG_BEDS; b++) tank_veg_set(t, b, 0.95f);
        tank_grow_algae(t, 600);
        ESP_LOGI(TAG, "overgrown: grass at the ceiling, glass fouled - stress settles toward ~6.7 over the next minute; swipe to trim, wipe to clean");
        show_state(t);
    } else if (!strcmp(c, "court")) {
        if (!stage_guard(t)) return;
        make_room(t);
        if (tank_nursery_bed(t) < 0) { tank_veg_set(t, 0, 0.3f); ESP_LOGI(TAG, "no nursery: reef bed set to 0.30"); }
        progression_stage_arrival(t);
        ESP_LOGI(TAG, "arrival staged: in %.0f-%.0f s the parents swim down into the nursery grass and court; the fry is born after %.0f s of circling there together (a page up or the light off pauses it; `arrive` = now)",
                 SPAWN_WAIT_MIN_S, SPAWN_WAIT_MAX_S, SPAWN_DANCE_S);
    } else if (!strcmp(c, "arrive")) {
        if (!stage_guard(t)) return;
        make_room(t);
        if (tank_nursery_bed(t) < 0) { tank_veg_set(t, 0, 0.3f); ESP_LOGI(TAG, "no nursery: reef bed set to 0.30"); }
        int before = t->n_fish;
        t->mutate_next = argc > 1 && !strcmp(argv[1], "mutant");   /* `arrive mutant`: this fry is a mutation (0.4) */
        progression_force_arrival(t);
        t->mutate_next = false;                                    /* (no room: no fry - never carry it to a later one) */
        if (t->n_fish > before) {
            const fish_t *f = &t->fish[t->n_fish - 1];
            ESP_LOGI(TAG, "a fry: %s, by the reef - the birth flow opens (announce, name, family, nature; `setup off` drops it)%s%s",
                     f->name, f->mutated ? " | MUTATION: " : "", f->mutated ? GENE_NAMES[(f->mutated - 1) % GENE_N] : "");
        }
        else ESP_LOGW(TAG, "no arrival: tank at the cap (%d)", t->n_fish);
        show_state(t);
    } else if (!strcmp(c, "gift")) {                  /* gift [name]: a fish from a made-up tank arrives as a gift - through
                                                         progression_gift_adopt, the radio's own path (0.4.1: a gift now
                                                         counts toward the tank's fish, Bananna's missing mutation slot) */
        if (!stage_guard(t)) return;
        if (t->n_fish < 1 || progression_fish_held(t) >= POP_CAP) { ESP_LOGW(TAG, "no gift: %d fish (the cap is %d)", t->n_fish, POP_CAP); return; }
        int used[64] = {0}, preset = 0;
        for (int i = 0; i < t->n_fish; i++) if (t->fish[i].preset < 64) used[t->fish[i].preset] = 1;
        while (preset < tank_roster_count() - 1 && used[preset]) preset++;
        passport_t pp;
        passport_from_fish(&pp, &t->fish[0], 0x5eedf00du, 3600.0f * 30);   /* the template: an adult of a tank far away */
        pp.uid = tank_new_uid(t); pp.parent_uid[0] = pp.parent_uid[1] = 0;
        pp.preset = (uint8_t)preset; pp.stage = STAGE_ADULT; pp.ms_bits = pp.ms_seen = 0;
        pp.shape = SHAPE_BULBOUS; pp.fins = FINS_SAIL; pp.pattern = PATTERN_EYEBAND; pp.mutated = 0;
        snprintf(pp.name, sizeof pp.name, "%s", argc > 1 ? argv[1] : "pebble");
        int slot = progression_gift_adopt(t, &pp);
        if (slot < 0) { ESP_LOGW(TAG, "gift refused (%d fish)", t->n_fish); return; }
        ESP_LOGI(TAG, "a gift: %s joined as fish %d of %d | tank counts %s%s%s%s", t->fish[slot].name, slot + 1, t->n_fish,
                 t->tank_ms_bits & TMS_PAIR ? "PAIR " : "", t->tank_ms_bits & TMS_TRIO ? "TRIO " : "",
                 t->tank_ms_bits & TMS_QUARTET ? "QUARTET " : "", t->tank_ms_bits & TMS_QUINTET ? "QUINTET" : "");
    } else if (!strcmp(c, "tms")) {                   /* tms | tms drop trio|mutation: the tank's milestone bits; drop = a tank
                                                         from before 0.4.1 that missed a count (staging the heal at the next boot) */
        if (argc > 2 && !strcmp(argv[1], "drop")) {
            if (!stage_guard(t)) return;
            uint32_t b = !strcmp(argv[2], "trio") ? TMS_TRIO : !strcmp(argv[2], "mutation") ? TMS_FIRST_MUTATION : 0;
            if (!b) { ESP_LOGW(TAG, "tms drop trio|mutation"); return; }
            t->tank_ms_bits &= ~b; t->tank_ms_seen &= t->tank_ms_bits;
            progression_save(t);
            ESP_LOGI(TAG, "dropped and saved (a restart loads it: the load marks the counts back, quietly)");
        }
        ESP_LOGI(TAG, "tank milestones %05x | %d fish | TRIO %s, FIRST MUTATION %s", (unsigned)t->tank_ms_bits, t->n_fish,
                 t->tank_ms_bits & TMS_TRIO ? "yes" : "no", t->tank_ms_bits & TMS_FIRST_MUTATION ? "yes" : "no");
    } else if (!strcmp(c, "age") && argc > 2) {
        int who = find_fish(t, argv[1]); if (who < 0) { ESP_LOGW(TAG, "no fish '%s'", argv[1]); return; }
        if (!stage_guard(t)) return;
        progression_set_age(t, who, atof(argv[2]) * 3600.0f);
        show_state(t);
    } else if (!strcmp(c, "evo") && argc > 1 && (!strcmp(argv[1], "open") || !strcmp(argv[1], "spin") || !strcmp(argv[1], "loop")
                                                 || !strcmp(argv[1], "pick") || !strcmp(argv[1], "keep") || !strcmp(argv[1], "back") || !strcmp(argv[1], "close") || !strcmp(argv[1], "live"))) {
        /* the reveal's bench (0.4.3): evo open <fish> (a READY fish: its reveal, as the card's tap opens it - stage one with
           `evo <fish> ready` on a staged tank first) | spin | loop on|off | pick <0..2> | keep | none | back | close | live on|off. Nothing here keeps
           a part: KEEP's YES is the glass's alone */
        if (!strcmp(argv[1], "open")) {
            int who = argc > 2 ? find_fish(t, argv[2]) : -1; if (who < 0) { ESP_LOGW(TAG, "evo open <fish>"); return; }
            touch_port_show_shop(false); touch_port_show_milestones(false); touch_port_show_settings(false);
            setup_begin_evolve_tank(t, who);
            ESP_LOGI(TAG, "evo open: %s", setup_is_evolve() ? "the reveal is up" : "not opened (not READY, away, or a page is up)");
        } else if (!strcmp(argv[1], "live")) {        /* evo live on|off: the reveal drawn as it was first built (over the live tank, whole every frame) - the before */
            const bool on = argc > 2 && !strcmp(argv[2], "on"); setup_debug_evo_live(on);
            int bn, wn; render_evo_held_counts(&bn, &wn);
            ESP_LOGI(TAG, "evo live: %s | held frames so far: %d the boxes alone, %d whole", on ? "ON - over the live tank, whole (the before)" : "off - its own page, held", bn, wn);
        } else if (!strcmp(argv[1], "close")) { if (setup_is_evolve()) setup_cancel(t); ESP_LOGI(TAG, "evo close: %s", setup_active() ? "still up" : "the tank"); }
        else {
            int arg = argc > 2 ? (!strcmp(argv[2], "on") ? 1 : !strcmp(argv[2], "off") ? 0 : atoi(argv[2])) : 0;
            bool ok = setup_debug_evo(t, argv[1], arg);
            ESP_LOGI(TAG, "evo %s: %s (page %d)", argv[1], ok ? "done" : "not now (no reveal up, or not at that page)", setup_evo_phase(t));
        }
    } else if (!strcmp(c, "evo") && argc > 2) {      /* evo <fish> sparkle | ready | <part 1..19> | none (0.4.3, THE PARAGON): staged for the eye.
                                                        sparkle: its last hour before; ready: its three rolled now (the card, the EVOLVE
                                                        button, the reveal); a number: it wears that part; none: a plain fish again */
        if (!strcmp(argv[1], "review")) {            /* evo review <0..3>: a STAGED tank (the real one parked) of five paragons, five different
                                                        parts, mixed bodies - four sets cover all 19 (set 3 ends on the glow lure again) */
            int set = atoi(argv[2]); if (set < 0 || set > 3) { ESP_LOGW(TAG, "evo review: a set is 0..3"); return; }
            if (!stage_guard(t)) return;
            while (t->n_fish < 5) if (tank_add_fish(t, 0, t->n_fish > 1 ? 1 : 0) < 0) break;
            stage_names(t);                          /* (11-22, the square: a staged nios was evolved by a keeper who took it for his own) */
            for (int i = 0; i < t->n_fish && i < 5; i++) {
                fish_t *f = &t->fish[i];
                progression_set_age(t, i, EVO_AGE + 60.0f);
                f->shape = (uint8_t)((i + set) % SHAPE_N); f->fins = (uint8_t)((i * 2 + set) % FINS_N); f->pattern = (uint8_t)((i + set) % PATTERN_N);
                f->evo = (uint8_t)(1 + (set * 5 + i) % (EVO_N - 1)); f->evo_offer = 0; f->hunger = 2;
                ESP_LOGI(TAG, "evo review %d: %s wears %s (%s body, %s fins, %s)", set, f->name, tank_evo_name(f->evo), SHAPE_NAMES[f->shape], FINS_NAMES[f->fins], PATTERN_NAMES[f->pattern]);
            }
            progression_save(t);
            return;
        }
        int who = find_fish(t, argv[1]); if (who < 0) { ESP_LOGW(TAG, "no fish '%s'", argv[1]); return; }
        if (!stage_guard(t)) return;
        fish_t *f = &t->fish[who];
        f->evo_wait = 0;                             /* (0.4.4) evo <fish> wait <minutes>: declined, that much awake time left to wait */
        if (!strcmp(argv[2], "wait") && argc > 3) { f->evo = 0; f->evo_offer = 0; progression_set_age(t, who, EVO_AGE + 60.0f); f->evo_wait = atoi(argv[3]) * 60.0; }
        else if (!strcmp(argv[2], "sparkle")) { f->evo = 0; f->evo_offer = 0; progression_set_age(t, who, EVO_AGE - 1800.0f); }
        else if (!strcmp(argv[2], "ready")) { f->evo = 0; f->evo_offer = 0; progression_set_age(t, who, EVO_AGE + 60.0f); tank_evo_roll(t, f); }
        else if (!strcmp(argv[2], "none")) { f->evo = 0; f->evo_offer = 0; }
        else { int p = atoi(argv[2]); if (p < 1 || p >= EVO_N) { ESP_LOGW(TAG, "evo: a part is 1..%d", EVO_N - 1); return; }
               progression_set_age(t, who, EVO_AGE + 60.0f); f->evo = (uint8_t)p; f->evo_offer = 0; }
        ESP_LOGI(TAG, "evo: %s - part %d (%s), offer %s / %s / %s%s", f->name, f->evo, tank_evo_name(f->evo), tank_evo_name(evo_offer_at(f->evo_offer, 0)),
                 tank_evo_name(evo_offer_at(f->evo_offer, 1)), tank_evo_name(evo_offer_at(f->evo_offer, 2)), progression_evo_sparkle(t, who) ? ", sparkling" : "");
        if (f->evo_wait > 0) ESP_LOGI(TAG, "evo: %s waits %.0f awake min more", f->name, f->evo_wait / 60);
        progression_save(t);
        show_state(t);
    } else if (!strcmp(c, "form") && argc > 3) {     /* form <fish|all> <shape> <fins> [pattern] (0.4): a staged fish's look, for the eye (names or numbers) */
        int v[3] = { -1, -1, 0 };
        const char *const *names[3] = { SHAPE_NAMES, FINS_NAMES, PATTERN_NAMES }; const int nv[3] = { SHAPE_N, FINS_N, PATTERN_N };
        for (int g = 0; g < 3 && 2 + g < argc; g++) {
            const char *a = argv[2 + g];
            v[g] = -1;
            for (int k = 0; k < nv[g]; k++) {                  /* (EYE BAND: eyeband, its space left out) */
                const char *n = names[g][k], *q = a;
                while (*n && *q) { if (*n == ' ') { n++; continue; } if ((*n | 32) != (*q | 32)) break; n++; q++; }
                if (!*n && !*q) v[g] = k;
            }
            if (v[g] < 0 && a[0] >= '0' && a[0] <= '9' && atoi(a) < nv[g]) v[g] = atoi(a);
            if (v[g] < 0) { ESP_LOGW(TAG, "form <fish|all> <classic|slender|bulbous> <classic|veil|sail> [bars|mask|eyeband|solid]"); return; }
        }
        if (!stage_guard(t)) return;
        int who = strcmp(argv[1], "all") ? find_fish(t, argv[1]) : -1;
        if (strcmp(argv[1], "all") && who < 0) { ESP_LOGW(TAG, "no fish '%s'", argv[1]); return; }
        for (int i = 0; i < t->n_fish; i++) if (who < 0 || i == who) {
            t->fish[i].shape = (uint8_t)v[0]; t->fish[i].fins = (uint8_t)v[1]; t->fish[i].pattern = (uint8_t)v[2];
            ESP_LOGI(TAG, "%s: %s / %s / %s", t->fish[i].name, SHAPE_NAMES[v[0]], FINS_NAMES[v[1]], PATTERN_NAMES[v[2]]);
        }
    } else if (!strcmp(c, "trail") && argc > 1) {    /* trail on|off (0.4): the tail's springs and the bend, or the rigid fish */
        tank_trail_off = !strcmp(argv[1], "off");
        ESP_LOGI(TAG, "trail %s", tank_trail_off ? "OFF (rigid, as 0.3)" : "ON");
    } else {
        ESP_LOGW(TAG, "unknown: '%s' (help)", c);
    }
}

#if DIR_IMPROV
/* ---- Improv Wi-Fi over serial (docs/OTA.md, 2026-09-30) ----
 * The web installer (ESP Web Tools) speaks Improv on the same USB port after
 * a flash: it asks the device's state and info, then sends a network and a
 * passphrase. The tank STORES them (net_port_creds_set) and reports
 * "provisioned": the radio never runs beside the tank, so the first CHECK
 * FOR UPDATES is what connects (a wrong passphrase ends on the keyboard
 * there). Packets: "IMPROV" 0x01 <type> <len> <data> <checksum = the sum of
 * every byte before it>. Types: 1 state, 2 error, 3 RPC command, 4 RPC
 * result. RPC: 1 send settings (ssid_len ssid pass_len pass) -> the result
 * carries a URL; 2 request state; 3 request info -> name, version, chip,
 * device name; 4 scan -> an empty list beside the tank (no radio there), the
 * real list in provisioning mode (below). The parser rides the
 * console's byte stream: the six header bytes are matched as they arrive
 * and pulled back out of the command line when they complete. */
#define IMPROV_URL "https://pocketank.com/updates/"
/* The handshake's flight recorder (2026-10-04): what the page asked and what the tank answered,
 * across resets (RTC memory, the batlog's pattern), read back with the director's `improv`. The
 * page's connect could not be reproduced from a script - this is the tank's own account of it. */
typedef struct { uint32_t ms; uint8_t kind, a, b, c; } imp_ev_t;   /* kind: 'B' boot (a = reset reason), 'R' ask (a = rpc cmd),
                                                                     'X' dropped (a: 1 stale, 2 checksum, 3 restarted by a header),
                                                                     'T' sent (a = type, b = cmd / state / error), 'F' NOT sent whole, 'H' the poll took over */
#define IMP_EVS 64
RTC_NOINIT_ATTR static imp_ev_t s_ev[IMP_EVS]; RTC_NOINIT_ATTR static uint32_t s_ev_n, s_ev_magic;
static void imp_ev(uint8_t kind, uint8_t a, uint8_t b) {
    if (s_ev_magic != 0x494d5056u || s_ev_n > 1000000u) { s_ev_magic = 0x494d5056u; s_ev_n = 0; }
    imp_ev_t *e = &s_ev[s_ev_n++ % IMP_EVS];
    e->ms = (uint32_t)(esp_timer_get_time() / 1000); e->kind = kind; e->a = a; e->b = b; e->c = 0;
}
static void imp_dump(void) {
    uint32_t n = s_ev_magic == 0x494d5056u ? s_ev_n : 0, from = n > IMP_EVS ? n - IMP_EVS : 0;
    ESP_LOGI(TAG, "improv trace: %lu events (the last %d kept) | B boot(reset reason) R ask(cmd) T sent(type,what) X dropped(1 stale 2 checksum 3 new header) H poll took over", (unsigned long)n, IMP_EVS);
    for (uint32_t i = from; i < n; i++) { const imp_ev_t *e = &s_ev[i % IMP_EVS];
        ESP_LOGI(TAG, "  %7lu ms  %c %d %d", (unsigned long)e->ms, e->kind, e->a, e->b); }
}
#define IMPROV_STALE_US 300000              /* a packet is a few dozen bytes sent at once: 0.3 s without its end = cut short */
static int s_imp_match, s_imp_len, s_imp_n; static bool s_imp_in; static uint8_t s_imp[128];   /* a 32-byte name + a 63-byte passphrase fit */
/* Provisioning mode (2026-10-03, update_mode.c provision_mode_run): right
 * after an install, before the tank exists, the radio is free - the page's
 * scan gets the real list, and the network it sends is CONNECTED to before
 * it is saved, so a wrong password shows on the page, at install. */
static bool s_imp_radio, s_imp_done; static int s_imp_job;   /* job: 0 idle, 1 scanning, 2 connecting */
static bool s_imp_form;                                      /* the page's Wi-Fi form has opened (a scan or a network came) */
static bool s_imp_tank;                                      /* the poll came from the running tank (not update mode) */
static int64_t s_imp_last;                                   /* the last packet from the page (0 = none yet) */
static char s_imp_ssid[NET_SSID_MAX + 1], s_imp_pass[NET_PASS_MAX + 1];
void net_port_esp_connect_budget(int attempts, int wait_ms);
static void improv_send(uint8_t type, const uint8_t *data, int n) {
#if CON_OK
    /* Every packet starts on a NEW LINE and ends one (2026-10-04). The page's parser takes a packet
     * only at the start of a line, and skips everything up to the next newline once a line began
     * with anything else. At a connect Chrome first hands it what sat in the USB FIFO - the tail
     * of some log line, cut off, no newline - so the page was "inside a line" and threw every
     * answer away until the tank's next log line ended (seconds apart on a quiet tank): asked
     * four times, answered four times, not one answer taken. Seen in the bytes Chrome received
     * (a diagnostic page) after the tank's own trace showed it answering every ask. */
    uint8_t p[152]; int k = 0;
    if (n < 0 || n > (int)sizeof p - 12) return;
    p[k++] = '\n';
    memcpy(p + k, "IMPROV", 6); k += 6; p[k++] = 1; p[k++] = type; p[k++] = (uint8_t)n;
    memcpy(p + k, data, n); k += n;
    uint8_t sum = 0; for (int i = 1; i < k; i++) sum += p[i];
    p[k++] = sum;
    p[k++] = '\n';
    int wrote = s_ok ? con_write(p, k, 50) : -1;
    imp_ev(wrote == k ? 'T' : 'F', type, n ? data[0] : 0);   /* 'F': the driver did not take the whole packet */
#else
    (void)type; (void)data; (void)n;
#endif
}
static void improv_state(void) {
    char ssid[NET_SSID_MAX + 1], pass[NET_PASS_MAX + 1];
    uint8_t st = net_port_creds_get(ssid, pass) ? 4 : 2;     /* provisioned : ready */
    improv_send(1, &st, 1);
}
static void improv_result(uint8_t cmd, const char *const *strs, int n) {   /* an RPC result: cmd, len, then length-prefixed strings */
    uint8_t d[128]; int k = 2;                                /* (0.3.9.3: room for the boards in the name, a long build too) */
    for (int i = 0; i < n; i++) { int l = (int)strlen(strs[i]); if (k + 1 + l > (int)sizeof d) break; d[k++] = (uint8_t)l; memcpy(d + k, strs[i], l); k += l; }
    d[0] = cmd; d[1] = (uint8_t)(k - 2);
    improv_send(4, d, k);
}
static void improv_handle(void) {
    if (s_imp[7] != 3) return;                               /* only RPC commands come in */
    uint8_t cmd = s_imp[9], n = s_imp[10]; const uint8_t *a = s_imp + 11;
    (void)n;
    s_imp_last = esp_timer_get_time();
    imp_ev('R', cmd, 0);
    if (cmd == 1) {
        int sl = a[0]; const char *sp = (const char *)a + 1; int pl = a[1 + sl]; const char *pp = (const char *)a + 2 + sl;
        char ssid[NET_SSID_MAX + 1], pass[NET_PASS_MAX + 1];
        if (sl > NET_SSID_MAX || pl > NET_PASS_MAX || !sl) { uint8_t e = 1; improv_send(2, &e, 1); return; }
        snprintf(ssid, sizeof ssid, "%.*s", sl, sp); snprintf(pass, sizeof pass, "%.*s", pl, pp);
        uint8_t st = 3; improv_send(1, &st, 1);
        if (s_imp_radio) {                                   /* try it first: the answer comes from director_provision_tick */
            s_imp_form = true;
            snprintf(s_imp_ssid, sizeof s_imp_ssid, "%s", ssid); snprintf(s_imp_pass, sizeof s_imp_pass, "%s", pass);
            if (s_imp_job == 1) net_port_abort();
            net_port_esp_connect_budget(2, 15000);           /* inside the page's 45 s */
            net_port_connect_start(s_imp_ssid, s_imp_pass); s_imp_job = 2;
            ESP_LOGI(TAG, "Improv: connecting to %s", ssid);
            return;
        }
        net_port_creds_set(ssid, pass);
        ESP_LOGI(TAG, "Improv: network %s stored (the first CHECK FOR UPDATES connects)", ssid);
        st = 4; improv_send(1, &st, 1);
        const char *url[1] = { IMPROV_URL }; improv_result(1, url, 1);
        uint8_t e = 0; improv_send(2, &e, 1);
    } else if (cmd == 2) {
        improv_state();
        char ssid[NET_SSID_MAX + 1], pass[NET_PASS_MAX + 1];
        if (net_port_creds_get(ssid, pass)) { const char *url[1] = { IMPROV_URL }; improv_result(2, url, 1); }
    } else if (cmd == 3) {
        /* the version is the installer manifest's own string (make_installer.py release_version:
           "v0.3.0 alpha (build 1a2b3c4)"): the page hides its update item when the two are equal */
        char ver[48]; snprintf(ver, sizeof ver, "v" PT_RELEASE " " PT_RELEASE_STAGE " (build %s)", version_port_string());
        /* the device name carries the boards (0.3.9.3): "Pocket Tank|<the board it is>|<the board this
           version is for>" - the install page's guard reads them (a watch running the 1.8's version is
           offered the watch's; a pick that is not this board is stopped). The dialog shows the part
           before the first "|" (make_installer.py) */
        /* The installer's connect resets the board and asks at once, from the early task, which can
           be ahead of the chip probe in display_port_init: wait for it (2 s at most; the page asks
           for 4 s - make_installer.py). The name is put together without printf: the early task's
           stack is 3 KB, and it is alive while the display takes its internal RAM */
        for (int i = 0; i < 40 && !board_port_probed(); i++) vTaskDelay(pdMS_TO_TICKS(50));
        const char *hw = board_port_hw();
        char name[48] = "Pocket Tank|";
        strncat(name, hw ? hw : "", sizeof name - strlen(name) - 1);
        strncat(name, "|" PT_BOARD, sizeof name - strlen(name) - 1);
        const char *info[4] = { "Pocket Tank", ver, "esp32-s3", name };
        improv_result(3, info, 4);
    } else if (cmd == 4) {
        if (s_imp_radio) s_imp_form = true;
        if (s_imp_radio && s_imp_job == 0) { net_port_scan_start(); s_imp_job = 1; }   /* the list follows from director_provision_tick */
        else if (!s_imp_radio && s_imp_tank) {               /* no radio beside the tank: restart into provisioning mode, which answers this scan */
            ESP_LOGI(TAG, "Improv: the page asked for the networks - saving, restarting into provisioning mode");
            device_provision_request();
        } else if (!s_imp_radio || s_imp_job == 2) improv_result(4, NULL, 0);   /* update mode, or mid-connect: an empty list */
    } else { uint8_t e = 2; improv_send(2, &e, 1); }
}
/* provisioning mode's side of the conversation (update_mode.c) */
void director_provision_begin(void) { s_imp_radio = true; s_imp_done = false; s_imp_job = 0; s_imp_form = false; }
bool director_provision_form(void) { return s_imp_form; }
void director_provision_end(void) { s_imp_radio = false; s_imp_job = 0; }
void director_provision_scan(void) { s_imp_form = true; if (s_imp_radio && s_imp_job == 0) { net_port_scan_start(); s_imp_job = 1; s_imp_last = esp_timer_get_time(); } }
bool director_provision_done(void) { return s_imp_done; }
bool director_provision_busy(void) { return s_imp_job != 0; }
int64_t director_provision_last_us(void) { return s_imp_last; }
void director_provision_tick(void) {
    if (s_imp_job == 1) {
        int st = net_port_scan_state();
        if (st == NET_BUSY) return;
        if (st == NET_DONE) {
            net_ap_t aps[NET_SCAN_MAX]; int n = net_port_scan_results(aps, NET_SCAN_MAX);
            for (int i = 0; i < n; i++) {
                char rssi[8]; snprintf(rssi, sizeof rssi, "%d", aps[i].rssi);
                const char *row[3] = { aps[i].ssid, rssi, aps[i].secured ? "YES" : "NO" };
                improv_result(4, row, 3);
            }
        }
        improv_result(4, NULL, 0);                           /* the end of the list (an empty one after a failed scan) */
        s_imp_job = 0;
        s_imp_last = esp_timer_get_time();                   /* the quiet clock starts when the answer is out */
    } else if (s_imp_job == 2) {
        int st = net_port_connect_state();
        if (st == NET_BUSY) return;
        s_imp_job = 0;
        s_imp_last = esp_timer_get_time();                   /* a refused password: the keeper gets the whole quiet window to type it again */
        if (st == NET_DONE) {
            net_port_creds_set(s_imp_ssid, s_imp_pass);
            ESP_LOGI(TAG, "Improv: connected to %s - stored", s_imp_ssid);
            uint8_t s4 = 4; improv_send(1, &s4, 1);
            const char *url[1] = { IMPROV_URL }; improv_result(1, url, 1);
            s_imp_done = true;
        } else {
            ESP_LOGW(TAG, "Improv: could not connect to %s (reason %d) - nothing stored", s_imp_ssid, net_port_fail_reason());
            uint8_t e = 3; improv_send(2, &e, 1);            /* "unable to connect": the page asks again */
            uint8_t s2 = 2; improv_send(1, &s2, 1);
        }
        memset(s_imp_pass, 0, sizeof s_imp_pass);
    }
}
/* one byte of the console stream; true = it belonged to an Improv packet */
static bool improv_feed(uint8_t ch) {
    static const char HDR[6] = { 'I', 'M', 'P', 'R', 'O', 'V' };
    /* A packet CUT SHORT must not eat the next one (2026-10-04). The page's connect resets the
     * board and its first ask can arrive with its tail lost in the reset; the old parser then read
     * the next packet's bytes as the rest of the first - a length byte out of the letters, tens of
     * bytes "still to come" - and swallowed every ask that followed: the page saw no tank ("Install
     * Pocket Tank" on a tank that has it, about one connect in three). So: a header seen INSIDE a
     * packet starts a new packet; a packet not finished in IMPROV_STALE_US is dropped; and a packet
     * that fails its checksum is dropped in silence (an error packet makes the page give up at once). */
    static int64_t t_in; static int inner;
    if (s_imp_in && esp_timer_get_time() - t_in > IMPROV_STALE_US) { s_imp_in = false; s_imp_n = 0; s_imp_match = 0; imp_ev('X', 1, 0); }
    if (s_imp_in) {
        inner = ch == HDR[inner] ? inner + 1 : ch == HDR[0] ? 1 : 0;
        if (inner == 6) { inner = 0; s_imp_n = 6; t_in = esp_timer_get_time(); imp_ev('X', 3, 0); return true; }   /* a fresh header: start over from it */
        if (s_imp_n < (int)sizeof s_imp) s_imp[s_imp_n++] = ch;
        if (s_imp_n == 9) s_imp_len = 10 + ch;               /* header 6 + version + type + len byte + data + checksum */
        if (s_imp_n >= 10 && s_imp_n >= s_imp_len) {
            uint8_t sum = 0; for (int i = 0; i < s_imp_len - 1; i++) sum += s_imp[i];
            if (s_imp_len <= (int)sizeof s_imp && sum == s_imp[s_imp_len - 1] && s_imp[6] == 1) improv_handle();
            else imp_ev('X', 2, 0);
            s_imp_in = false; s_imp_n = 0; s_imp_match = 0;
        }
        return true;
    }
    s_imp_match = ch == HDR[s_imp_match] ? s_imp_match + 1 : ch == HDR[0] ? 1 : 0;
    if (s_imp_match == 6) {                                  /* a packet: pull the header back out of the command line */
        s_imp_in = true; s_imp_n = 6; memcpy(s_imp, HDR, 6); t_in = esp_timer_get_time(); inner = 0;
        if (s_len >= 5) s_len -= 5;
        return true;
    }
    return false;
}

#endif   /* DIR_IMPROV */
void director_init(void) {
#if CON_OK
    if (s_ok) return;                                        /* update mode brought it up already */
    s_ok = con_install();
    ESP_LOGI(TAG, "%s", s_ok ? "console ready (type help)" : "serial driver failed: console off");
    if (nvs_has("bk")) ESP_LOGW(TAG, "a STAGED tank is up: the real tank is parked (restore brings it back)");
#if DIR_IMPROV
    improv_state();                                          /* the installer page listens for this after a flash */
#endif
#else
    ESP_LOGI(TAG, "no USB serial: console off");
#endif
}

/* The installer page gives a board it connects to 1.5 s to answer Improv,
 * and its connect RESETS the board: its first ask dies in the bootloader,
 * its second comes 1.0 s in. The console used to come up ~1.3-1.6 s into
 * the boot (after the display, the glass, the PMIC), so a tank with a
 * network saved - which must ANSWER, not just announce itself - was never
 * recognized: the page showed "Install" and no Wi-Fi item. director_early
 * runs at the top of app_main: the console, and a small task that answers
 * Improv (and nothing else) until the first director_poll takes over. */
#if CON_OK && DIR_IMPROV
static volatile bool s_early_run; static volatile TaskHandle_t s_early;
static void early_task(void *arg) {
    (void)arg;
    uint8_t buf[32]; int n;
    while (s_early_run) {
        while ((n = con_read(buf, sizeof buf)) > 0)
            for (int i = 0; i < n; i++) improv_feed(buf[i]);   /* a command typed this early is dropped */
        vTaskDelay(pdMS_TO_TICKS(15));
    }
    s_len = 0;
    s_early = NULL;
    vTaskDelete(NULL);
}
#endif
void director_early(void) {
#if CON_OK && !DIR_IMPROV
    director_init();                                 /* (the big screens: the console only - no Improv to answer early) */
#elif CON_OK
    imp_ev('B', (uint8_t)esp_reset_reason(), 0);
    director_init();
    if (!s_ok || s_early) return;
    s_early_run = true;
    TaskHandle_t h = NULL;
    if (xTaskCreate(early_task, "improv", 3072, NULL, 5, &h) == pdPASS) s_early = h; else s_early_run = false;
#endif
}

void director_poll(tank_t *t) {
    rp_pin(t);                                       /* (rpasstest: the school pinned over the crab, before the tick and the frame) */
#if CON_OK
    if (!s_ok) return;
#if DIR_IMPROV
    if (s_early_run) { s_early_run = false; while (s_early) vTaskDelay(1); imp_ev('H', t != NULL, 0); }   /* the boot's Improv task hands over */
    s_imp_tank = t != NULL;
#endif
    uint8_t buf[32]; int n;
    while ((n = con_read(buf, sizeof buf)) > 0) {
        for (int i = 0; i < n; i++) {
            char ch = (char)buf[i];
#if DIR_IMPROV
            if (improv_feed(buf[i])) continue;              /* an Improv packet from the installer page */
#endif
            if (ch == '\n' || ch == '\r') {
                if (s_len) { s_line[s_len] = 0; run(t, s_line); }
                s_len = 0;
            } else if (s_len < (int)sizeof s_line - 1) s_line[s_len++] = ch;
        }
    }
#else
    (void)t;
#endif
}
