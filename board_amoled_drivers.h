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
 *   CST9217 touch       LVGL pointer input, mapped into the 320x172 viewport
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

#define XPOWERS_CHIP_AXP2101
#include <XPowersLib.h>          // XPowersLib 0.2.6 (Library Manager)
#include <TouchDrvCSTXXX.hpp>    // SensorLib 0.3.3  (Library Manager)

// ══════════════════════════════════════════════════════════════════════════════
//  CO5300 panel
// ══════════════════════════════════════════════════════════════════════════════
// `gfx` is declared as Arduino_GFX*, which has no setBrightness(); that lives
// on Arduino_OLED. The object really is an Arduino_CO5300 (BOARD_NEW_LCD_DRIVER).
static inline void amoled_set_brightness(uint8_t level)
{
  static_cast<Arduino_CO5300 *>(gfx)->setBrightness(level);
}

// ══════════════════════════════════════════════════════════════════════════════
//  AXP2101 PMIC
// ══════════════════════════════════════════════════════════════════════════════
static XPowersPMU amoled_pmu;
static bool       amoled_pmu_ok = false;

// Needs Wire already started on the shared bus (setup() does that first).
static void amoled_pmic_init()
{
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
static uint32_t amoled_battery_mv()
{
  if (!amoled_pmu_ok || !amoled_pmu.isBatteryConnect()) return 4200;
  uint16_t mv = amoled_pmu.getBattVoltage();
  return mv ? mv : 4200;
}

// ══════════════════════════════════════════════════════════════════════════════
//  CST9217 touch
// ══════════════════════════════════════════════════════════════════════════════
#define AMOLED_TOUCH_MAX_POINTS 5          // >= SensorLib's CST92XX_MAX_FINGER_NUM (2)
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
  amoled_touch.reset();
  amoled_touch.setMaxCoordinates(LCD_H_RES, LCD_V_RES);
  amoled_touch.setMirrorXY(true, true);
  attachInterrupt(Touch_INT, amoled_touch_isr, FALLING);
}

// LVGL read callback body. The controller is only queried after it has raised
// TP_INT, and then for as long as the finger stays down so the release is
// seen; an idle screen costs no I2C traffic at all.
static void amoled_touch_read(lv_indev_data_t *data)
{
  static int16_t last_x = 0, last_y = 0;

  if (!amoled_touch_ok || (!amoled_touch_irq && !amoled_touch_down)) {
    data->point.x = last_x;
    data->point.y = last_y;
    data->state   = LV_INDEV_STATE_RELEASED;
    return;
  }
  amoled_touch_irq = false;

  // getPoint() writes one entry per finger the controller reports, whatever
  // count is asked for, so the arrays must hold the chip's maximum. That is
  // CST92XX_MAX_FINGER_NUM = 2 in SensorLib 0.3.3, but the constant is
  // protected, so this is sized with headroom instead (5, as Waveshare's
  // example does).
  int16_t xs[AMOLED_TOUCH_MAX_POINTS];
  int16_t ys[AMOLED_TOUCH_MAX_POINTS];
  uint8_t n = amoled_touch.getPoint(xs, ys, AMOLED_TOUCH_MAX_POINTS);

  if (n) {
    // Panel coordinates -> application frame. A touch on the black margin is
    // clamped to the nearest edge of the frame rather than dropped, so the
    // carousel arrows and edge zones can be hit from slightly outside.
    int x = xs[0] - BOARD_VIEW_X;
    int y = ys[0] - BOARD_VIEW_Y;
    if (x < 0) x = 0; else if (x >= UI_H_RES) x = UI_H_RES - 1;
    if (y < 0) y = 0; else if (y >= UI_V_RES) y = UI_V_RES - 1;
    last_x = x;
    last_y = y;
    amoled_touch_down = true;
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

static i2s_chan_handle_t amoled_i2s_tx    = nullptr;
static volatile uint32_t amoled_tone_hz   = 2000;
static volatile uint8_t  amoled_tone_lvl  = 0;      // 0..255, the old LEDC duty
static bool              amoled_audio_ok  = false;

static inline void amoled_tone_freq(uint32_t hz)   { amoled_tone_hz  = hz; }
static inline void amoled_tone_duty(uint32_t duty) { amoled_tone_lvl = duty > 255 ? 255 : (uint8_t)duty; }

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

static void amoled_audio_task(void *)
{
  static int16_t buf[AMOLED_BLOCK_FRAMES * 2];   // interleaved L/R
  uint32_t phase    = 0;
  uint32_t idle     = AMOLED_AMP_HOLD_BLOCKS;    // start with the amp off
  bool     amp_on   = false;

  for (;;) {
    const uint8_t  lvl = amoled_tone_lvl;
    const uint32_t hz  = amoled_tone_hz;

    if (lvl && hz) {
      if (!amp_on) {
        // Bring the amp up, then lead with one block of silence so its
        // start-up does not eat the first few ms of the note.
        digitalWrite(AMP_EN_PIN, HIGH);
        amp_on = true;
        memset(buf, 0, sizeof(buf));
        size_t w; i2s_channel_write(amoled_i2s_tx, buf, sizeof(buf), &w, portMAX_DELAY);
      }
      idle = 0;
      int32_t amp = (int32_t)BOARD_TONE_AMPLITUDE * lvl / 128;
      if (amp > 32767) amp = 32767;
      // 32-bit phase accumulator; the MSB is the square wave.
      const uint32_t inc = (uint32_t)(((uint64_t)hz << 32) / AMOLED_SAMPLE_RATE);
      for (int i = 0; i < AMOLED_BLOCK_FRAMES; i++) {
        const int16_t s = (phase & 0x80000000u) ? (int16_t)-amp : (int16_t)amp;
        buf[2 * i] = buf[2 * i + 1] = s;
        phase += inc;
      }
    } else {
      phase = 0;
      if (idle >= AMOLED_AMP_HOLD_BLOCKS) {
        // Long silence: amp off, stop feeding. auto_clear makes the DMA
        // output zeros on its own, so nothing needs writing until the next
        // tone; polling every 2 ms keeps the start latency negligible.
        if (amp_on) { digitalWrite(AMP_EN_PIN, LOW); amp_on = false; }
        vTaskDelay(pdMS_TO_TICKS(2));
        continue;
      }
      idle++;
      memset(buf, 0, sizeof(buf));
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
  if (i2s_new_channel(&chan_cfg, &amoled_i2s_tx, nullptr) != ESP_OK) {
    Serial.println("    [AUDIO] I2S channel alloc failed — sound disabled");
    return;
  }
  i2s_std_config_t std_cfg = {
    .clk_cfg  = I2S_STD_CLK_DEFAULT_CONFIG(AMOLED_SAMPLE_RATE),   // MCLK = 256 x fs
    .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
    .gpio_cfg = {
      .mclk = (gpio_num_t)I2S_MCLK_PIN,
      .bclk = (gpio_num_t)I2S_SCLK_PIN,
      .ws   = (gpio_num_t)I2S_LRCK_PIN,
      .dout = (gpio_num_t)I2S_DOUT_PIN,
      .din  = I2S_GPIO_UNUSED,
      .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
    },
  };
  if (i2s_channel_init_std_mode(amoled_i2s_tx, &std_cfg) != ESP_OK ||
      i2s_channel_enable(amoled_i2s_tx) != ESP_OK) {
    Serial.println("    [AUDIO] I2S init failed — sound disabled");
    return;
  }

  if (!es8311_codec_init()) {
    Serial.println("    [AUDIO] ES8311 not responding — sound disabled");
    return;
  }
  amoled_audio_ok = true;
  amoled_volume_set(BOARD_SPEAKER_VOLUME);

  // Core 0, beside the WiFi stack, so it never competes with LVGL on core 1.
  // It spends nearly all its time blocked in i2s_channel_write().
  xTaskCreatePinnedToCore(amoled_audio_task, "tone", 3072, nullptr, 5, nullptr, 0);
  Serial.println("    [AUDIO] ES8311 + I2S tone generator ready");
}

// ══════════════════════════════════════════════════════════════════════════════
//  Deep sleep
// ══════════════════════════════════════════════════════════════════════════════
// Called where the LCD boards switch their backlight off before sleeping. The
// AXP2101 keeps the rails up through deep sleep, so the panel and touch
// controller are put to sleep explicitly, and the amp enable is latched low —
// GPIO46 is not an RTC pin, so without the hold it would float while asleep.
static void amoled_prepare_sleep()
{
  amoled_tone_lvl = 0;
  digitalWrite(AMP_EN_PIN, LOW);
  gpio_hold_en((gpio_num_t)AMP_EN_PIN);
  gpio_deep_sleep_hold_en();
  amoled_set_brightness(0);
  gfx->displayOff();
  if (amoled_touch_ok) amoled_touch.sleep();
}

#endif  // BOARD_IS_AMOLED_175C
