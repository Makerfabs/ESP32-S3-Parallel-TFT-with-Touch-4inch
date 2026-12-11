/* i2c_guard.c - THE I2C BUS GUARD (i2c_guard.h has the why). The wrapped driver calls are named in this component's
 * CMakeLists (-Wl,--wrap=...). */
#include "i2c_guard.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <string.h>
#if PT_I2C_FAULT
#include "soc/i2c_periph.h"
#include "esp_rom_gpio.h"
#endif

static const char *TAG = "i2c";

esp_err_t __real_i2c_master_transmit(i2c_master_dev_handle_t d, const uint8_t *w, size_t wn, int ms);
esp_err_t __real_i2c_master_multi_buffer_transmit(i2c_master_dev_handle_t d, i2c_master_transmit_multi_buffer_info_t *b, size_t n, int ms);
esp_err_t __real_i2c_master_transmit_receive(i2c_master_dev_handle_t d, const uint8_t *w, size_t wn, uint8_t *r, size_t rn, int ms);
esp_err_t __real_i2c_master_receive(i2c_master_dev_handle_t d, uint8_t *r, size_t rn, int ms);
esp_err_t __real_i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t addr, int ms);
esp_err_t __real_i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *cfg, i2c_master_dev_handle_t *ret);
esp_err_t __real_i2c_master_bus_rm_device(i2c_master_dev_handle_t d);
#if PT_I2C_PATCHED   /* the project's own copy of the driver (firmware/i2c-s3/esp_driver_i2c, POCKET TANK (d)) */
extern const char pt_i2c_patched_marker[];
esp_err_t i2c_master_bus_pt_soft_clear(i2c_master_bus_handle_t bus);
bool      i2c_master_bus_pt_timed_out(i2c_master_bus_handle_t bus);
#endif

static StaticSemaphore_t s_mx_buf;
static SemaphoreHandle_t s_mx;
static int s_sda = -1, s_scl = -1;
static i2c_master_bus_handle_t s_bus;
static bool s_boot_stuck, s_boot_freed;
static uint8_t s_prev_inflight; static uint16_t s_prev_fails;

/* the handle -> address map (the driver keeps the address private) */
#define MAP_N 16
static struct { i2c_master_dev_handle_t h; uint8_t addr; } s_map[MAP_N];
/* the failures by address (0: a handle not in the map) */
#define ST_N 12
static struct { uint8_t addr; uint16_t fail, tmo; } s_st[ST_N];
static uint32_t s_fails, s_recov, s_rests, s_refused, s_tmo; static uint8_t s_last;
static bool s_stuck;   /* the last recovery left a line held (neither clear freed it): until a line reads free again, no
                          transaction is started into it */
static i2c_guard_rule_t s_rule = { 0, I2C_GUARD_GAP_US, -I2C_GUARD_GAP_MAX_US, -I2C_GUARD_GAP_MAX_US };   /* (= i2c_guard_rule_init) */

/* the run's breadcrumb, in RTC memory (kept through every reset but a power loss): the address of a transaction in
   flight, and the failures so far - what a watchdog reset left in the middle of. A check word, so a power-on's
   garbage is never read as an address */
RTC_NOINIT_ATTR static uint32_t s_rtc_word, s_rtc_check;
#define RTC_TAG 0xA5u
static inline void rtc_put(uint8_t inflight) {
    uint32_t w = ((uint32_t)(s_fails > 0xFFFF ? 0xFFFF : s_fails) << 16) | ((uint32_t)inflight << 8) | RTC_TAG;
    s_rtc_word = w; s_rtc_check = ~w;
}

void i2c_guard_lock(void)   { if (s_mx) xSemaphoreTakeRecursive(s_mx, portMAX_DELAY); }
/* a transaction's own wait for the bus: its timeout, as the driver's bus lock waited before the guard (-1: for good) */
static bool lock_for(int ms) {
    if (!s_mx) return true;
    return xSemaphoreTakeRecursive(s_mx, ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(ms) + 1) == pdTRUE;
}
void i2c_guard_unlock(void) { if (s_mx) xSemaphoreGiveRecursive(s_mx); }

static uint8_t addr_of(i2c_master_dev_handle_t d) {
    for (int i = 0; i < MAP_N; i++) if (s_map[i].h == d) return s_map[i].addr;
    return 0;
}
static int line(int pin) { return pin < 0 ? 1 : gpio_get_level(pin); }
#if PT_I2C_FAULT
static const char *chip(uint8_t a);   /* (below, by the report) */
#endif
static bool lines_low(void) { return !line(s_sda) || !line(s_scl); }
/* the lines free within us microseconds? (polled every 50 us) */
static bool free_within(int us) {
    for (int t = 0; lines_low(); t += 50) { if (t >= us) return false; esp_rom_delay_us(50); }
    return true;
}
static bool timed_out(esp_err_t e) {
#if PT_I2C_PATCHED
    if (s_bus && i2c_master_bus_pt_timed_out(s_bus)) return true;
#endif
    return e == ESP_ERR_TIMEOUT;
}
/* the PMIC asked for a register (its status, REG 00): a real read through the driver's checks, not the probe (which
   skips the bus-busy check). Not tried while a line is still held: it could only fail. 1: answered, 0: failed */
static int pmic_read(void) {
    i2c_master_dev_handle_t dev = NULL;
    for (int i = 0; i < MAP_N; i++) if (s_map[i].h && s_map[i].addr == 0x34) dev = s_map[i].h;
    if (dev) { uint8_t reg = 0x00, v = 0; return __real_i2c_master_transmit_receive(dev, &reg, 1, &v, 1, 20) == ESP_OK; }
    return s_bus && __real_i2c_master_probe(s_bus, 0x34, 20) == ESP_OK;   /* (before the PMIC's own device is made: boot) */
}

/* THE RECOVERY: the controller's bus reset (its clear: 9 SCL pulses), then - a line still held - the software clear
   (the same pulses from the pins themselves, as the boot clear frees a stuck bus), then the PMIC read. Every wait in it
   is bounded: the driver's clear 50 ms at most, 1 ms each for the lines, the read 20 ms - well inside the 20 s task
   watchdog (0.4.3's stall was the driver's own unbounded wait after a NACK, fixed in the driver). by_hand: asked for
   (director, a board not found), outside the back-off */
static bool recover_locked(const char *why, bool held, bool by_hand) {
    const int sda0 = line(s_sda), scl0 = line(s_scl);
    s_recov++;
    esp_err_t e = s_bus ? i2c_master_bus_reset(s_bus) : ESP_ERR_INVALID_STATE;
    bool freed = free_within(1000), soft = false;
#if PT_I2C_PATCHED
    if (!freed && s_bus) { soft = true; i2c_master_bus_pt_soft_clear(s_bus); freed = free_within(1000); }
#endif
    const int sda1 = line(s_sda), scl1 = line(s_scl);
    const int pmic = freed ? pmic_read() : -1;
    s_stuck = !freed;
    if (!by_hand) i2c_guard_rule_recovered(&s_rule, esp_timer_get_time(), held, freed);
    ESP_LOGW(TAG, "I2C BUS RECOVERY %lu (%s): before SDA %s SCL %s | the bus reset %s%s | after SDA %s SCL %s | the PMIC read %s | the next no sooner than %lu s"
                  " | %lu failures so far (%lu touch rests, %lu refused with a line held), the last at 0x%02x",
             (unsigned long)s_recov, why, sda0 ? "high" : "LOW", scl0 ? "high" : "LOW", e == ESP_OK ? "ran" : esp_err_to_name(e),
             soft ? ", then the software clear" : "", sda1 ? "high" : "LOW", scl1 ? "high" : "LOW",
             pmic > 0 ? "answered" : pmic == 0 ? "FAILED" : "not tried (a line still held)", (unsigned long)(s_rule.gap_us / 1000000),
             (unsigned long)s_fails, (unsigned long)s_rests, (unsigned long)s_refused, s_last);
    return pmic > 0;
}
bool i2c_guard_recover(const char *why) {
    i2c_guard_lock();
    bool ok = recover_locked(why, lines_low(), true);
    i2c_guard_unlock();
    return ok;
}

static void begin(uint8_t a) { rtc_put(a); }
static esp_err_t end(uint8_t a, esp_err_t e, bool probe, bool refused) {
    if (e == ESP_OK || (probe && e == ESP_ERR_NOT_FOUND)) {      /* a probe that found nobody: an answer, not a fault */
        i2c_guard_rule_ok(&s_rule); rtc_put(0);
        return e;
    }
    const bool tmo = refused || (probe ? e == ESP_ERR_TIMEOUT : timed_out(e));
    s_fails++; s_last = a;
    if (refused) s_refused++;
    else if (tmo) s_tmo++;            /* a timeout the driver ran out (0.4.4: the heartbeat keeps the count) */
    int k = 0;
    while (k < ST_N && s_st[k].addr != a && (s_st[k].fail || s_st[k].tmo)) k++;
    if (k < ST_N) { s_st[k].addr = a; if (tmo) s_st[k].tmo++; else s_st[k].fail++; }
    rtc_put(0);
    const bool low = lines_low();   /* (the lock is held and the transaction is over: the bus is idle) */
    const bool rest = i2c_guard_is_touch_rest(a, tmo, low);
    if (rest) s_rests++;
    if (i2c_guard_rule_fail(&s_rule, esp_timer_get_time(), rest, low)) {
        const bool held = low && !free_within(I2C_GUARD_HOLD_US);   /* a short hold lets go by itself: not a stuck bus */
        if (i2c_guard_rule_should_recover(&s_rule, held))
            recover_locked(held ? (line(s_sda) ? "SCL held low" : "SDA held low") : "failures in a row", held, false);
    }
    return e;
}
/* a line the recovery could not free, still held: no transaction is started into it (it would only fail after its
   whole timeout) - ESP_ERR_TIMEOUT at once, counted as a failure. Only after a recovery that freed nothing: a line low
   for any other reason (our own controller left mid-byte) goes on to the driver, whose start resets the controller */
static bool refuse_now(void) {
    if (!s_stuck) return false;
    if (!lines_low()) { s_stuck = false; return false; }
    return true;
}
#if PT_I2C_FAULT
/* THE I2C FAULT (bench builds only): a line held low as a stuck chip holds it - taken from the controller and pulled
   low, again every 500 us while the hold lasts (the recovery's clears hand the pins back to the controller, as a chip
   holding SDA would not let them win), then given back. Armed by director `i2cfault`; starts at the next transaction
   to fault_addr (0: any), before it (delay 0) or that many microseconds into it */
static esp_timer_handle_t s_ft_tick, s_ft_end, s_ft_go;
static volatile int s_ft_pin = -1; static volatile bool s_ft_on; static int s_ft_sig, s_ft_ms, s_ft_delay, s_ft_skip; static uint8_t s_ft_addr; static bool s_ft_armed;
static void ft_hold(void) { gpio_set_direction(s_ft_pin, GPIO_MODE_INPUT_OUTPUT_OD); gpio_set_level(s_ft_pin, 0); }
static void ft_tick(void *a) { (void)a; if (s_ft_on) ft_hold(); }
static void ft_end(void *a) {
    (void)a; s_ft_on = false; esp_timer_stop(s_ft_tick);
    gpio_set_level(s_ft_pin, 1);
    esp_rom_gpio_connect_out_signal(s_ft_pin, s_ft_sig, false, false);   /* the pad back to the controller */
    ESP_LOGW(TAG, "i2cfault: the line let go");
}
static void ft_start(void) {
    s_ft_on = true; ft_hold();
    esp_timer_start_periodic(s_ft_tick, 500);
    esp_timer_start_once(s_ft_end, (uint64_t)s_ft_ms * 1000);
}
static void ft_go(void *a) { (void)a; ft_start(); }
static void fault_maybe(uint8_t a) {
    if (!s_ft_armed || (s_ft_addr && s_ft_addr != a)) return;
    if (s_ft_skip > 0) { s_ft_skip--; return; }   /* (the Nth transaction to it: the codec's reads come after its 22 writes) */
    s_ft_armed = false;
    if (s_ft_delay > 0) esp_timer_start_once(s_ft_go, s_ft_delay); else ft_start();
}
void i2c_guard_fault(bool sda, int ms, uint8_t addr, int delay_us, int skip) {
    if (!s_ft_tick) {
        const esp_timer_create_args_t t = { .callback = ft_tick, .name = "i2cft" }, e = { .callback = ft_end, .name = "i2cfe" }, g = { .callback = ft_go, .name = "i2cfg" };
        esp_timer_create(&t, &s_ft_tick); esp_timer_create(&e, &s_ft_end); esp_timer_create(&g, &s_ft_go);
    }
    if (s_ft_on || (s_ft_pin >= 0 && esp_timer_is_active(s_ft_go))) { ESP_LOGW(TAG, "i2cfault: one already running"); return; }
    i2c_guard_lock();
    s_ft_pin = sda ? s_sda : s_scl;
    s_ft_sig = sda ? i2c_periph_signal[0].sda_out_sig : i2c_periph_signal[0].scl_out_sig;   /* (the pocket boards' bus is I2C_NUM_0) */
    s_ft_ms = ms; s_ft_addr = addr; s_ft_delay = delay_us; s_ft_skip = skip; s_ft_armed = s_ft_pin >= 0;
    i2c_guard_unlock();
    ESP_LOGW(TAG, "i2cfault: %s to be held low %d ms, from transaction %d to %s from now (+%d us)", sda ? "SDA" : "SCL", ms, skip + 1,
             addr ? chip(addr) : "any chip", delay_us);
}
/* a probe of addr through the guard, as any caller's: with an absent address, a NACK - the hold set DELAY_US into it
   lands after the NACK, where the stock driver waited for its STOP for good (the watch's stall, 11-25) */
void i2c_guard_fault_probe(uint8_t addr) {
    const int64_t t0 = esp_timer_get_time();
    const esp_err_t e = s_bus ? i2c_master_probe(s_bus, addr, 50) : ESP_ERR_INVALID_STATE;
    ESP_LOGW(TAG, "i2cfault: probe 0x%02x: %s after %lld us", addr, esp_err_to_name(e), (long long)(esp_timer_get_time() - t0));
}
#define FAULT_MAYBE(a) fault_maybe(a)
#else
#define FAULT_MAYBE(a) ((void)0)
#endif
#define GUARDED(a, call, probe) do { \
        FAULT_MAYBE(a); \
        const bool held_ = refuse_now(); \
        begin(a); \
        e = end((a), held_ ? ESP_ERR_TIMEOUT : (call), (probe), held_); \
    } while (0)

esp_err_t __wrap_i2c_master_transmit(i2c_master_dev_handle_t d, const uint8_t *w, size_t wn, int ms) {
    if (!lock_for(ms)) return ESP_ERR_TIMEOUT;
    const uint8_t a = addr_of(d); esp_err_t e;
    GUARDED(a, __real_i2c_master_transmit(d, w, wn, ms), false);
    i2c_guard_unlock(); return e;
}
esp_err_t __wrap_i2c_master_multi_buffer_transmit(i2c_master_dev_handle_t d, i2c_master_transmit_multi_buffer_info_t *b, size_t n, int ms) {
    if (!lock_for(ms)) return ESP_ERR_TIMEOUT;
    const uint8_t a = addr_of(d); esp_err_t e;
    GUARDED(a, __real_i2c_master_multi_buffer_transmit(d, b, n, ms), false);
    i2c_guard_unlock(); return e;
}
esp_err_t __wrap_i2c_master_transmit_receive(i2c_master_dev_handle_t d, const uint8_t *w, size_t wn, uint8_t *r, size_t rn, int ms) {
    if (!lock_for(ms)) return ESP_ERR_TIMEOUT;
    const uint8_t a = addr_of(d); esp_err_t e;
    GUARDED(a, __real_i2c_master_transmit_receive(d, w, wn, r, rn, ms), false);
    i2c_guard_unlock(); return e;
}
esp_err_t __wrap_i2c_master_receive(i2c_master_dev_handle_t d, uint8_t *r, size_t rn, int ms) {
    if (!lock_for(ms)) return ESP_ERR_TIMEOUT;
    const uint8_t a = addr_of(d); esp_err_t e;
    GUARDED(a, __real_i2c_master_receive(d, r, rn, ms), false);
    i2c_guard_unlock(); return e;
}
esp_err_t __wrap_i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t addr, int ms) {
    if (!lock_for(ms)) return ESP_ERR_TIMEOUT;
    if (!s_bus) s_bus = bus;
    esp_err_t e;
    GUARDED((uint8_t)addr, __real_i2c_master_probe(bus, addr, ms), true);
    i2c_guard_unlock(); return e;
}
esp_err_t __wrap_i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *cfg, i2c_master_dev_handle_t *ret) {
    i2c_guard_lock();
    if (!s_bus) s_bus = bus;
    esp_err_t e = __real_i2c_master_bus_add_device(bus, cfg, ret);
    if (e == ESP_OK && ret && cfg) {
        int i = 0;
        while (i < MAP_N && s_map[i].h) i++;
        if (i < MAP_N) { s_map[i].h = *ret; s_map[i].addr = (uint8_t)cfg->device_address; }   /* (full: its failures count under 0x00) */
    }
    i2c_guard_unlock(); return e;
}
esp_err_t __wrap_i2c_master_bus_rm_device(i2c_master_dev_handle_t d) {
    i2c_guard_lock();
    esp_err_t e = __real_i2c_master_bus_rm_device(d);
    if (e == ESP_OK) for (int i = 0; i < MAP_N; i++) if (s_map[i].h == d) { s_map[i].h = NULL; s_map[i].addr = 0; }
    i2c_guard_unlock(); return e;
}

void i2c_guard_boot_clear(int sda, int scl) {
#if PT_I2C_PATCHED                    /* (0.4.4) which driver this image has, said once a boot: a bench build is never mistaken for a release */
    ESP_LOGI(TAG, "the I2C driver: %s", pt_i2c_patched_marker);
#else
    ESP_LOGW(TAG, "STOCK I2C DRIVER (ESP-IDF's own, unpatched): a bench control build, not for release");
#endif
#if PT_I2C_FAULT
    ESP_LOGW(TAG, "BENCH BUILD: i2c fault command (director i2cfault) - not for release");
#endif
    if (s_rtc_check == ~s_rtc_word && (s_rtc_word & 0xFF) == RTC_TAG) {   /* the run before's breadcrumb (a reset that kept RTC memory) */
        s_prev_inflight = (uint8_t)(s_rtc_word >> 8); s_prev_fails = (uint16_t)(s_rtc_word >> 16);
    }
    rtc_put(0);
    if (!s_mx) s_mx = xSemaphoreCreateRecursiveMutexStatic(&s_mx_buf);
    s_sda = sda; s_scl = scl;
    gpio_config_t io = { .pin_bit_mask = (1ULL << sda) | (1ULL << scl), .mode = GPIO_MODE_INPUT_OUTPUT_OD, .pull_up_en = GPIO_PULLUP_ENABLE };
    gpio_config(&io);
    gpio_set_level(scl, 1); gpio_set_level(sda, 1);
    esp_rom_delay_us(10);
    const bool sda_low = !gpio_get_level(sda);
    bool scl_low = !gpio_get_level(scl);
    for (int t = 0; scl_low && t < 100; t++) { esp_rom_delay_us(10); scl_low = !gpio_get_level(scl); }   /* a slave stretching the clock: up to 1 ms */
    /* as ESP-IDF's software clear: SCL low, SDA released; pulses while SDA stays low (at most nine - a slave sending
       a byte lets go by its ACK bit at the latest), then the STOP: SDA low -> high with SCL high */
    gpio_set_level(scl, 0); esp_rom_delay_us(5);
    for (int i = 0; i < 9 && !gpio_get_level(sda); i++) {
        gpio_set_level(scl, 1); esp_rom_delay_us(5);
        gpio_set_level(scl, 0); esp_rom_delay_us(5);
    }
    gpio_set_level(sda, 0); esp_rom_delay_us(5);
    gpio_set_level(scl, 1); esp_rom_delay_us(5);
    gpio_set_level(sda, 1); esp_rom_delay_us(10);
    s_boot_stuck = sda_low || scl_low;
    s_boot_freed = s_boot_stuck && gpio_get_level(sda) && gpio_get_level(scl);
    if (s_boot_stuck)
        ESP_LOGW(TAG, "the bus was STUCK at boot (SDA %s, SCL %s): clocked and stopped - %s", sda_low ? "LOW" : "high", scl_low ? "LOW" : "high",
                 s_boot_freed ? "both lines free now" : "STILL HELD (a chip holds a line: only a power cut frees it)");
}
bool     i2c_guard_boot_stuck(void)    { return s_boot_stuck; }
bool     i2c_guard_boot_freed(void)    { return s_boot_freed; }
uint8_t  i2c_guard_prev_inflight(void) { return s_prev_inflight; }
uint16_t i2c_guard_prev_fails(void)    { return s_prev_fails; }
uint32_t i2c_guard_fails(void)         { return s_fails; }
uint32_t i2c_guard_recoveries(void)    { return s_recov; }
uint32_t i2c_guard_timeouts(void)      { return s_tmo; }
uint8_t  i2c_guard_last_addr(void)     { return s_last; }

static const char *chip(uint8_t a) {
    switch (a) {
    case 0x34: return "PMIC AXP2101"; case 0x38: return "touch FT3168/FT5x06"; case 0x15: return "touch CST816"; case 0x5A: return "touch CST92xx";
    case 0x51: return "RTC PCF85063"; case 0x6A: case 0x6B: return "IMU QMI8658"; case 0x18: return "codec ES8311"; case 0x20: return "IO expander";
    case 0x40: case 0x41: case 0x42: case 0x43: return "mic ADC ES7210"; case 0: return "(a device not in the map)"; default: return "?";
    }
}
void i2c_guard_report(void) {
    ESP_LOGI(TAG, "I2C this boot: %lu failed transactions (%lu timed out, %lu touch rests, %lu refused with a line held), %lu bus recoveries, the next no sooner than %lu s%s%s",
             (unsigned long)s_fails, (unsigned long)s_tmo, (unsigned long)s_rests, (unsigned long)s_refused, (unsigned long)s_recov, (unsigned long)(s_rule.gap_us / 1000000),
             s_boot_stuck ? (s_boot_freed ? " | the bus was STUCK at boot and freed" : " | the bus was STUCK at boot and NOT freed") : "",
             s_prev_inflight ? " | the run before stopped INSIDE a transaction" : "");
    if (s_prev_inflight) ESP_LOGW(TAG, "  the run before stopped inside a transaction to 0x%02x (%s), after %u failures", s_prev_inflight, chip(s_prev_inflight), s_prev_fails);
    for (int k = 0; k < ST_N; k++)
        if (s_st[k].fail || s_st[k].tmo) ESP_LOGI(TAG, "  0x%02x %-22s %u failed, %u of them timeouts", s_st[k].addr, chip(s_st[k].addr), s_st[k].fail + s_st[k].tmo, s_st[k].tmo);
}
