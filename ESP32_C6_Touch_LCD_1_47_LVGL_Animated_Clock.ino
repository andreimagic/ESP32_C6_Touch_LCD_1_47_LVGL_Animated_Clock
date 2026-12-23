/*
 * ESP32-C6 Touch LCD 1.47" — LVGL Animated Clock
 * https://github.com/andreimagic/ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock
 *
 * A smart animated clock for kids built on the ESP32-C6, driven by LVGL v9.
 * Displays the time in large digits, plays GIF animations on a schedule,
 * sounds a buzzer alarm, and controls brightness via tilt.
 * All user settings live in /config.ini, read from whichever filesystem
 * mounted at boot: SD card if one is present, otherwise the internal FAT
 * partition on boards that have one. No recompile needed either way.
 *
 * Boards : ESP32-C6 Dev Module  (ESP32-C6-Touch-LCD-1.47)
 *          ESP32S3 Dev Module  (ESP32-S3-Touch-LCD-1.47)
 *          Pins and capabilities are selected in board_config.h.
 * Display: JD9853 172×320 (landscape), ST7789 command set, via Arduino_GFX
 * Touch  : AXS5106L (I²C)
 * IMU    : QMI8658 (I²C, shared bus with touch) — C6 ONLY.
 *          The S3 board has no accelerometer, so tilt-to-brightness and the
 *          three tilt-steered games (Tennis Letters, Letters Rain, Snake
 *          Letters) are hidden from the apps carousel on that target.
 *          "Math. Right?" works on both: tilt (C6) or joystick (S3), and
 *          left/right swipes everywhere.
 *
 * lv_conf.h requirements:
 *   LV_USE_GIF             = 1
 *   LV_USE_STDLIB_MALLOC   = LV_STDLIB_CLIB
 *   LV_USE_STDLIB_STRING   = LV_STDLIB_CLIB
 *   LV_USE_STDLIB_SPRINTF  = LV_STDLIB_CLIB
 *   LV_FONT_MONTSERRAT_14/16/48 = 1
 *   (montserrat_96.c is a custom generated font — see README)
 *
 * SD card filesystem bridge:
 *   A custom lv_fs_drv_t registered under drive letter "S" forwards every
 *   LVGL file operation (open/read/seek/close) to the Arduino SD library.
 *   Any LVGL widget that accepts a path can reference SD files with the
 *   prefix "S:/" — e.g. "S:/cruzr_emotions/cruzr_smile.gif"
 *
 * GIF files must be pre-scaled to 160×86 px (see README for why).
 * The firmware scales them 2× at render time to fill the 320×172 screen.
 */

#include <lvgl.h>
#include "esp_lcd_touch_axs5106l.h"
#include <Arduino_GFX_Library.h>
#include <SD.h>
#include <FFat.h>          // internal-flash fallback (see STORAGE below)
#include <SPI.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>   // GIF asset download (HTTPS)
#include <HTTPClient.h>
#include <esp_mac.h>
// WiFiMulti removed in v2.8.0 — WiFiMulti::run() performs a *blocking* full
// channel scan (~1.5-3 s) on every call while disconnected, which stalled LVGL
// and kept the radio+CPU busy whenever the SSID was absent or the password
// wrong. Plain WiFi.begin() is non-blocking and the IDF handles association.
#include <WebServer.h>
#if __has_include(<esp_sntp.h>)
  #include <esp_sntp.h>          // esp_sntp_stop() — halt SNTP in AP / OFF mode
  #define HAS_ESP_SNTP 1
#else
  #define HAS_ESP_SNTP 0
#endif
#include <ESPmDNS.h>
#include <time.h>
#include <FastIMU.h>
#include "esp_timer.h"   // hardware microsecond timer for accurate metronome



// ─── Firmware version ─────────────────────────────────────────────────────
// Bump this on every release. Shown on the battery screen.
#define FW_VERSION      "v4.1.0"

// ─── Runtime configuration ───────────────────────────────────────────────────
// Loaded from /config.ini on the SD card at boot.
// These hardcoded values are the fallback when the card or file is absent.

// Radio policy chosen by the user — [wifi] mode = wifi | ap | off
//   WCFG_WIFI : join the configured SSID (STA). NTP runs. Web UI on the LAN.
//   WCFG_AP   : own hotspot only. No internet, so NTP is never started.
//   WCFG_OFF  : airplane mode. Radio down, no SNTP, no web server, no polling.
enum WifiCfgMode : uint8_t { WCFG_WIFI = 0, WCFG_AP = 1, WCFG_OFF = 2 };

// USB persona (S3 only — see BOARD_HAS_USB_HID). Chosen from the touchscreen,
// applied at boot before anything else touches the USB peripheral, because a
// TinyUSB composite descriptor can't be changed once enumerated.
//   USB_HID_ONLY   : mouse only. No CDC interface exists — the host sees no
//                    serial port at all. No debug output.
//   USB_HID_SERIAL : mouse + Serial debug output over the same port.
//   USB_SERIAL_ONLY: Serial only, no HID interface. Matches pre-feature behaviour.
enum UsbPersona : uint8_t { USB_HID_ONLY = 0, USB_HID_SERIAL = 1, USB_SERIAL_ONLY = 2 };

// How the KY-023 joystick drives the two paddle games (boards with no IMU —
// see BOARD_HAS_JOYSTICK). Both schemes reuse the games' existing paddle timer
// and its configured speed; only what the deflection *means* differs.
//   JPM_DIRECTION : deflection past the dead zone steps the paddle that way,
//                   one cell per paddle tick, and letting go stops it. This is
//                   what the IMU does today, so it is the default.
//   JPM_POSITION  : deflection maps proportionally onto the paddle's travel and
//                   the paddle holds there — centre is centre, full deflection
//                   is the wall. The same mapping ToneQuest's ball uses.
enum JoyPaddleMode : uint8_t { JPM_DIRECTION = 0, JPM_POSITION = 1 };

// Words mode list bounds, shared by Snake Letters and Letters Rain. 24 words of
// up to 15 letters keeps the whole `words = [...]` line inside load_config()'s
// line buffer, and a 15-letter word still fits the centre of the status bar.
#define WORDS_MAX 24
#define WORD_LEN  16

// Button shortcuts (AMOLED: PWR / BOOT multi-clicks and BOOT+PWR). The order
// is the order of the on-device picker; the key is what config.ini stores.
enum : uint8_t {
  SC_NONE = 0, SC_GLANCE, SC_ANALOG, SC_BATTERY, SC_TIMER, SC_STOPWATCH, SC_ALARM, SC_MUTE,
  SC_WIFI, SC_SLEEP, SC_FLASHLIGHT, SC_METRONOME, SC_TUNER, SC_VOLUME,
  SC_DICE, SC_COIN, SC_BINGO, SC_SMILE, SC_MACRO, SC_COUNT
};

struct AppConfig {
  char wifi_ssid[64]                 = "myhomewifi";     // [wifi] ssid
  char wifi_password[64]             = "changeme";       // [wifi] password
  char wifi_hostname[32]             = "esp32clock";     // [wifi] hostname -> <name>.local
                                                  // Configurable because it is the one name
                                                  // that must be unique on the LAN: two clocks
                                                  // both answering to esp32clock.local collide.
  char ntp_server[64]                = "pool.ntp.org";   // [clock] ntp_server
  char tz_string[48]                 = "CET-1CEST,M3.5.0,M10.5.0/3"; // [clock] tz (POSIX — set once, handles DST forever)
  uint8_t wifi_mode                  = WCFG_AP;   // [wifi] mode (wifi|ap|off)
                                                  // AP by default: with no config there are no
                                                  // real credentials either, and the web UI is
                                                  // the only way to set them on internal flash.
  bool alarm_enabled                 = false;   // [alarm] enabled
  int  alarm_hour                    = 7;       // [alarm] time HH
  int  alarm_minute                  = 0;       // [alarm] time MM
  int  alarm_beep_sequences          = 5;       // [alarm] beep_sequences (0=until touch)
  int  timer_hours                   = 0;       // [timer] hours
  int  timer_minutes                 = 0;       // [timer] minutes
  int  timer_seconds                 = 0;       // [timer] seconds (set on the AMOLED's round editor)
  int  timer_beep_sequences          = 3;       // [timer] beep_sequences
  bool anim_schedule_enabled         = true;    // [animation] schedule
  int  anim_duration_sec             = 10;      // [animation] duration
  bool menu_sounds                   = true;    // [menu] sounds
  uint8_t clock_face                 = 0;       // [menu] clock_face: 0 digital, 1 analog (AMOLED home face)
  // [menu] show_date / show_battery / show_mute — AMOLED home complications,
  // a face mask: 0 off, 1 digital, 2 analog, 3 both
  uint8_t show_date                  = 3;
  uint8_t show_battery               = 3;
  uint8_t show_mute                  = 3;
  uint8_t show_steps                 = 3;       // [menu] show_steps: today's steps under the date
  uint8_t show_waldo                 = 3;       // [menu] show_waldo: Waldo's need badge in the strip
  uint32_t step_goal                 = 3000;    // [waldo] goal: daily step goal (ring, Waldo, complication)
  int8_t  waldo_force_stage          = -1;      // [waldo] stage = auto|pod|baby|child|grownup (testing)
  bool    waldo_tilt                 = true;    // [waldo] tilt: hold the device tilted 45° for 1 s and he walks out
  bool    waldo_fast                 = false;   // [waldo] fast: test pace (steps / 10, a day = 10 min)
  int     waldo_play_s               = 90;      // [waldo] play_seconds: a game from Waldo ends at the next round's end after this (0 = no limit)
  int     waldo_games_hour           = 3;       // [waldo] games_per_hour: then "let's walk first" (0 = no limit)
  bool    pocket_sleep               = true;    // [power] pocket_sleep: light sleep once the screen has been off a while
  int     pocket_sleep_timeout       = 300;     // [power] pocket_sleep_timeout: seconds of dark screen before it
  uint8_t usb_persona                = USB_HID_SERIAL;  // [usb] mode (S3 only, see UsbPersona)
  // [shortcuts] — AMOLED only; parsed everywhere, written only there
  uint8_t sc_pwr2_dark               = SC_GLANCE;
  uint8_t sc_pwr3_dark               = SC_FLASHLIGHT;
  uint8_t sc_pwr2_on                 = SC_TIMER;
  uint8_t sc_pwr3_on                 = SC_FLASHLIGHT;
  uint8_t sc_boot2                   = SC_NONE;
  uint8_t sc_boot3                   = SC_NONE;
  uint8_t sc_combo                   = SC_MUTE;
  char    sc_macro[48]               = "";       // macroPad script the macro shortcut types
  int  audio_volume                  = 80;      // [audio] volume 0-100 — read/written only on
                                                // speaker boards (BOARD_HAS_VOLUME_CONTROL);
                                                // this struct precedes board_config.h, so no #if
  // ── [joystick] — KY-023 on boards with no IMU (see BOARD_HAS_JOYSTICK) ────
  // Ignored, and never written to config.ini, on a board that has an IMU.
  bool joy_extra_games   = false;          // [joystick] extra_games — master switch
  int  joy_dead_percent  = 18;             // [joystick] dead_zone_percent (1-49)
  int  joy_edge_percent  = 90;             // [joystick] edge_percent (51-100)
  uint8_t joy_paddle_mode = JPM_DIRECTION; // [joystick] paddle_mode (direction|position)
  bool joy_invert_x      = false;          // [joystick] invert_x — module mounted rotated
  bool joy_invert_y      = false;          // [joystick] invert_y
  bool joy_mouse         = true;           // [joystick] mouse — in jiggler mode the stick moves the
                                           //   USB mouse and the button is the left click
  int  joy_mouse_speed   = 8;              // [joystick] mouse_speed (1-40) — pixels per 20 ms tick
                                           //   at full deflection
  int  tennis_high_score             = 0;       // [tennis] high_score (Easy mode best, in letters)
  int  tennis_hard_high_score        = 0;       // [tennis] hard_high_score (Hard mode best, in letters)
  int  tennis_paddle_size            = 6;       // [tennis] paddle_size  (chars, 1-10)
  int  tennis_ball_speed_ms          = 500;     // [tennis] ball_speed_ms
  int  tennis_ball_speed_min_ms      = 200;     // [tennis] ball_speed_min_ms
  int  tennis_ball_speed_change_ms   = 10;      // [tennis] ball_speed_change_ms
  int  tennis_paddle_speed_ms        = 250;     // [tennis] paddle_speed_ms
  int  tennis_paddle_speed_min_ms    = 100;     // [tennis] paddle_speed_min_ms
  int  tennis_paddle_speed_change_ms = 5;       // [tennis] paddle_speed_change_ms
  int  lr_last_score               = 0;         // [letter_rain] last_score
  int  lr_paddle_size              = 6;         // [letter_rain] paddle_size  (chars, 3-10)
  int  lr_max_entities             = 5;         // [letter_rain] max_entities (3 or 5)
  int  lr_fall_speed_ms            = 850;       // [letter_rain] fall_speed_ms
  int  lr_fall_speed_min_ms        = 600;       // [letter_rain] fall_speed_min_ms
  int  lr_fall_speed_change_ms     = 10;        // [letter_rain] fall_speed_change_ms
  int  lr_paddle_speed_ms          = 150;       // [letter_rain] paddle_speed_ms
  int  lr_paddle_speed_min_ms      = 50;       // [letter_rain] paddle_speed_min_ms
  int  lr_paddle_speed_change_ms   = 5;         // [letter_rain] paddle_speed_change_ms
  int  lr_words_high_score         = 0;         // [letter_rain] words_high_score (Words mode best, in words)
  // [letter_rain] words — Letters Rain's own Words mode list, same rules as
  // [snake] words.
  char lr_words[WORDS_MAX][WORD_LEN] = {"box","cat","dog","cactus","rainbow"};
  int  lr_word_count               = 5;         // number of parsed words
  int  sn_high_score               = 0;        // [snake] high_score
  int  sn_snake_size               = 3;         // [snake] snake_size (min body length)
  int  sn_speed_ms                 = 600;       // [snake] snake_speed_ms
  int  sn_speed_min_ms             = 200;       // [snake] snake_speed_min_ms
  int  sn_speed_change_ms          = 5;         // [snake] snake_speed_change_ms
  bool sn_vertical_walls           = true;      // [snake] vertical_walls
  bool sn_horizontal_walls         = false;      // [snake] horizontal_walls
  int  sn_distractions             = 3;         // [snake] distractions (letters that kill on touch)
  int  sn_next_level_score         = 10;        // [snake] next_level_score (score at which distractions appear)
  int  sn_words_high_score         = 0;         // [snake] words_high_score (Words mode best, in words)
  // [snake] words — the Words mode list, lowercase a-z only, played in order
  // and looped. Up to WORDS_MAX entries of WORD_LEN-1 letters each.
  char sn_words[WORDS_MAX][WORD_LEN] = {"box","cat","dog","cactus","rainbow"};
  int  sn_word_count               = 5;         // number of parsed words
  int  tq_high_score              = 0;         // [tonequest] high_score (highest level completed)
  int  tq_start_moves              = 4;         // [tonequest] start_moves (sequence length at level 1)
  int  tq_flash_ms                 = 420;       // [tonequest] flash_ms (dome lit + tone, per playback step)
  int  tq_gap_ms                   = 220;       // [tonequest] gap_ms (silence between playback steps)
  int  tq_tilt_percent             = 55;        // [tonequest] tilt_percent (% of 1 g that pins the ball to an edge)
  int  mr_high_score               = 0;         // [math] high_score (Easy mode best, in correct answers)
  int  mr_hard_high_score          = 0;         // [math] hard_high_score (Hard mode best)
  int  mr_seconds                  = 30;        // [math] seconds (time per exercise, 3-120)
  int  mr_easy_max                 = 20;        // [math] easy_max (Easy: + and - results stay below this, 5-100)
  int  mr_hard_add_max             = 20;        // [math] hard_add_max (Hard: + and - results stay below this, 5-100)
  int  mr_table_max                = 10;        // [math] table_max (Hard: x and / use the tables up to this, 2-12)
  int  mr_tilt_percent             = 35;        // [math] tilt_percent (% of 1 g sideways that answers, 15-90)
  bool mr_invert_tilt              = false;     // [math] invert_tilt (flip which side is "right")
  int  fj_high_score               = 0;         // [fighterjet] high_score (most rounds survived)
  int  fj_start_enemies            = 2;         // [fighterjet] start_enemies (enemies in round 1)
  int  fj_per_round                = 1;         // [fighterjet] enemies_per_round (added each round)
  int  fj_max_enemies              = 12;        // [fighterjet] max_enemies (1-12)
  int  fj_health                   = 100;       // [fighterjet] player_health
  int  fj_turn_tilt_percent        = 25;        // [fighterjet] turn_tilt_percent (IMU: % of 1 g that starts a turn)
  int  fj_fire_tilt_percent        = 20;        // [fighterjet] fire_tilt_percent (IMU: forward tilt that fires)
  bool fj_invert_turn              = false;     // [fighterjet] invert_turn (IMU: flip left/right)
  int  fj_fast_tilt_percent        = 50;        // [fighterjet] fast_turn_tilt_percent (IMU: tilt for the fast turn)
  int  fj_enemy_health             = 30;        // [fighterjet] enemy_health (hits to destroy one; 20 hits = 1 s of aimed fire)
  int  fj_enemy_fire_dist          = 20;        // [fighterjet] enemy_fire_distance (enemies only shoot inside this range)
  int  fj_enemy_fire_interval      = 4;         // [fighterjet] enemy_fire_interval (frames between enemy hits; 20 frames = 1 s)
  int  fj_aim_percent              = 200;       // [fighterjet] aim_assist_percent (100 = original hit window)
  int  fj_speed_percent            = 50;        // [fighterjet] speed_percent (cruise speed; 100 = the Flipper original)
  int  fj_shield_sec               = 5;         // [fighterjet] shield_seconds (how long the Healing Force Shield lasts)
  int  fj_shield_heal_pct          = 10;        // [fighterjet] shield_heal_percent (of max health, per second)
  int  fj_shield_cooldown_sec      = 0;         // [fighterjet] shield_cooldown_seconds (0 = may be re-raised at once)
  int  fj_shield_block_pct         = 50;        // [fighterjet] shield_damage_reduction_percent (damage the shield absorbs)
  // [birthdays] dates — up to 8 entries in DD-MM-YYYY format.
  // Only day & month are compared; the year is kept as reference in the file.
  // Default: empty (no birthday greetings).
  char birthday_dates[8][16]  = {"01-01-1970","06-08-2017"};   // [birthdays] dates (comma-separated)
  int  birthday_count         = 2;   // number of parsed birthday entries

  // [christmas] enabled — Christmas GIF + tunes on alarm/timer, 7-26 December.
  // Default true; set false for households that do not celebrate Christmas.
  // Birthdays are unaffected either way.
  bool christmas_enabled      = true;
} cfg;

static const char *const SC_KEYS[SC_COUNT] = {
  "none", "glance", "analog", "battery", "timer", "stopwatch", "alarm", "mute",
  "wifi", "sleep", "flashlight", "metronome", "tuner", "volume",
  "dice", "coin", "bingo", "smile", "macro"
};
static const char *const SC_LABELS[SC_COUNT] = {
  "None", "Time glance", "Analog clock", "Battery", "Timer start/stop",
  "Stopwatch", "Alarm on/off", "Sounds on/off", "WiFi off/on", "Deep sleep", "Flashlight",
  "Metronome", "Guitar Tuner", "Volume", "Roll dice", "Flip a coin",
  "Bingo", "Smile / jiggler", "macroPad"
};
static uint8_t sc_from_key(const char *v)
{
  for (int i = 0; i < SC_COUNT; i++) if (strcmp(v, SC_KEYS[i]) == 0) return (uint8_t)i;
  return SC_NONE;
}

// ─── Board configuration ─────────────────────────────────────────────────────
// Every pin assignment and per-board capability flag lives in board_config.h,
// which selects on CONFIG_IDF_TARGET_*. Supported targets:
//   ESP32-C6-Touch-LCD-1.47      (8MB flash, QMI8658 IMU)
//   ESP32-S3-Touch-LCD-1.47      (16MB flash + 8MB PSRAM, no IMU)
//   ESP32-S3-Touch-AMOLED-1.75C  (16MB flash + 8MB PSRAM, QMI8658; opt-in with
//                                 -DBOARD_AMOLED_175C=1 or board_select.h)
// Selecting any other board is a deliberate compile error.
#include "board_config.h"
#if BOARD_HAS_LITTLEFS
  #include <LittleFS.h>    // AMOLED: no TF slot, everything lives on LittleFS
#endif
#if BOARD_HAS_PMIC
  #include <Preferences.h> // last power-off time (see poweroff_time_save())
#endif

// ─── USB persona (S3 only) ────────────────────────────────────────────────────
// Own USBCDC/USBHIDMouse instances rather than the core's auto-wired globals,
// because those only exist when "USB CDC On Boot" is Enabled at compile time —
// which bakes CDC into every persona and makes a true HID-only enumeration
// (no serial interface at all) impossible. This build instead compiles with
// CDCOnBoot=Disabled and brings up exactly the interfaces cfg.usb_persona asks
// for, from scratch, in usb_persona_begin() before USB.begin() ever runs.
// #define Serial below redirects every existing Serial.* call in this sketch
// to that instance unmodified — see usb_persona_begin() for the boot sequence.
#if BOARD_HAS_USB_HID
  #include <USB.h>
  #include <USBCDC.h>
  #include <USBHIDMouse.h>
  #include <USBHIDKeyboard.h>
  #include <USBHIDGamepad.h>
  #include <Preferences.h>
  static USBCDC             ClockUSBSerial;
  static USBHIDRelativeMouse UsbJiggleMouse;
  // Registers on the same shared TinyUSB `hid` object the mouse uses, so the
  // host still sees ONE composite device on one port — not a second endpoint.
  // Note this widens what the HID personas mean: they now enumerate a mouse
  // AND a keyboard, where before PR #39 they were mouse-only.
  static USBHIDKeyboard     UsbMacroKeyboard;
  // Same shared `hid` object again: mouse + keyboard + gamepad is still ONE
  // composite device on one port. The gamepad is only ever driven from the
  // jiggler overlay's hidden joystick mode (see hid_pad_set_mode()), and sits
  // idle at centre otherwise. Note it does widen the HID personas once more:
  // the host now also lists a "game controller".
  static USBHIDGamepad      UsbJoyPad;
  #undef Serial
  #define Serial ClockUSBSerial
#endif

// ─── GIF paths — SD card root is mapped to LVGL drive letter "S" ──────────────
#define GIF_SMILE_PATH    "S:/cruzr_emotions/cruzr_smile.gif"
#define GIF_SLEEP_PATH    "S:/cruzr_emotions/cruzr_sleep.gif"
#define GIF_SAD_PATH      "S:/cruzr_emotions/cruzr_sad.gif"
#define GIF_JOY_PATH      "S:/cruzr_emotions/cruzr_joy.gif"
#define GIF_ALARM_PATH    "S:/cruzr_emotions/alarm_animation.gif"
#define GIF_TIMER_PATH    "S:/cruzr_emotions/timer_animation.gif"
#define GIF_BIRTHDAY_PATH "S:/cruzr_emotions/happybirthday.gif"
#define GIF_CHRISTMAS_PATH "S:/cruzr_emotions/christmas.gif"   // 7-26 December; birthdays override

// Same directory as the paths above, without the LVGL drive letter — filesystem
// calls (SD./FFat./STORAGE->) never take one.
#define GIF_DIR_FS        "/cruzr_emotions"
// macroPad scripts (S3 only, see BOARD_HAS_USB_HID). Created on demand so the
// web file manager always has a destination, even on a virgin filesystem.
#define SCRIPTS_DIR_FS    "/scripts"

// ─── Forward declarations ─────────────────────────────────────────────────────
static void home_screen_init(void);
static void clock_face_show(lv_timer_t *t);
static void clock_tick_cb(lv_timer_t *t);
static void wifi_poll_cb(lv_timer_t *t);
static void show_gif_fullscreen(const char *path);
static void show_battery_screen(void);
static void show_status_screen(void);
static void overlay_close_event_cb(lv_event_t *e);
static lv_obj_t *make_overlay(lv_color_t bg_color);
static void show_alarm_warning(const char *msg);
static void lvgl_sd_fs_init(void);
static void show_carousel(void);
#if BOARD_HAS_QUICK_SETTINGS
// Set when a settings screen was opened from the BOOT long-press menu; holding
// to leave it then returns to that menu instead of to the home clock.
static bool modal_from_qs = false;   // CLOCK / TIMER / ALARM / WiFi editors
static bool usb_from_qs   = false;   // USB Options (USB carousel)
static void qs_menu_open();
static void qs_menu_open_async(void * /*unused*/) { qs_menu_open(); }
// AMOLED home faces (digital / analog) — see "HOME CLOCK FACES"
static void home_face_create();
static void home_face_apply(uint8_t face);
static uint8_t home_face_shown = 0;
#endif
static void save_config(void);
static void apply_wifi_state(void);
static void start_ap_mode(void);
static void start_web_server(void);
static void stop_web_server(void);
static void wifi_sta_begin(void);
static void wifi_radio_down(void);
static void wifi_timer_sync_to_mode(void);
static bool wifi_ntp_possible(void);
static const char *wifi_cfg_mode_name(void);
static void show_wifi_detail_popup(void);
static void buzzer_start_birthday(int sequences);
static void buzzer_start_christmas(int sequences);
static void generate_ap_pin(void);
static void ensure_dir(void);
#if BOARD_HAS_USB_HID
static void usb_persona_begin(void);
static void show_usb_carousel(void);
static void hid_jiggle_arm(void);
static void hid_jiggle_stop(void);
#if BOARD_HAS_JOYSTICK
static void hid_joy_mouse_update(void);   // joystick -> USB mouse movement (jiggler mode)
static void hid_joy_button(bool down);    // joystick button -> mouse left button / gamepad button
static void hid_jiggle_gesture_cb(lv_event_t *e);   // swipe left/right: mouse <-> joystick mode
#endif
#endif


// ─── Display ─────────────────────────────────────────────────────────────────
// ST7789 (JD9853) on the LCD boards, CO5300 on the AMOLED — see board_config.h.
Arduino_DataBus *bus = BOARD_NEW_LCD_BUS();
Arduino_GFX    *gfx = BOARD_NEW_LCD_DRIVER(bus);

// AMOLED-only drivers (PMIC, touch, audio, panel brightness). Must follow `gfx`;
// an empty file on every other board.
#include "board_amoled_drivers.h"

// ─── Round UI support ────────────────────────────────────────────────────────
// RUI(lcd, round): one layout value for the 320x172 LCD boards, another for
// the 466x466 round AMOLED. Used only in the screens that have a round layout
// (home, GIFs, analog clock, status, battery, shutdown, WiFi details, alarm
// warning); on the LCD boards every RUI() is exactly the old literal.
#if BOARD_ROUND_UI
  #define RUI(lcd, round) (round)
#else
  #define RUI(lcd, round) (lcd)
#endif

// Design-space mapping for screens converted from the 320x172 layout without
// redrawing them by hand: a coordinate written for the LCD screen maps to the
// round panel scaled by 1.35 about the centre. 1.35 keeps everything that sat
// inside the LCD frame's middle band inside the circle; only the frame's empty
// far corners (tap zones at most) fall off the glass.
//   RX/RY   absolute x / y           (lv_obj_set_pos, draw coordinates)
//   RS      a size or a CENTER-relative offset
//   RXR/RYB offsets for RIGHT_* / BOTTOM_* aligns
// All five are the identity on the LCD boards.
#if BOARD_ROUND_UI
  #define RS(v)  ((int)(v) * 27 / 20)
  #define RX(x)  (DISP_H_RES / 2 + RS((x) - UI_H_RES / 2))
  #define RY(y)  (DISP_V_RES / 2 + RS((y) - UI_V_RES / 2))
#else
  #define RS(v)  (v)
  #define RX(x)  (x)
  #define RY(y)  (y)
#endif
#define RXR(off) (RX(UI_H_RES + (off)) - DISP_H_RES)
#define RYB(off) (RY(UI_V_RES + (off)) - DISP_V_RES)

// Font steps that go with the 1.35 scale (round fonts are AMOLED-only files).
#define RF_DIGITS48 RUI(&lv_font_montserrat_48, &montserrat_64)   // digits + ':' only on round
#define RF_24       RUI(&lv_font_montserrat_24, &montserrat_32_ascii)   // ASCII only on round
#define RF_16       RUI(&lv_font_montserrat_16, &lv_font_montserrat_24)
#define RF_14       RUI(&lv_font_montserrat_14, &lv_font_montserrat_24)
#define RF_HINT     RUI(&lv_font_montserrat_14, &lv_font_montserrat_16)
#define RF_MONO14   RUI(&dejavu_mono_14, &dejavu_mono_24)
#define RF_MONOHINT RUI(&dejavu_mono_14, &dejavu_mono_16)

#if BOARD_ROUND_UI
// ─── Legacy stage ────────────────────────────────────────────────────────────
// Every screen without a round layout yet is built in absolute 320x172
// coordinates on whatever ui_parent() returns. On the round board that is
// redirected (below) to a 320x172 container centred on the panel, so those
// screens render exactly as on the LCD boards. The container sits on a black
// full-panel backdrop that is shown only while it has children, which hides
// the round home behind it and is moved to the front whenever a legacy screen
// opens. The round screens themselves use lv_screen_active(), the real screen.
//
// Taps on the black margin around the stage are forwarded to the topmost
// legacy screen as CLICKED / LONG_PRESSED, so "tap anywhere to close" and
// "long-press to go back" still work from anywhere on the glass.
static lv_obj_t *legacy_backdrop = nullptr;
static lv_obj_t *legacy_stage    = nullptr;

static void legacy_stage_sync(void * /*unused*/)
{
  if (legacy_stage && lv_obj_get_child_count(legacy_stage) == 0)
    lv_obj_set_hidden(legacy_backdrop, true);
}

static void legacy_stage_event_cb(lv_event_t *e)
{
  switch (lv_event_get_code(e)) {
    case LV_EVENT_CHILD_CREATED:
      lv_obj_set_hidden(legacy_backdrop, false);
      lv_obj_move_foreground(legacy_backdrop);
      break;
    case LV_EVENT_CHILD_CHANGED: {
      // A child moved in or out with lv_obj_set_parent() (the apps container
      // does, between its round carousel and its legacy games). Sent after
      // the move, so the count is already right.
      const bool any = lv_obj_get_child_count(legacy_stage) > 0;
      lv_obj_set_hidden(legacy_backdrop, !any);
      if (any) lv_obj_move_foreground(legacy_backdrop);
      break;
    }
    case LV_EVENT_CHILD_DELETED:
      // The count is only final once the delete has unwound.
      lv_async_call(legacy_stage_sync, nullptr);
      break;
    default: break;
  }
}

static void legacy_margin_event_cb(lv_event_t *e)
{
  const lv_event_code_t code = lv_event_get_code(e);
  if (code != LV_EVENT_CLICKED && code != LV_EVENT_LONG_PRESSED) return;
  if (lv_event_get_target_obj(e) != legacy_backdrop) return;   // a stage child, not the margin
  const uint32_t n = legacy_stage ? lv_obj_get_child_count(legacy_stage) : 0;
  if (n) lv_obj_send_event(lv_obj_get_child(legacy_stage, (int32_t)n - 1), code, nullptr);
}

static lv_obj_t *plain_container(lv_obj_t *parent)
{
  lv_obj_t *o = lv_obj_create(parent);
  lv_obj_set_style_bg_color(o, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(o, 0, 0);
  lv_obj_set_style_pad_all(o, 0, 0);
  lv_obj_set_style_radius(o, 0, 0);
  lv_obj_set_scrollable(o, false);
  return o;
}

static lv_obj_t *legacy_parent()
{
  if (!legacy_stage) {
    legacy_backdrop = plain_container(lv_screen_active());
    lv_obj_set_size(legacy_backdrop, DISP_H_RES, DISP_V_RES);
    lv_obj_set_pos(legacy_backdrop, 0, 0);
    lv_obj_set_hidden(legacy_backdrop, true);
    lv_obj_add_event_cb(legacy_backdrop, legacy_margin_event_cb, LV_EVENT_ALL, nullptr);

    legacy_stage = plain_container(legacy_backdrop);
    lv_obj_set_size(legacy_stage, UI_H_RES, UI_V_RES);
    lv_obj_set_pos(legacy_stage, BOARD_VIEW_X, BOARD_VIEW_Y);
    lv_obj_add_event_cb(legacy_stage, legacy_stage_event_cb, LV_EVENT_ALL, nullptr);
  }
  return legacy_stage;
}

#endif  // BOARD_ROUND_UI

// Parent for screens laid out in 320x172 coordinates: the active screen on the
// LCD boards, the centred legacy stage on the round one. (This used to be done
// by redefining LVGL's ui_parent(), a v8 name LVGL 9 only keeps as an alias.)
#if BOARD_ROUND_UI
  #define ui_parent() legacy_parent()
#else
  #define ui_parent() lv_screen_active()
#endif

// ─── LVGL display dimensions ─────────────────────────────────────────────────
// Set after gfx->begin(); used by the display driver and GIF size checks.
uint32_t  screenWidth;
uint32_t  screenHeight;

// ─── WiFi / NTP state ────────────────────────────────────────────────────────
bool wifiConnected = false;

// ── Extended WiFi / web-server state ─────────────────────────────────────────
// Runtime mode — what the radio is *actually* doing right now. This is not the
// same as cfg.wifi_mode (what the user asked for): a STA request can end up in
// WM_RETRY (waiting, radio off) or WM_AP (credential rescue) without the user
// setting changing. Every runtime decision reads wifiMode, never cfg.wifi_mode,
// so a config.ini edited over the web cannot desync the state machine.
enum WifiMode : uint8_t {
  WM_IDLE = 0,
  WM_CONNECTING,   // association in progress, radio on
  WM_STA,          // joined, IP acquired
  WM_AP,           // own hotspot up
  WM_RETRY,        // STA failed — radio OFF, waiting out the backoff
  WM_FAILED,       // STA given up permanently — radio OFF until reboot/mode change
  WM_OFF           // airplane mode — radio OFF by user request
};
static WifiMode  wifiMode         = WM_IDLE;
static uint32_t  wifi_sta_start   = 0;       // millis() when STA attempt began
static uint32_t  wifi_retry_at    = 0;       // millis() when the next attempt is due
static uint8_t   wifi_fail_count  = 0;       // consecutive failed STA attempts
static uint8_t   wifi_auth_fails  = 0;       // consecutive *credential* failures
static bool      webServerRunning = false;   // listener currently accepting
static bool      webRoutesRegistered = false;// routes registered once, ever
static WebServer web_server(80);             // HTTP server, port 80
bool timeSynced    = false;

// Last STA disconnect reason, written from the WiFi event task — read-only
// elsewhere. Lets us tell "wrong password" from "SSID not in range" and pick
// the right recovery, instead of hammering the radio forever either way.
static volatile uint8_t wifi_last_reason = 0;

// ── STA retry policy ─────────────────────────────────────────────────────────
// Worst case with a wrong password: 2 attempts × 15 s, then a single switch to
// AP rescue. Worst case with the SSID out of range: 15 s of radio, then the
// radio is powered down completely between attempts, backing off 30 s → 60 s →
// 2 min → 4 min → 8 min → capped at 10 min. Nothing spins, nothing polls.
#define WIFI_STA_TIMEOUT_MS   15000UL    // association window per attempt
#define WIFI_RETRY_BASE_MS    30000UL    // first backoff
#define WIFI_RETRY_MAX_MS    600000UL    // backoff ceiling (10 min)
#define WIFI_AUTHFAIL_LIMIT       2      // credential failures before AP rescue
// 1 = fall back to the AP hotspot when the password is rejected, so the web UI
// stays reachable to fix config.ini. 0 = go to WM_FAILED (radio off) instead.
#define WIFI_AUTHFAIL_TO_AP       1

// ── AP / web PIN — random 6-digit code generated once at boot ─────────────────
// Shown on the device via the long-press WiFi detail popup.
// Required by every mutating web route (POST /config, POST /reboot).
// Authorises the mutating web routes only (/config, /settime, /reboot).
// NOT a WiFi key — the AP hotspot is deliberately open.
static char ap_pin[7] = "000000";   // filled in setup() via generate_ap_pin()
// Actual AP SSID, resolved at AP start from the softAP MAC so several units
// stay tellable apart. Read back from the radio afterwards so the UI cannot
// drift from what is really being broadcast.
static char ap_ssid[32] = "ESP32-Clock";

// ─── UI handles ──────────────────────────────────────────────────────────────
lv_obj_t   *overlay_cont   = nullptr;
lv_obj_t   *home_hello_lbl = nullptr;  // "Hello!" splash label
lv_obj_t   *home_time_lbl  = nullptr;  // HH:mm clock label on home screen
lv_obj_t   *label_adc_raw  = nullptr;
lv_obj_t   *label_temps    = nullptr;   // Battery screen: CPU / IMU / PMIC temperatures
lv_obj_t   *label_voltage  = nullptr;
lv_timer_t *battery_timer  = nullptr;
lv_timer_t *clock_timer    = nullptr;
lv_timer_t *wifi_timer     = nullptr;
lv_obj_t   *home_bell_lbl  = nullptr;  // bell icon shown on home when alarm ON
lv_obj_t   *alarm_cont     = nullptr;  // alarm editor screen

bool sdCardAvailable  = false;   // literally: a card is mounted

// ── Storage backend ──────────────────────────────────────────────────────────
// GIFs and config.ini are reached through STORAGE, which points at whichever
// filesystem mounted at boot. Precedence is SD first, internal flash second,
// so inserting a card always wins and you can never be silently served a
// stale internal copy. Exactly ONE backend is live at a time, never both.
//
// The runtime log (/last_seen.txt) is deliberately NOT routed through STORAGE.
// It grows without bound, so it stays on the card only. Note the consequence:
// restore_time_from_log() reads that same file, so RTC recovery after power
// loss is unavailable when running from internal flash. Route the log through
// STORAGE too if you would rather have the clock restore than the size cap.
fs::FS *STORAGE           = nullptr;
bool    storageAvailable  = false;   // some filesystem is mounted
bool    storageIsInternal = false;   // true when that filesystem is FFat (LittleFS on the AMOLED)
// FFat is mounted. Not the same as storageIsInternal: when a card wins, FFat is
// mounted alongside it just long enough for provision_internal_flash() to mirror
// the card across, while STORAGE keeps pointing at the card. setup() unmounts it
// again straight afterwards, so past boot this is true only without a card.
bool    ffatMounted       = false;

// ── mDNS hostname ────────────────────────────────────────────────────────────
// A hostname is a DNS label, not free text: letters, digits and hyphens only,
// no dots or spaces, and it may not begin or end with a hyphen. A bad value
// would make mdns_hostname_set() fail and leave the device reachable only by
// IP — with the UI still cheerfully printing a .local address that resolves to
// nothing. So the value is normalised on the way in rather than trusted:
// uppercase is folded, invalid characters become hyphens, runs are collapsed,
// and anything left empty falls back to the default.
static void sanitize_hostname(char *dst, size_t dstlen, const char *src)
{
  size_t o = 0;
  bool   prev_hyphen = true;            // leading hyphens are dropped
  for (size_t i = 0; src[i] && o + 1 < dstlen; i++) {
    char c = src[i];
    if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
    if (ok) { dst[o++] = c; prev_hyphen = false; }
    else if (!prev_hyphen) { dst[o++] = '-'; prev_hyphen = true; }
  }
  while (o > 0 && dst[o - 1] == '-') o--;   // and trailing ones
  dst[o] = '\0';
  if (o == 0) snprintf(dst, dstlen, "esp32clock");
}

// "http://<hostname>.local", built from the live config so the UI can never
// advertise a name the device is not actually registered under. The static
// buffer is fine here: every caller consumes it immediately.
static const char *mdns_url()
{
  static char buf[48];
  snprintf(buf, sizeof(buf), "http://%s.local", cfg.wifi_hostname);
  return buf;
}

static inline const char *storage_label()
{
  return !storageAvailable  ? "none"
#if BOARD_HAS_LITTLEFS
       :  storageIsInternal ? "Internal flash (LittleFS)"
#else
       :  storageIsInternal ? "Internal flash (FFat)"
#endif
                            : "SD card";
}

// ── Storage capacity ─────────────────────────────────────────────────────────
// freeBytes() exists only on FFat. SD has no equivalent, so it is derived from
// totalBytes()/usedBytes(). Both are whole-filesystem figures, and neither is
// reachable through the fs::FS base class that STORAGE points at — hence the
// branch on storageIsInternal rather than a virtual call.
//
// uint64_t throughout because SD reports 64-bit sizes while FFat is size_t
// (32-bit here); mixing them truncates silently on a large card.
//
// LittleFS (AMOLED) has no freeBytes() either; it gets the SD treatment.
static uint64_t storage_total_bytes()
{
  if (!storageAvailable) return 0;
#if BOARD_HAS_LITTLEFS
  if (storageIsInternal) return (uint64_t)LittleFS.totalBytes();
#endif
  return storageIsInternal ? (uint64_t)FFat.totalBytes() : SD.totalBytes();
}

static uint64_t storage_free_bytes()
{
  if (!storageAvailable) return 0;
#if BOARD_HAS_LITTLEFS
  if (storageIsInternal) {
    size_t t = LittleFS.totalBytes(), u = LittleFS.usedBytes();
    return t > u ? (uint64_t)(t - u) : 0;
  }
#endif
  if (storageIsInternal) return (uint64_t)FFat.freeBytes();
  uint64_t t = SD.totalBytes(), u = SD.usedBytes();
  return t > u ? t - u : 0;
}

// Creates `path` on `fs` if it is not already there. Used at boot to make sure
// required top-level folders exist on whichever backend (SD or FFat) ended up
// live in STORAGE, so first-run devices don't silently fail to find them.
// `fs` is null when neither backend mounted; skip so boot reaches the
// "no storage mounted" degraded mode instead of panicking here.
static void ensure_dir(fs::FS *fs, const char *path)
{
  if (!fs) return;
  if (fs->exists(path)) return;
  if (fs->mkdir(path)) {
    Serial.printf("    Created %s on %s\n", path, storage_label());
  } else {
    Serial.printf("    WARNING: could not create %s on %s\n", path, storage_label());
  }
}

// ── Path validation — the file manager's only security boundary ──────────────
// Every web-supplied path is checked here before it reaches the filesystem.
// Rejecting ".." is what stops a crafted request reading or deleting outside
// the tree; rejecting control characters and quotes keeps the same string safe
// to interpolate into the Content-Disposition header and into HTML attributes.
static bool path_is_safe(const String &p)
{
  if (p.length() < 2 || p.length() > 96) return false;
  if (p[0] != '/')                       return false;
  if (p.indexOf("..")  >= 0)             return false;
  if (p.indexOf('\\')  >= 0)             return false;
  if (p.indexOf("//")  >= 0)             return false;
  if (p.indexOf('"')   >= 0)             return false;
  for (unsigned i = 0; i < p.length(); i++) {
    uint8_t c = (uint8_t)p[i];
    if (c < 0x20 || c == 0x7f) return false;
  }
  return true;
}

// Escape for HTML text and single-quoted attributes. Filenames come off the
// filesystem, not from path_is_safe(), so they are escaped rather than trusted.
static String html_escape(const String &s)
{
  String o;
  o.reserve(s.length() + 12);
  for (unsigned i = 0; i < s.length(); i++) {
    char c = s[i];
    if      (c == '&')  o += F("&amp;");
    else if (c == '<')  o += F("&lt;");
    else if (c == '>')  o += F("&gt;");
    else if (c == '"')  o += F("&quot;");
    else if (c == '\'') o += F("&#39;");
    else                o += c;
  }
  return o;
}
bool boot_from_sleep      = false;  // true when waking from deep sleep via BOOT btn
uint32_t boot_millis       = 0;     // millis() captured at start of setup()
bool     alarm_ntp_pending = false; // alarm held waiting for NTP sync after wake

lv_obj_t   *label_percent        = nullptr;  // battery % in title bar
lv_obj_t   *shutdown_popup       = nullptr;  // countdown confirmation card
lv_obj_t   *shutdown_cntdown_lbl = nullptr;  // "Deep sleep in N..." label
lv_timer_t *shutdown_timer       = nullptr;  // 1-second tick
int         shutdown_count       = 5;
bool        shutdown_poweroff    = false;    // countdown ends in a real PMIC power-off
bool        shutdown_hold        = false;    // ...and only while PWR stays held
lv_obj_t   *wifi_detail_popup    = nullptr;  // long-press popup in status screen

LV_FONT_DECLARE(montserrat_96);
#if BOARD_ROUND_UI
LV_FONT_DECLARE(montserrat_136);   // round home clock digits (AMOLED build only)
LV_FONT_DECLARE(montserrat_64);    // round settings-editor digits
LV_FONT_DECLARE(dejavu_mono_24);   // round mono text and page dots
LV_FONT_DECLARE(montserrat_32_ascii);   // round titles
#endif
LV_FONT_DECLARE(dejavu_mono_8);
LV_FONT_DECLARE(dejavu_mono_14);
LV_FONT_DECLARE(dejavu_mono_16);

// ─── Backlight PWM ───────────────────────────────────────────────────────────
#define BL_PWM_FREQ       5000
#define BL_PWM_RESOLUTION 8      // 0-255
#define IMU_ADDRESS       0x6B   // QMI8658

int  brightnessPercent = 50;     // boot brightness

// ─── IMU (QMI8658) — tilt-to-brightness ─────────────────────────────────────
QMI8658   imu;
calData   imuCalib  = {0};
AccelData accelData;
bool      imuReady  = false;

// ══════════════════════════════════════════════════════════════════════════════
//  KY-023 JOYSTICK — input driver for the tilt games on boards with no IMU
// ══════════════════════════════════════════════════════════════════════════════
//  Pins and the provenance of the choice live in board_config.h. This is the
//  whole driver: one LVGL timer samples the two ADC axes and debounces the
//  button, and the games read the result through joy_x() / joy_y() / the click
//  dispatch below. No game touches a raw ADC count.
//
//  Axis convention — deliberately the SCREEN's, not the IMU's:
//      joy_x() > 0  →  stick pushed right  →  object moves right
//      joy_y() > 0  →  stick pushed up     →  object moves up
//  The IMU's own sign convention is the opposite on both axes (accelY > 0
//  pushes left, accelX > 0 pushes down), which is why the game call sites below
//  branch on the source rather than trying to pun one set of floats into the
//  other. The *shape* of the value is shared, though: like the IMU path, ±1
//  means "as far as this input goes", so every existing span, smoothing factor
//  and edge tolerance carries over untouched.
//
//  Both accessors are already dead-zoned and edge-normalised:
//      inside the dead zone          → exactly 0
//      at/past the edge threshold    → exactly ±1
//      in between                    → proportional
//  So "direction control" is just the sign, and "position control" is the value
//  itself. There is no third reading of the stick anywhere in the sketch.
//
//  The C6 compiles none of this. joy_active() is a constant false there, so the
//  branches in the games fold away and no pin, timer or setting exists.
// ══════════════════════════════════════════════════════════════════════════════

#if BOARD_HAS_JOYSTICK

#define JOY_ADC_MAX        4095   // 12-bit, the ESP32 Arduino default
#define JOY_POLL_MS          20   // 50 Hz — well above every game's tick rate
#define JOY_CAL_SAMPLES      32   // averaged at init to learn the resting centre
#define JOY_SW_DEBOUNCE_MS   40

static bool     joy_enabled   = false;   // pins claimed and the poll timer live
static int      joy_cx_raw    = JOY_ADC_MAX / 2;   // measured resting centre, X
static int      joy_cy_raw    = JOY_ADC_MAX / 2;   // measured resting centre, Y
static float    joy_vx        = 0.0f;    // latest normalised deflection, +1 = right
static float    joy_vy        = 0.0f;    // latest normalised deflection, +1 = up
static lv_timer_t *joy_timer  = nullptr;

// Button debounce. `stable`/`last` start released because the pull-up holds the
// line high with nothing plugged in, so an absent module never fakes a press.
static bool     joy_sw_stable = true;
static bool     joy_sw_last   = true;
static uint32_t joy_sw_since  = 0;

// Carousel paging from the stick: a firm push left/right steps one item, and
// holding it keeps stepping, like a key auto-repeat. Hysteresis between the
// push and re-arm thresholds stops a stick resting near the threshold from
// chattering.
#define JOY_NAV_PUSH           0.6f   // |deflection| that counts as a push
#define JOY_NAV_REARM          0.3f   // must fall below this before the next push
#define JOY_NAV_REPEAT_DELAY_MS 450   // first repeat while held
#define JOY_NAV_REPEAT_MS       220   // subsequent repeats

// -1/+1 while a push is being held, 0 when re-armed. JOY_NAV_BLOCKED while the
// carousel isn't showing, so a stick still held over from a game (steering the
// paddle into the wall as it ended) cannot page the carousel it returns to —
// it has to come back to centre first.
#define JOY_NAV_BLOCKED 2
static int      joy_nav_dir   = JOY_NAV_BLOCKED;
static uint32_t joy_nav_next  = 0;
static bool     joy_nav_up_armed = false;   // push-up "back" on a game's mode carousel

// Defined far below, next to the games and carousel they drive. Declared here
// so the poll callback can reach them without the Arduino prototype injector
// having to guess.
static void joy_click_dispatch(void);
static void joy_nav_update(uint32_t now);

static inline bool joy_active() { return joy_enabled; }

// Raw ADC count → signed deflection with the dead zone removed and the edge
// threshold mapped to ±1.
//
// Each half-travel is scaled against its own span rather than a shared one:
// a KY-023's centre rarely lands on mid-scale, and a single span would leave
// one direction unable to reach its edge while the other saturated early.
static float joy_norm(int raw, int centre)
{
  const float span = (raw >= centre) ? (float)(JOY_ADC_MAX - centre) : (float)centre;
  if (span < 1.0f) return 0.0f;

  const float d = (float)(raw - centre) / span;      // -1 .. +1
  const float a = fabsf(d);

  const float dead = (float)cfg.joy_dead_percent / 100.0f;
  if (a <= dead) return 0.0f;

  // The proportional band, from the edge of the dead zone out to the edge
  // threshold. load_config() clamps dead to <= 49% and edge to >= 51%, so the
  // two can never meet and this is always positive; the test exists only so a
  // cfg that somehow arrived unparsed cannot divide by zero. Nothing here
  // second-guesses the configured edge — at edge_percent the stick reads as
  // fully deflected, whatever the pair of values happens to be.
  const float band = (float)cfg.joy_edge_percent / 100.0f - dead;

  // A band that degenerate has nothing to be proportional about, so everything
  // outside the dead zone is simply full deflection.
  if (band <= 0.0f) return (d < 0.0f) ? -1.0f : 1.0f;

  float n = (a - dead) / band;
  if (n > 1.0f) n = 1.0f;
  return (d < 0.0f) ? -n : n;
}

static void joy_poll_cb(lv_timer_t * /*t*/)
{
  if (!joy_enabled) return;

  float vx = joy_norm(analogRead(JOY_PIN_SCREEN_X), joy_cx_raw);
  float vy = joy_norm(analogRead(JOY_PIN_SCREEN_Y), joy_cy_raw);
  joy_vx = cfg.joy_invert_x ? -vx : vx;
  joy_vy = cfg.joy_invert_y ? -vy : vy;

#if BOARD_HAS_USB_HID
  // Jiggler mode: the stick drives the host's mouse pointer. A no-op unless
  // the jiggler overlay is open and cfg.joy_mouse is on.
  hid_joy_mouse_update();
#endif

  // SW is active-low through the internal pull-up.
  const bool released = (digitalRead(JOY_SW) != LOW);
  const uint32_t now  = millis();
  if (released != joy_sw_last) {
    joy_sw_last  = released;
    joy_sw_since = now;
  } else if (released != joy_sw_stable && (now - joy_sw_since) >= JOY_SW_DEBOUNCE_MS) {
    joy_sw_stable = released;
#if BOARD_HAS_USB_HID
    // Mirror the physical button onto the mouse's left button, press AND
    // release, so a held button drags. No-op outside jiggler mode.
    hid_joy_button(!released);
#endif
    if (!released) joy_click_dispatch();   // act on the press, not the release
  }

  joy_nav_update(now);
}

// Deflection, ready to use. Zero whenever the joystick is not the live input,
// so a caller that forgot to check joy_active() reads "centred" rather than a
// stale value from the last time the feature was on.
static inline float joy_x() { return joy_enabled ? joy_vx : 0.0f; }
static inline float joy_y() { return joy_enabled ? joy_vy : 0.0f; }

static void joy_stop()
{
  if (joy_timer) { lv_timer_delete(joy_timer); joy_timer = nullptr; }
  if (joy_enabled) {
#if BOARD_HAS_USB_HID
    hid_joy_button(false);          // never leave the mouse button held down
#endif
    // Hand the pins back high-impedance. Nothing else on this board wants them,
    // but leaving a pull-up asserted on a header pin the user has just been told
    // is free would be a trap.
    pinMode(JOY_SW, INPUT);
    joy_enabled = false;
  }
  joy_vx = joy_vy = 0.0f;
  joy_sw_stable = joy_sw_last = true;
  joy_nav_dir   = JOY_NAV_BLOCKED;
  joy_nav_up_armed = false;
}

static void joy_start()
{
  if (joy_enabled) return;

  pinMode(JOY_SW, INPUT_PULLUP);
  // Full-scale attenuation: the KY-023 swings the whole 0-3V3 rail, and the
  // default 11dB range is the only one that reaches the top of it.
  analogSetPinAttenuation(JOY_PIN_SCREEN_X, ADC_11db);
  analogSetPinAttenuation(JOY_PIN_SCREEN_Y, ADC_11db);

  // Learn the resting centre rather than assume mid-scale. A KY-023's
  // potentiometers are ±10% parts and its centre detent is mechanical, so the
  // idle reading is routinely a couple of hundred counts off 2048 — enough to
  // make one direction permanently live with any sane dead zone.
  long sx = 0, sy = 0;
  for (int i = 0; i < JOY_CAL_SAMPLES; i++) {
    sx += analogRead(JOY_PIN_SCREEN_X);
    sy += analogRead(JOY_PIN_SCREEN_Y);
  }
  joy_cx_raw = (int)(sx / JOY_CAL_SAMPLES);
  joy_cy_raw = (int)(sy / JOY_CAL_SAMPLES);

  joy_vx = joy_vy = 0.0f;
  joy_sw_stable = joy_sw_last = (digitalRead(JOY_SW) != LOW);
  joy_sw_since  = millis();
  joy_enabled   = true;

  joy_timer = lv_timer_create(joy_poll_cb, JOY_POLL_MS, nullptr);
  Serial.printf("[JOY] KY-023 enabled — VRy=GPIO%d VRx=GPIO%d SW=GPIO%d, "
                "centre %d/%d, dead %d%% edge %d%%\n",
                JOY_VRY, JOY_VRX, JOY_SW, joy_cx_raw, joy_cy_raw,
                cfg.joy_dead_percent, cfg.joy_edge_percent);
}

// Single place that turns cfg.joy_extra_games into hardware state. Called once
// at boot and again whenever the setting is toggled, so the switch takes effect
// without a reboot — unlike the USB persona, nothing here is latched by an
// enumerated descriptor.
static void joy_apply_setting()
{
  if (cfg.joy_extra_games) joy_start();
  else                     joy_stop();
}

#else   // !BOARD_HAS_JOYSTICK — IMU board: the feature does not exist

static inline bool  joy_active() { return false; }
static inline float joy_x()      { return 0.0f; }
static inline float joy_y()      { return 0.0f; }

#endif  // BOARD_HAS_JOYSTICK

// ─── Brightness + tilt timer handles — valid only while Status screen is open ─
lv_obj_t   *label_brightness = nullptr;
lv_timer_t *tilt_timer         = nullptr;
// Set when a left/right swipe has just adjusted the brightness. LVGL still
// delivers LV_EVENT_CLICKED on release after a gesture (the overlay is not
// scrollable, so nothing suppresses the click), which would close the status
// screen mid-adjust. overlay_close_event_cb() consumes this flag instead.
bool        swipe_consumed_tap = false;

// True when the current press turned into a swipe. LVGL still sends CLICKED
// after a gesture, and LONG_PRESSED during a slow one (see SWIPE INPUT at
// ToneQuest), so tap and hold handlers that sit under a swipe check this
// first. gesture_dir is cleared on every new press. Scrolling is different:
// LVGL already sends neither event once an object scrolls.
static inline bool touch_was_swipe()
{
  lv_indev_t *i = lv_indev_active();
  return i && lv_indev_get_gesture_dir(i) != LV_DIR_NONE;
}
bool        emotion_tilt_active = false;   // true while UL smile GIF is open
const char *emotion_current_gif = nullptr; // tracks which GIF is showing
lv_timer_t *buzzer_timer      = nullptr;  // alarm beep pattern timer
bool        buzzer_active     = false;
lv_timer_t *sched_close_timer = nullptr;  // auto-close timer for scheduled GIF
lv_timer_t *aclock_timer      = nullptr;  // per-second redraw check for the analog clock overlay

// ─── Carousel / modal settings ────────────────────────────────────────────────
lv_obj_t   *modal_cont   = nullptr;  // carousel / editor full-screen modal
lv_obj_t   *apps_cont    = nullptr;  // apps menu container
static int  carousel_idx = 0;        // 0=Clock 1=Timer 2=Alarm 3=WiFi

// ─── Countdown timer ─────────────────────────────────────────────────────────
lv_timer_t *countdown_timer = nullptr;
int         countdown_sec   = 0;
bool        timer_running   = false;
lv_obj_t   *home_timer_lbl  = nullptr;  // small label bottom-left when running



// ══════════════════════════════════════════════════════════════════════════════
//  STORAGE ↔ LVGL FILESYSTEM BRIDGE  (drive letter "S")
//  Registers 6 callbacks (open/close/read/write/seek/tell) so that LVGL
//  widgets (lv_gif, lv_img, lv_font_load) can open files transparently.
//  This is the single chokepoint for every GIF path: swapping STORAGE swaps
//  the backing filesystem for all of them at once. The drive letter stays
//  "S" whichever backend is live, so no GIF_*_PATH macro ever changes.
// ══════════════════════════════════════════════════════════════════════════════
struct LvSdFile { File f; };

// LVGL paths carry the drive letter ("S:/dir/file.gif"); STORAGE does not.
// Strip it so a path can be probed with STORAGE->exists() before handing it
// to a widget, since lv_gif_set_src() fails silently on a missing file and
// leaves nothing but an empty overlay on screen.
static inline const char *storage_path(const char *lv_path)
{
  return (lv_path && lv_path[0] && lv_path[1] == ':') ? lv_path + 2 : lv_path;
}

static void *lvgl_sd_open(lv_fs_drv_t * /*drv*/, const char *path, lv_fs_mode_t mode)
{
  const char *sdMode = (mode == LV_FS_MODE_WR) ? FILE_WRITE : FILE_READ;
  if (!STORAGE) return nullptr;
  LvSdFile *fp = new LvSdFile();
  fp->f = STORAGE->open(path, sdMode);
  if (!fp->f) { delete fp; return nullptr; }
  return (void *)fp;
}

static lv_fs_res_t lvgl_sd_close(lv_fs_drv_t * /*drv*/, void *file_p)
{
  LvSdFile *fp = (LvSdFile *)file_p;
  fp->f.close(); delete fp;
  return LV_FS_RES_OK;
}

static lv_fs_res_t lvgl_sd_read(lv_fs_drv_t * /*drv*/, void *file_p,
                                  void *buf, uint32_t btr, uint32_t *br)
{
  *br = ((LvSdFile *)file_p)->f.read((uint8_t *)buf, btr);
  return LV_FS_RES_OK;
}

static lv_fs_res_t lvgl_sd_write(lv_fs_drv_t * /*drv*/, void *file_p,
                                   const void *buf, uint32_t btw, uint32_t *bw)
{
  *bw = ((LvSdFile *)file_p)->f.write((const uint8_t *)buf, btw);
  return LV_FS_RES_OK;
}

static lv_fs_res_t lvgl_sd_seek(lv_fs_drv_t * /*drv*/, void *file_p,
                                  uint32_t pos, lv_fs_whence_t whence)
{
  LvSdFile *fp = (LvSdFile *)file_p;
  uint32_t target;
  switch (whence) {
    case LV_FS_SEEK_CUR: target = fp->f.position() + pos; break;
    case LV_FS_SEEK_END: target = fp->f.size()     + pos; break;
    default:             target = pos;                     break;
  }
  fp->f.seek(target);
  return LV_FS_RES_OK;
}

static lv_fs_res_t lvgl_sd_tell(lv_fs_drv_t * /*drv*/, void *file_p, uint32_t *pos)
{
  *pos = ((LvSdFile *)file_p)->f.position();
  return LV_FS_RES_OK;
}

static void lvgl_sd_fs_init(void)
{
  static lv_fs_drv_t drv;
  lv_fs_drv_init(&drv);
  drv.letter   = 'S';
  drv.open_cb  = lvgl_sd_open;
  drv.close_cb = lvgl_sd_close;
  drv.read_cb  = lvgl_sd_read;
  drv.write_cb = lvgl_sd_write;
  drv.seek_cb  = lvgl_sd_seek;
  drv.tell_cb  = lvgl_sd_tell;
  lv_fs_drv_register(&drv);
}


// ══════════════════════════════════════════════════════════════════════════════
//  BUZZER  —  passive buzzer on BUZZER_PIN via PWM
//  Plays a repeating "beep-beep-beep … pause" pattern using an LVGL timer.
//  Stopped by touching the screen (overlay_close_event_cb) or explicitly.
// ══════════════════════════════════════════════════════════════════════════════

// ══════════════════════════════════════════════════════════════════════════════
//  BUZZER — unified pattern for alarm and timer
//  One sequence = 4 × (200ms ON + 100ms OFF) + 1000ms pause
//  cfg.alarm_beep_sequences / cfg.timer_beep_sequences controls auto-stop.
//  0 = repeat until buzzer_stop() is called (touch to dismiss).
// ══════════════════════════════════════════════════════════════════════════════

static int  buzzer_seq_total  = 0;   // 0 = infinite
static int  buzzer_seq_done   = 0;
static int  buzzer_step       = 0;
static bool buzzer_fade_after = false; // fade overlay when beeping finishes

// 9 steps: 4 × (on200 + off100) + pause1000
static const struct { bool on; uint32_t ms; } BUZZ_STEPS[9] = {
  {true,200},{false,100},{true,200},{false,100},
  {true,200},{false,100},{true,200},{false,100},
  {false,1000}
};

static void overlay_fade_and_close()
{
  if (!overlay_cont) return;
  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, overlay_cont);
  lv_anim_set_exec_cb(&a, [](void *obj, int32_t v) {
    if (obj) lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
  });
  lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
  lv_anim_set_duration(&a, 800);
  lv_anim_set_completed_cb(&a, [](lv_anim_t * /*a*/) {
    if (overlay_cont) {
      if (tilt_timer) { lv_timer_delete(tilt_timer); tilt_timer = nullptr; }
      label_brightness = nullptr;
      lv_obj_delete(overlay_cont);
      overlay_cont = nullptr;
      Serial.println("[ANIM] Alarm GIF closed (fade after beeping)");
    }
  });
  lv_anim_start(&a);
}

static void buzzer_stop()
{
  if (!buzzer_active) return;
  if (buzzer_timer) { lv_timer_delete(buzzer_timer); buzzer_timer = nullptr; }
  BOARD_BUZZER_WRITE(0);
  buzzer_active   = false;
  buzzer_step     = 0;
  buzzer_seq_done = 0;
  Serial.println("[BUZZ] Stopped");
  if (buzzer_fade_after) {
    buzzer_fade_after = false;
    overlay_fade_and_close();  // fade out alarm animation
  }
}

static void buzzer_tick_cb(lv_timer_t *t)
{
  BOARD_BUZZER_WRITE(BUZZ_STEPS[buzzer_step].on ? 128 : 0);
  lv_timer_set_period(t, BUZZ_STEPS[buzzer_step].ms);
  buzzer_step++;
  if (buzzer_step >= 9) {
    buzzer_step = 0;
    buzzer_seq_done++;
    if (buzzer_seq_total > 0 && buzzer_seq_done >= buzzer_seq_total)
      buzzer_stop();
  }
}

static void buzzer_start(int sequences)
{
  if (buzzer_active) buzzer_stop();
  buzzer_seq_total = sequences;
  buzzer_seq_done  = 0;
  buzzer_step      = 0;
  BOARD_BUZZER_FREQ(2000);  // ensure 2kHz alarm freq
  buzzer_active = true;
  buzzer_timer  = lv_timer_create(buzzer_tick_cb, 200, nullptr);
  Serial.printf("[BUZZ] Started (%d sequences)\n", sequences);
}

static void buzzer_start_alarm()
{
  BOARD_DISPLAY_WAKE();   // PWR-button "display off" must not hide a ringing alarm
  buzzer_fade_after = (cfg.alarm_beep_sequences > 0); // only when finite
  if (is_birthday_today()) {
    buzzer_start_birthday(cfg.alarm_beep_sequences);
  } else if (is_christmas_season()) {
    buzzer_start_christmas(cfg.alarm_beep_sequences);
  } else {
    buzzer_start(cfg.alarm_beep_sequences);
  }
}

// This will keep the animation on screen after the alarm is done
// static void buzzer_start_timer() { buzzer_start(cfg.timer_beep_sequences); }

// This fades the animation after the alarm is done
static void buzzer_start_timer()
{
  BOARD_DISPLAY_WAKE();
  buzzer_fade_after = (cfg.timer_beep_sequences > 0);
  if (is_birthday_today()) {
    buzzer_start_birthday(cfg.timer_beep_sequences);
  } else if (is_christmas_season()) {
    buzzer_start_christmas(cfg.timer_beep_sequences);
  } else {
    buzzer_start(cfg.timer_beep_sequences);
  }
}

// ══════════════════════════════════════════════════════════════════════════════
//  BACKLIGHT PWM
// ══════════════════════════════════════════════════════════════════════════════
void backlight_init()
{
  // Apply boot brightness (50%)
  uint8_t pwm = (255 * brightnessPercent) / 100;
  BOARD_BACKLIGHT_INIT(pwm);   // LEDC backlight on the LCDs, CO5300 0x51 on the AMOLED
  Serial.printf("[BL] Backlight init at %d%% (PWM=%d)\n", brightnessPercent, pwm);
}

// Status-screen brightness row. Both the initial draw and every later update go
// through here so the two cannot drift apart — they previously did, and the
// "(tilt to adjust)" hint disappeared the moment the value first changed.
// Tilt is only advertised when an IMU actually answered at boot; swipe works on
// every board.
static void brightness_label_refresh(int percent)
{
  if (!label_brightness) return;
  lv_label_set_text_fmt(label_brightness,
                        LV_SYMBOL_IMAGE "  Brightness: %d%%  (%s)",
                        percent, imuReady ? "tilt or swipe" : "swipe to adjust");
}

// Set while a screen drives the panel brightness itself (the AMOLED
// flashlight). The level is still recorded — the evening dimming schedule,
// say — but not applied until the screen hands back with set_brightness().
static bool brightness_override = false;

void set_brightness(int percent)
{
  if (percent < 1)   percent = 1;
  if (percent > 100) percent = 100;
  brightnessPercent = percent;
  uint8_t pwm = (255 * percent) / 100;
  if (!brightness_override) BOARD_SET_BACKLIGHT(pwm);
  Serial.printf("[BL] Brightness %d%% (PWM=%d)\n", percent, pwm);
  // Update label if status screen is open
  brightness_label_refresh(percent);
}

// ══════════════════════════════════════════════════════════════════════════════
//  BIRTHDAY DETECTION
//  Returns true if today's day+month matches any entry in cfg.birthday_dates.
//  Comparison is day/month only; the year stored in the file is reference only.
// ══════════════════════════════════════════════════════════════════════════════
static bool is_birthday_today()
{
  if (cfg.birthday_count == 0) return false;
  time_t now = time(nullptr);
  if (now < 1735689600UL) return false; // RTC not yet valid
  struct tm t;
  localtime_r(&now, &t);
  int today_day = t.tm_mday;
  int today_mon = t.tm_mon + 1; // 1-based
  for (int i = 0; i < cfg.birthday_count; i++) {
    int d = 0, m = 0;
    // Parse DD-MM-YYYY — ignore the year
    if (sscanf(cfg.birthday_dates[i], "%d-%d-%*d", &d, &m) == 2) {
      if (d == today_day && m == today_mon) {
        Serial.printf("[BDAY] Birthday match on entry %d (%s)\n", i, cfg.birthday_dates[i]);
        return true;
      }
    }
  }
  return false;
}

// ══════════════════════════════════════════════════════════════════════════════
//  CHRISTMAS SEASON
//  True from 7 December to 26 December inclusive (local time), unless
//  [christmas] enabled = false. From 27 December until 6 December the regular
//  alarm/timer GIF and beeps are used again.
//  Birthdays always win over it — every caller checks is_birthday_today() first.
// ══════════════════════════════════════════════════════════════════════════════
#define XMAS_FIRST_DAY  7    // 7 December
#define XMAS_LAST_DAY   26   // 26 December (inclusive)

static bool is_christmas_season()
{
  if (!cfg.christmas_enabled) return false;   // [christmas] enabled = false
  time_t now = time(nullptr);
  if (now < 1735689600UL) return false; // RTC not yet valid
  struct tm t;
  localtime_r(&now, &t);
  return (t.tm_mon == 11 &&             // tm_mon is 0-based: 11 = December
          t.tm_mday >= XMAS_FIRST_DAY && t.tm_mday <= XMAS_LAST_DAY);
}

// Seasonal GIF if it is actually on the storage, otherwise the normal one.
// lv_gif_set_src() fails silently on a missing file and leaves a blank overlay,
// so a card without christmas.gif must fall back rather than show nothing.
static const char *gif_or_fallback(const char *preferred, const char *fallback)
{
  if (STORAGE && STORAGE->exists(storage_path(preferred))) return preferred;
  Serial.printf("[GIF] %s not found — falling back to %s\n", preferred, fallback);
  return fallback;
}

// Returns the correct alarm/timer GIF path.
// Priority: birthday  >  Christmas (7-26 December)  >  normal animation.
static const char *alarm_gif_path() {
  if (is_birthday_today())    return GIF_BIRTHDAY_PATH;
  if (is_christmas_season())  return gif_or_fallback(GIF_CHRISTMAS_PATH, GIF_ALARM_PATH);
  return GIF_ALARM_PATH;
}
static const char *timer_gif_path() {
  if (is_birthday_today())    return GIF_BIRTHDAY_PATH;
  if (is_christmas_season())  return gif_or_fallback(GIF_CHRISTMAS_PATH, GIF_TIMER_PATH);
  return GIF_TIMER_PATH;
}

// ══════════════════════════════════════════════════════════════════════════════
//  CONFIG.INI PARSER
//  Reads /config.ini from SD card. Syntax:
//    [section]
//    key = value   (whitespace around = is stripped)
//    # comment     (lines starting with # or ; are ignored)
// ══════════════════════════════════════════════════════════════════════════════

// Trim leading and trailing whitespace in-place, return pointer to first char
static char *ini_trim(char *s)
{
  while (*s == ' ' || *s == '\t') s++;
  char *end = s + strlen(s) - 1;
  while (end > s && (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n'))
    *end-- = '\0';
  return s;
}

// ── Default config.ini ───────────────────────────────────────────────────────
// Written verbatim on first boot when the active storage has no config.ini.
// Every value below matches the AppConfig struct defaults exactly, so a device
// behaves identically whether or not the file exists. That includes [wifi]
// mode = ap: with no config there are no real credentials either, so the
// device should come up reachable rather than chase a placeholder SSID.
//
// Keys and sections here are exactly those load_config() accepts; adding a key
// the parser does not know is harmless but silently ignored.
static const char DEFAULT_CONFIG_INI[] PROGMEM =
R"INI(# ============================================================
#  ESP32 Animated Clock — configuration
#  Edit here or through the web UI, then reboot for [wifi] changes.
#  Lines starting with # are comments and are preserved on save.
# ============================================================

[clock]
# NTP is only used in wifi mode. tz is a POSIX string: set once, DST forever.
ntp_server = pool.ntp.org
tz = CET-1CEST,M3.5.0,M10.5.0/3

[wifi]
# mode: wifi = join the network below | ap = own hotspot | off = radio down
mode = ap
ssid = myhomewifi
password = changeme
# Reached at http://<hostname>.local in wifi mode. Must be unique on your
# network — give a second clock its own name, e.g. esp32clock2.
hostname = esp32clock

[alarm]
enabled = false
time = 07:00
# beep_sequences: 0 = keep beeping until touched
beep_sequences = 5

[timer]
# duration is HH:MM
duration = 00:00
beep_sequences = 3

[animation]
# Play an emotion GIF on the hour. duration is seconds (3-60).
schedule = true
duration = 10

[menu]
sounds = true
)INI"
#if BOARD_HAS_JOYSTICK
R"INI(
[joystick]
# External KY-023 on the expansion header — this board has no IMU, so it is the
# only way to steer Tennis Letters, Letters Rain, Snake Letters, Fighter Jet and
# ToneQuest.
# Wiring: SW=GPIO8 (P1.20), VRy=GPIO9 (P1.18), VRx=GPIO10 (P1.16),
#         power from 3V3 (P1.6) and GND (P1.3) — never from 5V.
# extra_games: false hides those games and claims no pins at all.
extra_games = false
# Percent of full deflection. Below dead_zone_percent the stick reads as
# centred; at edge_percent it reads as fully deflected.
dead_zone_percent = 18
edge_percent = 90
# Paddle games only (Tennis Letters, Letters Rain):
#   direction = push and the paddle slides that way at its configured speed
#   position  = deflection maps onto the paddle's travel and it holds there
paddle_mode = direction
# Set either to true if the module is mounted rotated and an axis reads backwards
invert_x = false
invert_y = false
# Jiggler mode (USB mouse): the stick moves the host's pointer and the stick
# button is the left click (hold it to drag). Needs extra_games = true, since
# that is what powers the stick. false = the stick does nothing in jiggler mode.
mouse = true
# Pixels per 20 ms at full deflection (1-40). Light pushes move far less.
mouse_speed = 8
)INI"
#endif
R"INI(
[birthdays]
# Up to 8 entries, DD-MM-YYYY, comma separated. Only day and month are matched.
dates = 01-01-1970,06-08-2017

[christmas]
# true = from 7 to 26 December the alarm and timer show christmas.gif and play
# Christmas tunes, starting with Jingle Bells (birthdays still take priority).
# false = never, for households that do not celebrate Christmas.
enabled = true

[tennis]
high_score = 0
paddle_size = 6
ball_speed_ms = 500
ball_speed_min_ms = 200
ball_speed_change_ms = 10
paddle_speed_ms = 250
paddle_speed_min_ms = 100
paddle_speed_change_ms = 5

[letter_rain]
last_score = 0
paddle_size = 6
max_entities = 5
fall_speed_ms = 850
fall_speed_min_ms = 600
fall_speed_change_ms = 10
paddle_speed_ms = 150
paddle_speed_min_ms = 50
paddle_speed_change_ms = 5
# Words mode: catch each word's letters in order. Lowercase a-z, played in
# order and looped. Up to 24 words of up to 15 letters.
words_high_score = 0
words = ["box", "cat", "dog", "cactus", "rainbow"]

[snake]
high_score = 0
snake_size = 3
snake_speed_ms = 600
snake_speed_min_ms = 200
snake_speed_change_ms = 5
vertical_walls = true
horizontal_walls = false
distractions = 3
next_level_score = 10
# Words mode: fill in the missing letter. Lowercase a-z, played in order and
# looped. Up to 24 words of up to 15 letters.
words_high_score = 0
words = ["box", "cat", "dog", "cactus", "rainbow"]

[fighterjet]
# high_score = most rounds survived. Enemies in round n = start_enemies +
# n * enemies_per_round, capped at max_enemies (1-12).
high_score = 0
start_enemies = 2
enemies_per_round = 1
max_enemies = 12
player_health = 100
# Difficulty. enemy_health = hits to destroy one enemy (the guns land 20 per
# second). Enemies only shoot inside enemy_fire_distance, and land one hit every
# enemy_fire_interval frames (20 frames = 1 second). aim_assist_percent widens
# your hit window: 100 = the Flipper original, 200 = twice as forgiving.
enemy_health = 30
enemy_fire_distance = 20
enemy_fire_interval = 4
aim_assist_percent = 200
# Cruise speed: 100 = the Flipper original. Slower is much easier to aim — at the
# original speed you shoot past the enemies before the guns can finish them.
speed_percent = 50
# Healing Force Shield (tap the left or right quarter of the screen, or click the
# joystick): a bubble for shield_seconds that heals shield_heal_percent of max
# health per second AND absorbs shield_damage_reduction_percent of the damage
# the enemies land (50 = half). While it is up the jet cannot fire and flies at
# 25% speed. shield_cooldown_seconds is the wait before it can be raised again;
# 0 = none.
shield_seconds = 5
shield_heal_percent = 10
shield_damage_reduction_percent = 50
shield_cooldown_seconds = 0
# ESP32-C6 (IMU) only. Percent of 1 g: tilt past turn_tilt_percent for a slow
# turn, past fast_turn_tilt_percent for a fast one, and forward past
# fire_tilt_percent to fire. Set invert_turn = true if left and right feel
# swapped on your unit. (The S3 uses the joystick: push forward to fire, pull
# back to brake, push the stick most of the way over for the fast turn, and click
# for the shield.)
turn_tilt_percent = 25
fast_turn_tilt_percent = 50
fire_tilt_percent = 20
invert_turn = false

[math]
# "Math. Right?" -- is the sum on screen right or wrong? Swipe (or tilt, or push
# the joystick) right if it is right, left if it is wrong. seconds is the time
# allowed for each exercise; one mistake or one timeout ends the game.
# Easy: + and - with results below easy_max. Hard: + and - with results below
# hard_add_max, plus x and / from the times tables up to table_max (2-12).
# tilt_percent = sideways tilt (percent of 1 g) that answers; set invert_tilt =
# true if right and left feel swapped on your unit.
high_score = 0
hard_high_score = 0
seconds = 30
easy_max = 20
hard_add_max = 20
table_max = 10
tilt_percent = 35
invert_tilt = false

[tonequest]
high_score = 0
start_moves = 4
flash_ms = 420
gap_ms = 220
tilt_percent = 55
)INI";

// ── Create config.ini when the active storage has none ───────────────────────
// A blank SD card used to mean "user forgot the file", and save_config() would
// eventually produce one. On a freshly formatted FFat partition that is simply
// the normal first-boot state, and save_config() only rewrites the sections it
// manages -- [clock], [animation] and [birthdays] would never appear. So write
// the full template up front instead, before load_config() reads it.
//
// Returns true only when a file was actually created.
// FAT cannot atomically replace an existing file, so save_config() and the web
// editor both remove config.ini and then rename config.tmp over it. Lose power
// between those two calls and the device comes up with no config.ini at all and
// an orphan config.tmp holding the real settings — which bootstrap_config()
// would then paper over with defaults, silently discarding WiFi credentials.
// On internal flash there is no card to restore from, so recover it here.
//
// Must run BEFORE bootstrap_config(). If both files exist the swap completed
// and the temp is simply stale, so it is cleaned up rather than promoted.
static void recover_interrupted_config()
{
  if (!storageAvailable || !STORAGE)    return;
  if (!STORAGE->exists("/config.tmp"))  return;

  if (STORAGE->exists("/config.ini")) {
    STORAGE->remove("/config.tmp");
    Serial.println("[CFG] removed a stale config.tmp left by an earlier save");
    return;
  }

  if (STORAGE->rename("/config.tmp", "/config.ini"))
    Serial.println("[CFG] recovered config.ini from an interrupted save");
  else
    Serial.println("[CFG] found config.tmp but could not rename it into place");
}

static bool bootstrap_config()
{
  if (!storageAvailable || !STORAGE)      return false;
  if (STORAGE->exists("/config.ini"))     return false;

  File f = STORAGE->open("/config.ini", FILE_WRITE);
  if (!f) {
    Serial.printf("[CFG] bootstrap: cannot create config.ini on %s\n", storage_label());
    return false;
  }
  // PROGMEM on ESP32 is ordinary flash-mapped rodata, so this reads directly.
  const size_t len = strlen(DEFAULT_CONFIG_INI);
  const size_t written = f.write((const uint8_t *)DEFAULT_CONFIG_INI, len);
  f.close();

  if (written != len) {
    Serial.printf("[CFG] bootstrap: short write (%u/%u bytes)\n",
                  (unsigned)written, (unsigned)len);
    return false;
  }
  Serial.printf("[CFG] No config.ini on %s — wrote defaults (%u bytes).\n",
                storage_label(), (unsigned)len);
  return true;
}

#if BOARD_HAS_INTERNAL_FS
// ══════════════════════════════════════════════════════════════════════════════
//  INTERNAL-FLASH PROVISIONING
//  Mirrors the card's animations and config.ini onto the on-chip FAT partition,
//  so the board keeps working once the card is removed: insert a card once, run
//  cardless afterwards.
//
//  Runs with BOTH filesystems mounted — which is why the mount block begins FFat
//  even when a card wins. STORAGE still points at the card throughout; every
//  write here goes through FFat explicitly, never through STORAGE, so the copy
//  direction can never be ambiguous.
//
//  While a card is inserted it is the master copy. A GIF is skipped when name and
//  size already match, which makes this idempotent and near-free on every later
//  boot, and re-copies only what actually changed. config.ini is compared byte
//  for byte instead: a text edit easily preserves the byte count, and the file is
//  small enough that reading both copies costs less than rewriting one.
// ══════════════════════════════════════════════════════════════════════════════

// True when the card and internal flash hold byte-identical copies of `path`.
static bool provision_same_content(const char *path)
{
  File a = SD.open(path, FILE_READ);
  File b = FFat.open(path, FILE_READ);
  bool same = a && b && a.size() == b.size();

  uint8_t ba[256], bb[256];
  while (same && a.available()) {
    size_t n = a.read(ba, sizeof(ba));
    if (n == 0) break;
    same = b.read(bb, n) == n && memcmp(ba, bb, n) == 0;
  }
  if (a) a.close();
  if (b) b.close();
  return same;
}

// One file, copied in chunks through a temp name that is renamed into place only
// after a complete write. A power cut mid-copy therefore leaves no truncated GIF
// behind — which would otherwise render as exactly the blank screen the rest of
// this firmware works to avoid.
static bool provision_copy_file(const char *path, size_t *done, size_t total,
                                lv_obj_t *pct_label)
{
  File src = SD.open(path, FILE_READ);
  if (!src) { Serial.printf("[PROV] cannot read %s from card\n", path); return false; }

  char tmp[80];
  snprintf(tmp, sizeof(tmp), "%s.tmp", path);
  FFat.remove(tmp);                       // stale temp from an aborted run

  File dst = FFat.open(tmp, FILE_WRITE);
  if (!dst) {
    Serial.printf("[PROV] cannot create %s on flash\n", tmp);
    src.close();
    return false;
  }

  // static, not stack: 4KB of stack here would be a real risk in setup().
  static uint8_t buf[4096];
  bool ok = true;
  while (src.available()) {
    size_t n = src.read(buf, sizeof(buf));
    if (n == 0) break;
    if (dst.write(buf, n) != n) { ok = false; break; }   // flash full
    *done += n;
    if (pct_label && total)
      lv_label_set_text_fmt(pct_label, "%u%%", (unsigned)((*done * 100) / total));
    lv_timer_handler();                   // keep the progress screen repainting
  }
  dst.close();
  src.close();

  if (!ok) {
    Serial.printf("[PROV] write failed for %s — flash full?\n", path);
    FFat.remove(tmp);
    return false;
  }
  FFat.remove(path);                      // rename() will not overwrite
  if (!FFat.rename(tmp, path)) {
    Serial.printf("[PROV] rename failed for %s\n", path);
    FFat.remove(tmp);
    return false;
  }
  return true;
}

static void provision_internal_flash()
{
  if (!sdCardAvailable || !ffatMounted) return;

  // ── Work out what needs copying before writing anything ───────────────────
  struct { char name[48]; size_t size; } todo[16];
  int    todo_n = 0;
  size_t total  = 0;

  File dir = SD.open(GIF_DIR_FS);
  if (dir && dir.isDirectory()) {
    File e = dir.openNextFile();
    while (e && todo_n < (int)(sizeof(todo) / sizeof(todo[0]))) {
      // name() is the basename on core 3.x; path() would carry the directory.
      const char *bn  = e.name();
      size_t      len = bn ? strlen(bn) : 0;
      if (!e.isDirectory() && len > 4 && len < sizeof(todo[0].name) &&
          strcasecmp(bn + len - 4, ".gif") == 0) {
        char full[80];
        snprintf(full, sizeof(full), "%s/%s", GIF_DIR_FS, bn);
        File have = FFat.open(full, FILE_READ);
        bool same = have && (size_t)have.size() == (size_t)e.size();
        if (have) have.close();
        if (!same) {
          snprintf(todo[todo_n].name, sizeof(todo[todo_n].name), "%s", bn);
          todo[todo_n].size = e.size();
          total += e.size();
          todo_n++;
        }
      }
      e = dir.openNextFile();
    }
    dir.close();
  } else {
    Serial.printf("[PROV] no %s on card — nothing to mirror\n", GIF_DIR_FS);
  }

  // config.ini is copied only when its content differs (see header note).
  // cfg_size stays 0 when there is nothing to copy.
  size_t cfg_size = 0;
  if (!provision_same_content("/config.ini")) {
    File cfg_src = SD.open("/config.ini", FILE_READ);
    cfg_size = cfg_src ? cfg_src.size() : 0;
    if (cfg_src) cfg_src.close();
  }
  total += cfg_size;

  if (todo_n == 0 && cfg_size == 0) {
    Serial.println("[PROV] internal flash already matches the card.");
    return;
  }

  // ── Refuse rather than half-fill the partition ─────────────────────────────
  size_t freeb = FFat.freeBytes();
  if (total + 32768 > freeb) {          // 32KB margin for FAT metadata
    Serial.printf("[PROV] need %u bytes, only %u free on flash — skipping.\n",
                  (unsigned)total, (unsigned)freeb);
    return;
  }

  if (!FFat.exists(GIF_DIR_FS) && !FFat.mkdir(GIF_DIR_FS)) {
    Serial.printf("[PROV] cannot create %s on flash — skipping.\n", GIF_DIR_FS);
    return;
  }

  Serial.printf("[PROV] mirroring %d GIF(s)%s to internal flash — %u KB\n",
                todo_n, cfg_size ? " + config.ini" : "", (unsigned)(total / 1024));

  // ── Progress screen ───────────────────────────────────────────────────────
  // Built by hand rather than via make_overlay(): that attaches a tap-to-close
  // handler and is meant for the interactive UI, which does not exist yet.
  lv_obj_t *scr = lv_obj_create(ui_parent());
  lv_obj_set_size(scr, LV_PCT(100), LV_PCT(100));
  lv_obj_set_style_bg_color(scr, lv_color_make(10, 14, 26), 0);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(scr, 0, 0);
  lv_obj_set_style_radius(scr, 0, 0);
  lv_obj_set_scrollable(scr, false);

  lv_obj_t *title = lv_label_create(scr);
  lv_label_set_text(title, LV_SYMBOL_DOWNLOAD "  Copying to internal flash");
  lv_obj_set_style_text_color(title, lv_color_white(), 0);
  lv_obj_align(title, LV_ALIGN_CENTER, 0, -30);

  lv_obj_t *what = lv_label_create(scr);
  lv_label_set_text(what, "");
  lv_obj_set_style_text_color(what, lv_color_make(150, 160, 200), 0);
  lv_obj_set_width(what, screenWidth - 20);
  lv_label_set_long_mode(what, LV_LABEL_LONG_MODE_DOTS);
  lv_obj_set_style_text_align(what, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_align(what, LV_ALIGN_CENTER, 0, 0);

  lv_obj_t *pct = lv_label_create(scr);
  lv_label_set_text(pct, "0%");
  lv_obj_set_style_text_color(pct, lv_color_make(120, 220, 140), 0);
  lv_obj_align(pct, LV_ALIGN_CENTER, 0, 28);

  lv_obj_t *note = lv_label_create(scr);
  lv_label_set_text(note, "one-off - do not power off");
  lv_obj_set_style_text_color(note, lv_color_make(110, 110, 130), 0);
  lv_obj_align(note, LV_ALIGN_BOTTOM_MID, 0, -8);
  lv_timer_handler();

  // ── Copy ──────────────────────────────────────────────────────────────────
  size_t done = 0;
  int    okn = 0, failn = 0;

  for (int i = 0; i < todo_n; i++) {
    char full[80];
    snprintf(full, sizeof(full), "%s/%s", GIF_DIR_FS, todo[i].name);
    lv_label_set_text(what, todo[i].name);
    lv_timer_handler();
    if (provision_copy_file(full, &done, total, pct)) {
      okn++;
      Serial.printf("[PROV]   %s (%u bytes)\n", todo[i].name, (unsigned)todo[i].size);
    } else {
      failn++;
      done += todo[i].size;               // keep the percentage monotonic
    }
  }

  if (cfg_size) {
    lv_label_set_text(what, "config.ini");
    lv_timer_handler();
    if (provision_copy_file("/config.ini", &done, total, pct)) okn++;
    else                                                       failn++;
  }

  lv_obj_delete(scr);
  lv_timer_handler();

  Serial.printf("[PROV] done — %d copied, %d failed. Flash now %u KB free.\n",
                okn, failn, (unsigned)(FFat.freeBytes() / 1024));
}
#endif  // BOARD_HAS_INTERNAL_FS

// ── Words mode lists — [snake] words and [letter_rain] words ─────────────────
// Accepts the JSON-style array the template writes, ["box", "cat"], and a bare
// comma list, box,cat, alike. Each word is folded to lowercase and stripped to
// a-z — the field only ever shows lowercase letters, so anything else could
// never be caught. Words that end up shorter than two letters are dropped (one
// letter blanked is just "_"). An entry that leaves the list empty keeps the
// built-in defaults rather than leaving Words mode with nothing to play.
static void words_parse(const char *val, char (*dst)[WORD_LEN], int *count,
                        const char *what)
{
  char parsed[WORDS_MAX][WORD_LEN];
  int  n = 0, len = 0;
  for (const char *p = val; ; p++) {
    const char c = *p;
    if (c == ',' || c == '\0') {
      if (len >= 2 && n < WORDS_MAX) { parsed[n][len] = '\0'; n++; }
      len = 0;
      if (c == '\0') break;
      continue;
    }
    const char lc = (char)tolower((unsigned char)c);
    if (lc >= 'a' && lc <= 'z' && len < WORD_LEN - 1 && n < WORDS_MAX)
      parsed[n][len++] = lc;
  }
  if (n == 0) {
    Serial.printf("[CFG]   %-26s= (no usable words, keeping defaults)\n", what);
    return;
  }
  memcpy(dst, parsed, sizeof(parsed));
  *count = n;
  Serial.printf("[CFG]   %-26s= %d words\n", what, n);
}

// Writes the value half of a `words = ...` line, in the same JSON-style array
// form words_parse() reads back.
static void words_print(Print &out, const char (*words)[WORD_LEN], int n)
{
  out.print('[');
  for (int i = 0; i < n; i++)
    out.printf(i ? ", \"%s\"" : "\"%s\"", words[i]);
  out.print("]\n");
}

static void load_config()
{
  Serial.println("[CFG] Loading /config.ini...");

  if (!STORAGE) { Serial.println("[CFG] no storage mounted — using defaults."); return; }
  File f = STORAGE->open("/config.ini", FILE_READ);
  if (!f) {
    Serial.println("[CFG] config.ini not found — using defaults.");
    return;
  }

  char   line[512];   // [snake] words is the longest line, ~470 chars at its cap
  char   section[32] = "";
  int    lineNum = 0;
  bool   wifi_mode_seen = false;   // [wifi] mode wins over the legacy enabled key

  while (f.available()) {
    // Read one line
    int len = 0;
    while (f.available() && len < (int)sizeof(line) - 1) {
      char ch = f.read();
      if (ch == '\n') break;
      line[len++] = ch;
    }
    line[len] = '\0';
    lineNum++;

    char *p = ini_trim(line);

    // Skip blank lines and comments
    if (*p == '\0' || *p == '#' || *p == ';') continue;

    // Section header  [section]
    if (*p == '[') {
      char *end = strchr(p, ']');
      if (end) {
        *end = '\0';
        strncpy(section, p + 1, sizeof(section) - 1);
        section[sizeof(section) - 1] = '\0';
        ini_trim(section);
      }
      continue;
    }

    // key = value
    char *eq = strchr(p, '=');
    if (!eq) continue;
    *eq = '\0';
    char *key = ini_trim(p);
    char *val = ini_trim(eq + 1);

    // ── [wifi] ──────────────────────────────────────────────────────────────
    if (strcmp(section, "wifi") == 0) {
      if (strcmp(key, "ssid") == 0) {
        strncpy(cfg.wifi_ssid, val, sizeof(cfg.wifi_ssid) - 1);
        Serial.printf("[CFG]   wifi.ssid     = %s\n", cfg.wifi_ssid);
      }
      else if (strcmp(key, "hostname") == 0) {
        sanitize_hostname(cfg.wifi_hostname, sizeof(cfg.wifi_hostname), val);
        if (strcmp(cfg.wifi_hostname, val) != 0)
          Serial.printf("[CFG]   wifi.hostname = %s  (adjusted from '%s')\n",
                        cfg.wifi_hostname, val);
        else
          Serial.printf("[CFG]   wifi.hostname = %s\n", cfg.wifi_hostname);
      }
      else if (strcmp(key, "password") == 0) {
        strncpy(cfg.wifi_password, val, sizeof(cfg.wifi_password) - 1);
        Serial.println("[CFG]   wifi.password = (hidden)");
      }
      else if (strcmp(key, "mode") == 0) {
        // Anything unrecognised falls back to WiFi rather than silently
        // leaving the clock offline because of a typo.
        if      (strcmp(val, "off")  == 0 || strcmp(val, "OFF")  == 0) cfg.wifi_mode = WCFG_OFF;
        else if (strcmp(val, "wifi") == 0 || strcmp(val, "WIFI") == 0) cfg.wifi_mode = WCFG_WIFI;
        else                                                           cfg.wifi_mode = WCFG_AP;
        // Note the fallback is AP, not STA: an unrecognised value (typo, or a
        // key we no longer understand) should leave the device reachable
        // rather than chasing a network it was never told about correctly.
        wifi_mode_seen = true;
        Serial.printf("[CFG]   wifi.mode          = %s\n", wifi_cfg_mode_name());
      }
    }

    // ── [clock] — NTP server + POSIX timezone string ─────────────────────
    else if (strcmp(section, "clock") == 0) {
      if (strcmp(key, "ntp_server") == 0) {
        strncpy(cfg.ntp_server, val, sizeof(cfg.ntp_server) - 1);
        Serial.printf("[CFG]   clock.ntp_server  = %s\n", cfg.ntp_server);
      }
      else if (strcmp(key, "tz") == 0) {
        strncpy(cfg.tz_string, val, sizeof(cfg.tz_string) - 1);
        cfg.tz_string[sizeof(cfg.tz_string) - 1] = '\0';
        Serial.printf("[CFG]   clock.tz           = %s\n", cfg.tz_string);
      }
    }

    // ── [wifi] legacy key ────────────────────────────────────────────────────
    // Pre-2.8.0 files only had enabled = true/false, where false meant
    // "start the AP hotspot". Honour that unless an explicit mode key exists.
    if (strcmp(section, "wifi") == 0 && strcmp(key, "enabled") == 0 && !wifi_mode_seen) {
      bool en = (strcmp(val,"true")==0||strcmp(val,"1")==0);
      cfg.wifi_mode = en ? WCFG_WIFI : WCFG_AP;
      Serial.printf("[CFG]   wifi.enabled       = %s  (legacy -> mode %s)\n",
                    en?"true":"false", wifi_cfg_mode_name());
    }

    // ── [alarm] ─────────────────────────────────────────────────────────────
    else if (strcmp(section, "alarm") == 0) {
      if (strcmp(key, "enabled") == 0) {
        cfg.alarm_enabled = (strcmp(val,"true")==0||strcmp(val,"1")==0);
        Serial.printf("[CFG]   alarm.enabled      = %s\n", cfg.alarm_enabled?"true":"false");
      }
      else if (strcmp(key, "time") == 0) {
        int h=0,m=0;
        if (sscanf(val,"%d:%d",&h,&m)==2) {
          cfg.alarm_hour=h; cfg.alarm_minute=m;
          Serial.printf("[CFG]   alarm.time         = %02d:%02d\n",h,m);
        }
      }
      else if (strcmp(key,"beep_sequences")==0) {
        cfg.alarm_beep_sequences=atoi(val);
        Serial.printf("[CFG]   alarm.beep_sequences = %d\n",cfg.alarm_beep_sequences);
      }
    }

    // ── [timer] ─────────────────────────────────────────────────────────────
    else if (strcmp(section,"timer")==0) {
      if (strcmp(key,"duration")==0) {
        // HH:MM, or HH:MM:SS since v4.0.0 (written only when seconds are set,
        // so older firmware reading the file still finds HH:MM)
        int h=0,m=0,sec=0;
        const int n = sscanf(val,"%d:%d:%d",&h,&m,&sec);
        if (n>=2) {
          cfg.timer_hours=h; cfg.timer_minutes=m;
          cfg.timer_seconds=(n==3 && sec>=0 && sec<60) ? sec : 0;
          Serial.printf("[CFG]   timer.duration      = %02d:%02d:%02d\n",h,m,cfg.timer_seconds);
        }
      }
      else if (strcmp(key,"beep_sequences")==0) {
        cfg.timer_beep_sequences=atoi(val);
        Serial.printf("[CFG]   timer.beep_sequences = %d\n",cfg.timer_beep_sequences);
      }
    }

    // ── [animation] ─────────────────────────────────────────────────────
    else if (strcmp(section, "animation") == 0) {
      if (strcmp(key, "schedule") == 0) {
        cfg.anim_schedule_enabled = (strcmp(val, "true") == 0 || strcmp(val, "1") == 0);
        Serial.printf("[CFG]   anim.schedule  = %s\n",
                      cfg.anim_schedule_enabled ? "true" : "false");
      }
      else if (strcmp(key, "duration") == 0) {
        cfg.anim_duration_sec = atoi(val);
        if (cfg.anim_duration_sec < 3)  cfg.anim_duration_sec = 3;
        if (cfg.anim_duration_sec > 60) cfg.anim_duration_sec = 60;
        Serial.printf("[CFG]   anim.duration  = %ds\n", cfg.anim_duration_sec);
      }
    }

    // ── [menu] ─────────────────────────────────────────────────────────────
    else if (strcmp(section, "menu") == 0) {
      if (strcmp(key, "sounds") == 0) {
        cfg.menu_sounds = (strcmp(val,"true")==0||strcmp(val,"1")==0);
        Serial.printf("[CFG]   menu.sounds    = %s\n", cfg.menu_sounds?"true":"false");
      }
      else if (strcmp(key, "show_date") == 0 || strcmp(key, "show_battery") == 0 ||
               strcmp(key, "show_mute") == 0 || strcmp(key, "show_steps") == 0 ||
               strcmp(key, "show_waldo") == 0) {
        const uint8_t m = strcmp(val, "both") == 0 ? 3 : strcmp(val, "analog") == 0 ? 2
                        : strcmp(val, "digital") == 0 ? 1 : 0;
        uint8_t &dst = strcmp(key, "show_date") == 0    ? cfg.show_date
                     : strcmp(key, "show_battery") == 0 ? cfg.show_battery
                     : strcmp(key, "show_mute") == 0    ? cfg.show_mute
                     : strcmp(key, "show_steps") == 0   ? cfg.show_steps
                     :                                    cfg.show_waldo;
        dst = m;
        Serial.printf("[CFG]   menu.%s = %d\n", key, m);
      }
      else if (strcmp(key, "clock_face") == 0) {
        cfg.clock_face = (strcmp(val, "analog") == 0) ? 1 : 0;
        Serial.printf("[CFG]   menu.clock_face = %s\n", cfg.clock_face ? "analog" : "digital");
      }
    }

#if BOARD_HAS_VOLUME_CONTROL
    // ── [audio] — speaker volume (boards with a codec) ─────────────────────
    else if (strcmp(section, "audio") == 0) {
      if (strcmp(key, "volume") == 0) {
        cfg.audio_volume = max(0, min(100, atoi(val)));
        Serial.printf("[CFG]   audio.volume   = %d\n", cfg.audio_volume);
      }
    }
    // ── [power] — pocket sleep (AMOLED) ────────────────────────────────────
    else if (strcmp(section, "power") == 0) {
      if (strcmp(key, "pocket_sleep") == 0) {
        cfg.pocket_sleep = (strcmp(val, "true") == 0 || strcmp(val, "1") == 0);
        Serial.printf("[CFG]   power.pocket_sleep = %s\n", cfg.pocket_sleep ? "true" : "false");
      } else if (strcmp(key, "pocket_sleep_timeout") == 0) {
        cfg.pocket_sleep_timeout = max(30, min(3600, atoi(val)));
        Serial.printf("[CFG]   power.pocket_sleep_timeout = %d s\n", cfg.pocket_sleep_timeout);
      }
    }
    // ── [waldo] — the step-powered pet (AMOLED) ─────────────────────────────
    else if (strcmp(section, "waldo") == 0) {
      if (strcmp(key, "goal") == 0) {
        cfg.step_goal = (uint32_t)max(500L, min(50000L, atol(val)));
        Serial.printf("[CFG]   waldo.goal     = %lu\n", (unsigned long)cfg.step_goal);
      } else if (strcmp(key, "stage") == 0) {
        cfg.waldo_force_stage = strcmp(val, "pod") == 0 ? 0 : strcmp(val, "baby") == 0 ? 1
                              : strcmp(val, "child") == 0 ? 2 : strcmp(val, "grownup") == 0 ? 3 : -1;
        Serial.printf("[CFG]   waldo.stage    = %s\n", val);
      } else if (strcmp(key, "tilt") == 0) {
        cfg.waldo_tilt = (strcmp(val, "true") == 0 || strcmp(val, "1") == 0);
        Serial.printf("[CFG]   waldo.tilt     = %s\n", cfg.waldo_tilt ? "true" : "false");
      } else if (strcmp(key, "play_seconds") == 0) {
        const int v = atoi(val);
        cfg.waldo_play_s = v <= 0 ? 0 : max(30, min(600, v));
        Serial.printf("[CFG]   waldo.play_seconds = %d\n", cfg.waldo_play_s);
      } else if (strcmp(key, "games_per_hour") == 0) {
        cfg.waldo_games_hour = max(0, min(8, atoi(val)));
        Serial.printf("[CFG]   waldo.games_per_hour = %d\n", cfg.waldo_games_hour);
      } else if (strcmp(key, "fast") == 0) {
        cfg.waldo_fast = (strcmp(val, "true") == 0 || strcmp(val, "1") == 0);
        Serial.printf("[CFG]   waldo.fast     = %s%s\n", cfg.waldo_fast ? "true" : "false",
                      cfg.waldo_fast ? "  (TEST PACE: steps / 10, a day = 10 minutes)" : "");
      }
    }
#endif

    // ── [shortcuts] — button shortcuts (AMOLED) ─────────────────────────────
    else if (strcmp(section, "shortcuts") == 0) {
      if      (strcmp(key, "pwr2_dark") == 0) cfg.sc_pwr2_dark = sc_from_key(val);
      else if (strcmp(key, "pwr3_dark") == 0) cfg.sc_pwr3_dark = sc_from_key(val);
      else if (strcmp(key, "pwr2_on")   == 0) cfg.sc_pwr2_on   = sc_from_key(val);
      else if (strcmp(key, "pwr3_on")   == 0) cfg.sc_pwr3_on   = sc_from_key(val);
      else if (strcmp(key, "boot2")     == 0) cfg.sc_boot2     = sc_from_key(val);
      else if (strcmp(key, "boot3")     == 0) cfg.sc_boot3     = sc_from_key(val);
      else if (strcmp(key, "boot_pwr")  == 0) cfg.sc_combo     = sc_from_key(val);
      else if (strcmp(key, "macro_script") == 0) {
        strncpy(cfg.sc_macro, val, sizeof(cfg.sc_macro) - 1);
        cfg.sc_macro[sizeof(cfg.sc_macro) - 1] = '\0';
      }
      Serial.printf("[CFG]   shortcuts.%s = %s\n", key, val);
    }

#if BOARD_HAS_USB_HID
    // ── [usb] — persona (S3 only) ───────────────────────────────────────────
    else if (strcmp(section, "usb") == 0) {
      if (strcmp(key, "mode") == 0) {
        if      (strcmp(val, "hid")    == 0) cfg.usb_persona = USB_HID_ONLY;
        else if (strcmp(val, "serial") == 0) cfg.usb_persona = USB_SERIAL_ONLY;
        else                                  cfg.usb_persona = USB_HID_SERIAL;  // "hid_serial" or unrecognised
        Serial.printf("[CFG]   usb.mode       = %d\n", cfg.usb_persona);
      }
    }
#endif

#if BOARD_HAS_JOYSTICK
    // ── [joystick] — KY-023 (boards with no IMU only) ───────────────────────
    else if (strcmp(section, "joystick") == 0) {
      if (strcmp(key, "extra_games") == 0) {
        cfg.joy_extra_games = (strcmp(val,"true")==0 || strcmp(val,"1")==0);
        Serial.printf("[CFG]   joystick.extra_games   = %s\n", cfg.joy_extra_games?"true":"false");
      }
      else if (strcmp(key, "dead_zone_percent") == 0) {
        // Under 1% a resting stick drifts; at 50% it would meet the edge
        // threshold and leave no proportional range between them.
        cfg.joy_dead_percent = max(1, min(49, atoi(val)));
        Serial.printf("[CFG]   joystick.dead_zone     = %d%%\n", cfg.joy_dead_percent);
      }
      else if (strcmp(key, "edge_percent") == 0) {
        cfg.joy_edge_percent = max(51, min(100, atoi(val)));
        Serial.printf("[CFG]   joystick.edge_percent  = %d%%\n", cfg.joy_edge_percent);
      }
      else if (strcmp(key, "paddle_mode") == 0) {
        cfg.joy_paddle_mode = (strcmp(val,"position")==0) ? JPM_POSITION : JPM_DIRECTION;
        Serial.printf("[CFG]   joystick.paddle_mode   = %s\n",
                      cfg.joy_paddle_mode == JPM_POSITION ? "position" : "direction");
      }
      else if (strcmp(key, "invert_x") == 0) {
        cfg.joy_invert_x = (strcmp(val,"true")==0 || strcmp(val,"1")==0);
        Serial.printf("[CFG]   joystick.invert_x      = %s\n", cfg.joy_invert_x?"true":"false");
      }
      else if (strcmp(key, "invert_y") == 0) {
        cfg.joy_invert_y = (strcmp(val,"true")==0 || strcmp(val,"1")==0);
        Serial.printf("[CFG]   joystick.invert_y      = %s\n", cfg.joy_invert_y?"true":"false");
      }
      else if (strcmp(key, "mouse") == 0) {
        cfg.joy_mouse = (strcmp(val,"true")==0 || strcmp(val,"1")==0);
        Serial.printf("[CFG]   joystick.mouse         = %s\n", cfg.joy_mouse?"true":"false");
      }
      else if (strcmp(key, "mouse_speed") == 0) {
        cfg.joy_mouse_speed = max(1, min(40, atoi(val)));
        Serial.printf("[CFG]   joystick.mouse_speed   = %d\n", cfg.joy_mouse_speed);
      }
    }
#endif

    // ── [tennis] ────────────────────────────────────────────────────────────
    else if (strcmp(section, "tennis") == 0) {
      if (strcmp(key, "high_score") == 0) {
        cfg.tennis_high_score = atoi(val);
        Serial.printf("[CFG]   tennis.high_score      = %d\n", cfg.tennis_high_score);
      }
      else if (strcmp(key, "hard_high_score") == 0) {
        cfg.tennis_hard_high_score = max(0, atoi(val));
        Serial.printf("[CFG]   tennis.hard_high_score = %d\n", cfg.tennis_hard_high_score);
      }
      else if (strcmp(key, "paddle_size") == 0) {
        cfg.tennis_paddle_size = atoi(val);
        if (cfg.tennis_paddle_size < 1)  cfg.tennis_paddle_size = 1;
        if (cfg.tennis_paddle_size > 10) cfg.tennis_paddle_size = 10;
        Serial.printf("[CFG]   tennis.paddle_size     = %d\n", cfg.tennis_paddle_size);
      }
      else if (strcmp(key, "ball_speed_ms") == 0) {
        cfg.tennis_ball_speed_ms = atoi(val);
        if (cfg.tennis_ball_speed_ms < 1)  cfg.tennis_ball_speed_ms = 1;
        if (cfg.tennis_ball_speed_ms > 2000) cfg.tennis_ball_speed_ms = 2000;
        Serial.printf("[CFG]   tennis.ball_speed_ms   = %d\n", cfg.tennis_ball_speed_ms);
      }
      else if (strcmp(key, "paddle_speed_ms") == 0) {
        cfg.tennis_paddle_speed_ms = atoi(val);
        if (cfg.tennis_paddle_speed_ms < 1)  cfg.tennis_paddle_speed_ms = 1;
        if (cfg.tennis_paddle_speed_ms > 2000) cfg.tennis_paddle_speed_ms = 2000;
        Serial.printf("[CFG]   tennis.paddle_speed_ms = %d\n", cfg.tennis_paddle_speed_ms);
      }

      else if (strcmp(key, "ball_speed_min_ms") == 0) {
        cfg.tennis_ball_speed_min_ms = min(cfg.tennis_ball_speed_min_ms, cfg.tennis_ball_speed_ms);
      }

      else if (strcmp(key, "ball_speed_change_ms") == 0) {
        cfg.tennis_ball_speed_change_ms = max(0, atoi(val));
      }

      else if (strcmp(key, "paddle_speed_min_ms") == 0) {
        cfg.tennis_paddle_speed_min_ms = min(cfg.tennis_paddle_speed_min_ms, cfg.tennis_paddle_speed_ms);
      }

      else if (strcmp(key, "paddle_speed_change_ms") == 0) {
        cfg.tennis_paddle_speed_change_ms = max(0, atoi(val));
      }
    }

    // ── [letter_rain] ────────────────────────────────────────────────────────
    else if (strcmp(section, "letter_rain") == 0) {
      if (strcmp(key, "last_score") == 0) {
        cfg.lr_last_score = atoi(val);
        Serial.printf("[CFG]   letter_rain.last_score       = %d\n", cfg.lr_last_score);
      }
      else if (strcmp(key, "paddle_size") == 0) {
        cfg.lr_paddle_size = atoi(val);
        if (cfg.lr_paddle_size < 3)  cfg.lr_paddle_size = 3;
        if (cfg.lr_paddle_size > 10) cfg.lr_paddle_size = 10;
        Serial.printf("[CFG]   letter_rain.paddle_size      = %d\n", cfg.lr_paddle_size);
      }
      else if (strcmp(key, "max_entities") == 0) {
        cfg.lr_max_entities = atoi(val);
        if (cfg.lr_max_entities < 3) cfg.lr_max_entities = 3;
        if (cfg.lr_max_entities > 5) cfg.lr_max_entities = 5;
        Serial.printf("[CFG]   letter_rain.max_entities     = %d\n", cfg.lr_max_entities);
      }
      else if (strcmp(key, "fall_speed_ms") == 0) {
        cfg.lr_fall_speed_ms = atoi(val);
        if (cfg.lr_fall_speed_ms < 1)    cfg.lr_fall_speed_ms = 1;
        if (cfg.lr_fall_speed_ms > 2000) cfg.lr_fall_speed_ms = 2000;
        Serial.printf("[CFG]   letter_rain.fall_speed_ms    = %d\n", cfg.lr_fall_speed_ms);
      }
      else if (strcmp(key, "fall_speed_min_ms") == 0) {
        cfg.lr_fall_speed_min_ms = max(1, atoi(val));
        cfg.lr_fall_speed_min_ms = min(cfg.lr_fall_speed_min_ms, cfg.lr_fall_speed_ms);
      }
      else if (strcmp(key, "fall_speed_change_ms") == 0) {
        cfg.lr_fall_speed_change_ms = max(0, atoi(val));
      }
      else if (strcmp(key, "paddle_speed_ms") == 0) {
        cfg.lr_paddle_speed_ms = atoi(val);
        if (cfg.lr_paddle_speed_ms < 1)    cfg.lr_paddle_speed_ms = 1;
        if (cfg.lr_paddle_speed_ms > 2000) cfg.lr_paddle_speed_ms = 2000;
        Serial.printf("[CFG]   letter_rain.paddle_speed_ms  = %d\n", cfg.lr_paddle_speed_ms);
      }
      else if (strcmp(key, "paddle_speed_min_ms") == 0) {
        cfg.lr_paddle_speed_min_ms = max(1, atoi(val));
        cfg.lr_paddle_speed_min_ms = min(cfg.lr_paddle_speed_min_ms, cfg.lr_paddle_speed_ms);
      }
      else if (strcmp(key, "paddle_speed_change_ms") == 0) {
        cfg.lr_paddle_speed_change_ms = max(0, atoi(val));
      }
      // lr_-prefixed spellings accepted too, as the keys were first proposed
      else if (strcmp(key, "words_high_score") == 0 || strcmp(key, "lr_words_high_score") == 0) {
        cfg.lr_words_high_score = max(0, atoi(val));
        Serial.printf("[CFG]   letter_rain.words_high_score = %d\n", cfg.lr_words_high_score);
      }
      else if (strcmp(key, "words") == 0 || strcmp(key, "lr_words") == 0) {
        words_parse(val, cfg.lr_words, &cfg.lr_word_count, "letter_rain.words");
      }
    }

    // ── [snake] ──────────────────────────────────────────────────────────────
    else if (strcmp(section, "snake") == 0) {
      if (strcmp(key, "high_score") == 0) {
        cfg.sn_high_score = atoi(val);
        Serial.printf("[CFG]   snake.high_score          = %d\n", cfg.sn_high_score);
      }
      else if (strcmp(key, "snake_size") == 0) {
        cfg.sn_snake_size = atoi(val);
        if (cfg.sn_snake_size < 1)  cfg.sn_snake_size = 1;
        if (cfg.sn_snake_size > 20) cfg.sn_snake_size = 20;
        Serial.printf("[CFG]   snake.snake_size          = %d\n", cfg.sn_snake_size);
      }
      else if (strcmp(key, "snake_speed_ms") == 0) {
        cfg.sn_speed_ms = atoi(val);
        if (cfg.sn_speed_ms < 50)   cfg.sn_speed_ms = 50;
        if (cfg.sn_speed_ms > 2000) cfg.sn_speed_ms = 2000;
        Serial.printf("[CFG]   snake.snake_speed_ms      = %d\n", cfg.sn_speed_ms);
      }
      else if (strcmp(key, "snake_speed_min_ms") == 0) {
        cfg.sn_speed_min_ms = max(50, atoi(val));
        cfg.sn_speed_min_ms = min(cfg.sn_speed_min_ms, cfg.sn_speed_ms);
      }
      else if (strcmp(key, "snake_speed_change_ms") == 0) {
        cfg.sn_speed_change_ms = max(0, atoi(val));
      }
      else if (strcmp(key, "vertical_walls") == 0) {
        cfg.sn_vertical_walls = (strcmp(val,"true")==0 || strcmp(val,"1")==0);
        Serial.printf("[CFG]   snake.vertical_walls      = %s\n", cfg.sn_vertical_walls?"true":"false");
      }
      else if (strcmp(key, "horizontal_walls") == 0) {
        cfg.sn_horizontal_walls = (strcmp(val,"true")==0 || strcmp(val,"1")==0);
        Serial.printf("[CFG]   snake.horizontal_walls    = %s\n", cfg.sn_horizontal_walls?"true":"false");
      }
      else if (strcmp(key, "distractions") == 0) {
        cfg.sn_distractions = max(0, min(10, atoi(val)));
        Serial.printf("[CFG]   snake.distractions        = %d\n", cfg.sn_distractions);
      }
      else if (strcmp(key, "next_level_score") == 0) {
        cfg.sn_next_level_score = max(1, atoi(val));
        Serial.printf("[CFG]   snake.next_level_score    = %d\n", cfg.sn_next_level_score);
      }
      // sn_-prefixed spellings accepted too, as the keys were first proposed
      else if (strcmp(key, "words_high_score") == 0 || strcmp(key, "sn_words_high_score") == 0) {
        cfg.sn_words_high_score = max(0, atoi(val));
        Serial.printf("[CFG]   snake.words_high_score    = %d\n", cfg.sn_words_high_score);
      }
      else if (strcmp(key, "words") == 0 || strcmp(key, "sn_words") == 0) {
        words_parse(val, cfg.sn_words, &cfg.sn_word_count, "snake.words");
      }
    }

    // ── [fighterjet] ─────────────────────────────────────────────────────────
    else if (strcmp(section, "fighterjet") == 0) {
      if (strcmp(key, "high_score") == 0) {
        cfg.fj_high_score = max(0, atoi(val));
        Serial.printf("[CFG]   fighterjet.high_score     = %d\n", cfg.fj_high_score);
      }
      else if (strcmp(key, "start_enemies") == 0) {
        cfg.fj_start_enemies = max(1, min(12, atoi(val)));
        Serial.printf("[CFG]   fighterjet.start_enemies  = %d\n", cfg.fj_start_enemies);
      }
      else if (strcmp(key, "enemies_per_round") == 0) {
        cfg.fj_per_round = max(0, min(6, atoi(val)));
        Serial.printf("[CFG]   fighterjet.enemies_per_round = %d\n", cfg.fj_per_round);
      }
      else if (strcmp(key, "max_enemies") == 0) {
        cfg.fj_max_enemies = max(1, min(12, atoi(val)));
        Serial.printf("[CFG]   fighterjet.max_enemies    = %d\n", cfg.fj_max_enemies);
      }
      else if (strcmp(key, "player_health") == 0) {
        cfg.fj_health = max(10, min(500, atoi(val)));
        Serial.printf("[CFG]   fighterjet.player_health  = %d\n", cfg.fj_health);
      }
      else if (strcmp(key, "turn_tilt_percent") == 0) {
        // Under ~10% a hand's own tremor turns the jet; past 80% it needs a wrist-breaking lean.
        cfg.fj_turn_tilt_percent = max(10, min(80, atoi(val)));
        Serial.printf("[CFG]   fighterjet.turn_tilt      = %d%%\n", cfg.fj_turn_tilt_percent);
      }
      else if (strcmp(key, "fast_turn_tilt_percent") == 0) {
        cfg.fj_fast_tilt_percent = max(15, min(90, atoi(val)));
        Serial.printf("[CFG]   fighterjet.fast_turn_tilt = %d%%\n", cfg.fj_fast_tilt_percent);
      }
      else if (strcmp(key, "enemy_health") == 0) {
        cfg.fj_enemy_health = max(5, min(200, atoi(val)));
        Serial.printf("[CFG]   fighterjet.enemy_health   = %d\n", cfg.fj_enemy_health);
      }
      else if (strcmp(key, "enemy_fire_distance") == 0) {
        cfg.fj_enemy_fire_dist = max(5, min(100, atoi(val)));
        Serial.printf("[CFG]   fighterjet.enemy_fire_distance = %d\n", cfg.fj_enemy_fire_dist);
      }
      else if (strcmp(key, "enemy_fire_interval") == 0) {
        cfg.fj_enemy_fire_interval = max(1, min(60, atoi(val)));
        Serial.printf("[CFG]   fighterjet.enemy_fire_interval = %d\n", cfg.fj_enemy_fire_interval);
      }
      else if (strcmp(key, "shield_seconds") == 0) {
        cfg.fj_shield_sec = max(1, min(30, atoi(val)));
        Serial.printf("[CFG]   fighterjet.shield_seconds = %d\n", cfg.fj_shield_sec);
      }
      else if (strcmp(key, "shield_heal_percent") == 0) {
        cfg.fj_shield_heal_pct = max(1, min(100, atoi(val)));
        Serial.printf("[CFG]   fighterjet.shield_heal    = %d%%/s\n", cfg.fj_shield_heal_pct);
      }
      else if (strcmp(key, "shield_damage_reduction_percent") == 0) {
        cfg.fj_shield_block_pct = max(0, min(100, atoi(val)));
        Serial.printf("[CFG]   fighterjet.shield_block   = %d%%\n", cfg.fj_shield_block_pct);
      }
      else if (strcmp(key, "shield_cooldown_seconds") == 0) {
        cfg.fj_shield_cooldown_sec = max(0, min(120, atoi(val)));
        Serial.printf("[CFG]   fighterjet.shield_cooldown = %d\n", cfg.fj_shield_cooldown_sec);
      }
      else if (strcmp(key, "speed_percent") == 0) {
        cfg.fj_speed_percent = max(20, min(150, atoi(val)));
        Serial.printf("[CFG]   fighterjet.speed          = %d%%\n", cfg.fj_speed_percent);
      }
      else if (strcmp(key, "aim_assist_percent") == 0) {
        cfg.fj_aim_percent = max(100, min(400, atoi(val)));
        Serial.printf("[CFG]   fighterjet.aim_assist     = %d%%\n", cfg.fj_aim_percent);
      }
      else if (strcmp(key, "fire_tilt_percent") == 0) {
        cfg.fj_fire_tilt_percent = max(10, min(80, atoi(val)));
        Serial.printf("[CFG]   fighterjet.fire_tilt      = %d%%\n", cfg.fj_fire_tilt_percent);
      }
      else if (strcmp(key, "invert_turn") == 0) {
        cfg.fj_invert_turn = (strcmp(val,"true")==0 || strcmp(val,"1")==0);
        Serial.printf("[CFG]   fighterjet.invert_turn    = %s\n", cfg.fj_invert_turn?"true":"false");
      }
    }

    // ── [tonequest] ──────────────────────────────────────────────────────────
    else if (strcmp(section, "tonequest") == 0) {
      if (strcmp(key, "high_score") == 0) {
        cfg.tq_high_score = atoi(val);
        Serial.printf("[CFG]   tonequest.high_score      = %d\n", cfg.tq_high_score);
      }
      else if (strcmp(key, "start_moves") == 0) {
        cfg.tq_start_moves = max(1, min(16, atoi(val)));
        Serial.printf("[CFG]   tonequest.start_moves     = %d\n", cfg.tq_start_moves);
      }
      else if (strcmp(key, "flash_ms") == 0) {
        cfg.tq_flash_ms = max(80, min(2000, atoi(val)));
        Serial.printf("[CFG]   tonequest.flash_ms        = %d\n", cfg.tq_flash_ms);
      }
      else if (strcmp(key, "gap_ms") == 0) {
        cfg.tq_gap_ms = max(20, min(2000, atoi(val)));
        Serial.printf("[CFG]   tonequest.gap_ms          = %d\n", cfg.tq_gap_ms);
      }
      else if (strcmp(key, "tilt_percent") == 0) {
        // Below 30 the ball pins to an edge from an almost flat device and the
        // levelling gate becomes unwinnable; above 100 an edge is out of reach.
        cfg.tq_tilt_percent = max(30, min(100, atoi(val)));
        Serial.printf("[CFG]   tonequest.tilt_percent    = %d\n", cfg.tq_tilt_percent);
      }
    }

    // ── [math] — "Math. Right?" ──────────────────────────────────────────────
    else if (strcmp(section, "math") == 0) {
      if (strcmp(key, "high_score") == 0) {
        cfg.mr_high_score = max(0, atoi(val));
        Serial.printf("[CFG]   math.high_score           = %d\n", cfg.mr_high_score);
      }
      else if (strcmp(key, "hard_high_score") == 0) {
        cfg.mr_hard_high_score = max(0, atoi(val));
        Serial.printf("[CFG]   math.hard_high_score      = %d\n", cfg.mr_hard_high_score);
      }
      else if (strcmp(key, "seconds") == 0) {
        cfg.mr_seconds = max(3, min(120, atoi(val)));
        Serial.printf("[CFG]   math.seconds              = %d\n", cfg.mr_seconds);
      }
      else if (strcmp(key, "easy_max") == 0) {
        cfg.mr_easy_max = max(5, min(100, atoi(val)));
        Serial.printf("[CFG]   math.easy_max             = %d\n", cfg.mr_easy_max);
      }
      else if (strcmp(key, "hard_add_max") == 0) {
        cfg.mr_hard_add_max = max(5, min(100, atoi(val)));
        Serial.printf("[CFG]   math.hard_add_max         = %d\n", cfg.mr_hard_add_max);
      }
      else if (strcmp(key, "table_max") == 0) {
        // 12 is the widest table whose sums still fit the 48 px font on one line
        cfg.mr_table_max = max(2, min(12, atoi(val)));
        Serial.printf("[CFG]   math.table_max            = %d\n", cfg.mr_table_max);
      }
      else if (strcmp(key, "tilt_percent") == 0) {
        // Below 15 a hand that is merely unsteady answers; above 90 is a
        // device held on its side.
        cfg.mr_tilt_percent = max(15, min(90, atoi(val)));
        Serial.printf("[CFG]   math.tilt_percent         = %d\n", cfg.mr_tilt_percent);
      }
      else if (strcmp(key, "invert_tilt") == 0) {
        cfg.mr_invert_tilt = (strcmp(val,"true")==0 || strcmp(val,"1")==0);
        Serial.printf("[CFG]   math.invert_tilt          = %s\n", cfg.mr_invert_tilt?"true":"false");
      }
    }

    // ── [christmas] ──────────────────────────────────────────────────────────
    // enabled = true | false   (default true)
    else if (strcmp(section, "christmas") == 0) {
      if (strcmp(key, "enabled") == 0) {
        cfg.christmas_enabled = !(strcmp(val,"false")==0 || strcmp(val,"0")==0 ||
                                  strcmp(val,"no")==0    || strcmp(val,"off")==0);
        Serial.printf("[CFG]   christmas.enabled   = %s\n", cfg.christmas_enabled ? "true" : "false");
      }
    }

    // ── [birthdays] ──────────────────────────────────────────────────────────
    // dates = DD-MM-YYYY,DD-MM-YYYY,...   (up to 8 entries)
    // Only the day and month are used for comparison; the year is stored for
    // reference but not evaluated.
    else if (strcmp(section, "birthdays") == 0) {
      if (strcmp(key, "dates") == 0) {
        cfg.birthday_count = 0;
        char buf[128];
        strncpy(buf, val, sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = '\0';
        char *tok = strtok(buf, ",");
        while (tok && cfg.birthday_count < 8) {
          char *entry = ini_trim(tok);
          if (strlen(entry) >= 8) { // at least DD-MM-YY
            strncpy(cfg.birthday_dates[cfg.birthday_count], entry, 15);
            cfg.birthday_dates[cfg.birthday_count][15] = '\0';
            cfg.birthday_count++;
          }
          tok = strtok(nullptr, ",");
        }
        Serial.printf("[CFG]   birthdays.count    = %d\n", cfg.birthday_count);
      }
    }
  } // end while(f.available())

  f.close();
  Serial.printf("[CFG] Done. (%d lines read)\n", lineNum);
#if BOARD_HAS_VOLUME_CONTROL
  BOARD_VOLUME_SET(cfg.audio_volume);   // the codec is up by now (setup step 3)
#endif
#if BOARD_HAS_QUICK_SETTINGS
  // BOOT only counts double/triple clicks (and delays home) when one is used
  BOARD_BOOT_MULTI_ENABLE(cfg.sc_boot2 != SC_NONE || cfg.sc_boot3 != SC_NONE);
#endif
}

static void restore_time_from_log() {
  // SD-only by design: the log lives on the card, so RTC recovery does too.
  if (!sdCardAvailable) return;

  File f = SD.open("/last_seen.txt", FILE_READ);
  if (!f) {
    Serial.println("[RTC] No last_seen.txt found. Skipping restore.");
    return;
  }

  // The log format is: "YYYY-MM-DD HH:MM:SS (X.XXV)\n" (~30 chars)
  // We'll read the last 128 bytes to ensure we capture the full last line.
  size_t size = f.size();
  if (size < 19) { // Too small to contain a timestamp
    f.close();
    return;
  }

  size_t seekPos = (size > 128) ? size - 128 : 0;
  f.seek(seekPos);

  char buffer[129];
  size_t bytesRead = f.readBytes(buffer, 128);
  buffer[bytesRead] = '\0';
  f.close();

  // Find the last occurrence of a year-like string (starts with "20")
  char *lastLine = nullptr;
  char *ptr = strstr(buffer, "20"); 
  while (ptr != nullptr) {
    lastLine = ptr;
    ptr = strstr(ptr + 1, "20");
  }

  if (lastLine) {
    int yr, mn, dy, hr, min, sec;
    // Parse: 2026-03-23 15:30:45
    if (sscanf(lastLine, "%d-%02d-%02d %02d:%02d:%02d", &yr, &mn, &dy, &hr, &min, &sec) == 6) {
      struct tm tm_new;
      tm_new.tm_year = yr - 1900;
      tm_new.tm_mon  = mn - 1;
      tm_new.tm_mday = dy;
      tm_new.tm_hour = hr;
      tm_new.tm_min  = min;
      tm_new.tm_sec  = sec;
      tm_new.tm_isdst = -1;

      // TZ env var is set before this runs; mktime converts local→UTC correctly
      time_t t = mktime(&tm_new);
      if (t > 0) {
        struct timeval now_tv = { .tv_sec = t, .tv_usec = 0 };
        settimeofday(&now_tv, NULL);
        Serial.printf("[RTC] Restored UTC time from log: %04d-%02d-%02d %02d:%02d:%02d\n", 
                      yr, mn, dy, hr, min, sec);
        return;
      }
    }
  }
  Serial.println("[RTC] Could not parse last timestamp from log.");
}

static void log_last_seen() {
  // 1. Voltage Check: Measure battery voltage
  uint16_t mv = BOARD_BATTERY_MV();
  float voltage = mv / 1000.0f;
  
  // Stop writing if voltage is below 3.4V
  if (voltage < 3.4f) {
    Serial.printf("[LOG] Battery low (%.2fV). Logging skipped.\n", voltage);
    return;
  }

  // 2. Get current time
  time_t now = time(nullptr);
  struct tm t;
  gmtime_r(&now, &t);

  // Only log if time is synced (sane year > 2026)
  if (now < 1735689600UL) return; 

  // 3. Format timestamp: YYYY-MM-DD HH:MM:SS
  char log_buf[32];
  snprintf(log_buf, sizeof(log_buf), "%04d-%02d-%02d %02d:%02d:%02dZ (%.2fV)\n",
           t.tm_year + 1900, t.tm_mon + 1, t.tm_mday,
           t.tm_hour, t.tm_min, t.tm_sec, voltage);

  // 4. Append Mode: Write to last_seen.txt
  // Card-only by design — the log grows without bound, so it is never routed
  // through STORAGE onto the internal flash partition.
  if (!sdCardAvailable) return;
  File logFile = SD.open("/last_seen.txt", FILE_APPEND);
  if (logFile) {
    logFile.print(log_buf);
    logFile.close();
    Serial.print("[LOG] Appended: ");
    Serial.print(log_buf);
  } else {
    Serial.println("[LOG] Failed to open last_seen.txt");
  }
}

static void save_config()
{
  // Re-read existing config, preserve [clock], [animation], [birthdays] and
  // any comments. [wifi], [alarm], [timer], [menu], [christmas], [tennis] are rewritten
  // fresh from cfg on every call.
  //
  // Blank lines in the preserved block are intentionally dropped — we add
  // exactly one blank separator before each managed section, so the file
  // stays tidy no matter how many times it is rewritten.
  const char *path = "/config.ini";
  char lines[32][128];
  int  lineCount = 0;
  bool inManaged = false;

  if (!STORAGE) { Serial.println("[CFG] save_config: no storage mounted"); return; }
  File fr = STORAGE->open(path, FILE_READ);
  if (fr) {
    while (fr.available() && lineCount < 30) {
      int len = 0;
      while (fr.available() && len < 126) {
        char ch = fr.read();
        if (ch == '\n') break;
        if (ch == '\r') continue;   // strip CR — web editor saves \r\n
        lines[lineCount][len++] = ch;
      }
      lines[lineCount][len] = '\0';

      char *trimmed = lines[lineCount];
      while (*trimmed == ' ' || *trimmed == '\t') trimmed++;

      // Entering a managed section — skip until the next unknown section
      if (strncmp(trimmed,"[wifi]",        6)==0 ||
          strncmp(trimmed,"[alarm]",       7)==0 ||
          strncmp(trimmed,"[timer]",       7)==0 ||
          strncmp(trimmed,"[menu]",        6)==0 ||
          strncmp(trimmed,"[christmas]",  11)==0 ||
          strncmp(trimmed,"[usb]",         5)==0 ||
          (BOARD_HAS_VOLUME_CONTROL && strncmp(trimmed,"[audio]",7)==0) ||
          (BOARD_HAS_QUICK_SETTINGS && strncmp(trimmed,"[shortcuts]",11)==0) ||
          strncmp(trimmed,"[joystick]",   10)==0 ||
          strncmp(trimmed,"[tennis]",      8)==0 ||
          strncmp(trimmed,"[letter_rain]",13)==0 ||
          strncmp(trimmed,"[snake]",       7)==0 ||
          strncmp(trimmed,"[fighterjet]", 12)==0 ||
          strncmp(trimmed,"[math]",        6)==0 ||
          strncmp(trimmed,"[tonequest]",  11)==0 ||
          (BOARD_HAS_PEDOMETER && strncmp(trimmed,"[waldo]",7)==0) ||
          (BOARD_HAS_PEDOMETER && strncmp(trimmed,"[power]",7)==0)) { inManaged=true;  continue; }
      if (*trimmed == '[')                    { inManaged=false; }
      if (inManaged)                            continue;

      // Drop blank / whitespace-only lines from the preserved block.
      // We add our own single blank separator before each managed section.
      if (*trimmed == '\0')                   continue;

      lineCount++;
    }
    fr.close();
  }

  // Write to a temp file and swap it in, rather than truncating the live one.
  // On a card a bad write is recoverable by re-imaging; on internal flash it
  // is not, so never leave config.ini in a half-written state.
  const char *tmp = "/config.tmp";
  File fw = STORAGE->open(tmp, FILE_WRITE);
  if (!fw) { Serial.println("[CFG] save_config: cannot open temp for write"); return; }

  // Preserved lines (clock / animation / birthdays / user comments).
  // fw.print + "\n" instead of fw.println to avoid the extra \r that
  // println emits on some Arduino cores, which compounds into blank lines.
  for (int i = 0; i < lineCount; i++) {
    fw.print(lines[i]);
    fw.print("\n");
  }

  // Managed sections — exactly one blank line before each header
  fw.print("\n[wifi]\n");
  fw.printf("mode = %s\n",     wifi_cfg_mode_name());   // wifi | ap | off
  fw.printf("ssid = %s\n",     cfg.wifi_ssid);
  fw.printf("password = %s\n", cfg.wifi_password);
  fw.printf("hostname = %s\n", cfg.wifi_hostname);

  fw.print("\n[alarm]\n");
  fw.printf("enabled = %s\n",        cfg.alarm_enabled ? "true" : "false");
  fw.printf("time = %02d:%02d\n",    cfg.alarm_hour, cfg.alarm_minute);
  fw.printf("beep_sequences = %d\n", cfg.alarm_beep_sequences);

  fw.print("\n[timer]\n");
  if (cfg.timer_seconds)
    fw.printf("duration = %02d:%02d:%02d\n", cfg.timer_hours, cfg.timer_minutes, cfg.timer_seconds);
  else
    fw.printf("duration = %02d:%02d\n",  cfg.timer_hours, cfg.timer_minutes);
  fw.printf("beep_sequences = %d\n",   cfg.timer_beep_sequences);

  fw.print("\n[menu]\n");
  fw.printf("sounds = %s\n", cfg.menu_sounds ? "true" : "false");
#if BOARD_HAS_QUICK_SETTINGS
  fw.printf("clock_face = %s\n", cfg.clock_face ? "analog" : "digital");   // AMOLED home face
  {
    static const char *const M[4] = { "off", "digital", "analog", "both" };
    fw.printf("show_date = %s\n",    M[cfg.show_date & 3]);
    fw.printf("show_battery = %s\n", M[cfg.show_battery & 3]);
    fw.printf("show_mute = %s\n",    M[cfg.show_mute & 3]);
#if BOARD_HAS_PEDOMETER
    fw.printf("show_steps = %s\n",   M[cfg.show_steps & 3]);
    fw.printf("show_waldo = %s\n",   M[cfg.show_waldo & 3]);
#endif
  }
#endif

  fw.print("\n[christmas]\n");
  fw.printf("enabled = %s\n", cfg.christmas_enabled ? "true" : "false");

#if BOARD_HAS_VOLUME_CONTROL
  fw.print("\n[audio]\n");
  fw.printf("volume = %d\n", cfg.audio_volume);
#if BOARD_HAS_PEDOMETER
  {
    static const char *const ST[4] = { "pod", "baby", "child", "grownup" };
    fw.print("\n[waldo]\n");
    fw.printf("goal = %lu\n", (unsigned long)cfg.step_goal);
    fw.printf("stage = %s\n", cfg.waldo_force_stage < 0 ? "auto" : ST[cfg.waldo_force_stage & 3]);
    fw.printf("tilt = %s\n", cfg.waldo_tilt ? "true" : "false");
    fw.printf("fast = %s\n", cfg.waldo_fast ? "true" : "false");
    fw.printf("play_seconds = %d\n", cfg.waldo_play_s);
    fw.printf("games_per_hour = %d\n", cfg.waldo_games_hour);
    fw.print("\n[power]\n");
    fw.printf("pocket_sleep = %s\n", cfg.pocket_sleep ? "true" : "false");
    fw.printf("pocket_sleep_timeout = %d\n", cfg.pocket_sleep_timeout);
  }
#endif
#endif

#if BOARD_HAS_QUICK_SETTINGS
  // Button shortcuts. Actions: none glance analog battery timer stopwatch alarm mute
  // wifi sleep flashlight metronome tuner volume dice coin bingo smile macro
  fw.print("\n[shortcuts]\n");
  fw.printf("pwr2_dark = %s\n", SC_KEYS[cfg.sc_pwr2_dark]);
  fw.printf("pwr3_dark = %s\n", SC_KEYS[cfg.sc_pwr3_dark]);
  fw.printf("pwr2_on = %s\n",   SC_KEYS[cfg.sc_pwr2_on]);
  fw.printf("pwr3_on = %s\n",   SC_KEYS[cfg.sc_pwr3_on]);
  fw.printf("boot2 = %s\n",     SC_KEYS[cfg.sc_boot2]);
  fw.printf("boot3 = %s\n",     SC_KEYS[cfg.sc_boot3]);
  fw.printf("boot_pwr = %s\n",  SC_KEYS[cfg.sc_combo]);
  fw.printf("macro_script = %s\n", cfg.sc_macro);
#endif

#if BOARD_HAS_USB_HID
  fw.print("\n[usb]\n");
  fw.printf("mode = %s\n", cfg.usb_persona == USB_HID_ONLY    ? "hid"    :
                            cfg.usb_persona == USB_SERIAL_ONLY ? "serial" : "hid_serial");
#endif

#if BOARD_HAS_JOYSTICK
  // Written ahead of [tennis] on purpose: the tail-verification at the bottom
  // of this function checks the LAST line it wrote, so the last line has to
  // stay [tonequest] tilt_percent.
  fw.print("\n[joystick]\n");
  fw.printf("extra_games = %s\n",       cfg.joy_extra_games ? "true" : "false");
  fw.printf("dead_zone_percent = %d\n", cfg.joy_dead_percent);
  fw.printf("edge_percent = %d\n",      cfg.joy_edge_percent);
  fw.printf("paddle_mode = %s\n",       cfg.joy_paddle_mode == JPM_POSITION ? "position" : "direction");
  fw.printf("invert_x = %s\n",          cfg.joy_invert_x ? "true" : "false");
  fw.printf("invert_y = %s\n",          cfg.joy_invert_y ? "true" : "false");
  fw.printf("mouse = %s\n",             cfg.joy_mouse ? "true" : "false");
  fw.printf("mouse_speed = %d\n",       cfg.joy_mouse_speed);
#endif

  fw.print("\n[tennis]\n");
  fw.printf("high_score = %d\n",      cfg.tennis_high_score);
  fw.printf("hard_high_score = %d\n", cfg.tennis_hard_high_score);
  fw.printf("paddle_size = %d\n",     cfg.tennis_paddle_size);
  fw.printf("ball_speed_ms = %d\n",          cfg.tennis_ball_speed_ms);
  fw.printf("ball_speed_min_ms = %d\n",      cfg.tennis_ball_speed_min_ms);
  fw.printf("ball_speed_change_ms = %d\n",   cfg.tennis_ball_speed_change_ms);
  fw.printf("paddle_speed_ms = %d\n",        cfg.tennis_paddle_speed_ms);
  fw.printf("paddle_speed_min_ms = %d\n",    cfg.tennis_paddle_speed_min_ms);
  fw.printf("paddle_speed_change_ms = %d\n", cfg.tennis_paddle_speed_change_ms);

  fw.print("\n[letter_rain]\n");
  fw.printf("last_score = %d\n",            cfg.lr_last_score);
  fw.printf("paddle_size = %d\n",           cfg.lr_paddle_size);
  fw.printf("max_entities = %d\n",          cfg.lr_max_entities);
  fw.printf("fall_speed_ms = %d\n",         cfg.lr_fall_speed_ms);
  fw.printf("fall_speed_min_ms = %d\n",     cfg.lr_fall_speed_min_ms);
  fw.printf("fall_speed_change_ms = %d\n",  cfg.lr_fall_speed_change_ms);
  fw.printf("paddle_speed_ms = %d\n",       cfg.lr_paddle_speed_ms);
  fw.printf("paddle_speed_min_ms = %d\n",   cfg.lr_paddle_speed_min_ms);
  fw.printf("paddle_speed_change_ms = %d\n",cfg.lr_paddle_speed_change_ms);
  fw.printf("words_high_score = %d\n",     cfg.lr_words_high_score);
  fw.print("words = ");                    words_print(fw, cfg.lr_words, cfg.lr_word_count);

  fw.print("\n[snake]\n");
  fw.printf("high_score = %d\n",           cfg.sn_high_score);
  fw.printf("snake_size = %d\n",           cfg.sn_snake_size);
  fw.printf("snake_speed_ms = %d\n",       cfg.sn_speed_ms);
  fw.printf("snake_speed_min_ms = %d\n",   cfg.sn_speed_min_ms);
  fw.printf("snake_speed_change_ms = %d\n",cfg.sn_speed_change_ms);
  fw.printf("vertical_walls = %s\n",       cfg.sn_vertical_walls   ? "true" : "false");
  fw.printf("horizontal_walls = %s\n",     cfg.sn_horizontal_walls ? "true" : "false");
  fw.printf("distractions = %d\n",         cfg.sn_distractions);
  fw.printf("next_level_score = %d\n",     cfg.sn_next_level_score);
  fw.printf("words_high_score = %d\n",     cfg.sn_words_high_score);
  fw.print("words = ");                    words_print(fw, cfg.sn_words, cfg.sn_word_count);

  fw.print("\n[fighterjet]\n");
  fw.printf("high_score = %d\n",           cfg.fj_high_score);
  fw.printf("start_enemies = %d\n",        cfg.fj_start_enemies);
  fw.printf("enemies_per_round = %d\n",    cfg.fj_per_round);
  fw.printf("max_enemies = %d\n",          cfg.fj_max_enemies);
  fw.printf("player_health = %d\n",        cfg.fj_health);
  fw.printf("enemy_health = %d\n",         cfg.fj_enemy_health);
  fw.printf("enemy_fire_distance = %d\n",  cfg.fj_enemy_fire_dist);
  fw.printf("enemy_fire_interval = %d\n",  cfg.fj_enemy_fire_interval);
  fw.printf("aim_assist_percent = %d\n",   cfg.fj_aim_percent);
  fw.printf("speed_percent = %d\n",        cfg.fj_speed_percent);
  fw.printf("shield_seconds = %d\n",       cfg.fj_shield_sec);
  fw.printf("shield_heal_percent = %d\n",  cfg.fj_shield_heal_pct);
  fw.printf("shield_damage_reduction_percent = %d\n", cfg.fj_shield_block_pct);
  fw.printf("shield_cooldown_seconds = %d\n", cfg.fj_shield_cooldown_sec);
  fw.printf("turn_tilt_percent = %d\n",    cfg.fj_turn_tilt_percent);
  fw.printf("fast_turn_tilt_percent = %d\n", cfg.fj_fast_tilt_percent);
  fw.printf("fire_tilt_percent = %d\n",    cfg.fj_fire_tilt_percent);
  fw.printf("invert_turn = %s\n",          cfg.fj_invert_turn ? "true" : "false");

  // Ahead of [tonequest]: the tail check below verifies the last line written.
  fw.print("\n[math]\n");
  fw.printf("high_score = %d\n",           cfg.mr_high_score);
  fw.printf("hard_high_score = %d\n",      cfg.mr_hard_high_score);
  fw.printf("seconds = %d\n",              cfg.mr_seconds);
  fw.printf("easy_max = %d\n",             cfg.mr_easy_max);
  fw.printf("hard_add_max = %d\n",         cfg.mr_hard_add_max);
  fw.printf("table_max = %d\n",            cfg.mr_table_max);
  fw.printf("tilt_percent = %d\n",         cfg.mr_tilt_percent);
  fw.printf("invert_tilt = %s\n",          cfg.mr_invert_tilt ? "true" : "false");

  fw.print("\n[tonequest]\n");
  fw.printf("high_score = %d\n",           cfg.tq_high_score);
  fw.printf("start_moves = %d\n",          cfg.tq_start_moves);
  fw.printf("flash_ms = %d\n",             cfg.tq_flash_ms);
  fw.printf("gap_ms = %d\n",               cfg.tq_gap_ms);

  // ── Verify before swapping ────────────────────────────────────────────────
  // The print()/printf() calls above are unchecked individually — there are
  // around fifty and testing each would drown the function. Instead the final
  // line is written explicitly and verified: a filesystem that filled at any
  // point stays full for the rest of this function, so if anything was lost
  // this last write fails too. File::write() does not set Print's write-error
  // flag, so getWriteError() cannot be used for this.
  //
  // Without the check the swap below happily promotes a truncated temp file
  // over a good config.ini — precisely the failure temp-then-swap exists to
  // prevent, and unrecoverable on a board running from internal flash.
  char tail[48];
  const int  tail_len = snprintf(tail, sizeof(tail), "tilt_percent = %d\n",
                                 cfg.tq_tilt_percent);
  const bool tail_ok  = tail_len > 0 &&
                        fw.write((const uint8_t *)tail, (size_t)tail_len) == (size_t)tail_len;
  const size_t claimed = fw.position();
  fw.close();

  // Re-stat rather than trust the handle: this is the size that survived.
  File chk = STORAGE->open(tmp, FILE_READ);
  const size_t actual = chk ? (size_t)chk.size() : 0;
  if (chk) chk.close();

  // The managed sections alone run to several hundred bytes, so anything this
  // small is a fragment rather than a legitimately terse config.
  if (!tail_ok || actual != claimed || actual < 256) {
    Serial.printf("[CFG] save_config: temp file incomplete (%u on disk, %u written)"
                  " — keeping the existing config.ini\n",
                  (unsigned)actual, (unsigned)claimed);
    STORAGE->remove(tmp);
    return;
  }

  STORAGE->remove(path);
  if (!STORAGE->rename(tmp, path)) {
    Serial.println("[CFG] save_config: rename failed — config.tmp left in place");
    return;
  }

  Serial.printf("[CFG] Saved to %s (wifi/alarm/timer/menu/tennis/letter_rain/"
                "snake/fighterjet/math/tonequest).\n", storage_label());
  
  // Save the current timestamp to the log file as well
  log_last_seen();
}

// ── Ensure [tennis] section exists in config.ini ─────────────────────────────
// Called once at boot after load_config(). If the section is absent (fresh SD
// card or first flash), it appends the block with current cfg defaults so the
// web UI always shows all tennis settings from the very first power-on.
static void seed_tennis_config()
{
  if (!storageAvailable || !STORAGE) return;

  // Check whether [tennis] is already in the file
  File fr = STORAGE->open("/config.ini", FILE_READ);
  if (!fr) return;  // no file at all — save_config() will create it later
  bool found = false;
  char line[64];
  while (fr.available() && !found) {
    int len = 0;
    while (fr.available() && len < (int)sizeof(line) - 1) {
      char ch = fr.read();
      if (ch == '\n') break;
      if (ch == '\r') continue;  // strip CR
      line[len++] = ch;
    }
    line[len] = '\0';
    char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "[tennis]", 8) == 0) { found = true; }
  }
  fr.close();

  if (found) {
    Serial.println("[CFG] [tennis] section already present.");
    return;
  }

  // Append the section with current (default) values
  File fa = STORAGE->open("/config.ini", FILE_APPEND);
  if (!fa) { Serial.println("[CFG] seed_tennis_config: cannot open for append"); return; }
  fa.println();
  fa.println("[tennis]");
  fa.printf("high_score = %d\n",      cfg.tennis_high_score);
  fa.printf("hard_high_score = %d\n", cfg.tennis_hard_high_score);
  fa.printf("paddle_size = %d\n",     cfg.tennis_paddle_size);
  fa.printf("ball_speed_ms = %d\n",          cfg.tennis_ball_speed_ms);
  fa.printf("ball_speed_min_ms = %d\n",      cfg.tennis_ball_speed_min_ms);
  fa.printf("ball_speed_change_ms = %d\n",   cfg.tennis_ball_speed_change_ms);
  fa.printf("paddle_speed_ms = %d\n",        cfg.tennis_paddle_speed_ms);
  fa.printf("paddle_speed_min_ms = %d\n",    cfg.tennis_paddle_speed_min_ms);
  fa.printf("paddle_speed_change_ms = %d\n", cfg.tennis_paddle_speed_change_ms);
  fa.close();
  Serial.println("[CFG] [tennis] section seeded into config.ini.");
}

// ── Ensure [letter_rain] section exists in config.ini ────────────────────────
// Called once at boot after load_config(). If the section is absent (fresh SD
// card or first flash), it appends the block with current cfg defaults so the
// web UI always shows all letter_rain settings from the very first power-on.
static void seed_letter_rain_config()
{
  if (!storageAvailable || !STORAGE) return;

  File fr = STORAGE->open("/config.ini", FILE_READ);
  if (!fr) return;  // no file at all — save_config() will create it later
  bool found = false;
  char line[64];
  while (fr.available() && !found) {
    int len = 0;
    while (fr.available() && len < (int)sizeof(line) - 1) {
      char ch = fr.read();
      if (ch == '\n') break;
      if (ch == '\r') continue;  // strip CR
      line[len++] = ch;
    }
    line[len] = '\0';
    char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "[letter_rain]", 13) == 0) { found = true; }
  }
  fr.close();

  if (found) {
    Serial.println("[CFG] [letter_rain] section already present.");
    return;
  }

  // Append the section with current (default) values
  File fa = STORAGE->open("/config.ini", FILE_APPEND);
  if (!fa) { Serial.println("[CFG] seed_letter_rain_config: cannot open for append"); return; }
  fa.println();
  fa.println("[letter_rain]");
  fa.printf("last_score = %d\n",            cfg.lr_last_score);
  fa.printf("paddle_size = %d\n",           cfg.lr_paddle_size);
  fa.printf("max_entities = %d\n",          cfg.lr_max_entities);
  fa.printf("fall_speed_ms = %d\n",         cfg.lr_fall_speed_ms);
  fa.printf("fall_speed_min_ms = %d\n",     cfg.lr_fall_speed_min_ms);
  fa.printf("fall_speed_change_ms = %d\n",  cfg.lr_fall_speed_change_ms);
  fa.printf("paddle_speed_ms = %d\n",       cfg.lr_paddle_speed_ms);
  fa.printf("paddle_speed_min_ms = %d\n",   cfg.lr_paddle_speed_min_ms);
  fa.printf("paddle_speed_change_ms = %d\n",cfg.lr_paddle_speed_change_ms);
  fa.printf("words_high_score = %d\n",     cfg.lr_words_high_score);
  fa.print("words = ");                    words_print(fa, cfg.lr_words, cfg.lr_word_count);
  fa.close();
  Serial.println("[CFG] [letter_rain] section seeded into config.ini.");
}

// ── Ensure [snake] section exists in config.ini ───────────────────────────────
// Called once at boot after load_config(). If the section is absent (fresh SD
// card or first flash), it appends the block with current cfg defaults so the
// web UI always shows all snake settings from the very first power-on.
static void seed_snake_config()
{
  if (!storageAvailable || !STORAGE) return;

  File fr = STORAGE->open("/config.ini", FILE_READ);
  if (!fr) return;  // no file at all — save_config() will create it later
  bool found = false;
  char line[64];
  while (fr.available() && !found) {
    int len = 0;
    while (fr.available() && len < (int)sizeof(line) - 1) {
      char ch = fr.read();
      if (ch == '\n') break;
      if (ch == '\r') continue;  // strip CR
      line[len++] = ch;
    }
    line[len] = '\0';
    char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "[snake]", 7) == 0) { found = true; }
  }
  fr.close();

  if (found) {
    Serial.println("[CFG] [snake] section already present.");
    return;
  }

  // Append the section with current (default) values
  File fa = STORAGE->open("/config.ini", FILE_APPEND);
  if (!fa) { Serial.println("[CFG] seed_snake_config: cannot open for append"); return; }
  fa.println();
  fa.println("[snake]");
  fa.printf("high_score = %d\n",           cfg.sn_high_score);
  fa.printf("snake_size = %d\n",           cfg.sn_snake_size);
  fa.printf("snake_speed_ms = %d\n",       cfg.sn_speed_ms);
  fa.printf("snake_speed_min_ms = %d\n",   cfg.sn_speed_min_ms);
  fa.printf("snake_speed_change_ms = %d\n",cfg.sn_speed_change_ms);
  fa.printf("vertical_walls = %s\n",       cfg.sn_vertical_walls   ? "true" : "false");
  fa.printf("horizontal_walls = %s\n",     cfg.sn_horizontal_walls ? "true" : "false");
  fa.printf("distractions = %d\n",         cfg.sn_distractions);
  fa.printf("next_level_score = %d\n",     cfg.sn_next_level_score);
  fa.printf("words_high_score = %d\n",     cfg.sn_words_high_score);
  fa.print("words = ");                    words_print(fa, cfg.sn_words, cfg.sn_word_count);
  fa.close();
  Serial.println("[CFG] [snake] section seeded into config.ini.");
}

// ── Ensure [tonequest] section exists in config.ini ───────────────────────────
// Called once at boot after load_config(). If the section is absent (fresh SD
// card, or a card carrying a config.ini written before this game shipped), it
// appends the block with current cfg defaults so the web UI always shows all
// ToneQuest settings from the very first power-on.
static void seed_tonequest_config()
{
  if (!storageAvailable || !STORAGE) return;

  File fr = STORAGE->open("/config.ini", FILE_READ);
  if (!fr) return;  // no file at all — save_config() will create it later
  bool found = false;
  char line[64];
  while (fr.available() && !found) {
    int len = 0;
    while (fr.available() && len < (int)sizeof(line) - 1) {
      char ch = fr.read();
      if (ch == '\n') break;
      if (ch == '\r') continue;  // strip CR
      line[len++] = ch;
    }
    line[len] = '\0';
    char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "[tonequest]", 11) == 0) { found = true; }
  }
  fr.close();

  if (found) {
    Serial.println("[CFG] [tonequest] section already present.");
    return;
  }

  // Append the section with current (default) values
  File fa = STORAGE->open("/config.ini", FILE_APPEND);
  if (!fa) { Serial.println("[CFG] seed_tonequest_config: cannot open for append"); return; }
  fa.println();
  fa.println("[tonequest]");
  fa.printf("high_score = %d\n",           cfg.tq_high_score);
  fa.printf("start_moves = %d\n",          cfg.tq_start_moves);
  fa.printf("flash_ms = %d\n",             cfg.tq_flash_ms);
  fa.printf("gap_ms = %d\n",               cfg.tq_gap_ms);
  fa.printf("tilt_percent = %d\n",         cfg.tq_tilt_percent);
  fa.close();
  Serial.println("[CFG] [tonequest] section seeded into config.ini.");
}

// ── Ensure [math] section exists in config.ini ────────────────────────────────
// Called once at boot after load_config(). Same contract as the other seeders:
// a config.ini written before "Math. Right?" shipped gets the block appended
// with the current (default) values, so the web editor shows every setting.
static void seed_math_config()
{
  if (!storageAvailable || !STORAGE) return;

  File fr = STORAGE->open("/config.ini", FILE_READ);
  if (!fr) return;  // no file at all — save_config() will create it later
  bool found = false;
  char line[64];
  while (fr.available() && !found) {
    int len = 0;
    while (fr.available() && len < (int)sizeof(line) - 1) {
      char ch = fr.read();
      if (ch == '\n') break;
      if (ch == '\r') continue;  // strip CR
      line[len++] = ch;
    }
    line[len] = '\0';
    char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "[math]", 6) == 0) { found = true; }
  }
  fr.close();

  if (found) {
    Serial.println("[CFG] [math] section already present.");
    return;
  }

  File fa = STORAGE->open("/config.ini", FILE_APPEND);
  if (!fa) { Serial.println("[CFG] seed_math_config: cannot open for append"); return; }
  fa.println();
  fa.println("[math]");
  fa.printf("high_score = %d\n",           cfg.mr_high_score);
  fa.printf("hard_high_score = %d\n",      cfg.mr_hard_high_score);
  fa.printf("seconds = %d\n",              cfg.mr_seconds);
  fa.printf("easy_max = %d\n",             cfg.mr_easy_max);
  fa.printf("hard_add_max = %d\n",         cfg.mr_hard_add_max);
  fa.printf("table_max = %d\n",            cfg.mr_table_max);
  fa.printf("tilt_percent = %d\n",         cfg.mr_tilt_percent);
  fa.printf("invert_tilt = %s\n",          cfg.mr_invert_tilt ? "true" : "false");
  fa.close();
  Serial.println("[CFG] [math] section seeded into config.ini.");
}

// ── Ensure [fighterjet] section exists in config.ini ──────────────────────────
// Called once at boot after load_config(). Same contract as the other seeders:
// a config.ini written before Fighter Jet shipped gets the block appended with
// the current (default) values, so every tunable is visible in the web editor
// from the very first power-on.
static void seed_fighterjet_config()
{
  if (!storageAvailable || !STORAGE) return;

  File fr = STORAGE->open("/config.ini", FILE_READ);
  if (!fr) return;  // no file at all — save_config() will create it later
  bool found = false;
  char line[64];
  while (fr.available() && !found) {
    int len = 0;
    while (fr.available() && len < (int)sizeof(line) - 1) {
      char ch = fr.read();
      if (ch == '\n') break;
      if (ch == '\r') continue;  // strip CR
      line[len++] = ch;
    }
    line[len] = '\0';
    char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "[fighterjet]", 12) == 0) { found = true; }
  }
  fr.close();

  if (found) {
    Serial.println("[CFG] [fighterjet] section already present.");
    return;
  }

  File fa = STORAGE->open("/config.ini", FILE_APPEND);
  if (!fa) { Serial.println("[CFG] seed_fighterjet_config: cannot open for append"); return; }
  fa.println();
  fa.println("[fighterjet]");
  fa.printf("high_score = %d\n",        cfg.fj_high_score);
  fa.printf("start_enemies = %d\n",     cfg.fj_start_enemies);
  fa.printf("enemies_per_round = %d\n", cfg.fj_per_round);
  fa.printf("max_enemies = %d\n",       cfg.fj_max_enemies);
  fa.printf("player_health = %d\n",     cfg.fj_health);
  fa.printf("enemy_health = %d\n",      cfg.fj_enemy_health);
  fa.printf("enemy_fire_distance = %d\n", cfg.fj_enemy_fire_dist);
  fa.printf("enemy_fire_interval = %d\n", cfg.fj_enemy_fire_interval);
  fa.printf("aim_assist_percent = %d\n",  cfg.fj_aim_percent);
  fa.printf("speed_percent = %d\n",       cfg.fj_speed_percent);
  fa.printf("shield_seconds = %d\n",      cfg.fj_shield_sec);
  fa.printf("shield_heal_percent = %d\n", cfg.fj_shield_heal_pct);
  fa.printf("shield_damage_reduction_percent = %d\n", cfg.fj_shield_block_pct);
  fa.printf("shield_cooldown_seconds = %d\n", cfg.fj_shield_cooldown_sec);
  fa.printf("turn_tilt_percent = %d\n", cfg.fj_turn_tilt_percent);
  fa.printf("fast_turn_tilt_percent = %d\n", cfg.fj_fast_tilt_percent);
  fa.printf("fire_tilt_percent = %d\n", cfg.fj_fire_tilt_percent);
  fa.printf("invert_turn = %s\n",       cfg.fj_invert_turn ? "true" : "false");
  fa.close();
  Serial.println("[CFG] [fighterjet] section seeded into config.ini.");
}

#if BOARD_HAS_JOYSTICK
// ── Ensure [joystick] section exists in config.ini ────────────────────────────
// Called once at boot after load_config(). Same contract as the game seeders:
// a card carrying a config.ini written before this feature shipped gets the
// block appended with the current (default) values, so every joystick tunable
// is visible in the web editor from the very first power-on rather than only
// appearing once something calls save_config().
//
// Compiled only where the feature exists, so an IMU board never writes a
// section it cannot act on.
static void seed_joystick_config()
{
  if (!storageAvailable || !STORAGE) return;

  File fr = STORAGE->open("/config.ini", FILE_READ);
  if (!fr) return;  // no file at all — save_config() will create it later
  bool found = false;
  char line[64];
  while (fr.available() && !found) {
    int len = 0;
    while (fr.available() && len < (int)sizeof(line) - 1) {
      char ch = fr.read();
      if (ch == '\n') break;
      if (ch == '\r') continue;  // strip CR
      line[len++] = ch;
    }
    line[len] = '\0';
    char *p = line;
    while (*p == ' ' || *p == '\t') p++;
    if (strncmp(p, "[joystick]", 10) == 0) { found = true; }
  }
  fr.close();

  if (found) {
    Serial.println("[CFG] [joystick] section already present.");
    return;
  }

  File fa = STORAGE->open("/config.ini", FILE_APPEND);
  if (!fa) { Serial.println("[CFG] seed_joystick_config: cannot open for append"); return; }
  fa.println();
  fa.println("[joystick]");
  fa.printf("extra_games = %s\n",       cfg.joy_extra_games ? "true" : "false");
  fa.printf("dead_zone_percent = %d\n", cfg.joy_dead_percent);
  fa.printf("edge_percent = %d\n",      cfg.joy_edge_percent);
  fa.printf("paddle_mode = %s\n",       cfg.joy_paddle_mode == JPM_POSITION ? "position" : "direction");
  fa.printf("invert_x = %s\n",          cfg.joy_invert_x ? "true" : "false");
  fa.printf("invert_y = %s\n",          cfg.joy_invert_y ? "true" : "false");
  fa.printf("mouse = %s\n",             cfg.joy_mouse ? "true" : "false");
  fa.printf("mouse_speed = %d\n",       cfg.joy_mouse_speed);
  fa.close();
  Serial.println("[CFG] [joystick] section seeded into config.ini.");
}
#endif

// ── Generate a random 6-digit PIN at boot ─────────────────────────────────────
// Web UI authorisation only; the AP hotspot is open and needs no key.
// A new PIN is produced on every power cycle — physical access to the screen
// is required to read it, so no fixed credential is ever embedded in firmware.
static void generate_ap_pin()
{
  randomSeed(esp_timer_get_time());   // seed from hardware µs counter
  uint32_t n = random(100000, 999999);
  snprintf(ap_pin, sizeof(ap_pin), "%06lu", (unsigned long)n);
  Serial.printf("[AP]  PIN generated: %s\n", ap_pin);
}

// ══════════════════════════════════════════════════════════════════════════════
//  RADIO HELPERS
// ══════════════════════════════════════════════════════════════════════════════

// Config mode as written to config.ini (lowercase keyword).
static const char *wifi_cfg_mode_name()
{
  switch (cfg.wifi_mode) {
    case WCFG_AP:  return "ap";
    case WCFG_OFF: return "off";
    default:       return "wifi";
  }
}

// Config mode as shown on screen.
static const char *wifi_cfg_mode_label()
{
  switch (cfg.wifi_mode) {
    case WCFG_AP:  return "AP";
    case WCFG_OFF: return "OFF";
    default:       return "WiFi";
  }
}

// True only while a time sync could realistically still land. AP has no uplink
// and OFF has no radio, so callers must not sit around waiting for NTP in those
// modes — see the alarm guard and the deep-sleep wake margin.
static bool wifi_ntp_possible()
{
  return (wifiMode == WM_STA || wifiMode == WM_CONNECTING);
}

// Halt the SNTP client. Left running it would keep re-arming a lwIP timeout and
// re-resolving the NTP host forever on a link that cannot carry the packets.
static void ntp_stop_client()
{
#if HAS_ESP_SNTP
  if (esp_sntp_enabled()) esp_sntp_stop();
#endif
  timeSynced = false;
}

// Power the radio all the way down. Used by OFF mode and between STA retries —
// an idle-but-associated radio still costs ~20 mA, a scanning one far more.
static void wifi_radio_down()
{
  stop_web_server();
  WiFi.setAutoReconnect(false);   // stop the core re-associating behind our back
  WiFi.softAPdisconnect(true);
  WiFi.disconnect(true, false);   // wifioff = true
  WiFi.mode(WIFI_OFF);
  wifiConnected = false;
}

// ── STA association attempt ──────────────────────────────────────────────────
// Non-blocking: begin() returns in a few ms and the IDF drives association in
// its own task. Nothing here scans, so LVGL is never stalled.
static void wifi_sta_begin()
{
  WiFi.persistent(false);         // don't rewrite NVS on every attempt
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(true);            // modem sleep between DTIM beacons
  WiFi.setAutoReconnect(true);
  wifi_last_reason = 0;
  wifi_sta_start   = millis();
  wifiMode         = WM_CONNECTING;
  WiFi.begin(cfg.wifi_ssid, cfg.wifi_password);
  // configTzTime sets the TZ env var AND starts SNTP in one call.
  // NTP delivers UTC; localtime_r converts to local using tz_string.
  configTzTime(cfg.tz_string, cfg.ntp_server);
  Serial.printf("[WiFi] STA attempt %u -> SSID '%s'\n",
                (unsigned)(wifi_fail_count + 1), cfg.wifi_ssid);
}

// Classify the last disconnect: true = the AP actively rejected our key, so
// retrying with the same credentials will fail exactly the same way every time.
// Deliberately narrow — ASSOC_FAIL / CONNECTION_FAIL are also thrown by flaky
// or congested routers, and treating those as "wrong password" would strand a
// perfectly good configuration in AP rescue. Those go down the normal backoff path.
static bool wifi_reason_is_auth(uint8_t r)
{
  switch (r) {
    case WIFI_REASON_AUTH_EXPIRE:              //   2
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:   //  15 — classic wrong PSK
    case WIFI_REASON_AUTH_FAIL:                // 202
    case WIFI_REASON_HANDSHAKE_TIMEOUT:        // 204
      return true;
    default:
      return false;
  }
}

// Runs in the WiFi event task — must not touch LVGL. Records the reason only.
static void wifi_event_cb(WiFiEvent_t event, WiFiEventInfo_t info)
{
  if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED)
    wifi_last_reason = info.wifi_sta_disconnected.reason;
}

// Hotspot diagnostics, Serial only (same event task, same no-LVGL rule).
// A client that joins but never gets an address shows up here as
// "client joined" with no "lease" line after it — which separates a DHCP
// problem on the clock from a phone that never associated at all.
static void wifi_ap_diag_cb(WiFiEvent_t event, WiFiEventInfo_t info)
{
  switch (event) {
    case ARDUINO_EVENT_WIFI_AP_STACONNECTED: {
      const uint8_t *m = info.wifi_ap_staconnected.mac;
      Serial.printf("[WiFi/AP] client joined   %02X:%02X:%02X:%02X:%02X:%02X  aid=%d\n",
                    m[0], m[1], m[2], m[3], m[4], m[5], info.wifi_ap_staconnected.aid);
      break;
    }
    case ARDUINO_EVENT_WIFI_AP_STAIPASSIGNED: {
      const uint8_t *m = info.wifi_ap_staipassigned.mac;
      Serial.printf("[WiFi/AP] DHCP lease      %02X:%02X:%02X:%02X:%02X:%02X  -> " IPSTR "\n",
                    m[0], m[1], m[2], m[3], m[4], m[5],
                    IP2STR(&info.wifi_ap_staipassigned.ip));
      break;
    }
    case ARDUINO_EVENT_WIFI_AP_STADISCONNECTED: {
      const uint8_t *m = info.wifi_ap_stadisconnected.mac;
      Serial.printf("[WiFi/AP] client left     %02X:%02X:%02X:%02X:%02X:%02X  reason=%d\n",
                    m[0], m[1], m[2], m[3], m[4], m[5], info.wifi_ap_stadisconnected.reason);
      break;
    }
    default: break;
  }
}

// ══════════════════════════════════════════════════════════════════════════════
//  GIF ASSET DOWNLOADER
//  Fetches the stock animations from the project's GitHub repo into
//  /cruzr_emotions on the active storage (SD card or internal flash).
//
//  Rules:
//    • A file that already exists is NEVER touched, whatever its size — a user
//      may have swapped in their own animation under the same name.
//    • STA mode with a live link only. The AP hotspot has no uplink.
//    • Runs in its own FreeRTOS task: a TLS download of a few MB would freeze
//      LVGL and trip the watchdog if it ran from the UI loop.
//    • Each file goes to <name>.gif.tmp first, is checked (HTTP 200, complete,
//      "GIF8" header) and only then renamed, so a dropped connection can never
//      leave a half-written .gif that LVGL would try to decode.
//    • Triggered by the web button (/assets/download) and automatically once per
//      WiFi connection when something is missing — which is how a firmware update
//      that adds a new GIF picks it up on the next reboot or WiFi re-enable.
//
//  TLS note: the server certificate is NOT validated (setInsecure) — there is no
//  CA bundle in the sketch. The payload checks above stop a broken download from
//  being installed, but not a deliberate man-in-the-middle; the files are only
//  ever fed to the GIF decoder, never executed.
//
//  When you add a GIF_*_PATH define, add it to ASSET_GIFS as well.
// ══════════════════════════════════════════════════════════════════════════════
#define ASSET_BASE_URL \
  "https://raw.githubusercontent.com/andreimagic/ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock/" \
  "refs/heads/main/sd_card_root/cruzr_emotions/"

static const char *const ASSET_GIFS[] = {
  GIF_SMILE_PATH, GIF_SLEEP_PATH, GIF_SAD_PATH, GIF_JOY_PATH,
  GIF_ALARM_PATH, GIF_TIMER_PATH, GIF_BIRTHDAY_PATH, GIF_CHRISTMAS_PATH
};
#define ASSET_GIF_COUNT      ((int)(sizeof(ASSET_GIFS) / sizeof(ASSET_GIFS[0])))
#define ASSET_AUTO_COOLDOWN  300000UL   // ms between automatic attempts after one ran
#define ASSET_MIN_HEAP       45000      // largest free block TLS needs to set up

static volatile bool asset_running = false;
static volatile int  asset_total   = 0;   // files this run set out to fetch
static volatile int  asset_done    = 0;   // fetched OK
static volatile int  asset_failed  = 0;
static char          asset_current[40] = "";
static char          asset_msg[120]    = "";   // last result, shown on the web page
static uint32_t      asset_last_auto_ms = 0;
static bool          asset_auto_tried   = false;

static const char *asset_basename(const char *lvgl_path)
{
  const char *sl = strrchr(lvgl_path, '/');
  return sl ? sl + 1 : lvgl_path;
}

static String asset_fs_path(int i)
{
  return String(GIF_DIR_FS) + "/" + asset_basename(ASSET_GIFS[i]);
}

static int assets_count_missing()
{
  if (!storageAvailable || !STORAGE) return 0;
  int n = 0;
  for (int i = 0; i < ASSET_GIF_COUNT; i++)
    if (!STORAGE->exists(asset_fs_path(i))) n++;
  return n;
}

// Downloads one file. On failure `err` says why and nothing is left behind.
static bool asset_fetch_one(const String &url, const String &final_path,
                            char *err, size_t errlen)
{
  String tmp = final_path + ".tmp";
  if (STORAGE->exists(tmp)) STORAGE->remove(tmp);

  WiFiClientSecure client;
  client.setInsecure();                       // see TLS note above
  HTTPClient http;
  http.setConnectTimeout(10000);
  http.setTimeout(20000);
  http.setUserAgent("ESP32-Clock");
  if (!http.begin(client, url)) { snprintf(err, errlen, "could not open connection"); return false; }

  int code = http.GET();
  if (code != HTTP_CODE_OK) {
    if (code > 0) snprintf(err, errlen, "HTTP %d", code);
    else          snprintf(err, errlen, "%s", http.errorToString(code).c_str());
    http.end();
    return false;
  }

  int len = http.getSize();                   // -1 when the server streams chunked
  if (storageIsInternal && len > 0 && (uint64_t)len + 16384 > storage_free_bytes()) {
    snprintf(err, errlen, "not enough free space on internal flash");
    http.end();
    return false;
  }

  File f = STORAGE->open(tmp, FILE_WRITE);
  if (!f) { snprintf(err, errlen, "cannot create file"); http.end(); return false; }
  int written = http.writeToStream(&f);
  f.close();
  http.end();

  bool ok = (written > 100) && (len <= 0 || written == len);
  if (!ok) {
    snprintf(err, errlen, "download incomplete (%d of %d bytes)", written, len);
  } else {
    uint8_t hdr[4] = {0};
    File r = STORAGE->open(tmp, FILE_READ);
    if (r) { r.read(hdr, 4); r.close(); }
    if (memcmp(hdr, "GIF8", 4) != 0) { ok = false; snprintf(err, errlen, "not a GIF file"); }
  }
  if (ok && !STORAGE->rename(tmp, final_path)) { ok = false; snprintf(err, errlen, "rename failed"); }
  if (!ok && STORAGE->exists(tmp)) STORAGE->remove(tmp);
  return ok;
}

static void assets_task(void *arg)
{
  if (arg) vTaskDelay(pdMS_TO_TICKS(3000));   // automatic run: let NTP / web server settle first

  if (!STORAGE->exists(GIF_DIR_FS)) STORAGE->mkdir(GIF_DIR_FS);

  int  done = 0, failed = 0;
  char first_err[80] = "";
  for (int i = 0; i < ASSET_GIF_COUNT; i++) {
    String fs_path = asset_fs_path(i);
    if (STORAGE->exists(fs_path)) continue;   // never overwrite, regardless of size

    const char *name = asset_basename(ASSET_GIFS[i]);
    strncpy(asset_current, name, sizeof(asset_current) - 1);
    asset_current[sizeof(asset_current) - 1] = '\0';

    char err[64] = "";
    if (WiFi.status() != WL_CONNECTED) {
      snprintf(err, sizeof(err), "WiFi connection lost");
      failed++; asset_failed = failed;
      if (!first_err[0]) snprintf(first_err, sizeof(first_err), "%s: %s", name, err);
      break;
    }
    Serial.printf("[ASSET] downloading %s\n", name);
    if (asset_fetch_one(String(ASSET_BASE_URL) + name, fs_path, err, sizeof(err))) {
      done++; asset_done = done;
      Serial.printf("[ASSET]   %s OK\n", name);
    } else {
      failed++; asset_failed = failed;
      Serial.printf("[ASSET]   %s FAILED: %s\n", name, err);
      if (!first_err[0]) snprintf(first_err, sizeof(first_err), "%s: %s", name, err);
    }
    vTaskDelay(pdMS_TO_TICKS(50));
  }

  if (failed == 0) snprintf(asset_msg, sizeof(asset_msg), "Done - %d GIF(s) downloaded.", done);
  else             snprintf(asset_msg, sizeof(asset_msg), "Downloaded %d, failed %d (%s).", done, failed, first_err);
  Serial.printf("[ASSET] %s\n", asset_msg);
  asset_current[0] = '\0';
  asset_running = false;
  vTaskDelete(nullptr);
}

// 0 = started, 1 = already running, 2 = no WiFi/internet (STA only), 3 = no storage,
// 4 = nothing missing, 5 = low memory, 6 = task could not be created
static int assets_start(bool automatic)
{
  if (asset_running)                                         return 1;
  if (wifiMode != WM_STA || WiFi.status() != WL_CONNECTED)   return 2;
  if (!storageAvailable || !STORAGE)                         return 3;
  int missing = assets_count_missing();
  if (missing == 0) { snprintf(asset_msg, sizeof(asset_msg), "All GIFs already present."); return 4; }
  if (ESP.getMaxAllocHeap() < ASSET_MIN_HEAP)                return 5;

  asset_total   = missing;
  asset_done    = 0;
  asset_failed  = 0;
  asset_msg[0]  = '\0';
  asset_running = true;
  if (xTaskCreate(assets_task, "assets", 12288, automatic ? (void *)1 : nullptr, 1, nullptr) != pdPASS) {
    asset_running = false;
    return 6;
  }
  return 0;
}

// Called on every successful WiFi connection. Cheap when nothing is missing
// (a handful of exists() calls); otherwise one download attempt, then at most
// one more per ASSET_AUTO_COOLDOWN so a flapping link cannot hammer GitHub.
static void assets_auto_check()
{
  if (!storageAvailable || !STORAGE) return;
  int missing = assets_count_missing();
  if (missing == 0) { Serial.println("[ASSET] all GIFs present - nothing to download"); return; }
  if (asset_auto_tried && (millis() - asset_last_auto_ms) < ASSET_AUTO_COOLDOWN) {
    Serial.printf("[ASSET] %d GIF(s) missing - automatic retry held back (cooldown)\n", missing);
    return;
  }
  asset_auto_tried   = true;
  asset_last_auto_ms = millis();
  Serial.printf("[ASSET] %d GIF(s) missing - starting one-time download\n", missing);
  int r = assets_start(true);
  if (r != 0) Serial.printf("[ASSET] automatic download not started (code %d)\n", r);
}

static String assets_page_note()
{
  String n = "Missing: ";
  n += String(assets_count_missing());
  n += " of ";
  n += String(ASSET_GIF_COUNT);
  n += " GIFs. Existing files are never overwritten, even if you replaced them with your own.";
  if (wifiMode != WM_STA)
    n += " <b>Unavailable in hotspot (AP) mode</b> &mdash; needs a WiFi connection with internet.";
  else
    n += " Also runs automatically after each WiFi connect when a GIF is missing.";
  return n;
}

// ── AP hotspot ───────────────────────────────────────────────────────────────
// Reached either by user choice (cfg.wifi_mode == WCFG_AP) or as the credential
// rescue path when STA authentication keeps being rejected.
static void start_ap_mode()
{
  ntp_stop_client();              // no uplink here — NTP can never succeed
  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  WiFi.disconnect(true, false);
  WiFi.mode(WIFI_AP);

  // Name the hotspot after the radio's own MAC so several units in one house
  // stay tellable apart, e.g. "ESP32-Clock-8AF8A5". The suffix is the same three
  // bytes the IDF uses for its own "ESP_xxxxxx" default name.
  // Read the MAC from eFuse rather than the AP interface: softAPmacAddress()
  // queries a netif that does not exist until softAP() runs a few lines below,
  // and returns all zeros before then. esp_read_mac() is independent of WiFi
  // state and yields the same three bytes the IDF uses for "ESP_xxxxxx".
  uint8_t apmac[6] = {0};
  if (esp_read_mac(apmac, ESP_MAC_WIFI_SOFTAP) == ESP_OK)
    snprintf(ap_ssid, sizeof(ap_ssid), "ESP32-Clock-%02X%02X%02X",
             apmac[3], apmac[4], apmac[5]);

  // Deliberately OPEN — no WPA2 passphrase. Joining the hotspot is meant to be
  // frictionless; ap_pin is not a WiFi key, it authorises the mutating web
  // routes (/config, /settime, /reboot) only.
  //
  // Do NOT pass ap_pin here as the second argument: softAP() rejects any
  // passphrase shorter than 8 chars and returns false *before* applying the
  // SSID, which would silently leave the IDF's default "ESP_xxxxxx" open AP
  // broadcasting instead of this one.
  bool ap_ok = WiFi.softAP(ap_ssid);
  if (!ap_ok)
    Serial.println("[WiFi] *** softAP() refused the config — check the SSID ***");

  // Read the name back from the radio rather than trusting what we asked for.
  String live = WiFi.softAPSSID();
  if (live.length()) strncpy(ap_ssid, live.c_str(), sizeof(ap_ssid) - 1);
  ap_ssid[sizeof(ap_ssid) - 1] = '\0';

  wifiMode      = WM_AP;
  wifiConnected = false;
  Serial.printf("[WiFi] AP started. SSID=%s  IP=%s  (open — PIN guards web writes)\n",
                ap_ssid, WiFi.softAPIP().toString().c_str());
  {
    wifi_power_t txp = WiFi.getTxPower();
    esp_netif_dhcp_status_t dh = ESP_NETIF_DHCP_INIT;
    esp_netif_t *ap_if = esp_netif_get_handle_from_ifkey("WIFI_AP_DEF");
    if (ap_if) esp_netif_dhcps_get_status(ap_if, &dh);
    Serial.printf("[WiFi] AP channel=%d  tx=%.1f dBm  DHCP server=%s\n",
                  WiFi.channel(), (int)txp / 4.0f,
                  dh == ESP_NETIF_DHCP_STARTED ? "running" : "NOT running");
  }
  start_web_server();
  wifi_timer_sync_to_mode();
}

// ── HTTP web server ───────────────────────────────────────────────────────────
// Routes:
//   GET  /        — dark-themed editor; textarea with masked wifi password,
//                   date/time setter, PIN input required for all mutations
//   POST /config  — validates PIN, saves config.ini, applies settings
//   POST /settime — validates PIN, applies date+time immediately to RTC
//   POST /reboot  — validates PIN, reboots the ESP32
//   POST /assets/download — validates PIN, downloads missing GIFs from GitHub (STA only)
//   GET  /assets/status   — progress of that download (read-only)
//   GET  /log     — streams last_seen.txt as plain-text download (read-only)
//   GET  /bingo   — printable bingo ticket sheet, generated in-browser (read-only)
//
// Runs identically in both STA and AP mode.
// May be started and stopped repeatedly as the radio comes and goes, so the
// route table is built exactly once — WebServer::on() appends to a linked list
// and would leak a full set of handlers on every restart otherwise.
// ── /bingo page ───────────────────────────────────────────────────────────────
// A self-contained printable bingo-ticket sheet. Everything (layout + ticket
// generation) runs client-side in the browser, so the ESP32 just serves this
// one static blob straight out of flash via send_P() — no String building, no
// heap churn, no per-request CPU. Fresh tickets on every load, plus a "New
// cards" button that re-rolls without touching the device at all.
//
// Tickets are UK/housie style to match the 1-90 caller in the Bingo! app:
// 3 rows x 9 columns, 15 numbers, exactly 5 per row, each column holding only
// its own decade (col 1 = 1-9 ... col 9 = 80-90) with 1-3 numbers in it.
// Column counts are drawn first (all start at 1, the remaining 6 distributed
// with a cap of 3), then rows are assigned emptiest-first so every row lands
// on exactly 5. A fixed known-valid layout is kept as a fallback so a pumped
// RNG can never produce a malformed ticket.
//
// Print notes: the page is light-themed on screen so what you see is what you
// print, grid lines are real borders (mobile browsers print background colours
// off by default), and each ticket carries page-break-inside:avoid so a ticket
// spills whole onto page 2 rather than being sliced in half.
static const char BINGO_PAGE[] PROGMEM = R"HTML(<!DOCTYPE html><html><head>
<meta charset='utf-8'>
<meta name='viewport' content='width=device-width,initial-scale=1'>
<title>Bingo Cards</title>
<style>
*{box-sizing:border-box;margin:0;padding:0}
body{font:14px/1.4 sans-serif;background:#fff;color:#000;padding:6mm}
.bar{max-width:190mm;margin:0 auto 6mm;display:flex;flex-wrap:wrap;gap:6px;align-items:center}
.bar span{font-size:12px;color:#555;margin-right:2px}
.b{padding:8px 12px;border:1px solid #bbb;border-radius:6px;background:#f2f2f2;
   color:#000;font-size:13px;cursor:pointer;font-family:inherit}
.b.on{background:#1a7f64;border-color:#1a7f64;color:#fff;font-weight:600}
.b.act{background:#1f6feb;border-color:#1f6feb;color:#fff;font-weight:600}
.sheet{max-width:190mm;margin:0 auto}
.ticket{page-break-inside:avoid;break-inside:avoid}
.lbl{font-size:8pt;letter-spacing:1px;margin-bottom:1mm}
table{border-collapse:collapse;width:100%;table-layout:fixed}
td{border:1.2pt solid #000;text-align:center;font-weight:700;padding:0}
.d4 td{height:16mm;font-size:20pt}
.d6 td{height:11mm;font-size:15pt}
.d8 td{height:8mm;font-size:11pt}
.d4 .ticket{margin-bottom:6mm}
.d6 .ticket{margin-bottom:5mm}
.d8 .ticket{margin-bottom:4mm}
@page{size:A4 portrait;margin:10mm}
@media print{
  .noprint{display:none!important}
  body{padding:0}
  .sheet{max-width:none}
}
</style></head><body class='d6'>
<div class='bar noprint'>
  <span>Tickets per page:</span>
  <button class='b' id='n4' onclick='setN(4)'>4</button>
  <button class='b on' id='n6' onclick='setN(6)'>6</button>
  <button class='b' id='n8' onclick='setN(8)'>8</button>
  <button class='b act' onclick='build()'>New cards</button>
  <button class='b act' onclick='window.print()'>Print</button>
</div>
<div class='sheet' id='sheet'></div>
<script>
var N=6;

/* Fixed known-valid mask: rows 5/5/5, every column 1-3 numbers, total 15.
   Only ever used if the random generator somehow fails to converge. */
var FALLBACK=[[1,0,1,1,0,1,1,0,0],
              [1,1,0,1,1,0,0,1,0],
              [0,1,1,0,1,1,0,0,1]];

function setN(n){
  N=n;
  document.body.className='d'+n;
  var ids=[4,6,8];
  for(var i=0;i<3;i++){
    document.getElementById('n'+ids[i]).className=(ids[i]===n)?'b on':'b';
  }
  build();
}

/* Column counts: all start at 1 (=9), distribute the remaining 6, cap 3. */
function counts(){
  var c=[1,1,1,1,1,1,1,1,1],extra=6;
  while(extra>0){var i=Math.floor(Math.random()*9);if(c[i]<3){c[i]++;extra--;}}
  return c;
}

/* Place each column's numbers into rows, filling the emptiest rows first so
   all three rows land on exactly 5. Returns null if it paints itself in. */
function mask(c){
  var m=[[0,0,0,0,0,0,0,0,0],[0,0,0,0,0,0,0,0,0],[0,0,0,0,0,0,0,0,0]];
  var left=[5,5,5];
  var cols=[0,1,2,3,4,5,6,7,8];
  cols.sort(function(a,b){return c[b]-c[a];});
  for(var i=0;i<9;i++){
    var col=cols[i],n=c[col];
    var rows=[0,1,2];
    rows.sort(function(a,b){
      if(left[b]!==left[a])return left[b]-left[a];
      return Math.random()-0.5;
    });
    for(var k=0;k<n;k++){
      var r=rows[k];
      if(left[r]<=0)return null;
      m[r][col]=1;left[r]--;
    }
  }
  if(left[0]||left[1]||left[2])return null;
  return m;
}

/* Build one ticket: pick the layout, then draw each column's numbers from its
   own decade and sort them top-to-bottom (as on a real ticket). */
function ticket(){
  var m=null;
  for(var a=0;a<200&&!m;a++)m=mask(counts());
  if(!m)m=FALLBACK;
  var g=[[],[],[]];
  for(var col=0;col<9;col++){
    var lo=(col===0)?1:col*10;
    var hi=(col===8)?90:col*10+9;
    var pool=[];
    for(var v=lo;v<=hi;v++)pool.push(v);
    for(var i=pool.length-1;i>0;i--){
      var j=Math.floor(Math.random()*(i+1));
      var t=pool[i];pool[i]=pool[j];pool[j]=t;
    }
    var need=0;
    for(var r=0;r<3;r++)if(m[r][col])need++;
    var pick=pool.slice(0,need);
    pick.sort(function(a,b){return a-b;});
    var k=0;
    for(var r=0;r<3;r++)g[r][col]=m[r][col]?pick[k++]:0;
  }
  return g;
}

function build(){
  var out='';
  for(var t=0;t<N;t++){
    var g=ticket();
    out+="<div class='ticket'><div class='lbl'>TICKET "+(t+1)+"</div><table>";
    for(var r=0;r<3;r++){
      out+='<tr>';
      for(var c=0;c<9;c++)out+='<td>'+(g[r][c]?g[r][c]:'')+'</td>';
      out+='</tr>';
    }
    out+='</table></div>';
  }
  document.getElementById('sheet').innerHTML=out;
}

build();
</script></body></html>)HTML";

// ══════════════════════════════════════════════════════════════════════════════
//  WEB FILE MANAGER
//  Flat recursive listing with download / delete / upload, all on STORAGE, so
//  it works the same on an SD card and on internal flash.
// ══════════════════════════════════════════════════════════════════════════════

// One table row per file, plus a <option> per directory for the upload target.
// File::name() is only the basename in core 3.x, so path() is what gets shown
// and round-tripped back as ?path=. Depth is capped so a corrupt directory
// chain cannot recurse forever.
//
// Handle budget — this is what sets FILES_MAX_DEPTH. One directory handle stays
// open per level on the stack, plus a transient file handle while iterating, and
// the LVGL GIF decoder holds another for as long as an animation is playing. SD
// is mounted with the library default of 5 slots, so the worst case must fit:
//
//     (depth + 1) dir handles  +  1 file  +  1 GIF  <=  5   ->  depth <= 2
//
// Raising max_files instead would cost ~4KB of heap per slot (each carries an
// FF_MAX_SS sector cache), which the C6 cannot spare. Exceeding the budget is
// not a clean failure: openNextFile() simply returns an invalid File, which is
// indistinguishable from the end of a directory, so the listing would quietly
// lose files. `deeper` is set when the cap stops a descent, so the page can say
// so out loud instead.
#define FILES_MAX_DEPTH 2

static void files_walk(const String &dir, int depth,
                       String &rows, String &dirOpts,
                       uint32_t &count, uint64_t &bytes, bool &deeper)
{
  if (!STORAGE) return;
  if (depth > FILES_MAX_DEPTH) { deeper = true; return; }

  File d = STORAGE->open(dir.c_str());
  if (!d) return;
  if (!d.isDirectory()) { d.close(); return; }

  File f = d.openNextFile();
  while (f) {
    String full = f.path() ? String(f.path()) : String();
    bool   isdir = f.isDirectory();
    uint32_t sz = isdir ? 0 : (uint32_t)f.size();
    f.close();

    if (full.length()) {
      if (isdir) {
        dirOpts += F("<option value='");
        dirOpts += html_escape(full);
        dirOpts += F("'>");
        dirOpts += html_escape(full);
        dirOpts += F("</option>");
        files_walk(full, depth + 1, rows, dirOpts, count, bytes, deeper);
      } else {
        count++;
        bytes += sz;
        String esc = html_escape(full);
        rows += F("<tr><td class='fn'>");
        rows += esc;
        rows += F("</td><td class='sz'>");
        rows += String(sz);
        rows += F("</td><td class='ac'>"
                  "<button class='mini dl' data-p='");
        rows += esc;
        rows += F("'>&#x2B07;</button>"
                  "<button class='mini rm' data-p='");
        rows += esc;
        rows += F("'>&#x2716;</button></td></tr>");
      }
    }
    f = d.openNextFile();
  }
  d.close();
}

// ── Upload state ─────────────────────────────────────────────────────────────
// The upload handler is called repeatedly as the body streams, so its progress
// has to live outside the callback. Reset on every UPLOAD_FILE_START.
static File     up_file;
static String   up_path;
static String   up_error;
static bool     up_failed  = false;
static int      up_code    = 400;
static uint64_t up_written = 0;
static uint64_t up_budget  = 0;

static void files_upload_handler()
{
  HTTPUpload &u = web_server.upload();

  if (u.status == UPLOAD_FILE_START) {
    up_failed = false; up_error = ""; up_path = ""; up_written = 0; up_code = 400;

    // The PIN is checked HERE, before a single byte is written, and it must
    // arrive as a QUERY argument. Multipart form fields are not visible to
    // arg() until the entire body has been parsed (WebServer Parsing.cpp
    // rebuilds _currentArgs from _postArgs only at the end), which would mean
    // writing the whole file to flash before discovering the PIN was wrong.
    if (web_server.arg("pin") != String(ap_pin)) {
      up_failed = true; up_code = 403; up_error = F("Wrong PIN."); return;
    }
    if (!storageAvailable) {
      up_failed = true; up_error = F("No storage mounted."); return;
    }
    // Writing over a file the GIF decoder may still hold open risks corrupting
    // the FAT. Cheap to avoid: refuse while any overlay is on screen.
    if (overlay_cont) {
      up_failed = true; up_error = F("Close the screen on the device first."); return;
    }

    String dir = web_server.hasArg("dir") ? web_server.arg("dir") : String("/");
    if (dir.length() == 0) dir = "/";
    if (dir.length() > 1 && dir.endsWith("/")) dir.remove(dir.length() - 1);

    // Only the basename is honoured — some browsers send a full client path.
    String base = u.filename;
    int s1 = base.lastIndexOf('/'), s2 = base.lastIndexOf('\\');
    int cut = s1 > s2 ? s1 : s2;
    if (cut >= 0) base = base.substring(cut + 1);
    if (base.length() == 0) {
      up_failed = true; up_error = F("No filename."); return;
    }

    up_path = (dir == "/") ? ("/" + base) : (dir + "/" + base);
    if (!path_is_safe(up_path)) {
      up_failed = true; up_error = F("Unsafe path."); return;
    }

    // Content-Length covers the whole multipart body, so it is an upper bound
    // on the file rather than its size — good enough to refuse an obviously
    // oversized upload up front. The running check below is the real guard.
    const uint64_t MARGIN = 16 * 1024;   // leave headroom for FAT metadata
    uint64_t freeb = storage_free_bytes();
    up_budget = freeb > MARGIN ? freeb - MARGIN : 0;

    uint64_t clen = (uint64_t)web_server.header("Content-Length").toInt();
    if (clen && clen > up_budget) {
      up_failed = true;
      up_error  = F("Not enough free space for that file.");
      return;
    }

    // FFat does not create parent directories on write, so the folder must
    // already exist. FILE_WRITE truncates, which is what an overwrite wants.
    up_file = STORAGE->open(up_path.c_str(), FILE_WRITE);
    if (!up_file) {
      up_failed = true;
      up_error  = F("Cannot create file — does that folder exist?");
    }
  }

  else if (u.status == UPLOAD_FILE_WRITE) {
    if (up_failed || !up_file) return;
    if (up_written + u.currentSize > up_budget) {
      up_file.close();
      STORAGE->remove(up_path.c_str());
      up_failed = true;
      up_error  = F("Ran out of space — partial file removed.");
      return;
    }
    if (up_file.write(u.buf, u.currentSize) != u.currentSize) {
      up_file.close();
      STORAGE->remove(up_path.c_str());
      up_failed = true;
      up_error  = F("Write failed — partial file removed.");
      return;
    }
    up_written += u.currentSize;
  }

  else if (u.status == UPLOAD_FILE_END) {
    if (up_file) up_file.close();
  }

  else if (u.status == UPLOAD_FILE_ABORTED) {
    if (up_file) up_file.close();
    if (!up_failed && up_path.length()) STORAGE->remove(up_path.c_str());
    up_failed = true;
    up_error  = F("Upload aborted.");
  }
}

static void start_web_server()
{
  if (webServerRunning) return;
  if (webRoutesRegistered) {          // routes already built — just re-listen
    web_server.begin();
    webServerRunning = true;
    Serial.println("[WEB] HTTP server restarted on port 80");
    return;
  }

  // ── GET / — config editor page ───────────────────────────────────────────
  web_server.on("/", HTTP_GET, []() {

    // Read config.ini from whichever backend mounted at boot
    String cfg_text;
    if (STORAGE) {
      File f = STORAGE->open("/config.ini", FILE_READ);
      if (f) { while (f.available()) cfg_text += (char)f.read(); f.close(); }
    }

    // ── Mask the wifi password line before sending to browser ───────────────
    // Replace "password = <anything>" with a fixed placeholder so the real
    // credential is never transmitted over HTTP.  The POST handler only
    // writes a new password when the placeholder is absent.
    String cfg_display = cfg_text;
    {
      int idx = cfg_display.indexOf("password = ");
      if (idx >= 0) {
        int eol = cfg_display.indexOf('\n', idx);
        if (eol < 0) eol = cfg_display.length();
        cfg_display = cfg_display.substring(0, idx)
                    + "password = ••••••••"
                    + cfg_display.substring(eol);
      }
    }

    // Escape HTML special chars so the textarea renders correctly
    cfg_display.replace("&", "&amp;");
    cfg_display.replace("<", "&lt;");
    cfg_display.replace(">", "&gt;");

    // Build current local time string for the datetime-local input default
    char dt_buf[20] = "";
    {
      time_t now = time(nullptr);
      struct tm tm_local;
      localtime_r(&now, &tm_local);
      if (now > 1735689600UL)   // only if RTC looks valid
        snprintf(dt_buf, sizeof(dt_buf), "%04d-%02d-%02dT%02d:%02d",
                 tm_local.tm_year + 1900, tm_local.tm_mon + 1, tm_local.tm_mday,
                 tm_local.tm_hour, tm_local.tm_min);
    }

    String ip  = (wifiMode == WM_STA) ? WiFi.localIP().toString()
                                      : WiFi.softAPIP().toString();
    String url = (wifiMode == WM_STA) ? String(mdns_url())
                                      : String("http://192.168.4.1");

    String html =
      F("<!DOCTYPE html><html><head>"
        "<meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>ESP32 Clock</title>"
        "<style>"
        "*{box-sizing:border-box;margin:0;padding:0}"
        "body{font:14px/1.5 sans-serif;background:#0d1117;color:#c9d1d9;"
             "padding:16px;max-width:520px;margin:0 auto}"
        "h2{color:#79c0ff;margin-bottom:10px;font-size:17px}"
        ".info{background:#161b22;border:1px solid #30363d;border-radius:6px;"
              "padding:8px 12px;margin-bottom:10px;font-size:12px;color:#8b949e}"
        ".info b{color:#79c0ff}"
        ".card{background:#161b22;border:1px solid #30363d;border-radius:8px;"
              "padding:12px;margin-bottom:10px}"
        "label{font-size:11px;color:#8b949e;display:block;margin-bottom:4px}"
        "textarea{width:100%;height:280px;font:12px/1.4 monospace;"
                 "background:#0d1117;color:#7ee787;"
                 "border:1px solid #30363d;border-radius:6px;padding:8px;resize:vertical}"
        "input[type=password],input[type=datetime-local]{"
          "width:100%;padding:8px 10px;background:#0d1117;color:#c9d1d9;"
          "border:1px solid #30363d;border-radius:6px;font-size:13px;"
          "margin-bottom:8px}"
        "input[type=password]{letter-spacing:2px}"
        ".pin-row{display:flex;gap:8px;align-items:flex-end;margin-bottom:4px}"
        ".pin-row input{flex:1;margin-bottom:0}"
        ".row{display:flex;gap:8px;margin-top:10px}"
        ".btn{flex:1;padding:10px;border:none;border-radius:6px;font-size:14px;"
             "cursor:pointer;font-weight:600;text-align:center;text-decoration:none;"
             "display:flex;align-items:center;justify-content:center}"
        ".save{background:#238636;color:#fff}"
        ".reboot{background:#b62324;color:#fff}"
        ".log{background:#1f6feb;color:#fff}"
        ".time-btn{background:#6e40c9;color:#fff}"
        ".bingo{background:#1a7f64;color:#fff}"
        ".files{background:#8957e5;color:#fff}"
        ".assets{background:#0969da;color:#fff}"
        ".note{font-size:11px;color:#8b949e;margin-top:8px}"
        ".err{color:#f85149;font-size:12px;margin-top:6px;display:none}"
        "hr{border:none;border-top:1px solid #30363d;margin:10px 0}"
        "</style></head><body>"
        "<h2>&#x23F0; ESP32 Clock</h2>"
        "<div class='info'><b>IP:</b> ");
    html += ip;
    // html += F(" &nbsp; <b>URL:</b> ");
    // html += url;
    html += F(" &nbsp; <b>User Manual:</b> "
        "<a href='https://andreimagic.github.io/ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock/user-manual.html'"
           " target='_blank' rel='noopener' style='color:#79c0ff'>View on GitHub</a>"
        "</div>"

        // ── PIN field (shared across all actions) ─────────────────────────
        "<div class='card'>"
        "<label>&#x1F511; Device PIN &mdash; shown on the clock screen</label>"
        "<input type='password' id='pin' inputmode='numeric' maxlength='6'"
               " placeholder='6-digit PIN' autocomplete='off'>"
        "</div>"

        // ── config.ini editor ─────────────────────────────────────────────
        "<div class='card'>"
        "<label>config.ini &mdash; edit and tap Save to apply</label>"
        "<div style='font-size:12px;opacity:.7;margin:-6px 0 6px'>stored on: ");
    html += storage_label();
    html += F("</div>"
        "<textarea id='cfg'>");
    html += cfg_display;
    html += F("</textarea>"
        "<p class='note'>WiFi password shown as &bull;&bull;&bull;&bull;&bull;&bull;&bull;&bull; &mdash;"
        " type a new value to change it, leave as-is to keep current.</p>"
        "<p class='note'>Alarm, timer, menu &amp; birthday changes apply immediately."
        " WiFi / NTP / TZ changes need a reboot.</p>"
        "<p class='note'>[wifi] mode = <b>wifi</b> (join your network) &middot;"
        " <b>ap</b> (hotspot only, no NTP) &middot; <b>off</b> (airplane mode).</p>"
        "<div class='row'>"
        "<button class='btn save' onclick='doSave()'>&#x1F4BE; Save &amp; Reload</button>"
        "<a class='btn log' href='/log'>&#x1F4CB; Download Log</a>"
        "</div>"
        "<p class='err' id='cfg-err'></p>"
        "</div>"

        // ── Bingo ticket sheet ────────────────────────────────────────────
        "<div class='card'>"
        "<label>&#x1F3B2; Printable bingo tickets &mdash; new set every time</label>"
        "<div class='row'>"
        "<a class='btn bingo' href='/bingo' target='_blank' rel='noopener'>"
        "&#x1F3AB; Bingo Cards</a>"
        "</div>"
        "<p class='note'>Opens a printable sheet of 3&times;9 tickets (1&ndash;90) to pair"
        " with the Bingo! app. Choose 4, 6 or 8 per page, then use your browser's"
        " Share &rarr; Print.</p>"
        "</div>"

        // ── File manager ──────────────────────────────────────────────────
        "<div class='card'>"
        "<label>&#x1F5C2; Files &mdash; view, download, delete and upload</label>"
        "<div class='row'>"
        "<a class='btn files' href='/files'>&#x1F4C1; Manage Files</a>"
        "</div>"
        "<p class='note'>Browse everything on the active storage. Uploads are"
        " refused if the file will not fit.</p>"
        "</div>"

        // ── GIF assets ────────────────────────────────────────────────────
        "<div class='card'>"
        "<label>&#x1F39E; GIF animations &mdash; download the originals from GitHub</label>"
        "<div class='row'>"
        "<button class='btn assets' onclick='doAssets()'>&#x2B07; Download Missing GIFs</button>"
        "</div>"
        "<p class='note'>");
    html += assets_page_note();
    html += F("</p>"
        "<p class='err' id='as-err'></p>"
        "</div>"

        // ── Date / time setter ────────────────────────────────────────────
        "<div class='card'>"
        "<label>&#x1F4C5; Set date &amp; time (applied immediately)</label>"
        "<input type='datetime-local' id='dt' value='");
    html += dt_buf;
    html += F("'>"
        "<div class='row'>"
        "<button class='btn time-btn' onclick='doSetTime()'>&#x23F1; Apply Time</button>"
        "</div>"
        "<p class='err' id='dt-err'></p>"
        "</div>"

        // ── Reboot ────────────────────────────────────────────────────────
        "<div class='card'>"
        "<div class='row'>"
        "<button class='btn reboot' onclick='doReboot()'>&#x21BA; Reboot Device</button>"
        "</div>"
        "<p class='err' id='rb-err'></p>"
        "</div>"

        // ── JS helpers ───────────────────────────────────────────────────
        "<script>"
        "function pin(){return document.getElementById('pin').value.trim();}"
        "function showErr(id,msg){var e=document.getElementById(id);"
        "  e.textContent=msg;e.style.display=msg?'block':'none';}"

        // Save config
        "function doSave(){"
        "  showErr('cfg-err','');"
        "  var p=pin();"
        "  if(p.length!==6){showErr('cfg-err','PIN must be 6 digits.');return;}"
        "  var fd=new FormData();"
        "  fd.append('pin',p);"
        "  fd.append('cfg',document.getElementById('cfg').value);"
        "  fetch('/config',{method:'POST',body:fd})"
        "  .then(function(r){if(r.redirected){window.location=r.url;return;}"
        "    return r.text().then(function(t){"
        "      if(r.ok){window.location='/';}"
        "      else{showErr('cfg-err',t);}});}"
        "  ).catch(function(e){showErr('cfg-err','Network error.');});}"

        // Set time
        "function doSetTime(){"
        "  showErr('dt-err','');"
        "  var p=pin();"
        "  if(p.length!==6){showErr('dt-err','PIN must be 6 digits.');return;}"
        "  var v=document.getElementById('dt').value;"
        "  if(!v){showErr('dt-err','Select a date and time first.');return;}"
        "  var fd=new FormData();"
        "  fd.append('pin',p);fd.append('dt',v);"
        "  fetch('/settime',{method:'POST',body:fd})"
        "  .then(function(r){return r.text().then(function(t){"
        "    if(r.ok){showErr('dt-err','\\u2713 Time updated.');}"
        "    else{showErr('dt-err',t);}});})"
        "  .catch(function(){showErr('dt-err','Network error.');});}"

        // Reboot
        "function doReboot(){"
        "  showErr('rb-err','');"
        "  var p=pin();"
        "  if(p.length!==6){showErr('rb-err','PIN must be 6 digits.');return;}"
        "  if(!confirm('Reboot the device now?'))return;"
        "  var fd=new FormData();fd.append('pin',p);"
        "  fetch('/reboot',{method:'POST',body:fd})"
        "  .then(function(r){return r.text().then(function(t){"
        "    if(r.ok){showErr('rb-err','Rebooting\\u2026 reconnect in ~5 s.');}"
        "    else{showErr('rb-err',t);}});})"
        "  .catch(function(){showErr('rb-err','Network error.');});}"

        // Download missing GIFs, then poll progress
        "function pollAssets(){"
        "  fetch('/assets/status').then(function(r){return r.json();})"
        "  .then(function(s){"
        "    if(s.running){"
        "      showErr('as-err','Downloading '+s.current+' ('+(s.done+s.failed+1)+' of '+s.total+')...');"
        "      setTimeout(pollAssets,1500);"
        "    }else{showErr('as-err',s.msg||'Finished.');}"
        "  }).catch(function(){setTimeout(pollAssets,3000);});}"
        "function doAssets(){"
        "  showErr('as-err','');"
        "  var p=pin();"
        "  if(p.length!==6){showErr('as-err','PIN must be 6 digits.');return;}"
        "  var fd=new FormData();fd.append('pin',p);"
        "  fetch('/assets/download',{method:'POST',body:fd})"
        "  .then(function(r){return r.text().then(function(t){"
        "    showErr('as-err',t);"
        "    if(r.ok&&t.indexOf('Started')===0)setTimeout(pollAssets,1500);});})"
        "  .catch(function(){showErr('as-err','Network error.');});}"
        "</script>"
        "</body></html>");

    web_server.send(200, "text/html", html);
  });

  // ── POST /config — validate PIN, save and reload ─────────────────────────
  web_server.on("/config", HTTP_POST, []() {
    // PIN check
    if (!web_server.hasArg("pin") || web_server.arg("pin") != String(ap_pin)) {
      web_server.send(403, "text/plain", "Wrong PIN."); return;
    }
    if (!web_server.hasArg("cfg")) {
      web_server.send(400, "text/plain", "Missing cfg field."); return;
    }
    String body = web_server.arg("cfg");

    // ── Re-inject the real password if the user left the placeholder ────────
    // The textarea shows "password = ••••••••"; if that string is still
    // present the user did not change the password — keep cfg.wifi_password.
    // If they replaced it with something else, use their new value.
    if (body.indexOf("password = \xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2") >= 0) {
      // Placeholder still present — substitute real password back in
      body.replace(
        String("password = \xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2"),
        String("password = ") + String(cfg.wifi_password)
      );
    }

    // Normalise line endings from browser (\r\n → \n)
    body.replace("\r\n", "\n");
    body.replace("\r",   "\n");

    if (!STORAGE) { web_server.send(503, "text/plain", "No storage mounted."); return; }

    // Temp-then-swap, same reasoning as save_config(): never leave the live
    // config half-written, because on internal flash that is unrecoverable.
    File fw = STORAGE->open("/config.tmp", FILE_WRITE);
    if (!fw) { web_server.send(500, "text/plain", "Storage write failed."); return; }
    // A single write, so the byte count is an exact check: a full filesystem
    // returns short here, and promoting that truncated temp over config.ini
    // would defeat the whole point of writing to a temp file first.
    const size_t want = body.length();
    const size_t got  = fw.print(body);
    fw.close();
    if (got != want) {
      STORAGE->remove("/config.tmp");
      Serial.printf("[WEB] config save: short write (%u/%u bytes) — kept existing config\n",
                    (unsigned)got, (unsigned)want);
      web_server.send(507, "text/plain",
                      "Not enough space to save — existing config kept.");
      return;
    }
    STORAGE->remove("/config.ini");
    if (!STORAGE->rename("/config.tmp", "/config.ini")) {
      web_server.send(500, "text/plain", "Storage rename failed."); return;
    }

    // Reload cfg from the new file and apply settings that don't need a reboot
    load_config();
    setenv("TZ", cfg.tz_string, 1);
    tzset();
    if (wifiConnected) configTzTime(cfg.tz_string, cfg.ntp_server);
#if BOARD_HAS_JOYSTICK
    // [joystick] extra_games may have just been flipped. Safe to create or
    // delete the poll timer from here: handleClient() runs from loop(), on the
    // same task as lv_timer_handler() and never nested inside it.
    joy_apply_setting();
#endif
    Serial.println("[WEB] config.ini updated via web");

    // JS fetch handler will redirect to / on 200
    web_server.send(200, "text/plain", "OK");
  });

  // ── POST /settime — validate PIN, set RTC immediately ───────────────────
  // Body field: dt = "YYYY-MM-DDTHH:MM"  (datetime-local format)
  web_server.on("/settime", HTTP_POST, []() {
    if (!web_server.hasArg("pin") || web_server.arg("pin") != String(ap_pin)) {
      web_server.send(403, "text/plain", "Wrong PIN."); return;
    }
    if (!web_server.hasArg("dt")) {
      web_server.send(400, "text/plain", "Missing dt field."); return;
    }
    String dt = web_server.arg("dt");  // e.g. "2026-06-10T14:30"
    int yr=0, mo=0, dy=0, hr=0, mn=0;
    if (sscanf(dt.c_str(), "%d-%d-%dT%d:%d", &yr, &mo, &dy, &hr, &mn) != 5
        || yr < 2020 || mo < 1 || mo > 12 || dy < 1 || dy > 31
        || hr < 0 || hr > 23 || mn < 0 || mn > 59) {
      web_server.send(400, "text/plain", "Invalid date/time format."); return;
    }
    struct tm tm_new = {};
    tm_new.tm_year  = yr - 1900;
    tm_new.tm_mon   = mo - 1;
    tm_new.tm_mday  = dy;
    tm_new.tm_hour  = hr;
    tm_new.tm_min   = mn;
    tm_new.tm_sec   = 0;
    tm_new.tm_isdst = -1;
    // The browser sends local time; mktime treats it as local (TZ already set)
    time_t t = mktime(&tm_new);
    if (t < 0) { web_server.send(400, "text/plain", "mktime failed."); return; }
    struct timeval tv = { .tv_sec = t, .tv_usec = 0 };
    settimeofday(&tv, nullptr);
    timeSynced = true;   // treat as synced so the clock shows the new value
    Serial.printf("[WEB] RTC set via web: %04d-%02d-%02d %02d:%02d\n",
                  yr, mo, dy, hr, mn);
    web_server.send(200, "text/plain", "OK");
  });

  // ── POST /assets/download — fetch missing GIFs from GitHub (STA only) ─────
  web_server.on("/assets/download", HTTP_POST, []() {
    if (!web_server.hasArg("pin") || web_server.arg("pin") != String(ap_pin)) {
      web_server.send(403, "text/plain", "Wrong PIN."); return;
    }
    switch (assets_start(false)) {
      case 0: web_server.send(200, "text/plain", "Started - downloading missing GIFs..."); break;
      case 1: web_server.send(409, "text/plain", "A download is already running."); break;
      case 2: web_server.send(409, "text/plain",
                "Needs a WiFi connection to your router. In hotspot (AP) mode there is no internet."); break;
      case 3: web_server.send(500, "text/plain", "No storage mounted."); break;
      case 4: web_server.send(200, "text/plain", "All GIFs already present - nothing to download."); break;
      case 5: web_server.send(503, "text/plain", "Not enough free memory for a secure connection right now. Try again after a reboot."); break;
      default: web_server.send(500, "text/plain", "Could not start the download task."); break;
    }
  });

  // ── GET /assets/status — download progress (read-only, no PIN) ───────────
  web_server.on("/assets/status", HTTP_GET, []() {
    char buf[320];
    snprintf(buf, sizeof(buf),
             "{\"running\":%s,\"done\":%d,\"failed\":%d,\"total\":%d,"
             "\"missing\":%d,\"current\":\"%s\",\"msg\":\"%s\"}",
             asset_running ? "true" : "false", (int)asset_done, (int)asset_failed,
             (int)asset_total, assets_count_missing(), asset_current, asset_msg);
    web_server.sendHeader("Cache-Control", "no-store");
    web_server.send(200, "application/json", buf);
  });

  // ── POST /reboot — validate PIN, schedule reboot ─────────────────────────
  web_server.on("/reboot", HTTP_POST, []() {
    if (!web_server.hasArg("pin") || web_server.arg("pin") != String(ap_pin)) {
      web_server.send(403, "text/plain", "Wrong PIN."); return;
    }
    Serial.println("[WEB] Reboot requested via web");
    web_server.send(200, "text/plain", "OK");
    web_server.client().flush();
    delay(200);
    ESP.restart();
  });

  // ── GET /log — download last_seen.txt (no PIN required — read-only) ──────
  web_server.on("/log", HTTP_GET, []() {
    // Always SD: the log is card-only by design, never on internal flash.
    if (!sdCardAvailable) {
      web_server.send(404, "text/plain",
                      "No SD card — the run log is only kept on a card.");
      return;
    }
    File f = SD.open("/last_seen.txt", FILE_READ);
    if (!f) { web_server.send(404, "text/plain", "Log not found"); return; }
    web_server.sendHeader("Content-Disposition", "attachment; filename=\"last_seen.txt\"");
    web_server.streamFile(f, "text/plain");
    f.close();
  });

  // ── GET /bingo — printable ticket sheet (no PIN — generates nothing on SD) ──
  // Served straight from flash; the browser does all the ticket generation.
  web_server.on("/bingo", HTTP_GET, []() {
    web_server.send_P(200, "text/html", BINGO_PAGE);
  });

  // ── GET /files — flat recursive listing + storage meter ──────────────────
  // Unauthenticated, matching GET / : it reveals names and sizes only. Reading
  // or changing anything below needs the PIN.
  web_server.on("/files", HTTP_GET, []() {
    String rows, dirOpts;
    uint32_t count  = 0;
    uint64_t bytes  = 0;
    bool     deeper = false;
    if (storageAvailable) files_walk("/", 0, rows, dirOpts, count, bytes, deeper);
    if (rows.length() == 0)
      rows = F("<tr><td colspan='3' class='empty'>No files.</td></tr>");

    uint64_t freeb = storage_free_bytes();
    uint64_t total = storage_total_bytes();

    String html =
      F("<!DOCTYPE html><html><head>"
        "<meta charset='utf-8'>"
        "<meta name='viewport' content='width=device-width,initial-scale=1'>"
        "<title>ESP32 Clock &mdash; Files</title>"
        "<style>"
        "*{box-sizing:border-box;margin:0;padding:0}"
        "body{font:14px/1.5 sans-serif;background:#0d1117;color:#c9d1d9;"
             "padding:16px;max-width:520px;margin:0 auto}"
        "h2{color:#79c0ff;margin-bottom:10px;font-size:17px}"
        ".info{background:#161b22;border:1px solid #30363d;border-radius:6px;"
              "padding:8px 12px;margin-bottom:10px;font-size:12px;color:#8b949e}"
        ".info b{color:#79c0ff}"
        ".card{background:#161b22;border:1px solid #30363d;border-radius:8px;"
              "padding:12px;margin-bottom:10px}"
        "label{font-size:11px;color:#8b949e;display:block;margin-bottom:4px}"
        "input[type=password],input[type=file],select{"
          "width:100%;padding:8px 10px;background:#0d1117;color:#c9d1d9;"
          "border:1px solid #30363d;border-radius:6px;font-size:13px;"
          "margin-bottom:8px}"
        "input[type=password]{letter-spacing:2px}"
        "table{width:100%;border-collapse:collapse;font-size:12px}"
        "th{text-align:left;color:#8b949e;font-weight:600;padding:4px 2px;"
           "border-bottom:1px solid #30363d}"
        "td{padding:4px 2px;border-bottom:1px solid #21262d;vertical-align:middle}"
        ".fn{font-family:monospace;color:#7ee787;word-break:break-all}"
        ".sz{text-align:right;color:#8b949e;white-space:nowrap}"
        ".ac{text-align:right;white-space:nowrap}"
        ".empty{color:#8b949e;text-align:center;padding:10px}"
        ".mini{border:none;border-radius:5px;padding:4px 7px;margin-left:4px;"
              "cursor:pointer;font-size:12px;color:#fff}"
        ".dl{background:#1f6feb}.rm{background:#b62324}"
        ".row{display:flex;gap:8px;margin-top:10px}"
        ".btn{flex:1;padding:10px;border:none;border-radius:6px;font-size:14px;"
             "cursor:pointer;font-weight:600;text-align:center;text-decoration:none;"
             "display:flex;align-items:center;justify-content:center}"
        ".up{background:#238636;color:#fff}"
        ".back{background:#30363d;color:#c9d1d9}"
        ".note{font-size:11px;color:#8b949e;margin-top:8px}"
        ".msg{font-size:12px;margin-top:8px;min-height:16px}"
        ".bar{height:6px;background:#0d1117;border:1px solid #30363d;"
             "border-radius:4px;overflow:hidden;margin-top:6px}"
        ".bar>i{display:block;height:100%;background:#1f6feb}"
        "</style></head><body>"
        "<h2>&#x1F5C2; Files</h2>"
        "<div class='info'><b>Storage:</b> ");
    html += storage_label();
    html += F(" &nbsp; <b>Files:</b> ");
    html += String(count);
    html += F(" &nbsp; <b>Used:</b> ");
    html += String((uint32_t)(bytes / 1024));
    html += F(" KB &nbsp; <b>Free:</b> ");
    html += String((uint32_t)(freeb / 1024));
    html += F(" KB");
    if (total) {
      uint32_t pct = (uint32_t)(((total - freeb) * 100) / total);
      html += F("<div class='bar'><i style='width:");
      html += String(pct);
      html += F("%'></i></div>");
    }
    html += F("</div>"

        "<div class='card'>"
        "<label>&#x1F511; Device PIN &mdash; needed to download, delete or upload</label>"
        "<input type='password' id='pin' inputmode='numeric' maxlength='6'"
               " placeholder='6-digit PIN' autocomplete='off'>"
        "</div>"

        "<div class='card'>"
        "<label>Stored files &mdash; &#x2B07; download, &#x2716; delete</label>"
        "<table><tr><th>Path</th><th class='sz'>Bytes</th><th></th></tr>");
    html += rows;
    html += F("</table>");
    // Say so rather than quietly returning a partial listing.
    if (deeper)
      html += F("<p class='note' style='color:#d29922'>&#9888; Some folders are"
                " nested deeper than this list scans, and their contents are not"
                " shown. Keep files within two folders of the root.</p>");
    html += F(
        "<p class='note'>Deleting a GIF the clock is scheduled to play leaves a"
        " &quot;GIF not found&quot; message until you upload a replacement.</p>"
        "</div>"

        "<div class='card'>"
        "<label>&#x2B06; Upload &mdash; overwrites a file of the same name</label>"
        "<select id='dir'><option value='/'>/</option>");
    html += dirOpts;
    html += F("</select>"
        "<input type='file' id='f'>"
        "<div class='row'>"
        "<button class='btn up' onclick='doUp()'>&#x2B06; Upload</button>"
        "<a class='btn back' href='/'>&#x2190; Back</a>"
        "</div>"
        "<p class='note'>Folders are not created automatically &mdash; pick an"
        " existing one. GIFs must already be 160&times;86 px.</p>"
        "</div>"
        "<p class='msg' id='msg'></p>"

        "<script>"
        "var FREE=");
    html += String((uint32_t)freeb);
    html += F(";"
        "function pin(){return document.getElementById('pin').value.trim();}"
        "function msg(t,ok){var e=document.getElementById('msg');"
        "  e.textContent=t;e.style.color=ok?'#7ee787':'#f85149';}"
        "function needPin(){var p=pin();"
        "  if(p.length!==6){msg('Enter the 6-digit PIN first.');return '';}return p;}"

        // Download and delete are wired by delegation so the path can live in a
        // data attribute — safer than interpolating it into an onclick string.
        "document.addEventListener('click',function(e){"
        "  var b=e.target.closest?e.target.closest('button[data-p]'):null;"
        "  if(!b)return;"
        "  var p=b.getAttribute('data-p');"
        "  if(b.classList.contains('dl'))dl(p);else rm(p);});"

        "function dl(p){var q=needPin();if(!q)return;"
        "  window.location='/files/get?pin='+encodeURIComponent(q)"
        "    +'&path='+encodeURIComponent(p);}"

        "function rm(p){var q=needPin();if(!q)return;"
        "  if(!confirm('Delete '+p+' ?'))return;"
        "  var fd=new FormData();fd.append('pin',q);fd.append('path',p);"
        "  fetch('/files/delete',{method:'POST',body:fd})"
        "  .then(function(r){return r.text().then(function(t){"
        "    if(r.ok){location.reload();}else{msg(t);}});})"
        "  .catch(function(){msg('Network error.');});}"

        "function doUp(){var q=needPin();if(!q)return;"
        "  var i=document.getElementById('f');"
        "  if(!i.files.length){msg('Choose a file first.');return;}"
        "  var f=i.files[0];"
        "  if(f.size>FREE){msg('That file is larger than the free space.');return;}"
        "  var d=document.getElementById('dir').value;"
        "  var fd=new FormData();fd.append('file',f,f.name);"
        "  msg('Uploading '+f.name+'\\u2026',true);"
        "  fetch('/files/upload?pin='+encodeURIComponent(q)"
        "        +'&dir='+encodeURIComponent(d),{method:'POST',body:fd})"
        "  .then(function(r){return r.text().then(function(t){"
        "    if(r.ok){location.reload();}else{msg(t);}});})"
        "  .catch(function(){msg('Network error.');});}"
        "</script>"
        "</body></html>");

    web_server.send(200, "text/html", html);
  });

  // ── GET /files/get — download one file ───────────────────────────────────
  // PIN rides in the query string because this is a plain link. Note that puts
  // it in browser history; on an open AP where form posts are already cleartext
  // that changes little, but it is a real difference.
  web_server.on("/files/get", HTTP_GET, []() {
    if (!web_server.hasArg("pin") || web_server.arg("pin") != String(ap_pin)) {
      web_server.send(403, "text/plain", "Wrong PIN."); return;
    }
    if (!storageAvailable) {
      web_server.send(404, "text/plain", "No storage mounted."); return;
    }
    String path = web_server.arg("path");
    if (!path_is_safe(path)) {
      web_server.send(400, "text/plain", "Unsafe path."); return;
    }
    File f = STORAGE->open(path.c_str(), FILE_READ);
    if (!f) { web_server.send(404, "text/plain", "Not found."); return; }
    if (f.isDirectory()) {
      f.close();
      web_server.send(400, "text/plain", "That is a directory."); return;
    }
    String base = path.substring(path.lastIndexOf('/') + 1);
    web_server.sendHeader("Content-Disposition",
                          "attachment; filename=\"" + base + "\"");
    web_server.streamFile(f, "application/octet-stream");
    f.close();
  });

  // ── POST /files/delete ───────────────────────────────────────────────────
  web_server.on("/files/delete", HTTP_POST, []() {
    if (!web_server.hasArg("pin") || web_server.arg("pin") != String(ap_pin)) {
      web_server.send(403, "text/plain", "Wrong PIN."); return;
    }
    if (!storageAvailable) {
      web_server.send(404, "text/plain", "No storage mounted."); return;
    }
    // Same reasoning as the upload guard: the GIF decoder may hold this file
    // open, and unlinking it underneath FAT is not worth the risk.
    if (overlay_cont) {
      web_server.send(409, "text/plain",
                      "Close the screen on the device first."); return;
    }
    String path = web_server.arg("path");
    if (!path_is_safe(path)) {
      web_server.send(400, "text/plain", "Unsafe path."); return;
    }
    File f = STORAGE->open(path.c_str(), FILE_READ);
    if (!f) { web_server.send(404, "text/plain", "Not found."); return; }
    bool isdir = f.isDirectory();
    f.close();
    if (isdir) {
      web_server.send(400, "text/plain",
                      "Refusing to delete a folder."); return;
    }
    if (!STORAGE->remove(path.c_str())) {
      web_server.send(500, "text/plain", "Delete failed."); return;
    }
    Serial.printf("[WEB] deleted %s from %s\n", path.c_str(), storage_label());
    web_server.send(200, "text/plain", "Deleted.");
  });

  // ── POST /files/upload ───────────────────────────────────────────────────
  // Two handlers: the second streams the body (and does the PIN check before
  // writing anything), the first runs once it has finished and reports.
  web_server.on("/files/upload", HTTP_POST,
    []() {
      if (up_failed) {
        web_server.send(up_code, "text/plain", up_error);
        return;
      }
      Serial.printf("[WEB] uploaded %s (%u bytes) to %s\n",
                    up_path.c_str(), (unsigned)up_written, storage_label());
      String m = F("Uploaded ");
      m += up_path;
      m += F(" (");
      m += String((uint32_t)up_written);
      m += F(" bytes).");
      web_server.send(200, "text/plain", m);
    },
    files_upload_handler);

  // Content-Length is needed by the upload guard, and WebServer only keeps
  // headers it was explicitly told to collect.
  {
    static const char *kHeaders[] = { "Content-Length" };
    web_server.collectHeaders(kHeaders, 1);
  }

  webRoutesRegistered = true;
  web_server.begin();
  webServerRunning = true;
  Serial.println("[WEB] HTTP server started on port 80");
}

// ── Stop the HTTP listener ───────────────────────────────────────────────────
// Called whenever the radio goes down. loop() checks webServerRunning before
// handleClient(), so once this returns nothing touches the network stack.
static void stop_web_server()
{
  if (webServerRunning) {
    web_server.stop();
    webServerRunning = false;
    Serial.println("[WEB] HTTP server stopped");
  }
  MDNS.end();
}

// ── WiFi detail popup — shown on long-press of WiFi row in status screen ─────
// Displays SSID / IP / URL so the user knows where to point their browser.
// Tap anywhere on the popup to dismiss.
static void wifi_status_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  lv_indev_wait_release(lv_indev_active());
  show_wifi_detail_popup();
}

static void show_wifi_detail_popup()
{
  if (wifi_detail_popup || !overlay_cont) return;

  wifi_detail_popup = lv_obj_create(overlay_cont);
  lv_obj_set_size(wifi_detail_popup, RUI(272, 390), RUI(116, 210));   // taller to fit 4 rows
  lv_obj_align(wifi_detail_popup, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(wifi_detail_popup, lv_color_make(10, 18, 42), 0);
  lv_obj_set_style_bg_opa(wifi_detail_popup, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(wifi_detail_popup, lv_color_make(60, 110, 200), 0);
  lv_obj_set_style_border_width(wifi_detail_popup, 1, 0);
  lv_obj_set_style_radius(wifi_detail_popup, 8, 0);
  lv_obj_set_style_pad_all(wifi_detail_popup, 0, 0);
  lv_obj_set_scrollable(wifi_detail_popup, false);
  // Tap closes only the popup, not the whole status screen
  lv_obj_add_event_cb(wifi_detail_popup, [](lv_event_t *ev) {
    if (lv_event_get_code(ev) != LV_EVENT_CLICKED) return;
    if (wifi_detail_popup) { lv_obj_delete(wifi_detail_popup); wifi_detail_popup = nullptr; }
  }, LV_EVENT_CLICKED, nullptr);

  // The web UI only exists while a listener is running, so in OFF / retry /
  // failed states the PIN and URL rows would be misleading — they are replaced
  // by a plain explanation of what the radio is doing.
  const bool web_reachable = webServerRunning &&
                             ((wifiMode == WM_STA && wifiConnected) || wifiMode == WM_AP);

  // Row 1: SSID or AP name
  lv_obj_t *l1 = lv_label_create(wifi_detail_popup);
  if (wifiMode == WM_STA && wifiConnected) {
    lv_label_set_text_fmt(l1, LV_SYMBOL_WIFI "  %s", WiFi.SSID().c_str());
    lv_obj_set_style_text_color(l1, lv_color_make(80, 200, 120), 0);
  } else if (wifiMode == WM_AP) {
    lv_label_set_text_fmt(l1, LV_SYMBOL_WIFI "  %s", ap_ssid);
    lv_obj_set_style_text_color(l1, lv_color_make(80, 180, 220), 0);
  } else if (wifiMode == WM_OFF) {
    lv_label_set_text(l1, LV_SYMBOL_CLOSE "  WiFi OFF");
    lv_obj_set_style_text_color(l1, lv_color_make(160, 160, 180), 0);
  } else if (wifiMode == WM_RETRY || wifiMode == WM_FAILED) {
    lv_label_set_text_fmt(l1, LV_SYMBOL_WARNING "  %s", cfg.wifi_ssid);
    lv_obj_set_style_text_color(l1, lv_color_make(220, 120, 80), 0);
  } else {
    lv_label_set_text(l1, LV_SYMBOL_WIFI "  Connecting...");
    lv_obj_set_style_text_color(l1, lv_color_make(220, 160, 50), 0);
  }
  lv_obj_set_style_text_font(l1, RUI(&lv_font_montserrat_14, &lv_font_montserrat_24), 0);
  lv_obj_align(l1, LV_ALIGN_TOP_MID, 0, RUI(8, 16));

  // Row 2: IP address, or what the radio is doing instead
  lv_obj_t *l2 = lv_label_create(wifi_detail_popup);
  if (wifiMode == WM_STA && wifiConnected)
    lv_label_set_text_fmt(l2, "IP  %s", WiFi.localIP().toString().c_str());
  else if (wifiMode == WM_AP)
    lv_label_set_text_fmt(l2, "IP  %s", WiFi.softAPIP().toString().c_str());
  else if (wifiMode == WM_OFF)
    lv_label_set_text(l2, "Radio down - clock runs offline");
  else if (wifiMode == WM_RETRY) {
    int32_t remain = (int32_t)(wifi_retry_at - millis());
    if (remain < 0) remain = 0;
    lv_label_set_text_fmt(l2, "Radio off - retry in %lds", (long)(remain / 1000));
  }
  else if (wifiMode == WM_FAILED)
    lv_label_set_text(l2, "Password rejected - radio off");
  else
    lv_label_set_text(l2, "IP  —");
  lv_obj_set_style_text_color(l2, lv_color_make(180, 180, 200), 0);
  lv_obj_align(l2, LV_ALIGN_TOP_MID, 0, RUI(30, 56));

  // Row 3: PIN — only meaningful while the web UI is actually up
  lv_obj_t *l3 = lv_label_create(wifi_detail_popup);
  if (web_reachable) {
    lv_label_set_text_fmt(l3, LV_SYMBOL_EDIT "  Web PIN: %s", ap_pin);
    lv_obj_set_style_text_color(l3, lv_color_make(255, 210, 80), 0);  // amber
  } else {
    lv_label_set_text_fmt(l3, "Mode: %s", wifi_cfg_mode_label());
    lv_obj_set_style_text_color(l3, lv_color_make(140, 140, 170), 0);
  }
  lv_obj_set_style_text_font(l3, RUI(&lv_font_montserrat_14, &lv_font_montserrat_24), 0);
  lv_obj_align(l3, LV_ALIGN_TOP_MID, 0, RUI(52, 96));

  // Row 4: URL
  lv_obj_t *l4 = lv_label_create(wifi_detail_popup);
  if (!web_reachable)
    lv_label_set_text(l4, "web UI unavailable");
  else
    lv_label_set_text(l4, (wifiMode == WM_STA) ? mdns_url()
                                               : "http://192.168.4.1");
  lv_obj_set_style_text_color(l4, lv_color_make(100, 200, 255), 0);
  lv_obj_align(l4, LV_ALIGN_TOP_MID, 0, RUI(74, 136));

  // Dismiss hint
  lv_obj_t *hint = lv_label_create(wifi_detail_popup);
  lv_label_set_text(hint, "tap to close");
  lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(80, 80, 120), 0);
  lv_obj_align(hint, RUI(LV_ALIGN_BOTTOM_RIGHT, LV_ALIGN_BOTTOM_MID), RUI(-8, 0), RUI(-4, -8));
}

// ══════════════════════════════════════════════════════════════════════════════
//  WiFi / NTP state management
// ══════════════════════════════════════════════════════════════════════════════
// Pause / resume the background poll timer to match the runtime mode.
// The poll only has work to do while a STA attempt is alive: AP and OFF are
// steady states, so the timer is stopped outright rather than left ticking.
static void wifi_timer_sync_to_mode()
{
  if (!wifi_timer) return;   // called from setup() before the UI exists
  if (wifiMode == WM_AP || wifiMode == WM_OFF || wifiMode == WM_IDLE) {
    lv_timer_pause(wifi_timer);
  } else {
    lv_timer_set_period(wifi_timer, 1000);
    lv_timer_resume(wifi_timer);
  }
}

// ══════════════════════════════════════════════════════════════════════════════
//  Apply cfg.wifi_mode — the single entry point for every mode change.
//  Always tears the previous mode down first so no listener, SNTP client or
//  netif survives into the new mode.
// ══════════════════════════════════════════════════════════════════════════════
static void apply_wifi_state()
{
  // Apply POSIX TZ immediately — makes localtime_r correct even offline
  setenv("TZ", cfg.tz_string, 1);
  tzset();
  Serial.printf("[TZ] Applied: %s\n", cfg.tz_string);

  // ── Tear down whatever was running ───────────────────────────────────────
  ntp_stop_client();
  wifi_radio_down();
  wifi_fail_count = 0;
  wifi_auth_fails = 0;
  wifi_retry_at   = 0;

  switch (cfg.wifi_mode) {

    case WCFG_OFF:
      // Airplane mode: radio down, SNTP stopped, web server stopped, poll timer
      // paused. Nothing WiFi-related runs again until the mode is changed.
      wifiMode = WM_OFF;
      Serial.println("[WiFi] Mode OFF — airplane mode, radio and NTP stopped");
      break;

    case WCFG_AP:
      Serial.println("[WiFi] Mode AP — hotspot only, NTP not started");
      start_ap_mode();
      break;

    case WCFG_WIFI:
    default:
      // An empty SSID can never associate — don't burn 15 s finding that out.
      if (cfg.wifi_ssid[0] == '\0') {
        Serial.println("[WiFi] Mode WiFi but SSID is empty — starting AP to allow setup");
        start_ap_mode();
        break;
      }
      Serial.println("[WiFi] Mode WiFi — joining configured network");
      wifi_sta_begin();
      break;
  }

  wifi_timer_sync_to_mode();
}

// ── Countdown timer ───────────────────────────────────────────────────────────
static void countdown_label_refresh()
{
  if (!home_timer_lbl) return;
  int h=countdown_sec/3600, m=(countdown_sec%3600)/60, s=countdown_sec%60;
  if (h > 0)
    lv_label_set_text_fmt(home_timer_lbl, LV_SYMBOL_STOP " %d:%02d:%02d",h,m,s);
  else
    lv_label_set_text_fmt(home_timer_lbl, LV_SYMBOL_STOP " %02d:%02d",m,s);
}

static void countdown_tick_cb(lv_timer_t * /*t*/)
{
  if (!timer_running || countdown_sec <= 0) return;
  countdown_sec--;
  countdown_label_refresh();
  if (countdown_sec == 0) {
    timer_running = false;
    if (countdown_timer) { lv_timer_delete(countdown_timer); countdown_timer=nullptr; }
    Serial.println("[TIMER] Done.");
    // Hide the 00:00 label immediately — GIF animation takes over
    if (home_timer_lbl) lv_obj_set_hidden(home_timer_lbl, true);
    close_scheduled_gif();  // evict any running scheduled animation
    show_gif_fullscreen(timer_gif_path());
    buzzer_start_timer();
  }
}

static void timer_start_countdown()
{
  countdown_sec = cfg.timer_hours*3600 + cfg.timer_minutes*60 + cfg.timer_seconds;
  if (countdown_sec <= 0) return;
  if (countdown_timer) { lv_timer_delete(countdown_timer); countdown_timer=nullptr; }
  timer_running   = true;
  countdown_timer = lv_timer_create(countdown_tick_cb, 1000, nullptr);
  Serial.printf("[TIMER] Started %02d:%02d:%02d (%ds)\n",
                cfg.timer_hours, cfg.timer_minutes, cfg.timer_seconds, countdown_sec);
  // Same format as every later tick (an hour or more used to show as "90:00"
  // for the first second)
  countdown_label_refresh();
  if (home_timer_lbl) lv_obj_set_hidden(home_timer_lbl, false);
}

static void timer_stop()
{
  if (countdown_timer) { lv_timer_delete(countdown_timer); countdown_timer=nullptr; }
  timer_running = false;
  if (home_timer_lbl) lv_obj_set_hidden(home_timer_lbl, true);
}

// ══════════════════════════════════════════════════════════════════════════════
//  LCD REGISTER INIT  (unchanged from original)
// ══════════════════════════════════════════════════════════════════════════════
void lcd_reg_init(void)
{
  static const uint8_t init_operations[] = {
    BEGIN_WRITE,
    WRITE_COMMAND_8, 0x11,
    END_WRITE,
    DELAY, 120,
    BEGIN_WRITE,
    WRITE_C8_D16, 0xDF, 0x98, 0x53,
    WRITE_C8_D8,  0xB2, 0x23,
    WRITE_COMMAND_8, 0xB7,
    WRITE_BYTES, 4, 0x00, 0x47, 0x00, 0x6F,
    WRITE_COMMAND_8, 0xBB,
    WRITE_BYTES, 6, 0x1C, 0x1A, 0x55, 0x73, 0x63, 0xF0,
    WRITE_C8_D16, 0xC0, 0x44, 0xA4,
    WRITE_C8_D8,  0xC1, 0x16,
    WRITE_COMMAND_8, 0xC3,
    WRITE_BYTES, 8, 0x7D, 0x07, 0x14, 0x06, 0xCF, 0x71, 0x72, 0x77,
    WRITE_COMMAND_8, 0xC4,
    WRITE_BYTES, 12, 0x00, 0x00, 0xA0, 0x79, 0x0B, 0x0A,
                     0x16, 0x79, 0x0B, 0x0A, 0x16, 0x82,
    WRITE_COMMAND_8, 0xC8,
    WRITE_BYTES, 32,
    0x3F,0x32,0x29,0x29,0x27,0x2B,0x27,0x28,
    0x28,0x26,0x25,0x17,0x12,0x0D,0x04,0x00,
    0x3F,0x32,0x29,0x29,0x27,0x2B,0x27,0x28,
    0x28,0x26,0x25,0x17,0x12,0x0D,0x04,0x00,
    WRITE_COMMAND_8, 0xD0,
    WRITE_BYTES, 5, 0x04, 0x06, 0x6B, 0x0F, 0x00,
    WRITE_C8_D16, 0xD7, 0x00, 0x30,
    WRITE_C8_D8,  0xE6, 0x14,
    WRITE_C8_D8,  0xDE, 0x01,
    WRITE_COMMAND_8, 0xB7,
    WRITE_BYTES, 5, 0x03, 0x13, 0xEF, 0x35, 0x35,
    WRITE_COMMAND_8, 0xC1,
    WRITE_BYTES, 3, 0x14, 0x15, 0xC0,
    WRITE_C8_D16, 0xC2, 0x06, 0x3A,
    WRITE_C8_D16, 0xC4, 0x72, 0x12,
    WRITE_C8_D8,  0xBE, 0x00,
    WRITE_C8_D8,  0xDE, 0x02,
    WRITE_COMMAND_8, 0xE5,
    WRITE_BYTES, 3, 0x00, 0x02, 0x00,
    WRITE_COMMAND_8, 0xE5,
    WRITE_BYTES, 3, 0x01, 0x02, 0x00,
    WRITE_C8_D8,  0xDE, 0x00,
    WRITE_C8_D8,  0x35, 0x00,
    WRITE_C8_D8,  0x3A, 0x05,
    WRITE_COMMAND_8, 0x2A,
    WRITE_BYTES, 4, 0x00, 0x22, 0x00, 0xCD,
    WRITE_COMMAND_8, 0x2B,
    WRITE_BYTES, 4, 0x00, 0x00, 0x01, 0x3F,
    WRITE_C8_D8,  0xDE, 0x02,
    WRITE_COMMAND_8, 0xE5,
    WRITE_BYTES, 3, 0x00, 0x02, 0x00,
    WRITE_C8_D8,  0xDE, 0x00,
    WRITE_C8_D8,  0x36, 0x00,
    WRITE_COMMAND_8, 0x21,
    END_WRITE,
    DELAY, 10,
    BEGIN_WRITE,
    WRITE_COMMAND_8, 0x29,
    END_WRITE
  };
  bus->batchOperation(init_operations, sizeof(init_operations));
}

// ══════════════════════════════════════════════════════════════════════════════
//  LVGL DISPLAY + INPUT CALLBACKS
// ══════════════════════════════════════════════════════════════════════════════
#if LV_USE_LOG != 0
void my_print(lv_log_level_t level, const char *buf) { Serial.print(buf); Serial.flush(); }
#endif

void my_disp_flush(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
#if BOARD_IS_AMOLED_175C
  // Display off: keep the panel's memory as it was left (black) — see
  // amoled_display_set_off(). Nothing is pushed over QSPI to a dark panel.
  if (amoled_disp_off) { lv_display_flush_ready(disp); return; }
#endif
  uint32_t w = area->x2 - area->x1 + 1;
  uint32_t h = area->y2 - area->y1 + 1;
  // px_map is raw pixel bytes; cast to uint16_t* for RGB565
  gfx->draw16bitRGBBitmap(area->x1, area->y1, (uint16_t *)px_map, w, h);
  lv_display_flush_ready(disp);  // v9: lv_display_flush_ready (not lv_display_flush_ready)
}

#if BOARD_PANEL_NEEDS_EVEN_AREAS
// CO5300: a partial update must start on an even column/row and span an even
// number of them. LVGL v9 hands every invalidated area to this event before it
// renders, so widening it here costs at most one extra pixel per edge.
static void panel_even_area_cb(lv_event_t *e)
{
  lv_area_t *a = (lv_area_t *)lv_event_get_param(e);
  a->x1 &= ~1;
  a->y1 &= ~1;
  a->x2 |= 1;
  a->y2 |= 1;
}
#endif

void touchpad_read_cb(lv_indev_t * /*indev*/, lv_indev_data_t *data)
{
#if BOARD_IS_AMOLED_175C
  amoled_touch_read(data);   // CST9217, mapped into the viewport
#else
  touch_data_t touch_data;
  bsp_touch_read();
  bool pressed = bsp_touch_get_coordinates(&touch_data);
  if (pressed) {
    data->point.x = touch_data.coords[0].x;
    data->point.y = touch_data.coords[0].y;
    data->state   = LV_INDEV_STATE_PRESSED;
  } else {
    data->state = LV_INDEV_STATE_RELEASED;
  }
#endif
}

// ══════════════════════════════════════════════════════════════════════════════
// ══════════════════════════════════════════════════════════════════════════════
//  BATTERY HELPERS
// ══════════════════════════════════════════════════════════════════════════════

// LiPo discharge curve: 4.20V=100% → 3.00V=0%
// BOARD_BATTERY_MV() returns battery millivolts on every board (LCD boards:
// BAT_ADC through a ÷3 divider, ×3 in board_config.h; AMOLED: AXP2101 gauge)
static int battery_voltage_to_percent(float v)
{
  if (v >= 4.20f) return 100;
  if (v >= 4.00f) return 80  + (int)((v - 4.00f) / 0.20f * 20.f);
  if (v >= 3.80f) return 50  + (int)((v - 3.80f) / 0.20f * 30.f);
  if (v >= 3.60f) return 20  + (int)((v - 3.60f) / 0.20f * 30.f);
  if (v >= 3.00f) return      (int)((v - 3.00f) / 0.60f * 20.f);
  return 0;
}

static const char *battery_icon(int pct)
{
  if (pct >= 75) return LV_SYMBOL_BATTERY_FULL;
  if (pct >= 50) return LV_SYMBOL_BATTERY_3;
  if (pct >= 25) return LV_SYMBOL_BATTERY_2;
  if (pct >= 10) return LV_SYMBOL_BATTERY_1;
  return LV_SYMBOL_BATTERY_EMPTY;
}

// Charging indicator, wherever the battery icon is shown (battery screen
// title, home complication): a lightning bolt before the battery symbol,
// and the text turns green while charging / light blue on USB when full.
// Only boards that can sense the charger report it (BOARD_CHARGE_STATE);
// on the others it stays 0 and nothing changes.
static const char *battery_charge_prefix(int st)
{
  return st ? LV_SYMBOL_CHARGE " " : "";
}
static bool battery_charge_color(int st, lv_color_t *c)
{
  if (st == 1) { *c = lv_color_make(90, 220, 110);  return true; }   // charging
  if (st == 2) { *c = lv_color_make(120, 190, 255); return true; }   // on USB, full
  return false;
}

// Read current battery percentage (shared by timer + low-bat check)
static int battery_read_percent()
{
  uint16_t mv = BOARD_BATTERY_MV();
  float v     = mv / 1000.0f;
  return battery_voltage_to_percent(v);
}

// ── Shutdown ──────────────────────────────────────────────────────────────────
// ══════════════════════════════════════════════════════════════════════════════
//  STEPS (AMOLED) — the QMI8658's hardware step counter, kept per day
// ══════════════════════════════════════════════════════════════════════════════
//  The chip counts on its own (board_amoled_drivers.h); the sketch adds the
//  difference since its last look to today's and the lifetime totals, which
//  live in NVS ("steps"). Saved every 5 minutes while counting, at midnight,
//  before deep sleep and before a power-off. A count left on the chip from
//  before a deep sleep is collected at boot, before imu.init() clears it.
#if BOARD_HAS_PEDOMETER
struct StepStore {
  uint32_t day;         // YYYYMMDD the "today" figure belongs to (0 = clock unset)
  uint32_t today;
  uint32_t yesterday;
  uint32_t life;        // all steps since the first boot with this feature
  uint32_t chip_last;   // the chip's count when last read
};
static StepStore steps_s = {};
static bool      steps_dirty    = false;
static uint32_t  steps_saved_ms = 0;
static bool      steps_live     = false;   // the chip counter is set up
static bool      steps_loaded   = false;   // steps_s holds the saved figures (never save before)
static bool      steps_nvs_lost = false;   // NVS had no step record at boot (waldo.ini may restore it)
static long      steps_boot_chip = -1;     // the chip's count found at boot (-1: it was not running)
static void      waldo_backup_save(bool force);   // waldo_pet.h: the waldo.ini backup
static uint32_t  steps_last_ms  = 0;       // millis() of the last new step (walking right now?)

static bool steps_clock_ok() { return time(nullptr) > 1735689600; }
static uint32_t steps_day_key()
{
  const time_t t = time(nullptr); struct tm tm; localtime_r(&t, &tm);
  return (uint32_t)(tm.tm_year + 1900) * 10000 + (tm.tm_mon + 1) * 100 + tm.tm_mday;
}
static void steps_save()
{
  if (!steps_loaded) return;
  Preferences p;
  if (p.begin("steps", false)) { p.putBytes("s", &steps_s, sizeof(steps_s)); p.end(); }
  steps_dirty = false; steps_saved_ms = millis();
}
static void steps_load()
{
  Preferences p;
  if (p.begin("steps", true)) {
    if (p.getBytes("s", &steps_s, sizeof(steps_s)) != sizeof(steps_s)) { memset(&steps_s, 0, sizeof(steps_s)); steps_nvs_lost = true; }
    p.end();
  } else steps_nvs_lost = true;               // no "steps" namespace at all: NVS was blanked
  steps_loaded = true;
}
// A new day: today's figure becomes yesterday's. Only with a real clock.
static void steps_rollover()
{
  if (!steps_clock_ok()) return;
  const uint32_t k = steps_day_key();
  if (steps_s.day == k) return;
  if (steps_s.day != 0) { steps_s.yesterday = steps_s.today; steps_s.today = 0; }
  steps_s.day = k;
  steps_dirty = true;
  steps_save();
}
static void steps_add(uint32_t d)
{
  if (!d) return;
  steps_s.today += d; steps_s.life += d; steps_dirty = true;
}
// ── Firmware step detector: a backup for the chip's pedometer ──────────────
// Reads the accelerometer 25 times a second while the ESP32 runs (screen on
// or off), finds the peaks of |a| above its running average, and counts a
// step for each peak 0.28..2 s after the last one, once 4 have come in a row
// (as the chip's "entry" count; a single bump or a quick shake does not
// count). steps_poll() takes the larger of this and the chip's count for each
// 2 s, so a step is never counted twice. Deep sleep is the chip's alone.
static uint32_t soft_steps = 0;          // steps counted since boot
static uint32_t soft_seen  = 0;          // ...already folded in by steps_poll()
// Sideways tilt (share of gravity, -1..1, smoothed), from the same 25 Hz
// readings: Waldo's tilt walk-out uses it instead of reading the IMU itself
static float imu_side_f = 0;
static void soft_step_tick(lv_timer_t *)
{
  if (!imuReady) return;
  imu.update();
  AccelData a; imu.getAccel(&a);
  const float g = sqrtf(a.accelX * a.accelX + a.accelY * a.accelY + a.accelZ * a.accelZ);
  {
    AccelData r = a; BOARD_IMU_REMAP(r);
    imu_side_f = imu_side_f * 0.75f + (g > 0.3f ? r.accelY / g : 0.0f) * 0.25f;   // ~0.15 s
  }
  static float avg = 1.0f;
  static bool  above = false;
  static uint32_t last_step = 0, pending = 0;
  static int run = 0;
  avg += (g - avg) * 0.05f;                // running average (~0.8 s)
  const float d = g - avg;
  const uint32_t now = millis();
  if (!above) {
    if (d > 0.10f) above = true;           // a peak starts (+100 mg over the average)
  } else if (d < 0.02f) {                  // ...and ends: one candidate step
    above = false;
    const uint32_t dt = now - last_step;
    if (dt >= 280) {
      if (last_step && dt <= 2000) { run++; pending++; } else { run = 1; pending = 1; }
      last_step = now;
      if (run >= 4) { soft_steps += pending; pending = 0; }
    }
  }
  if (last_step && now - last_step > 2000) { run = 0; pending = 0; }   // walking stopped
}

// Read the chip and fold the new steps in. The count only drops when the chip
// was reset (deep-sleep boot, power loss): then all of it is new.
static void steps_poll()
{
  if (!steps_live && imuReady) {            // chip setup failed: try again once a minute
    static uint32_t retry_ms = 0;
    if (millis() - retry_ms >= 60000UL) {
      retry_ms = millis();
      steps_live = BOARD_PEDO_SETUP();
      steps_s.chip_last = 0;
      Serial.printf("[STEPS] retry: counter %s\n", steps_live ? "running" : "still NOT available");
    }
  }
  uint32_t dc = 0;                          // the chip's new steps (none while it is not running)
  long c = -1;
  if (steps_live) {
    c = BOARD_PEDO_READ();
    if (c >= 0) {
      const uint32_t cu = (uint32_t)c;
      dc = cu >= steps_s.chip_last ? cu - steps_s.chip_last : cu;
      steps_s.chip_last = cu;
    }
  }
  const uint32_t ds = soft_steps - soft_seen;    // the firmware detector, same 2 s
  soft_seen = soft_steps;
  const uint32_t d = max(dc, ds);                // both saw the same steps: take the larger
  steps_rollover();
  steps_add(d);
  if (d) {
    steps_last_ms = millis();
    static uint32_t log_ms = 0;
    if (millis() - log_ms > 30000UL) {      // a sign of life in the serial log, twice a minute at most
      log_ms = millis();
      Serial.printf("[STEPS] chip %ld, firmware %lu, today %lu\n", c, (unsigned long)soft_steps,
                    (unsigned long)steps_s.today);
    }
  }
  if (steps_dirty && millis() - steps_saved_ms > 300000UL) steps_save();
  waldo_backup_save(false);                 // waldo.ini, at most hourly
}
uint32_t steps_today()     { return steps_s.today; }
uint32_t steps_yesterday() { return steps_s.yesterday; }
// Steps came in within the last `ms` (Waldo goes for a walk)
bool steps_walking(uint32_t ms) { return steps_last_ms && millis() - steps_last_ms < ms; }
uint32_t steps_lifetime()  { return steps_s.life; }
// Before imu.init() (which soft-resets the chip): collect what it counted
// while the ESP32 slept.
static void steps_boot_collect()
{
  steps_load();
  if (BOARD_PEDO_RUNNING()) {
    const long c = BOARD_PEDO_READ();
    steps_boot_chip = c;
    if (c >= 0) {
      const uint32_t cu = (uint32_t)c;
      const uint32_t d = cu >= steps_s.chip_last ? cu - steps_s.chip_last : cu;
      steps_add(d);
      Serial.printf("[STEPS] %lu steps counted while asleep\n", (unsigned long)d);
    }
  }
  steps_s.chip_last = 0;
}
static void steps_boot_start()
{
  // +-4 g through FastIMU (it rescales its readings; tilt needs ~1 g): the
  // pedometer's thresholds are made for it, and FastIMU starts at +-16 g
  imu.setAccelRange(4);
  steps_live = BOARD_PEDO_SETUP();
  steps_s.chip_last = 0;
  steps_save();
  Serial.printf("[STEPS] counter %s; today %lu, lifetime %lu\n", steps_live ? "running" : "NOT available",
                (unsigned long)steps_s.today, (unsigned long)steps_s.life);
}
// For the first 5 minutes after boot: every 5 s, the chip's raw count and how
// much the accelerometer moved (min..max of |a| in mg, sampled every 50 ms), to
// tell "the chip is not counting" from "it does not see the movement".
static void steps_diag_start()
{
  static uint32_t t0 = 0, last = 0;
  static float lo = 99, hi = 0;
  static int n = 0;
  t0 = last = millis();
  lv_timer_create([](lv_timer_t *t) {
    if (!imuReady) return;
    imu.update();
    AccelData a; imu.getAccel(&a);
    const float g = sqrtf(a.accelX * a.accelX + a.accelY * a.accelY + a.accelZ * a.accelZ);
    lo = min(lo, g); hi = max(hi, g); n++;
    if (millis() - last >= 5000) {
      last = millis();
      char chip[48]; amoled_pedo_diag(chip, sizeof(chip));
      Serial.printf("[STEPS] diag: %s | firmware %lu | accel |a| %d..%d mg (%d reads) | today %lu\n",
                    chip, (unsigned long)soft_steps, (int)(lo * 1000), (int)(hi * 1000), n, (unsigned long)steps_s.today);
      lo = 99; hi = 0; n = 0;
    }
    if (millis() - t0 > 300000UL) { Serial.println("[STEPS] diag: done"); lv_timer_delete(t); }
  }, 50, nullptr);
}
// Before deep sleep / power-off: take the latest count and save it.
static void steps_flush()
{
  steps_poll();
  steps_save();
  waldo_backup_save(true);                  // waldo.ini too: the full.bin-proof copy
}
// "12,345"
static void steps_fmt(char *buf, size_t n, uint32_t v)
{
  if (v >= 1000) snprintf(buf, n, "%lu,%03lu", (unsigned long)(v / 1000), (unsigned long)(v % 1000));
  else           snprintf(buf, n, "%lu", (unsigned long)v);
}
#else
static inline void steps_flush() {}
#endif

static void shutdown_cancel()
{
  if (shutdown_timer) { lv_timer_delete(shutdown_timer); shutdown_timer = nullptr; }
  if (shutdown_popup) { lv_obj_delete(shutdown_popup); shutdown_popup = nullptr; }
  shutdown_cntdown_lbl = nullptr;
  shutdown_count = 5;
  shutdown_poweroff = false;
  shutdown_hold = false;
}

static void shutdown_cancel_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) == LV_EVENT_CLICKED) shutdown_cancel();
}

static void shutdown_execute()
{
  // ── Wake strategy ────────────────────────────────────────────────────────
  // RESET button (EN pin) always causes a hard reboot — use it any time.
  // Timer wakeup: if an alarm is configured, the device wakes automatically
  // 30 s before alarm time so the boot sequence completes before it fires.
  // If no alarm is set, the device sleeps indefinitely until RESET is pressed.
  //
  steps_flush();                 // the chip keeps counting; save what is folded in so far
  Serial.println("[PWR] Entering deep sleep.");
  Serial.println("[PWR] Press RESET button to wake the device.");
  if (cfg.alarm_enabled) {
    time_t now = time(nullptr);
    struct tm t; localtime_r(&now, &t);
    int now_sec  = t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec;
    int alm_sec  = cfg.alarm_hour * 3600 + cfg.alarm_minute * 60;
    int diff_sec = alm_sec - now_sec;
    if (diff_sec <= 0) diff_sec += 86400;   // alarm is tomorrow
    // If alarm is more than 5 min away: wake 5 min early so WiFi+NTP
    // have time to sync before the alarm fires.
    // If alarm is 5 min or less away: wake 30s early — no time for NTP,
    // the fallback warning alarm will cover any drift.
    // In AP / OFF mode there is nothing to sync with, so waking 5 min early
    // would just burn 4.5 min of battery on an idle screen every single day.
    const int EARLY_NTP  = 5 * 60;   // 300s = 5 min
    const int EARLY_BOOT =      30;  // 30s  — just enough to boot
    int early = (cfg.wifi_mode == WCFG_WIFI && diff_sec > EARLY_NTP)
                ? EARLY_NTP : EARLY_BOOT;
    diff_sec = max(diff_sec - early, 10);
    esp_sleep_enable_timer_wakeup((uint64_t)diff_sec * 1000000ULL);
    Serial.printf("[PWR] Timer wakeup set for %ds (%d min early, alarm at %02d:%02d)\n",
                  diff_sec, early / 60, cfg.alarm_hour, cfg.alarm_minute);
  }
#if BOARD_HAS_EXT0_WAKEUP
  // BOOT button (active LOW) wakes the board too. It is an RTC GPIO, so its
  // pull-up is set through the RTC domain to survive into sleep.
  rtc_gpio_pullup_en((gpio_num_t)BOARD_EXT0_WAKEUP_PIN);
  rtc_gpio_pulldown_dis((gpio_num_t)BOARD_EXT0_WAKEUP_PIN);
  esp_sleep_enable_ext0_wakeup((gpio_num_t)BOARD_EXT0_WAKEUP_PIN, 0);
  Serial.println("[PWR] ...or press BOOT.");
#endif
  Serial.flush();
  BOARD_DISPLAY_SLEEP();  // blank display (AMOLED: panel + touch to sleep too)
  delay(200);
  esp_deep_sleep_start();
}

#if BOARD_HAS_PMIC
// ── Real power-off (boards with a PMIC) ──────────────────────────────────────
// No separate clock chip survives a real power-off, so the ESP32 comes back
// with no idea of the time. One NVS key holds the moment it went off — written
// once per power-off, so it costs no meaningful flash wear (unlike the
// unbounded card log, which stays card-only). On the next cold boot, if NTP has
// not set the clock yet, it restarts from there: behind by however long the
// board was off, but a real date, and NTP corrects it as soon as it can.
static void poweroff_time_save()
{
  time_t now = time(nullptr);
  if (now < 1735689600UL) return;             // never synced: nothing worth keeping
  Preferences p;
  p.begin("clock", false);
  p.putULong64("off_at", (uint64_t)now);
  p.end();
}

static void poweroff_time_restore()
{
  if (time(nullptr) >= 1735689600UL) return;  // already has a time
  Preferences p;
  p.begin("clock", true);
  const uint64_t t = p.getULong64("off_at", 0);
  p.end();
  if (!t) return;
  struct timeval tv = { .tv_sec = (time_t)t, .tv_usec = 0 };
  settimeofday(&tv, nullptr);
  struct tm lt; localtime_r(&tv.tv_sec, &lt);
  Serial.printf("[RTC] Restored time from last power-off: %04d-%02d-%02d %02d:%02d "
                "(behind by the time it was off; NTP corrects it)\n",
                lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min);
}

static void poweroff_execute()
{
  Serial.println("[PWR] Power off (PMIC) — press PWR to turn it back on.");
  steps_flush();                 // the IMU loses power: its count would be lost
  log_last_seen();
  poweroff_time_save();
  Serial.flush();
  BOARD_DISPLAY_SLEEP();
  delay(100);
  BOARD_PMIC_POWER_OFF();
  delay(500);                                  // power is gone well before this
  Serial.println("[PWR] PMIC did not cut power — deep sleep instead.");
  shutdown_execute();
}
#endif

static void shutdown_label_refresh()
{
  if (!shutdown_cntdown_lbl) return;
#if BOARD_HAS_PMIC
  if (shutdown_poweroff) {
    // An alarm cannot ring from a real power-off — say so while there is
    // still time to cancel.
    const char *head = shutdown_hold ? "Keep holding to power off\n%d"
                                     : "Power off in %d...";
    char fmt[80];
    snprintf(fmt, sizeof(fmt), "%s%s", head,
             cfg.alarm_enabled ? "\n#ffb43c alarm won't ring#" : "");
    lv_label_set_text_fmt(shutdown_cntdown_lbl, fmt, shutdown_count);
    return;
  }
#endif
  lv_label_set_text_fmt(shutdown_cntdown_lbl, "Deep sleep in %d...", shutdown_count);
}

static void shutdown_tick_cb(lv_timer_t * /*t*/)
{
  shutdown_count--;
  shutdown_label_refresh();
  if (shutdown_count <= 0) {
#if BOARD_HAS_PMIC
    const bool off = shutdown_poweroff;
    shutdown_cancel();
    if (off) { poweroff_execute(); return; }
#else
    shutdown_cancel();
#endif
    shutdown_execute();
  }
}

// Deep-sleep countdown (battery screen hold, every board). The PMIC boards'
// real power-off reuses the same card through show_poweroff_popup().
static void show_shutdown_popup()
{
  if (shutdown_popup) return;
  shutdown_count = 5;
  shutdown_poweroff = false;

  // Semi-transparent confirmation card centred over the battery screen
  shutdown_popup = lv_obj_create(overlay_cont);
  lv_obj_set_size(shutdown_popup, RUI(240, 340), RUI(90, 150));
  lv_obj_align(shutdown_popup, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(shutdown_popup, lv_color_make(20, 20, 40), 0);
  lv_obj_set_style_bg_opa(shutdown_popup, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(shutdown_popup, lv_color_make(80, 80, 160), 0);
  lv_obj_set_style_border_width(shutdown_popup, 1, 0);
  lv_obj_set_style_radius(shutdown_popup, 8, 0);
  lv_obj_set_style_pad_all(shutdown_popup, 0, 0);
  lv_obj_set_scrollable(shutdown_popup, false);

  shutdown_cntdown_lbl = lv_label_create(shutdown_popup);
  lv_label_set_recolor(shutdown_cntdown_lbl, true);
  lv_obj_set_style_text_align(shutdown_cntdown_lbl, LV_TEXT_ALIGN_CENTER, 0);
  shutdown_label_refresh();
  lv_obj_set_style_text_font(shutdown_cntdown_lbl, RUI(&lv_font_montserrat_14, &lv_font_montserrat_24), 0);
  lv_obj_set_style_text_color(shutdown_cntdown_lbl, lv_color_make(220, 220, 255), 0);
  lv_obj_align(shutdown_cntdown_lbl, LV_ALIGN_CENTER, 0, RUI(-18, -32));

  lv_obj_t *btn = lv_button_create(shutdown_popup);
  lv_obj_set_size(btn, RUI(90, 150), RUI(28, 48));
  lv_obj_align(btn, LV_ALIGN_CENTER, 0, RUI(22, 36));
  lv_obj_set_style_bg_color(btn, lv_color_make(180, 60, 60), 0);
  lv_obj_set_style_radius(btn, 6, 0);
  lv_obj_add_event_cb(btn, shutdown_cancel_cb, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *btn_lbl = lv_label_create(btn);
  lv_label_set_text(btn_lbl, "Cancel");
  lv_obj_set_style_text_font(btn_lbl, RUI(&lv_font_montserrat_14, &lv_font_montserrat_24), 0);
  lv_obj_center(btn_lbl);

  shutdown_timer = lv_timer_create(shutdown_tick_cb, 1000, nullptr);
}

#if BOARD_HAS_PMIC
// Real power-off countdown on the same card.
//   hold = true   PWR long press: "Keep holding to power off" — letting go of
//                 PWR cancels (power_button_released()), so there is no Cancel
//                 button; reaching 0 powers off.
//   hold = false  low battery: a plain countdown with Cancel.
static void show_poweroff_popup(int seconds, bool hold)
{
  if (shutdown_popup) return;
  show_shutdown_popup();
  shutdown_poweroff = true;
  shutdown_hold = hold;
  shutdown_count = seconds;
  if (hold) {
    lv_obj_t *btn = lv_obj_get_child(shutdown_popup, 1);   // the Cancel button
    if (btn) lv_obj_set_hidden(btn, true);
    lv_obj_align(shutdown_cntdown_lbl, LV_ALIGN_CENTER, 0, 0);
  }
  shutdown_label_refresh();
}
#endif

static void battery_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  lv_indev_wait_release(lv_indev_active());
  show_shutdown_popup();
}

#if BOARD_HAS_DISPLAY_BUTTON
// PWR held 1.5 s with the display on (AMOLED): "Keep holding to power off"
// with a 3 s countdown. Letting go cancels; reaching 0 is a REAL power-off —
// the PMIC cuts every rail — at about 4.5 s, before the PMIC's own 6 s cut.
// Deep sleep (alarm and BOOT can wake it) stays on the battery screen's
// long-press. The card lives on overlay_cont, so the battery screen is opened
// first when nothing is showing; any open overlay hosts it as it is.
static void power_button_longpress()
{
  if (shutdown_popup) return;              // already counting down
  Serial.println("[PWR] Power button held — keep holding to power off");
  if (!overlay_cont) show_battery_screen();
#if BOARD_HAS_PMIC
  if (overlay_cont) show_poweroff_popup(3, true);
#else
  if (overlay_cont) show_shutdown_popup();
#endif
}

// PWR let go: ends a "keep holding" countdown. Ignored otherwise — the
// low-battery countdown and the deep-sleep one are not tied to the button.
static void power_button_released()
{
  if (shutdown_popup && shutdown_hold) {
    Serial.println("[PWR] Power button released — power-off cancelled");
    shutdown_cancel();
  }
}
#endif

// ══════════════════════════════════════════════════════════════════════════════
//  BATTERY TIMER
// ══════════════════════════════════════════════════════════════════════════════
// Battery screen temperature line. Only the sensors this board has:
//   CPU    — the ESP32's on-die sensor (all boards); reads well above room
//            temperature, more with WiFi busy, and is coarse (a few °C)
//   Board  — the QMI8658's sensor (C6, AMOLED; the S3-LCD has no IMU)
//   Chg    — the AXP2101 power chip, which runs charging (AMOLED)
// Read only while the Battery screen is open (label_temps set).
static void battery_temps_refresh()
{
  if (!label_temps) return;
  char buf[64];
  int  n = snprintf(buf, sizeof(buf), "CPU %d\xc2\xb0", (int)lroundf(temperatureRead()));
  if (imuReady) {
    imu.update();                                   // FastIMU reads temperature with each update
    n += snprintf(buf + n, sizeof(buf) - n, "  %s %d\xc2\xb0",
                  RUI("IMU", "Board"), (int)lroundf(imu.getTemp()));
  }
  const float pmic = BOARD_PMIC_TEMP_C();
  if (!isnan(pmic))
    snprintf(buf + n, sizeof(buf) - n, "  Chg %d\xc2\xb0", (int)lroundf(pmic));
  lv_label_set_text(label_temps, buf);
}

static void battery_timer_callback(lv_timer_t * /*timer*/)
{
  char     buf[24];
  uint16_t raw   = BOARD_BATTERY_RAW();
  uint16_t mv    = BOARD_BATTERY_MV();
  float    volts = mv / 1000.0f;
  int      pct   = battery_voltage_to_percent(volts);

  // ── Update battery screen labels if open ────────────────────────────────
  if (label_adc_raw) lv_label_set_text_fmt(label_adc_raw, "%d", raw);
  if (label_voltage) {
    snprintf(buf, sizeof(buf), "%.2f V", volts);
    lv_label_set_text(label_voltage, buf);
  }
  if (label_percent) {
    const int st = BOARD_CHARGE_STATE();
    lv_label_set_text_fmt(label_percent, "%s%s  Battery  %d%%",
                          battery_charge_prefix(st), battery_icon(pct), pct);
    lv_color_t c = lv_color_make(180, 180, 220);
    battery_charge_color(st, &c);
    lv_obj_set_style_text_color(label_percent, c, 0);
  }
  battery_temps_refresh();

  // ── Home screen clock colour by battery level ────────────────────────────
  //   > 25%  : white  (normal)
  //   11-25% : orange (low warning)
  //   ≤ 10%  : red    (critical — triggers auto-poweroff after 60 s)
  if (home_time_lbl) {
    lv_color_t clr = lv_color_white();
    if      (pct <= 10) clr = lv_color_make(220, 50,  50);   // red
    else if (pct <= 25) clr = lv_color_make(255, 165,  0);   // orange
    lv_obj_set_style_text_color(home_time_lbl, clr, 0);
  }

  // ── Auto-poweroff at ≤ 10% ───────────────────────────────────────────────
  // Uses a one-shot flag so we only trigger once per session, not every second.
  static bool low_bat_triggered = false;
  if (pct <= 10 && !low_bat_triggered && !overlay_cont && !alarm_cont) {
    low_bat_triggered = true;
    Serial.printf("[BAT] Critical: %d%% — auto-poweroff in 60s\n", pct);
    // Open battery screen so the user sees the warning
    show_battery_screen();
    // 60 s instead of the normal countdown. Set AFTER the popup opens: the
    // popup starts its own count, which used to overwrite the 60 here.
    // PMIC boards power off for real — deep sleep would only keep draining a
    // nearly flat cell, and this path arms no wake source anyway.
#if BOARD_HAS_PMIC
    show_poweroff_popup(60, false);
#else
    show_shutdown_popup();
    shutdown_count = 60;
#endif
    // Override the countdown label to explain why (the next tick shows the
    // plain countdown again)
    if (shutdown_cntdown_lbl)
      lv_label_set_text_fmt(shutdown_cntdown_lbl,
        "Low battery (%d%%)!\n%s in %ds...", pct,
        shutdown_poweroff ? "Power off" : "Deep sleep", shutdown_count);
  }
}

// ══════════════════════════════════════════════════════════════════════════════
//  WIFI + NTP BACKGROUND POLL TIMER
//  Runs entirely from the LVGL timer so it never blocks the display, and only
//  while a STA attempt is alive — it is paused outright in AP and OFF mode.
//
//  Failure handling, by scenario:
//    wrong password   → the AP rejects us within a second or two; after
//                       WIFI_AUTHFAIL_LIMIT rejections we stop trying and bring
//                       up the hotspot so config.ini can be fixed from a phone.
//    SSID not in range→ association simply times out; the radio is powered down
//                       and the next attempt is pushed out exponentially, so a
//                       device left out of range costs one 15 s attempt every
//                       10 minutes instead of a permanent scan loop.
//    router rebooted  → same path, and the first backoff (30 s) usually covers
//                       it, so the clock is back online without user action.
// ══════════════════════════════════════════════════════════════════════════════
static void wifi_poll_cb(lv_timer_t *t)
{
  // Steady states — nothing to poll. Belt and braces: the timer is normally
  // paused in these modes, so this only catches a mode change mid-tick.
  if (wifiMode == WM_AP || wifiMode == WM_OFF || wifiMode == WM_IDLE) {
    lv_timer_pause(t);
    return;
  }

  // ── Waiting out a backoff, radio off ───────────────────────────────────────
  // Signed subtraction keeps this correct across the 49-day millis() rollover.
  if (wifiMode == WM_RETRY) {
    int32_t remain = (int32_t)(wifi_retry_at - millis());
    if (remain <= 0) { wifi_sta_begin(); lv_timer_set_period(t, 1000); }
    else             { lv_timer_set_period(t, (uint32_t)remain); }
    return;
  }

  // ── Gave up permanently (only reachable with WIFI_AUTHFAIL_TO_AP = 0) ──────
  if (wifiMode == WM_FAILED) {
    lv_timer_pause(t);
    return;
  }

  wl_status_t wst = WiFi.status();

  // ── Connected ─────────────────────────────────────────────────────────────
  if (wst == WL_CONNECTED) {
    if (!wifiConnected) {
      wifiConnected   = true;
      wifiMode        = WM_STA;
      wifi_fail_count = 0;
      wifi_auth_fails = 0;
      // Report what actually registered, not what was intended: if the name is
      // already taken on this LAN, that is the one clue you get.
      bool mdns_ok = MDNS.begin(cfg.wifi_hostname);
      start_web_server();
      Serial.printf("[WiFi] Connected: SSID=%s  IP=%s  URL=%s\n",
                    WiFi.SSID().c_str(), WiFi.localIP().toString().c_str(),
                    mdns_ok ? mdns_url() : "(mDNS failed — use the IP)");
      if (!mdns_ok)
        Serial.printf("[WiFi] mDNS could not claim '%s' — is another device "
                      "already using it? Change [wifi] hostname.\n",
                      cfg.wifi_hostname);
      assets_auto_check();   // fetch any missing GIFs (one attempt per connection)
    }
    time_t now = time(nullptr);
    timeSynced = (now >= 8 * 3600 * 2);
    lv_timer_set_period(t, 10000);   // steady state: a cheap status read
    return;
  }

  // ── Link lost after having been up ────────────────────────────────────────
  if (wifiConnected) {
    wifiConnected  = false;
    timeSynced     = false;
    wifiMode       = WM_CONNECTING;
    wifi_sta_start = millis();       // let auto-reconnect have one full window
    stop_web_server();               // listener is dead with the netif anyway
    Serial.printf("[WiFi] Link lost (reason %u) — reconnecting\n",
                  (unsigned)wifi_last_reason);
  }

  // ── Association window still open ─────────────────────────────────────────
  if ((millis() - wifi_sta_start) <= WIFI_STA_TIMEOUT_MS) {
    lv_timer_set_period(t, 1000);
    return;
  }

  // ── Window expired — this attempt failed ──────────────────────────────────
  uint8_t reason = wifi_last_reason;
  if (wifi_fail_count < 250) wifi_fail_count++;

  if (wifi_reason_is_auth(reason)) {
    if (wifi_auth_fails < 250) wifi_auth_fails++;
    Serial.printf("[WiFi] Attempt failed: credentials rejected (reason %u, %u/%d)\n",
                  (unsigned)reason, (unsigned)wifi_auth_fails, WIFI_AUTHFAIL_LIMIT);
  } else {
    Serial.printf("[WiFi] Attempt failed: network not reachable (reason %u)\n",
                  (unsigned)reason);
  }

  // Credentials are wrong — retrying cannot help. Stop and open the hotspot so
  // the web UI is reachable to correct them.
  if (wifi_auth_fails >= WIFI_AUTHFAIL_LIMIT) {
#if WIFI_AUTHFAIL_TO_AP
    Serial.println("[WiFi] Password rejected repeatedly — switching to AP for setup");
    ntp_stop_client();
    start_ap_mode();
#else
    Serial.println("[WiFi] Password rejected repeatedly — radio off until reboot");
    ntp_stop_client();
    wifi_radio_down();
    wifiMode = WM_FAILED;
    lv_timer_pause(t);
#endif
    return;
  }

  // Otherwise: power the radio down and wait. 30 s, 60 s, 2 min, 4 min, 8 min,
  // then a 10 min ceiling — the CPU is idle and the radio is off throughout.
  uint32_t backoff = WIFI_RETRY_BASE_MS;
  if (wifi_fail_count > 1) {
    uint8_t shift = (wifi_fail_count - 1 > 5) ? 5 : (wifi_fail_count - 1);
    backoff = WIFI_RETRY_BASE_MS << shift;
    if (backoff > WIFI_RETRY_MAX_MS) backoff = WIFI_RETRY_MAX_MS;
  }
  ntp_stop_client();
  wifi_radio_down();
  wifiMode      = WM_RETRY;
  wifi_retry_at = millis() + backoff;
  Serial.printf("[WiFi] Radio off — next attempt in %lus\n",
                (unsigned long)(backoff / 1000));
  lv_timer_set_period(t, backoff);   // one wakeup, when the attempt is due
}

// ══════════════════════════════════════════════════════════════════════════════
//  SCHEDULED ANIMATION  —  every 2 min, configurable duration, 800 ms fade
//  Day (07:00–19:59): smile GIF.  Night (20:00–06:59): sleep GIF.
//  Only fires when the clock face is visible and no overlay is open.
//  Touch the screen at any time to dismiss immediately.
// ══════════════════════════════════════════════════════════════════════════════
static bool is_night_time(int hour)
{
  return (hour >= 20 || hour < 7);
}

static void sched_gif_close_cb(lv_timer_t *t)
{
  lv_timer_delete(t);
  sched_close_timer = nullptr;
  if (!overlay_cont) return;

  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, overlay_cont);
  lv_anim_set_exec_cb(&a, [](void *obj, int32_t v) {
    if (obj) lv_obj_set_style_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
  });
  lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
  lv_anim_set_duration(&a, 800);
  lv_anim_set_completed_cb(&a, [](lv_anim_t * /*a*/) {
    if (overlay_cont) {
      if (tilt_timer) { lv_timer_delete(tilt_timer); tilt_timer = nullptr; }
      label_brightness = nullptr;
      lv_obj_delete(overlay_cont);
      overlay_cont = nullptr;
      Serial.println("[ANIM] Scheduled GIF closed (fade)");
    }
  });
  lv_anim_start(&a);
}

// Force-close a scheduled GIF overlay so alarm/timer can take priority.
// Cancels the fade timer and deletes the overlay synchronously.
static void close_scheduled_gif()
{
  if (sched_close_timer) {
    lv_timer_delete(sched_close_timer);
    sched_close_timer = nullptr;
  }
  if (overlay_cont) {
    lv_obj_delete(overlay_cont);
    overlay_cont = nullptr;
    Serial.println("[SCHED] Scheduled GIF closed — alarm/timer taking priority");
  }
}

// True only while the bare home clock (digital, or the AMOLED's analog face)
// is what is on screen — defined further down, next to home_screen_init(),
// where every screen's container is declared.
static bool home_clock_visible();
static lv_obj_t *sched_sleep_obj = nullptr;   // the 20:15 sleep GIF, if it is the open overlay

static void run_scheduled_animation(int hour)
{
  if (!cfg.anim_schedule_enabled) return;
  if (!storageAvailable)          return;
  // Ambient animations only ever replace the idle clock: never on top of a
  // game, the Metronome, the tuner, a menu, an editor, a status / battery
  // screen, the USB menus — and not while the AMOLED's display is off.
  if (!home_clock_visible())      return;

  const char *path = is_night_time(hour) ? GIF_SLEEP_PATH : GIF_SMILE_PATH;
  Serial.printf("[ANIM] %s GIF for %ds\n",
                is_night_time(hour) ? "sleep" : "smile", cfg.anim_duration_sec);

  show_gif_fullscreen(path);

  if (overlay_cont) {
    sched_close_timer = lv_timer_create(sched_gif_close_cb,
                                         (uint32_t)cfg.anim_duration_sec * 1000UL,
                                         nullptr);
    lv_timer_set_repeat_count(sched_close_timer, 1);
  }
}

// ══════════════════════════════════════════════════════════════════════════════
//  DAILY AUTOMATION  —  brightness schedule + sleep GIF
//  Called once per minute from clock_tick_cb (only when minute changes).
// ══════════════════════════════════════════════════════════════════════════════
// ── Alarm warning overlay ────────────────────────────────────────────────────
// Fires the alarm without a GIF, replacing it with a plain text warning that
// the displayed time cannot be trusted. Used for both "NTP is switched off" and
// "NTP was expected but never arrived" — the buzzer still sounds either way, so
// the alarm is never silently skipped just because the clock might be adrift.
//
// Rationale: the RTC crystal drifts measurably across a full 8 h deep sleep. In
// WiFi mode the 5-minute early wake exists precisely to re-sync that away before
// the alarm. With no sync source the drift stands uncorrected, so the user is
// told to verify against another clock rather than being given a false
// impression of accuracy.
static void show_alarm_warning(const char *msg)
{
  close_scheduled_gif();
  set_brightness(50);
  if (!overlay_cont) {
    overlay_cont = make_overlay(lv_color_make(20, 20, 20));
    lv_obj_t *h = lv_label_create(overlay_cont);
    lv_label_set_text(h, "HELLO!");
    lv_obj_set_style_text_font(h, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(h, lv_color_white(), 0);
    lv_obj_align(h, LV_ALIGN_CENTER, 0, RUI(-34, -60));
    lv_obj_t *w = lv_label_create(overlay_cont);
    lv_label_set_text(w, msg);
    lv_obj_set_style_text_font(w, RUI(&lv_font_montserrat_16, &lv_font_montserrat_24), 0);
    lv_obj_set_style_text_color(w, lv_color_make(255, 180, 60), 0);
    lv_label_set_long_mode(w, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(w, RUI(300, 380));
    lv_obj_set_style_text_align(w, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(w, LV_ALIGN_CENTER, 0, RUI(32, 50));
    lv_obj_add_event_cb(overlay_cont, overlay_close_event_cb, LV_EVENT_CLICKED, nullptr);
  }
  buzzer_start_alarm();
}

// Text shown when the mode itself rules NTP out (AP / OFF), versus when NTP was
// expected but never landed (WiFi mode, radio or server unreachable).
#define ALARM_WARN_NTP_DISABLED  "NTP disabled - time may have\ndrifted. Check a clock nearby!"
#define ALARM_WARN_NTP_FAILED    "NTP not in sync\nCheck the time!"

static void run_daily_automation(int hour, int minute)
{
  Serial.printf("[SCHED] %02d:%02d\n", hour, minute);

  // ── Scheduled animation every 2 minutes ──────────────────────────────────
  // Skip if alarm fires this same minute — alarm takes priority
  bool alarm_fires_now = cfg.alarm_enabled
                         && hour   == cfg.alarm_hour
                         && minute == cfg.alarm_minute;
  if (minute % 2 == 0 && !alarm_fires_now) run_scheduled_animation(hour);

  // ── Evening dimming ───────────────────────────────────────────────────────
  if (hour == 19 && minute ==  0) set_brightness(25);
  if (hour == 19 && minute == 30) set_brightness(10);
  if (hour == 20 && minute ==  0) set_brightness(1);

  // ── Sleep animation: auto-start at 20:15 ─────────────────────────────────
  if (hour == 20 && minute == 15 && storageAvailable && home_clock_visible()) {
    Serial.println("[SCHED] Starting sleep animation");
    show_gif_fullscreen(GIF_SLEEP_PATH);
    sched_sleep_obj = overlay_cont;
    // Closed by hand meanwhile: forget it, so a later screen that happens to
    // reuse the same memory is never mistaken for it at 21:00
    if (sched_sleep_obj)
      lv_obj_add_event_cb(sched_sleep_obj, [](lv_event_t *) { sched_sleep_obj = nullptr; },
                          LV_EVENT_DELETE, nullptr);
  }

  // ── Sleep animation: auto-stop at 21:00 if still playing ─────────────────
  // Only that GIF: whatever else the user has open at 21:00 stays open.
  if (hour == 21 && minute ==  0) {
    if (overlay_cont && overlay_cont == sched_sleep_obj) {
      Serial.println("[SCHED] Auto-closing sleep animation at 21:00");
      // Simulate a close — reuse the same logic as tapping to return
      if (tilt_timer) { lv_timer_delete(tilt_timer); tilt_timer = nullptr; }
      label_brightness = nullptr;
      lv_obj_delete(overlay_cont);
      overlay_cont = nullptr;
    }
    sched_sleep_obj = nullptr;
  }

  // ── Morning brightness ramp ───────────────────────────────────────────────
  if (hour ==  6 && minute ==  0) set_brightness(10);
  if (hour ==  6 && minute == 30) set_brightness(25);
  if (hour ==  7 && minute ==  0) set_brightness(50);

  // ── Alarm (from config.ini [alarm]) ──────────────────────────────────────
  //
  // NTP-guard logic after deep-sleep wakeup:
  //
  //  A) Uptime > 5 min  → device was already running before alarm time.
  //     Time is assumed reliable. Fire normally.
  //
  //  B) Uptime ≤ 5 min AND alarm is HH:MM match:
  //     B1) NTP synced   → time is accurate. Fire normally.
  //     B2) NTP still possible but not synced → hold in alarm_ntp_pending.
  //         Re-checked every minute until NTP syncs, becomes impossible, or
  //         15 min have passed (giving up with a warning alarm).
  //
  //  C) Uptime ≤ 5 min AND alarm is NOT yet at HH:MM (woke 5 min early)
  //     → normal pre-alarm window, let automation continue.
  //
  //  D) NTP ruled out by the WiFi mode (AP / OFF) → fire immediately, but with
  //     the drift warning instead of the GIF. The alarm must never be skipped
  //     or delayed just because the time cannot be verified; the user is told
  //     to check another clock. Holding would be pointless here, since no sync
  //     is ever coming.
  //
  const uint32_t UPTIME_MS       = millis() - boot_millis;
  const uint32_t FIVE_MIN_MS     = 5UL * 60 * 1000;
  const uint32_t NTP_GIVE_UP_MS  = 15UL * 60 * 1000; // 15 min total uptime
  bool           at_alarm_time   = cfg.alarm_enabled
                                   && hour   == cfg.alarm_hour
                                   && minute == cfg.alarm_minute;
  // NTP is switched off at the source — the user chose AP or OFF. Distinct from
  // "WiFi mode but the sync has not landed yet", which may still resolve.
  bool           ntp_disabled    = (cfg.wifi_mode != WCFG_WIFI);

  // ── Pending alarm: check each minute whether NTP has synced ──────────
  if (alarm_ntp_pending) {
    if (timeSynced) {
      // NTP finally synced — fire alarm now at the correct time
      alarm_ntp_pending = false;
      Serial.println("[ALARM] NTP synced — firing pending alarm");
      close_scheduled_gif();
      set_brightness(50);
      show_gif_fullscreen(alarm_gif_path());
      buzzer_start_alarm();
    } else if (!wifi_ntp_possible()) {
      // The radio gave up or the mode changed — no sync is coming. Fire now
      // with the warning rather than sitting on the alarm for 15 minutes.
      alarm_ntp_pending = false;
      Serial.println("[ALARM] NTP no longer possible — firing with drift warning");
      show_alarm_warning(ntp_disabled ? ALARM_WARN_NTP_DISABLED
                                      : ALARM_WARN_NTP_FAILED);
    } else if (UPTIME_MS > NTP_GIVE_UP_MS) {
      // 15 min elapsed, NTP never synced — show warning alarm
      alarm_ntp_pending = false;
      Serial.println("[ALARM] NTP timeout — showing warning alarm");
      show_alarm_warning(ALARM_WARN_NTP_FAILED);
    } else {
      Serial.printf("[ALARM] Pending — waiting for NTP (uptime %lus)\n",
                    UPTIME_MS / 1000);
    }
    return;  // pending state consumed this minute
  }

  // ── Normal alarm match ────────────────────────────────────────────────
  if (at_alarm_time) {
    bool long_uptime = (UPTIME_MS > FIVE_MIN_MS);

    if (ntp_disabled && !timeSynced && !long_uptime) {
      // Case D: AP / OFF mode. The RTC has no correction source at all, so the
      // drift is unbounded — it accrues across every deep sleep and keeps
      // accruing while awake.
      // `&& !long_uptime` adds a 5 min uptime check, removing that will always warn, however long the device has been up.
      Serial.printf("[ALARM] Firing at %02d:%02d with drift warning (mode=%s)\n",
                    hour, minute, wifi_cfg_mode_label());
      show_alarm_warning(ALARM_WARN_NTP_DISABLED);
    } else if (long_uptime || timeSynced) {
      // Case A or B1: reliable time — fire immediately
      Serial.printf("[ALARM] Firing at %02d:%02d (uptime=%lus, NTP=%s)\n",
                    hour, minute, UPTIME_MS / 1000, timeSynced ? "yes" : "no");
      close_scheduled_gif();
      set_brightness(50);
      show_gif_fullscreen(alarm_gif_path());
      buzzer_start_alarm();
    } else {
      // Case B2: fresh boot, NTP still possible but not synced — hold
      alarm_ntp_pending = true;
      Serial.printf("[ALARM] Holding at %02d:%02d — waiting for NTP sync\n",
                    hour, minute);
    }
  }
}

// ══════════════════════════════════════════════════════════════════════════════
//  CLOCK TICK  (every 1 s — updates HH:mm on home screen)
// ══════════════════════════════════════════════════════════════════════════════
static void clock_tick_cb(lv_timer_t * /*t*/)
{
  if (!home_time_lbl) return;
  time_t    now = time(nullptr);
  struct tm tm_info;
  localtime_r(&now, &tm_info);

  // Only redraw when the minute changes — avoids label churn every second
  // which was causing touch-event latency during the LVGL render cycle.
  static int last_min = -1;
  if (tm_info.tm_min == last_min) return;
  last_min = tm_info.tm_min;

  // Update clock display
  char buf[6];
  snprintf(buf, sizeof(buf), "%02d:%02d", tm_info.tm_hour, tm_info.tm_min);
  lv_label_set_text(home_time_lbl, buf);

  // Run daily automation (brightness schedule + sleep GIF) once per minute.
  // Only after NTP is synced so we have a reliable time.
  // if (timeSynced) {
  //   run_daily_automation(tm_info.tm_hour, tm_info.tm_min);
  // }
  if (now > 1735689600UL) {   // RTC holds a sane time (> 2026-01-01)
    run_daily_automation(tm_info.tm_hour, tm_info.tm_min);
  }

  // Hourly Log: Trigger exactly at the start of the hour (00 mins, 00 secs)
  if (tm_info.tm_min == 0 && tm_info.tm_sec == 0) {
    log_last_seen();
  }
}

// ══════════════════════════════════════════════════════════════════════════════
//  OVERLAY HELPERS
// ══════════════════════════════════════════════════════════════════════════════
static void overlay_close_now();
static void overlay_close_event_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  // A swipe releases inside this full-screen overlay, so LVGL follows the
  // gesture with a CLICKED on the same object. That is not "tap to return".
  if (swipe_consumed_tap) { swipe_consumed_tap = false; return; }
  overlay_close_now();
}

// Pocket-safe boards: the analog clock closes on a hold, not a tap
static void overlay_close_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  if (touch_was_swipe()) return;
  lv_indev_wait_release(lv_indev_active());
  overlay_close_now();
}

static void overlay_close_now()
{
  if (overlay_cont) {
    label_adc_raw = nullptr;
    label_temps   = nullptr;
    label_voltage = nullptr;
    label_percent = nullptr;
    // Cancel shutdown countdown if battery screen closed via tap
    if (shutdown_timer) { lv_timer_delete(shutdown_timer); shutdown_timer = nullptr; }
    if (shutdown_popup) { lv_obj_delete(shutdown_popup); shutdown_popup = nullptr; }
    shutdown_cntdown_lbl = nullptr;
    shutdown_count = 5;
    // Clear WiFi detail popup pointer (object will be destroyed with overlay)
    wifi_detail_popup = nullptr;
    // Stop tilt timer (status screen brightness or emotion GIF mode)
    if (tilt_timer) {
      lv_timer_delete(tilt_timer);
      tilt_timer = nullptr;
    }
    emotion_tilt_active = false;
    emotion_current_gif = nullptr;
    label_brightness = nullptr;  // label is about to be destroyed
    // Cancel scheduled GIF auto-close if user taps during animation
    if (sched_close_timer) { lv_timer_delete(sched_close_timer); sched_close_timer = nullptr; }
    // Cancel analog clock refresh timer
    if (aclock_timer) { lv_timer_delete(aclock_timer); aclock_timer = nullptr; }
#if BOARD_HAS_USB_HID
    hid_jiggle_stop();   // returning to clock view stops the mouse jiggler
#endif
    // Stop buzzer if alarm was playing (screen touch = acknowledge alarm)
    buzzer_stop();
    lv_obj_delete(overlay_cont);  // frees GIF decoder + canvas automatically
    overlay_cont = nullptr;
    Serial.printf("[GIF] closed, heap free=%u\n",
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT));
  }
}

static lv_obj_t *make_overlay(lv_color_t bg_color)
{
  // Cleared here rather than only on consumption: if an overlay is ever torn
  // down by a timer between the gesture and the release, the pending flag would
  // otherwise swallow the first tap on whatever screen opens next.
  swipe_consumed_tap = false;
  // Every make_overlay() caller has a round layout, so the overlay goes on the
  // real screen (the whole panel), never on the legacy stage. On the LCD boards
  // lv_screen_active() and ui_parent() are the same object.
  lv_obj_t *cont = lv_obj_create(lv_screen_active());
  lv_obj_set_size(cont, LV_PCT(100), LV_PCT(100));
#if BOARD_ROUND_UI
  lv_obj_set_style_text_font(cont, &lv_font_montserrat_24, 0);   // inherited by unstyled labels
  // AMOLED: the callers' dark navy/grey tints would light the whole circle
  // faintly; true black leaves only the content lit.
  bg_color = lv_color_black();
#endif
  lv_obj_align(cont, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(cont, bg_color, 0);
  lv_obj_set_style_bg_opa(cont, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(cont, 0, 0);
  lv_obj_set_style_pad_all(cont, 0, 0);
  lv_obj_set_style_radius(cont, 0, 0);
  lv_obj_set_scrollable(cont, false);
  lv_obj_add_event_cb(cont, overlay_close_event_cb, LV_EVENT_CLICKED, nullptr);
  return cont;
}

static void add_back_hint(lv_obj_t *parent)
{
  lv_obj_t *hint = lv_label_create(parent);
  lv_label_set_text(hint, LV_SYMBOL_LEFT " tap to return");
  lv_obj_set_style_text_color(hint, lv_color_make(120, 120, 120), 0);
  lv_obj_set_style_text_opa(hint, LV_OPA_50, 0);
  // Round overlays (children of the real screen) keep the hint off the curve.
  const bool round_parent = BOARD_ROUND_UI && lv_obj_get_parent(parent) == lv_screen_active();
  if (round_parent) lv_obj_set_style_text_font(hint, &lv_font_montserrat_16, 0);
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, round_parent ? -48 : -6);
  lv_obj_set_ignore_layout(hint, true);
}

// ══════════════════════════════════════════════════════════════════════════════
//  SUB-SCREENS
// ══════════════════════════════════════════════════════════════════════════════

// ── GIF fullscreen (upper-left = smile, upper-right = sleep) ─────────────────
static void show_gif_fullscreen(const char *path)
{
  if (overlay_cont) return;
  overlay_cont = make_overlay(lv_color_black());
#if LV_USE_GIF
  if (storageAvailable) {
    uint32_t free_b  = heap_caps_get_free_size(MALLOC_CAP_8BIT);
    uint32_t largest = heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
    Serial.printf("[GIF] heap free=%u  largest=%u\n", free_b, largest);

    // ── RAM requirement — MEASURED on hardware, not estimated ─────────────────
    // The LVGL v9 GIF decoder allocates an ARGB8888 canvas of width × height × 4
    // plus decoder state. A 160×86 decode costs 84 056 bytes end to end
    // (canvas 55 040 + ~29 KB of state), measured identically on both boards via
    // the free/largest print above.
    //
    // ESP32-C6 largest free block at this point, measured:
    //   wifi.mode = ap   (web server up)   238 944 free / 221 172 largest
    //   wifi.mode = off                    277 296 free / 229 364 largest
    // So a 160×86 GIF has ~137 KB of headroom on the C6 — not the ~2 KB that an
    // earlier version of this comment implied by claiming "max ~77 KB free".
    // That figure was simply wrong; do not reintroduce it.
    //
    // !! YOU MUST STILL RESIZE BOTH GIF FILES ON THE SD CARD TO 160×86 PIXELS !!
    // Full panel resolution genuinely does not fit on the C6, for the real
    // reason: a 320×172 canvas is 220 160 bytes, and with decoder state that is
    // ~249 KB against the 221 KB largest block — short by roughly 28 KB.
    //    Tool: https://ezgif.com/resize
    //    Steps: Upload GIF → Width=160, Height=86, Resize → Download
    //    Save back to SD card overwriting the original filename.
    //
    // The widget is then scaled 2× by LVGL to fill the 320×172 screen.
    //
    // On the S3 the guard below never trips: PSRAM lives inside MALLOC_CAP_8BIT,
    // so `largest` is ~8 MB and the canvas is allocated there. Native-resolution
    // GIFs would fit on that board, but the assets are shared, so they stay
    // 160×86 for both.
    // ─────────────────────────────────────────────────────────────────────────

    // Measured need is 84 056; the threshold carries a small margin above it.
    if (!STORAGE->exists(storage_path(path))) {
      // lv_gif_set_src() only logs a warning and renders nothing, which looks
      // like a hung black screen. Say what is actually wrong instead.
      Serial.printf("[GIF] not found: %s (on %s)\n", storage_path(path), storage_label());
      lv_obj_t *err = lv_label_create(overlay_cont);
      lv_label_set_text_fmt(err, LV_SYMBOL_WARNING "  GIF not found on %s", storage_label());
      lv_obj_set_style_text_color(err, lv_color_white(), 0);
      lv_label_set_long_mode(err, LV_LABEL_LONG_MODE_WRAP);
      lv_obj_set_width(err, RUI(screenWidth - 20, 360));
      lv_obj_align(err, LV_ALIGN_CENTER, 0, 0);
    } else if (largest < 90000) {
      // One shortfall, two causes, opposite remedies. On a board that ships
      // PSRAM this nearly always means Tools -> PSRAM was left Disabled: the
      // canvas never reaches the 8MB pool, the heap is internal SRAM only, and
      // resizing the GIF would be wasted effort against a file that is already
      // correct. Only blame the asset when there is no PSRAM to enable (C6), or
      // when PSRAM is up and the block is still short.
      const bool psram_missing = (BOARD_EXPECTS_PSRAM != 0) && !psramFound();
      if (psram_missing) {
        Serial.printf("[GIF] only %u available — PSRAM is not enabled\n", (unsigned)largest);
        Serial.println("[GIF]   Fix: Arduino IDE -> Tools -> PSRAM -> \"OPI PSRAM\", re-upload.");
        Serial.println("[GIF]   The boot log must read \"PSRAM yes\". Do not resize the GIF.");
      } else {
        Serial.printf("[GIF] need ~84KB, only %u available — resize the GIF to 160x86\n",
                      (unsigned)largest);
      }
      lv_obj_t *err = lv_label_create(overlay_cont);
      lv_label_set_text(err, psram_missing
        ? LV_SYMBOL_WARNING "  PSRAM not enabled - set Tools > PSRAM > OPI PSRAM"
        : LV_SYMBOL_WARNING "  Not enough RAM - resize GIF to 160x86");
      lv_obj_set_style_text_color(err, lv_color_white(), 0);
      lv_label_set_long_mode(err, LV_LABEL_LONG_MODE_WRAP);
      lv_obj_set_width(err, RUI(screenWidth - 20, 360));
      lv_obj_align(err, LV_ALIGN_CENTER, 0, 0);
    } else {
      lv_obj_t *gif = lv_gif_create(overlay_cont);
      lv_obj_set_user_data(overlay_cont, gif);
      lv_gif_set_src(gif, path);

      uint32_t free_a = heap_caps_get_free_size(MALLOC_CAP_8BIT);
      Serial.printf("[GIF] after set_src: free=%u  consumed=%u\n",
                    free_a, free_b - free_a);

      // Scale 2× so a 160×86 source fills the 320×172 screen
      // (if you kept the original 320×172 GIF, remove the lv_image_set_scale line)
      // Round panel: 2.75× = 440×236, the width of the circle's middle band;
      // only the (black) far corners of the frame fall outside the glass.
      lv_image_set_scale(gif, RUI(512, 704));       // 256=1x  512=2x  704=2.75x
      lv_obj_align(gif, LV_ALIGN_CENTER, 0, 0);
      lv_obj_set_style_pad_all(gif, 0, 0);
      lv_obj_set_clickable(gif, true);
      lv_obj_add_event_cb(gif, overlay_close_event_cb, LV_EVENT_CLICKED, nullptr);
    }
  } else {
    lv_obj_t *err = lv_label_create(overlay_cont);
    lv_label_set_text(err, LV_SYMBOL_WARNING "  No storage available");
    lv_obj_set_style_text_color(err, lv_color_white(), 0);
    lv_obj_align(err, LV_ALIGN_CENTER, 0, 0);
  }
#else
  lv_obj_t *err = lv_label_create(overlay_cont);
  lv_label_set_text(err, LV_SYMBOL_WARNING "  Set LV_USE_GIF=1 in lv_conf.h");
  lv_obj_set_style_text_color(err, lv_color_white(), 0);
  lv_obj_align(err, LV_ALIGN_CENTER, 0, 0);
#endif
  // add_back_hint(overlay_cont);
}

// ── Tilt poll: runs every 400 ms ONLY while status screen is open ────────────
static void tilt_poll_cb(lv_timer_t * /*t*/)
{
  if (!imuReady || !overlay_cont) return;

  imu.update();
  imu.getAccel(&accelData); BOARD_IMU_REMAP(accelData);

  if (emotion_tilt_active) {
    // ── Emotion GIF mode (upper-left tap) ─────────────────────────────
    // Axes on this board (landscape, screen facing user):
    //   accelX > +0.4  → tilt backwards  → sleep
    //   accelX < -0.4  → tilt forward     → sad
    //   |accelY| > 0.4 → tilt left/right  → joy
    //   all near zero  → upright           → smile
    float x = accelData.accelX;
    float y = accelData.accelY;

    const char *desired = GIF_SMILE_PATH;  // safe default
    
    // DEAD_ZONE = 0.2 → more sensitive  
    // DEAD_ZONE = 0.3 → more stable
    const float DEAD_ZONE = 0.2f;

    if (fabsf(x) < DEAD_ZONE && fabsf(y) < DEAD_ZONE) {
      desired = GIF_SLEEP_PATH;   // one extreme
    }
    else if (x > 0.5f) {
      desired = GIF_SMILE_PATH;   // upright / neutral
    }
    else if (x < -0.5f) {
      desired = GIF_SAD_PATH;     // opposite extreme
    }
    else if (fabsf(y) > 0.5f) {
      desired = GIF_JOY_PATH;     // side tilt
    }

    if (desired && (!emotion_current_gif || strcmp(desired, emotion_current_gif) != 0)) {
      emotion_current_gif = desired;
      // Swap GIF in-place using the widget stored as overlay user_data
      lv_obj_t *gif = (lv_obj_t *)lv_obj_get_user_data(overlay_cont);
      if (gif) {
        lv_gif_set_src(gif, desired);
        Serial.printf("[EMOTION] GIF → %s\n", desired);
      }
    }
  } else {
    // ── Brightness mode (status screen) ───────────────────────────────
    float y = accelData.accelY;
    if      (y >  0.5f) set_brightness(brightnessPercent - 10);
    else if (y < -0.5f) set_brightness(brightnessPercent + 10);
  }
}

// ── Swipe left/right on the status screen: brightness ∓10% ───────────────────
// Same step and clamping as the tilt path above, deliberately: the two are meant
// to be interchangeable. Swipe works on every board, so this is the only
// brightness control on the S3, which has no IMU to tilt.
//
// LVGL sends at most one LV_EVENT_GESTURE per press (indev sets gesture_sent),
// so one swipe is one 10% step — swipe again for the next.
static void brightness_swipe_cb(lv_event_t * /*e*/)
{
  switch (lv_indev_get_gesture_dir(lv_indev_active())) {
    case LV_DIR_LEFT:  set_brightness(brightnessPercent - 10); break;
    case LV_DIR_RIGHT: set_brightness(brightnessPercent + 10); break;
    default: return;   // vertical swipe: leave it to the tap-to-return handler
  }
  swipe_consumed_tap = true;   // suppress the CLICKED that follows this gesture
}

// ── WiFi / NTP / Date status (lower-left) ────────────────────────────────────
static void show_status_screen(void)
{
  if (overlay_cont) return;
  overlay_cont = make_overlay(lv_color_make(10, 14, 26));

  // ── Title: date replaces plain "Status" label ─────────────────────────────
  // Screen is 172px tall (landscape). Title sits at top, separator at y=30,
  // leaving three evenly-spaced rows below for WiFi, NTP and Brightness.
  lv_obj_t *title = lv_label_create(overlay_cont);
  {
    time_t    now = time(nullptr);
    struct tm t;
    localtime_r(&now, &t);
    if (now > 1735689600UL) {  // RTC sane (> 2026) — show date
      static const char *wday[]  = {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
      static const char *month[] = {"Jan","Feb","Mar","Apr","May","Jun",
                                     "Jul","Aug","Sep","Oct","Nov","Dec"};
      char date_buf[28];
      snprintf(date_buf, sizeof(date_buf), "%s %d %s %d",
               wday[t.tm_wday], t.tm_mday, month[t.tm_mon], 1900 + t.tm_year);
      lv_label_set_text(title, date_buf);
    } else {
      lv_label_set_text(title, "Status");  // RTC not set yet
    }
  }
  lv_obj_set_style_text_font(title, RUI(&lv_font_montserrat_14, &lv_font_montserrat_24), 0);
  lv_obj_set_style_text_color(title, lv_color_make(180, 180, 220), 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, RUI(8, 72));
  lv_obj_set_ignore_layout(title, true);

  // ── Separator ─────────────────────────────────────────────────────────────
  lv_obj_t *sep = lv_obj_create(overlay_cont);
  lv_obj_set_size(sep, RUI(LV_PCT(85), 320), 1);
  lv_obj_set_style_bg_color(sep, lv_color_make(50, 60, 100), 0);
  lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(sep, 0, 0);
  lv_obj_set_style_radius(sep, 0, 0);
  lv_obj_align(sep, LV_ALIGN_TOP_MID, 0, RUI(30, 112));
  lv_obj_set_ignore_layout(sep, true);

  // ── Row 1: WiFi  (y = -28 from mid = ~58px from top) ─────────────────────
  lv_obj_t *wifi_icon = lv_label_create(overlay_cont);
  lv_label_set_text(wifi_icon, LV_SYMBOL_WIFI);
  lv_color_t wifi_color;
  if      (wifiMode == WM_STA && wifiConnected) wifi_color = lv_color_make(80, 200, 120);  // green
  else if (wifiMode == WM_AP)                   wifi_color = lv_color_make(80, 180, 220);  // cyan
  else if (wifiMode == WM_CONNECTING)           wifi_color = lv_color_make(220, 160, 50);  // amber
  else if (wifiMode == WM_OFF)                  wifi_color = lv_color_make(120, 120, 140); // grey
  else                                          wifi_color = lv_color_make(200, 80, 80);   // red
  lv_obj_set_style_text_color(wifi_icon, wifi_color, 0);
  lv_obj_align(wifi_icon, LV_ALIGN_LEFT_MID, RUI(20, 56), RUI(-28, -46));
  lv_obj_set_ignore_layout(wifi_icon, true);

  lv_obj_t *wifi_val = lv_label_create(overlay_cont);
  if (wifiMode == WM_STA && wifiConnected) {
    // Truncate SSID to avoid overflowing the 320px screen
    char ssid_buf[28];
    strncpy(ssid_buf, WiFi.SSID().c_str(), 24); ssid_buf[24] = '\0';
    lv_label_set_text(wifi_val, ssid_buf);
  } else if (wifiMode == WM_AP) {
    char ap_buf[32];
    snprintf(ap_buf, sizeof(ap_buf), "AP  %s", WiFi.softAPIP().toString().c_str());
    lv_label_set_text(wifi_val, ap_buf);
  } else if (wifiMode == WM_CONNECTING) {
    lv_label_set_text(wifi_val, "Connecting...");
  } else if (wifiMode == WM_OFF) {
    lv_label_set_text(wifi_val, "Off  (airplane)");
  } else if (wifiMode == WM_RETRY) {
    // Show the wait so it is obvious the clock is idle, not stuck retrying
    int32_t remain = (int32_t)(wifi_retry_at - millis());
    if (remain < 0) remain = 0;
    char rbuf[32];
    snprintf(rbuf, sizeof(rbuf), "Retry in %lds", (long)(remain / 1000));
    lv_label_set_text(wifi_val, rbuf);
  } else if (wifiMode == WM_FAILED) {
    lv_label_set_text(wifi_val, "Failed  (check password)");
  } else {
    lv_label_set_text(wifi_val, "Offline");
  }
  lv_obj_set_style_text_color(wifi_val, wifi_color, 0);
  lv_obj_align(wifi_val, LV_ALIGN_LEFT_MID, RUI(44, 100), RUI(-28, -46));
  lv_obj_set_ignore_layout(wifi_val, true);

  // Long-press anywhere on the status overlay shows the WiFi detail popup
  // (SSID / IP / URL) — mirrors how the battery screen shows the shutdown popup.
  lv_obj_add_event_cb(overlay_cont, wifi_status_longpress_cb,
                      LV_EVENT_LONG_PRESSED, nullptr);

  // ── Row 2: NTP  (y = 0 from mid = 86px from top) ─────────────────────────
  // In AP and OFF mode there is no uplink, so "not synced" would read as a
  // fault when it is simply not applicable — say so explicitly instead.
  const char *ntp_txt;
  lv_color_t  ntp_col;
  if (timeSynced) {
    ntp_txt = "NTP: synced";        ntp_col = lv_color_make(80, 200, 120);
  } else if (wifiMode == WM_OFF) {
    ntp_txt = "NTP: off";           ntp_col = lv_color_make(120, 120, 140);
  } else if (wifiMode == WM_AP) {
    ntp_txt = "NTP: n/a  (AP mode)";ntp_col = lv_color_make(120, 120, 140);
  } else {
    ntp_txt = "NTP: not synced";    ntp_col = lv_color_make(200, 160, 50);
  }

  lv_obj_t *ntp_icon = lv_label_create(overlay_cont);
  lv_label_set_text(ntp_icon, LV_SYMBOL_REFRESH);
  lv_obj_set_style_text_color(ntp_icon, ntp_col, 0);
  lv_obj_align(ntp_icon, LV_ALIGN_LEFT_MID, RUI(20, 56), 0);
  lv_obj_set_ignore_layout(ntp_icon, true);

  lv_obj_t *ntp_val = lv_label_create(overlay_cont);
  lv_label_set_text(ntp_val, ntp_txt);
  lv_obj_set_style_text_color(ntp_val, ntp_col, 0);
  lv_obj_align(ntp_val, LV_ALIGN_LEFT_MID, RUI(44, 100), 0);
  lv_obj_set_ignore_layout(ntp_val, true);

  // ── Row 3: Brightness  (y = +28 from mid = ~114px from top) ──────────────
  label_brightness = lv_label_create(overlay_cont);
  brightness_label_refresh(brightnessPercent);
  lv_obj_set_style_text_color(label_brightness, lv_color_make(200, 200, 100), 0);
  lv_obj_align(label_brightness, LV_ALIGN_LEFT_MID, RUI(20, 56), RUI(28, 46));
  lv_obj_set_ignore_layout(label_brightness, true);

  // Swipe left/right to adjust brightness — available on both boards.
  //
  // GESTURE_BUBBLE must be cleared here or this callback never runs. LVGL sets
  // that flag on every object created with a parent (lv_obj.c), and
  // indev_gesture() walks *up* from the pressed object for as long as it is set —
  // so with it left on, the walk passes straight over this overlay and delivers
  // the event to the screen, whose parent is NULL. Clearing it makes the overlay
  // the end of the walk, which also means a gesture starting on a child (the
  // separator is clickable, being an lv_obj) still lands here.
  lv_obj_set_gesture_bubble(overlay_cont, false);
  lv_obj_add_event_cb(overlay_cont, brightness_swipe_cb, LV_EVENT_GESTURE, nullptr);

  // Start tilt poll timer — 400 ms, runs while this screen is open. Skipped
  // without an IMU, matching the guarded path at the emotion overlay;
  // tilt_poll_cb() would early-return anyway.
  if (imuReady && !tilt_timer)
    tilt_timer = lv_timer_create(tilt_poll_cb, 400, nullptr);

  add_back_hint(overlay_cont);
}

// ── Battery (lower-right) ─────────────────────────────────────────────────────
static void show_battery_screen(void)
{
  if (overlay_cont) return;
  overlay_cont = make_overlay(lv_color_make(14, 14, 26));

  // Read immediately for the initial title
  uint16_t mv_now  = BOARD_BATTERY_MV();
  float    v_now   = mv_now / 1000.0f;
  int      pct_now = battery_voltage_to_percent(v_now);

  // ── Title: icon + "Battery" + live % (updated by battery_timer_callback) ──
  label_percent = lv_label_create(overlay_cont);
  const int st_now = BOARD_CHARGE_STATE();
  lv_label_set_text_fmt(label_percent, "%s%s  Battery  %d%%",
                        battery_charge_prefix(st_now), battery_icon(pct_now), pct_now);
  lv_obj_set_style_text_font(label_percent, RUI(&lv_font_montserrat_14, &lv_font_montserrat_24), 0);
  lv_color_t title_c = lv_color_make(180, 180, 220);
  battery_charge_color(st_now, &title_c);
  lv_obj_set_style_text_color(label_percent, title_c, 0);
  lv_obj_align(label_percent, LV_ALIGN_TOP_MID, 0, RUI(8, 72));
  lv_obj_set_ignore_layout(label_percent, true);

  lv_obj_t *sep = lv_obj_create(overlay_cont);
  lv_obj_set_size(sep, RUI(LV_PCT(85), 320), 1);
  lv_obj_set_style_bg_color(sep, lv_color_make(50, 60, 100), 0);
  lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(sep, 0, 0);
  lv_obj_set_style_radius(sep, 0, 0);
  lv_obj_align(sep, LV_ALIGN_TOP_MID, 0, RUI(30, 112));
  lv_obj_set_ignore_layout(sep, true);

  // ── Row 1: Voltage ────────────────────────────────────────────────────────
  lv_obj_t *v_key = lv_label_create(overlay_cont);
  lv_label_set_text(v_key, "Voltage");
  lv_obj_set_style_text_color(v_key, lv_color_make(140, 140, 180), 0);
  lv_obj_align(v_key, LV_ALIGN_LEFT_MID, RUI(24, 64), RUI(-34, -70));
  lv_obj_set_ignore_layout(v_key, true);

  label_voltage = lv_label_create(overlay_cont);
  lv_label_set_text(label_voltage, "--- V");
  lv_obj_set_style_text_font(label_voltage, RUI(&lv_font_montserrat_14, &lv_font_montserrat_24), 0);
  lv_obj_set_style_text_color(label_voltage, lv_color_make(100, 220, 120), 0);
  lv_obj_align(label_voltage, LV_ALIGN_RIGHT_MID, RUI(-24, -64), RUI(-34, -70));
  lv_obj_set_ignore_layout(label_voltage, true);

  // ── Row 2: ADC raw ────────────────────────────────────────────────────────
  lv_obj_t *adc_key = lv_label_create(overlay_cont);
  lv_label_set_text(adc_key, BOARD_BATTERY_RAW_LABEL);   // "ADC raw" / "PMIC mV"
  lv_obj_set_style_text_color(adc_key, lv_color_make(140, 140, 180), 0);
  lv_obj_align(adc_key, LV_ALIGN_LEFT_MID, RUI(24, 64), RUI(-12, -26));
  lv_obj_set_ignore_layout(adc_key, true);

  label_adc_raw = lv_label_create(overlay_cont);
  lv_label_set_text(label_adc_raw, "---");
  lv_obj_set_style_text_font(label_adc_raw, RUI(&lv_font_montserrat_14, &lv_font_montserrat_24), 0);
  lv_obj_set_style_text_color(label_adc_raw, lv_color_white(), 0);
  lv_obj_align(label_adc_raw, LV_ALIGN_RIGHT_MID, RUI(-24, -64), RUI(-12, -26));
  lv_obj_set_ignore_layout(label_adc_raw, true);

  // ── Row 3: Firmware version ──────────────────────────────────────────────
  lv_obj_t *fw_key = lv_label_create(overlay_cont);
  lv_label_set_text(fw_key, "Firmware");
  lv_obj_set_style_text_color(fw_key, lv_color_make(140, 140, 180), 0);
  lv_obj_align(fw_key, LV_ALIGN_LEFT_MID, RUI(24, 64), RUI(10, 18));
  lv_obj_set_ignore_layout(fw_key, true);

  lv_obj_t *fw_val = lv_label_create(overlay_cont);
  lv_label_set_text(fw_val, FW_VERSION);
  lv_obj_set_style_text_font(fw_val, RUI(&lv_font_montserrat_14, &lv_font_montserrat_24), 0);
  lv_obj_set_style_text_color(fw_val, lv_color_white(), 0);
  lv_obj_align(fw_val, LV_ALIGN_RIGHT_MID, RUI(-24, -64), RUI(10, 18));
  lv_obj_set_ignore_layout(fw_val, true);

  // ── Row 4: Temperatures ──────────────────────────────────────────────────
  // LCD: "Temp" key + values on the right, like the rows above. Round: one
  // centred line (three values do not fit beside a key on the curve).
#if !BOARD_ROUND_UI
  lv_obj_t *t_key = lv_label_create(overlay_cont);
  lv_label_set_text(t_key, "Temp");
  lv_obj_set_style_text_color(t_key, lv_color_make(140, 140, 180), 0);
  lv_obj_align(t_key, LV_ALIGN_LEFT_MID, 24, 32);
  lv_obj_set_ignore_layout(t_key, true);
#endif
  label_temps = lv_label_create(overlay_cont);
  lv_label_set_text(label_temps, "--");
  lv_obj_set_style_text_font(label_temps, RUI(&lv_font_montserrat_14, &lv_font_montserrat_24), 0);
  lv_obj_set_style_text_color(label_temps, lv_color_make(240, 170, 90), 0);
#if BOARD_ROUND_UI
  lv_obj_align(label_temps, LV_ALIGN_CENTER, 0, 64);
#else
  lv_obj_align(label_temps, LV_ALIGN_RIGHT_MID, -24, 32);
#endif
  lv_obj_set_ignore_layout(label_temps, true);

  // ── Row 4: Power-off hint ─────────────────────────────────────────────────
  lv_obj_t *pwr_hint = lv_label_create(overlay_cont);
  lv_label_set_text(pwr_hint, LV_SYMBOL_POWER "  hold for deep sleep");
  lv_obj_set_style_text_color(pwr_hint, lv_color_make(160, 100, 100), 0);
  lv_obj_set_style_text_opa(pwr_hint, LV_OPA_70, 0);
#if BOARD_ROUND_UI
  lv_obj_set_style_text_font(pwr_hint, &lv_font_montserrat_16, 0);
  lv_obj_align(pwr_hint, LV_ALIGN_CENTER, 0, 102);
#else
  lv_obj_align(pwr_hint, LV_ALIGN_LEFT_MID, 24, 56);
#endif
  lv_obj_set_ignore_layout(pwr_hint, true);

  // Long-press triggers the 5-second shutdown countdown popup
  lv_obj_add_event_cb(overlay_cont, battery_longpress_cb,
                      LV_EVENT_LONG_PRESSED, nullptr);

  battery_timer_callback(nullptr);
  add_back_hint(overlay_cont);
}

// ══════════════════════════════════════════════════════════════════════════════
//  ALARM SCREEN
//  Layout (landscape 320×172):
//
//    ┌─────────────────────────────────────────┐
//    │           Set Alarm                     │  y=8  title
//    │  ─────────────────────────────────────  │  y=28 separator
//    │     ▲            ▲                      │
//    │   [ HH ]  :  [ mm ]    [ ON / OFF ]     │  tap ▲/▼ to step, tap ON/OFF
//    │     ▼            ▼                      │
//    │                                         │
//    │       hold anywhere to save & exit      │  hint
//    └─────────────────────────────────────────┘
//
//  Each of HH, mm and ON/OFF has two invisible tap zones (top/bottom half).
//  Long-press anywhere saves and closes.
// ══════════════════════════════════════════════════════════════════════════════

// ══════════════════════════════════════════════════════════════════════════════
//  CAROUSEL + EDITORS
//  Long-press → carousel: ◀ [ CLOCK | TIMER | ALARM | WiFi ] ▶
//  Tap centre → open editor (HH:MM + toggle). Long-press → save + exit to clock.
//  WiFi: tap centre to open the mode editor (◀ WiFi | AP | OFF ▶).
// ══════════════════════════════════════════════════════════════════════════════

// ── Carousel / editor state ───────────────────────────────────────────────────
static lv_obj_t *editor_cont   = nullptr;
static lv_obj_t *se_hour_lbl   = nullptr;
static lv_obj_t *se_min_lbl    = nullptr;
static lv_obj_t *se_onoff_lbl  = nullptr;
static int  edit_hour           = 0;
static int  edit_min            = 0;
static int  edit_sec            = 0;     // timer seconds (round timer editor only)
static bool edit_enabled        = false;
static int  edit_day            = 1;
static int  edit_month          = 1;   // 1-12
static int  edit_year           = 2026;
static lv_obj_t *se_day_lbl     = nullptr;
static lv_obj_t *se_mon_lbl     = nullptr;
static lv_obj_t *se_yr_lbl      = nullptr;

// ── WiFi mode editor state ────────────────────────────────────────────────────
// wifi_editor_sel is the *pending* choice: nothing is applied or written to the
// SD card until the long-press commits it, so browsing the options costs
// nothing and the radio is torn down at most once per visit.
static uint8_t   wifi_editor_sel = WCFG_WIFI;
static lv_obj_t *se_wifi_lbl     = nullptr;   // big mode name
static lv_obj_t *se_wifi_desc    = nullptr;   // one-line explanation
static lv_obj_t *se_wifi_dot[3]  = {nullptr, nullptr, nullptr};

// Every path that deletes editor_cont must drop these pointers with it —
// the labels are children of editor_cont and are freed along with it.
static void se_wifi_labels_reset()
{
  se_wifi_lbl = se_wifi_desc = nullptr;
  for (int i = 0; i < 3; i++) se_wifi_dot[i] = nullptr;
}

// ── Flash animation ───────────────────────────────────────────────────────────
static void se_flash_cb(void *obj, int32_t v)
{ lv_obj_set_style_text_opa((lv_obj_t*)obj,(lv_opa_t)v,0); }

static void se_flash(lv_obj_t *lbl)
{
  if (!lbl) return;
  lv_anim_t a; lv_anim_init(&a);
  lv_anim_set_var(&a,lbl);
  lv_anim_set_exec_cb(&a,se_flash_cb);
  lv_anim_set_values(&a,LV_OPA_30,LV_OPA_COVER);
  lv_anim_set_duration(&a,120);
  lv_anim_start(&a);
}

static void se_refresh()
{
  if (!se_hour_lbl) return;
  lv_label_set_text_fmt(se_hour_lbl,"%02d",edit_hour);
  lv_label_set_text_fmt(se_min_lbl, "%02d",edit_min);
  if (se_onoff_lbl) {
    if (carousel_idx == 1)  // Timer: Ready!/Not yet
      lv_label_set_text(se_onoff_lbl, edit_enabled?"#00e070 Ready!#":"#808080 Not yet#");
    else                    // Alarm: ON/OFF
      lv_label_set_text(se_onoff_lbl, edit_enabled?"#00e070 ON#":"#808080 OFF#");
  }
  se_flash(se_hour_lbl); se_flash(se_min_lbl); se_flash(se_onoff_lbl);
  // Date labels (only populated by open_clock_editor)
  static const char *mon_names[] = {"Jan","Feb","Mar","Apr","May","Jun",
                                     "Jul","Aug","Sep","Oct","Nov","Dec"};
  if (se_day_lbl) lv_label_set_text_fmt(se_day_lbl, "%02d", edit_day);
  if (se_mon_lbl) lv_label_set_text(se_mon_lbl, mon_names[edit_month-1]);
  if (se_yr_lbl)  lv_label_set_text_fmt(se_yr_lbl,  "%d",   edit_year);
  se_flash(se_day_lbl); se_flash(se_mon_lbl); se_flash(se_yr_lbl);
}

// ── Forward refs ──────────────────────────────────────────────────────────────
static void modal_longpress_cb(lv_event_t *e);
static void carousel_build(void);

// ── Invisible tap-zone helper ─────────────────────────────────────────────────
static lv_obj_t *se_zone(lv_obj_t *p,int x,int y,int w,int h,lv_event_cb_t cb)
{
  lv_obj_t *z=lv_obj_create(p);
  lv_obj_set_size(z,w,h); lv_obj_set_pos(z,x,y);
  lv_obj_set_style_bg_opa(z,LV_OPA_TRANSP,0);
  lv_obj_set_style_border_width(z,0,0); lv_obj_set_style_pad_all(z,0,0);
  lv_obj_set_style_radius(z,0,0); lv_obj_set_style_shadow_width(z,0,0);
  lv_obj_set_scrollable(z, false);
  lv_obj_add_event_cb(z,cb,LV_EVENT_PRESSED,nullptr);
  lv_obj_add_event_cb(z,modal_longpress_cb,LV_EVENT_LONG_PRESSED,nullptr);
  return z;
}

// se_zone() for screens with a round layout: same zone, coordinates written for
// the 320x172 screen and mapped with RX/RY/RS. Identical to se_zone() on the
// LCD boards. (se_zone() itself stays literal: screens still on the legacy
// stage use it.)
#if BOARD_ROUND_UI
static lv_obj_t *se_zone_r(lv_obj_t *p,int x,int y,int w,int h,lv_event_cb_t cb)
{
  return se_zone(p, RX(x), RY(y), RS(w), RS(h), cb);
}
#else
  #define se_zone_r se_zone    // literally the same call on the LCD boards
#endif

// ── Value edit callbacks ───────────────────────────────────────────────────────
static void se_h_up(lv_event_t*e){if(lv_event_get_code(e)==LV_EVENT_PRESSED){edit_hour=(edit_hour+1)%24;se_refresh();}}
static void se_h_dn(lv_event_t*e){if(lv_event_get_code(e)==LV_EVENT_PRESSED){edit_hour=(edit_hour+23)%24;se_refresh();}}
static void se_m_up(lv_event_t*e){if(lv_event_get_code(e)==LV_EVENT_PRESSED){edit_min=(edit_min+1)%60;se_refresh();}}
static void se_m_dn(lv_event_t*e){if(lv_event_get_code(e)==LV_EVENT_PRESSED){edit_min=(edit_min+59)%60;se_refresh();}}
static void se_tog(lv_event_t*e) {if(lv_event_get_code(e)==LV_EVENT_PRESSED){edit_enabled=!edit_enabled;se_refresh();}}

// ── WiFi mode editor: refresh + left/right selection ──────────────────────────
// Mirrors se_refresh() for the HH:MM editors — repaints the labels in place and
// flashes them so a tap is always visibly acknowledged.
static void wifi_editor_refresh()
{
  if (!se_wifi_lbl) return;

  static const char *names[3] = {"WiFi", "AP", "OFF"};
  static const char *descs[3] = {"join your network",
                                 "hotspot only, no NTP",
                                 "airplane mode"};
  const lv_color_t cols[3] = {lv_color_make(80, 200, 120),   // WiFi  green
                              lv_color_make(80, 180, 220),   // AP     cyan
                              lv_color_make(200, 80,  80)};  // OFF    red
  const uint8_t s = (wifi_editor_sel > WCFG_OFF) ? WCFG_WIFI : wifi_editor_sel;

  lv_label_set_text(se_wifi_lbl, names[s]);
  lv_obj_set_style_text_color(se_wifi_lbl, cols[s], 0);
  if (se_wifi_desc) lv_label_set_text(se_wifi_desc, descs[s]);

  // Dots mark which of the three options is selected
  for (int i = 0; i < 3; i++) {
    if (!se_wifi_dot[i]) continue;
    lv_label_set_text(se_wifi_dot[i], (i == s) ? "\xe2\x97\x8f" : "\xe2\x97\x8b"); // "●" : "○"
    lv_obj_set_style_text_color(se_wifi_dot[i],
      (i == s) ? lv_color_white() : lv_color_make(80, 80, 100), 0);
  }

  se_flash(se_wifi_lbl);
  se_flash(se_wifi_desc);
}

static void se_wifi_prev(lv_event_t*e)
{ if(lv_event_get_code(e)==LV_EVENT_PRESSED){wifi_editor_sel=(uint8_t)((wifi_editor_sel+2)%3);wifi_editor_refresh();} }
static void se_wifi_next(lv_event_t*e)
{ if(lv_event_get_code(e)==LV_EVENT_PRESSED){wifi_editor_sel=(uint8_t)((wifi_editor_sel+1)%3);wifi_editor_refresh();} }

// Days in month (leap-year aware)
static int days_in_month(int m, int y)
{
  static const int dim[] = {31,28,31,30,31,30,31,31,30,31,30,31};
  if (m==2 && ((y%4==0&&y%100!=0)||(y%400==0))) return 29;
  return dim[m-1];
}
static void se_day_up(lv_event_t*e){if(lv_event_get_code(e)==LV_EVENT_PRESSED){int d=days_in_month(edit_month,edit_year);edit_day=edit_day%d+1;se_refresh();}}
static void se_day_dn(lv_event_t*e){if(lv_event_get_code(e)==LV_EVENT_PRESSED){int d=days_in_month(edit_month,edit_year);edit_day=(edit_day-2+d)%d+1;se_refresh();}}
static void se_mon_up(lv_event_t*e){if(lv_event_get_code(e)==LV_EVENT_PRESSED){edit_month=edit_month%12+1;int d=days_in_month(edit_month,edit_year);if(edit_day>d)edit_day=d;se_refresh();}}
static void se_mon_dn(lv_event_t*e){if(lv_event_get_code(e)==LV_EVENT_PRESSED){edit_month=(edit_month-2+12)%12+1;int d=days_in_month(edit_month,edit_year);if(edit_day>d)edit_day=d;se_refresh();}}
static void se_yr_up(lv_event_t*e){if(lv_event_get_code(e)==LV_EVENT_PRESSED){edit_year++;se_refresh();}}
static void se_yr_dn(lv_event_t*e){if(lv_event_get_code(e)==LV_EVENT_PRESSED){if(edit_year>2026)edit_year--;se_refresh();}}

// ── Clock editor: HH:MM on top row + DD/MON/YYYY on second row ───────────────
static void open_clock_editor()
{
  if (editor_cont) { lv_obj_delete(editor_cont); editor_cont=nullptr; }
  se_hour_lbl=se_min_lbl=se_onoff_lbl=nullptr;
  se_wifi_labels_reset();
  se_day_lbl=se_mon_lbl=se_yr_lbl=nullptr;

  // Pre-load current RTC
  time_t n=time(nullptr); struct tm t; localtime_r(&n,&t);
  edit_hour  = t.tm_hour;
  edit_min   = t.tm_min;
  edit_day   = t.tm_mday;
  edit_month = t.tm_mon + 1;
  edit_year  = 1900 + t.tm_year;

  editor_cont=lv_obj_create(modal_cont);
  lv_obj_set_size(editor_cont,DISP_H_RES,DISP_V_RES); lv_obj_set_pos(editor_cont,0,0);
  lv_obj_set_style_bg_color(editor_cont,RUI(lv_color_make(8,12,28),lv_color_black()),0);
  lv_obj_set_style_bg_opa(editor_cont,LV_OPA_COVER,0);
  lv_obj_set_style_border_width(editor_cont,0,0);
  lv_obj_set_style_pad_all(editor_cont,0,0);
  lv_obj_set_style_radius(editor_cont,0,0);
  lv_obj_set_scrollable(editor_cont, false);
  lv_obj_add_event_cb(editor_cont,modal_longpress_cb,LV_EVENT_LONG_PRESSED,nullptr);

  // ── Layout constants ────────────────────────────────────────────────────────
  // Time row  (montserrat_48): centred at y=24, height=48
  const int TY=24, TH=48, TA=16;  // top-row y, height, arrow height
  // Date row  (montserrat_16): centred at y=96, height=20
  const int DY=112, DH=20, DA=16;  // date-row y, height, arrow height
  // Time columns — row spans 76..244, centred on x=160 (76px margin each side)
  const int HX=76,HW=60, MX=184,MW=60;
  // Date columns — row spans 66..254, centred on x=160 (66px margin each side)
  const int DDX=66,DDW=36, MOX=126,MOW=44, YX=196,YW=58;
  // Touch-zone columns: each field owns the territory out to the midpoint of the
  // gap with its neighbour, so no dead strips remain between the fields.
  const int ZL=40, ZR=280;                // outer margins (match the divider)
  const int ZTM=(HX+HW+MX)/2;             // 160 — HH | mm boundary
  const int ZD1=(DDX+DDW+MOX)/2;          // 114 — DD | MON boundary
  const int ZD2=(MOX+MOW+YX)/2;           // 183 — MON | YYYY boundary

  auto mkcont=[&](int x,int w,int y,int h)->lv_obj_t*{
    lv_obj_t*cont=lv_obj_create(editor_cont);
    lv_obj_set_size(cont,RS(w),RS(h)); lv_obj_set_pos(cont,RX(x),RY(y));
    lv_obj_set_style_bg_opa(cont,LV_OPA_TRANSP,0);
    lv_obj_set_style_border_width(cont,0,0); lv_obj_set_style_pad_all(cont,0,0);
    lv_obj_set_style_radius(cont,0,0); lv_obj_set_scrollable(cont, false);
    lv_obj_set_clickable(cont, false);   // decorative only — never eat a touch
    return cont;
  };
  auto mkarr=[&](int x,int w,int y,const char*s,bool small){
    lv_obj_t*a=lv_label_create(editor_cont); lv_label_set_text(a,s);
    lv_obj_set_style_text_color(a,lv_color_make(100,120,200),0);
    if (small) lv_obj_set_style_text_font(a,RF_14,0);
    lv_obj_set_pos(a,RX(x),RY(y)); lv_obj_set_width(a,RS(w));
    lv_obj_set_style_text_align(a,LV_TEXT_ALIGN_CENTER,0);
  };

  // ── Time row ─────────────────────────────────────────────────────────────
  lv_obj_t*hc=mkcont(HX,HW,TY,TH);
  se_hour_lbl=lv_label_create(hc);
  lv_obj_set_style_text_font(se_hour_lbl,RF_DIGITS48,0);
  lv_obj_set_style_text_color(se_hour_lbl,lv_color_white(),0);
  lv_obj_set_size(se_hour_lbl,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
  lv_obj_align(se_hour_lbl,LV_ALIGN_CENTER,0,0);

  lv_obj_t*col=lv_label_create(editor_cont); lv_label_set_text(col,":");
  lv_obj_set_style_text_font(col,RF_DIGITS48,0);
  lv_obj_set_style_text_color(col,lv_color_make(140,140,180),0);
  lv_obj_set_pos(col,RX(158),RY(TY));   // midpoint of the HH/mm gap, less the 2px optical nudge

  lv_obj_t*mc=mkcont(MX,MW,TY,TH);
  se_min_lbl=lv_label_create(mc);
  lv_obj_set_style_text_font(se_min_lbl,RF_DIGITS48,0);
  lv_obj_set_style_text_color(se_min_lbl,lv_color_white(),0);
  lv_obj_set_size(se_min_lbl,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
  lv_obj_align(se_min_lbl,LV_ALIGN_CENTER,0,0);

  mkarr(HX,HW,TY-TA,LV_SYMBOL_UP,false);
  mkarr(HX,HW,TY+TH,LV_SYMBOL_DOWN,false);
  mkarr(MX,MW,TY-TA,LV_SYMBOL_UP,false);
  mkarr(MX,MW,TY+TH,LV_SYMBOL_DOWN,false);

  // Touch zones are derived from the drawn geometry so they can't drift again:
  //   t_top = top edge of the ▲ arrows,  t_mid = split point,
  //   t_bot = top edge of the date ▲ arrows (hand-off to the date row).
  int t_mid = TY+TH/2;   //  48
  int t_top = TY-TA;     //   8  — same y as mkarr(...,TY-TA,...)
  int t_bot = DY-DA;     //  96  — same y as mkarr(...,DY-DA,...)
  se_zone_r(editor_cont,ZL, t_top,ZTM-ZL,t_mid-t_top,se_h_up);
  se_zone_r(editor_cont,ZL, t_mid,ZTM-ZL,t_bot-t_mid,se_h_dn);
  se_zone_r(editor_cont,ZTM,t_top,ZR-ZTM,t_mid-t_top,se_m_up);
  se_zone_r(editor_cont,ZTM,t_mid,ZR-ZTM,t_bot-t_mid,se_m_dn);

  // ── Thin divider between time and date rows ───────────────────────────────
  lv_obj_t*div=lv_obj_create(editor_cont);
  lv_obj_set_size(div,RS(240),1); lv_obj_set_pos(div,RX(40),RY(DY-DA-4));   // y=92, above date ▲
  lv_obj_set_style_bg_color(div,lv_color_make(50,60,100),0);
  lv_obj_set_style_bg_opa(div,LV_OPA_COVER,0);
  lv_obj_set_style_border_width(div,0,0); lv_obj_set_style_radius(div,0,0);
  lv_obj_set_clickable(div, false);   // sits inside the HH/mm ▼ zone

  // ── Date row ─────────────────────────────────────────────────────────────
  lv_obj_t*dc=mkcont(DDX,DDW,DY,DH);
  se_day_lbl=lv_label_create(dc);
  lv_obj_set_style_text_font(se_day_lbl,RF_16,0);
  lv_obj_set_style_text_color(se_day_lbl,lv_color_white(),0);
  lv_obj_set_size(se_day_lbl,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
  lv_obj_align(se_day_lbl,LV_ALIGN_CENTER,0,0);

  lv_obj_t*s1=lv_label_create(editor_cont); lv_label_set_text(s1,"/");
  lv_obj_set_style_text_font(s1,RF_16,0);
  lv_obj_set_style_text_color(s1,lv_color_make(140,140,180),0);
  lv_obj_set_pos(s1,RX(DDX+DDW),RY(DY+1));

  lv_obj_t*mnc=mkcont(MOX,MOW,DY,DH);
  se_mon_lbl=lv_label_create(mnc);
  lv_obj_set_style_text_font(se_mon_lbl,RF_16,0);
  lv_obj_set_style_text_color(se_mon_lbl,lv_color_white(),0);
  lv_obj_set_size(se_mon_lbl,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
  lv_obj_align(se_mon_lbl,LV_ALIGN_CENTER,0,0);

  lv_obj_t*s2=lv_label_create(editor_cont); lv_label_set_text(s2,"/");
  lv_obj_set_style_text_font(s2,RF_16,0);
  lv_obj_set_style_text_color(s2,lv_color_make(140,140,180),0);
  lv_obj_set_pos(s2,RX(MOX+MOW),RY(DY+1));

  lv_obj_t*yc=mkcont(YX,YW,DY,DH);
  se_yr_lbl=lv_label_create(yc);
  lv_obj_set_style_text_font(se_yr_lbl,RF_16,0);
  lv_obj_set_style_text_color(se_yr_lbl,lv_color_white(),0);
  lv_obj_set_size(se_yr_lbl,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
  lv_obj_align(se_yr_lbl,LV_ALIGN_CENTER,0,0);

  int d_mid=DY+DH/2;
  mkarr(DDX,DDW,DY-DA,LV_SYMBOL_UP,true);
  mkarr(DDX,DDW,DY+DH+2,LV_SYMBOL_DOWN,true);
  mkarr(MOX,MOW,DY-DA,LV_SYMBOL_UP,true);
  mkarr(MOX,MOW,DY+DH+2,LV_SYMBOL_DOWN,true);
  mkarr(YX, YW, DY-DA,LV_SYMBOL_UP,true);
  mkarr(YX, YW, DY+DH+2,LV_SYMBOL_DOWN,true);

  se_zone_r(editor_cont,ZL, DY-DA,ZD1-ZL, DH/2+DA,   se_day_up);
  se_zone_r(editor_cont,ZL, d_mid,ZD1-ZL, DH/2+DA+4, se_day_dn);
  se_zone_r(editor_cont,ZD1,DY-DA,ZD2-ZD1,DH/2+DA,   se_mon_up);
  se_zone_r(editor_cont,ZD1,d_mid,ZD2-ZD1,DH/2+DA+4, se_mon_dn);
  se_zone_r(editor_cont,ZD2,DY-DA,ZR-ZD2, DH/2+DA,   se_yr_up);
  se_zone_r(editor_cont,ZD2,d_mid,ZR-ZD2, DH/2+DA+4, se_yr_dn);

  lv_obj_t*hint=lv_label_create(editor_cont);
  lv_label_set_text(hint,"hold to save & exit");
  lv_obj_set_style_text_color(hint,lv_color_make(100,100,120),0);
  lv_obj_set_style_text_opa(hint,LV_OPA_60,0);
#if BOARD_ROUND_UI
  lv_obj_set_style_text_font(hint,RF_HINT,0);   // LCD keeps the theme default
#endif
  lv_obj_align(hint,LV_ALIGN_BOTTOM_MID,0,RYB(-4));

  se_refresh();
}

// ── Open shared HH:MM (+ optional toggle) editor ─────────────────────────────
static void open_editor(int h,int m,bool enabled,bool show_toggle)
{
  if (editor_cont) { lv_obj_delete(editor_cont); editor_cont=nullptr; }
  se_hour_lbl=se_min_lbl=se_onoff_lbl=nullptr;
  se_wifi_labels_reset();
  edit_hour=h; edit_min=m; edit_enabled=enabled;

  editor_cont=lv_obj_create(modal_cont);
  lv_obj_set_size(editor_cont,DISP_H_RES,DISP_V_RES); lv_obj_set_pos(editor_cont,0,0);
  lv_obj_set_style_bg_color(editor_cont,RUI(lv_color_make(8,12,28),lv_color_black()),0);
  lv_obj_set_style_bg_opa(editor_cont,LV_OPA_COVER,0);
  lv_obj_set_style_border_width(editor_cont,0,0);
  lv_obj_set_style_pad_all(editor_cont,0,0);
  lv_obj_set_style_radius(editor_cont,0,0);
  lv_obj_set_scrollable(editor_cont, false);
  lv_obj_add_event_cb(editor_cont,modal_longpress_cb,LV_EVENT_LONG_PRESSED,nullptr);

  const int VY=54,VH=52,AH=20;
  const int HX=42,HW=60,MX=150,MW=60,TX=240,TW=60;

  auto mkcont=[&](int x,int w,int y,int h2)->lv_obj_t*{
    lv_obj_t*cont=lv_obj_create(editor_cont);
    lv_obj_set_size(cont,RS(w),RS(h2)); lv_obj_set_pos(cont,RX(x),RY(y));
    lv_obj_set_style_bg_opa(cont,LV_OPA_TRANSP,0);
    lv_obj_set_style_border_width(cont,0,0); lv_obj_set_style_pad_all(cont,0,0);
    lv_obj_set_style_radius(cont,0,0); lv_obj_set_scrollable(cont, false);
    return cont;
  };
  auto mkarr=[&](int x,int w,int y,const char*s){
    lv_obj_t*a=lv_label_create(editor_cont); lv_label_set_text(a,s);
    lv_obj_set_style_text_color(a,lv_color_make(100,120,200),0);
    lv_obj_set_pos(a,RX(x),RY(y)); lv_obj_set_width(a,RS(w));
    lv_obj_set_style_text_align(a,LV_TEXT_ALIGN_CENTER,0);
  };

  // HH
  lv_obj_t*hc=mkcont(HX,HW,VY,VH);
  se_hour_lbl=lv_label_create(hc);
  lv_obj_set_style_text_font(se_hour_lbl,RF_DIGITS48,0);
  lv_obj_set_style_text_color(se_hour_lbl,lv_color_white(),0);
  lv_obj_set_size(se_hour_lbl,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
  lv_obj_align(se_hour_lbl,LV_ALIGN_CENTER,0,0);

  // Colon
  lv_obj_t*col=lv_label_create(editor_cont); lv_label_set_text(col,":");
  lv_obj_set_style_text_font(col,RF_DIGITS48,0);
  lv_obj_set_style_text_color(col,lv_color_make(140,140,180),0);
  lv_obj_set_pos(col,RX(124),RY(VY));

  // MM
  lv_obj_t*mc=mkcont(MX,MW,VY,VH);
  se_min_lbl=lv_label_create(mc);
  lv_obj_set_style_text_font(se_min_lbl,RF_DIGITS48,0);
  lv_obj_set_style_text_color(se_min_lbl,lv_color_white(),0);
  lv_obj_set_size(se_min_lbl,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
  lv_obj_align(se_min_lbl,LV_ALIGN_CENTER,0,0);

  if (show_toggle) {
    lv_obj_t*tc=mkcont(TX,TW,VY+12,VH-24);
    se_onoff_lbl=lv_label_create(tc);
    lv_obj_set_style_text_font(se_onoff_lbl,RF_16,0);
    lv_label_set_recolor(se_onoff_lbl,true);
    lv_obj_set_size(se_onoff_lbl,LV_SIZE_CONTENT,LV_SIZE_CONTENT);
    lv_obj_align(se_onoff_lbl,LV_ALIGN_CENTER,0,0);
    mkarr(TX,TW,VY-AH,LV_SYMBOL_UP);
    mkarr(TX,TW,VY+VH,LV_SYMBOL_DOWN);
    se_zone_r(editor_cont,TX,28,TW,(VY+VH/2)-28,se_tog);
    se_zone_r(editor_cont,TX,VY+VH/2,TW,172-(VY+VH/2)-18,se_tog);
  }

  mkarr(HX,HW,VY-AH,LV_SYMBOL_UP); mkarr(HX,HW,VY+VH,LV_SYMBOL_DOWN);
  mkarr(MX,MW,VY-AH,LV_SYMBOL_UP); mkarr(MX,MW,VY+VH,LV_SYMBOL_DOWN);
  se_zone_r(editor_cont,HX,28,HW,(VY+VH/2)-28,se_h_up);
  se_zone_r(editor_cont,HX,VY+VH/2,HW,172-(VY+VH/2)-18,se_h_dn);
  se_zone_r(editor_cont,MX,28,MW,(VY+VH/2)-28,se_m_up);
  se_zone_r(editor_cont,MX,VY+VH/2,MW,172-(VY+VH/2)-18,se_m_dn);

  lv_obj_t*hint=lv_label_create(editor_cont);
  lv_label_set_text(hint,"hold to save & exit");
  lv_obj_set_style_text_color(hint,lv_color_make(100,100,120),0);
  lv_obj_set_style_text_opa(hint,LV_OPA_60,0);
#if BOARD_ROUND_UI
  lv_obj_set_style_text_font(hint,RF_HINT,0);   // LCD keeps the theme default
#endif
  lv_obj_align(hint,LV_ALIGN_BOTTOM_MID,0,RYB(-4));
  se_refresh();
}

#if BOARD_ROUND_UI
// ── Round timer editor (AMOLED) ──────────────────────────────────────────────
//
//                    ■  Timer
//         ╭──────── seconds ring ─────────╮    drag round the rim: 0-59 s,
//               00     05                      clockwise = more
//              [01] : [30] : 45                hours and minutes are rollers:
//               02     55                      slide them up and down
//              hours  min   sec
//                  ( Ready! )                  tap: Ready! / Not yet
//              hold to save & exit
//
// Same state and exit as the LCD editor: edit_hour / edit_min / edit_sec /
// edit_enabled, and a hold anywhere but on a control saves through
// modal_longpress_cb() -> close_timer_editor(), which starts the countdown
// when Ready!. Only the ring takes touches on the rim (ADV_HITTEST).
static lv_obj_t *te_sec_lbl = nullptr;
static lv_obj_t *te_tog_lbl = nullptr;
static lv_obj_t *te_tog_btn = nullptr;

static void te_refresh_toggle()
{
  if (!te_tog_lbl) return;
  lv_label_set_text(te_tog_lbl, edit_enabled ? LV_SYMBOL_PLAY "  Ready!" : "Not yet");
  lv_obj_set_style_bg_color(te_tog_btn,
    edit_enabled ? lv_color_make(20, 110, 50) : lv_color_make(40, 44, 60), 0);
}

static void te_roller_cb(lv_event_t *e)
{
  lv_obj_t *r = (lv_obj_t *)lv_event_get_target(e);
  const int v = (int)lv_roller_get_selected(r);
  if ((intptr_t)lv_event_get_user_data(e) == 0) edit_hour = v; else edit_min = v;
}

static void te_sec_cb(lv_event_t *e)
{
  edit_sec = (int)lv_arc_get_value((lv_obj_t *)lv_event_get_target(e));
  if (te_sec_lbl) lv_label_set_text_fmt(te_sec_lbl, "%02d", edit_sec);
}

static void te_tog_cb(lv_event_t * /*e*/)
{
  if (touch_was_swipe()) return;          // CLICKED follows a swipe that began here
  edit_enabled = !edit_enabled;
  te_refresh_toggle();
}

static lv_obj_t *te_roller(const char *opts, int sel, int x, intptr_t which)
{
  lv_obj_t *r = lv_roller_create(editor_cont);
  lv_roller_set_options(r, opts, LV_ROLLER_MODE_INFINITE);
  lv_roller_set_visible_row_count(r, 3);
  lv_roller_set_selected(r, sel, LV_ANIM_OFF);
  lv_obj_set_width(r, 92);
  lv_obj_align(r, LV_ALIGN_CENTER, x, -10);
  lv_obj_set_style_text_font(r, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_align(r, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_text_color(r, lv_color_make(80, 80, 100), 0);
  lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(r, 0, 0);
  lv_obj_set_style_text_line_space(r, 6, 0);
  lv_obj_set_style_bg_color(r, lv_color_make(26, 30, 48), LV_PART_SELECTED);
  lv_obj_set_style_bg_opa(r, LV_OPA_COVER, LV_PART_SELECTED);
  lv_obj_set_style_radius(r, 14, LV_PART_SELECTED);
  lv_obj_set_style_text_color(r, lv_color_white(), LV_PART_SELECTED);
  lv_obj_add_event_cb(r, te_roller_cb, LV_EVENT_VALUE_CHANGED, (void *)which);
  lv_obj_add_event_cb(r, modal_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
  return r;
}

static void open_timer_editor_round()
{
  if (editor_cont) { lv_obj_delete(editor_cont); editor_cont=nullptr; }
  se_hour_lbl=se_min_lbl=se_onoff_lbl=nullptr;
  se_wifi_labels_reset();
  edit_hour = cfg.timer_hours % 24; edit_min = cfg.timer_minutes % 60;
  edit_enabled = false;                      // always opens on Not yet, as on the LCD

  editor_cont=lv_obj_create(modal_cont);
  lv_obj_set_size(editor_cont,DISP_H_RES,DISP_V_RES); lv_obj_set_pos(editor_cont,0,0);
  lv_obj_set_style_bg_color(editor_cont,lv_color_black(),0);
  lv_obj_set_style_bg_opa(editor_cont,LV_OPA_COVER,0);
  lv_obj_set_style_border_width(editor_cont,0,0);
  lv_obj_set_style_pad_all(editor_cont,0,0);
  lv_obj_set_style_radius(editor_cont,0,0);
  lv_obj_set_scrollable(editor_cont, false);
  lv_obj_add_event_cb(editor_cont,modal_longpress_cb,LV_EVENT_LONG_PRESSED,nullptr);

  // Seconds ring — the same 270° dial as the volume screen
  lv_obj_t *arc = lv_arc_create(editor_cont);
  lv_obj_set_size(arc, 440, 440);
  lv_obj_center(arc);
  lv_obj_set_adv_hittest(arc, true);
  lv_arc_set_bg_angles(arc, 135, 45);
  lv_arc_set_range(arc, 0, 59);
  lv_arc_set_value(arc, edit_sec);
  lv_obj_set_style_arc_width(arc, 22, LV_PART_MAIN);
  lv_obj_set_style_arc_color(arc, lv_color_make(24, 36, 48), LV_PART_MAIN);
  lv_obj_set_style_arc_width(arc, 22, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(arc, lv_color_make(40, 170, 220), LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(arc, lv_color_make(140, 220, 255), LV_PART_KNOB);
  lv_obj_set_style_pad_all(arc, 6, LV_PART_KNOB);
  lv_obj_add_event_cb(arc, te_sec_cb, LV_EVENT_VALUE_CHANGED, nullptr);

  lv_obj_t *title = lv_label_create(editor_cont);
  lv_label_set_text(title, LV_SYMBOL_STOP "  Timer");
  lv_obj_set_style_text_font(title, RF_14, 0);
  lv_obj_set_style_text_color(title, lv_color_make(180,180,220), 0);
  lv_obj_align(title, LV_ALIGN_CENTER, 0, -150);

  // Rollers: "00\n01\n..." built once
  static char hopts[24 * 3], mopts[60 * 3];
  if (!hopts[0]) {
    char *p = hopts;
    for (int i = 0; i < 24; i++) p += sprintf(p, i ? "\n%02d" : "%02d", i);
    p = mopts;
    for (int i = 0; i < 60; i++) p += sprintf(p, i ? "\n%02d" : "%02d", i);
  }
  te_roller(hopts, edit_hour, -104, 0);
  te_roller(mopts, edit_min,     0, 1);

  for (int k = 0; k < 2; k++) {
    lv_obj_t *c = lv_label_create(editor_cont);
    lv_label_set_text(c, ":");
    lv_obj_set_style_text_font(c, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(c, lv_color_make(140,140,180), 0);
    lv_obj_align(c, LV_ALIGN_CENTER, k ? 52 : -52, -14);
  }

  te_sec_lbl = lv_label_create(editor_cont);
  lv_label_set_text_fmt(te_sec_lbl, "%02d", edit_sec);
  lv_obj_set_style_text_font(te_sec_lbl, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_color(te_sec_lbl, lv_color_make(140, 220, 255), 0);   // ring colour
  lv_obj_align(te_sec_lbl, LV_ALIGN_CENTER, 104, -10);

  static const char *CAP[3] = { "hours", "min", "sec" };
  for (int k = 0; k < 3; k++) {
    lv_obj_t *c = lv_label_create(editor_cont);
    lv_label_set_text(c, CAP[k]);
    lv_obj_set_style_text_font(c, RF_HINT, 0);
    lv_obj_set_style_text_color(c, lv_color_make(110,110,130), 0);
    lv_obj_align(c, LV_ALIGN_CENTER, -104 + k * 104, 86);
  }

  te_tog_btn = lv_obj_create(editor_cont);
  lv_obj_set_size(te_tog_btn, 170, 52);
  lv_obj_align(te_tog_btn, LV_ALIGN_CENTER, 0, 136);
  lv_obj_set_style_radius(te_tog_btn, 26, 0);
  lv_obj_set_style_border_width(te_tog_btn, 0, 0);
  lv_obj_set_scrollable(te_tog_btn, false);
  lv_obj_add_event_cb(te_tog_btn, te_tog_cb, LV_EVENT_CLICKED, nullptr);
  lv_obj_add_event_cb(te_tog_btn, modal_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
  te_tog_lbl = lv_label_create(te_tog_btn);
  lv_obj_set_style_text_font(te_tog_lbl, RF_14, 0);
  lv_obj_set_style_text_color(te_tog_lbl, lv_color_white(), 0);
  lv_obj_center(te_tog_lbl);
  te_refresh_toggle();

  lv_obj_t *hint = lv_label_create(editor_cont);
  lv_label_set_text(hint, "hold to save & exit");
  lv_obj_set_style_text_font(hint, RF_HINT, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(100,100,120), 0);
  lv_obj_align(hint, LV_ALIGN_CENTER, 0, 186);
}
#endif  // BOARD_ROUND_UI

// ── WiFi mode editor ─────────────────────────────────────────────────────────
//  ┌─────────────────────────────────────────┐
//  │              WiFi mode                  │
//  │   ◀            WiFi             ▶       │
//  │           join your network             │
//  │                 ● ○ ○                   │
//  │           hold to save & exit           │
//  └─────────────────────────────────────────┘
//  Left/right zones step the selection; long-press anywhere commits and exits.
//  Nothing is applied until the commit, so browsing is free.
static void open_wifi_editor()
{
  if (editor_cont) { lv_obj_delete(editor_cont); editor_cont=nullptr; }
  se_hour_lbl=se_min_lbl=se_onoff_lbl=nullptr;
  se_wifi_labels_reset();
  wifi_editor_sel = (cfg.wifi_mode > WCFG_OFF) ? WCFG_WIFI : cfg.wifi_mode;

  editor_cont=lv_obj_create(modal_cont);
  lv_obj_set_size(editor_cont,DISP_H_RES,DISP_V_RES); lv_obj_set_pos(editor_cont,0,0);
  lv_obj_set_style_bg_color(editor_cont,RUI(lv_color_make(8,12,28),lv_color_black()),0);
  lv_obj_set_style_bg_opa(editor_cont,LV_OPA_COVER,0);
  lv_obj_set_style_border_width(editor_cont,0,0);
  lv_obj_set_style_pad_all(editor_cont,0,0);
  lv_obj_set_style_radius(editor_cont,0,0);
  lv_obj_set_scrollable(editor_cont, false);
  lv_obj_add_event_cb(editor_cont,modal_longpress_cb,LV_EVENT_LONG_PRESSED,nullptr);

  // Title
  lv_obj_t*title=lv_label_create(editor_cont);
  lv_label_set_text(title,LV_SYMBOL_WIFI "  WiFi mode");
  lv_obj_set_style_text_font(title,RF_14,0);
  lv_obj_set_style_text_color(title,lv_color_make(180,180,220),0);
  lv_obj_align(title,LV_ALIGN_TOP_MID,0,RY(8));

  // Left / right arrows — same styling as the carousel arrows
  lv_obj_t*larr=lv_label_create(editor_cont);
  lv_label_set_text(larr,LV_SYMBOL_LEFT);
  lv_obj_set_style_text_font(larr,&lv_font_montserrat_48,0);
  lv_obj_set_style_text_color(larr,lv_color_make(80,100,180),0);
  lv_obj_align(larr,LV_ALIGN_LEFT_MID,RX(6),0);

  lv_obj_t*rarr=lv_label_create(editor_cont);
  lv_label_set_text(rarr,LV_SYMBOL_RIGHT);
  lv_obj_set_style_text_font(rarr,&lv_font_montserrat_48,0);
  lv_obj_set_style_text_color(rarr,lv_color_make(80,100,180),0);
  lv_obj_align(rarr,LV_ALIGN_RIGHT_MID,RXR(-6),0);

  // Selected mode — big, colour-coded
  se_wifi_lbl=lv_label_create(editor_cont);
  lv_obj_set_style_text_font(se_wifi_lbl,&lv_font_montserrat_48,0);
  lv_obj_align(se_wifi_lbl,LV_ALIGN_CENTER,0,RS(-16));

  // One-line explanation of the selected mode
  se_wifi_desc=lv_label_create(editor_cont);
  lv_obj_set_style_text_font(se_wifi_desc,RF_14,0);
  lv_obj_set_style_text_color(se_wifi_desc,lv_color_make(160,160,180),0);
  lv_obj_align(se_wifi_desc,LV_ALIGN_CENTER,0,RS(22));

  // Three position dots — same glyphs and font as the carousel row
  for (int i=0;i<3;i++) {
    se_wifi_dot[i]=lv_label_create(editor_cont);
    lv_obj_set_style_text_font(se_wifi_dot[i],RF_MONO14,0);
    lv_obj_set_pos(se_wifi_dot[i],RX(144+i*14),RY(128));
  }

  // Touch zones, derived from the drawn geometry so they cannot drift:
  //   WZ_TOP/WZ_BOT clear the title and the bottom hint,
  //   WZ_L..WZ_R is a neutral centre strip carrying only editor_cont's
  //   long-press. That gap is deliberate — if the two arrow zones met in the
  //   middle, se_zone's LV_EVENT_PRESSED would fire before LV_EVENT_LONG_PRESSED
  //   and every "hold to save" would nudge the selection one step first.
  const int WZ_TOP=30, WZ_BOT=150;   // vertical span of both zones
  const int WZ_L=96,   WZ_R=224;     // neutral centre, wider than the "WiFi" label
  se_zone_r(editor_cont,0,   WZ_TOP,WZ_L,     WZ_BOT-WZ_TOP,se_wifi_prev);
  se_zone_r(editor_cont,WZ_R,WZ_TOP,320-WZ_R, WZ_BOT-WZ_TOP,se_wifi_next);

  lv_obj_t*hint=lv_label_create(editor_cont);
  lv_label_set_text(hint,"hold to save & exit");
  lv_obj_set_style_text_color(hint,lv_color_make(100,100,120),0);
  lv_obj_set_style_text_opa(hint,LV_OPA_60,0);
#if BOARD_ROUND_UI
  lv_obj_set_style_text_font(hint,RF_HINT,0);   // LCD keeps the theme default
#endif
  lv_obj_align(hint,LV_ALIGN_BOTTOM_MID,0,RYB(-4));
  wifi_editor_refresh();
}

// ── Save helpers ──────────────────────────────────────────────────────────────
static void close_clock_editor()
{
  struct tm cur = {};
  cur.tm_hour  = edit_hour;
  cur.tm_min   = edit_min;
  cur.tm_sec   = 0;
  cur.tm_mday  = edit_day;
  cur.tm_mon   = edit_month - 1;
  cur.tm_year  = edit_year - 1900;
  cur.tm_isdst = -1;
  struct timeval tv={mktime(&cur),0}; settimeofday(&tv,nullptr);
  if (home_time_lbl) {
    char buf[6]; snprintf(buf,sizeof(buf),"%02d:%02d",edit_hour,edit_min);
    lv_label_set_text(home_time_lbl,buf);
  }
  Serial.printf("[SETTINGS] RTC set to %04d-%02d-%02d %02d:%02d\n",
                edit_year,edit_month,edit_day,edit_hour,edit_min);
  log_last_seen();
}
static void close_timer_editor()
{
  cfg.timer_hours=edit_hour; cfg.timer_minutes=edit_min;
  cfg.timer_seconds=edit_sec;   // the LCD editor leaves it as it was (see carousel_open_item)
  save_config();
  if (edit_enabled) {
    timer_start_countdown();  // Ready! — start the countdown
  } else {
    timer_stop();             // Not yet — cancel any running timer
  }
}
static void close_alarm_editor()
{
  cfg.alarm_enabled=edit_enabled;
  cfg.alarm_hour=edit_hour; cfg.alarm_minute=edit_min;
  save_config();
  if (home_bell_lbl) {
    if (cfg.alarm_enabled) {
      lv_label_set_text_fmt(home_bell_lbl,LV_SYMBOL_BELL " %02d:%02d",
                            cfg.alarm_hour,cfg.alarm_minute);
      lv_obj_set_hidden(home_bell_lbl, false);
    } else {
      lv_obj_set_hidden(home_bell_lbl, true);
    }
  }
}

static void close_wifi_editor()
{
  const uint8_t sel = (wifi_editor_sel > WCFG_OFF) ? WCFG_WIFI : wifi_editor_sel;
  if (sel == cfg.wifi_mode) {
    // Nothing chosen — skip the radio teardown and the SD write entirely, so
    // entering the editor just to look costs nothing.
    Serial.printf("[SETTINGS] WiFi mode unchanged (%s)\n", wifi_cfg_mode_label());
    return;
  }
  cfg.wifi_mode = sel;
  Serial.printf("[SETTINGS] WiFi mode -> %s\n", wifi_cfg_mode_label());
  apply_wifi_state();   // tears down the old mode and brings up the new one
  save_config();
}

// ── Modal close ───────────────────────────────────────────────────────────────
static void modal_close()
{
#if BOARD_HAS_QUICK_SETTINGS
  modal_from_qs = false;
#endif
  se_hour_lbl=se_min_lbl=se_onoff_lbl=nullptr;
  se_day_lbl=se_mon_lbl=se_yr_lbl=nullptr;
  se_wifi_labels_reset();
  editor_cont=nullptr;
  if (modal_cont) { lv_obj_delete(modal_cont); modal_cont=nullptr; alarm_cont=nullptr; }
}

// ── Long-press: save and exit all the way to the clock view ──────────────────
// Whether the long-press lands on an item editor or on the carousel itself,
// it now closes the whole modal in one step — no intermediate stop back at
// the carousel. (Apps carousel and USB carousel are unaffected: they own
// their own long-press handlers.)
static void modal_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e)!=LV_EVENT_LONG_PRESSED) return;
  if (touch_was_swipe()) return;          // a slow swipe is not "hold to save"
  lv_indev_wait_release(lv_indev_active());
#if BOARD_HAS_QUICK_SETTINGS
  const bool back_to_qs = modal_from_qs;
  modal_from_qs = false;
#endif
  if (editor_cont) {
    switch (carousel_idx) {
      case 0: close_clock_editor(); break;
      case 1: close_timer_editor(); break;
      case 2: close_alarm_editor(); break;
      case 3: close_wifi_editor();  break;
      default: break;
    }
  }
  modal_close();
#if BOARD_HAS_QUICK_SETTINGS
  if (back_to_qs) lv_async_call(qs_menu_open_async, nullptr);
#endif
}

// ── Carousel tap: enter the selected item ────────────────────────────────────
static void carousel_open_item()
{
  switch (carousel_idx) {
    case 0: open_clock_editor(); break;
    case 1: // Timer — always open with Not yet
      edit_sec = cfg.timer_seconds;
#if BOARD_ROUND_UI
      open_timer_editor_round(); break;
#else
      open_editor(cfg.timer_hours,cfg.timer_minutes,false,true); break;
#endif
    case 2: // Alarm
      open_editor(cfg.alarm_hour,cfg.alarm_minute,cfg.alarm_enabled,true); break;
    case 3: // WiFi — sub-screen: arrows select, long-press applies
      open_wifi_editor(); break;
  }
}

static void carousel_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e)!=LV_EVENT_CLICKED) return;
  carousel_open_item();
}

// ── Left/right navigation ────────────────────────────────────────────────────
static void carousel_left_cb(lv_event_t*e)
{ if(lv_event_get_code(e)==LV_EVENT_PRESSED){carousel_idx=(carousel_idx+3)%4;carousel_build();} }
static void carousel_right_cb(lv_event_t*e)
{ if(lv_event_get_code(e)==LV_EVENT_PRESSED){carousel_idx=(carousel_idx+1)%4;carousel_build();} }

// ── Rebuild carousel view ─────────────────────────────────────────────────────
static void carousel_build()
{
  if (editor_cont) { lv_obj_delete(editor_cont); editor_cont=nullptr; }
  se_hour_lbl=se_min_lbl=se_onoff_lbl=nullptr;
  se_day_lbl=se_mon_lbl=se_yr_lbl=nullptr;
  se_wifi_labels_reset();
  lv_obj_clean(modal_cont);

  struct CarouselItem { const char *icon; const char *name; const char *desc; };
  static const CarouselItem items[4]={
    {LV_SYMBOL_HOME, "CLOCK",  "Set current time"},
    {LV_SYMBOL_STOP, "TIMER",  "Set countdown"},
    {LV_SYMBOL_BELL, "ALARM",  "Set wake-up alarm"},
    {LV_SYMBOL_WIFI, "WiFi",   nullptr},
  };
  char wifi_desc[28]={};
  if (carousel_idx==3)
    snprintf(wifi_desc,sizeof(wifi_desc),"Currently: %s",wifi_cfg_mode_label());
  const char *desc=(carousel_idx==3)?wifi_desc:items[carousel_idx].desc;

  // WiFi = green, AP = cyan, OFF = red. Reused for the icon and the caption so
  // the mode is readable at a glance without entering a sub-screen.
  lv_color_t wifi_mode_col =
    (cfg.wifi_mode==WCFG_WIFI) ? lv_color_make(80,200,120) :
    (cfg.wifi_mode==WCFG_AP)   ? lv_color_make(80,180,220)
                               : lv_color_make(200,80,80);

  lv_obj_add_event_cb(modal_cont,modal_longpress_cb,LV_EVENT_LONG_PRESSED,nullptr);

  // Left arrow + zone
  lv_obj_t*larr=lv_label_create(modal_cont);
  lv_label_set_text(larr,LV_SYMBOL_LEFT);
  lv_obj_set_style_text_font(larr,&lv_font_montserrat_48,0);
  lv_obj_set_style_text_color(larr,lv_color_make(80,100,180),0);
  lv_obj_align(larr,LV_ALIGN_LEFT_MID,RX(6),0);
  se_zone_r(modal_cont,0,0,60,172,carousel_left_cb);

  // Right arrow + zone
  lv_obj_t*rarr=lv_label_create(modal_cont);
  lv_label_set_text(rarr,LV_SYMBOL_RIGHT);
  lv_obj_set_style_text_font(rarr,&lv_font_montserrat_48,0);
  lv_obj_set_style_text_color(rarr,lv_color_make(80,100,180),0);
  lv_obj_align(rarr,LV_ALIGN_RIGHT_MID,RXR(-6),0);
  se_zone_r(modal_cont,260,0,60,172,carousel_right_cb);

  // Icon
  lv_obj_t*icon=lv_label_create(modal_cont);
  lv_label_set_text(icon,items[carousel_idx].icon);
  lv_obj_set_style_text_font(icon,&lv_font_montserrat_48,0);
  lv_obj_set_style_text_color(icon,
    carousel_idx==3?wifi_mode_col:lv_color_make(120,200,255),0);
  lv_obj_align(icon,LV_ALIGN_CENTER,0,RS(-28));

  // Name
  lv_obj_t*name_lbl=lv_label_create(modal_cont);
  lv_label_set_text(name_lbl,items[carousel_idx].name);
  lv_obj_set_style_text_font(name_lbl,RF_16,0);
  lv_obj_set_style_text_color(name_lbl,lv_color_white(),0);
  lv_obj_align(name_lbl,LV_ALIGN_CENTER,0,RS(18));

  // Description
  lv_obj_t*desc_lbl=lv_label_create(modal_cont);
  lv_label_set_text(desc_lbl,desc);
  lv_obj_set_style_text_font(desc_lbl,RF_14,0);
  lv_obj_set_style_text_color(desc_lbl,
    carousel_idx==3?wifi_mode_col:lv_color_make(160,160,180),0);
  lv_obj_align(desc_lbl,LV_ALIGN_CENTER,0,RS(40));

  // // Fade the centre content in on every ◀/▶ navigation — same se_flash() the
  // // WiFi mode editor uses on selection change. Arrows and dots stay static.
  // se_flash(icon); se_flash(name_lbl); se_flash(desc_lbl);

  // Centre tap zone — uses CLICKED so long-press and tap are mutually
  // exclusive: CLICKED only fires when the finger lifts without triggering
  // LONG_PRESSED, so the editor never opens immediately before closing.
  {
    lv_obj_t *z = lv_obj_create(modal_cont);
    lv_obj_set_size(z,RS(200),RS(172)); lv_obj_set_pos(z,RX(60),RY(0));
    lv_obj_set_style_bg_opa(z,LV_OPA_TRANSP,0);
    lv_obj_set_style_border_width(z,0,0); lv_obj_set_style_pad_all(z,0,0);
    lv_obj_set_style_radius(z,0,0); lv_obj_set_style_shadow_width(z,0,0);
    lv_obj_set_scrollable(z, false);
    lv_obj_add_event_cb(z,carousel_tap_cb,LV_EVENT_CLICKED,nullptr);
    lv_obj_add_event_cb(z,modal_longpress_cb,LV_EVENT_LONG_PRESSED,nullptr);
  }

  // Hint — shown above the position dots
  lv_obj_t*hint=lv_label_create(modal_cont);
  lv_label_set_text(hint,"tap in or hold to exit");
  lv_obj_set_style_text_color(hint,lv_color_make(80,80,100),0);
  lv_obj_set_style_text_opa(hint,LV_OPA_60,0);
  lv_obj_set_style_text_font(hint,RF_MONOHINT,0);
  lv_obj_align(hint,LV_ALIGN_BOTTOM_MID,0,RYB(-18));  // above the dots

  // Position dots — bottom row
  for (int i=0;i<4;i++) {
    lv_obj_t*dot=lv_label_create(modal_cont);
    lv_obj_set_style_text_font(dot, RF_MONO14, 0);
    lv_label_set_text(dot, i==carousel_idx ? "\xe2\x97\x8f" : "\xe2\x97\x8b"); // "●" : "○"
    lv_obj_set_style_text_color(dot,
      i==carousel_idx?lv_color_white():lv_color_make(80,80,100),0);
    lv_obj_set_pos(dot,RX(137+i*14),RY(156));
  }
}

// ── Open the carousel (called from home long-press) ───────────────────────────
static void show_carousel(void)
{
  if (modal_cont || overlay_cont) return;
  carousel_idx=0;  // always start at CLOCK

  // Round layout: on the real screen (the whole panel), true black, 24 px
  // default text for the unstyled arrows. Same object as before on the LCDs.
  modal_cont=lv_obj_create(lv_screen_active());
  lv_obj_set_size(modal_cont,LV_PCT(100),LV_PCT(100));
  lv_obj_align(modal_cont,LV_ALIGN_CENTER,0,0);
  lv_obj_set_style_bg_color(modal_cont,RUI(lv_color_make(8,12,28),lv_color_black()),0);
#if BOARD_ROUND_UI
  lv_obj_set_style_text_font(modal_cont,&lv_font_montserrat_24,0);
#endif
  lv_obj_set_style_bg_opa(modal_cont,LV_OPA_COVER,0);
  lv_obj_set_style_border_width(modal_cont,0,0);
  lv_obj_set_style_pad_all(modal_cont,0,0);
  lv_obj_set_style_radius(modal_cont,0,0);
  lv_obj_set_scrollable(modal_cont, false);
  alarm_cont=modal_cont;  // keep existing guards working
  carousel_build();
}

// Backward-compat alias (home_longpress still calls show_alarm_screen)
static inline void show_alarm_screen() { show_carousel(); }

// Helper: refresh the bell label on the home screen
static void update_home_bell()
{
  if (!home_bell_lbl) return;
  if (cfg.alarm_enabled) {
    lv_label_set_text_fmt(home_bell_lbl, LV_SYMBOL_BELL " %02d:%02d",
                          cfg.alarm_hour, cfg.alarm_minute);
    lv_obj_set_hidden(home_bell_lbl, false);
  } else {
    lv_obj_set_hidden(home_bell_lbl, true);
  }
}

// ══════════════════════════════════════════════════════════════════════════════
//  HOME SCREEN  —  "Hello!" splash → big clock face + 4-zone invisible touch
// ══════════════════════════════════════════════════════════════════════════════

// One-shot callback: fired 2.5 s after boot to switch Hello → clock
static void clock_face_show(lv_timer_t *t)
{
  lv_timer_delete(t);

  if (home_hello_lbl) {
    lv_obj_set_hidden(home_hello_lbl, true);
    home_hello_lbl = nullptr;
  }

  // Large HH:mm label — populate from RTC immediately when waking from sleep.
  // The home screen lives on the real screen (lv_screen_active(): the same
  // object as ui_parent() on the LCD boards, the whole round panel on the AMOLED).
  home_time_lbl = lv_label_create(lv_screen_active());
  if (boot_from_sleep) {
    time_t rtc_now = time(nullptr);
    struct tm rtc_tm; localtime_r(&rtc_now, &rtc_tm);
    char tbuf[6];
    snprintf(tbuf, sizeof(tbuf), "%02d:%02d", rtc_tm.tm_hour, rtc_tm.tm_min);
    lv_label_set_text(home_time_lbl, tbuf);  // real time — no "--:--" flash
  } else {
    lv_label_set_text(home_time_lbl, "--:--");  // cold boot: wait for NTP
  }
  lv_obj_set_style_text_font(home_time_lbl, RUI(&montserrat_96, &montserrat_136), 0);
  lv_obj_set_style_text_color(home_time_lbl, lv_color_white(), 0);
  lv_obj_set_style_text_letter_space(home_time_lbl, 4, 0);
  lv_obj_align(home_time_lbl, LV_ALIGN_CENTER, 0, 0);

  // ── Timer label (bottom-left, hidden when timer not running) ─────────────
  // Round panel: below the digits, centred, where the circle is still wide.
  home_timer_lbl=lv_label_create(lv_screen_active());
  lv_label_set_text(home_timer_lbl,"");
  lv_obj_set_style_text_font(home_timer_lbl,RUI(&lv_font_montserrat_14,&lv_font_montserrat_24),0);
  lv_obj_set_style_text_color(home_timer_lbl,lv_color_make(100,200,255),0);
  lv_obj_align(home_timer_lbl,RUI(LV_ALIGN_BOTTOM_LEFT,LV_ALIGN_CENTER),RUI(8,0),RUI(-4,110));
  if (!timer_running) lv_obj_set_hidden(home_timer_lbl, true);

  // ── Bell icon (bottom-right, shown only when alarm is enabled) ──────────
  // Round panel: above the digits, centred.
  home_bell_lbl = lv_label_create(lv_screen_active());
  lv_obj_set_style_text_color(home_bell_lbl, lv_color_make(255, 220, 60), 0);
  lv_obj_set_style_text_opa(home_bell_lbl, LV_OPA_70, 0);
#if BOARD_ROUND_UI
  lv_obj_set_style_text_font(home_bell_lbl, &lv_font_montserrat_24, 0);
  lv_obj_align(home_bell_lbl, LV_ALIGN_CENTER, 0, -110);
#else
  lv_obj_align(home_bell_lbl, LV_ALIGN_BOTTOM_RIGHT, -8, -4);
#endif
  update_home_bell();  // set text + hidden state from cfg

  // The touch zones are live during the splash, so a screen (e.g. the smile
  // GIF from an upper-left tap) may already be open. Labels created now would
  // otherwise draw on top of it — send them to the back of the z-order.
  lv_obj_move_background(home_bell_lbl);
  lv_obj_move_background(home_timer_lbl);
  lv_obj_move_background(home_time_lbl);
#if BOARD_HAS_QUICK_SETTINGS
  home_face_create();                  // analog face, behind everything else
  home_face_apply(cfg.clock_face);
#endif

  // Show immediately rather than waiting one full second
  clock_tick_cb(nullptr);
  clock_timer = lv_timer_create(clock_tick_cb, 1000, nullptr);
}

// ══════════════════════════════════════════════════════════════════════════════
//  APPS MENU — long-press the smile GIF (upper-left tap) → math gate → 3 games
//
//  Flow:  UL tap → smile GIF opens → long-press GIF → math challenge
//         Correct answer → apps carousel (RPS / Dice / Coin)
//         Tap item → game  Tap to play again  Long-press to go back
//         Long-press in carousel → close all, return to clock
// ══════════════════════════════════════════════════════════════════════════════

// ── Note frequencies and menu tone helpers ────────────────────────────────────
// menu_tone() is a short blocking call — safe in LVGL timer callbacks because
// the longest note (500ms) is still shorter than any LVGL watchdog threshold.
#define NOTE_C4  262
#define NOTE_D4  294
#define NOTE_E4  330
#define NOTE_F4  349
#define NOTE_G4  392
#define NOTE_A4  440
#define NOTE_BB4 466
#define NOTE_B4  494
#define NOTE_C5  523
#define NOTE_D5  587
#define NOTE_E5  659
#define NOTE_A5  880
#define NOTE_B5  988
#define NOTE_HI  1046  // high C6

// ── Happy Birthday melody (non-blocking, LVGL-timer-driven) ──────────────────
// Played instead of the standard 4-beep pattern when today matches a birthday.
// Each entry is {frequency_hz, duration_ms}; freq=0 is an articulation gap.
// Key: C major. Tempo: ~120 BPM (quarter ≈ 500ms).
static const struct { uint16_t freq; uint16_t ms; } HB_NOTES[] = {
  // "Hap-py  Birth-day  to   You"
  {NOTE_C4,140},{0,47},{NOTE_C4,94},{0,47},
  {NOTE_D4,281},{0,47},{NOTE_C4,281},{0,47},
  {NOTE_F4,281},{0,47},{NOTE_E4,563},{0,150},
  // "Hap-py  Birth-day  to   You"
  {NOTE_C4,140},{0,47},{NOTE_C4,94},{0,47},
  {NOTE_D4,281},{0,47},{NOTE_C4,281},{0,47},
  {NOTE_G4,281},{0,47},{NOTE_F4,563},{0,150},
  // "Hap-py  Birth-day  dear  [child]"
  {NOTE_C4,140},{0,47},{NOTE_C4,94},{0,47},
  {NOTE_C5,281},{0,47},{NOTE_A4,281},{0,47},
  {NOTE_F4,281},{0,47},{NOTE_E4,281},{0,47},
  {NOTE_D4,563},{0,150},
  // "Hap-py  Birth-day  to   You"
  {NOTE_BB4,140},{0,47},{NOTE_BB4,94},{0,47},
  {NOTE_A4,281},{0,47}, {NOTE_F4,281},{0,47},
  {NOTE_G4,281},{0,47}, {NOTE_F4,656}
};
#define HB_NOTE_COUNT (sizeof(HB_NOTES)/sizeof(HB_NOTES[0]))

static int  hb_step      = 0;
static int  hb_seq_total = 0;  // 0 = repeat until buzzer_stop() (touch to dismiss)
static int  hb_seq_done  = 0;

static void hb_tick_cb(lv_timer_t *t)
{
  if (hb_step >= (int)HB_NOTE_COUNT) {
    // One full pass of the melody just finished
    hb_seq_done++;
    Serial.printf("[BUZZ] Birthday melody pass %d/%s done\n",
                  hb_seq_done, hb_seq_total == 0 ? "∞" : String(hb_seq_total).c_str());

    bool all_done = (hb_seq_total > 0 && hb_seq_done >= hb_seq_total);
    if (all_done) {
      // All requested repetitions finished — same teardown path as buzzer_stop()
      lv_timer_delete(t);
      buzzer_timer  = nullptr;
      BOARD_BUZZER_WRITE(0);
      BOARD_BUZZER_FREQ(2000); // restore alarm freq
      buzzer_active = false;
      hb_step       = 0;
      hb_seq_done   = 0;
      Serial.println("[BUZZ] Birthday melody finished (all sequences done)");
      if (buzzer_fade_after) {
        buzzer_fade_after = false;
        overlay_fade_and_close();
      }
    } else {
      // More repeats to go — silence the buzzer and wait 1500 ms before the
      // next pass (mirrors the 1000 ms end-pause of the normal beep pattern,
      // slightly longer here to give the tune a natural breath between verses).
      BOARD_BUZZER_WRITE(0);
      hb_step = 0;
      lv_timer_set_period(t, 1500);
    }
    return;
  }
  uint16_t freq = HB_NOTES[hb_step].freq;
  uint16_t dur  = HB_NOTES[hb_step].ms;
  if (freq == 0) {
    BOARD_BUZZER_WRITE(0);
  } else {
    BOARD_BUZZER_FREQ(freq);
    BOARD_BUZZER_WRITE(128);
  }
  lv_timer_set_period(t, dur);
  hb_step++;
}

static void buzzer_start_birthday(int sequences)
{
  // Plays the Happy Birthday melody `sequences` times (0 = until touch).
  if (buzzer_active) buzzer_stop();
  hb_step      = 0;
  hb_seq_total = sequences;
  hb_seq_done  = 0;
  buzzer_active = true;
  // buzzer_fade_after must already be set by the caller (same as normal alarm)
  buzzer_timer = lv_timer_create(hb_tick_cb, 1, nullptr); // fires immediately
  Serial.printf("[BUZZ] Birthday melody started (%s sequences)\n",
                sequences == 0 ? "∞" : String(sequences).c_str());
}

// ── Christmas tunes (non-blocking, LVGL-timer-driven) ────────────────────────
// Played 7-26 December instead of the standard beep pattern (birthdays still win).
// One tune is picked at random per pass, never the same one twice in a row, so
// an alarm with several beep sequences — or "until touch" — keeps changing.
//   0 Jingle Bells · 1 We Wish You a Merry Christmas · 2 Deck the Halls
// Stored as flat {freq_hz, duration_ms} pairs; freq 0 = rest. A short silent
// gap is inserted after every sounding note by the player, so repeated notes
// ("E E E") stay distinct without cluttering the data.
#define XM_E   140   // eighth
#define XM_Q   280   // quarter
#define XM_DQ  420   // dotted quarter
#define XM_H   560   // half
#define XM_W  1120   // whole
#define XM_GAP  30   // articulation gap after each note (ms)

#define XM_C4  262
#define XM_D4  294
#define XM_E4  330
#define XM_F4  349
#define XM_G4  392
#define XM_A4  440
#define XM_B4  494
#define XM_C5  523
#define XM_D5  587
#define XM_E5  659
#define XM_F5  698
#define XM_G5  784

// Jingle Bells (chorus, C major)
static const uint16_t XM_JINGLE[] = {
  XM_E4,XM_Q, XM_E4,XM_Q, XM_E4,XM_H,
  XM_E4,XM_Q, XM_E4,XM_Q, XM_E4,XM_H,
  XM_E4,XM_Q, XM_G4,XM_Q, XM_C4,XM_DQ, XM_D4,XM_E,
  XM_E4,XM_W,
  XM_F4,XM_Q, XM_F4,XM_Q, XM_F4,XM_Q, XM_F4,XM_Q,
  XM_F4,XM_Q, XM_E4,XM_Q, XM_E4,XM_Q, XM_E4,XM_E, XM_E4,XM_E,
  XM_E4,XM_Q, XM_D4,XM_Q, XM_D4,XM_Q, XM_E4,XM_Q,
  XM_D4,XM_H, XM_G4,XM_H
};

// We Wish You a Merry Christmas (3/4, transposed to C major)
static const uint16_t XM_WISH[] = {
  XM_G4,XM_Q,
  XM_C5,XM_Q, XM_C5,XM_E, XM_D5,XM_E, XM_C5,XM_E, XM_B4,XM_E,
  XM_A4,XM_Q, XM_A4,XM_Q, XM_A4,XM_Q,
  XM_D5,XM_Q, XM_D5,XM_E, XM_E5,XM_E, XM_D5,XM_E, XM_C5,XM_E,
  XM_B4,XM_Q, XM_G4,XM_Q, XM_G4,XM_Q,
  XM_E5,XM_Q, XM_E5,XM_E, XM_F5,XM_E, XM_E5,XM_E, XM_D5,XM_E,
  XM_C5,XM_Q, XM_A4,XM_Q, XM_G4,XM_E, XM_G4,XM_E,
  XM_A4,XM_Q, XM_D5,XM_Q, XM_B4,XM_Q,
  XM_C5,XM_H
};

// Deck the Halls (C major)
static const uint16_t XM_DECK[] = {
  XM_G5,XM_DQ, XM_F5,XM_E, XM_E5,XM_Q, XM_D5,XM_Q,
  XM_C5,XM_Q, XM_D5,XM_Q, XM_E5,XM_Q, XM_C5,XM_Q,
  XM_D5,XM_E, XM_E5,XM_E, XM_F5,XM_E, XM_D5,XM_E, XM_E5,XM_DQ, XM_D5,XM_E,
  XM_C5,XM_Q, XM_B4,XM_Q, XM_C5,XM_H
};

#define XM_TUNE_COUNT 3
static const uint16_t *const XM_TUNES[XM_TUNE_COUNT] = { XM_JINGLE, XM_WISH, XM_DECK };
static const uint16_t XM_LENS[XM_TUNE_COUNT] = {               // in uint16_t entries
  (uint16_t)(sizeof(XM_JINGLE) / sizeof(XM_JINGLE[0])),
  (uint16_t)(sizeof(XM_WISH)   / sizeof(XM_WISH[0])),
  (uint16_t)(sizeof(XM_DECK)   / sizeof(XM_DECK[0]))
};
static const char *const XM_NAMES[XM_TUNE_COUNT] = {
  "Jingle Bells", "We Wish You a Merry Christmas", "Deck the Halls"
};

static int  xm_tune      = 0;     // tune playing now
static int  xm_last      = -1;    // tune of the previous pass (-1 = none yet)
static int  xm_pos       = 0;     // index into the flat array (steps of 2)
static bool xm_gap_phase = false; // true while the post-note silence is running
static int  xm_seq_total = 0;     // 0 = repeat until buzzer_stop() (touch to dismiss)
static int  xm_seq_done  = 0;

// Random tune, never the one that just played. (Only used for the passes after
// the first one — every alarm/timer starts with Jingle Bells, see
// buzzer_start_christmas().)
static int xm_pick_tune()
{
  int idx = (int)(esp_random() % XM_TUNE_COUNT);
  if (idx == xm_last) idx = (idx + 1 + (int)(esp_random() % (XM_TUNE_COUNT - 1))) % XM_TUNE_COUNT;
  xm_last = idx;
  Serial.printf("[BUZZ] Christmas tune: %s\n", XM_NAMES[idx]);
  return idx;
}

static void xm_tick_cb(lv_timer_t *t)
{
  // Silence after a sounding note, then fall through to the next note.
  if (xm_gap_phase) {
    BOARD_BUZZER_WRITE(0);
    xm_gap_phase = false;
    lv_timer_set_period(t, XM_GAP);
    return;
  }

  if (xm_pos >= (int)XM_LENS[xm_tune]) {
    // One full pass of the tune just finished
    xm_seq_done++;
    Serial.printf("[BUZZ] Christmas pass %d/%s done\n",
                  xm_seq_done, xm_seq_total == 0 ? "∞" : String(xm_seq_total).c_str());

    if (xm_seq_total > 0 && xm_seq_done >= xm_seq_total) {
      // Same teardown path as the birthday melody / buzzer_stop()
      lv_timer_delete(t);
      buzzer_timer  = nullptr;
      BOARD_BUZZER_WRITE(0);
      BOARD_BUZZER_FREQ(2000); // restore alarm freq
      buzzer_active = false;
      xm_pos        = 0;
      xm_seq_done   = 0;
      Serial.println("[BUZZ] Christmas tunes finished (all sequences done)");
      if (buzzer_fade_after) {
        buzzer_fade_after = false;
        overlay_fade_and_close();
      }
    } else {
      // More passes to go: breathe for 1.5 s, then a different random tune.
      BOARD_BUZZER_WRITE(0);
      xm_tune = xm_pick_tune();
      xm_pos  = 0;
      lv_timer_set_period(t, 1500);
    }
    return;
  }

  const uint16_t freq = XM_TUNES[xm_tune][xm_pos];
  const uint16_t dur  = XM_TUNES[xm_tune][xm_pos + 1];
  xm_pos += 2;

  if (freq == 0) {                       // rest
    BOARD_BUZZER_WRITE(0);
    lv_timer_set_period(t, dur);
  } else {
    BOARD_BUZZER_FREQ(freq);
    BOARD_BUZZER_WRITE(128);
    lv_timer_set_period(t, dur > XM_GAP ? dur - XM_GAP : dur);
    xm_gap_phase = true;                 // next tick = short silence
  }
}

static void buzzer_start_christmas(int sequences)
{
  // Plays Christmas tunes `sequences` times (0 = until touch). The first pass is
  // always Jingle Bells; every later pass is a random different tune.
  if (buzzer_active) buzzer_stop();
  xm_seq_total = sequences;
  xm_seq_done  = 0;
  xm_pos       = 0;
  xm_gap_phase = false;
  xm_tune      = 0;                 // index 0 = XM_JINGLE
  xm_last      = xm_tune;           // so the next random pick can't repeat it
  Serial.printf("[BUZZ] Christmas tune: %s\n", XM_NAMES[xm_tune]);
  buzzer_active = true;
  // buzzer_fade_after must already be set by the caller (same as normal alarm)
  buzzer_timer = lv_timer_create(xm_tick_cb, 1, nullptr); // fires immediately
  Serial.printf("[BUZZ] Christmas tunes started (%s sequences)\n",
                sequences == 0 ? "∞" : String(sequences).c_str());
}

static void menu_tone(int freq, int ms)
{
  if (!cfg.menu_sounds) return;
  BOARD_BUZZER_FREQ(freq);   // change freq on already-attached pin
  BOARD_BUZZER_WRITE(96);
  delay(ms);
  BOARD_BUZZER_WRITE(0);
  BOARD_BUZZER_FREQ(2000);   // restore alarm freq
}

// ══════════════════════════════════════════════════════════════════════════════
//  SHARED GAME SERVICES
//  Owned by nothing in particular and used by the menu and every game. Defined
//  here, ahead of the first consumer, so that nothing below has to reach into
//  another game to borrow it.
//
//  These signatures deliberately take no custom types. The Arduino IDE
//  auto-prototype injector emits prototypes at the top of the file, above these
//  definitions, so a `Note *` in any signature would be forward-declared before
//  `Note` exists and fail to compile.
// ══════════════════════════════════════════════════════════════════════════════

struct Note { uint16_t freq; uint16_t ms; };

// Game Boy-style voices for a Note's freq (Fighter Jet, after the GBC port's
// sound). The AMOLED's synth plays them as noise / decaying tones (see
// amoled_sfx_decay in board_amoled_drivers.h); a passive buzzer cannot, so
// sfx_plain() turns each into the nearest plain tone.
#define SFX_TONE(hz)    (uint16_t)(0x8000 | (0 << 13) | ((hz) & 0x1FFF))   // decaying note
#define SFX_NOISE(hz)   (uint16_t)(0x8000 | (1 << 13) | ((hz) & 0x1FFF))   // short crunch
#define SFX_BOOM(hz)    (uint16_t)(0x8000 | (2 << 13) | ((hz) & 0x1FFF))   // long boom
#define SFX_BLIP(hz)    (uint16_t)(0x8000 | (3 << 13) | ((hz) & 0x1FFF))   // quiet quick tone
static inline uint16_t sfx_plain(uint16_t f)
{
  if (!(f & 0x8000)) return f;
  const uint16_t hz = f & 0x1FFF, v = (f >> 13) & 3;
  return (v == 1 || v == 2) ? (uint16_t)(hz / 4) : hz;   // noise -> a low buzz
}

// One definition of each melody, shared by the blocking menu player and the
// async in-game player below.
static const Note SUCCESS_TUNE[] = {   // A5 B5 C5 B5 C5 D5 C5 D5 E5 D5 E5 E5
  {880,100},{988,100},{523,100},{494,100},
  {523,100},{587,100},{523,100},{587,100},
  {659,100},{587,100},{659,100},{659,100}
};
static const Note FAILURE_TUNE[] = {
  {NOTE_G4,250},{NOTE_C4,500}
};
#define SUCCESS_TUNE_LEN  (int)(sizeof(SUCCESS_TUNE) / sizeof(SUCCESS_TUNE[0]))
#define FAILURE_TUNE_LEN  (int)(sizeof(FAILURE_TUNE) / sizeof(FAILURE_TUNE[0]))

// Pixel offset of a game field's top-left within apps_cont. Every ASCII game
// uses the same origin; only the row/column counts differ per game.
#define FIELD_X  0
#define FIELD_Y  0

#if BOARD_HAS_JOYSTICK
// ── Joystick position control for the paddle games ───────────────────────────
// Maps the stick's horizontal deflection onto a paddle's travel: centre is
// centre, half deflection is halfway to the wall, full deflection is the wall.
// The same proportional mapping ToneQuest's ball uses, quantised to the
// character grid, and it needs no speed constant of its own — the caller is the
// game's existing paddle timer, running at the speed config.ini already sets.
//
// `lo`/`hi` are the leftmost and rightmost legal columns, which each game
// already enforces a step at a time in direction mode. Passing them in is what
// makes both modes stop against exactly the same walls.
static int joy_paddle_target(int lo, int hi)
{
  if (hi <= lo) return lo;
  const float f = (joy_x() + 1.0f) * 0.5f;             // -1..+1  →  0..1
  int x = lo + (int)lroundf(f * (float)(hi - lo));
  if (x < lo) x = lo;
  if (x > hi) x = hi;
  return x;
}
#endif

// ── Async tune player ─────────────────────────────────────────────────────────
// Plays a sequence of {freq_hz, duration_ms} notes on an LVGL timer so game
// timers keep ticking and play stays responsive. freq 0 = silent gap. Shares
// the buzzer with the per-game beeps; a beep in flight is overridden, which is
// acceptable since tunes fire on catch/complete/lose rather than during rapid
// bounces.
//
// The timer handle is kept so a tune can actually be cancelled. It previously
// was not: callers silenced a tune by clearing the note pointer alone, which
// left the timer running and dereferencing it, and starting a tune while one
// was playing left the first timer alive to fight over the buzzer.
static const Note *tune_notes = nullptr;
static int         tune_total = 0;
static int         tune_step  = 0;
static lv_timer_t *tune_timer = nullptr;

static void tune_stop()
{
  if (tune_timer) { lv_timer_delete(tune_timer); tune_timer = nullptr; }
  tune_notes = nullptr;
  tune_total = 0;
  tune_step  = 0;
  BOARD_BUZZER_WRITE(0);
  BOARD_BUZZER_FREQ(2000);   // restore alarm freq
}

static void tune_tick_cb(lv_timer_t *t)
{
  if (!tune_notes || tune_step >= tune_total) {
    tune_stop();
    return;
  }
  uint16_t freq = tune_notes[tune_step].freq;
  uint16_t dur  = tune_notes[tune_step].ms;
  if (freq == 0) {
    BOARD_BUZZER_WRITE(0);
  } else {
    BOARD_BUZZER_FREQ(BOARD_HAS_SFX_SYNTH ? freq : sfx_plain(freq));
    BOARD_BUZZER_WRITE(96);
  }
  lv_timer_set_period(t, dur);
  tune_step++;
}

static void tune_play_success()
{
  if (!cfg.menu_sounds) return;
  tune_stop();                       // cancel anything already playing
  tune_notes = SUCCESS_TUNE;
  tune_total = SUCCESS_TUNE_LEN;
  tune_step  = 0;
  tune_timer = lv_timer_create(tune_tick_cb, 1, nullptr);
  lv_timer_set_repeat_count(tune_timer, -1);
}

static void tune_play_failure()
{
  if (!cfg.menu_sounds) return;
  tune_stop();
  tune_notes = FAILURE_TUNE;
  tune_total = FAILURE_TUNE_LEN;
  tune_step  = 0;
  tune_timer = lv_timer_create(tune_tick_cb, 1, nullptr);
  lv_timer_set_repeat_count(tune_timer, -1);
}

// ── Blocking menu players ─────────────────────────────────────────────────────
// Deliberately still blocking: the menu has no timers that need to keep
// running, and the pause is part of the feel. They read the shared tables so
// the melodies exist in exactly one place.
static void menu_play_success()
{
  if (!cfg.menu_sounds) return;
  for (int i = 0; i < SUCCESS_TUNE_LEN; i++) menu_tone(SUCCESS_TUNE[i].freq, SUCCESS_TUNE[i].ms);
}

static void menu_play_failure()
{
  if (!cfg.menu_sounds) return;
  for (int i = 0; i < FAILURE_TUNE_LEN; i++) menu_tone(FAILURE_TUNE[i].freq, FAILURE_TUNE[i].ms);
}

static void menu_tone_beep() { menu_tone(NOTE_A4, 60); }
static void menu_tone_hi()   { menu_tone(NOTE_HI, 80); }

// ── Apps state ────────────────────────────────────────────────────────────────
// apps_cont declared globally above wifi_poll_cb
static int         apps_idx       = 0;   // 0=RPS 1=Dice 2=Coin 3=Metro 4=Tennis 5=Rain
                                         // 6=Snake 7=Bingo 8=ToneQuest 9=Fighter Jet
                                         // 10=Math. Right?  11=Sound (kept last)
#define APPS_COUNT 12
#define APP_IDX_MATH   10
#define APP_IDX_SOUND  11

// ── Gyro-dependent apps ──────────────────────────────────────────────────────
// Tennis Letters (4), Letters Rain (5), Snake Letters (6) and Fighter Jet (9)
// steer entirely by tilt: their field tap opens the pause popup, it does not move anything. With
// no accelerometer they are unplayable, so they are dropped from the carousel
// rather than shipped as dead entries.
//
// Deliberately NOT hidden:
//   RPS (0) / Dice (1) — tap-driven; the gyro is only a shake-to-reroll extra.
//   Bingo (7)          — bn_tap_cb calls numbers on tap; tilt is the alternate.
//   Fighter Jet (9)    — IS hidden: it steers by tilt (C6) or joystick (S3) and
//                        has no touch fallback, so it needs a steering device.
//   Math. Right? (10)  — tilt or joystick is an extra; left/right swipes answer
//                        on every board, so it never needs hiding.
//   ToneQuest (8)      — the only app that swaps input method rather than
//                        hiding. With an IMU the ball is a bubble level; with
//                        none it takes four-way swipes instead, which answer a
//                        prompt just as precisely. See tq_swipe_mode.
//
// The test is runtime (imuReady), not compile-time, so it also covers a C6
// whose QMI8658 fails to answer at boot. On the S3 the IMU code is compiled
// out and imuReady is permanently false, so the effect is the same.
//
// A KY-023 joystick counts as a steering device too (BOARD_HAS_JOYSTICK, and
// only while "Extra Games" is on), so on an S3 with one plugged in the three
// hidden games come back. joy_active() is a compile-time false on the C6, so
// nothing about that board's carousel changes.
static inline bool app_needs_imu(int idx)
{ return idx == 4 || idx == 5 || idx == 6 || idx == 9; }

// Something can steer a tilt game right now — an IMU, or a joystick standing
// in for one. The games read the two apart; the menu does not need to.
static inline bool game_steering_ready()
{ return imuReady || joy_active(); }

static inline bool app_is_available(int idx)
{ return game_steering_ready() || !app_needs_imu(idx); }

// Step the carousel by `dir`, skipping anything unavailable on this hardware.
// Falls back to the current index if nothing else is selectable.
static int apps_step(int from, int dir)
{
  int i = from;
  for (int n = 0; n < APPS_COUNT; n++) {
    i = (i + dir + APPS_COUNT) % APPS_COUNT;
    if (app_is_available(i)) return i;
  }
  return from;
}
static int         app_subphase   = 0;   // 0=carousel  1=game  2=game's mode carousel (Snake)
static lv_timer_t *app_anim_timer = nullptr;
static lv_timer_t *app_gyro_timer = nullptr;  // shake/tilt watcher for RPS & Dice
static float        app_gyro_z0   = 0.0f;     // previous accelZ for spike detection
static int         app_anim_step   = 0;
static int         app_anim_result = 0;  // cpu choice for RPS, roll for Dice
static lv_obj_t   *app_anim_lbl    = nullptr;  // main art label
static lv_obj_t   *app_anim_num    = nullptr;  // countdown number (RPS)
static lv_obj_t   *math_cont     = nullptr;
static int         math_answer   = 0;
static lv_timer_t *math_fail_tmr = nullptr;

// Forward declarations
static void show_apps(void);
static void apps_carousel_build(void);
static void app_screen_start(void);
static void app_screen_result(int data);
static void app_anim_stop(void);
static void lr_game_start(void);
static void lr_stop(void);
static void bn_game_start(void);
static void bn_stop(void);
static void tq_game_start(void);
static void tq_stop(void);
static void fj_game_start(void);
static void fj_stop(void);
static void mr_game_start(void);
static void mr_stop(void);

// ── Math problem generator ────────────────────────────────────────────────────
static void math_generate(char *buf, int blen, int opts[4])
{
  int a, b, op = random(4);
  switch (op) {
    case 0: math_answer = random(5, 94); a = random(1, math_answer); b = math_answer - a;
            snprintf(buf, blen, "%d + %d = ?", a, b); break;
    case 1: a = random(11, 99); b = random(1, a - 1); math_answer = a - b;
            snprintf(buf, blen, "%d - %d = ?", a, b); break;
    case 2: a = random(2, 9); b = random(2, max(2, (int)(99 / a)));
            math_answer = a * b; snprintf(buf, blen, "%d x %d = ?", a, b); break;
    default: math_answer = random(2, 15); b = random(2, 8); a = math_answer * b;
             snprintf(buf, blen, "%d / %d = ?", a, b); break;
  }
  opts[0] = math_answer;
  int wi = 1;
  while (wi < 4) {
    int delta = (random(2) ? 1 : -1) * random(1, 19);
    int cand  = math_answer + delta;
    if (cand < 1)  cand = math_answer + wi * 13;
    if (cand > 99) cand = math_answer - wi * 11;
    if (cand < 1)  cand = wi + 2;
    bool dup = false;
    for (int k = 0; k < wi; k++) if (opts[k] == cand) { dup = true; break; }
    if (!dup) opts[wi++] = cand;
  }
  // Fisher-Yates shuffle
  for (int i = 3; i > 0; i--) {
    int j = random(i + 1), t = opts[i]; opts[i] = opts[j]; opts[j] = t;
  }
}

static void math_close_overlay()
{
  if (tilt_timer) { lv_timer_delete(tilt_timer); tilt_timer = nullptr; }
  emotion_tilt_active = false; emotion_current_gif = nullptr;
#if BOARD_HAS_USB_HID
  hid_jiggle_stop();
#endif
  buzzer_stop();
  if (overlay_cont) { lv_obj_delete(overlay_cont); overlay_cont = nullptr; }
}

static void math_fail_cb(lv_timer_t *t)
{
  lv_timer_delete(t); math_fail_tmr = nullptr;
  if (math_cont) { lv_obj_delete(math_cont); math_cont = nullptr; }
  math_close_overlay();
}

static void math_btn_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  int chosen = (int)(intptr_t)lv_event_get_user_data(e);
  if (math_cont) { lv_obj_delete(math_cont); math_cont = nullptr; }

  if (chosen == math_answer) {
    tune_play_success();
    math_close_overlay();
    show_apps();
  } else {
    tune_play_failure();
    // Wrong: show big white X for 3 s, then return to clock
    math_cont = lv_obj_create(lv_screen_active());   // round: whole panel
    lv_obj_set_size(math_cont, DISP_H_RES, DISP_V_RES);
    lv_obj_align(math_cont, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_bg_color(math_cont, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(math_cont, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(math_cont, 0, 0);
    lv_obj_set_style_pad_all(math_cont, 0, 0);
    lv_obj_set_scrollable(math_cont, false);
    lv_obj_t *xl = lv_label_create(math_cont);
    lv_label_set_text(xl, "X");
    lv_obj_set_style_text_font(xl, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(xl, lv_color_white(), 0);
    lv_obj_align(xl, LV_ALIGN_CENTER, 0, 0);
    math_fail_tmr = lv_timer_create(math_fail_cb, 1500, nullptr);
    lv_timer_set_repeat_count(math_fail_tmr, 1);
  }
}

static void show_math_challenge()
{
  if (math_cont) return;
  // Kill the GIF decoder immediately — it keeps running behind math_cont
  // and causes 200-300ms lag on every button tap.
  if (tilt_timer) { lv_timer_delete(tilt_timer); tilt_timer = nullptr; }
  emotion_tilt_active = false; emotion_current_gif = nullptr;
#if BOARD_HAS_USB_HID
  hid_jiggle_stop();   // entering the math gateway stops the mouse jiggler
#endif
  if (overlay_cont) { lv_obj_delete(overlay_cont); overlay_cont = nullptr; }
  char prob[32]; int opts[4];
  math_generate(prob, sizeof(prob), opts);

  // Round board: the whole panel (true black, no frame); the 310x162 card's
  // contents are placed in its design coordinates — the card sits 5 px in
  // from each edge of the 320x172 screen — and mapped onto the circle.
  math_cont = lv_obj_create(lv_screen_active());
  lv_obj_set_size(math_cont, RUI(310, DISP_H_RES), RUI(162, DISP_V_RES));
  lv_obj_align(math_cont, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(math_cont, RUI(lv_color_make(6, 6, 28), lv_color_black()), 0);
  lv_obj_set_style_bg_opa(math_cont, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(math_cont, lv_color_make(60, 80, 220), 0);
  lv_obj_set_style_border_width(math_cont, RUI(2, 0), 0);
  lv_obj_set_style_radius(math_cont, 6, 0);
  lv_obj_set_style_pad_all(math_cont, 0, 0);
  lv_obj_set_scrollable(math_cont, false);

  lv_obj_t *title = lv_label_create(math_cont);
  lv_label_set_text(title, "Solve to enter:");
  lv_obj_set_style_text_font(title, RF_14, 0);
  lv_obj_set_style_text_color(title, lv_color_make(140, 140, 210), 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, RUI(8, RY(5 + 8)));

  lv_obj_t *prob_lbl = lv_label_create(math_cont);
  lv_label_set_text(prob_lbl, prob);
  lv_obj_set_style_text_font(prob_lbl, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_color(prob_lbl, lv_color_white(), 0);
  lv_obj_align(prob_lbl, LV_ALIGN_CENTER, 0, RS(-18));

  for (int i = 0; i < 4; i++) {
    lv_obj_t *btn = lv_button_create(math_cont);
    lv_obj_set_size(btn, RS(60), RS(32));
    lv_obj_set_pos(btn, RUI(20 + i * 68, RX(5 + 20 + i * 68)), RUI(120, RY(5 + 120)));
    lv_obj_set_style_bg_color(btn, lv_color_make(30, 50, 160), 0);
    lv_obj_set_style_radius(btn, 4, 0);
    lv_obj_add_event_cb(btn, math_btn_cb, LV_EVENT_CLICKED, (void*)(intptr_t)opts[i]);
    lv_obj_t *lbl = lv_label_create(btn);
    char ns[8]; snprintf(ns, sizeof(ns), "%d", opts[i]);
    lv_label_set_text(lbl, ns);
    lv_obj_set_style_text_font(lbl, RF_MONO14, 0);
    lv_obj_center(lbl);
  }
}

static void apps_gif_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  // LONG_PRESSED still fires on a slow swipe (see SWIPE INPUT, point 2): the
  // jiggler overlay's left/right swipe switches mouse <-> joystick, and must not
  // also open the math gate. gesture_dir is set the moment a gesture is seen.
  if (lv_indev_get_gesture_dir(lv_indev_active()) != LV_DIR_NONE) return;
  lv_indev_wait_release(lv_indev_active());
  show_math_challenge();
}

// ── Apps container placement (round UI) ──────────────────────────────────────
// apps_cont hosts both the apps carousel and, after a tap, the game itself.
// The carousel has a round layout; the games are still 320x172 screens. So on
// the round board apps_cont moves between the two: the real screen, full
// panel, while the carousel shows; the legacy stage, 320x172, while a game
// runs. lv_obj_set_parent() keeps the object (and the long-press handler
// registered on it in show_apps()), so nothing else notices. LCD: no-op.
// Round board: the 320x172 legacy games are shown scaled up as far as they go
// while the whole rectangle, corners included, stays inside the circle. The
// half-diagonal is sqrt(160^2 + 86^2) = 181.7 px; scaled 322/256 = 1.258 it is
// 228.5 px, ~4.5 px inside the 233 px radius, so the corners clear the edge
// of the glass. The result is 402x216, same aspect, centred. LVGL renders a scaled
// object through a transformed layer (in PSRAM here) and maps touches back
// through the inverse transform, so the games' own coordinates and hit areas
// are unchanged. Only while a game is on the stage; everything else that uses
// the legacy stage keeps 1:1.
#define LEGACY_GAME_SCALE  322
static void legacy_stage_scale(bool on)
{
#if BOARD_ROUND_UI
  lv_obj_t *st = legacy_parent();
  lv_obj_set_style_transform_pivot_x(st, UI_H_RES / 2, 0);
  lv_obj_set_style_transform_pivot_y(st, UI_V_RES / 2, 0);
  lv_obj_set_style_transform_scale(st, on ? LEGACY_GAME_SCALE : LV_SCALE_NONE, 0);
#else
  (void)on;
#endif
}

static bool app_is_round_native(int idx)
{
#if BOARD_ROUND_UI
  return idx == 3 || idx == 8 || idx == 9;   // Metronome, ToneQuest, Fighter Jet
#else
  (void)idx;
  return false;
#endif
}

static void apps_place(bool carousel)
{
#if BOARD_ROUND_UI
  if (!apps_cont) return;
  if (carousel) {
    legacy_stage_scale(false);
    lv_obj_set_parent(apps_cont, lv_screen_active());
    lv_obj_set_size(apps_cont, DISP_H_RES, DISP_V_RES);
    lv_obj_set_pos(apps_cont, 0, 0);
    lv_obj_move_foreground(apps_cont);
  } else {
    lv_obj_set_parent(apps_cont, ui_parent());   // the legacy stage
    lv_obj_set_size(apps_cont, UI_H_RES, UI_V_RES);
    lv_obj_set_pos(apps_cont, 0, 0);
    legacy_stage_scale(true);
  }
#else
  (void)carousel;
#endif
}

// ── Apps lifecycle ────────────────────────────────────────────────────────────
static void app_anim_stop()
{
  if (app_anim_timer) { lv_timer_delete(app_anim_timer); app_anim_timer = nullptr; }
  app_anim_lbl = nullptr;
  app_anim_num = nullptr;
  app_anim_step = 0;
}

// Set when a game was started from the quick-settings menu (AMOLED: BOOT hold
// -> Metronome) rather than from the apps carousel; its hold-to-exit then
// goes back to that menu instead of to the carousel.
static bool apps_from_qs = false;
static bool apps_from_sc = false;   // opened by a button shortcut: hold-to-exit goes home
#if BOARD_HAS_PEDOMETER
// Opened by Waldo (hold right: "play with me"): leaving the game goes back to
// him, and a game played long enough counts towards his need to play.
static bool     apps_from_waldo = false;
static uint32_t apps_waldo_t0   = 0;
static void waldo_game_closed(uint32_t ms_played);
static void waldo_open();
#endif
#if BOARD_HAS_QUICK_SETTINGS
static void qs_menu_open();
static void apps_back_to_qs_async(void * /*unused*/)
{
  apps_close();
  qs_menu_open();
}
#endif

static void apps_close()
{
#if BOARD_HAS_PEDOMETER
  if (apps_from_waldo) { apps_from_waldo = false; waldo_game_closed(millis() - apps_waldo_t0); }
#endif
  apps_from_qs = false;
  apps_from_sc = false;
  app_anim_stop();
  app_gyro_stop();
  metro_stop();
  tl_stop();
  lr_stop();
  sn_stop();
  bn_stop();
  tq_stop();
  fj_stop();
  mr_stop();
  if (apps_cont) { lv_obj_delete(apps_cont); apps_cont = nullptr; }
  legacy_stage_scale(false);
  app_subphase = 0;
}

static void apps_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  if (touch_was_swipe()) return;          // a slow swipe must not quit the app
  lv_indev_wait_release(lv_indev_active());
  if (app_subphase > 0) {
    metro_stop();
    app_anim_stop();
    app_gyro_stop();
    tl_stop();
    lr_stop();
    sn_stop();
    bn_stop();
    tq_stop();
    fj_stop();
    mr_stop();
    app_subphase = 0;
#if BOARD_HAS_QUICK_SETTINGS
    if (apps_from_qs) {
      // Back where it was opened from. Deferred: this runs inside an event of
      // an object that apps_close() deletes.
      lv_async_call(apps_back_to_qs_async, nullptr);
      return;
    }
    if (apps_from_sc) {
      lv_async_call([](void *) { apps_close(); }, nullptr);
      return;
    }
#endif
#if BOARD_HAS_PEDOMETER
    if (apps_from_waldo) {
      lv_async_call([](void *) { apps_close(); waldo_open(); }, nullptr);
      return;
    }
#endif
    apps_carousel_build();
  } else {
#if BOARD_HAS_PEDOMETER
    if (apps_from_waldo) {                       // from the mode picker: back to Waldo too
      lv_async_call([](void *) { apps_close(); waldo_open(); }, nullptr);
      return;
    }
#endif
    apps_close();
  }
}

// Leaving a game from its own pop-up (game over / paused, hold): the same way
// back as a hold during play — to Waldo, Quick Settings or the shortcut it was
// started from, else the games menu. The game is already stopped and
// app_subphase is 0. Deferred where apps_close() deletes the pop-up whose
// event this runs in.
static void apps_game_exit()
{
#if BOARD_HAS_QUICK_SETTINGS
  if (apps_from_qs) { lv_async_call(apps_back_to_qs_async, nullptr); return; }
  if (apps_from_sc) { lv_async_call([](void *) { apps_close(); }, nullptr); return; }
#endif
#if BOARD_HAS_PEDOMETER
  if (apps_from_waldo) { lv_async_call([](void *) { apps_close(); waldo_open(); }, nullptr); return; }
#endif
  apps_carousel_build();
}

static void apps_left_cb(lv_event_t *e)
{ if(lv_event_get_code(e)==LV_EVENT_PRESSED){apps_idx=apps_step(apps_idx,-1);apps_carousel_build();} }
static void apps_right_cb(lv_event_t *e)
{ if(lv_event_get_code(e)==LV_EVENT_PRESSED){apps_idx=apps_step(apps_idx,+1);apps_carousel_build();} }

// Transparent full-screen tap zone helper for game screens
static lv_obj_t *app_tapzone(lv_obj_t *p, lv_event_cb_t cb)
{
  lv_obj_t *z = lv_obj_create(p);
  lv_obj_set_size(z, 320, 172); lv_obj_set_pos(z, 0, 0);
  lv_obj_set_style_bg_opa(z, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(z, 0, 0); lv_obj_set_style_pad_all(z, 0, 0);
  lv_obj_set_style_radius(z, 0, 0); lv_obj_set_scrollable(z, false);
  if (cb) lv_obj_add_event_cb(z, cb, LV_EVENT_CLICKED, nullptr);
  lv_obj_add_event_cb(z, apps_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
  return z;
}

// ── ASCII art ─────────────────────────────────────────────────────────────────
static const char *dice_art_roll(int n)
{
  switch (n) {
    case 1: return
      "   ______     \n"
      "  /\\     \\  \n"
      " /o \\  o  \\ \n"
      "/   o\\_____\\\n"
      "\\o   /o    / \n"
      " \\ o/  o  /  \n"
      "  \\/____o/   ";
    case 2: return
      "   ______     \n"
      "  /\\     \\  \n"
      " /  \\  o  \\ \n"
      "/ o  \\_____\\\n"
      "\\  o /o    / \n"
      " \\  /  o  /  \n"
      "  \\/____o/   ";
    default: return
      // "  .-------.\n"
      // " /   o   /|\n"
      // "/_______/o|\n"
      // "| o     | |\n"
      // "|   o   |o/\n"
      // "|     o |/ \n"
      // "'-------'  ";
      "   ______     \n"
      "  /\\ o   \\  \n"
      " /o \\  o  \\ \n"
      "/   o\\___o_\\\n"
      "\\o   /     / \n"
      " \\ o/  o  /  \n"
      "  \\/_____/   ";
  }
}

static const char *dice_art(int n)
{
  switch (n) {
    case 1: return
      ".-------.\n"
      "|       |\n"
      "|   o   |\n"
      "|       |\n"
      "\'-------\'";
    case 2: return
      ".-------.\n"
      "| o     |\n"
      "|       |\n"
      "|     o |\n"
      "\'-------\'";
    case 3: return
      ".-------.\n"
      "| o     |\n"
      "|   o   |\n"
      "|     o |\n"
      "\'-------\'";
    case 4: return
      ".-------.\n"
      "| o   o |\n"
      "|       |\n"
      "| o   o |\n"
      "\'-------\'";
    case 5: return
      ".-------.\n"
      "| o   o |\n"
      "|   o   |\n"
      "| o   o |\n"
      "\'-------\'";
    default: return
      ".-------.\n"
      "| o   o |\n"
      "| o   o |\n"
      "| o   o |\n"
      "\'-------\'";
  }
}

// ── Shake animation art ──────────────────────────────────────────────────────
static const char *rps_art_shake(bool up)
{
  if (up) return
    "    _______      \n"
    "---'   ____)     \n"
    "      (_____)    \n"
    "      (_____)    \n"
    "      (____)     \n"
    "---.__(___)      \n"
    "                   ";
  return
    "                 \n"
    "    _______      \n"
    "---'   ____)     \n"
    "      (_____)    \n"
    "      (_____)    \n"
    "      (____)     \n"
    "---.__(___)        ";
}

static const char *rps_art(int c)
{
  if (c==1) return
    "    _______       \n"
    "---'   ____)      \n"
    "      (_____)     \n"
    "      (_____)     \n"
    "      (____)      \n"
    "---.__(___)         ";

  if (c==2) return
    "    ________      \n"
    "---'    ____)____ \n"
    "           ______)\n"
    "          _______)\n"
    "         _______) \n"
    "---.__________)     ";

  return
    "    _______       \n"
    "---'   ____)____  \n"
    "          ______) \n"
    "       __________)\n"
    "      (____)      \n"
    "---.__(___)         ";
}

static const char *rps_name(int c)
{ return c==1?"Rock":c==2?"Paper":"Scissors"; }
static const char *rps_result(int u, int cpu_c)
{
  if (u==cpu_c) return "TIE!";
  if ((u==1&&cpu_c==3)||(u==2&&cpu_c==1)||(u==3&&cpu_c==2)) return "YOU WIN!";
  return "CPU WINS!";
}

// Some ASCII art sourced from https://www.asciiart.eu/video-games/pokemon
// All Pokémon characters are property of The Pokémon Company.
// This project is not affiliated with or endorsed by The Pokémon Company.
static const char *coin_art(bool heads)
{
  return heads
    ? "       \\:.             .:/\n"
      "        \\``._________.''/\n"
      "         \\             /\n"
      " .--.--, / .':.   .':. \\\n"
      "/__:  /  | '::' . '::' |\n"
      "   / /   |`.   ._.   .'|\n"
      "  / /    |.'         '.|\n"
      " /___-_-,|.\\  \\   /  /.|\n"
      "      // |''\\.;   ;,/ '|\n"
      "      `==|:=         =:|\n"
      "         `.          .'\n"
      "           :-._____.-:\n"
      "          `''       `''\n"
    : "                                 ,'\\\n"
      "    _.---.        ____         ,'  _\\   ___    ___     ____\n"
      " ,-'      `.     |    |  /`.   \\,-'    |   \\  /   |   |    \\  |`.\n"
      "\\     __    \\    '-.  | /   `.  ___    |    \\/    |   '-.   \\ | |\n"
      " \\.   \\ \\   |  __  |  |/    ,','_  `.  |          | __  |    \\| |\n"
      "   \\   \\/   /,' _`.|      ,' / / / /   |          ,' _`.|     | |\n"
      "    \\    ,-'/  /   \\    ,'   | \\/ / ,`.|         /  /   \\  |    |\n"
      "     \\   \\ |   \\_/  |   `-.  \\    `'  /|  |    ||   \\_/  | |\\   |\n"
      "      \\   \\ \\      /       `-.`.___,-' |  |\\  /| \\      /  | |  |\n"
      "       \\   \\ `.__,'|  |`-._    `|      |__| \\/ |  `.__,'|  | |  |\n"
      "        \\.-'       |__|    `-._ |              '-.|     '-.| |  |\n"
      "                                `'                            '-.|\n";
}

// ── RPS result: two hands side by side ───────────────────────────────────────
// Splits both arts on '\n', pads/clips each row to RPS_COL_W columns, and joins
// them row by row with RPS_GAP spaces. Fixed widths keep both hands aligned in
// a LEFT-aligned monospace label. Trailing spaces are trimmed per output row.
#define RPS_COL_W     18
#define RPS_GAP        1
#define RPS_ROWS       6
#define RPS_PAIR_BUF  ((RPS_COL_W * 2 + RPS_GAP + 1) * RPS_ROWS + 1)

static const char *rps_copy_row(const char *src, char *dst)
{
  int n = 0;
  while (*src && *src != '\n') {
    if (n < RPS_COL_W) dst[n++] = *src;
    src++;
  }
  while (n < RPS_COL_W) dst[n++] = ' ';
  return (*src == '\n') ? src + 1 : src;
}

static void rps_pair_text(char *out, size_t cap, const char *left, const char *right)
{
  size_t o = 0;
  for (int r = 0; r < RPS_ROWS; r++) {
    char row[RPS_COL_W * 2 + RPS_GAP];
    left  = rps_copy_row(left,  row);
    for (int g = 0; g < RPS_GAP; g++) row[RPS_COL_W + g] = ' ';
    right = rps_copy_row(right, row + RPS_COL_W + RPS_GAP);

    int len = (int)sizeof(row);
    while (len > 0 && row[len - 1] == ' ') len--;
    if (o + (size_t)len + 2 > cap) break;
    memcpy(out + o, row, (size_t)len); o += (size_t)len;
    if (r < RPS_ROWS - 1) out[o++] = '\n';
  }
  out[o] = '\0';
}

// Common bottom hint
static void app_hint(lv_obj_t *p, const char *text)
{
  lv_obj_t *h = lv_label_create(p);
  lv_label_set_text(h, text);
  lv_obj_set_style_text_font(h, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(h, lv_color_make(70, 70, 95), 0);
  lv_obj_set_style_text_opa(h, LV_OPA_70, 0);
  lv_obj_align(h, LV_ALIGN_BOTTOM_MID, 0, -4);
}

// ── Game result screen ────────────────────────────────────────────────────────
static void app_repeat_tap_cb(lv_event_t *e)
{ if(lv_event_get_code(e)==LV_EVENT_CLICKED) app_screen_start(); }

static void app_screen_result(int data)
{
  lv_obj_clean(apps_cont);
  app_subphase = 1;

  // ASCII art must be LEFT-aligned inside the label: CENTER centres every
  // line independently, and lines of unequal width then shift by half-columns,
  // shearing the picture. The label is content-sized, so centring the object
  // (lv_obj_align below) still centres the whole block on screen.
  lv_obj_t *art = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(art, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(art, lv_color_white(), 0);
  lv_obj_set_style_text_align(art, LV_TEXT_ALIGN_LEFT, 0);

  lv_obj_t *res = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(res, &dejavu_mono_16, 0);
  lv_obj_set_style_text_align(res, LV_TEXT_ALIGN_CENTER, 0);

  if (apps_idx == 0) {
    // RPS: data = user choice, pick cpu now
    int cpu = random(1, 4);
    const char *verdict = rps_result(data, cpu);
    // You (left) and CPU (right) side by side. The old stacked "%s\nvs\n%s"
    // needed ~240 bytes in a 120-byte buffer (second hand silently truncated)
    // and 13 rows would not fit 172px anyway. Side by side: 6 rows, 37 cols
    // (~312px in dejavu_mono_14). lv_label_set_text copies, so stack is fine.
    char buf[RPS_PAIR_BUF];
    rps_pair_text(buf, sizeof(buf), rps_art(data), rps_art(cpu));
    lv_label_set_text(art, buf);
    lv_obj_align(art, LV_ALIGN_TOP_MID, 0, 8);
    lv_label_set_text(res, verdict);
    lv_obj_set_style_text_color(res,
      strcmp(verdict,"TIE!")==0     ? lv_color_make(220,220,60) :
      strcmp(verdict,"YOU WIN!")==0 ? lv_color_make(60,220,60)  :
                                      lv_color_make(220,60,60), 0);
    lv_obj_align(res, LV_ALIGN_BOTTOM_MID, 0, -36);
  } else if (apps_idx == 1) {
    // Dice: data = 1-6
    lv_label_set_text(art, dice_art(data));
    lv_obj_align(art, LV_ALIGN_CENTER, 0, -16);
    char buf[16]; snprintf(buf, sizeof(buf), "Rolled: %d", data);
    lv_label_set_text(res, buf);
    lv_obj_set_style_text_color(res, lv_color_make(100, 200, 255), 0);
    lv_obj_align(res, LV_ALIGN_BOTTOM_MID, 0, -36);
  } else {
    // Coin: data = 0=heads 1=tails
    menu_tone_hi();  // hi-tone on flip result
    lv_obj_set_style_text_font(art, &dejavu_mono_8, 0);
    lv_label_set_long_mode(art, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_style_text_align(art, LV_TEXT_ALIGN_LEFT, 0);
    lv_label_set_text(art, coin_art(data == 0));
    lv_obj_align(art, LV_ALIGN_CENTER, 0, -16);
    lv_label_set_text(res, data==0 ? "Pikachu!" : "Go!");
    lv_obj_set_style_text_color(res,
      data==0 ? lv_color_make(255,220,60) : lv_color_make(180,180,255), 0);
    lv_obj_align(res, LV_ALIGN_BOTTOM_MID, 0, -26);
  }

  app_hint(apps_cont, "tap again  .  hold to exit");
  app_tapzone(apps_cont, app_repeat_tap_cb);  // on top, transparent
}

// ── RPS animation timer (3-2-1 shake then reveal) ────────────────────────────
static void rps_anim_tick_cb(lv_timer_t * /*t*/)
{
  if (!apps_cont || !app_anim_lbl) { app_anim_stop(); return; }

  if (app_anim_step < 7) {
    // Steps 0-5: up/down × 3, countdown 3-2-1
    bool up = (app_anim_step % 2 == 0);
    lv_label_set_text(app_anim_lbl, rps_art_shake(up));
    if (!up) menu_tone_beep();  // beep on each DOWN move
    if (app_anim_num) {
      int count = 3 - (app_anim_step / 2);
      char buf[4]; snprintf(buf, sizeof(buf), "%d", count);
      lv_label_set_text(app_anim_num, buf);
    }
    app_anim_step++;
  } else {
    // Animation done — reveal cpu art + GO!
    menu_tone_hi();  // high tone on GO!
    app_anim_stop();
    lv_obj_clean(apps_cont);

    lv_obj_t *art = lv_label_create(apps_cont);
    lv_obj_set_style_text_font(art, &dejavu_mono_14, 0);
    lv_obj_set_style_text_color(art, lv_color_white(), 0);
    lv_obj_set_style_text_align(art, LV_TEXT_ALIGN_LEFT, 0);   // see app_screen_result
    lv_label_set_text(art, rps_art(app_anim_result));
    lv_obj_align(art, LV_ALIGN_CENTER, 0, -20);

    lv_obj_t *go = lv_label_create(apps_cont);
    lv_label_set_text(go, "GO!");
    lv_obj_set_style_text_font(go, &dejavu_mono_16, 0);
    lv_obj_set_style_text_color(go, lv_color_make(60, 220, 60), 0);
    lv_obj_align(go, LV_ALIGN_BOTTOM_MID, 0, -36);

    app_hint(apps_cont, "tap again  .  hold to exit");
    app_tapzone(apps_cont, app_repeat_tap_cb);
  }
}

// ── Dice animation timer (rolling → result) ───────────────────────────────────
static void dice_anim_tick_cb(lv_timer_t * /*t*/)
{
  if (!apps_cont || !app_anim_lbl) { app_anim_stop(); return; }

  if (app_anim_step < 3) {
    // Steps 0-2: show three shake frames (no text)
    lv_label_set_text(app_anim_lbl, dice_art_roll(app_anim_step + 1));
    menu_tone_beep();
    app_anim_step++;
  } else {
    // Animation done — show final dice face
    menu_tone_hi();  // hi-tone on result
    app_anim_stop();
    app_screen_result(app_anim_result);  // app_anim_result = 1-6
  }
}

// ── Gyro shake/tilt: restart RPS or Dice ─────────────────────────────────────
// Axis reference from tilt_poll_cb (board in landscape, screen facing user):
//   accelX: ±1g when tilting forward/back
//   accelY: ±1g when tilting left/right
//   accelZ: ≈ +1g at rest (gravity); spikes sharply on a shake
//
// Triggers:
//   shake   |ΔaccelZ| > 1.8 g between consecutive 150ms samples
//   tilt    |accelY|  > 1.0 g  (hard side tilt)
static void app_gyro_poll_cb(lv_timer_t * /*t*/)
{
  if (!imuReady || !apps_cont) return;
  if (apps_idx != 0 && apps_idx != 1) return;  // RPS=0, Dice=1 only
  if (app_subphase < 1) return;                 // not in-game yet

  imu.update();
  imu.getAccel(&accelData); BOARD_IMU_REMAP(accelData);

  float z  = accelData.accelZ;
  float y  = accelData.accelY;
  float dz = fabsf(z - app_gyro_z0);
  app_gyro_z0 = z;

  if (dz > 1.8f || fabsf(y) > 1.0f) {
    Serial.printf("[GYRO] restart idx=%d dz=%.2f y=%.2f\n", apps_idx, dz, y);
    // app_screen_start() restarts the game cleanly (same as tapping the screen)
    app_screen_start();
  }
}

// Start gyro watcher. Safe to call when already running — reuses the timer.
static void app_gyro_start()
{
  if (!imuReady) return;
  if (app_gyro_timer) {
    // Timer already running (e.g. game restarted) — just reset the Z baseline
    app_gyro_z0 = 0.0f;
    return;
  }
  app_gyro_z0   = 0.0f;
  app_gyro_timer = lv_timer_create(app_gyro_poll_cb, 150, nullptr);
  Serial.println("[GYRO] watcher started");
}

// Stop gyro watcher. Called when leaving the game entirely.
static void app_gyro_stop()
{
  if (app_gyro_timer) {
    lv_timer_delete(app_gyro_timer);
    app_gyro_timer = nullptr;
    Serial.println("[GYRO] watcher stopped");
  }
}

// ── Start RPS animation ───────────────────────────────────────────────────────
static void app_screen_rps_start()
{
  lv_obj_clean(apps_cont);
  app_subphase = 1;
  app_anim_step   = 0;
  app_anim_result = random(1, 4);  // cpu choice decided now

  app_anim_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(app_anim_lbl, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(app_anim_lbl, lv_color_white(), 0);
  lv_obj_set_style_text_align(app_anim_lbl, LV_TEXT_ALIGN_LEFT, 0);  // see app_screen_result
  lv_label_set_text(app_anim_lbl, rps_art_shake(true));
  lv_obj_align(app_anim_lbl, LV_ALIGN_CENTER, 0, -24);

  app_anim_num = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(app_anim_num, &dejavu_mono_16, 0);
  lv_obj_set_style_text_color(app_anim_num, lv_color_make(220, 220, 60), 0);
  lv_obj_set_style_text_align(app_anim_num, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_text(app_anim_num, "3");
  lv_obj_align(app_anim_num, LV_ALIGN_BOTTOM_MID, 0, -20);

  app_anim_timer = lv_timer_create(rps_anim_tick_cb, 250, nullptr);
  app_gyro_start();  // shake or tilt restarts the game
}

// ── Start Dice animation ──────────────────────────────────────────────────────
static void app_screen_dice_start()
{
  lv_obj_clean(apps_cont);
  app_subphase = 1;
  app_anim_step   = 0;
  app_anim_result = random(1, 7);  // 1-6, decided now

  app_anim_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(app_anim_lbl, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(app_anim_lbl, lv_color_white(), 0);
  lv_obj_set_style_text_align(app_anim_lbl, LV_TEXT_ALIGN_LEFT, 0);  // see app_screen_result
  lv_label_set_text(app_anim_lbl, dice_art_roll(1));
  lv_obj_align(app_anim_lbl, LV_ALIGN_CENTER, 0, -10);
  app_anim_num = nullptr;

  app_anim_timer = lv_timer_create(dice_anim_tick_cb, 500, nullptr);
  app_gyro_start();  // shake or tilt restarts the game
}

// ══════════════════════════════════════════════════════════════════════════════
//  METRONOME  (apps_idx == 3)
//
//  UI (320x172):
//    Row1 y8:  BPM slider (148px) + large BPM number + "BPM" label
//    Row2 y42: [-5] [+5] [START/STOP] buttons
//    Row3 y76: beat dot indicators (lit RED=downbeat, GREEN=other)
//    Row4 y113: time-sig tabs [2/4] [3/4] [4/4]
//
//  Timer is pure lv_timer — never blocked by WiFi or other LVGL tasks.
//  Buzzer fires direct ledcChangeFrequency, independent of cfg.menu_sounds.
// ══════════════════════════════════════════════════════════════════════════════

#define METRO_BPM_MIN  60
#define METRO_BPM_MAX  240
#define METRO_TONE_HI  1800   // Hz — downbeat accent
#define METRO_TONE_LO  900    // Hz — weak beats
#define METRO_BEEP_MS  25     // ms each beep lasts

static int         metro_bpm       = 90;
static int         metro_beats     = 4;    // 2, 3, or 4
static int         metro_beat_idx  = 0;
static bool        metro_running   = false;
static esp_timer_handle_t metro_hw_timer   = nullptr;  // hw beat timer (µs accurate)
static esp_timer_handle_t metro_hw_off_tmr = nullptr;  // hw buzzer-off timer
static lv_timer_t        *metro_dot_timer  = nullptr;  // LVGL poll for dot updates
static volatile int       metro_beat_fired = -1;       // beat idx set by HW, read by LVGL
static volatile bool      metro_beat_down  = false;    // was it a downbeat
static lv_obj_t   *metro_dots[4]   = {nullptr,nullptr,nullptr,nullptr};
static lv_obj_t   *metro_bpm_lbl   = nullptr;
static lv_obj_t   *metro_slider    = nullptr;
static lv_obj_t   *metro_start_lbl = nullptr;

static void metro_build_ui();  // fwd

// HW timer callback — safe to call ledcWrite from timer task context
static void metro_hw_off_cb(void *)
{
  BOARD_BUZZER_WRITE(0);
  BOARD_BUZZER_FREQ(2000);
}

// ── Hardware timer callback (runs in esp_timer task, NOT in LVGL loop) ──────
// Only touches hardware registers. Signals LVGL via volatile flags.
static void metro_hw_beat_cb(void *)
{
  int  beat = metro_beat_idx;
  bool down = (beat == 0);
  // Fire buzzer — register write, safe from any task context
  BOARD_BUZZER_FREQ(down ? METRO_TONE_HI : METRO_TONE_LO);
  BOARD_BUZZER_WRITE(110);
  // Schedule buzzer off via second hw timer
  if (metro_hw_off_tmr) esp_timer_start_once(metro_hw_off_tmr, METRO_BEEP_MS * 1000ULL);
  // Signal LVGL dot-update timer (consumed in metro_dot_poll_cb)
  metro_beat_down  = down;
  metro_beat_fired = beat;   // atomic int write on RISC-V
  // Advance beat index
  metro_beat_idx = (beat + 1) % metro_beats;
}

// ── LVGL poll timer (20 ms) — updates dot colours from HW beat signal ────────
static void metro_dot_poll_cb(lv_timer_t *)
{
  if (!apps_cont) return;
  int fired = metro_beat_fired;
  if (fired < 0) return;       // no new beat since last poll
  metro_beat_fired = -1;        // consume
  bool down = metro_beat_down;
  for (int i = 0; i < metro_beats; i++) {
    if (!metro_dots[i]) continue;
    lv_obj_set_style_bg_color(metro_dots[i],
      (i == fired) ? (down ? lv_color_make(220,50,50) : lv_color_make(50,200,80))
                   : lv_color_make(35,35,45), 0);
  }
}

// Stop audio+timer and reset visual state — UI pointers stay valid.
static void metro_stop_audio()
{
  // Stop hw timers (safe to stop an already-stopped timer)
  if (metro_hw_timer)   esp_timer_stop(metro_hw_timer);
  if (metro_hw_off_tmr) esp_timer_stop(metro_hw_off_tmr);
  // Stop LVGL dot poll timer
  if (metro_dot_timer) { lv_timer_delete(metro_dot_timer); metro_dot_timer = nullptr; }
  BOARD_BUZZER_WRITE(0);
  BOARD_BUZZER_FREQ(2000);
  metro_running    = false;
  metro_beat_idx   = 0;
  metro_beat_fired = -1;
  for (int i = 0; i < 4; i++)
    if (metro_dots[i]) lv_obj_set_style_bg_color(metro_dots[i], lv_color_make(35,35,45), 0);
  if (metro_start_lbl) lv_label_set_text(metro_start_lbl, "START");
  // UI pointers intentionally NOT nulled — screen is still alive.
}

// Null all UI refs and delete hw timers. Call ONLY when screen is destroyed.
static void metro_clear_ui()
{
  // Delete hw timers — they must be destroyed and re-created on next open
  if (metro_hw_timer)   { esp_timer_stop(metro_hw_timer);   esp_timer_delete(metro_hw_timer);   metro_hw_timer   = nullptr; }
  if (metro_hw_off_tmr) { esp_timer_stop(metro_hw_off_tmr); esp_timer_delete(metro_hw_off_tmr); metro_hw_off_tmr = nullptr; }
  if (metro_dot_timer)  { lv_timer_delete(metro_dot_timer);    metro_dot_timer  = nullptr; }
  for (int i = 0; i < 4; i++) metro_dots[i] = nullptr;
  metro_start_lbl = metro_slider = metro_bpm_lbl = nullptr;
}

// Full stop: audio off + UI refs nulled. For apps_close / longpress exit.
static void metro_stop()
{
  BOARD_SPEAKER_HOLD(false);
  metro_stop_audio();
  metro_clear_ui();
}

static void metro_start()
{
  metro_stop_audio();  // stop hw timer; UI pointers stay valid

  // Create hw timers on first use (or after screen rebuild)
  if (!metro_hw_timer) {
    esp_timer_create_args_t ba = {};
    ba.callback = metro_hw_beat_cb;
    ba.name     = "m_beat";
    esp_timer_create(&ba, &metro_hw_timer);
  }
  if (!metro_hw_off_tmr) {
    esp_timer_create_args_t oa = {};
    oa.callback = metro_hw_off_cb;
    oa.name     = "m_off";
    esp_timer_create(&oa, &metro_hw_off_tmr);
  }

  metro_running    = true;
  metro_beat_idx   = 0;
  metro_beat_fired = -1;

  // Float division → round to nearest µs → sub-µs residual error per beat
  uint64_t period_us = (uint64_t)(60000000.0f / (float)metro_bpm + 0.5f);
  esp_timer_start_periodic(metro_hw_timer, period_us);

  // LVGL poll at 20 ms — updates dot colours from hw beat signal
  if (!metro_dot_timer)
    metro_dot_timer = lv_timer_create(metro_dot_poll_cb, 20, nullptr);

  if (metro_start_lbl) lv_label_set_text(metro_start_lbl, "STOP");
  metro_hw_beat_cb(nullptr);  // fire first beat immediately
}

static void metro_set_bpm(int bpm)
{
  if (bpm < METRO_BPM_MIN) bpm = METRO_BPM_MIN;
  if (bpm > METRO_BPM_MAX) bpm = METRO_BPM_MAX;
  metro_bpm = bpm;
  if (metro_bpm_lbl) {
    char buf[8]; snprintf(buf, sizeof(buf), "%d", metro_bpm);
    lv_label_set_text(metro_bpm_lbl, buf);
  }
#if BOARD_ROUND_UI
  if (metro_slider) lv_arc_set_value(metro_slider, metro_bpm);       // the round dial
#else
  if (metro_slider) lv_slider_set_value(metro_slider, metro_bpm, LV_ANIM_OFF);
#endif
  if (metro_running && metro_hw_timer) {
    uint64_t period_us = (uint64_t)(60000000.0f / (float)metro_bpm + 0.5f);
    esp_timer_stop(metro_hw_timer);
    esp_timer_start_periodic(metro_hw_timer, period_us);
  }
}

static void metro_minus_cb(lv_event_t *e)
{ if (lv_event_get_code(e)==LV_EVENT_CLICKED && !touch_was_swipe()) metro_set_bpm(metro_bpm - 1); }
static void metro_plus_cb(lv_event_t *e)
{ if (lv_event_get_code(e)==LV_EVENT_CLICKED && !touch_was_swipe()) metro_set_bpm(metro_bpm + 1); }
static void metro_start_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (touch_was_swipe()) return;
  if (metro_running) metro_stop_audio(); else metro_start();
}
static void metro_slider_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_VALUE_CHANGED) return;
  // Use event target — global metro_slider may be nullptr after metro_stop()
  lv_obj_t *sl = (lv_obj_t *)lv_event_get_target(e);
  if (!sl) return;
#if BOARD_ROUND_UI
  int val = (int)lv_arc_get_value(sl);      // the round dial is an lv_arc
#else
  int val = (int)lv_slider_get_value(sl);
#endif
  metro_bpm = val;  // update bpm directly, avoid lv_slider_set_value loop
  if (metro_bpm_lbl) {
    char buf[8]; snprintf(buf, sizeof(buf), "%d", metro_bpm);
    lv_label_set_text(metro_bpm_lbl, buf);
  }
  if (metro_running && metro_hw_timer) {
    uint64_t period_us = (uint64_t)(60000000.0f / (float)metro_bpm + 0.5f);
    esp_timer_stop(metro_hw_timer);
    esp_timer_start_periodic(metro_hw_timer, period_us);
  }
}
static void metro_sig_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (touch_was_swipe()) return;
  int sig = (int)(intptr_t)lv_event_get_user_data(e);
  if (sig == metro_beats) return;
  metro_beats = sig;
  bool was = metro_running;
  metro_stop_audio();
  metro_build_ui();
  if (was) metro_start();
}

// Styled button helper
static lv_obj_t *metro_btn(lv_obj_t *p, int x, int y, int w, int h,
                            const char *txt, lv_event_cb_t cb, void *ud = nullptr)
{
  lv_obj_t *btn = lv_obj_create(p);
  lv_obj_set_pos(btn, x, y); lv_obj_set_size(btn, w, h);
  lv_obj_set_style_bg_color(btn, lv_color_make(42,42,52), 0);
  lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(btn, lv_color_make(70,70,90), 0);
  lv_obj_set_style_border_width(btn, 1, 0);
  lv_obj_set_style_radius(btn, 6, 0);
  lv_obj_set_style_pad_all(btn, 0, 0);
  lv_obj_set_scrollable(btn, false);
  lv_obj_set_clickable(btn, true);
  if (cb) lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, ud);
  lv_obj_add_event_cb(btn, apps_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
  lv_obj_t *lbl = lv_label_create(btn);
  lv_label_set_text(lbl, txt);
  lv_obj_set_style_text_font(lbl, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
  lv_obj_align(lbl, LV_ALIGN_CENTER, 0, 0);
  return lbl;  // returns the label for easy update
}

#if BOARD_ROUND_UI
// ── Round metronome (AMOLED) ─────────────────────────────────────────────────
// Full panel, true black, so only the dial, the digits and the beat lamps emit
// light:
//
//                 hold to exit
//          ╭───── BPM dial ring ─────╮       270° ring, gap at the bottom,
//         (  [ - ]     120     [ + ]  )      slow at lower-left, fast at
//         (             BPM           )      lower-right — clockwise is faster
//         (         ●  ●  ●  ●        )      beat lamps (downbeat red)
//          (       [  START  ]       )
//              [2/4] [3/4] [4/4]             in the ring's open bottom
//
// Same state and callbacks as the LCD layout: metro_slider is the dial (an
// lv_arc), so metro_set_bpm() / metro_slider_cb() keep the two in step. Only
// the ring takes touches (ADV_HITTEST), so a hold on any empty part of the
// glass reaches apps_cont's long-press and exits, as everywhere else.
static lv_obj_t *metro_round_btn(int x, int y, int w, int h, const lv_font_t *font,
                                 const char *txt, lv_event_cb_t cb, void *ud,
                                 lv_color_t bg, lv_color_t fg)
{
  lv_obj_t *btn = lv_obj_create(apps_cont);
  lv_obj_set_size(btn, w, h);
  lv_obj_align(btn, LV_ALIGN_CENTER, x, y);
  lv_obj_set_style_bg_color(btn, bg, 0);
  lv_obj_set_style_bg_color(btn, lv_color_make(70, 80, 120), LV_STATE_PRESSED);
  lv_obj_set_style_bg_opa(btn, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(btn, 0, 0);
  lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_pad_all(btn, 0, 0);
  lv_obj_set_scrollable(btn, false);
  if (cb) lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, ud);
  lv_obj_add_event_cb(btn, apps_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
  lv_obj_t *lbl = lv_label_create(btn);
  lv_label_set_text(lbl, txt);
  lv_obj_set_style_text_font(lbl, font, 0);
  lv_obj_set_style_text_color(lbl, fg, 0);
  lv_obj_center(lbl);
  return lbl;
}

static void metro_build_round()
{
  lv_obj_set_style_bg_color(apps_cont, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(apps_cont, LV_OPA_COVER, 0);

  // The dial
  metro_slider = lv_arc_create(apps_cont);
  lv_obj_set_size(metro_slider, 440, 440);
  lv_obj_center(metro_slider);
  lv_obj_set_adv_hittest(metro_slider, true);
  lv_arc_set_bg_angles(metro_slider, 135, 45);
  lv_arc_set_range(metro_slider, METRO_BPM_MIN, METRO_BPM_MAX);
  lv_arc_set_value(metro_slider, metro_bpm);
  lv_obj_set_style_arc_width(metro_slider, 26, LV_PART_MAIN);
  lv_obj_set_style_arc_color(metro_slider, lv_color_make(30, 40, 34), LV_PART_MAIN);
  lv_obj_set_style_arc_width(metro_slider, 26, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(metro_slider, lv_color_make(60, 180, 60), LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(metro_slider, lv_color_make(120, 240, 120), LV_PART_KNOB);
  lv_obj_set_style_pad_all(metro_slider, 7, LV_PART_KNOB);
  lv_obj_add_event_cb(metro_slider, metro_slider_cb, LV_EVENT_VALUE_CHANGED, nullptr);

  lv_obj_t *hint = lv_label_create(apps_cont);
  lv_label_set_text(hint, "hold to exit");
  lv_obj_set_style_text_font(hint, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(90, 90, 110), 0);
  lv_obj_align(hint, LV_ALIGN_CENTER, 0, -150);

  // BPM, flanked by -1 / +1
  metro_bpm_lbl = lv_label_create(apps_cont);
  lv_label_set_text_fmt(metro_bpm_lbl, "%d", metro_bpm);
  lv_obj_set_style_text_font(metro_bpm_lbl, &montserrat_64, 0);   // digits only
  lv_obj_set_style_text_color(metro_bpm_lbl, lv_color_white(), 0);
  lv_obj_align(metro_bpm_lbl, LV_ALIGN_CENTER, 0, -62);

  lv_obj_t *unit = lv_label_create(apps_cont);
  lv_label_set_text(unit, "BPM");
  lv_obj_set_style_text_font(unit, &lv_font_montserrat_24, 0);
  lv_obj_set_style_text_color(unit, lv_color_make(140, 140, 160), 0);
  lv_obj_align(unit, LV_ALIGN_CENTER, 0, -14);

  const lv_color_t btn_bg = lv_color_make(26, 30, 46);
  metro_round_btn(-122, -50, 66, 66, &lv_font_montserrat_48, "-", metro_minus_cb, nullptr,
                  btn_bg, lv_color_white());
  metro_round_btn( 122, -50, 66, 66, &lv_font_montserrat_48, "+", metro_plus_cb, nullptr,
                  btn_bg, lv_color_white());

  // Beat lamps, one per beat of the bar
  const int D = 30, GAP = 16;
  const int row_w = metro_beats * D + (metro_beats - 1) * GAP;
  for (int i = 0; i < metro_beats; i++) {
    lv_obj_t *dot = lv_obj_create(apps_cont);
    lv_obj_set_size(dot, D, D);
    lv_obj_align(dot, LV_ALIGN_CENTER, -row_w / 2 + D / 2 + i * (D + GAP), 30);
    lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(dot, lv_color_make(35, 35, 45), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(dot, 0, 0);
    lv_obj_set_scrollable(dot, false);
    lv_obj_set_clickable(dot, false);       // a hold here exits
    metro_dots[i] = dot;
  }

  metro_start_lbl = metro_round_btn(0, 94, 180, 60, &lv_font_montserrat_24,
                                    metro_running ? "STOP" : "START", metro_start_cb, nullptr,
                                    lv_color_make(24, 60, 30), lv_color_white());

  // Time signature, in the open bottom of the ring
  static const char *SIG_TXT[3] = { "2/4", "3/4", "4/4" };
  const int TW = 70, TH = 42, TG = 8;
  for (int k = 0; k < 3; k++) {
    const int sig = k + 2;
    const bool active = (sig == metro_beats);
    metro_round_btn(-(TW + TG) + k * (TW + TG), 160, TW, TH, &lv_font_montserrat_16,
                    SIG_TXT[k], metro_sig_cb, (void *)(intptr_t)sig,
                    active ? lv_color_make(200, 200, 210) : btn_bg,
                    active ? lv_color_make(20, 20, 20) : lv_color_white());
  }
}
#endif  // BOARD_ROUND_UI

static void metro_build_ui()
{
#if BOARD_ROUND_UI
  lv_obj_clean(apps_cont);
  for (int i = 0; i < 4; i++) metro_dots[i] = nullptr;
  metro_bpm_lbl = metro_slider = metro_start_lbl = nullptr;
  metro_build_round();
  return;
#endif
  lv_obj_clean(apps_cont);
  for (int i = 0; i < 4; i++) metro_dots[i] = nullptr;
  metro_bpm_lbl = metro_slider = metro_start_lbl = nullptr;

  lv_obj_set_style_bg_color(apps_cont, lv_color_make(18,18,26), 0);

  // ── Layout constants ───────────────────────────────────────────────────────
  // Row1 y=4  h=30: slider (thin track) + BPM value + "BPM" label
  // Row2 y=40 h=34: [-1] [+1] [START] full-width buttons
  // Row3 y=82 h=20: beat dots (shorter)
  // Row4 y=110 h=26: time-sig tabs
  // Hint y=148
  //
  // Margins: 8px left/right. Button gaps: 4px.
  // -1: w=90  +1: w=90  START: w=116  (8+90+4+90+4+116+8=320)
  const int LM = 8;         // left margin
  const int BTN_H = 34;
  const int BTN_Y = 40;
  const int BTN_SM = 90;    // small button width
  const int BTN_GAP = 4;
  const int BTN_START = 320 - LM - BTN_SM - BTN_GAP - BTN_SM - BTN_GAP - LM;  // 116

  // ── Row 1: Slider + BPM number ─────────────────────────────────────────────
  // Slider track: x=20, y=12, w=174, h=12 (thin)
  //
  // SL_X is LM+12, NOT LM — the knob is drawn centred on the value position and
  // overhangs the track by (knob_size>>1) + pad_left = (SL_H/2=6) + 6 = 12 px.
  // At BPM_MIN the knob therefore reaches back to x=8, flush with the buttons
  // below. Moving the track to LM would clip the knob off the left edge.
  //
  // Touch: lv_slider's constructor sets ext_click_area = LV_DPX(8) = 7 px at the
  // default 130 DPI, and LV_OBJ_FLAG_ADV_HITTEST is not set, so the whole track
  // is grabbable over roughly x 13..201, y 5..31 — not just the knob.
  //
  // BPM number: right-aligned so its right edge stays put as 60->100 adds a
  //             third digit; only the left edge moves, next to the slider.
  // Unit "BPM": fixed x, montserrat_14
  const int SL_X=LM+12, SL_Y=12, SL_W=174, SL_H=12;
  const int BPM_X=190, BPM_W=64;        // right-aligned box, right edge at 254
  const int BPM_UNIT_X=BPM_X+BPM_W+6;   // 260

  metro_slider = lv_slider_create(apps_cont);
  lv_obj_set_pos(metro_slider, SL_X, SL_Y);
  lv_obj_set_size(metro_slider, SL_W, SL_H);
  lv_slider_set_range(metro_slider, METRO_BPM_MIN, METRO_BPM_MAX);
  lv_slider_set_value(metro_slider, metro_bpm, LV_ANIM_OFF);
  // Thin track
  lv_obj_set_style_bg_color(metro_slider, lv_color_make(50,50,65), LV_PART_MAIN);
  lv_obj_set_style_bg_opa(metro_slider, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_radius(metro_slider, 3, LV_PART_MAIN);
  lv_obj_set_style_border_width(metro_slider, 0, LV_PART_MAIN);
  lv_obj_set_style_height(metro_slider, SL_H, LV_PART_MAIN);
  // Indicator
  lv_obj_set_style_bg_color(metro_slider, lv_color_make(60,180,60), LV_PART_INDICATOR);
  lv_obj_set_style_bg_opa(metro_slider, LV_OPA_COVER, LV_PART_INDICATOR);
  lv_obj_set_style_radius(metro_slider, 3, LV_PART_INDICATOR);
  // Knob (keep larger for touch)
  lv_obj_set_style_bg_color(metro_slider, lv_color_make(80,220,80), LV_PART_KNOB);
  lv_obj_set_style_bg_opa(metro_slider, LV_OPA_COVER, LV_PART_KNOB);
  lv_obj_set_style_radius(metro_slider, 5, LV_PART_KNOB);
  lv_obj_set_style_pad_all(metro_slider, 6, LV_PART_KNOB);
  // Events — add longpress so slider area can exit too
  lv_obj_add_event_cb(metro_slider, metro_slider_cb, LV_EVENT_VALUE_CHANGED, nullptr);
  // lv_obj_add_event_cb(metro_slider, apps_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);

  // BPM value — montserrat_24, right-aligned in a fixed BPM_W box so the digits
  // grow leftwards. Left-aligned, "240" sits ~13px closer to the unit than "60"
  // does, so the gap visibly tightens as the tempo is scrubbed up.
  metro_bpm_lbl = lv_label_create(apps_cont);
  char bpmBuf[8]; snprintf(bpmBuf, sizeof(bpmBuf), "%d", metro_bpm);
  lv_label_set_text(metro_bpm_lbl, bpmBuf);
  lv_obj_set_style_text_font(metro_bpm_lbl, &lv_font_montserrat_24, 0);
  lv_obj_set_style_text_color(metro_bpm_lbl, lv_color_white(), 0);
  lv_obj_set_pos(metro_bpm_lbl, BPM_X, 6);
  lv_obj_set_width(metro_bpm_lbl, BPM_W);
  lv_obj_set_style_text_align(metro_bpm_lbl, LV_TEXT_ALIGN_RIGHT, 0);

  lv_obj_t *bpm_unit = lv_label_create(apps_cont);
  lv_label_set_text(bpm_unit, "BPM");
  lv_obj_set_style_text_font(bpm_unit, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(bpm_unit, lv_color_make(160,160,180), 0);
  lv_obj_set_pos(bpm_unit, BPM_UNIT_X, 12);  // right of BPM number

  // ── Row 2: Full-width buttons ─────────────────────────────────────────────
  int bx = LM;
  metro_btn(apps_cont, bx,        BTN_Y, BTN_SM,    BTN_H, "-1",   metro_minus_cb);
  metro_btn(apps_cont, bx+BTN_SM+BTN_GAP, BTN_Y, BTN_SM, BTN_H, "+1", metro_plus_cb);
  metro_start_lbl = metro_btn(apps_cont,
    bx + BTN_SM + BTN_GAP + BTN_SM + BTN_GAP, BTN_Y, BTN_START, BTN_H,
    metro_running ? "STOP" : "START", metro_start_cb);

  // ── Row 3: Beat dots (shorter: h=20) ─────────────────────────────────────
  const int DH=20, DW=56, D_GAP=8;
  int total_w = metro_beats * DW + (metro_beats - 1) * D_GAP;
  int dx = (320 - total_w) / 2;
  for (int i = 0; i < metro_beats; i++) {
    lv_obj_t *dot = lv_obj_create(apps_cont);
    lv_obj_set_pos(dot, dx, 82); lv_obj_set_size(dot, DW, DH);
    lv_obj_set_style_bg_color(dot, lv_color_make(35,35,45), 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(dot, 6, 0);
    lv_obj_set_style_border_width(dot, 0, 0);
    lv_obj_set_style_pad_all(dot, 0, 0);
    lv_obj_set_scrollable(dot, false);
    lv_obj_set_clickable(dot, false);
    metro_dots[i] = dot;
    dx += DW + D_GAP;
  }

  // ── Row 4: Time-sig tabs ──────────────────────────────────────────────────
  const int sigs[3] = {2, 3, 4};
  const int TW=56, T_GAP=6;
  int tx = (320 - (3*TW + 2*T_GAP)) / 2;
  for (int i = 0; i < 3; i++) {
    bool active = (sigs[i] == metro_beats);
    lv_obj_t *tab = lv_obj_create(apps_cont);
    lv_obj_set_pos(tab, tx, 110); lv_obj_set_size(tab, TW, 26);
    lv_obj_set_style_bg_color(tab,
      active ? lv_color_white() : lv_color_make(42,42,52), 0);
    lv_obj_set_style_bg_opa(tab, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(tab, lv_color_make(120,120,140), 0);
    lv_obj_set_style_border_width(tab, 1, 0);
    lv_obj_set_style_radius(tab, 5, 0);
    lv_obj_set_style_pad_all(tab, 0, 0);
    lv_obj_set_scrollable(tab, false);
    lv_obj_set_clickable(tab, true);
    lv_obj_add_event_cb(tab, metro_sig_cb, LV_EVENT_CLICKED, (void*)(intptr_t)sigs[i]);
    lv_obj_add_event_cb(tab, apps_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
    char stxt[6]; snprintf(stxt, sizeof(stxt), "%d/4", sigs[i]);
    lv_obj_t *slbl = lv_label_create(tab);
    lv_label_set_text(slbl, stxt);
    lv_obj_set_style_text_font(slbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(slbl,
      active ? lv_color_make(20,20,20) : lv_color_white(), 0);
    lv_obj_align(slbl, LV_ALIGN_CENTER, 0, 0);
    tx += TW + T_GAP;
  }

  // Hint
  lv_obj_t *hint = lv_label_create(apps_cont);
  lv_label_set_text(hint, "hold to exit");
  lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(70,70,95), 0);
  lv_obj_set_style_text_opa(hint, LV_OPA_60, 0);
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -4);
}

static void app_screen_metronome()
{
  app_subphase = 1;
  BOARD_SPEAKER_HOLD(true);   // amp warm before START: the first beat is on time
  metro_build_ui();
}

// ══════════════════════════════════════════════════════════════════════════════
//  TENNIS LETTERS  (apps_idx == 4)
//
//  A Breakout-style ASCII tennis game. The ball is a letter (a→z cycling).
//  The paddle (___) is moved left/right by tilting the device on the Y axis,
//  one step at a time (no jumps). Ball bounces off all 3 walls. Losing the
//  ball ends the game.
//
//  Screen layout (320×172, dejavu_mono_14 ≈ 8px wide × 16px tall):
//    Game field: 40 cols × 9 rows of characters
//    Status bar: "Score: X   High Score: Y" below the field
//
//  Scoring: each catch = +1. Win = catch all 26 letters at least once
//           (i.e. score reaches 26 for 1st alphabet). Completing a full
//           alphabet plays the win tune; losing plays the fail tune.
//
//  Ball moves via lv_timer (slow fixed speed). Paddle via gyro timer (400ms).
//  Buzzer beep on every bounce (wall or paddle).
//
//  Two modes, picked on the game mode carousel (see "GAME MODE CAROUSEL"):
//    Easy — the ball always bounces at the same diagonal, wherever it lands.
//    Hard — where the ball lands on the paddle sets its sideways speed
//           (-2..2 columns per step, never straight up), and a paddle that is
//           moving when it catches adds spin. See tl_deflect().
//  Each mode keeps its own high score (cfg.tennis_high_score / _hard_).
// ══════════════════════════════════════════════════════════════════════════════

#define TL_COLS        40     // character columns
#define TL_ROWS         9     // character rows (ball area, no status bar)
#define TL_GYRO_THRESH 0.25f   // same threshold as brightness tilt

// Tennis modes, offered by the mode carousel (tl_mode)
#define GM_MODE_EASY   0
#define GM_MODE_HARD   1

// Field origin is the shared FIELD_X / FIELD_Y (see Shared game services).
// Field height: TL_ROWS * 16 = 144px. Status bar: ~16px. Total: ~160px (fits 172).

static int   tl_ball_x      = 0;   // ball column (0-based)
static int   tl_ball_y      = 0;   // ball row    (0-based)
static int   tl_ball_dx     = 1;   // ball horizontal direction  +1 / -1
static int   tl_ball_dy     = 1;   // ball vertical direction    +1 / -1
static int   tl_paddle_x    = 0;   // paddle left edge column
static int   tl_score       = 0;   // letters caught this game
static int   tl_alphabets   = 0;   // complete alphabets (score / 26)
static int   tl_letter_idx  = 0;   // 0='a' .. 25='z'
static bool  tl_running     = false;
static bool  tl_paused      = false;
static bool  tl_beat_high   = false; // did we beat high score this game?
static int   tl_mode        = GM_MODE_EASY;  // highlighted on the mode carousel, then played
static int   tl_paddle_mv   = 0;     // paddle's last step: -1 left, 0 idle, +1 right (Hard-mode spin)

static lv_timer_t *tl_ball_timer  = nullptr;
static lv_timer_t *tl_gyro_timer  = nullptr;
static lv_obj_t   *tl_field_lbl   = nullptr;   // main ASCII art label
static lv_obj_t   *tl_score_lbl   = nullptr;   // score bar — left
static lv_obj_t   *tl_hi_lbl      = nullptr;   // score bar — right
static lv_obj_t   *tl_pause_pop   = nullptr;

// Best score of the mode being played
static int &tl_high()
{
  return tl_mode == GM_MODE_HARD ? cfg.tennis_hard_high_score : cfg.tennis_high_score;
}

// ── Render the game field into a char buffer and update the label ─────────────
static void tl_render()
{
  if (!tl_field_lbl || !tl_score_lbl || !tl_hi_lbl) return;

  // Build a TL_ROWS × TL_COLS character grid
  // Each row is TL_COLS chars + '\n', last row no newline + '\0'
  // Total: TL_ROWS * (TL_COLS + 1) + 1
  static char grid[(TL_ROWS) * (TL_COLS + 1) + 2];
  int pos = 0;

  // Top border
  // (We draw the border using the field label — left/right walls are
  //  represented by '|' at col 0 and col TL_COLS-1; top is row 0.)
  // Actually we draw the border as part of the rows:
  //   row 0     : top wall  "----------------------------------------"
  //   rows 1..TL_ROWS-2 : play area with left '|' and right '|'
  //   row TL_ROWS-1 : paddle row (bottom)

  for (int row = 0; row < TL_ROWS; row++) {
    for (int col = 0; col < TL_COLS; col++) {
      char ch = ' ';

      if (row == 0) {
        // Top wall
        ch = '-';
      } else if (row == TL_ROWS - 1) {
        // Paddle row — ball takes priority over paddle so it's visible on miss
        if (col == tl_ball_x && tl_ball_y == TL_ROWS - 1) {
          ch = (char)('a' + tl_letter_idx);
        } else {
          int rel = col - tl_paddle_x;
          if (rel >= 0 && rel < cfg.tennis_paddle_size) ch = '=';
        }
      } else {
        // Play area with side walls
        if (col == 0 || col == TL_COLS - 1) {
          ch = '|';
        } else if (col == tl_ball_x && row == tl_ball_y) {
          ch = (char)('a' + tl_letter_idx);
        }
      }
      grid[pos++] = ch;
    }
    if (row < TL_ROWS - 1) grid[pos++] = '\n';
  }
  grid[pos] = '\0';
  lv_label_set_text(tl_field_lbl, grid);

  // Status bar — two independent labels so digits never shift alignment
  lv_label_set_text_fmt(tl_score_lbl, "Score: %d", tl_score);
  lv_label_set_text_fmt(tl_hi_lbl,    "High Score: %d", tl_high());
}

// ── Beep helper (non-blocking, direct PWM) ───────────────────────────────────
static void tl_beep()
{
  if (!cfg.menu_sounds) return;
  BOARD_BUZZER_FREQ(800);
  BOARD_BUZZER_WRITE(80);
  // We schedule a 40ms off via a one-shot LVGL timer to avoid blocking
  lv_timer_t *off = lv_timer_create([](lv_timer_t *t){
    BOARD_BUZZER_WRITE(0);
    BOARD_BUZZER_FREQ(2000);
    lv_timer_delete(t);
  }, 40, nullptr);
  lv_timer_set_repeat_count(off, 1);
}

// Tennis and the math gateway both play tunes through the shared async player
// (tune_play_success / tune_play_failure, see Shared game services).

static int tl_ball_speed_current_ms   = 0;
static int tl_paddle_speed_current_ms = 0;

// ── Stop all Tennis timers ────────────────────────────────────────────────────
static void tl_stop_timers()
{
  if (tl_ball_timer)  { lv_timer_delete(tl_ball_timer);  tl_ball_timer  = nullptr; }
  if (tl_gyro_timer)  { lv_timer_delete(tl_gyro_timer);  tl_gyro_timer  = nullptr; }
}

// ── Show game-over / score popup ─────────────────────────────────────────────
// tap = restart, long-press = exit
static void tl_popup_longpress_cb(lv_event_t *e);
static void tl_popup_tap_cb(lv_event_t *e);

// ── Pause popup ────────────────────────────────────────────────────────────────
// tap = resume,  long-press = back to carousel
static void tl_field_tap_cb(lv_event_t *e);
static void tl_pause_tap_cb(lv_event_t *e);
static void tl_pause_longpress_cb(lv_event_t *e);
static void tl_show_pause_popup();
static void tl_resume_game();
// tl_resume_game() (defined below, before these callbacks) needs to see them:
static void tl_ball_tick_cb(lv_timer_t *t);
static void tl_gyro_tick_cb(lv_timer_t *t);

static void tl_show_popup(bool new_high)
{
  if (!apps_cont) return;

  tl_alphabets = tl_score / 26;

  lv_obj_t *pop = lv_obj_create(apps_cont);
  lv_obj_set_size(pop, 240, 110);
  lv_obj_align(pop, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(pop, lv_color_make(10, 14, 34), 0);
  lv_obj_set_style_bg_opa(pop, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(pop, lv_color_make(60, 120, 220), 0);
  lv_obj_set_style_border_width(pop, 2, 0);
  lv_obj_set_style_radius(pop, 8, 0);
  lv_obj_set_style_pad_all(pop, 0, 0);
  lv_obj_set_scrollable(pop, false);
  lv_obj_add_event_cb(pop, tl_popup_tap_cb,       LV_EVENT_CLICKED,       nullptr);
  lv_obj_add_event_cb(pop, tl_popup_longpress_cb, LV_EVENT_LONG_PRESSED,  nullptr);

  if (new_high) {
    lv_obj_t *title = lv_label_create(pop);
    lv_label_set_text(title, "New High Score!");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(title, lv_color_make(255, 220, 60), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 8);
  } else {
    lv_obj_t *title = lv_label_create(pop);
    lv_label_set_text(title, "Score:");
    lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(title, lv_color_make(200, 200, 220), 0);
    lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 8);
  }

  lv_obj_t *letters_lbl = lv_label_create(pop);
  char buf[32];
  snprintf(buf, sizeof(buf), "%d letters", tl_score);
  lv_label_set_text(letters_lbl, buf);
  lv_obj_set_style_text_font(letters_lbl, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(letters_lbl, lv_color_white(), 0);
  lv_obj_align(letters_lbl, LV_ALIGN_CENTER, 0, -8);

  lv_obj_t *alpha_lbl = lv_label_create(pop);
  snprintf(buf, sizeof(buf), "%d alphabets", tl_alphabets);
  lv_label_set_text(alpha_lbl, buf);
  lv_obj_set_style_text_font(alpha_lbl, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(alpha_lbl, lv_color_make(160, 200, 255), 0);
  lv_obj_align(alpha_lbl, LV_ALIGN_CENTER, 0, 16);

  lv_obj_t *hint = lv_label_create(pop);
  lv_label_set_text(hint, "tap: play again  hold: exit");
  lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(80, 80, 120), 0);
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -6);
}

// Forward declaration
static void tl_game_start();

static void tl_popup_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  tl_game_start();
}

static void tl_popup_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  lv_indev_wait_release(lv_indev_active());
  tl_running = false;
  tl_stop_timers();
  app_subphase = 0;
  apps_game_exit();             // Waldo / Quick Settings / the games menu
}

// ── Pause: tapping the field, or the joystick button, during active play ─────
static void tl_pause_game()
{
  if (!tl_running || tl_paused) return;   // no-op once paused or after game-over

  tl_paused = true;
  tl_stop_timers();   // halts ball movement and paddle (gyro) ticking
  tl_show_pause_popup();
}

static void tl_field_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  tl_pause_game();
}

// Same footprint/style as the game-over popup, just a neutral "Paused" message.
static void tl_show_pause_popup()
{
  if (!apps_cont) return;

  lv_obj_t *pop = lv_obj_create(apps_cont);
  tl_pause_pop = pop;
  lv_obj_set_size(pop, 240, 110);
  lv_obj_align(pop, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(pop, lv_color_make(10, 14, 34), 0);
  lv_obj_set_style_bg_opa(pop, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(pop, lv_color_make(120, 160, 220), 0);
  lv_obj_set_style_border_width(pop, 2, 0);
  lv_obj_set_style_radius(pop, 8, 0);
  lv_obj_set_style_pad_all(pop, 0, 0);
  lv_obj_set_scrollable(pop, false);
  lv_obj_add_event_cb(pop, tl_pause_tap_cb,       LV_EVENT_CLICKED,      nullptr);
  lv_obj_add_event_cb(pop, tl_pause_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);

  // Title
  lv_obj_t *title = lv_label_create(pop);
  lv_label_set_text(title, "Paused");
  lv_obj_set_style_text_color(title, lv_color_make(160, 200, 255), 0);
  lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 8);

  // Score line
  lv_obj_t *score_lbl = lv_label_create(pop);
  char buf[32];
  snprintf(buf, sizeof(buf), "Score: %d", tl_score);
  lv_label_set_text(score_lbl, buf);
  lv_obj_set_style_text_font(score_lbl, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(score_lbl, lv_color_white(), 0);
  lv_obj_align(score_lbl, LV_ALIGN_CENTER, 0, 4);

  // Hint
  lv_obj_t *hint = lv_label_create(pop);
  lv_label_set_text(hint, "tap: continue  hold: exit");
  lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(80, 80, 120), 0);
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -6);
}

static void tl_pause_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  tl_resume_game();
}

static void tl_pause_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  lv_indev_wait_release(lv_indev_active());
  tl_running   = false;
  tl_paused    = false;
  tl_pause_pop = nullptr;   // apps_carousel_build() / apps_close() clean apps_cont
  tl_stop_timers();
  app_subphase = 0;
  apps_game_exit();             // Waldo / Quick Settings / the games menu
}

// ── Resume: tear down the pause popup and restart timers where they left off ──
static void tl_resume_game()
{
  if (!tl_running || !tl_paused) return;

  if (tl_pause_pop) { lv_obj_delete(tl_pause_pop); tl_pause_pop = nullptr; }
  tl_paused = false;

  tl_ball_timer = lv_timer_create(tl_ball_tick_cb, tl_ball_speed_current_ms, nullptr);
  if (game_steering_ready())
    tl_gyro_timer = lv_timer_create(tl_gyro_tick_cb, tl_paddle_speed_current_ms, nullptr);
}

// ── Ball step timer ───────────────────────────────────────────────────────────
// Hard mode: sideways speed (-2..2, never 0) from where the ball lands on the
// paddle (x = landing column), plus paddle spin. Left of centre sends it left,
// right of centre sends it right, the edges are steepest. A centre catch keeps
// the ball's current direction. A paddle that is moving at the catch adds spin:
// with the ball it speeds it up, against the ball it flicks it back.
static int tl_deflect(int x)
{
  const int   size = cfg.tennis_paddle_size;
  const float c    = (size - 1) / 2.0f;
  const int   sp   = tl_paddle_mv;
  const int   cur  = (tl_ball_dx < 0) ? -1 : 1;

  if (c == 0.0f) return sp ? sp * (sp == cur ? 2 : 1) : cur;
  const float o = ((float)x - (float)tl_paddle_x - c) / c;
  const float m = fabsf(o);
  if (m < 0.25f) return sp ? sp * (sp == cur ? 2 : 1) : cur;

  const int side = (o < 0.0f) ? -1 : 1;
  int d = side * (m < 0.7f ? 1 : 2) + sp;
  if (d >  2) d =  2;
  if (d < -2) d = -2;
  return d ? d : side;
}

static void tl_ball_tick_cb(lv_timer_t * /*t*/)
{
  if (!tl_running || !apps_cont) return;

  // Compute next position
  int nx = tl_ball_x + tl_ball_dx;
  int ny = tl_ball_y + tl_ball_dy;

  // Play area columns: 1 .. TL_COLS-2 (0 and TL_COLS-1 are walls)
  // Play area rows:    1 .. TL_ROWS-2 (0=top wall, TL_ROWS-1=paddle row)

  bool bounced = false;

  // Left/right wall bounce: reflect about the first / last playable column
  // (identical to flipping dx for the Easy 1-column step, and it keeps the
  // Hard 2-column step inside the field).
  if (nx < 1) {
    nx = 2 - nx;
    tl_ball_dx = -tl_ball_dx;
    bounced = true;
  } else if (nx > TL_COLS - 2) {
    nx = 2 * (TL_COLS - 2) - nx;
    tl_ball_dx = -tl_ball_dx;
    bounced = true;
  }

  // Top wall bounce
  if (ny <= 0) {
    tl_ball_dy = -tl_ball_dy;

      if (cfg.tennis_ball_speed_change_ms > 0) {
        tl_ball_speed_current_ms = max(cfg.tennis_ball_speed_min_ms,
          tl_ball_speed_current_ms - cfg.tennis_ball_speed_change_ms);
        if (tl_ball_timer) lv_timer_set_period(tl_ball_timer, tl_ball_speed_current_ms);
      }

      if (cfg.tennis_paddle_speed_change_ms > 0) {
        tl_paddle_speed_current_ms = max(cfg.tennis_paddle_speed_min_ms,
          tl_paddle_speed_current_ms - cfg.tennis_paddle_speed_change_ms);
        if (tl_gyro_timer) lv_timer_set_period(tl_gyro_timer, tl_paddle_speed_current_ms);
      }
    ny = tl_ball_y + tl_ball_dy;
    bounced = true;
  }

  // Paddle row
  if (ny >= TL_ROWS - 1) {
    // Check if paddle is under the ball
    if (nx >= tl_paddle_x && nx < tl_paddle_x + cfg.tennis_paddle_size) {
      // Caught!
      tl_ball_dy = -tl_ball_dy;
      ny = tl_ball_y + tl_ball_dy;
      bounced = true;
      tl_score++;
      if (tl_mode == GM_MODE_HARD) {
        // New heading from where it landed (and the paddle's spin), applied to
        // this very step so the ball leaves the paddle the way it was sent.
        tl_ball_dx = tl_deflect(nx);
        nx = tl_ball_x + tl_ball_dx;
        if (nx < 1)                  { nx = 2 - nx;                 tl_ball_dx = -tl_ball_dx; }
        else if (nx > TL_COLS - 2)   { nx = 2 * (TL_COLS - 2) - nx; tl_ball_dx = -tl_ball_dx; }
      }
      bool completed_alphabet = (tl_score > 0 && tl_score % 26 == 0);
      bool just_beat_high     = (!tl_beat_high && tl_score > tl_high() && tl_high() > 0);
      // also beat if high was 0 and we scored at least 1
      if (!tl_beat_high && tl_high() == 0 && tl_score > 0) just_beat_high = true;
      // (high_score==0 means never played; beating 0 isn't celebrated unless we finish an alphabet)
      if (!tl_beat_high && tl_score > tl_high() && tl_score >= 26) just_beat_high = true;
      // Simpler: beat high score if score strictly exceeds stored best
      just_beat_high = (!tl_beat_high && tl_score > tl_high());
      if (just_beat_high) {
        tl_beat_high = true;
        tl_high() = tl_score;
        save_config();
        tune_play_success();    // winning tune for new high score
      } else if (completed_alphabet) {
        tune_play_success();    // winning tune for completing alphabet
      }
      // Advance letter
      tl_letter_idx = (tl_letter_idx + 1) % 26;

      // Update status bar score immediately
      if (tl_score_lbl)
        lv_label_set_text_fmt(tl_score_lbl, "Score: %d", tl_score);
    } else {
      // Missed — move ball to paddle row and render it there so the player
      // can see exactly where it landed, then wait one short moment before
      // playing the tune and showing the popup (giving LVGL time to paint).
      tl_ball_x = nx;
      tl_ball_y = ny;   // ny == TL_ROWS - 1  (paddle row)
      tl_running = false;
      tl_stop_timers();
      BOARD_BUZZER_WRITE(0);
      tl_render();  // paint ball on paddle row

      // Save high score if beaten
      if (tl_score > tl_high()) {
        tl_high() = tl_score;
        save_config();
      }

      // Defer tune + popup by 500ms so the rendered frame is actually visible
      static bool s_end_new_high;
      s_end_new_high = tl_beat_high;
      lv_timer_t *end_timer = lv_timer_create([](lv_timer_t *t) {
        lv_timer_delete(t);
        int alphabets = tl_score / 26;
        if (s_end_new_high || alphabets >= 1) {
          tune_play_success();
        } else {
          tune_play_failure();
        }
        tl_show_popup(s_end_new_high);
      }, 500, nullptr);
      lv_timer_set_repeat_count(end_timer, 1);

      return;
    }
  }

  if (bounced) tl_beep();

  tl_ball_x = nx;
  tl_ball_y = ny;
  tl_render();
}

// ── Paddle timer ──────────────────────────────────────────────────────────────
// Tilt: same axis and threshold as brightness control: accelY > 0.5 = tilt
// right, accelY < -0.5 = tilt left. One step per poll (no jumps).
//
// Joystick: the stick stands in for the tilt. In direction mode it steps the
// paddle exactly as a tilt does, so the feel and the configured paddle speed
// are unchanged; in position mode the paddle instead tracks the deflection and
// holds there. Either way this timer still ticks at tennis_paddle_speed_ms.
static void tl_gyro_tick_cb(lv_timer_t * /*t*/)
{
  if (!tl_running || !apps_cont) return;

  // Legal travel, shared by both control schemes and by both input devices.
  const int lo = 1;
  const int hi = TL_COLS - 1 - cfg.tennis_paddle_size;

  int step = 0;                     // -1 = one cell left, +1 = one cell right

#if BOARD_HAS_JOYSTICK
  if (joy_active()) {
    if (cfg.joy_paddle_mode == JPM_POSITION) {
      const int old_x = tl_paddle_x;
      tl_paddle_x  = joy_paddle_target(lo, hi);
      tl_paddle_mv = (tl_paddle_x > old_x) - (tl_paddle_x < old_x);
      tl_render();
      return;
    }
    // Direction mode: any deflection past the dead zone is already the sign.
    const float jx = joy_x();
    if      (jx > 0.0f) step = +1;
    else if (jx < 0.0f) step = -1;
  } else
#endif
  {
    if (!imuReady) return;
    imu.update();
    imu.getAccel(&accelData); BOARD_IMU_REMAP(accelData);

    const float y = accelData.accelY;
    if      (y >  TL_GYRO_THRESH) step = -1;   // tilt right → paddle moves left
    else if (y < -TL_GYRO_THRESH) step = +1;   // tilt left  → paddle moves right
  }

  tl_paddle_mv = step;              // Hard mode reads this as spin at the catch
  if      (step < 0 && tl_paddle_x > lo) tl_paddle_x--;
  else if (step > 0 && tl_paddle_x < hi) tl_paddle_x++;

  tl_render();
}

// ── Start / restart the Tennis game ──────────────────────────────────────────
static void tl_game_start()
{
  tl_stop_timers();
  tl_running     = false;

  // Initial state
  tl_ball_x     = TL_COLS / 2;
  tl_ball_y     = TL_ROWS / 2;
  tl_ball_dx    = (random(2) ? 1 : -1);
  tl_ball_dy    = 1;
  tl_paddle_x   = (TL_COLS - cfg.tennis_paddle_size) / 2;
  tl_score      = 0;
  tl_alphabets  = 0;
  tl_letter_idx = 0;
  tl_beat_high  = false;
  tl_paddle_mv  = 0;

  // Build game screen
  lv_obj_clean(apps_cont);
  app_subphase = 1;

  // Field label — uses dejavu_mono_14 (8px wide × 16px tall char cell)
  // 40 cols × 8px = 320px width  (exactly fills screen)
  // 9 rows × 16px = 144px height
  tl_field_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(tl_field_lbl, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(tl_field_lbl, lv_color_white(), 0);
  lv_obj_set_style_text_align(tl_field_lbl, LV_TEXT_ALIGN_LEFT, 0);
  lv_label_set_long_mode(tl_field_lbl, LV_LABEL_LONG_MODE_CLIP);
  lv_obj_set_pos(tl_field_lbl, FIELD_X, FIELD_Y);
  lv_obj_set_size(tl_field_lbl, 320, TL_ROWS * 16 + 4);

  // Status bar — two labels, left and right anchored, one line below the field
  int status_y = FIELD_Y + TL_ROWS * 16 + 4;

  tl_score_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(tl_score_lbl, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(tl_score_lbl, lv_color_make(180, 180, 100), 0);
  lv_obj_set_style_text_align(tl_score_lbl, LV_TEXT_ALIGN_LEFT, 0);
  lv_obj_set_pos(tl_score_lbl, FIELD_X + 2, status_y);
  lv_obj_set_size(tl_score_lbl, 160, 16);

  tl_hi_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(tl_hi_lbl, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(tl_hi_lbl, lv_color_make(180, 180, 100), 0);
  lv_obj_set_style_text_align(tl_hi_lbl, LV_TEXT_ALIGN_RIGHT, 0);
  lv_obj_set_pos(tl_hi_lbl, 160, status_y);
  lv_obj_set_size(tl_hi_lbl, 158, 16);

  tl_render();

  // Transparent full-screen tap zone — tap pauses the game; long-press exits
  // (added last so it sits on top, above the field/status labels)
  app_tapzone(apps_cont, tl_field_tap_cb);

  tl_running = true;
  tl_paused  = false;
  tl_ball_speed_current_ms = cfg.tennis_ball_speed_ms;
  tl_paddle_speed_current_ms = cfg.tennis_paddle_speed_ms;

  tl_ball_timer = lv_timer_create(tl_ball_tick_cb, tl_ball_speed_current_ms, nullptr);
  if (game_steering_ready())
    tl_gyro_timer = lv_timer_create(tl_gyro_tick_cb, tl_paddle_speed_current_ms, nullptr);
}

// ── Tennis stop (called from apps_close) ─────────────────────────────────────
static void tl_stop()
{
  tl_running = false;
  tl_stop_timers();
  tune_stop();   // cancel any tune still playing and silence the buzzer
  tl_field_lbl  = nullptr;
  tl_score_lbl  = nullptr;
  tl_hi_lbl     = nullptr;
  tl_paused     = false;
  tl_pause_pop  = nullptr;
}

// ══════════════════════════════════════════════════════════════════════════════
//  END TENNIS LETTERS
// ══════════════════════════════════════════════════════════════════════════════

// Game modes offered by the mode carousel (see "GAME MODE CAROUSEL" below),
// shared by Letters Rain and Snake Letters.
#define GM_MODE_ALPHA  0
#define GM_MODE_WORDS  1
#define GM_MODE_COUNT  2

// ══════════════════════════════════════════════════════════════════════════════
//  LETTERS RAIN  (apps_idx == 5)
//
//  Letters fall in fixed columns. The player uses the gyro paddle to catch
//  the target letter displayed in the status bar. Wrong letters shrink
//  the paddle (−1). + enlarges, − shrinks, * restores default paddle size.
//  Missing the target letter ends the game.
//
//  Two modes, picked on the mode carousel before play:
//    Alphabet — the target runs A→Z; catching all 26 wins. Score is letters
//               caught, saved as cfg.lr_last_score.
//    Words    — the status bar shows a whole word from cfg.lr_words and the
//               target is its next letter, caught in order: caught letters
//               white, the target cyan, the rest grey. Each finished word
//               plays the success tune, scores one, and the next word loads;
//               the list loops forever, so the only ending is a missed
//               target. Best is cfg.lr_words_high_score, in words.
//  Decoys, modifiers, speed ramp and the paddle are identical in both.
//
//  Screen layout identical to Tennis Letters:
//    Game field: 40 cols × 9 rows (dejavu_mono_14, 8×16px per cell)
//    Status bar: "Score: X   Z   Last: Y" below the field ("Best: Y" in Words)
//
//  Entity types that fall:
//    'a'-'z'  : letters (lowercase)
//    '+'      : paddle size +1 (clamped at LR_PADDLE_MAX)
//    '-'      : paddle size -1 (clamped at LR_PADDLE_MIN)
//    '*'      : restore paddle to cfg.lr_paddle_size (rare, ~1 per 20)
//
//  Spawn rules:
//    · Letter wave:   target enters on row 1; its decoys start on rows
//                     1..LR_SCATTER_ROWS so a wave is scattered, not one line
//    · Letter rain:   an extra decoy drops every LR_RAIN_EVERY fall-ticks,
//                     and decoys are NOT cleared when the target is caught
//    · Modifier wave: +, -, (and occasionally *) enter on row 1, spawned
//                     3–5 fall-ticks AFTER the letter wave (random delay)
//    · Target column stays within 5–15 cols of the previous target
//    · No duplicate letters within one wave
//    · '*' appears in the modifier wave approx every 20 waves
// ══════════════════════════════════════════════════════════════════════════════

// ── Constants ─────────────────────────────────────────────────────────────────
#define LR_COLS          40      // same grid as Tennis Letters
#define LR_ROWS           9      // 8 fall rows + 1 paddle row
#define LR_GYRO_THRESH   0.25f
#define LR_PADDLE_MIN     3
#define LR_PADDLE_MAX    10
#define LR_MAX_ENTITIES  12      // array headroom: wave (max_entities is 3 or 5 from config) + modifiers + rain
#define LR_RAIN_EVERY     3      // trickle one decoy letter every N fall ticks (0 = rain off)
#define LR_SCATTER_ROWS   4      // wave decoys start on a random row in 1..LR_SCATTER_ROWS

// ── Entity arrays (parallel, index 0..LR_MAX_ENTITIES-1) ─────────────────────
// Using flat int/char/bool arrays instead of a struct to avoid Arduino IDE
// auto-prototype issues (same technique used elsewhere in this file).
static int   lr_ent_col   [LR_MAX_ENTITIES];  // column (1..LR_COLS-2)
static int   lr_ent_row   [LR_MAX_ENTITIES];  // row (0 = just entered, LR_ROWS-1 = paddle)
static char  lr_ent_ch    [LR_MAX_ENTITIES];  // character being displayed
static bool  lr_ent_active[LR_MAX_ENTITIES];  // slot in use?

// ── Game state ────────────────────────────────────────────────────────────────
static int   lr_paddle_x          = 0;   // left edge column of paddle
static int   lr_paddle_cur_size   = 0;   // current paddle width
static int   lr_score             = 0;   // letters caught (0–26)
static int   lr_target_idx        = 0;   // Alphabet: 0='a'..25='z'; Words: index into lr_word
static int   lr_mode              = GM_MODE_ALPHA;  // highlighted on the mode carousel, then played
static int   lr_word_idx          = 0;   // Words: words loaded so far; % lr_word_count picks one
static const char *lr_word        = "";  // Words: the word being caught
static bool  lr_beat_best         = false; // Words: this run beat cfg.lr_words_high_score
static int   lr_prev_best         = 0;   // Words: the best before this run, for the popup
static bool  lr_running           = false;
static bool  lr_paused            = false;
static bool  lr_won               = false; // true after catching Z — lr_render shows ✓
static bool  lr_target_on_screen  = false; // target letter currently active

// Wave model:
//   Letters (including target + decoys) always occupy row 1 together.
//   Modifiers (+/-/*) ride a separate row that enters 3–5 rows BEHIND the letters.
//   lr_mod_delay_ticks counts down fall ticks before spawning the modifier row.
static int   lr_mod_delay_ticks   = 0;   // ticks remaining before modifier row spawns
static int   lr_rain_ticks        = 0;   // fall ticks since the last rain decoy
static int   lr_last_target_col   = -1;  // column of most recently spawned target letter
static int   lr_since_star        = 0;   // non-star waves since last '*'

static lv_timer_t *lr_fall_timer  = nullptr;
static lv_timer_t *lr_gyro_timer  = nullptr;
static lv_obj_t   *lr_field_lbl   = nullptr;  // main ASCII art label
static lv_obj_t   *lr_score_lbl   = nullptr;  // status bar left  "Score: X"
static lv_obj_t   *lr_target_lbl  = nullptr;  // status bar centre target letter / ✓
static lv_obj_t   *lr_last_lbl    = nullptr;  // status bar right "Last: Y"
static lv_obj_t   *lr_pause_pop   = nullptr;

static int   lr_fall_speed_ms     = 0;   // current fall timer period
static int   lr_paddle_speed_ms   = 0;   // current gyro timer period

// ── Forward declarations (popup callbacks reference lr_game_start / lr_stop) ──
static void lr_show_popup(bool won);
static void lr_popup_tap_cb(lv_event_t *e);
static void lr_popup_longpress_cb(lv_event_t *e);

// ── Pause popup ────────────────────────────────────────────────────────────────
// tap = resume,  long-press = back to carousel
static void lr_field_tap_cb(lv_event_t *e);
static void lr_pause_tap_cb(lv_event_t *e);
static void lr_pause_longpress_cb(lv_event_t *e);
static void lr_show_pause_popup();
static void lr_resume_game();

// ── Stop all Letters Rain timers ─────────────────────────────────────────────
static void lr_stop_timers()
{
  if (lr_fall_timer) { lv_timer_delete(lr_fall_timer); lr_fall_timer = nullptr; }
  if (lr_gyro_timer) { lv_timer_delete(lr_gyro_timer); lr_gyro_timer = nullptr; }
}

// ── Target letter ─────────────────────────────────────────────────────────────
// The one character the whole game keys off: what spawns as the target, what
// counts as a catch, and what the decoys must not be.
static char lr_target_ch()
{
  return lr_mode == GM_MODE_WORDS ? lr_word[lr_target_idx]
                                  : (char)('a' + lr_target_idx);
}

static void lr_load_word()
{
  lr_word       = cfg.lr_words[lr_word_idx % cfg.lr_word_count];
  lr_target_idx = 0;
}

// ── Status bar centre ─────────────────────────────────────────────────────────
// Alphabet: the target as a capital. Words: the whole word in one recoloured
// label — caught letters white, the target cyan, the rest grey — built from
// LVGL's inline "#rrggbb text#" spans. Words hold only a-z, so none can contain
// the '#' that would end a span early.
static void lr_render_target()
{
  if (!lr_target_lbl) return;
  if (lr_won) {
    lv_label_set_text(lr_target_lbl, "OK!");
    return;
  }
  if (lr_mode == GM_MODE_WORDS) {
    char buf[WORD_LEN + 32];
    const int i = lr_target_idx;
    int n = 0;
    if (i > 0)
      n += snprintf(buf + n, sizeof(buf) - n, "#ffffff %.*s#", i, lr_word);
    n += snprintf(buf + n, sizeof(buf) - n, "#64dcff %c#", lr_word[i]);
    if (lr_word[i + 1])
      snprintf(buf + n, sizeof(buf) - n, "#5a5a6e %s#", lr_word + i + 1);
    lv_label_set_text(lr_target_lbl, buf);
  } else {
    char tbuf[2] = { (char)('A' + lr_target_idx), '\0' };
    lv_label_set_text(lr_target_lbl, tbuf);
  }
}

// ── Render the game field ─────────────────────────────────────────────────────
static void lr_render()
{
  if (!lr_field_lbl || !lr_score_lbl || !lr_target_lbl || !lr_last_lbl) return;

  // Build LR_ROWS × LR_COLS character grid (same layout as Tennis Letters)
  static char grid[(LR_ROWS) * (LR_COLS + 1) + 2];
  int pos = 0;

  for (int row = 0; row < LR_ROWS; row++) {
    for (int col = 0; col < LR_COLS; col++) {
      char ch = ' ';

      if (row == 0) {
        // Top wall
        ch = '-';
      } else if (row == LR_ROWS - 1) {
        // Paddle row
        int rel = col - lr_paddle_x;
        if (rel >= 0 && rel < lr_paddle_cur_size) ch = '=';
      } else {
        // Play area: side walls + active entities
        if (col == 0 || col == LR_COLS - 1) {
          ch = '|';
        } else {
          for (int i = 0; i < LR_MAX_ENTITIES; i++) {
            if (lr_ent_active[i] && lr_ent_col[i] == col && lr_ent_row[i] == row) {
              ch = lr_ent_ch[i];
              break;
            }
          }
        }
      }
      grid[pos++] = ch;
    }
    if (row < LR_ROWS - 1) grid[pos++] = '\n';
  }
  grid[pos] = '\0';
  lv_label_set_text(lr_field_lbl, grid);

  // Status bar
  lv_label_set_text_fmt(lr_score_lbl, "Score: %d", lr_score);
  if (lr_mode == GM_MODE_WORDS)
    lv_label_set_text_fmt(lr_last_lbl, "Best: %d", cfg.lr_words_high_score);
  else
    lv_label_set_text_fmt(lr_last_lbl, "Last: %d", cfg.lr_last_score);
  lr_render_target();
}

// ── Spawn helpers ─────────────────────────────────────────────────────────────

// Find a free entity slot, or -1.
static int lr_free_slot()
{
  for (int i = 0; i < LR_MAX_ENTITIES; i++)
    if (!lr_ent_active[i]) return i;
  return -1;
}

// Pick a column that is (a) not already used by an active entity and
// (b) within [near-range, near+range] cols of `near_col` if near_col >= 0,
// otherwise anywhere in the field.  Returns -1 if no column is available.
static int lr_pick_col(bool col_used[LR_COLS], int near_col, int range_lo, int range_hi)
{
  int cand[LR_COLS];
  int ncand = 0;

  for (int c = 1; c < LR_COLS - 1; c++) {
    if (col_used[c]) continue;
    if (near_col >= 0) {
      int dist = abs(c - near_col);
      if (dist < range_lo || dist > range_hi) continue;
    }
    cand[ncand++] = c;
  }

  // If proximity constraint produced nothing, fall back to any free column
  if (ncand == 0 && near_col >= 0) {
    for (int c = 1; c < LR_COLS - 1; c++) {
      if (!col_used[c]) cand[ncand++] = c;
    }
  }

  if (ncand == 0) return -1;
  return cand[random(ncand)];
}

// Spawn the letter wave at row 1:
//   - target letter (guaranteed, column within 5–15 of previous target)
//   - (lr_max_entities - 1) decoy letters on different columns, same row
// The target enters on row 1; decoys start on rows 1..LR_SCATTER_ROWS.
static void lr_spawn_letter_wave()
{
  // Build used-column map from any still-active entities (modifiers may still be falling)
  bool col_used[LR_COLS] = {};
  bool ch_used[128]      = {};
  for (int i = 0; i < LR_MAX_ENTITIES; i++) {
    if (!lr_ent_active[i]) continue;
    col_used[(int)lr_ent_col[i]] = true;
    ch_used[(uint8_t)lr_ent_ch[i]] = true;
  }

  // ── Place target letter first ─────────────────────────────────────────────
  int tslot = lr_free_slot();
  if (tslot < 0) {
    // Crowded field (rain + modifiers): drop one still-falling letter to make
    // room, so a wave is never left without its target.
    for (int i = 0; i < LR_MAX_ENTITIES && tslot < 0; i++) {
      if (lr_ent_active[i] && lr_ent_ch[i] >= 'a' && lr_ent_ch[i] <= 'z' &&
          lr_ent_row[i] < LR_ROWS - 1) {
        lr_ent_active[i] = false;
        tslot = i;
      }
    }
    if (tslot < 0) tslot = 0;   // cannot happen in practice
  }

  int tcol = lr_pick_col(col_used,
                         lr_last_target_col,
                         5,    // min distance from previous target col
                         15);  // max distance from previous target col
  if (tcol < 0) return;

  lr_ent_col[tslot]    = tcol;
  lr_ent_row[tslot]    = 1;
  const char tch       = lr_target_ch();
  lr_ent_ch[tslot]     = tch;
  lr_ent_active[tslot] = true;
  col_used[tcol]       = true;
  lr_last_target_col   = tcol;
  lr_target_on_screen  = true;

  // ── Place decoy letters ───────────────────────────────────────────────────
  int n_decoys = min(cfg.lr_max_entities, LR_MAX_ENTITIES) - 1;
  for (int d = 0; d < n_decoys; d++) {
    int dslot = lr_free_slot();
    if (dslot < 0) break;

    // Pick a decoy letter not already on screen and not the target
    char pool[26];
    int  npool = 0;
    for (int l = 0; l < 26; l++) {
      char lc = (char)('a' + l);
      if (lc == tch) continue;
      if (ch_used[(uint8_t)lc]) continue;
      pool[npool++] = lc;
    }
    if (npool == 0) break;
    char pick = pool[random(npool)];

    // Column: any free column, no proximity constraint for decoys
    int dcol = lr_pick_col(col_used, -1, 0, 0);
    if (dcol < 0) break;

    lr_ent_col[dslot]    = dcol;
    lr_ent_row[dslot]    = 1 + random(LR_SCATTER_ROWS);   // scattered start rows
    lr_ent_ch[dslot]     = pick;
    lr_ent_active[dslot] = true;
    col_used[dcol]       = true;
    ch_used[(uint8_t)pick] = true;
  }

  // Schedule modifier wave 3–5 rows behind (i.e. after that many fall ticks)
  lr_mod_delay_ticks = 3 + random(3);  // 3, 4, or 5
}

// Letter rain: one extra decoy at row 1 in any free column. Never the current
// target and never a letter already on screen, so exactly one copy of the
// target is ever falling. Leaves two slots spare for the next target/modifiers.
static void lr_spawn_rain_letter()
{
  bool col_used[LR_COLS] = {};
  bool ch_used[128]      = {};
  int  n_active          = 0;
  for (int i = 0; i < LR_MAX_ENTITIES; i++) {
    if (!lr_ent_active[i]) continue;
    n_active++;
    col_used[(int)lr_ent_col[i]]   = true;
    ch_used[(uint8_t)lr_ent_ch[i]] = true;
  }
  if (n_active >= LR_MAX_ENTITIES - 2) return;

  const char tch = lr_target_ch();
  char pool[26];
  int  npool = 0;
  for (int l = 0; l < 26; l++) {
    char lc = (char)('a' + l);
    if (lc == tch || ch_used[(uint8_t)lc]) continue;
    pool[npool++] = lc;
  }
  if (npool == 0) return;

  int col  = lr_pick_col(col_used, -1, 0, 0);
  int slot = lr_free_slot();
  if (col < 0 || slot < 0) return;

  lr_ent_col[slot]    = col;
  lr_ent_row[slot]    = 1;
  lr_ent_ch[slot]     = pool[random(npool)];
  lr_ent_active[slot] = true;
}

// Spawn the modifier wave at row 1:
//   +, -, and optionally * — each on its own column, same row as each other.
// Called when lr_mod_delay_ticks reaches 0.
static void lr_spawn_modifier_wave()
{
  bool col_used[LR_COLS] = {};
  bool ch_used[128]      = {};
  for (int i = 0; i < LR_MAX_ENTITIES; i++) {
    if (!lr_ent_active[i]) continue;
    col_used[(int)lr_ent_col[i]] = true;
    ch_used[(uint8_t)lr_ent_ch[i]] = true;
  }

  // Always try to spawn + and -
  const char mods[] = {'+', '-'};
  for (int m = 0; m < 2; m++) {
    if (ch_used[(uint8_t)mods[m]]) continue;  // already on screen
    int slot = lr_free_slot();
    if (slot < 0) break;
    int col = lr_pick_col(col_used, -1, 0, 0);
    if (col < 0) break;
    lr_ent_col[slot]    = col;
    lr_ent_row[slot]    = 1;
    lr_ent_ch[slot]     = mods[m];
    lr_ent_active[slot] = true;
    col_used[col]       = true;
    ch_used[(uint8_t)mods[m]] = true;
  }

  // Spawn * every ~20 letter-wave cycles (lr_since_star tracks waves, not entities)
  lr_since_star++;
  if (lr_since_star >= 20 && !ch_used[(uint8_t)'*']) {
    int slot = lr_free_slot();
    int col  = lr_pick_col(col_used, -1, 0, 0);
    if (slot >= 0 && col >= 0) {
      lr_ent_col[slot]    = col;
      lr_ent_row[slot]    = 1;
      lr_ent_ch[slot]     = '*';
      lr_ent_active[slot] = true;
      col_used[col]       = true;
      lr_since_star       = 0;
    }
  }

  lr_mod_delay_ticks = -1;  // modifier wave done, nothing more to spawn this cycle
}

// Tunes play through the shared async player (see Shared game services).

static void lr_beep()
{
  if (!cfg.menu_sounds) return;
  BOARD_BUZZER_FREQ(600);
  BOARD_BUZZER_WRITE(80);
  lv_timer_t *off = lv_timer_create([](lv_timer_t *t){
    BOARD_BUZZER_WRITE(0);
    BOARD_BUZZER_FREQ(2000);
    lv_timer_delete(t);
  }, 40, nullptr);
  lv_timer_set_repeat_count(off, 1);
}

// ── Speed ramp (called on every correct catch, same model as Tennis) ──────────
static void lr_ramp_speed()
{
  if (cfg.lr_fall_speed_change_ms > 0) {
    lr_fall_speed_ms = max(cfg.lr_fall_speed_min_ms,
                           lr_fall_speed_ms - cfg.lr_fall_speed_change_ms);
    if (lr_fall_timer) lv_timer_set_period(lr_fall_timer, lr_fall_speed_ms);
  }
  if (cfg.lr_paddle_speed_change_ms > 0) {
    lr_paddle_speed_ms = max(cfg.lr_paddle_speed_min_ms,
                             lr_paddle_speed_ms - cfg.lr_paddle_speed_change_ms);
    if (lr_gyro_timer) lv_timer_set_period(lr_gyro_timer, lr_paddle_speed_ms);
  }
}

// ── Fall tick: move all entities down one row ─────────────────────────────────
static void lr_fall_tick_cb(lv_timer_t * /*t*/)
{
  if (!lr_running || !apps_cont) return;

  // ── Modifier wave delay countdown ─────────────────────────────────────────
  if (lr_mod_delay_ticks > 0) {
    lr_mod_delay_ticks--;
    if (lr_mod_delay_ticks == 0) lr_spawn_modifier_wave();
  }

  // ── Move every active entity down one row ─────────────────────────────────
  for (int i = 0; i < LR_MAX_ENTITIES; i++)
    if (lr_ent_active[i]) lr_ent_row[i]++;

  // Everything this tick is judged against the target as it stood at the start
  // of the tick, so a wrong letter landing together with the right one still
  // counts as wrong (and shrinks the paddle) in either slot order.
  const char tick_target = lr_target_ch();

  // ── Resolve entities that reached the paddle row ──────────────────────────
  for (int i = 0; i < LR_MAX_ENTITIES; i++) {
    if (!lr_ent_active[i] || lr_ent_row[i] < LR_ROWS - 1) continue;

    // ── Entity reached paddle row ─────────────────────────────────────────
    int  col     = lr_ent_col[i];
    char ch      = lr_ent_ch[i];
    bool caught  = (col >= lr_paddle_x && col < lr_paddle_x + lr_paddle_cur_size);
    bool is_letter = (ch >= 'a' && ch <= 'z');
    bool is_target = (ch == tick_target);

    lr_ent_active[i] = false;  // despawn regardless

    if (caught) {
      if (is_target) {
        // ── Correct letter caught ──────────────────────────────────────────
        lr_target_on_screen = false;
        lr_ramp_speed();

        if (lr_mode == GM_MODE_WORDS) {
          // Next letter of the word; a finished word scores, plays the
          // success tune every time, and the next word loads at its first
          // letter. The list loops, so there is no winning end state.
          lr_target_idx++;
          if (lr_word[lr_target_idx] == '\0') {
            lr_score++;
            tune_play_success();
            lr_word_idx++;
            lr_load_word();
          } else {
            lr_beep();
          }
        } else {
          lr_score++;
          lr_beep();
        }
        lv_label_set_text_fmt(lr_score_lbl, "Score: %d", lr_score);

        if (lr_mode == GM_MODE_ALPHA && lr_score >= 26) {
          // ── Win ────────────────────────────────────────────────────────
          lr_running = false;
          lr_won     = true;
          lr_stop_timers();
          cfg.lr_last_score = lr_score;
          save_config();
          lr_render();
          lv_timer_t *end_t = lv_timer_create([](lv_timer_t *t2){
            lv_timer_delete(t2);
            tune_play_success();
            lr_show_popup(true);
          }, 500, nullptr);
          lv_timer_set_repeat_count(end_t, 1);
          return;
        }

        // Advance target and spawn the new letter wave. Decoys still falling are
        // kept (the rain carries on); only a falling copy of the NEW target's
        // letter is dropped so exactly one of it is on screen. Decoys already on
        // the paddle row this tick are still resolved normally by this loop.
        if (lr_mode == GM_MODE_ALPHA) lr_target_idx++;   // Words advanced above
        lr_render_target();
        const char next_t = lr_target_ch();
        for (int j = 0; j < LR_MAX_ENTITIES; j++) {
          if (lr_ent_active[j] && lr_ent_ch[j] == next_t && lr_ent_row[j] < LR_ROWS - 1)
            lr_ent_active[j] = false;
        }
        lr_spawn_letter_wave();

      } else if (ch == '+') {
        if (lr_paddle_cur_size < LR_PADDLE_MAX) lr_paddle_cur_size++;
      } else if (ch == '-') {
        if (lr_paddle_cur_size > LR_PADDLE_MIN) lr_paddle_cur_size--;
      } else if (ch == '*') {
        lr_paddle_cur_size = cfg.lr_paddle_size;
      } else {
        // Wrong letter caught → shrink paddle
        if (lr_paddle_cur_size > LR_PADDLE_MIN) lr_paddle_cur_size--;
      }

    } else {
      // ── Entity missed paddle ──────────────────────────────────────────────
      if (is_target) {
        // Target fell through → game over
        lr_target_on_screen = false;
        lr_running = false;
        lr_stop_timers();
        BOARD_BUZZER_WRITE(0);
        if (lr_mode == GM_MODE_WORDS) {
          // Words keeps a best, not a last: only a better run is saved.
          lr_prev_best = cfg.lr_words_high_score;
          lr_beat_best = lr_score > lr_prev_best;
          if (lr_beat_best) {
            cfg.lr_words_high_score = lr_score;
            save_config();
          }
        } else {
          cfg.lr_last_score = lr_score;   // letters caught — Alphabet only
          save_config();
        }
        lr_render();
        lv_timer_t *end_t = lv_timer_create([](lv_timer_t *t2){
          lv_timer_delete(t2);
          tune_play_failure();
          lr_show_popup(false);
        }, 500, nullptr);
        lv_timer_set_repeat_count(end_t, 1);
        return;
      }
      // Non-target exited silently — no respawn needed (wave model handles it)
      if (is_letter) lr_target_on_screen = lr_target_on_screen;  // no-op, keep state
    }
  }

  // ── Check if all letters have exited without the target being caught ──────
  // If target was on screen but is no longer active and lr_target_on_screen
  // is still true, it means it just fell through in this same tick (handled
  // above). If letters wave is gone and target never appeared — shouldn't
  // happen because lr_spawn_letter_wave() always places target. No action needed.

  // ── Letter rain: one extra decoy every LR_RAIN_EVERY ticks ────────────────
  if (LR_RAIN_EVERY > 0 && ++lr_rain_ticks >= LR_RAIN_EVERY) {
    lr_rain_ticks = 0;
    lr_spawn_rain_letter();
  }

  lr_render();
}

// ── Paddle timer ──────────────────────────────────────────────────────────────
// Tilt, or the joystick standing in for it — see tl_gyro_tick_cb() for the two
// control schemes. The paddle here changes width as the game runs, so the legal
// travel is recomputed every tick rather than cached.
static void lr_gyro_tick_cb(lv_timer_t * /*t*/)
{
  if (!lr_running || !apps_cont) return;

  const int lo = 1;
  const int hi = LR_COLS - 1 - lr_paddle_cur_size;

  int step = 0;                     // -1 = one cell left, +1 = one cell right

#if BOARD_HAS_JOYSTICK
  if (joy_active()) {
    if (cfg.joy_paddle_mode == JPM_POSITION) {
      lr_paddle_x = joy_paddle_target(lo, hi);
      lr_render();
      return;
    }
    const float jx = joy_x();
    if      (jx > 0.0f) step = +1;
    else if (jx < 0.0f) step = -1;
  } else
#endif
  {
    if (!imuReady) return;
    imu.update();
    imu.getAccel(&accelData); BOARD_IMU_REMAP(accelData);

    const float y = accelData.accelY;
    if      (y >  LR_GYRO_THRESH) step = -1;   // tilt right → paddle moves left
    else if (y < -LR_GYRO_THRESH) step = +1;   // tilt left  → paddle moves right
  }

  if      (step < 0 && lr_paddle_x > lo) lr_paddle_x--;
  else if (step > 0 && lr_paddle_x < hi) lr_paddle_x++;

  lr_render();
}

// ── Popup ─────────────────────────────────────────────────────────────────────
static void lr_show_popup(bool won)
{
  if (!apps_cont) return;

  lv_obj_t *pop = lv_obj_create(apps_cont);
  lv_obj_set_size(pop, 240, 110);
  lv_obj_align(pop, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(pop, lv_color_make(10, 14, 34), 0);
  lv_obj_set_style_bg_opa(pop, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(pop, lv_color_make(60, 120, 220), 0);
  lv_obj_set_style_border_width(pop, 2, 0);
  lv_obj_set_style_radius(pop, 8, 0);
  lv_obj_set_style_pad_all(pop, 0, 0);
  lv_obj_set_scrollable(pop, false);
  lv_obj_add_event_cb(pop, lr_popup_tap_cb,       LV_EVENT_CLICKED,      nullptr);
  lv_obj_add_event_cb(pop, lr_popup_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);

  const bool words = (lr_mode == GM_MODE_WORDS);
  const bool gold  = won || (words && lr_beat_best);
  lv_obj_t *title = lv_label_create(pop);
  lv_label_set_text(title, won ? "You Win!" : gold ? "New Best!" : "Game Over");
  lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(title,
    gold ? lv_color_make(255, 220, 60) : lv_color_make(200, 200, 220), 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 8);

  lv_obj_t *score_lbl = lv_label_create(pop);
  char buf[32];
  if (words)
    snprintf(buf, sizeof(buf), "%d word%s", lr_score, lr_score == 1 ? "" : "s");
  else
    snprintf(buf, sizeof(buf), "%d letters", lr_score);
  lv_label_set_text(score_lbl, buf);
  lv_obj_set_style_text_font(score_lbl, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(score_lbl, lv_color_white(), 0);
  lv_obj_align(score_lbl, LV_ALIGN_CENTER, 0, -8);

  lv_obj_t *last_lbl2 = lv_label_create(pop);
  if (words)
    snprintf(buf, sizeof(buf), lr_beat_best ? "Previous best: %d" : "Best: %d", lr_prev_best);
  else
    snprintf(buf, sizeof(buf), "Last: %d", cfg.lr_last_score);
  lv_label_set_text(last_lbl2, buf);
  lv_obj_set_style_text_font(last_lbl2, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(last_lbl2, lv_color_make(160, 200, 255), 0);
  lv_obj_align(last_lbl2, LV_ALIGN_CENTER, 0, 16);

  lv_obj_t *hint = lv_label_create(pop);
  lv_label_set_text(hint, "tap: play again  hold: exit");
  lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(80, 80, 120), 0);
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -6);
}

static void lr_popup_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  lr_game_start();
}

static void lr_popup_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  lv_indev_wait_release(lv_indev_active());
  lr_running = false;
  lr_stop_timers();
  app_subphase = 0;
  apps_game_exit();             // Waldo / Quick Settings / the games menu
}

// ── Pause: tapping the field, or the joystick button, during active play ─────
static void lr_pause_game()
{
  if (!lr_running || lr_paused) return;   // no-op once paused or after game-over

  lr_paused = true;
  lr_stop_timers();   // halts fall and paddle (gyro) ticking
  lr_show_pause_popup();
}

static void lr_field_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  lr_pause_game();
}

// Same footprint/style as the game-over popup, just a neutral "Paused" message.
static void lr_show_pause_popup()
{
  if (!apps_cont) return;

  lv_obj_t *pop = lv_obj_create(apps_cont);
  lr_pause_pop = pop;
  lv_obj_set_size(pop, 240, 110);
  lv_obj_align(pop, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(pop, lv_color_make(10, 14, 34), 0);
  lv_obj_set_style_bg_opa(pop, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(pop, lv_color_make(120, 160, 220), 0);
  lv_obj_set_style_border_width(pop, 2, 0);
  lv_obj_set_style_radius(pop, 8, 0);
  lv_obj_set_style_pad_all(pop, 0, 0);
  lv_obj_set_scrollable(pop, false);
  lv_obj_add_event_cb(pop, lr_pause_tap_cb,       LV_EVENT_CLICKED,      nullptr);
  lv_obj_add_event_cb(pop, lr_pause_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);

  // Title
  lv_obj_t *title = lv_label_create(pop);
  lv_label_set_text(title, "Paused");
  lv_obj_set_style_text_color(title, lv_color_make(160, 200, 255), 0);
  lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 8);

  // Score line
  lv_obj_t *score_lbl = lv_label_create(pop);
  char buf[32];
  snprintf(buf, sizeof(buf), "Score: %d", lr_score);
  lv_label_set_text(score_lbl, buf);
  lv_obj_set_style_text_font(score_lbl, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(score_lbl, lv_color_white(), 0);
  lv_obj_align(score_lbl, LV_ALIGN_CENTER, 0, 4);

  // Hint
  lv_obj_t *hint = lv_label_create(pop);
  lv_label_set_text(hint, "tap: continue  hold: exit");
  lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(80, 80, 120), 0);
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -6);
}

static void lr_pause_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  lr_resume_game();
}

static void lr_pause_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  lv_indev_wait_release(lv_indev_active());
  lr_running   = false;
  lr_paused    = false;
  lr_pause_pop = nullptr;   // apps_carousel_build() / apps_close() clean apps_cont
  lr_stop_timers();
  app_subphase = 0;
  apps_game_exit();             // Waldo / Quick Settings / the games menu
}

// ── Resume: tear down the pause popup and restart timers where they left off ──
static void lr_resume_game()
{
  if (!lr_running || !lr_paused) return;

  if (lr_pause_pop) { lv_obj_delete(lr_pause_pop); lr_pause_pop = nullptr; }
  lr_paused = false;

  lr_fall_timer = lv_timer_create(lr_fall_tick_cb, lr_fall_speed_ms, nullptr);
  if (game_steering_ready())
    lr_gyro_timer = lv_timer_create(lr_gyro_tick_cb, lr_paddle_speed_ms, nullptr);
}

// ── Start / restart Letters Rain ──────────────────────────────────────────────
static void lr_game_start()
{
  lr_stop_timers();
  lr_running = false;

  // Reset all entity slots
  for (int i = 0; i < LR_MAX_ENTITIES; i++) lr_ent_active[i] = false;

  // Reset game state
  lr_score             = 0;
  lr_target_idx        = 0;
  lr_won               = false;
  lr_beat_best         = false;
  lr_word_idx          = 0;
  if (lr_mode == GM_MODE_WORDS) lr_load_word();
  lr_paddle_cur_size   = cfg.lr_paddle_size;
  lr_paddle_x          = (LR_COLS - lr_paddle_cur_size) / 2;
  lr_target_on_screen  = false;
  lr_mod_delay_ticks   = -1;
  lr_rain_ticks        = 0;
  lr_last_target_col   = LR_COLS / 2;  // start near centre so first wave has room to spread
  lr_since_star        = 0;

  // Build game screen
  lv_obj_clean(apps_cont);
  app_subphase = 1;

  // Field label — same font/metrics as Tennis Letters
  lr_field_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(lr_field_lbl, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(lr_field_lbl, lv_color_white(), 0);
  lv_obj_set_style_text_align(lr_field_lbl, LV_TEXT_ALIGN_LEFT, 0);
  lv_label_set_long_mode(lr_field_lbl, LV_LABEL_LONG_MODE_CLIP);
  lv_obj_set_pos(lr_field_lbl, FIELD_X, FIELD_Y);
  lv_obj_set_size(lr_field_lbl, 320, LR_ROWS * 16 + 4);

  // Status bar: three labels — Score (left), Target letter (centre), Last (right)
  int status_y = FIELD_Y + LR_ROWS * 16 + 4;

  lr_score_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(lr_score_lbl, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(lr_score_lbl, lv_color_make(180, 180, 100), 0);
  lv_obj_set_style_text_align(lr_score_lbl, LV_TEXT_ALIGN_LEFT, 0);
  lv_obj_set_pos(lr_score_lbl, FIELD_X + 2, status_y);
  lv_obj_set_size(lr_score_lbl, 86, 16);

  lr_target_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(lr_target_lbl, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(lr_target_lbl, lv_color_make(100, 220, 255), 0);
  lv_obj_set_style_text_align(lr_target_lbl, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_pos(lr_target_lbl, 88, status_y);   // 18 cells: a 15-letter word fits
  lv_obj_set_size(lr_target_lbl, 144, 16);
  if (lr_mode == GM_MODE_WORDS) {
    lv_label_set_recolor(lr_target_lbl, true);
    // Never truncate a word: anything wider than the label scrolls instead.
    // At WORD_LEN no configured word can, but the layout stays safe if that
    // cap ever grows.
    lv_label_set_long_mode(lr_target_lbl, LV_LABEL_LONG_MODE_SCROLL_CIRCULAR);
  }

  lr_last_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(lr_last_lbl, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(lr_last_lbl, lv_color_make(180, 180, 100), 0);
  lv_obj_set_style_text_align(lr_last_lbl, LV_TEXT_ALIGN_RIGHT, 0);
  lv_obj_set_pos(lr_last_lbl, 232, status_y);
  lv_obj_set_size(lr_last_lbl, 86, 16);

  // Seed the first letter wave (target + decoys all on row 1)
  // Modifier wave will follow automatically after lr_mod_delay_ticks fall ticks
  lr_spawn_letter_wave();

  lr_render();

  // Transparent full-screen tap zone — tap pauses the game; long-press exits
  // (added last so it sits on top, above the field/status labels)
  app_tapzone(apps_cont, lr_field_tap_cb);

  // Start timers
  lr_running         = true;
  lr_paused          = false;
  lr_fall_speed_ms   = cfg.lr_fall_speed_ms;
  lr_paddle_speed_ms = cfg.lr_paddle_speed_ms;

  lr_fall_timer = lv_timer_create(lr_fall_tick_cb, lr_fall_speed_ms, nullptr);
  if (game_steering_ready())
    lr_gyro_timer = lv_timer_create(lr_gyro_tick_cb, lr_paddle_speed_ms, nullptr);
}

// ── Stop Letters Rain (called from apps_close / apps_longpress_cb) ────────────
static void lr_stop()
{
  lr_running = false;
  lr_stop_timers();
  tune_stop();   // cancel any tune still playing and silence the buzzer
  lr_field_lbl  = nullptr;
  lr_score_lbl  = nullptr;
  lr_target_lbl = nullptr;
  lr_last_lbl   = nullptr;
  lr_paused     = false;
  lr_pause_pop  = nullptr;
}

// ══════════════════════════════════════════════════════════════════════════════
//  END LETTERS RAIN
// ══════════════════════════════════════════════════════════════════════════════

// ══════════════════════════════════════════════════════════════════════════════
//  SNAKE LETTERS  (apps_idx == 6)
//
//  Classic snake on a 40×9 ASCII grid.  The snake is a chain of '*' chars
//  steered by tilting the device (gyro, 150 ms poll).
//
//  Entering the game first shows the game mode carousel (app_subphase == 2,
//  shared with Letters Rain — see GAME MODE CAROUSEL below):
//    Alphabet — "Catch the Alphabet!"  the original game, described below
//    Words    — "Fix the words!"       fill in the blank, see below
//  Left/right (arrows, swipe or joystick) pages it, tap or the joystick button
//  starts the highlighted mode, and a long press or joystick up backs out to
//  the apps carousel. Play-again restarts the same mode.
//
//  Sequence of target objects (one at a time, cycling forever):
//    Alphabet: 'a' → 'z' → 'a' → 'z' → ...  (sn_seq_idx % 26 gives the letter)
//    Words:    cfg.sn_words[sn_seq_idx % sn_word_count], looped, with one
//              letter blanked at a random position each time a word comes up
//              ("d_g"); the target is the letter that fills the blank
//
//  Distraction letters (Alphabet: active once sn_score ≥ next_level_score;
//  Words: active from the first word, since dodging them is the game):
//    N randomly chosen lowercase letters (≠ target) placed each round.
//    Touching any distraction ends the game immediately.
//    All letters (target + distractions) are cleared and re-spawned fresh
//    whenever the target is eaten.  No letter is placed within 4 cells
//    directly ahead of the snake's current direction.
//
//  Snake grows by 1 each time it eats the target.
//
//  Special modifiers (coexist with the target, random 10-30 s intervals):
//    '-'  → shrink by 1  (floor = snake_size)
//    '/'  → half length  (floor = snake_size)
//  Each modifier lives on screen for a random 10-30 s then despawns;
//  a new one is scheduled immediately after.
//
//  Wall modes (from config):
//    vertical_walls=true   → '|' at col 0 / col 39; hitting them = game over
//    horizontal_walls=true → '-' at row 0 / row 8;  hitting them = game over
//    walls=false           → snake wraps to the opposite edge
//
//  Win conditions (async tune plays, game continues):
//    · Alphabet only: ate 'z' (sn_seq_idx % 26 == 0 after increment — every cycle)
//    · score exceeds the mode's stored high score (once per game, sn_beat_high)
//      — cfg.sn_high_score for Alphabet, cfg.sn_words_high_score for Words
//  End-game popup honours the win flag for win/lose styling.
//
//  Screen layout identical to Tennis Letters / Letters Rain:
//    Field  : 40 cols × 9 rows  (dejavu_mono_14, 8×16 px per cell = 320×144 px)
//    Status : "Score: X  [target]  Best: Y"  one line below the field, where
//             [target] is the letter (Alphabet) or the blanked word (Words)
// ══════════════════════════════════════════════════════════════════════════════

// ── Constants ─────────────────────────────────────────────────────────────────
#define SN_COLS         40
#define SN_ROWS          9
#define SN_MAX_LEN     200     // practical max (≤ 266 playable cells with walls on)
#define SN_GYRO_THRESH  0.30f  // slightly higher than TL to avoid jitter

#define SN_UP    0
#define SN_DOWN  1
#define SN_LEFT  2
#define SN_RIGHT 3

// Phase-3 (uppercase + symbols) removed — sequence now cycles a→z forever
#define SN_MAX_DISTRACTS 10   // hard cap on simultaneous distraction letters

// ── Snake body ─────────────────────────────────────────────────────────────────
static int   sn_body_col[SN_MAX_LEN];
static int   sn_body_row[SN_MAX_LEN];
static int   sn_len          = 0;
static int   sn_dir          = SN_RIGHT;
static int   sn_score        = 0;
static int   sn_seq_idx      = 0;   // increments forever; sn_seq_idx % 26 → 'a'-'z'
static bool  sn_running      = false;
static bool  sn_paused       = false;
static bool  sn_won          = false;
static bool  sn_beat_high    = false;
static int   sn_mode         = GM_MODE_ALPHA;  // highlighted on the mode carousel, then played

// Words mode: the word being filled in, and which letter of it is blanked
static const char *sn_word   = "";
static int   sn_blank_pos    = 0;

// ── Distraction letters ────────────────────────────────────────────────────────
// Active only when sn_score >= cfg.sn_next_level_score.
// Touching any distraction ends the game immediately.
static int   sn_distract_col[SN_MAX_DISTRACTS];
static int   sn_distract_row[SN_MAX_DISTRACTS];
static char  sn_distract_ch [SN_MAX_DISTRACTS];
static int   sn_distract_n   = 0;   // count currently on screen (0 = no distractions yet)

// ── Current target ─────────────────────────────────────────────────────────────
static int   sn_target_col   = 0;
static int   sn_target_row   = 0;
static char  sn_target_ch    = 'a';

// ── Active modifier ────────────────────────────────────────────────────────────
static bool  sn_mod_active   = false;
static char  sn_mod_ch       = '-';
static int   sn_mod_col      = 0;
static int   sn_mod_row      = 0;

// ── Current move speed (decreases as score rises) ──────────────────────────────
static int   sn_speed_ms     = 0;

// ── Timers ─────────────────────────────────────────────────────────────────────
static lv_timer_t *sn_move_timer    = nullptr;
static lv_timer_t *sn_gyro_timer    = nullptr;
static lv_timer_t *sn_mod_spawn_tmr = nullptr;
static lv_timer_t *sn_mod_death_tmr = nullptr;

// ── LVGL labels ────────────────────────────────────────────────────────────────
static lv_obj_t   *sn_field_lbl     = nullptr;
static lv_obj_t   *sn_score_lbl     = nullptr;
static lv_obj_t   *sn_target_lbl    = nullptr;
static lv_obj_t   *sn_hi_lbl        = nullptr;
static lv_obj_t   *sn_pause_pop     = nullptr;

// ── Play-area bounds (walls shrink the usable grid) ───────────────────────────
static inline int sn_col_min() { return cfg.sn_vertical_walls   ? 1 : 0; }
static inline int sn_col_max() { return cfg.sn_vertical_walls   ? SN_COLS - 2 : SN_COLS - 1; }
static inline int sn_row_min() { return cfg.sn_horizontal_walls ? 1 : 0; }
static inline int sn_row_max() { return cfg.sn_horizontal_walls ? SN_ROWS - 2 : SN_ROWS - 1; }

// ── Collision helper ───────────────────────────────────────────────────────────
static bool sn_cell_on_body(int col, int row)
{
  for (int i = 0; i < sn_len; i++)
    if (sn_body_col[i] == col && sn_body_row[i] == row) return true;
  return false;
}

// Each mode keeps its own record; everything that reads or writes "the" high
// score goes through here.
static int &sn_best()
{
  return sn_mode == GM_MODE_WORDS ? cfg.sn_words_high_score : cfg.sn_high_score;
}

// ── Next target ───────────────────────────────────────────────────────────────
// Alphabet cycles a→z→a→z... forever. Words walks the list the same way and
// blanks a fresh random letter every time a word comes round, so a replayed
// word need not ask for the same letter.
static void sn_next_target_ch()
{
  if (sn_mode == GM_MODE_WORDS) {
    sn_word      = cfg.sn_words[sn_seq_idx % cfg.sn_word_count];
    sn_blank_pos = random(strlen(sn_word));
    sn_target_ch = sn_word[sn_blank_pos];
  } else {
    sn_target_ch = (char)('a' + (sn_seq_idx % 26));
  }
}

// ── True if (col,row) lies within min_gap steps directly ahead of the snake head
// Used during spawning to enforce the 4-cell clearance zone so the player can
// always react before hitting a freshly-placed letter.
static bool sn_is_blocked_ahead(int col, int row, int min_gap)
{
  int hc = sn_body_col[0], hr = sn_body_row[0];
  switch (sn_dir) {
    case SN_RIGHT: return (row == hr) && (col >  hc) && (col - hc <= min_gap);
    case SN_LEFT:  return (row == hr) && (col <  hc) && (hc - col <= min_gap);
    case SN_DOWN:  return (col == hc) && (row >  hr) && (row - hr <= min_gap);
    case SN_UP:    return (col == hc) && (row <  hr) && (hr - row <= min_gap);
    default:       return false;
  }
}

// ── Spawn target + distractions in one call ───────────────────────────────────
// Called at game-start and every time the target is eaten.
// Distractions appear only once sn_score >= cfg.sn_next_level_score in
// Alphabet mode, and from the very first word in Words mode.
// All positions respect a 4-cell clearance directly ahead of the snake head.
static void sn_spawn_all_letters()
{
  sn_next_target_ch();

  int cmin = sn_col_min(), cmax = sn_col_max(), cw = cmax - cmin + 1;
  int rmin = sn_row_min(), rmax = sn_row_max(), rh = rmax - rmin + 1;
  int attempts;

  // ── Target ────────────────────────────────────────────────────────────────
  attempts = 0;
  do {
    sn_target_col = cmin + random(cw);
    sn_target_row = rmin + random(rh);
    attempts++;
  } while (attempts < 300 &&
           (sn_cell_on_body(sn_target_col, sn_target_row) ||
            sn_is_blocked_ahead(sn_target_col, sn_target_row, 4) ||
            (sn_mod_active &&
             sn_target_col == sn_mod_col &&
             sn_target_row == sn_mod_row)));

  // ── Distractions ──────────────────────────────────────────────────────────
  int n_want = (sn_mode == GM_MODE_WORDS || sn_score >= cfg.sn_next_level_score)
               ? min(cfg.sn_distractions, SN_MAX_DISTRACTS)
               : 0;
  sn_distract_n = 0;

  if (n_want > 0) {
    // Pool: all lowercase letters except the current target — 25 candidates
    char pool[25];
    int  pool_sz = 0;
    for (char c = 'a'; c <= 'z'; c++)
      if (c != sn_target_ch) pool[pool_sz++] = c;

    // Fisher-Yates shuffle — pick the first n_want entries at random
    for (int i = pool_sz - 1; i > 0; i--) {
      int j = random(i + 1);
      char tmp = pool[i]; pool[i] = pool[j]; pool[j] = tmp;
    }

    for (int d = 0; d < n_want; d++) {
      attempts = 0;
      int dc_col, dc_row;
      do {
        dc_col = cmin + random(cw);
        dc_row = rmin + random(rh);
        attempts++;
        if (attempts >= 300) break;   // give up gracefully on crowded boards
        if (sn_cell_on_body(dc_col, dc_row))                   continue;
        if (sn_is_blocked_ahead(dc_col, dc_row, 4))             continue;
        if (dc_col == sn_target_col && dc_row == sn_target_row) continue;
        if (sn_mod_active && dc_col == sn_mod_col &&
                             dc_row == sn_mod_row)              continue;
        // Must not overlap already-placed distractions
        bool clash = false;
        for (int k = 0; k < sn_distract_n; k++)
          if (sn_distract_col[k] == dc_col && sn_distract_row[k] == dc_row)
            { clash = true; break; }
        if (!clash) break;
      } while (true);

      sn_distract_col[sn_distract_n] = dc_col;
      sn_distract_row[sn_distract_n] = dc_row;
      sn_distract_ch [sn_distract_n] = pool[d];
      sn_distract_n++;
    }
  }
}

// ── Spawn modifier at a random free cell ──────────────────────────────────────
static void sn_spawn_modifier()
{
  int cmin = sn_col_min(), cw = sn_col_max() - cmin + 1;
  int rmin = sn_row_min(), rh = sn_row_max() - rmin + 1;
  for (int attempts = 0; attempts < 300; attempts++) {
    sn_mod_col = cmin + random(cw);
    sn_mod_row = rmin + random(rh);
    if (sn_cell_on_body(sn_mod_col, sn_mod_row))                     continue;
    if (sn_mod_col == sn_target_col && sn_mod_row == sn_target_row)  continue;
    bool clash = false;
    for (int d = 0; d < sn_distract_n; d++)
      if (sn_mod_col == sn_distract_col[d] && sn_mod_row == sn_distract_row[d])
        { clash = true; break; }
    if (!clash) break;
  }
  sn_mod_ch     = (random(2) == 0) ? '-' : '/';
  sn_mod_active = true;
}

// ── Render the full field and status bar ──────────────────────────────────────
static void sn_render()
{
  if (!sn_field_lbl || !sn_score_lbl || !sn_target_lbl || !sn_hi_lbl) return;

  // Grid buffer: SN_ROWS rows, each SN_COLS chars + '\n', plus '\0'
  static char grid[SN_ROWS * (SN_COLS + 1) + 2];
  int pos = 0;

  for (int row = 0; row < SN_ROWS; row++) {
    for (int col = 0; col < SN_COLS; col++) {
      char ch = ' ';

      bool top_wall  = (cfg.sn_horizontal_walls && row == 0);
      bool bot_wall  = (cfg.sn_horizontal_walls && row == SN_ROWS - 1);
      bool left_wall = (cfg.sn_vertical_walls   && col == 0);
      bool rght_wall = (cfg.sn_vertical_walls   && col == SN_COLS - 1);

      if (top_wall || bot_wall) {
        ch = '-';
      } else if (left_wall || rght_wall) {
        ch = '|';
      } else {
        // Snake body — head is index 0
        bool on_snake = false;
        for (int i = 0; i < sn_len; i++) {
          if (sn_body_col[i] == col && sn_body_row[i] == row) {
            ch = '*'; on_snake = true; break;
          }
        }
        if (!on_snake) {
          if (col == sn_target_col && row == sn_target_row) {
            ch = sn_target_ch;
          } else if (sn_mod_active &&
                     col == sn_mod_col && row == sn_mod_row) {
            ch = sn_mod_ch;
          } else {
            // Distraction letters (deadly on contact)
            for (int d = 0; d < sn_distract_n; d++) {
              if (sn_distract_col[d] == col && sn_distract_row[d] == row) {
                ch = sn_distract_ch[d]; break;
              }
            }
          }
        }
      }
      grid[pos++] = ch;
    }
    if (row < SN_ROWS - 1) grid[pos++] = '\n';
  }
  grid[pos] = '\0';
  lv_label_set_text(sn_field_lbl, grid);

  // Status bar
  lv_label_set_text_fmt(sn_score_lbl, "Score: %d", sn_score);
  char tbuf[WORD_LEN];
  if (sn_mode == GM_MODE_WORDS) {
    strlcpy(tbuf, sn_word, sizeof(tbuf));
    tbuf[sn_blank_pos] = '_';
  } else {
    snprintf(tbuf, sizeof(tbuf), "%c", (char)(sn_target_ch - 'a' + 'A'));
  }
  lv_label_set_text(sn_target_lbl, tbuf);
  lv_label_set_text_fmt(sn_hi_lbl, "Best: %d", sn_best());
}

// ── Beep helper (non-blocking) ────────────────────────────────────────────────
static void sn_beep()
{
  if (!cfg.menu_sounds) return;
  BOARD_BUZZER_FREQ(600);
  BOARD_BUZZER_WRITE(80);
  lv_timer_t *off = lv_timer_create([](lv_timer_t *t){
    BOARD_BUZZER_WRITE(0);
    BOARD_BUZZER_FREQ(2000);
    lv_timer_delete(t);
  }, 30, nullptr);
  lv_timer_set_repeat_count(off, 1);
}

// ── Async tune helpers (reuse Tennis Letters engine) ──────────────────────────
// ── Stop all timers ───────────────────────────────────────────────────────────
static void sn_stop_timers()
{
  if (sn_move_timer)    { lv_timer_delete(sn_move_timer);    sn_move_timer    = nullptr; }
  if (sn_gyro_timer)    { lv_timer_delete(sn_gyro_timer);    sn_gyro_timer    = nullptr; }
  if (sn_mod_spawn_tmr) { lv_timer_delete(sn_mod_spawn_tmr); sn_mod_spawn_tmr = nullptr; }
  if (sn_mod_death_tmr) { lv_timer_delete(sn_mod_death_tmr); sn_mod_death_tmr = nullptr; }
}

// ── Stop Snake (called from apps_close / apps_longpress_cb) ───────────────────
static void sn_stop()
{
  sn_running = false;
  sn_stop_timers();
  tune_stop();   // cancel any tune still playing and silence the buzzer
  sn_field_lbl  = nullptr;
  sn_score_lbl  = nullptr;
  sn_target_lbl = nullptr;
  sn_hi_lbl     = nullptr;
  sn_paused     = false;
  sn_pause_pop  = nullptr;
}

// ── Forward declarations for Step-3 timer callbacks ───────────────────────────
static void sn_move_tick_cb(lv_timer_t *t);
static void sn_gyro_tick_cb(lv_timer_t *t);
static void sn_mod_spawn_cb(lv_timer_t *t);
static void sn_mod_death_cb(lv_timer_t *t);

// ── Game-over / win popup ─────────────────────────────────────────────────────
// tap = restart,  long-press = back to carousel
static void sn_popup_tap_cb(lv_event_t *e);
static void sn_popup_longpress_cb(lv_event_t *e);
static void sn_game_start();

// ── Pause popup ────────────────────────────────────────────────────────────────
// tap = resume,  long-press = back to carousel
static void sn_field_tap_cb(lv_event_t *e);
static void sn_pause_tap_cb(lv_event_t *e);
static void sn_pause_longpress_cb(lv_event_t *e);
static void sn_show_pause_popup();
static void sn_resume_game();

static void sn_show_popup(bool won)
{
  if (!apps_cont) return;

  lv_obj_t *pop = lv_obj_create(apps_cont);
  lv_obj_set_size(pop, 240, 110);
  lv_obj_align(pop, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(pop, lv_color_make(10, 14, 34), 0);
  lv_obj_set_style_bg_opa(pop, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(pop,
    won ? lv_color_make(60, 200, 100) : lv_color_make(60, 120, 220), 0);
  lv_obj_set_style_border_width(pop, 2, 0);
  lv_obj_set_style_radius(pop, 8, 0);
  lv_obj_set_style_pad_all(pop, 0, 0);
  lv_obj_set_scrollable(pop, false);
  lv_obj_add_event_cb(pop, sn_popup_tap_cb,       LV_EVENT_CLICKED,      nullptr);
  lv_obj_add_event_cb(pop, sn_popup_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);

  // Title
  lv_obj_t *title = lv_label_create(pop);
  if (sn_beat_high) {
    lv_label_set_text(title, "New High Score!");
    lv_obj_set_style_text_color(title, lv_color_make(255, 220, 60), 0);
  } else if (won) {
    lv_label_set_text(title, "You Won!");
    lv_obj_set_style_text_color(title, lv_color_make(80, 240, 120), 0);
  } else {
    lv_label_set_text(title, "Game Over");
    lv_obj_set_style_text_color(title, lv_color_make(220, 80, 80), 0);
  }
  lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 8);

  // Score line
  lv_obj_t *score_lbl = lv_label_create(pop);
  char buf[40];
  if (sn_mode == GM_MODE_WORDS)
    snprintf(buf, sizeof(buf), "%d word%s fixed", sn_score, sn_score == 1 ? "" : "s");
  else
    snprintf(buf, sizeof(buf), "%d eaten", sn_score);
  lv_label_set_text(score_lbl, buf);
  lv_obj_set_style_text_font(score_lbl, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(score_lbl, lv_color_white(), 0);
  lv_obj_align(score_lbl, LV_ALIGN_CENTER, 0, -8);

  // Best score line
  lv_obj_t *hi_lbl = lv_label_create(pop);
  snprintf(buf, sizeof(buf), "Best: %d", sn_best());
  lv_label_set_text(hi_lbl, buf);
  lv_obj_set_style_text_font(hi_lbl, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(hi_lbl, lv_color_make(160, 200, 255), 0);
  lv_obj_align(hi_lbl, LV_ALIGN_CENTER, 0, 16);

  // Hint
  lv_obj_t *hint = lv_label_create(pop);
  lv_label_set_text(hint, "tap: play again  hold: exit");
  lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(80, 80, 120), 0);
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -6);
}

static void sn_popup_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  sn_game_start();
}

static void sn_popup_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  lv_indev_wait_release(lv_indev_active());
  sn_running = false;
  sn_stop_timers();
  app_subphase = 0;
  apps_game_exit();             // Waldo / Quick Settings / the games menu
}

// ── Pause: tapping the field, or the joystick button, during active play ─────
static void sn_pause_game()
{
  if (!sn_running || sn_paused) return;   // no-op once paused or after game-over

  sn_paused = true;
  sn_stop_timers();   // halts movement, gyro polling, and modifier scheduling
  sn_show_pause_popup();
}

static void sn_field_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  sn_pause_game();
}

// Same footprint/style as the game-over popup, just a neutral "Paused" message.
static void sn_show_pause_popup()
{
  if (!apps_cont) return;

  lv_obj_t *pop = lv_obj_create(apps_cont);
  sn_pause_pop = pop;
  lv_obj_set_size(pop, 240, 110);
  lv_obj_align(pop, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(pop, lv_color_make(10, 14, 34), 0);
  lv_obj_set_style_bg_opa(pop, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(pop, lv_color_make(120, 160, 220), 0);
  lv_obj_set_style_border_width(pop, 2, 0);
  lv_obj_set_style_radius(pop, 8, 0);
  lv_obj_set_style_pad_all(pop, 0, 0);
  lv_obj_set_scrollable(pop, false);
  lv_obj_add_event_cb(pop, sn_pause_tap_cb,       LV_EVENT_CLICKED,      nullptr);
  lv_obj_add_event_cb(pop, sn_pause_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);

  // Title
  lv_obj_t *title = lv_label_create(pop);
  lv_label_set_text(title, "Paused");
  lv_obj_set_style_text_color(title, lv_color_make(160, 200, 255), 0);
  lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 8);

  // Score line
  lv_obj_t *score_lbl = lv_label_create(pop);
  char buf[40];
  snprintf(buf, sizeof(buf), "Score: %d", sn_score);
  lv_label_set_text(score_lbl, buf);
  lv_obj_set_style_text_font(score_lbl, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(score_lbl, lv_color_white(), 0);
  lv_obj_align(score_lbl, LV_ALIGN_CENTER, 0, 4);

  // Hint
  lv_obj_t *hint = lv_label_create(pop);
  lv_label_set_text(hint, "tap: continue  hold: exit");
  lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(80, 80, 120), 0);
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -6);
}

static void sn_pause_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  sn_resume_game();
}

static void sn_pause_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  lv_indev_wait_release(lv_indev_active());
  sn_running   = false;
  sn_paused    = false;
  sn_pause_pop = nullptr;   // apps_carousel_build() / apps_close() clean apps_cont
  sn_stop_timers();
  app_subphase = 0;
  apps_game_exit();             // Waldo / Quick Settings / the games menu
}

// ── Resume: tear down the pause popup and restart timers where they left off ──
static void sn_resume_game()
{
  if (!sn_running || !sn_paused) return;

  if (sn_pause_pop) { lv_obj_delete(sn_pause_pop); sn_pause_pop = nullptr; }
  sn_paused = false;

  sn_move_timer = lv_timer_create(sn_move_tick_cb, sn_speed_ms, nullptr);
  if (game_steering_ready())
    sn_gyro_timer = lv_timer_create(sn_gyro_tick_cb, 150, nullptr);

  // Modifier timers were cleared on pause — pick up on a fresh random window
  // rather than tracking exact remaining time (matches spawn-scheduling style
  // used elsewhere in this game).
  uint32_t ms = (uint32_t)(10 + random(21)) * 1000;
  if (sn_mod_active) {
    sn_mod_death_tmr = lv_timer_create(sn_mod_death_cb, ms, nullptr);
    lv_timer_set_repeat_count(sn_mod_death_tmr, 1);
  } else {
    sn_mod_spawn_tmr = lv_timer_create(sn_mod_spawn_cb, ms, nullptr);
    lv_timer_set_repeat_count(sn_mod_spawn_tmr, 1);
  }
}

// ── Start / restart Snake Letters ─────────────────────────────────────────────
static void sn_game_start()
{
  sn_stop_timers();
  sn_running    = false;

  // Reset game state
  sn_score      = 0;
  sn_seq_idx    = 0;
  sn_won        = false;
  sn_beat_high  = false;
  sn_mod_active = false;
  sn_distract_n = 0;
  sn_speed_ms   = cfg.sn_speed_ms;

  // Place initial snake horizontally in the centre of the play area
  int cmin = sn_col_min(), cmax = sn_col_max();
  int rmin = sn_row_min(), rmax = sn_row_max();
  int mid_col = (cmin + cmax) / 2;
  int mid_row = (rmin + rmax) / 2;

  sn_len = max(1, min(cfg.sn_snake_size, SN_MAX_LEN));
  for (int i = 0; i < sn_len; i++) {
    sn_body_col[i] = max(cmin, mid_col - i);  // head @ mid, tail left; clamp to play area
    sn_body_row[i] = mid_row;
  }
  sn_dir = SN_RIGHT;

  // First target is picked by sn_spawn_all_letters() below

  // Build game screen
  lv_obj_clean(apps_cont);
  app_subphase = 1;

  // Field label — same font/metrics as Tennis Letters / Letters Rain
  sn_field_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(sn_field_lbl, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(sn_field_lbl, lv_color_white(), 0);
  lv_obj_set_style_text_align(sn_field_lbl, LV_TEXT_ALIGN_LEFT, 0);
  lv_label_set_long_mode(sn_field_lbl, LV_LABEL_LONG_MODE_CLIP);
  lv_obj_set_pos(sn_field_lbl, FIELD_X, FIELD_Y);
  lv_obj_set_size(sn_field_lbl, 320, SN_ROWS * 16 + 4);

  // Status bar: Score (left) | target char (centre) | Best (right)
  int status_y = FIELD_Y + SN_ROWS * 16 + 4;

  sn_score_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(sn_score_lbl, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(sn_score_lbl, lv_color_make(180, 180, 100), 0);
  lv_obj_set_style_text_align(sn_score_lbl, LV_TEXT_ALIGN_LEFT, 0);
  lv_obj_set_pos(sn_score_lbl, FIELD_X + 2, status_y);
  lv_obj_set_size(sn_score_lbl, 86, 16);

  sn_target_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(sn_target_lbl, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(sn_target_lbl, lv_color_make(100, 220, 255), 0);
  lv_obj_set_style_text_align(sn_target_lbl, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_pos(sn_target_lbl, 88, status_y);   // wide enough for a 15-letter word
  lv_obj_set_size(sn_target_lbl, 144, 16);

  sn_hi_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(sn_hi_lbl, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(sn_hi_lbl, lv_color_make(180, 180, 100), 0);
  lv_obj_set_style_text_align(sn_hi_lbl, LV_TEXT_ALIGN_RIGHT, 0);
  lv_obj_set_pos(sn_hi_lbl, 232, status_y);
  lv_obj_set_size(sn_hi_lbl, 86, 16);

  // Transparent full-screen tap zone — tap pauses the game; long-press exits
  // (added last so it sits on top, above the field/status labels)
  app_tapzone(apps_cont, sn_field_tap_cb);

  // Spawn first target (Alphabet: no distractions yet — score starts at 0)
  sn_spawn_all_letters();
  sn_render();

  // Start move and gyro timers
  sn_running    = true;
  sn_paused     = false;
  sn_move_timer = lv_timer_create(sn_move_tick_cb, sn_speed_ms, nullptr);
  if (game_steering_ready())
    sn_gyro_timer = lv_timer_create(sn_gyro_tick_cb, 150, nullptr);

  // Schedule first modifier spawn (random 10-30 s)
  uint32_t first_mod_ms = (uint32_t)(10 + random(21)) * 1000;
  sn_mod_spawn_tmr = lv_timer_create(sn_mod_spawn_cb, first_mod_ms, nullptr);
  lv_timer_set_repeat_count(sn_mod_spawn_tmr, 1);
}

// ══════════════════════════════════════════════════════════════════════════════
//  SNAKE LETTERS — Step 3: Timer callbacks and game logic
// ══════════════════════════════════════════════════════════════════════════════

// ── Gyro direction poll (150 ms) ──────────────────────────────────────────────
// Dominant-axis mapping — adjust sign if device orientation feels inverted:
//   accelY >  thresh  (tilt right)    → RIGHT
//   accelY < -thresh  (tilt left)     → LEFT
//   accelX >  thresh  (tilt back)     → UP
//   accelX < -thresh  (tilt forward)  → DOWN
// 180° reversal is always blocked (can't go LEFT→RIGHT, UP→DOWN, etc.)
static void sn_gyro_tick_cb(lv_timer_t * /*t*/)
{
  if (!sn_running || !apps_cont) return;

#if BOARD_HAS_JOYSTICK
  if (joy_active()) {
    // Direction control in all four directions. joy_x()/joy_y() are already
    // zero inside the dead zone, so "past the dead zone" is just "non-zero" —
    // there is no separate threshold to keep in step with SN_GYRO_THRESH. The
    // dominant-axis rule and the 180°-reversal block are the tilt path's,
    // unchanged; only the sign convention differs (the stick points where the
    // snake should go, where a tilt pushes it the opposite way).
    const float jx = joy_x();
    const float jy = joy_y();
    if (fabsf(jx) >= fabsf(jy)) {
      if      (jx > 0.0f && sn_dir != SN_LEFT)  sn_dir = SN_RIGHT;
      else if (jx < 0.0f && sn_dir != SN_RIGHT) sn_dir = SN_LEFT;
    } else {
      if      (jy > 0.0f && sn_dir != SN_DOWN)  sn_dir = SN_UP;
      else if (jy < 0.0f && sn_dir != SN_UP)    sn_dir = SN_DOWN;
    }
    return;
  }
#endif

  if (!imuReady) return;
  imu.update();
  imu.getAccel(&accelData); BOARD_IMU_REMAP(accelData);
  float ax = accelData.accelX;
  float ay = accelData.accelY;

  // Dominant axis wins; both must clear the threshold
  if (fabsf(ay) >= fabsf(ax)) {
    if      (ay >  SN_GYRO_THRESH && sn_dir != SN_RIGHT)  sn_dir = SN_LEFT;
    else if (ay < -SN_GYRO_THRESH && sn_dir != SN_LEFT) sn_dir = SN_RIGHT;
  } else {
    if      (ax >  SN_GYRO_THRESH && sn_dir != SN_UP)    sn_dir = SN_DOWN;
    else if (ax < -SN_GYRO_THRESH && sn_dir != SN_DOWN)  sn_dir = SN_UP;
  }
}

// ── Modifier: despawn when on-screen time expires ─────────────────────────────
static void sn_mod_death_cb(lv_timer_t * /*t*/)
{
  sn_mod_death_tmr = nullptr;       // one-shot: already fired
  if (!sn_running) return;
  sn_mod_active = false;
  sn_render();
  // Schedule next modifier spawn in 10-30 s
  uint32_t next_ms = (uint32_t)(10 + random(21)) * 1000;
  sn_mod_spawn_tmr = lv_timer_create(sn_mod_spawn_cb, next_ms, nullptr);
  lv_timer_set_repeat_count(sn_mod_spawn_tmr, 1);
}

// ── Modifier: place one and arm its death timer ───────────────────────────────
static void sn_mod_spawn_cb(lv_timer_t * /*t*/)
{
  sn_mod_spawn_tmr = nullptr;       // one-shot: already fired
  if (!sn_running) return;
  sn_spawn_modifier();
  sn_render();
  // Modifier lives 10-30 s then auto-despawns
  uint32_t death_ms = (uint32_t)(10 + random(21)) * 1000;
  sn_mod_death_tmr = lv_timer_create(sn_mod_death_cb, death_ms, nullptr);
  lv_timer_set_repeat_count(sn_mod_death_tmr, 1);
}

// ── Game-over helper: stop everything, defer tune + popup 500 ms ──────────────
static void sn_end_game()
{
  sn_running = false;
  sn_stop_timers();
  BOARD_BUZZER_WRITE(0);

  // Final high-score check — handles scoring that continued after the
  // initial win trigger; also ensures sn_won is set so the popup is correct
  if (sn_score > sn_best()) {
    sn_beat_high = true;
    sn_won       = true;        // may not have been set if only beaten here
    sn_best()    = sn_score;
    save_config();
  }

  sn_render();  // paint final snake position before popup appears

  // Stamp the status bar with "Excellent!" after the final render
  // (must come after sn_render() which unconditionally writes the target char)
  if (sn_won && sn_target_lbl)
    lv_label_set_text(sn_target_lbl, "Excellent!");

  // Capture flags for the deferred lambda (statics outlive this stack frame)
  static bool s_sn_won;
  static bool s_sn_beat_high;
  static bool s_sn_completed_alpha;   // true once 'z' has been eaten (seq_idx ≥ 26)
  s_sn_won             = sn_won;
  s_sn_beat_high       = sn_beat_high;
  s_sn_completed_alpha = (sn_mode == GM_MODE_ALPHA &&
                          sn_seq_idx >= 26);   // grows monotonically → correct across cycles

  lv_timer_t *et = lv_timer_create([](lv_timer_t *t) {
    lv_timer_delete(t);
    if (s_sn_beat_high) {
      tune_play_success();          // winning tune for new high score
    } else if (s_sn_completed_alpha) {
      tune_play_success();          // winning tune for completing alphabet
    } else {
      tune_play_failure();
    }
    sn_show_popup(s_sn_won);
  }, 500, nullptr);
  lv_timer_set_repeat_count(et, 1);
}

// ── Main game loop (fires every sn_speed_ms) ──────────────────────────────────
static void sn_move_tick_cb(lv_timer_t * /*t*/)
{
  if (!sn_running || !apps_cont) return;

  // ── 1. Compute next head position ─────────────────────────────────────────
  int nx = sn_body_col[0];
  int ny = sn_body_row[0];
  switch (sn_dir) {
    case SN_UP:   ny--; break;
    case SN_DOWN: ny++; break;
    case SN_LEFT: nx--; break;
    default:      nx++; break;    // SN_RIGHT
  }

  // ── 2. Wall collision or edge wrap ────────────────────────────────────────
  if (cfg.sn_horizontal_walls) {
    // sn_row_min()/max() return 1/7 with walls on — hitting 0 or 8 = dead
    if (ny < sn_row_min() || ny > sn_row_max()) { sn_end_game(); return; }
  } else {
    ny = (ny + SN_ROWS) % SN_ROWS;
  }
  if (cfg.sn_vertical_walls) {
    if (nx < sn_col_min() || nx > sn_col_max()) { sn_end_game(); return; }
  } else {
    nx = (nx + SN_COLS) % SN_COLS;
  }

  // ── 3. Self-collision ─────────────────────────────────────────────────────
  // Exclude the tail segment [sn_len-1]: it vacates this step for a normal
  // move.  If the head also eats the target (tail stays due to growth) and
  // the new head somehow equals the old tail that is an accepted edge-case.
  for (int i = 0; i < sn_len - 1; i++) {
    if (sn_body_col[i] == nx && sn_body_row[i] == ny) { sn_end_game(); return; }
  }

  // ── 3b. Distraction letter collision → instant game over ──────────────────
  // Checked here, before body moves, so the head cell (nx,ny) is still the
  // incoming position — consistent with the wall and self-collision checks.
  for (int d = 0; d < sn_distract_n; d++) {
    if (sn_distract_col[d] == nx && sn_distract_row[d] == ny) {
      sn_end_game(); return;
    }
  }

  // ── 4. Detect what the new head lands on ──────────────────────────────────
  bool ate_target   = (nx == sn_target_col && ny == sn_target_row);
  bool ate_modifier = (sn_mod_active && nx == sn_mod_col && ny == sn_mod_row);

  // ── 5. Move snake body ────────────────────────────────────────────────────
  // Grow before the memmove so the old tail slot is preserved in the array
  // when ate_target is true (memmove then copies sn_len-1 old segments down,
  // keeping the tail cell occupied).
  if (ate_target && sn_len < SN_MAX_LEN) sn_len++;
  memmove(&sn_body_col[1], &sn_body_col[0], (sn_len - 1) * sizeof(int));
  memmove(&sn_body_row[1], &sn_body_row[0], (sn_len - 1) * sizeof(int));
  sn_body_col[0] = nx;
  sn_body_row[0] = ny;

  // ── 6. Process modifier ────────────────────────────────────────────────────
  if (ate_modifier) {
    sn_mod_active = false;
    if (sn_mod_death_tmr) {
      lv_timer_delete(sn_mod_death_tmr);
      sn_mod_death_tmr = nullptr;
    }
    int min_len = max(1, cfg.sn_snake_size);
    if (sn_mod_ch == '-') {
      // Shrink by 1, floor at snake_size
      if (sn_len > min_len) sn_len--;
    } else {
      // '/' → half length, floor at snake_size
      sn_len = max(min_len, sn_len / 2);
    }
    sn_beep();
    // Restart modifier cycle (10-30 s until next spawn)
    uint32_t next_ms = (uint32_t)(10 + random(21)) * 1000;
    sn_mod_spawn_tmr = lv_timer_create(sn_mod_spawn_cb, next_ms, nullptr);
    lv_timer_set_repeat_count(sn_mod_spawn_tmr, 1);
  }

  // ── 7. Process target letter ──────────────────────────────────────────────
  if (ate_target) {
    sn_score++;
    sn_seq_idx++;

    // Speed ramp: each catch makes the snake a little faster
    if (cfg.sn_speed_change_ms > 0) {
      sn_speed_ms = max(cfg.sn_speed_min_ms,
                        sn_speed_ms - cfg.sn_speed_change_ms);
      if (sn_move_timer) lv_timer_set_period(sn_move_timer, sn_speed_ms);
    }

    // Win tune fires on two independent conditions:
    //   · completed_cycle — Alphabet only, every time 'z' is eaten
    //     (sn_seq_idx % 26 == 0 after incrementing, i.e. seq just crossed a
    //     multiple of 26). Words has no "finished the list" win: the list is
    //     config-driven and simply loops.
    //   · new_high — first time this game the mode's stored high score is
    //     surpassed (!sn_beat_high guard prevents re-firing on every
    //     subsequent catch after the record is broken)
    bool completed_cycle = (sn_mode == GM_MODE_ALPHA && sn_seq_idx % 26 == 0);
    bool new_high        = (!sn_beat_high && sn_score > sn_best());
    if (completed_cycle || new_high) {
      sn_won = true;
      if (new_high) {
        sn_beat_high = true;
        sn_best()    = sn_score;
        save_config();
      }
      tune_play_success();     // async win tune — no separate beep
    } else {
      sn_beep();             // normal catch beep
    }

    // Spawn next target + distractions (full refresh of all letter positions)
    sn_spawn_all_letters();
  }

  // ── 8. Repaint ────────────────────────────────────────────────────────────
  sn_render();
}

// ══════════════════════════════════════════════════════════════════════════════
//  END SNAKE LETTERS
// ══════════════════════════════════════════════════════════════════════════════

// ══════════════════════════════════════════════════════════════════════════════
//  GAME MODE CAROUSEL (app_subphase == 2) — Tennis, Letters Rain and Snake Letters
//
//  Entering either game first offers its modes: one full-screen card per mode,
//  built like an apps carousel card. Arrow zones page it, the centre zone
//  starts the highlighted mode, and a long press goes back to the apps
//  carousel. The centre zone also takes swipes — it clears GESTURE_BUBBLE so
//  the gesture stops there rather than reaching the screen's brightness swipe,
//  and it ignores the CLICKED / LONG_PRESSED that a swipe can still produce
//  (see the ToneQuest notes on the same indev quirks). With a joystick,
//  left/right page and up backs out (joy_nav_update), the button plays
//  (joy_click_dispatch). Cards stay clean: no scores or progress, those belong
//  in the game.
//
//  Each game keeps its own selection (tl_mode, lr_mode, sn_mode), which survives a trip
//  back to the apps carousel, so re-entering lands on the mode last played.
//  apps_idx says which game the carousel belongs to.
// ══════════════════════════════════════════════════════════════════════════════
static void gm_select_build();

// "Math. Right?" mode (Easy / Hard), declared here because the carousel below
// owns the selection; the game itself lives after Fighter Jet.
static int mr_mode = GM_MODE_EASY;

static int &gm_mode()
{
  return apps_idx == 4 ? tl_mode
       : apps_idx == 5 ? lr_mode
       : apps_idx == APP_IDX_MATH ? mr_mode
       : sn_mode;
}

static void gm_start()
{
  if      (apps_idx == 4)            tl_game_start();
  else if (apps_idx == 5)            lr_game_start();
  else if (apps_idx == APP_IDX_MATH) mr_game_start();
  else                               sn_game_start();
}

static void gm_step(int dir)
{
  gm_mode() = (gm_mode() + dir + GM_MODE_COUNT) % GM_MODE_COUNT;
  gm_select_build();
}

// Back out to the apps carousel, on the game's own card
static void gm_back()
{
  app_subphase = 0;
  apps_carousel_build();
}

static void gm_left_cb(lv_event_t *e)
{ if (lv_event_get_code(e) == LV_EVENT_PRESSED) gm_step(-1); }
static void gm_right_cb(lv_event_t *e)
{ if (lv_event_get_code(e) == LV_EVENT_PRESSED) gm_step(+1); }

static void gm_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (lv_indev_get_gesture_dir(lv_indev_active()) != LV_DIR_NONE) return;  // that was a swipe
  gm_start();
}

// Swipe left brings in the next card, swipe right the previous one
static void gm_gesture_cb(lv_event_t * /*e*/)
{
  switch (lv_indev_get_gesture_dir(lv_indev_active())) {
    case LV_DIR_LEFT:  gm_step(+1); break;
    case LV_DIR_RIGHT: gm_step(-1); break;
    default: break;
  }
}

static void gm_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  if (lv_indev_get_gesture_dir(lv_indev_active()) != LV_DIR_NONE) return;  // a swipe, not a hold
  apps_longpress_cb(e);   // app_subphase > 0 → back to the apps carousel
}

static lv_obj_t *gm_zone(int x, int w, lv_event_code_t code, lv_event_cb_t cb)
{
  lv_obj_t *z = lv_obj_create(apps_cont);
  lv_obj_set_size(z, w, 172); lv_obj_set_pos(z, x, 0);
  lv_obj_set_style_bg_opa(z, LV_OPA_TRANSP, 0); lv_obj_set_style_border_width(z, 0, 0);
  lv_obj_set_style_pad_all(z, 0, 0); lv_obj_set_style_radius(z, 0, 0);
  lv_obj_set_scrollable(z, false);
  lv_obj_add_event_cb(z, cb, code, nullptr);
  lv_obj_add_event_cb(z, gm_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
  return z;
}

static void gm_select_build()
{
  if      (apps_idx == 4)            tl_stop();
  else if (apps_idx == 5)            lr_stop();
  else if (apps_idx == APP_IDX_MATH) mr_stop();
  else                               sn_stop();
  lv_obj_clean(apps_cont);
  app_subphase = 2;

  static const struct { const char *glyph; const char *name; const char *tag; }
    rain_cards[GM_MODE_COUNT] = {
      {"abc", "Alphabet", "Catch the Alphabet!"},
      {"cat", "Words",    "Catch the words!"},
    },
    snake_cards[GM_MODE_COUNT] = {
      {"abc", "Alphabet", "Catch the Alphabet!"},
      {"d_g", "Words",    "Fix the words!"},
    },
    tennis_cards[GM_MODE_COUNT] = {
      {":-)", "Easy", "Catch the alphabet!"},
      {";-)", "Hard", "Aim your bounces!"},
    },
    math_cards[GM_MODE_COUNT] = {
      {"1+2", "Easy", "Plus and minus!"},
      {"3x4", "Hard", "Times and divide too!"},
    };
  const int mode = gm_mode();
  const auto &card = apps_idx == 4            ? tennis_cards[mode]
                   : apps_idx == 5            ? rain_cards[mode]
                   : apps_idx == APP_IDX_MATH ? math_cards[mode]
                   :                            snake_cards[mode];

  lv_obj_t *larr = lv_label_create(apps_cont);
  lv_label_set_text(larr, LV_SYMBOL_LEFT);
  lv_obj_set_style_text_font(larr, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_color(larr, lv_color_make(80, 100, 180), 0);
  lv_obj_align(larr, LV_ALIGN_LEFT_MID, 6, 0);

  lv_obj_t *rarr = lv_label_create(apps_cont);
  lv_label_set_text(rarr, LV_SYMBOL_RIGHT);
  lv_obj_set_style_text_font(rarr, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_color(rarr, lv_color_make(80, 100, 180), 0);
  lv_obj_align(rarr, LV_ALIGN_RIGHT_MID, -6, 0);

  lv_obj_t *glyph = lv_label_create(apps_cont);
  lv_label_set_text(glyph, card.glyph);
  lv_obj_set_style_text_font(glyph, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_color(glyph, lv_color_make(100, 220, 255), 0);
  lv_obj_align(glyph, LV_ALIGN_CENTER, 0, -34);

  lv_obj_t *name_lbl = lv_label_create(apps_cont);
  lv_label_set_text(name_lbl, card.name);
  lv_obj_set_style_text_font(name_lbl, &lv_font_montserrat_24, 0);
  lv_obj_set_style_text_color(name_lbl, lv_color_white(), 0);
  lv_obj_align(name_lbl, LV_ALIGN_CENTER, 0, 10);

  lv_obj_t *tag_lbl = lv_label_create(apps_cont);
  lv_label_set_text(tag_lbl, card.tag);
  lv_obj_set_style_text_font(tag_lbl, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(tag_lbl, lv_color_make(100, 180, 100), 0);
  lv_obj_align(tag_lbl, LV_ALIGN_CENTER, 0, 36);

  gm_zone(0,   60,  LV_EVENT_PRESSED, gm_left_cb);
  gm_zone(260, 60,  LV_EVENT_PRESSED, gm_right_cb);
  lv_obj_t *mid = gm_zone(60, 200, LV_EVENT_CLICKED, gm_tap_cb);
  lv_obj_set_gesture_bubble(mid, false);
  lv_obj_add_event_cb(mid, gm_gesture_cb, LV_EVENT_GESTURE, nullptr);

  lv_obj_t *hint = lv_label_create(apps_cont);
  lv_label_set_text(hint, "tap to play  .  hold to go back");
  lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(70, 70, 95), 0);
  lv_obj_set_style_text_opa(hint, LV_OPA_60, 0);
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -18);

  int dot_x0 = ((int)screenWidth - GM_MODE_COUNT * 14) / 2;
  for (int i = 0; i < GM_MODE_COUNT; i++) {
    lv_obj_t *dot = lv_label_create(apps_cont);
    lv_obj_set_style_text_font(dot, &dejavu_mono_14, 0);
    lv_label_set_text(dot, i == mode ? "\xe2\x97\x8f" : "\xe2\x97\x8b");
    lv_obj_set_style_text_color(dot, i == mode ? lv_color_white() : lv_color_make(80, 80, 100), 0);
    lv_obj_set_pos(dot, dot_x0 + i * 14, 156);
  }
}

// ══════════════════════════════════════════════════════════════════════════════
//  END GAME MODE CAROUSEL
// ══════════════════════════════════════════════════════════════════════════════

// ══════════════════════════════════════════════════════════════════════════════
//  BINGO!  (apps_idx == 7)
//
//  A number caller. 1-90 are shuffled once per game (Fisher-Yates) into
//  bn_order[]; each reveal just serves bn_order[bn_count++]. This guarantees
//  no repeats ever, without needing an "already drawn?" check anywhere.
//
//  Screen layout (320×172):
//    A large circle, centred, shows the current number in a very large font.
//    Status bar below: "Previous: X" (left)   "Numbers left: Y" (right)
//
//  Input:
//    Tap anywhere (circle or elsewhere), or tilt left/right → next number
//    Long-press INSIDE the circle  → history popup (all numbers called)
//    Long-press anywhere ELSE      → exit to carousel
//
//  All three build stages are complete:
//    Stage 1 — data model, carousel wiring, static screen
//    Stage 2 — cycle-and-reveal animation (3 amber frames from the remaining
//              pool, then the real number in white), the Bip-Bip-Bip-Bop
//              buzzer (menu_tone_beep ×3 + menu_tone_hi — same tones RPS/Dice
//              use for their own shake-then-reveal), and tilt-left/right
//              input via Bingo's own gyro timer
//    Stage 3 — history popup: long-press inside the circle shows every
//              number called so far in call order. Tap dismisses back to
//              the game exactly where it was (no reveal is triggered);
//              long-press on the popup exits to the carousel — the same
//              tap/long-press convention every other popup here already uses.
// ══════════════════════════════════════════════════════════════════════════════

#define BN_TOTAL        90     // numbers 1..90
#define BN_CIRCLE_SIZE  140    // px, diameter
#define BN_CIRCLE_Y       4    // px, top offset within apps_cont
#define BN_STATUS_Y     148    // px, matches the status-bar row used by Tennis/Rain/Snake
#define BN_ANIM_STEP_MS 250    // ms per cycling/reveal frame — matches RPS's shake-then-reveal tempo
#define BN_GYRO_HI      1.0f   // |accelY| to trigger a tilt reveal
#define BN_GYRO_LO      0.4f   // must fall back under this to re-arm (avoids spam while held)

static int  bn_order[BN_TOTAL];   // shuffled 1..90, filled fresh each game
static int  bn_count      = 0;    // how many numbers have been called so far
static bool bn_running    = false;
static bool bn_animating  = false;  // true while the cycle-and-reveal timer is running
static int  bn_anim_step  = 0;      // 0-2 = cycling frames, 3 = final reveal
static bool bn_gyro_armed = true;   // hysteresis latch for tilt-to-reveal

static lv_obj_t   *bn_circle     = nullptr;   // circular number display
static lv_obj_t   *bn_num_lbl    = nullptr;   // number label inside the circle
static lv_obj_t   *bn_prev_lbl   = nullptr;   // status bar — left  ("Previous: X")
static lv_obj_t   *bn_left_lbl   = nullptr;   // status bar — right ("Numbers left: Y")
static lv_obj_t   *bn_pop        = nullptr;   // history popup (long-press inside the circle)
static lv_timer_t *bn_anim_timer = nullptr;
static lv_timer_t *bn_gyro_timer = nullptr;

// ── Shuffle 1..90 into bn_order[] (Fisher-Yates, O(n)) ────────────────────────
static void bn_shuffle()
{
  for (int i = 0; i < BN_TOTAL; i++) bn_order[i] = i + 1;
  for (int i = BN_TOTAL - 1; i > 0; i--) {
    int j = random(i + 1);
    int t = bn_order[i]; bn_order[i] = bn_order[j]; bn_order[j] = t;
  }
}

// ── Refresh the status bar from bn_count ──────────────────────────────────────
static void bn_status_refresh()
{
  if (!bn_prev_lbl || !bn_left_lbl) return;
  if (bn_count >= 2)
    lv_label_set_text_fmt(bn_prev_lbl, "Previous: %d", bn_order[bn_count - 2]);
  else
    lv_label_set_text(bn_prev_lbl, "Previous: -");
  lv_label_set_text_fmt(bn_left_lbl, "Numbers left: %d", BN_TOTAL - bn_count);
}

// ── Reveal animation tick: 3 cycling frames (amber) → final number (white) ───
// Mirrors RPS's shake-then-reveal timer: menu_tone_beep() on each cycling
// frame, menu_tone_hi() on the final reveal — the same "Bip-Bip-Bip-Bop"
// pattern and 250ms/step tempo RPS uses for its own countdown-then-reveal.
static void bn_anim_tick_cb(lv_timer_t *t)
{
  if (!bn_num_lbl) { lv_timer_delete(t); bn_anim_timer = nullptr; bn_animating = false; return; }

  if (bn_anim_step < 3) {
    // Peek a random number from the still-remaining pool (cosmetic only —
    // doesn't consume it; the real draw is fixed by bn_shuffle() up front).
    int remaining = BN_TOTAL - bn_count;               // always >= 1 while animating
    int peek = bn_order[bn_count + random(remaining)];
    lv_obj_set_style_text_color(bn_num_lbl, lv_color_make(255, 210, 60), 0);
    lv_label_set_text_fmt(bn_num_lbl, "%d", peek);
    menu_tone_beep();                                    // Bip
    bn_anim_step++;
  } else {
    lv_obj_set_style_text_color(bn_num_lbl, lv_color_white(), 0);
    lv_label_set_text_fmt(bn_num_lbl, "%d", bn_order[bn_count]);
    bn_count++;
    bn_status_refresh();
    menu_tone_hi();                                      // Bop
    lv_timer_delete(t);
    bn_anim_timer = nullptr;
    bn_animating  = false;
    if (bn_count >= BN_TOTAL) tune_play_success();          // full house
  }
}

// ── Trigger a reveal — tap, circle tap, and tilt all funnel through here ─────
static void bn_start_reveal()
{
  if (!bn_running || bn_animating || bn_pop || bn_count >= BN_TOTAL) return;
  bn_animating  = true;
  bn_anim_step  = 0;
  bn_anim_timer = lv_timer_create(bn_anim_tick_cb, BN_ANIM_STEP_MS, nullptr);
}

// ── Tap handler shared by the full-screen zone AND the circle itself ─────────
static void bn_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  bn_start_reveal();
}

// ── History popup: shows every number called so far, in call order ──────────
// Same visual chrome as the other games' pause popups, just sized bigger to
// fit a grid of up to 90 numbers at a comfortably readable size. Tap dismisses and returns
// to the game exactly where it was — no reveal is triggered. Long-press
// exits to the carousel (mirrors sn_pause_longpress_cb / tl_pause_longpress_cb).
static void bn_pop_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (bn_pop) { lv_obj_delete(bn_pop); bn_pop = nullptr; }
}

static void bn_pop_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  lv_indev_wait_release(lv_indev_active());
  bn_stop();                 // bn_pop = nullptr; apps_carousel_build() reaps the popup below
  app_subphase = 0;
  apps_carousel_build();
}

static void bn_show_history_popup()
{
  if (!apps_cont || bn_pop) return;

  lv_obj_t *pop = lv_obj_create(apps_cont);
  bn_pop = pop;
  lv_obj_set_size(pop, 308, 168);
  lv_obj_align(pop, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(pop, lv_color_make(10, 14, 34), 0);
  lv_obj_set_style_bg_opa(pop, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(pop, lv_color_make(120, 160, 220), 0);
  lv_obj_set_style_border_width(pop, 2, 0);
  lv_obj_set_style_radius(pop, 8, 0);
  lv_obj_set_style_pad_all(pop, 3, 0);
  lv_obj_set_scrollable(pop, false);
  lv_obj_add_event_cb(pop, bn_pop_tap_cb,       LV_EVENT_CLICKED,      nullptr);
  lv_obj_add_event_cb(pop, bn_pop_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);

  // Title
  lv_obj_t *title = lv_label_create(pop);
  lv_label_set_text_fmt(title, "Called: %d / %d", bn_count, BN_TOTAL);
  lv_obj_set_style_text_color(title, lv_color_make(160, 200, 255), 0);
  lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 2);

  // Grid of called numbers, in the order they were drawn. dejavu_mono_14 is
  // an 8×16px cell (same font Tennis/Rain/Snake use for their game fields),
  // so at "NN " per number (24px) it packs 12 per row — 8 rows covers the
  // full 90-number worst case with room to spare in the enlarged popup.
  lv_obj_t *grid = lv_label_create(pop);
  lv_obj_set_style_text_font(grid, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(grid, lv_color_white(), 0);
  lv_obj_set_style_text_align(grid, LV_TEXT_ALIGN_LEFT, 0);
  lv_label_set_long_mode(grid, LV_LABEL_LONG_MODE_WRAP);
  lv_obj_set_width(grid, 296);
  lv_obj_align(grid, LV_ALIGN_TOP_LEFT, 6, 20);

  if (bn_count == 0) {
    lv_label_set_text(grid, "(none yet)");
  } else {
    // "NN " per number, zero-padded for a clean grid — worst case 90 * 3 + 1
    static char buf[BN_TOTAL * 3 + 1];
    int pos = 0;
    for (int i = 0; i < bn_count; i++)
      pos += snprintf(buf + pos, sizeof(buf) - pos, "%02d ", bn_order[i]);
    if (pos > 0) buf[pos - 1] = '\0';   // trim the trailing space
    lv_label_set_text(grid, buf);
  }

  // Hint — kept small (dejavu_mono_8) so it doesn't eat into the grid's
  // vertical budget now that the numbers themselves are the larger font.
  lv_obj_t *hint = lv_label_create(pop);
  lv_label_set_text(hint, "tap: back . hold: exit");
  lv_obj_set_style_text_font(hint, &dejavu_mono_8, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(80, 80, 120), 0);
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -2);
}

// ── Circle long-press: opens the history popup above ──────────────────────────
static void bn_circle_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  if (bn_animating || bn_pop) return;   // ignore mid-animation or if already open
  lv_indev_wait_release(lv_indev_active());
  bn_show_history_popup();
}

// ── Tilt left/right → trigger a reveal (own 150ms gyro timer) ────────────────
// Hysteresis: must cross BN_GYRO_HI to fire, then fall back under BN_GYRO_LO
// before it can fire again, so holding the device tilted doesn't spam-generate.
static void bn_gyro_tick_cb(lv_timer_t * /*t*/)
{
  if (!imuReady || !bn_running || !apps_cont) return;

  imu.update();
  imu.getAccel(&accelData); BOARD_IMU_REMAP(accelData);
  float y = accelData.accelY;

  if (bn_gyro_armed && fabsf(y) > BN_GYRO_HI) {
    bn_gyro_armed = false;
    bn_start_reveal();
  } else if (!bn_gyro_armed && fabsf(y) < BN_GYRO_LO) {
    bn_gyro_armed = true;
  }
}

// ── Stop all Bingo timers ─────────────────────────────────────────────────────
static void bn_stop_timers()
{
  if (bn_anim_timer) { lv_timer_delete(bn_anim_timer); bn_anim_timer = nullptr; }
  if (bn_gyro_timer) { lv_timer_delete(bn_gyro_timer); bn_gyro_timer = nullptr; }
}

// ── Stop Bingo (called from apps_close / apps_longpress_cb) ───────────────────
static void bn_stop()
{
  bn_running    = false;
  bn_animating  = false;
  bn_gyro_armed = true;
  bn_stop_timers();
  bn_circle    = nullptr;
  bn_num_lbl   = nullptr;
  bn_prev_lbl  = nullptr;
  bn_left_lbl  = nullptr;
  bn_pop       = nullptr;
}

// ── Start / restart Bingo ──────────────────────────────────────────────────────
static void bn_game_start()
{
  bn_stop_timers();             // clear any leftover timer from a prior game
  bn_shuffle();
  bn_count      = 0;
  bn_animating  = false;
  bn_anim_step  = 0;
  bn_gyro_armed = true;

  lv_obj_clean(apps_cont);
  app_subphase = 1;

  // Full-screen tap zone FIRST (bottom of the z-order) so the circle, added
  // right after it, sits on top and can intercept its own tap/long-press —
  // same "layer a smaller zone on top of app_tapzone" trick, just inverted
  // from how the pause popups sit on top of the field in the other games.
  app_tapzone(apps_cont, bn_tap_cb);

  // Circle — very large font, centred above the status bar
  bn_circle = lv_obj_create(apps_cont);
  lv_obj_set_size(bn_circle, BN_CIRCLE_SIZE, BN_CIRCLE_SIZE);
  lv_obj_align(bn_circle, LV_ALIGN_TOP_MID, 0, BN_CIRCLE_Y);
  lv_obj_set_style_radius(bn_circle, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(bn_circle, lv_color_make(20, 25, 45), 0);
  lv_obj_set_style_bg_opa(bn_circle, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(bn_circle, 3, 0);
  lv_obj_set_style_border_color(bn_circle, lv_color_make(80, 100, 180), 0);
  lv_obj_set_style_pad_all(bn_circle, 0, 0);
  lv_obj_set_scrollable(bn_circle, false);
  lv_obj_add_event_cb(bn_circle, bn_tap_cb, LV_EVENT_CLICKED, nullptr);
  lv_obj_add_event_cb(bn_circle, bn_circle_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);

  bn_num_lbl = lv_label_create(bn_circle);
  lv_obj_set_style_text_font(bn_num_lbl, &montserrat_96, 0);
  lv_obj_set_style_text_color(bn_num_lbl, lv_color_white(), 0);
  lv_label_set_text(bn_num_lbl, "0");   // neutral placeholder — not a real ball
  lv_obj_align(bn_num_lbl, LV_ALIGN_CENTER, 0, 0);

  // Status bar: Previous (left)  /  Numbers left (right)
  bn_prev_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(bn_prev_lbl, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(bn_prev_lbl, lv_color_make(180, 180, 100), 0);
  lv_obj_set_style_text_align(bn_prev_lbl, LV_TEXT_ALIGN_LEFT, 0);
  lv_obj_set_pos(bn_prev_lbl, 4, BN_STATUS_Y);
  lv_obj_set_size(bn_prev_lbl, 160, 16);

  bn_left_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(bn_left_lbl, &dejavu_mono_14, 0);
  lv_obj_set_style_text_color(bn_left_lbl, lv_color_make(180, 180, 100), 0);
  lv_obj_set_style_text_align(bn_left_lbl, LV_TEXT_ALIGN_RIGHT, 0);
  lv_obj_set_pos(bn_left_lbl, 156, BN_STATUS_Y);
  lv_obj_set_size(bn_left_lbl, 160, 16);

  bn_status_refresh();
  bn_running = true;
  if (imuReady)
    bn_gyro_timer = lv_timer_create(bn_gyro_tick_cb, 150, nullptr);
}

// ══════════════════════════════════════════════════════════════════════════════
//  END BINGO!
// ══════════════════════════════════════════════════════════════════════════════

// ══════════════════════════════════════════════════════════════════════════════
//  TONEQUEST  (apps_idx == 8)
//
//  A Simon-says tone-memory game, ported from the Arduino original
//  (github.com/andreimagic/ToneQuest_Game) where a joystick picked the four
//  directions and four LEDs echoed them. Here the joystick is the IMU and the
//  LEDs are four "sunset" domes that rise from the screen edges — but the
//  direction→tone table is the original one, note for note:
//
//      UP = D4 (294 Hz)   DOWN = C4 (262 Hz)
//      LEFT = E4 (330 Hz) RIGHT = F4 (349 Hz)
//
//  Screen layout (320×172), everything above the status bar:
//
//    ┌──────────── ▄▄▄▄▄ ─────────────┐   ← UP dome (amber)
//    │ ▌                            ▐ │
//    │ ▌LEFT          ○      RIGHT  ▐ │   ← target ring + ball
//    │ ▌(green)              (blue) ▐ │
//    ├──────────── ▀▀▀▀▀ ─────────────┤   ← DOWN dome (rose), y = 146
//    │ Level: 3                Best: 7│   ← status bar, y = 148
//    └────────────────────────────────┘
//
//  Two input modes, picked at game start from imuReady:
//    TILT  — the ball is a bubble level. Roll it into a wall to answer.
//    SWIPE — no accelerometer (every S3, and a C6 whose QMI8658 went missing).
//            Four-way swipes answer instead, and the ball flies to the wall it
//            was sent to so the screen still reads the same. LVGL delivers at
//            most one gesture per press, so a swipe is inherently one move and
//            the whole spring-return dance below is simply not needed.
//
//  Phases:
//    LEVEL — a bubble-level gate. The ball tracks tilt; hold it inside the
//            ring for TQ_LEVEL_HOLD_MS and the round begins. This is also
//            what re-centres the player's wrist before every new game.
//            In swipe mode there is nothing to level, so it is a tap gate.
//    DEMO  — the sequence plays back: each step lights its dome (fading out
//            like a sunset) and sounds its tone. Input is ignored throughout.
//    INPUT — roll the ball into each edge in the order just shown. A correct
//            full sequence advances the level and adds one move; a wrong edge
//            ends the game.
//
//  The pattern is generated once per game and only ever revealed a prefix at a
//  time (level + start_moves - 1 steps), exactly as the Arduino original did —
//  so every level is the previous one plus one new move, never a reshuffle.
//
//  There is no win state: the game runs until a mistake. The score is the
//  level reached, and the best is persisted to config.ini under [tonequest].
// ══════════════════════════════════════════════════════════════════════════════

// Round board: the field is the whole 466 px disc — the ball rolls inside a
// circle of radius TQ_RF and the four domes sit on its rim at the compass
// points. LCD boards: the original 320x146 rectangle, unchanged.
#define TQ_FIELD_W       RUI(320, DISP_H_RES)   // px — full screen width
#define TQ_FIELD_H       RUI(146, DISP_V_RES)   // px — playfield height; the status bar owns the rest
#define TQ_STATUS_Y      148   // px — matches Tennis/Rain/Snake/Bingo (LCD only)
#define TQ_CX            (TQ_FIELD_W / 2)   // 160
#define TQ_CY            (TQ_FIELD_H / 2)   // 73
#define TQ_RF            (TQ_CX - 6)        // round: radius of the circular wall
#define TQ_BALL_D        RUI(14, 20)   // px, diameter
#define TQ_RING_D        RUI(44, 62)   // px, diameter — 15 px of slack around the ball
#define TQ_DOME_R        RUI(50, 92)   // px — radius of the edge domes (half is clipped away)
#define TQ_EDGE_TOL      RUI(6, 8)     // px from the wall that still counts as touching it
#define TQ_HOME_F      0.45f  // fraction of full tilt to fall back inside to re-arm
#define TQ_POLL_MS        40   // ms — IMU/ball tick, ~25 fps
#define TQ_SMOOTH       0.35f  // ball follow factor per tick (1.0 = no smoothing)
#define TQ_LEVEL_HOLD_MS 700   // ms the ball must sit in the ring to start a round
#define TQ_LEAD_IN_MS    600   // ms of quiet before a sequence plays back
#define TQ_NEXT_LEVEL_MS 1500  // ms between the win tune and the next playback
#define TQ_MAX_MOVES      64   // sequence buffer; the level counter keeps rising past it

// Travel from centre to wall, in px, for each axis. The two differ because the
// playfield does, and using one gain for both would make the side walls need
// three times the tilt the top and bottom do.
#define TQ_SPAN_X        (RUI(TQ_CX, TQ_RF) - TQ_BALL_D / 2)   // 153 (round: 217)
#define TQ_SPAN_Y        (RUI(TQ_CY, TQ_RF) - TQ_BALL_D / 2)   // 66  (round: 217)

enum { TQ_UP = 0, TQ_DOWN, TQ_LEFT, TQ_RIGHT };
enum { TQ_P_LEVEL = 0, TQ_P_DEMO, TQ_P_INPUT, TQ_P_OVER };

// Direction → tone. The original ToneQuest table, unchanged.
static const uint16_t TQ_TONE[4] = { NOTE_D4, NOTE_C4, NOTE_E4, NOTE_F4 };

// Direction → dome hue. The gradient always runs white-hot at the wall to this
// colour at the dome's crown, which is what gives the sunset read.
static const uint8_t TQ_HUE[4][3] = {
  {255, 150,  20},   // UP    — amber
  {235,  60, 140},   // DOWN  — rose
  { 50, 200, 110},   // LEFT  — green
  { 50, 140, 255},   // RIGHT — blue
};

static int  tq_pattern[TQ_MAX_MOVES];   // the full sequence, drawn once per game
static int  tq_level      = 1;          // current level == current score
static int  tq_moves      = 4;          // steps revealed this level
static int  tq_step       = 0;          // how many the player has repeated correctly
static int  tq_demo_i     = 0;          // playback cursor
static bool tq_demo_lit   = false;      // playback is mid-flash rather than mid-gap
static int  tq_phase      = TQ_P_LEVEL;
static bool tq_running    = false;
static bool tq_swipe_mode = false;      // no IMU: gestures drive the game
static bool tq_armed      = false;      // ball has returned home; next wall counts
static bool tq_beat_high  = false;      // this run set a new record
static uint32_t tq_hold_t0 = 0;         // millis() the ball entered the ring, 0 = outside

static float tq_bx = TQ_CX, tq_by = TQ_CY;   // ball centre, px
static int   tq_ball_ix = -1, tq_ball_iy = -1;  // last position actually pushed to LVGL
static int   tq_ball_tint = -1;                 // last ball colour applied
static int   tq_ring_tint = -1;                 // last ring colour applied

static lv_obj_t   *tq_dome[4]   = { nullptr, nullptr, nullptr, nullptr };
static lv_obj_t   *tq_ring      = nullptr;
static lv_obj_t   *tq_ball      = nullptr;
static lv_obj_t   *tq_note      = nullptr;   // "Level the device" sub-note
static lv_obj_t   *tq_lvl_lbl   = nullptr;   // status bar — left
static lv_obj_t   *tq_hi_lbl    = nullptr;   // status bar — right
static lv_obj_t   *tq_pop       = nullptr;   // game-over popup
static lv_timer_t *tq_poll_timer = nullptr;  // IMU + ball
static lv_timer_t *tq_demo_timer = nullptr;  // sequence playback
static lv_timer_t *tq_step_timer = nullptr;  // one-shot: win / lose / next level
static lv_timer_t *tq_tone_timer = nullptr;  // one-shot: silence an input flash

static void tq_start_round(void);
static void tq_show_popup(void);
static void tq_poll_cb(lv_timer_t *t);
static void tq_input(int dir);

// ── Buzzer: the tune player's own primitives, driven a note at a time ────────
// menu_tone() blocks for the length of the note, which would hold the flash off
// screen until the tone had already finished. These let the dome and its tone
// start together and be stopped by whatever timer owns the beat.
static void tq_buzz_on(int freq)
{
  if (!cfg.menu_sounds) return;
  BOARD_BUZZER_FREQ(freq);
  BOARD_BUZZER_WRITE(96);
}

static void tq_buzz_off()
{
  BOARD_BUZZER_WRITE(0);
  BOARD_BUZZER_FREQ(2000);   // restore alarm freq
}

static void tq_tone_off_cb(lv_timer_t *t)
{
  lv_timer_delete(t);
  tq_tone_timer = nullptr;
  tq_buzz_off();
}

// ── Swipe mode: throw the ball at the wall and let it come back ──────────────
// The ball has no tilt to follow here, so without this it would sit inert in
// the middle and the game would lose the thing that makes it look like itself.
// One animation with a reverse leg covers out-and-back in exactly the flash
// length, so the ball lands as the dome peaks and is home as the tone ends.
static void tq_ball_fly(int dir)
{
  if (!tq_ball) return;

  const bool vertical = (dir == TQ_UP || dir == TQ_DOWN);
  const int  home     = vertical ? TQ_CY - TQ_BALL_D / 2 : TQ_CX - TQ_BALL_D / 2;
  int        wall;   // home ± the axis' travel: the rectangle's edge, or the disc's rim
  if (vertical) wall = (dir == TQ_UP)   ? home - TQ_SPAN_Y : home + TQ_SPAN_Y;
  else          wall = (dir == TQ_LEFT) ? home - TQ_SPAN_X : home + TQ_SPAN_X;

  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, tq_ball);
  if (vertical)
    lv_anim_set_exec_cb(&a, [](void *o, int32_t v) { lv_obj_set_y((lv_obj_t *)o, v); });
  else
    lv_anim_set_exec_cb(&a, [](void *o, int32_t v) { lv_obj_set_x((lv_obj_t *)o, v); });
  lv_anim_set_values(&a, home, wall);
  lv_anim_set_duration(&a, cfg.tq_flash_ms / 2);
  lv_anim_set_reverse_duration(&a, cfg.tq_flash_ms / 2);
  lv_anim_start(&a);
}

// ── Light one dome and fade it out over the length of its tone ───────────────
// lv_anim_start() drops any animation already running on the same var+exec
// pair, so re-flashing an edge before its fade has finished simply restarts it.
static void tq_flash(int dir)
{
  if (dir < 0 || dir > 3 || !tq_dome[dir]) return;
  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, tq_dome[dir]);
  lv_anim_set_exec_cb(&a, [](void *obj, int32_t v) {
    lv_obj_set_style_bg_opa((lv_obj_t *)obj, (lv_opa_t)v, 0);
  });
  lv_anim_set_values(&a, LV_OPA_COVER, LV_OPA_TRANSP);
  lv_anim_set_duration(&a, cfg.tq_flash_ms);
  lv_anim_start(&a);

  // Playback and input both come through here, so this one line gives the
  // swipe build a moving ball in both phases.
  if (tq_swipe_mode) tq_ball_fly(dir);
}

// ── Status bar ───────────────────────────────────────────────────────────────
static void tq_status_refresh()
{
  if (tq_lvl_lbl) lv_label_set_text_fmt(tq_lvl_lbl, "Level: %d", tq_level);
  if (tq_hi_lbl)  lv_label_set_text_fmt(tq_hi_lbl,  "Best: %d",  cfg.tq_high_score);
}

// ── Timers ───────────────────────────────────────────────────────────────────
static void tq_stop_timers()
{
  if (tq_poll_timer) { lv_timer_delete(tq_poll_timer); tq_poll_timer = nullptr; }
  if (tq_demo_timer) { lv_timer_delete(tq_demo_timer); tq_demo_timer = nullptr; }
  if (tq_step_timer) { lv_timer_delete(tq_step_timer); tq_step_timer = nullptr; }
  if (tq_tone_timer) { lv_timer_delete(tq_tone_timer); tq_tone_timer = nullptr; }
}

// ── Stop ToneQuest (called from apps_close / apps_longpress_cb) ──────────────
static void tq_stop()
{
  BOARD_SPEAKER_HOLD(false);
  bool was_running = tq_running;
  tq_running    = false;
  tq_swipe_mode = false;
  tq_phase      = TQ_P_LEVEL;
  tq_stop_timers();
  // tune_stop(), not tq_buzz_off(): a level-clear or game-over melody runs on
  // the shared tune_timer, which outlives this game. Muting the pin alone
  // leaves that timer sounding the next note — over the carousel, and at the
  // 2000 Hz tq_buzz_off() restores. Same call tl_stop/lr_stop/sn_stop make.
  if (was_running) tune_stop();
  tq_ring    = nullptr;
  tq_ball    = nullptr;
  tq_note    = nullptr;
  tq_lvl_lbl = nullptr;
  tq_hi_lbl  = nullptr;
  tq_pop     = nullptr;
  for (int i = 0; i < 4; i++) tq_dome[i] = nullptr;
}

// ── Playback ─────────────────────────────────────────────────────────────────
// One repeating timer alternating flash and gap, re-periodised on every tick.
// tq_demo_lit says which half of the beat just ended.
static void tq_demo_tick_cb(lv_timer_t *t)
{
  if (!tq_running || !apps_cont) { lv_timer_delete(t); tq_demo_timer = nullptr; return; }

  if (tq_demo_lit) {
    // Flash just ended — silence it and open the gap before the next step.
    tq_buzz_off();
    tq_demo_lit = false;
    tq_demo_i++;
    if (tq_demo_i >= tq_moves) {          // whole sequence shown — hand over
      lv_timer_delete(t);
      tq_demo_timer = nullptr;
      tq_phase      = TQ_P_INPUT;
      tq_step       = 0;
      tq_armed      = false;              // come home first, then play
      return;
    }
    lv_timer_set_period(t, cfg.tq_gap_ms);
  } else {
    tq_flash(tq_pattern[tq_demo_i]);
    tq_buzz_on(TQ_TONE[tq_pattern[tq_demo_i]]);
    tq_demo_lit = true;
    lv_timer_set_period(t, cfg.tq_flash_ms);
  }
}

// ── Start a round: reveal this level's prefix of the pattern ─────────────────
static void tq_start_round()
{
  if (!tq_running) return;
  tq_moves    = min(TQ_MAX_MOVES, cfg.tq_start_moves + tq_level - 1);
  tq_demo_i   = 0;
  tq_demo_lit = false;
  tq_phase    = TQ_P_DEMO;
  // tq_input() drops the ball timer on the move that ends a level, so the
  // player cannot keep nudging the ball into walls while the round is being
  // judged. Every round therefore has to put it back.
  if (game_steering_ready() && !tq_poll_timer)
    tq_poll_timer = lv_timer_create(tq_poll_cb, TQ_POLL_MS, nullptr);
  if (tq_note) lv_obj_set_hidden(tq_note, true);
  tq_status_refresh();
  if (tq_demo_timer) lv_timer_delete(tq_demo_timer);
  tq_demo_timer = lv_timer_create(tq_demo_tick_cb, TQ_LEAD_IN_MS, nullptr);
}

// ── Deferred: next level's playback, after the win tune has had the buzzer ───
static void tq_next_level_cb(lv_timer_t *t)
{
  lv_timer_delete(t);
  tq_step_timer = nullptr;
  tq_start_round();
}

// ── Deferred: level cleared ──────────────────────────────────────────────────
// Runs one flash-length after the final correct move so the move's own tone is
// heard in full before tune_play_success() takes the buzzer over.
static void tq_win_cb(lv_timer_t *t)
{
  lv_timer_delete(t);
  tq_step_timer = nullptr;
  if (!tq_running) return;

  if (tq_tone_timer) { lv_timer_delete(tq_tone_timer); tq_tone_timer = nullptr; }
  tq_buzz_off();
  tune_play_success();

  tq_level++;
  if (tq_level - 1 > cfg.tq_high_score) {   // the level just cleared is the score
    cfg.tq_high_score = tq_level - 1;
    tq_beat_high      = true;
    save_config();
  }
  tq_status_refresh();

  tq_step_timer = lv_timer_create(tq_next_level_cb, TQ_NEXT_LEVEL_MS, nullptr);
  lv_timer_set_repeat_count(tq_step_timer, 1);
}

// ── Deferred: wrong edge ─────────────────────────────────────────────────────
static void tq_lose_cb(lv_timer_t *t)
{
  lv_timer_delete(t);
  tq_step_timer = nullptr;
  if (!tq_running) return;

  if (tq_tone_timer) { lv_timer_delete(tq_tone_timer); tq_tone_timer = nullptr; }
  tq_buzz_off();
  tune_play_failure();
  tq_show_popup();
}

// ── A wall was touched: sound it, then judge it ──────────────────────────────
static void tq_input(int dir)
{
  tq_flash(dir);
  tq_buzz_on(TQ_TONE[dir]);
  if (tq_tone_timer) lv_timer_delete(tq_tone_timer);
  tq_tone_timer = lv_timer_create(tq_tone_off_cb, cfg.tq_flash_ms, nullptr);
  lv_timer_set_repeat_count(tq_tone_timer, 1);

  const bool correct = (dir == tq_pattern[tq_step]);
  if (correct && tq_step + 1 < tq_moves) { tq_step++; return; }

  // Either the sequence is complete or the run is over — in both cases input
  // stops here and a deferred beat decides what happens, so the move the player
  // just made still gets its own tone and fade first.
  tq_phase = TQ_P_OVER;
  if (tq_poll_timer) { lv_timer_delete(tq_poll_timer); tq_poll_timer = nullptr; }
  if (tq_step_timer)   lv_timer_delete(tq_step_timer);
  tq_step_timer = lv_timer_create(correct ? tq_win_cb : tq_lose_cb,
                                  cfg.tq_flash_ms + 150, nullptr);
  lv_timer_set_repeat_count(tq_step_timer, 1);
}

// ── Ball tint helpers — only touch the style when the state actually changes,
//    since every setter invalidates and this runs 25 times a second ──────────
static void tq_set_ball_tint(int tint)
{
  if (tint == tq_ball_tint || !tq_ball) return;
  tq_ball_tint = tint;
  // 0 = home/armed (white), 1 = away and not yet re-armed (dim)
  lv_obj_set_style_bg_color(tq_ball,
    tint ? lv_color_make(110, 118, 150) : lv_color_white(), 0);
}

static void tq_set_ring_tint(int tint)
{
  if (tint == tq_ring_tint || !tq_ring) return;
  tq_ring_tint = tint;
  // 0 = idle (blue), 1 = ball settled inside, levelling (green)
  lv_obj_set_style_border_color(tq_ring,
    tint ? lv_color_make(80, 220, 120) : lv_color_make(80, 100, 180), 0);
}

// ── Ball / IMU tick ──────────────────────────────────────────────────────────
// Bubble-level mapping, with the axis signs every other tilt game in this
// sketch already uses: accelY > 0 pushes left, accelX > 0 pushes down. Tilting
// to the stop (tilt_percent of 1 g) puts the ball exactly against the wall.
static void tq_poll_cb(lv_timer_t * /*t*/)
{
  if (!tq_running || !apps_cont || !tq_ball) return;

  float tx, ty;   // where the ball is being asked to go, in field pixels

#if BOARD_HAS_JOYSTICK
  if (joy_active()) {
    // Position control, identical in shape to the tilt mapping below: the
    // deflection substitutes for the tilt angle, and joy_x()/joy_y() already
    // saturate at ±1 on reaching the configured edge threshold, so that
    // threshold does for the stick exactly what tq_tilt_percent does for the
    // IMU — the ball meets a wall only at (near) full deflection. Everything
    // past this point — TQ_SMOOTH, the clamp, the levelling gate, the edge
    // tolerance and the re-arm — is the shared code path, untouched.
    tx = (float)TQ_CX + joy_x() * (float)TQ_SPAN_X;
    ty = (float)TQ_CY - joy_y() * (float)TQ_SPAN_Y;
  } else
#endif
  {
    if (!imuReady) return;

    imu.update();
    imu.getAccel(&accelData); BOARD_IMU_REMAP(accelData);

    const float full = (float)cfg.tq_tilt_percent / 100.0f;
    tx = (float)TQ_CX - (accelData.accelY / full) * (float)TQ_SPAN_X;
    ty = (float)TQ_CY + (accelData.accelX / full) * (float)TQ_SPAN_Y;
  }

  tq_bx += (tx - tq_bx) * TQ_SMOOTH;
  tq_by += (ty - tq_by) * TQ_SMOOTH;

  const float r = TQ_BALL_D / 2.0f;
#if BOARD_ROUND_UI
  // Round field: keep the ball inside the circular wall
  {
    const float ox = tq_bx - (float)TQ_CX, oy = tq_by - (float)TQ_CY;
    const float lim = (float)TQ_RF - r;
    const float dd  = ox * ox + oy * oy;
    if (dd > lim * lim) {
      const float k = lim / sqrtf(dd);
      tq_bx = (float)TQ_CX + ox * k;
      tq_by = (float)TQ_CY + oy * k;
    }
  }
#else
  if (tq_bx < r)                    tq_bx = r;
  if (tq_bx > TQ_FIELD_W - r)       tq_bx = TQ_FIELD_W - r;
  if (tq_by < r)                    tq_by = r;
  if (tq_by > TQ_FIELD_H - r)       tq_by = TQ_FIELD_H - r;
#endif

  const int ix = (int)(tq_bx - r);
  const int iy = (int)(tq_by - r);
  if (ix != tq_ball_ix || iy != tq_ball_iy) {
    tq_ball_ix = ix; tq_ball_iy = iy;
    lv_obj_set_pos(tq_ball, ix, iy);
  }

  const float dx = tq_bx - (float)TQ_CX;
  const float dy = tq_by - (float)TQ_CY;
  const float d2 = dx * dx + dy * dy;

  // Displacement as a fraction of each axis' own travel. The playfield is
  // twice as wide as it is tall, so a plain pixel radius would mean two
  // different amounts of wrist depending on which way you tilted.
  const float nx = dx / (float)TQ_SPAN_X;   // -1..1
  const float ny = dy / (float)TQ_SPAN_Y;

  // ── Levelling gate ────────────────────────────────────────────────────────
  if (tq_phase == TQ_P_LEVEL) {
    const float inner = (TQ_RING_D - TQ_BALL_D) / 2.0f;   // ball fully inside the ring
    if (d2 <= inner * inner) {
      if (tq_hold_t0 == 0) tq_hold_t0 = millis();
      tq_set_ring_tint(1);
      if (millis() - tq_hold_t0 >= TQ_LEVEL_HOLD_MS) {
        tq_hold_t0 = 0;
        tq_set_ring_tint(0);
        tq_start_round();
      }
    } else {
      tq_hold_t0 = 0;
      tq_set_ring_tint(0);
    }
    return;
  }

  if (tq_phase != TQ_P_INPUT) return;

  // ── Spring return ─────────────────────────────────────────────────────────
  // The original's joystick recentred itself between moves. Here the player
  // has to bring the ball home before the next wall counts, which is also what
  // stops one long sweep from registering two edges.
  if (!tq_armed) {
    tq_set_ball_tint(1);
    if (nx * nx + ny * ny <= TQ_HOME_F * TQ_HOME_F) {
      tq_armed = true;
      tq_set_ball_tint(0);
    }
    return;
  }
  tq_set_ball_tint(0);

  // Dominant axis wins, so a corner resolves to one edge rather than whichever
  // happens to be tested first (same rule Snake Letters uses for its heading).
  int hit = -1;
#if BOARD_ROUND_UI
  // Round: the wall is the rim. Touching it anywhere counts, and the dominant
  // axis picks which of the four domes that was.
  if (d2 >= ((float)TQ_RF - r - TQ_EDGE_TOL) * ((float)TQ_RF - r - TQ_EDGE_TOL)) {
    if (fabsf(ny) >= fabsf(nx)) hit = (ny < 0) ? TQ_UP   : TQ_DOWN;
    else                        hit = (nx < 0) ? TQ_LEFT : TQ_RIGHT;
  }
#else
  if (fabsf(ny) >= fabsf(nx)) {
    if      (tq_by <= r + TQ_EDGE_TOL)                hit = TQ_UP;
    else if (tq_by >= TQ_FIELD_H - r - TQ_EDGE_TOL)   hit = TQ_DOWN;
  } else {
    if      (tq_bx <= r + TQ_EDGE_TOL)                hit = TQ_LEFT;
    else if (tq_bx >= TQ_FIELD_W - r - TQ_EDGE_TOL)   hit = TQ_RIGHT;
  }
#endif
  if (hit < 0) return;

  tq_armed = false;
  tq_input(hit);
}

// ══════════════════════════════════════════════════════════════════════════════
//  SWIPE INPUT  —  the no-IMU path
//
//  Three LVGL behaviours have to be handled here, none of them optional:
//
//  1. GESTURE_BUBBLE. indev_gesture() walks *up* from the pressed object for as
//     long as that flag is set, and LVGL sets it on everything created with a
//     parent. Left alone the walk sails past apps_cont and delivers to the
//     screen, so the callback never runs. Clearing it on the tap zone ends the
//     walk there. (Same lesson as brightness_swipe_cb, one screen up.)
//
//  2. LONG_PRESSED still fires on a slow swipe. pr_timestamp is stamped on
//     press and cleared only on release or press-lost — movement never resets
//     it — so a swipe that takes longer than long_press_time would otherwise
//     quit the game mid-move. gesture_dir is the tell: it is cleared on every
//     new press and set the moment a gesture is recognised.
//
//  3. CLICKED still fires after a gesture. Harmless while it only has to reach
//     the tap gate, which is guarded on both the phase and gesture_dir.
// ══════════════════════════════════════════════════════════════════════════════

static void tq_gesture_cb(lv_event_t * /*e*/)
{
  if (!tq_running || !tq_swipe_mode || tq_phase != TQ_P_INPUT) return;

  int dir;
  switch (lv_indev_get_gesture_dir(lv_indev_active())) {
    case LV_DIR_TOP:    dir = TQ_UP;    break;
    case LV_DIR_BOTTOM: dir = TQ_DOWN;  break;
    case LV_DIR_LEFT:   dir = TQ_LEFT;  break;
    case LV_DIR_RIGHT:  dir = TQ_RIGHT; break;
    default: return;
  }
  tq_input(dir);
}

// Swipe mode's start gate — there is no device to level, so a tap opens the
// round instead. Ignored in tilt mode, where tq_poll_cb owns the gate.
static void tq_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (!tq_running || !tq_swipe_mode || tq_phase != TQ_P_LEVEL) return;
  if (lv_indev_get_gesture_dir(lv_indev_active()) != LV_DIR_NONE) return;  // that was a swipe
  tq_start_round();
}

// Exit, unless the press that produced it was a swipe (see 2. above).
static void tq_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  if (lv_indev_get_gesture_dir(lv_indev_active()) != LV_DIR_NONE) return;
  apps_longpress_cb(e);
}

// ── Game-over popup ──────────────────────────────────────────────────────────
static void tq_popup_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  tq_game_start();                 // straight back to the levelling gate
}

static void tq_popup_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  if (lv_indev_get_gesture_dir(lv_indev_active()) != LV_DIR_NONE) return;  // a swipe, not a hold
  lv_indev_wait_release(lv_indev_active());
  tq_stop();                       // apps_carousel_build() / apps_close() reap the popup
  app_subphase = 0;
  apps_game_exit();                // Waldo / Quick Settings / the games menu
}

static void tq_show_popup()
{
  if (!apps_cont || tq_pop) return;

  lv_obj_t *pop = lv_obj_create(apps_cont);
  tq_pop = pop;
  lv_obj_set_size(pop, RS(240), RS(110));
  lv_obj_align(pop, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(pop, lv_color_make(10, 14, 34), 0);
  lv_obj_set_style_bg_opa(pop, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(pop, lv_color_make(120, 160, 220), 0);
  lv_obj_set_style_border_width(pop, 2, 0);
  lv_obj_set_style_radius(pop, 8, 0);
  lv_obj_set_style_pad_all(pop, 0, 0);
  lv_obj_set_scrollable(pop, false);
  lv_obj_add_event_cb(pop, tq_popup_tap_cb,       LV_EVENT_CLICKED,      nullptr);
  lv_obj_add_event_cb(pop, tq_popup_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);

  // Title
  lv_obj_t *title = lv_label_create(pop);
  if (tq_beat_high) {
    lv_label_set_text(title, "New High Score!");
    lv_obj_set_style_text_color(title, lv_color_make(255, 220, 60), 0);
  } else {
    lv_label_set_text(title, "Game Over");
    lv_obj_set_style_text_color(title, lv_color_make(220, 80, 80), 0);
  }
  lv_obj_set_style_text_font(title, RF_14, 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, RS(8));

  // Score line — the level they fell on, and how far they got through it
  lv_obj_t *score_lbl = lv_label_create(pop);
  lv_label_set_text_fmt(score_lbl, "Level %d  (%d/%d)", tq_level, tq_step, tq_moves);
  lv_obj_set_style_text_font(score_lbl, RF_16, 0);
  lv_obj_set_style_text_color(score_lbl, lv_color_white(), 0);
  lv_obj_align(score_lbl, LV_ALIGN_CENTER, 0, RS(-8));

  // Best score line
  lv_obj_t *hi_lbl = lv_label_create(pop);
  lv_label_set_text_fmt(hi_lbl, "Best: %d", cfg.tq_high_score);
  lv_obj_set_style_text_font(hi_lbl, RF_14, 0);
  lv_obj_set_style_text_color(hi_lbl, lv_color_make(160, 200, 255), 0);
  lv_obj_align(hi_lbl, LV_ALIGN_CENTER, 0, RS(16));

  // Hint
  lv_obj_t *hint = lv_label_create(pop);
  lv_label_set_text(hint, "tap: play again  hold: exit");
  lv_obj_set_style_text_font(hint, RF_HINT, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(80, 80, 120), 0);
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, RS(-6));
}

// ── Build one edge dome ──────────────────────────────────────────────────────
// A full circle inside a wrapper that is exactly the half we want to see: LVGL
// clips children to their parent, so the half hanging outside simply never
// draws and what is left is a semicircle sitting flat on the wall.
//
// The gradient runs the length of the whole circle, so the wall — which is the
// circle's own centre line — lands on the 50% mix of white and the direction's
// hue, and the crown lands on the pure hue. White is therefore placed at
// whichever end of the gradient the wall is nearer: the start for UP and LEFT,
// the end for DOWN and RIGHT.
static void tq_build_dome(int dir, int wx, int wy, int ww, int wh,
                          int cx, int cy, lv_grad_dir_t gdir, bool white_first)
{
  lv_obj_t *wrap = lv_obj_create(apps_cont);
  lv_obj_set_size(wrap, ww, wh);
  lv_obj_set_pos(wrap, wx, wy);
  lv_obj_set_style_bg_opa(wrap, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(wrap, 0, 0);
  lv_obj_set_style_pad_all(wrap, 0, 0);
  lv_obj_set_style_radius(wrap, 0, 0);
  lv_obj_set_scrollable(wrap, false);
  lv_obj_set_clickable(wrap, false);   // taps fall through to the tap zone

  lv_obj_t *dome = lv_obj_create(wrap);
  lv_obj_set_size(dome, TQ_DOME_R * 2, TQ_DOME_R * 2);
  lv_obj_set_pos(dome, cx, cy);
  lv_obj_set_style_radius(dome, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_border_width(dome, 0, 0);
  lv_obj_set_style_pad_all(dome, 0, 0);
  lv_obj_set_scrollable(dome, false);
  lv_obj_set_clickable(dome, false);

  const lv_color_t hue   = lv_color_make(TQ_HUE[dir][0], TQ_HUE[dir][1], TQ_HUE[dir][2]);
  const lv_color_t white = lv_color_white();
  lv_obj_set_style_bg_color(dome,      white_first ? white : hue,   0);
  lv_obj_set_style_bg_grad_color(dome, white_first ? hue   : white, 0);
  lv_obj_set_style_bg_grad_dir(dome, gdir, 0);
  lv_obj_set_style_bg_opa(dome, LV_OPA_TRANSP, 0);   // dark until it flashes

  tq_dome[dir] = dome;   // the animation drives the circle, not the wrapper
}

// ── Start / restart ToneQuest ────────────────────────────────────────────────
static void tq_game_start()
{
  BOARD_SPEAKER_HOLD(true);   // amp warm for the whole game: no note waits for it
  tq_stop_timers();
  // The popup is raised while tune_play_failure() is still running, so "tap:
  // play again" routinely lands here mid-tune. Cancel it rather than mute it,
  // or it keeps playing over the new game's start gate and collides with the
  // first playback tone.
  tune_stop();

  // Whole pattern up front, revealed a prefix at a time — so level N is always
  // level N-1 plus one new move, never a reshuffle.
  for (int i = 0; i < TQ_MAX_MOVES; i++) tq_pattern[i] = random(4);
  tq_level     = 1;
  tq_moves     = min(TQ_MAX_MOVES, cfg.tq_start_moves);
  tq_step      = 0;
  tq_demo_i    = 0;
  tq_demo_lit  = false;
  tq_phase     = TQ_P_LEVEL;
  // Gestures only when nothing can steer the ball. A joystick can, and it
  // drives the bubble-level path exactly as an IMU does, so it keeps the
  // levelling gate and the roll-into-a-wall answer rather than falling back
  // to swipes.
  tq_swipe_mode = !game_steering_ready();
  tq_armed     = false;
  tq_beat_high = false;
  tq_hold_t0   = 0;
  tq_bx        = TQ_CX;
  tq_by        = TQ_CY;
  tq_ball_ix   = -1;   // force the first lv_obj_set_pos through
  tq_ball_iy   = -1;
  tq_ball_tint = -1;
  tq_ring_tint = -1;
  tq_pop       = nullptr;

  lv_obj_clean(apps_cont);
  app_subphase = 1;

  // Tap zone first, at the bottom of the z-order: nothing above it is
  // clickable, so every press lands here whichever input mode is live.
  //
  // Built by hand rather than through app_tapzone() because it needs a
  // long-press handler that can tell a swipe from a hold, and GESTURE_BUBBLE
  // cleared so the gesture walk stops here. Being a child of apps_cont it is
  // rebuilt with every game, so these callbacks cannot accumulate the way one
  // registered on apps_cont itself would.
  lv_obj_t *zone = lv_obj_create(apps_cont);
  lv_obj_set_size(zone, TQ_FIELD_W, RUI(172, DISP_V_RES));
  lv_obj_set_pos(zone, 0, 0);
  lv_obj_set_style_bg_opa(zone, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(zone, 0, 0);
  lv_obj_set_style_pad_all(zone, 0, 0);
  lv_obj_set_style_radius(zone, 0, 0);
  lv_obj_set_scrollable(zone, false);
  lv_obj_set_gesture_bubble(zone, false);
  lv_obj_add_event_cb(zone, tq_tap_cb,       LV_EVENT_CLICKED,      nullptr);
  lv_obj_add_event_cb(zone, tq_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
  lv_obj_add_event_cb(zone, tq_gesture_cb,   LV_EVENT_GESTURE,      nullptr);

  // Four domes, each a circle centred on the middle of its wall
  tq_build_dome(TQ_UP,    TQ_CX - TQ_DOME_R, 0,
                TQ_DOME_R * 2, TQ_DOME_R, 0, -TQ_DOME_R, LV_GRAD_DIR_VER, true);
  tq_build_dome(TQ_DOWN,  TQ_CX - TQ_DOME_R, TQ_FIELD_H - TQ_DOME_R,
                TQ_DOME_R * 2, TQ_DOME_R, 0, 0,          LV_GRAD_DIR_VER, false);
  tq_build_dome(TQ_LEFT,  0, TQ_CY - TQ_DOME_R,
                TQ_DOME_R, TQ_DOME_R * 2, -TQ_DOME_R, 0, LV_GRAD_DIR_HOR, true);
  tq_build_dome(TQ_RIGHT, TQ_FIELD_W - TQ_DOME_R, TQ_CY - TQ_DOME_R,
                TQ_DOME_R, TQ_DOME_R * 2, 0, 0,          LV_GRAD_DIR_HOR, false);

  // Target ring
  tq_ring = lv_obj_create(apps_cont);
  lv_obj_set_size(tq_ring, TQ_RING_D, TQ_RING_D);
  lv_obj_set_pos(tq_ring, TQ_CX - TQ_RING_D / 2, TQ_CY - TQ_RING_D / 2);
  lv_obj_set_style_radius(tq_ring, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_opa(tq_ring, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(tq_ring, 2, 0);
  lv_obj_set_style_border_color(tq_ring, lv_color_make(80, 100, 180), 0);
  lv_obj_set_style_pad_all(tq_ring, 0, 0);
  lv_obj_set_scrollable(tq_ring, false);
  lv_obj_set_clickable(tq_ring, false);
  tq_ring_tint = 0;

  // Ball
  tq_ball = lv_obj_create(apps_cont);
  lv_obj_set_size(tq_ball, TQ_BALL_D, TQ_BALL_D);
  lv_obj_set_pos(tq_ball, TQ_CX - TQ_BALL_D / 2, TQ_CY - TQ_BALL_D / 2);
  lv_obj_set_style_radius(tq_ball, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_bg_color(tq_ball, lv_color_white(), 0);
  lv_obj_set_style_bg_opa(tq_ball, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(tq_ball, 0, 0);
  lv_obj_set_style_pad_all(tq_ball, 0, 0);
  lv_obj_set_scrollable(tq_ball, false);
  lv_obj_set_clickable(tq_ball, false);
  tq_ball_tint = 0;

  // Sub-note — only up while the player is at the start gate
  tq_note = lv_label_create(apps_cont);
  lv_label_set_text(tq_note, tq_swipe_mode ? "tap to begin  .  then swipe"
                             : joy_active() ? "centre the joystick"
                                            : "level the device");
  lv_obj_set_style_text_font(tq_note, RF_MONOHINT, 0);
  lv_obj_set_style_text_color(tq_note, lv_color_make(120, 130, 170), 0);
  lv_obj_align(tq_note, LV_ALIGN_TOP_MID, 0, TQ_CY + TQ_RING_D / 2 + 8);

  // Status bar: Level (left) / Best (right). Round: above and below the
  // centre ring, clear of the domes.
  tq_lvl_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(tq_lvl_lbl, RF_MONO14, 0);
  lv_obj_set_style_text_color(tq_lvl_lbl, lv_color_make(180, 180, 100), 0);
  lv_obj_set_style_text_align(tq_lvl_lbl, LV_TEXT_ALIGN_LEFT, 0);
#if BOARD_ROUND_UI
  lv_obj_set_style_text_align(tq_lvl_lbl, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_width(tq_lvl_lbl, 240);
  lv_obj_align(tq_lvl_lbl, LV_ALIGN_CENTER, 0, -128);
#else
  lv_obj_set_pos(tq_lvl_lbl, 4, TQ_STATUS_Y);
  lv_obj_set_size(tq_lvl_lbl, 160, 16);
#endif

  tq_hi_lbl = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(tq_hi_lbl, RF_MONO14, 0);
  lv_obj_set_style_text_color(tq_hi_lbl, lv_color_make(180, 180, 100), 0);
#if BOARD_ROUND_UI
  lv_obj_set_style_text_align(tq_hi_lbl, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_width(tq_hi_lbl, 240);
  lv_obj_align(tq_hi_lbl, LV_ALIGN_CENTER, 0, 128);
#else
  lv_obj_set_style_text_align(tq_hi_lbl, LV_TEXT_ALIGN_RIGHT, 0);
  lv_obj_set_pos(tq_hi_lbl, 156, TQ_STATUS_Y);
  lv_obj_set_size(tq_hi_lbl, 160, 16);
#endif

  tq_running = true;
  tq_status_refresh();
  if (game_steering_ready())
    tq_poll_timer = lv_timer_create(tq_poll_cb, TQ_POLL_MS, nullptr);
}

// ══════════════════════════════════════════════════════════════════════════════
//  END TONEQUEST
// ══════════════════════════════════════════════════════════════════════════════

// ══════════════════════════════════════════════════════════════════════════════
//  FIGHTER JET  (apps_idx == 9)
//
//  A port of "Fighter Jet" for the Flipper Zero by Eero Prittinen
//  (github.com/Erbonator3000/flipper-fighter-jet): fly around, shoot the
//  enemies, and don't lose your health. The flight model, enemy autopilot,
//  damage rules, round progression and the 1-bit sprites are the original's,
//  carried over unchanged — the sprites are drawn 2x on the 320x172 panel,
//  in colour, in place of the Flipper's 128x64 mono canvas.
//
//  The original is MIT licensed; its notice, which that licence requires to
//  travel with the code, is reproduced here:
//
//    Copyright (c) 2025 Eero Prittinen
//    Permission is hereby granted, free of charge, to any person obtaining a
//    copy of this software and associated documentation files (the
//    "Software"), to deal in the Software without restriction, including
//    without limitation the rights to use, copy, modify, merge, publish,
//    distribute, sublicense, and/or sell copies of the Software, and to
//    permit persons to whom the Software is furnished to do so, subject to
//    the following conditions: The above copyright notice and this permission
//    notice shall be included in all copies or substantial portions of the
//    Software. THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY
//    KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF
//    MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
//    IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY
//    CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,
//    TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE
//    SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
//
//  Controls — the Flipper's D-pad does not exist here, so:
//
//    ESP32-C6 (IMU)        tilt left/right  → turn: slow past 25% tilt, fast
//                                             past 50% (both set in config.ini)
//                          tilt FORWARD     → fire (a quick forward flick holds
//                                             the guns on for 0.4 s, so a shake
//                                             is enough; tilting and holding
//                                             keeps them firing)
//                          tilt BACK        → brake
//    ESP32-S3 (KY-023)     stick left/right → turn (most of the way = fast)
//                          stick FORWARD    → fire (the joystick twin of the IMU's
//                                             forward tilt, with the same 0.4 s latch)
//                          stick back       → brake
//                          stick click      → Healing Force Shield
//    Both                  tap centre 50%   → pause / resume
//                          hold centre 50%  → exit
//                          tap left/right   → Healing Force Shield (a press on
//                          25% of the screen  either side raises it, tap or hold;
//                                             the sides never pause or exit)
//
//  Healing Force Shield. A bubble around the jet for 5 s (config.ini:
//  shield_seconds) that heals 10% of max health per second and is also a
//  defence field: it absorbs half (shield_damage_reduction_percent) of the
//  damage the enemies land. While it is up the guns are off and the jet flies
//  at 25% speed; turning still works. It can be re-raised once it drops (an optional
//  shield_cooldown_seconds, default 0, can space that out). It freezes with the
//  game on pause, and ends on death.
//
//  Forward calibration (IMU only). Everyone holds a device differently, so
//  "level" and "forward" cannot be assumed. On every game start and on every
//  resume from pause the game runs a short three-step calibration:
//    1. HOLD STEADY   — averages the resting pose into a baseline (restarts if
//                       the device moves), so all tilts are measured from how
//                       you are actually holding it right now;
//    2. TILT FORWARD  — the direction you tilt becomes "forward", i.e. the
//                       fire direction (and its opposite the brake). If nothing
//                       is seen for 5 s, +X is used;
//    3. LEVEL AGAIN   — wait for the device to come back to rest, re-take the
//                       baseline there, and fly.
//  Turning is always measured on the other axis, from the same baseline.
//
//  Differences from the Flipper original, all deliberate:
//    * The hit windows use the target's own distance. The original indexed
//      enemies[1] in both windows, which looks like a typo for enemies[i] and
//      made every enemy's hit window depend on an unrelated enemy.
//    * The guns are on only while firing, as in the original, but "firing" is
//      the forward tilt / forward stick push described above.
//    * Pause exists (tap), and the best score — rounds survived — persists in
//      config.ini under [fighterjet].
//
//  Rendering: one object with a custom LV_EVENT_DRAW_MAIN handler draws the sky,
//  ground, compass, minimap, enemies, jet and tracers with filled rectangles and
//  lines. Everything per-enemy that needs trigonometry is computed ONCE per game
//  tick in fj_prepare_render(): the panel is flushed in 20-line strips, so the
//  draw handler runs ~8 times per frame, and must stay arithmetic-only.
//
//  Note on signatures: nothing below takes a custom struct/enum by value or
//  pointer, because the Arduino prototype injector would forward-declare it
//  above the type's definition (see the note above struct Note).
// ══════════════════════════════════════════════════════════════════════════════

#define FJ_FPS             20
#define FJ_TICK_MS         (1000 / FJ_FPS)
#define FJ_PI2             6.28318530718f
#define FJ_FOV             (FJ_PI2 / 8.0f)
#define FJ_MAX_ENEMIES     12
#define FJ_MAX_DIST        120.0f
#define FJ_SPEED           0.5f
#define FJ_BRAKE_SPEED     0.1f
// Two turn speeds. The Flipper's single rate (45 deg/s) overshoots badly when
// aiming by tilt, so: a gentle 15 deg/s for fine aim, and 60 deg/s — faster than
// the original — to swing round (a full circle in 6 s). Divisors of 2*pi/FPS.
#define FJ_TURN_SLOW       ((FJ_PI2 / FJ_FPS) / 24.0f)
#define FJ_TURN_FAST       ((FJ_PI2 / FJ_FPS) / 6.0f)
#define FJ_ENEMY_SPEED     0.3f
#define FJ_ENEMY_TURN      ((FJ_PI2 / FJ_FPS) / 12.0f)
#define FJ_ROUND_TITLE     (3 * FJ_FPS)      // frames the "ROUND n" banner shows
#define FJ_COMPASS_W       44
#define FJ_MM_R            10                // minimap radius, logical px

// Layout. The field is 320x146 px (status bar below, as in the other games);
// game art lives on a 160x73 logical grid drawn at 2x.
//
// Round board: the same logical grid drawn at 3x (480x219, a few px wider than
// the glass) and centred on the disc; the sky and the ground are carried on up
// and down to the rim, so the whole circle is the cockpit view, and the HUD
// (minimap, health, round, shield) lives in the sky and ground around it.
#define FJ_FIELD_W         RUI(320, 480)
#define FJ_FIELD_H         RUI(146, 219)
#define FJ_STATUS_Y        148               // LCD only
#define FJ_S               RUI(2, 3)         // px per logical pixel
#define FJ_FX              RUI(0, (DISP_H_RES - FJ_FIELD_W) / 2)   // field origin in the view
#define FJ_FY              RUI(0, (DISP_V_RES - FJ_FIELD_H) / 2)
#define FJ_LW              160               // logical width
#define FJ_HORIZON         46                // logical row of the horizon
#define FJ_JX              16                // original 128-wide x  → 160-wide
#define FJ_JY              6                 // original 64-tall y  → 73-tall

// Tilt feel (IMU). Thresholds are configurable (config.ini); these are the
// fixed parts. A forward flick keeps the guns on this many frames.
#define FJ_FIRE_HOLD_FRAMES  8               // 0.4 s at 20 fps
#define FJ_BRAKE_FACTOR      1.6f            // back-tilt must beat fire thresh by this
#define FJ_BRAKE_FRAMES      3               // ...for this many frames in a row
#define FJ_SHIELD_SPEED      0.25f           // shield up: fraction of cruise speed
#define FJ_SHIELD_R          RUI(36, 54)     // bubble radius, px
#define FJ_SHIELD_CY         RUI(112, 168)   // bubble centre y in the field, px
#define FJ_JOY_TURN          0.15f           // stick past this: slow turn
#define FJ_JOY_TURN_FAST     0.60f           // ...and past this: fast turn
#define FJ_JOY_BRAKE         0.5f            // stick pulled back past this: brake
#define FJ_JOY_FIRE          0.5f            // stick pushed forward past this: fire
#define FJ_JOY_TURN_FIRING   0.35f           // while firing, a wobble of the thumb must not turn

// Which way is "tilt right" on the Y axis. Every tilt game in this sketch reads
// accelY > 0 as the device being tipped to the right; the plane banks the same
// way. If it feels mirrored on your unit, set [fighterjet] invert_turn = true.
#define FJ_TURN_SIGN         1.0f

enum { FJ_T_NONE = 0, FJ_T_LEFT, FJ_T_RIGHT };
enum { FJ_P_CAL = 0, FJ_P_PLAY, FJ_P_PAUSED, FJ_P_OVER };
enum { FJ_C_REST = 0, FJ_C_FWD, FJ_C_LEVEL };

// ── Sprites (generated 1:1 from the original graphics.c) ─────────────────────
static const uint8_t fj_compass_n_bits[] = { 0xf1, 0xf3, 0xf5, 0xf9, 0xf1 };
#define FJ_COMPASS_N_W 5
#define FJ_COMPASS_N_H 5
static const uint8_t fj_compass_e_bits[] = { 0xee, 0xe2, 0xe6, 0xe2, 0xee };
#define FJ_COMPASS_E_W 5
#define FJ_COMPASS_E_H 5
static const uint8_t fj_compass_s_bits[] = { 0xee, 0xe2, 0xe4, 0xe8, 0xee };
#define FJ_COMPASS_S_W 5
#define FJ_COMPASS_S_H 5
static const uint8_t fj_compass_w_bits[] = { 0xf1, 0xf1, 0xf5, 0xf5, 0xea };
#define FJ_COMPASS_W_W 5
#define FJ_COMPASS_W_H 5
static const uint8_t fj_explosion_bits[] = { 0x80, 0x00, 0x02, 0xf8, 0x20, 0x20, 0x21, 0xf8, 0x00, 0x25, 0x10, 0xfa, 0x21, 0x02, 0x89, 0xf9, 0x06, 0xb0, 0x60, 0xf8, 0x18, 0x81, 0x10, 0xf8, 0x60, 0x4e, 0xec, 0xfb, 0xa0, 0x50, 0x00, 0xf8, 0x46, 0x92, 0x72, 0xf9, 0x00, 0x9c, 0x00, 0xf8, 0x00, 0x13, 0x1d, 0xf8, 0x40, 0x88, 0x60, 0xf8, 0x18, 0x8c, 0xc0, 0xf9 };
#define FJ_EXPLOSION_W 27
#define FJ_EXPLOSION_H 13
static const uint8_t fj_fighter_jet_straight_bits[] = { 0x00, 0x20, 0x00, 0xf8, 0x00, 0x50, 0x00, 0xf8, 0x00, 0xa8, 0x00, 0xf8, 0x00, 0x74, 0x01, 0xf8, 0x00, 0x72, 0x03, 0xf8, 0x00, 0x01, 0x04, 0xf8, 0xc0, 0x24, 0x19, 0xf8, 0x30, 0x54, 0x61, 0xf8, 0x0c, 0x04, 0x81, 0xf9, 0x02, 0x8e, 0x03, 0xfa, 0xff, 0x71, 0xfc, 0xff, 0x00, 0x51, 0x04, 0xf8, 0x00, 0x8e, 0x03, 0xf8 };
#define FJ_FIGHTER_JET_STRAIGHT_W 27
#define FJ_FIGHTER_JET_STRAIGHT_H 13
static const uint8_t fj_turn_right_bits[] = { 0x07, 0x00, 0xfc, 0x3b, 0x00, 0xfc, 0xe2, 0x00, 0xfc, 0x84, 0xff, 0xfd, 0x08, 0x00, 0xfd, 0x10, 0x72, 0xfd, 0x70, 0x61, 0xfd, 0x90, 0x40, 0xfd, 0x10, 0x0d, 0xfd, 0x20, 0x09, 0xfd, 0xc0, 0xa1, 0xfc, 0x00, 0x97, 0xfc, 0x00, 0x89, 0xfc, 0x00, 0x91, 0xfd, 0x00, 0x92, 0xfd, 0x00, 0x2c, 0xfd, 0x00, 0x40, 0xff, 0x00, 0x80, 0xfe, 0x00, 0x00, 0xff, 0x00, 0x00, 0xfe };
#define FJ_TURN_RIGHT_W 18
#define FJ_TURN_RIGHT_H 20
static const uint8_t fj_turn_left_bits[] = { 0x00, 0x80, 0x03, 0x00, 0x70, 0x03, 0x00, 0x1c, 0x01, 0xfe, 0x87, 0x00, 0x02, 0x40, 0x00, 0x3a, 0x21, 0x00, 0x1a, 0x3a, 0x00, 0x0a, 0x24, 0x00, 0xc2, 0x22, 0x00, 0x42, 0x12, 0x00, 0x14, 0x0e, 0x00, 0xa4, 0x03, 0x00, 0x44, 0x02, 0x00, 0x26, 0x02, 0x00, 0x26, 0x01, 0x00, 0xd2, 0x00, 0x00, 0x0b, 0x00, 0x00, 0x05, 0x00, 0x00, 0x03, 0x00, 0x00, 0x01, 0x00, 0x00 };
#define FJ_TURN_LEFT_W 18
#define FJ_TURN_LEFT_H 20
static const uint8_t fj_enemy_left_0_bits[] = { 0xfc, 0xff };
#define FJ_ENEMY_LEFT_0_W 3
#define FJ_ENEMY_LEFT_0_H 2
static const uint8_t fj_enemy_left_1_bits[] = { 0xa0, 0xbe, 0xff };
#define FJ_ENEMY_LEFT_1_W 7
#define FJ_ENEMY_LEFT_1_H 3
static const uint8_t fj_enemy_left_2_bits[] = { 0x00, 0xfd, 0x80, 0xfd, 0x7c, 0xfd, 0x02, 0xfe, 0xff, 0xff };
#define FJ_ENEMY_LEFT_2_W 10
#define FJ_ENEMY_LEFT_2_H 5
static const uint8_t fj_enemy_left_3_bits[] = { 0x00, 0xb0, 0xf8, 0xaf, 0x3c, 0xa0, 0x82, 0xca, 0x7f, 0xe0, 0x80, 0xa3, 0x00, 0xbc };
#define FJ_ENEMY_LEFT_3_W 15
#define FJ_ENEMY_LEFT_3_H 7
static const uint8_t fj_enemy_right_0_bits[] = { 0xf9, 0xff };
#define FJ_ENEMY_RIGHT_0_W 3
#define FJ_ENEMY_RIGHT_0_H 2
static const uint8_t fj_enemy_right_1_bits[] = { 0x82, 0xbe, 0xff };
#define FJ_ENEMY_RIGHT_1_W 7
#define FJ_ENEMY_RIGHT_1_H 3
static const uint8_t fj_enemy_right_2_bits[] = { 0x02, 0xfc, 0x06, 0xfc, 0xfe, 0xfc, 0x03, 0xfd, 0xff, 0xff };
#define FJ_ENEMY_RIGHT_2_W 10
#define FJ_ENEMY_RIGHT_2_H 5
static const uint8_t fj_enemy_right_3_bits[] = { 0x06, 0x80, 0xfa, 0x8f, 0x02, 0x9e, 0xa9, 0xa0, 0x03, 0xff, 0xe2, 0x80, 0x1e, 0x80 };
#define FJ_ENEMY_RIGHT_3_W 15
#define FJ_ENEMY_RIGHT_3_H 7
static const uint8_t fj_enemy_back_0_bits[] = { 0xfa, 0xff };
#define FJ_ENEMY_BACK_0_W 3
#define FJ_ENEMY_BACK_0_H 2
static const uint8_t fj_enemy_back_1_bits[] = { 0xea, 0xff };
#define FJ_ENEMY_BACK_1_W 5
#define FJ_ENEMY_BACK_1_H 2
static const uint8_t fj_enemy_back_2_bits[] = { 0x44, 0xfe, 0x7c, 0xfe, 0xd7, 0xff, 0x28, 0xfe };
#define FJ_ENEMY_BACK_2_W 9
#define FJ_ENEMY_BACK_2_H 4
static const uint8_t fj_enemy_back_3_bits[] = { 0x10, 0xe1, 0x50, 0xe1, 0xfc, 0xe7, 0x4f, 0xfe, 0xb0, 0xe1 };
#define FJ_ENEMY_BACK_3_W 13
#define FJ_ENEMY_BACK_3_H 5
static const uint8_t fj_enemy_back_4_bits[] = { 0x20, 0x82, 0xe0, 0x83, 0xf0, 0x87, 0xcf, 0xf9, 0xc8, 0x89, 0x30, 0x86 };
#define FJ_ENEMY_BACK_4_W 15
#define FJ_ENEMY_BACK_4_H 6
static const uint8_t fj_enemy_front_2_bits[] = { 0x44, 0xfe, 0x7c, 0xfe, 0xff, 0xff, 0x10, 0xfe };
#define FJ_ENEMY_FRONT_2_W 9
#define FJ_ENEMY_FRONT_2_H 4
static const uint8_t fj_enemy_front_3_bits[] = { 0x10, 0xe1, 0x50, 0xe1, 0xf8, 0xe3, 0xff, 0xff, 0xe0, 0xe0 };
#define FJ_ENEMY_FRONT_3_W 13
#define FJ_ENEMY_FRONT_3_H 5
static const uint8_t fj_enemy_front_4_bits[] = { 0x20, 0x82, 0xa0, 0x82, 0xe0, 0x83, 0xff, 0xff, 0xf0, 0x87, 0xc0, 0x81 };
#define FJ_ENEMY_FRONT_4_W 15
#define FJ_ENEMY_FRONT_4_H 6
static const uint8_t fj_enemy_dot_bits[] = { 0xff };
#define FJ_ENEMY_DOT_W 1
#define FJ_ENEMY_DOT_H 1


struct FjXbm { uint8_t w, h; const uint8_t *bits; };

#define FJ_SPR(U, l) { FJ_##U##_W, FJ_##U##_H, fj_##l##_bits }

// [orientation: back, left, front, right][distance: nearest .. farthest]
static const FjXbm FJ_ENEMY_SPR[4][6] = {
  { FJ_SPR(ENEMY_BACK_4, enemy_back_4),  FJ_SPR(ENEMY_BACK_3, enemy_back_3),  FJ_SPR(ENEMY_BACK_2, enemy_back_2),  FJ_SPR(ENEMY_BACK_1, enemy_back_1),  FJ_SPR(ENEMY_BACK_0, enemy_back_0), FJ_SPR(ENEMY_DOT, enemy_dot) },
  { FJ_SPR(ENEMY_LEFT_3, enemy_left_3),  FJ_SPR(ENEMY_LEFT_3, enemy_left_3),  FJ_SPR(ENEMY_LEFT_2, enemy_left_2),  FJ_SPR(ENEMY_LEFT_1, enemy_left_1),  FJ_SPR(ENEMY_LEFT_0, enemy_left_0), FJ_SPR(ENEMY_DOT, enemy_dot) },
  { FJ_SPR(ENEMY_FRONT_4, enemy_front_4), FJ_SPR(ENEMY_FRONT_3, enemy_front_3), FJ_SPR(ENEMY_FRONT_2, enemy_front_2), FJ_SPR(ENEMY_BACK_1, enemy_back_1),  FJ_SPR(ENEMY_BACK_0, enemy_back_0), FJ_SPR(ENEMY_DOT, enemy_dot) },
  { FJ_SPR(ENEMY_RIGHT_3, enemy_right_3), FJ_SPR(ENEMY_RIGHT_3, enemy_right_3), FJ_SPR(ENEMY_RIGHT_2, enemy_right_2), FJ_SPR(ENEMY_RIGHT_1, enemy_right_1), FJ_SPR(ENEMY_RIGHT_0, enemy_right_0), FJ_SPR(ENEMY_DOT, enemy_dot) },
};
static const int FJ_RENDER_DIST[6] = { 10, 20, 30, 50, 100, (int)FJ_MAX_DIST };

// ── State ────────────────────────────────────────────────────────────────────
struct FjEnemy {
  float   dir;        // bearing from the player, radians
  float   dist;       // distance from the player
  float   own;        // the enemy's own heading
  int     health;
  uint8_t cool;       // frames until this enemy's next shot may land
  // Render cache, refreshed once per tick by fj_prepare_render()
  bool    vis;        // on screen this tick
  int16_t sx, sy;     // sprite top-left, logical px (centre-x already removed)
  uint8_t spr_d, spr_o;   // indices into FJ_ENEMY_SPR
  bool    mm_vis;     // inside minimap range
  int16_t mmx, mmy;   // minimap dot, logical px relative to the view origin
};

static FjEnemy  fj_en[FJ_MAX_ENEMIES];
static int      fj_en_n       = 0;
static float    fj_dir        = FJ_PI2 / 4.0f;   // player heading
static int      fj_turning    = FJ_T_NONE;
static bool     fj_turn_fast  = false;           // current turn is the fast one
static bool     fj_braking    = false;
static bool     fj_firing     = false;
static int      fj_health     = 100;
static int      fj_round      = 0;               // rounds cleared == score
static uint32_t fj_tick       = 0;               // frames of actual play
static uint32_t fj_round_t0   = 0;
static int      fj_phase      = FJ_P_PLAY;
static bool     fj_running    = false;
static bool     fj_beat_high  = false;
static bool     fj_fresh      = false;   // a new game: its first play gets the start jingle
static bool     fj_kill_pend  = false;           // an enemy died this frame
static bool     fj_hurt_pend  = false;           // a hit cost health this frame
static bool     fj_deflect_pend = false;         // a hit was absorbed by the shield this frame
static bool     fj_round_pend = false;           // a round was cleared this frame
static int      fj_shield_left = 0;              // frames of Healing Force Shield remaining
static int      fj_shield_cool = 0;              // frames until it may be raised again
static float    fj_heal_acc   = 0.0f;            // fractional health carried between frames
static float    fj_dmg_acc    = 0.0f;            // fractional damage carried between enemy hits

// IMU control state
static float    fj_base_x     = 0.0f, fj_base_y = 0.0f;   // calibrated rest pose
static float    fj_fwd_sign   = 1.0f;                     // which way "forward" is on X
static int      fj_fire_hold  = 0;                        // frames of fire left
static int      fj_brake_cnt  = 0;
static int      fj_cal_stage  = FJ_C_REST;
static uint32_t fj_cal_t0     = 0;
static float    fj_cal_sx = 0, fj_cal_sy = 0;
static int      fj_cal_n      = 0;
static int      fj_cal_hits   = 0;

// UI handles
static lv_obj_t   *fj_view      = nullptr;   // the custom-drawn field
static lv_obj_t   *fj_hp_lbl    = nullptr;   // status bar — left
static lv_obj_t   *fj_rd_lbl    = nullptr;   // status bar — right
static lv_obj_t   *fj_banner    = nullptr;   // "ROUND n"
static lv_obj_t   *fj_hint      = nullptr;   // controls, first round only
static lv_obj_t   *fj_sh_lbl    = nullptr;   // "SHIELD 4s"
static int         fj_last_sh   = -1;
static lv_obj_t   *fj_cal_card  = nullptr;   // calibration card
static lv_obj_t   *fj_cal_title = nullptr;
static lv_obj_t   *fj_cal_sub   = nullptr;
static lv_obj_t   *fj_pause_pop = nullptr;
static lv_obj_t   *fj_pop       = nullptr;   // game-over popup
static lv_timer_t *fj_timer      = nullptr;  // the game tick
static lv_timer_t *fj_over_timer = nullptr;  // one-shot: explosion → popup
static int         fj_last_hp    = -1;       // status-bar caches
static int         fj_last_round = -1;
static int         fj_last_best  = -1;
static int         fj_banner_round = -1;

static void fj_game_start(void);
static void fj_pause_game(void);
static void fj_resume_game(void);
static void fj_cal_begin(void);
static void fj_show_popup(void);

// ── Sound ────────────────────────────────────────────────────────────────────
// The GBC port's sound (gbc-fighterjet, platform_gbc.c), on one voice:
//  - jingles: CH2 notes 6 frames (~100 ms) apart, each fading (NR22 0xA1);
//  - enemy down: a CH4 noise boom (NR43 0x6B, ~1.4 kHz clock, long fade)
//    under the E5-A5 jingle — here the boom leads, the jingle follows;
//  - hit taken: a short CH4 noise crunch (NR43 0x55, ~1.6 kHz clock, 125 ms);
//  - guns: the GBC's per-tick gun blip is left out (silent guns, by choice);
//  - start: the title jingle C5 E5 A5 C6; game over G4 E4 C4 A3, or
//    C5 E5 G5 C6 on a new best, ~1.2 s after the fatal hit (its explosion).
// The shield-deflect ping has no GBC counterpart and stays as it was.
// On the AMOLED these are real noise / decaying voices (SFX_*); the 1.47"
// boards' buzzer plays the nearest plain tones.
static const Note FJ_KILL_TUNE[]   = { {SFX_BOOM(1365), 140}, {SFX_TONE(NOTE_E5), 100},
                                       {SFX_TONE(NOTE_A5), 160} };
static const Note FJ_ROUND_TUNE[]  = { {SFX_TONE(NOTE_C5), 100}, {SFX_TONE(NOTE_E5), 100},
                                       {SFX_TONE(NOTE_A5), 200} };
static const Note FJ_CAL_TUNE[]    = { {NOTE_A4, 50} };
static const Note FJ_SHIELD_TUNE[] = { {SFX_TONE(NOTE_C5), 100}, {SFX_TONE(NOTE_A5), 200} };
static const Note FJ_START_TUNE[]  = { {SFX_TONE(NOTE_C5), 100}, {SFX_TONE(NOTE_E5), 100},
                                       {SFX_TONE(NOTE_A5), 100}, {SFX_TONE(1047), 250} };
static const Note FJ_HURT_TUNE[]   = { {SFX_NOISE(1638), 125} };
static const Note FJ_DEFLECT_TUNE[] = { {1760, 25} };                        // A6
// Game over: the fatal hit's crunch, a beat for the explosion, then the tune
static const Note FJ_OVER_TUNE[]   = { {SFX_BOOM(1365), 300}, {0, 900},
                                       {SFX_TONE(NOTE_G4), 100}, {SFX_TONE(NOTE_E4), 100},
                                       {SFX_TONE(NOTE_C4), 100}, {SFX_TONE(220), 300} };
static const Note FJ_BEST_TUNE[]   = { {SFX_BOOM(1365), 300}, {0, 900},
                                       {SFX_TONE(NOTE_C5), 100}, {SFX_TONE(NOTE_E5), 100},
                                       {SFX_TONE(784), 100}, {SFX_TONE(1047), 300} };
#define FJ_N(t) (int)(sizeof(t) / sizeof(t[0]))

// which: 0 = enemy down, 1 = round cleared, 2 = calibration step, 3 = shield up,
//        4 = hit taken (health lost), 5 = hit deflected by the shield,
//        7 = start, 8 = game over,
//        9 = game over with a new best.
// Rides the shared async tune player, so the game keeps ticking while it plays.
static void fj_sfx(int which)
{
  if (!cfg.menu_sounds) return;
  tune_stop();
  switch (which) {
    case 0:  tune_notes = FJ_KILL_TUNE;    tune_total = FJ_N(FJ_KILL_TUNE);    break;
    case 1:  tune_notes = FJ_ROUND_TUNE;   tune_total = FJ_N(FJ_ROUND_TUNE);   break;
    case 3:  tune_notes = FJ_SHIELD_TUNE;  tune_total = FJ_N(FJ_SHIELD_TUNE);  break;
    case 4:  tune_notes = FJ_HURT_TUNE;    tune_total = FJ_N(FJ_HURT_TUNE);    break;
    case 5:  tune_notes = FJ_DEFLECT_TUNE; tune_total = FJ_N(FJ_DEFLECT_TUNE); break;
    case 7:  tune_notes = FJ_START_TUNE;   tune_total = FJ_N(FJ_START_TUNE);   break;
    case 8:  tune_notes = FJ_OVER_TUNE;    tune_total = FJ_N(FJ_OVER_TUNE);    break;
    case 9:  tune_notes = FJ_BEST_TUNE;    tune_total = FJ_N(FJ_BEST_TUNE);    break;
    default: tune_notes = FJ_CAL_TUNE;     tune_total = FJ_N(FJ_CAL_TUNE);     break;
  }
  tune_step  = 0;
  tune_timer = lv_timer_create(tune_tick_cb, 1, nullptr);
  lv_timer_set_repeat_count(tune_timer, -1);
}

// ── Round setup (initRound in the original) ─────────────────────────────────
static void fj_init_round(int round)
{
  fj_round = round;
  int n = cfg.fj_start_enemies + round * cfg.fj_per_round;
  if (n > cfg.fj_max_enemies) n = cfg.fj_max_enemies;
  if (n > FJ_MAX_ENEMIES)     n = FJ_MAX_ENEMIES;
  if (n < 1)                  n = 1;
  fj_en_n = n;
  for (int i = 0; i < n; i++) {
    fj_en[i].dir    = (float)random(600) / 100.0f;
    fj_en[i].own    = (float)random(600) / 100.0f;
    fj_en[i].dist   = FJ_MAX_DIST;
    fj_en[i].health = cfg.fj_enemy_health;
    fj_en[i].cool   = 0;
    fj_en[i].vis    = false;
    fj_en[i].mm_vis = false;
  }
  fj_round_t0 = fj_tick;
}

// ── One step of the simulation (updateGameState in the original) ────────────
static void fj_update()
{
  fj_tick++;
  if (fj_health <= 0) return;

  // Healing Force Shield: heal a slice of max health every frame, count down,
  // and start the cooldown (if any) when it drops.
  if (fj_shield_left > 0) {
    fj_heal_acc += (float)cfg.fj_health * (float)cfg.fj_shield_heal_pct / 100.0f / (float)FJ_FPS;
    const int add = (int)fj_heal_acc;
    if (add > 0) {
      fj_heal_acc -= (float)add;
      fj_health += add;
      if (fj_health > cfg.fj_health) fj_health = cfg.fj_health;
    }
    if (--fj_shield_left == 0) fj_shield_cool = cfg.fj_shield_cooldown_sec * FJ_FPS;
  } else if (fj_shield_cool > 0) {
    fj_shield_cool--;
  }

  if (fj_turning == FJ_T_LEFT) {
    fj_dir += fj_turn_fast ? FJ_TURN_FAST : FJ_TURN_SLOW;
    while (fj_dir > FJ_PI2) fj_dir -= FJ_PI2;
  } else if (fj_turning == FJ_T_RIGHT) {
    fj_dir -= fj_turn_fast ? FJ_TURN_FAST : FJ_TURN_SLOW;
    while (fj_dir < 0.0f) fj_dir += FJ_PI2;
  }

  const float cruise = FJ_SPEED * (float)cfg.fj_speed_percent / 100.0f;
  float speed = fj_braking ? FJ_BRAKE_SPEED : cruise;
  if (fj_shield_left > 0 && speed > cruise * FJ_SHIELD_SPEED) speed = cruise * FJ_SHIELD_SPEED;
  const float dX = cosf(fj_dir) * speed;
  const float dY = sinf(fj_dir) * speed;

  for (int i = 0; i < fj_en_n; i++) {
    FjEnemy &e = fj_en[i];
    if (e.dist < 1.0f) {
      e.dir  += FJ_PI2 / 2.0f;
      e.dist  = 1.0f;
    }
    if (e.health <= 0) continue;

    // autopilotFollower(): the enemy turns toward the player
    const float rel = e.own - e.dir;
    if (cosf(rel) > 0.0f || sinf(rel) > 0.0f) {
      e.own += FJ_ENEMY_TURN;
      while (e.own > FJ_PI2) e.own -= FJ_PI2;
    } else {
      e.own -= FJ_ENEMY_TURN;
      while (e.own < 0.0f) e.own += FJ_PI2;
    }

    const float dEX = cosf(e.own) * FJ_ENEMY_SPEED;
    const float dEY = sinf(e.own) * FJ_ENEMY_SPEED;
    const float eX  = cosf(e.dir) * e.dist;
    const float eY  = sinf(e.dir) * e.dist;
    const float nX  = eX - dX + dEX;
    const float nY  = eY - dY + dEY;

    e.dist = sqrtf(nX * nX + nY * nY);
    e.dir  = atan2f(nY, nX);
    while (e.dir < 0.0f) e.dir += FJ_PI2;
    if (e.dist > FJ_MAX_DIST) e.dist = FJ_MAX_DIST;     // never lose the enemies

    // Enemy shooting at you: only at close range, and at a gentle rate — one
    // hit lands, then the enemy must wait fj_enemy_fire_interval frames.
    if (e.cool > 0) e.cool--;
    if (e.dist < (float)cfg.fj_enemy_fire_dist) {
      const float aim = e.own - e.dir - FJ_PI2 / 2.0f;
      const float win = FJ_PI2 / (2.0f * (e.dist < 1.0f ? 1.0f : e.dist));
      if (aim < win && aim > -win && e.cool == 0) {
        // One hit is 1 health. Behind the shield only the unabsorbed share of it
        // gets through; the fraction is carried so 50% means every other hit
        // lands, rather than every hit rounding to 0 or 1.
        float dmg = 1.0f;
        if (fj_shield_left > 0) dmg = 1.0f - (float)cfg.fj_shield_block_pct / 100.0f;
        fj_dmg_acc += dmg;
        const int hit = (int)fj_dmg_acc;
        if (hit > 0) {
          fj_dmg_acc -= (float)hit;
          fj_health  -= (fj_health > 0) ? hit : 0;
          fj_hurt_pend = true;
        } else {
          fj_deflect_pend = true;     // shield took this one
        }
        e.cool = (uint8_t)(cfg.fj_enemy_fire_interval - 1);
      }
    }
  }

  if (fj_firing && fj_shield_left == 0) {
    // The original shifts the aim point toward the bank while turning. Kept for
    // the fast turn only: a slow turn is for lining up a shot, so it fires
    // dead ahead.
    const float corr = !fj_turn_fast ? 0.0f
                     : (fj_turning == FJ_T_LEFT)  ?  FJ_FOV / 4.0f
                     : (fj_turning == FJ_T_RIGHT) ? -FJ_FOV / 4.0f : 0.0f;
    const float assist = (float)cfg.fj_aim_percent / 100.0f;
    for (int i = 0; i < fj_en_n; i++) {
      FjEnemy &e = fj_en[i];
      if (e.health <= 0) continue;
      const float win = assist * FJ_PI2 / (2.0f * (e.dist < 1.0f ? 1.0f : e.dist));
      if (e.dir > fj_dir + corr - win && e.dir < fj_dir + corr + win) {
        if (--e.health <= 0) fj_kill_pend = true;
      }
    }
  }

  bool left = false;
  for (int i = 0; i < fj_en_n; i++) if (fj_en[i].health > 0) { left = true; break; }
  if (!left) {
    fj_init_round(fj_round + 1);
    fj_round_pend = true;
  }
}

// ── Render cache: everything trigonometric, once per tick ───────────────────
static void fj_prepare_render()
{
  for (int i = 0; i < fj_en_n; i++) {
    FjEnemy &e = fj_en[i];
    e.vis = false;
    e.mm_vis = false;
    if (e.health <= 0) continue;

    // Minimap dot
    if (e.dist < FJ_MAX_DIST) {
      const float a  = fj_dir - e.dir - FJ_PI2 / 4.0f;
      const float eX = cosf(a) * e.dist;
      const float eY = sinf(a) * e.dist;
      e.mmx = (int16_t)(1 + FJ_MM_R + (eX / FJ_MAX_DIST * FJ_MM_R));
      e.mmy = (int16_t)(1 + FJ_MM_R + (eY / FJ_MAX_DIST * FJ_MM_R));
      e.mm_vis = true;
    }

    // Bearing relative to our nose, folded into -pi..pi
    float ed = fj_dir - e.dir;
    while (ed >  FJ_PI2 / 2.0f) ed -= FJ_PI2;
    while (ed < -FJ_PI2 / 2.0f) ed += FJ_PI2;

    const int drawX = (int)((ed + FJ_FOV) / (FJ_FOV * 2.0f) * (float)FJ_LW);
    if (drawX < -24 || drawX > FJ_LW + 24) continue;       // well off-screen

    int di = 0;
    for (int k = 0; k < 6; k++) {
      di = k;
      if (e.dist <= (float)FJ_RENDER_DIST[k]) break;
    }

    float o = e.own - e.dir + FJ_PI2 / 8.0f;
    while (o < 0.0f)     o += FJ_PI2;
    while (o > FJ_PI2)   o -= FJ_PI2;
    const int oi = (o > 0.0f && o < FJ_PI2 / 4.0f)            ? 0
                 : (o > FJ_PI2 / 4.0f && o < FJ_PI2 / 2.0f)   ? 1
                 : (o > FJ_PI2 / 2.0f && o < 3.0f * FJ_PI2 / 4.0f) ? 2 : 3;

    const FjXbm &s = FJ_ENEMY_SPR[oi][di];
    e.spr_d = (uint8_t)di;
    e.spr_o = (uint8_t)oi;
    e.sx    = (int16_t)(drawX - s.w / 2);
    e.sy    = (int16_t)(FJ_JY + (e.dist < 3.0f ? (int)(10.0f * e.dist) : 35));
    e.vis   = true;
  }
}

// ══════════════════════════════════════════════════════════════════════════════
//  Drawing
// ══════════════════════════════════════════════════════════════════════════════
static lv_area_t           fj_clip;      // the strip being drawn right now
static int                 fj_ox, fj_oy; // view origin on screen
static lv_draw_rect_dsc_t  fj_rd;

// Filled rectangle, view-relative px, inclusive. Culled against the strip
// before a draw task is ever created — most of a frame's rectangles lie in
// the other seven strips.
static inline void fj_fill(lv_layer_t *layer, int x1, int y1, int x2, int y2, lv_color_t c)
{
  lv_area_t a;
  a.x1 = fj_ox + x1;  a.y1 = fj_oy + y1;
  a.x2 = fj_ox + x2;  a.y2 = fj_oy + y2;
  if (a.y2 < fj_clip.y1 || a.y1 > fj_clip.y2 || a.x2 < fj_clip.x1 || a.x1 > fj_clip.x2) return;
  fj_rd.bg_color = c;
  lv_draw_rect(layer, &fj_rd, &a);
}

// An XBM (LSB-first, rows padded to a byte) at a logical position, 2x, with
// horizontal runs of set bits merged into one rectangle each.
static void fj_xbm(lv_layer_t *layer, int lx, int ly, int w, int h,
                   const uint8_t *bits, lv_color_t c)
{
  if (fj_oy + (ly + h) * FJ_S < fj_clip.y1 || fj_oy + ly * FJ_S > fj_clip.y2) return;
  const int stride = (w + 7) / 8;
  for (int y = 0; y < h; y++) {
    const int py = (ly + y) * FJ_S;
    if (fj_oy + py + 1 < fj_clip.y1 || fj_oy + py > fj_clip.y2) continue;
    int x = 0;
    while (x < w) {
      if ((bits[y * stride + (x >> 3)] >> (x & 7)) & 1) {
        const int xs = x;
        while (x < w && ((bits[y * stride + (x >> 3)] >> (x & 7)) & 1)) x++;
        fj_fill(layer, (lx + xs) * FJ_S, py, (lx + x) * FJ_S - 1, py + FJ_S - 1, c);
      } else {
        x++;
      }
    }
  }
}

// Tracer line between two logical points (original coordinates + the jet offset)
static void fj_tracer(lv_layer_t *layer, int x1, int y1, int x2, int y2, lv_color_t c)
{
  lv_draw_line_dsc_t l;
  lv_draw_line_dsc_init(&l);
  l.color = c;
  l.width = FJ_S;
  l.opa   = LV_OPA_COVER;
  l.p1.x  = fj_ox + (x1 + FJ_JX) * FJ_S;
  l.p1.y  = fj_oy + (y1 + FJ_JY) * FJ_S;
  l.p2.x  = fj_ox + (x2 + FJ_JX) * FJ_S;
  l.p2.y  = fj_oy + (y2 + FJ_JY) * FJ_S;
  lv_draw_line(layer, &l);
}

static void fj_draw_compass(lv_layer_t *layer)
{
  const lv_color_t tick = lv_color_make(200, 205, 225);
  const lv_color_t ltr  = lv_color_make(255, 220, 80);
  const int cx = FJ_LW / 2;
  const int x0 = cx - FJ_COMPASS_W / 2;

  fj_fill(layer, x0 * FJ_S, 0, x0 * FJ_S + FJ_S - 1, 6 * FJ_S - 1, tick);
  fj_fill(layer, (x0 + FJ_COMPASS_W) * FJ_S, 0, (x0 + FJ_COMPASS_W) * FJ_S + FJ_S - 1, 6 * FJ_S - 1, tick);

  const int base = (int)((fj_dir * (float)FJ_COMPASS_W) / FJ_PI2);
  for (int i = 0; i < FJ_COMPASS_W; i++) {
    if ((base + i) % 3 == 0)
      fj_fill(layer, (x0 + i) * FJ_S, 3 * FJ_S, (x0 + i) * FJ_S + FJ_S - 1, 3 * FJ_S + FJ_S - 1, tick);
  }

  // The cardinal letter slides along the bar as the heading sweeps its quadrant
  const float q  = FJ_PI2 / 4.0f;
  const float e8 = FJ_PI2 / 8.0f;
  const float span = (float)(FJ_COMPASS_W - 5) / q;
  const uint8_t *bits;
  float          from;
  if      (fj_dir >= e8        && fj_dir <= 3 * e8) { bits = fj_compass_n_bits; from = fj_dir - e8; }
  else if (fj_dir >= 3 * e8    && fj_dir <= 5 * e8) { bits = fj_compass_w_bits; from = fj_dir - 3 * e8; }
  else if (fj_dir >= 5 * e8    && fj_dir <= 7 * e8) { bits = fj_compass_s_bits; from = fj_dir - 5 * e8; }
  else if (fj_dir >= 7 * e8)                        { bits = fj_compass_e_bits; from = fj_dir - 7 * e8; }
  else                                              { bits = fj_compass_e_bits; from = fj_dir + e8; }
  fj_xbm(layer, x0 + (int)(from * span), 0, 5, 5, bits, ltr);
}

static void fj_draw_minimap(lv_layer_t *layer)
{
  // logical top-left. Round: up in the sky above the compass, centred — the
  // field's top-left corner is outside the glass there.
  const int mx = RUI(2, FJ_LW / 2 - FJ_MM_R - 1), my = RUI(4, -28);
  const int d  = (FJ_MM_R * 2 + 1) * FJ_S;
  lv_area_t a;
  a.x1 = fj_ox + mx * FJ_S;  a.y1 = fj_oy + my * FJ_S;
  a.x2 = a.x1 + d - 1;       a.y2 = a.y1 + d - 1;
  if (!(a.y2 < fj_clip.y1 || a.y1 > fj_clip.y2)) {
    lv_draw_rect_dsc_t c;
    lv_draw_rect_dsc_init(&c);
    c.radius       = LV_RADIUS_CIRCLE;
    c.bg_color     = lv_color_make(10, 30, 20);
    c.bg_opa       = LV_OPA_60;
    c.border_color = lv_color_make(130, 200, 150);
    c.border_width = 2;
    c.border_opa   = LV_OPA_COVER;
    lv_draw_rect(layer, &c, &a);
  }
  const lv_color_t cross = lv_color_make(130, 200, 150);
  const int ccx = mx + FJ_MM_R, ccy = my + FJ_MM_R;
  fj_fill(layer, (ccx - 1) * FJ_S, ccy * FJ_S, (ccx + 1) * FJ_S + FJ_S - 1, ccy * FJ_S + FJ_S - 1, cross);
  fj_fill(layer, ccx * FJ_S, (ccy - 1) * FJ_S, ccx * FJ_S + FJ_S - 1, (ccy + 1) * FJ_S + FJ_S - 1, cross);

  const lv_color_t red = lv_color_make(255, 70, 70);
  for (int i = 0; i < fj_en_n; i++) {
    const FjEnemy &e = fj_en[i];
    if (!e.mm_vis) continue;
    fj_fill(layer, (mx + e.mmx - 1) * FJ_S, (my + e.mmy - 1) * FJ_S,
                   (mx + e.mmx - 1) * FJ_S + FJ_S - 1, (my + e.mmy - 1) * FJ_S + FJ_S - 1, red);
  }
}

static void fj_draw_jet(lv_layer_t *layer)
{
  const int cx = FJ_LW / 2;
  const int jy = 43 + FJ_JY;
  if (fj_health <= 0) {
    fj_xbm(layer, cx - FJ_EXPLOSION_W / 2, jy, FJ_EXPLOSION_W, FJ_EXPLOSION_H,
           fj_explosion_bits, lv_color_make(255, 150, 30));
    return;
  }
  const lv_color_t body = lv_color_make(225, 230, 240);
  const lv_color_t fire = lv_color_make(255, 235, 90);

  if (fj_turning == FJ_T_LEFT) {
    fj_xbm(layer, cx - FJ_TURN_LEFT_W / 2, jy, FJ_TURN_LEFT_W, FJ_TURN_LEFT_H, fj_turn_left_bits, body);
    if (fj_firing) {
      fj_tracer(layer, 68, 45, 51, 38, fire);
      fj_tracer(layer, 55, 55, 51, 39, fire);
    }
  } else if (fj_turning == FJ_T_RIGHT) {
    fj_xbm(layer, cx - FJ_TURN_RIGHT_W / 2, jy, FJ_TURN_RIGHT_W, FJ_TURN_RIGHT_H, fj_turn_right_bits, body);
    if (fj_firing) {
      fj_tracer(layer, 60, 45, 75, 38, fire);
      fj_tracer(layer, 73, 55, 75, 39, fire);
    }
  } else {
    fj_xbm(layer, cx - FJ_FIGHTER_JET_STRAIGHT_W / 2, jy, FJ_FIGHTER_JET_STRAIGHT_W,
           FJ_FIGHTER_JET_STRAIGHT_H, fj_fighter_jet_straight_bits, body);
    if (fj_firing) {
      fj_tracer(layer, 56, 48, 64, 39, fire);
      fj_tracer(layer, 72, 48, 64, 39, fire);
    }
  }
}

// The Healing Force Shield: a translucent bubble around the jet. It breathes
// gently, and flickers through its last second so the player sees it ending.
static void fj_draw_shield(lv_layer_t *layer)
{
  if (fj_shield_left <= 0 || fj_health <= 0) return;
  if (fj_shield_left <= FJ_FPS && ((fj_tick / 3) & 1)) return;      // last-second flicker

  const int r = FJ_SHIELD_R + (int)((fj_tick / 4) % 3) - 1;         // breathe: r-1 .. r+1
  const int cx = FJ_FIELD_W / 2, cy = FJ_SHIELD_CY;
  lv_area_t a;
  a.x1 = fj_ox + cx - r;  a.y1 = fj_oy + cy - r;
  a.x2 = fj_ox + cx + r;  a.y2 = fj_oy + cy + r;
  if (a.y2 < fj_clip.y1 || a.y1 > fj_clip.y2) return;

  lv_draw_rect_dsc_t b;
  lv_draw_rect_dsc_init(&b);
  b.radius       = LV_RADIUS_CIRCLE;
  b.bg_color     = lv_color_make(90, 210, 255);
  b.bg_opa       = LV_OPA_20;
  b.border_color = lv_color_make(170, 240, 255);
  b.border_width = 3;
  b.border_opa   = LV_OPA_COVER;
  lv_draw_rect(layer, &b, &a);

  // A small specular highlight, top-left, so it reads as a bubble and not a ring
  lv_area_t h;
  h.x1 = a.x1 + r / 3;      h.y1 = a.y1 + r / 4;
  h.x2 = h.x1 + r / 3;      h.y2 = h.y1 + 3;
  lv_draw_rect_dsc_t hd;
  lv_draw_rect_dsc_init(&hd);
  hd.radius   = 2;
  hd.bg_color = lv_color_white();
  hd.bg_opa   = LV_OPA_60;
  if (!(h.y2 < fj_clip.y1 || h.y1 > fj_clip.y2)) lv_draw_rect(layer, &hd, &h);
}

static void fj_draw_cb(lv_event_t *e)
{
  lv_layer_t *layer = lv_event_get_layer(e);
  lv_obj_t   *obj   = lv_event_get_target_obj(e);
  lv_area_t   oa;
  lv_obj_get_coords(obj, &oa);
  fj_ox   = oa.x1 + FJ_FX;
  fj_oy   = oa.y1 + FJ_FY;
  fj_clip = layer->_clip_area;

  lv_draw_rect_dsc_init(&fj_rd);
  fj_rd.bg_opa = LV_OPA_COVER;

  // Sky in four bands, ground below the horizon
  const int hz = FJ_HORIZON * FJ_S;
  const lv_color_t sky[4] = { lv_color_make(8, 14, 46),  lv_color_make(16, 30, 82),
                              lv_color_make(30, 56, 122), lv_color_make(54, 96, 156) };
  // Round: the sky starts at the top of the view (above the field) and the
  // ground runs on to its bottom. LCD: exactly the field.
  const int top = -FJ_FY;
  const int bot = RUI(FJ_FIELD_H, DISP_V_RES - FJ_FY) - 1;
  const int x0  = -FJ_FX, x1 = RUI(FJ_FIELD_W, DISP_H_RES - FJ_FX) - 1;
  const int band = (hz - top) / 4;
  for (int i = 0; i < 4; i++)
    fj_fill(layer, x0, top + i * band, x1, (i == 3 ? hz : top + (i + 1) * band) - 1, sky[i]);
  fj_fill(layer, x0, hz,      x1, hz + 7,            lv_color_make(34, 74, 40));
  fj_fill(layer, x0, hz + 8,  x1, bot,               lv_color_make(20, 46, 26));
  fj_fill(layer, x0, hz - 1,  x1, hz,                lv_color_make(150, 180, 205));

  fj_draw_compass(layer);
  fj_draw_minimap(layer);

  // Enemies, in index order as in the original
  const lv_color_t foe = lv_color_make(255, 85, 60);
  for (int i = 0; i < fj_en_n; i++) {
    const FjEnemy &en = fj_en[i];
    if (!en.vis) continue;
    const FjXbm &s = FJ_ENEMY_SPR[en.spr_o][en.spr_d];
    fj_xbm(layer, en.sx, en.sy, s.w, s.h, s.bits, foe);
  }

  fj_draw_jet(layer);
  fj_draw_shield(layer);
}

// ══════════════════════════════════════════════════════════════════════════════
//  Status bar, banner
// ══════════════════════════════════════════════════════════════════════════════
static void fj_status_refresh()
{
  const int pct = (fj_health > 0 ? fj_health : 0) * 100 / (cfg.fj_health > 0 ? cfg.fj_health : 100);
  if (fj_hp_lbl && pct != fj_last_hp) {
    fj_last_hp = pct;
    lv_label_set_text_fmt(fj_hp_lbl, "Health: %d%%", pct);
    lv_obj_set_style_text_color(fj_hp_lbl,
      pct > 50 ? lv_color_make(90, 210, 120)
    : pct > 25 ? lv_color_make(255, 200, 60) : lv_color_make(240, 80, 80), 0);
  }
  if (fj_rd_lbl && (fj_round != fj_last_round || cfg.fj_high_score != fj_last_best)) {
    fj_last_round = fj_round;
    fj_last_best  = cfg.fj_high_score;
    lv_label_set_text_fmt(fj_rd_lbl, "Round: %d   Best: %d", fj_round + 1, cfg.fj_high_score);
  }
}

static void fj_shield_label_refresh()
{
  if (!fj_sh_lbl) return;
  const int secs = (fj_shield_left + FJ_FPS - 1) / FJ_FPS;       // 0 when down
  if (secs == fj_last_sh) return;
  fj_last_sh = secs;
  if (secs > 0) lv_label_set_text_fmt(fj_sh_lbl, "SHIELD  %ds", secs);
  lv_obj_set_hidden(fj_sh_lbl, secs == 0);
}

static void fj_banner_refresh()
{
  const bool show = (fj_phase == FJ_P_PLAY) && (fj_tick - fj_round_t0 < FJ_ROUND_TITLE) && fj_health > 0;
  if (fj_banner) {
    if (fj_banner_round != fj_round) {
      fj_banner_round = fj_round;
      lv_label_set_text_fmt(fj_banner, "ROUND %d", fj_round + 1);
    }
    lv_obj_set_hidden(fj_banner, !show);
  }
  if (fj_hint) {
    lv_obj_set_hidden(fj_hint, !(show && fj_round == 0));
  }
}

// ══════════════════════════════════════════════════════════════════════════════
//  Input
// ══════════════════════════════════════════════════════════════════════════════
static void fj_read_input()
{
  int  turn  = FJ_T_NONE;
  bool fast  = false;
  bool brake = false;
  bool fire  = false;

#if BOARD_HAS_JOYSTICK
  if (joy_active()) {
    // joy_x()/joy_y() are on-screen axes, already dead-zoned: +x right, +y up.
    const float x = joy_x(), y = joy_y();
    // Forward fires, exactly like the IMU's forward tilt: crossing the threshold
    // latches the guns on for a few frames, holding it keeps re-arming them.
    if (y > FJ_JOY_FIRE)       fj_fire_hold = FJ_FIRE_HOLD_FRAMES;
    else if (fj_fire_hold > 0) fj_fire_hold--;
    fire = fj_fire_hold > 0;

    // Pushing straight up, the thumb drifts sideways a little; while the guns are
    // on, ask for a more deliberate sideways push before turning.
    const float tx = fire ? FJ_JOY_TURN_FIRING : FJ_JOY_TURN;
    if      (x >  tx) turn = FJ_T_RIGHT;
    else if (x < -tx) turn = FJ_T_LEFT;
    fast  = fabsf(x) > FJ_JOY_TURN_FAST;
    brake = (y < -FJ_JOY_BRAKE);
  } else
#endif
  if (imuReady) {
    imu.update();
    imu.getAccel(&accelData); BOARD_IMU_REMAP(accelData);

    const float sign = (cfg.fj_invert_turn ? -1.0f : 1.0f) * FJ_TURN_SIGN;
    const float dy   = (accelData.accelY - fj_base_y) * sign;
    const float fwd  = (accelData.accelX - fj_base_x) * fj_fwd_sign;
    const float tt   = (float)cfg.fj_turn_tilt_percent / 100.0f;
    float       tf   = (float)cfg.fj_fast_tilt_percent / 100.0f;
    if (tf < tt + 0.05f) tf = tt + 0.05f;          // keep the two levels distinct
    const float ft   = (float)cfg.fj_fire_tilt_percent / 100.0f;

    if      (dy >  tt) turn = FJ_T_RIGHT;
    else if (dy < -tt) turn = FJ_T_LEFT;
    fast = fabsf(dy) > tf;                         // slow past tt, fast past tf

    // A forward flick latches the guns on for a moment; a held tilt keeps
    // re-arming that latch, so both a shake and a sustained lean fire.
    if (fwd > ft)             fj_fire_hold = FJ_FIRE_HOLD_FRAMES;
    else if (fj_fire_hold > 0) fj_fire_hold--;
    fire = fj_fire_hold > 0;

    // Braking wants a deliberate lean back, well past the fire threshold: the
    // recoil after a forward flick must not slam the brakes on.
    if (fwd < -ft * FJ_BRAKE_FACTOR) { if (fj_brake_cnt < 99) fj_brake_cnt++; }
    else                             fj_brake_cnt = 0;
    brake = fj_brake_cnt >= FJ_BRAKE_FRAMES;
  }

  fj_turning   = turn;
  fj_turn_fast = fast && turn != FJ_T_NONE;
  fj_braking   = brake;
  fj_firing    = fire && fj_shield_left == 0;   // no guns behind a shield
}

// ══════════════════════════════════════════════════════════════════════════════
//  IMU calibration — runs at game start and on every resume
// ══════════════════════════════════════════════════════════════════════════════
static void fj_cal_texts(const char *title, const char *sub)
{
  if (fj_cal_title) lv_label_set_text(fj_cal_title, title);
  if (fj_cal_sub)   lv_label_set_text(fj_cal_sub, sub);
}

static void fj_cal_close()
{
  if (fj_cal_card) { lv_obj_delete(fj_cal_card); fj_cal_card = nullptr; }
  fj_cal_title = fj_cal_sub = nullptr;
}

static void fj_cal_begin()
{
  fj_phase     = FJ_P_CAL;
  fj_cal_stage = FJ_C_REST;
  fj_cal_t0    = millis();
  fj_cal_sx = fj_cal_sy = 0.0f;
  fj_cal_n     = 0;
  fj_cal_hits  = 0;
  fj_turning = FJ_T_NONE;  fj_turn_fast = false;  fj_braking = false;  fj_firing = false;
  fj_fire_hold = 0;        fj_brake_cnt = 0;

  if (!fj_cal_card && apps_cont) {
    fj_cal_card = lv_obj_create(apps_cont);
    lv_obj_set_size(fj_cal_card, RS(250), RS(84));
    lv_obj_align(fj_cal_card, LV_ALIGN_CENTER, 0, RS(-6));
    lv_obj_set_style_bg_color(fj_cal_card, lv_color_make(10, 14, 34), 0);
    lv_obj_set_style_bg_opa(fj_cal_card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(fj_cal_card, lv_color_make(120, 160, 220), 0);
    lv_obj_set_style_border_width(fj_cal_card, 2, 0);
    lv_obj_set_style_radius(fj_cal_card, 8, 0);
    lv_obj_set_style_pad_all(fj_cal_card, 0, 0);
    lv_obj_set_scrollable(fj_cal_card, false);
    lv_obj_set_clickable(fj_cal_card, false);     // taps fall through to the field

    fj_cal_title = lv_label_create(fj_cal_card);
    lv_obj_set_style_text_font(fj_cal_title, RF_24, 0);
    lv_obj_set_style_text_color(fj_cal_title, lv_color_white(), 0);
    lv_obj_align(fj_cal_title, LV_ALIGN_CENTER, 0, RS(-14));

    fj_cal_sub = lv_label_create(fj_cal_card);
    lv_obj_set_style_text_font(fj_cal_sub, RF_MONOHINT, 0);
    lv_obj_set_style_text_color(fj_cal_sub, lv_color_make(120, 200, 140), 0);
    lv_obj_align(fj_cal_sub, LV_ALIGN_CENTER, 0, RS(22));
  }
  fj_cal_texts("Hold steady", "calibrating...");
}

static void fj_cal_finish()
{
  fj_cal_close();
  fj_phase = FJ_P_PLAY;
  fj_fire_hold = 0;
  fj_brake_cnt = 0;
  fj_sfx(fj_fresh ? 7 : 2);  // new game: the GBC title jingle C5 E5 A5 C6; resume: a tick
  fj_fresh = false;
}

// One calibration tick (called from the game tick, ~20 Hz)
static void fj_cal_step()
{
  if (!imuReady) { fj_cal_finish(); return; }
  imu.update();
  imu.getAccel(&accelData); BOARD_IMU_REMAP(accelData);
  const float ax = accelData.accelX, ay = accelData.accelY;
  const uint32_t now = millis();

  switch (fj_cal_stage) {
    case FJ_C_REST: {
      if (fj_cal_n > 0) {
        const float mx = fj_cal_sx / (float)fj_cal_n, my = fj_cal_sy / (float)fj_cal_n;
        if (fabsf(ax - mx) > 0.12f || fabsf(ay - my) > 0.12f) {   // moved — start over
          fj_cal_n = 0;  fj_cal_sx = fj_cal_sy = 0.0f;  fj_cal_t0 = now;
        }
      }
      fj_cal_sx += ax;  fj_cal_sy += ay;  fj_cal_n++;
      if (now - fj_cal_t0 >= 700 && fj_cal_n >= 8) {
        fj_base_x = fj_cal_sx / (float)fj_cal_n;
        fj_base_y = fj_cal_sy / (float)fj_cal_n;
        fj_cal_stage = FJ_C_FWD;
        fj_cal_t0 = now;  fj_cal_hits = 0;
        fj_cal_texts("Tilt FORWARD", "this is your fire direction");
        fj_sfx(2);
      }
      break;
    }
    case FJ_C_FWD: {
      const float d = ax - fj_base_x;
      if (fabsf(d) > 0.25f) {
        if (++fj_cal_hits >= 2) {
          fj_fwd_sign  = (d > 0.0f) ? 1.0f : -1.0f;
          fj_cal_stage = FJ_C_LEVEL;
          fj_cal_t0 = now;  fj_cal_hits = 0;
          fj_cal_sx = fj_cal_sy = 0.0f;  fj_cal_n = 0;
          fj_cal_texts("Level again", "bring it back to rest");
          fj_sfx(2);
        }
      } else {
        fj_cal_hits = 0;
        if (now - fj_cal_t0 > 5000) {                 // nothing seen — keep the default
          fj_fwd_sign  = 1.0f;
          fj_cal_stage = FJ_C_LEVEL;
          fj_cal_t0 = now;  fj_cal_hits = 0;
          fj_cal_sx = fj_cal_sy = 0.0f;  fj_cal_n = 0;
          fj_cal_texts("Level again", "bring it back to rest");
        }
      }
      break;
    }
    default: {   // FJ_C_LEVEL — wait for rest, then re-take the baseline there
      if (fabsf(ax - fj_base_x) < 0.12f && fabsf(ay - fj_base_y) < 0.2f) {
        fj_cal_sx += ax;  fj_cal_sy += ay;  fj_cal_n++;
        if (++fj_cal_hits >= 6) {
          fj_base_x = fj_cal_sx / (float)fj_cal_n;
          fj_base_y = fj_cal_sy / (float)fj_cal_n;
          fj_cal_finish();
        }
      } else {
        fj_cal_hits = 0;  fj_cal_sx = fj_cal_sy = 0.0f;  fj_cal_n = 0;
        if (now - fj_cal_t0 > 3500) fj_cal_finish();  // never trap the player here
      }
      break;
    }
  }
}

// ══════════════════════════════════════════════════════════════════════════════
//  Game tick
// ══════════════════════════════════════════════════════════════════════════════
static void fj_over_cb(lv_timer_t *t)
{
  lv_timer_delete(t);
  fj_over_timer = nullptr;
  if (!fj_running) return;
  fj_show_popup();
}

static void fj_on_death()
{
  fj_phase   = FJ_P_OVER;
  fj_shield_left = 0;
  fj_turning = FJ_T_NONE;  fj_turn_fast = false;  fj_braking = false;  fj_firing = false;

  // Score is rounds survived — what the original's game-over screen prints
  if (fj_round > cfg.fj_high_score) {
    cfg.fj_high_score = fj_round;
    fj_beat_high      = true;
    save_config();
  }
  fj_sfx(fj_beat_high ? 9 : 8);      // the GBC port's game-over / new-best jingles

  // Leave the explosion on screen for a beat before the popup covers it
  fj_over_timer = lv_timer_create(fj_over_cb, 1200, nullptr);
  lv_timer_set_repeat_count(fj_over_timer, 1);
}

static void fj_tick_cb(lv_timer_t * /*t*/)
{
  if (!fj_running || !apps_cont || !fj_view) return;

  if (fj_phase == FJ_P_CAL) {
    fj_cal_step();
  } else if (fj_phase == FJ_P_PLAY) {
    fj_read_input();
    fj_update();
    // One sound per frame, most important first: round cleared > enemy down
    // > hit taken > hit deflected. A hit never cuts in on a kill or round
    // tune that is still playing; the fatal hit is left to the game-over tune.
    if (fj_round_pend) {
      fj_sfx(1);
    } else if (fj_kill_pend) {
      fj_sfx(0);
    } else if (fj_hurt_pend && fj_health > 0 && !tune_timer) {
      fj_sfx(4);
    } else if (fj_deflect_pend && !tune_timer) {
      fj_sfx(5);
    }
    fj_round_pend = fj_kill_pend = fj_hurt_pend = fj_deflect_pend = false;
    if (fj_health <= 0) fj_on_death();
    fj_prepare_render();
    fj_status_refresh();
    fj_banner_refresh();
    fj_shield_label_refresh();
  } else {
    return;                         // paused / over: nothing moves, nothing redraws
  }
  lv_obj_invalidate(fj_view);
}

// ══════════════════════════════════════════════════════════════════════════════
//  Pause, popups, input callbacks
// ══════════════════════════════════════════════════════════════════════════════
static void fj_stop_timers()
{
  if (fj_timer)      { lv_timer_delete(fj_timer);      fj_timer      = nullptr; }
  if (fj_over_timer) { lv_timer_delete(fj_over_timer); fj_over_timer = nullptr; }
}

static void fj_stop()
{
  BOARD_SPEAKER_HOLD(false);
  const bool was_running = fj_running;
  fj_running = false;
  fj_phase   = FJ_P_PLAY;
  fj_stop_timers();
  // Same reasoning as tq_stop(): a tune on the shared timer outlives the game
  if (was_running) tune_stop();
  fj_view = fj_hp_lbl = fj_rd_lbl = fj_banner = fj_hint = fj_sh_lbl = nullptr;
  fj_cal_card = fj_cal_title = fj_cal_sub = nullptr;
  fj_pause_pop = fj_pop = nullptr;
}

// Raise the Healing Force Shield. Only while actually flying: not during
// calibration, pause or game over, not when already up, not on cooldown.
static void fj_shield_activate()
{
  if (!fj_running || fj_phase != FJ_P_PLAY || fj_health <= 0) return;
  if (fj_shield_left > 0 || fj_shield_cool > 0) return;
  fj_shield_left = cfg.fj_shield_sec * FJ_FPS;
  fj_heal_acc    = 0.0f;
  fj_firing      = false;
  fj_fire_hold   = 0;
  fj_sfx(3);
}

// Was the press that just fired this event on the left or right quarter?
static bool fj_press_on_side()
{
  lv_point_t p;
  lv_indev_get_point(lv_indev_active(), &p);
#if BOARD_ROUND_UI
  const int W = DISP_H_RES;   // round-native: apps_cont is the whole panel
#else
  p.x -= BOARD_VIEW_X;        // panel -> legacy stage coordinates (0 on the LCD boards)
  const int W = FJ_FIELD_W;
#endif
  return (p.x < W / 4) || (p.x >= W - W / 4);
}

static void fj_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (lv_indev_get_gesture_dir(lv_indev_active()) != LV_DIR_NONE) return;   // a swipe
  if (fj_press_on_side()) fj_shield_activate();     // left / right 25%
  else                    fj_pause_game();          // centre 50%
}

// The touch layer's hold: centre exits, as everywhere else. A hold on either
// side raises the shield too, so a slow tap there is never lost and the sides
// can never exit by accident.
static void fj_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  if (lv_indev_get_gesture_dir(lv_indev_active()) != LV_DIR_NONE) return;
  if (fj_press_on_side()) { fj_shield_activate(); return; }
  apps_longpress_cb(e);
}

// Hold on a popup always exits, wherever on the popup it lands.
static void fj_popup_exit_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  if (lv_indev_get_gesture_dir(lv_indev_active()) != LV_DIR_NONE) return;
  apps_longpress_cb(e);
}

static void fj_pause_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  fj_resume_game();
}

static void fj_popup_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  fj_game_start();                 // straight back in (and through calibration)
}

static lv_obj_t *fj_make_popup(lv_color_t border)
{
  lv_obj_t *pop = lv_obj_create(apps_cont);
  lv_obj_set_size(pop, RS(240), RS(110));
  lv_obj_align(pop, LV_ALIGN_CENTER, 0, 0);
  lv_obj_set_style_bg_color(pop, lv_color_make(10, 14, 34), 0);
  lv_obj_set_style_bg_opa(pop, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(pop, border, 0);
  lv_obj_set_style_border_width(pop, 2, 0);
  lv_obj_set_style_radius(pop, 8, 0);
  lv_obj_set_style_pad_all(pop, 0, 0);
  lv_obj_set_scrollable(pop, false);
  lv_obj_add_event_cb(pop, fj_popup_exit_cb, LV_EVENT_LONG_PRESSED, nullptr);
  return pop;
}

static void fj_pause_game()
{
  if (!fj_running || fj_phase != FJ_P_PLAY || fj_pause_pop) return;
  fj_phase   = FJ_P_PAUSED;
  fj_turning = FJ_T_NONE;  fj_turn_fast = false;  fj_braking = false;  fj_firing = false;
  fj_fire_hold = 0;

  fj_pause_pop = fj_make_popup(lv_color_make(120, 160, 220));
  lv_obj_add_event_cb(fj_pause_pop, fj_pause_tap_cb, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *t = lv_label_create(fj_pause_pop);
  lv_label_set_text(t, "Paused");
  lv_obj_set_style_text_font(t, RF_24, 0);
  lv_obj_set_style_text_color(t, lv_color_white(), 0);
  lv_obj_align(t, LV_ALIGN_CENTER, 0, RS(-14));

  lv_obj_t *s = lv_label_create(fj_pause_pop);
  lv_label_set_text(s, (imuReady && !joy_active()) ? "tap: resume + recalibrate"
                                                   : "tap: resume");
  lv_obj_set_style_text_font(s, RF_14, 0);
  lv_obj_set_style_text_color(s, lv_color_make(160, 200, 255), 0);
  lv_obj_align(s, LV_ALIGN_CENTER, 0, RS(14));

  lv_obj_t *h = lv_label_create(fj_pause_pop);
  lv_label_set_text(h, "hold: exit");
  lv_obj_set_style_text_font(h, RF_HINT, 0);
  lv_obj_set_style_text_color(h, lv_color_make(80, 80, 120), 0);
  lv_obj_align(h, LV_ALIGN_BOTTOM_MID, 0, RS(-6));
}

static void fj_resume_game()
{
  if (!fj_running || fj_phase != FJ_P_PAUSED) return;
  if (fj_pause_pop) { lv_obj_delete(fj_pause_pop); fj_pause_pop = nullptr; }
  // The way the device is held has almost certainly changed while paused
  if (imuReady && !joy_active()) fj_cal_begin();
  else                           fj_phase = FJ_P_PLAY;
  if (fj_view) lv_obj_invalidate(fj_view);
}

static void fj_show_popup()
{
  if (!apps_cont || fj_pop) return;
  fj_pop = fj_make_popup(lv_color_make(120, 160, 220));
  lv_obj_add_event_cb(fj_pop, fj_popup_tap_cb, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *title = lv_label_create(fj_pop);
  if (fj_beat_high) {
    lv_label_set_text(title, "New High Score!");
    lv_obj_set_style_text_color(title, lv_color_make(255, 220, 60), 0);
  } else {
    lv_label_set_text(title, "GAME OVER");
    lv_obj_set_style_text_color(title, lv_color_make(220, 80, 80), 0);
  }
  lv_obj_set_style_text_font(title, RF_14, 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, RS(8));

  lv_obj_t *score = lv_label_create(fj_pop);
  lv_label_set_text_fmt(score, "survived %d %s", fj_round, fj_round == 1 ? "round" : "rounds");
  lv_obj_set_style_text_font(score, RF_16, 0);
  lv_obj_set_style_text_color(score, lv_color_white(), 0);
  lv_obj_align(score, LV_ALIGN_CENTER, 0, RS(-8));

  lv_obj_t *best = lv_label_create(fj_pop);
  lv_label_set_text_fmt(best, "Best: %d", cfg.fj_high_score);
  lv_obj_set_style_text_font(best, RF_14, 0);
  lv_obj_set_style_text_color(best, lv_color_make(160, 200, 255), 0);
  lv_obj_align(best, LV_ALIGN_CENTER, 0, RS(16));

  lv_obj_t *hint = lv_label_create(fj_pop);
  lv_label_set_text(hint, "tap: play again  hold: exit");
  lv_obj_set_style_text_font(hint, RF_HINT, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(80, 80, 120), 0);
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, RS(-6));
}

// ── Start / restart ──────────────────────────────────────────────────────────
static lv_obj_t *fj_label(lv_obj_t *parent, const lv_font_t *font, lv_color_t col)
{
  lv_obj_t *l = lv_label_create(parent);
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, col, 0);
  return l;
}

static void fj_game_start()
{
  BOARD_SPEAKER_HOLD(true);   // AMOLED: amp warm, so short hit/kill sounds play in full
  fj_stop_timers();
  tune_stop();                       // "tap: play again" lands mid-tune

  fj_dir       = FJ_PI2 / 4.0f;     // north
  fj_turning   = FJ_T_NONE;
  fj_braking   = false;
  fj_firing    = false;
  fj_health    = cfg.fj_health;
  fj_tick      = 0;
  fj_beat_high = false;
  fj_kill_pend = fj_round_pend = fj_hurt_pend = fj_deflect_pend = false;
  fj_fire_hold = 0;
  fj_brake_cnt = 0;
  fj_shield_left = 0;  fj_shield_cool = 0;  fj_heal_acc = 0.0f;  fj_dmg_acc = 0.0f;
  fj_last_hp = fj_last_round = fj_last_best = fj_banner_round = -1;
  fj_last_sh = -1;
  fj_init_round(0);
  fj_prepare_render();

  lv_obj_clean(apps_cont);
  app_subphase = 1;
  fj_view = fj_hp_lbl = fj_rd_lbl = fj_banner = fj_hint = fj_sh_lbl = nullptr;
  fj_cal_card = fj_cal_title = fj_cal_sub = nullptr;
  fj_pause_pop = fj_pop = nullptr;

  // Touch layer at the bottom of the z-order: tap pauses, hold exits. Nothing
  // above it is clickable, so every press lands here.
  lv_obj_t *zone = lv_obj_create(apps_cont);
  lv_obj_set_size(zone, RUI(320, DISP_H_RES), RUI(172, DISP_V_RES));
  lv_obj_set_pos(zone, 0, 0);
  lv_obj_set_style_bg_opa(zone, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(zone, 0, 0);
  lv_obj_set_style_pad_all(zone, 0, 0);
  lv_obj_set_style_radius(zone, 0, 0);
  lv_obj_set_scrollable(zone, false);
  lv_obj_add_event_cb(zone, fj_tap_cb,       LV_EVENT_CLICKED,      nullptr);
  lv_obj_add_event_cb(zone, fj_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);

  // The field
  fj_view = lv_obj_create(apps_cont);
  lv_obj_set_size(fj_view, RUI(FJ_FIELD_W, DISP_H_RES), RUI(FJ_FIELD_H, DISP_V_RES));
  lv_obj_set_pos(fj_view, 0, 0);
  lv_obj_set_style_bg_opa(fj_view, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(fj_view, 0, 0);
  lv_obj_set_style_pad_all(fj_view, 0, 0);
  lv_obj_set_style_radius(fj_view, 0, 0);
  lv_obj_set_scrollable(fj_view, false);
  lv_obj_set_clickable(fj_view, false);
  lv_obj_add_event_cb(fj_view, fj_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);

  // Banner and first-round controls hint
  fj_banner = fj_label(apps_cont, RF_24, lv_color_white());
  lv_obj_align(fj_banner, RUI(LV_ALIGN_TOP_MID, LV_ALIGN_CENTER), 0, RUI(34, -58));
  lv_label_set_text(fj_banner, "ROUND 1");

  fj_hint = fj_label(apps_cont, RF_MONOHINT, lv_color_make(255, 235, 140));
  lv_obj_set_style_text_align(fj_hint, LV_TEXT_ALIGN_CENTER, 0);
  lv_label_set_text(fj_hint, joy_active() ? "stick: steer . push up: fire\nclick / tap sides: shield"
                                          : "tilt: steer . forward: fire\ntap sides: shield");
  lv_obj_align(fj_hint, RUI(LV_ALIGN_TOP_MID, LV_ALIGN_CENTER), 0, RUI(58, -14));

  fj_sh_lbl = fj_label(apps_cont, RF_MONO14, lv_color_make(150, 235, 255));
  lv_label_set_text(fj_sh_lbl, "");
  lv_obj_align(fj_sh_lbl, RUI(LV_ALIGN_TOP_MID, LV_ALIGN_CENTER), 0, RUI(18, 192));
  lv_obj_set_hidden(fj_sh_lbl, true);

  // Status bar: Health (left) / Round + Best (right)
#if BOARD_ROUND_UI
  // Round: stacked in the ground below the field, centred
  fj_hp_lbl = fj_label(apps_cont, RF_MONO14, lv_color_make(90, 210, 120));
  lv_obj_set_style_text_align(fj_hp_lbl, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_width(fj_hp_lbl, 300);
  lv_obj_align(fj_hp_lbl, LV_ALIGN_CENTER, 0, 130);

  fj_rd_lbl = fj_label(apps_cont, RF_MONO14, lv_color_make(180, 180, 100));
  lv_obj_set_style_text_align(fj_rd_lbl, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_width(fj_rd_lbl, 300);
  lv_obj_align(fj_rd_lbl, LV_ALIGN_CENTER, 0, 160);
#else
  fj_hp_lbl = fj_label(apps_cont, &dejavu_mono_14, lv_color_make(90, 210, 120));
  lv_obj_set_style_text_align(fj_hp_lbl, LV_TEXT_ALIGN_LEFT, 0);
  lv_obj_set_pos(fj_hp_lbl, 4, FJ_STATUS_Y);
  lv_obj_set_size(fj_hp_lbl, 150, 16);

  fj_rd_lbl = fj_label(apps_cont, &dejavu_mono_14, lv_color_make(180, 180, 100));
  lv_obj_set_style_text_align(fj_rd_lbl, LV_TEXT_ALIGN_RIGHT, 0);
  lv_obj_set_pos(fj_rd_lbl, 146, FJ_STATUS_Y);
  lv_obj_set_size(fj_rd_lbl, 170, 16);
#endif

  fj_running = true;
  fj_phase   = FJ_P_PLAY;
  fj_status_refresh();
  fj_banner_refresh();
  fj_shield_label_refresh();
  fj_timer = lv_timer_create(fj_tick_cb, FJ_TICK_MS, nullptr);

  fj_fresh = true;
  if (imuReady && !joy_active()) fj_cal_begin();     // calibrate before the first frame of play
  else { fj_sfx(7); fj_fresh = false; }               // no calibration: start jingle now
  lv_obj_invalidate(fj_view);
}

// ══════════════════════════════════════════════════════════════════════════════
//  END FIGHTER JET
// ══════════════════════════════════════════════════════════════════════════════

// ══════════════════════════════════════════════════════════════════════════════
//  MATH. RIGHT?  (apps_idx == APP_IDX_MATH)
//
//  A sum appears with an answer that is sometimes right and sometimes wrong:
//
//      Score: 4            21s            Best: 9     ← status bar
//      ▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬                      ← time left, shrinking
//
//                     9 + 5 = 13
//
//      < X               swipe or tilt              ✓ >
//
//  Say whether it is right before the per-exercise countdown (cfg.mr_seconds)
//  runs out. Right answer → +1 and the next sum. Wrong answer or timeout →
//  game over. There is no win state; the score is the run of correct answers,
//  and each mode keeps its own best ([math] high_score / hard_high_score).
//
//  Modes (picked on the shared GAME MODE CAROUSEL):
//    Easy — + and -, results below cfg.mr_easy_max (default 20).
//    Hard — + and - below cfg.mr_hard_add_max, plus x and / from the times
//           tables up to cfg.mr_table_max. Divisions always come out whole.
//
//  Input — all three are live together, whichever the board has:
//    SWIPE    right = right, left = wrong. Every board.
//    TILT     C6 with an IMU. Same axis and sign as the brightness tilt:
//             accelY < 0 is a tilt to the right. Leaning past tilt_percent
//             answers; the device then has to come back towards level before
//             the next sum accepts a tilt, so one held lean cannot answer two.
//    JOYSTICK S3 with "Extra Games" on. Push right/left, same re-arm rule.
//             The stick button pauses / resumes / restarts (joy_click_dispatch).
//  Tap pauses (the sum is hidden while paused), long-press exits.
//
//  Wrong answers shown are deliberately plausible: off by 1-3 for + and -,
//  a neighbouring table fact (off by one of the factors) for x, off by 1-2
//  for /. Never negative, and in Easy never at or past the result cap, so the
//  size of a number never gives the answer away.
//
//  The high score is written to config.ini once per game (at game over or on
//  exit), never per answer, to keep flash/SD writes down.
// ══════════════════════════════════════════════════════════════════════════════

#define MR_STATUS_Y       2    // px — status bar at the TOP for this game
#define MR_BAR_X          4
#define MR_BAR_Y         21
#define MR_BAR_W        312
#define MR_BAR_H          4
#define MR_POLL_MS       40    // ms — countdown + tilt/stick, ~25 Hz
#define MR_SETTLE_MS    300    // ms after a new sum before a lean can answer it
#define MR_NOTE_MS     1000    // ms a lean may stay un-re-armed before we nag
#define MR_REARM_F     0.5f    // lean (fraction of the answer threshold) that re-arms
#define MR_JOY_PUSH    0.6f    // stick deflection that answers (same as carousel paging)
#define MR_OK_MS        450    // ms of green flash after a correct answer
#define MR_OVER_MS     1800    // ms the reveal stays readable before the popup
#define MR_WARN_SEC       5    // last seconds tick and turn red
#define MR_EQ_MAX_W     304    // px — wider than this drops to the 24 px font

enum { MR_P_ASK = 0, MR_P_FEEDBACK, MR_P_OVER };
enum { MR_OP_ADD = 0, MR_OP_SUB, MR_OP_MUL, MR_OP_DIV };
static const char MR_OP_CH[4] = { '+', '-', 'x', '/' };

// mr_mode is declared ahead of the GAME MODE CAROUSEL, which owns it.
static bool mr_running     = false;
static bool mr_paused      = false;
static bool mr_resume_next = false;   // paused during the green flash: next sum on resume
static bool mr_beat_high   = false;   // this run set a new record
static bool mr_high_dirty  = false;   // record changed but not yet written to config.ini
static int  mr_phase       = MR_P_ASK;
static int  mr_score       = 0;

// The current exercise
static int  mr_a = 0, mr_b = 0, mr_op = MR_OP_ADD;
static int  mr_result = 0;            // the true answer
static int  mr_shown  = 0;            // the answer on screen
static bool mr_truth  = true;         // mr_shown == mr_result
static int  mr_last_a = -1, mr_last_b = -1, mr_last_op = -1;
static bool mr_last_truth = false;
static int  mr_truth_run  = 0;        // consecutive sums with the same truth value

// Countdown
static uint32_t mr_ask_t0       = 0;  // millis() the current sum appeared (or resumed)
static uint32_t mr_deadline     = 0;  // millis() it times out
static uint32_t mr_remaining_ms = 0;  // banked while paused
static int      mr_shown_sec    = -1; // last second count drawn
static int      mr_bar_px       = -1; // last bar width drawn
static int      mr_bar_tint     = -1; // 0 green, 1 amber, 2 red

// Lean input (tilt or stick)
static bool mr_armed      = false;
static int  mr_note_state = -1;       // 0 = input hint, 1 = "level the device"

static lv_obj_t   *mr_score_lbl  = nullptr;
static lv_obj_t   *mr_time_lbl   = nullptr;
static lv_obj_t   *mr_hi_lbl     = nullptr;
static lv_obj_t   *mr_bar        = nullptr;
static lv_obj_t   *mr_eq_lbl     = nullptr;
static lv_obj_t   *mr_fix_lbl    = nullptr;   // reveal line under the sum at game over
static lv_obj_t   *mr_left_lbl   = nullptr;
static lv_obj_t   *mr_right_lbl  = nullptr;
static lv_obj_t   *mr_note_lbl   = nullptr;
static lv_obj_t   *mr_pop        = nullptr;   // game-over popup
static lv_obj_t   *mr_pause_pop  = nullptr;
static lv_timer_t *mr_poll_timer = nullptr;
static lv_timer_t *mr_step_timer = nullptr;   // one-shot: next sum / game-over popup
static lv_timer_t *mr_beep_timer = nullptr;   // one-shot: silence a beep

static void mr_ask(void);
static void mr_pause_game(void);
static void mr_resume_game(void);

// Best score of the mode being played
static int &mr_high()
{
  return mr_mode == GM_MODE_HARD ? cfg.mr_hard_high_score : cfg.mr_high_score;
}

// Results of + and - stay below this
static int mr_add_max()
{
  return mr_mode == GM_MODE_HARD ? cfg.mr_hard_add_max : cfg.mr_easy_max;
}

// ── Beeps ────────────────────────────────────────────────────────────────────
// Non-blocking, with a kept handle so a pending "off" can be cancelled before a
// tune takes the buzzer (otherwise it would cut the tune's first note short).
static void mr_beep_cancel()
{
  if (mr_beep_timer) { lv_timer_delete(mr_beep_timer); mr_beep_timer = nullptr; }
}

static void mr_beep_off_cb(lv_timer_t *t)
{
  lv_timer_delete(t);
  mr_beep_timer = nullptr;
  BOARD_BUZZER_WRITE(0);
  BOARD_BUZZER_FREQ(2000);   // restore alarm freq
}

static void mr_beep(int freq, int ms)
{
  if (!cfg.menu_sounds) return;
  if (tune_timer) return;                     // never trample a tune in progress
  mr_beep_cancel();
  BOARD_BUZZER_FREQ(freq);
  BOARD_BUZZER_WRITE(80);
  mr_beep_timer = lv_timer_create(mr_beep_off_cb, ms, nullptr);
  lv_timer_set_repeat_count(mr_beep_timer, 1);
}

// ── Persist the record (once per game, not per answer) ───────────────────────
static void mr_flush_high()
{
  if (!mr_high_dirty) return;
  mr_high_dirty = false;
  save_config();
}

// ── Exercise generator ───────────────────────────────────────────────────────
static int mr_wrong_answer()
{
  // Upper bound (exclusive) for a believable wrong answer. + and - must stay
  // under the same cap as the real results, or "21" in Easy would be a giveaway.
  const int lim = (mr_op <= MR_OP_SUB) ? mr_add_max() : 1000;
  const int lo  = (mr_op <= MR_OP_SUB) ? 0 : 1;

  for (int tries = 0; tries < 12; tries++) {
    int d;
    switch (mr_op) {
      case MR_OP_MUL: {
        const int k = random(4);
        d = (k == 0) ? mr_a : (k == 1) ? mr_b : (k == 2) ? (int)random(1, 3) : 10;
        break;
      }
      case MR_OP_DIV:
        d = random(1, 3);
        break;
      default:
        d = random(1, 4);
        if (lim > 30 && random(5) == 0) d = 10;   // the classic tens slip
        break;
    }
    if (random(2)) d = -d;
    const int c = mr_result + d;
    if (d == 0 || c == mr_result || c < lo || c >= lim) continue;
    return c;
  }
  return (mr_result + 1 < lim) ? mr_result + 1 : mr_result - 1;
}

static void mr_new_problem()
{
  const int nops = (mr_mode == GM_MODE_HARD) ? 4 : 2;
  const int amax = mr_add_max();
  const int tmax = cfg.mr_table_max;

  for (int tries = 0; tries < 4; tries++) {
    mr_op = random(nops);
    switch (mr_op) {
      case MR_OP_ADD:
        mr_result = random(2, amax);              // 2 .. amax-1
        mr_a      = random(1, mr_result);         // both operands >= 1
        mr_b      = mr_result - mr_a;
        break;
      case MR_OP_SUB:
        mr_a      = random(1, amax);              // 1 .. amax-1
        mr_b      = random(1, mr_a + 1);          // result 0 .. a-1
        mr_result = mr_a - mr_b;
        break;
      case MR_OP_MUL:
        mr_a      = random(2, tmax + 1);
        mr_b      = random(1, tmax + 1);
        if (random(2)) { int t = mr_a; mr_a = mr_b; mr_b = t; }
        mr_result = mr_a * mr_b;
        break;
      default:                                    // MR_OP_DIV — always whole
        mr_result = random(1, tmax + 1);
        mr_b      = random(2, tmax + 1);
        mr_a      = mr_result * mr_b;
        break;
    }
    if (!(mr_op == mr_last_op && mr_a == mr_last_a && mr_b == mr_last_b)) break;
  }
  mr_last_op = mr_op; mr_last_a = mr_a; mr_last_b = mr_b;

  // 50/50, but never more than three of the same in a row — a long streak
  // reads as a pattern and invites guessing.
  bool truth = random(2);
  if (mr_truth_run >= 3 && truth == mr_last_truth) truth = !truth;
  mr_truth_run  = (truth == mr_last_truth) ? mr_truth_run + 1 : 1;
  mr_last_truth = truth;

  mr_truth = truth;
  mr_shown = truth ? mr_result : mr_wrong_answer();
}

// ── Drawing ──────────────────────────────────────────────────────────────────
static void mr_status_refresh()
{
  if (mr_score_lbl) lv_label_set_text_fmt(mr_score_lbl, "Score: %d", mr_score);
  if (mr_hi_lbl)    lv_label_set_text_fmt(mr_hi_lbl,    "Best: %d",  mr_high());
}

static void mr_show_equation(lv_color_t col)
{
  if (!mr_eq_lbl) return;
  char buf[32];
  snprintf(buf, sizeof(buf), "%d %c %d = %d", mr_a, MR_OP_CH[mr_op], mr_b, mr_shown);
  lv_obj_set_style_text_font(mr_eq_lbl, &lv_font_montserrat_48, 0);
  lv_label_set_text(mr_eq_lbl, buf);
  // The widest sums ("12 x 12 = 144") fit at 48 px with a few pixels to spare;
  // measure anyway so a config at its limits can never clip.
  lv_obj_update_layout(mr_eq_lbl);
  if (lv_obj_get_width(mr_eq_lbl) > MR_EQ_MAX_W)
    lv_obj_set_style_text_font(mr_eq_lbl, &lv_font_montserrat_24, 0);
  lv_obj_set_style_text_color(mr_eq_lbl, col, 0);
  lv_obj_align(mr_eq_lbl, LV_ALIGN_CENTER, 0, -8);
}

// 0 = neither, -1 = "wrong" side lit, +1 = "right" side lit
static void mr_sides(int lit)
{
  if (mr_left_lbl)
    lv_obj_set_style_text_color(mr_left_lbl,
      lit < 0 ? lv_color_make(255, 90, 90) : lv_color_make(150, 60, 60), 0);
  if (mr_right_lbl)
    lv_obj_set_style_text_color(mr_right_lbl,
      lit > 0 ? lv_color_make(90, 255, 120) : lv_color_make(60, 150, 80), 0);
}

static const char *mr_note_text(int state)
{
  if (state == 1) return joy_active() ? "centre the stick" : "level the device";
  if (joy_active()) return "swipe or push";
  if (imuReady)     return "swipe or tilt";
  return "swipe";
}

static void mr_note_set(int state)
{
  if (state == mr_note_state || !mr_note_lbl) return;
  mr_note_state = state;
  lv_label_set_text(mr_note_lbl, mr_note_text(state));
  lv_obj_set_style_text_color(mr_note_lbl,
    state ? lv_color_make(230, 180, 80) : lv_color_make(90, 95, 130), 0);
}

// Second counter + shrinking bar. Only touches LVGL when something visible
// changes, since this runs 25 times a second.
static void mr_time_refresh(uint32_t remaining_ms)
{
  const uint32_t total = (uint32_t)cfg.mr_seconds * 1000u;
  if (remaining_ms > total) remaining_ms = total;

  const int sec = (int)((remaining_ms + 999) / 1000);
  if (sec != mr_shown_sec) {
    // Tick the last few seconds — only on a real count-down step, not on the
    // first draw of a sum or a redraw after resume.
    const bool tick = (mr_shown_sec > 0 && sec < mr_shown_sec &&
                       sec > 0 && sec <= MR_WARN_SEC && mr_phase == MR_P_ASK);
    mr_shown_sec = sec;
    if (mr_time_lbl) {
      lv_label_set_text_fmt(mr_time_lbl, "%ds", sec);
      lv_obj_set_style_text_color(mr_time_lbl,
        sec <= MR_WARN_SEC ? lv_color_make(255, 90, 90) : lv_color_make(210, 210, 230), 0);
    }
    if (tick) mr_beep(NOTE_A5, 35);
  }

  if (!mr_bar) return;
  const int px = (int)(((uint64_t)MR_BAR_W * remaining_ms) / (total ? total : 1));
  if (px != mr_bar_px) {
    mr_bar_px = px;
    lv_obj_set_width(mr_bar, px > 0 ? px : 0);
  }
  const int tint = (remaining_ms * 2 > total) ? 0 : (remaining_ms * 5 > total) ? 1 : 2;
  if (tint != mr_bar_tint) {
    mr_bar_tint = tint;
    lv_obj_set_style_bg_color(mr_bar,
      tint == 0 ? lv_color_make(70, 200, 110)
    : tint == 1 ? lv_color_make(240, 180, 40)
                : lv_color_make(235, 70, 70), 0);
  }
}

// ── Timers ───────────────────────────────────────────────────────────────────
static void mr_stop_timers()
{
  if (mr_poll_timer) { lv_timer_delete(mr_poll_timer); mr_poll_timer = nullptr; }
  if (mr_step_timer) { lv_timer_delete(mr_step_timer); mr_step_timer = nullptr; }
  mr_beep_cancel();
}

// ── Stop (apps_close / apps_longpress_cb / mode carousel) ────────────────────
static void mr_stop()
{
  BOARD_SPEAKER_HOLD(false);
  const bool was_running = mr_running;
  mr_flush_high();                  // a record set before a mid-game exit still counts
  mr_running     = false;
  mr_paused      = false;
  mr_resume_next = false;
  mr_phase       = MR_P_ASK;
  mr_stop_timers();
  // Same reason as tq_stop(): a game-over tune runs on the shared tune_timer.
  if (was_running) tune_stop();
  mr_score_lbl = mr_time_lbl = mr_hi_lbl = nullptr;
  mr_bar = mr_eq_lbl = mr_fix_lbl = nullptr;
  mr_left_lbl = mr_right_lbl = mr_note_lbl = nullptr;
  mr_pop = mr_pause_pop = nullptr;
}

static void mr_exit_to_carousel()
{
  lv_indev_wait_release(lv_indev_active());
  mr_stop();                        // apps_carousel_build() / apps_close() reap the objects
  app_subphase = 0;
  apps_game_exit();                 // Waldo / Quick Settings / the games menu
}

// ── Game-over popup ──────────────────────────────────────────────────────────
static void mr_popup_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (lv_indev_get_gesture_dir(lv_indev_active()) != LV_DIR_NONE) return;  // a swipe
  mr_game_start();
}

static void mr_popup_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  if (lv_indev_get_gesture_dir(lv_indev_active()) != LV_DIR_NONE) return;  // a swipe
  mr_exit_to_carousel();
}

static lv_obj_t *mr_popup_box(lv_event_cb_t tap_cb, lv_event_cb_t hold_cb)
{
  lv_obj_t *pop = lv_obj_create(apps_cont);
  lv_obj_set_size(pop, 240, 110);
  lv_obj_align(pop, LV_ALIGN_CENTER, 0, 6);
  lv_obj_set_style_bg_color(pop, lv_color_make(10, 14, 34), 0);
  lv_obj_set_style_bg_opa(pop, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(pop, lv_color_make(120, 160, 220), 0);
  lv_obj_set_style_border_width(pop, 2, 0);
  lv_obj_set_style_radius(pop, 8, 0);
  lv_obj_set_style_pad_all(pop, 0, 0);
  lv_obj_set_scrollable(pop, false);
  lv_obj_add_event_cb(pop, tap_cb,  LV_EVENT_CLICKED,      nullptr);
  lv_obj_add_event_cb(pop, hold_cb, LV_EVENT_LONG_PRESSED, nullptr);
  return pop;
}

static void mr_show_popup_cb(lv_timer_t *t)
{
  lv_timer_delete(t);
  mr_step_timer = nullptr;
  if (!mr_running || !apps_cont || mr_pop) return;

  lv_obj_t *pop = mr_popup_box(mr_popup_tap_cb, mr_popup_longpress_cb);
  mr_pop = pop;

  lv_obj_t *title = lv_label_create(pop);
  if (mr_beat_high) {
    lv_label_set_text(title, "New High Score!");
    lv_obj_set_style_text_color(title, lv_color_make(255, 220, 60), 0);
  } else {
    lv_label_set_text(title, "Game Over");
    lv_obj_set_style_text_color(title, lv_color_make(220, 80, 80), 0);
  }
  lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 8);

  lv_obj_t *score_lbl = lv_label_create(pop);
  lv_label_set_text_fmt(score_lbl, "Score: %d", mr_score);
  lv_obj_set_style_text_font(score_lbl, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(score_lbl, lv_color_white(), 0);
  lv_obj_align(score_lbl, LV_ALIGN_CENTER, 0, -8);

  lv_obj_t *hi_lbl = lv_label_create(pop);
  lv_label_set_text_fmt(hi_lbl, "Best: %d", mr_high());
  lv_obj_set_style_text_font(hi_lbl, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(hi_lbl, lv_color_make(160, 200, 255), 0);
  lv_obj_align(hi_lbl, LV_ALIGN_CENTER, 0, 16);

  lv_obj_t *hint = lv_label_create(pop);
  lv_label_set_text(hint, "tap: play again  hold: exit");
  lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(80, 80, 120), 0);
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -6);
}

// ── Pause popup ──────────────────────────────────────────────────────────────
static void mr_pause_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (lv_indev_get_gesture_dir(lv_indev_active()) != LV_DIR_NONE) return;  // a swipe
  mr_resume_game();
}

static void mr_pause_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  if (lv_indev_get_gesture_dir(lv_indev_active()) != LV_DIR_NONE) return;  // a swipe
  mr_exit_to_carousel();
}

static void mr_pause_game()
{
  if (!mr_running || mr_paused || mr_phase == MR_P_OVER || !apps_cont) return;
  mr_paused = true;

  if (mr_phase == MR_P_ASK) {
    const int32_t rem = (int32_t)(mr_deadline - millis());
    mr_remaining_ms = rem > 0 ? (uint32_t)rem : 0;
  } else {                                   // mid green flash
    if (mr_step_timer) { lv_timer_delete(mr_step_timer); mr_step_timer = nullptr; }
    mr_resume_next = true;
  }
  mr_beep_cancel();
  BOARD_BUZZER_WRITE(0);
  // No thinking time while paused: the sum goes away until play resumes.
  if (mr_eq_lbl) lv_obj_set_hidden(mr_eq_lbl, true);

  lv_obj_t *pop = mr_popup_box(mr_pause_tap_cb, mr_pause_longpress_cb);
  mr_pause_pop = pop;

  lv_obj_t *title = lv_label_create(pop);
  lv_label_set_text(title, "Paused");
  lv_obj_set_style_text_color(title, lv_color_make(160, 200, 255), 0);
  lv_obj_set_style_text_font(title, &lv_font_montserrat_14, 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 8);

  lv_obj_t *score_lbl = lv_label_create(pop);
  lv_label_set_text_fmt(score_lbl, "Score: %d", mr_score);
  lv_obj_set_style_text_font(score_lbl, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(score_lbl, lv_color_white(), 0);
  lv_obj_align(score_lbl, LV_ALIGN_CENTER, 0, 4);

  lv_obj_t *hint = lv_label_create(pop);
  lv_label_set_text(hint, "tap: continue  hold: exit");
  lv_obj_set_style_text_font(hint, &lv_font_montserrat_14, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(80, 80, 120), 0);
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -6);
}

static void mr_resume_game()
{
  if (!mr_running || !mr_paused) return;
  if (mr_pause_pop) { lv_obj_delete(mr_pause_pop); mr_pause_pop = nullptr; }
  mr_paused = false;
  if (mr_eq_lbl) lv_obj_set_hidden(mr_eq_lbl, false);

  if (mr_resume_next) {
    mr_resume_next = false;
    mr_ask();
    return;
  }
  // Same sum, the time it had left. A lean has to re-arm, so a device that
  // was set down tilted cannot answer the moment play resumes.
  const uint32_t now = millis();
  mr_ask_t0    = now;
  mr_deadline  = now + mr_remaining_ms;
  mr_armed     = false;
  mr_shown_sec = -1;
  mr_time_refresh(mr_remaining_ms);
}

// ── Answer handling ──────────────────────────────────────────────────────────
static void mr_next_cb(lv_timer_t *t)
{
  lv_timer_delete(t);
  mr_step_timer = nullptr;
  if (!mr_running || mr_paused) return;
  mr_ask();
}

static void mr_fail(bool timeout)
{
  mr_phase = MR_P_OVER;
  mr_show_equation(lv_color_make(255, 80, 80));
  mr_note_set(0);

  if (mr_fix_lbl) {
    char buf[48];
    if (mr_truth)
      snprintf(buf, sizeof(buf), "%sIt was right!", timeout ? "Time's up!  " : "");
    else
      snprintf(buf, sizeof(buf), "%s%d %c %d = %d", timeout ? "Time's up!  " : "Oops!  ",
               mr_a, MR_OP_CH[mr_op], mr_b, mr_result);
    lv_label_set_text(mr_fix_lbl, buf);
    lv_obj_set_hidden(mr_fix_lbl, false);
  }

  mr_flush_high();
  mr_beep_cancel();
  if (mr_beat_high) tune_play_success();
  else              tune_play_failure();

  if (mr_step_timer) lv_timer_delete(mr_step_timer);
  mr_step_timer = lv_timer_create(mr_show_popup_cb, MR_OVER_MS, nullptr);
  lv_timer_set_repeat_count(mr_step_timer, 1);
}

static void mr_answer(bool said_right)
{
  if (!mr_running || mr_paused || mr_phase != MR_P_ASK) return;

  mr_sides(said_right ? +1 : -1);
  if (said_right != mr_truth) { mr_fail(false); return; }

  mr_score++;
  if (mr_score > mr_high()) {
    mr_high()     = mr_score;
    mr_beat_high  = true;
    mr_high_dirty = true;
  }
  mr_status_refresh();

  mr_phase = MR_P_FEEDBACK;
  mr_show_equation(lv_color_make(90, 230, 120));
  mr_beep(NOTE_HI, 70);

  if (mr_step_timer) lv_timer_delete(mr_step_timer);
  mr_step_timer = lv_timer_create(mr_next_cb, MR_OK_MS, nullptr);
  lv_timer_set_repeat_count(mr_step_timer, 1);
}

// ── Show the next sum ────────────────────────────────────────────────────────
static void mr_ask()
{
  if (!mr_running) return;
  mr_new_problem();

  const uint32_t total = (uint32_t)cfg.mr_seconds * 1000u;
  mr_phase     = MR_P_ASK;
  mr_armed     = false;
  mr_ask_t0    = millis();
  mr_deadline  = mr_ask_t0 + total;
  mr_shown_sec = -1;
  mr_bar_px    = -1;
  mr_bar_tint  = -1;

  mr_show_equation(lv_color_white());
  if (mr_fix_lbl) lv_obj_set_hidden(mr_fix_lbl, true);
  mr_sides(0);
  mr_time_refresh(total);
}

// ── Lean reading: +1.0 or more = answered "right", -1.0 or less = "wrong" ────
// Returns false when there is no tilt/stick to read (swipes still work).
static bool mr_read_lean(float *out)
{
#if BOARD_HAS_JOYSTICK
  if (joy_active()) {
    *out = joy_x() / MR_JOY_PUSH;            // screen convention: +x = right
    return true;
  }
#endif
  if (!imuReady) return false;
  imu.update();
  imu.getAccel(&accelData); BOARD_IMU_REMAP(accelData);
  // accelY < 0 is a tilt to the right — the same sign the brightness tilt uses
  // (and pairs with swipe right), so "right" means the same thing everywhere.
  float n = -accelData.accelY / ((float)cfg.mr_tilt_percent / 100.0f);
  if (cfg.mr_invert_tilt) n = -n;
  *out = n;
  return true;
}

// ── Countdown + lean tick ────────────────────────────────────────────────────
static void mr_poll_cb(lv_timer_t * /*t*/)
{
  if (!mr_running || mr_paused || !apps_cont || mr_phase != MR_P_ASK) return;

  const uint32_t now = millis();
  const int32_t  rem = (int32_t)(mr_deadline - now);
  if (rem <= 0) {
    mr_time_refresh(0);
    mr_fail(true);
    return;
  }
  mr_time_refresh((uint32_t)rem);

  float n;
  if (!mr_read_lean(&n)) return;

  if (!mr_armed) {
    const uint32_t age = now - mr_ask_t0;
    if (age >= MR_SETTLE_MS && fabsf(n) < MR_REARM_F) {
      mr_armed = true;
      mr_note_set(0);
    } else if (age >= MR_NOTE_MS && fabsf(n) >= MR_REARM_F) {
      mr_note_set(1);                        // still leaning from the last answer
    }
    return;
  }

  if      (n >=  1.0f) mr_answer(true);
  else if (n <= -1.0f) mr_answer(false);
}

// ── Touch: swipe answers, tap pauses, hold exits ─────────────────────────────
// Same three LVGL indev quirks as ToneQuest's SWIPE INPUT notes: the zone
// clears GESTURE_BUBBLE so the gesture stops here, and CLICKED / LONG_PRESSED
// that a swipe still produces are recognised by gesture_dir and ignored.
static void mr_gesture_cb(lv_event_t * /*e*/)
{
  switch (lv_indev_get_gesture_dir(lv_indev_active())) {
    case LV_DIR_RIGHT: mr_answer(true);  break;
    case LV_DIR_LEFT:  mr_answer(false); break;
    default: break;
  }
}

static void mr_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (lv_indev_get_gesture_dir(lv_indev_active()) != LV_DIR_NONE) return;  // a swipe
  mr_pause_game();
}

static void mr_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  if (lv_indev_get_gesture_dir(lv_indev_active()) != LV_DIR_NONE) return;  // a swipe
  apps_longpress_cb(e);              // app_subphase > 0 → back to the apps carousel
}

static lv_obj_t *mr_label(const lv_font_t *font, lv_color_t col)
{
  lv_obj_t *l = lv_label_create(apps_cont);
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, col, 0);
  return l;
}

// ── Start / restart ──────────────────────────────────────────────────────────
static void mr_game_start()
{
  // Amp warm for the whole game (AMOLED): the answer beep is only 70 ms and the
  // countdown tick 35 ms, so a cold amp's 40 ms warm-up ate most of them —
  // answers a few seconds apart, the usual pace, often sounded like nothing.
  BOARD_SPEAKER_HOLD(true);
  mr_stop_timers();
  // "tap: play again" usually lands while the game-over tune is still playing
  tune_stop();
  mr_flush_high();

  mr_score       = 0;
  mr_beat_high   = false;
  mr_paused      = false;
  mr_resume_next = false;
  mr_phase       = MR_P_ASK;
  mr_last_a = mr_last_b = mr_last_op = -1;
  mr_truth_run   = 0;
  mr_note_state  = -1;
  mr_pop         = nullptr;
  mr_pause_pop   = nullptr;

  lv_obj_clean(apps_cont);
  app_subphase = 1;

  // Tap zone first, at the bottom of the z-order. Nothing above it is
  // clickable, so every press lands here.
  lv_obj_t *zone = lv_obj_create(apps_cont);
  lv_obj_set_size(zone, 320, 172);
  lv_obj_set_pos(zone, 0, 0);
  lv_obj_set_style_bg_opa(zone, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(zone, 0, 0);
  lv_obj_set_style_pad_all(zone, 0, 0);
  lv_obj_set_style_radius(zone, 0, 0);
  lv_obj_set_scrollable(zone, false);
  lv_obj_set_gesture_bubble(zone, false);
  lv_obj_add_event_cb(zone, mr_tap_cb,       LV_EVENT_CLICKED,      nullptr);
  lv_obj_add_event_cb(zone, mr_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
  lv_obj_add_event_cb(zone, mr_gesture_cb,   LV_EVENT_GESTURE,      nullptr);

  // Status bar (top): Score left, countdown centre, Best right
  mr_score_lbl = mr_label(&dejavu_mono_14, lv_color_make(180, 180, 100));
  lv_obj_set_style_text_align(mr_score_lbl, LV_TEXT_ALIGN_LEFT, 0);
  lv_obj_set_pos(mr_score_lbl, 4, MR_STATUS_Y);
  lv_obj_set_size(mr_score_lbl, 120, 16);

  mr_hi_lbl = mr_label(&dejavu_mono_14, lv_color_make(180, 180, 100));
  lv_obj_set_style_text_align(mr_hi_lbl, LV_TEXT_ALIGN_RIGHT, 0);
  lv_obj_set_pos(mr_hi_lbl, 196, MR_STATUS_Y);
  lv_obj_set_size(mr_hi_lbl, 120, 16);

  mr_time_lbl = mr_label(&lv_font_montserrat_16, lv_color_make(210, 210, 230));
  lv_obj_set_style_text_align(mr_time_lbl, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_pos(mr_time_lbl, 124, MR_STATUS_Y - 1);
  lv_obj_set_size(mr_time_lbl, 72, 18);

  // Time bar: a dim track with the fill drawn over it
  lv_obj_t *track = lv_obj_create(apps_cont);
  lv_obj_set_size(track, MR_BAR_W, MR_BAR_H);
  lv_obj_set_pos(track, MR_BAR_X, MR_BAR_Y);
  lv_obj_set_style_bg_color(track, lv_color_make(25, 30, 55), 0);
  lv_obj_set_style_bg_opa(track, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(track, 0, 0);
  lv_obj_set_style_pad_all(track, 0, 0);
  lv_obj_set_style_radius(track, 2, 0);
  lv_obj_set_scrollable(track, false);
  lv_obj_set_clickable(track, false);

  mr_bar = lv_obj_create(apps_cont);
  lv_obj_set_size(mr_bar, MR_BAR_W, MR_BAR_H);
  lv_obj_set_pos(mr_bar, MR_BAR_X, MR_BAR_Y);
  lv_obj_set_style_bg_opa(mr_bar, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(mr_bar, 0, 0);
  lv_obj_set_style_pad_all(mr_bar, 0, 0);
  lv_obj_set_style_radius(mr_bar, 2, 0);
  lv_obj_set_scrollable(mr_bar, false);
  lv_obj_set_clickable(mr_bar, false);

  // The sum, and the reveal line under it (only shown at game over)
  mr_eq_lbl = mr_label(&lv_font_montserrat_48, lv_color_white());
  lv_obj_align(mr_eq_lbl, LV_ALIGN_CENTER, 0, -8);

  mr_fix_lbl = mr_label(&lv_font_montserrat_16, lv_color_make(120, 230, 140));
  lv_obj_align(mr_fix_lbl, LV_ALIGN_CENTER, 0, 34);
  lv_obj_set_hidden(mr_fix_lbl, true);

  // Bottom row: "< X" (wrong) left, "✓ >" (right) right, input hint centre
  mr_left_lbl = mr_label(&lv_font_montserrat_16, lv_color_make(150, 60, 60));
  lv_label_set_text(mr_left_lbl, LV_SYMBOL_LEFT " " LV_SYMBOL_CLOSE);
  lv_obj_align(mr_left_lbl, LV_ALIGN_BOTTOM_LEFT, 8, -6);

  mr_right_lbl = mr_label(&lv_font_montserrat_16, lv_color_make(60, 150, 80));
  lv_label_set_text(mr_right_lbl, LV_SYMBOL_OK " " LV_SYMBOL_RIGHT);
  lv_obj_align(mr_right_lbl, LV_ALIGN_BOTTOM_RIGHT, -8, -6);

  mr_note_lbl = mr_label(&dejavu_mono_14, lv_color_make(90, 95, 130));
  lv_obj_align(mr_note_lbl, LV_ALIGN_BOTTOM_MID, 0, -6);
  mr_note_set(0);

  mr_running = true;
  mr_status_refresh();
  mr_ask();
  mr_poll_timer = lv_timer_create(mr_poll_cb, MR_POLL_MS, nullptr);
}

// ══════════════════════════════════════════════════════════════════════════════
//  END MATH. RIGHT?
// ══════════════════════════════════════════════════════════════════════════════

// ── App start tap: coin only (rps+dice use their own starters) ────────────────
static void app_start_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (apps_idx == 2) { app_screen_result(random(2)); return; }  // coin 0-1
}

// ── Game start screen ─────────────────────────────────────────────────────────
static void app_screen_start()
{
  // Round board: Metronome, ToneQuest and Fighter Jet have round-native
  // layouts and take the whole panel; every other game is still a 320x172
  // screen and runs on the legacy stage, scaled up to the panel's width.
  apps_place(app_is_round_native(apps_idx));
  if (apps_idx >= APPS_COUNT) return;
  app_anim_stop();

  if (apps_idx == 3) {
    app_screen_metronome();
    return;
  }
  if (apps_idx == 0) {
    app_screen_rps_start();
    return;
  }
  if (apps_idx == 1) {
    app_screen_dice_start();
    return;
  }
  if ((apps_idx >= 4 && apps_idx <= 6) || apps_idx == APP_IDX_MATH) {
    gm_select_build();   // Tennis / Math. Right?: Easy or Hard. Letters Rain / Snake Letters: Alphabet or Words
    return;
  }
  if (apps_idx == 7) {
    bn_game_start();
    return;
  }
  if (apps_idx == 8) {
    tq_game_start();
    return;
  }
  if (apps_idx == 9) {
    fj_game_start();
    return;
  }

  // ── Coin: tap anywhere to flip ────────────────────────────────────────────
  lv_obj_clean(apps_cont);
  app_subphase = 1;

  lv_obj_t *t = lv_label_create(apps_cont);
  lv_label_set_text(t, "Flip a Coin");
  lv_obj_set_style_text_font(t, &dejavu_mono_16, 0);
  lv_obj_set_style_text_color(t, lv_color_white(), 0);
  lv_obj_align(t, LV_ALIGN_CENTER, 0, -28);

  lv_obj_t *action = lv_label_create(apps_cont);
  lv_label_set_text(action, "[ tap to flip ]");
  lv_obj_set_style_text_font(action, &dejavu_mono_16, 0);
  lv_obj_set_style_text_color(action, lv_color_make(100, 200, 100), 0);
  lv_obj_align(action, LV_ALIGN_CENTER, 0, 8);

  app_hint(apps_cont, "tap to flip  .  hold to exit");
  app_tapzone(apps_cont, app_start_tap_cb);
}

// ── Apps carousel: act on the highlighted item ───────────────────────────────
// Factored out of the tap handler so the joystick button can do the same thing
// without either input having its own idea of what "enter" means.
static void apps_enter_selected()
{
  if (apps_idx == APP_IDX_SOUND) {
    cfg.menu_sounds = !cfg.menu_sounds;
    save_config();
    if (cfg.menu_sounds) menu_tone_hi();  // confirm it's on
    apps_carousel_build();
  } else {
    app_screen_start();
  }
}

// ── Apps carousel tap (enter game) ───────────────────────────────────────────
static void apps_tap_enter_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  apps_enter_selected();
}

#if BOARD_HAS_JOYSTICK
// ── Joystick button ──────────────────────────────────────────────────────────
// Called from joy_poll_cb() on a debounced press, in LVGL timer context, so it
// may touch the UI freely.
//
// The button is a stand-in for the taps a joystick player would otherwise have
// to reach over for. Exiting (a long press) stays touch-only.
//
//   carousel  → enter the highlighted item, exactly as tapping the middle does
//               (a game's mode carousel too: it starts the highlighted mode)
//   mid-play  → pause, exactly as tapping the field does
//   paused    → resume, exactly as tapping the "Paused" popup does
//   game over → play again, exactly as tapping the popup does
//
// ToneQuest has no pause — it is turn-based, and between turns it is already
// waiting on the player — so only the last case applies to it. Its start gate
// is the levelling ring, which the stick already satisfies by sitting centred,
// so a button press there would skip the re-centring the gate exists to
// enforce. Once it is showing its game-over popup, it restarts like the rest.
static void joy_click_dispatch()
{
  if (!apps_cont) return;          // apps menu isn't open — nothing to start

  if (app_subphase == 0) {         // carousel
    apps_enter_selected();
    return;
  }

  // In a game. Only the ones the joystick actually steers respond.
  switch (apps_idx) {
    case 4:
      if (!tl_running)     tl_game_start();
      else if (tl_paused)  tl_resume_game();
      else                 tl_pause_game();
      break;
    case 5:
      if (!lr_running)     lr_game_start();   // also the mode carousel: play it
      else if (lr_paused)  lr_resume_game();
      else                 lr_pause_game();
      break;
    case 6:
      if (!sn_running)     sn_game_start();   // also the mode carousel: play it
      else if (sn_paused)  sn_resume_game();
      else                 sn_pause_game();
      break;
    case 8: if (tq_pop)    tq_game_start(); break;
    // Fighter Jet: the click raises the Healing Force Shield. Fire is a forward
    // push of the stick; pause / resume / restart are taps on the touchscreen.
    case 9: fj_shield_activate(); break;
    case APP_IDX_MATH:
      if (mr_pop)          mr_game_start();   // game-over popup: play again
      else if (mr_paused)  mr_resume_game();
      else if (mr_running) mr_pause_game();
      break;
    default: break;
  }
}

// ── Joystick left/right → page the apps carousel ─────────────────────────────
// Called on every poll. Only acts while a carousel is showing — the apps one,
// or a game's mode carousel, where a push up also backs out. Inside a
// game the stick steers, and nothing here runs.
static void joy_nav_update(uint32_t now)
{
  const bool in_modes = apps_cont && app_subphase == 2;   // a game's mode carousel
  if (!apps_cont || (app_subphase != 0 && !in_modes)) {
    joy_nav_dir      = JOY_NAV_BLOCKED;
    joy_nav_up_armed = false;
    return;
  }

  if (in_modes) {
    // Up is one-shot, no repeat, and like left/right it has to come back
    // towards centre to re-arm, so a stick still held up cannot back out of a
    // carousel the moment it appears.
    const float y = joy_vy;        // on-screen axis, invert_y already applied
    if (fabsf(y) < JOY_NAV_REARM) {
      joy_nav_up_armed = true;
    } else if (y >= JOY_NAV_PUSH && joy_nav_up_armed) {
      joy_nav_up_armed = false;
      joy_nav_dir      = JOY_NAV_BLOCKED;   // a diagonal must not page what we land on
      gm_back();
      return;
    }
  } else {
    joy_nav_up_armed = false;
  }

  const float x = joy_vx;          // on-screen axis, invert_x already applied
  const int want = (x >=  JOY_NAV_PUSH) ? +1
                 : (x <= -JOY_NAV_PUSH) ? -1 : 0;

  if (want == 0) {
    // Between the thresholds, hold whatever state we are in; only a stick
    // that has genuinely come back towards centre re-arms.
    if (fabsf(x) < JOY_NAV_REARM) joy_nav_dir = 0;
    return;
  }
  if (joy_nav_dir == JOY_NAV_BLOCKED) return;   // still held over from a game

  if (want != joy_nav_dir) {                    // a fresh push (or a reversal)
    joy_nav_dir  = want;
    joy_nav_next = now + JOY_NAV_REPEAT_DELAY_MS;
  } else if ((int32_t)(now - joy_nav_next) >= 0) {
    joy_nav_next = now + JOY_NAV_REPEAT_MS;     // held — auto-repeat
  } else {
    return;
  }

  if (in_modes) {
    gm_step(want);
    return;
  }
  apps_idx = apps_step(apps_idx, want);
  apps_carousel_build();
}
#endif

// ── Apps carousel builder ─────────────────────────────────────────────────────
static void apps_carousel_build()
{
  // Single choke point for every path into the carousel. If apps_idx is
  // parked on a gyro-only app (persisted from a previous session, or the IMU
  // dropped out), slide to the next available one before drawing.
  if (!app_is_available(apps_idx)) apps_idx = apps_step(apps_idx, +1);

  metro_clear_ui();  // null UI refs before lv_obj_clean frees them
  lv_obj_clean(apps_cont);
  app_subphase = 0;
  apps_place(true);   // round: full panel, real screen

  static const struct { const char *name; const char *desc; } items[APPS_COUNT] = {
    {"Rock Paper Scissors", "An interactive ASCII Game"},
    {"Rolling Dice",        "An interactive ASCII Dice"},
    {"Flip a Coin",         "An interactive ASCII Coin"},
    {"Metronome",           "Tempo keeper for musicians"},
    {nullptr,               nullptr},  // item 4 = Tennis Letters  (rendered inline)
    {nullptr,               nullptr},  // item 5 = Letters Rain    (rendered inline)
    {nullptr,               nullptr},  // item 6 = Snake Letters   (rendered inline)
    {nullptr,               nullptr},  // item 7 = Bingo!          (rendered inline)
    {nullptr,               nullptr},  // item 8 = ToneQuest       (rendered inline)
    {nullptr,               nullptr},  // item 9 = Fighter Jet     (rendered inline)
    {nullptr,               nullptr},  // item 10 = Math. Right?   (rendered inline)
    {nullptr,               nullptr},  // item 11 = Sounds toggle  (rendered inline)
  };

  // Left arrow + zone
  lv_obj_t *larr = lv_label_create(apps_cont);
  lv_label_set_text(larr, LV_SYMBOL_LEFT);
  lv_obj_set_style_text_font(larr, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_color(larr, lv_color_make(80, 100, 180), 0);
  lv_obj_align(larr, LV_ALIGN_LEFT_MID, RX(6), 0);
  { lv_obj_t *z = lv_obj_create(apps_cont);
    lv_obj_set_size(z,RS(60),RS(172)); lv_obj_set_pos(z,RX(0),RY(0));
    lv_obj_set_style_bg_opa(z,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(z,0,0);
    lv_obj_set_style_pad_all(z,0,0); lv_obj_set_style_radius(z,0,0);
    lv_obj_set_scrollable(z, false);
    lv_obj_add_event_cb(z,apps_left_cb,LV_EVENT_PRESSED,nullptr);
    lv_obj_add_event_cb(z,apps_longpress_cb,LV_EVENT_LONG_PRESSED,nullptr); }

  // Right arrow + zone
  lv_obj_t *rarr = lv_label_create(apps_cont);
  lv_label_set_text(rarr, LV_SYMBOL_RIGHT);
  lv_obj_set_style_text_font(rarr, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_color(rarr, lv_color_make(80, 100, 180), 0);
  lv_obj_align(rarr, LV_ALIGN_RIGHT_MID, RXR(-6), 0);
  { lv_obj_t *z = lv_obj_create(apps_cont);
    lv_obj_set_size(z,RS(60),RS(172)); lv_obj_set_pos(z,RX(260),RY(0));
    lv_obj_set_style_bg_opa(z,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(z,0,0);
    lv_obj_set_style_pad_all(z,0,0); lv_obj_set_style_radius(z,0,0);
    lv_obj_set_scrollable(z, false);
    lv_obj_add_event_cb(z,apps_right_cb,LV_EVENT_PRESSED,nullptr);
    lv_obj_add_event_cb(z,apps_longpress_cb,LV_EVENT_LONG_PRESSED,nullptr); }

  if (apps_idx == APP_IDX_SOUND) {
    // ── Sounds toggle (inline, mirrors WiFi toggle in settings) ──────────
    lv_obj_t *sicon = lv_label_create(apps_cont);
    lv_label_set_text(sicon, cfg.menu_sounds ? LV_SYMBOL_VOLUME_MAX : LV_SYMBOL_MUTE);
    lv_obj_set_style_text_font(sicon, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(sicon,
      cfg.menu_sounds ? lv_color_make(80,200,120) : lv_color_make(180,60,60), 0);
    lv_obj_align(sicon, LV_ALIGN_CENTER, 0, RS(-18));
    lv_obj_t *sdesc = lv_label_create(apps_cont);
    lv_label_set_text(sdesc, cfg.menu_sounds ? "Sounds: ON" : "Sounds: OFF");
    lv_obj_set_style_text_font(sdesc, RF_14, 0);
    lv_obj_set_style_text_color(sdesc,
      cfg.menu_sounds ? lv_color_make(80,200,120) : lv_color_make(180,60,60), 0);
    lv_obj_align(sdesc, LV_ALIGN_CENTER, 0, RS(28));
    // se_flash(sicon); se_flash(sdesc);
  } else if (apps_idx == APP_IDX_MATH) {
    // ── Math. Right? ──────────────────────────────────────────────────────
    lv_obj_t *name_lbl = lv_label_create(apps_cont);
    lv_label_set_text(name_lbl, "Math. Right?");
    lv_obj_set_style_text_font(name_lbl, RF_24, 0);
    lv_obj_set_style_text_color(name_lbl, lv_color_white(), 0);
    lv_label_set_long_mode(name_lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(name_lbl, RS(180));
    lv_obj_set_style_text_align(name_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(name_lbl, LV_ALIGN_CENTER, 0, RS(-14));

    lv_obj_t *desc_lbl = lv_label_create(apps_cont);
    lv_label_set_text(desc_lbl, "Right or wrong? Be quick!");
    lv_obj_set_style_text_font(desc_lbl, RF_14, 0);
    lv_obj_set_style_text_color(desc_lbl, lv_color_make(100, 180, 100), 0);
    lv_obj_align(desc_lbl, LV_ALIGN_CENTER, 0, RS(20));

    const int mr_best_any = max(cfg.mr_high_score, cfg.mr_hard_high_score);
    if (mr_best_any > 0) {
      lv_obj_t *hs_lbl = lv_label_create(apps_cont);
      char hs_buf[32];
      snprintf(hs_buf, sizeof(hs_buf), "Best: %d", mr_best_any);
      lv_label_set_text(hs_lbl, hs_buf);
      lv_obj_set_style_text_font(hs_lbl, RF_14, 0);
      lv_obj_set_style_text_color(hs_lbl, lv_color_make(255, 210, 60), 0);
      lv_obj_align(hs_lbl, LV_ALIGN_CENTER, 0, RS(44));
    }
  } else if (apps_idx == 9) {
    // ── Fighter Jet ───────────────────────────────────────────────────────
    lv_obj_t *name_lbl = lv_label_create(apps_cont);
    lv_label_set_text(name_lbl, "Fighter Jet");
    lv_obj_set_style_text_font(name_lbl, RF_24, 0);
    lv_obj_set_style_text_color(name_lbl, lv_color_white(), 0);
    lv_label_set_long_mode(name_lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(name_lbl, RS(180));
    lv_obj_set_style_text_align(name_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(name_lbl, LV_ALIGN_CENTER, 0, RS(-14));

    lv_obj_t *desc_lbl = lv_label_create(apps_cont);
    lv_label_set_text(desc_lbl, "Shoot down the enemies!");
    lv_obj_set_style_text_font(desc_lbl, RF_14, 0);
    lv_obj_set_style_text_color(desc_lbl, lv_color_make(100, 180, 100), 0);
    lv_obj_align(desc_lbl, LV_ALIGN_CENTER, 0, RS(20));

    if (cfg.fj_high_score > 0) {
      lv_obj_t *hs_lbl = lv_label_create(apps_cont);
      char hs_buf[32];
      snprintf(hs_buf, sizeof(hs_buf), "Best: %d rounds", cfg.fj_high_score);
      lv_label_set_text(hs_lbl, hs_buf);
      lv_obj_set_style_text_font(hs_lbl, RF_14, 0);
      lv_obj_set_style_text_color(hs_lbl, lv_color_make(255, 210, 60), 0);
      lv_obj_align(hs_lbl, LV_ALIGN_CENTER, 0, RS(44));
    }
  } else if (apps_idx == 8) {
    // ── ToneQuest ─────────────────────────────────────────────────────────
    lv_obj_t *name_lbl = lv_label_create(apps_cont);
    lv_label_set_text(name_lbl, "ToneQuest");
    lv_obj_set_style_text_font(name_lbl, RF_24, 0);
    lv_obj_set_style_text_color(name_lbl, lv_color_white(), 0);
    lv_label_set_long_mode(name_lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(name_lbl, RS(180));
    lv_obj_set_style_text_align(name_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(name_lbl, LV_ALIGN_CENTER, 0, RS(-14));

    lv_obj_t *desc_lbl = lv_label_create(apps_cont);
    lv_label_set_text(desc_lbl, "Repeat the tones!");
    lv_obj_set_style_text_font(desc_lbl, RF_14, 0);
    lv_obj_set_style_text_color(desc_lbl, lv_color_make(100, 180, 100), 0);
    lv_obj_align(desc_lbl, LV_ALIGN_CENTER, 0, RS(20));
    // se_flash(name_lbl); se_flash(desc_lbl);

    if (cfg.tq_high_score > 0) {
      lv_obj_t *hs_lbl = lv_label_create(apps_cont);
      char hs_buf[32];
      snprintf(hs_buf, sizeof(hs_buf), "Best: level %d", cfg.tq_high_score);
      lv_label_set_text(hs_lbl, hs_buf);
      lv_obj_set_style_text_font(hs_lbl, RF_14, 0);
      lv_obj_set_style_text_color(hs_lbl, lv_color_make(255, 210, 60), 0);
      lv_obj_align(hs_lbl, LV_ALIGN_CENTER, 0, RS(44));
      // se_flash(hs_lbl);
    }
  } else if (apps_idx == 7) {
    // ── Bingo! ────────────────────────────────────────────────────────────
    lv_obj_t *name_lbl = lv_label_create(apps_cont);
    lv_label_set_text(name_lbl, "Bingo!");
    lv_obj_set_style_text_font(name_lbl, RF_24, 0);
    lv_obj_set_style_text_color(name_lbl, lv_color_white(), 0);
    lv_label_set_long_mode(name_lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(name_lbl, RS(180));
    lv_obj_set_style_text_align(name_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(name_lbl, LV_ALIGN_CENTER, 0, RS(-14));

    lv_obj_t *desc_lbl = lv_label_create(apps_cont);
    lv_label_set_text(desc_lbl, "Call the numbers!");
    lv_obj_set_style_text_font(desc_lbl, RF_14, 0);
    lv_obj_set_style_text_color(desc_lbl, lv_color_make(100, 180, 100), 0);
    lv_obj_align(desc_lbl, LV_ALIGN_CENTER, 0, RS(20));
    // se_flash(name_lbl); se_flash(desc_lbl);
  } else if (apps_idx == 6) {
    // ── Snake Letters ─────────────────────────────────────────────────────
    lv_obj_t *name_lbl = lv_label_create(apps_cont);
    lv_label_set_text(name_lbl, "Snake Letters");
    lv_obj_set_style_text_font(name_lbl, RF_24, 0);
    lv_obj_set_style_text_color(name_lbl, lv_color_white(), 0);
    lv_label_set_long_mode(name_lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(name_lbl, RS(180));
    lv_obj_set_style_text_align(name_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(name_lbl, LV_ALIGN_CENTER, 0, RS(-14));

    lv_obj_t *desc_lbl = lv_label_create(apps_cont);
    lv_label_set_text(desc_lbl, "Eat the alphabet!");
    lv_obj_set_style_text_font(desc_lbl, RF_14, 0);
    lv_obj_set_style_text_color(desc_lbl, lv_color_make(100, 180, 100), 0);
    lv_obj_align(desc_lbl, LV_ALIGN_CENTER, 0, RS(20));
    // se_flash(name_lbl); se_flash(desc_lbl);

    if (cfg.sn_high_score > 0) {
      lv_obj_t *hs_lbl = lv_label_create(apps_cont);
      char hs_buf[32];
      snprintf(hs_buf, sizeof(hs_buf), "Best: %d", cfg.sn_high_score);
      lv_label_set_text(hs_lbl, hs_buf);
      lv_obj_set_style_text_font(hs_lbl, RF_14, 0);
      lv_obj_set_style_text_color(hs_lbl, lv_color_make(255, 210, 60), 0);
      lv_obj_align(hs_lbl, LV_ALIGN_CENTER, 0, RS(44));
      // se_flash(hs_lbl);
    }
  } else if (apps_idx == 5) {
    // ── Letters Rain ──────────────────────────────────────────────────────
    lv_obj_t *name_lbl = lv_label_create(apps_cont);
    lv_label_set_text(name_lbl, "Letters Rain");
    lv_obj_set_style_text_font(name_lbl, RF_24, 0);
    lv_obj_set_style_text_color(name_lbl, lv_color_white(), 0);
    lv_label_set_long_mode(name_lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(name_lbl, RS(180));
    lv_obj_set_style_text_align(name_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(name_lbl, LV_ALIGN_CENTER, 0, RS(-14));

    lv_obj_t *desc_lbl = lv_label_create(apps_cont);
    lv_label_set_text(desc_lbl, "Dodge wrong letters!");
    lv_obj_set_style_text_font(desc_lbl, RF_14, 0);
    lv_obj_set_style_text_color(desc_lbl, lv_color_make(100, 180, 100), 0);
    lv_obj_align(desc_lbl, LV_ALIGN_CENTER, 0, RS(20));
    // se_flash(name_lbl); se_flash(desc_lbl);

    if (cfg.lr_last_score > 0) {
      lv_obj_t *ls_lbl = lv_label_create(apps_cont);
      char ls_buf[32];
      snprintf(ls_buf, sizeof(ls_buf), "Last: %d letters", cfg.lr_last_score);
      lv_label_set_text(ls_lbl, ls_buf);
      lv_obj_set_style_text_font(ls_lbl, RF_14, 0);
      lv_obj_set_style_text_color(ls_lbl, lv_color_make(255, 210, 60), 0);
      lv_obj_align(ls_lbl, LV_ALIGN_CENTER, 0, RS(44));
      // se_flash(ls_lbl);
    }
  } else if (apps_idx == 4) {
    // ── Tennis Letters ────────────────────────────────────────────────────
    lv_obj_t *name_lbl = lv_label_create(apps_cont);
    lv_label_set_text(name_lbl, "Tennis Letters");
    lv_obj_set_style_text_font(name_lbl, RF_24, 0);
    lv_obj_set_style_text_color(name_lbl, lv_color_white(), 0);
    lv_label_set_long_mode(name_lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(name_lbl, RS(180));
    lv_obj_set_style_text_align(name_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(name_lbl, LV_ALIGN_CENTER, 0, RS(-14));

    lv_obj_t *desc_lbl = lv_label_create(apps_cont);
    lv_label_set_text(desc_lbl, "Catch the alphabet!");
    lv_obj_set_style_text_font(desc_lbl, RF_14, 0);
    lv_obj_set_style_text_color(desc_lbl, lv_color_make(100, 180, 100), 0);
    lv_obj_align(desc_lbl, LV_ALIGN_CENTER, 0, RS(20));
    // se_flash(name_lbl); se_flash(desc_lbl);

    const int tl_best_any = max(cfg.tennis_high_score, cfg.tennis_hard_high_score);
    if (tl_best_any > 0) {
      lv_obj_t *hs_lbl = lv_label_create(apps_cont);
      char hs_buf[32];
      snprintf(hs_buf, sizeof(hs_buf), "Best: %d letters", tl_best_any);
      lv_label_set_text(hs_lbl, hs_buf);
      lv_obj_set_style_text_font(hs_lbl, RF_14, 0);
      lv_obj_set_style_text_color(hs_lbl, lv_color_make(255, 210, 60), 0);
      lv_obj_align(hs_lbl, LV_ALIGN_CENTER, 0, RS(44));
      // se_flash(hs_lbl);
    }
  } else {
    // ── Named game items (0=RPS, 1=Dice, 2=Coin, 3=Metronome) ────────────
    lv_obj_t *name_lbl = lv_label_create(apps_cont);
    lv_label_set_text(name_lbl, items[apps_idx].name);
    lv_obj_set_style_text_font(name_lbl, RF_24, 0);
    lv_obj_set_style_text_color(name_lbl, lv_color_white(), 0);
    lv_label_set_long_mode(name_lbl, LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(name_lbl, RS(180));
    lv_obj_set_style_text_align(name_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(name_lbl, LV_ALIGN_CENTER, 0, RS(-14));

    lv_obj_t *desc_lbl = lv_label_create(apps_cont);
    lv_label_set_text(desc_lbl, items[apps_idx].desc);
    lv_obj_set_style_text_font(desc_lbl, RF_14, 0);
    lv_obj_set_style_text_color(desc_lbl, lv_color_make(100, 180, 100), 0);
    lv_obj_align(desc_lbl, LV_ALIGN_CENTER, 0, RS(20));
    // se_flash(name_lbl); se_flash(desc_lbl);
  }

  // Centre tap zone — CLICKED enters, LONG_PRESSED exits
  { lv_obj_t *z = lv_obj_create(apps_cont);
    lv_obj_set_size(z,RS(200),RS(172)); lv_obj_set_pos(z,RX(60),RY(0));
    lv_obj_set_style_bg_opa(z,LV_OPA_TRANSP,0); lv_obj_set_style_border_width(z,0,0);
    lv_obj_set_style_pad_all(z,0,0); lv_obj_set_style_radius(z,0,0);
    lv_obj_set_scrollable(z, false);
    lv_obj_add_event_cb(z,apps_tap_enter_cb,LV_EVENT_CLICKED,nullptr);
    lv_obj_add_event_cb(z,apps_longpress_cb,LV_EVENT_LONG_PRESSED,nullptr); }

  // Hint above dots
  lv_obj_t *hint = lv_label_create(apps_cont);
  lv_label_set_text(hint, apps_idx == APP_IDX_SOUND ? "tap to toggle  .  hold to exit"
                                        : "tap to play  .  hold to exit");
  lv_obj_set_style_text_font(hint, RF_HINT, 0);
  lv_obj_set_style_text_color(hint, lv_color_make(70, 70, 95), 0);
  lv_obj_set_style_text_opa(hint, LV_OPA_60, 0);
  lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, RYB(-18));

  // Position dots — one per app that is actually reachable on this hardware.
  // apps_step() skips anything app_is_available() rejects, so drawing a dot per
  // raw index would leave unreachable dots that can never light up (4 of them
  // with no IMU). Count the row first, then centre it on its own width at the
  // 14 px pitch, so the row stays centred whichever entries are reachable.
  int dot_n = 0;
  for (int i = 0; i < APPS_COUNT; i++) if (app_is_available(i)) dot_n++;
  int dot_x0 = (DISP_H_RES - dot_n * RS(14)) / 2;   // = (screenWidth - n*14)/2 on the LCDs
  for (int i = 0, slot = 0; i < APPS_COUNT; i++) {
    if (!app_is_available(i)) continue;
    lv_obj_t *dot = lv_label_create(apps_cont);
    lv_obj_set_style_text_font(dot, RF_MONO14, 0);
    lv_label_set_text(dot, i==apps_idx ? "\xe2\x97\x8f" : "\xe2\x97\x8b");
    lv_obj_set_style_text_color(dot, i==apps_idx ? lv_color_white() : lv_color_make(80,80,100), 0);
    lv_obj_set_pos(dot, dot_x0 + slot * RS(14), RY(156));
    slot++;
  }
}

// ── Open apps container ───────────────────────────────────────────────────────
static void show_apps()
{
  if (apps_cont) return;
  apps_idx = 0; app_subphase = 0;
  apps_cont = lv_obj_create(ui_parent());
  lv_obj_set_size(apps_cont, 320, 172);
  lv_obj_align(apps_cont, LV_ALIGN_CENTER, 0, 0);
  // AMOLED: true black, so neither the round carousel nor a game's 320x172
  // frame lights up any pixels it does not draw on.
  lv_obj_set_style_bg_color(apps_cont, RUI(lv_color_make(5, 8, 22), lv_color_black()), 0);
  lv_obj_set_style_bg_opa(apps_cont, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(apps_cont, 0, 0);
  lv_obj_set_style_pad_all(apps_cont, 0, 0);
  lv_obj_set_style_radius(apps_cont, 0, 0);
  lv_obj_set_scrollable(apps_cont, false);
  // Register longpress ONCE at creation — lv_obj_clean() keeps this alive
  // through all rebuilds, so we must NOT add it again in any rebuild path.
  lv_obj_add_event_cb(apps_cont, apps_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
  apps_carousel_build();
}

// Zone callbacks
// Home-clock quarters: a tap on the LCD boards, a hold on the pocket-safe
// AMOLED (see home_screen_init()).
#if BOARD_POCKET_TOUCH
  #define HOME_ZONE_EVENT LV_EVENT_LONG_PRESSED
  static inline void home_zone_hold_done() { lv_indev_wait_release(lv_indev_active()); }
  static inline bool home_zone_swiped()    { return touch_was_swipe(); }   // slow swipe is not a hold
#else
  #define HOME_ZONE_EVENT LV_EVENT_CLICKED
  static inline void home_zone_hold_done() {}
  static inline bool home_zone_swiped()    { return false; }   // LCD: unchanged
#endif

static void home_open_smile();
static void zone_ul_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != HOME_ZONE_EVENT || home_zone_swiped()) return;
  home_zone_hold_done();
  home_open_smile();
}

// The smile GIF with tilt emotions, the apps long-press and (S3) the jiggler
static void home_open_smile()
{
  show_gif_fullscreen(GIF_SMILE_PATH);
  // Start emotion-tilt mode: tilt the device to change the GIF
  if (overlay_cont && imuReady) {
    emotion_tilt_active  = true;
    emotion_current_gif  = GIF_SMILE_PATH;
    if (!tilt_timer)
      tilt_timer = lv_timer_create(tilt_poll_cb, 400, nullptr);
    Serial.println("[EMOTION] Tilt mode active");
  }
  // Long-press on the smile GIF opens the apps menu (math challenge gate)
  if (overlay_cont) {
    lv_obj_add_event_cb(overlay_cont, apps_gif_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
    lv_obj_t *gif_w = (lv_obj_t *)lv_obj_get_user_data(overlay_cont);
    if (gif_w)
      lv_obj_add_event_cb(gif_w, apps_gif_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
  }
#if BOARD_HAS_USB_HID
  // Arm the jiggle timer only once the GIF overlay actually opened — a failed
  // open (e.g. no storage) leaves overlay_cont null and nothing should arm.
  if (overlay_cont) hid_jiggle_arm();
#endif
}

#if BOARD_HAS_USB_HID
// ══════════════════════════════════════════════════════════════════════════════
//  USB PERSONA — carousel/editor + mouse jiggler (S3 only)
// ══════════════════════════════════════════════════════════════════════════════
//  Entry: long-press the analog clock (top-right corner, then hold).
//  A single-item carousel shell, styled like show_carousel(), wrapping a
//  3-way editor cloned from open_wifi_editor(): HID / HID+CDC / Serial.
//  Committing a change persists it and reboots — TinyUSB fixes its composite
//  descriptor at the first USB.begin() and can't swap it live afterward.
//
//  The mouse jiggler itself only runs while the top-left smile GIF (zone_ul_cb)
//  is open, starting 5s after it opens, and is stopped from every path that
//  closes that overlay: a tap back to the clock (overlay_close_event_cb) or
//  the math-gateway long-press into the apps carousel (show_math_challenge()).
// ══════════════════════════════════════════════════════════════════════════════

// Mirrors cfg.usb_persona into NVS on every commit. Read back at the very top
// of setup(), before SPI/SD/display/load_config() run, because the USB
// persona has to be decided before the peripheral is touched at all — reading
// it from the SD-backed config.ini isn't an option that early since storage
// isn't mounted yet.
static void usb_persona_nvs_save(uint8_t persona)
{
  Preferences p;
  p.begin("usbcfg", false);
  p.putUChar("persona", persona);
  p.end();
}

// ── Carousel/editor state ───────────────────────────────────────────────────
static lv_obj_t *usb_modal_cont  = nullptr;   // this carousel's own full-screen modal
static lv_obj_t *usb_editor_cont = nullptr;
static uint8_t   usb_editor_sel  = USB_HID_SERIAL;  // pending choice — not applied until commit
static lv_obj_t *se_usb_lbl      = nullptr;
static lv_obj_t *se_usb_desc     = nullptr;
static lv_obj_t *se_usb_dot[3]   = {nullptr, nullptr, nullptr};

// The carousel pages between its items. USB Mode stays index 0 so the
// long-press lands on the same screen it always did; macroPad sits next to it.
//
// Extra Games only exists where a joystick can be fitted — i.e. where there is
// no IMU. On an IMU board BOARD_HAS_JOYSTICK is 0, the enumerator is not
// declared, UCI_COUNT falls back to 2 and the setting is not merely hidden but
// absent: no dot, no page, nothing to arrow onto.
enum UsbCarouselItem : int {
  UCI_USB_MODE = 0,
  UCI_MACROPAD = 1,
#if BOARD_HAS_JOYSTICK
  UCI_EXTRA_GAMES,
#endif
  UCI_COUNT
};
static int usb_carousel_idx = UCI_USB_MODE;

// ── macroPad — script list ──────────────────────────────────────────────────
// Scaffold: lists SCRIPTS_DIR_FS and navigates it. Selecting a script does not
// type anything yet — the keyboard interface is deliberately not brought up in
// this step, so flashing it cannot change what the host sees on the USB bus.
//
// The cap is a fixed array rather than a dynamic list because this runs on the
// same heap the GIF canvas needs; 24 entries is 1.5KB and cannot fragment it.
// Files beyond the cap are counted, not silently dropped — see scripts_scan().
#define SCRIPTS_MAX      24
#define SCRIPT_NAME_MAX  40
#define SCRIPTS_PATH_MAX (sizeof(SCRIPTS_DIR_FS) + SCRIPT_NAME_MAX + 1)

struct ScriptEntry { char name[SCRIPT_NAME_MAX]; uint32_t chars; };
static ScriptEntry scripts_list[SCRIPTS_MAX];
static int  scripts_n         = 0;
static bool scripts_truncated = false;

static lv_obj_t *macro_list_cont = nullptr;
static int       macro_idx       = 0;

static void usb_carousel_build(void);
static void usb_modal_longpress_cb(lv_event_t *e);
static void open_macropad_list(void);
static void macro_list_build(void);
static void macro_countdown_cancel(void);

static void usb_editor_refresh()
{
  if (!se_usb_lbl) return;
  static const char *names[3] = {"HID", "HID+CDC", "Serial"};
  static const char *descs[3] = {"mouse only, no serial port",
                                 "mouse + Serial debug output",
                                 "Serial debug, no mouse (default)"};
  const lv_color_t cols[3] = {lv_color_make(200,140,60),    // HID only    amber
                              lv_color_make(80,200,120),    // HID+Serial  green
                              lv_color_make(80,180,220)};   // Serial only cyan
  lv_label_set_text(se_usb_lbl, names[usb_editor_sel]);
  lv_obj_set_style_text_color(se_usb_lbl, cols[usb_editor_sel], 0);
  if (se_usb_desc) lv_label_set_text(se_usb_desc, descs[usb_editor_sel]);
  for (int i=0;i<3;i++) {
    if (!se_usb_dot[i]) continue;
    lv_label_set_text(se_usb_dot[i], (i==usb_editor_sel) ? "\xe2\x97\x8f" : "\xe2\x97\x8b"); // "●" : "○"
    lv_obj_set_style_text_color(se_usb_dot[i],
      (i==usb_editor_sel) ? lv_color_white() : lv_color_make(80,80,100), 0);
  }
  se_flash(se_usb_lbl);
  se_flash(se_usb_desc);
}

static void se_usb_prev(lv_event_t*e)
{ if(lv_event_get_code(e)==LV_EVENT_PRESSED){usb_editor_sel=(uint8_t)((usb_editor_sel+2)%3);usb_editor_refresh();} }
static void se_usb_next(lv_event_t*e)
{ if(lv_event_get_code(e)==LV_EVENT_PRESSED){usb_editor_sel=(uint8_t)((usb_editor_sel+1)%3);usb_editor_refresh();} }

// Transparent zone helper local to this modal — se_zone() elsewhere hardwires
// modal_longpress_cb, which belongs to the CLOCK/TIMER/ALARM/WiFi carousel.
static lv_obj_t *usb_zone(lv_obj_t *p,int x,int y,int w,int h,lv_event_cb_t cb)
{
  lv_obj_t *z=lv_obj_create(p);
  // Coordinates are the 320x172 design space; RX/RY/RS map them onto the
  // round panel (identity on the LCD boards).
  lv_obj_set_size(z,RS(w),RS(h)); lv_obj_set_pos(z,RX(x),RY(y));
  lv_obj_set_style_bg_opa(z,LV_OPA_TRANSP,0);
  lv_obj_set_style_border_width(z,0,0); lv_obj_set_style_pad_all(z,0,0);
  lv_obj_set_style_radius(z,0,0); lv_obj_set_style_shadow_width(z,0,0);
  lv_obj_set_scrollable(z, false);
  lv_obj_add_event_cb(z,cb,LV_EVENT_PRESSED,nullptr);
  lv_obj_add_event_cb(z,usb_modal_longpress_cb,LV_EVENT_LONG_PRESSED,nullptr);
  return z;
}

static void open_usb_editor()
{
  if (usb_editor_cont) { lv_obj_delete(usb_editor_cont); usb_editor_cont=nullptr; }
  se_usb_lbl = se_usb_desc = nullptr;
  for (int i=0;i<3;i++) se_usb_dot[i]=nullptr;
  usb_editor_sel = cfg.usb_persona;

  usb_editor_cont=lv_obj_create(usb_modal_cont);
  lv_obj_set_size(usb_editor_cont, RUI(320, DISP_H_RES), RUI(172, DISP_V_RES)); lv_obj_set_pos(usb_editor_cont,0,0);
  lv_obj_set_style_bg_color(usb_editor_cont,RUI(lv_color_make(8,12,28), lv_color_black()),0);
  lv_obj_set_style_bg_opa(usb_editor_cont,LV_OPA_COVER,0);
  lv_obj_set_style_border_width(usb_editor_cont,0,0);
  lv_obj_set_style_pad_all(usb_editor_cont,0,0);
  lv_obj_set_style_radius(usb_editor_cont,0,0);
  lv_obj_set_scrollable(usb_editor_cont, false);
  lv_obj_add_event_cb(usb_editor_cont,usb_modal_longpress_cb,LV_EVENT_LONG_PRESSED,nullptr);

  lv_obj_t*title=lv_label_create(usb_editor_cont);
  lv_label_set_text(title,LV_SYMBOL_USB "  USB mode");
  lv_obj_set_style_text_font(title,RF_14,0);
  lv_obj_set_style_text_color(title,lv_color_make(180,180,220),0);
  lv_obj_align(title,LV_ALIGN_TOP_MID,0,RY(8));

  lv_obj_t*larr=lv_label_create(usb_editor_cont);
  lv_label_set_text(larr,LV_SYMBOL_LEFT);
  lv_obj_set_style_text_font(larr,&lv_font_montserrat_48,0);
  lv_obj_set_style_text_color(larr,lv_color_make(80,100,180),0);
  lv_obj_align(larr,LV_ALIGN_LEFT_MID,RX(6),0);

  lv_obj_t*rarr=lv_label_create(usb_editor_cont);
  lv_label_set_text(rarr,LV_SYMBOL_RIGHT);
  lv_obj_set_style_text_font(rarr,&lv_font_montserrat_48,0);
  lv_obj_set_style_text_color(rarr,lv_color_make(80,100,180),0);
  lv_obj_align(rarr,LV_ALIGN_RIGHT_MID,RXR(-6),0);

  // 16pt, not the 48pt the WiFi editor uses — "HID+CDC" clips at 48pt.
  se_usb_lbl=lv_label_create(usb_editor_cont);
  lv_obj_set_style_text_font(se_usb_lbl,RF_24,0);
  lv_obj_align(se_usb_lbl,LV_ALIGN_CENTER,0,RS(-16));

  se_usb_desc=lv_label_create(usb_editor_cont);
  lv_obj_set_style_text_font(se_usb_desc,RF_HINT,0);
  lv_obj_set_style_text_color(se_usb_desc,lv_color_make(160,160,180),0);
  lv_obj_align(se_usb_desc,LV_ALIGN_CENTER,0,RS(22));

  for (int i=0;i<3;i++) {
    se_usb_dot[i]=lv_label_create(usb_editor_cont);
    lv_obj_set_style_text_font(se_usb_dot[i],RF_MONO14,0);
    lv_obj_set_pos(se_usb_dot[i],RX(144+i*14),RY(128));
  }

  const int WZ_TOP=30, WZ_BOT=150;
  const int WZ_L=96,   WZ_R=224;
  usb_zone(usb_editor_cont,0,   WZ_TOP,WZ_L,     WZ_BOT-WZ_TOP,se_usb_prev);
  usb_zone(usb_editor_cont,WZ_R,WZ_TOP,320-WZ_R, WZ_BOT-WZ_TOP,se_usb_next);

  lv_obj_t*hint=lv_label_create(usb_editor_cont);
  lv_label_set_text(hint,"hold to save & exit");
  lv_obj_set_style_text_font(hint,RF_HINT,0);
  lv_obj_set_style_text_color(hint,lv_color_make(100,100,120),0);
  lv_obj_set_style_text_opa(hint,LV_OPA_60,0);
  lv_obj_align(hint,LV_ALIGN_BOTTOM_MID,0,RYB(-4));
  usb_editor_refresh();
}

static void close_usb_editor()
{
  if (usb_editor_sel == cfg.usb_persona) {
    // Nothing chosen — skip the SD write and reboot entirely, so entering
    // the editor just to look costs nothing (mirrors close_wifi_editor()).
    Serial.println("[USB] persona unchanged");
    return;
  }
  cfg.usb_persona = usb_editor_sel;
  save_config();
  usb_persona_nvs_save(cfg.usb_persona);
  Serial.printf("[USB] persona -> %d, restarting to re-enumerate\n", cfg.usb_persona);
  Serial.flush();
  delay(150);
  ESP.restart();
}

static void usb_carousel_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e)!=LV_EVENT_CLICKED) return;
  if (usb_carousel_idx==UCI_USB_MODE) { open_usb_editor(); return; }
#if BOARD_HAS_JOYSTICK
  if (usb_carousel_idx==UCI_EXTRA_GAMES) {
    // An in-place toggle, like the Sounds item in the apps carousel — there is
    // nothing to choose between, so a sub-editor would only add a screen.
    cfg.joy_extra_games = !cfg.joy_extra_games;
    save_config();
    joy_apply_setting();                 // claims or releases the pins right now
    if (cfg.joy_extra_games) menu_tone_hi();
    usb_carousel_build();
    return;
  }
#endif
  open_macropad_list();
}

static void usb_carousel_left_cb(lv_event_t*e)
{ if(lv_event_get_code(e)==LV_EVENT_PRESSED){usb_carousel_idx=(usb_carousel_idx+UCI_COUNT-1)%UCI_COUNT;usb_carousel_build();} }
static void usb_carousel_right_cb(lv_event_t*e)
{ if(lv_event_get_code(e)==LV_EVENT_PRESSED){usb_carousel_idx=(usb_carousel_idx+1)%UCI_COUNT;usb_carousel_build();} }

static void usb_carousel_build()
{
  if (usb_editor_cont) { lv_obj_delete(usb_editor_cont); usb_editor_cont=nullptr; }
  macro_countdown_cancel();   // child of macro_list_cont — must go first
  if (macro_list_cont) { lv_obj_delete(macro_list_cont); macro_list_cont=nullptr; }
  se_usb_lbl = se_usb_desc = nullptr;
  for (int i=0;i<3;i++) se_usb_dot[i]=nullptr;
  lv_obj_clean(usb_modal_cont);

  lv_obj_add_event_cb(usb_modal_cont,usb_modal_longpress_cb,LV_EVENT_LONG_PRESSED,nullptr);

  static const char *names[3] = {"HID", "HID+CDC", "Serial"};
  const lv_color_t cols[3] = {lv_color_make(200,140,60), lv_color_make(80,200,120), lv_color_make(80,180,220)};
  const uint8_t s = (cfg.usb_persona > USB_SERIAL_ONLY) ? USB_HID_SERIAL : cfg.usb_persona;

  // Per-item chrome. USB Mode colours itself by the active persona, exactly as
  // it did when this was a single-item carousel; macroPad has no state to show
  // at rest, so it takes a fixed accent.
  const char *icon_txt, *item_name;
  lv_color_t  accent;
  char        desc[32];
  if (usb_carousel_idx==UCI_USB_MODE) {
    icon_txt = LV_SYMBOL_USB;  item_name = "USB Mode";  accent = cols[s];
    snprintf(desc,sizeof(desc),"Currently: %s",names[s]);
  }
#if BOARD_HAS_JOYSTICK
  else if (usb_carousel_idx==UCI_EXTRA_GAMES) {
    // Colours itself by its own state, like the Sounds toggle: green on,
    // red off, so the carousel reads at a glance without entering anything.
    icon_txt  = cfg.joy_extra_games ? LV_SYMBOL_PLAY : LV_SYMBOL_CLOSE;
    item_name = "Extra Games";
    accent    = cfg.joy_extra_games ? lv_color_make(80,200,120) : lv_color_make(180,60,60);
    snprintf(desc,sizeof(desc),"%s",cfg.joy_extra_games ? "Joystick: ON" : "Joystick: OFF");
  }
#endif
  else {
    icon_txt = LV_SYMBOL_KEYBOARD;  item_name = "macroPad";
    accent   = lv_color_make(150,130,220);
    snprintf(desc,sizeof(desc),"Type a saved script");
  }

  // Left arrow + zone
  lv_obj_t*larr=lv_label_create(usb_modal_cont);
  lv_label_set_text(larr,LV_SYMBOL_LEFT);
  lv_obj_set_style_text_font(larr,&lv_font_montserrat_48,0);
  lv_obj_set_style_text_color(larr,lv_color_make(80,100,180),0);
  lv_obj_align(larr,LV_ALIGN_LEFT_MID,RX(6),0);
  usb_zone(usb_modal_cont,0,0,60,172,usb_carousel_left_cb);

  // Right arrow + zone
  lv_obj_t*rarr=lv_label_create(usb_modal_cont);
  lv_label_set_text(rarr,LV_SYMBOL_RIGHT);
  lv_obj_set_style_text_font(rarr,&lv_font_montserrat_48,0);
  lv_obj_set_style_text_color(rarr,lv_color_make(80,100,180),0);
  lv_obj_align(rarr,LV_ALIGN_RIGHT_MID,RXR(-6),0);
  usb_zone(usb_modal_cont,260,0,60,172,usb_carousel_right_cb);

  lv_obj_t*icon=lv_label_create(usb_modal_cont);
  lv_label_set_text(icon,icon_txt);
  lv_obj_set_style_text_font(icon,&lv_font_montserrat_48,0);
  lv_obj_set_style_text_color(icon,accent,0);
  lv_obj_align(icon,LV_ALIGN_CENTER,0,RS(-28));

  lv_obj_t*name_lbl=lv_label_create(usb_modal_cont);
  lv_label_set_text(name_lbl,item_name);
  lv_obj_set_style_text_font(name_lbl,RF_24,0);
  lv_obj_set_style_text_color(name_lbl,lv_color_white(),0);
  lv_obj_align(name_lbl,LV_ALIGN_CENTER,0,RS(18));

  lv_obj_t*desc_lbl=lv_label_create(usb_modal_cont);
  lv_label_set_text(desc_lbl,desc);
  lv_obj_set_style_text_font(desc_lbl,RF_14,0);
  lv_obj_set_style_text_color(desc_lbl,accent,0);
  lv_obj_align(desc_lbl,LV_ALIGN_CENTER,0,RS(40));

  // Centre tap zone, inset so it cannot swallow the paging arrows — same split
  // the main carousel uses (60 / 200 / 60).
  {
    lv_obj_t *z = lv_obj_create(usb_modal_cont);
    lv_obj_set_size(z,RS(200),RS(172)); lv_obj_set_pos(z,RX(60),RY(0));
    lv_obj_set_style_bg_opa(z,LV_OPA_TRANSP,0);
    lv_obj_set_style_border_width(z,0,0); lv_obj_set_style_pad_all(z,0,0);
    lv_obj_set_style_radius(z,0,0); lv_obj_set_style_shadow_width(z,0,0);
    lv_obj_set_scrollable(z, false);
    lv_obj_add_event_cb(z,usb_carousel_tap_cb,LV_EVENT_CLICKED,nullptr);
    lv_obj_add_event_cb(z,usb_modal_longpress_cb,LV_EVENT_LONG_PRESSED,nullptr);
  }

  lv_obj_t*hint=lv_label_create(usb_modal_cont);
  lv_label_set_text(hint,"tap in or hold to exit");
  lv_obj_set_style_text_color(hint,lv_color_make(80,80,100),0);
  lv_obj_set_style_text_opa(hint,LV_OPA_60,0);
  lv_obj_set_style_text_font(hint,RF_MONOHINT,0);
  lv_obj_align(hint,LV_ALIGN_BOTTOM_MID,0,RYB(-18));

  // Position dots, on the same baseline the 4-dot main carousel uses (its row
  // spans 137..179, centre ~162). Centred for however many items this board
  // has: the row is UCI_COUNT * 14 px wide, so it starts half that to the left
  // of centre. With two items this reproduces the hand-tuned x=151 exactly.
  const int dot_x0 = 160 - UCI_COUNT * 7 + 5;
  for (int i=0;i<UCI_COUNT;i++) {
    lv_obj_t*dot=lv_label_create(usb_modal_cont);
    lv_obj_set_style_text_font(dot,RF_MONO14,0);
    lv_label_set_text(dot, i==usb_carousel_idx ? "\xe2\x97\x8f" : "\xe2\x97\x8b"); // "●" : "○"
    lv_obj_set_style_text_color(dot,
      i==usb_carousel_idx?lv_color_white():lv_color_make(80,80,100),0);
    lv_obj_set_pos(dot,RX(dot_x0+i*14),RY(156));
  }
}

// ══════════════════════════════════════════════════════════════════════════════
//  macroPad — script listing (S3 only)
// ══════════════════════════════════════════════════════════════════════════════
//  Reached from the USB carousel's second item. Lists SCRIPTS_DIR_FS and pages
//  through it; selecting a script does not type anything yet.
//
//  The directory is created on demand rather than assumed, so the web file
//  manager always has somewhere to upload to even on a virgin filesystem, and
//  an empty directory is a first-class state rather than an error.
// ══════════════════════════════════════════════════════════════════════════════

// Deliberately no extension filter: script files are whatever the user uploaded
// (.txt, .art, no extension at all), so filtering would hide valid content.
// Directories are skipped — the listing is one level deep by design.
static void scripts_scan()
{
  scripts_n = 0; scripts_truncated = false;
  if (!storageAvailable || !STORAGE) return;

  File d = STORAGE->open(SCRIPTS_DIR_FS);
  if (!d) return;
  if (!d.isDirectory()) { d.close(); return; }

  File e = d.openNextFile();
  while (e) {
    const bool  isdir = e.isDirectory();
    const char *bn    = e.name();          // basename on core 3.x; path() carries the dir
    const uint32_t sz = isdir ? 0 : (uint32_t)e.size();
    if (!isdir && bn && bn[0]) {
      if (scripts_n < SCRIPTS_MAX) {
        // name() points into the File, so copy before close() invalidates it.
        strncpy(scripts_list[scripts_n].name, bn, SCRIPT_NAME_MAX - 1);
        scripts_list[scripts_n].name[SCRIPT_NAME_MAX - 1] = '\0';
        scripts_list[scripts_n].chars = sz;
        scripts_n++;
      } else {
        scripts_truncated = true;         // counted, not silently dropped
      }
    }
    e.close();
    e = d.openNextFile();
  }
  d.close();

  Serial.printf("[MACRO] %s on %s: %d script%s%s\n",
                SCRIPTS_DIR_FS, storage_label(), scripts_n,
                scripts_n == 1 ? "" : "s",
                scripts_truncated ? " (more present, list capped)" : "");
}

// ══ Playback ════════════════════════════════════════════════════════════════
//  Typing is driven from loop(), never from an LVGL event callback. The typing
//  loop has to pump lv_timer_handler() itself — otherwise the progress bar
//  never repaints and a cancel tap is never seen, because the whole run blocks.
//  Calling lv_timer_handler() re-entrantly from inside a callback is not safe,
//  so the countdown only raises a flag and loop() does the work at top level.
// ════════════════════════════════════════════════════════════════════════════

#define MACRO_LINE_DELAY_MS 15   // raise if a target app drops characters
#define MACRO_COUNTDOWN_SEC 3    // time to click into the target window

static volatile bool macro_play_pending = false;
static volatile bool macro_abort        = false;
static char          macro_play_name[SCRIPT_NAME_MAX] = {0};

static lv_obj_t   *macro_play_cont = nullptr;
static lv_obj_t   *macro_play_bar  = nullptr;
static lv_obj_t   *macro_play_sub  = nullptr;

static lv_obj_t   *macro_cd_popup = nullptr;   // full-screen scrim + card
static lv_obj_t   *macro_cd_lbl   = nullptr;
static lv_timer_t *macro_cd_timer = nullptr;
static int         macro_cd_count = MACRO_COUNTDOWN_SEC;

static void macro_countdown_cancel()
{
  if (macro_cd_timer) { lv_timer_delete(macro_cd_timer); macro_cd_timer=nullptr; }
  if (macro_cd_popup) { lv_obj_delete(macro_cd_popup);   macro_cd_popup=nullptr; }
  macro_cd_lbl   = nullptr;
  macro_cd_count = MACRO_COUNTDOWN_SEC;
}

static void macro_countdown_cancel_cb(lv_event_t *e)
{
  if (lv_event_get_code(e)!=LV_EVENT_CLICKED) return;
  Serial.println("[MACRO] countdown cancelled");
  macro_countdown_cancel();
}

static void macro_countdown_tick_cb(lv_timer_t * /*t*/)
{
  macro_cd_count--;
  if (macro_cd_lbl) lv_label_set_text_fmt(macro_cd_lbl,"Typing in %d...",macro_cd_count);
  if (macro_cd_count <= 0) {
    macro_countdown_cancel();     // card goes away first, so it never overlaps playback
    macro_play_pending = true;    // loop() picks this up on its next pass
  }
}

// Same 240x90 card as the shutdown popup, with its own state and its own tick —
// nothing here can reach shutdown_execute(). The card sits on a full-screen
// scrim so a tap anywhere cancels, and so the list's paging zones underneath
// cannot be hit while the countdown is running.
static void macro_show_countdown()
{
  if (macro_cd_popup || !macro_list_cont) return;
  macro_cd_count = MACRO_COUNTDOWN_SEC;

  macro_cd_popup = lv_obj_create(macro_list_cont);
  lv_obj_set_size(macro_cd_popup, RUI(320, DISP_H_RES), RUI(172, DISP_V_RES));
  lv_obj_set_pos(macro_cd_popup, 0, 0);
  lv_obj_set_style_bg_color(macro_cd_popup, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(macro_cd_popup, LV_OPA_70, 0);
  lv_obj_set_style_border_width(macro_cd_popup, 0, 0);
  lv_obj_set_style_pad_all(macro_cd_popup, 0, 0);
  lv_obj_set_style_radius(macro_cd_popup, 0, 0);
  lv_obj_set_scrollable(macro_cd_popup, false);
  lv_obj_set_clickable(macro_cd_popup, true);
  lv_obj_add_event_cb(macro_cd_popup, macro_countdown_cancel_cb, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *card = lv_obj_create(macro_cd_popup);
  lv_obj_set_size(card,RS(240),RS(90));
  lv_obj_align(card, LV_ALIGN_CENTER, 0, RS(0));
  lv_obj_set_style_bg_color(card, lv_color_make(20, 20, 40), 0);
  lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(card, lv_color_make(80, 80, 160), 0);
  lv_obj_set_style_border_width(card, 1, 0);
  lv_obj_set_style_radius(card, 8, 0);
  lv_obj_set_style_pad_all(card, 0, 0);
  lv_obj_set_scrollable(card, false);
  lv_obj_set_clickable(card, true);
  lv_obj_add_event_cb(card, macro_countdown_cancel_cb, LV_EVENT_CLICKED, nullptr);

  macro_cd_lbl = lv_label_create(card);
  lv_label_set_text_fmt(macro_cd_lbl, "Typing in %d...", macro_cd_count);
  lv_obj_set_style_text_font(macro_cd_lbl, RF_14, 0);
  lv_obj_set_style_text_color(macro_cd_lbl, lv_color_make(220, 220, 255), 0);
  lv_obj_align(macro_cd_lbl, LV_ALIGN_CENTER, 0, RS(-26));

  // The device cannot know which window has focus on the host, so say what the
  // countdown is for rather than just counting down.
  lv_obj_t *why = lv_label_create(card);
  lv_label_set_text(why, "click into the target window");
  lv_obj_set_style_text_font(why, RF_HINT, 0);
  lv_obj_set_style_text_color(why, lv_color_make(140, 140, 170), 0);
  lv_obj_align(why, LV_ALIGN_CENTER, 0, RS(-6));

  lv_obj_t *btn = lv_button_create(card);
  lv_obj_set_size(btn,RS(90),RS(28));
  lv_obj_align(btn, LV_ALIGN_CENTER, 0, RS(24));
  lv_obj_set_style_bg_color(btn, lv_color_make(180, 60, 60), 0);
  lv_obj_set_style_radius(btn, 6, 0);
  lv_obj_add_event_cb(btn, macro_countdown_cancel_cb, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *btn_lbl = lv_label_create(btn);
  lv_label_set_text(btn_lbl, "Cancel");
  lv_obj_set_style_text_font(btn_lbl, RF_14, 0);
  lv_obj_center(btn_lbl);

  macro_cd_timer = lv_timer_create(macro_countdown_tick_cb, 1000, nullptr);
}

// Serial-only persona brought up no keyboard this boot, so a countdown would
// run down to nothing. Say why instead.
static void macro_show_no_hid()
{
  if (macro_cd_popup || !macro_list_cont) return;

  macro_cd_popup = lv_obj_create(macro_list_cont);
  lv_obj_set_size(macro_cd_popup, RUI(320, DISP_H_RES), RUI(172, DISP_V_RES));
  lv_obj_set_pos(macro_cd_popup, 0, 0);
  lv_obj_set_style_bg_color(macro_cd_popup, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(macro_cd_popup, LV_OPA_70, 0);
  lv_obj_set_style_border_width(macro_cd_popup, 0, 0);
  lv_obj_set_style_pad_all(macro_cd_popup, 0, 0);
  lv_obj_set_scrollable(macro_cd_popup, false);
  lv_obj_set_clickable(macro_cd_popup, true);
  lv_obj_add_event_cb(macro_cd_popup, macro_countdown_cancel_cb, LV_EVENT_CLICKED, nullptr);

  lv_obj_t *msg = lv_label_create(macro_cd_popup);
  lv_label_set_text(msg, LV_SYMBOL_WARNING "  USB Mode is Serial - no keyboard this boot.\n"
                         "Switch to HID or HID+CDC and reboot.");
  lv_obj_set_style_text_font(msg, RF_14, 0);
  lv_obj_set_style_text_color(msg, lv_color_make(220, 200, 140), 0);
  lv_label_set_long_mode(msg, LV_LABEL_LONG_MODE_WRAP);
  lv_obj_set_width(msg,RS(280));
  lv_obj_set_style_text_align(msg, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_align(msg, LV_ALIGN_CENTER, 0, RS(0));
}

static void macro_abort_cb(lv_event_t *e)
{
  if (lv_event_get_code(e)!=LV_EVENT_CLICKED) return;
  macro_abort = true;               // the typing loop checks this every line
}

static void macro_play_ui_open(const char *name, uint32_t total)
{
  macro_play_cont = lv_obj_create(usb_modal_cont);
  lv_obj_set_size(macro_play_cont, RUI(320, DISP_H_RES), RUI(172, DISP_V_RES)); lv_obj_set_pos(macro_play_cont,0,0);
  lv_obj_set_style_bg_color(macro_play_cont,RUI(lv_color_make(8,12,28), lv_color_black()),0);
  lv_obj_set_style_bg_opa(macro_play_cont,LV_OPA_COVER,0);
  lv_obj_set_style_border_width(macro_play_cont,0,0);
  lv_obj_set_style_pad_all(macro_play_cont,0,0);
  lv_obj_set_style_radius(macro_play_cont,0,0);
  lv_obj_set_scrollable(macro_play_cont, false);
  lv_obj_set_clickable(macro_play_cont, true);
  lv_obj_add_event_cb(macro_play_cont,macro_abort_cb,LV_EVENT_CLICKED,nullptr);

  lv_obj_t*t=lv_label_create(macro_play_cont);
  lv_label_set_text_fmt(t,LV_SYMBOL_KEYBOARD "  %s",name);
  lv_obj_set_style_text_font(t,RF_14,0);
  lv_obj_set_style_text_color(t,lv_color_make(180,180,220),0);
  lv_label_set_long_mode(t,LV_LABEL_LONG_MODE_DOTS);
  lv_obj_set_width(t,RS(280));
  lv_obj_set_style_text_align(t,LV_TEXT_ALIGN_CENTER,0);
  lv_obj_align(t,LV_ALIGN_TOP_MID,0,RY(14));

  macro_play_bar = lv_bar_create(macro_play_cont);
  lv_obj_set_size(macro_play_bar,RS(240),RS(10));
  lv_obj_align(macro_play_bar,LV_ALIGN_CENTER,0,RS(-4));
  lv_bar_set_range(macro_play_bar,0,(int32_t)(total ? total : 1));
  lv_bar_set_value(macro_play_bar,0,LV_ANIM_OFF);
  lv_obj_set_style_bg_color(macro_play_bar,lv_color_make(30,34,60),LV_PART_MAIN);
  lv_obj_set_style_bg_color(macro_play_bar,lv_color_make(150,130,220),LV_PART_INDICATOR);

  macro_play_sub = lv_label_create(macro_play_cont);
  lv_label_set_text_fmt(macro_play_sub,"0 written - %u left",(unsigned)total);
  lv_obj_set_style_text_font(macro_play_sub,RF_HINT,0);
  lv_obj_set_style_text_color(macro_play_sub,lv_color_make(150,150,170),0);
  lv_obj_align(macro_play_sub,LV_ALIGN_CENTER,0,RS(22));

  lv_obj_t*h=lv_label_create(macro_play_cont);
  lv_label_set_text(h,"tap to stop");
  lv_obj_set_style_text_font(h,RF_MONOHINT,0);
  lv_obj_set_style_text_color(h,lv_color_make(80,80,100),0);
  lv_obj_set_style_text_opa(h,LV_OPA_60,0);
  lv_obj_align(h,LV_ALIGN_BOTTOM_MID,0,RYB(-8));
}

static void macro_play_ui_close()
{
  if (macro_play_cont) { lv_obj_delete(macro_play_cont); macro_play_cont=nullptr; }
  macro_play_bar = macro_play_sub = nullptr;
}

// Runs at loop() top level — see the note at the top of this block.
static void macro_play_run()
{
  if (!storageAvailable || !STORAGE || !usb_modal_cont) return;
  if (cfg.usb_persona == USB_SERIAL_ONLY)               return;

  char full[SCRIPTS_PATH_MAX];
  snprintf(full,sizeof(full),"%s/%s",SCRIPTS_DIR_FS,macro_play_name);
  File f = STORAGE->open(full, FILE_READ);
  if (!f) { Serial.printf("[MACRO] cannot open %s\n", full); return; }

  const uint32_t total = (uint32_t)f.size();
  macro_abort = false;
  macro_play_ui_open(macro_play_name, total);
  Serial.printf("[MACRO] typing %s (%u bytes)\n", macro_play_name, (unsigned)total);

  uint32_t lines = 0;
  while (f.available() && !macro_abort) {
    String line = f.readStringUntil('\n');

    // Strip the line ending ONLY. String::trim() also eats leading whitespace,
    // which for ASCII art is the picture — every line would flush to column 0.
    while (line.length() &&
           (line[line.length()-1] == '\r' || line[line.length()-1] == '\n'))
      line.remove(line.length()-1);

    UsbMacroKeyboard.println(line);
    lines++;
    delay(MACRO_LINE_DELAY_MS);

    // Progress by file position: summing typed characters drifts on a CRLF file
    // once \r has been stripped, position() does not.
    const uint32_t written = (uint32_t)f.position();
    if (macro_play_bar) lv_bar_set_value(macro_play_bar,(int32_t)written,LV_ANIM_OFF);
    if (macro_play_sub)
      lv_label_set_text_fmt(macro_play_sub,"%u written - %u left",
                            (unsigned)written,
                            (unsigned)(total > written ? total - written : 0));

    lv_timer_handler();   // repaint + see a cancel tap; safe at loop() level
  }

  const uint32_t done = (uint32_t)f.position();
  f.close();

  if (macro_abort)
    Serial.printf("[MACRO] stopped by user after %u/%u bytes\n",(unsigned)done,(unsigned)total);
  else
    Serial.printf("[MACRO] finished - %u lines, %u bytes\n",(unsigned)lines,(unsigned)done);

  macro_play_ui_close();
  macro_list_build();     // back to the list, still on the same entry
}

static void macro_left_cb(lv_event_t*e)
{ if(lv_event_get_code(e)==LV_EVENT_PRESSED && scripts_n>1){macro_idx=(macro_idx+scripts_n-1)%scripts_n;macro_list_build();} }
static void macro_right_cb(lv_event_t*e)
{ if(lv_event_get_code(e)==LV_EVENT_PRESSED && scripts_n>1){macro_idx=(macro_idx+1)%scripts_n;macro_list_build();} }

static void macro_item_tap_cb(lv_event_t *e)
{
  if (lv_event_get_code(e)!=LV_EVENT_CLICKED) return;
  if (scripts_n == 0 || macro_idx >= scripts_n) return;

  // A Serial-only boot brought up no keyboard at all, so a countdown would run
  // down to a no-op. Say why instead of appearing to work.
  if (cfg.usb_persona == USB_SERIAL_ONLY) { macro_show_no_hid(); return; }

  strncpy(macro_play_name, scripts_list[macro_idx].name, SCRIPT_NAME_MAX - 1);
  macro_play_name[SCRIPT_NAME_MAX - 1] = '\0';
  Serial.printf("[MACRO] selected %s (%u bytes)\n",
                macro_play_name, (unsigned)scripts_list[macro_idx].chars);
  macro_show_countdown();
}

static void macro_list_build()
{
  if (!macro_list_cont) return;
  lv_obj_clean(macro_list_cont);
  lv_obj_add_event_cb(macro_list_cont,usb_modal_longpress_cb,LV_EVENT_LONG_PRESSED,nullptr);

  lv_obj_t*title=lv_label_create(macro_list_cont);
  lv_label_set_text(title,LV_SYMBOL_KEYBOARD "  macroPad");
  lv_obj_set_style_text_font(title,RF_14,0);
  lv_obj_set_style_text_color(title,lv_color_make(180,180,220),0);
  lv_obj_align(title,LV_ALIGN_TOP_MID,0,RY(8));

  // ── Empty state ───────────────────────────────────────────────────────────
  // No tap zone is created at all, so the placeholder cannot be selected and
  // macro_idx can never address a file that is not there.
  if (scripts_n == 0) {
    lv_obj_t*msg=lv_label_create(macro_list_cont);
    lv_label_set_text(msg,"No scripts yet");
    lv_obj_set_style_text_font(msg,RF_24,0);
    lv_obj_set_style_text_color(msg,lv_color_make(140,140,160),0);
    lv_obj_align(msg,LV_ALIGN_CENTER,0,RS(-12));

    lv_obj_t*sub=lv_label_create(macro_list_cont);
    lv_label_set_text_fmt(sub,"upload to %s via the web UI",SCRIPTS_DIR_FS);
    lv_obj_set_style_text_font(sub,RF_HINT,0);
    lv_obj_set_style_text_color(sub,lv_color_make(100,100,120),0);
    lv_label_set_long_mode(sub,LV_LABEL_LONG_MODE_WRAP);
    lv_obj_set_width(sub,RS(280));
    lv_obj_set_style_text_align(sub,LV_TEXT_ALIGN_CENTER,0);
    lv_obj_align(sub,LV_ALIGN_CENTER,0,RS(20));

    lv_obj_t*h=lv_label_create(macro_list_cont);
    lv_label_set_text(h,"hold to go back");
    lv_obj_set_style_text_font(h,RF_HINT,0);
    lv_obj_set_style_text_color(h,lv_color_make(100,100,120),0);
    lv_obj_set_style_text_opa(h,LV_OPA_60,0);
    lv_obj_align(h,LV_ALIGN_BOTTOM_MID,0,RYB(-4));
    return;
  }

  // ── Populated ─────────────────────────────────────────────────────────────
  if (scripts_n > 1) {
    lv_obj_t*larr=lv_label_create(macro_list_cont);
    lv_label_set_text(larr,LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(larr,&lv_font_montserrat_48,0);
    lv_obj_set_style_text_color(larr,lv_color_make(80,100,180),0);
    lv_obj_align(larr,LV_ALIGN_LEFT_MID,RX(6),0);
    usb_zone(macro_list_cont,0,30,60,120,macro_left_cb);

    lv_obj_t*rarr=lv_label_create(macro_list_cont);
    lv_label_set_text(rarr,LV_SYMBOL_RIGHT);
    lv_obj_set_style_text_font(rarr,&lv_font_montserrat_48,0);
    lv_obj_set_style_text_color(rarr,lv_color_make(80,100,180),0);
    lv_obj_align(rarr,LV_ALIGN_RIGHT_MID,RXR(-6),0);
    usb_zone(macro_list_cont,260,30,60,120,macro_right_cb);
  }

  lv_obj_t*name_lbl=lv_label_create(macro_list_cont);
  lv_label_set_text(name_lbl,scripts_list[macro_idx].name);
  lv_obj_set_style_text_font(name_lbl,RF_24,0);
  lv_obj_set_style_text_color(name_lbl,lv_color_white(),0);
  lv_label_set_long_mode(name_lbl,LV_LABEL_LONG_MODE_DOTS);
  lv_obj_set_width(name_lbl,RS(190));
  lv_obj_set_style_text_align(name_lbl,LV_TEXT_ALIGN_CENTER,0);
  lv_obj_align(name_lbl,LV_ALIGN_CENTER,0,RS(-14));

  lv_obj_t*sub=lv_label_create(macro_list_cont);
  lv_label_set_text_fmt(sub,"%u chars",(unsigned)scripts_list[macro_idx].chars);
  lv_obj_set_style_text_font(sub,RF_HINT,0);
  lv_obj_set_style_text_color(sub,lv_color_make(150,130,220),0);
  lv_obj_align(sub,LV_ALIGN_CENTER,0,RS(14));

  // Centre tap zone, inset like the carousel's so it cannot swallow the arrows.
  {
    lv_obj_t *z = lv_obj_create(macro_list_cont);
    lv_obj_set_size(z,RS(200),RS(120)); lv_obj_set_pos(z,RX(60),RY(30));
    lv_obj_set_style_bg_opa(z,LV_OPA_TRANSP,0);
    lv_obj_set_style_border_width(z,0,0); lv_obj_set_style_pad_all(z,0,0);
    lv_obj_set_style_radius(z,0,0); lv_obj_set_style_shadow_width(z,0,0);
    lv_obj_set_scrollable(z, false);
    lv_obj_add_event_cb(z,macro_item_tap_cb,LV_EVENT_CLICKED,nullptr);
    lv_obj_add_event_cb(z,usb_modal_longpress_cb,LV_EVENT_LONG_PRESSED,nullptr);
  }

  // A counter rather than position dots: the list can hold up to SCRIPTS_MAX
  // entries and a row of 24 dots would be unreadable at this size.
  lv_obj_t*pos=lv_label_create(macro_list_cont);
  if (scripts_truncated) lv_label_set_text_fmt(pos,"%d/%d+",macro_idx+1,scripts_n);
  else                   lv_label_set_text_fmt(pos,"%d/%d", macro_idx+1,scripts_n);
  lv_obj_set_style_text_font(pos,RF_MONOHINT,0);
  lv_obj_set_style_text_color(pos,lv_color_make(80,80,100),0);
  lv_obj_align(pos,LV_ALIGN_BOTTOM_MID,0,RYB(-2));

  lv_obj_t*hint=lv_label_create(macro_list_cont);
  lv_label_set_text(hint,"hold to go back");
  lv_obj_set_style_text_color(hint,lv_color_make(80,80,100),0);
  lv_obj_set_style_text_opa(hint,LV_OPA_60,0);
  lv_obj_set_style_text_font(hint,RF_MONOHINT,0);
  lv_obj_align(hint,LV_ALIGN_BOTTOM_MID,0,RYB(-18));
}

static void open_macropad_list()
{
  macro_countdown_cancel();
  if (macro_list_cont) { lv_obj_delete(macro_list_cont); macro_list_cont=nullptr; }
  scripts_scan();
  macro_idx = 0;

  macro_list_cont=lv_obj_create(usb_modal_cont);
  lv_obj_set_size(macro_list_cont, RUI(320, DISP_H_RES), RUI(172, DISP_V_RES)); lv_obj_set_pos(macro_list_cont,0,0);
  lv_obj_set_style_bg_color(macro_list_cont,RUI(lv_color_make(8,12,28), lv_color_black()),0);
  lv_obj_set_style_bg_opa(macro_list_cont,LV_OPA_COVER,0);
  lv_obj_set_style_border_width(macro_list_cont,0,0);
  lv_obj_set_style_pad_all(macro_list_cont,0,0);
  lv_obj_set_style_radius(macro_list_cont,0,0);
  lv_obj_set_scrollable(macro_list_cont, false);
  macro_list_build();
}

static void usb_modal_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e)!=LV_EVENT_LONG_PRESSED) return;
  lv_indev_wait_release(lv_indev_active());

  // macroPad list is one level deeper than the carousel, so a hold there steps
  // back to the carousel rather than closing the modal outright.
  if (macro_list_cont) {
    macro_countdown_cancel();   // child of macro_list_cont — must go first
    lv_obj_delete(macro_list_cont); macro_list_cont=nullptr;
    usb_carousel_build();
    return;
  }

  if (!usb_editor_cont) {
    se_usb_lbl = se_usb_desc = nullptr;
    for (int i=0;i<3;i++) se_usb_dot[i]=nullptr;
    if (usb_modal_cont) { lv_obj_delete(usb_modal_cont); usb_modal_cont=nullptr; }
#if BOARD_HAS_QUICK_SETTINGS
    if (usb_from_qs) { usb_from_qs = false; lv_async_call(qs_menu_open_async, nullptr); }
#endif
    return;
  }
  close_usb_editor();          // unchanged: falls through. changed: ESP.restart(), never returns.
  usb_editor_cont = nullptr;
  usb_carousel_build();
}

// ── Open the carousel (called from the analog-clock long-press) ──────────────
static void show_usb_carousel(void)
{
  if (usb_modal_cont || modal_cont || overlay_cont) return;
  usb_carousel_idx = UCI_USB_MODE;   // always open on the item the long-press used to reach

  // Round: on the real screen, full panel — the layout below is mapped onto
  // the circle with RX/RY/RS (identity on the LCD boards).
  usb_modal_cont=lv_obj_create(RUI(ui_parent(), lv_screen_active()));
  lv_obj_set_size(usb_modal_cont,LV_PCT(100),LV_PCT(100));
  lv_obj_align(usb_modal_cont,LV_ALIGN_CENTER,0,RS(0));
  lv_obj_set_style_bg_color(usb_modal_cont,RUI(lv_color_make(8,12,28), lv_color_black()),0);
  lv_obj_set_style_bg_opa(usb_modal_cont,LV_OPA_COVER,0);
  lv_obj_set_style_border_width(usb_modal_cont,0,0);
  lv_obj_set_style_pad_all(usb_modal_cont,0,0);
  lv_obj_set_style_radius(usb_modal_cont,0,0);
  lv_obj_set_scrollable(usb_modal_cont, false);
  usb_carousel_build();
}

// ── Mouse jiggler ──────────────────────────────────────────────────────────
// Runs only while the top-left smile-GIF overlay (zone_ul_cb) is open, and
// only once cfg.usb_persona actually brought the HID interface up at boot.
static lv_timer_t *hid_jiggle_timer  = nullptr;
static uint32_t     hid_gif_open_at  = 0;
static uint32_t     hid_next_move_at = 0;
static bool          hid_armed        = false;

#if BOARD_HAS_JOYSTICK
// ── Joystick -> mouse, or joystick -> USB gamepad ────────────────────────────
// While the jiggler overlay is open (hid_jiggle_timer exists) the KY-023 drives
// the host in one of two modes, flipped live by a left/right swipe on the
// overlay (hid_jiggle_gesture_cb):
//
//   mouse mode    cruzr_smile.gif  stick = pointer, button = left click
//                                  (the automatic jiggle keeps running)
//   joystick mode cruzr_joy.gif    stick = left stick of a USB gamepad,
//                                  button = gamepad button 1 (BUTTON_A).
//                                  No pointer motion, no automatic jiggle.
//
// The overlay always opens in mouse mode. Both are live from the moment the
// overlay opens, not after the jiggler's 5 s arming delay.
//
// joy_x()/joy_y() are already dead-zoned and normalised to +-1 with invert_x /
// invert_y applied, and joy_y() > 0 means "pushed up". Called every joy poll
// (20 ms).
//
// Mouse: the sign is flipped (HID mouse +Y is down) and cfg.joy_mouse_speed is
// pixels per 20 ms at full deflection. The response is quadratic: gentle pushes
// give fine control, a full push gives full speed. The fractional part of each
// step is carried to the next tick, otherwise anything under one pixel per tick
// would round to zero and the pointer could never creep.
//
// Gamepad: axes are sent as -127..127, linear, because the game applies its own
// curve and dead zone on top. Y is sent inverted too, matching every HID
// joystick: pushed forward (up) reads as the axis minimum. If a sim wants the
// other way, flip it in the sim's own axis settings. A report is only sent when
// a value changes.
//
// SendReport() returns straight away when no host is attached, so an
// unplugged or power-only USB lead cannot stall LVGL here.
static bool  hid_pad_mode     = false;   // false = mouse, true = gamepad
static bool  hid_joy_btn_down = false;   // mouse left button held by us
static bool  hid_pad_btn_down = false;   // gamepad BUTTON_A held by us
static int8_t hid_pad_x       = 0;       // last gamepad axes sent
static int8_t hid_pad_y       = 0;
static float hid_joy_rem_x    = 0.0f;
static float hid_joy_rem_y    = 0.0f;
static uint32_t hid_mode_toggled_at = 0;

static inline bool hid_joy_mouse_live()
{
  return cfg.joy_mouse && !hid_pad_mode && hid_jiggle_timer != nullptr;
}

// A person is driving, so the OS is not idle: push the next automatic nudge
// out. It would otherwise yank the pointer mid-aim.
static void hid_joy_postpone_jiggle()
{
  if (!hid_armed) return;
  hid_next_move_at = millis() + (uint32_t)random(15000, 45000);
}

static int8_t hid_pad_axis(float v)
{
  int a = (int)lroundf(v * 127.0f);
  if (a >  127) a =  127;
  if (a < -127) a = -127;
  return (int8_t)a;
}

// Centre the stick and let go of the button on the host.
static void hid_pad_neutral()
{
  if (hid_pad_x != 0 || hid_pad_y != 0 || hid_pad_btn_down) {
    hid_pad_x = hid_pad_y = 0;
    hid_pad_btn_down = false;
    UsbJoyPad.send(0, 0, 0, 0, 0, 0, HAT_CENTER, 0);
  }
}

static void hid_pad_update()
{
  const int8_t x = hid_pad_axis(joy_x());
  const int8_t y = hid_pad_axis(-joy_y());          // stick up = axis minimum
  if (x == hid_pad_x && y == hid_pad_y) return;
  hid_pad_x = x;
  hid_pad_y = y;
  UsbJoyPad.leftStick(x, y);
}

static void hid_joy_mouse_update()
{
  if (!hid_jiggle_timer) return;
  if (hid_pad_mode) { hid_pad_update(); return; }
  if (!hid_joy_mouse_live()) { hid_joy_rem_x = hid_joy_rem_y = 0.0f; return; }

  const float vx = joy_x();
  const float vy = joy_y();
  if (vx == 0.0f && vy == 0.0f) { hid_joy_rem_x = hid_joy_rem_y = 0.0f; return; }

  const float spd = (float)cfg.joy_mouse_speed;
  const float fx  =  vx * fabsf(vx) * spd + hid_joy_rem_x;
  const float fy  = -vy * fabsf(vy) * spd + hid_joy_rem_y;   // stick up = pointer up

  int dx = (int)fx;                     // truncates toward zero
  int dy = (int)fy;
  hid_joy_rem_x = fx - (float)dx;
  hid_joy_rem_y = fy - (float)dy;
  if (dx >  127) dx =  127;
  if (dx < -127) dx = -127;
  if (dy >  127) dy =  127;
  if (dy < -127) dy = -127;

  if (dx != 0 || dy != 0) {
    UsbJiggleMouse.move((int8_t)dx, (int8_t)dy);
    hid_joy_postpone_jiggle();
  }
}

// Press and release are mirrored, so click = tap, and holding drags.
// A release lets go of WHICHEVER device holds the button, whatever the current
// mode, so a mode flip or an overlay close mid-press can never leave one stuck.
static void hid_joy_button(bool down)
{
  if (down) {
    if (!hid_jiggle_timer) return;
    if (hid_pad_mode) {
      if (hid_pad_btn_down) return;
      UsbJoyPad.pressButton(BUTTON_A);
      hid_pad_btn_down = true;
    } else {
      if (!hid_joy_mouse_live() || hid_joy_btn_down) return;
      UsbJiggleMouse.press(MOUSE_LEFT);
      hid_joy_btn_down = true;
      hid_joy_postpone_jiggle();
    }
  } else {
    if (hid_joy_btn_down) { UsbJiggleMouse.release(MOUSE_LEFT); hid_joy_btn_down = false; }
    if (hid_pad_btn_down) { UsbJoyPad.releaseButton(BUTTON_A);  hid_pad_btn_down = false; }
  }
}

// Switch mode and swap the overlay's GIF to match. Needs the joystick powered
// (Extra Games on) — otherwise there is nothing to send and the swipe is
// ignored, rather than showing a mode that cannot do anything.
static void hid_pad_set_mode(bool pad)
{
  if (!hid_jiggle_timer || pad == hid_pad_mode) return;
  if (!joy_active()) {
    Serial.println("[HID] mode switch ignored — joystick is off (Extra Games)");
    return;
  }

  hid_joy_button(false);                  // release whichever device holds the button
  if (hid_pad_mode) hid_pad_neutral();    // leaving gamepad: centre it on the host
  hid_joy_rem_x = hid_joy_rem_y = 0.0f;
  hid_pad_mode  = pad;

  const char *gp = pad ? GIF_JOY_PATH : GIF_SMILE_PATH;
  lv_obj_t *gif = overlay_cont ? (lv_obj_t *)lv_obj_get_user_data(overlay_cont) : nullptr;
  if (gif && STORAGE && STORAGE->exists(storage_path(gp))) {
    lv_gif_set_src(gif, gp);
  } else {
    Serial.printf("[HID] %s not found — mode switched, GIF left as is\n", storage_path(gp));
  }
  Serial.printf("[HID] jiggler mode -> %s\n", pad ? "joystick (gamepad)" : "mouse");
}

// Swipe left or right on the jiggler overlay. Attached to the overlay and to its
// GIF widget by hid_jiggle_arm(); a gesture may reach both if it bubbles, so a
// second hit within 400 ms is the same swipe and is dropped.
static void hid_jiggle_gesture_cb(lv_event_t * /*e*/)
{
  const lv_dir_t d = lv_indev_get_gesture_dir(lv_indev_active());
  if (d != LV_DIR_LEFT && d != LV_DIR_RIGHT) return;   // vertical: leave it alone
  swipe_consumed_tap = true;   // the CLICKED that follows must not close the overlay

  const uint32_t now = millis();
  if (now - hid_mode_toggled_at < 400) return;
  hid_mode_toggled_at = now;
  hid_pad_set_mode(!hid_pad_mode);
}
#endif  // BOARD_HAS_JOYSTICK

// Splits (total_dx,total_dy) into a few small relative HID reports instead of one
// teleporting jump, then sends that exact sequence again reversed and negated.
// The last step of the outbound leg carries the division remainder, so the raw
// deltas sum to exactly zero.
//
// The mirroring is the point. Hosts apply pointer acceleration as a non-linear
// function of per-report magnitude, so the same raw total delivered in a
// different number of reports covers a different distance on screen. Drawing a
// fresh step count for each leg — which an earlier version did — left the return
// trip free to overshoot the outbound one and walk the cursor a little further
// on every jiggle. Replaying the same magnitudes backwards makes whatever curve
// the host applies apply equally to both legs.
//
// What this cannot fix: with the pointer already against a screen edge, the
// outbound leg is clamped by the host and the return leg is not, which is real
// displacement. The device has no way to know where the pointer is.
#define HID_NUDGE_MAX_STEPS 4

static void hid_send_nudge_round_trip(int total_dx, int total_dy)
{
  const int steps = random(2, HID_NUDGE_MAX_STEPS + 1);
  int8_t sx[HID_NUDGE_MAX_STEPS], sy[HID_NUDGE_MAX_STEPS];
  int rem_dx = total_dx, rem_dy = total_dy;

  for (int i = 0; i < steps; i++) {
    const int left = steps - i;
    const int px = (left == 1) ? rem_dx : rem_dx / left;
    const int py = (left == 1) ? rem_dy : rem_dy / left;
    rem_dx -= px; rem_dy -= py;
    sx[i] = (int8_t)px; sy[i] = (int8_t)py;
    UsbJiggleMouse.move(sx[i], sy[i]);
  }
  for (int i = steps - 1; i >= 0; i--)
    UsbJiggleMouse.move((int8_t)(-(int)sx[i]), (int8_t)(-(int)sy[i]));
}

static void hid_jiggle_move_cb(lv_timer_t *t)
{
#if BOARD_HAS_JOYSTICK
  if (hid_pad_mode)     return;   // joystick mode: the pointer is not ours to move
  if (hid_joy_btn_down) return;   // mid-click or mid-drag — never nudge the pointer then
#endif
  uint32_t now = millis();
  if (!hid_armed) {
    if (now - hid_gif_open_at < 5000) return;   // the mandated 5s delay
    hid_armed        = true;
    hid_next_move_at = now + (uint32_t)random(4000, 12000);
    return;
  }
  if ((int32_t)(now - hid_next_move_at) < 0) return;

  int dx = (int)random(-9, 10), dy = (int)random(-9, 10);
  if (dx == 0 && dy == 0) dx = 3;
  hid_send_nudge_round_trip(dx, dy);   // out and back along a mirrored path

  // Randomised interval, and an occasional extra-long gap, so the cadence
  // doesn't read as a perfect metronome — sized only for "don't let the OS
  // go idle", not tuned against any particular monitoring product.
  uint32_t interval = (uint32_t)random(15000, 45000);
  if (random(0, 4) == 0) interval += (uint32_t)random(20000, 40000);
  hid_next_move_at = now + interval;
}

static void hid_jiggle_arm()
{
  if (cfg.usb_persona == USB_SERIAL_ONLY) return;   // HID not enabled this boot
  if (hid_jiggle_timer) return;                      // already running
  hid_gif_open_at  = millis();
  hid_armed        = false;
  hid_jiggle_timer = lv_timer_create(hid_jiggle_move_cb, 1000, nullptr);
#if BOARD_HAS_JOYSTICK
  hid_pad_mode = false;                              // always opens in mouse mode
  if (overlay_cont) {
    // Hidden mode switch: swipe left/right toggles mouse <-> joystick.
    // GESTURE_BUBBLE must be cleared or this callback never runs: indev_gesture()
    // walks up from the pressed object while the flag is set, so with it left on
    // it passes over this overlay and delivers the event to the screen (same
    // reason as brightness_swipe_cb's overlay). Without this a swipe only ever
    // produced the plain CLICKED, which closes the overlay.
    lv_obj_set_gesture_bubble(overlay_cont, false);
    lv_obj_add_event_cb(overlay_cont, hid_jiggle_gesture_cb, LV_EVENT_GESTURE, nullptr);
    lv_obj_t *gif_w = (lv_obj_t *)lv_obj_get_user_data(overlay_cont);
    if (gif_w)
      lv_obj_add_event_cb(gif_w, hid_jiggle_gesture_cb, LV_EVENT_GESTURE, nullptr);
  }
#endif
  Serial.println("[HID] jiggle armed, 5s delay");
}

static void hid_jiggle_stop()
{
  if (hid_jiggle_timer) { lv_timer_delete(hid_jiggle_timer); hid_jiggle_timer = nullptr; }
  hid_armed = false;
#if BOARD_HAS_JOYSTICK
  // The overlay can be closed by touch while the stick button is held, or while
  // in joystick mode. Let go of the button and centre the gamepad, or the host
  // is left with a stuck button / a stick stuck off-centre.
  hid_joy_button(false);
  hid_pad_neutral();
  hid_pad_mode  = false;
  hid_joy_rem_x = hid_joy_rem_y = 0.0f;
#endif
}

// ── USB bring-up — called once, at the very top of setup() ───────────────────
// Brings up exactly the interfaces cfg's persisted persona asks for, before
// USB.begin() ever runs, so a "HID only" choice really does mean zero CDC
// interface in the descriptor the host sees on first enumeration — not CDC
// present-but-silent. Reads the persona from the NVS mirror rather than cfg
// (see usb_persona_nvs_save()) because load_config() hasn't run yet this early.
static void usb_persona_begin()
{
  Preferences p;
  p.begin("usbcfg", true);
  uint8_t persona = p.getUChar("persona", USB_HID_SERIAL);
  p.end();

  // Recovery hatch: hold BOOT through power-up to force Serial-only for this
  // boot only (the saved persona on disk is untouched), so a HID-only choice
  // can never permanently lock out reflashing. See board_config.h for the
  // GPIO0 assumption this relies on.
  pinMode(BOARD_USB_BOOT_PIN, INPUT_PULLUP);
  bool recovery = (digitalRead(BOARD_USB_BOOT_PIN) == LOW);
  if (recovery) persona = USB_SERIAL_ONLY;

  bool want_serial = (persona != USB_HID_ONLY);
  bool want_hid    = (persona != USB_SERIAL_ONLY);

  if (want_serial) Serial.begin(115200);
  if (want_hid) {
    UsbJiggleMouse.begin();
    UsbMacroKeyboard.begin();   // composite: same port, same descriptor
    UsbJoyPad.begin();          // jiggler overlay's joystick mode
  }
  USB.begin();

  if (want_serial) {
    delay(500);   // give the serial monitor time to connect
    Serial.printf("[USB] persona=%u hid=%d serial=%d%s\n",
                  persona, want_hid, want_serial, recovery ? " (BOOT recovery)" : "");
  }
}
// BOOT short press (AMOLED) from anywhere in this modal: close all of it
// without committing anything — the same as backing out level by level.
static void usb_modal_close_all()
{
#if BOARD_HAS_QUICK_SETTINGS
  usb_from_qs = false;
#endif
  if (!usb_modal_cont) return;
  macro_countdown_cancel();       // children of usb_modal_cont: drop them first
  macro_play_ui_close();
  macro_list_cont = nullptr;
  usb_editor_cont = nullptr;
  se_usb_lbl = se_usb_desc = nullptr;
  for (int i = 0; i < 3; i++) se_usb_dot[i] = nullptr;
  lv_obj_delete(usb_modal_cont); usb_modal_cont = nullptr;
}
#endif // BOARD_HAS_USB_HID

// ══════════════════════════════════════════════════════════════════════════════
//  ANALOG CLOCK  (upper-right zone)
//
//  Drawn via LVGL v9 LV_EVENT_DRAW_MAIN callbacks — zero extra RAM, no canvas.
//  Layout: screen 320×172, clock centred at (160, 86), radius R=76 px.
//
//  Visual layers (back to front):
//    1. Pie sector  — triangle fan, one 6° slice per elapsed minute, blue gradient
//    2. Sector edge — thin arc from 12 o'clock to current minute
//    3. Clock ring  — white circle outline
//    4. 60 minute ticks (minor every 6°, medium every 30° between numbers)
//    5. 12 hour numbers drawn at R-22
//    6. Hour hand   — thick, 55% R
//    7. Minute hand — thin,  80% R
//    8. Centre dot  — filled blue circle
// ══════════════════════════════════════════════════════════════════════════════

// Clockwise-from-12 degrees → screen (x, y)
static void ac_pt(int cx, int cy, int r, float adeg,
                  lv_value_precise_t *ox, lv_value_precise_t *oy)
{
  float rad = adeg * 0.017453293f;
  *ox = (lv_value_precise_t)(cx + r * sinf(rad) + 0.5f);
  *oy = (lv_value_precise_t)(cy - r * cosf(rad) + 0.5f);
}

static void aclock_draw_cb(lv_event_t *e)
{
  lv_layer_t *layer = lv_event_get_layer(e);
  // Centre of the overlay itself (draw coordinates are absolute). Identical to
  // the old 160/86 on the LCD boards, where the overlay is the whole screen.
  lv_area_t ca;
  lv_obj_get_coords(lv_event_get_target_obj(e), &ca);
  const int cx = (ca.x1 + ca.x2 + 1) / 2, cy = (ca.y1 + ca.y2 + 1) / 2;
  const int R  = RUI(76, 212);

  time_t now_t = time(nullptr);
  struct tm tm; localtime_r(&now_t, &tm);
  int hr  = tm.tm_hour % 12;
  int mn  = tm.tm_min;
  int sec = tm.tm_sec;

  float min_angle = mn * 6.0f;                       // 0–354°
  float hr_angle  = hr * 30.0f + mn * 0.5f;          // fractional hour
  float sec_angle = sec * 6.0f;                       // thin seconds arc

  // ── 1. Pie sector — gradient: early slices dim, late slices bright ────────
  if (mn > 0) {
    lv_draw_triangle_dsc_t tri;
    lv_draw_triangle_dsc_init(&tri);
    tri.p[0].x = (lv_value_precise_t)cx;
    tri.p[0].y = (lv_value_precise_t)cy;
    for (int i = 0; i < mn; i++) {
      // Gradient: opacity ramps from 30 → 160 across the sweep
      lv_opa_t opa = (lv_opa_t)(30 + (i * 130) / (mn > 1 ? mn - 1 : 1));
      tri.color = lv_color_make(40, 100, 220);
      tri.opa   = opa;
      ac_pt(cx, cy, R - 6, i * 6.0f,       &tri.p[1].x, &tri.p[1].y);
      ac_pt(cx, cy, R - 6, (i + 1) * 6.0f, &tri.p[2].x, &tri.p[2].y);
      lv_draw_triangle(layer, &tri);
    }

    // ── 2. Sector edge — subtle arc from 12 to current minute ────────────
    lv_draw_arc_dsc_t edge;
    lv_draw_arc_dsc_init(&edge);
    edge.center.x   = (lv_value_precise_t)cx;
    edge.center.y   = (lv_value_precise_t)cy;
    edge.radius      = R - 6;
    edge.start_angle = 270;                            // LVGL 0° = 3 o'clock
    edge.end_angle   = (uint16_t)(270 + mn * 6) % 360;
    edge.width       = 2;
    edge.color       = lv_color_make(100, 180, 255);
    edge.opa         = LV_OPA_80;
    if (mn > 0) lv_draw_arc(layer, &edge);
  }

  {
    // ── Thin seconds arc — from 12 to current second (faint) ─────────────
    lv_draw_arc_dsc_t sarc;
    lv_draw_arc_dsc_init(&sarc);
    sarc.center.x   = (lv_value_precise_t)cx;
    sarc.center.y   = (lv_value_precise_t)cy;
    sarc.radius      = R - 3;
    sarc.start_angle = 270;
    sarc.end_angle   = (uint16_t)(270 + (int)sec_angle) % 360;
    sarc.width       = 1;
    sarc.color       = lv_color_make(150, 210, 255);
    sarc.opa         = LV_OPA_40;
    if (sec > 0) lv_draw_arc(layer, &sarc);
  }

  // ── 3. Clock ring ─────────────────────────────────────────────────────────
  lv_draw_arc_dsc_t ring;
  lv_draw_arc_dsc_init(&ring);
  ring.center.x   = (lv_value_precise_t)cx;
  ring.center.y   = (lv_value_precise_t)cy;
  ring.radius      = R;
  ring.start_angle = 0;
  ring.end_angle   = 360;
  ring.width       = 2;
  ring.color       = lv_color_make(100, 160, 255);
  ring.opa         = LV_OPA_COVER;
  lv_draw_arc(layer, &ring);

  // ── 4. 60 minute ticks ────────────────────────────────────────────────────
  lv_draw_line_dsc_t tick;
  lv_draw_line_dsc_init(&tick);
  tick.opa = LV_OPA_COVER;
  for (int i = 0; i < 60; i++) {
    float a    = i * 6.0f;
    bool  is5  = (i % 5 == 0);   // on an hour mark
    tick.width = is5 ? 2 : 1;
    int   inner = is5 ? R - RUI(14, 26) : R - RUI(7, 13);
    tick.color  = is5 ? lv_color_make(180, 210, 255)
                      : lv_color_make(80, 120, 180);
    ac_pt(cx, cy, R - 2, a, &tick.p1.x, &tick.p1.y);
    ac_pt(cx, cy, inner, a, &tick.p2.x, &tick.p2.y);
    lv_draw_line(layer, &tick);
  }

  // ── 5. Hour numbers ───────────────────────────────────────────────────────
  static const char *hn[12] = {
    "12","1","2","3","4","5","6","7","8","9","10","11"
  };
  const int R_NUM = R - RUI(24, 48);
  lv_draw_label_dsc_t ldsc;
  lv_draw_label_dsc_init(&ldsc);
  ldsc.font  = RUI(&lv_font_montserrat_14, &lv_font_montserrat_24);
  ldsc.color = lv_color_make(200, 230, 255);
  ldsc.opa   = LV_OPA_COVER;
  ldsc.align = LV_TEXT_ALIGN_CENTER;
  for (int i = 0; i < 12; i++) {
    float a  = i * 30.0f;
    int   nx = (int)(cx + R_NUM * sinf(a * 0.017453293f) + 0.5f);
    int   ny = (int)(cy - R_NUM * cosf(a * 0.017453293f) + 0.5f);
    lv_area_t la = {
      (lv_coord_t)(nx - RUI(14, 24)), (lv_coord_t)(ny - RUI(9, 14)),
      (lv_coord_t)(nx + RUI(14, 24)), (lv_coord_t)(ny + RUI(9, 14))
    };
    // LVGL v9: text is set in dsc.text, lv_draw_label takes 3 args
    ldsc.text = hn[i];
    lv_draw_label(layer, &ldsc, &la);
  }

  // ── 6. Hour hand (thick, 55% R) ───────────────────────────────────────────
  lv_draw_line_dsc_t hh;
  lv_draw_line_dsc_init(&hh);
  hh.width = RUI(5, 10); hh.color = lv_color_white(); hh.opa = LV_OPA_COVER;
  hh.round_start = 1; hh.round_end = 1;
  hh.p1.x = (lv_value_precise_t)cx;
  hh.p1.y = (lv_value_precise_t)cy;
  ac_pt(cx, cy, (int)(R * 0.55f), hr_angle, &hh.p2.x, &hh.p2.y);
  lv_draw_line(layer, &hh);

  // ── 7. Minute hand (thin, 80% R) ──────────────────────────────────────────
  lv_draw_line_dsc_t mh;
  lv_draw_line_dsc_init(&mh);
  mh.width = RUI(2, 4); mh.color = lv_color_white(); mh.opa = LV_OPA_COVER;
  mh.round_start = 1; mh.round_end = 1;
  mh.p1.x = (lv_value_precise_t)cx;
  mh.p1.y = (lv_value_precise_t)cy;
  ac_pt(cx, cy, (int)(R * 0.80f), min_angle, &mh.p2.x, &mh.p2.y);
  lv_draw_line(layer, &mh);

  // ── 8. Centre dot (filled blue circle) ───────────────────────────────────
  lv_draw_arc_dsc_t dot;
  lv_draw_arc_dsc_init(&dot);
  dot.center.x   = (lv_value_precise_t)cx;
  dot.center.y   = (lv_value_precise_t)cy;
  dot.radius      = RUI(5, 9);
  dot.start_angle = 0;
  dot.end_angle   = 360;
  dot.width       = RUI(5, 9);
  dot.color       = lv_color_make(60, 140, 255);
  dot.opa         = LV_OPA_COVER;
  lv_draw_arc(layer, &dot);
}

// Redraw whenever the wall-clock second changes. The timer used to fire every
// 60 s counted from when the clock was opened, not from the minute boundary:
// opened at hh:mm:20, it redrew at hh:(mm+1):20, so the first minute change
// showed up to 59 s late (the hand sat on the old minute), the seconds arc
// stayed frozen at whatever second the last redraw happened to land on, and
// how wrong it looked depended on when it was opened — hence "sometimes fine
// on the 2nd minute, fine again after reopening". Polling at 250 ms and
// redrawing once per new second keeps the minute hand on time to within a
// quarter second and makes the seconds arc actually sweep.
static time_t aclock_last_t = 0;
static void aclock_refresh_cb(lv_timer_t * /*t*/)
{
  if (!overlay_cont) return;
  const time_t now_t = time(nullptr);
  if (now_t == aclock_last_t) return;
  aclock_last_t = now_t;
  lv_obj_invalidate(overlay_cont);
}

#if BOARD_HAS_USB_HID
// Long-press on the open analog clock opens the USB-mode carousel. Tears the
// overlay down itself (mirrors show_math_challenge()'s bypass of
// overlay_close_event_cb) rather than stacking a second full-screen modal
// on top of a live DRAW_MAIN callback.
static void aclock_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  lv_indev_wait_release(lv_indev_active());
  if (aclock_timer) { lv_timer_delete(aclock_timer); aclock_timer = nullptr; }
  if (overlay_cont) { lv_obj_delete(overlay_cont); overlay_cont = nullptr; }
  show_usb_carousel();
}
#endif

static void show_analog_clock()
{
  if (overlay_cont) return;
  overlay_cont = make_overlay(lv_color_make(4, 8, 24));  // deep navy
  lv_obj_add_event_cb(overlay_cont, aclock_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
#if BOARD_POCKET_TOUCH
  // Pocket-safe: taps do nothing here; a hold (or BOOT) goes back to the home
  // clock. USB Options moved to the BOOT long-press menu.
  lv_obj_remove_event_cb(overlay_cont, overlay_close_event_cb);
  lv_obj_add_event_cb(overlay_cont, overlay_close_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
#elif BOARD_HAS_USB_HID
  lv_obj_add_event_cb(overlay_cont, aclock_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
#endif
  // Checked 4x a second, redrawn once per new second (see aclock_refresh_cb)
  aclock_last_t = time(nullptr);
  aclock_timer  = lv_timer_create(aclock_refresh_cb, 250, nullptr);
  Serial.println("[CLOCK] Analog clock opened");
}

#if BOARD_HAS_QUICK_SETTINGS
static void home_face_toggle();
// AMOLED: the upper-right hold switches the home face (digital <-> analog)
// and remembers it, instead of opening the analog clock as a separate screen.
static void zone_ur_cb(lv_event_t *e)
{ if (lv_event_get_code(e) == HOME_ZONE_EVENT && !home_zone_swiped()) { home_zone_hold_done(); home_face_toggle(); } }
#else
static void zone_ur_cb(lv_event_t *e)
{ if (lv_event_get_code(e) == HOME_ZONE_EVENT && !home_zone_swiped()) { home_zone_hold_done(); show_analog_clock(); } }
#endif

static void zone_ll_cb(lv_event_t *e)
{ if (lv_event_get_code(e) == HOME_ZONE_EVENT && !home_zone_swiped()) { home_zone_hold_done(); show_status_screen(); } }

static void zone_lr_cb(lv_event_t *e)
{ if (lv_event_get_code(e) == HOME_ZONE_EVENT && !home_zone_swiped()) { home_zone_hold_done(); show_battery_screen(); } }

#if BOARD_HAS_DISPLAY_BUTTON
#if BOARD_HAS_QUICK_SETTINGS
static void qs_close();
#endif
// ══════════════════════════════════════════════════════════════════════════════
//  HOME BUTTON (AMOLED: BOOT short press)
// ══════════════════════════════════════════════════════════════════════════════
// Back to the home clock from wherever the user is, using each screen's own
// exit path so its timers, game state and buzzer are torn down the way they
// are when the user backs out by hand. Nothing is saved on the way: an open
// editor is abandoned, exactly as if the user had never entered it (only its
// "hold to save" commits). A ringing alarm is acknowledged, as a tap would.
static void go_home()
{
#if BOARD_HAS_QUICK_SETTINGS
  qs_close();
#endif
  if (apps_cont) apps_close();                       // every game's *_stop()
  if (math_fail_tmr) { lv_timer_delete(math_fail_tmr); math_fail_tmr = nullptr; }
  if (math_cont)     { lv_obj_delete(math_cont);       math_cont = nullptr; }
  if (modal_cont)    modal_close();                  // settings carousel/editors
#if BOARD_HAS_USB_HID
  usb_modal_close_all();                             // USB carousel / macroPad
#endif
  if (overlay_cont) {                                // GIF, status, battery, clock...
    swipe_consumed_tap = false;
    lv_obj_send_event(overlay_cont, LV_EVENT_CLICKED, nullptr);   // its own tap-to-close
  }
#if BOARD_HAS_QUICK_SETTINGS
  if (home_face_shown != cfg.clock_face) home_face_apply(cfg.clock_face);   // after a shortcut's peek
#endif
  Serial.println("[UI] Home (BOOT button)");
}
#endif

#if BOARD_HAS_QUICK_SETTINGS
// ══════════════════════════════════════════════════════════════════════════════
//  QUICK SETTINGS (AMOLED: BOOT long press)
// ══════════════════════════════════════════════════════════════════════════════
//  The device's settings menu on the AMOLED: a vertical list on the round
//  panel that scrolls and snaps each row to the centre. It holds what the home
//  clock's touch menus used to (pocket-safe touch, BOARD_POCKET_TOUCH):
//  CLOCK / TIMER / ALARM / WiFi from the settings carousel, USB Options from
//  the analog clock's long-press — plus Volume and Metronome. Table-driven:
//  add a row to qs_items[] and an open function.
//
//  Exits: BOOT short press = home from anywhere; long-press = one level back
//  (screen -> menu -> home), and the menu reopens on the row you came from.
//  Volume is a full-screen dial, applied live while turning and written to
//  config.ini ([audio] volume) once, when the finger lifts.
// ══════════════════════════════════════════════════════════════════════════════
static lv_obj_t   *qs_cont       = nullptr;   // the menu or the dial, full panel
static lv_obj_t   *qs_vol_lbl    = nullptr;   // "65%"
static lv_obj_t   *qs_vol_icon   = nullptr;   // speaker symbol, changes with level
static lv_obj_t   *qs_vol_cap    = nullptr;   // "Volume" / "Muted - tap the speaker"
static void qs_volume_show(int v);
static lv_timer_t *qs_beep_timer = nullptr;
static int         qs_vol_saved  = -1;        // value at the last config write

static int         qs_last_idx   = 0;         // row the menu reopens centred on

static void qs_volume_open();
static void qs_metronome_open();
static void qs_flashlight_open();
static void qs_shortcuts_open();
static void qs_stopwatch_open();
static void sw_ui_close();
static void sw_pwr_click(int64_t t_us);
static bool qs_sw_on = false;
static void sc_run(uint8_t act, bool dark);
static int  sc_level = 0;          // Shortcuts menu: 1 = slot list, 2 = action picker
static void qs_flashlight_start(bool from_dark);
static void qs_flashlight_stop();
static bool qs_fl_on       = false;
static bool qs_fl_from_dark = false;
#if BOARD_HAS_MICROPHONE
static void qs_tuner_open();
static void qs_tuner_stop();
static bool qs_tuner_on = false;
#endif
static void qs_clock_open();
static void qs_face_open();
static void qs_comp_open();
static bool qs_comp_on = false;   // Complications list open (hold -> menu)
static void qs_timer_open();
static void qs_alarm_open();
static void qs_wifi_open();
#if BOARD_HAS_USB_HID
static void qs_usb_open();
#endif

struct QsItem { const char *icon; const char *name; void (*open)(); };
static const QsItem qs_items[] = {
  { LV_SYMBOL_HOME,       "Clock",       qs_clock_open },
  { LV_SYMBOL_REFRESH,    "Clock Face",  qs_face_open },
  { LV_SYMBOL_LIST,       "Complications", qs_comp_open },
  { LV_SYMBOL_STOP,       "Timer",       qs_timer_open },
  { LV_SYMBOL_PLAY,       "Stopwatch",   qs_stopwatch_open },
  { LV_SYMBOL_BELL,       "Alarm",       qs_alarm_open },
  { LV_SYMBOL_WIFI,       "WiFi",        qs_wifi_open },
#if BOARD_HAS_USB_HID
  { LV_SYMBOL_USB,        "USB Options", qs_usb_open },
#endif
  { LV_SYMBOL_VOLUME_MAX, "Volume",      qs_volume_open },
  { LV_SYMBOL_LOOP,       "Metronome",   qs_metronome_open },
#if BOARD_HAS_MICROPHONE
  { LV_SYMBOL_AUDIO,      "Guitar Tuner", qs_tuner_open },
#endif
  { LV_SYMBOL_KEYBOARD,   "Shortcuts",   qs_shortcuts_open },
  { LV_SYMBOL_CHARGE,     "Flashlight",  qs_flashlight_open },
};
static const int QS_ITEM_COUNT = sizeof(qs_items) / sizeof(qs_items[0]);

static void qs_close()
{
  qs_flashlight_stop();
  sw_ui_close();
  sc_level = 0;
  qs_comp_on = false;
#if BOARD_HAS_MICROPHONE
  qs_tuner_stop();
#endif
  if (qs_beep_timer) { lv_timer_delete(qs_beep_timer); qs_beep_timer = nullptr; BOARD_BUZZER_WRITE(0); }
  if (qs_cont) { lv_obj_delete(qs_cont); qs_cont = nullptr; }
  qs_vol_lbl = qs_vol_icon = qs_vol_cap = nullptr;
}

// Screen changes run from lv_async_call(): the handlers below fire on an object
// inside qs_cont, and deleting qs_cont (which every screen change does) while
// LVGL is still dispatching that object's event would leave it walking freed
// memory.
static void qs_async_back(void * /*unused*/)
{
  if (qs_fl_on && qs_fl_from_dark) {   // flashlight from a triple-click:
    qs_close();                        // back to the dark screen it came from
    BOARD_DISPLAY_OFF();
    return;
  }
  if (sc_level == 2) { qs_shortcuts_open(); return; }   // action picker -> slot list
  bool sub = qs_vol_lbl != nullptr || qs_fl_on || sc_level == 1 || qs_sw_on || qs_comp_on;  // a screen under the menu: back to it
#if BOARD_HAS_MICROPHONE
  sub = sub || qs_tuner_on;
#endif
  if (sub) qs_menu_open();          // dial / tuner / flashlight -> menu
  else     qs_close();              // menu -> home
}

static void qs_async_open(void *idx)
{
  const int i = (int)(intptr_t)idx;
  if (i >= 0 && i < QS_ITEM_COUNT) { qs_last_idx = i; qs_items[i].open(); }
}

static void qs_back_longpress_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
  if (touch_was_swipe()) return;          // e.g. a slow swipe in the flashlight
  lv_indev_wait_release(lv_indev_active());
  lv_async_call(qs_async_back, nullptr);
}

// Fresh full-panel black screen on the real screen, above the home clock.
static lv_obj_t *qs_new_screen()
{
  qs_close();
  qs_cont = lv_obj_create(lv_screen_active());
  lv_obj_set_size(qs_cont, DISP_H_RES, DISP_V_RES);
  lv_obj_set_pos(qs_cont, 0, 0);
  lv_obj_set_style_bg_color(qs_cont, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(qs_cont, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(qs_cont, 0, 0);
  lv_obj_set_style_pad_all(qs_cont, 0, 0);
  lv_obj_set_style_radius(qs_cont, 0, 0);
  lv_obj_set_style_text_font(qs_cont, &lv_font_montserrat_24, 0);
  lv_obj_set_style_text_color(qs_cont, lv_color_white(), 0);
  lv_obj_set_scrollable(qs_cont, false);
  lv_obj_add_event_cb(qs_cont, qs_back_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
  return qs_cont;
}

static void qs_hint(lv_obj_t *parent, const char *text)
{
  lv_obj_t *h = lv_label_create(parent);
  lv_label_set_text(h, text);
  lv_obj_set_style_text_font(h, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(h, lv_color_make(100, 100, 120), 0);
  lv_obj_align(h, LV_ALIGN_BOTTOM_MID, 0, -40);
}

// ── Menu ─────────────────────────────────────────────────────────────────────
static void qs_item_cb(lv_event_t *e)
{
  if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
  if (touch_was_swipe()) return;          // a sideways swipe on a row
  lv_async_call(qs_async_open, lv_event_get_user_data(e));
}

// ── Round list look ──────────────────────────────────────────────────────────
// Shared by the Settings menu and the Shortcuts lists, on every scroll step:
//  - each row is as wide as the circle allows at its height (up to its full
//    width at the centre), so rows near the top and bottom shrink to follow
//    the glass instead of being cut off by it;
//  - rows fade with distance from the centre, so the one in focus stands out
//    and the ones passing under the title are dim.
// Only width, bg_opa and text_opa change: no transforms, so no extra layers.
static void qs_list_fx(lv_obj_t *lst)
{
  const int R = DISP_V_RES / 2, CY = DISP_V_RES / 2;
  const uint32_t n = lv_obj_get_child_count(lst);
  for (uint32_t i = 0; i < n; i++) {
    lv_obj_t *row = lv_obj_get_child(lst, i);
    const int full_w = (int)(intptr_t)lv_obj_get_user_data(row);
    if (full_w <= 0) continue;
    lv_area_t a;
    lv_obj_get_coords(row, &a);
    const int h  = lv_area_get_height(&a);
    const int d  = abs((a.y1 + a.y2) / 2 - CY);
    const int far = d + h / 2;                       // the row's edge furthest from the centre
    int w = full_w;
    if (far < R) {
      const int chord = 2 * (int)sqrtf((float)(R * R - far * far));
      if (chord - 36 < w) w = chord - 36;            // keep a margin to the rim
    } else w = 0;
    if (w < 110) w = 110;
    if (lv_obj_get_width(row) != w) lv_obj_set_width(row, w);
    int t = d * 255 / (R - 20);                      // 0 at the centre .. 255 near the rim
    if (t > 255) t = 255;
    const lv_opa_t opa = (lv_opa_t)(255 - t * 6 / 10);
    if (lv_obj_get_style_bg_opa(row, LV_PART_MAIN) != opa) {
      lv_obj_set_style_bg_opa(row, opa, 0);
      lv_obj_set_style_text_opa(row, opa, 0);
    }

    // Focus: the row at the centre (the one a tap or the snap lands on) grows
    // a little, gets a light rim and a soft blue glow. f = 255 at the centre,
    // fading to 0 one row away, so the effect slides smoothly from row to row
    // while scrolling. transform_width/height only enlarge the drawn shape
    // (no layout change, no layer), so the neighbours do not move.
    int f = 255 - d * 255 / (h + 4);
    if (f < 0) f = 0;
    const int gw = 12 * f / 255, gh = 5 * f / 255;
    if (lv_obj_get_style_transform_width(row, LV_PART_MAIN) != gw) {
      lv_obj_set_style_transform_width(row, gw, 0);
      lv_obj_set_style_transform_height(row, gh, 0);
      lv_obj_set_style_border_opa(row, (lv_opa_t)f, 0);
      lv_obj_set_style_shadow_opa(row, (lv_opa_t)(f * 3 / 5), 0);
    }
  }
}

// One-time focus styling of a round-list row (values for qs_list_fx())
static void qs_row_focus_style(lv_obj_t *row)
{
  lv_obj_set_style_border_width(row, 2, 0);
  lv_obj_set_style_border_color(row, lv_color_make(150, 185, 255), 0);
  lv_obj_set_style_border_opa(row, LV_OPA_TRANSP, 0);
  lv_obj_set_style_shadow_width(row, 30, 0);
  lv_obj_set_style_shadow_spread(row, 2, 0);
  lv_obj_set_style_shadow_color(row, lv_color_make(70, 120, 255), 0);
  lv_obj_set_style_shadow_opa(row, LV_OPA_TRANSP, 0);
}

static void qs_list_scroll_cb(lv_event_t *e)
{
  qs_list_fx((lv_obj_t *)lv_event_get_target(e));
}

// Title above a round list: on a black pill, so rows sliding under it do not
// show through the text
static void qs_list_title(lv_obj_t *scr, const char *txt)
{
  lv_obj_t *title = lv_label_create(scr);
  lv_label_set_text(title, txt);
  lv_obj_set_style_text_color(title, lv_color_make(180, 180, 220), 0);
  lv_obj_set_style_bg_color(title, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(title, LV_OPA_COVER, 0);
  lv_obj_set_style_pad_hor(title, 16, 0);
  lv_obj_set_style_pad_ver(title, 8, 0);
  lv_obj_set_style_radius(title, 20, 0);
  lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 30);
}

static void qs_menu_open()
{
  lv_obj_t *scr = qs_new_screen();

  // Seven rows do not fit the circle at a finger-friendly size, so they sit in
  // a vertical list that scrolls and snaps the nearest row to the centre —
  // where the circle is widest. The padding lets the first and the last row
  // reach the centre too.
  const int ROW_W = 300, ROW_H = 60, GAP = 14;
  lv_obj_t *lst = lv_obj_create(scr);
  lv_obj_set_size(lst, DISP_H_RES, DISP_V_RES);
  lv_obj_set_pos(lst, 0, 0);
  lv_obj_set_style_bg_opa(lst, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(lst, 0, 0);
  lv_obj_set_style_radius(lst, 0, 0);
  lv_obj_set_style_pad_hor(lst, 0, 0);
  lv_obj_set_style_pad_ver(lst, DISP_V_RES / 2 - ROW_H / 2, 0);
  lv_obj_set_style_pad_row(lst, GAP, 0);
  lv_obj_set_flex_flow(lst, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(lst, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_scroll_dir(lst, LV_DIR_VER);
  lv_obj_set_scroll_snap_y(lst, LV_SCROLL_SNAP_CENTER);
  lv_obj_set_scrollbar_mode(lst, LV_SCROLLBAR_MODE_OFF);
  lv_obj_add_event_cb(lst, qs_back_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
  lv_obj_add_event_cb(lst, qs_list_scroll_cb, LV_EVENT_SCROLL, nullptr);

  for (int i = 0; i < QS_ITEM_COUNT; i++) {
    lv_obj_t *row = lv_obj_create(lst);
    lv_obj_set_size(row, ROW_W, ROW_H);
    lv_obj_set_user_data(row, (void *)(intptr_t)ROW_W);   // full width, for qs_list_fx()
    lv_obj_set_style_bg_color(row, lv_color_make(30, 38, 72), 0);
    lv_obj_set_style_bg_color(row, lv_color_make(60, 80, 140), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(row, ROW_H / 2, 0);
    qs_row_focus_style(row);
    lv_obj_set_scrollable(row, false);
    lv_obj_add_event_cb(row, qs_item_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
    lv_obj_add_event_cb(row, qs_back_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);

    lv_obj_t *lbl = lv_label_create(row);
    // WiFi shows its current mode on the row, as the old carousel did
    if (qs_items[i].open == qs_wifi_open)
      lv_label_set_text_fmt(lbl, "%s   WiFi: %s", qs_items[i].icon, wifi_cfg_mode_label());
    else if (qs_items[i].open == qs_face_open)     // the current face, like WiFi's mode
      lv_label_set_text_fmt(lbl, "%s   Face: %s", qs_items[i].icon,
                            cfg.clock_face ? "Analog" : "Digital");
    else
      lv_label_set_text_fmt(lbl, "%s   %s", qs_items[i].icon, qs_items[i].name);
    // Explicit: the row is a plain lv_obj, and the default theme gives its
    // children the theme's (dark-grey) text colour rather than qs_cont's
    // white, which made the row read as disabled.
    lv_obj_set_style_text_font(lbl, &lv_font_montserrat_24, 0);
    lv_obj_set_style_text_color(lbl, lv_color_white(), 0);
    lv_obj_center(lbl);
  }

  // Reopen centred on the row last used (top of the list from BOOT)
  if (qs_last_idx < 0 || qs_last_idx >= QS_ITEM_COUNT) qs_last_idx = 0;
  lv_obj_update_layout(lst);
  lv_obj_scroll_to_y(lst, qs_last_idx * (ROW_H + GAP), LV_ANIM_OFF);
  lv_obj_update_layout(lst);
  qs_list_fx(lst);

  // The title floats above the list in the circle's narrow top. (No hint
  // line: at the bottom it overlapped the rows, and "hold = back, BOOT =
  // home" is the same everywhere on this board.)
  qs_list_title(scr, LV_SYMBOL_SETTINGS "  Settings");
}

// BOOT long press: the menu from its first row
static void qs_menu_open_top()
{
  qs_last_idx = 0;
  qs_menu_open();
}

// ── CLOCK / TIMER / ALARM / WiFi ────────────────────────────────────────────
// The editors of the settings carousel, opened directly. They are built on
// the carousel's modal (the carousel itself stays hidden beneath them), save
// on a hold exactly as before, and the hold then returns here (modal_from_qs).
static void qs_open_carousel_item(int idx)
{
  qs_close();
  if (modal_cont) modal_close();
  show_carousel();
  if (!modal_cont) return;          // an overlay was open — go_home() closed it already
  carousel_idx = idx;
  carousel_build();
  modal_from_qs = true;
  carousel_open_item();
}
static void qs_clock_open() { qs_open_carousel_item(0); }
static void qs_timer_open() { qs_open_carousel_item(1); }
static void qs_alarm_open() { qs_open_carousel_item(2); }
static void qs_wifi_open()  { qs_open_carousel_item(3); }

#if BOARD_HAS_USB_HID
// ── USB Options ─────────────────────────────────────────────────────────────
// The USB carousel (USB mode, macroPad) that used to open from a hold on the
// analog clock. A hold on it comes back here.
static void qs_usb_open()
{
  qs_close();
  show_usb_carousel();
  usb_from_qs = (usb_modal_cont != nullptr);
}
#endif

// ── Metronome ────────────────────────────────────────────────────────────────
// Straight into the Metronome app (the same screen as Apps -> Metronome, no
// math gate: there is nothing in it to protect). Hold to exit comes back to
// this menu; BOOT still goes home.
static void qs_metronome_open()
{
  qs_close();
  if (apps_cont) apps_close();
  show_apps();
  apps_idx     = 3;          // Metronome
  apps_from_qs = true;
  app_screen_start();
}

#if BOARD_HAS_MICROPHONE
// ── Guitar tuner ─────────────────────────────────────────────────────────────
// The board's two microphones (ES7210) feed a YIN pitch detector running in
// its own task (board_amoled_drivers.h); this screen only shows the result:
//
//                ─  ╭──── cents arc ────╮  +       -50 .. +50 cents, filled
//                       from the centre; green within 5, amber within 15
//                          A  2                    nearest note (chromatic)
//                        +3 cents
//                        110.4 Hz
//                   E  A  D  G  B  E               nearest standard string lit
//
// Chromatic, A4 = 440 Hz. The mics and the detector run only while this
// screen is open; hold (or BOOT) to leave.
static lv_obj_t   *qs_tn_arc   = nullptr;
static lv_obj_t   *qs_tn_note  = nullptr;
static lv_obj_t   *qs_tn_oct   = nullptr;
static lv_obj_t   *qs_tn_cents = nullptr;
static lv_obj_t   *qs_tn_hz    = nullptr;
static lv_obj_t   *qs_tn_str[6] = {};
static lv_timer_t *qs_tn_timer = nullptr;
static uint32_t    qs_tn_seq   = 0;
static uint32_t    qs_tn_last_ms = 0;        // last clear pitch
static float       qs_tn_hist[3] = {};       // median-of-3 against octave slips
static int         qs_tn_hn    = 0;
static float       qs_tn_cf    = 0.0f;       // smoothed cents
static int         qs_tn_noteN = -1000;      // smoothed note's MIDI number

static void qs_tuner_stop()
{
  if (qs_tn_timer) { lv_timer_delete(qs_tn_timer); qs_tn_timer = nullptr; }
  if (qs_tuner_on) BOARD_MIC_STOP();
  qs_tuner_on = false;
  qs_tn_arc = qs_tn_note = qs_tn_oct = qs_tn_cents = qs_tn_hz = nullptr;
  for (int i = 0; i < 6; i++) qs_tn_str[i] = nullptr;
}

static void qs_tuner_idle(bool dim_only)
{
  if (!qs_tn_note) return;
  if (dim_only) {                               // keep the last note, faded
    lv_obj_set_style_text_color(qs_tn_note, lv_color_make(70, 70, 90), 0);
    lv_obj_set_style_text_color(qs_tn_oct,  lv_color_make(70, 70, 90), 0);
    lv_obj_set_style_arc_color(qs_tn_arc, lv_color_make(60, 60, 80), LV_PART_INDICATOR);
    return;
  }
  lv_label_set_text(qs_tn_note, "--");
  lv_obj_set_style_text_color(qs_tn_note, lv_color_make(70, 70, 90), 0);
  lv_label_set_text(qs_tn_oct, "");
  lv_label_set_text(qs_tn_cents, "play a string");
  lv_obj_set_style_text_color(qs_tn_cents, lv_color_make(120, 120, 140), 0);
  lv_label_set_text(qs_tn_hz, "");
  lv_arc_set_value(qs_tn_arc, 0);
  for (int i = 0; i < 6; i++)
    lv_obj_set_style_text_color(qs_tn_str[i], lv_color_make(70, 70, 90), 0);
  qs_tn_noteN = -1000; qs_tn_hn = 0;
}

static void qs_tuner_tick(lv_timer_t * /*t*/)
{
  if (!qs_tn_note) return;
  // Display switched off with PWR: nobody is looking, so stop the mics and
  // the pitch detector rather than run them in a pocket. Waking shows home.
  if (BOARD_DISPLAY_IS_OFF()) { qs_close(); return; }
  const uint32_t now = millis();
  const uint32_t seq = BOARD_TUNER_SEQ();
  if (seq == qs_tn_seq) {
    if (qs_tn_noteN > -1000 && now - qs_tn_last_ms > 2500) qs_tuner_idle(false);
    return;
  }
  qs_tn_seq = seq;
  const float hz = BOARD_TUNER_HZ();
  if (hz <= 0.0f) {
    if (qs_tn_noteN > -1000) {
      if (now - qs_tn_last_ms > 2500)      qs_tuner_idle(false);
      else if (now - qs_tn_last_ms > 400)  qs_tuner_idle(true);
    }
    return;
  }
  qs_tn_last_ms = now;

  // median of the last three estimates rejects single octave/harmonic slips
  qs_tn_hist[qs_tn_hn % 3] = hz; qs_tn_hn++;
  float f = hz;
  if (qs_tn_hn >= 3) {
    const float a = qs_tn_hist[0], b = qs_tn_hist[1], c = qs_tn_hist[2];
    f = fmaxf(fminf(a, b), fminf(fmaxf(a, b), c));
  }
  const float midi = 69.0f + 12.0f * log2f(f / 440.0f);
  const int   n    = (int)lroundf(midi);
  const float c    = (midi - n) * 100.0f;
  if (n != qs_tn_noteN) { qs_tn_noteN = n; qs_tn_cf = c; }
  else                  qs_tn_cf += 0.35f * (c - qs_tn_cf);   // steady the needle
  const int ci = (int)lroundf(qs_tn_cf);

  static const char *NAMES[12] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
  const int pc = ((n % 12) + 12) % 12;
  const lv_color_t col =
    (abs(ci) <= 5)  ? lv_color_make(60, 220, 90)  :
    (abs(ci) <= 15) ? lv_color_make(240, 190, 60) : lv_color_make(240, 80, 70);
  lv_label_set_text(qs_tn_note, NAMES[pc]);
  lv_obj_set_style_text_color(qs_tn_note, col, 0);
  lv_label_set_text_fmt(qs_tn_oct, "%d", n / 12 - 1);
  lv_obj_set_style_text_color(qs_tn_oct, lv_color_make(150, 150, 170), 0);
  if (abs(ci) <= 2) lv_label_set_text(qs_tn_cents, "in tune");
  else              lv_label_set_text_fmt(qs_tn_cents, "%+d cents", ci);
  lv_obj_set_style_text_color(qs_tn_cents, col, 0);
  lv_label_set_text_fmt(qs_tn_hz, "%.1f Hz", (double)f);
  lv_arc_set_value(qs_tn_arc, ci < -50 ? -50 : ci > 50 ? 50 : ci);
  lv_obj_set_style_arc_color(qs_tn_arc, col, LV_PART_INDICATOR);

  // nearest string of standard tuning (E2 A2 D3 G3 B3 E4)
  static const int STR[6] = {40, 45, 50, 55, 59, 64};
  int best = 0;
  for (int i = 1; i < 6; i++) if (fabsf(midi - STR[i]) < fabsf(midi - STR[best])) best = i;
  for (int i = 0; i < 6; i++)
    lv_obj_set_style_text_color(qs_tn_str[i],
      i == best ? (n == STR[i] ? col : lv_color_white()) : lv_color_make(70, 70, 90), 0);
}

static void qs_tuner_open()
{
  lv_obj_t *scr = qs_new_screen();
  qs_tuner_on = BOARD_MIC_START();
  if (!qs_tuner_on) {
    lv_obj_t *err = lv_label_create(scr);
    lv_label_set_text(err, LV_SYMBOL_WARNING "  Microphone not available");
    lv_obj_set_style_text_color(err, lv_color_make(240, 120, 80), 0);
    lv_obj_center(err);
    qs_tuner_on = true;          // so a hold still goes back to the menu
    qs_hint(scr, "hold = back");
    // nothing to stop: BOARD_MIC_STOP() is a no-op when the mics never started
    return;
  }

  qs_tn_arc = lv_arc_create(scr);
  lv_obj_set_size(qs_tn_arc, 420, 420);
  lv_obj_center(qs_tn_arc);
  lv_obj_set_clickable(qs_tn_arc, false);       // display only: a hold anywhere goes back
  lv_arc_set_mode(qs_tn_arc, LV_ARC_MODE_SYMMETRICAL);
  lv_arc_set_bg_angles(qs_tn_arc, 210, 330);    // the top third of the circle
  lv_arc_set_range(qs_tn_arc, -50, 50);
  lv_arc_set_value(qs_tn_arc, 0);
  lv_obj_set_style_arc_width(qs_tn_arc, 18, LV_PART_MAIN);
  lv_obj_set_style_arc_color(qs_tn_arc, lv_color_make(30, 34, 50), LV_PART_MAIN);
  lv_obj_set_style_arc_width(qs_tn_arc, 18, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(qs_tn_arc, lv_color_make(60, 220, 90), LV_PART_INDICATOR);
  lv_obj_set_style_bg_opa(qs_tn_arc, LV_OPA_TRANSP, LV_PART_KNOB);
  lv_obj_set_style_pad_all(qs_tn_arc, 0, LV_PART_KNOB);

  // centre mark and the flat / sharp ends of the scale
  lv_obj_t *mark = lv_obj_create(scr);
  lv_obj_set_size(mark, 4, 30);
  lv_obj_align(mark, LV_ALIGN_TOP_MID, 0, 14);
  lv_obj_set_style_bg_color(mark, lv_color_white(), 0);
  lv_obj_set_style_border_width(mark, 0, 0);
  lv_obj_set_style_radius(mark, 2, 0);
  lv_obj_set_clickable(mark, false);
  lv_obj_t *lo = lv_label_create(scr);
  lv_label_set_text(lo, "-");
  lv_obj_set_style_text_font(lo, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_color(lo, lv_color_make(120, 120, 140), 0);
  lv_obj_align(lo, LV_ALIGN_CENTER, -150, -78);
  lv_obj_t *hi = lv_label_create(scr);
  lv_label_set_text(hi, "+");
  lv_obj_set_style_text_font(hi, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_color(hi, lv_color_make(120, 120, 140), 0);
  lv_obj_align(hi, LV_ALIGN_CENTER, 150, -78);

  // note name, drawn at 2x (montserrat 48 is the largest font with letters)
  qs_tn_note = lv_label_create(scr);
  lv_obj_set_style_text_font(qs_tn_note, &lv_font_montserrat_48, 0);
  lv_obj_set_style_transform_scale(qs_tn_note, 512, 0);
  lv_obj_set_width(qs_tn_note, 90);
  lv_obj_set_style_text_align(qs_tn_note, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_style_transform_pivot_x(qs_tn_note, 45, 0);
  lv_obj_set_style_transform_pivot_y(qs_tn_note, 28, 0);
  lv_obj_align(qs_tn_note, LV_ALIGN_CENTER, 0, -30);

  qs_tn_oct = lv_label_create(scr);
  lv_obj_set_style_text_font(qs_tn_oct, &montserrat_32_ascii, 0);
  lv_obj_align(qs_tn_oct, LV_ALIGN_CENTER, 92, -6);

  qs_tn_cents = lv_label_create(scr);
  lv_obj_align(qs_tn_cents, LV_ALIGN_CENTER, 0, 62);
  qs_tn_hz = lv_label_create(scr);
  lv_obj_set_style_text_font(qs_tn_hz, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(qs_tn_hz, lv_color_make(120, 120, 140), 0);
  lv_obj_align(qs_tn_hz, LV_ALIGN_CENTER, 0, 96);

  static const char *SN[6] = {"E", "A", "D", "G", "B", "E"};
  for (int i = 0; i < 6; i++) {
    qs_tn_str[i] = lv_label_create(scr);
    lv_label_set_text(qs_tn_str[i], SN[i]);
    lv_obj_set_style_text_font(qs_tn_str[i], &montserrat_32_ascii, 0);
    lv_obj_align(qs_tn_str[i], LV_ALIGN_CENTER, -110 + i * 44, 140);
  }
  qs_hint(scr, "hold = back");

  qs_tn_seq = BOARD_TUNER_SEQ();
  qs_tuner_idle(false);
  qs_tn_timer = lv_timer_create(qs_tuner_tick, 40, nullptr);
}
#endif  // BOARD_HAS_MICROPHONE

// ── Flashlight ───────────────────────────────────────────────────────────────
// After the Apple Watch's: the whole round panel as a light, in three modes —
// steady white, flashing white, steady red — chosen by swiping left / right
// (page dots show for a moment after each change). The panel runs at full
// brightness when it points away from you and dims to 35 % when it faces up
// at you, as the watch's does when you turn your wrist back. Swipe down or
// hold to turn it off.
//
// Opened from this menu (last row), or with a PWR triple-click (screen on or
// off). From a dark screen, turning it off goes straight back to dark. A PWR
// click while it is lit turns it off with the display, as the watch's side
// button does. The user's brightness is restored on the way out.
enum { FL_WHITE = 0, FL_FLASH, FL_RED, FL_MODES };
static int         qs_fl_mode    = FL_WHITE;     // remembered for next time
static lv_obj_t   *qs_fl_scr     = nullptr;
static lv_obj_t   *qs_fl_dots[FL_MODES] = {};
static lv_timer_t *qs_fl_timer   = nullptr;      // 50 ms: flash, tilt, dots
static uint32_t    qs_fl_t0      = 0;            // flash phase origin
static uint32_t    qs_fl_dots_ms = 0;            // dots visible until
static bool        qs_fl_dim     = false;        // facing the user
static int         qs_fl_pwm     = 255;          // current panel level
#define FL_DIM_PWM      90                       // ~35 %
#define FL_FLASH_PERIOD 500                      // ms, 120 ms on
#define FL_FLASH_ON     120

static int qs_fl_applied = -1;                    // panel level last sent

static lv_color_t qs_fl_colour(uint32_t /*now*/)
{
  switch (qs_fl_mode) {
    case FL_RED:   return lv_color_make(255, 0, 0);
    default:       return lv_color_white();   // flashing stays white: it blinks the panel, see qs_fl_tick()
  }
}

static void qs_fl_show_dots()
{
  qs_fl_dots_ms = millis() + 1500;
  for (int i = 0; i < FL_MODES; i++) {
    if (!qs_fl_dots[i]) continue;
    lv_obj_set_hidden(qs_fl_dots[i], false);
    lv_obj_set_style_bg_color(qs_fl_dots[i],
      i == qs_fl_mode ? lv_color_make(40, 40, 40) : lv_color_make(150, 150, 150), 0);
  }
}

static void qs_fl_tick(lv_timer_t * /*t*/)
{
  if (!qs_fl_scr) return;
  // PWR click turned the display off: the light is off too. Close it, so the
  // next wake shows the home clock and the user's brightness is back.
  if (BOARD_DISPLAY_IS_OFF()) { qs_close(); return; }
  const uint32_t now = millis();
  const lv_color_t c = qs_fl_colour(now);
  if (!lv_color_eq(lv_obj_get_style_bg_color(qs_fl_scr, LV_PART_MAIN), c))
    lv_obj_set_style_bg_color(qs_fl_scr, c, 0);
  if (qs_fl_dots_ms && (int32_t)(now - qs_fl_dots_ms) >= 0) {
    qs_fl_dots_ms = 0;
    for (int i = 0; i < FL_MODES; i++) if (qs_fl_dots[i]) lv_obj_set_hidden(qs_fl_dots[i], true);
  }
  // Tilt: dim while the screen faces up at you, full when turned away. The
  // hysteresis keeps it from flickering around the threshold.
  if (imuReady) {
    imu.update();
    imu.getAccel(&accelData); BOARD_IMU_REMAP(accelData);
    const float z = accelData.accelZ;
    if (!qs_fl_dim && z > 0.75f)      qs_fl_dim = true;
    else if (qs_fl_dim && z < 0.55f)  qs_fl_dim = false;
  }
  const int target = qs_fl_dim ? FL_DIM_PWM : 255;
  if (qs_fl_pwm != target)                             // ease, ~0.3 s end to end
    qs_fl_pwm = (qs_fl_pwm < target) ? min(target, qs_fl_pwm + 40)
                                     : max(target, qs_fl_pwm - 40);
  // Flashing blinks the panel's brightness, not the picture. Redrawing the
  // whole 466x466 screen white / black went out in 40-line strips over QSPI,
  // so each flash wiped down the screen instead of blinking; one brightness
  // command switches the whole panel at once.
  const bool dark_phase = qs_fl_mode == FL_FLASH &&
                          ((now - qs_fl_t0) % FL_FLASH_PERIOD) >= FL_FLASH_ON;
  const int level = dark_phase ? 0 : qs_fl_pwm;
  if (level != qs_fl_applied) {
    BOARD_SET_BACKLIGHT((uint8_t)level);
    qs_fl_applied = level;
  }
}

static void qs_fl_gesture_cb(lv_event_t * /*e*/)
{
  const lv_dir_t dir = lv_indev_get_gesture_dir(lv_indev_active());
  if (dir == LV_DIR_LEFT)       qs_fl_mode = (qs_fl_mode + 1) % FL_MODES;
  else if (dir == LV_DIR_RIGHT) qs_fl_mode = (qs_fl_mode + FL_MODES - 1) % FL_MODES;
  else if (dir == LV_DIR_BOTTOM) {                 // swipe down: off
    lv_indev_wait_release(lv_indev_active());
    lv_async_call(qs_async_back, nullptr);
    return;
  } else return;
  qs_fl_t0 = millis();                             // a fresh flash cycle starts lit
  qs_fl_show_dots();
  qs_fl_tick(nullptr);
}

static void qs_flashlight_stop()
{
  if (!qs_fl_on) return;
  if (qs_fl_timer) { lv_timer_delete(qs_fl_timer); qs_fl_timer = nullptr; }
  qs_fl_scr = nullptr;
  for (int i = 0; i < FL_MODES; i++) qs_fl_dots[i] = nullptr;
  qs_fl_on = false;
  brightness_override = false;
  set_brightness(brightnessPercent);               // the user's level back
}

static void qs_flashlight_start(bool from_dark)
{
  lv_obj_t *scr = qs_new_screen();
  qs_fl_on        = true;
  qs_fl_from_dark = from_dark;
  qs_fl_scr       = scr;
  qs_fl_t0        = millis();
  qs_fl_dim       = false;
  qs_fl_pwm       = 255;
  brightness_override = true;                      // the 19:00 dimming must not dim the light
  BOARD_SET_BACKLIGHT(255);
  qs_fl_applied   = 255;
  // GESTURE_BUBBLE off, or LVGL hands the swipe to the screen beneath and
  // this callback never sees it (same as the jiggler's overlay)
  lv_obj_set_gesture_bubble(scr, false);
  lv_obj_add_event_cb(scr, qs_fl_gesture_cb, LV_EVENT_GESTURE, nullptr);

  // page dots for the three modes, low on the panel
  for (int i = 0; i < FL_MODES; i++) {
    lv_obj_t *d = lv_obj_create(scr);
    lv_obj_set_size(d, 14, 14);
    lv_obj_align(d, LV_ALIGN_BOTTOM_MID, (i - 1) * 26, -40);
    lv_obj_set_style_radius(d, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(d, 0, 0);
    lv_obj_set_clickable(d, false);
    qs_fl_dots[i] = d;
  }
  qs_fl_show_dots();
  qs_fl_tick(nullptr);
  qs_fl_timer = lv_timer_create(qs_fl_tick, 50, nullptr);
}

static void qs_flashlight_open() { qs_flashlight_start(false); }

// ── Shortcuts ────────────────────────────────────────────────────────────────
// Button shortcuts: PWR double / triple click, separately for a dark and a lit
// display; BOOT double / triple click (display on); and a PWR click while BOOT
// is held. Each slot runs one of SC_LABELS[]; config.ini [shortcuts] stores
// them by SC_KEYS[] and this menu edits them. Unassigned PWR multi-clicks act
// as a single click; unassigned BOOT clicks go home, and BOOT only waits for a
// second click while one of its slots is in use.
//
// Quiet actions (timer, alarm, sounds, WiFi) leave the display as it is and
// answer with a tone: rising = on / started, falling = off / stopped, low =
// nothing to do. Glances light a dark display for a few seconds and put it
// back to dark unless you touch it meanwhile.
struct ScSlot { const char *key; const char *label; uint8_t *val; };
static const ScSlot SC_SLOTS[] = {
  { "pwr2_dark", "PWR x2  (screen off)", &cfg.sc_pwr2_dark },
  { "pwr3_dark", "PWR x3  (screen off)", &cfg.sc_pwr3_dark },
  { "pwr2_on",   "PWR x2  (screen on)",  &cfg.sc_pwr2_on   },
  { "pwr3_on",   "PWR x3  (screen on)",  &cfg.sc_pwr3_on   },
  { "boot2",     "BOOT x2",              &cfg.sc_boot2     },
  { "boot3",     "BOOT x3",              &cfg.sc_boot3     },
  { "boot_pwr",  "hold BOOT + PWR",      &cfg.sc_combo     },
};
static const int SC_SLOT_COUNT = sizeof(SC_SLOTS) / sizeof(SC_SLOTS[0]);
static int sc_slot_sel = 0;                  // slot being edited

// Feedback, independent of the "sounds" setting (it is how a dark-screen
// shortcut says what it did): 0 = on, 1 = off, 2 = nothing to do
//
// The speaker amp is off after 2 s of silence, and from cold it swallowed
// these 150 ms two-note chirps (they played only on a quick repeat, with the
// amp still up). So when it is off, it is woken first and the chirp starts
// once it has settled; the 1.47" boards' buzzer is always ready.
#define SC_AMP_SETTLE_MS  250
static void sc_feedback(int kind)
{
  static const Note ON[]  = { {880, 60}, {1320, 90} };
  static const Note OFF[] = { {1320, 60}, {880, 90} };
  static const Note NO[]  = { {330, 160} };
  tune_stop();
  tune_notes = kind == 0 ? ON : kind == 1 ? OFF : NO;
  tune_total = kind == 2 ? 1 : 2;
  tune_step  = 0;
  uint32_t delay_ms = 1;
  if (!BOARD_SPEAKER_READY()) {
    BOARD_SPEAKER_WARM(SC_AMP_SETTLE_MS + 600);   // through the chirp; the usual 2 s tail follows
    delay_ms = SC_AMP_SETTLE_MS;
  }
  tune_timer = lv_timer_create(tune_tick_cb, delay_ms, nullptr);
  lv_timer_set_repeat_count(tune_timer, -1);
}

// Status toast: a small round badge at 12 o'clock with one symbol (mute /
// sound on, USB plugged in / unplugged), shown for ~1.5 s on top of whatever
// screen is open, then faded out. It lives on lv_layer_top(), so screen
// changes do not disturb it; a second toast replaces the first badge.
// With the display off (AMOLED) the panel lights up for the badge alone, on
// black, and goes dark again; a touch or a PWR click meanwhile keeps it on
// (showing the screen that was open), and so does an alarm starting to ring.
static lv_obj_t   *toast_obj      = nullptr;
static lv_obj_t   *toast_cover    = nullptr;     // the black backdrop of a dark toast
static lv_timer_t *toast_dark_tm  = nullptr;
static uint32_t    toast_dark_t0  = 0;
#define TOAST_DARK_MS 1700
static void toast_dark_end(bool keep_on)
{
  if (toast_dark_tm) { lv_timer_delete(toast_dark_tm); toast_dark_tm = nullptr; }
  if (toast_cover) { lv_obj_delete(toast_cover); toast_cover = nullptr; }
  BOARD_DARK_TOAST_SET(false);
  if (!keep_on && !BOARD_DISPLAY_IS_OFF()) BOARD_DISPLAY_OFF();
}
static void toast_dark_cb(lv_timer_t *)
{
  const uint32_t el = millis() - toast_dark_t0;
  if (BOARD_DISPLAY_IS_OFF())  { toast_dark_end(true); return; }     // turned off meanwhile
  if (!BOARD_DARK_TOAST())     { toast_dark_end(true); return; }     // PWR click: stay on
  if (alarm_cont || buzzer_active) { toast_dark_end(true); return; }  // something ringing: stay on
  if (lv_display_get_inactive_time(nullptr) + 60 < el) { toast_dark_end(true); return; }    // touched: stay on
  if (el >= TOAST_DARK_MS) toast_dark_end(false);                     // back to dark
}
static void status_toast(const char *sym, lv_color_t fg, lv_color_t bg, lv_color_t ring)
{
  const bool dark = BOARD_DISPLAY_IS_OFF() || toast_cover;
  if (dark && !toast_cover) {
    toast_cover = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(toast_cover);
    lv_obj_set_size(toast_cover, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(toast_cover, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(toast_cover, LV_OPA_COVER, 0);
    lv_obj_set_clickable(toast_cover, false);
  }
  if (toast_obj) lv_obj_delete(toast_obj);                 // also drops its anims
  lv_obj_t *b = lv_obj_create(lv_layer_top());             // created last: above the cover
  toast_obj = b;
  lv_obj_add_event_cb(b, [](lv_event_t *) { toast_obj = nullptr; }, LV_EVENT_DELETE, nullptr);
  lv_obj_set_clickable(b, false);           // never steals a touch
  lv_obj_set_scrollable(b, false);
  const int D = RUI(48, 84);
  lv_obj_set_size(b, D, D);
  lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
  lv_obj_set_style_pad_all(b, 0, 0);
  lv_obj_set_style_bg_color(b, bg, 0);
  lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0);
  lv_obj_set_style_border_width(b, 2, 0);
  lv_obj_set_style_border_color(b, ring, 0);
  lv_obj_align(b, LV_ALIGN_TOP_MID, 0, RUI(4, 18));
  lv_obj_t *ic = lv_label_create(b);
  lv_label_set_text(ic, sym);
  lv_obj_set_style_text_font(ic, RUI(&lv_font_montserrat_24, &lv_font_montserrat_48), 0);
  lv_obj_set_style_text_color(ic, fg, 0);
  lv_obj_center(ic);
  lv_obj_fade_out(b, 300, 1300);
  lv_obj_delete_delayed(b, 1650);
  if (dark) {
    BOARD_DARK_TOAST_SET(true);
    if (BOARD_DISPLAY_IS_OFF()) BOARD_DISPLAY_WAKE();       // draws the cover and the badge, then lights
    toast_dark_t0 = millis();
    lv_display_trigger_activity(nullptr);                   // touches count from now
    if (toast_dark_tm) lv_timer_delete(toast_dark_tm);
    toast_dark_tm = lv_timer_create(toast_dark_cb, 100, nullptr);
  }
}
// Mute toast: the speaker symbol, red and crossed out = muted, white = sound on
static void mute_toast(bool muted)
{
  status_toast(muted ? LV_SYMBOL_MUTE : LV_SYMBOL_VOLUME_MAX,
               muted ? lv_color_make(255, 70, 70) : lv_color_white(),
               muted ? lv_color_make(60, 8, 8) : lv_color_make(20, 28, 56),
               muted ? lv_color_make(255, 70, 70) : lv_color_make(120, 170, 255));
}
// USB toast: a green bolt when the cable goes in, the battery (with its level)
// when it comes out. Boards that can't sense the charger never show it.
static void charge_toast(bool plugged)
{
  if (plugged) status_toast(LV_SYMBOL_CHARGE, lv_color_make(90, 220, 110),
                            lv_color_make(10, 44, 18), lv_color_make(90, 220, 110));
  else {
    const int pct = battery_voltage_to_percent(BOARD_BATTERY_MV() / 1000.0f);
    status_toast(battery_icon(pct), lv_color_white(), lv_color_make(20, 28, 56), lv_color_make(150, 150, 170));
  }
}
// Every second: USB cable in or out -> the USB toast (the first look only remembers)
static void charge_watch_cb(lv_timer_t *)
{
  static int prev = -1;
  const int now = BOARD_CHARGE_STATE() != 0;
  if (prev >= 0 && now != prev) {
    Serial.printf("[USB] cable %s\n", now ? "plugged in" : "unplugged");
    charge_toast(now);
  }
  prev = now;
}

// Glance: back to dark after `ms` unless the screen was touched meanwhile
static lv_timer_t *sc_glance_timer = nullptr;
static void sc_glance_arm(uint32_t ms)
{
  if (sc_glance_timer) lv_timer_delete(sc_glance_timer);
  sc_glance_timer = lv_timer_create([](lv_timer_t *t) {
    const uint32_t ms = (uint32_t)(uintptr_t)lv_timer_get_user_data(t);
    sc_glance_timer = nullptr;
    lv_timer_delete(t);
    if (BOARD_DISPLAY_IS_OFF()) return;
    if (lv_display_get_inactive_time(nullptr) + 200 < ms) return;   // touched: stays on
    go_home();
    BOARD_DISPLAY_OFF();
  }, ms, (void *)(uintptr_t)ms);
}

static void sc_wake_home()
{
  if (sc_glance_timer) { lv_timer_delete(sc_glance_timer); sc_glance_timer = nullptr; }
  go_home();               // first, so the wake draws the home clock, not the screen left open
  BOARD_DISPLAY_WAKE();
}

// Open one app straight from the button: no math gate, hold-to-exit goes home
static void sc_open_app(int idx)
{
  sc_wake_home();
  show_apps();
  if (!apps_cont) return;
  apps_idx     = idx;
  apps_from_sc = true;
  app_screen_start();
}

static void sc_run(uint8_t act, bool dark)
{
  Serial.printf("[SHORTCUT] %s (%s)\n", SC_KEYS[act < SC_COUNT ? act : 0], dark ? "dark" : "lit");
  switch (act) {
    case SC_GLANCE:
      if (dark) { sc_wake_home(); sc_glance_arm(5000); } else go_home();
      break;
    case SC_ANALOG:                                // the analog face until home / glance end
      sc_wake_home(); home_face_apply(1);
      if (dark) sc_glance_arm(8000);
      break;
    case SC_BATTERY:
      sc_wake_home(); show_battery_screen();
      if (dark) sc_glance_arm(6000);
      break;
    case SC_TIMER:
      if (timer_running) { timer_stop(); sc_feedback(1); }
      else {
        timer_start_countdown();
        sc_feedback(timer_running ? 0 : 2);       // no duration set: nothing started
      }
      break;
    case SC_STOPWATCH: sc_wake_home(); qs_stopwatch_open(); break;
    case SC_ALARM:
      cfg.alarm_enabled = !cfg.alarm_enabled;
      save_config();
      update_home_bell();
      sc_feedback(cfg.alarm_enabled ? 0 : 1);
      break;
    case SC_MUTE:                                  // apps / game / menu sounds; alarms still ring
      cfg.menu_sounds = !cfg.menu_sounds;
      save_config();
      if (cfg.menu_sounds) sc_feedback(0);       // a tone only when sound comes back; muting is silent
      mute_toast(!cfg.menu_sounds);              // the badge shows either way
      if (qs_vol_lbl) qs_volume_show(cfg.audio_volume);   // volume screen open: update it
      break;
    case SC_WIFI: {
      static uint8_t prev = WCFG_WIFI;             // the mode to come back to
      if (cfg.wifi_mode != WCFG_OFF) { prev = cfg.wifi_mode; cfg.wifi_mode = WCFG_OFF; }
      else cfg.wifi_mode = prev;
      apply_wifi_state();
      save_config();
      sc_feedback(cfg.wifi_mode == WCFG_OFF ? 1 : 0);
      break;
    }
    case SC_SLEEP:                                 // the usual 5 s, cancellable popup
      sc_wake_home(); show_battery_screen();
      if (overlay_cont) show_shutdown_popup();
      break;
    case SC_FLASHLIGHT:
      if (qs_fl_on) {                              // lit already: the shortcut turns it off
        const bool back_dark = qs_fl_from_dark;
        go_home();
        if (back_dark) BOARD_DISPLAY_OFF();
      } else {
        sc_wake_home();
        qs_flashlight_start(dark);
      }
      break;
    case SC_METRONOME:
      sc_open_app(3);
      if (apps_cont && !metro_running) metro_start();   // ticking at the last BPM
      break;
    case SC_TUNER:
#if BOARD_HAS_MICROPHONE
      sc_wake_home(); qs_tuner_open();
#endif
      break;
    case SC_VOLUME: sc_wake_home(); qs_volume_open(); break;
    case SC_DICE:   sc_open_app(1); break;
    case SC_COIN:   sc_open_app(2); break;
    case SC_BINGO:  sc_open_app(7); break;
    case SC_SMILE:  sc_wake_home(); home_open_smile(); break;
    case SC_MACRO:
#if BOARD_HAS_USB_HID
      sc_wake_home();
      show_usb_carousel();
      if (!usb_modal_cont) break;
      open_macropad_list();
      if (cfg.sc_macro[0]) {                       // a named script: straight to its countdown
        for (int i = 0; i < scripts_n; i++) {
          if (strcmp(scripts_list[i].name, cfg.sc_macro) != 0) continue;
          macro_idx = i;
          macro_list_build();
          if (cfg.usb_persona == USB_SERIAL_ONLY) { macro_show_no_hid(); break; }
          strncpy(macro_play_name, scripts_list[i].name, SCRIPT_NAME_MAX - 1);
          macro_play_name[SCRIPT_NAME_MAX - 1] = '\0';
          macro_show_countdown();
          break;
        }
      }
#endif
      break;
    default: break;
  }
}

// ── Shortcuts menu: slots, then an action picker ────────────────────────────
// Both are the scrolling, centre-snapping list of the Settings menu. Rows show
// a small grey heading over a white value.
static lv_obj_t *sc_list(lv_obj_t *scr, int rows, int row_h)
{
  lv_obj_t *lst = lv_obj_create(scr);
  lv_obj_set_size(lst, DISP_H_RES, DISP_V_RES);
  lv_obj_set_pos(lst, 0, 0);
  lv_obj_set_style_bg_opa(lst, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(lst, 0, 0);
  lv_obj_set_style_radius(lst, 0, 0);
  lv_obj_set_style_pad_hor(lst, 0, 0);
  lv_obj_set_style_pad_ver(lst, DISP_V_RES / 2 - row_h / 2, 0);
  lv_obj_set_style_pad_row(lst, 12, 0);
  lv_obj_set_flex_flow(lst, LV_FLEX_FLOW_COLUMN);
  lv_obj_set_flex_align(lst, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_scroll_dir(lst, LV_DIR_VER);
  lv_obj_set_scroll_snap_y(lst, LV_SCROLL_SNAP_CENTER);
  lv_obj_set_scrollbar_mode(lst, LV_SCROLLBAR_MODE_OFF);
  lv_obj_add_event_cb(lst, qs_back_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
  lv_obj_add_event_cb(lst, qs_list_scroll_cb, LV_EVENT_SCROLL, nullptr);
  (void)rows;
  return lst;
}

static lv_obj_t *sc_row(lv_obj_t *lst, int w, int h, const char *head, const char *val,
                        bool hl, lv_event_cb_t cb, int idx)
{
  lv_obj_t *row = lv_obj_create(lst);
  lv_obj_set_size(row, w, h);
  lv_obj_set_user_data(row, (void *)(intptr_t)w);        // full width, for qs_list_fx()
  lv_obj_set_style_bg_color(row, hl ? lv_color_make(20, 90, 50) : lv_color_make(30, 38, 72), 0);
  lv_obj_set_style_bg_color(row, lv_color_make(60, 80, 140), LV_STATE_PRESSED);
  lv_obj_set_style_bg_opa(row, LV_OPA_COVER, 0);
  lv_obj_set_style_radius(row, h / 2, 0);
  qs_row_focus_style(row);
  lv_obj_set_style_pad_all(row, 0, 0);
  lv_obj_set_scrollable(row, false);
  lv_obj_add_event_cb(row, cb, LV_EVENT_CLICKED, (void *)(intptr_t)idx);
  lv_obj_add_event_cb(row, qs_back_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
  if (head) {
    lv_obj_t *t = lv_label_create(row);
    lv_label_set_text(t, head);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(t, lv_color_make(150, 160, 200), 0);
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 8);
  }
  lv_obj_t *v = lv_label_create(row);
  lv_label_set_text(v, val);
  lv_obj_set_style_text_font(v, &lv_font_montserrat_24, 0);
  lv_obj_set_style_text_color(v, lv_color_white(), 0);
  if (head) lv_obj_align(v, LV_ALIGN_BOTTOM_MID, 0, -8); else lv_obj_center(v);
  return row;
}

static void sc_pick_cb(lv_event_t *e);
static void sc_picker_open();

static void sc_slot_cb(lv_event_t *e)
{
  if (touch_was_swipe()) return;
  sc_slot_sel = (int)(intptr_t)lv_event_get_user_data(e);
  lv_async_call([](void *) { sc_picker_open(); }, nullptr);
}

static void qs_shortcuts_open()
{
  lv_obj_t *scr = qs_new_screen();
  sc_level = 1;
  const int W = 330, H = 76;
  lv_obj_t *lst = sc_list(scr, SC_SLOT_COUNT, H);
  for (int i = 0; i < SC_SLOT_COUNT; i++)
    sc_row(lst, W, H, SC_SLOTS[i].label, SC_LABELS[*SC_SLOTS[i].val], false, sc_slot_cb, i);
  lv_obj_update_layout(lst);
  lv_obj_scroll_to_y(lst, sc_slot_sel * (H + 12), LV_ANIM_OFF);
  lv_obj_update_layout(lst);
  qs_list_fx(lst);
  qs_list_title(scr, LV_SYMBOL_KEYBOARD "  Shortcuts");
}

static void sc_picker_open()
{
  lv_obj_t *scr = qs_new_screen();
  sc_level = 2;
  const int W = 300, H = 56;
  const uint8_t cur = *SC_SLOTS[sc_slot_sel].val;
  lv_obj_t *lst = sc_list(scr, SC_COUNT, H);
  for (int i = 0; i < SC_COUNT; i++)
    sc_row(lst, W, H, nullptr, SC_LABELS[i], i == cur, sc_pick_cb, i);
  lv_obj_update_layout(lst);
  lv_obj_scroll_to_y(lst, cur * (H + 12), LV_ANIM_OFF);
  lv_obj_update_layout(lst);
  qs_list_fx(lst);
  qs_list_title(scr, SC_SLOTS[sc_slot_sel].label);
}

static void sc_pick_cb(lv_event_t *e)
{
  if (touch_was_swipe()) return;
  const int a = (int)(intptr_t)lv_event_get_user_data(e);
  if (a < 0 || a >= SC_COUNT) return;
  *SC_SLOTS[sc_slot_sel].val = (uint8_t)a;
  BOARD_BOOT_MULTI_ENABLE(cfg.sc_boot2 != SC_NONE || cfg.sc_boot3 != SC_NONE);
  save_config();
  Serial.printf("[SHORTCUT] %s = %s\n", SC_SLOTS[sc_slot_sel].key, SC_KEYS[a]);
  lv_async_call([](void *) { qs_shortcuts_open(); }, nullptr);
}

// ── Stopwatch ────────────────────────────────────────────────────────────────
//
//                    ▶  Stopwatch
//         ╭──── seconds sweep (one turn a minute) ────╮
//                    01:23 .45
//              ( Lap )        ( Start )               Lap while running,
//               Lap 3   0:12.40                       Reset while stopped
//               Lap 2   0:11.95
//          PWR = start / stop     hold = back
//
// While this screen is open PWR belongs to it: each click starts or stops the
// watch at once (no 0.4 s multi-click wait — the click is timestamped in the
// driver when it is seen), and the display cannot be switched off. Leave the
// screen (hold, or BOOT) and PWR is the display button again. The watch keeps
// running in the background and is still going when you come back; it does
// not survive a reboot or a power-off.
#define SW_LAPS_MAX 99
static bool       sw_running  = false;
static int64_t    sw_start_us = 0;            // when the current run began
static int64_t    sw_accum_us = 0;            // earlier runs, summed
static uint32_t   sw_laps[SW_LAPS_MAX];       // lap durations, ms
static int        sw_lap_n    = 0;
static int64_t    sw_lap_mark = 0;            // elapsed at the last lap, us
static lv_obj_t  *sw_main = nullptr, *sw_cs = nullptr, *sw_arc = nullptr;
static lv_obj_t  *sw_go_lbl = nullptr, *sw_go_btn = nullptr, *sw_lap_lbl = nullptr;
static lv_obj_t  *sw_laps_lbl = nullptr;
static lv_timer_t *sw_timer = nullptr;

static int64_t sw_elapsed_us(int64_t now)
{
  return sw_accum_us + (sw_running ? now - sw_start_us : 0);
}

static void sw_refresh_buttons()
{
  if (!sw_go_lbl) return;
  lv_label_set_text(sw_go_lbl, sw_running ? "Stop" : "Start");
  lv_obj_set_style_bg_color(sw_go_btn,
    sw_running ? lv_color_make(150, 40, 40) : lv_color_make(20, 110, 50), 0);
  lv_label_set_text(sw_lap_lbl, (sw_running || sw_elapsed_us(esp_timer_get_time()) == 0) ? "Lap" : "Reset");
}

static void sw_refresh_laps()
{
  if (!sw_laps_lbl) return;
  char buf[96]; int n = 0; buf[0] = '\0';
  for (int i = sw_lap_n - 1; i >= 0 && i >= sw_lap_n - 3; i--) {
    const uint32_t ms = sw_laps[i];
    n += snprintf(buf + n, sizeof(buf) - n, "%sLap %d   %u:%02u.%02u",
                  n ? "\n" : "", i + 1, (unsigned)(ms / 60000),
                  (unsigned)(ms / 1000 % 60), (unsigned)(ms / 10 % 100));
  }
  lv_label_set_text(sw_laps_lbl, buf);
}

static void sw_tick(lv_timer_t * /*t*/)
{
  if (!sw_main) return;
  const int64_t e = sw_elapsed_us(esp_timer_get_time());
  const uint32_t ms = (uint32_t)(e / 1000);
  const uint32_t h = ms / 3600000, m = ms / 60000 % 60, sec = ms / 1000 % 60;
  if (h) lv_label_set_text_fmt(sw_main, "%u:%02u:%02u", (unsigned)h, (unsigned)m, (unsigned)sec);
  else   lv_label_set_text_fmt(sw_main, "%02u:%02u", (unsigned)m, (unsigned)sec);
  lv_label_set_text_fmt(sw_cs, ".%02u", (unsigned)(ms / 10 % 100));
  lv_obj_align_to(sw_cs, sw_main, LV_ALIGN_OUT_RIGHT_BOTTOM, 4, -8);
  lv_arc_set_value(sw_arc, (int)(ms % 60000 / 100));    // 0..599, a turn a minute
}

static void sw_start_stop(int64_t t_us)
{
  if (sw_running) { sw_accum_us += t_us - sw_start_us; sw_running = false; sc_feedback(1); }
  else            { sw_start_us = t_us;                sw_running = true;  sc_feedback(0); }
  sw_refresh_buttons();
  sw_tick(nullptr);
}

static void sw_lap_reset()
{
  const int64_t now = esp_timer_get_time();
  if (sw_running) {
    const int64_t e = sw_elapsed_us(now);
    if (sw_lap_n < SW_LAPS_MAX) sw_laps[sw_lap_n++] = (uint32_t)((e - sw_lap_mark) / 1000);
    sw_lap_mark = e;
  } else {
    sw_accum_us = 0; sw_lap_n = 0; sw_lap_mark = 0;
  }
  sw_refresh_laps();
  sw_refresh_buttons();
  sw_tick(nullptr);
}

static void sw_pwr_click(int64_t t_us)
{
  if (!qs_sw_on) return;          // only claimed while the screen is open
  sw_start_stop(t_us);
}

static void sw_ui_close()
{
  if (!qs_sw_on) return;
  if (sw_timer) { lv_timer_delete(sw_timer); sw_timer = nullptr; }
  BOARD_PWR_CAPTURE(false);
  qs_sw_on = false;
  sw_main = sw_cs = sw_arc = sw_go_lbl = sw_go_btn = sw_lap_lbl = sw_laps_lbl = nullptr;
}

static lv_obj_t *sw_button(lv_obj_t *scr, int x, const char *txt, lv_event_cb_t cb, lv_obj_t **lbl)
{
  lv_obj_t *b = lv_obj_create(scr);
  lv_obj_set_size(b, 124, 56);
  lv_obj_align(b, LV_ALIGN_CENTER, x, 46);
  lv_obj_set_style_radius(b, 28, 0);
  lv_obj_set_style_border_width(b, 0, 0);
  lv_obj_set_style_bg_color(b, lv_color_make(40, 44, 60), 0);
  lv_obj_set_style_bg_color(b, lv_color_make(70, 80, 120), LV_STATE_PRESSED);
  lv_obj_set_scrollable(b, false);
  lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, nullptr);
  lv_obj_add_event_cb(b, qs_back_longpress_cb, LV_EVENT_LONG_PRESSED, nullptr);
  *lbl = lv_label_create(b);
  lv_label_set_text(*lbl, txt);
  lv_obj_set_style_text_color(*lbl, lv_color_white(), 0);
  lv_obj_center(*lbl);
  return b;
}

static void qs_stopwatch_open()
{
  lv_obj_t *scr = qs_new_screen();
  qs_sw_on = true;
  BOARD_PWR_CAPTURE(true);

  sw_arc = lv_arc_create(scr);
  lv_obj_set_size(sw_arc, 440, 440);
  lv_obj_center(sw_arc);
  lv_obj_set_clickable(sw_arc, false);
  lv_arc_set_rotation(sw_arc, 270);              // 0 at the top
  lv_arc_set_bg_angles(sw_arc, 0, 360);
  lv_arc_set_range(sw_arc, 0, 599);
  lv_obj_set_style_arc_width(sw_arc, 10, LV_PART_MAIN);
  lv_obj_set_style_arc_color(sw_arc, lv_color_make(24, 30, 44), LV_PART_MAIN);
  lv_obj_set_style_arc_width(sw_arc, 10, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(sw_arc, lv_color_make(255, 170, 60), LV_PART_INDICATOR);
  lv_obj_set_style_bg_opa(sw_arc, LV_OPA_TRANSP, LV_PART_KNOB);

  lv_obj_t *title = lv_label_create(scr);
  lv_label_set_text(title, LV_SYMBOL_PLAY "  Stopwatch");
  lv_obj_set_style_text_color(title, lv_color_make(180, 180, 220), 0);
  lv_obj_align(title, LV_ALIGN_CENTER, 0, -140);

  sw_main = lv_label_create(scr);
  lv_obj_set_style_text_font(sw_main, &montserrat_64, 0);   // digits and ':'
  lv_obj_set_style_text_color(sw_main, lv_color_white(), 0);
  lv_obj_align(sw_main, LV_ALIGN_CENTER, -22, -50);
  sw_cs = lv_label_create(scr);
  lv_obj_set_style_text_font(sw_cs, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_color(sw_cs, lv_color_make(255, 170, 60), 0);

  lv_obj_t *lap_btn = sw_button(scr, -72, "Lap", [](lv_event_t *) { if (!touch_was_swipe()) sw_lap_reset(); }, &sw_lap_lbl);
  (void)lap_btn;
  sw_go_btn = sw_button(scr, 72, "Start",
                        [](lv_event_t *) { if (!touch_was_swipe()) sw_start_stop(esp_timer_get_time()); }, &sw_go_lbl);

  sw_laps_lbl = lv_label_create(scr);
  lv_obj_set_style_text_font(sw_laps_lbl, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(sw_laps_lbl, lv_color_make(160, 160, 180), 0);
  lv_obj_set_style_text_align(sw_laps_lbl, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_align(sw_laps_lbl, LV_ALIGN_TOP_MID, 0, 233 + 84);

  qs_hint(scr, "PWR = start / stop");

  sw_refresh_buttons();
  sw_refresh_laps();
  sw_tick(nullptr);
  sw_timer = lv_timer_create(sw_tick, 33, nullptr);
}

// ── Volume dial ──────────────────────────────────────────────────────────────
static void qs_beep_off_cb(lv_timer_t *t)
{
  lv_timer_delete(t); qs_beep_timer = nullptr;
  BOARD_BUZZER_WRITE(0);
  BOARD_BUZZER_FREQ(2000);   // the alarm's frequency, as menu_tone() leaves it
}

// A 40 ms tick at the new level so the dial can be set by ear. Non-blocking,
// and silent while an alarm/timer pattern owns the speaker.
static void qs_beep()
{
  if (buzzer_timer) return;
  if (qs_beep_timer) lv_timer_delete(qs_beep_timer);
  BOARD_BUZZER_FREQ(1200);
  BOARD_BUZZER_WRITE(128);
  qs_beep_timer = lv_timer_create(qs_beep_off_cb, 40, nullptr);
  lv_timer_set_repeat_count(qs_beep_timer, 1);
}


// Muted (the "sounds" setting off, e.g. by the mute shortcut): the speaker
// turns red and crossed out, the caption says so, and the level stays visible
// so it is clear what unmuting brings back. Tapping the speaker toggles mute.
static void qs_volume_show(int v)
{
  const bool muted = !cfg.menu_sounds;
  if (qs_vol_lbl) {
    lv_label_set_text_fmt(qs_vol_lbl, "%d%%", v);
    lv_obj_set_style_text_color(qs_vol_lbl, muted ? lv_color_make(130, 130, 140)
                                                  : lv_color_white(), 0);
  }
  if (qs_vol_icon) {
    lv_label_set_text(qs_vol_icon, (muted || v == 0) ? LV_SYMBOL_MUTE
                                   : v < 50 ? LV_SYMBOL_VOLUME_MID : LV_SYMBOL_VOLUME_MAX);
    lv_obj_set_style_text_color(qs_vol_icon, muted ? lv_color_make(255, 70, 70)
                                                   : lv_color_make(80, 180, 255), 0);
  }
  if (qs_vol_cap) {
    lv_label_set_text(qs_vol_cap, muted ? "Muted - tap the speaker" : "Volume");
    lv_obj_set_style_text_color(qs_vol_cap, muted ? lv_color_make(255, 90, 90)
                                                  : lv_color_make(160, 160, 180), 0);
  }
}

static void qs_vol_icon_cb(lv_event_t *e)
{
  if (touch_was_swipe()) return;
  cfg.menu_sounds = !cfg.menu_sounds;
  save_config();
  qs_volume_show(cfg.audio_volume);
  mute_toast(!cfg.menu_sounds);
  if (cfg.menu_sounds) qs_beep();
}

static void qs_dial_cb(lv_event_t *e)
{
  lv_obj_t *arc = lv_event_get_target_obj(e);
  const int v = lv_arc_get_value(arc);
  switch (lv_event_get_code(e)) {
    case LV_EVENT_VALUE_CHANGED: {
      cfg.audio_volume = v;
      BOARD_VOLUME_SET(v);
      qs_volume_show(v);
      static int last_tick = -1;              // one tick per 5 % step
      if (v / 5 != last_tick) { last_tick = v / 5; if (v && cfg.menu_sounds) qs_beep(); }
      break;
    }
    case LV_EVENT_RELEASED:
      if (cfg.audio_volume != qs_vol_saved) {   // one flash write per turn
        qs_vol_saved = cfg.audio_volume;
        save_config();
        Serial.printf("[QS] Volume -> %d%% (saved)\n", cfg.audio_volume);
      }
      break;
    default: break;
  }
}

static void qs_volume_open()
{
  lv_obj_t *scr = qs_new_screen();
  qs_vol_saved = cfg.audio_volume;

  // The dial: a 270-degree ring with the gap at the bottom, 0 at lower-left,
  // 100 at lower-right — clockwise is louder. Only the ring itself takes
  // touches, so a hold anywhere else (centre, labels, outer rim) reaches
  // qs_cont's long-press and goes back to the menu. That needs ADV_HITTEST:
  // lv_arc only answers LV_EVENT_HIT_TEST with its ring geometry when the
  // flag is set, and without it the whole 430x430 box — centre included —
  // belongs to the arc, which swallowed the long-press.
  lv_obj_t *arc = lv_arc_create(scr);
  lv_obj_set_adv_hittest(arc, true);
  lv_obj_set_size(arc, 430, 430);
  lv_obj_center(arc);
  lv_arc_set_bg_angles(arc, 135, 45);
  lv_arc_set_range(arc, 0, 100);
  lv_arc_set_value(arc, cfg.audio_volume);
  lv_obj_set_style_arc_width(arc, 30, LV_PART_MAIN);
  lv_obj_set_style_arc_color(arc, lv_color_make(36, 40, 64), LV_PART_MAIN);
  lv_obj_set_style_arc_width(arc, 30, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(arc, lv_color_make(80, 180, 255), LV_PART_INDICATOR);
  lv_obj_set_style_bg_color(arc, lv_color_white(), LV_PART_KNOB);
  lv_obj_set_style_pad_all(arc, 8, LV_PART_KNOB);
  lv_obj_add_event_cb(arc, qs_dial_cb, LV_EVENT_VALUE_CHANGED, nullptr);
  lv_obj_add_event_cb(arc, qs_dial_cb, LV_EVENT_RELEASED, nullptr);

  qs_vol_icon = lv_label_create(scr);
  lv_obj_set_style_text_font(qs_vol_icon, &lv_font_montserrat_48, 0);
  lv_obj_set_style_text_color(qs_vol_icon, lv_color_make(80, 180, 255), 0);
  lv_obj_align(qs_vol_icon, LV_ALIGN_CENTER, 0, -70);
  // Tappable (mute toggle) with a finger-sized hit area; a hold still
  // bubbles up to qs_cont and goes back.
  lv_obj_set_clickable(qs_vol_icon, true);
  lv_obj_set_event_bubble(qs_vol_icon, true);
  lv_obj_set_ext_click_area(qs_vol_icon, 24);
  lv_obj_add_event_cb(qs_vol_icon, qs_vol_icon_cb, LV_EVENT_CLICKED, nullptr);

  qs_vol_lbl = lv_label_create(scr);
  lv_obj_set_style_text_font(qs_vol_lbl, &lv_font_montserrat_48, 0);
  lv_obj_align(qs_vol_lbl, LV_ALIGN_CENTER, 0, 0);

  qs_vol_cap = lv_label_create(scr);
  lv_obj_align(qs_vol_cap, LV_ALIGN_CENTER, 0, 52);

  lv_obj_t *h = lv_label_create(scr);
  lv_label_set_text(h, "turn the ring  -  hold to go back");
  lv_obj_set_style_text_font(h, &lv_font_montserrat_16, 0);
  lv_obj_set_style_text_color(h, lv_color_make(100, 100, 120), 0);
  lv_obj_align(h, LV_ALIGN_CENTER, 0, 110);

  qs_volume_show(cfg.audio_volume);
}

// ══════════════════════════════════════════════════════════════════════════════
//  HOME CLOCK FACES (AMOLED)
// ══════════════════════════════════════════════════════════════════════════════
//  The home screen shows either the big digital time or the analog clock. Both
//  are the same home: the four hold corners, BOOT, the shortcuts, the bell and
//  the timer countdown work identically on either. The analog face is a plain
//  full-panel object drawn by aclock_draw_cb() (the analog clock's own
//  drawing, no canvas), sitting behind the labels and the invisible zones.
//
//  cfg.clock_face ([menu] clock_face = digital|analog) is the chosen face. It
//  is switched by a hold on the upper-right quarter or the "Clock Face" row of
//  the BOOT menu, and saved. The "analog clock" shortcut shows the analog face
//  without saving it; going home (BOOT, a glance ending) restores the choice.
//
//  The 1.47" boards are unchanged: there the analog clock stays a screen of
//  its own, whose hold opens the USB menu.
static lv_obj_t   *home_analog_obj   = nullptr;
static lv_timer_t *home_analog_timer = nullptr;
static time_t      home_analog_last  = 0;

// Something full-screen is open over the home clock: redrawing the face
// underneath would only make LVGL repaint that screen every second.
static bool home_covered()
{
  return overlay_cont || modal_cont || apps_cont || math_cont || qs_cont
#if BOARD_HAS_USB_HID
      || usb_modal_cont
#endif
      ;
}

// ── Complications ────────────────────────────────────────────────────────────
//  Top strip (one row, centred): battery %, the alarm bell (as before: shown
//  whenever an alarm is set) and a mute icon (only while muted). Bottom column:
//  the date, then the timer countdown while it runs. Each of date / battery /
//  mute is on per face ([menu] show_* = off|digital|analog|both, Settings ->
//  Complications). On the analog face they sit inside the dial on dark pills.
static lv_obj_t *home_strip     = nullptr;   // flex row: battery, bell, mute
static lv_obj_t *home_bottom    = nullptr;   // flex column: date, timer
static lv_obj_t *home_batt_lbl  = nullptr;
static lv_obj_t *home_mute_lbl  = nullptr;
static lv_obj_t *home_date_lbl  = nullptr;
static lv_obj_t *home_steps_lbl = nullptr;   // today's steps, under the date
static lv_obj_t *home_waldo_ico = nullptr;   // Waldo's need badge, in the strip
static int  waldo_need_now();                 // WALDO_NEED_*, 0 = content (Waldo section)
static void waldo_need_badge(lv_obj_t *holder, int need, int size);

static inline bool comp_on(uint8_t mask) { return mask & (home_face_shown ? 2 : 1); }

static void home_set_hidden(lv_obj_t *o, bool h)
{
  if (o && lv_obj_is_hidden(o) != h) lv_obj_set_hidden(o, h);
}

// Labels change only when their text does, so this is cheap to call often.
// force: re-read battery and date now (face or setting just changed).
static void home_comp_refresh(bool force)
{
  if (!home_strip) return;
  static uint32_t batt_ms = 0;
  static int last_pct = -1, last_yday = -1, last_chg = -1;

  const bool b_on = comp_on(cfg.show_battery);
  // Every 2 s: plugging in / out shows quickly (the PMIC reads are cheap)
  if (b_on && (force || last_pct < 0 || millis() - batt_ms > 2000)) {
    batt_ms = millis();
    const int pct = battery_read_percent();
    const int chg = BOARD_CHARGE_STATE();
    if (pct != last_pct || chg != last_chg || force) {
      last_pct = pct; last_chg = chg;
      lv_label_set_text_fmt(home_batt_lbl, "%s%s %d%%",
                            battery_charge_prefix(chg), battery_icon(pct), pct);
      lv_color_t c = pct < 20 ? lv_color_make(255, 90, 90) : lv_color_make(190, 200, 220);
      battery_charge_color(chg, &c);
      lv_obj_set_style_text_color(home_batt_lbl, c, 0);
    }
  }
  home_set_hidden(home_batt_lbl, !b_on);
  home_set_hidden(home_mute_lbl, !(comp_on(cfg.show_mute) && !cfg.menu_sounds));

  // Date: hidden until the clock holds a real time (cold boot before NTP)
  const time_t now = time(nullptr);
  const bool d_on = comp_on(cfg.show_date) && now > 1735689600UL;
  if (d_on) {
    struct tm tm; localtime_r(&now, &tm);
    if (tm.tm_yday != last_yday || force) {
      last_yday = tm.tm_yday;
      char buf[24];
      strftime(buf, sizeof(buf), "%a %d %b", &tm);   // "Mon 14 Dec"
      lv_label_set_text(home_date_lbl, buf);
    }
  }
  home_set_hidden(home_date_lbl, !d_on);

#if BOARD_HAS_PEDOMETER
  // Steps today, green once the goal is reached
  {
    static uint32_t last_steps = 0xFFFFFFFF; static uint32_t last_goal = 0;
    const bool s_on = comp_on(cfg.show_steps);
    if (s_on && (force || steps_today() != last_steps || cfg.step_goal != last_goal)) {
      last_steps = steps_today(); last_goal = cfg.step_goal;
      char a[16]; steps_fmt(a, sizeof(a), last_steps);
      lv_label_set_text_fmt(home_steps_lbl, "%s steps", a);
      lv_obj_set_style_text_color(home_steps_lbl, last_steps >= cfg.step_goal
                                  ? lv_color_make(90, 220, 130) : lv_color_make(170, 210, 185), 0);
    }
    home_set_hidden(home_steps_lbl, !s_on);
  }
  // Waldo's need, as a small badge in the strip
  {
    static int last_need = -1;
    const int need = comp_on(cfg.show_waldo) ? waldo_need_now() : 0;
    if (need != last_need || force) {
      last_need = need;
      if (need) waldo_need_badge(home_waldo_ico, need, 40);
    }
    home_set_hidden(home_waldo_ico, need == 0);
  }
#endif

  // The strip's pill is not drawn when nothing in it is showing
  const bool any = (home_waldo_ico && !lv_obj_is_hidden(home_waldo_ico))
                || !lv_obj_is_hidden(home_batt_lbl)
                || !lv_obj_is_hidden(home_mute_lbl)
                || (home_bell_lbl && !lv_obj_is_hidden(home_bell_lbl));
  home_set_hidden(home_strip, !any);
}

static void home_analog_tick(lv_timer_t *)
{
  if (!home_covered()) home_comp_refresh(false);   // also while dark: right on wake
  if (!home_analog_obj || home_face_shown != 1) return;
  if (BOARD_DISPLAY_IS_OFF() || home_covered()) return;   // wake / closing repaint anyway
  const time_t now_t = time(nullptr);
  if (now_t == home_analog_last) return;
  home_analog_last = now_t;
  lv_obj_invalidate(home_analog_obj);
}

static lv_obj_t *home_flex(lv_flex_flow_t flow)
{
  lv_obj_t *c = lv_obj_create(lv_screen_active());
  lv_obj_set_size(c, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(c, 0, 0);
  lv_obj_set_style_shadow_width(c, 0, 0);
  lv_obj_set_style_pad_all(c, 0, 0);
  lv_obj_set_scrollable(c, false);
  lv_obj_set_clickable(c, false);
  lv_obj_set_flex_flow(c, flow);
  lv_obj_set_flex_align(c, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  return c;
}

static lv_obj_t *home_comp_label(lv_obj_t *parent, lv_color_t c)
{
  lv_obj_t *l = lv_label_create(parent);
  lv_label_set_text(l, "");
  lv_obj_set_style_text_font(l, &lv_font_montserrat_24, 0);
  lv_obj_set_style_text_color(l, c, 0);
  return l;
}

static void home_face_create()
{
  if (home_analog_obj) return;
  home_analog_obj = lv_obj_create(lv_screen_active());
  lv_obj_set_size(home_analog_obj, DISP_H_RES, DISP_V_RES);
  lv_obj_set_pos(home_analog_obj, 0, 0);
  lv_obj_set_style_bg_opa(home_analog_obj, LV_OPA_TRANSP, 0);
  lv_obj_set_style_border_width(home_analog_obj, 0, 0);
  lv_obj_set_style_pad_all(home_analog_obj, 0, 0);
  lv_obj_set_style_radius(home_analog_obj, 0, 0);
  lv_obj_set_style_shadow_width(home_analog_obj, 0, 0);
  lv_obj_set_scrollable(home_analog_obj, false);
  lv_obj_set_clickable(home_analog_obj, false);          // the zones above take touches
  lv_obj_add_event_cb(home_analog_obj, aclock_draw_cb, LV_EVENT_DRAW_MAIN, nullptr);
  lv_obj_set_hidden(home_analog_obj, true);

  // Complications. The bell and the timer countdown move into the strip /
  // column, so the flex layout spaces them with the new items; their own
  // show / hide code is unchanged (hidden children take no room).
  home_strip = home_flex(LV_FLEX_FLOW_ROW);
  lv_obj_set_style_pad_column(home_strip, 16, 0);
  home_batt_lbl = home_comp_label(home_strip, lv_color_make(190, 200, 220));
  if (home_bell_lbl) {
    lv_obj_set_parent(home_bell_lbl, home_strip);
    lv_obj_move_to_index(home_bell_lbl, 1);
  }
  home_mute_lbl = home_comp_label(home_strip, lv_color_make(255, 70, 70));
  lv_label_set_text(home_mute_lbl, LV_SYMBOL_MUTE);
#if BOARD_HAS_PEDOMETER
  home_waldo_ico = lv_obj_create(home_strip);           // drawn by waldo_need_badge()
  lv_obj_remove_style_all(home_waldo_ico);
  lv_obj_set_size(home_waldo_ico, 40, 40);
  lv_obj_set_hidden(home_waldo_ico, true);
#endif

  home_bottom = home_flex(LV_FLEX_FLOW_COLUMN);
  lv_obj_set_style_pad_row(home_bottom, 8, 0);
  home_date_lbl = home_comp_label(home_bottom, lv_color_make(180, 200, 235));
#if BOARD_HAS_PEDOMETER
  home_steps_lbl = home_comp_label(home_bottom, lv_color_make(170, 210, 185));
  lv_obj_set_style_text_font(home_steps_lbl, &lv_font_montserrat_16, 0);
#endif
  if (home_timer_lbl) lv_obj_set_parent(home_timer_lbl, home_bottom);

  // z-order, back to front: analog dial, digits, complications, touch zones
  lv_obj_move_background(home_bottom);
  lv_obj_move_background(home_strip);
  lv_obj_move_background(home_time_lbl);
  lv_obj_move_background(home_analog_obj);
  // Polled 4x a second, redrawn once per new second (as aclock_refresh_cb)
  home_analog_timer = lv_timer_create(home_analog_tick, 250, nullptr);
}

// Bell / countdown over the dial: a dark pill keeps them readable over the
// hands and the minute sector; on the digital face they stay bare text.
static void home_face_badge(lv_obj_t *l, bool analog)
{
  if (!l) return;
  lv_obj_set_style_bg_color(l, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(l, analog ? LV_OPA_80 : LV_OPA_TRANSP, 0);
  lv_obj_set_style_pad_hor(l, analog ? 12 : 0, 0);
  lv_obj_set_style_pad_ver(l, analog ? 4 : 0, 0);
  lv_obj_set_style_radius(l, 16, 0);
}

static void home_face_apply(uint8_t face)
{
  home_face_shown = face ? 1 : 0;
  if (!home_analog_obj || !home_time_lbl) return;   // still on the splash: applied later
  const bool analog = home_face_shown == 1;
  lv_obj_set_hidden(home_analog_obj, !analog);
  lv_obj_set_hidden(home_time_lbl, analog);
  // Strip above / column below the centre: clear of the digits on the digital
  // face, inside the dial (between the 12 / the 6 and the hub) on the analog.
  const int top_gap = analog ? 70 : 92, bot_gap = analog ? 66 : 92;
  if (home_strip) {
    home_face_badge(home_strip, analog);            // one pill for the whole row
    lv_obj_align(home_strip, LV_ALIGN_BOTTOM_MID, 0, -(DISP_V_RES / 2 + top_gap));
  }
  if (home_bottom) lv_obj_align(home_bottom, LV_ALIGN_TOP_MID, 0, DISP_V_RES / 2 + bot_gap);
  home_face_badge(home_date_lbl, analog);
  home_face_badge(home_steps_lbl, analog);
  home_face_badge(home_timer_lbl, analog);
  home_comp_refresh(true);
  home_analog_last = time(nullptr);
  lv_obj_invalidate(lv_screen_active());
}

static void home_face_toggle()
{
  cfg.clock_face = home_face_shown ? 0 : 1;   // the other one of what is on screen
  save_config();
  home_face_apply(cfg.clock_face);
  Serial.printf("[CLOCK] Home face -> %s (saved)\n", cfg.clock_face ? "analog" : "digital");
}

// BOOT menu row: switch, and go home to show it
static void qs_face_open()
{
  home_face_toggle();
  go_home();
}

// ── Settings -> Complications ───────────────────────────────────────────────
// One row per item; a tap cycles Off -> Digital -> Analog -> Both and saves.
static const char *const COMP_VALS[4] = { "Off", "Digital", "Analog", "Both" };
static struct { const char *label; uint8_t *val; } const COMP_ROWS[] = {
  { LV_SYMBOL_BATTERY_FULL "  Battery %",  &cfg.show_battery },
  { "Date",                               &cfg.show_date    },
  { LV_SYMBOL_MUTE "  Mute icon",          &cfg.show_mute    },
#if BOARD_HAS_PEDOMETER
  { "Steps today",                         &cfg.show_steps   },
  { "Waldo's needs",                       &cfg.show_waldo   },
#endif
};
static const int COMP_COUNT = sizeof(COMP_ROWS) / sizeof(COMP_ROWS[0]);

static void comp_row_cb(lv_event_t *e)
{
  if (touch_was_swipe()) return;
  const int i = (int)(intptr_t)lv_event_get_user_data(e);
  uint8_t *v = COMP_ROWS[i].val;
  *v = (*v + 1) & 3;
  save_config();
  lv_obj_t *row = lv_event_get_current_target_obj(e);
  lv_obj_t *val = lv_obj_get_child(row, -1);          // the value label (sc_row)
  if (val) lv_label_set_text(val, COMP_VALS[*v]);
  home_comp_refresh(true);
  menu_tone_hi();
}

#if BOARD_HAS_PEDOMETER
// Last row: the daily step goal (Waldo, the step ring, the complication)
static const uint32_t STEP_GOALS[] = { 1500, 2000, 3000, 4000, 5000, 6000, 8000, 10000, 12000 };
static void goal_row_text(char *b, size_t n) { steps_fmt(b, n, cfg.step_goal); }
static void goal_row_cb(lv_event_t *e)
{
  if (touch_was_swipe()) return;
  const int n = sizeof(STEP_GOALS) / sizeof(STEP_GOALS[0]);
  int i = 0; while (i < n && STEP_GOALS[i] <= cfg.step_goal) i++;
  cfg.step_goal = STEP_GOALS[i % n];
  save_config();
  char b[16]; goal_row_text(b, sizeof(b));
  lv_obj_t *val = lv_obj_get_child(lv_event_get_current_target_obj(e), -1);
  if (val) lv_label_set_text(val, b);
  home_comp_refresh(true);
  menu_tone_hi();
}
#endif

static void qs_comp_open()
{
  lv_obj_t *scr = qs_new_screen();
  qs_comp_on = true;
  const int W = 330, H = 76;
#if BOARD_HAS_PEDOMETER
  lv_obj_t *lst = sc_list(scr, COMP_COUNT + 1, H);
#else
  lv_obj_t *lst = sc_list(scr, COMP_COUNT, H);
#endif
  for (int i = 0; i < COMP_COUNT; i++)
    sc_row(lst, W, H, COMP_ROWS[i].label, COMP_VALS[*COMP_ROWS[i].val & 3], false, comp_row_cb, i);
#if BOARD_HAS_PEDOMETER
  { char b[16]; goal_row_text(b, sizeof(b));
    sc_row(lst, W, H, "Daily step goal", b, false, goal_row_cb, 0); }
#endif
  lv_obj_update_layout(lst);
  qs_list_fx(lst);
  qs_list_title(scr, LV_SYMBOL_LIST "  Complications");
}

#if BOARD_HAS_PEDOMETER
#include "waldo_pet.h"        // Waldo, the step-powered pet (BOOT hold)
#endif
#endif  // BOARD_HAS_QUICK_SETTINGS

// See the declaration above run_scheduled_animation(). Every full-screen UI in
// the sketch lives in one of these containers, so "none of them open" means
// the home clock is what the user sees.
static bool home_clock_visible()
{
  if (!home_time_lbl)          return false;   // still on the Hello / Salut splash
  if (BOARD_DISPLAY_IS_OFF())  return false;   // AMOLED display off (pocket)
  if (overlay_cont || modal_cont || apps_cont || math_cont) return false;
#if BOARD_HAS_USB_HID
  if (usb_modal_cont)          return false;   // USB carousel, macroPad
#endif
#if BOARD_HAS_QUICK_SETTINGS
  if (qs_cont)                 return false;   // BOOT menu, dials, tuner, stopwatch, flashlight...
#endif
  return true;
}

static void home_screen_init(void)
{
  lv_obj_t *scr = lv_screen_active();   // the real screen — see clock_face_show()
  // Near-black navy on the backlit LCDs. On the AMOLED every non-black pixel
  // emits light (and draws current), so the background is true black there:
  // only the digits, bell and timer text light up.
  lv_obj_set_style_bg_color(scr, RUI(lv_color_make(8, 8, 16), lv_color_black()), 0);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
  lv_obj_set_scrollable(scr, false);

  // ── Splash: "Hello!" on cold boot, brief "Salut!" on wake-from-sleep
  home_hello_lbl = lv_label_create(scr);
  if (boot_from_sleep) {
    lv_label_set_text(home_hello_lbl, LV_SYMBOL_HOME "  Salut!");
    lv_obj_set_style_text_font(home_hello_lbl, &lv_font_montserrat_48, 0);
  } else {
    lv_label_set_text(home_hello_lbl, "Hello!");
    lv_obj_set_style_text_font(home_hello_lbl, &lv_font_montserrat_48, 0);
  }
  lv_obj_set_style_text_color(home_hello_lbl, lv_color_white(), 0);
  lv_obj_align(home_hello_lbl, LV_ALIGN_CENTER, 0, 0);

  // Cold boot: 2.5 s splash. Wake from sleep: 1.0 s (user pressed intentionally)
  uint32_t splash_ms = boot_from_sleep ? 1000 : 2500;
  lv_timer_t *splash = lv_timer_create(clock_face_show, splash_ms, nullptr);
  lv_timer_set_repeat_count(splash, 1);

  // ── Invisible 4-zone touch overlay ───────────────────────────────────────
  // Landscape 320×172: each quadrant = 160×86 px. Round 466×466: 233×233 —
  // the four quarters of the circle. Half the display each way either way.
  const int16_t ZONE_W = DISP_H_RES / 2;
  const int16_t ZONE_H = DISP_V_RES / 2;
  const struct { int16_t x; int16_t y; lv_event_cb_t cb; } zones[4] = {
    {      0,      0, zone_ul_cb },   // upper-left  → smile GIF
    { ZONE_W,      0, zone_ur_cb },   // upper-right → analog clock
    {      0, ZONE_H, zone_ll_cb },   // lower-left  → WiFi/NTP/date status
    { ZONE_W, ZONE_H, zone_lr_cb },   // lower-right → battery
  };
  // Long-press callback for all zones — opens alarm editor
  auto home_longpress = [](lv_event_t *e) {
    if (lv_event_get_code(e) != LV_EVENT_LONG_PRESSED) return;
    // Swallow the CLICKED that would fire on finger-lift after long press.
    // Without this the zone's CLICKED callback (show_gif / show_battery)
    // fires immediately after the alarm screen opens.
    lv_indev_wait_release(lv_indev_active());
    show_carousel();
  };

  for (int i = 0; i < 4; i++) {
    lv_obj_t *z = lv_obj_create(scr);
    lv_obj_set_size(z, ZONE_W, ZONE_H);
    lv_obj_set_pos(z, zones[i].x, zones[i].y);
    lv_obj_set_style_bg_opa(z, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(z, 0, 0);
    lv_obj_set_style_pad_all(z, 0, 0);
    lv_obj_set_style_radius(z, 0, 0);
    lv_obj_set_style_shadow_width(z, 0, 0);
    lv_obj_set_scrollable(z, false);
#if BOARD_POCKET_TOUCH
    // Pocket-safe: a tap or a brush against the glass does nothing on the home
    // clock. Each quarter opens its screen on a hold instead, and the settings
    // carousel that a hold used to open lives in the BOOT long-press menu.
    // The zone callbacks act on HOME_ZONE_EVENT (LONG_PRESSED here) and call
    // home_zone_hold_done(), so the lift does not also land on the screen
    // that just opened.
    lv_obj_add_event_cb(z, zones[i].cb, LV_EVENT_LONG_PRESSED, nullptr);
    (void)home_longpress;
#else
    lv_obj_add_event_cb(z, zones[i].cb, LV_EVENT_CLICKED, nullptr);
    lv_obj_add_event_cb(z, home_longpress, LV_EVENT_LONG_PRESSED, nullptr);
#endif
  }

  // ── Background timers ─────────────────────────────────────────────────────
#if BOARD_HAS_PEDOMETER
  // Fold the chip's new steps in every 2 s (also while the display is off)
  lv_timer_create([](lv_timer_t *) { steps_poll(); }, 2000, nullptr);
  lv_timer_create(soft_step_tick, 40, nullptr);   // the firmware step detector (25 Hz)
  steps_diag_start();          // 5 minutes of step-counter diagnostics in the serial log
#endif
#if BOARD_HAS_DISPLAY_BUTTON
  // PWR: short = display on/off (handled in the driver), long = power-off
  // popup. BOOT: short = home, long = quick settings (board_amoled_drivers.h).
  // 20 ms so a quick tap on BOOT is not missed; the PMIC is read every 100 ms.
  lv_timer_create([](lv_timer_t *) {
    const uint8_t ev = BOARD_DISPLAY_BUTTON_POLL();
    if (ev & BOARD_BTN_POWER_LONG) power_button_longpress();
    if (ev & BOARD_BTN_POWER_UP)   power_button_released();   // after: a release in the same read cancels
#if BOARD_HAS_QUICK_SETTINGS
    // BOOT click: home from anywhere; already on the home clock it opens Waldo
    // (with the WaldoRF splash) on the AMOLED, the Settings menu elsewhere
#if BOARD_HAS_PEDOMETER
    if (ev & BOARD_BTN_HOME) { if (home_clock_visible()) waldo_splash_open(); else go_home(); }
#else
    if (ev & BOARD_BTN_HOME) { if (home_clock_visible()) qs_menu_open_top(); else go_home(); }
#endif
#else
    if (ev & BOARD_BTN_HOME)       go_home();
#endif
#if BOARD_HAS_QUICK_SETTINGS
    // BOOT hold: the Settings menu, from any screen (Waldo's included)
    if (ev & BOARD_BTN_SETTINGS) { go_home(); qs_menu_open_top(); }
    // Button shortcuts ([shortcuts] in config.ini, Settings -> Shortcuts)
    if (ev & BOARD_BTN_PWR_MULTI) {
      const bool dark = BOARD_PWR_MULTI_DARK();
      const uint8_t a = (BOARD_PWR_MULTI_N() >= 3)
                          ? (dark ? cfg.sc_pwr3_dark : cfg.sc_pwr3_on)
                          : (dark ? cfg.sc_pwr2_dark : cfg.sc_pwr2_on);
      if (a == SC_NONE) {                         // unassigned: acts as one click
        if (BOARD_DISPLAY_IS_OFF()) BOARD_DISPLAY_WAKE(); else BOARD_DISPLAY_OFF();
      } else sc_run(a, dark);
    }
    if (ev & BOARD_BTN_BOOT_MULTI) {
      const uint8_t a = (BOARD_BOOT_MULTI_N() >= 3) ? cfg.sc_boot3 : cfg.sc_boot2;
      if (a == SC_NONE) go_home(); else sc_run(a, false);
    }
    if (ev & BOARD_BTN_COMBO) sc_run(cfg.sc_combo, BOARD_DISPLAY_IS_OFF());
    if (ev & BOARD_BTN_PWR_CLICK) sw_pwr_click(BOARD_PWR_CLICK_US());   // stopwatch open
#endif
  }, 20, nullptr);
#endif
  battery_timer = lv_timer_create(battery_timer_callback, 1000, nullptr);
#if BOARD_HAS_QUICK_SETTINGS
  lv_timer_create(charge_watch_cb, 1000, nullptr);        // USB in / out: a toast, also on a dark display
#endif
  wifi_timer    = lv_timer_create(wifi_poll_cb, 1000, nullptr);
  // apply_wifi_state() ran in setup() before this timer existed — pause it now
  // if the radio is in a steady state (AP / OFF) so it never ticks needlessly.
  wifi_timer_sync_to_mode();
}

// ══════════════════════════════════════════════════════════════════════════════
//  SETUP
// ══════════════════════════════════════════════════════════════════════════════
void setup()
{
  // ── Wake cause — must be read before any peripheral init ───────────────────
  esp_sleep_wakeup_cause_t wakeup_cause = esp_sleep_get_wakeup_cause();
  boot_millis = millis();
  // Timer wakeup = alarm auto-wake. EXT0 = BOOT button, on boards that arm it
  // (BOARD_HAS_EXT0_WAKEUP); it never fires anywhere else.
  boot_from_sleep = (wakeup_cause == ESP_SLEEP_WAKEUP_TIMER
                  || wakeup_cause == ESP_SLEEP_WAKEUP_EXT0);

  // Snapshot RTC time immediately if waking from sleep
  if (boot_from_sleep) {
    time_t rtc_now = time(nullptr);
    // Sanity: RTC epoch must be > 2026-01-01; if not, battery died during sleep
    if (rtc_now < 1735689600UL) boot_from_sleep = false;
  }

#if BOARD_HAS_USB_HID
  usb_persona_begin();   // decides HID/CDC before USB.begin() — see definition
#else
  Serial.begin(115200);
  delay(500);  // give serial monitor time to connect
#endif
  Serial.println("\n\n========== BOOT ==========");
  Serial.printf("[BOOT] %s  fw %s\n", BOARD_NAME, FW_VERSION);
  Serial.printf("[BOOT] PSRAM %s  internal FS %s\n",
                psramFound() ? "yes" : "no",
                BOARD_HAS_LITTLEFS    ? "yes (LittleFS)" :
                BOARD_HAS_INTERNAL_FS ? "yes (FFat)" : "no");
  Serial.printf("[BOOT] Wake cause: %s\n",
    wakeup_cause == ESP_SLEEP_WAKEUP_TIMER     ? "TIMER — alarm auto-wake" :
    wakeup_cause == ESP_SLEEP_WAKEUP_EXT0      ? "EXT0 — BOOT button" :
    wakeup_cause == ESP_SLEEP_WAKEUP_UNDEFINED ? "cold boot / RESET button" : "other");

  // ── Generate AP/web PIN — must happen before any WiFi or web-server call ──
  generate_ap_pin();

#if BOARD_HAS_SD
  // ── Step 1: Pull ALL SPI CS lines HIGH before the bus starts ──────────────
  // This prevents any device from misinterpreting the SPI init sequence.
  Serial.println("[1] Pulling CS pins HIGH...");
  pinMode(SD_CS,  OUTPUT); digitalWrite(SD_CS,  HIGH);
  pinMode(LCD_CS, OUTPUT); digitalWrite(LCD_CS, HIGH);  // display CS
  Serial.println("    Done.");

  // ── Step 2: Start the SPI bus that carries the TF card ────────────────────
  // C6: display and card SHARE this bus (GPIO1/2). gfx->begin() would call
  //     SPI.begin() itself but only with SCK/MOSI, so we begin it here first
  //     with MISO included and both devices then share the peripheral. A
  //     second SPI.begin() on the same bus is a no-op, so this must come
  //     before gfx->begin().
  // S3: the card has dedicated pins and the panel runs on HSPI, so this bus
  //     belongs to the card alone. Same call, different pins, no contention.
  Serial.printf("[2] SPI.begin(SCK=%d, MISO=%d, MOSI=%d, CS=%d)...\n",
                SD_SCK, SD_MISO, SD_MOSI, SD_CS);
  SPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);
  Serial.println("    Done.");
#else
  Serial.println("[1-2] No TF slot on this board — SPI bus not started.");
#endif

#if BOARD_HAS_PMIC
  // ── Step 2b: Shared I2C bus + PMIC ───────────────────────────────────────
  // AMOLED: touch, IMU, PMIC and the audio codec all hang off one bus, and the
  // codec is configured in step 3, so the bus has to be up before any of them.
  // The Wire.begin() in step 4 then finds it running and does nothing.
  Serial.printf("[2b] Wire.begin(SDA=%d, SCL=%d) + PMIC...\n", Touch_I2C_SDA, Touch_I2C_SCL);
  Wire.begin(Touch_I2C_SDA, Touch_I2C_SCL);
  BOARD_PMIC_INIT();
#endif

  // ── Step 3: Display ───────────────────────────────────────────────────────
  Serial.println("[3] Initialising display...");
  if (!gfx->begin()) {
    Serial.println("    ERROR: gfx->begin() failed!");
  } else {
    Serial.println("    gfx->begin() OK.");
  }
  BOARD_PANEL_INIT();          // JD9853 register init on the LCDs; nothing on the AMOLED
  gfx->setRotation(ROTATION);
  gfx->fillScreen(RGB565_BLACK);
  // PWM backlight at 50% — replaces raw digitalWrite(HIGH)
  backlight_init();
  // Buzzer pin — attach PWM channel now so first beep has no latency
  // (AMOLED: I2S + ES8311 + tone task instead)
  BOARD_BUZZER_INIT();  // ensure silence at boot
  Serial.println("    Display ready.");

  // ── Step 4: Touch ─────────────────────────────────────────────────────────
  Serial.println("[4] Initialising touch...");
  Wire.begin(Touch_I2C_SDA, Touch_I2C_SCL);
  BOARD_TOUCH_INIT();          // AXS5106L on the LCDs, CST9217 on the AMOLED
  Serial.println("    Touch ready.");

  // ── IMU (QMI8658) — shares the I2C bus already started for touch ─────────
  // Boards with no IMU (ESP32-S3-Touch-LCD-1.47) compile this out entirely.
  // Every tilt call site is already gated on imuReady, so leaving it false
  // cleanly disables tilt-to-brightness, tilt-to-call and gyro game controls.
#if BOARD_HAS_IMU
  Serial.println("[4b] Initialising IMU...");
#if BOARD_HAS_PEDOMETER
  steps_boot_collect();        // before imu.init() resets the chip's step count
#endif
  int imuErr = imu.init(imuCalib, IMU_ADDRESS);
  if (imuErr != 0) {
    Serial.printf("    IMU init failed (err=%d) — tilt control disabled\n", imuErr);
    imuReady = false;
  } else {
    Serial.println("    IMU ready.");
    imuReady = true;
#if BOARD_HAS_PEDOMETER
    steps_boot_start();
#endif
  }
#else
  Serial.println("[4b] No IMU on this board — tilt control disabled.");
  imuReady = false;
#endif

  // ── Step 5: Storage ───────────────────────────────────────────────────────
  // Precedence is SD first, internal flash second. A card always wins, so
  // inserting one can never leave you silently reading a stale internal copy.
  // Exactly one backend ends up live in STORAGE — never both.
  Serial.println("[5] Mounting storage...");
#if BOARD_HAS_SD
  Serial.printf("    SD: CS=%d  SCK=%d  MISO=%d  MOSI=%d  speed=4MHz\n",
                SD_CS, SD_SCK, SD_MISO, SD_MOSI);

  // max_files deliberately left at the library default of 5. Raising it is
  // tempting for the file manager's recursive walk, but each slot carries its
  // own FF_MAX_SS (4096-byte) sector cache because CONFIG_FATFS_PER_FILE_CACHE
  // is on, and the C6 has no PSRAM to put them in — 5 extra slots would cost
  // ~20KB of the internal heap the GIF decoder needs. FILES_MAX_DEPTH is capped
  // to fit inside this budget instead.
  bool mounted = SD.begin(SD_CS, SPI, 4000000);
  Serial.printf("    SD.begin() returned: %s\n", mounted ? "true" : "false");

  if (!mounted) {
    // Try once more at a lower speed in case of signal integrity issues
    Serial.println("    Retrying at 1 MHz...");
    SD.end();
    delay(100);
    mounted = SD.begin(SD_CS, SPI, 1000000);
    Serial.printf("    Retry returned: %s\n", mounted ? "true" : "false");
  }
#else
  const bool mounted = false;   // no TF slot — straight to internal flash
#endif

  if (mounted) {
    uint8_t  cardType = SD.cardType();
    uint64_t cardSize = SD.cardSize() / (1024 * 1024);
    Serial.printf("    SD mounted OK — type: %s  size: %llu MB\n",
                  cardType == CARD_MMC  ? "MMC"  :
                  cardType == CARD_SD   ? "SD"   :
                  cardType == CARD_SDHC ? "SDHC" : "UNKNOWN",
                  cardSize);
    sdCardAvailable   = true;
    STORAGE           = &SD;
    storageIsInternal = false;
    storageAvailable  = true;

#if BOARD_HAS_INTERNAL_FS
    // Mount the internal partition *alongside* the card rather than instead of
    // it, so provision_internal_flash() can mirror one onto the other later in
    // setup(). STORAGE deliberately stays on the card — a card always wins.
    //
    // Two file slots, not the library default of 10: provisioning never has more
    // than one flash file open, and every slot is ~4KB of heap allocated at mount
    // time. setup() unmounts this again as soon as the mirror is done.
    if (FFat.begin(true, "/ffat", 2)) {
      ffatMounted = true;
      Serial.printf("    FFat also mounted for mirroring — %u KB free\n",
                    (unsigned)(FFat.freeBytes() / 1024));
    } else {
      Serial.println("    FFat mount failed — cannot mirror to internal flash.");
    }
#endif
  } else {
#if BOARD_HAS_SD
    Serial.println("    No SD card (not inserted, unformatted, or wiring).");
    SD.end();
#endif
    sdCardAvailable = false;

#if BOARD_HAS_INTERNAL_FS
    // Fall back to the on-chip FAT partition. begin(true) formats it on first
    // use, which costs a few seconds exactly once on a virgin board.
    Serial.println("    Falling back to internal flash (FFat)...");
    if (FFat.begin(true)) {
      STORAGE           = &FFat;
      storageIsInternal = true;
      storageAvailable  = true;
      ffatMounted       = true;
      Serial.printf("    FFat mounted OK — %u KB total, %u KB free\n",
                    (unsigned)(FFat.totalBytes() / 1024),
                    (unsigned)(FFat.freeBytes()  / 1024));
    } else {
      Serial.println("    ERROR: FFat mount/format failed.");
    }
#elif BOARD_HAS_LITTLEFS
    // AMOLED: the 'spiffs' partition of partitions/esp32s3-amoled175c-littlefs-
    // 16MB.csv, formatted on first use exactly like FFat above. Ten file slots
    // (the library default): there is no card cache competing for heap here,
    // and the board has PSRAM.
    Serial.println("    Mounting internal flash (LittleFS)...");
    if (LittleFS.begin(true)) {
      STORAGE           = &LittleFS;
      storageIsInternal = true;
      storageAvailable  = true;
      Serial.printf("    LittleFS mounted OK — %u KB total, %u KB free\n",
                    (unsigned)(LittleFS.totalBytes() / 1024),
                    (unsigned)((LittleFS.totalBytes() - LittleFS.usedBytes()) / 1024));
    } else {
      Serial.println("    ERROR: LittleFS mount/format failed (partition table?).");
    }
#else
    Serial.println("    This board has no internal FAT partition "
                   "(BOARD_HAS_INTERNAL_FS=0) — an SD card is required.");
#endif
  }

  Serial.printf("    Active storage: %s\n", storage_label());

  if (storageAvailable) {
    // ── Required top-level folders ───────────────────────────────────────
    // Created on whichever backend is actually live (STORAGE), so a virgin
    // card or a freshly-formatted internal partition always has both.
    ensure_dir(STORAGE, GIF_DIR_FS);

    // ── Load config.ini ──────────────────────────────────────────────────
    // Salvage an interrupted save first — otherwise bootstrap_config() sees no
    // config.ini and overwrites the user's settings with defaults.
    recover_interrupted_config();
    // Create it first if the backend is empty, so load_config() always has a
    // complete file and the web editor is never blank on a virgin device.
    bootstrap_config();
    load_config();
    seed_tennis_config();       // append [tennis] section if not yet present
    seed_letter_rain_config();  // append [letter_rain] section if not yet present
    seed_snake_config();        // append [snake] section if not yet present
    seed_tonequest_config();    // append [tonequest] section if not yet present
    seed_fighterjet_config();   // append [fighterjet] section if not yet present
    seed_math_config();         // append [math] section if not yet present
#if BOARD_HAS_PEDOMETER
    waldo_backup_boot(steps_nvs_lost);   // restore Waldo / steps from waldo.ini if NVS lost them
    {
      // v4.1.0 test builds appended a new [waldo] block at every save (it was
      // not a rewritten section). One save with it rewritten tidies them away.
      int n = 0;
      File f = STORAGE->open("/config.ini", FILE_READ);
      if (f) {
        while (f.available()) {
          String l = f.readStringUntil('\n'); l.trim();
          if (l == "[waldo]") n++;
        }
        f.close();
      }
      if (n > 1) { Serial.printf("[CFG] %d [waldo] sections: tidying config.ini\n", n); save_config(); }
    }
#endif
#if BOARD_HAS_JOYSTICK
    seed_joystick_config();     // append [joystick] section if not yet present
#endif

    // RTC recovery reads /last_seen.txt, which is card-only — so this is a
    // no-op when running from internal flash. Skip it on an alarm wake so a
    // stale file cannot drag a freshly-synced RTC backwards.
    if (!boot_from_sleep) {
      restore_time_from_log();
#if BOARD_HAS_PMIC
      poweroff_time_restore();   // no card log on this board: last power-off time
#endif
    } else {
      Serial.println("    [TIME] Wakeup from alarm: skipping file restore to keep RTC sync.");
    }

    // Verify the emotion GIFs are actually present on whichever backend won
    Serial.printf("    Checking for GIF at: %s\n", "/cruzr_emotions/cruzr_smile.gif");
    File chk = STORAGE->open("/cruzr_emotions/cruzr_smile.gif", FILE_READ);
    if (chk) {
      Serial.printf("    GIF found — %u bytes\n", (unsigned)chk.size());
      chk.close();
    } else {
      Serial.printf("    WARNING: GIF not found on %s.\n", storage_label());
      Serial.println("    Root contents:");
      File root = STORAGE->open("/");
      if (root) {
        File entry = root.openNextFile();
        while (entry) {
          Serial.printf("      %s %s (%u bytes)\n",
                        entry.isDirectory() ? "[DIR]" : "     ",
                        entry.name(), (unsigned)entry.size());
          entry = root.openNextFile();
        }
        root.close();
      }
    }
  } else {
    Serial.println("    ERROR: no storage mounted — GIFs and config.ini unavailable.");
  }

  // ── Step 6: LVGL ──────────────────────────────────────────────────────────
  Serial.println("[6] Initialising LVGL...");
  lv_init();
  lv_tick_set_cb((lv_tick_get_cb_t)millis);  // v9: replaces LV_TICK_CUSTOM in lv_conf.h
#if LV_USE_LOG != 0
  lv_log_register_print_cb(my_print);
#endif

  // The legacy application frame: the whole rotated panel on the LCD boards,
  // the centred 320x172 stage on the AMOLED.
  screenWidth  = UI_H_RES;
  screenHeight = UI_V_RES;
  // ── LVGL v9 display driver ───────────────────────────────────────────────
  // 20-line partial render buffer (40 on the AMOLED, see BOARD_LVGL_BUF_LINES).
  // GIFs are 160×86 so RAM is not a bottleneck.
  uint32_t bufSize = DISP_H_RES * BOARD_LVGL_BUF_LINES * sizeof(uint16_t);
  uint8_t *disp_buf = (uint8_t *)heap_caps_malloc(bufSize, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!disp_buf) disp_buf = (uint8_t *)heap_caps_malloc(bufSize, MALLOC_CAP_8BIT);
  if (!disp_buf) { Serial.println("LVGL buffer alloc failed!"); return; }

  // The display is the whole panel: 320x172 on the LCDs, 466x466 on the AMOLED
  // (where screenWidth/Height remain the 320x172 legacy stage).
  lv_display_t *disp = lv_display_create(DISP_H_RES, DISP_V_RES);
  lv_display_set_flush_cb(disp, my_disp_flush);
  // LV_DISPLAY_RENDER_MODE_PARTIAL = buffer smaller than full screen (saves RAM)
  lv_display_set_buffers(disp, disp_buf, nullptr, bufSize, LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
#if BOARD_PANEL_NEEDS_EVEN_AREAS
  lv_display_add_event_cb(disp, panel_even_area_cb, LV_EVENT_INVALIDATE_AREA, nullptr);
#endif
#if BOARD_IS_AMOLED_175C
  // Display off really stops rendering: LVGL resumes its refresh timer on
  // every invalidation (its own REFR_REQUEST handler, added at creation, runs
  // first); this one, added later, pauses it again while the panel is dark.
  // Invalidated areas still pile up and are drawn on wake.
  lv_display_add_event_cb(disp, [](lv_event_t *e) {
    if (!amoled_disp_off) return;
    lv_timer_t *t = lv_display_get_refr_timer((lv_display_t *)lv_event_get_target(e));
    if (t) lv_timer_pause(t);
  }, LV_EVENT_REFR_REQUEST, nullptr);
#endif

  // ── v9 input driver ─────────────────────────────────────────────────────
  lv_indev_t *indev = lv_indev_create();
  lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
  lv_indev_set_read_cb(indev, touchpad_read_cb);

  // ── Step 7: Register SD → LVGL filesystem drive 'S' ──────────────────────
  Serial.println("[7] Registering LVGL storage filesystem driver...");
  lvgl_sd_fs_init();

#if BOARD_HAS_INTERNAL_FS
  // ── Step 7a: Mirror the card onto internal flash ──────────────────────────
  // Deliberately placed here: LVGL exists (so there is a progress screen) but
  // the radio is still down, which keeps the most contiguous RAM free and stops
  // a reconnect from competing for SPI. It also completes before the clock UI is
  // built, so provisioning reads as a distinct one-off step rather than an
  // interruption. No-ops in well under a millisecond once flash matches the card.
  Serial.println("[7a] Checking internal flash against card...");
  provision_internal_flash();

  // The mirror mount has done its job. Left in place it keeps its open-file
  // slots allocated for the whole session — each one carries a 4096-byte sector
  // cache (see the max_files note at SD.begin()) — on top of the card's own. On
  // the C6 that left the largest free block too small for a second GIF once the
  // first had come and gone.
  if (ffatMounted && !storageIsInternal) {
    FFat.end();
    ffatMounted = false;
    Serial.printf("    FFat unmounted — heap free=%u  largest=%u\n",
                  (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                  (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT));
  }
#endif

#if BOARD_HAS_USB_HID
  // ── Step 7a2: macroPad script directory ───────────────────────────────────
  // Created at boot rather than on first menu entry so the web file manager has
  // a destination to upload into without the user having to open the carousel
  // first. Runs after provisioning so it lands on whichever backend won.
  ensure_dir(STORAGE, SCRIPTS_DIR_FS);
#endif

#if BOARD_HAS_JOYSTICK
  // ── Step 7a3: KY-023 joystick ─────────────────────────────────────────────
  // After config.ini has been read, because the setting decides whether any
  // pin is claimed at all, and after LVGL is up, because the driver is an LVGL
  // timer. Before the radio: the centre calibration wants the ADC quiet, and
  // VRx/VRy are on ADC1 precisely so a later WiFi start cannot disturb them.
  Serial.println("[7a3] Joystick...");
  joy_apply_setting();
  if (!joy_active()) Serial.println("     Extra Games off — no pins claimed.");
#endif

  // ── Step 7b: WiFi + NTP ───────────────────────────────────────────────────
  // WiFi.begin() only queues the association; the result is picked up by
  // wifi_poll_cb() (an LVGL timer) so setup() is never blocked.
  // configTime() starts the SNTP client; it syncs automatically once online.
  // The event handler must be registered first so the very first disconnect
  // reason is captured — that is what tells a wrong password from a missing AP.
  Serial.println("[7b] Applying WiFi state from config...");
  WiFi.onEvent(wifi_event_cb, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
  WiFi.onEvent(wifi_ap_diag_cb, ARDUINO_EVENT_WIFI_AP_STACONNECTED);
  WiFi.onEvent(wifi_ap_diag_cb, ARDUINO_EVENT_WIFI_AP_STAIPASSIGNED);
  WiFi.onEvent(wifi_ap_diag_cb, ARDUINO_EVENT_WIFI_AP_STADISCONNECTED);
  apply_wifi_state();
  Serial.println("     Done.");

  // ── Step 8: Low-battery gate ─────────────────────────────────────────────
  // Read battery BEFORE building any UI. If critically low, show only the
  // empty-battery icon (no text, no countdown) for 5 s then deep-sleep.
  // Mirrors iPhone behaviour: clean, silent, no user interaction required.
  {
    uint16_t mv  = BOARD_BATTERY_MV();
    float    v   = mv / 1000.0f;
    int      pct = battery_voltage_to_percent(v);
    Serial.printf("[BAT] Boot check: %.2fV = %d%%\n", v, pct);

    if (pct <= 10) {
      Serial.println("[BAT] Low battery — showing icon then sleeping.");
      lv_obj_t *scr = lv_screen_active();
      lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
      lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

      lv_obj_t *ico = lv_label_create(scr);
      lv_label_set_text(ico, LV_SYMBOL_BATTERY_EMPTY);
      lv_obj_set_style_text_font(ico, &lv_font_montserrat_48, 0);
      lv_obj_set_style_text_color(ico, lv_color_white(), 0);
      lv_obj_align(ico, LV_ALIGN_CENTER, 0, 0);

      // Pump LVGL for 5 s so the icon actually renders — then sleep forever.
      uint32_t t0 = millis();
      while (millis() - t0 < 5000) { lv_timer_handler(); delay(5); }

      BOARD_DISPLAY_SLEEP();   // blank backlight
      delay(100);
#if BOARD_HAS_PMIC
      // A real power-off protects a nearly flat cell; PWR turns it back on.
      BOARD_PMIC_POWER_OFF();
      delay(500);
#endif
      // No wakeup source — device sleeps until RESET is pressed
      esp_deep_sleep_start();
      return;  // never reached
    }
  }

  Serial.println("[8] Building UI...");
  home_screen_init();

  Serial.println("========== SETUP DONE ==========\n");
}

// ══════════════════════════════════════════════════════════════════════════════
//  LOOP — intentionally minimal
//  All logic (clock ticks, WiFi polling, brightness schedule, buzzer pattern,
//  alarm) runs as LVGL timer callbacks. loop() never blocks.
// ══════════════════════════════════════════════════════════════════════════════
#if BOARD_HAS_PEDOMETER
// ══════════════════════════════════════════════════════════════════════════════
//  POCKET SLEEP (AMOLED) — light sleep with step counting
// ══════════════════════════════════════════════════════════════════════════════
//  The QMI8658's own pedometer does not count on this board, so steps come from
//  the firmware detector (soft_step_tick), which needs the CPU. Pocket sleep
//  keeps that going on very little power: once the display has been off for
//  [power] pocket_sleep_timeout seconds (default 300) and nothing is going on,
//  WiFi goes down, the gyroscope off, and the CPU light-sleeps (RAM and the
//  whole UI kept; waking takes ~1 ms) between reads every 40 ms — 25 a second,
//  what the detector expects. Each wake also checks the PMIC's latched PWR
//  flags (its IRQ line is not wired to a GPIO), so a press is seen within
//  ~80 ms and still handled by the normal button code; BOOT wakes it directly.
//  It stays out of the way of: USB power (serial, charging), a running timer,
//  stopwatch, metronome, alarm beeps, tunes, any app / editor / menu (Waldo's
//  screen is fine), and an alarm due within 2 minutes.
static uint32_t pocket_dark_since = 0;     // millis() the display went dark (0 = lit)
static bool pocket_alarm_soon()
{
  if (!cfg.alarm_enabled) return false;
  const time_t now = time(nullptr); struct tm t; localtime_r(&now, &t);
  int d = (cfg.alarm_hour * 3600 + cfg.alarm_minute * 60) - (t.tm_hour * 3600 + t.tm_min * 60 + t.tm_sec);
  if (d < 0) d += 86400;
  return d < 120;
}
static bool pocket_busy()
{
  if (BOARD_CHARGE_STATE() != 0) return true;                 // on USB
  if (timer_running || buzzer_active || metro_running || sw_running) return true;
  if (tune_timer || shutdown_timer || alarm_ntp_pending) return true;
  if (overlay_cont || modal_cont || apps_cont || math_cont) return true;
#if BOARD_HAS_USB_HID
  if (usb_modal_cont || macro_play_pending) return true;
#endif
#if BOARD_HAS_QUICK_SETTINGS
  if (qs_cont && !waldo_is_open()) return true;              // menus, dials, tuner, flashlight...
#endif
  return pocket_alarm_soon();
}
// Woken from pocket sleep by something that doesn't turn the display on (a
// USB cable, a BOOT shortcut with its badge): WiFi stays down until the display
// really comes on, and pocket sleep resumes after 15 s instead of the full timeout.
static bool pocket_radio_parked = false;
static bool pocket_fast         = false;
static void pocket_sleep_run()
{
  const uint32_t t0 = millis();
  const uint32_t steps0 = steps_today();
  steps_poll();
  Serial.printf("[POCKET] light sleep after %d s dark (steps today %lu)\n",
                cfg.pocket_sleep_timeout, (unsigned long)steps0);
  Serial.flush();
  const bool radio = cfg.wifi_mode != WCFG_OFF;
  if (radio) { ntp_stop_client(); wifi_radio_down(); }
  amoled_imu_accel_only(true);
  amoled_pocket_power(true);                                  // audio clock and touch scanning off
  const uint32_t mhz = getCpuFrequencyMhz();
  setCpuFrequencyMhz(80);                                     // 80 MHz is plenty for a 25 Hz detector
  int64_t awake_us = 0;
  const int64_t t_us0 = esp_timer_get_time();
  gpio_wakeup_enable((gpio_num_t)BOARD_EXT0_WAKEUP_PIN, GPIO_INTR_LOW_LEVEL);   // BOOT
  esp_sleep_enable_gpio_wakeup();
  const char *why = "?";
  for (uint32_t n = 1; ; n++) {
    esp_sleep_enable_timer_wakeup(40000);
    const int64_t a = esp_timer_get_time();
    esp_light_sleep_start();
    const int64_t b = esp_timer_get_time();
    (void)a;
    soft_step_tick(nullptr);                                  // the step detector, 25 Hz
    if (digitalRead(BOARD_EXT0_WAKEUP_PIN) == LOW) { why = "BOOT"; break; }
    if ((n & 1) == 0 && amoled_pwr_pending())      { why = "PWR";  break; }
    if (n % 50 == 0) {                                        // every 2 s
      steps_poll();                                           // fold the steps in (and save now and then)
      if (!BOARD_DISPLAY_IS_OFF()) { why = "display"; break; }
      if (BOARD_CHARGE_STATE() != 0) { why = "USB"; break; }
      if (pocket_alarm_soon())       { why = "alarm"; break; }
    }
    if (n % 10 == 0) vTaskDelay(1);                           // let the idle tasks run (watchdog)
    awake_us += esp_timer_get_time() - b;                     // the time spent awake this round
  }
  const float temp_c = temperatureRead();                     // before the CPU speeds up again
  const int64_t total_us = esp_timer_get_time() - t_us0;
  setCpuFrequencyMhz(mhz);
  amoled_pocket_power(false);
  gpio_wakeup_disable((gpio_num_t)BOARD_EXT0_WAKEUP_PIN);
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_GPIO);
  esp_sleep_disable_wakeup_source(ESP_SLEEP_WAKEUP_TIMER);
  amoled_imu_accel_only(false);
  steps_poll();
  const bool still_dark = BOARD_DISPLAY_IS_OFF() && strcmp(why, "alarm") != 0;
  if (radio) {
    if (still_dark) pocket_radio_parked = true;               // stays down until the display comes on
    else apply_wifi_state();                                  // reconnects and re-syncs the clock
  }
  pocket_fast = still_dark;
  Serial.printf("[POCKET] awake (%s) after %lu s, +%lu steps; CPU awake %.1f%% of the time, %.1f C on waking\n", why,
                (unsigned long)((millis() - t0) / 1000), (unsigned long)(steps_today() - steps0),
                total_us > 0 ? 100.0 * (double)awake_us / (double)total_us : 0.0, temp_c);
  pocket_dark_since = millis();                               // dark again from now: a fresh timeout
}
static void pocket_sleep_check()
{
  if (!BOARD_DISPLAY_IS_OFF() && !BOARD_DARK_TOAST()) {        // the display is really on
    pocket_dark_since = 0; pocket_fast = false;
    if (pocket_radio_parked) { pocket_radio_parked = false; apply_wifi_state(); }
    return;
  }
  if (!BOARD_DISPLAY_IS_OFF()) return;                        // lit only for a badge: still "dark"
  if (!pocket_dark_since) { pocket_dark_since = millis(); return; }
  if (!cfg.pocket_sleep) return;
  const uint32_t timeout_s = pocket_fast ? 15 : (uint32_t)cfg.pocket_sleep_timeout;
  if (millis() - pocket_dark_since < timeout_s * 1000UL) return;
  static uint32_t checked = 0;                                // busy (e.g. charging all night):
  if (millis() - checked < 2000) return;                      // look again every 2 s, not every loop
  checked = millis();
  if (pocket_busy()) return;
  pocket_sleep_run();
}
#endif

void loop()
{
  lv_timer_handler();  // drive LVGL: renders, animations, timers
#if BOARD_HAS_PEDOMETER
  pocket_sleep_check();
#endif

#if BOARD_HAS_USB_HID
  // macroPad playback blocks for the length of the script and pumps LVGL
  // itself, so it must run here rather than from the countdown's timer
  // callback — lv_timer_handler() is not re-entrant.
  if (macro_play_pending) { macro_play_pending = false; macro_play_run(); }
#endif

  // Process one pending HTTP request per loop iteration.
  // handleClient() returns immediately when no client is connected,
  // so it does not interfere with LVGL animations or the hardware-timer
  // metronome. Brief stalls (~5–20 ms) only occur during actual transfers,
  // which are user-triggered and therefore acceptable.
  if (webServerRunning) web_server.handleClient();
  delay(5);
}
