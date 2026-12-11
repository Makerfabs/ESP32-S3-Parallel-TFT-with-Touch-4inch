/* home_net.h - the big screens' Wi-Fi rules (0.4.4, docs/home-wifi-0.4.4.md). Pure: the firmware's radio build
 * (net_port_esp.c, radio_hosted.c, link_port_hosted.c, main.c under CONFIG_POCKET_TANK_RADIO_HOSTED) decides through
 * these, and the sim's --selftest-home-wifi drives every case. The pocket boards never include this file.
 *
 * ONE RADIO, ONE OWNER. A big screen's C6 has one radio and one channel. A joined station pins it to the router's
 * channel and ESP-NOW would follow it there, away from the tanks on channel 1. So, as on the pocket boards (whose
 * station runs only at the boot's time check and in update mode, and whose link has a radio of its own), the radio has
 * ONE owner at a time - the link or the station - claimed under one lock before either starts and given back only when
 * it is done with the radio (the link: its goodbye sent; the station: off the network, its config cleared, its worker
 * finished). A claim while the other holds it is refused.
 *
 * THE STATION OFF, FAIL CLOSED. Leaving the network waits for the port's worker; a worker still busy after the wait (a C6
 * that stopped answering: hosted's requests take 5 s each) keeps the station's claim - LINK refuses, the next time check
 * refuses - and the worker itself finishes the off when it returns. Nothing is cleared under a live worker.
 *
 * THE C6: no station while the radio update (c6_ho.h) has business with it - a write of ours on probation (written,
 * seen unconfirmed, a greeting owed, the escape chain, a check left open) or the console's bench mark: the station's
 * bring-up resets the C6 and talks to it outside the relay, which the guard on an image on probation counts. Then, once
 * up, the C6 must run hosted 3 or later (our relay's, 3.0.9): the factory firmware a new board comes with (hosted 1.x)
 * is not asked for a station at all. The keeper's words say which: the radio's update is still to come (it runs by
 * itself after a minute of a quiet tank, or at LINK), or the radio cannot be used. */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ---- the owner ---- */
enum { HN_FREE = 0, HN_LINK = 1, HN_STATION = 2, HN_HANDOVER = 3 };   /* (HANDOVER: the C6's update, from its go to its end) */
static inline bool home_net_claim(uint8_t *owner, uint8_t who) { if (*owner != HN_FREE && *owner != who) return false; *owner = who; return true; }
static inline void home_net_release(uint8_t *owner, uint8_t who) { if (*owner == who) *owner = HN_FREE; }
/* (0.4.4, the integration review's 1) THE C6'S UPDATE is the radio's third owner: it claims the radio at its go and holds it
   through the write and the end, so no station (nor LINK) can start under it. And it does not start its check or get its
   go while the station holds the radio (a boot's time check dropped at the 45 s cap still letting go): that write could
   not be repaired over USB. */
static inline bool home_net_ho_may(uint8_t owner) { return owner != HN_STATION; }
/* the update's claim at READY (the re-check's 1): free -> it is the update's (MINE); the link -> go on as before 0.4.4 (LINK):
   a link that is closing has its goodbye waiting on the update task's own lock, and its claim keeps the station out until
   that goodbye - after the write; the station -> NO (not now: no try spent, the next boot) */
enum { HN_HO_NO, HN_HO_MINE, HN_HO_LINK };
static inline int home_net_ho_claim(uint8_t *owner) {
    if (*owner == HN_STATION) return HN_HO_NO;
    if (*owner == HN_LINK) return HN_HO_LINK;
    *owner = HN_HANDOVER; return HN_HO_MINE;
}

/* ---- the station's off (net_port_esp.c's hosted net_port_off and worker) ---- */
typedef struct { bool up, wbusy, owed; } home_net_sta_t;   /* up: on the radio (claimed); wbusy: the worker is in an op */
/* the off, after its wait: true = finish it now; false = the worker is still busy: the off is owed, everything kept */
static inline bool home_net_off_now(home_net_sta_t *s) { if (s->wbusy) { s->owed = true; return false; } return true; }
/* the worker returned from an op: true = it finishes an owed off itself */
static inline bool home_net_worker_done(home_net_sta_t *s) { s->wbusy = false; return s->owed; }
static inline void home_net_finished(home_net_sta_t *s) { s->up = false; s->owed = false; }   /* (the caller gives the claim back) */
/* a new op or the boot's time check may start: not while a worker runs or an off is owed */
static inline bool home_net_may_start(const home_net_sta_t *s) { return !s->wbusy && !s->owed; }

/* ---- the C6 ---- */
typedef struct {
    bool rec;                    /* the handover's record is this stage's, in this layout */
    bool ok, never, wrote, seen, greet, esc;   /* ... its fields (c6_ho.h c6_rec_t) */
    uint8_t phase;               /* ... C6PH_IDLE = 0 */
    bool bench;                  /* the console's `radio c6 update` greet mark (NVS radio/c6chk) */
} home_net_c6_t;
enum { HN_C6_MAY, HN_C6_PENDING, HN_C6_NEVER };
/* from the flash, before any bring-up. No record (a new install, an older layout, no stage): the C6's own answer decides */
static inline int home_net_c6_flash(const home_net_c6_t *c) {
    if (c->bench) return HN_C6_PENDING;
    if (!c->rec) return HN_C6_MAY;
    if (c->greet || c->esc || c->phase != 0 || c->wrote || c->seen) return HN_C6_PENDING;
    return HN_C6_MAY;
}
/* after the bring-up: the C6's hosted version (said: it answered the version request) */
static inline int home_net_c6_hosted(const home_net_c6_t *c, bool said, uint32_t major) {
    if (said && major >= 3) return HN_C6_MAY;
    return c->rec && c->never ? HN_C6_NEVER : HN_C6_PENDING;   /* (a stage the handover gave up on: it will not come) */
}

/* ---- the boot's time check ---- */
static inline bool home_net_boot_may(bool saved, int c6_flash) { return saved && c6_flash == HN_C6_MAY; }

/* ---- a clock that cannot be right (0.4.4: the Tab5 seeded 17 years ahead from an old save, its chip keeping it) ----
 * The pocket boards' first sync onto real time gives up after NET_FIRST_TRIES failed mornings (clock_gate.h: "the chip
 * keeps its own time"). For a clock years off that is a wrong clock a saved network could never repair. On a big screen a
 * clock 3 or more years past the build's year, or before it, is doubtful: its failed mornings are not counted toward the
 * cap, so every boot with a saved network asks until a sync sets it. Its correction is the first sync's rebase (main.c
 * net_clock_rebase): nothing lived for the jump either way, the stamps moved with it, the chip written. */
static inline int64_t home_net_year_start(int year) { return (int64_t)(year - 1970) * 31556952LL; }   /* (days of 365.2425: within a day) */
static inline bool home_net_clock_doubtful(int64_t now, int build_year) {
    return now < home_net_year_start(build_year) - 86400 || now >= home_net_year_start(build_year + 3);
}
static inline int home_net_gave(int gave, bool doubtful) { return doubtful ? 0 : gave; }

/* ---- the time's answer (SNTP, 48 bytes) ----
 * mode 4 (a server), stratum not 0 (a refusal), leap indicator not 3 (an unsynchronised clock), a transmit stamp after
 * 2023-11 and before `ceiling` (the build's year + 21: a server that is wildly ahead is not believed). */
static inline bool home_net_ntp_reply(const uint8_t *r, size_t n, int64_t ceiling, int64_t *unix_out) {
    if (n < 48 || (r[0] & 7) != 4 || r[1] == 0 || (r[0] >> 6) == 3) return false;
    const uint32_t secs = (uint32_t)r[40] << 24 | (uint32_t)r[41] << 16 | (uint32_t)r[42] << 8 | r[43];   /* seconds since 1900 */
    const int64_t u = (int64_t)secs - 2208988800LL;
    if (u <= 1700000000 || u >= ceiling) return false;
    *unix_out = u; return true;
}
/* the ceiling from __DATE__ ("Nov 27 2026"): the 1st of January of the build's year + 21 (days of 365.2425) */
#define HOME_NET_YEAR(d) (((d)[7] - '0') * 1000 + ((d)[8] - '0') * 100 + ((d)[9] - '0') * 10 + ((d)[10] - '0'))
#define HOME_NET_CEILING(d) ((int64_t)(HOME_NET_YEAR(d) + 21 - 1970) * 31556952LL)

/* ---- the boot's time check: when it gives up, and what the page says (0.4.4; Strato 11-28) ----
 * THE EARLY GIVE-UP. A big screen with a saved network not in range (taken to another room, a friend's house) waited the
 * whole 30 s at every first boot. Now the first look decides: the learned channel, then ONE sweep of them all (several
 * saved: one scan); nobody there -> the check gives up and the tank starts (~9 s on the 10.1). A network SEEN in that
 * look (it refused, went silent, gave no address) keeps its tries and the 30 s as before. THE LONG LOOK (the 30 s
 * sweeps for a network not seen) stays only for a clock that is SET and cannot be right (home_net_clock_doubtful: the
 * Tab5's 2044) - the case worth the wait. An unset clock (the 10.1, no chip, after a power cut) is not doubtful: it
 * resumes at the save. (The pocket boards: unchanged, their quick look as clock_gate.h decides.) */
static inline bool home_net_long_look(bool set, int64_t now, int build_year) { return set && home_net_clock_doubtful(now, build_year); }
/* do_connect_n's next try (the big screens' copy of its two stops): attempts = the tries for a network seen, quick = the
   tries while nobody is seen (0: no quick look), boot_sweep = the boot's sweeps on to the deadline for one not seen */
static inline bool home_net_try_more(int attempt, int attempts, bool seen, bool last_not_found, int quick, bool boot_sweep) {
    if (quick && !seen && attempt >= quick) return false;      /* the first look: still nobody there */
    if (attempt >= attempts && !(boot_sweep && last_not_found)) return false;
    return true;
}
/* several saved, nobody (else) in range after a scan: stop now (quick or early), else scan again while the time allows */
static inline bool home_net_scan_stop(bool quick, bool early, int left_ms, int pause_ms, int min_ms) { return quick || early || left_ms < pause_ms + min_ms; }

/* THE PAGE (render_clock_sync_line; the words and the 2 s APPROVED by Strato 11-28, "Approve as shown"): WAKING UP over one small line that says what the check is doing, the one layout
 * for the whole wait. While it looks: LOOKING FOR <THE NETWORK> (one saved, its name drawable and short), else
 * CHECKING THE TIME; on the network: CHECKING THE TIME. Got the time: the page just goes (the common case, and the
 * tank coming up says it). Every other ending holds its line HOME_NET_END_MS before the tank: */
enum { HN_END_GOT, HN_END_NOT_FOUND, HN_END_NO_JOIN, HN_END_NO_TIME, HN_END_RADIO };
#define HOME_NET_END_MS 2000
static inline const char *home_net_end_line(int end) {
    switch (end) {
    case HN_END_NOT_FOUND: return "NO NETWORK FOUND";
    case HN_END_NO_JOIN:   return "COULD NOT JOIN THE NETWORK";
    case HN_END_NO_TIME:   return "NO TIME FROM THE INTERNET";
    case HN_END_RADIO:     return "THE RADIO DID NOT ANSWER";
    default:               return NULL;
    }
}
/* the ending from the check's facts: got it; the radio failed (or the boot's cap passed); joined, no time; seen, no join; nobody seen */
static inline int home_net_end(bool got, bool radio, bool joined, bool seen) {
    return got ? HN_END_GOT : radio ? HN_END_RADIO : joined ? HN_END_NO_TIME : seen ? HN_END_NO_JOIN : HN_END_NOT_FOUND;
}
/* a network's name the pixel font draws as written (letters - drawn as capitals - digits, space, its few marks), at most max */
static inline bool home_net_name_shows(const char *s, size_t max) {
    size_t n = 0;
    for (; s && s[n]; n++) {
        const char ch = s[n];
        if (n >= max) return false;
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == ' ') continue;
        if (!strchr("?!.,-:'/+%", ch)) return false;
    }
    return n > 0 && s[0] != ' ';
}
#define HOME_NET_NAME_MAX 24
/* the line while it looks: out gets LOOKING FOR <NAME> (capitals) or CHECKING THE TIME */
static inline void home_net_look_line(char *out, size_t cap, int nsaved, const char *name, bool joined) {
    if (joined || nsaved != 1 || !home_net_name_shows(name, HOME_NET_NAME_MAX) || cap < 13 + HOME_NET_NAME_MAX) {
        snprintf(out, cap, "CHECKING THE TIME"); return; }
    size_t k = 0; const char *p = "LOOKING FOR ";
    while (*p) out[k++] = *p++;
    for (; *name; name++) out[k++] = (*name >= 'a' && *name <= 'z') ? (char)(*name - 32) : *name;
    out[k] = 0;
}
