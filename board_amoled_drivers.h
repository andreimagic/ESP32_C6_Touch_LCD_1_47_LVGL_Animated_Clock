/*
 * board_amoled_drivers.h — hardware drivers for the ESP32-S3-Touch-AMOLED-1.75C
 *
 * Compiled ONLY for that board (BOARD_IS_AMOLED_175C). On the C6 and S3 LCD
 * builds this file reduces to nothing, so neither SensorLib nor XPowersLib is
 * needed to build them.
 *
 * Included from the sketch right after `gfx` is constructed, because the
 * brightness and sleep helpers below drive the panel through it. Everything
 * here is reached through the BOARD_* macros in board_config.h; the
 * application never calls these functions by name.
 *
 *   AXP2101 PMIC        battery voltage for the existing percent curve
 *   CST9217 touch       LVGL pointer input over the whole round panel
 *   PWR button          short = display on/off, long = power-off popup
 *                       (via the AXP2101 IRQ flags)
 *   BOOT button         short = home, long = quick settings (GPIO0)
 *   ES8311 codec + amp  the buzzer's square-wave tones, generated over I2S
 *   CO5300 panel        brightness (command 0x51), display-off for sleep
 *   QMI8658 axes        remap into the C6's tilt convention
 *
 * Threading
 *   Everything except the tone generator runs on the Arduino loop task, i.e.
 *   the LVGL thread, which is also the only user of the shared I2C bus after
 *   setup(). The tone generator is its own FreeRTOS task that only touches I2S
 *   and the amp-enable GPIO, and it takes its orders from two volatile words.
 *   amoled_tone_freq()/amoled_tone_duty() therefore do nothing but store a
 *   value, which keeps them safe from the metronome's hardware-timer callback,
 *   exactly as the ledcWrite() calls they replace were.
 */

#pragma once

#if BOARD_IS_AMOLED_175C

#include <Wire.h>
#include <driver/i2s_std.h>
#include <driver/gpio.h>
#include <driver/rtc_io.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_system.h>
#include <soc/rtc_cntl_reg.h>
#include "esp32-hal-tinyusb.h"     // usb_persist_restart()

#define XPOWERS_CHIP_AXP2101
#include <XPowersLib.h>          // XPowersLib 0.3.3 (Library Manager)
#include <TouchDrvCST.hpp>       // SensorLib 0.5.2  (Library Manager): CST9217

// ══════════════════════════════════════════════════════════════════════════════
//  CO5300 panel
// ══════════════════════════════════════════════════════════════════════════════
// `gfx` is declared as Arduino_GFX*, which has no setBrightness(); that lives
// on Arduino_OLED. The object really is an Arduino_CO5300 (BOARD_NEW_LCD_DRIVER).
static uint8_t amoled_brightness = 160;   // last level asked for (restored on wake)
static inline void amoled_panel_brightness(uint8_t level)
{
  static_cast<Arduino_CO5300 *>(gfx)->setBrightness(level);
}
static inline void amoled_set_brightness(uint8_t level)
{
  amoled_brightness = level;
  amoled_panel_brightness(level);
}

// Display on/off without sleeping. While off:
//  - touches are ignored, so a palm or pocket cannot press anything on a
//    screen nobody can see;
//  - the BOOT button is ignored too (see amoled_boot_button_poll);
//  - LVGL stops rendering: its refresh timer is paused, so no frame is drawn
//    or pushed over QSPI to a dark panel. Everything else keeps running —
//    clock, alarms, timers, game/screen timers — and keeps invalidating as
//    usual; on wake the timer resumes and the whole screen is redrawn once, so
//    what comes back is the current state, not the frame from when it went
//    dark.
static bool amoled_disp_off = false;
static bool amoled_dark_toast = false;   // lit only for a status bubble (a PWR click keeps it on)

// Two things made the old frame come back on wake (the analog clock showing
// the minute from when it went dark, then jumping):
//  - pausing LVGL's refresh timer did not hold: LVGL resumes it on every
//    invalidation (LV_EVENT_REFR_REQUEST), so it went on rendering in the
//    dark. The sketch now re-pauses it from that event and its flush callback
//    pushes nothing while dark (amoled_disp_off);
//  - drawing the fresh frame before DISPON evidently did not reach the
//    panel's memory while it was in DISPOFF, so DISPON lit the old frame.
// The CO5300 drops memory writes while in DISPOFF (a frame drawn before DISPON
// never arrived; a frame drawn after it is seen being painted top to bottom).
// So: the panel memory is cleared to black just before it goes dark (nothing
// stale can ever show), and on wake the panel is switched on at brightness 0
// — lit but invisible — the whole current frame is drawn into it, and only
// then is the brightness brought back. The new frame appears at once.
static void amoled_redraw_all(lv_display_t *d)
{
  if (!d) return;
  lv_obj_invalidate(lv_display_get_screen_active(d));
  lv_obj_invalidate(lv_display_get_layer_top(d));
  lv_obj_invalidate(lv_display_get_layer_sys(d));
  lv_refr_now(d);
}

static void amoled_display_set_off(bool off)
{
  if (off == amoled_disp_off) return;
  lv_display_t *d = lv_display_get_default();
  lv_timer_t   *refr = d ? lv_display_get_refr_timer(d) : nullptr;
  if (off) {
    amoled_disp_off = true;     // from here the flush callback pushes nothing
    if (refr) lv_timer_pause(refr);
    gfx->fillScreen(RGB565_BLACK);   // panel memory black: nothing stale to show later
    gfx->displayOff();          // CO5300 0x28: panel dark, brightness setting kept
  } else {
    amoled_disp_off = false;
    if (refr) lv_timer_resume(refr);
    amoled_panel_brightness(0); // lit but invisible...
    gfx->displayOn();           // 0x29: accepts memory writes again
    amoled_redraw_all(d);       // ...while the full frame goes in
    amoled_panel_brightness(amoled_brightness);   // then shown, all at once
  }
  Serial.printf("[DISP] display %s\n", off ? "OFF (PWR button, rendering paused)" : "ON");
}

// ══════════════════════════════════════════════════════════════════════════════
//  AXP2101 PMIC
// ══════════════════════════════════════════════════════════════════════════════
static XPowersPMU amoled_pmu;
static bool       amoled_pmu_ok = false;

// The PMIC's own die temperature. It runs the charger, so it is the warmest
// part while charging and the nearest thing this board has to a battery
// temperature (the AXP2101's TS input for a pack thermistor stays disabled:
// a plain two-wire LiPo has none).
static float amoled_pmic_temp_c()
{
  return amoled_pmu_ok ? amoled_pmu.getTemperature() : NAN;
}

// Needs Wire already started on the shared bus (setup() does that first).
static void amoled_boot_button_init();   // BOOT button section below

static void amoled_pmic_init()
{
  amoled_boot_button_init();   // GPIO only — independent of the PMIC answering
  amoled_pmu_ok = amoled_pmu.begin(Wire, PMIC_I2C_ADDR, Touch_I2C_SDA, Touch_I2C_SCL);
  if (!amoled_pmu_ok) {
    Serial.println("    [PMIC] AXP2101 not responding — battery reads as full (4.20V)");
    return;
  }
  // Same configuration as Waveshare's 03_LVGL_AXP2101_ADC_Data example, minus
  // the power-key IRQ, which nothing here consumes.
  amoled_pmu.disableIRQ(XPOWERS_AXP2101_ALL_IRQ);
  amoled_pmu.clearIrqStatus();
  amoled_pmu.setChargeTargetVoltage(XPOWERS_AXP2101_CHG_VOL_4V2);
  amoled_pmu.enableBattDetection();
  amoled_pmu.enableBattVoltageMeasure();
  amoled_pmu.enableVbusVoltageMeasure();
  amoled_pmu.enableSystemVoltageMeasure();
  amoled_pmu.enableTemperatureMeasure();     // die temperature, shown on the Battery screen
  // PWR button -> IRQ flags, polled by amoled_display_button_poll(). The IRQ
  // line itself is not wired to a GPIO on this board, so the flags are read
  // over I2C.
  //   released before 1.5 s  -> SHORT  -> display on/off
  //   held 1.5 s             -> LONG   -> the firmware's power-off popup
  //   held 6 s               -> the PMIC cuts power by itself. This is the
  //                             only true reset this board has (CHIP_PU is
  //                             driven by the PMIC's PWROK; there is no RST
  //                             key), so it is kept short enough to find.
  amoled_pmu.setIrqLevelTime(XPOWERS_AXP2101_IRQ_TIME_1S5);
  amoled_pmu.setPowerKeyPressOffTime(XPOWERS_POWEROFF_6S);
  // Both PWRON edges too: the release ends the "keep holding to power off"
  // countdown. (Which edge is the release depends on the pin's polarity, so
  // either edge after the long press counts.)
  amoled_pmu.enableIRQ(XPOWERS_AXP2101_PKEY_SHORT_IRQ | XPOWERS_AXP2101_PKEY_LONG_IRQ |
                       XPOWERS_AXP2101_PKEY_POSITIVE_IRQ | XPOWERS_AXP2101_PKEY_NEGATIVE_IRQ);
  amoled_pmu.clearIrqStatus();
  Serial.printf("    [PMIC] AXP2101 OK — battery %s, VBUS %s\n",
                amoled_pmu.isBatteryConnect() ? "present" : "absent",
                amoled_pmu.isVbusIn() ? "present" : "absent");
}

// Battery voltage in millivolts, fed into the sketch's existing LiPo curve so
// percentages mean the same thing on every board.
//
// With no cell connected (running from USB alone) the AXP2101 has nothing to
// measure. Reporting that as 0 V would trip the boot-time low-battery gate and
// put a USB-powered board straight back to sleep, so it reads as full instead.
// The same goes for a PMIC that never answered at boot.
// ── BOOT button (GPIO0, active LOW) ─────────────────────────────────────────
// Timed in firmware: released before 1.5 s = back to the home clock, held
// 1.5 s = quick-settings menu (fires while still held). Either one also wakes
// a dark display, since there is no point opening a screen nobody can see.
// GPIO0 is also the deep-sleep wake source and the boot-time USB-recovery
// button; both only look at it before setup() reaches the UI, and a press that
// is still down when polling starts (the wake press, a recovery hold) is
// ignored until released, so neither turns into a display toggle.
#define AMOLED_BOOT_LONG_MS   1500
#define AMOLED_BOOT_MIN_MS      30     // shorter = contact bounce, ignored

static bool     amoled_boot_armed = false;
static bool     amoled_boot_down  = false;
static bool     amoled_boot_fired = false;   // long press (or a BOOT+PWR combo) already reported
static uint32_t amoled_boot_t0    = 0;

// Shortcuts (sketch: [shortcuts]). BOOT double / triple clicks are only
// counted while the sketch has an action on one of them: then a single click
// waits AMOLED_CLICK_GAP to make sure no second one follows before it goes
// home. With nothing assigned BOOT stays instant.
#define AMOLED_CLICK_GAP      400
static bool     amoled_boot_multi   = false;   // set by the sketch
static uint8_t  amoled_boot_clicks  = 0;
static uint32_t amoled_boot_last    = 0;
static uint8_t  amoled_boot_multi_n = 0;       // 2 or 3, with BOARD_BTN_BOOT_MULTI

static void amoled_boot_button_init()
{
  rtc_gpio_deinit((gpio_num_t)BOARD_EXT0_WAKEUP_PIN);   // back from the RTC domain after an ext0 wake
  pinMode(BOARD_EXT0_WAKEUP_PIN, INPUT_PULLUP);
  amoled_boot_armed = digitalRead(BOARD_EXT0_WAKEUP_PIN) == HIGH;
}

// Returns BOARD_BTN_HOME / BOARD_BTN_SETTINGS / 0.
static uint8_t amoled_boot_button_poll()
{
  const bool low = digitalRead(BOARD_EXT0_WAKEUP_PIN) == LOW;
  // Screen off: BOOT does nothing — it neither wakes the display nor acts
  // (only PWR wakes it). A press that is still held when the display comes
  // back must be released first, so it cannot fire as a fresh press then.
  if (amoled_disp_off) {
    amoled_boot_down = false; amoled_boot_armed = !low;
    amoled_boot_clicks = 0;          // a half-finished multi-click is forgotten, not replayed on wake
    return 0;
  }
  if (!amoled_boot_armed) { if (!low) amoled_boot_armed = true; return 0; }

  const uint32_t now = millis();
  if (amoled_boot_clicks && !low && now - amoled_boot_last > AMOLED_CLICK_GAP) {
    const uint8_t n = amoled_boot_clicks;
    amoled_boot_clicks = 0;
    if (n == 1) return BOARD_BTN_HOME;
    amoled_boot_multi_n = n;
    return BOARD_BTN_BOOT_MULTI;
  }
  if (low && !amoled_boot_down) {
    amoled_boot_down  = true;
    amoled_boot_fired = false;
    amoled_boot_t0    = now;
  } else if (low && !amoled_boot_fired && now - amoled_boot_t0 >= AMOLED_BOOT_LONG_MS) {
    amoled_boot_fired  = true;
    amoled_boot_clicks = 0;          // click, then hold: the hold wins — no late "home" closing Settings
    return BOARD_BTN_SETTINGS;
  } else if (!low && amoled_boot_down) {
    amoled_boot_down = false;
    if (!amoled_boot_fired && now - amoled_boot_t0 >= AMOLED_BOOT_MIN_MS) {
      if (!amoled_boot_multi) return BOARD_BTN_HOME;     // nothing assigned: instant
      amoled_boot_last = now;
      if (++amoled_boot_clicks >= 3) {                   // no x4: act at once
        amoled_boot_clicks  = 0;
        amoled_boot_multi_n = 3;
        return BOARD_BTN_BOOT_MULTI;
      }
    }
  }
  return 0;
}

// ── USB download (flashing) mode ────────────────────────────────────────────
// This board has no RESET key, and the S3 only samples BOOT (GPIO0) at a real
// power-on reset — waking from deep sleep with BOOT held just starts the
// firmware again. So the firmware offers its own way in: hold BOOT, then hold
// PWR 1.5 s. It reboots straight into the ROM bootloader, the same thing the
// Arduino IDE's 1200-baud "touch" does, so it works even when the USB persona
// is HID-only or the flasher cannot auto-reset the board.
static void amoled_enter_download_mode()
{
  Serial.println("[PWR] BOOT + PWR — rebooting into USB download mode");
  Serial.flush();
  digitalWrite(AMP_EN_PIN, LOW);   // amp off (the restart stops the tone task)
  // Say so on the panel: the ROM bootloader never touches the display, so the
  // text stays up while flashing. Drawn straight through gfx — LVGL is done.
  amoled_display_set_off(false);
  amoled_set_brightness(160);
  gfx->fillScreen(RGB565_BLACK);
  gfx->setTextColor(RGB565_WHITE);
  gfx->setTextSize(3);
  gfx->setCursor(97, 190);  gfx->print("USB download");
  gfx->setCursor(97, 230);  gfx->print("mode - flash");
  gfx->setTextSize(2);
  gfx->setCursor(85, 280);  gfx->print("hold PWR 6 s to exit");
  delay(100);
#if CONFIG_TINYUSB_ENABLED && !ARDUINO_USB_MODE
  usb_persist_restart(RESTART_BOOTLOADER);   // ROM download over the same USB-OTG port
#else
  REG_WRITE(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
  esp_restart();
#endif
}

// Called every 20 ms from an LVGL timer (the LVGL thread owns the I2C bus).
// BOOT is sampled every call; the PMIC's PWR flags every 5th call (100 ms),
// to keep I2C traffic down. The PWR short press (display on/off) is handled
// here; everything that needs the UI comes back as BOARD_BTN_* bits for the
// sketch. PWR's long press is ignored on a dark display — a short press
// wakes it first.
// PWR clicks are counted, and acted on once no further click follows within
// AMOLED_CLICK_GAP: one = display on/off; two or three = BOARD_BTN_PWR_MULTI
// with the count and whether the display was dark at the first click (the
// sketch's [shortcuts] decide what that does). The cost is that on/off lands
// 0.4 s after the press instead of at once. A PWR click while BOOT is held is
// the BOOT+PWR combo instead. The PMIC is read on every 20 ms poll so that
// quick clicks are not merged into a single short-press flag.
static uint8_t  amoled_pwr_clicks   = 0;
static uint32_t amoled_pwr_last     = 0;
static bool     amoled_pwr_dark0    = false;   // display state at the first click
static uint8_t  amoled_pwr_multi_n  = 0;
static bool     amoled_pwr_multi_dark = false;
// Claimed PWR (stopwatch): no counting, no waiting, no display switching —
// every click goes to the screen with the time it was seen.
static bool     amoled_pwr_capture  = false;
static int64_t  amoled_pwr_click_us = 0;
static inline void amoled_pwr_capture_set(bool on) { amoled_pwr_capture = on; amoled_pwr_clicks = 0; }

static uint8_t amoled_display_button_poll()
{
  uint8_t ev = amoled_boot_button_poll();
  if (!amoled_pmu_ok) return ev;

  const uint32_t now = millis();
  if (amoled_pwr_clicks && now - amoled_pwr_last > AMOLED_CLICK_GAP) {
    const uint8_t n = amoled_pwr_clicks;
    amoled_pwr_clicks = 0;
    if (n == 1) {                                              // a single click
      if (amoled_dark_toast) amoled_dark_toast = false;        // lit for a bubble: stay on
      else amoled_display_set_off(!amoled_disp_off);
    }
    else { amoled_pwr_multi_n = n; amoled_pwr_multi_dark = amoled_pwr_dark0; ev |= BOARD_BTN_PWR_MULTI; }
  }

  amoled_pmu.getIrqStatus();
  const bool pwr_short = amoled_pmu.isPekeyShortPressIrq();
  const bool pwr_long  = amoled_pmu.isPekeyLongPressIrq();
  const bool pwr_edge  = amoled_pmu.isPekeyPositiveIrq() || amoled_pmu.isPekeyNegativeIrq();
  if (!pwr_short && !pwr_long && !pwr_edge) return ev;
  amoled_pmu.clearIrqStatus();
  // Every flag is cleared within 20 ms of being raised, so the press edge
  // (and any contact bounce) is gone long before the 1.5 s long-press flag:
  // an edge seen from then on is the release — even one that arrives in the
  // same read as the long press (let go right at 1.5 s), which the sketch
  // handles by processing POWER_LONG before POWER_UP.
  if (pwr_edge) ev |= BOARD_BTN_POWER_UP;
  // BOOT still held when PWR's long press lands: flashing mode, not power-off.
  if (pwr_long && digitalRead(BOARD_EXT0_WAKEUP_PIN) == LOW) amoled_enter_download_mode();
  if (pwr_short) {
    if (digitalRead(BOARD_EXT0_WAKEUP_PIN) == LOW) {
      // BOOT held + PWR click: the combo. BOOT's own release must not then
      // also count as a click (home).
      ev |= BOARD_BTN_COMBO;
      amoled_boot_fired  = true;
      amoled_boot_clicks = 0;
    } else if (amoled_pwr_capture && !amoled_disp_off) {
      amoled_pwr_click_us = esp_timer_get_time();
      ev |= BOARD_BTN_PWR_CLICK;
    } else {
      if (!amoled_pwr_clicks) amoled_pwr_dark0 = amoled_disp_off || amoled_dark_toast;
      amoled_pwr_last = now;
      if (++amoled_pwr_clicks >= 3) {                  // no x4: act at once
        amoled_pwr_clicks     = 0;
        amoled_pwr_multi_n    = 3;
        amoled_pwr_multi_dark = amoled_pwr_dark0;
        ev |= BOARD_BTN_PWR_MULTI;
      }
    }
  }
  if (pwr_long) amoled_pwr_clicks = 0;
  if (pwr_long && !amoled_disp_off) ev |= BOARD_BTN_POWER_LONG;
  return ev;
}

// Pocket sleep: has PWR been touched? Reads the PMIC's latched flags WITHOUT
// clearing them, so amoled_display_button_poll() still sees and handles the
// press once the sketch is awake again.
static bool amoled_pwr_pending()
{
  if (!amoled_pmu_ok) return false;
  amoled_pmu.getIrqStatus();
  return amoled_pmu.isPekeyShortPressIrq() || amoled_pmu.isPekeyLongPressIrq() ||
         amoled_pmu.isPekeyPositiveIrq()   || amoled_pmu.isPekeyNegativeIrq();
}

// Real power-off: the AXP2101 switches every rail off, the ESP32 included —
// the same state the 6 s PWR hold reaches, but on the firmware's terms. Only a
// PWR press (or the PMIC's power-on rules) brings it back. Returns only if the
// PMIC did not answer, so the caller can fall back to deep sleep.
static void amoled_power_off()
{
  if (!amoled_pmu_ok) return;
  amoled_pmu.shutdown();
}

// ══════════════════════════════════════════════════════════════════════════
//  QMI8658 hardware step counter
// ══════════════════════════════════════════════════════════════════════════
//  The QMI8658 has a pedometer engine of its own: it counts steps from the
//  accelerometer inside the chip, so it keeps counting while the screen is off
//  and while the ESP32 is in deep sleep (the AXP2101 keeps the IMU powered).
//  FastIMU knows nothing about it, so it is driven here with raw registers
//  (sequence as SensorLib's SensorQMI8658::configPedometer / enablePedometer).
//
//  FastIMU's init() soft-resets the chip, which clears the count — so the
//  sketch reads the count left from before (deep sleep) BEFORE imu.init(),
//  then calls amoled_pedo_setup() after it, having set +-4 g through FastIMU
//  (FastIMU's +-16 g left the step thresholds out of reach). Accelerometer and
//  gyroscope then run together at ~112 Hz, as in SensorLib's pedometer example
//  (an accelerometer-only setup did not count on the device).
#define QMI_ADDR        0x6B
#define QMI_CTRL2       0x03
#define QMI_CTRL7       0x08
#define QMI_CTRL8       0x09
#define QMI_CTRL9       0x0A
#define QMI_CAL1_L      0x0B
#define QMI_STATUS_INT  0x2D
#define QMI_STEP_CNT_L  0x5A
#define QMI_CMD_PEDO    0x0D
#define QMI_CMD_PEDO_RESET 0x0F
#define QMI_CTRL3       0x04

static bool qmi_write(uint8_t reg, uint8_t v)
{
  Wire.beginTransmission(QMI_ADDR);
  Wire.write(reg); Wire.write(v);
  return Wire.endTransmission() == 0;
}
static int qmi_read(uint8_t reg, uint8_t *buf, uint8_t n)
{
  Wire.beginTransmission(QMI_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return -1;
  if (Wire.requestFrom((uint8_t)QMI_ADDR, n) != n) return -1;
  for (uint8_t i = 0; i < n; i++) buf[i] = Wire.read();
  return n;
}
// CTRL9 command with its handshake: wait for STATUSINT.bit7, acknowledge,
// wait for it to clear. STATUSINT.bit7 only reports "done" once CTRL8.bit7
// selects it as the handshake (the reset default is the INT1 pin, which is
// what FastIMU leaves) — amoled_pedo_setup() sets it first. 300 ms per step at
// most, so a missing chip can not stall the boot.
static bool qmi_command(uint8_t cmd)
{
  if (!qmi_write(QMI_CTRL9, cmd)) return false;
  uint8_t st = 0; uint32_t t0 = millis();
  while (millis() - t0 < 300) {
    if (qmi_read(QMI_STATUS_INT, &st, 1) == 1 && st != 0xFF && (st & 0x80)) break;
    delay(1);
  }
  if (!qmi_write(QMI_CTRL9, 0x00)) return false;
  t0 = millis();
  while (millis() - t0 < 300) {
    if (qmi_read(QMI_STATUS_INT, &st, 1) == 1 && st != 0xFF && !(st & 0x80)) return true;
    delay(1);
  }
  return false;
}

// The step count the chip holds (24 bits), or -1 if it does not answer.
static long amoled_pedo_read()
{
  uint8_t b[3], st1 = 0;
  qmi_read(0x2F, &st1, 1);   // STATUS1 first: the datasheet reads the count after its step flag (bit 4)
  if (qmi_read(QMI_STEP_CNT_L, b, 3) != 3) return -1;
  return (long)b[0] | ((long)b[1] << 8) | ((long)b[2] << 16);
}
// Was the counter left running (from before a deep sleep)? A fresh power-up
// or a reset clears CTRL8, so its count then means nothing.
static bool amoled_pedo_running()
{
  uint8_t c8 = 0;
  return qmi_read(QMI_CTRL8, &c8, 1) == 1 && (c8 & 0x10);
}
static bool amoled_pedo_setup()
{
  // Follows SensorLib's qmi8658_pedometer example, the path known to count on
  // this chip: accelerometer AND gyroscope on ("matching vendor pedometer
  // runtime path"), +-4 g (the sketch sets it through FastIMU first so its
  // tilt scaling stays right), ~112 Hz, and the example's handheld profile:
  // 50 samples, peak-to-peak 80 mg, peak 60 mg, step 8..400 samples
  // (70 ms..3.6 s), sig 1, entry 4 (the example uses 1; 4 keeps a single
  // bump from starting a count).
  const uint16_t sample_cnt = 50, p2p = 80, peak = 60, time_up = 400;
  const uint8_t  time_low = 8, entry = 4, fix_prec = 0, sig = 1;
  // Each step is attempted whatever the one before did (as SensorLib does): a
  // slow handshake must not leave the engine switched off. Success is judged
  // at the end by reading the registers back.
  qmi_write(QMI_CTRL8, 0x80);                                   // CTRL9 handshake on STATUSINT.bit7 (as SensorLib)
  qmi_write(QMI_CTRL7, 0x00);                                   // sensors off while configuring
  uint8_t c2 = 0, c3 = 0;
  if (qmi_read(QMI_CTRL2, &c2, 1) == 1) qmi_write(QMI_CTRL2, (c2 & 0xF0) | 0x06);   // accel ODR (6DOF: follows gyro)
  if (qmi_read(QMI_CTRL3, &c3, 1) == 1) qmi_write(QMI_CTRL3, (c3 & 0xF0) | 0x06);   // gyro ODR 112 Hz
  qmi_write(QMI_CAL1_L + 0, sample_cnt & 0xFF); qmi_write(QMI_CAL1_L + 1, sample_cnt >> 8);
  qmi_write(QMI_CAL1_L + 2, p2p & 0xFF);        qmi_write(QMI_CAL1_L + 3, p2p >> 8);
  qmi_write(QMI_CAL1_L + 4, peak & 0xFF);       qmi_write(QMI_CAL1_L + 5, peak >> 8);
  qmi_write(QMI_CAL1_L + 7, 0x01); qmi_write(QMI_CAL1_L + 6, 0x02);             // CAL4_H, CAL4_L
  const bool cmd1 = qmi_command(QMI_CMD_PEDO);
  qmi_write(QMI_CAL1_L + 0, time_up & 0xFF); qmi_write(QMI_CAL1_L + 1, time_up >> 8);
  qmi_write(QMI_CAL1_L + 2, time_low);       qmi_write(QMI_CAL1_L + 3, entry);
  qmi_write(QMI_CAL1_L + 4, fix_prec);       qmi_write(QMI_CAL1_L + 5, sig);
  qmi_write(QMI_CAL1_L + 7, 0x02); qmi_write(QMI_CAL1_L + 6, 0x02);
  const bool cmd2 = qmi_command(QMI_CMD_PEDO);
  qmi_write(QMI_CTRL7, 0x03);                                   // accelerometer + gyroscope, no sync mode
  delay(30);                                                    // let them start
  const bool cmd3 = qmi_command(QMI_CMD_PEDO_RESET);            // count from 0 (as the example)
  qmi_write(QMI_CTRL8, 0x80);                                   // 0 -> 1 on bit 4 starts the engine
  qmi_write(QMI_CTRL8, 0x90);
  uint8_t c7 = 0, c8 = 0;
  qmi_read(QMI_CTRL2, &c2, 1); qmi_read(QMI_CTRL3, &c3, 1);
  const bool rd = qmi_read(QMI_CTRL7, &c7, 1) == 1 && qmi_read(QMI_CTRL8, &c8, 1) == 1;
  const long cnt = amoled_pedo_read();
  Serial.printf("[STEPS] setup: cmds %d%d%d, CTRL2 %02X CTRL3 %02X CTRL7 %02X CTRL8 %02X, count %ld\n",
                cmd1, cmd2, cmd3, c2, c3, c7, c8, cnt);
  return rd && (c7 & 0x01) && (c8 & 0x10) && cnt >= 0;
}
// Pocket sleep: gyroscope off (the step detector needs the accelerometer only)
static void amoled_imu_accel_only(bool on) { qmi_write(QMI_CTRL7, on ? 0x01 : 0x03); }
// One line for the screen: what the chip says right now
static void amoled_pedo_diag(char *buf, size_t n)
{
  uint8_t c2 = 0, c7 = 0, c8 = 0;
  const bool ok = qmi_read(QMI_CTRL2, &c2, 1) == 1 && qmi_read(QMI_CTRL7, &c7, 1) == 1 && qmi_read(QMI_CTRL8, &c8, 1) == 1;
  if (!ok) { snprintf(buf, n, "chip: no answer"); return; }
  snprintf(buf, n, "chip %s  %02X/%02X/%02X  raw %ld", (c8 & 0x10) && (c7 & 1) ? "on" : "OFF", c2, c7, c8, amoled_pedo_read());
}

// Charger state from the PMIC: 0 = on battery, 1 = charging,
// 2 = on USB power but not charging (battery full, or charge finished)
static int amoled_charge_state()
{
  if (!amoled_pmu_ok) return 0;
  if (amoled_pmu.isCharging()) return 1;
  return amoled_pmu.isVbusIn() ? 2 : 0;
}

static uint32_t amoled_battery_mv()
{
  if (!amoled_pmu_ok || !amoled_pmu.isBatteryConnect()) return 4200;
  uint16_t mv = amoled_pmu.getBattVoltage();
  return mv ? mv : 4200;
}

// ══════════════════════════════════════════════════════════════════════════════
//  CST9217 touch
// ══════════════════════════════════════════════════════════════════════════════
static TouchDrvCST92xx amoled_touch;
static bool            amoled_touch_ok   = false;
static volatile bool   amoled_touch_irq  = false;   // set on a falling TP_INT edge
static bool            amoled_touch_down = false;   // finger was down at last read

static void IRAM_ATTR amoled_touch_isr() { amoled_touch_irq = true; }

static void amoled_touch_init()
{
  amoled_touch.setPins(Touch_RST, Touch_INT);
  // sda/scl passed as -1: the bus is already up, so SensorLib must not try to
  // re-pin it.
  amoled_touch_ok = amoled_touch.begin(Wire, TOUCH_I2C_ADDR, -1, -1);
  if (!amoled_touch_ok) {
    Serial.println("    [TOUCH] CST9217 not responding — touch disabled");
    return;
  }
  Serial.printf("    [TOUCH] %s OK\n", amoled_touch.getModelName());
  // Waveshare's verified bring-up order (13_LVGL_Widgets.ino): sleep, then
  // reset to come back out of it, then set the coordinate space. Mirroring
  // both axes is what makes (0,0) the top-left of the panel at rotation 0.
  amoled_touch.sleep();
  // SensorLib 0.5: sleep() turns TP_RST and TP_INT into open-drain outputs,
  // and reset() — now the generic TouchDrvInterface one — no longer switches
  // RST back to a push-pull output (0.3.3's CST92xx reset() did). Its "high"
  // then only lets the line float, the controller stays held in reset and the
  // panel never reports a touch. Restore both pins first.
  pinMode(Touch_RST, OUTPUT);
  pinMode(Touch_INT, INPUT_PULLUP);
  amoled_touch.reset();
  amoled_touch.setMaxCoordinates(LCD_H_RES, LCD_V_RES);
  amoled_touch.setMirrorXY(true, true);
  attachInterrupt(Touch_INT, amoled_touch_isr, FALLING);
}

// LVGL read callback body. The controller is only queried after it has raised
// TP_INT, and then for as long as the finger stays down so the release is
// seen; an idle screen costs no I2C traffic at all.
#define AMOLED_TOUCH_RELEASE_MS  60     // no point this long = finger lifted
static void amoled_touch_read(lv_indev_data_t *data)
{
  static int16_t  last_x = 0, last_y = 0;
  static uint32_t last_seen = 0;           // last read that returned a point

  if (amoled_disp_off) {                 // dark screen: swallow everything
    amoled_touch_irq  = false;
    amoled_touch_down = false;
  }
  if (amoled_disp_off || !amoled_touch_ok || (!amoled_touch_irq && !amoled_touch_down)) {
    data->point.x = last_x;
    data->point.y = last_y;
    data->state   = LV_INDEV_STATE_RELEASED;
    return;
  }
  amoled_touch_irq = false;

  // SensorLib 0.5: getTouchPoints() replaces the deprecated getPoint(); it
  // returns the controller's points with the mirroring and coordinate range
  // set in amoled_touch_init() already applied. Only the first finger is used.
  const TouchPoints &tp = amoled_touch.getTouchPoints();

  if (tp.hasPoints()) {
    // Panel coordinates are LVGL coordinates (the display is the full panel).
    const TouchPoint &pt = tp.getPoint(0);
    int x = pt.x;
    int y = pt.y;
    if (x < 0) x = 0; else if (x >= DISP_H_RES) x = DISP_H_RES - 1;
    if (y < 0) y = 0; else if (y >= DISP_V_RES) y = DISP_V_RES - 1;
    last_x = x;
    last_y = y;
    amoled_touch_down = true;
    data->state = LV_INDEV_STATE_PRESSED;
    last_seen = millis();
  } else if (amoled_touch_down && millis() - last_seen < AMOLED_TOUCH_RELEASE_MS) {
    // No point in this read, but the finger was down a moment ago. The
    // CST9217 has no fresh frame for every LVGL read (it answers "already
    // read" between reports), and taking that as a lift split one swipe into
    // several press/release pairs: a roller or list stopped mid-drag and the
    // last piece arrived as a tap. Hold the press until no point has been
    // seen for AMOLED_TOUCH_RELEASE_MS.
    data->state = LV_INDEV_STATE_PRESSED;
  } else {
    amoled_touch_down = false;
    data->state = LV_INDEV_STATE_RELEASED;
  }
  data->point.x = last_x;
  data->point.y = last_y;
}

// ══════════════════════════════════════════════════════════════════════════════
//  QMI8658 axis remap  (see BOARD_IMU_* in board_config.h)
// ══════════════════════════════════════════════════════════════════════════════
static inline void amoled_imu_remap(AccelData &a)
{
#if BOARD_IMU_SWAP_XY
  float t = a.accelX; a.accelX = a.accelY; a.accelY = t;
#endif
#if BOARD_IMU_INVERT_X
  a.accelX = -a.accelX;
#endif
#if BOARD_IMU_INVERT_Y
  a.accelY = -a.accelY;
#endif
  (void)a;
}

// ══════════════════════════════════════════════════════════════════════════════
//  ES8311 codec + NS4150B amp: tone output
// ══════════════════════════════════════════════════════════════════════════════
// The buzzer API this replaces has exactly two controls: a frequency and an
// 8-bit PWM duty, where 0 is silence and 80..128 is "on" at various loudness.
// The generator keeps that contract — duty maps to square-wave amplitude
// (128 -> BOARD_TONE_AMPLITUDE) — so every melody, beep pattern and metronome
// tick in the sketch plays unmodified.
//
// 16 kHz / 16-bit stereo is the configuration Waveshare's 07_ES8311 example
// runs on this hardware (MCLK = 256 x fs = 4.096 MHz, from the MCLK pin).
#define AMOLED_SAMPLE_RATE      16000
#define AMOLED_BLOCK_FRAMES     64        // 4 ms per write
// Small DMA ring: 4 x 64 frames = 16 ms. Each blocking write therefore paces
// the generator to real time with at most 16 ms between a duty change and the
// speaker. (I2SClass hard-codes 6 x 240 = 90 ms, which would stretch a 50 ms
// blip to the length of the queue — hence the IDF driver directly.)
#define AMOLED_DMA_DESC         4
#define AMOLED_AMP_HOLD_BLOCKS  500       // amp stays on 2 s after the last tone
// A cold amplifier (PA_CTRL just raised) needs tens of ms before it passes
// sound; one 4 ms block was not enough, so a short beep after more than 2 s of
// silence — Math. Right?'s 35 ms tick, a 70 ms answer beep — was swallowed
// whole, while the same beep a second later (amp still warm) played. Hence a
// proper warm-up, and a minimum length for every note so a beep whose "off"
// arrives before the generator got to it still sounds.
#define AMOLED_AMP_WARMUP_BLOCKS 10       // 40 ms of silence after amp enable
#define AMOLED_MIN_NOTE_BLOCKS    8       // every note sounds >= 32 ms

static i2s_chan_handle_t amoled_i2s_tx    = nullptr;
static i2s_chan_handle_t amoled_i2s_rx    = nullptr;   // ES7210 mics; enabled only while the tuner runs
static volatile uint32_t amoled_tone_hz   = 2000;
static volatile uint8_t  amoled_tone_lvl  = 0;      // 0..255, the old LEDC duty
static bool              amoled_audio_ok  = false;

// Latched at the start of every note (duty 0 -> non-zero), so the generator
// can still play a note that was already switched off — and its frequency
// reset to the alarm's 2 kHz — by the time it came round to it.
static volatile uint32_t amoled_note_seq = 0;
static volatile uint32_t amoled_note_hz  = 2000;
static volatile uint8_t  amoled_note_lvl = 0;

// Set while a timing-critical screen is open: the amp is switched on at once
// (warm before the first note) and stays on until released, instead of
// powering down after 2 s of silence.
static volatile bool     amoled_amp_keep = false;
// Audio on demand: after 2 s of silence the tone task stops the I2S channel
// (no MCLK/BCLK to the ES8311, no DMA) and sleeps until a sound is asked for;
// every request below wakes it, and it starts I2S again before the amp.
static TaskHandle_t      amoled_audio_task_h = nullptr;
static volatile bool     amoled_i2s_on      = false;   // TX channel enabled (the task's to change)
static volatile bool     amoled_clock_need  = false;   // the tuner's mics need the shared clock
static inline void amoled_audio_wake() { if (amoled_audio_task_h) xTaskNotifyGive(amoled_audio_task_h); }
static inline void amoled_amp_hold(bool on) { amoled_amp_keep = on; if (on) amoled_audio_wake(); }
// A one-off warm-up for a short sound after a long silence (shortcut
// feedback): keep the amp on until this time, without touching
// amoled_amp_keep, which belongs to the screen that may hold it.
static volatile uint32_t amoled_amp_until = 0;
static volatile bool     amoled_amp_is_on = false;   // mirrors the task's amp state
static inline void amoled_amp_warm(uint32_t ms) { amoled_amp_until = millis() + ms; amoled_audio_wake(); }
static inline bool amoled_amp_kept()
{
  return amoled_amp_keep || (int32_t)(millis() - amoled_amp_until) < 0;
}

static inline void amoled_tone_freq(uint32_t hz)   { amoled_tone_hz  = hz; }
static inline void amoled_tone_duty(uint32_t duty)
{
  const uint8_t v = duty > 255 ? 255 : (uint8_t)duty;
  if (v && !amoled_tone_lvl) {
    amoled_note_hz  = amoled_tone_hz;
    amoled_note_lvl = v;
    amoled_note_seq = amoled_note_seq + 1;
  }
  amoled_tone_lvl = v;
  if (v) amoled_audio_wake();
}

// ── ES8311 register access on the shared Wire bus ───────────────────────────
static bool es8311_write(uint8_t reg, uint8_t val)
{
  Wire.beginTransmission(ES8311_I2C_ADDR);
  Wire.write(reg);
  Wire.write(val);
  return Wire.endTransmission() == 0;
}

static bool es8311_read(uint8_t reg, uint8_t &val)
{
  Wire.beginTransmission(ES8311_I2C_ADDR);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((uint8_t)ES8311_I2C_ADDR, (uint8_t)1) != 1) return false;
  val = Wire.read();
  return true;
}

static bool es8311_update(uint8_t reg, uint8_t keep_mask, uint8_t set_bits)
{
  uint8_t v;
  if (!es8311_read(reg, v)) return false;
  return es8311_write(reg, (uint8_t)((v & keep_mask) | set_bits));
}

static void amoled_volume_set(int pct)
{
  if (!amoled_audio_ok) return;
  if (pct < 0) pct = 0; else if (pct > 100) pct = 100;
  es8311_write(0x32, pct == 0 ? 0 : (uint8_t)(pct * 256 / 100 - 1));   // DAC volume
}

// The register writes es8311_init() + es8311_voice_volume_set() perform in
// Waveshare's 07_ES8311 example, resolved for its exact configuration:
// slave mode, I2S format, 16-bit in and out, MCLK from the MCLK pin at
// 4.096 MHz, fs = 16 kHz. Coefficient row: {4096000, 16000, pre_div 1,
// pre_multi 0, adc_div 1, dac_div 1, fs_mode 0, lrck 0x00FF, bclk_div 4,
// adc_osr 0x10, dac_osr 0x10}.
static bool es8311_codec_init()
{
  uint8_t id1 = 0, id2 = 0;
  if (!es8311_read(0xFD, id1)) return false;            // CHIP ID1 (0x83 expected)
  es8311_read(0xFE, id2);                                // CHIP ID2 (0x11 expected)
  Serial.printf("    [AUDIO] ES8311 id %02X %02X\n", id1, id2);

  bool ok = true;
  // Reset to defaults, then power-on command
  ok &= es8311_write(0x00, 0x1F);
  ok &= es8311_write(0x00, 0x00);
  ok &= es8311_write(0x00, 0x80);
  // Clock manager: all clocks on, MCLK from pin, not inverted; SCLK not inverted
  ok &= es8311_write(0x01, 0x3F);
  ok &= es8311_update(0x06, (uint8_t)~0x20, 0x00);
  // Dividers for 4.096 MHz / 16 kHz
  ok &= es8311_update(0x02, 0x07, (uint8_t)(((1 - 1) << 5) | (0 << 3)));
  ok &= es8311_write(0x03, (0 << 6) | 0x10);               // fs_mode | adc_osr
  ok &= es8311_write(0x04, 0x10);                          // dac_osr
  ok &= es8311_write(0x05, ((1 - 1) << 4) | (1 - 1));      // adc_div | dac_div
  ok &= es8311_update(0x06, 0xE0, (uint8_t)(4 - 1));       // bclk_div
  ok &= es8311_update(0x07, 0xC0, 0x00);                   // lrck_h
  ok &= es8311_write(0x08, 0xFF);                          // lrck_l
  // Serial port: slave, I2S, 16-bit both directions
  ok &= es8311_update(0x00, 0xBF, 0x00);
  ok &= es8311_write(0x09, 3 << 2);
  ok &= es8311_write(0x0A, 3 << 2);
  // Analogue power-up, DAC on, HP drive on, ADC EQ bypass, DAC EQ bypass
  ok &= es8311_write(0x0D, 0x01);
  ok &= es8311_write(0x0E, 0x02);
  ok &= es8311_write(0x12, 0x00);
  ok &= es8311_write(0x13, 0x10);
  ok &= es8311_write(0x1C, 0x6A);
  ok &= es8311_write(0x37, 0x08);
  // The example's microphone setup (analogue mic, ADC gain). Kept so the
  // codec ends up in the same verified state; the mic path is unused here.
  ok &= es8311_write(0x17, 0xC8);
  ok &= es8311_write(0x14, 0x1A);
  return ok;
}

// ── Waveform ────────────────────────────────────────────────────────────────
// Two things made the first version of this generator sound rough:
//
//  1. Aliasing. A naive square wave has harmonics at 3f, 5f, 7f... far past
//     the 8 kHz Nyquist limit of a 16 kHz stream; they fold back down as
//     inharmonic tones, and because the period is rarely a whole number of
//     samples the edges also jitter by a sample. Both read as a buzzy,
//     "noisy" beep — worst on the high notes (A5, the menu's hi tone). PolyBLEP
//     rounds each edge with a 2-sample polynomial step, which removes most of
//     the folded energy at a cost of a few float ops per sample.
//  2. Clicks. The level jumped from 0 to full and back in one sample, so every
//     beep began and ended with a click — loud on 35 ms beeps, where the
//     clicks are half of what you hear. Now the level ramps over ~2 ms
//     (AMOLED_RAMP_SAMPLES) on the way in and out, and the phase keeps running
//     through the release so the tail is a fading tone, not a cut.
#define AMOLED_RAMP_SAMPLES  32        // 2 ms at 16 kHz

static inline float amoled_polyblep(float t, float dt)
{
  if (t < dt)       { t /= dt;             return t + t - t * t - 1.0f; }
  if (t > 1.0f - dt){ t = (t - 1.0f) / dt; return t * t + t + t + 1.0f; }
  return 0.0f;
}

// ── Game-sound voices ("SFX codes") ─────────────────────────────────────────
// A tone frequency with bit 15 set is not a plain square but one of the Game
// Boy-style voices the Fighter Jet port uses (see SFX_* in the sketch):
//   bits 14..13  voice: 0 tone, decaying       (jingle notes, ~100 ms tau)
//                       1 noise, short decay   (taking a hit)
//                       2 noise, long decay    (enemy down: the boom)
//                       3 tone, quiet + quick  (gun blips)
//   bits 12..0   pitch in Hz (tone) or noise clock in Hz (LFSR shift rate)
// Plain frequencies (< 32768) are untouched.
static inline float amoled_sfx_decay(uint32_t code)   // per 4 ms block
{
  switch ((code >> 13) & 3) {
    case 0:  return 0.9608f;    // tau 100 ms
    case 1:  return 0.9868f;    // tau 300 ms
    case 2:  return 0.9901f;    // tau 400 ms
    default: return 0.9355f;    // tau  60 ms
  }
}

static void amoled_audio_task(void *)
{
  float    env      = 1.0f;                      // SFX voice envelope
  uint32_t env_hz   = 0;                         // ...and the code it belongs to
  uint16_t lfsr     = 0x7FFF;                    // noise voice: 15-bit LFSR, as the GB's
  float    nphase   = 0.0f;
  static int16_t buf[AMOLED_BLOCK_FRAMES * 2];   // interleaved L/R
  float    phase    = 0.0f;                      // 0..1
  float    cur      = 0.0f;                      // current amplitude (ramped)
  uint32_t play_hz  = 0;                         // last audible frequency, for the release tail
  uint32_t idle     = AMOLED_AMP_HOLD_BLOCKS;    // start with the amp off
  bool     amp_on   = false;
  uint32_t seen_seq = amoled_note_seq;
  int      owed     = 0;                         // blocks still owed to the current note

  for (;;) {
    uint8_t  lvl = amoled_tone_lvl;
    uint32_t hz  = amoled_tone_hz;

    const uint32_t seq = amoled_note_seq;
    if (seq != seen_seq) { seen_seq = seq; owed = AMOLED_MIN_NOTE_BLOCKS; env = 1.0f; }
    if (!lvl && owed > 0) {          // switched off already: finish the minimum
      lvl = amoled_note_lvl;
      hz  = amoled_note_hz;
    }
    const bool want = lvl && hz;
    if (!amoled_i2s_on && (want || amoled_amp_kept() || amoled_clock_need || cur != 0.0f)) {
      i2s_channel_enable(amoled_i2s_tx);               // the clock first, then the amp
      amoled_i2s_on = true;
    }

    if (!amp_on && (want || amoled_amp_kept())) {
      // Bring the amp up, then lead with silence so its start-up does not
      // eat the note. The note waits; its minimum length is still owed.
      digitalWrite(AMP_EN_PIN, HIGH);
      amp_on = true; amoled_amp_is_on = true;
      memset(buf, 0, sizeof(buf));
      for (int k = 0; k < AMOLED_AMP_WARMUP_BLOCKS; k++) {
        size_t w; i2s_channel_write(amoled_i2s_tx, buf, sizeof(buf), &w, portMAX_DELAY);
      }
      continue;                      // re-read: the level may have changed meanwhile
    }

    float target = 0.0f;
    if (want) {
      if (owed > 0) owed--;
      idle    = 0;
      play_hz = hz;
      target  = (float)BOARD_TONE_AMPLITUDE * (float)lvl / 128.0f;
      if (target > 32000.0f) target = 32000.0f;
      if (hz & 0x8000) {                       // SFX voice: envelope per note
        if (hz != env_hz) { env_hz = hz; env = 1.0f; }
        target *= env;
        if (((hz >> 13) & 3) == 3) target *= 0.5f;   // gun blips sit under the jingles
        env *= amoled_sfx_decay(hz);
      }
    }

    if (target == 0.0f && cur == 0.0f) {
      phase = 0.0f;                  // next note starts on a clean edge
      if (idle >= AMOLED_AMP_HOLD_BLOCKS && !amoled_amp_kept()) {
        // Long silence: amp off, stop feeding. auto_clear makes the DMA
        // output zeros on its own, so nothing needs writing until the next
        // tone; polling every 2 ms keeps the start latency negligible.
        if (amp_on) { digitalWrite(AMP_EN_PIN, LOW); amp_on = false; amoled_amp_is_on = false; }
        if (amoled_i2s_on && !amoled_clock_need) {     // silence: stop the codec's clock too
          i2s_channel_disable(amoled_i2s_tx);
          amoled_i2s_on = false;
        }
        // Sleep until a sound is asked for (the 1 s timeout is only a safety net)
        ulTaskNotifyTake(pdTRUE, amoled_clock_need ? pdMS_TO_TICKS(2) : pdMS_TO_TICKS(1000));
        continue;
      }
      if (idle < AMOLED_AMP_HOLD_BLOCKS) idle++;
      memset(buf, 0, sizeof(buf));
    } else {
      // Tone, or the release tail of one: band-limited square, ramped level.
      // SFX noise voice: the LFSR's low bit, clocked at the code's rate.
      const bool     sfx   = (play_hz & 0x8000) != 0;
      const bool     noise = sfx && (((play_hz >> 13) & 3) == 1 || ((play_hz >> 13) & 3) == 2);
      const uint32_t f     = sfx ? (play_hz & 0x1FFF) : play_hz;
      const float dt   = (float)(f ? f : 1000) / (float)AMOLED_SAMPLE_RATE;
      const float step = (target > 0.0f ? target : cur) / (float)AMOLED_RAMP_SAMPLES;
      for (int i = 0; i < AMOLED_BLOCK_FRAMES; i++) {
        if      (cur < target) { cur += step; if (cur > target) cur = target; }
        else if (cur > target) { cur -= step; if (cur < target) cur = target; }
        float v;
        if (noise) {
          nphase += dt;
          while (nphase >= 1.0f) {
            nphase -= 1.0f;
            const uint16_t b = (uint16_t)((lfsr ^ (lfsr >> 1)) & 1);
            lfsr = (uint16_t)((lfsr >> 1) | (b << 14));
          }
          buf[2 * i] = buf[2 * i + 1] = (int16_t)(((lfsr & 1) ? 1.0f : -1.0f) * cur);
          continue;
        }
        v = (phase < 0.5f) ? 1.0f : -1.0f;
        v += amoled_polyblep(phase, dt);
        float t2 = phase + 0.5f; if (t2 >= 1.0f) t2 -= 1.0f;
        v -= amoled_polyblep(t2, dt);
        const int16_t smp = (int16_t)(v * cur);
        buf[2 * i] = buf[2 * i + 1] = smp;
        phase += dt; if (phase >= 1.0f) phase -= 1.0f;
      }
    }
    size_t written;
    i2s_channel_write(amoled_i2s_tx, buf, sizeof(buf), &written, portMAX_DELAY);
  }
}

// I2S first (the codec needs MCLK running before it is configured), then the
// codec over I2C, then the generator task.
static void amoled_audio_init()
{
  gpio_hold_dis((gpio_num_t)AMP_EN_PIN);         // released from the sleep hold
  pinMode(AMP_EN_PIN, OUTPUT);
  digitalWrite(AMP_EN_PIN, LOW);

  i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
  chan_cfg.dma_desc_num  = AMOLED_DMA_DESC;
  chan_cfg.dma_frame_num = AMOLED_BLOCK_FRAMES;
  chan_cfg.auto_clear    = true;
  // Full duplex on one controller: TX to the ES8311, RX from the ES7210 mic
  // ADC, sharing MCLK/BCLK/LRCK. RX stays disabled until the guitar tuner
  // opens. If the pair cannot be had, fall back to TX alone (no tuner).
  if (i2s_new_channel(&chan_cfg, &amoled_i2s_tx, &amoled_i2s_rx) != ESP_OK) {
    amoled_i2s_rx = nullptr;
    if (i2s_new_channel(&chan_cfg, &amoled_i2s_tx, nullptr) != ESP_OK) {
      Serial.println("    [AUDIO] I2S channel alloc failed — sound disabled");
      return;
    }
    Serial.println("    [AUDIO] I2S RX unavailable — no microphones");
  }
  i2s_std_config_t std_cfg = {
    .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(AMOLED_SAMPLE_RATE),   // MCLK = 256 x fs
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = (gpio_num_t)I2S_MCLK_PIN,
      .bclk = (gpio_num_t)I2S_SCLK_PIN,
      .ws   = (gpio_num_t)I2S_LRCK_PIN,
      .dout = (gpio_num_t)I2S_DOUT_PIN,
      .din  = amoled_i2s_rx ? (gpio_num_t)I2S_DIN_PIN : I2S_GPIO_UNUSED,
      .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
    },
  };
  if (i2s_channel_init_std_mode(amoled_i2s_tx, &std_cfg) != ESP_OK ||
      i2s_channel_enable(amoled_i2s_tx) != ESP_OK) {
    Serial.println("    [AUDIO] I2S init failed — sound disabled");
    return;
  }
  amoled_i2s_on = true;
  if (amoled_i2s_rx && i2s_channel_init_std_mode(amoled_i2s_rx, &std_cfg) != ESP_OK) {
    Serial.println("    [AUDIO] I2S RX init failed — no microphones");
    i2s_del_channel(amoled_i2s_rx);
    amoled_i2s_rx = nullptr;
  }

  if (!es8311_codec_init()) {
    Serial.println("    [AUDIO] ES8311 not responding — sound disabled");
    return;
  }
  amoled_audio_ok = true;
  amoled_volume_set(BOARD_SPEAKER_VOLUME);

  // Priority 10 and core 1: on core 0 the WiFi stack (priority ~23) could hold
  // the generator off for longer than the 16 ms DMA ring during a burst of
  // traffic, the ring ran dry, and the note got a gap of silence mid-beep —
  // heard as crackle that came and went with WiFi activity. On core 1 it only
  // competes with LVGL/loop() (priority 1), which it pre-empts; it still
  // spends nearly all its time blocked in i2s_channel_write().
  xTaskCreatePinnedToCore(amoled_audio_task, "tone", 3072, nullptr, 10, &amoled_audio_task_h, 1);
  Serial.println("    [AUDIO] ES8311 + I2S tone generator ready");
}


// ══════════════════════════════════════════════════════════════════════════════
//  Microphones (ES7210) and the guitar tuner's pitch detector
// ══════════════════════════════════════════════════════════════════════════════
// The board has two MEMS mics on an ES7210 4-channel ADC, sharing the I2C bus
// and the I2S clocks with the ES8311 (it is the I2S slave; the ESP32 supplies
// MCLK = 256 x 16 kHz). Its SDOUT carries MIC1 on the left slot and MIC2 on the
// right, 16-bit Philips I2S. The register sequence follows Espressif's es7210
// driver (esp-adf / esp_codec_dev); the address is probed (0x40-0x43, set by
// the AD0/AD1 straps) rather than assumed.
//
// Powered only while the tuner is open: amoled_mic_start() configures and
// powers the ADC and enables I2S RX; amoled_mic_stop() undoes both.
static uint8_t amoled_es7210_addr = 0;

static bool es7210_wr(uint8_t reg, uint8_t val)
{
  Wire.beginTransmission(amoled_es7210_addr);
  Wire.write(reg); Wire.write(val);
  return Wire.endTransmission() == 0;
}
static uint8_t es7210_rd(uint8_t reg)
{
  Wire.beginTransmission(amoled_es7210_addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return 0;
  if (Wire.requestFrom((int)amoled_es7210_addr, 1) != 1) return 0;
  return Wire.read();
}
static void es7210_upd(uint8_t reg, uint8_t mask, uint8_t val)
{
  es7210_wr(reg, (es7210_rd(reg) & ~mask) | (val & mask));
}

#define ES7210_MIC_GAIN  0x0A   // PGA 30 dB (3 dB steps); the detector normalises

static bool es7210_init()
{
  if (!amoled_es7210_addr) {
    for (uint8_t a = 0x40; a <= 0x43; a++) {
      Wire.beginTransmission(a);
      if (Wire.endTransmission() == 0) { amoled_es7210_addr = a; break; }
    }
    if (!amoled_es7210_addr) return false;
    Serial.printf("[MIC] ES7210 at 0x%02X\n", amoled_es7210_addr);
  }
  bool ok = es7210_wr(0x00, 0xFF);          // reset
  ok &= es7210_wr(0x00, 0x41);
  ok &= es7210_wr(0x01, 0x1F);              // all clocks off while configuring
  es7210_wr(0x09, 0x30);                    // chip state cycle
  es7210_wr(0x0A, 0x30);                    // power-on state cycle
  es7210_wr(0x23, 0x2A);                    // ADC1/2 high-pass (removes DC)
  es7210_wr(0x22, 0x0A);
  es7210_wr(0x20, 0x0A);                    // ADC3/4 high-pass
  es7210_wr(0x21, 0x2A);
  es7210_upd(0x08, 0x01, 0x00);             // I2S slave
  es7210_wr(0x40, 0xC3);                    // analog: VMID, power-off select
  es7210_wr(0x41, 0x70);                    // MIC1/2 bias 2.87 V
  es7210_wr(0x42, 0x70);                    // MIC3/4 bias
  es7210_wr(0x07, 0x20);                    // OSR
  es7210_wr(0x02, 0xC1);                    // clear clock state
  // Clocks for MCLK 4.096 MHz / LRCK 16 kHz: ADC div 1, DLL on, LRCK div 256
  es7210_wr(0x02, 0x81);
  es7210_wr(0x07, 0x20);
  es7210_wr(0x04, 0x01);
  es7210_wr(0x05, 0x00);
  es7210_wr(0x11, 0x60);                    // 16-bit, Philips I2S
  es7210_wr(0x12, 0x00);                    // no TDM: ADC1 left, ADC2 right
  // Start: power the analog front end and MIC1 + MIC2 only
  es7210_wr(0x06, 0x00);                    // power down: off
  es7210_wr(0x40, 0x43);
  es7210_wr(0x47, 0x08); es7210_wr(0x48, 0x08);
  es7210_wr(0x49, 0x08); es7210_wr(0x4A, 0x08);
  for (int i = 0; i < 4; i++) es7210_upd(0x43 + i, 0x10, 0x00);   // all PGAs off
  es7210_wr(0x4B, 0xFF); es7210_wr(0x4C, 0xFF);                   // all mic power off
  es7210_upd(0x01, 0x0B, 0x00);             // ADC1/2 clocks on
  es7210_wr(0x4B, 0x00);                    // MIC1/2 power on (MIC3/4 stay off)
  es7210_wr(0x43, 0x10 | ES7210_MIC_GAIN);  // MIC1 PGA on + gain
  es7210_wr(0x44, 0x10 | ES7210_MIC_GAIN);  // MIC2
  return ok;
}

static void es7210_power_down()
{
  if (!amoled_es7210_addr) return;
  es7210_wr(0x4B, 0xFF); es7210_wr(0x4C, 0xFF);   // mic power off
  es7210_wr(0x06, 0xFF);                          // ADC power down
  es7210_wr(0x01, 0x7F);                          // clocks off
}

// ── Pitch detector ───────────────────────────────────────────────────────────
// YIN (de Cheveigné & Kawahara 2002) on the mono mix of both mics: cumulative
// mean normalised difference, absolute threshold, parabolic interpolation.
// Window 1024 samples (64 ms at 16 kHz), lags 36..260 = ~444..61 Hz: low E
// (82.4 Hz) to high E (329.6 Hz) with room either side for a string that is
// far out of tune. A fresh estimate every 512 samples (32 ms).
#define TUNER_W        1024
#define TUNER_TAU_MIN    36
#define TUNER_TAU_MAX   260
#define TUNER_HOP       512
#define TUNER_BUF      (TUNER_W + TUNER_TAU_MAX)

static volatile float    amoled_tuner_hz    = 0.0f;   // 0 = no clear pitch
static volatile float    amoled_tuner_level = 0.0f;   // RMS of the window, 0..1
static volatile uint32_t amoled_tuner_seq   = 0;      // bumps with every estimate
static volatile bool     amoled_tuner_run   = false;
static TaskHandle_t      amoled_tuner_task_h = nullptr;

static float tuner_yin(const float *x, float *d)
{
  // difference function d(tau), then cumulative-mean normalisation in place
  for (int tau = 1; tau <= TUNER_TAU_MAX; tau++) {
    float acc = 0.0f;
    const float *a = x, *b = x + tau;
    for (int j = 0; j < TUNER_W; j++) { const float t = a[j] - b[j]; acc += t * t; }
    d[tau] = acc;
  }
  d[0] = 1.0f;
  float run = 0.0f;
  for (int tau = 1; tau <= TUNER_TAU_MAX; tau++) {
    run += d[tau];
    d[tau] = run > 0.0f ? d[tau] * tau / run : 1.0f;
  }
  // first dip under the threshold, walked down to its local minimum
  int best = -1;
  for (int tau = TUNER_TAU_MIN; tau < TUNER_TAU_MAX; tau++) {
    if (d[tau] < 0.15f) {
      while (tau + 1 < TUNER_TAU_MAX && d[tau + 1] < d[tau]) tau++;
      best = tau;
      break;
    }
  }
  if (best < 0) return 0.0f;
  // parabolic interpolation around the minimum for sub-sample period
  const float s0 = d[best - 1], s1 = d[best], s2 = d[best + 1];
  const float den = s0 + s2 - 2.0f * s1;
  const float t = (den != 0.0f) ? best + 0.5f * (s0 - s2) / den : (float)best;
  return (float)AMOLED_SAMPLE_RATE / t;
}

static void amoled_tuner_task(void *)
{
  static float   ring[TUNER_BUF];
  static float   win[TUNER_BUF];
  static float   d[TUNER_TAU_MAX + 1];
  static int16_t raw[AMOLED_BLOCK_FRAMES * 2];
  int fill = 0, since = 0;

  while (amoled_tuner_run) {
    size_t got = 0;
    if (i2s_channel_read(amoled_i2s_rx, raw, sizeof(raw), &got, pdMS_TO_TICKS(100)) != ESP_OK
        || got == 0) continue;
    const int n = (int)(got / (2 * sizeof(int16_t)));
    // append the mono mix, shifting the ring left when full
    if (fill + n > TUNER_BUF) {
      const int drop = fill + n - TUNER_BUF;
      memmove(ring, ring + drop, (fill - drop) * sizeof(float));
      fill -= drop;
    }
    for (int i = 0; i < n; i++)
      ring[fill++] = ((float)raw[2 * i] + (float)raw[2 * i + 1]) * (0.5f / 32768.0f);
    since += n;
    if (fill < TUNER_BUF || since < TUNER_HOP) continue;
    since = 0;

    // remove DC and measure the level; normalise so the threshold is level-free
    float mean = 0.0f;
    for (int i = 0; i < TUNER_BUF; i++) mean += ring[i];
    mean /= TUNER_BUF;
    float pw = 0.0f;
    for (int i = 0; i < TUNER_BUF; i++) { win[i] = ring[i] - mean; pw += win[i] * win[i]; }
    const float rms = sqrtf(pw / TUNER_BUF);
    amoled_tuner_level = rms;
    amoled_tuner_hz    = (rms > 0.002f) ? tuner_yin(win, d) : 0.0f;   // ~ -54 dBFS gate
    amoled_tuner_seq   = amoled_tuner_seq + 1;
  }
  amoled_tuner_task_h = nullptr;
  vTaskDelete(nullptr);
}

// Tuner on: ADC configured and powered, I2S RX enabled, detector task started.
static bool amoled_mic_start()
{
  if (!amoled_audio_ok || !amoled_i2s_rx) return false;
  if (amoled_tuner_run) return true;
  if (!es7210_init()) { Serial.println("[MIC] ES7210 not responding"); return false; }
  amoled_clock_need = true;                          // TX shares the clock: keep it running
  amoled_audio_wake();
  for (int i = 0; i < 20 && !amoled_i2s_on; i++) vTaskDelay(pdMS_TO_TICKS(2));
  if (i2s_channel_enable(amoled_i2s_rx) != ESP_OK) { es7210_power_down(); amoled_clock_need = false; return false; }
  amoled_tuner_hz = 0.0f; amoled_tuner_level = 0.0f;
  amoled_tuner_run = true;
  // Core 0, below WiFi: ~2.5 ms of maths every 32 ms; a WiFi burst can drop a
  // block from the RX ring, which only costs one estimate.
  xTaskCreatePinnedToCore(amoled_tuner_task, "tuner", 4096, nullptr, 4, &amoled_tuner_task_h, 0);
  Serial.println("[MIC] tuner started");
  return true;
}

static void amoled_mic_stop()
{
  if (!amoled_tuner_run) return;
  amoled_tuner_run = false;
  for (int i = 0; i < 30 && amoled_tuner_task_h; i++) vTaskDelay(pdMS_TO_TICKS(10));   // task exits within one read
  i2s_channel_disable(amoled_i2s_rx);
  es7210_power_down();
  amoled_clock_need = false;                         // the tone task may stop the clock again
  amoled_tuner_hz = 0.0f;
  Serial.println("[MIC] tuner stopped");
}

// ══════════════════════════════════════════════════════════════════════════════
//  Deep sleep
// ══════════════════════════════════════════════════════════════════════════════
// Called where the LCD boards switch their backlight off before sleeping. The
// AXP2101 keeps the rails up through deep sleep, so the panel and touch
// controller are put to sleep explicitly, and the amp enable is latched low —
// GPIO46 is not an RTC pin, so without the hold it would float while asleep.
// Pocket sleep: what can rest while the screen is dark and the CPU naps.
//  (The audio clock needs nothing here: it already stops itself after 2 s of
//  silence — see amoled_audio_wake.)
//  - CST9217 asleep: it stops scanning the panel. Waking is the same reset
//    the boot does (sleep() leaves RST/INT as open-drain outputs).
// The panel itself is already in SLPIN whenever the display is off.
static void amoled_pocket_power(bool low)
{
  if (low) {
    if (amoled_touch_ok) { detachInterrupt(Touch_INT); amoled_touch.sleep(); }
  } else {
    if (amoled_touch_ok) {
      pinMode(Touch_RST, OUTPUT);
      pinMode(Touch_INT, INPUT_PULLUP);
      amoled_touch.reset();
      amoled_touch.setMaxCoordinates(LCD_H_RES, LCD_V_RES);
      amoled_touch.setMirrorXY(true, true);
      amoled_touch_irq = false; amoled_touch_down = false;
      attachInterrupt(Touch_INT, amoled_touch_isr, FALLING);
    }
  }
}

static void amoled_prepare_sleep()
{
  amoled_mic_stop();
  amoled_tone_lvl = 0;
  amoled_amp_keep = false;
  digitalWrite(AMP_EN_PIN, LOW);
  gpio_hold_en((gpio_num_t)AMP_EN_PIN);
  gpio_deep_sleep_hold_en();
  amoled_set_brightness(0);
  gfx->displayOff();
  amoled_disp_off = true;
  if (amoled_touch_ok) amoled_touch.sleep();
}

#endif  // BOARD_IS_AMOLED_175C
