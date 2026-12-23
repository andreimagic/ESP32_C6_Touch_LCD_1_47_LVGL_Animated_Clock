// ══════════════════════════════════════════════════════════════════════════════
//  WALDO (WaldoRF) — the step-powered pet (AMOLED only)
// ══════════════════════════════════════════════════════════════════════════════
//  Included by the sketch inside its quick-settings section (it uses qs_*,
//  the tune player, the step counter and the config), only when the board has
//  the hardware step counter (BOARD_HAS_PEDOMETER).
//
//  Waldo is a little robot whose face is the 1.47" LCD. He hatches from a pod
//  after 1,000 steps, grows from baby to child to grown-up with the steps and
//  days you give him, and never dies. BOOT hold opens his screen.
//
//  ── Drawing ──────────────────────────────────────────────────────────────────
//  The whole screen is pixel art on a 117 x 117 grid of 4 x 4-pixel cells
//  (466 px). Each frame the scene, Waldo and any particles are drawn into the
//  grid (RGB565, PSRAM); only the 9 x 9-cell tiles that differ from the last
//  frame are copied, enlarged, into an LVGL canvas and invalidated, so a
//  blinking eye or a turning gear redraws a few tiles, not the panel. About
//  7 frames a second while visible; nothing while the display is off. The time,
//  step count and step ring are ordinary LVGL widgets on top.
//
//  ── Pieces ───────────────────────────────────────────────────────────────────
//   state      NVS "waldo": where his steps started, when he hatched, the last
//              stage he showed. The stage itself is worked out from the step
//              counter and the clock every time (so it is never lost).
//   scenes     workshop (pod and baby), room (child, grown-up; the window
//              follows the clock), bedroom at night (in his nightcap).
//   speech     a white bubble upper right: babble as a baby, greetings later.
//   needs      a round bubble at 6 o'clock (this release: too hot); the same
//              icon shows as a home-clock complication.
//
//  Taps and holds are guarded against swipes; sounds wake the speaker
//  amplifier first (as the shortcut tones do), and stay quiet at night.

#include "waldo_art.h"
#include <esp_heap_caps.h>

// ── Tunables ─────────────────────────────────────────────────────────────────
#define WALDO_HATCH_STEPS     1000UL    // pod -> baby
#define WALDO_CHILD_DAYS      3         // baby -> child: days since hatching...
#define WALDO_CHILD_STEPS     9000UL    // ...and steps since hatching
#define WALDO_ADULT_DAYS      14        // child -> grown-up
#define WALDO_ADULT_STEPS     42000UL
#define WALDO_HOT_C           70.0f     // CPU temperature: too hot above...
#define WALDO_COOL_C          62.0f     // ...and fine again below
#define WALDO_SLEEP_FROM      (20 * 60 + 30)   // 20:30 — bedtime
#define WALDO_SLEEP_UNTIL     (7 * 60)         // 07:00
#define WALDO_FRAME_MS        140
// [waldo] fast = true — a test pace to see his whole life in an afternoon:
// growth steps and step milestones / 10, a "day" of his age = 10 minutes,
// a cell every 10 steps, hunger and boredom x10, pastimes every 30 s, need
// chirps up to every 3 minutes. Off by default.
static inline bool     waldo_fast()                { return cfg.waldo_fast; }
static inline uint32_t waldo_steps_k(uint32_t n)   { return waldo_fast() ? n / 10 : n; }
static inline uint32_t waldo_day_s()               { return waldo_fast() ? 600 : 86400; }

enum { WS_POD, WS_BABY, WS_CHILD, WS_ADULT };
enum { WALDO_NEED_NONE = 0, WALDO_NEED_SICK, WALDO_NEED_HOT, WALDO_NEED_HUNGRY,
       WALDO_NEED_SLEEPY, WALDO_NEED_BORED,
       WALDO_NEED_EVOLVE };   // not a need: he hatched / grew and his screen has not shown it yet (clock badge)

// ── State (NVS) ──────────────────────────────────────────────────────────────
struct WaldoSave {
  uint32_t magic;          // 'WLD1'
  uint32_t start_life;     // steps_lifetime() when the pod was made
  uint32_t hatched_at;     // unix time he hatched (0 = still a pod)
  uint32_t hatch_life;     // steps_lifetime() when he hatched
  uint8_t  seen_stage;     // the stage his screen last showed (for "I grew!")
  uint8_t  pad[3];
};
static WaldoSave waldo_s = {};
static bool      waldo_loaded = false;

static bool waldo_bk_dirty = false;            // something waldo.ini does not have yet
static void waldo_backup_save(bool force);
static void waldo_save()
{
  Preferences p;
  if (p.begin("waldo", false)) { p.putBytes("s", &waldo_s, sizeof(waldo_s)); p.end(); }
  waldo_bk_dirty = true;
  waldo_backup_save(true);                       // hatching / growing up: back it up straight away
}
static void waldo_load()
{
  if (waldo_loaded) return;
  waldo_loaded = true;
  Preferences p;
  bool ok = false;
  if (p.begin("waldo", true)) { ok = p.getBytes("s", &waldo_s, sizeof(waldo_s)) == sizeof(waldo_s); p.end(); }
  if (!ok || waldo_s.magic != 0x31444C57) {          // a brand-new pod
    memset(&waldo_s, 0, sizeof(waldo_s));
    waldo_s.magic = 0x31444C57;
    waldo_s.start_life = steps_lifetime();
    waldo_save();
  }
}
static uint32_t waldo_pod_steps()
{
  const uint32_t l = steps_lifetime();
  return l > waldo_s.start_life ? l - waldo_s.start_life : 0;
}
// The stage, from steps and days. Also records the hatching moment.
static int waldo_stage()
{
  waldo_load();
  if (cfg.waldo_force_stage >= 0) return cfg.waldo_force_stage;
  if (!waldo_s.hatched_at) {
    if (waldo_pod_steps() < waldo_steps_k(WALDO_HATCH_STEPS)) return WS_POD;
    waldo_s.hatched_at = (uint32_t)time(nullptr);
    waldo_s.hatch_life = steps_lifetime();
    waldo_save();
  }
  const time_t now = time(nullptr);
  const uint32_t days  = (now > (time_t)waldo_s.hatched_at) ? (uint32_t)(now - waldo_s.hatched_at) / waldo_day_s() : 0;
  // (guarded: if the step totals ever restarted below his hatching mark, count
  // from zero instead of wrapping round to billions)
  const uint32_t steps = steps_lifetime() > waldo_s.hatch_life ? steps_lifetime() - waldo_s.hatch_life : 0;
  if (days >= WALDO_ADULT_DAYS && steps >= waldo_steps_k(WALDO_ADULT_STEPS)) return WS_ADULT;
  if (days >= WALDO_CHILD_DAYS && steps >= waldo_steps_k(WALDO_CHILD_STEPS)) return WS_CHILD;
  return WS_BABY;
}
static bool waldo_night()
{
  const time_t t = time(nullptr); struct tm tm; localtime_r(&t, &tm);
  const int m = tm.tm_hour * 60 + tm.tm_min;
  // New Year's Eve: he stays up for the fireworks (until 00:30)
  if ((tm.tm_mon == 11 && tm.tm_mday == 31) || (tm.tm_mon == 0 && tm.tm_mday == 1 && m < 30)) return false;
  return m >= WALDO_SLEEP_FROM || m < WALDO_SLEEP_UNTIL;
}
// Too hot: the CPU's own sensor, with a gap so it does not flicker on and off
static bool waldo_hot()
{
  static bool hot = false;
  static uint32_t last = 0; static float c = 0;
  if (!last || millis() - last > 3000) { last = millis(); c = temperatureRead(); }
  if (!hot && c >= WALDO_HOT_C) hot = true;
  else if (hot && c <= WALDO_COOL_C) hot = false;
  return hot;
}
// ── Life: energy, happiness, energy cells (NVS "waldo" / "l") ────────────────
//  Energy and happiness run 0..100 and drop slowly by day (none at night):
//  energy about 4 an hour, happiness 3. Every 100 steps make an energy cell
//  (up to 9 banked); a hold on the left of his screen plugs one in (+25
//  energy). A game played from his screen (hold right) gives +20 happiness,
//  reaching the daily goal +20. He never dies: at worst he is sick — out of
//  energy and unhappy — until he is fed and played with again.
struct WaldoLife {
  uint32_t magic;          // 'WLF1'
  float    energy, happy;
  uint32_t cells;          // banked energy cells
  uint32_t cell_mark;      // steps_lifetime() already turned into cells
  uint32_t last_t;         // unix time of the last update
  uint32_t goal_day;       // YYYYMMDD the goal bonus was given
  uint32_t games, feeds;
  uint16_t knit, drawn, built, reads;   // pastime sessions (what they leave behind)
  uint32_t milestones;                  // bits, see waldo_milestones()
  uint8_t  sick;
  uint8_t  pad[3];
};
static WaldoLife waldo_l = {};
static bool      waldo_l_loaded = false;
static uint32_t  waldo_l_saved  = 0;
static bool      waldo_say_goal = false;      // tell him "GOAL!" at the next visit
static bool      waldo_say_fun  = false;      // "That was fun!" after a game
static const char *waldo_milestone_line = nullptr;   // a milestone to celebrate
static bool      waldo_restored = false;      // brought back from waldo.ini: "I remember you!"

static void waldo_life_save()
{
  Preferences p;
  if (p.begin("waldo", false)) { p.putBytes("l", &waldo_l, sizeof(waldo_l)); p.end(); }
  waldo_l_saved = millis();
  waldo_bk_dirty = true;
}
static void waldo_life_load()
{
  if (waldo_l_loaded) return;
  waldo_l_loaded = true;
  Preferences p; bool ok = false;
  if (p.begin("waldo", true)) { ok = p.getBytes("l", &waldo_l, sizeof(waldo_l)) == sizeof(waldo_l); p.end(); }
  if (!ok || waldo_l.magic != 0x31464C57) {
    memset(&waldo_l, 0, sizeof(waldo_l));
    waldo_l.magic = 0x31464C57;
    waldo_l.energy = 70; waldo_l.happy = 70; waldo_l.cells = 3;   // a little start-up gift
    waldo_l.cell_mark = steps_lifetime();
    waldo_l.last_t = (uint32_t)time(nullptr);
    waldo_life_save();
  }
}
static void waldo_life_update()
{
  waldo_life_load();
  const time_t now = time(nullptr);
  bool changed = false;
  // cells from steps
  const uint32_t life = steps_lifetime();
  if (life > waldo_l.cell_mark) {
    const uint32_t per = waldo_fast() ? 10 : 100;      // steps per energy cell
    const uint32_t n = (life - waldo_l.cell_mark) / per;
    if (n) { waldo_l.cells = min((uint32_t)9, waldo_l.cells + n); waldo_l.cell_mark += n * per; changed = true; }
  }
  if (waldo_stage() == WS_POD || now < 1735689600) { waldo_l.last_t = (uint32_t)now; return; }
  // slow decay by day
  if (waldo_l.last_t && now > (time_t)waldo_l.last_t) {
    const uint32_t dt = min((uint32_t)(now - waldo_l.last_t), (uint32_t)(7 * 86400));
    if (dt >= 60) {
      const float day = dt < 1800 ? (waldo_night() ? 0.0f : 1.0f) : 0.5625f;   // 13.5 h of 24 awake
      const float h = dt / 3600.0f * day * (waldo_fast() ? 10.0f : 1.0f);
      waldo_l.energy = max(0.0f, waldo_l.energy - 4.0f * h);
      waldo_l.happy  = max(0.0f, waldo_l.happy  - 3.0f * h);
      waldo_l.last_t = (uint32_t)now;
      changed = true;
    }
  } else waldo_l.last_t = (uint32_t)now;
  // the daily goal
  if (steps_today() >= cfg.step_goal) {
    struct tm tm; localtime_r(&now, &tm);
    const uint32_t k = (uint32_t)(tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
    if (waldo_l.goal_day != k) {
      waldo_l.goal_day = k; waldo_l.happy = min(100.0f, waldo_l.happy + 20); waldo_say_goal = true; changed = true;
    }
  }
  // (the old one-line milestones are now Discoveries: waldo_discover.h)
  // sick: out of energy and unhappy; well again once fed and played with
  if (!waldo_l.sick && waldo_l.energy < 1 && waldo_l.happy < 10) { waldo_l.sick = 1; changed = true; }
  if (waldo_l.sick && waldo_l.energy >= 40 && waldo_l.happy >= 30) { waldo_l.sick = 0; changed = true; }
  if (changed && millis() - waldo_l_saved > 600000UL) waldo_life_save();
}
static bool waldo_sleepy_time()            // the half hour before bed
{
  const time_t t = time(nullptr); struct tm tm; localtime_r(&t, &tm);
  const int m = tm.tm_hour * 60 + tm.tm_min;
  return m >= WALDO_SLEEP_FROM - 30 && m < WALDO_SLEEP_FROM;
}
static int waldo_need_eval()
{
  if (waldo_stage() == WS_POD) return WALDO_NEED_NONE;
  if (waldo_l.sick)             return WALDO_NEED_SICK;
  if (waldo_hot())              return WALDO_NEED_HOT;
  if (waldo_l.energy < 30)      return WALDO_NEED_HUNGRY;
  if (waldo_sleepy_time())      return WALDO_NEED_SLEEPY;
  if (waldo_l.happy < 35)       return WALDO_NEED_BORED;
  return WALDO_NEED_NONE;
}
static void waldo_chirp(int count, bool baby);
static void waldo_say(const char *text, uint32_t ms = 3200);
// Every 5 s, whether or not his screen is open: update his life, and chirp
// once when a new need appears (at most every 30 min, by day, not muted, and
// only on the home clock or with the display off — never over a game).
static int waldo_need_cached = 0;
// He hatched or grew, and his screen has not played it yet: the clock shows a
// gold sparkle badge until Waldo is opened (the animation then plays there).
static int  wd_pending();                      // waldo_discover.h
static void wd_update();
static bool waldo_evolve_pending()
{
  waldo_load();
  return waldo_s.seen_stage != 0xFF && waldo_stage() > waldo_s.seen_stage;
}
static void waldo_bg_tick(lv_timer_t *)
{
  waldo_life_update();
  wd_update();                                   // Discoveries: counters, anything newly found
  const int need = (waldo_evolve_pending() || wd_pending() >= 0) ? WALDO_NEED_EVOLVE : waldo_need_eval();
  static int chirped = 0; static uint32_t last_chirp = 0;
  if (need && need != chirped && !waldo_night() && cfg.menu_sounds &&
      (home_clock_visible() || BOARD_DISPLAY_IS_OFF()) &&
      (!last_chirp || millis() - last_chirp > (waldo_fast() ? 180000UL : 1800000UL))) {
    static Note call[3];
    call[0] = { 1047, 90 }; call[1] = { 880, 90 }; call[2] = { 1175, 140 };
    tune_stop();
    tune_notes = call; tune_total = 3; tune_step = 0;
    uint32_t d = 1;
    if (!BOARD_SPEAKER_READY()) { BOARD_SPEAKER_WARM(SC_AMP_SETTLE_MS + 800); d = SC_AMP_SETTLE_MS; }
    tune_timer = lv_timer_create(tune_tick_cb, d, nullptr);
    lv_timer_set_repeat_count(tune_timer, -1);
    chirped = need; last_chirp = millis();
  }
  if (!need) chirped = 0;
  waldo_need_cached = need;
}
static int waldo_need_now()
{
  static lv_timer_t *bg = nullptr;
  if (!bg) { bg = lv_timer_create(waldo_bg_tick, 5000, nullptr); waldo_bg_tick(nullptr); }
  return waldo_need_cached;
}

// ── Need badge (home complication and the bubble on his screen) ──────────────
static lv_color_t waldo_need_ring(int need)
{
  switch (need) {
    case WALDO_NEED_HUNGRY: return lv_color_make(255, 120, 90);
    case WALDO_NEED_BORED:  return lv_color_make(120, 180, 255);
    case WALDO_NEED_SLEEPY: return lv_color_make(200, 180, 255);
    case WALDO_NEED_SICK:   return lv_color_make(255, 150, 170);
    case WALDO_NEED_EVOLVE: return lv_color_make(255, 205, 70);
    default:                return lv_color_make(255, 110, 80);      // hot
  }
}
static int waldo_need_icon(int need, int spin)
{
  switch (need) {
    case WALDO_NEED_HUNGRY: return WI_HUNGRY;
    case WALDO_NEED_BORED:  return WI_BALL0 + (spin % 6);
    case WALDO_NEED_SLEEPY: return WI_SLEEPY;
    case WALDO_NEED_SICK:   return WI_SICK;
    default:                return WI_HOT;
  }
}
// Paint icon `ic` at `scale` into a canvas buffer over the badge colour
static void waldo_icon_paint(uint16_t *buf, int scale, int ic, uint16_t bg)
{
  const int W = 16 * scale;
  for (int y = 0; y < 16; y++)
    for (int x = 0; x < 16; x++) {
      const uint8_t v = WALDO_ICONS[ic][y * 16 + x];
      const uint16_t c = v ? WALDO_PAL[v] : bg;
      for (int dy = 0; dy < scale; dy++)
        for (int dx = 0; dx < scale; dx++) buf[(y * scale + dy) * W + x * scale + dx] = c;
    }
}
static int waldo_badge_spin = 0;   // beach-ball frame (his screen spins it)
// `holder` becomes a round badge `size` px wide with the need's icon in it.
// Its canvas buffer is freed with the badge.
static void waldo_need_badge(lv_obj_t *holder, int need, int size)
{
  if (!holder || !need) return;
  const lv_color_t bgc = lv_color_make(14, 14, 22);
  lv_obj_set_size(holder, size, size);
  lv_obj_set_style_radius(holder, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(holder, bgc, 0);
  lv_obj_set_style_bg_opa(holder, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(holder, size >= 56 ? 4 : 2, 0);
  lv_obj_set_style_border_color(holder, waldo_need_ring(need), 0);
  lv_obj_set_style_pad_all(holder, 0, 0);
  lv_obj_set_scrollable(holder, false);
  lv_obj_set_clickable(holder, false);
  const int scale = size >= 56 ? 3 : 2;
  lv_obj_t *cv = lv_obj_get_child(holder, 0);
  uint16_t *buf;
  if (!cv) {
    buf = (uint16_t *)heap_caps_malloc(16 * scale * 16 * scale * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) return;
    cv = lv_canvas_create(holder);
    lv_canvas_set_buffer(cv, buf, 16 * scale, 16 * scale, LV_COLOR_FORMAT_RGB565);
    lv_obj_center(cv);
    lv_obj_add_event_cb(cv, [](lv_event_t *e) {
      lv_obj_t *c = lv_event_get_target_obj(e);
      lv_draw_buf_t *db = lv_canvas_get_draw_buf(c);
      if (db && db->data) heap_caps_free(db->data);
    }, LV_EVENT_DELETE, nullptr);
  } else {
    buf = (uint16_t *)lv_canvas_get_draw_buf(cv)->data;
  }
  const uint16_t bg = (uint16_t)(((14 >> 3) << 11) | ((14 >> 2) << 5) | (22 >> 3));
  if (need == WALDO_NEED_EVOLVE) {                     // a gold four-point sparkle
    const int W = 16 * scale;
    const uint16_t gold = (uint16_t)(((255 >> 3) << 11) | ((215 >> 2) << 5) | (80 >> 3));
    const uint16_t core = (uint16_t)(((255 >> 3) << 11) | ((250 >> 2) << 5) | (220 >> 3));
    for (int y = 0; y < 16; y++)
      for (int x = 0; x < 16; x++) {
        const int dx = abs(2 * x - 15), dy = abs(2 * y - 15);         // half-cells from the centre
        uint16_t c = bg;
        if (dx + 3 * dy <= 15 || 3 * dx + dy <= 15) c = gold;
        if (dx + dy <= 3) c = core;
        for (int yy = 0; yy < scale; yy++)
          for (int xx = 0; xx < scale; xx++) buf[(y * scale + yy) * W + x * scale + xx] = c;
      }
  } else {
    waldo_icon_paint(buf, scale, waldo_need_icon(need, waldo_badge_spin), bg);
  }
  lv_obj_invalidate(cv);
}

// ── Screen ───────────────────────────────────────────────────────────────────
#define WG 117                       // grid cells across (x4 = 468 px)
#define WT 9                         // tile size in cells (13 x 13 tiles)
#define WTN ((WG + WT - 1) / WT)

static lv_obj_t   *wl_cv       = nullptr;     // the canvas (466 x 466)
static uint16_t   *wl_px       = nullptr;     // its pixels (PSRAM)
static uint16_t   *wl_grid     = nullptr;     // this frame (cells)
static uint16_t   *wl_prev     = nullptr;     // last frame
static lv_timer_t *wl_timer    = nullptr;
static lv_obj_t   *wl_time     = nullptr;
static lv_obj_t   *wl_steps    = nullptr;
static lv_obj_t   *wl_arc      = nullptr;
static lv_obj_t   *wl_bubble   = nullptr;     // speech
static lv_obj_t   *wl_say_lbl  = nullptr;
static lv_obj_t   *wl_need     = nullptr;     // need bubble at 6 o'clock
static uint32_t    wl_f        = 0;           // frame counter
static uint32_t    wl_say_until = 0;
static uint32_t    wl_next_chat = 0;
static int         wl_need_shown = 0;
static int         wl_stage    = WS_POD;
static int         wl_anim     = 0;           // 0 none, 1 hatching, 2 growing up (see waldo_render), 3 milestone sparkles
static int         wl_from_stage = WS_POD;    // the stage before it (drawn until the flash)
static int         wl_anim_f   = 0;
static bool        wl_open     = false;
static int         wl_feed_f   = -1;          // feeding: an energy cell drops in
static int         wl_wake_f   = -1;          // first visit of the morning: he stretches and yawns
static int         wl_giggle_f = -1;          // a triple tap: he giggles, eyes shut, wiggling
static int         wl_jump_f   = -1;          // a swipe up: a slow jump
static int         wl_spr_x = 27, wl_spr_y = 40, wl_spr_vy = 36, wl_spr_vw = 31;   // where his visor is
RTC_DATA_ATTR static int wl_morning_yday = -1;   // the day he last said good morning (kept in deep sleep)
static lv_obj_t   *wl_hint_l   = nullptr;     // "hold: feed" / "hold: play"
static lv_obj_t   *wl_hint_r   = nullptr;
static lv_obj_t   *wl_stats    = nullptr;     // stats card (hold top middle)
static uint32_t    wl_stats_until = 0;
// Tilt: hold the device ~45° to one side for 1 s and he walks out that way;
// level it again and he walks back in. wl_dx shifts him sideways (grid cells).
#define WALDO_TILT_OUT      0.707f    // sin 45°: sideways share of gravity to leave
#define WALDO_TILT_IN       0.5f      // sin 30°: back under this to call him in
#define WALDO_TILT_HOLD_MS  500       // held this long, so a passing tilt only makes him sway
#define WALDO_TILT_BACK_MS  200
#define WALDO_TILT_LEAN     0.26f     // sin 15°: from here he leans downhill (feedback, no exit)
#define WALDO_LEAN_PX       8         // how far he leans at the exit angle
#define WALDO_AWAY_DX       96        // fully out of view
#define WALDO_PEEK_DX       46        // half his face peeks in from the round edge
static int         wl_dx       = 0;           // his sideways offset now
static int         wl_dx_target = 0;
static int         wl_away     = 0;           // 0 here, -1 out left, +1 out right
static float       wl_tilt_f   = 0;           // smoothed sideways tilt (-1..1)
static int         wl_lean     = 0;           // leaning downhill before he leaves (px, signed)
// where he stands: leaning, with a little wobble while he leans
static inline int waldo_lean_px() { return wl_lean ? wl_lean + ((wl_f / 2) % 2 ? 1 : 0) * (wl_lean > 0 ? 1 : -1) : 0; }
static uint32_t    wl_tilt_since = 0;
static bool        wl_tilt_armed = true;      // must be level again before the next exit
static uint32_t    wl_peek_at  = 0, wl_peek_until = 0;
static bool        wl_back_say = false;       // greet when he is back in place
static inline bool waldo_away() { return wl_away != 0 && abs(wl_dx) >= 60; }
static inline bool waldo_walking_sideways() { return wl_dx != wl_dx_target; }
static inline int  waldo_side_bounce() { return waldo_walking_sideways() ? ((wl_f % 4) == 2 ? 2 : (wl_f % 4) ? 1 : 0) : 0; }

static inline uint16_t RGB(uint8_t r, uint8_t g, uint8_t b)
{ return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)); }

// ── Grid painting ──
static inline void gput(int x, int y, uint16_t c) { if ((unsigned)x < WG && (unsigned)y < WG) wl_grid[y * WG + x] = c; }
static void grect(float x0, float y0, float x1, float y1, uint16_t c)
{
  int a = max(0, (int)x0), b = max(0, (int)y0), e = min(WG, (int)x1), f = min(WG, (int)y1);
  for (int y = b; y < f; y++) for (int x = a; x < e; x++) wl_grid[y * WG + x] = c;
}
static void gdisc(float cx, float cy, float r, uint16_t c)
{
  for (int y = max(0, (int)(cy - r - 1)); y < min(WG, (int)(cy + r + 2)); y++)
    for (int x = max(0, (int)(cx - r - 1)); x < min(WG, (int)(cx + r + 2)); x++)
      if ((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy) <= r * r) wl_grid[y * WG + x] = c;
}
static void gline(float x0, float y0, float x1, float y1, uint16_t c, int w = 1)
{
  const int n = (int)(max(fabsf(x1 - x0), fabsf(y1 - y0)) * 2) + 1;
  for (int i = 0; i <= n; i++) {
    const float t = (float)i / n;
    grect(x0 + (x1 - x0) * t, y0 + (y1 - y0) * t, x0 + (x1 - x0) * t + w, y0 + (y1 - y0) * t + w, c);
  }
}
static void gsprite(int fr, int ox, int oy)
{
  const uint8_t *d = WALDO_FRAMES[fr];
  for (int y = 0; y < 64; y++) {
    const int gy = oy + y; if ((unsigned)gy >= WG) continue;
    for (int x = 0; x < 64; x++) {
      const uint8_t v = d[y * 64 + x];
      const int gx = ox + x;
      if (v && (unsigned)gx < WG) wl_grid[gy * WG + gx] = WALDO_PAL[v];
    }
  }
}
static uint16_t lighten(uint16_t c, int k)   // k 0..255 towards warm white
{
  int r = (c >> 11) << 3, g = ((c >> 5) & 63) << 2, b = (c & 31) << 3;
  r = min(255, r + 40 * k / 255); g = min(255, g + 32 * k / 255); b = min(255, b + 10 * k / 255);
  return RGB(r, g, b);
}
// Evolution sequence helpers: the whole frame towards white, and a sprite lit up
static inline uint16_t whiten(uint16_t c, int k)          // k 0..255: towards (255, 250, 235)
{
  const int r = (c >> 11) << 3, g = ((c >> 5) & 63) << 2, b = (c & 31) << 3;
  return RGB(r + (255 - r) * k / 255, g + (250 - g) * k / 255, b + (235 - b) * k / 255);
}
static void gwhite(int k) { if (k > 0) { k = min(255, k); for (int i = 0; i < WG * WG; i++) wl_grid[i] = whiten(wl_grid[i], k); } }
static void gsprite_lit(int fr, int ox, int oy, int k)
{
  const uint8_t *d = WALDO_FRAMES[fr];
  for (int y = 0; y < 64; y++) {
    const int gy = oy + y; if ((unsigned)gy >= WG) continue;
    for (int x = 0; x < 64; x++) {
      const uint8_t v = d[y * 64 + x];
      const int gx = ox + x;
      if (v && (unsigned)gx < WG) wl_grid[gy * WG + gx] = whiten(WALDO_PAL[v], k);
    }
  }
}
static void gZ(int x, int y, int s, uint16_t c)                // a pixel "Z"
{
  for (int i = 0; i < s; i++) { gput(x + i, y, c); gput(x + i, y + s - 1, c); gput(x + s - 1 - i, y + i, c); }
}

// ── Scenes ──
static void gear(float cx, float cy, float r, int teeth, float phase, uint16_t c, uint16_t hole)
{
  for (int y = (int)(cy - r - 3); y < (int)(cy + r + 3); y++)
    for (int x = (int)(cx - r - 3); x < (int)(cx + r + 3); x++) {
      const float dx = x + 0.5f - cx, dy = y + 0.5f - cy, d = sqrtf(dx * dx + dy * dy);
      const float a = atan2f(dy, dx) + phase;
      if (d <= r || (d <= r + 2 && cosf(a * teeth) > 0.3f)) gput(x, y, d < r * 0.35f ? hole : c);
    }
}
static void scene_workshop(bool pod_stage, float progress)
{
  const uint16_t wall = RGB(38, 42, 54), peg = RGB(52, 57, 72);
  for (int i = 0; i < WG * WG; i++) wl_grid[i] = wall;
  for (int y = 6; y < 80; y += 6) for (int x = 4 + ((y / 6) % 2) * 3; x < WG; x += 6) gput(x, y, peg);
  // blueprint of Waldo
  grect(8, 22, 40, 50, RGB(40, 90, 170)); grect(9, 23, 39, 49, RGB(48, 104, 190));
  const uint16_t bl = RGB(220, 235, 255);
  for (int a = 0; a < 360; a += 6) gput(24 + 9 * cosf(a * DEG_TO_RAD), 38 + 9 * sinf(a * DEG_TO_RAD), bl);
  grect(18, 35, 31, 40, bl); grect(19, 36, 30, 39, RGB(48, 104, 190));
  gline(14, 28, 34, 28, bl); grect(20, 25, 29, 28, bl);
  for (int x = 11; x < 38; x += 4) gput(x, 46, RGB(150, 180, 230));
  // tools
  gline(86, 24, 86, 40, RGB(150, 150, 160), 2); grect(83, 22, 90, 25, RGB(150, 150, 160));
  grect(96, 22, 99, 34, RGB(220, 180, 60)); gline(97, 34, 97, 44, RGB(170, 170, 180));
  grect(104, 30, 111, 34, RGB(120, 120, 130)); gline(107, 34, 107, 46, RGB(150, 100, 60), 2);
  gear(16, 64, 6, 8, wl_f * 0.12f, RGB(110, 118, 136), wall);
  gear(26, 72, 4, 6, -(float)wl_f * 0.18f, RGB(130, 138, 156), wall);
  // bench
  grect(0, 84, WG, 89, RGB(150, 104, 64)); grect(0, 84, WG, 85, RGB(180, 130, 84)); grect(0, 89, WG, WG, RGB(30, 32, 40));
  grect(10, 89, 14, WG, RGB(110, 76, 48)); grect(103, 89, 107, WG, RGB(110, 76, 48));
  // lamp and its warm light
  gline(104, 84, 98, 60, RGB(70, 74, 84), 2); gline(98, 60, 86, 52, RGB(70, 74, 84), 2);
  gdisc(84, 53, 4, RGB(210, 200, 160));
  {
    const float lx = 84, ly = 55; float dx = 58 - lx, dy = 74 - ly; const float dl = sqrtf(dx * dx + dy * dy); dx /= dl; dy /= dl;
    for (int y = 52; y < 84; y++) for (int x = 30; x < 92; x++) {
      const float vx = x + 0.5f - lx, vy = y + 0.5f - ly, d = sqrtf(vx * vx + vy * vy);
      if (d < 4 || d > 44) continue;
      if ((vx * dx + vy * dy) / d > 0.86f) wl_grid[y * WG + x] = lighten(wl_grid[y * WG + x], (int)(255 * (1 - d / 44)));
    }
  }
  // cradle (+ hatch progress while a pod)
  grect(40, 80, 78, 85, RGB(90, 96, 110)); grect(42, 81, 76, 83, RGB(60, 64, 76));
  if (pod_stage) grect(44, 81, 44 + 30 * min(1.0f, progress), 83, RGB(80, 220, 140));
  gline(40, 83, 20, 86, RGB(30, 30, 34));
}
static void scene_window_sky(int x0, int y0, int x1, int y1)
{
  const time_t t = time(nullptr); struct tm tm; localtime_r(&t, &tm);
  const int h = tm.tm_hour;
  const bool night = h < 6 || h >= 21, dawn = h >= 6 && h < 8, dusk = h >= 18 && h < 21;
  const uint16_t top = night ? RGB(14, 18, 44) : dawn ? RGB(250, 170, 120) : dusk ? RGB(200, 110, 120) : RGB(120, 190, 245);
  const uint16_t low = night ? RGB(20, 26, 60) : dawn ? RGB(255, 210, 160) : dusk ? RGB(240, 150, 100) : RGB(150, 210, 250);
  grect(x0, y0, x1, (y0 + y1) / 2, top); grect(x0, (y0 + y1) / 2, x1, y1, low);
  if (night) {
    gdisc(x0 + 19, y0 + 7, 3.5f, RGB(240, 236, 200)); gdisc(x0 + 21, y0 + 6, 3, top);
    const int st[5][2] = { { 4, 4 }, { 8, 16 }, { 23, 18 }, { 16, 12 }, { 3, 10 } };
    for (int i = 0; i < 5; i++) if ((wl_f / 4 + i) % 5) gput(x0 + st[i][0], y0 + st[i][1], RGB(255, 255, 220));
  } else {
    gdisc(x0 + 20, y0 + 6, 3.5f, dawn || dusk ? RGB(255, 170, 90) : RGB(255, 220, 90));
    const float cx = x0 + fmodf(wl_f * 0.25f, (float)(x1 - x0 + 14)) - 10;
    for (int k = 0; k < 4; k++) {
      static const float ox[4] = { 0, 5, 10, 5 }, oy[4] = { 0, -2, 0, 1 }, rr[4] = { 3, 4, 3, 3 };
      const float px = cx + ox[k], py = y0 + 10 + oy[k];
      for (int y = (int)(py - rr[k]); y <= (int)(py + rr[k]); y++)
        for (int x = (int)(px - rr[k]); x <= (int)(px + rr[k]); x++)
          if (x >= x0 && x < x1 && y >= y0 && y < y1 &&
              (x + 0.5f - px) * (x + 0.5f - px) + (y + 0.5f - py) * (y + 0.5f - py) <= rr[k] * rr[k])
            gput(x, y, RGB(250, 250, 255));
    }
  }
}
static void scene_room()
{
  const uint16_t wall = RGB(66, 72, 104), stripe = RGB(72, 79, 112);
  for (int i = 0; i < WG * WG; i++) wl_grid[i] = wall;
  for (int x = 0; x < WG; x += 8) grect(x, 0, x + 1, 80, stripe);
  grect(0, 78, WG, 80, RGB(150, 110, 70)); grect(0, 80, WG, WG, RGB(122, 86, 54));
  for (int y = 84; y < WG; y += 7) grect(0, y, WG, y + 1, RGB(104, 72, 44));
  // window: real-time sky
  grect(10, 32, 40, 60, RGB(210, 190, 150));
  scene_window_sky(12, 34, 38, 58);
  grect(24, 34, 26, 58, RGB(210, 190, 150)); grect(12, 45, 38, 47, RGB(210, 190, 150));
  // shelf with a swaying plant
  grect(84, 56, 104, 58, RGB(150, 110, 70)); grect(88, 48, 96, 56, RGB(190, 90, 60));
  const int sway = (int)lroundf(sinf(wl_f / 16.0f * 6.283f));
  gdisc(92 + sway, 45, 5, RGB(60, 150, 80)); gdisc(89 + sway, 42, 3, RGB(80, 180, 100));
  grect(98, 50, 103, 56, RGB(90, 140, 200));
  // rug
  for (int y = 96; y < 112; y++) for (int x = 24; x < 94; x++) {
    const float a = (x + 0.5f - 58.5f) / 34, b = (y + 0.5f - 104) / 7;
    if (a * a + b * b <= 1) {
      const float c = (x + 0.5f - 58.5f) / 30, d = (y + 0.5f - 104) / 5.5f;
      wl_grid[y * WG + x] = (c * c + d * d <= 1) ? RGB(170, 70, 80) : RGB(200, 170, 90);
    }
  }
}
static void scene_bedroom_bg()
{
  const uint16_t wall = RGB(22, 26, 52);
  for (int i = 0; i < WG * WG; i++) wl_grid[i] = wall;
  for (int x = 0; x < WG; x += 8) grect(x, 0, x + 1, 80, RGB(26, 31, 60));
  grect(0, 80, WG, WG, RGB(50, 40, 46));
  grect(10, 30, 40, 58, RGB(90, 80, 70));
  grect(12, 32, 38, 56, RGB(14, 18, 44));
  gdisc(31, 39, 4.5f, RGB(240, 236, 200)); gdisc(33, 38, 4, RGB(14, 18, 44));
  const int st[5][2] = { { 16, 36 }, { 20, 50 }, { 35, 52 }, { 28, 46 }, { 15, 44 } };
  for (int i = 0; i < 5; i++) if ((wl_f / 4 + i) % 5) gput(st[i][0], st[i][1], RGB(255, 255, 220));
  grect(24, 32, 26, 56, RGB(90, 80, 70)); grect(12, 43, 38, 45, RGB(90, 80, 70));
  grect(18, 96, 100, 106, RGB(110, 76, 50)); grect(16, 84, 20, 106, RGB(130, 90, 58)); grect(98, 80, 102, 106, RGB(130, 90, 58));
}
static void scene_bedroom_fg()
{
  grect(22, 86, 98, 100, RGB(60, 90, 170)); grect(22, 86, 98, 88, RGB(90, 120, 200));
  for (int x = 26; x < 96; x += 8) grect(x, 93, x + 4, 94, RGB(80, 110, 190));
  for (int k = 0; k < 3; k++) {                                   // Zz drifting up, fading
    const float p = fmodf(wl_f + k * 32 / 3.0f, 32) / 32.0f;
    const int x = (int)(80 + p * 14 + 2 * sinf(p * 6.28f)), y = (int)(44 - p * 30), s = 3 + (int)(p * 3);
    const float a = 1 - p;
    gZ(x, y, s, RGB(22 + (int)((200 - 22) * a), 26 + (int)((210 - 26) * a), 52 + (int)((255 - 52) * a)));
  }
}
// Hot: flushed cheeks, a sweat drop, a little desk fan
static void props_hot(int ox, int oy)
{
  const uint16_t red = RGB(220, 64, 64);
  gput(ox + 11, oy + 44, red); gput(ox + 12, oy + 46, red); gput(ox + 52, oy + 44, red); gput(ox + 51, oy + 46, red);
  const float dy = (wl_f % 12) * 0.7f;
  gdisc(ox + 8, oy + 10 + dy, 1.6f, RGB(150, 210, 255)); grect(ox + 7.5f, oy + 7 + dy, ox + 8.5f, oy + 9 + dy, RGB(150, 210, 255));
  grect(94, 80, 100, 86, RGB(90, 96, 110)); grect(96, 70, 98, 80, RGB(90, 96, 110));
  gdisc(97, 66, 6, RGB(180, 186, 200)); gdisc(97, 66, 2, RGB(90, 96, 110));
  for (int k = 0; k < 3; k++) {
    const float an = wl_f * 0.9f + k * 2.094f;
    grect(97 + 4 * cosf(an), 66 + 4 * sinf(an), 99 + 4 * cosf(an), 68 + 4 * sinf(an), RGB(120, 126, 140));
    const int x = 88 - (int)((wl_f * 3 + k * 9) % 20);
    grect(x, 60 + k * 5, x + 5, 61 + k * 5, RGB(150, 190, 240));
  }
}

// Outside, walking (while steps come in): the season follows the calendar.
// Hills and trees scroll at different speeds; petals, leaves or snow drift.
static int waldo_season()                    // 0 spring, 1 summer, 2 autumn, 3 winter
{
  const time_t t = time(nullptr); struct tm tm; localtime_r(&t, &tm);
  const int m = tm.tm_mon;                   // meteorological seasons
  return (m >= 2 && m <= 4) ? 0 : (m >= 5 && m <= 7) ? 1 : (m >= 8 && m <= 10) ? 2 : 3;
}
static void scene_walk_bg(int season)
{
  static const uint8_t SKY[4][3]   = { {140,200,245}, {110,185,245}, {150,180,210}, {170,190,215} };
  static const uint8_t HILL1[4][3] = { {140,200,140}, {110,170,140}, {170,150,100}, {225,232,242} };
  static const uint8_t HILL2[4][3] = { {110,190,100}, { 80,160, 90}, {150,120, 70}, {240,244,250} };
  static const uint8_t PATH[4][3]  = { {214,196,150}, {214,190,140}, {190,160,120}, {210,220,232} };
  for (int i = 0; i < 10; i++) {
    const uint8_t *k = SKY[season];
    grect(0, i * 6, WG, i * 6 + 6, RGB(min(255, k[0] + i * 5), min(255, k[1] + i * 4), min(255, k[2] + i * 2)));
  }
  grect(0, 60, WG, WG, RGB(SKY[season][0], SKY[season][1], SKY[season][2]));
  if (season != 3) gdisc(92, 30, 6, RGB(255, 220, 90));
  for (int c = 0; c < 2; c++) {                                   // two clouds drifting
    const float cx = fmodf((c ? 64 : 20) - wl_f * 0.3f + 280, 140) - 15, cy = c ? 18 : 26;
    const uint16_t cc = season == 3 ? RGB(235, 240, 248) : RGB(250, 250, 255);
    gdisc(cx, cy, 4, cc); gdisc(cx + 5, cy - 2, 5, cc); gdisc(cx + 10, cy, 4, cc); gdisc(cx + 5, cy + 1, 4, cc);
  }
  const uint16_t h1 = RGB(HILL1[season][0], HILL1[season][1], HILL1[season][2]);
  const uint16_t h2 = RGB(HILL2[season][0], HILL2[season][1], HILL2[season][2]);
  for (int x = 0; x < WG; x++) {
    const int y1 = (int)(62 + 5 * sinf((x + wl_f * 0.5f) / 9.0f));
    const int y2 = (int)(70 + 4 * sinf((x + wl_f * 1.2f) / 6.0f + 1));
    grect(x, y1, x + 1, WG, h1); grect(x, y2, x + 1, WG, h2);
  }
  const uint16_t pc = RGB(PATH[season][0], PATH[season][1], PATH[season][2]);
  grect(0, 96, WG, WG, pc);
  const uint16_t pd = RGB(max(0, PATH[season][0] - 24), max(0, PATH[season][1] - 24), max(0, PATH[season][2] - 24));
  for (int x = -12; x < WG; x += 11) { const int xx = x + (int)fmodf(-wl_f * 2.5f + 1100, 11); grect(xx, 100, xx + 4, 101, pd); }
  static const uint8_t LEAF[4][3] = { {110,190,90}, {46,140,70}, {220,120,40}, {0,0,0} };
  static const uint8_t DARK[4][3] = { {70,150,70}, {30,104,52}, {170,80,30}, {0,0,0} };
  for (int k = 0; k < 4; k++) {                                   // trees
    const float x = fmodf(6 + k * 40 - wl_f * 1.2f + 1600, 160) - 20;
    grect(x - 1, 70, x + 2, 81, RGB(110, 74, 44));
    if (season != 3) {
      gdisc(x + 0.5f, 67, 7, RGB(DARK[season][0], DARK[season][1], DARK[season][2]));
      gdisc(x - 0.5f, 66, 6, RGB(LEAF[season][0], LEAF[season][1], LEAF[season][2]));
      if (season == 0) { const uint16_t b = RGB(250, 180, 200);
        grect(x - 3, 64, x - 1, 66, b); grect(x + 2, 62, x + 4, 64, b); grect(x + 3, 67, x + 5, 69, b); }
      if (season == 2) { const uint16_t b = RGB(240, 180, 60);
        grect(x - 3, 64, x - 1, 66, b); grect(x + 2, 62, x + 4, 64, b); }
    } else {
      gline(x, 70, x - 4, 65, RGB(110, 74, 44)); gline(x, 70, x + 4, 64, RGB(110, 74, 44)); gline(x, 70, x, 61, RGB(110, 74, 44));
      grect(x - 5, 64, x - 2, 65, RGB(250, 252, 255)); grect(x + 3, 63, x + 6, 64, RGB(250, 252, 255)); grect(x - 1, 60, x + 2, 61, RGB(250, 252, 255));
    }
  }
  if (season == 0)                                               // flowers along the path
    for (int i = 0; i < WG; i += 9) { const int xx = (int)fmodf(i - wl_f * 2.5f + 1170, WG); grect(xx, 92, xx + 2, 94, (i / 9) % 2 ? RGB(250, 240, 120) : RGB(240, 150, 190)); }
  if (season == 3) {                                             // a snowman going by
    const float sx = fmodf(100 - wl_f * 1.2f + 1600, 160) - 20;
    gdisc(sx, 90, 5, RGB(250, 252, 255)); gdisc(sx, 82, 3.5f, RGB(250, 252, 255)); grect(sx + 2, 82, sx + 5, 83, RGB(240, 140, 40));
  }
}
static void scene_walk_fg(int season)
{
  for (int k = 0; k < 3; k++) {                                   // dust puffs behind
    const float p = (float)((wl_f + k * 3) % 9) / 9;
    grect(24 - p * 14, 96 - p * 3, 26 - p * 14, 98 - p * 3, RGB(200, 176, 128));
  }
  if (season == 1) return;
  for (int i = 0; i < 28; i++) {                                  // petals / leaves / snow
    const uint32_t h = (uint32_t)i * 2654435761u;
    const float px = (float)(h % WG), py = (float)((h >> 8) % WG), ph = (float)((h >> 16) % 100) / 100;
    const float x = fmodf(px - wl_f * 1.5f + sinf(wl_f * 0.3f + ph * 6) * 2 + 10 * WG, WG);
    const float y = fmodf(py + wl_f * (season == 3 ? 1.2f : 0.9f), WG);
    const uint16_t c = season == 3 ? RGB(250, 252, 255) : season == 2 ? (ph < 0.5f ? RGB(230, 130, 40) : RGB(200, 90, 30)) : RGB(250, 190, 210);
    grect(x, y, x + (season == 3 ? 1 : 2), y + 1, c);
  }
}
// Sprite with a red winter scarf at the collar (grown-up, outside)
static void gsprite_scarf(int fr, int ox, int oy)
{
  gsprite(fr, ox, oy);
  const uint16_t red = RGB(220, 64, 64);
  for (int y = 48; y <= 50; y++) for (int x = 10; x < 54; x++)    // just under the collar line
    if (WALDO_FRAMES[fr][y * 64 + x]) gput(ox + x, oy + y, red);
}

// The grown-up's clothes today: his judo gi (headband, black belt) all day
// after a big step day (1.5x the goal, today or yesterday), else the explorer
static int waldo_costume_base()
{
  const uint32_t big = cfg.step_goal + cfg.step_goal / 2;
  if (steps_today() >= big || steps_yesterday() >= big) return WF_JUDO_HAPPY;
  return WF_ADULT_HAPPY;
}

// ── Pastimes (Waldorf-inspired) ──────────────────────────────────────────────
//  When he is content and awake in his room, he busies himself with something,
//  changing every 3 minutes: knitting, drawing, blocks, guitar, drums, and
//  once grown up reading and judo practice on tatami (or nothing in
//  particular). What he makes stays: the scarf grows a stripe per knitting
//  session, drawings hang on the wall, the block tower grows. Guitar, drums
//  and judo only by day (9–19); guitar and drums with a short riff or beat
//  when one starts on screen.
enum { PT_NONE, PT_KNIT, PT_DRAW, PT_BLOCKS, PT_GUITAR, PT_DRUMS, PT_READ, PT_JUDO };
static int wl_pastime = PT_NONE;
static int waldo_pastime_pick()
{
  // (talking doesn't interrupt: his speech bubble simply shows on top)
  if (wl_stage < WS_CHILD || wl_need_shown || waldo_night()) return PT_NONE;
  const time_t t = time(nullptr); struct tm tm; localtime_r(&t, &tm);
  int list[10], n = 0;
  list[n++] = PT_NONE; list[n++] = PT_KNIT; list[n++] = PT_DRAW; list[n++] = PT_BLOCKS;
  if (tm.tm_hour >= 9 && tm.tm_hour < 19) { list[n++] = PT_GUITAR; list[n++] = PT_DRUMS; }
  if (wl_stage == WS_ADULT) list[n++] = PT_READ;
  if (wl_stage == WS_ADULT && tm.tm_hour >= 9 && tm.tm_hour < 19) list[n++] = PT_JUDO;
  const uint32_t slot = (uint32_t)t / (waldo_fast() ? 30 : 180);
  return list[(slot * 2654435761u >> 7) % n];
}
static void waldo_pastime_done(int pt)       // a session ended: keep what it made
{
  switch (pt) {
    case PT_KNIT:   waldo_l.knit++;  break;
    case PT_DRAW:   waldo_l.drawn++; break;
    case PT_BLOCKS: waldo_l.built++; break;
    case PT_READ:   waldo_l.reads++; break;
    case PT_JUDO:   break;                   // practice: happier, nothing to keep
    default: return;
  }
  waldo_l.happy = min(100.0f, waldo_l.happy + 3);
  waldo_life_save();
}
static void waldo_pastime_sound(int pt)
{
  if (!cfg.menu_sounds || (pt != PT_GUITAR && pt != PT_DRUMS)) return;
  static Note riff[4];
  if (pt == PT_GUITAR) { riff[0] = { 392, 120 }; riff[1] = { 523, 120 }; riff[2] = { 587, 120 }; riff[3] = { 784, 220 }; }
  else { riff[0] = { SFX_BOOM(220), 140 }; riff[1] = { SFX_NOISE(1700), 120 };
         riff[2] = { SFX_BOOM(220), 140 }; riff[3] = { SFX_NOISE(1700), 160 }; }
  tune_stop(); tune_notes = riff; tune_total = 4; tune_step = 0;
  uint32_t d = 1;
  if (!BOARD_SPEAKER_READY()) { BOARD_SPEAKER_WARM(SC_AMP_SETTLE_MS + 1000); d = SC_AMP_SETTLE_MS; }
  tune_timer = lv_timer_create(tune_tick_cb, d, nullptr); lv_timer_set_repeat_count(tune_timer, -1);
}
static void gmitt(float x, float y) { gdisc(x, y, 4.2f, RGB(48, 34, 28)); gdisc(x, y, 3.2f, RGB(242, 243, 246)); }
static void gnote(float x, float y)
{
  const uint16_t c = RGB(250, 240, 200);
  gdisc(x, y, 1.8f, c); grect(x + 1, y - 7, x + 2, y, c); grect(x + 1, y - 7, x + 4, y - 6, c);
}
static void props_pastime(int pt, int ox, int oy)
{
  switch (pt) {
    case PT_KNIT: {
      const int a = (wl_f / 2) % 2 ? 1 : -1;
      gmitt(ox + 20, oy + 58 + a * 0.5f); gmitt(ox + 44, oy + 58 - a * 0.5f);
      gline(ox + 12, oy + 49 + a, ox + 38, oy + 63, RGB(170, 116, 62), 2);
      gline(ox + 52, oy + 49 - a, ox + 26, oy + 63, RGB(170, 116, 62), 2);
      gdisc(ox + 12, oy + 49 + a, 1.8f, RGB(220, 70, 70)); gdisc(ox + 52, oy + 49 - a, 1.8f, RGB(220, 70, 70));
      const int rows = min(16, 6 + (int)waldo_l.knit * 2);
      for (int i = 0; i < rows; i++)
        grect(ox + 26, oy + 60 + i, ox + 38, oy + 61 + i, (i / 3) % 2 ? RGB(245, 200, 90) : RGB(220, 80, 80));
      const float roll = sinf(wl_f / 32.0f * 6.283f) * 1.5f;
      gdisc(84 + roll, 96, 6, RGB(230, 90, 110));
      for (int an = 0; an < 360; an += 40)
        gline(84 + roll, 96, 84 + roll + 5 * cosf((an + roll * 30) * DEG_TO_RAD), 96 + 5 * sinf((an + roll * 30) * DEG_TO_RAD), RGB(200, 70, 90));
      gline(79 + roll, 95, ox + 38, oy + 72, RGB(230, 90, 110));
      break;
    }
    case PT_DRAW: {
      const uint16_t wood = RGB(150, 104, 64);
      gline(88, 52, 82, 100, wood, 2); gline(100, 52, 106, 100, wood, 2); gline(94, 52, 94, 104, RGB(130, 90, 56), 2);
      grect(80, 48, 109, 74, RGB(250, 246, 236)); grect(80, 48, 109, 49, wood);
      const int pic = waldo_l.drawn % 3;
      if (pic == 0) { gdisc(102, 55, 3, RGB(255, 200, 60)); grect(82, 66, 107, 72, RGB(110, 190, 100));
                      grect(86, 58, 92, 66, RGB(210, 90, 80)); for (int x = 86; x < 93; x++) gput(x, 57 - abs(x - 89) / 2, RGB(160, 60, 60)); }
      else if (pic == 1) { grect(82, 66, 107, 72, RGB(110, 190, 100)); grect(93, 58, 96, 67, RGB(120, 80, 50));
                           gdisc(94.5f, 56, 5, RGB(60, 150, 80)); gdisc(101, 53, 2.5f, RGB(255, 200, 60)); }
      else { gdisc(94.5f, 61, 8, RGB(240, 240, 245)); grect(88, 58, 101, 64, RGB(10, 10, 20));
             gput(91, 60, RGB(70, 150, 255)); gput(98, 60, RGB(70, 150, 255)); grect(86, 52, 103, 55, RGB(226, 196, 155)); }
      const int k = (wl_f / 3) % 4;                          // the crayon at work
      gmitt(ox + 54 + (k == 1) - (k == 3), oy + 52 - (k == 2));
      gline(ox + 56, oy + 50, ox + 60, oy + 44, RGB(70, 130, 230), 2);
      grect(18, 100, 21, 108, RGB(220, 70, 70)); grect(22, 100, 25, 108, RGB(250, 200, 60));
      grect(26, 100, 29, 108, RGB(70, 170, 90)); grect(30, 100, 33, 108, RGB(70, 130, 230));
      break;
    }
    case PT_BLOCKS: {
      const int h = min(8, 2 + (int)waldo_l.built);
      static const uint8_t BC[4][3] = { {200,150,90}, {180,120,70}, {220,170,100}, {240,200,120} };
      for (int i = 0; i < h; i++) {
        const int y = 98 - i * 6, x = 18 + ((i % 2) ? 1 : 0);
        grect(x, y, x + 8, y + 6, RGB(BC[i % 4][0], BC[i % 4][1], BC[i % 4][2]));
        grect(x, y, x + 8, y + 1, RGB(250, 225, 170));
      }
      static const uint8_t RB[6][3] = { {235,64,64}, {250,150,40}, {250,220,60}, {90,190,80}, {60,140,230}, {150,90,210} };
      for (int i = 0; i < 6; i++) {
        const float R = 18 - i * 2.5f;
        for (int a = 0; a <= 180; a += 3)
          for (float rr = R - 2.4f; rr <= R - 0.4f; rr += 0.9f)
            gput((int)(88 + rr * cosf(a * DEG_TO_RAD)), (int)(104 - rr * sinf(a * DEG_TO_RAD)), RGB(RB[i][0], RB[i][1], RB[i][2]));
      }
      break;
    }
    case PT_READ: {
      gmitt(ox + 16, oy + 58); gmitt(ox + 48, oy + 58);
      grect(ox + 17, oy + 52, ox + 47, oy + 64, RGB(120, 60, 50));          // cover
      grect(ox + 19, oy + 53, ox + 31, oy + 63, RGB(250, 246, 236));        // pages
      grect(ox + 33, oy + 53, ox + 45, oy + 63, RGB(250, 246, 236));
      for (int i = 0; i < 4; i++) {
        grect(ox + 21, oy + 55 + i * 2, ox + 30, oy + 56 + i * 2, RGB(170, 170, 180));
        grect(ox + 35, oy + 55 + i * 2, ox + 44, oy + 56 + i * 2, RGB(170, 170, 180));
      }
      break;
    }
    default: break;
  }
  if (pt == PT_GUITAR || pt == PT_DRUMS)
    for (int k = 0; k < 3; k++) {
      const float p = (float)((wl_f + k * 6) % 18) / 18;
      gnote((pt == PT_GUITAR ? 84 : 8) + k * 10 + sinf(p * 6) * 2, 60 - p * 34);
    }
}
// Drawings he made hang on the wall (up to three frames)
static void decor_gallery()
{
  const int n = min(3, (int)waldo_l.drawn);
  static const int FX[3] = { 86, 99, 72 }, FY[3] = { 24, 28, 18 };
  for (int i = 0; i < n; i++) {
    const int x = FX[i], y = FY[i];
    grect(x, y, x + 10, y + 9, RGB(150, 110, 70)); grect(x + 1, y + 1, x + 9, y + 8, RGB(250, 246, 236));
    if (i % 3 == 0) { grect(x + 2, y + 5, x + 8, y + 7, RGB(110, 190, 100)); gput(x + 7, y + 2, RGB(255, 200, 60)); }
    else if (i % 3 == 1) { grect(x + 4, y + 4, x + 6, y + 7, RGB(120, 80, 50)); gdisc(x + 5, y + 3.5f, 2, RGB(60, 150, 80)); }
    else { grect(x + 2, y + 3, x + 8, y + 6, RGB(10, 10, 20)); gput(x + 3, y + 4, RGB(70, 150, 255)); gput(x + 6, y + 4, RGB(70, 150, 255)); }
  }
}
// Judo practice (a pastime): tatami on the floor and a scroll on the wall
static void decor_dojo()
{
  const uint16_t mat = RGB(196, 188, 116), mat2 = RGB(182, 176, 104), edge = RGB(44, 56, 46);
  grect(0, 80, WG, WG, mat);
  // rows of 2:1 mats, alternate rows offset by half a mat (the usual laying)
  for (int r = 0; r < 3; r++) {
    const int y0 = 80 + r * 13, y1 = min(WG, y0 + 13);
    const int off = (r % 2) ? -13 : 0;
    for (int x0 = off; x0 < WG; x0 += 26) {
      grect(x0 + 1, y0 + 1, x0 + 25, y1 - 1, ((x0 / 26 + r) % 2) ? mat : mat2);
      for (int y = y0 + 3; y < y1 - 1; y += 3) grect(x0 + 2, y, x0 + 24, y + 1, RGB(170, 164, 98));   // weave
      grect(x0, y0, x0 + 26, y0 + 1, edge); grect(x0, y1 - 1, x0 + 26, y1, edge);                       // cloth borders
      grect(x0, y0, x0 + 1, y1, edge);
    }
  }
  // hanging scroll: wooden rods, cream paper, one brush stroke and a red seal
  const int sx = 46, sy = 8;
  grect(sx - 1, sy, sx + 13, sy + 2, RGB(110, 76, 46)); grect(sx + 5, sy - 4, sx + 7, sy, RGB(60, 50, 40));
  grect(sx, sy + 2, sx + 12, sy + 26, RGB(240, 232, 208));
  grect(sx + 5, sy + 5, sx + 8, sy + 20, RGB(24, 24, 30));
  gline(sx + 3, sy + 10, sx + 10, sy + 7, RGB(24, 24, 30), 2); gline(sx + 6, sy + 14, sx + 2, sy + 19, RGB(24, 24, 30), 2);
  gline(sx + 7, sy + 14, sx + 11, sy + 18, RGB(24, 24, 30), 2);
  grect(sx + 8, sy + 21, sx + 11, sy + 24, RGB(200, 40, 40));
  grect(sx - 1, sy + 26, sx + 13, sy + 28, RGB(110, 76, 46));
}
// Birthdays from config.ini [birthdays]: bunting, balloons, a cake with candles, confetti
static bool waldo_bday()
{
  static uint32_t at = 0; static bool v = false;
  if (!at || millis() - at > 60000UL) { at = millis() | 1; v = is_birthday_today(); }
  return v;
}
static void decor_birthday(bool workshop, bool balloons = true)
{
  static const uint16_t C[5] = { RGB(255, 90, 100), RGB(255, 210, 70), RGB(90, 180, 255), RGB(130, 220, 120), RGB(200, 120, 255) };
  // bunting
  for (int x = 0; x < WG; x++) gput(x, 4 + (int)(4 * sinf(x * 3.1416f / WG)), RGB(230, 230, 236));
  for (int i = 0, x = 3; x < WG - 6; x += 10, i++) {
    const int y = 5 + (int)(4 * sinf((x + 3) * 3.1416f / WG));
    for (int r = 0; r < 6; r++) grect(x + r * 0.5f, y + r, x + 7 - r * 0.5f, y + r + 1, C[i % 5]);
  }
  if (!workshop && balloons) {                                       // balloons by the window (not over the scroll / menu board)
    const float bob = sinf(wl_f / 12.0f * 6.283f) * 0.8f;
    gline(51, 26 + bob, 54, 44, RGB(220, 220, 230)); gline(59, 22 - bob, 54, 44, RGB(220, 220, 230));
    gdisc(51, 21 + bob, 4.5f, C[0]); gput(50, 19 + bob, RGB(255, 200, 200));
    gdisc(59, 17 - bob, 4.5f, C[2]); gput(58, 15 - bob, RGB(200, 230, 255));
  }
  // cake on the floor (on the bench in the workshop)
  const int cx = 99, cy = workshop ? 84 : 100;
  grect(cx - 13, cy, cx + 13, cy + 2, RGB(235, 235, 242));
  grect(cx - 11, cy - 10, cx + 11, cy, RGB(240, 150, 170));
  grect(cx - 11, cy - 10, cx + 11, cy - 8, RGB(255, 246, 236));
  for (int x = cx - 10; x < cx + 11; x += 3) grect(x, cy - 8, x + 1, cy - 6, RGB(255, 246, 236));   // drips
  grect(cx - 7, cy - 16, cx + 7, cy - 10, RGB(255, 246, 236));
  for (int x = cx - 6; x < cx + 7; x += 3) gput(x, cy - 13, C[(x / 3) % 5]);                        // sprinkles
  for (int k = 0; k < 3; k++) {                                      // candles, flickering
    const int x = cx - 4 + k * 4;
    grect(x, cy - 21, x + 1, cy - 16, C[(k + 2) % 5]);
    const bool fl = ((wl_f + k * 2) % 6) < 3;
    gput(x, cy - 22, RGB(255, 200, 60)); gput(x, cy - 23, fl ? RGB(255, 240, 150) : RGB(255, 150, 50));
    if (fl) gput(x, cy - 24, RGB(255, 250, 200));
  }
  // confetti drifting down (a dozen pieces: few tiles change each frame)
  for (int i = 0; i < 12; i++) {
    const float y = fmodf(i * 29.0f + wl_f * 0.7f, 110.0f) + 6;
    const float x = fmodf(i * 37.0f + 6 * sinf((wl_f + i * 9) / 10.0f), (float)WG);
    if ((i + wl_f / 4) % 2) grect(x, y, x + 2, y + 1, C[i % 5]); else grect(x, y, x + 1, y + 2, C[i % 5]);
  }
}
// Calendar decorations in his room
static void decor_calendar()
{
  const time_t t = time(nullptr); struct tm tm; localtime_r(&t, &tm);
  if (tm.tm_mon == 11 && tm.tm_mday <= 6) {                          // Sinterklaas
    const int sx = 24, sy = 90;                                       // shoe with a carrot for the horse
    grect(sx, sy, sx + 16, sy + 7, RGB(150, 60, 40)); grect(sx + 10, sy - 6, sx + 17, sy + 7, RGB(150, 60, 40));
    grect(sx, sy + 5, sx + 18, sy + 7, RGB(90, 40, 30)); grect(sx + 11, sy - 6, sx + 16, sy - 4, RGB(110, 44, 30));
    gline(sx + 13, sy - 6, sx + 19, sy - 16, RGB(240, 140, 40), 2); grect(sx + 19, sy - 19, sx + 21, sy - 15, RGB(80, 170, 70));
    for (int i = 0; i < 9; i++) {                                     // a chocolate letter W
      grect(96 + i * 0.5f, 86 + i, 98 + i * 0.5f, 87 + i, RGB(110, 64, 36));
      grect(104 - i * 0.5f, 86 + i, 106 - i * 0.5f, 87 + i, RGB(110, 64, 36));
    }
    grect(99, 90, 103, 92, RGB(110, 64, 36));
    const int pn[5][2] = { { 90, 96 }, { 84, 99 }, { 96, 100 }, { 88, 103 }, { 100, 95 } };
    for (int i = 0; i < 5; i++) gdisc(pn[i][0], pn[i][1], 1.4f, RGB(150, 96, 50));   // pepernoten
    const int px = 86, py = 22;                                       // Sint's mitre on the wall
    grect(px, py, px + 14, py + 16, RGB(150, 110, 70)); grect(px + 1, py + 1, px + 13, py + 15, RGB(240, 232, 214));
    for (int y = py + 3; y < py + 13; y++) { const float w = (y - py - 3) * 0.45f + 1.5f; grect(px + 7 - w, y, px + 7 + w, y + 1, RGB(200, 40, 50)); }
    grect(px + 6, py + 5, px + 8, py + 11, RGB(250, 210, 80)); grect(px + 4, py + 7, px + 10, py + 9, RGB(250, 210, 80));
  } else if (tm.tm_mon == 11) {                                       // Christmas tree, 7-31 December
    const int tx = 98, ty = 50;
    for (int y = ty; y < ty + 34; y++) {
      const float w = (y - ty) * 0.42f + 1;
      grect(tx - w, y, tx + w + 1, y + 1, (y - ty) % 8 < 6 ? RGB(30, 120, 60) : RGB(24, 100, 50));
    }
    grect(tx - 2, ty + 34, tx + 3, ty + 40, RGB(120, 80, 50));
    for (int y = ty - 3; y < ty + 1; y++) grect(tx - (y - ty + 3) / 2, y, tx + (y - ty + 3) / 2 + 1, y + 1, RGB(255, 220, 80));
    static const uint16_t L[4] = { RGB(255, 80, 80), RGB(255, 210, 80), RGB(80, 170, 255), RGB(120, 230, 120) };
    const int lp[8][2] = { { -3, 8 }, { 4, 12 }, { -6, 18 }, { 2, 20 }, { 7, 25 }, { -8, 27 }, { -1, 29 }, { 9, 31 } };
    for (int i = 0; i < 8; i++) grect(tx + lp[i][0], ty + lp[i][1], tx + lp[i][0] + 2, ty + lp[i][1] + 2, L[(i + wl_f / 3) % 4]);
    grect(84, 96, 92, 104, RGB(200, 50, 60)); grect(87, 96, 89, 104, RGB(250, 220, 90));
    grect(102, 98, 110, 104, RGB(60, 120, 200)); grect(105, 98, 107, 104, RGB(250, 250, 250));
  }
  const bool nye = (tm.tm_mon == 11 && tm.tm_mday == 31 && tm.tm_hour >= 17) ||
                   (tm.tm_mon == 0 && tm.tm_mday == 1 && tm.tm_hour < 2);
  if (nye) {                                                          // fireworks in the window, confetti
    grect(12, 34, 38, 58, RGB(10, 14, 40));
    static const int B[4][2] = { { 18, 40 }, { 30, 46 }, { 22, 50 }, { 33, 38 } };
    static const uint16_t BC[4] = { RGB(255, 90, 90), RGB(120, 200, 255), RGB(255, 220, 90), RGB(180, 120, 255) };
    for (int i = 0; i < 4; i++) {
      const int tt = (int)((wl_f + i * 5) % 20);
      if (tt < 4) grect(B[i][0], 57 - tt * 4, B[i][0] + 1, 59 - tt * 4, RGB(255, 240, 200));
      else if (tt < 14) {
        const float r = (tt - 4) * 0.9f;
        for (int a = 0; a < 360; a += 30) {
          const int x = (int)(B[i][0] + r * cosf(a * DEG_TO_RAD)), y = (int)(B[i][1] + r * sinf(a * DEG_TO_RAD));
          if (x >= 12 && x < 38 && y >= 34 && y < 58) gput(x, y, BC[i]);
        }
      }
    }
    grect(24, 34, 26, 58, RGB(210, 190, 150)); grect(12, 45, 38, 47, RGB(210, 190, 150));
    static const uint16_t CF[4] = { RGB(255, 80, 80), RGB(255, 210, 80), RGB(80, 170, 255), RGB(120, 230, 120) };
    for (int k = 0; k < 12; k++) {
      const int x = (int)((k * 29 + wl_f * 2) % WG), y = (int)((k * 17 + wl_f * 3) % 80);
      grect(x, y, x + 2, y + 1, CF[k % 4]);
    }
  }
}

// ── One frame ──
#include "waldo_discover.h"        // Discoveries: adventures with mythical creatures

static void waldo_evolution_done()
{
  wl_anim = 0;
  if (waldo_s.seen_stage != wl_stage) { waldo_s.seen_stage = wl_stage; waldo_save(); }
  waldo_bg_tick(nullptr);                              // the clock's badge goes now
  const int p = wd_pending();                          // then any discovery waiting
  if (p >= 0) wd_adv_start(p, false);
}
// Swipe up: a slow jump (~3 s at 7 frames a second). Crouch with eyes shut, up
// in a slow arc with a "wow" face, a soft landing with a little squash and dust.
#define WL_JUMP_N 20
static int waldo_jump_dy(int f)
{
  if (f < 3)  return 2;                                         // crouch
  if (f < 17) return -(int)lroundf(20.0f * sinf((f - 3) / 14.0f * 3.1416f));   // the arc
  return f == 17 ? 2 : (f == 18 ? 1 : 0);                       // landing
}
static void waldo_jump_pose(int base, int &fr)
{
  const int f = wl_jump_f;
  if (f < 3) fr = base + 1;                                     // eyes shut, gathering
  else if (f < 17) fr = base + 2;                               // wow!
  else fr = base;
}
// The shadow on the floor (shrinks as he rises) and dust when he lands
static void waldo_jump_floor(int px, int floor_y)
{
  const int f = wl_jump_f; if (f < 0) return;
  const int h = -min(0, waldo_jump_dy(f));
  const float rx = 16.0f - h * 0.25f;
  for (int y = floor_y - 1; y <= floor_y + 1; y++)
    for (int x = (int)(px + 32 - rx); x <= (int)(px + 32 + rx); x++) {
      const float a = (x + 0.5f - (px + 32)) / rx, b = (y - floor_y) / 1.6f;
      if (a * a + b * b <= 1) gput(x, y, RGB(36, 28, 26));
    }
  if (f >= 17)                                                  // dust puffs, drifting out
    for (int sx = -1; sx <= 1; sx += 2)
      for (int k = 0; k < 2; k++) {
        const int x = px + 32 + sx * (24 + (f - 17) * 3 + k * 2), y = floor_y - 1 - k - (f - 17);
        gput(x, y, RGB(210, 200, 190)); gput(x + sx, y, RGB(180, 170, 160));
      }
}

// Morning stretch: still asleep, eyes shut; up on tiptoe with a yawn; down
static void waldo_wake_pose(int base, int &fr, int &dy)
{
  const int f = wl_wake_f;
  if (f < 6)       { fr = base + 3; dy = 0; }                  // sleepy, eyes closed
  else if (f < 16) { fr = base + 2; dy = -min(6, (f - 5) * 2); }   // stretching up, a big yawn
  else             { fr = base + 1; dy = -max(0, 6 - (f - 15) * 2); }   // settle back, blinking
}
static void waldo_morning_say()
{
  static char buf[48];
  if (wl_stage == WS_BABY) { waldo_say("mo-ning!\nbip!", 3000); waldo_chirp(4, true); return; }
  char g[16]; steps_fmt(g, sizeof(g), cfg.step_goal);
  snprintf(buf, sizeof(buf), "Good morning!\nLet's walk %s\nsteps today!", g);
  waldo_say(buf, 4200);
  waldo_chirp(5, false);
}
// The first visit between 5 and 12 o'clock each day starts the morning stretch
static bool waldo_morning_start()
{
  if (wl_stage == WS_POD || waldo_night() || wl_wake_f >= 0) return false;
  const time_t t = time(nullptr); struct tm tm; localtime_r(&t, &tm);
  if (tm.tm_year < 120 || tm.tm_hour < 5 || tm.tm_hour >= 12 || tm.tm_yday == wl_morning_yday) return false;
  wl_morning_yday = tm.tm_yday;
  wl_wake_f = 0;
  return true;
}
static int waldo_mood_frame(int base_happy, bool blink, bool wow, bool sad)
{
  // frames are laid out HAPPY, BLINK, WOW, SLEEPY, SAD per stage
  if (blink) return base_happy + 1;
  if (wow)   return base_happy + 2;
  if (sad)   return base_happy + 4;
  return base_happy;
}
static void waldo_render()
{
  const bool night = waldo_night();
  const bool hot = wl_need_shown == WALDO_NEED_HOT;
  const bool blink = (wl_f % 37) == 36;
  const bool talking = millis() < wl_say_until;

  if (wl_adv >= 0) { wd_adv_tick(); return; }          // an adventure plays instead of his room
  // ── Evolution: hatching (1) or growing up (2) ─────────────────────────
  // Before the flash the old stage is drawn here (the pod rocking harder and
  // cracking with light shining through, or Waldo glowing); then the frame
  // goes white, and the new stage is drawn by the normal code below while the
  // white fades and sparkles circle. The stage counts as seen only once this
  // has played to the end (waldo_evolution_done), so leaving early replays it.
  const int evo_pre  = wl_anim == 1 ? 30 : 18;        // frames before the flash
  const int evo_peak = evo_pre + 3;                   // full white
  const int evo_fade = evo_peak + 6;                  // white gone
  const int evo_end  = evo_fade + 16;                 // sparkles done
  if (wl_anim == 1 || wl_anim == 2) {
    const int f = wl_anim_f;
    if (f < evo_peak) {
      const int g = min(f, evo_pre - 1);              // the flash ramps up over the last pre frame
      if (wl_anim == 1) {
        scene_workshop(true, 1.0f);
        const int fr = g < 8 ? WF_POD1 : g < 16 ? WF_POD_CRACK1 : g < 24 ? WF_POD_CRACK2 : WF_POD_CRACK3;
        const int amp = 1 + g / 10;                   // rocks harder as it cracks
        const int rock = (g % 4 == 1) ? amp : (g % 4 == 3) ? -amp : 0;
        gsprite(fr, 27 + rock, 20);
        if (g >= 14) {                                // light through the cracks
          const int rays = 3 + (g - 14) / 3;
          for (int i = 0; i < rays; i++) {
            const float a = i * 6.283f / rays + g * 0.07f;
            const float r0 = 14, r1 = 22 + (g - 14) * 1.6f + ((g + i) % 2) * 4;
            gline(59 + 27 * 0 + rock + cosf(a) * r0, 50 + sinf(a) * r0,
                  59 + rock + cosf(a) * r1, 50 + sinf(a) * r1, RGB(255, 240, 170), 1);
          }
        }
      } else {
        if (wl_from_stage == WS_BABY) scene_workshop(false, 0);
        else { scene_room(); decor_gallery(); decor_calendar(); }
        const int fr = wl_from_stage == WS_BABY ? WF_BABY_HAPPY : WF_CHILD_HAPPY;
        const int oy = wl_from_stage == WS_BABY ? 22 : 40;
        const int glow = 60 + (int)(70 * (0.5f + 0.5f * sinf(g * 0.7f))) + g * 4;   // pulsing, brighter
        gsprite_lit(fr, 27, oy - (g % 2), min(220, glow));
      }
      if (f >= evo_pre) gwhite(255 * (f - evo_pre + 1) / (evo_peak - evo_pre));
      if (f == evo_peak - 1) {                        // the new stage arrives
        if (wl_anim == 1) { wl_next_chat = millis() + 1600; waldo_chirp(5, true); }
        else { waldo_say("I grew!"); waldo_chirp(4, false); }
        Serial.printf("[WALDO] evolution: stage %d -> %d\n", wl_from_stage, wl_stage);
      }
      wl_anim_f++;
      return;
    }
  }
  switch (wl_stage) {
    case WS_POD: {
      const float prog = (float)waldo_pod_steps() / waldo_steps_k(WALDO_HATCH_STEPS);
      scene_workshop(true, prog);
      int rock = 0;
      if (prog > 0.8f && (wl_f % 24) >= 16) rock = ((wl_f % 4) == 1) ? 1 : ((wl_f % 4) == 3) ? -1 : 0;
      gsprite(WF_POD0 + (wl_f / 4) % 3, 27 + rock, 20);
      break;
    }
    case WS_BABY: {
      scene_workshop(false, 0);
      if (waldo_bday()) decor_birthday(true);
      const int hop = (wl_f % 16 < 4 && talking) ? -((int)(wl_f % 4 == 2 ? 2 : 1)) : 0;
      const bool sad = hot || wl_need_shown == WALDO_NEED_SICK || wl_need_shown == WALDO_NEED_HUNGRY;
      int fr = night ? WF_BABY_SLEEPY
             : waldo_mood_frame(WF_BABY_HAPPY, blink || wl_giggle_f >= 0, (talking && (wl_f % 8 < 4)) || wl_feed_f >= 0, sad);
      int wdy = 0;
      if (wl_wake_f >= 0) waldo_wake_pose(WF_BABY_HAPPY, fr, wdy);
      if (wl_jump_f >= 0) { waldo_jump_pose(WF_BABY_HAPPY, fr); wdy = waldo_jump_dy(wl_jump_f); }
      const int px = 27 + wl_dx + waldo_lean_px() + (wl_giggle_f >= 0 ? ((wl_giggle_f / 2) % 2 ? 1 : -1) : 0), py = 22 + hop - waldo_side_bounce() + wdy;
      if (wl_jump_f >= 0) waldo_jump_floor(px, 22 + 60);          // on the bench
      gsprite(fr, px, py);
      wl_spr_x = px; wl_spr_y = py; wl_spr_vy = 39; wl_spr_vw = 28;
      if (hot) props_hot(27 + wl_dx + waldo_lean_px(), 22);
      break;
    }
    default: {
      const bool adult = wl_stage == WS_ADULT;
      if (!night && !hot && steps_walking(12000)) {             // out for a walk
        const int season = waldo_season();
        scene_walk_bg(season);
        const int bounce = (int)((wl_f % 4) == 2 ? 2 : (wl_f % 4) ? 1 : 0);
        const bool bl = blink;
        const int fr = adult ? (bl ? WF_ADULT_BLINK : WF_ADULT_HAPPY) : (bl ? WF_CHILD_BLINK : WF_CHILD_HAPPY);
        if (adult && season == 3) gsprite_scarf(fr, 27 + wl_dx + waldo_lean_px(), 38 - bounce);
        else gsprite(fr, 27 + wl_dx + waldo_lean_px(), 38 - bounce);
        wl_spr_x = 27 + wl_dx + waldo_lean_px(); wl_spr_y = 38 - bounce; wl_spr_vy = adult ? 36 : 41; wl_spr_vw = adult ? 31 : 33;
        scene_walk_fg(season);
        break;
      }
      if (night && !hot) {
        scene_bedroom_bg();
        const int breath = (wl_f % 16) >= 8 ? 1 : 0;
        gsprite(adult ? WF_ADULT_SLEEP : WF_CHILD_SLEEP, 27, 34 - breath);
        scene_bedroom_fg();
      } else {
        // walking sideways (tilt) or out of view: no pastime props, a walking bounce
        const bool roaming = wl_dx != 0 || wl_dx_target != 0;
        const int pt  = (roaming || wl_wake_f >= 0 || wl_jump_f >= 0) ? PT_NONE : wl_pastime;
        const int bob = roaming ? -waldo_side_bounce() : (int)lroundf(sinf(wl_f / 16.0f * 6.283f * 2));
        scene_room();
        if (pt == PT_JUDO) decor_dojo();                       // tatami and a scroll, only while he practises
        decor_gallery();
        if (waldo_bday()) decor_birthday(false, pt != PT_JUDO); else decor_calendar();
        if (pt == PT_JUDO) {                                   // judo practice: stance, sway, bow, kiai
          const int k = wl_f % 32;
          int fr = WF_JUDO_HAPPY, dx = 0, dy = 0;
          if (k < 8)       { fr = k == 6 ? WF_JUDO_BLINK : WF_JUDO_HAPPY; }
          else if (k < 16) { dx = ((k - 8) / 2) % 2 ? 2 : -2; dy = (k % 2); }
          else if (k < 22) { dy = k < 18 ? 2 : (k < 20 ? 4 : 2); fr = WF_JUDO_BLINK; }   // a bow
          else if (k < 26) { fr = WF_JUDO_WOW; dy = -2; }                                // kiai!
          gsprite(fr, 27 + dx, 40 + dy);
          wl_spr_x = 27 + dx; wl_spr_y = 40 + dy; wl_spr_vy = 36; wl_spr_vw = 31;
          if (k >= 22 && k < 26)                               // effort lines either side
            for (int i = 0; i < 3; i++) {
              gline(22 + dx, 60 + i * 6, 16 + dx, 58 + i * 6, RGB(255, 240, 200));
              gline(96 + dx, 60 + i * 6, 102 + dx, 58 + i * 6, RGB(255, 240, 200));
            }
          break;
        }
        if (pt == PT_GUITAR || pt == PT_DRUMS) {          // the band pastimes
          const int fr = pt == PT_GUITAR ? (blink ? WF_GUITAR_BLINK : (wl_f % 2 ? WF_GUITAR1 : WF_GUITAR0))
                                                 : ((wl_f % 12) >= 10 ? WF_DRUM_WOW : (wl_f % 2 ? WF_DRUM1 : WF_DRUM0));
          gsprite(fr, 27, (pt == PT_GUITAR ? 38 : 40) + (wl_f % 2));
          wl_spr_x = -100;                                   // band sprites: no stretch lines
          props_pastime(pt, 27, 40);
          break;
        }
        const int pox = (pt == PT_DRAW ? 15 : 27) + wl_dx + waldo_lean_px();
        const int base = adult ? waldo_costume_base() : WF_CHILD_HAPPY;
        const bool sad = hot || wl_need_shown == WALDO_NEED_SICK || wl_need_shown == WALDO_NEED_HUNGRY;
        const bool sleepy = wl_need_shown == WALDO_NEED_SLEEPY;
        int fr = waldo_mood_frame(base, blink || wl_giggle_f >= 0, (talking && (wl_f % 10 < 3)) || wl_feed_f >= 0, sad);
        if (sleepy && !blink) fr = base + 3;
        int wdy = 0;
        if (wl_wake_f >= 0) waldo_wake_pose(base, fr, wdy);
        if (wl_jump_f >= 0) { waldo_jump_pose(base, fr); wdy = waldo_jump_dy(wl_jump_f) - bob; }
        const int px = pox + (wl_giggle_f >= 0 ? ((wl_giggle_f / 2) % 2 ? 1 : -1) : 0);
        if (wl_jump_f >= 0) waldo_jump_floor(px, 40 + 62);           // his shadow on the floor
        gsprite(fr, px, 40 + bob + wdy);
        wl_spr_x = px; wl_spr_y = 40 + bob + wdy; wl_spr_vy = adult ? 36 : 41; wl_spr_vw = adult ? 31 : 33;
        if (hot) props_hot(pox, 40 + bob + wdy);
        else props_pastime(pt, pox, 40 + bob);
      }
    }
  }
  if (wl_giggle_f >= 0 && ++wl_giggle_f > 14) wl_giggle_f = -1;   // ~2 s of giggling
  if (wl_jump_f >= 0 && ++wl_jump_f >= WL_JUMP_N) wl_jump_f = -1;
  if (wl_wake_f >= 0) {                                // morning stretch: a yawn, then good morning
    const int f = wl_wake_f++;
    if (f >= 8 && f < 16 && wl_spr_x > -64)            // stretch lines either side of him
      for (int sx = -1; sx <= 1; sx += 2)
        for (int i = 0; i < 3; i++) {
          const int x = wl_spr_x + 32 + sx * (35 + (f % 2)), y = wl_spr_y + 18 + i * 7;
          gline(x, y, x + sx * 5, y - 3 + i * 3, RGB(255, 240, 200));
        }
    if (f >= 22) { wl_wake_f = -1; waldo_morning_say(); }
  }
  if (wl_feed_f >= 0) {                                // feeding: an energy cell drops in
    const int f = wl_feed_f++;
    if (f < 10) {
      const int y = 8 + f * 5;
      grect(55, y, 63, y + 12, RGB(40, 44, 50)); grect(57, y + 1, 61, y + 11, RGB(80, 220, 120));
      grect(57, y - 2, 61, y, RGB(200, 200, 210));
      grect(58, y + 4, 60, y + 8, RGB(255, 240, 120));
    } else if (f < 16) {
      for (int k = 0; k < 8; k++) {
        const float a = k * 0.785f, r = 4 + (f - 10) * 3;
        grect(59 + r * cosf(a), 58 + r * sinf(a), 61 + r * cosf(a), 60 + r * sinf(a), RGB(255, 240, 120));
      }
    } else wl_feed_f = -1;
  }
  if (wl_anim == 3) {                                  // a milestone: a ring of sparkles
    const int f = wl_anim_f++;
    for (int k = 0; k < 10; k++) {
      const float a = k * 0.628f + f * 0.2f, r = 20 + f * 1.2f;
      const uint16_t c = (k % 2) ? RGB(255, 230, 120) : RGB(160, 220, 255);
      grect(58 + r * cosf(a), 70 + r * sinf(a), 60 + r * cosf(a), 72 + r * sinf(a), c);
    }
    if (f > 24) wl_anim = 0;
  }
  if (wl_anim == 1 || wl_anim == 2) {                  // after the flash: white fading, sparkles
    const int f = wl_anim_f++;
    if (f < evo_fade) gwhite(255 * (evo_fade - f) / (evo_fade - evo_peak + 1));
    const int k0 = f - evo_peak;
    const int cy = wl_anim == 1 || wl_stage == WS_BABY ? 54 : 70;
    for (int k = 0; k < 12; k++) {
      const float a = k * 0.524f + k0 * 0.22f, r = 18 + k0 * 1.6f;
      const uint16_t c = (k % 2) ? RGB(255, 230, 120) : RGB(160, 220, 255);
      grect(58 + r * cosf(a), cy + r * sinf(a), 60 + r * cosf(a), cy + 2 + r * sinf(a), c);
    }
    if (f >= evo_end) waldo_evolution_done();
  }
}
// Copy the changed tiles, enlarged 4x, into the canvas and invalidate them
static void waldo_blit(bool all)
{
  const int PX = 466;
  for (int ty = 0; ty < WTN; ty++)
    for (int tx = 0; tx < WTN; tx++) {
      const int x0 = tx * WT, y0 = ty * WT, x1 = min(WG, x0 + WT), y1 = min(WG, y0 + WT);
      bool dirty = all;
      for (int y = y0; y < y1 && !dirty; y++)
        if (memcmp(&wl_grid[y * WG + x0], &wl_prev[y * WG + x0], (x1 - x0) * 2)) dirty = true;
      if (!dirty) continue;
      for (int y = y0; y < y1; y++) {
        memcpy(&wl_prev[y * WG + x0], &wl_grid[y * WG + x0], (x1 - x0) * 2);
        for (int x = x0; x < x1; x++) {
          const uint16_t c = wl_grid[y * WG + x];
          for (int dy = 0; dy < 4; dy++) {
            const int py = y * 4 - 1 + dy; if ((unsigned)py >= (unsigned)PX) continue;
            uint16_t *row = &wl_px[py * PX];
            for (int dx = 0; dx < 4; dx++) { const int px = x * 4 - 1 + dx; if ((unsigned)px < (unsigned)PX) row[px] = c; }
          }
        }
      }
      lv_area_t a = { (int32_t)max(0, x0 * 4 - 1), (int32_t)max(0, y0 * 4 - 1),
                      (int32_t)min(PX - 1, x1 * 4 - 2), (int32_t)min(PX - 1, y1 * 4 - 2) };
      lv_obj_invalidate_area(wl_cv, &a);
    }
}

// ── Sound: little robot chirps (pentatonic), only by day and when not muted ──
static Note wl_notes[6];
static void waldo_chirp(int count, bool baby)
{
  if (!cfg.menu_sounds || waldo_night()) return;
  static const uint16_t PENTA[] = { 523, 587, 659, 784, 880, 1047, 1175, 1319 };
  for (int i = 0; i < count && i < 6; i++) {
    wl_notes[i].freq = PENTA[random(baby ? 3 : 0, baby ? 8 : 6)];
    wl_notes[i].ms   = (uint16_t)random(60, 110);
  }
  tune_stop();
  tune_notes = wl_notes; tune_total = min(count, 6); tune_step = 0;
  uint32_t delay_ms = 1;
  if (!BOARD_SPEAKER_READY()) { BOARD_SPEAKER_WARM(SC_AMP_SETTLE_MS + 800); delay_ms = SC_AMP_SETTLE_MS; }
  tune_timer = lv_timer_create(tune_tick_cb, delay_ms, nullptr);
  lv_timer_set_repeat_count(tune_timer, -1);
}

// ── Speech ──
static void waldo_say(const char *text, uint32_t ms)
{
  if (!wl_bubble || waldo_away() || wl_adv >= 0) return;   // nobody here to talk (or an adventure is on)
  lv_label_set_text(wl_say_lbl, text);
  lv_obj_set_hidden(wl_bubble, false);
  wl_say_until = millis() + ms;
}
static void waldo_greet()
{
  static const char *const BABBLE[] = { "ba-bweep!", "mambo\njambo!", "gaa-gooo\nbip bop?", "oo! oo!",
                                        "bzz bzz?", "dada-\nbeep!" };
  static char buf[64];
  if (wl_stage == WS_POD) return;
  if (wl_stage == WS_BABY) {
    waldo_restored = false;
    if (waldo_morning_start()) return;                  // first visit this morning: a stretch first
    waldo_say(BABBLE[random(0, 6)]); waldo_chirp(4, true); return;
  }
  if (waldo_night()) return;                          // asleep
  if (waldo_milestone_line) {
    waldo_say(waldo_milestone_line, 4000); waldo_milestone_line = nullptr;
    wl_anim = 3; wl_anim_f = 0; waldo_chirp(5, false); return;
  }
  if (waldo_restored) { waldo_restored = false; waldo_say("I remember\nyou, partner!", 4000); waldo_chirp(5, false); return; }
  if (waldo_say_fun)  { waldo_say_fun = false;  waldo_say("That was\nfun!"); waldo_chirp(3, false); return; }
  if (waldo_say_goal) { waldo_say_goal = false; waldo_say("GOAL!\nYee-haw!"); waldo_chirp(4, false); return; }
  if (!waldo_bday() && waldo_morning_start()) return;     // first visit this morning: stretch, then greet
  const time_t t = time(nullptr); struct tm tm; localtime_r(&t, &tm);
  char st[16]; steps_fmt(st, sizeof(st), steps_today());
  const bool adult = wl_stage == WS_ADULT;
  if (waldo_bday())                              snprintf(buf, sizeof(buf), "Happy\nbirthday!");
  else if (tm.tm_mon == 11 && tm.tm_mday <= 6)   snprintf(buf, sizeof(buf), "Sint is\ncoming!");
  else if (tm.tm_mon == 11 && tm.tm_mday == 31)  snprintf(buf, sizeof(buf), "Happy\nNew Year!");
  else if (tm.tm_mon == 11)                      snprintf(buf, sizeof(buf), "Ho ho\nhowdy!");
  else if (tm.tm_mon == 0 && tm.tm_mday == 1)    snprintf(buf, sizeof(buf), "Happy\nNew Year!");
  else if (steps_today() >= cfg.step_goal)       snprintf(buf, sizeof(buf), "GOAL!\nYee-haw!");
  else if (tm.tm_hour < 11)                      snprintf(buf, sizeof(buf), adult ? "Morning,\nexplorer!" : "Morning,\npartner!");
  else if (tm.tm_hour < 17)                      snprintf(buf, sizeof(buf), "Howdy, partner!\n%s steps!", st);
  else                                           snprintf(buf, sizeof(buf), "Evening!\n%s steps", st);
  waldo_say(buf);
  waldo_chirp(2, false);
}
static void waldo_chatter()
{
  static const char *const CHILD[] = { "Let's go\noutside!", "Bip bop!", "Knit\nwith me?", "Nice\nday!" };
  static const char *const ADULT[] = { "Need a\nhand?", "Nice hat,\nhuh?", "Onward,\nexplorer!", "Bip bop!" };
  static const char *const BABBLE[] = { "ba-bweep!", "oo! oo!", "bzz bzz?", "gaa!" };
  if (wl_stage == WS_POD || (wl_stage != WS_BABY && waldo_night())) return;
  if (wl_stage == WS_BABY) { waldo_say(BABBLE[random(0, 4)]); waldo_chirp(3, true); }
  else waldo_say((wl_stage == WS_ADULT ? ADULT : CHILD)[random(0, 4)]);
}

// ── HUD ──
static void waldo_hud_update()
{
  const time_t t = time(nullptr); struct tm tm; localtime_r(&t, &tm);
  lv_label_set_text_fmt(wl_time, "%02d:%02d", tm.tm_hour, tm.tm_min);
  char a[16], b[16];
  if (wl_stage == WS_POD) {
    steps_fmt(a, sizeof(a), min(waldo_pod_steps(), waldo_steps_k(WALDO_HATCH_STEPS))); steps_fmt(b, sizeof(b), waldo_steps_k(WALDO_HATCH_STEPS));
    lv_label_set_text_fmt(wl_steps, "%s / %s to hatch", a, b);
  } else {
    steps_fmt(a, sizeof(a), steps_today()); steps_fmt(b, sizeof(b), cfg.step_goal);
    lv_label_set_text_fmt(wl_steps, "%s / %s steps", a, b);
  }
  if (wl_hint_l) {
    const bool show = wl_stage != WS_POD && !waldo_night() && wl_adv < 0;
    lv_obj_set_hidden(wl_hint_l, !show); lv_obj_set_hidden(wl_hint_r, !show);
    if (show) lv_label_set_text_fmt(wl_hint_l, "hold\nfeed\n" LV_SYMBOL_CHARGE "%lu", (unsigned long)waldo_l.cells);
  }
  lv_arc_set_range(wl_arc, 0, (int32_t)cfg.step_goal);
  lv_arc_set_value(wl_arc, (int32_t)min(steps_today(), cfg.step_goal));
}

// ── Tilt: walk out of view and back ──────────────────────────────────────────
static bool waldo_can_roam()
{
  return cfg.waldo_tilt && wl_stage != WS_POD && !waldo_night() && wl_anim == 0 && wl_feed_f < 0 && wl_adv < 0 && !wd_list
      && !(wl_stats && !lv_obj_is_hidden(wl_stats));
}
static void waldo_come_back()
{
  if (!wl_away) return;
  wl_away = 0; wl_tilt_since = 0; wl_peek_until = 0;
  wl_back_say = true;
}
static void waldo_tilt_tick()
{
  const uint32_t now = millis();
  // sideways share of gravity, read 25 times a second (with the step detector)
  // and already smoothed there (~0.15 s) against steps and wrist swings
  wl_tilt_f = (cfg.waldo_tilt && imuReady) ? imu_side_f : 0.0f;
  const float t = fabsf(wl_tilt_f);
  int lean_to = 0;                                  // leaning downhill: instant feedback

  if (!waldo_can_roam()) {
    if (wl_away && (waldo_night() || !cfg.waldo_tilt)) { wl_away = 0; wl_dx = wl_dx_target = 0; }   // bedtime: he's in bed
    wl_tilt_since = 0;
  } else if (!wl_away) {
    if (!wl_tilt_armed) {                           // called back by a hold: level first
      if (t < WALDO_TILT_IN) wl_tilt_armed = true;
      wl_tilt_since = 0;
    } else {
      if (t > WALDO_TILT_LEAN)                      // he leans downhill as you tilt
        lean_to = (wl_tilt_f > 0 ? -1 : 1) *
                  (int)lroundf(min(1.0f, (t - WALDO_TILT_LEAN) / (WALDO_TILT_OUT - WALDO_TILT_LEAN)) * WALDO_LEAN_PX);
      if (t >= WALDO_TILT_OUT) {
        if (!wl_tilt_since) wl_tilt_since = now;
        else if (now - wl_tilt_since >= WALDO_TILT_HOLD_MS) {
          static const char *const BYE[] = { "Wheee!", "Whoa, downhill!", "Off I go!", "See you!" };
          waldo_say(wl_stage == WS_BABY ? "wheee!" : BYE[random(0, 4)], 1500);
          wl_away = wl_tilt_f > 0 ? -1 : 1;         // y > 0: the left side is down (as in the games)
          wl_tilt_since = 0;
          wl_peek_at = now + (uint32_t)random(12000, 20000);
          wl_dx += wl_lean; wl_lean = lean_to = 0;  // he slides on from where he leaned
        }
      } else wl_tilt_since = 0;
    }
  } else {
    if (t < WALDO_TILT_IN) {                        // level again: he comes back
      if (!wl_tilt_since) wl_tilt_since = now;
      else if (now - wl_tilt_since >= WALDO_TILT_BACK_MS) waldo_come_back();
    } else wl_tilt_since = 0;
  }

  // the lean follows the tilt, 2 px a frame
  if (abs(lean_to - wl_lean) <= 2) wl_lean = lean_to; else wl_lean += lean_to > wl_lean ? 2 : -2;
  // out: sliding downhill, faster and faster (~1 s); back: hurrying in, slowing
  // at the end (~1 s); peeking: slow
  int speed = wl_away ? min(22, 4 + abs(wl_dx) / 4) : max(3, min(14, abs(wl_dx) / 3 + 2));
  if (wl_away) {
    int target = WALDO_AWAY_DX;
    if (now < wl_peek_until) { target = WALDO_PEEK_DX; speed = 4; }
    else if (wl_peek_until) { wl_peek_until = 0; speed = 4; }
    else if (now > wl_peek_at && waldo_away()) {    // now and then he peeks in from the edge
      wl_peek_until = now + 2600;
      wl_peek_at = now + (uint32_t)random(15000, 26000);
    }
    wl_dx_target = wl_away * target;
  } else wl_dx_target = 0;
  if (abs(wl_dx_target - wl_dx) <= speed) wl_dx = wl_dx_target;
  else wl_dx += wl_dx_target > wl_dx ? speed : -speed;

  if (waldo_away() && wl_bubble && !lv_obj_is_hidden(wl_bubble)) lv_obj_set_hidden(wl_bubble, true);
  if (wl_back_say && wl_dx == 0) {
    wl_back_say = false;
    static const char *const HI[] = { "I'm back!", "Hi again!", "Peekaboo!", "That was fun!" };
    waldo_say(wl_stage == WS_BABY ? "ba! ba!" : HI[random(0, 4)], 1800);
  }
}

// ── The WaldoRF splash (opening him with a BOOT hold) ───────────────────────
// "Waldo" in white, "RF" in orange (Waldorf, for those who know), in a small
// dark oval in the middle. It fades in over whatever is showing — the clock,
// a menu, a game (0–250 ms); then that is closed and his screen opened
// underneath; it stays, then fades out (800–1050 ms) to
// reveal his scene. His animations wait until then, so a hatch or a discovery
// is not missed. One animation drives it all (a second on the same object
// and property would replace the first: LVGL keeps one per var + exec_cb).
#define WALDO_SPLASH_MS 1050
static uint32_t  wl_splash_until  = 0;
static lv_obj_t *wl_splash_obj    = nullptr;
static bool      wl_splash_opened = false;
static void waldo_open();
static void go_home();
static void waldo_splash_open()
{
  if (wl_splash_obj) return;                         // already on its way
  lv_obj_t *sp = lv_obj_create(lv_layer_top());
  wl_splash_obj = sp; wl_splash_opened = false;
  lv_obj_remove_style_all(sp);
  // A small oval, not the whole screen: fading 466 x 466 every frame is
  // slower than the panel can show smoothly; this area redraws quickly.
  lv_obj_set_size(sp, 290, 100);
  lv_obj_center(sp);
  lv_obj_set_style_radius(sp, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(sp, lv_color_make(10, 10, 14), 0);
  lv_obj_set_style_bg_opa(sp, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(sp, 2, 0);
  lv_obj_set_style_border_color(sp, lv_color_make(80, 80, 92), 0);
  lv_obj_set_clickable(sp, false);
  lv_obj_t *l = lv_label_create(sp);
  lv_label_set_recolor(l, true);
  lv_label_set_text(l, "Waldo#ff8c28 RF#");
  lv_obj_set_style_text_font(l, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_color(l, lv_color_white(), 0);
  lv_obj_center(l);
  lv_obj_set_style_opa(sp, LV_OPA_TRANSP, 0);        // the clock shows through at first
  lv_anim_t an;
  lv_anim_init(&an);
  lv_anim_set_var(&an, sp);
  lv_anim_set_values(&an, 0, WALDO_SPLASH_MS);       // ms into the splash
  lv_anim_set_duration(&an, WALDO_SPLASH_MS);
  lv_anim_set_path_cb(&an, lv_anim_path_linear);
  lv_anim_set_exec_cb(&an, [](void *o, int32_t t) {
    const int op = t < 250 ? t * 255 / 250 : t < 800 ? 255 : (WALDO_SPLASH_MS - t) * 255 / (WALDO_SPLASH_MS - 800);
    lv_obj_set_style_opa((lv_obj_t *)o, (lv_opa_t)max(0, min(255, op)), 0);
    if (t >= 250 && !wl_splash_opened) {             // covered: open him underneath
      wl_splash_opened = true;
      lv_async_call([](void *) { go_home(); waldo_open(); }, nullptr);   // out of any menu / game first
    }
  });
  lv_anim_set_completed_cb(&an, [](lv_anim_t *x) {
    lv_obj_delete((lv_obj_t *)x->var);
    wl_splash_obj = nullptr;
    if (!wl_splash_opened) { wl_splash_opened = true; go_home(); waldo_open(); }   // never skipped
  });
  lv_anim_start(&an);
  wl_splash_until = millis() + WALDO_SPLASH_MS;
}

static void waldo_tick(lv_timer_t *)
{
  if (!wl_open) return;
  if (wl_splash_until && (int32_t)(millis() - wl_splash_until) < 0) return;   // the splash is up
  wl_splash_until = 0;
  if (BOARD_DISPLAY_IS_OFF()) {                        // dark: only keep the labels current
    if ((wl_f++ % 20) == 0) waldo_hud_update();
    return;
  }
  wl_f++;
  if (wd_list) { if (wl_f % 7 == 0) waldo_hud_update(); return; }   // Discoveries covers him: no drawing
  // stage changes while open (e.g. the 1,000th step)
  const int st = waldo_stage();
  if (st != wl_stage) {
    if (st > wl_stage && wl_anim == 0) {
      wl_from_stage = wl_stage;
      wl_anim = wl_stage == WS_POD ? 1 : 2; wl_anim_f = 0;
    }
    wl_stage = st;
    if (!wl_anim && waldo_s.seen_stage != st) { waldo_s.seen_stage = st; waldo_save(); }
  }
  // need bubble
  if (wl_f % 35 == 0) {
    waldo_bg_tick(nullptr);                            // fresher while his screen is open
    if (wl_anim == 0 && wl_adv < 0) {                  // found while you watch: play it now
      const int p = wd_pending();
      if (p >= 0) wd_adv_start(p, false);
    }
  }
  const int need = waldo_need_now() == WALDO_NEED_EVOLVE ? 0 : waldo_need_now();
  if (wl_adv < 0 && need != wl_need_shown) {
    wl_need_shown = need;
    lv_obj_set_hidden(wl_need, need == 0);
    if (need) {
      waldo_need_badge(wl_need, need, 64);
      lv_anim_t a; lv_anim_init(&a);                  // pop in with a bounce
      lv_anim_set_var(&a, wl_need);
      lv_anim_set_values(&a, 40, 0);
      lv_anim_set_duration(&a, 450);
      lv_anim_set_path_cb(&a, lv_anim_path_overshoot);
      lv_anim_set_exec_cb(&a, [](void *o, int32_t v) { lv_obj_set_style_translate_y((lv_obj_t *)o, v, 0); });
      lv_anim_start(&a);
      if (need == WALDO_NEED_HOT)    waldo_say("Phew, I'm hot!\nLet me cool\ndown a bit", 4000);
      if (need == WALDO_NEED_HUNGRY) waldo_say(wl_stage == WS_BABY ? "nom? nom?" : "I'm hungry...\nhold left", 3500);
      if (need == WALDO_NEED_BORED)  waldo_say(wl_stage == WS_BABY ? "ba? ba-ba?" : "Play with me?\nhold right", 3500);
      if (need == WALDO_NEED_SLEEPY) waldo_say("*yawn*", 2500);
      if (need == WALDO_NEED_SICK)   waldo_say("I don't feel\nso good...", 3500);
    }
  }
  if (wl_adv < 0 && wl_need_shown == WALDO_NEED_BORED && (wl_f % 2) == 0) {   // the beach ball spins
    waldo_badge_spin = (waldo_badge_spin + 1) % 6;
    waldo_need_badge(wl_need, wl_need_shown, 64);
    waldo_badge_spin = 0;
  }
  if (wl_anim == 0 && wl_adv < 0 && wl_f == 5) waldo_greet();
  if (wl_anim == 0 && wl_adv < 0 && wl_next_chat && millis() > wl_next_chat) {
    waldo_greet(); wl_next_chat = 0;                   // the hatchling's first babble
  }
  if (wl_bubble && !lv_obj_is_hidden(wl_bubble) && millis() > wl_say_until) lv_obj_set_hidden(wl_bubble, true);
  if (wl_stats && !lv_obj_is_hidden(wl_stats) && millis() > wl_stats_until) lv_obj_set_hidden(wl_stats, true);
  static uint32_t chat_at = 0;
  if (!chat_at || millis() > chat_at) {
    if (chat_at) waldo_chatter();
    chat_at = millis() + (uint32_t)random(40000, 75000);
  }
  if (wl_f % 7 == 0) waldo_hud_update();
  {                                                    // pastime changes every 3 minutes
    const int pt = waldo_pastime_pick();
    if (pt != wl_pastime) {
      waldo_pastime_done(wl_pastime);
      wl_pastime = pt;
      if (!wl_away) waldo_pastime_sound(pt);          // no riff from an empty room
    }
  }
  waldo_tilt_tick();
  waldo_render();
  waldo_blit(false);
}

// ── Actions (holds on his screen; taps do nothing — pocket-safe; BOOT leaves) ─
static void waldo_feed()
{
  if (wl_stage == WS_POD) return;
  waldo_life_update();
  if (waldo_night()) { waldo_say("zzz...", 1500); return; }
  if (!waldo_l.cells) { waldo_say(wl_stage == WS_BABY ? "nom...?" : "No volts left...\nlet's walk!"); return; }
  if (waldo_l.energy >= 95) { waldo_say(wl_stage == WS_BABY ? "bweep!" : "I'm full,\nthanks!"); return; }
  waldo_l.cells--; waldo_l.feeds++;
  waldo_l.energy = min(100.0f, waldo_l.energy + 25);
  waldo_l.happy  = min(100.0f, waldo_l.happy + 2);
  waldo_life_save();
  wl_feed_f = 0;
  static const char *const YUM[] = { "Mmm, volts!", "Yum!\nBzzt!", "Charged\nup!" };
  waldo_say(wl_stage == WS_BABY ? "nom nom!" : YUM[random(0, 3)]);
  static Note up[3];
  up[0] = { 784, 70 }; up[1] = { 1047, 70 }; up[2] = { 1319, 120 };
  if (cfg.menu_sounds) {
    tune_stop(); tune_notes = up; tune_total = 3; tune_step = 0;
    uint32_t d = 1;
    if (!BOARD_SPEAKER_READY()) { BOARD_SPEAKER_WARM(SC_AMP_SETTLE_MS + 800); d = SC_AMP_SETTLE_MS; }
    tune_timer = lv_timer_create(tune_tick_cb, d, nullptr); lv_timer_set_repeat_count(tune_timer, -1);
  }
  waldo_bg_tick(nullptr);
}
// A random ASCII game; leaving it brings you back here (apps_from_waldo)
// ── Play limits (it is a child's clock) ─────────────────────────────────────
// A game started from Waldo ends at the first end of a round after
// [waldo] play_seconds (90 s) — game over, a missed ball, time up — with
// "Thanks for playing!", and at twice that anyway ("Time for a break!"),
// then he is back. After [waldo] games_per_hour (3) games within an hour,
// holding right gets "Let's go for a walk first!" until 300 steps are walked
// or 20 minutes pass. Kept in RAM (pocket sleep keeps it). Only games from
// Waldo: the apps menu is not limited.
static lv_timer_t *wl_play_tmr = nullptr;
static uint32_t    wl_play_t0  = 0;
static bool        wl_play_ending = false;
static uint32_t    wl_play_hist[8] = {};          // millis() of recent counted games
static uint32_t    wl_lock_t = 0, wl_lock_steps = 0;   // the walk-first lock (0: none)
static bool waldo_round_over()
{
  switch (apps_idx) {
    case 4:  return !tl_running;                     // Tennis Letters
    case 5:  return !lr_running;                     // Letters Rain
    case 6:  return !sn_running;                     // Snake Letters
    case 8:  return !tq_running || tq_phase == TQ_P_OVER;    // ToneQuest
    default: return !mr_running || mr_phase == MR_P_OVER;   // Math. Right?
  }
}
static int waldo_games_last_hour()
{
  int n = 0;
  for (uint32_t t : wl_play_hist) if (t && millis() - t < 3600000UL) n++;
  return n;
}
// 0 when a game may start, else the steps still to walk (shown in his speech)
static uint32_t waldo_play_locked()
{
  if (cfg.waldo_games_hour <= 0) return 0;
  const uint32_t need = waldo_steps_k(300);
  if (wl_lock_t) {
    const uint32_t walked = steps_lifetime() - wl_lock_steps;
    if (walked >= need || millis() - wl_lock_t >= (waldo_fast() ? 120000UL : 1200000UL)) {
      wl_lock_t = 0; memset(wl_play_hist, 0, sizeof(wl_play_hist));   // a fresh allowance
      return 0;
    }
    return need - walked;
  }
  if (waldo_games_last_hour() >= cfg.waldo_games_hour) {
    wl_lock_t = millis(); wl_lock_steps = steps_lifetime();
    return need;
  }
  return 0;
}
static void waldo_play_end_now(void *)
{
  lv_obj_t *note = lv_label_create(lv_layer_top());   // over the game, for a moment
  lv_label_set_text(note, millis() - wl_play_t0 >= (uint32_t)cfg.waldo_play_s * 2000UL ? "Time for a break!" : "Thanks for playing!");
  lv_obj_set_style_text_font(note, &lv_font_montserrat_24, 0);
  lv_obj_set_style_text_color(note, lv_color_make(255, 230, 140), 0);
  lv_obj_set_style_bg_color(note, lv_color_make(20, 18, 40), 0);
  lv_obj_set_style_bg_opa(note, 235, 0);
  lv_obj_set_style_border_width(note, 3, 0);
  lv_obj_set_style_border_color(note, lv_color_make(255, 215, 90), 0);
  lv_obj_set_style_radius(note, 30, 0);
  lv_obj_set_style_pad_hor(note, 24, 0);
  lv_obj_set_style_pad_ver(note, 14, 0);
  lv_obj_center(note);
  if (cfg.menu_sounds) waldo_chirp(3, false);
  lv_timer_t *t = lv_timer_create([](lv_timer_t *tt) {
    lv_obj_t *n = (lv_obj_t *)lv_timer_get_user_data(tt);
    lv_timer_delete(tt);
    if (n) lv_obj_delete(n);
    if (apps_from_waldo && apps_cont) { apps_close(); waldo_open(); }
  }, 1800, note);
  (void)t;
}
static void waldo_play_watch(lv_timer_t *t)
{
  if (!apps_from_waldo || !apps_cont || cfg.waldo_play_s <= 0) {
    lv_timer_delete(t); wl_play_tmr = nullptr; return;
  }
  if (wl_play_ending) return;
  const uint32_t el = millis() - wl_play_t0;
  const bool soft = el >= (uint32_t)cfg.waldo_play_s * 1000UL && waldo_round_over();
  const bool hard = el >= (uint32_t)cfg.waldo_play_s * 2000UL;
  if (!soft && !hard) return;
  wl_play_ending = true;
  lv_timer_delete(t); wl_play_tmr = nullptr;
  lv_async_call(waldo_play_end_now, nullptr);
}
static void waldo_play()
{
  if (wl_stage == WS_POD) return;
  if (waldo_night()) { waldo_say("zzz...", 1500); return; }
  if (waldo_hot())   { waldo_say("Too hot to play,\nlet me cool down"); return; }
  if (const uint32_t left = waldo_play_locked()) {    // enough games for now
    static char b[64];
    if (wl_stage == WS_BABY) snprintf(b, sizeof(b), "walkies?\nwalkies!");
    else snprintf(b, sizeof(b), "Let's go for a\nwalk first!\n(%lu steps)", (unsigned long)left);
    waldo_say(b, 3500);
    return;
  }
  static const int GAMES[] = { 4, 5, 6, 8, APP_IDX_MATH };    // Tennis, Rain, Snake, ToneQuest, Math. Right?
  static int pick; pick = GAMES[random(0, 5)];
  lv_async_call([](void *) {
    qs_close();
    show_apps();
    if (!apps_cont) return;
    apps_idx = pick;
    apps_from_waldo = true;
    apps_waldo_t0 = millis();
    wl_play_t0 = millis(); wl_play_ending = false;
    if (cfg.waldo_play_s > 0 && !wl_play_tmr) wl_play_tmr = lv_timer_create(waldo_play_watch, 500, nullptr);
    app_screen_start();
  }, nullptr);
}
// Back from a game: every session of 10 s or more counts, +5 happiness for
// each 10 s played (a minute = +30), so a short game is never wasted and a
// child need not keep playing to keep him happy
static void waldo_game_closed(uint32_t ms_played)
{
  if (ms_played < 10000UL) return;
  for (auto &h : wl_play_hist) if (!h || millis() - h >= 3600000UL) { h = millis(); break; }   // for games_per_hour
  waldo_life_load();
  waldo_l.happy = min(100.0f, waldo_l.happy + 5.0f * (ms_played / 10000UL));
  waldo_l.games++;
  waldo_life_save();
  waldo_say_fun = true;
  waldo_bg_tick(nullptr);
}
static void waldo_stats_show()
{
  if (!wl_stats) return;
  waldo_life_update();
  static const char *const STAGE[4] = { "pod", "baby", "child", "grown-up" };
  char a[16], b[16], c[16];
  steps_fmt(a, sizeof(a), steps_today()); steps_fmt(b, sizeof(b), steps_yesterday()); steps_fmt(c, sizeof(c), steps_lifetime());
  const time_t now = time(nullptr);
  const uint32_t days = waldo_s.hatched_at && now > (time_t)waldo_s.hatched_at ? (uint32_t)(now - waldo_s.hatched_at) / waldo_day_s() : 0;
  lv_label_set_text_fmt(lv_obj_get_child(wl_stats, 0),
    "Waldo, %s%s\n%lu days old\n\nToday      %s\nYesterday  %s\nLifetime   %s\n\n"
    "Energy %d%%   Happy %d%%\nCells %lu   Games %lu   Snacks %lu\nDiscoveries %d of %d",
    STAGE[wl_stage & 3], waldo_fast() ? "  (FAST test)" : "", (unsigned long)days, a, b, c, (int)waldo_l.energy, (int)waldo_l.happy,
    (unsigned long)waldo_l.cells, (unsigned long)waldo_l.games, (unsigned long)waldo_l.feeds, wd_count(), WD_N);
  lv_obj_set_hidden(wl_stats, false);
  wl_stats_until = millis() + 8000;
}
// A tap on his screen only closes the stats card (taps do nothing else: holds
// are pocket-safe)
// Double tap: he says hello. Triple tap: he giggles (eyes shut, a wiggle, a
// giggle of high notes). Taps are counted here (LVGL's own double/triple-click
// events would both fire on a triple tap): ~0.4 s after the last tap the count
// is read out, so a triple tap never says hello first. Taps never become a
// hold, so the hold zones are untouched. Just for fun: no happiness, no stats.
static void waldo_giggle_sound()
{
  if (!cfg.menu_sounds || waldo_night()) return;
  static const uint16_t G[6] = { 1319, 1175, 1319, 1175, 1047, 1319 };
  for (int i = 0; i < 6; i++) { wl_notes[i].freq = G[i]; wl_notes[i].ms = i == 5 ? 110 : 55; }
  tune_stop();
  tune_notes = wl_notes; tune_total = 6; tune_step = 0;
  uint32_t delay_ms = 1;
  if (!BOARD_SPEAKER_READY()) { BOARD_SPEAKER_WARM(SC_AMP_SETTLE_MS + 800); delay_ms = SC_AMP_SETTLE_MS; }
  tune_timer = lv_timer_create(tune_tick_cb, delay_ms, nullptr);
  lv_timer_set_repeat_count(tune_timer, -1);
}
static bool waldo_tap_busy()
{
  return wl_stage == WS_POD || wl_adv >= 0 || wl_anim == 1 || wl_anim == 2 ||
         wl_wake_f >= 0 || wl_feed_f >= 0 || waldo_away();
}
static void waldo_taps(int n)
{
  if (n < 2 || !wl_bubble || waldo_tap_busy()) return;          // (his screen closed meanwhile: nothing)
  if (waldo_night()) { waldo_say(wl_stage == WS_BABY ? "zzz..." : "Zzz...\nshh!", 1800); return; }
  if (n == 2) {
    static const char *const BABY[]  = { "ba!", "oo?", "bip!", "hi-hi!" };
    static const char *const CHILD[] = { "Hi there!", "You found\nme!", "Bip?", "Hello,\nfriend!", "What's up?" };
    static const char *const ADULT[] = { "Hello,\nfriend!", "At your\nservice!", "Hm?", "Need\nsomething?", "Bip bop!" };
    if (wl_stage == WS_BABY) waldo_say(BABY[random(0, 4)], 1800);
    else waldo_say((wl_stage == WS_ADULT ? ADULT : CHILD)[random(0, 5)], 2200);
    waldo_chirp(2, wl_stage == WS_BABY);
  } else {
    static const char *const GIG[] = { "Hehe!", "That\ntickles!", "Hee hee!", "Hihi!" };
    waldo_say(wl_stage == WS_BABY ? "hihihi!" : GIG[random(0, 4)], 2000);
    wl_giggle_f = 0;
    waldo_giggle_sound();
  }
}
static uint8_t     wl_tap_n  = 0;
static lv_timer_t *wl_tap_tm = nullptr;
static void waldo_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (touch_was_swipe()) return;
  if (wl_stats && !lv_obj_is_hidden(wl_stats)) { lv_obj_set_hidden(wl_stats, true); wl_tap_n = 0; return; }
  if (wl_tap_tm) { lv_timer_delete(wl_tap_tm); wl_tap_tm = nullptr; }
  if (++wl_tap_n >= 3) { wl_tap_n = 0; waldo_taps(3); return; }   // a third tap: no need to wait
  wl_tap_tm = lv_timer_create([](lv_timer_t *t) {
    lv_timer_delete(t); wl_tap_tm = nullptr;
    const int n = wl_tap_n; wl_tap_n = 0;
    waldo_taps(n);
  }, 400, nullptr);
}
// Swipe up: he jumps (slowly), with a rising "boing"
static void waldo_jump_sound()
{
  if (!cfg.menu_sounds || waldo_night()) return;
  static const uint16_t J[4] = { 392, 523, 659, 784 };
  for (int i = 0; i < 4; i++) { wl_notes[i].freq = J[i]; wl_notes[i].ms = i == 3 ? 140 : 70; }
  tune_stop();
  tune_notes = wl_notes; tune_total = 4; tune_step = 0;
  uint32_t delay_ms = 1;
  if (!BOARD_SPEAKER_READY()) { BOARD_SPEAKER_WARM(SC_AMP_SETTLE_MS + 800); delay_ms = SC_AMP_SETTLE_MS; }
  tune_timer = lv_timer_create(tune_tick_cb, delay_ms, nullptr);
  lv_timer_set_repeat_count(tune_timer, -1);
}
static void waldo_swipe_cb(lv_event_t *)
{
  if (lv_indev_get_gesture_dir(lv_indev_active()) != LV_DIR_TOP) return;
  if (wl_stats && !lv_obj_is_hidden(wl_stats)) return;
  if (wl_jump_f >= 0 || waldo_tap_busy()) return;
  if (waldo_night()) { waldo_say(wl_stage == WS_BABY ? "zzz..." : "Zzz...\nshh!", 1800); return; }
  wl_giggle_f = -1;
  wl_jump_f = 0;
  waldo_jump_sound();
  if (random(0, 3) == 0) waldo_say(wl_stage == WS_BABY ? "wheee!" : (random(0, 2) ? "Boing!" : "Up I go!"), 1800);
}
static void waldo_hold_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  if (touch_was_swipe()) return;
  lv_indev_t *in = lv_indev_active();
  lv_point_t pt = { 0, 0 };
  if (in) lv_indev_get_point(in, &pt);
  if (in) lv_indev_wait_release(in);
  if (wl_stats && !lv_obj_is_hidden(wl_stats)) { lv_obj_set_hidden(wl_stats, true); return; }
  if (wl_away) {                                    // out of view: any hold calls him back
    waldo_come_back();
    wl_tilt_armed = false;                           // and he stays until the device is level
    return;
  }
  if (wl_adv >= 0 || wl_anim == 1 || wl_anim == 2) return;    // let it play
  if (pt.x < 150)      waldo_feed();
  else if (pt.x > 316) waldo_play();
  else if (pt.y < 200) waldo_stats_show();               // top middle: his stats
  else lv_async_call([](void *) { wd_list_open(wd_pending() >= 0 ? wd_pending() : 0); }, nullptr);   // lower middle: Discoveries
}


// ══════════════════════════════════════════════════════════════════════════
//  waldo.ini — a backup of Waldo and the step totals in the file storage
// ══════════════════════════════════════════════════════════════════════════
//  Steps and Waldo live in NVS, which a full.bin flashed at 0x0 blanks. The
//  file storage (LittleFS, next to config.ini) is beyond the end of that
//  image, so a copy there survives it. The copy is only READ at boot, and only
//  for what NVS has lost; otherwise NVS wins and the file is just refreshed.
//  Written at once when he hatches or grows, at most hourly while steps come
//  in, and before deep sleep / power-off. Delete waldo.ini (file manager) and
//  flash a full.bin to start over with a new pod.
#define WALDO_BK_PATH "/waldo.ini"
#define WALDO_BK_TMP  "/waldo.tmp"
static bool     waldo_bk_ready = false;           // boot check done: writing allowed
static uint32_t waldo_bk_ms    = 0;               // millis() of the last write
static uint32_t waldo_bk_life  = 0;               // lifetime steps in the last write

static void waldo_backup_save(bool force)
{
  if (!waldo_bk_ready || !storageAvailable || !STORAGE) return;
  const bool steps_moved = steps_lifetime() != waldo_bk_life;
  if (!waldo_bk_dirty && !steps_moved) return;
  if (!force && waldo_bk_ms && millis() - waldo_bk_ms < 3600000UL) return;   // hourly at most
  waldo_load(); waldo_life_load();
  File f = STORAGE->open(WALDO_BK_TMP, FILE_WRITE);
  if (!f) { Serial.println("[WALDO] backup: could not write " WALDO_BK_TMP); return; }
  f.print("# Waldo and the step totals, backed up by the clock (AMOLED).\n"
          "# Read only when the board's own memory has lost them (e.g. after a\n"
          "# full.bin was flashed at 0x0). Delete this file for a fresh pod.\n");
  f.print("version = 1\n\n[steps]\n");
  f.printf("day = %lu\ntoday = %lu\nyesterday = %lu\nlife = %lu\nchip = %lu\n",
           (unsigned long)steps_s.day, (unsigned long)steps_s.today,
           (unsigned long)steps_s.yesterday, (unsigned long)steps_s.life, (unsigned long)steps_s.chip_last);
  f.print("\n[waldo]\n");
  f.printf("start_life = %lu\nhatched_at = %lu\nhatch_life = %lu\nseen_stage = %u\n",
           (unsigned long)waldo_s.start_life, (unsigned long)waldo_s.hatched_at,
           (unsigned long)waldo_s.hatch_life, (unsigned)waldo_s.seen_stage);
  f.print("\n[life]\n");
  f.printf("energy = %.1f\nhappy = %.1f\ncells = %lu\ncell_mark = %lu\nlast_t = %lu\ngoal_day = %lu\n",
           waldo_l.energy, waldo_l.happy, (unsigned long)waldo_l.cells, (unsigned long)waldo_l.cell_mark,
           (unsigned long)waldo_l.last_t, (unsigned long)waldo_l.goal_day);
  wd_load();
  f.printf("\n[discoveries]\nfound = %u\nshown = %u\nbest_day = %lu\nstreak = %lu\nstreak_day = %lu\nsnow = %u\n\n[life]\n",
           wd_s.found, wd_s.shown, (unsigned long)wd_s.best_day, (unsigned long)wd_s.streak,
           (unsigned long)wd_s.streak_day, (unsigned)wd_s.snow);
  f.printf("games = %lu\nfeeds = %lu\nknit = %u\ndrawn = %u\nbuilt = %u\nreads = %u\nmilestones = %lu\nsick = %u\n",
           (unsigned long)waldo_l.games, (unsigned long)waldo_l.feeds, waldo_l.knit, waldo_l.drawn,
           waldo_l.built, waldo_l.reads, (unsigned long)waldo_l.milestones, (unsigned)waldo_l.sick);
  f.close();
  STORAGE->remove(WALDO_BK_PATH);                  // swap in: an interrupted write leaves waldo.tmp
  if (!STORAGE->rename(WALDO_BK_TMP, WALDO_BK_PATH)) { Serial.println("[WALDO] backup: rename failed"); return; }
  waldo_bk_dirty = false; waldo_bk_ms = millis(); waldo_bk_life = steps_lifetime();
}

// Boot, once the file storage is mounted (and config.ini is loaded)
static void waldo_backup_boot(bool steps_lost)
{
  if (!storageAvailable || !STORAGE) return;
  // Did NVS lose Waldo? (looked at directly: nothing may have created a pod yet)
  bool waldo_lost = true, life_lost = true, disc_lost = true;
  {
    Preferences p; WaldoSave ws; WaldoLife wl; WaldoDisc wdd;
    if (p.begin("waldo", true)) {
      waldo_lost = p.getBytes("s", &ws, sizeof(ws)) != sizeof(ws) || ws.magic != 0x31444C57;
      life_lost  = p.getBytes("l", &wl, sizeof(wl)) != sizeof(wl) || wl.magic != 0x31464C57;
      disc_lost  = p.getBytes("d", &wdd, sizeof(wdd)) != sizeof(wdd) || wdd.magic != 0x31534457;
      p.end();
    }
  }
  const char *path = STORAGE->exists(WALDO_BK_PATH) ? WALDO_BK_PATH
                   : STORAGE->exists(WALDO_BK_TMP)  ? WALDO_BK_TMP : nullptr;   // a write cut short
  if ((steps_lost || waldo_lost || life_lost || disc_lost) && path) {
    File f = STORAGE->open(path, FILE_READ);
    if (f) {
      StepStore bs = {}; WaldoSave ws = {}; WaldoLife wl = {}; WaldoDisc wdd = {};
      bool got_steps = false, got_waldo = false, got_life = false, got_disc = false;
      char sec[12] = "", line[96];
      while (f.available()) {
        int n = 0;
        while (f.available() && n < (int)sizeof(line) - 1) { const char c = f.read(); if (c == '\n') break; if (c != '\r') line[n++] = c; }
        line[n] = 0;
        char *t = line; while (*t == ' ' || *t == '\t') t++;
        if (!*t || *t == '#' || *t == ';') continue;
        if (*t == '[') { char *e = strchr(t, ']'); if (e) { *e = 0; strlcpy(sec, t + 1, sizeof(sec)); } continue; }
        char *eq = strchr(t, '='); if (!eq) continue;
        *eq = 0; char *k = t, *v = eq + 1;
        for (char *e = k + strlen(k); e > k && (e[-1] == ' ' || e[-1] == '\t'); ) *--e = 0;
        while (*v == ' ' || *v == '\t') v++;
        const uint32_t u = (uint32_t)strtoul(v, nullptr, 10);
        if (!strcmp(sec, "steps")) {
          got_steps = true;
          if      (!strcmp(k, "day"))       bs.day = u;
          else if (!strcmp(k, "today"))     bs.today = u;
          else if (!strcmp(k, "yesterday")) bs.yesterday = u;
          else if (!strcmp(k, "life"))      bs.life = u;
          else if (!strcmp(k, "chip"))      bs.chip_last = u;
        } else if (!strcmp(sec, "waldo")) {
          got_waldo = true;
          if      (!strcmp(k, "start_life")) ws.start_life = u;
          else if (!strcmp(k, "hatched_at")) ws.hatched_at = u;
          else if (!strcmp(k, "hatch_life")) ws.hatch_life = u;
          else if (!strcmp(k, "seen_stage")) ws.seen_stage = (uint8_t)min(u, (uint32_t)3);
        } else if (!strcmp(sec, "discoveries")) {
          got_disc = true;
          if      (!strcmp(k, "found"))      wdd.found = (uint16_t)u;
          else if (!strcmp(k, "shown"))      wdd.shown = (uint16_t)u;
          else if (!strcmp(k, "best_day"))   wdd.best_day = u;
          else if (!strcmp(k, "streak"))     wdd.streak = u;
          else if (!strcmp(k, "streak_day")) wdd.streak_day = u;
          else if (!strcmp(k, "snow"))       wdd.snow = u ? 1 : 0;
        } else if (!strcmp(sec, "life")) {
          got_life = true;
          if      (!strcmp(k, "energy"))     wl.energy = constrain(atof(v), 0.0, 100.0);
          else if (!strcmp(k, "happy"))      wl.happy  = constrain(atof(v), 0.0, 100.0);
          else if (!strcmp(k, "cells"))      wl.cells = min(u, (uint32_t)9);
          else if (!strcmp(k, "cell_mark"))  wl.cell_mark = u;
          else if (!strcmp(k, "last_t"))     wl.last_t = u;
          else if (!strcmp(k, "goal_day"))   wl.goal_day = u;
          else if (!strcmp(k, "games"))      wl.games = u;
          else if (!strcmp(k, "feeds"))      wl.feeds = u;
          else if (!strcmp(k, "knit"))       wl.knit = (uint16_t)u;
          else if (!strcmp(k, "drawn"))      wl.drawn = (uint16_t)u;
          else if (!strcmp(k, "built"))      wl.built = (uint16_t)u;
          else if (!strcmp(k, "reads"))      wl.reads = (uint16_t)u;
          else if (!strcmp(k, "milestones")) wl.milestones = u;
          else if (!strcmp(k, "sick"))       wl.sick = u ? 1 : 0;
        }
      }
      f.close();
      if (steps_lost && got_steps) {
        // The steps counted since this boot are added on top — minus any the
        // backup already holds: a flash does not reset the IMU, so the count it
        // kept may include steps folded in before the backup was written.
        const uint32_t dup = (steps_boot_chip >= 0 && (uint32_t)steps_boot_chip >= bs.chip_last) ? bs.chip_last : 0;
        steps_s.life  = steps_s.life  > dup ? steps_s.life  - dup : 0;
        steps_s.today = steps_s.today > dup ? steps_s.today - dup : 0;
        steps_s.life = bs.life + steps_s.life;
        if (steps_s.day == 0 || bs.day == steps_s.day) {      // same day (or clock not known yet)
          steps_s.today += bs.today; steps_s.yesterday = bs.yesterday;
          if (steps_s.day == 0) steps_s.day = bs.day;           // the next poll rolls it over if a day passed
        } else {                                                // the backup is from an earlier day
          const time_t y = time(nullptr) - 86400; struct tm tm; localtime_r(&y, &tm);
          const uint32_t yk = (uint32_t)(tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
          steps_s.yesterday = bs.day == yk ? bs.today : 0;
        }
        steps_save();
        Serial.printf("[WALDO] restored steps from %s: lifetime %lu\n", path, (unsigned long)steps_s.life);
      }
      if (waldo_lost && got_waldo) {
        ws.magic = 0x31444C57;
        waldo_s = ws; waldo_loaded = true;
        Preferences p;
        if (p.begin("waldo", false)) { p.putBytes("s", &waldo_s, sizeof(waldo_s)); p.end(); }
        waldo_restored = waldo_s.hatched_at != 0;
        static const char *const ST[4] = { "pod", "baby", "child", "grown-up" };
        Serial.printf("[WALDO] restored Waldo from %s: %s, hatched at %lu\n", path,
                      ST[waldo_s.seen_stage & 3], (unsigned long)waldo_s.hatched_at);
      }
      if (disc_lost && got_disc) {
        wdd.magic = 0x31534457;
        wd_s = wdd; wd_loaded = true;
        Preferences p;
        if (p.begin("waldo", false)) { p.putBytes("d", &wd_s, sizeof(wd_s)); p.end(); }
        Serial.printf("[WALDO] restored Discoveries: %d found\n", wd_count());
      }
      if (life_lost && got_life) {
        wl.magic = 0x31464C57;
        waldo_l = wl; waldo_l_loaded = true;
        Preferences p;
        if (p.begin("waldo", false)) { p.putBytes("l", &waldo_l, sizeof(waldo_l)); p.end(); }
        waldo_l_saved = millis();
      }
    }
  }
  waldo_bk_ready = true;
  waldo_bk_dirty = true;
  waldo_backup_save(true);                        // a fresh copy now (also tidies away a waldo.tmp)
  if (STORAGE->exists(WALDO_BK_TMP)) STORAGE->remove(WALDO_BK_TMP);
}

static void waldo_free()
{
  wl_open = false;
  if (wl_timer) { lv_timer_delete(wl_timer); wl_timer = nullptr; }
  if (wl_grid) { heap_caps_free(wl_grid); wl_grid = nullptr; }
  if (wl_prev) { heap_caps_free(wl_prev); wl_prev = nullptr; }
  if (wl_px)   { heap_caps_free(wl_px);   wl_px   = nullptr; }
  wl_cv = wl_time = wl_steps = wl_arc = wl_bubble = wl_say_lbl = wl_need = nullptr;
  wl_hint_l = wl_hint_r = nullptr;
  wl_stats = nullptr;
  wl_feed_f = -1;
  wl_banner = wl_banner_name = wl_banner_req = nullptr;
  wl_adv = -1;
  wd_free();
}

// BOOT hold: open Waldo's screen
static void waldo_open()
{
  waldo_load();
  lv_obj_t *scr = qs_new_screen();
  wl_px   = (uint16_t *)heap_caps_malloc(466 * 466 * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  wl_grid = (uint16_t *)heap_caps_malloc(WG * WG * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  wl_prev = (uint16_t *)heap_caps_malloc(WG * WG * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!wl_px || !wl_grid || !wl_prev) {
    waldo_free();
    lv_obj_t *l = lv_label_create(scr);
    lv_label_set_text(l, "Waldo needs PSRAM");
    lv_obj_center(l);
    return;
  }
  wl_cv = lv_canvas_create(scr);
  lv_canvas_set_buffer(wl_cv, wl_px, 466, 466, LV_COLOR_FORMAT_RGB565);
  lv_obj_set_pos(wl_cv, 0, 0);
  lv_obj_set_event_bubble(wl_cv, false);     // no hold reaches the screen's "hold = back": only BOOT leaves
  lv_obj_add_event_cb(wl_cv, [](lv_event_t *) { waldo_free(); }, LV_EVENT_DELETE, nullptr);

  // step ring
  wl_arc = lv_arc_create(scr);
  lv_obj_set_size(wl_arc, 450, 450);
  lv_obj_center(wl_arc);
  lv_arc_set_rotation(wl_arc, 270);
  lv_arc_set_bg_angles(wl_arc, 0, 360);
  lv_obj_set_style_arc_width(wl_arc, 12, LV_PART_MAIN);
  lv_obj_set_style_arc_color(wl_arc, lv_color_make(20, 26, 34), LV_PART_MAIN);
  lv_obj_set_style_arc_width(wl_arc, 12, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(wl_arc, lv_color_make(70, 210, 130), LV_PART_INDICATOR);
  lv_obj_set_style_bg_opa(wl_arc, LV_OPA_TRANSP, LV_PART_KNOB);
  lv_obj_set_style_pad_all(wl_arc, 0, LV_PART_KNOB);
  lv_obj_set_clickable(wl_arc, false);

  // time + steps on a dark pill
  lv_obj_t *pill = lv_obj_create(scr);
  lv_obj_remove_style_all(pill);
  lv_obj_set_size(pill, 200, 68);
  lv_obj_align(pill, LV_ALIGN_TOP_MID, 0, 44);      // lower and narrower: clears the step ring's top corners
  lv_obj_set_style_bg_color(pill, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(pill, LV_OPA_60, 0);      // same transparency as the feed / play hints
  lv_obj_set_style_radius(pill, 20, 0);
  lv_obj_set_clickable(pill, false);
  wl_time = lv_label_create(pill);
  lv_obj_set_style_text_font(wl_time, &montserrat_32_ascii, 0);
  lv_obj_set_style_text_color(wl_time, lv_color_make(240, 240, 245), 0);
  lv_obj_align(wl_time, LV_ALIGN_TOP_MID, 0, 2);
  wl_steps = lv_label_create(pill);
  lv_obj_set_style_text_font(wl_steps, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(wl_steps, lv_color_make(150, 210, 170), 0);
  lv_obj_align(wl_steps, LV_ALIGN_BOTTOM_MID, 0, -4);

  // speech bubble, upper right, with a stepped pixel tail towards the visor
  wl_bubble = lv_obj_create(scr);
  lv_obj_remove_style_all(wl_bubble);
  lv_obj_set_size(wl_bubble, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_color(wl_bubble, lv_color_make(250, 250, 252), 0);
  lv_obj_set_style_bg_opa(wl_bubble, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(wl_bubble, lv_color_make(40, 30, 26), 0);
  lv_obj_set_style_border_width(wl_bubble, 3, 0);
  lv_obj_set_style_radius(wl_bubble, 12, 0);
  lv_obj_set_style_pad_hor(wl_bubble, 14, 0);
  lv_obj_set_style_pad_ver(wl_bubble, 8, 0);
  lv_obj_align(wl_bubble, LV_ALIGN_TOP_RIGHT, -40, 112);
  lv_obj_set_clickable(wl_bubble, false);
  lv_obj_set_overflow_visible(wl_bubble, true);   // the tail hangs below it
  wl_say_lbl = lv_label_create(wl_bubble);
  lv_obj_set_style_text_font(wl_say_lbl, &dejavu_mono_24, 0);
  lv_obj_set_style_text_color(wl_say_lbl, lv_color_make(30, 30, 40), 0);
  lv_obj_set_style_text_align(wl_say_lbl, LV_TEXT_ALIGN_CENTER, 0);
  for (int i = 0; i < 3; i++) {                        // tail: three shrinking squares
    lv_obj_t *t = lv_obj_create(wl_bubble);
    lv_obj_remove_style_all(t);
    const int s = 12 - i * 3;
    lv_obj_set_size(t, s, s);
    lv_obj_set_style_bg_color(t, lv_color_make(250, 250, 252), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(t, lv_color_make(40, 30, 26), 0);
    lv_obj_set_style_border_width(t, 2, 0);
    lv_obj_set_ignore_layout(t, true);
    lv_obj_set_floating(t, true);
    lv_obj_align(t, LV_ALIGN_BOTTOM_LEFT, 18 - i * 12, 18 + i * 14);
  }
  lv_obj_set_hidden(wl_bubble, true);

  // need bubble at 6 o'clock
  wl_need = lv_obj_create(scr);
  lv_obj_remove_style_all(wl_need);
  lv_obj_set_size(wl_need, 64, 64);
  lv_obj_align(wl_need, LV_ALIGN_BOTTOM_MID, 0, -30);
  lv_obj_set_hidden(wl_need, true);

  // faint hints at 9 and 3 o'clock, centred on the screen's middle
  for (int i = 0; i < 2; i++) {
    lv_obj_t *h = lv_label_create(scr);
    lv_obj_set_style_text_font(h, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(h, lv_color_make(190, 190, 205), 0);
    lv_obj_set_style_text_align(h, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(h, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(h, LV_OPA_60, 0);
    lv_obj_set_style_radius(h, 10, 0);
    lv_obj_set_style_pad_all(h, 5, 0);
    lv_label_set_text(h, i ? "hold\nplay\n" LV_SYMBOL_PLAY : "hold\nfeed");
    lv_obj_align(h, i ? LV_ALIGN_RIGHT_MID : LV_ALIGN_LEFT_MID, i ? -26 : 26, 0);   // level with the centre
    (i ? wl_hint_r : wl_hint_l) = h;
  }
  // stats card (hold the top middle)
  wl_stats = lv_obj_create(scr);
  lv_obj_remove_style_all(wl_stats);
  lv_obj_set_size(wl_stats, 330, LV_SIZE_CONTENT);
  lv_obj_center(wl_stats);
  lv_obj_set_style_bg_color(wl_stats, lv_color_make(10, 12, 20), 0);
  lv_obj_set_style_bg_opa(wl_stats, LV_OPA_90, 0);
  lv_obj_set_style_border_color(wl_stats, lv_color_make(70, 210, 130), 0);
  lv_obj_set_style_border_width(wl_stats, 2, 0);
  lv_obj_set_style_radius(wl_stats, 18, 0);
  lv_obj_set_style_pad_all(wl_stats, 16, 0);
  { lv_obj_t *l = lv_label_create(wl_stats);
    lv_obj_set_style_text_font(l, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(l, lv_color_make(225, 230, 240), 0); }
  lv_obj_set_hidden(wl_stats, true);
  // the Discoveries banner: "<name> found!" over the top of an adventure
  wl_banner = lv_obj_create(scr);
  lv_obj_remove_style_all(wl_banner);
  lv_obj_set_size(wl_banner, 300, 74);
  lv_obj_align(wl_banner, LV_ALIGN_TOP_MID, 0, 58);
  lv_obj_set_style_bg_color(wl_banner, lv_color_make(20, 18, 40), 0);
  lv_obj_set_style_bg_opa(wl_banner, 220, 0);
  lv_obj_set_style_radius(wl_banner, 37, 0);
  lv_obj_set_style_border_width(wl_banner, 3, 0);
  lv_obj_set_style_border_color(wl_banner, lv_color_make(255, 215, 90), 0);
  lv_obj_set_clickable(wl_banner, false);
  wl_banner_name = lv_label_create(wl_banner);
  lv_obj_set_style_text_font(wl_banner_name, &lv_font_montserrat_24, 0);
  lv_obj_set_style_text_color(wl_banner_name, lv_color_make(255, 230, 140), 0);
  lv_obj_align(wl_banner_name, LV_ALIGN_TOP_MID, 0, 9);
  wl_banner_req = lv_label_create(wl_banner);
  lv_obj_set_style_text_font(wl_banner_req, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(wl_banner_req, lv_color_make(220, 225, 240), 0);
  lv_obj_align(wl_banner_req, LV_ALIGN_BOTTOM_MID, 0, -10);
  lv_obj_set_hidden(wl_banner, true);
  // the touch layer: holds only (left feed, right play, top middle stats; the
  // lower middle does nothing — he is left only with BOOT, so a stray hold in a
  // pocket or a child's hands can not drop you back on the clock)
  lv_obj_t *touch = lv_obj_create(scr);
  lv_obj_remove_style_all(touch);
  lv_obj_set_size(touch, 466, 466);
  lv_obj_set_pos(touch, 0, 0);
  lv_obj_set_clickable(touch, true);
  lv_obj_set_gesture_bubble(touch, false);
  lv_obj_add_event_cb(touch, waldo_hold_cb, LV_EVENT_LONG_PRESSED, nullptr);
  lv_obj_add_event_cb(touch, waldo_tap_cb, LV_EVENT_CLICKED, nullptr);
  lv_obj_add_event_cb(touch, waldo_swipe_cb, LV_EVENT_GESTURE, nullptr);   // swipe up: a jump     // a tap closes the stats card

  wl_f = 0; wl_anim = 0; wl_need_shown = 0; wl_say_until = 0; wl_next_chat = 0; wl_feed_f = -1; wl_giggle_f = -1; wl_jump_f = -1;
  wl_pastime = PT_NONE;
  wl_dx = wl_dx_target = 0; wl_away = 0; wl_tilt_f = 0; wl_tilt_since = 0; wl_lean = 0;
  wl_tilt_armed = true; wl_peek_at = wl_peek_until = 0; wl_back_say = false;
  waldo_life_update();
  wl_stage = waldo_stage();
  wl_open = true;
  if (waldo_s.seen_stage != 0xFF && wl_stage > waldo_s.seen_stage) {      // not shown yet: play it now
    wl_from_stage = waldo_s.seen_stage;
    wl_anim = wl_from_stage == WS_POD ? 1 : 2; wl_anim_f = 0;
    Serial.printf("[WALDO] playing the evolution he made while away: %d -> %d\n", wl_from_stage, wl_stage);
  } else if (waldo_s.seen_stage != wl_stage) { waldo_s.seen_stage = wl_stage; waldo_save(); }
  wl_adv = -1;
  if (!wl_anim) {                                      // a discovery waiting: its adventure now
    const int p = wd_pending();
    if (p >= 0) wd_adv_start(p, false);
  }
  waldo_hud_update();
  waldo_render();
  waldo_blit(true);
  wl_timer = lv_timer_create(waldo_tick, WALDO_FRAME_MS, nullptr);
  Serial.printf("[WALDO] open: stage %d, pod steps %lu, today %lu\n", wl_stage,
                (unsigned long)waldo_pod_steps(), (unsigned long)steps_today());
}
static bool waldo_is_open() { return wl_open; }
