/*
 * board_config.h — hardware abstraction for the LVGL Animated Clock
 *
 * Supported targets
 *   ESP32-C6-Touch-LCD-1.47      (Waveshare, 8MB flash, no PSRAM, QMI8658 IMU)
 *   ESP32-S3-Touch-LCD-1.47      (Waveshare, 16MB flash, 8MB OPI PSRAM, NO IMU)
 *   ESP32-S3-Touch-AMOLED-1.75C  (Waveshare, 16MB flash, 8MB OPI PSRAM, QMI8658,
 *                                 466x466 round CO5300 AMOLED — opt-in, see
 *                                 board_select.h and the AMOLED branch below)
 *
 * The two LCD boards below are described first; the AMOLED board differs
 * enough (QSPI panel, PMIC, I2S codec, no TF slot) that it gets its own
 * branch, and its own driver file, board_amoled_drivers.h.
 *
 * Both boards use the SAME 1.47" 172x320 panel: JD9853 controller driven with
 * the ST7789 command set, plus an AXS5106L capacitive touch controller on I2C.
 * lcd_reg_init() is therefore identical on both and needs no board switch.
 *
 * Selection is on CONFIG_IDF_TARGET_*, which the ESP32 core always defines.
 * This deliberately does NOT key off ARDUINO_<BOARD> variant macros, because
 * those depend on which board entry the user happens to pick in the IDE.
 *
 * ---------------------------------------------------------------------------
 * PROVENANCE — where these numbers come from
 *   C6: the values this firmware has been running on since v1.0, cross-checked
 *       against docs.waveshare.com/ESP32-C6-Touch-LCD-1.47 pinout table.
 *   S3: decoded from the official Waveshare schematic netlist
 *       (ESP32-S3-Touch-LCD-1.47 schematic, net labels LCD_*, TP_*, SD_*,
 *       BAT_ADC). Display pins additionally confirmed against Waveshare's own
 *       01_gfx_helloworld Arduino demo.
 *
 *   !! LCD_RST on the S3 — SETTLED at 40; Waveshare's own demo is wrong !!
 *   The schematic nets say  IO40 = LCD_RST  and  IO47 = TP_RST.
 *   Waveshare's Arduino demo passes 47 as the panel reset pin, which is in fact
 *   the TOUCH reset line. Their example is buggy: it appears to work only
 *   because the JD9853 self-resets at power-on, so driving the wrong pin does no
 *   visible harm. 40 is confirmed working on hardware, and 47 stays where it
 *   belongs, on Touch_RST. Do not "fix" this by copying the demo.
 * ---------------------------------------------------------------------------
 */

#pragma once

#include "board_select.h"

// ══════════════════════════════════════════════════════════════════════════════
//  ESP32-S3-Touch-AMOLED-1.75C  (opt-in: -DBOARD_AMOLED_175C=1 or board_select.h)
// ══════════════════════════════════════════════════════════════════════════════
//  Tested FIRST because it is also an ESP32-S3: left to the chip check below,
//  it would silently compile as the S3 LCD board.
//
// ---------------------------------------------------------------------------
//  PROVENANCE
//    Pins: decoded from the official schematic
//      (waveshareteam/ESP32-S3-Touch-AMOLED-1.75C, hardware/schematic/*.pdf),
//      net labels LCD_*, QSPI_*, TP_*, PA_CTRL, and cross-checked against
//      examples/arduino/libraries/board_config/pin_config.h in the same repo.
//    Driver classes and the ES8311 register sequence: taken from that repo's
//      Arduino examples 01_HelloWorld, 05_LVGL_Widgets (13_LVGL_Widgets.ino),
//      03_LVGL_AXP2101_ADC_Data and 07_ES8311 — and re-verified against the
//      library versions this project pins (GFX 1.7.0, SensorLib 0.5.2,
//      XPowersLib 0.3.3), which is what CI actually builds with.
//
//  !! LCD reset is GPIO1, touch reset is GPIO2 — they are NOT shared !!
//  Issue #88 listed "LCD RST=2, shared with touch". The schematic says
//  GPIO1 = LCD_RESET and GPIO2 = TP_RESET, and Waveshare's pin_config.h agrees
//  (LCD_RESET 1, TP_RST 2). Two separate lines; driving 2 as the panel reset
//  would reset the touch controller instead.
//
//  !! Display geometry — round UI + a centred 320x172 "legacy stage" !!
//  LVGL drives the whole 466x466 panel (DISP_H_RES/DISP_V_RES). The screens
//  you see most — home clock, emotion GIFs, analog clock, status, battery,
//  shutdown and alarm warning — have round layouts that use the full circle
//  (BOARD_ROUND_UI). Everything else in the application (carousel editors,
//  apps menu, games, Bingo, metronome, macroPad...) is still laid out in
//  absolute 320x172 coordinates, so the sketch builds it inside a 320x172
//  container centred on the panel, on a black backdrop that covers the round
//  home while one of those screens is open. Those screens look and behave
//  exactly as on the 1.47" boards (same physical size at ~266ppi) and can be
//  moved to round layouts one at a time. See "legacy stage" in the sketch.
// ---------------------------------------------------------------------------
#if defined(BOARD_AMOLED_175C)

  #if !defined(CONFIG_IDF_TARGET_ESP32S3)
    #error "BOARD_AMOLED_175C is an ESP32-S3 board — select 'ESP32S3 Dev Module' in Tools > Board."
  #endif

  #define BOARD_NAME        "ESP32-S3-Touch-AMOLED-1.75C"
  #define BOARD_IS_AMOLED_175C 1

  // Display — CO5300 over QSPI, on its own pins
  #define LCD_CS            12
  #define LCD_SCK           38    // QSPI_SCL
  #define LCD_SDIO0         4
  #define LCD_SDIO1         5
  #define LCD_SDIO2         6
  #define LCD_SDIO3         7
  #define LCD_RST           1     // schematic net LCD_RESET (see note above)
  #define LCD_TE            13    // tearing-effect output; not used yet
  // No GFX_BL: an AMOLED has no backlight. Brightness is CO5300 command 0x51
  // (Write Display Brightness), which Arduino_CO5300::setBrightness() sends.

  // Shared I2C bus: touch, IMU, PMIC and audio codec all sit on it
  //   CST9217 touch 0x5A · QMI8658 IMU 0x6B · AXP2101 PMIC 0x34 · ES8311 0x18
  #define Touch_I2C_SDA     15
  #define Touch_I2C_SCL     14
  #define Touch_RST         2     // schematic net TP_RESET
  #define Touch_INT         11    // schematic net TP_INT
  #define TOUCH_I2C_ADDR    0x5A
  #define PMIC_I2C_ADDR     0x34
  #define ES8311_I2C_ADDR   0x18

  // Audio — ES8311 codec on I2S, NS4150B class-D amp behind PA_CTRL
  #define I2S_MCLK_PIN      16
  #define I2S_SCLK_PIN      9
  #define I2S_LRCK_PIN      45
  #define I2S_DOUT_PIN      8     // ESP32 -> ES8311 DSDIN
  #define I2S_DIN_PIN       10    // ES7210 mic ADC -> ESP32 (guitar tuner)
  #define AMP_EN_PIN        46    // PA_CTRL, active HIGH

  #define BOARD_HAS_IMU     1     // QMI8658 at 0x6B on the shared bus — tilt features on
  #define BOARD_HAS_JOYSTICK 0    // the IMU steers the tilt games, as on the C6

  // No TF slot on this board at all. Storage is LittleFS on internal flash.
  #define BOARD_HAS_SD             0
  #define BOARD_SD_SHARES_LCD_BUS  0
  #define BOARD_HAS_INTERNAL_FS    0   // FFat path (card mirroring) not used here
  #define BOARD_HAS_LITTLEFS       1

  #define BOARD_HAS_PMIC           1   // AXP2101: battery voltage, charging
  #define BOARD_HAS_SPEAKER        1   // ES8311 + NS4150B + speaker
  #define BOARD_HAS_VOLUME_CONTROL 1   // ES8311 DAC volume register 0x32
  #define BOARD_HAS_MICROPHONE     1   // 2 MEMS mics on an ES7210 ADC: guitar tuner

  // BOOT button on GPIO0 (an RTC GPIO on the S3) wakes the board from deep
  // sleep, in addition to the alarm timer. The PWR button goes to the AXP2101's
  // PWRON pin, not to a GPIO, so it cannot be a wake source: a long press on it
  // is the PMIC's own hard power-off.
  #define BOARD_HAS_EXT0_WAKEUP    1
  #define BOARD_EXT0_WAKEUP_PIN    0

  // Same chip and USB wiring as the S3 LCD board: native USB-OTG, BOOT on GPIO0.
  #define BOARD_HAS_USB_HID 1
  #define BOARD_USB_BOOT_PIN 0
  #define BOARD_EXPECTS_PSRAM 1

  // Panel geometry. CO5300 needs a 6-column offset on this glass (Waveshare's
  // examples pass col_offset1 = 6) and partial updates that start on an even
  // pixel and are an even number of pixels wide/high.
  #define LCD_H_RES         466
  #define LCD_V_RES         466
  #define LCD_COL_OFFSET    6
  #define LCD_ROW_OFFSET    0
  #define ROTATION          0     // panel native orientation, as in Waveshare's examples
  #define BOARD_PANEL_NEEDS_EVEN_AREAS 1

  // LVGL resolution = the whole round panel.
  #define DISP_H_RES        466
  #define DISP_V_RES        466
  #define BOARD_ROUND_UI    1

  // The 320x172 legacy stage, centred on the panel (see the note above).
  // 72 rather than the exact-centre 73 keeps it on even pixels.
  #define UI_H_RES          320
  #define UI_V_RES          172
  #define BOARD_VIEW_X      72    // (466 - 320) / 2 = 73, rounded down to even
  #define BOARD_VIEW_Y      146   // (466 - 172) / 2

  // Buttons:
  //   PWR  short   display on/off (clock keeps running; alarms turn it on)
  //   PWR  hold    real power-off: at 1.5 s "keep holding" + 3 s countdown;
  //                letting go cancels, reaching 0 makes the PMIC cut every
  //                rail (PWR turns it back on; alarms cannot fire)
  //   PWR  6 s     the PMIC's own hard power-off
  //   BOOT short   back to the home clock from any screen; on the home clock: Waldo (waldo_pet.h)
  //   BOOT 1.5 s   the Settings menu, from any screen
  //   BOOT + PWR   hold BOOT, then PWR 1.5 s: USB download mode for flashing
  //                (this board has no RESET key — see board_amoled_drivers.h)
  //   BOOT         also wakes the board from deep sleep
  #define BOARD_HAS_DISPLAY_BUTTON 1
  #define BOARD_HAS_QUICK_SETTINGS 1
  // Pocket-watch touch: no single-tap actions on the home clock or the analog
  // clock (long-press only), and the settings that used to hang off them live
  // in the BOOT long-press menu instead. See README "Pocket-safe touch".
  #define BOARD_POCKET_TOUCH 1

  // 40-line partial buffer (25.6 KB internal RAM). The QSPI write is synchronous,
  // so fewer, larger flushes are what buys frame rate here.
  #define BOARD_LVGL_BUF_LINES 40

  // QMI8658 axis remap. The IMU is soldered at a different angle relative to
  // the screen on this PCB than on the C6. Every game expects the C6 convention
  // (accelY > 0 = device tipped right in landscape, accelX > 0 = tipped
  // towards the user), so the raw reading is remapped once, right after each
  // getAccel(). Identity until verified on hardware — flip these if tilt
  // steering goes the wrong way (see README, "AMOLED: hardware checklist").
  // Y (left/right) confirmed reversed on hardware: brightness tilt went the
  // wrong way. X (forward/back) not yet checked — see the README checklist.
  #define BOARD_IMU_SWAP_XY  0
  #define BOARD_IMU_INVERT_X 0
  #define BOARD_IMU_INVERT_Y 1

  // Tone loudness: the original firmware drives the passive buzzer at duty
  // 80..128 out of 255. Duty 128 is mapped to this peak sample amplitude
  // (of 32767), and ES8311 DAC volume sets the analogue gain on top.
  #define BOARD_TONE_AMPLITUDE   6000
  #define BOARD_SPEAKER_VOLUME   80    // percent, ES8311 register 0x32, until config.ini [audio] volume is read

  #define BOARD_NEW_LCD_BUS() \
      new Arduino_ESP32QSPI(LCD_CS, LCD_SCK, LCD_SDIO0, LCD_SDIO1, LCD_SDIO2, LCD_SDIO3)

  #define BOARD_NEW_LCD_DRIVER(bus) \
      new Arduino_CO5300((bus), LCD_RST, 0 /* rotation */, LCD_H_RES, LCD_V_RES, \
                         LCD_COL_OFFSET, LCD_ROW_OFFSET, 0, 0)

  // Hardware hooks — implemented in board_amoled_drivers.h, which the sketch
  // includes right after `gfx` is constructed.
  #define BOARD_PANEL_INIT()          do { } while (0)   // CO5300 init lives in begin()
  #define BOARD_PMIC_INIT()           amoled_pmic_init()
  #define BOARD_TOUCH_INIT()          amoled_touch_init()
  #define BOARD_BUZZER_INIT()         amoled_audio_init()
  #define BOARD_BUZZER_WRITE(duty)    amoled_tone_duty(duty)
  #define BOARD_BUZZER_FREQ(hz)       amoled_tone_freq(hz)
  #define BOARD_HAS_SFX_SYNTH         1   // noise + decaying voices (SFX codes)
  #define BOARD_BACKLIGHT_INIT(level) amoled_set_brightness(level)
  #define BOARD_SET_BACKLIGHT(level)  amoled_set_brightness(level)
  #define BOARD_DISPLAY_SLEEP()       amoled_prepare_sleep()
  #define BOARD_BATTERY_MV()          amoled_battery_mv()
  #define BOARD_BATTERY_RAW()         amoled_battery_mv()
  #define BOARD_BATTERY_RAW_LABEL     "PMIC mV"   // no ADC count to show; the gauge's mV
  #define BOARD_VOLUME_SET(pct)       amoled_volume_set(pct)
  // Keep the speaker amp powered while a timing-critical screen is open
  // (Metronome, ToneQuest), so no note waits for the amp to wake up.
  #define BOARD_SPEAKER_HOLD(on)      amoled_amp_hold(on)
  // Short sound after a long silence: is the amp up, and wake it for `ms`
  #define BOARD_SPEAKER_READY()       (amoled_amp_is_on)
  #define BOARD_SPEAKER_WARM(ms)      amoled_amp_warm(ms)
  #define BOARD_IMU_REMAP(a)          amoled_imu_remap(a)
  #define BOARD_DISPLAY_BUTTON_POLL() amoled_display_button_poll()
  #define BOARD_PMIC_POWER_OFF()      amoled_power_off()
  #define BOARD_DISPLAY_WAKE()        amoled_display_set_off(false)
  // Display off as a PWR click does (not BOARD_DISPLAY_SLEEP, which is the
  // pre-deep-sleep shutdown of panel, touch, amp and mics)
  #define BOARD_DISPLAY_OFF()         amoled_display_set_off(true)
  #define BOARD_DISPLAY_IS_OFF()      (amoled_disp_off)
  // Lit only for a status bubble (mute, USB): a PWR click clears it = stay on
  #define BOARD_DARK_TOAST_SET(v)     (amoled_dark_toast = (v))
  #define BOARD_DARK_TOAST()          (amoled_dark_toast)
  // Shortcuts: what a BOARD_BTN_*_MULTI event was
  #define BOARD_PWR_MULTI_N()         (amoled_pwr_multi_n)
  #define BOARD_PWR_MULTI_DARK()      (amoled_pwr_multi_dark)
  #define BOARD_BOOT_MULTI_N()        (amoled_boot_multi_n)
  #define BOARD_BOOT_MULTI_ENABLE(on) (amoled_boot_multi = (on))
  // A screen can claim PWR clicks (stopwatch): each click is reported at once
  // as BOARD_BTN_PWR_CLICK, timestamped, instead of switching the display
  #define BOARD_PWR_CAPTURE(on)       amoled_pwr_capture_set(on)
  #define BOARD_PWR_CLICK_US()        (amoled_pwr_click_us)
  #define BOARD_PMIC_TEMP_C()         amoled_pmic_temp_c()   // AXP2101 die, °C (NAN if absent)
  #define BOARD_CHARGE_STATE()        amoled_charge_state()  // 0 battery, 1 charging, 2 on USB, full
  // QMI8658 hardware step counter (Waldo, steps complication). It counts on
  // its own, also while the ESP32 is in deep sleep (the IMU stays powered).
  #define BOARD_HAS_PEDOMETER         1
  #define BOARD_PEDO_READ()           amoled_pedo_read()     // chip count, or -1
  #define BOARD_PEDO_RUNNING()        amoled_pedo_running()  // counter was enabled
  #define BOARD_PEDO_SETUP()          amoled_pedo_setup()    // after imu.init()
  // Guitar tuner: mics + pitch detector (board_amoled_drivers.h)
  #define BOARD_MIC_START()           amoled_mic_start()
  #define BOARD_MIC_STOP()            amoled_mic_stop()
  #define BOARD_TUNER_HZ()            ((float)amoled_tuner_hz)
  #define BOARD_TUNER_SEQ()           ((uint32_t)amoled_tuner_seq)

// ══════════════════════════════════════════════════════════════════════════════
//  ESP32-C6-Touch-LCD-1.47
// ══════════════════════════════════════════════════════════════════════════════
#elif defined(CONFIG_IDF_TARGET_ESP32C6)

  #define BOARD_NAME        "ESP32-C6-Touch-LCD-1.47"

  // Display — shares the SPI bus with the TF card slot
  #define LCD_SCK           1
  #define LCD_MOSI          2
  #define LCD_CS            14
  #define LCD_DC            15
  #define LCD_RST           22
  #define GFX_BL            23

  // TF card — SAME bus as the display (GPIO1/2 shared, see Waveshare notes)
  #define SD_CS             4
  #define SD_SCK            1
  #define SD_MOSI           2
  #define SD_MISO           3

  // Touch — AXS5106L on the shared I2C bus
  #define Touch_I2C_SDA     18
  #define Touch_I2C_SCL     19
  #define Touch_RST         20
  #define Touch_INT         21

  #define BAT_PIN           0     // BAT_ADC, 200K/100K divider -> VBAT = ADC x 3
  #define BUZZER_PIN        5     // external passive buzzer, GPIO5 -> GND

  #define BOARD_HAS_IMU     1     // QMI8658A at 0x6B, shares I2C with touch
  #define BOARD_SD_SHARES_LCD_BUS 1

  // The tilt games steer by the IMU here, so the external-joystick input is not
  // compiled in at all: no pins are claimed, no ADC is read and the "Extra
  // Games" setting never appears. See the S3 branch for the feature itself.
  #define BOARD_HAS_JOYSTICK 0

  // No USB-OTG/device peripheral on this chip — only USB-Serial-JTAG, which
  // cannot present USB HID. The USB mouse-jiggler feature self-disables here.
  #define BOARD_HAS_USB_HID 0

  // No PSRAM on this chip at all, so a GIF that doesn't fit really is about the
  // asset size here — there is no menu option that could add headroom.
  #define BOARD_EXPECTS_PSRAM 0

  // partitions/esp32c6-ffat-8MB.csv provides a 4.9MB 'ffat' partition (the
  // C6 counterpart of the S3's 9.9MB one), so this board also runs with no
  // card. STORAGE falls back to it when no SD is mounted, a card is mirrored
  // onto it at boot, and FFat.begin(true) formats it once on a virgin board —
  // or on one upgraded from the old SPIFFS layout, whose leftovers fail to
  // mount as FAT.
  #define BOARD_HAS_INTERNAL_FS   1

  // The C6 has only one general-purpose SPI host, shared by LCD and SD.
  // Arduino_HWSPI rides the global `SPI` object that setup() already begins.
  #define BOARD_NEW_LCD_BUS() \
      new Arduino_HWSPI(LCD_DC, LCD_CS, LCD_SCK, LCD_MOSI)

// ══════════════════════════════════════════════════════════════════════════════
//  ESP32-S3-Touch-LCD-1.47
// ══════════════════════════════════════════════════════════════════════════════
#elif defined(CONFIG_IDF_TARGET_ESP32S3)

  #define BOARD_NAME        "ESP32-S3-Touch-LCD-1.47"

  // Display — on its OWN pins, completely separate from the TF card
  #define LCD_SCK           38
  #define LCD_MOSI          39
  #define LCD_CS            21
  #define LCD_DC            45
  #define LCD_RST           40    // schematic net LCD_RST; confirmed on hardware
                                  // (NOT 47 — that is Touch_RST; see header note)
  #define GFX_BL            46    // drives LEDK through the 8050 transistor

  // TF card — dedicated pins. The slot is wired for BOTH SDMMC and SPI mode
  // (nets are labelled SD_D0..SD_D3/SD_CLK/SD_CMD *and* SD_MISO/SD_MOSI/
  // SD_SCLK/SD_CS, with 10K pull-ups on every line). We use SPI mode so the
  // existing SD.h / LVGL filesystem bridge needs no changes at all.
  #define SD_CS             14    // SD_D3 / SD_CS
  #define SD_SCK            16    // SD_CLK
  #define SD_MOSI           15    // SD_CMD
  #define SD_MISO           17    // SD_D0

  // Touch — AXS5106L, same part as the C6, different pins
  #define Touch_I2C_SDA     42
  #define Touch_I2C_SCL     41
  #define Touch_RST         47
  #define Touch_INT         48

  #define BAT_PIN           12    // BAT_ADC, also a 200K/100K divider -> x3
  #define BUZZER_PIN        5     // GPIO5 is free and broken out on header P1

  #define BOARD_HAS_IMU     0     // no IMU on this board — tilt features self-disable
  #define BOARD_SD_SHARES_LCD_BUS 0

  // ── Optional external KY-023 analog joystick ───────────────────────────────
  // With no IMU the four tilt-steered games (Tennis Letters, Letters Rain,
  // Snake Letters, ToneQuest) have nothing to steer them, so this board can
  // take a KY-023 on the expansion header instead. Opt-in: nothing is claimed
  // until [joystick] extra_games is turned on, from the USB carousel or
  // config.ini.
  //
  // PROVENANCE — decoded from the S3 schematic netlist. Nets IO8/IO9/IO10 each
  // appear exactly twice, at the module pin and at the P1 "PIN OUT" header, so
  // nothing on the board contends for them:
  //
  //     P1.20 = IO8    P1.18 = IO9    P1.16 = IO10
  //     P1.6/P1.8 = VCC3V3            P1.3/P1.4 = GND
  //
  // Constraints behind the choice: ADC1 only (GPIO1-10), because ADC2 cannot be
  // read while WiFi is up; GPIO3 is a strapping pin; GPIO5 is the buzzer, one
  // header position away at P1.19. None of 8/9/10 is a strapping pin on the S3
  // (those are 0, 3, 45, 46).
  //
  // !! Power the module from 3V3, never from 5V. The KY-023 is a plain divider
  // !! with no level shifting, so a 5V rail puts up to 5V straight onto an ADC
  // !! input whose absolute maximum is VDD+0.3.
  #define BOARD_HAS_JOYSTICK 1
  //
  // JOY_VRX / JOY_VRY / JOY_SW are named after the module's own silkscreen, so
  // they match the wire you are holding. The module's axes are turned 90° from
  // the screen's: its VRy pot moves things left/right on screen and its VRx pot
  // up/down. The driver reads the screen-axis aliases below, never VRx/VRy
  // directly, so that mapping lives only here.
  #define JOY_SW            8    // module SW  — digital, INPUT_PULLUP — header P1.20
  #define JOY_VRY           9    // module VRy — ADC1_CH8 — header P1.18
  #define JOY_VRX           10   // module VRx — ADC1_CH9 — header P1.16
  #define JOY_PIN_SCREEN_X  JOY_VRY   // on-screen left/right
  #define JOY_PIN_SCREEN_Y  JOY_VRX   // on-screen up/down

  // Native USB-OTG peripheral — can present a composite CDC/HID device.
  // NOTE: assumes the BOOT button is wired to GPIO0 (standard on ESP32-S3
  // dev boards, and nothing else in this file claims GPIO0). The C6 variant
  // of this board wires BOOT to GPIO9 instead (see README), so this has not
  // been taken for granted — verify against the S3 schematic if the USB
  // recovery hatch (hold BOOT through power-up to force Serial-only) doesn't
  // respond on real hardware.
  #define BOARD_HAS_USB_HID 1
  #define BOARD_USB_BOOT_PIN 0

  // 8MB OPI PSRAM, which the GIF canvas depends on (see show_gif_fullscreen()).
  // It only joins the heap when Tools -> PSRAM is set to "OPI PSRAM"; left
  // Disabled, the core never gets -DBOARD_HAS_PSRAM and never calls psramInit(),
  // so the canvas falls back to internal SRAM and no longer fits. This flag lets
  // that shortfall be reported as the misconfiguration it usually is rather than
  // as an oversized asset.
  #define BOARD_EXPECTS_PSRAM 1

  // PartitionScheme=app3M_fat9M_16MB provides a 9.9MB 'ffat' partition, so the
  // firmware can run with no card at all. STORAGE falls back to it when no SD
  // is mounted; FFat.begin(true) formats it once on a virgin board.
  #define BOARD_HAS_INTERNAL_FS   1

  // The S3 has two free SPI hosts. Arduino's global `SPI` defaults to FSPI
  // (SPI2) and we keep that for the TF card, so the panel is given HSPI (SPI3)
  // explicitly. Passing the default would put both on FSPI and they would fight.
  #define BOARD_NEW_LCD_BUS() \
      new Arduino_ESP32SPI(LCD_DC, LCD_CS, LCD_SCK, LCD_MOSI, GFX_NOT_DEFINED, HSPI)

#else
  #error "Unsupported target. Select 'ESP32C6 Dev Module' or 'ESP32S3 Dev Module' in Tools > Board (for the AMOLED-1.75C also see board_select.h)."
#endif

// ══════════════════════════════════════════════════════════════════════════════
//  Common to every target
// ══════════════════════════════════════════════════════════════════════════════

// A board that never declared itself has no joystick. Stated here rather than
// left undefined so `#if BOARD_HAS_JOYSTICK` is always a real test and a new
// board branch cannot silently compile the feature in by omission.
#ifndef BOARD_HAS_JOYSTICK
  #define BOARD_HAS_JOYSTICK 0
#endif

#ifndef BOARD_IS_AMOLED_175C
  #define BOARD_IS_AMOLED_175C 0
#endif

// ── Capability flags the AMOLED board introduced ─────────────────────────────
// Defaulted here to what both LCD boards already are, so their branches above
// stay exactly as they were and every `#if` below is a real test.
#ifndef BOARD_HAS_SD
  #define BOARD_HAS_SD             1   // TF slot present (SPI mode)
#endif
#ifndef BOARD_HAS_LITTLEFS
  #define BOARD_HAS_LITTLEFS       0
#endif
#ifndef BOARD_HAS_PMIC
  #define BOARD_HAS_PMIC           0
#endif
#ifndef BOARD_HAS_SPEAKER
  #define BOARD_HAS_SPEAKER        0   // passive buzzer only
#endif
#ifndef BOARD_HAS_VOLUME_CONTROL
  #define BOARD_HAS_VOLUME_CONTROL 0
#endif
#ifndef BOARD_HAS_EXT0_WAKEUP
  #define BOARD_HAS_EXT0_WAKEUP    0   // alarm timer and RESET only
#endif
#ifndef BOARD_PANEL_NEEDS_EVEN_AREAS
  #define BOARD_PANEL_NEEDS_EVEN_AREAS 0
#endif

// ── Panel geometry — both LCD boards (JD9853, 172x320, 34px col offset) ──────
#ifndef LCD_H_RES
  #define LCD_H_RES         172
  #define LCD_V_RES         320
  #define LCD_COL_OFFSET    34
  #define LCD_ROW_OFFSET    0
#endif

#ifndef ROTATION
  #define ROTATION          1     // landscape, 320x172
#endif

// The application's own frame. On the LCD boards it IS the rotated panel and
// the whole LVGL display, so there is no stage and no offset.
#ifndef UI_H_RES
  #define UI_H_RES          320
  #define UI_V_RES          172
  #define BOARD_VIEW_X      0
  #define BOARD_VIEW_Y      0
#endif
#ifndef DISP_H_RES
  #define DISP_H_RES        UI_H_RES
  #define DISP_V_RES        UI_V_RES
#endif
#ifndef BOARD_ROUND_UI
  #define BOARD_ROUND_UI    0
#endif
#ifndef BOARD_HAS_DISPLAY_BUTTON
  #define BOARD_HAS_DISPLAY_BUTTON 0
#endif
#ifndef BOARD_POCKET_TOUCH
  #define BOARD_POCKET_TOUCH 0
#endif
#ifndef BOARD_HAS_MICROPHONE
  #define BOARD_HAS_MICROPHONE 0
#endif
#ifndef BOARD_HAS_QUICK_SETTINGS
  #define BOARD_HAS_QUICK_SETTINGS 0
#endif

// Events returned by BOARD_DISPLAY_BUTTON_POLL() (a bitmask; 0 = nothing).
#define BOARD_BTN_POWER_LONG  0x01   // power-off popup
#define BOARD_BTN_HOME        0x02   // back to the home clock
#define BOARD_BTN_SETTINGS    0x04   // quick-settings menu
#define BOARD_BTN_POWER_UP    0x08   // PWR released (ends a "keep holding" countdown)
#define BOARD_BTN_PWR_MULTI   0x10   // PWR double/triple click (count, dark: see the AMOLED hooks)
#define BOARD_BTN_COMBO       0x20   // PWR click while BOOT is held
#define BOARD_BTN_BOOT_MULTI  0x40   // BOOT double/triple click (only counted when assigned)
#define BOARD_BTN_PWR_CLICK   0x80   // PWR click while a screen has claimed it (stopwatch)

#ifndef BOARD_LVGL_BUF_LINES
  #define BOARD_LVGL_BUF_LINES 20
#endif

// ══════════════════════════════════════════════════════════════════════════════
//  Hardware hooks — the LCD boards' implementations
// ══════════════════════════════════════════════════════════════════════════════
// Each of these is exactly the call the sketch used to make inline, moved here
// so the AMOLED board can supply its own. Nothing about timing, duty, frequency
// or order changes on the C6 or the S3 LCD board.
#if !BOARD_IS_AMOLED_175C

  #define BOARD_NEW_LCD_DRIVER(bus) \
      new Arduino_ST7789((bus), LCD_RST, 0 /* rotation */, false /* IPS */, \
                         LCD_H_RES, LCD_V_RES, \
                         LCD_COL_OFFSET, LCD_ROW_OFFSET, LCD_COL_OFFSET, LCD_ROW_OFFSET)

  #define BOARD_PANEL_INIT()          lcd_reg_init()
  #define BOARD_PMIC_INIT()           do { } while (0)
  #define BOARD_PMIC_POWER_OFF()      do { } while (0)   // no PMIC: never called
  #define BOARD_TOUCH_INIT() \
      bsp_touch_init(&Wire, Touch_RST, Touch_INT, \
                     gfx->getRotation(), gfx->width(), gfx->height())

  // Passive buzzer on LEDC. 8-bit duty; 128 = 50% square wave = loudest.
  #define BOARD_BUZZER_INIT() \
      do { ledcAttach(BUZZER_PIN, 2000, 8); ledcWrite(BUZZER_PIN, 0); } while (0)
  #define BOARD_BUZZER_WRITE(duty)    ledcWrite(BUZZER_PIN, (duty))
  #define BOARD_BUZZER_FREQ(hz)       ledcChangeFrequency(BUZZER_PIN, (hz), 8)

  // LED backlight on LEDC, 0..255.
  #define BOARD_BACKLIGHT_INIT(level) \
      do { ledcAttach(GFX_BL, BL_PWM_FREQ, BL_PWM_RESOLUTION); \
           ledcWrite(GFX_BL, (level)); } while (0)
  #define BOARD_SET_BACKLIGHT(level)  ledcWrite(GFX_BL, (level))
  #define BOARD_DISPLAY_SLEEP()       ledcWrite(GFX_BL, 0)

  // BAT_ADC through the 200K/100K divider: VBAT = ADC millivolts x 3.
  #define BOARD_BATTERY_MV()          ((uint32_t)analogReadMilliVolts(BAT_PIN) * 3u)
  #define BOARD_BATTERY_RAW()         analogRead(BAT_PIN)
  #define BOARD_BATTERY_RAW_LABEL     "ADC raw"

  #define BOARD_VOLUME_SET(pct)       do { (void)(pct); } while (0)
  #define BOARD_SPEAKER_HOLD(on)      do { (void)(on); } while (0)   // passive buzzer: always ready
  #define BOARD_SPEAKER_READY()       (true)
  #define BOARD_SPEAKER_WARM(ms)      do { (void)(ms); } while (0)
  #define BOARD_IMU_REMAP(a)          do { } while (0)
  #define BOARD_DISPLAY_BUTTON_POLL() (0)         // BOARD_BTN_* bitmask
  #define BOARD_DISPLAY_WAKE()        do { } while (0)
  #define BOARD_DISPLAY_OFF()         do { } while (0)
  #define BOARD_DISPLAY_IS_OFF()      (false)
  #define BOARD_DARK_TOAST_SET(v)     do { } while (0)
  #define BOARD_DARK_TOAST()          (false)
  #define BOARD_PMIC_TEMP_C()         (NAN)                  // no power-management chip
  // The 1.47" boards' charger has no status line to a GPIO (only its LED),
  // so the firmware cannot tell charging from running on battery.
  #define BOARD_CHARGE_STATE()        (0)
  #define BOARD_HAS_PEDOMETER         0
  #define BOARD_PEDO_READ()           (-1L)
  #define BOARD_PEDO_RUNNING()        (false)
  #define BOARD_PEDO_SETUP()          (false)

#endif

// Convenience wrappers named in issue #88. Built on the two primitives above,
// so they behave identically on every board.
#ifndef BOARD_HAS_SFX_SYNTH
#define BOARD_HAS_SFX_SYNTH 0   // passive buzzer: SFX codes play as plain tones
#endif
#define BOARD_TONE_START(hz)  do { BOARD_BUZZER_FREQ(hz); BOARD_BUZZER_WRITE(128); } while (0)
#define BOARD_TONE_STOP()     BOARD_BUZZER_WRITE(0)

// MP3 playback is a separate issue. These exist so call sites can be written
// against them now; on every board today they report "not playing".
#define BOARD_PLAY_MP3(path)  (false)
#define BOARD_STOP_MP3()      do { } while (0)
#define BOARD_SPEAKER_BUSY()  (false)

