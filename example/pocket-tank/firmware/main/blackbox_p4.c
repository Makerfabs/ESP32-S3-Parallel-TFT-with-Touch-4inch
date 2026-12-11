/* blackbox_p4.c - THE BIG SCREENS' BREADCRUMB (0.4.4): the black box's smallest part, for the P4 boards (the 10.1, the
 * Tab5), which keep no black box in flash and no RTC watchdog (blackbox.h). A Tab5 restarted by its hardware watchdog
 * (HP_SYS_HP_WDT_RESET, 11-27) left nothing to say what it was doing; this keeps a few facts in RTC memory, which a
 * watchdog or a panic reset keeps (a power loss does not), and the next start prints them in one line:
 *   the uptime of the last watchdog feed and of the last frame (a frame loop that stopped while the system ran on shows
 *   as a gap between them), the frames drawn, the phase (BB_PH_*), and the last 10-second heartbeat's frame rate,
 *   free internal and PSRAM heap, and battery.
 * Nothing here writes flash, takes a lock or waits: a few stores to RTC memory a frame. Director `blackbox` prints the
 * line again. The checksum keeps a power-on's garbage from being taken for a breadcrumb. */
#include "blackbox.h"
#include <string.h>
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"

static const char *TAG = "blackbox";

typedef struct {
    uint32_t magic, sum, feed_s, frame_ms, frames, beat_s;
    int16_t fps10, pct, mv; uint16_t int_kb, psram_kb; uint8_t phase, pad;
} crumb_p4_t;
#define CRUMB_P4_MAGIC 0x62703463u   /* "bp4c" */
RTC_NOINIT_ATTR static crumb_p4_t s_c;
static crumb_p4_t s_prev; static bool s_have_prev; static int s_prev_reason;

static uint32_t c_sum(const crumb_p4_t *c) {
    const uint32_t *w = (const uint32_t *)c; uint32_t h = 0x5EEDF00Du;
    for (size_t i = 0; i < sizeof *c / 4; i++) if (i != 1) h = (h ^ w[i]) * 16777619u;
    return h;
}
static inline void c_seal(void) { s_c.sum = c_sum(&s_c); }

static const char *reason_name(int r) {
    switch (r) {
        case ESP_RST_POWERON: return "power-on"; case ESP_RST_SW: return "a restart"; case ESP_RST_PANIC: return "a PANIC";
        case ESP_RST_INT_WDT: return "the INTERRUPT WATCHDOG"; case ESP_RST_TASK_WDT: return "the TASK WATCHDOG";
        case ESP_RST_WDT: return "a HARDWARE WATCHDOG"; case ESP_RST_DEEPSLEEP: return "a deep-sleep wake";
        case ESP_RST_BROWNOUT: return "a BROWNOUT"; default: return "another reset";
    }
}
static void print_prev(void) {
    if (!s_have_prev) { ESP_LOGI(TAG, "the run before: no breadcrumb (a power-on, or the first start of this build)"); return; }
    const crumb_p4_t *c = &s_prev;
    ESP_LOGW(TAG, "the run before: ended by %s | last watchdog feed at %lu s, last frame at %lu.%03lu s (%lu frames), phase %u | "
             "heartbeat at %lu s: %d.%d fps, heap int %u KB psram %u KB, battery %d%% %d mV",
             reason_name(s_prev_reason), (unsigned long)c->feed_s, (unsigned long)(c->frame_ms / 1000), (unsigned long)(c->frame_ms % 1000),
             (unsigned long)c->frames, c->phase, (unsigned long)c->beat_s, c->fps10 / 10, c->fps10 % 10, c->int_kb, c->psram_kb, c->pct, c->mv);
}

void blackbox_boot_begin(void) {
    s_prev_reason = (int)esp_reset_reason();
    s_have_prev = s_c.magic == CRUMB_P4_MAGIC && s_c.sum == c_sum(&s_c) && s_prev_reason != ESP_RST_POWERON;
    if (s_have_prev) s_prev = s_c;
    print_prev();
    memset(&s_c, 0, sizeof s_c);
    s_c.magic = CRUMB_P4_MAGIC; s_c.phase = BB_PH_BOOT; s_c.pct = -1;
    c_seal();
}
void blackbox_crumb_phase(int ph) { s_c.phase = (uint8_t)ph; c_seal(); }
void blackbox_frame(void) {
    s_c.frames++; s_c.frame_ms = (uint32_t)(esp_timer_get_time() / 1000); s_c.phase = BB_PH_FRAME; c_seal();
}
void blackbox_feed(int64_t now_us) { s_c.feed_s = (uint32_t)(now_us / 1000000); c_seal(); }
void blackbox_tick(int64_t now_us, const bb_state_t *s) {
    s_c.beat_s = (uint32_t)(now_us / 1000000);
    s_c.fps10 = (int16_t)(s->fps * 10); s_c.pct = (int16_t)s->pct; s_c.mv = (int16_t)s->mv;
    s_c.int_kb = (uint16_t)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024);
    s_c.psram_kb = (uint16_t)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024);
    c_seal();
}
void blackbox_print(bool all) { (void)all; print_prev(); }
