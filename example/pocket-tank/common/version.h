/* version.h - the tank's release number, the one place it lives (2026-09-29).
 *
 * Strato: "officially the tank should have a true version number so people
 * can easily understand what version they are on ... I would still consider
 * this alpha, pre 1.0". Everything shipped from the 09-11 launch to 09-29 is
 * the 0.1 series (the changelog keeps its git ids); 0.2.0 is the first
 * release under the batched schedule.
 *
 *   0.MINOR.0   a batched release (the number people talk about)
 *   0.x.PATCH   a fix that has to ship between releases
 *   1.0         Strato's call: stable saves, the core loop settled
 *
 * Bump it in the release commit, and write the changelog entry
 * (site/changelog.json) with the same number. The build id - the git
 * describe of the tree it was built from - rides beside it everywhere
 * (version_port_string), so a report still pins the exact build. The save
 * records PT_RELEASE_NUM of the build that wrote it (progression.c). */
#ifndef VERSION_H
#define VERSION_H
#include <string.h>

/* main is the 0.4 line (2026-10-05, Strato: "bump main to 0.4.0 dev"): the
 * number sits above every 0.3.x, so the Wi-Fi update never offers a 0.3.x
 * release (a 0.3.3 included) to a board on a main build (update.c newer()).
 * 0.3.x fixes live on branch release-0.3.2 and merge forward - keep THIS
 * number in that merge. At the 0.4.0 release the stage goes back to "alpha". */
#define PT_RELEASE_MAJOR 0
#define PT_RELEASE_MINOR 4
#define PT_RELEASE_PATCH 4
#define PT_RELEASE_HOTFIX 0                    /* a fourth part (2026-10-21): a fix between patches - 0.3.8.1 - that
                                                  must not burn the next number. 0 = none, and the string has three parts */
#define PT_RELEASE       "0.4.4"
#define PT_RELEASE_STAGE "alpha"               /* pre-1.0: shown beside the number ("alpha" in a release; "dev" on main between them) */
/* the packed number the tank compares (update.c newer(), the save's stamp):
 * a byte each, major.minor.patch.hotfix. Until 0.3.8 it was three bytes
 * (major << 16 | minor << 8 | patch): every four-byte number is larger than
 * every three-byte one, so a tank on 0.3.8 (0x000308) sees 0.3.8.1
 * (0x00030801) as newer, and 0.3.9 (0x00030900) ranks above both. A manifest's
 * min_from under 0x10000 is read as the old packing (update.c). Any line that
 * merges this forward (0.4) takes the four bytes with it, or its 0.4.0 would
 * rank below 0.3.8.1. tools/make_ota_manifest.py packs the same way. */
#define PT_RELEASE_NUM   ((PT_RELEASE_MAJOR << 24) | (PT_RELEASE_MINOR << 16) | (PT_RELEASE_PATCH << 8) | PT_RELEASE_HOTFIX)

/* the model this build ships with (model/out/model_q4.bin): its tag, byte
 * length and sha256. The tank's model trailer (firmware/main/model_trailer.c)
 * is healed from these at boot when a cable install left none, and an
 * update manifest naming another model tag says "needs the cable" until the
 * model path lands (docs/OTA.md, phase two). tools/model_trailer.py --check
 * refuses a release whose model file disagrees with these. */
#define PT_MODEL_TAG     "v3m"
#define PT_MODEL_LEN     7557640u
#define PT_MODEL_SHA256  "50bed3e16a6b11f3496dde21d8784da9067f40ec9f0a77cf97f60a95acb80f6b"

/* the board this build is for (2026-10-02: 0.3.0 ships three - docs/BOARDS.md).
 * One source tree, one release number, but an image per board: a tank fetches
 * its own board's update manifest (latest-<PT_BOARD>.json), refuses a manifest
 * that names another board, and refuses an image whose board marker
 * (firmware/main/net_port_esp.c, right after the app descriptor) is not its
 * own. The installer offers one manifest per board. PT_BOARD is a file-name
 * safe id; PT_BOARD_NAME is the maker's name for it. */
#if defined(TANK_ROUND)
#define PT_BOARD         "round175c"
#define PT_BOARD_NAME    "ESP32-S3-Touch-AMOLED-1.75C"
#elif defined(TANK_WATCH)
#define PT_BOARD         "watch206"
#define PT_BOARD_NAME    "ESP32-S3-Touch-AMOLED-2.06"
#elif defined(TANK_MAKERFABS)
#define PT_BOARD         "makerfabs4"
#define PT_BOARD_NAME    "Makerfabs ESP32-S3 Parallel TFT with Touch 4.0"
#elif defined(TANK_SQUARE)
#define PT_BOARD         "square216"
#define PT_BOARD_NAME    "ESP32-S3-Touch-AMOLED-2.16"
#elif defined(TANK_P4_LCD7)                    /* BETA (2026-11-22, docs/board-p4-7-8-beta.md): before TANK_TAB5, which it also
                                                  defines for the 720-tall world - its own id, so no update or installer takes it
                                                  for the Tab5's, the 10.1's or the 8 inch's (nor the -7B's, 1024 x 600: no id) */
#define PT_BOARD         "p4lcd7"
#define PT_BOARD_NAME    "ESP32-P4-WIFI6-Touch-LCD-7"
#elif defined(TANK_P4_LCD8)                    /* BETA (2026-11-22): before TANK_P4, which it also defines */
#define PT_BOARD         "p4lcd8"
#define PT_BOARD_NAME    "ESP32-P4-WIFI6-Touch-LCD-8"
#elif defined(TANK_TAB5)                       /* (before TANK_P4, which the Tab5 also defines: its chip is a v1.x P4 that the
                                                  10.1's image cannot run, so an update must never take one for the other) */
#define PT_BOARD         "tab5"
#define PT_BOARD_NAME    "M5Stack Tab5"
#elif defined(TANK_P4)
#define PT_BOARD         "p4home101"
#define PT_BOARD_NAME    "ESP32-P4-WIFI6-Touch-LCD-10.1"
#else
#define PT_BOARD         "amoled18"
#define PT_BOARD_NAME    "ESP32-S3-Touch-AMOLED-1.8"
#endif
/* a board id in the keeper's words, for the glass (0.3.9.3: the WRONG VERSION
 * card, a board's own version offered by CHECK FOR UPDATES); NULL = unknown */
static inline const char *pt_board_words(const char *id) {
    if (!id) return NULL;
    return !strcmp(id, "amoled18") ? "1.8 INCH" : !strcmp(id, "round175c") ? "1.75 ROUND" :
           !strcmp(id, "watch206") ? "2.06 WATCH" : !strcmp(id, "square216") ? "2.16 SQUARE" :
           !strcmp(id, "makerfabs4") ? "MAKERFABS 4 INCH" : NULL;
}
#define PT_BOARD_MAGIC   "PTBOARD"             /* the image's board marker begins with these 8 bytes (with the NUL) */
#define PT_BOARD_MARKER_OFFSET 0x120           /* ... at this offset in the app image: the image header (24) + the
                                                  first segment's header (8) + esp_app_desc_t (256) */

#endif
