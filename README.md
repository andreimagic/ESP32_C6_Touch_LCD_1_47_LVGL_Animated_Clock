## ⚡ Flash Instantly — No Toolchain Needed

### 👉 **[Flash your clock from the browser](https://andreimagic.github.io/ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock/flash.html)**

Plug in over USB, pick your board — **Touch LCD 1.47"** (ESP32-C6 or ESP32-S3, detected automatically) or **Touch AMOLED 1.75C** — pick **Stable** or **Edge**, click **Install**. Works in **Chrome, Edge, or Firefox 151+** on desktop — Safari still doesn't support WebSerial. No download, no toolchain, no manual flash offsets.

---

## 🌐 View Demo

👉 https://andreimagic.github.io/ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock/

[![Watch Demo](https://img.youtube.com/vi/FQkz1KrQX3I/0.jpg)](https://youtu.be/FQkz1KrQX3I)

# ESP32-C6 / ESP32-S3 Touch LCD 1.47" & ESP32-S3 Touch AMOLED 1.75C — LVGL Animated Clock

[![GitHub](https://img.shields.io/badge/github-andreimagic%2FESP32__C6__Touch__LCD__1__47__LVGL__Animated__Clock-blue?logo=github)](https://github.com/andreimagic/ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock)
[![Build](https://github.com/andreimagic/ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock/actions/workflows/build.yml/badge.svg?branch=main)](https://github.com/andreimagic/ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock/actions/workflows/build.yml)
[![Release](https://img.shields.io/github/v/release/andreimagic/ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock)](https://github.com/andreimagic/ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock/releases/latest)
[![Flash in browser](https://img.shields.io/badge/⚡_flash-in%20your%20browser-ffa552)](https://andreimagic.github.io/ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock/flash.html)

A smart animated clock for kids that runs on **three Waveshare touch boards — the ESP32-C6 and ESP32-S3 Touch LCD 1.47", and the round ESP32-S3 Touch AMOLED 1.75C** — driven by **LVGL v9**. Displays the time in a large custom font, plays animated GIF emotions on a schedule, sounds configurable buzzer alarms, runs a countdown timer, adjusts brightness by swipe (or tilt, where an IMU is fitted), hosts a full apps menu with ASCII mini-games, and supports deep-sleep power-off — all configured from a plain `config.ini`, no recompile needed.

One sketch builds for all three boards. The target is detected at compile time and every pin, bus and capability difference is resolved in [`board_config.h`](board_config.h) — see [Board Abstraction](#board-abstraction-board_configh). Storage is chosen at boot: an SD card if one is mounted, otherwise the internal FFat partition on the LCD boards; the AMOLED uses LittleFS on internal flash.

**New in v4.1.0 — Waldo.** On the round AMOLED, the hardware step counter now powers [Waldo](#esp32-s3-touch-amoled-175c-third-target), a pixel-art robot pet you visit with a BOOT click on the home clock: he hatches after 1,000 steps, grows up, goes for seasonal walks while you walk, knits, draws, drums and celebrates Sinterklaas, Christmas and New Year.

**New in v4.0.0 — the round AMOLED.** The [ESP32-S3 Touch AMOLED 1.75C](#esp32-s3-touch-amoled-175c-third-target) becomes a pocket watch: round layouts for the clock, menus and the Metronome, ToneQuest and Fighter Jet; a BOOT-button settings menu with a volume dial; pocket-safe touch (holds, not taps); a real power-off; assignable **button shortcuts** (PWR / BOOT double and triple clicks); a **guitar tuner** on the board's microphones; and an Apple-Watch-style **flashlight**. The 1.47" boards gain chip temperatures on the battery screen, a live-sweeping analog clock, new Fighter Jet sounds, and scheduled animations that never open over an app or menu.

---

## Features

| Feature | Details |
|---|---|
| **Big clock face** | HH:MM in a full-screen custom font (Montserrat 96px) |
| **Splash screen** | "Hello!" on cold boot (2.5 s); "Salut!" on wake from sleep (1 s) |
| **Animated GIFs** | Smile (day) and Sleep (night) emotions from SD card |
| **Scheduled animation** | GIF plays on a configurable minute interval, 800 ms fade back to clock |
| **Night mode** | Sleep GIF used automatically between 20:00 and 07:00 |
| **Alarm** | Configurable wake-up time, custom buzzer pattern, `alarm_animation.gif`, fades out after beeping |
| **Countdown timer** | Set HH:MM in the carousel, live `MM:SS` on clock face, `timer_animation.gif` on completion |
| **Animation priority** | Alarm and timer always evict any running scheduled animation before playing |
| **Emotion tilt** | While the smile GIF plays (upper-left tap), tilt the device to change emotion in real-time _(C6 only — needs an IMU)_ |
| **Three-board support** | One sketch builds for the ESP32-C6 and ESP32-S3 Touch LCD 1.47" and the ESP32-S3 Touch AMOLED 1.75C; pins, buses and capabilities resolved in `board_config.h` |
| **Round AMOLED layouts** *(AMOLED)* | 466×466 round screens on true black, so only content lights up: home clock, analog clock, status, battery, settings, apps menu, USB menus; round-native Metronome, ToneQuest and Fighter Jet; other games scaled to the largest rectangle that fits the circle |
| **Stopwatch** *(AMOLED)* | Hundredths, laps and reset; PWR starts and stops it while it is open |
| **Waldo** *(AMOLED)* | A pixel-art robot pet powered by your steps (the board's hardware step counter): he hatches from a pod after 1,000 steps and grows from baby to child to grown-up. Click BOOT on the home clock to visit him |
| **Settings menu** *(AMOLED)* | Hold BOOT, from any screen: a scrolling round list with Clock, Clock Face, Complications, Timer, Stopwatch, Alarm, WiFi, USB Options, Volume, Metronome, Guitar Tuner, Shortcuts and Flashlight |
| **Volume dial** *(AMOLED)* | Full-screen round dial for the speaker, saved as `[audio] volume`. While muted the speaker turns red and crossed out — tap it to mute / unmute |
| **Pocket-safe touch** *(AMOLED)* | No single-tap actions on the home or analog clock — holds only — so a pocket cannot press anything; PWR turns the display off with rendering paused and touch ignored |
| **Guitar tuner** *(AMOLED)* | Chromatic tuner on the board's two microphones (ES7210): note, cents arc, frequency, nearest string of standard tuning |
| **Flashlight** *(AMOLED)* | Apple-Watch-style: steady white, flashing white or red, swipe to change, dims when facing you; PWR triple-click opens it even from a dark screen |
| **Button shortcuts** *(AMOLED)* | PWR double/triple click (screen off and on), BOOT double/triple click and BOOT+PWR, each assignable to one of 18 actions — time glance, timer, alarm, mute, WiFi, flashlight, apps, macroPad… — with feedback tones for the screen-off ones |
| **Real power-off** *(AMOLED)* | Hold PWR: "keep holding" countdown, then the AXP2101 cuts every rail; the time is restored at power-on |
| **Carousel settings** | Long-press → swipe through Clock / Timer / Alarm / WiFi settings |
| **Clock editor** | Sets HH:MM **and** DD/MON/YYYY — full date+time offline, no WiFi needed |
| **Brightness schedule** | Auto-dims at 19:00 → 19:30 → 20:00, brightens at 06:00 → 07:00 |
| **Brightness adjust** | Swipe left/right in the Status screen to adjust brightness in 10% steps — or tilt the device, where an IMU is fitted (C6) |
| **WiFi modes** | Three-way radio policy set from the carousel or `config.ini`: **WiFi** (join network, NTP syncs), **AP** (own hotspot only, no internet), **Off** (airplane mode — radio fully down) |
| **Resilient WiFi connect** | Non-blocking STA association with a disconnect-reason state machine: a rejected password auto-falls-back to the AP hotspot after 2 tries (so the web UI stays reachable to fix it); an unreachable network backs off the radio 30 s → 60 s → 2/4/8 min → 10 min cap instead of scanning forever |
| **Web configuration** | PIN-protected browser UI served by the device — edit `config.ini`, set date/time, reboot; accessible in both WiFi and AP mode |
| **AP hotspot** | Own **open** hotspot (no WPA2 passphrase) named `ESP32-Clock-XXXXXX` (unique per device, suffixed from its MAC) when in AP mode or rescuing a rejected password; the boot-generated PIN only authorises the web UI's mutating actions, not joining the hotspot |
| **DST-aware timezone** | POSIX `tz` string in `config.ini` handles daylight saving automatically forever |
| **RTC persistence** | Hourly timestamp log on SD card (`/last_seen.txt`) restores time on cold boot without WiFi |
| **Status screen** | Today's date in the title, WiFi SSID/mode, NTP sync state, current brightness |
| **Analog clock** | Upper-right quarter: dial with filled minute sector and a seconds arc that sweeps live, redrawn every second |
| **Battery monitor** | Live percentage, voltage, ADC raw — with LiPo discharge curve; plus chip temperatures: CPU (all boards), IMU/Board (C6, AMOLED), charger PMIC (AMOLED). These are chip temperatures, warmer than the room; there is no battery thermistor. AMOLED: a ⚡ charging indicator (green while charging, light blue on USB when full) here and in the battery complication; the 1.47" boards' charger has no status line to the ESP32, so they cannot show one |
| **Battery warning** | Clock text turns orange ≤ 25%, red ≤ 10%; auto-poweroff countdown at ≤ 10% |
| **Deep sleep** | Long-press battery screen → 5 s countdown → deep sleep; RESET button (AMOLED: BOOT) or the alarm wakes it. AMOLED also has a real power-off on PWR |
| **Alarm auto-wake** | In WiFi mode, device wakes from deep sleep 5 min before alarm to allow NTP sync; in AP/Off mode it wakes right at alarm time instead (no sync possible, no point burning battery early) |
| **Alarm drift warning** | If the alarm fires with no reliable time source — AP/Off mode, or WiFi mode where NTP never landed — it still always sounds, but swaps the GIF for a plain text warning telling you to check another clock |
| **Apps menu** | Long-press the smile GIF → math challenge gate → games carousel with Rock Paper Scissors, Dice, Coin Flip, Metronome, Tennis Letters, Letters Rain, Snake Letters, Bingo!, ToneQuest, Fighter Jet and Math. Right? |
| **Math challenge** | Random arithmetic gate (+ − × ÷, result < 100) with 4 shuffled answer buttons |
| **Rock Paper Scissors** | Animated 3-2-1 countdown shake → CPU reveals its hand → GO! Shake or hard-tilt the device to restart |
| **Rolling Dice** | Animated rolling frames → final dice face reveal. Shake or hard-tilt to re-roll |
| **Flip a Coin** | Instant flip with ASCII coin art (heads/tails) |
| **Tennis Letters** | Breakout-style ASCII game with Easy and Hard modes. Catch cycling letters (a-z); Hard mode lets paddle impact position and movement steer the ball. Separate high scores per mode |
| **Letters Rain** | Falling-letters ASCII game in two modes: **Alphabet** — catch the target letter (A→Z) with a gyro-controlled paddle — and **Words** — catch a word's letters in order. Wrong catches shrink the paddle; `+` / `-` modify its size; `*` restores the default. Miss the target letter and the game ends. Alphabet's last score and Words' best saved to `config.ini` |
| **Snake Letters** | Classic snake ASCII game in two modes: **Alphabet** — steer using tilt to eat a-z in order — and **Words** — catch the letter missing from a word (`d_g`). Avoid distraction letters and manage length with modifiers. Each mode's high score is persisted to `config.ini` |
| **Fighter Jet** | Tilt- or joystick-controlled aerial combat: turn, fire, brake, survive escalating enemy rounds and use a healing shield. Sounds after the author's Game Boy Color port: a start jingle, a noise boom and jingle for kills, round and shield jingles, a noise crunch for hits taken, a high ping for hits the shield absorbed, and game-over / new-best tunes after the explosion. The AMOLED plays real noise and fading notes; the 1.47" buzzers play the nearest plain tones. Guns are silent |
| **Math. Right?** | Quick-fire arithmetic: is the sum on screen right or wrong? Swipe right or left (or tilt on the C6, or push the joystick on the S3) before the countdown runs out. Easy (+ −) and Hard (adds × ÷) modes with separate best scores. Works on both boards |
| **KY-023 joystick** *(S3)* | Optional module on the expansion header restores the tilt games and can control the USB mouse while the smile GIF is open. Off by default and claims no pins until enabled — see [KY-023 Joystick](#ky-023-joystick-s3-only) |
| **Bingo!** | On-device 1–90 number caller. Tap or tilt to draw a ball with a cycling reveal animation and buzzer; long-press the circle for a history popup of every number called. No repeats — powered by a fresh Fisher-Yates shuffle each game |
| **Printable Bingo tickets** | Web Configuration page links to `/bingo` — a self-contained, in-browser generator for UK/housie-style 3×9 ticket sheets (1–90) to pair with the on-device caller. Fresh tickets every load, no PIN needed |
| **Gyro shake/tilt trigger** | While playing RPS or Dice, physically shaking the device (ΔaccelZ > 1.8 g) or tilting it hard sideways (accelY > 1.0 g) restarts the game — no tap needed |
| **Metronome** | Full-screen BPM metronome (60–240 BPM) with hardware-timer accuracy, visual beat dots, time-signature selector (2/4, 3/4, 4/4), and distinct hi/lo tones for downbeat vs weak beats. On the AMOLED a round BPM dial, and it opens from the BOOT menu too |
| **Apps sounds** | Melody on correct math answer, failure tune on wrong; beeps during animations; toggleable. Metronome always sounds regardless of this toggle |
| **Birthday Easter egg** | If today matches any date in the `[birthdays]` list, both the Alarm and Timer play the **Happy Birthday** melody and show `happybirthday.gif` instead of their normal GIF — fully transparent to the user |
| **SD card config** | All settings in `/config.ini` — no recompile needed |
| **LVGL v9** | Hardware-accelerated UI, zero blocking in the main loop |

---

## Hardware

### Board

Two boards are supported, both from Waveshare and both built around the same
1.47-inch panel and AXS5106L touch controller:

| | **[ESP32-C6 Touch LCD 1.47"](https://www.waveshare.com/wiki/ESP32-C6-Touch-LCD-1.47)** | **[ESP32-S3 Touch LCD 1.47"](https://www.waveshare.com/wiki/ESP32-S3-Touch-LCD-1.47)** |
|---|---|---|
| Arduino IDE board | `ESP32C6 Dev Module` | `ESP32S3 Dev Module` |
| Flash | 8 MB | 16 MB |
| PSRAM | none | 8 MB OPI |
| IMU | QMI8658 | **none** |
| SD card slot | shares the LCD SPI bus | own dedicated SPI pins |
| Internal filesystem | 4.9 MB FFat partition | 9.9 MB FFat partition |
| Panel | 172 × 320, JD9853 (ST7789 command set) | identical |

The C6 is the original target and the board this project was developed on. It
features a QMI8658 IMU for motion sensing, an ETA6098 battery charger, and an SD
card slot. This all-in-one design simplifies wiring and allows for a compact
form factor.

You can purchase the C6 board from [Waveshare](https://www.waveshare.com/esp32-c6-touch-lcd-1.47.htm?&aff_id=150729). It’s an affiliate link, so if you use it, you’re basically buying me a coffee (and I really appreciate it)! ☕

#### Feature differences

The S3 board has no IMU, so every tilt-driven interaction is unavailable there.
The firmware detects this **at runtime** (not at compile time), so a C6 whose
QMI8658 fails to answer at boot degrades exactly the same way.

| Feature | C6 | S3 | Notes |
|---|---|---|---|
| Brightness adjust | tilt **or** swipe | swipe | Swipe left/right on the Status screen works on both |
| Tennis Letters, Letters Rain, Snake Letters, Fighter Jet | ✅ | **hidden**, or ✅ with a joystick | Require tilt or joystick steering, so they are removed from the carousel rather than shipped unplayable. Plug in a [KY-023 joystick](#ky-023-joystick-s3-only) and they come back |
| ToneQuest | tilt | swipe, or tilt-equivalent with a joystick | The only game that swaps input rather than hiding — see [Apps carousel](#apps-carousel) |
| Emotion GIF cycling | ✅ | **smile only** | The overlay still opens on upper-left tap; `sleep`/`sad`/`joy` are unreachable without tilt |
| Rock Paper Scissors, Dice | ✅ | ✅ | Tap-driven; shake is a bonus, not the only input |
| Math. Right? | swipe **or** tilt | swipe; plus joystick with *Extra Games* on | Swipes answer on every board, so it is never hidden |
| Bingo | ✅ | ✅ | Tap and the circle both draw |
| RTC restore from log | ✅ | SD card only | The log is deliberately card-only — see [RTC Persistence Log](#rtc-persistence-log) |

> **Not the ESP32-S3-LCD-1.47B.** That is a different SKU which *does* carry a
> QMI8658. This firmware targets the **ESP32-S3-Touch-LCD-1.47**, whose complete
> component list contains no IMU — the I²C bus reaches only the LCD connector and
> the expansion header.

### Display

Key specifications of the display include a resolution of 172 × 320 pixels in landscape mode (ROTATION = 1) and an SPI interface for communication. The touch controller uses I²C for input handling. The board's integrated components make it ideal for building interactive projects like this animated clock.

| Component | Value |
|---|---|
| Controller | JD9853, driven with the ST7789 command set |
| Resolution | 172 × 320 px |
| Interface | C6: `Arduino_HWSPI` on the global `SPI` · S3: `Arduino_ESP32SPI` on **HSPI (SPI3)** |
| Rotation | Landscape (ROTATION = 1) |

The panel, its register init sequence and the whole LVGL layout are identical on
both boards. Only the bus differs: on the C6 the display shares the global `SPI`
object with the SD card, while on the S3 the display is pinned to HSPI explicitly
so it cannot collide with the global `SPI` instance the card uses (the default
would land on FSPI, which does collide).

### Pin Map

Both columns are the values in [`board_config.h`](board_config.h); you never need
to edit them by hand.

| Signal | C6 GPIO | S3 GPIO |
|---|---|---|
| Display DC | 15 | 45 |
| Display CS | 14 | 21 |
| Display RST | 22 | 40 |
| Display Backlight (PWM) | 23 | 46 |
| Display SCK | 1 _(shared)_ | 38 |
| Display MOSI | 2 _(shared)_ | 39 |
| SD Card CS | 4 | 14 |
| SD Card SCK | 1 _(shared)_ | 16 |
| SD Card MOSI | 2 _(shared)_ | 15 |
| SD Card MISO | 3 | 17 |
| Touch I²C SDA | 18 | 42 |
| Touch I²C SCL | 19 | 41 |
| Touch RST | 20 | 47 |
| Touch INT | 21 | 48 |
| IMU (QMI8658) I²C | shared 18 / 19 | — _(no IMU)_ |
| Battery ADC | 0 | 12 |
| Passive Buzzer | **5** → GND | **5** → GND |
| Joystick SW _(optional)_ | — | 8 |
| Joystick VRy _(optional)_ | — | 9 |
| Joystick VRx _(optional)_ | — | 10 |

> **C6:** the display, SD card and buzzer share one SPI bus (SCK=1, MOSI=2); the
> SD card additionally needs MISO=3. Each device uses its own CS pin.
>
> **S3:** the display and the TF card are on **completely separate pins and
> separate SPI hosts** — the card keeps the global `SPI` (FSPI) while the panel
> gets HSPI. Both boards read the battery through an identical 200K/100K divider,
> so the same ÷3 conversion applies.

> **S3 Display RST is 40, not 47.** Waveshare's own Arduino demo passes 47, which
> is the *touch* reset line — their example is wrong. It appears to work only
> because the JD9853 self-resets at power-on. 40 is confirmed working on hardware.

> **The S3 TF slot works over SPI** despite Waveshare's demo using `SD_MMC`. The
> slot is wired for both modes (nets labelled `SD_D0..D3`/`SD_CLK`/`SD_CMD` *and*
> `SD_MISO`/`SD_MOSI`/`SD_SCLK`/`SD_CS`, with 10K pull-ups throughout), so SPI
> mode is used and the existing `SD.h` code needs no changes.

### Board Abstraction (`board_config.h`)

All hardware differences live in one header. It selects on the
`CONFIG_IDF_TARGET_*` macros that the ESP32 core always defines — deliberately
**not** on `ARDUINO_<BOARD>` variant macros, which depend on which board entry
you happen to pick in the IDE. An unsupported target is a compile error by
design rather than a board that builds and then misbehaves.

Besides the pins above it exposes the capability flags the firmware branches on:

| Macro | C6 | S3 | AMOLED 1.75C | Meaning |
|---|---|---|---|---|
| `BOARD_HAS_IMU` | 1 | 0 | 1 | A QMI8658 is fitted (tilt features compile in) |
| `BOARD_HAS_JOYSTICK` | 0 | 1 | 0 | A KY-023 can stand in for the missing IMU (joystick driver and the Extra Games setting compile in) |
| `BOARD_HAS_SD` | 1 | 1 | 0 | A TF slot exists |
| `BOARD_HAS_INTERNAL_FS` | 1 | 1 | 0 | An FFat partition exists to fall back to |
| `BOARD_HAS_LITTLEFS` | 0 | 0 | 1 | Storage is LittleFS on internal flash |
| `BOARD_HAS_PMIC` | 0 | 0 | 1 | AXP2101 power-management IC (battery voltage) |
| `BOARD_HAS_SPEAKER` | 0 | 0 | 1 | ES8311 codec + amp instead of a passive buzzer |
| `BOARD_HAS_EXT0_WAKEUP` | 0 | 0 | 1 | BOOT button also wakes the board from deep sleep |
| `BOARD_SD_SHARES_LCD_BUS` | 1 | 0 | 0 | The card and panel share one SPI bus |
| `BOARD_NEW_LCD_BUS()` | `Arduino_HWSPI` | `Arduino_ESP32SPI` on HSPI | `Arduino_ESP32QSPI` | Expands to the right bus constructor |
| `BOARD_NEW_LCD_DRIVER(bus)` | `Arduino_ST7789` | `Arduino_ST7789` | `Arduino_CO5300` | Expands to the right panel driver |
| `BOARD_NAME` | `"ESP32-C6-Touch-LCD-1.47"` | `"ESP32-S3-Touch-LCD-1.47"` | `"ESP32-S3-Touch-AMOLED-1.75C"` | Printed in the boot log |

The sketch reaches the hardware through a handful of hook macros —
`BOARD_BUZZER_WRITE/FREQ`, `BOARD_SET_BACKLIGHT`, `BOARD_BATTERY_MV`,
`BOARD_TOUCH_INIT`, `BOARD_DISPLAY_SLEEP` and friends. On the two LCD boards
each one expands to exactly the `ledcWrite()` / `analogReadMilliVolts()` /
`bsp_touch_init()` call the sketch used to make inline, so those builds are
unchanged; the AMOLED board points them at `board_amoled_drivers.h`.

### ESP32-S3-Touch-AMOLED-1.75C (third target)

A 466×466 round AMOLED version of the clock. Everything above the hardware
layer — alarms, timer, games, web server, config, NTP, GIFs, birthday mode — is
the same code.

| | S3 Touch LCD 1.47 | S3 Touch AMOLED 1.75C |
|---|---|---|
| Display | ST7789 SPI IPS 172×320 | CO5300 QSPI AMOLED 466×466 round |
| Touch | AXS5106L | CST9217 |
| IMU | none | QMI8658 — **all tilt features work** |
| Storage | microSD + FFat | LittleFS on internal flash (no TF slot) |
| Battery | ADC through a ÷3 divider | AXP2101 PMIC |
| Sound | passive buzzer on GPIO5 | ES8311 codec + NS4150B amp + speaker |
| Wake from sleep | alarm timer, RESET | alarm timer, **BOOT** (there is no RESET key) |
| Buttons | BOOT, RESET | **BOOT** (home / settings menu), **PWR** (display, flashlight, power-off) |
| Microphones | none | 2 × MEMS on an ES7210 ADC — guitar tuner |

You can find the board on [Waveshare's wiki](https://www.waveshare.com/wiki/ESP32-S3-Touch-AMOLED-1.75C).

**How the screen is used.** LVGL drives the whole 466×466 circle. These
screens have round layouts that fill it:

| Screen | Round layout |
|---|---|
| Home clock | 136 px digits across the middle, alarm bell above, running timer below; the four touch zones are the four quarters of the circle (opened with a hold — see *Pocket-safe touch*) |
| Emotion / alarm GIFs | the same 160×86 files, scaled 2.75× to 440×236 |
| Analog clock | 424 px dial |
| Status, battery | 24 px text, rows kept inside the curve |
| WiFi details, shutdown, alarm warning | enlarged popups |
| Clock / Alarm / WiFi editors (from the BOOT menu) | the 320×172 layout scaled 1.35× about the centre, with 64 px editor digits and 24 px text |
| Timer editor | round-native, with **seconds**: hours and minutes are rollers you slide up and down, seconds are a 270° ring round the rim (clockwise = more), and a *Ready! / Not yet* button at the bottom; hold to save, and Ready! starts the countdown |
| Apps menu (games list) and the math gate in front of it | same 1.35× layout, 32 px titles, 24 px text |
| Metronome | whole disc on true black: a 270° BPM dial round the rim (clockwise = faster), big BPM with − / + either side, beat lamps, START/STOP, and the 2/4 · 3/4 · 4/4 picker in the ring's open bottom |
| ToneQuest | the field is the whole disc: the ball rolls inside a circular wall and the four domes glow on the rim at the compass points; touching the rim anywhere counts, the dominant direction picks the dome |
| Fighter Jet | the 160×73 game grid drawn at 3× and centred, with the sky and ground carried on to the rim; minimap in the sky above the compass, health / round / shield in the ground below |
| Other games (RPS, Dice, Coin, Tennis Letters, Letters Rain, Snake Letters, Bingo!, Math. Right?) | the 320×172 screen scaled up 1.26× to 402×216 (same aspect), the largest size at which all four corners stay inside the circle |
| USB carousel (USB Mode, macroPad), the USB-mode editor, macroPad's script list, countdown and typing progress | the same 1.35× layout on true black, 24 px text |

Everything else — a few remaining screens — is still
laid out in 320×172 coordinates. Those screens open in a
320×172 frame centred on a black panel, exactly as they look on the 1.47"
boards (same physical size at ~266 ppi). A tap or long-press on the black
margin around the frame acts on the open screen, so "tap to close" and
"long-press to go back" work from anywhere. They can be given round layouts
one at a time with the toolkit in the sketch: `RUI(lcd, round)` for a value
that differs per board, `RX/RY/RS/RXR/RYB` to map a 320×172 coordinate onto
the circle (identity on the LCD boards), `se_zone_r()` for tap zones, and
`lv_screen_active()` instead of `ui_parent()` (the legacy stage) for the
parent.

**Buttons.**

| Button | Short press | Hold 1.5 s |
|---|---|---|
| **PWR** | display off/on, 0.4 s after the click (it waits to see whether more clicks follow); **double / triple click** = shortcuts (below) — the clock keeps running, rendering pauses and touches and BOOT are ignored while dark, an alarm or timer turns it back on; PWR is the only button that turns it back on (pocket-watch use) | **real power-off** — "Keep holding to power off" and a 3 s countdown; let go to cancel, keep holding (about 4.5 s in all) and the power chip cuts everything; PWR turns it back on |
| **BOOT** | back to the home clock from any screen (an open editor is left without saving; a ringing alarm is acknowledged); already on the home clock, it opens **Waldo**, the step-powered pet (below) — only while the display is on; double / triple click = shortcuts, if assigned | the **settings menu**, from any screen (Waldo's included) — only while the display is on |

Holding PWR for 6 s is the PMIC's own hard power-off, for a hung firmware.
BOOT also wakes the board from deep sleep.

**Waldo — the step-powered pet** (AMOLED, click BOOT on the home clock). Waldo (WaldoRF) is a
little robot whose face is a 1.47" LCD, drawn as pixel art in code. He lives
on the board's **hardware step counter**: the QMI8658 counts steps by itself,
also while the screen is off and while the ESP32 is in deep sleep, and the
firmware keeps today's, yesterday's and lifetime totals in NVS.

| Stage | How he gets there | Where he lives |
|---|---|---|
| Pod | — | a robot workshop: on a charging cradle whose bar fills towards hatching |
| Baby | 1,000 steps: the pod rocks, cracks and hatches | the workshop, learning; he babbles in speech bubbles |
| Child (hat) | 3 days and 9,000 steps after hatching | his room; the window shows the real sky (day, dawn, dusk, night) |
| Grown-up (explorer) | 14 days and 42,000 steps after hatching | his room, in his explorer hat — after a big step day (1.5× the goal, today or yesterday) in his judo gi all day: red headband, black belt |

**Looking after him** (holds only, pocket-safe):

| Hold | What happens |
|---|---|
| left | **feed**: plug in an energy cell (+25 energy). Every 100 steps make a cell; up to 9 are banked, shown under "feed" |
| right | **play**: a random game (Tennis Letters, Letters Rain, Snake Letters, ToneQuest, Math. Right?). It is a child's clock, so play is kept short: after 90 s the game ends at the next end of a round ("Thanks for playing!", or "Time for a break!" at 3 minutes) and you are back with Waldo, who is happier for it: any game of 10 s or more counts, +5 happiness for every 10 s played (a minute = +30), so short games are never wasted. After 3 games in an hour he asks for a walk first (300 steps, or 20 minutes). `[waldo] play_seconds` and `games_per_hour` set this; 0 turns a limit off. The apps menu itself is not limited |
| top middle | his **stats** card: age, steps today / yesterday / lifetime, energy, happiness, cells, games, snacks |
| lower middle | **Discoveries**: the creatures he has found (see below) |

Opening him with BOOT shows his full name for a moment first —
**Waldo**<span style="color:#ff8c28">**RF**</span> (Waldorf, for those who know)
— fading in and out before his scene. A **BOOT** click takes you back to the
clock (a BOOT hold opens Settings); no touch hold leaves his screen, so a
stray hold never drops you on the clock. A tap closes his stats card.
**Taps for fun:** double-tap him and he says hello ("Hi there!", "At your
service!"), triple-tap and he giggles, eyes shut and wiggling, with a giggle
of high notes; swipe up and he does a slow jump, with a rising "boing", his
shadow shrinking on the floor and a puff of dust when he lands (silent when
muted; at night he just mumbles "Zzz... shh!").
Taps never count as a hold, so they never feed, play or open anything.

**Growing up, and Discoveries.** When he hatches or grows (or finds a
creature), the clock shows a gold sparkle in the complication strip and gives
one chirp; the moment itself plays the next time his screen opens — the pod
rocking and cracking with light breaking through, or Waldo glowing — then a
bright white flash and the new stage in a ring of sparkles. Every milestone is
a **discovery**: Waldo goes on an adventure and finds a mythical creature,
which then lives in the Discoveries list (hold the lower middle): tap a found
one to replay its adventure, or one not found yet for what it needs and how
far along he is.

| Creature | Found by | | Creature | Found by |
|---|---|---|---|---|
| Unicorn | 4,000 steps together | | Pegasus | 6,000 steps in one day |
| Phoenix | 6,000 steps together | | Yeti | a walk in the snow season |
| Griffin | 8,000 steps together | | Jackalope | 50 snacks shared |
| Sea serpent | 10,000 steps together | | Kitsune | 10 games played |
| Dragon | 12,000 steps together | | Thunderbird | daily goal 7 days in a row |
| Kraken | 14,000 steps together | | Sphinx | every pastime 5 times |
| | | | Qilin | daily goal 30 days in a row |

"Together" counts from the day his pod was made. A pod does not go exploring:
discoveries start once he has hatched.

**Good morning.** The first time you open him each day between 5:00 and
12:00 he is still asleep: he stretches up with a big yawn, blinks awake and
says "Good morning! Let's walk 3,000 steps today!" (your daily goal); a baby
says "mo-ning!". Later visits that day get his usual greetings.

**Tilt him out of view.** As soon as you tilt the device (from about 15°) he
leans and wobbles downhill, more the further you tilt. Hold it at about 45°
for half a second and he slides out that way, faster and faster ("Wheee!"); a
quick or small tilt only makes him sway. While he is away the room stays, his need bubble still shows, and now
and then he peeks in from the edge. Level the device again (under about 30°)
and he hurries back in — or hold left, right or the top to call him back. Tilt is
ignored while he is a pod, asleep, being fed or showing his stats.

Energy and happiness drop slowly by day (never at night). His needs show as a
round bubble at 6 o'clock — hungry (apple), bored (a spinning beach ball),
sleepy before bed (moon), sick (plaster: out of energy and unhappy until fed
and played with) and too hot (thermometer, when the CPU runs hot: give the
device a rest) — and as a small badge on the home faces. A new need gets one
gentle chirp, at most every 30 minutes, by day, never while muted or over an
app. He never dies.

When steps are coming in he goes **for a walk** outside — spring blossom,
summer green, autumn leaves or winter snow (with a red scarf), by the calendar.
When he is content he busies himself with a **pastime**, changing every few
minutes: knitting (the scarf grows a stripe each time), drawing at an easel
(his drawings hang on the wall), wooden blocks and a rainbow stacker (the tower
grows), guitar and drums by day (a short riff or beat), and once grown up
reading and, by day, judo practice: the room turns into a dojo (tatami mats, a
scroll) while he goes through a stance, a bow and a kiai in his gi. His room follows the calendar: **Sinterklaas** 1–6 December (a shoe with a
carrot, a chocolate W, pepernoten), a **Christmas tree** 7–31 December, and
**fireworks** on New Year's Eve, when he stays up. At night (20:30–07:00) he
sleeps in a red nightcap. He greets you, chats, celebrates the daily goal and
milestones (10,000 steps in a day, 50,000 / 100,000 / … lifetime) and chirps in
little pentatonic notes — never at night or while muted. The step ring at the
rim is today's steps against the daily goal.

**How steps are counted.** The QMI8658's built-in pedometer turned out not to
count on this board, so the firmware counts steps itself from the
accelerometer (25 readings a second, a step for each peak 0.28–2 s after the
last, starting after 4 in a row). It counts whenever the processor runs — with
the screen on or off. Holding PWR to power off cuts the motion sensor's power
too, so nothing can count then.

**Pocket sleep.** Once the screen has been off for 5 minutes and nothing is
running, the clock drops into light sleep: WiFi goes down, the gyroscope and the
touch controller switch off, the processor slows to 80 MHz
and sleeps between step readings, keeping the whole UI in memory. On waking
the serial log reports how much of that time the CPU was actually awake. (Sound is on demand at all times: 2 s after the last
sound the audio clock to the ES8311 stops and the tone task sleeps until the
next one is asked for.) PWR or BOOT wakes it at once (a press is seen within ~80 ms and works
as usual); an alarm wakes it 2 minutes early; it stays awake on USB power and
while a timer, stopwatch, metronome, tune, game, menu or editor is running
(Waldo's screen is fine). WiFi reconnects and re-syncs the time once the
display is turned on. Woken without the display (a USB cable plugged in, a BOOT
shortcut such as mute with its badge on a dark screen), WiFi stays off and,
off USB, pocket sleep resumes after 15 s instead of the full timeout.
`[power] pocket_sleep = true | false` and `pocket_sleep_timeout = 300`
(seconds, 30–3600).

**Where it is kept.** Steps (today, yesterday, lifetime) and Waldo's progress
(stage, hatch date, energy, happiness, cells, what he has made) live in the
board's NVS flash area (namespaces `steps` and `waldo`), not in config.ini, so
they survive reboots, deep sleep and editing config.ini. A copy is kept in
**`waldo.ini`** next to config.ini in the file storage: written at once when he
hatches or grows, at most hourly while steps come in, and before deep sleep or
power-off. Flashing a **full.bin at 0x0** blanks NVS but not the file storage,
so at the next boot Waldo and the totals are restored from `waldo.ini` ("I
remember you, partner!"), losing at most the last hour's steps. The file is
only read when NVS has lost them; otherwise NVS wins and the file is
refreshed. For a **fresh pod**, delete `waldo.ini` in the file manager, then
flash a full.bin. Uploading a new LittleFS data image replaces the whole file
storage, `waldo.ini` included. Flashing only the app image
(`<sketch>.ino.bin`) at **0x10000** leaves NVS alone altogether.

Settings: `[waldo] goal` (daily step goal, default 3,000; also *Settings →
Complications → Daily step goal*) and `[waldo] stage = auto | pod | baby |
child | grownup` (to see a stage without walking for it) and `[waldo] tilt =
true | false` (walk out of view when tilted). For reviewing the whole game quickly,
`[waldo] fast = true` is a test pace: growth steps and step milestones ÷ 10
(he hatches at 100 steps, is a child after 900 and grown-up after 4,200), a
"day" of his age is 10 minutes (child after 30 minutes, grown-up after 2 h 20),
a cell every 10 steps, hunger and boredom ten times faster, pastimes every
30 seconds (and Discoveries' step targets ÷ 10 too). His stats card says "(FAST test)". Growth made in fast mode stays
when it is switched off; for a fresh pod, delete `waldo.ini` and flash a
full.bin. The home faces can
show today's steps and Waldo's current need as complications
(`[menu] show_steps`, `show_waldo`). The pixel art is generated from shapes by
`tools/waldo/export_waldo.py` into `waldo_art.h`.

**Power off vs. deep sleep** (AMOLED).

| | Power off (hold PWR) | Deep sleep (hold the battery screen) |
|---|---|---|
| Battery drain | next to nothing — every rail is off | small, but the rails stay up |
| Wakes with | PWR | the alarm, or BOOT |
| Alarm | **does not ring** (the popup warns when one is set) | rings |
| Time of day | restarts from the moment it went off, until NTP corrects it | kept |

There is no separate clock chip, so after a power-off the time restarts from
when it went off (stored once per power-off). With WiFi in `wifi` mode NTP
fixes it within seconds; in AP or OFF mode set it by hand. At critical battery
the AMOLED powers off for real instead of sleeping.

**Pocket-safe touch** (AMOLED). Carried as a pocket watch, the glass gets
brushed and pressed, so on this board nothing on the home clock or the analog
clock reacts to a tap:

| Where | LCD boards | AMOLED |
|---|---|---|
| Home clock, a quarter of the screen | tap opens it (smile GIF, analog clock, status, battery) | **hold** opens it; upper-right **switches the clock face** (digital ↔ analog) |
| Home clock, hold anywhere | settings carousel (CLOCK / TIMER / ALARM / WiFi) | opens that quarter's screen; the settings are in the BOOT menu |
| Analog clock | a screen of its own: tap = back, hold = USB carousel | a **home face**, not a separate screen: the same four hold corners, bell and timer countdown as the digital face; USB is in the BOOT menu |

**Settings menu** (AMOLED: hold BOOT, from any screen). A list that scrolls and snaps the
nearest row to the centre of the circle:

| Row | Opens |
|---|---|
| Clock, Timer, Alarm | their editors, as in the old carousel; hold saves |
| Face: *Digital / Analog* | switches the home clock face and goes home to show it; saved as `[menu] clock_face` |
| Complications | Battery %, Date and Mute icon on the home faces — tap a row to cycle Off / Digital / Analog / Both; saved as `[menu] show_battery`, `show_date`, `show_mute` |
| Stopwatch | start / stop, laps and reset (below) |
| WiFi: *mode* | the WiFi mode editor; hold applies |
| USB Options | the USB carousel (USB mode, macroPad) |
| Volume | a full-screen dial — drag clockwise for louder, with a tick every 5 %; saved as `[audio] volume` when you lift your finger. While muted the speaker icon is red and crossed out and the caption says so; **tap the speaker** to mute / unmute |
| Metronome | the Metronome app directly (no math gate) |
| Guitar Tuner | a chromatic tuner on the board's microphones (below) |
| Shortcuts | assign the button shortcuts (below) |
| Flashlight | the whole panel as a light (below); also a PWR triple-click by default |

A hold goes back one level (screen → menu → home) and the menu reopens on the
row you came from; BOOT goes home from anywhere.

**Stopwatch** (AMOLED). Minutes, seconds and hundredths (hours once it
passes an hour), with an orange ring that sweeps once a minute. **Start /
Stop** on screen or with **PWR**: while the stopwatch is open, PWR belongs to
it — each click starts or stops at once, timed where the click is seen, and
the display cannot be switched off. **Lap** while running records a lap (the
last three are listed); the same button is **Reset** when stopped. Leave the
screen (hold, or BOOT) and PWR is the display button again; the stopwatch
keeps running in the background and is still going when you come back, but a
reboot or power-off clears it. Also a shortcut action: `stopwatch`.

**Button shortcuts** (AMOLED). Seven slots, each set to one action in
*Settings → Shortcuts* (pick a slot, then an action) or in `config.ini`:

| Slot | `[shortcuts]` key | Default |
|---|---|---|
| PWR ×2, screen off | `pwr2_dark` | `glance` — time for 5 s, then dark again |
| PWR ×3, screen off | `pwr3_dark` | `flashlight` |
| PWR ×2, screen on | `pwr2_on` | `timer` — start / stop with the last duration |
| PWR ×3, screen on | `pwr3_on` | `flashlight` |
| BOOT ×2 | `boot2` | `none` |
| BOOT ×3 | `boot3` | `none` |
| hold BOOT + click PWR | `boot_pwr` | `mute` |

Actions: `none`, `glance`, `analog` (the analog face until you go home), `battery`, `timer`
(start/stop), `stopwatch`, `alarm` (on/off), `mute` (game and menu sounds on/off — alarms
always ring), `wifi` (off ↔ the previous mode), `sleep` (the usual deep-sleep
countdown), `flashlight`, `metronome` (opens it ticking at the last BPM),
`tuner`, `volume`, `dice`, `coin`, `bingo`, `smile` (smile GIF; on a USB HID
persona the jiggler runs while it is open), `macro` (macroPad — straight to
the countdown of `macro_script = <name>` if set, else the script list).

- The quiet actions (timer, alarm, mute, wifi) leave the display as it is and
  answer with a tone: rising = on / started, falling = off / stopped, a low
  note = nothing to do (no timer duration set). These tones play even with
  sounds muted. If the speaker amplifier has gone to sleep it is woken first,
  so the tone starts about 250 ms late rather than being lost.
- `mute` also pops up a small round badge at 12 o'clock for a moment: a red
  crossed-out speaker when muted, a white speaker when sound is back. Only
  unmuting plays a tone; muting is silent, the badge says enough.
- Plugging the USB cable in or out pops up the same kind of badge: a green
  lightning bolt when it goes in, the battery with its level when it comes
  out (checked every second).
- With the display off, these badges light the screen for about 1.7 s with
  only the badge on black, then it goes dark again. Touch the screen or
  click PWR meanwhile and it stays on, on the screen that was open.
- From a dark screen, `glance`, `analog` and `battery` light it for 5–8 s
  and go back to dark unless you touch it.
- Apps opened by a shortcut skip the math gate, and holding to exit goes home.
- An unassigned PWR double / triple click acts as one click (display on/off).
  An unassigned BOOT double / triple click goes home.
- **Speed:** PWR on/off always waits 0.4 s for a possible second click. BOOT
  only waits when `boot2` or `boot3` is assigned; with both `none` (the
  default) BOOT goes home instantly.
- The BOOT+PWR combo needs the PWR click within 1.5 s of pressing BOOT
  (after that BOOT opens Settings). Holding both is still download mode.

**Flashlight** (AMOLED). Modelled on the Apple Watch's: the round panel lit
edge to edge in one of three modes — steady white, flashing white (2 Hz),
steady red — chosen by swiping left / right (dots at the bottom show which,
for a moment). It runs at full brightness when the screen points away from
you and dims to about 35 % when it faces up at you, like the watch when you
turn your wrist back. Swipe down or hold to turn it off; your normal
brightness comes back. Open it from the Settings menu (last row), or with a
shortcut — by default **triple-click PWR**, with the display on or off, e.g.
in a pocket. From a dark screen, turning it off (swipe down, hold, a single
PWR click or the shortcut again) returns to dark. The last mode used is remembered until reboot.

**Guitar tuner** (AMOLED). The board's two microphones (ES7210 ADC, 16 kHz)
feed a YIN pitch detector that runs only while the tuner is open — about
2–3 ms of maths every 32 ms on core 0. The screen shows the nearest note and
octave (chromatic, A4 = 440 Hz), a cents arc across the top (−50…+50, green
within 5, amber within 15), the frequency, and which string of standard
tuning (E A D G B E) you are nearest. It reads from about 61 Hz to 444 Hz —
low E to high E with room for a string that is far out. Hold the device near
the soundhole and pluck one string at a time; hold (or BOOT) to leave.

**Flashing the AMOLED.** This board has no RESET key, and the ESP32-S3 only
reads BOOT at a real power-on — waking from sleep with BOOT held just starts
the firmware again. Two ways into USB download mode:

1. **Firmware running (screen on):** hold **BOOT**, then also hold **PWR** for
   1.5 s. The screen says *USB download mode* and the board appears as a serial
   port; flash. (The power-off popup may appear first if BOOT was held a while
   — keep holding.)
2. **Always works, even if the firmware hangs:** hold **PWR** 6 s until the
   screen goes dark (power off). Then hold **BOOT**, press **PWR** to power on,
   and let go of BOOT a second later. Or: battery unplugged, hold BOOT, plug USB.

To leave download mode, hold PWR 6 s and press it again, or let the flasher
reset the board.

**Building — Arduino IDE.** Uncomment `#define BOARD_AMOLED_175C 1` in
`board_select.h`, copy `partitions/esp32s3-amoled175c-littlefs-16MB.csv` next to
the sketch as `partitions.csv`, then:

| Setting | Value |
|---|---|
| Board | ESP32S3 Dev Module |
| Flash Size | 16MB (128Mb) |
| Partition Scheme | Custom |
| PSRAM | OPI PSRAM |
| CPU Frequency | 240MHz |
| USB Mode | USB-OTG (TinyUSB) — same as the S3 LCD board |
| USB CDC On Boot | Disabled — same as the S3 LCD board |

Undo both steps before building for an LCD board again: the core uses a
sketch-folder `partitions.csv` for *every* board, and `board_select.h` would
turn an S3 LCD build into an AMOLED one.

**Building — CLI.** `make esp32s3-amoled175c` (after `make setup
CHIP=esp32s3-amoled175c`) passes `-DBOARD_AMOLED_175C=1` and the partition
table itself; leave `board_select.h` alone. CI builds it as a third matrix
entry, and releases carry `firmware-<ver>-esp32s3-amoled175c-full.bin`.

**Extra libraries (AMOLED only).** SensorLib 0.5.2 (CST9217 touch) and
XPowersLib 0.3.3 (AXP2101), both from Library Manager. The CO5300 and QSPI
drivers are already in GFX Library for Arduino 1.7.0 — Waveshare's bundled
fork is not needed. The LCD builds do not need either library.

**Putting files on LittleFS.** There is no card to copy files onto. Three ways:

1. **Do nothing.** On first boot the partition is formatted and a default
   `config.ini` is written; join WiFi and the firmware downloads the missing
   GIFs itself, exactly as on a card-less S3.
2. **Web file manager** — upload `config.ini`, GIFs and scripts from the
   browser (see *File manager* below).
3. **Arduino IDE upload.** Install the
   [arduino-littlefs-upload](https://github.com/earlephilhower/arduino-littlefs-upload)
   plugin, copy the contents of `sd_card_root/` into a `data/` folder next to
   the sketch (it is git-ignored), close the Serial Monitor, then
   **Ctrl/Cmd+Shift+P → "Upload LittleFS to Pico/ESP8266/ESP32"**. This
   overwrites everything on the partition, settings included.

A firmware update with the `-full.bin` does not touch LittleFS (it ends at the
app partition). *Erase all flash* does.

**AMOLED: hardware status.** Confirmed on a board: display and brightness,
touch across the whole circle, left/right tilt (`BOARD_IMU_INVERT_Y 1`),
speaker sound and volume, BOOT and PWR buttons, the BOOT+PWR download-mode
combo, and deep sleep with BOOT to wake. Still to confirm — please report
what you see:

- Forward/back tilt (X): on the smile-GIF screen, tilting the top away from
  you should show the sad face. If not, set `BOARD_IMU_INVERT_X 1`.
- Flashlight dimming: it should dim when the screen faces up at you. If it
  dims when pointed at the floor instead, the Z sign in `qs_fl_tick()` needs
  flipping.
- Guitar tuner: the serial log should show `[MIC] ES7210 at 0x4…`. If the
  reading jumps or stays at "play a string", adjust `ES7210_MIC_GAIN`.
- Power-off: holding to 0 powers the board off and PWR turns it back on;
  check whether plugging in USB also turns it on.
- AP mode on iPhones: a phone getting a 169.254.x address is an open issue.
  The serial log prints `client joined` / `DHCP lease` lines for each phone;
  a join with no lease line after it points at DHCP.

Adding another board means adding one `#elif` block here (and, if its hardware
needs real drivers, a file like `board_amoled_drivers.h`) — not touching the
sketch.

### Battery & Charging

The board includes an **ETA6098** switching-mode CC/CV charger. It handles charging automatically in hardware — pre-charge, constant current, constant voltage, and end-of-charge termination. Leaving the device plugged in permanently is safe; the IC stops charging and monitors the battery without any firmware involvement.

The firmware reads battery voltage through a ÷3 ADC voltage divider on GPIO0 and maps it to percentage using a piecewise LiPo discharge curve (4.20V = 100%, 3.00V = 0%). A small voltage offset while USB is connected is normal and not a firmware bug.

### Buzzer Wiring

Connect a **passive buzzer** (not active) between **GPIO 5** and **GND**. If the buzzer is very loud, add a 100 Ω resistor in series. The firmware drives it via PWM using `ledcChangeFrequency()` to produce distinct pitches for alarms, menu sounds, and game audio.

### KY-023 Joystick (S3 only)

The S3 has no IMU, so **Tennis Letters**, **Letters Rain**, **Snake Letters** and
**Fighter Jet** are hidden from the apps carousel until a joystick is enabled.
A £2 **KY-023** analog joystick module on the expansion header restores those
four games; **ToneQuest** remains available and switches to swipe input instead.

Entirely optional. Until you turn it on — **Extra Games**, in the
[USB carousel](#usb-mode--mouse-jiggler-s3-only) or `[joystick] extra_games` in
`config.ini` — no pin is claimed, no ADC is read and nothing about the board
changes. The C6 does not compile any of it at all.

#### Wiring

Five female-to-female Dupont leads to header **P1**. The module's pin is silk-screened `+5V`; **ignore that and power it from 3V3.** It is a bare potentiometer divider with no level shifting, so a 5 V rail puts up to 5 V straight onto an ADC input rated for VDD + 0.3.

| KY-023 pin | Signal | ESP32-S3 | P1 pin |
|---|---|---|---|
| `GND` | ground | GND | 3 (or 4) |
| `+5V` | power | **3V3 — not 5 V** | 6 (or 8) |
| `SW` | button | GPIO 8 (internal pull-up) | 20 |
| `VRy` | on-screen left/right | GPIO 9 (ADC1_CH8) | 18 |
| `VRx` | on-screen up/down | GPIO 10 (ADC1_CH9) | 16 |

The pin names are the ones printed on the module. Its axes are turned 90° from
the screen's, so the module's **VRy** steers left/right and **VRx** up/down —
wire them as above and the games move the right way. If one direction still
comes out backwards, set `invert_x` or `invert_y` (see below); these always
refer to the on-screen axes.

```
        P1 (2×11)                     KY-023
   1  VBUS   VBAT    2
   3  GND ───┐ GND   4                ┌──────────┐
   5  TXD  3V3 ──┐   6                │  GND ────┼──→ P1.3
   7  RXD  3V3   │   8                │  +5V ────┼──→ P1.6  (3V3!)
   9  EN    SCL     10                │  SW  ────┼──→ P1.20 (GPIO8)
  11  IO1   SDA     12                │  VRy ────┼──→ P1.18 (GPIO9)
  13  IO2   IO11    14                │  VRx ────┼──→ P1.16 (GPIO10)
  15  IO3   IO10 ───┼──→ VRx          └──────────┘
  17  IO4   IO9  ───┼──→ VRy
  19  IO5*  IO8  ───┼──→ SW            * GPIO5 is the buzzer
  21  IO6   IO7     22
```

**Why these three pins.** They must be on **ADC1** (GPIO 1–10): ADC2 is unreadable
whenever the WiFi radio is up, and this device runs the radio by default. That
leaves GPIO 1–10 minus GPIO 3 (a strapping pin) and GPIO 5 (the buzzer). GPIO 8,
9 and 10 are the three highest free ones and sit together at the bottom of P1,
next to a GND and a 3V3 pin. Verified against the
[S3 schematic](https://files.waveshare.com/wiki/ESP32-S3-Touch-LCD-1.47/ESP32-S3-Touch-LCD-1.47-Schematic.pdf):
nets `IO8`, `IO9` and `IO10` each appear exactly twice, at the module pin and at
the header, so nothing on the board contends for them.

#### Calibration and tuning

The resting position is **measured at startup**, not assumed — a KY-023's
potentiometers are ±10% parts and its centre detent is mechanical, so the idle
reading is routinely a couple of hundred counts off mid-scale. Leave the stick
alone while the device boots. Each half-travel is then scaled against its own
span, so both directions reach full deflection even on an off-centre stick.

Two tunables, both a percentage of full deflection (`[joystick]` in `config.ini`):

| | Default | Meaning |
|---|---|---|
| `dead_zone_percent` | 18 | Below this the stick reads as centred. Raise it if a resting stick drifts |
| `edge_percent` | 90 | At this deflection the stick reads as *fully* deflected. Lower it if the ball or paddle will not quite reach a wall |

If an axis responds backwards — which depends only on how the module happens to
be rotated on its leads — set `invert_x` or `invert_y` to `true` rather than
resoldering.

#### USB mouse control

With **Extra Games** enabled and a USB HID persona selected, the joystick also
controls the host mouse while the smile GIF is open. Push the stick to move the
pointer; press its button to left-click, or hold it while moving to drag. This
control is available as soon as the overlay opens, before the automatic mouse
jiggler's five-second delay. Moving or clicking postpones the next automatic
nudge so it does not interrupt deliberate pointer control. Set
`[joystick] mouse = false` to disable joystick mouse control, or adjust
`mouse_speed` (1–40, default 8 pixels per 20 ms at full deflection) to change
pointer speed. This is an ESP32-S3-only feature; the ESP32-C6 has no USB HID.

#### How each game reads it

Two control schemes, both reusing the speeds and constants the games already
have. No new speed or delay setting is introduced.

- **Direction control** — deflection past the dead zone moves the object that
  way at its configured speed; releasing stops it. This is what the IMU tilt
  does today.
- **Position control** — deflection maps proportionally onto the object's
  travel, and the object *holds* there. Centred is centre, half deflection is
  halfway to the wall, full deflection (at `edge_percent`) is the wall.
  Releasing returns it to the centre. This is what the IMU's bubble-level does
  today; the joystick's deflection simply substitutes for the tilt angle.

| Game | Scheme |
|---|---|
| **Snake Letters** | Direction, all four ways. Dominant axis wins; a 180° reversal is still blocked |
| **Tennis Letters** | Direction, or position — `[joystick] paddle_mode` |
| **Letters Rain** | Direction, or position — `[joystick] paddle_mode` |
| **Math. Right?** | Push right for *right*, left for *wrong*. The stick must come back towards centre before the next sum accepts a push |
| **ToneQuest** | Position, on both axes. The levelling gate, the tones, the sequence and the win/lose logic are all unchanged; the stick just replaces the tilt |

**The stick also drives the apps carousel.** Push it left or right to page
through the games — one item per push, and holding it keeps paging, like a key
held down. After a game it has to come back to centre before it pages, so a
stick still pushed into a wall when the game ends doesn't skip items.

**The button stands in for the taps**, so a joystick player never has to reach
for the screen mid-game:

| Where | Button press |
|---|---|
| Apps carousel | Enters the highlighted item, like tapping the middle |
| Game mode carousel (Tennis Letters, Letters Rain, Snake Letters, Math. Right?) | Starts the highlighted mode. Push **up** to back out to the apps carousel; left/right pages the modes |
| Tennis Letters, Letters Rain, Snake Letters, Math. Right? — playing | **Pauses**, like tapping the field |
| Same games — paused | **Resumes**, like tapping the *Paused* popup |
| Any joystick game — game over | Plays again, like tapping the popup |

Exiting a game (a long press) stays on the touchscreen. ToneQuest has no pause
— it is turn-based and already waits for you between turns — so there the
button only restarts a finished game.

---

## Software Dependencies

Install board through **Arduino IDE → Tools → Board → Boards Manager**, search `esp32` and install **esp32 by Espressif** (this will provide SD, WiFi & WifiMulti libraries).

Board package: **esp32 by Espressif 3.3.13** (the newest 3.x core; the 4.x line, on ESP-IDF 6, is a separate migration). Install all libraries through **Arduino IDE → Library Manager** unless noted otherwise.

| Library | Version tested | Purpose |
|---|---|---|
| **LVGL** | 9.6.0 | UI framework — widgets, animations, timers |
| **Arduino_GFX_Library** | 1.7.0 | Display driver (JD9853 via the ST7789 command set) |
| **FastIMU** | 1.3.0 | QMI8658 accelerometer (tilt brightness + emotion tilt) |
| **esp_lcd_touch_axs5106l** | board-specific (included in repo) | Capacitive touch controller (LCD boards) |
| **SensorLib** | 0.5.2 | CST9217 touch — **AMOLED 1.75C only** |
| **XPowersLib** | 0.3.3 | AXP2101 PMIC — **AMOLED 1.75C only** |
| **SD** | built-in ESP32 (pre-install with esp32 Board) | SD card file access |
| **FFat** | built-in ESP32 (pre-install with esp32 Board) | Internal-flash fallback storage (both boards) |
| **WiFi / WiFiMulti** | built-in ESP32 (pre-install with esp32 Board) | WiFi connection |

> `SD`, `FFat`, `WiFi`, `WiFiMulti`, `SPI`, and `time.h` are part of the ESP32 Arduino core — no separate install needed.

> **FastIMU is required even for the S3**, which has no IMU: the header is
> included unconditionally, and the tilt code paths are disabled at runtime rather
> than compiled out. The versions above are the exact ones CI pins, so a local
> build reproduces CI byte-for-byte.

---

## lv_conf.h Settings

**Nothing to edit — `lv_conf.h` ships in this repository, in the sketch folder.**
LVGL finds it there automatically (it checks the including file's own directory
before the library's), so a fresh clone builds as-is.

> Do **not** create a second copy inside `Arduino/libraries/lvgl/src/`. LVGL uses
> the first one it finds, so a second copy silently overrides the repo's config
> and is lost on the next library update. If you previously created one, delete it.

CI compiles against this exact file, so the board and the build agree by
construction. For reference, these are the settings the project depends on:

```c
// Enable the file (first line of the file)
#if 1  /* was #if 0 */

// Memory — use system malloc (required for GIF decoder)
#define LV_USE_STDLIB_MALLOC    LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING    LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF   LV_STDLIB_CLIB

// GIF decoder
#define LV_USE_GIF  1

// Fonts — all required
#define LV_FONT_MONTSERRAT_14  1
#define LV_FONT_MONTSERRAT_16  1
#define LV_FONT_MONTSERRAT_48  1
```

> `montserrat_96` and the `dejavu_mono_*` fonts are **custom generated files** — see [Custom Fonts](#custom-fonts) below.

---

## Custom Fonts

### Montserrat 96 (clock digits)

The large clock digits use a custom Montserrat bitmap at 96 px, generated offline to include only the characters needed (digits 0–9 and colon), keeping the file small.

1. Download **Montserrat-Regular.ttf** from [Google Fonts](https://fonts.google.com/specimen/Montserrat)
2. Go to **[https://lvgl.io/tools/fontconverter](https://lvgl.io/tools/fontconverter)**
3. Settings: Font = `Montserrat-Regular.ttf`, Size = `96`, Range = `0x30-0x3A`, Bpp = `4`, Name = `montserrat_96`
4. Download `montserrat_96.c` and place it in the sketch folder

### DejaVu Mono (apps menu / ASCII games)

The apps menu and ASCII game screens use DejaVu Sans Mono for fixed-width art rendering. Three sizes are needed: 8, 14, and 16 px.

1. Download **DejaVuSansMono.ttf** from [dejavu-fonts.github.io](https://dejavu-fonts.github.io)
2. Use the same LVGL font converter tool above
3. Generate three files with Name = `dejavu_mono_8` / `dejavu_mono_14` / `dejavu_mono_16`, same size values, full printable ASCII range (`0x20-0x7E`), Bpp = `4`
4. Place all three `.c` files in the sketch folder

Arduino will compile them automatically as part of the project.

---

## SD Card Setup

Format the SD card as **FAT32**. Create the following structure:

```
SD root/
├── config.ini
├── last_seen.txt            ← created automatically by the firmware
├── scripts/                 ← created automatically; macroPad reads it
│   ├── ASCII_house.art          ← bundled sample
│   ├── ASCII_hut.art            ← bundled sample
│   └── ASCII_penguin.art        ← bundled sample
└── cruzr_emotions/
    ├── cruzr_smile.gif          ← 160 × 86 px  (scheduled day animation + emotion: upright)
    ├── cruzr_sleep.gif          ← 160 × 86 px  (scheduled night animation + emotion: tilt back)
    ├── cruzr_sad.gif            ← 160 × 86 px  (emotion: tilt forward)
    ├── cruzr_joy.gif            ← 160 × 86 px  (emotion: tilt left or right)
    ├── alarm_animation.gif      ← 160 × 86 px  (plays when alarm fires)
    ├── timer_animation.gif      ← 160 × 86 px  (plays when countdown reaches zero)
    ├── happybirthday.gif        ← 160 × 86 px  (Easter egg — replaces alarm/timer GIF on birthdays)
    └── christmas.gif            ← 160 × 86 px  (seasonal alarm/timer GIF — used in December)
```

### Storage backends

The firmware picks **one** filesystem at boot and uses it for everything:

1. An **SD card**, if one mounts. A card always wins.
2. Otherwise the **internal FFat partition** — 4.9 MB on the C6, 9.9 MB on the S3.

Everything — `config.ini`, the GIFs, the web config editor — routes through that
single choice, so the layout above is identical whichever backend is active. The
Status screen's config editor shows a badge telling you which one is in use.

On a board with no `config.ini` on the active storage, the firmware writes a
complete default one on first boot, including the `[clock]`, `[animation]` and
`[birthdays]` sections. **The default WiFi mode is `ap`**, because a device
without a valid config has no valid credentials either, and on internal flash the
web UI is the only way to set them.

> **A cardless board needs its GIFs put on flash once.** Boot the board with a card
> in the slot and the animations are mirrored onto the FFat partition
> automatically at step `[7a]`, after which the card can come out for good. On a
> board that has never seen a card, upload them through the
> [file manager](#file-manager) at `/files` instead. Until either has happened it
> shows `GIF not found on Internal flash (FFat)` where an animation would be.
>
> **Provisioning covers GIFs and `config.ini` only — not `/scripts`.** macroPad
> art is never copied from card to flash, so a board that mirrors its animations
> and then has the card removed comes back with an empty script list. See
> [macroPad](#macropad--ascii-art-over-usb-s3-only) for how to put art on flash.

### GIF Requirements

GIF files **must be resized to 160 × 86 pixels** before copying to storage. The LVGL GIF decoder allocates an ARGB8888 canvas (width × height × 4 bytes) plus decoder state. At 160 × 86 px the whole decode costs 84 KB, measured on hardware. At full 320 × 172 px the canvas alone is 220 KB, and with decoder state that is ~249 KB against the ~221 KB largest contiguous block the ESP32-C6 can offer — it does not fit whether or not WiFi is up.

The S3 could in principle render them at native resolution, since its PSRAM gives ~8 MB of contiguous space, but the assets are shared between both boards so they stay at 160 × 86.

**To resize:** go to [https://ezgif.com/resize](https://ezgif.com/resize), upload your GIF, set Width=160 Height=86, download and copy to the SD card.

The firmware scales them 2× at render time to fill the 320 × 172 screen.

### RTC Persistence Log

The firmware automatically creates and maintains `/last_seen.txt` on the SD card. Every hour (and whenever the clock or config is saved) it appends a line like:

```
2026-03-23 07:30:00Z (3.92V)
```

On cold boot with no WiFi, the firmware reads the last line and restores the RTC to that timestamp. Logging stops automatically if battery voltage drops below 3.4V.

> **The log is SD-card-only by design**, because it grows without bound and the
> internal flash partition is not the place for that. The consequence is that a
> **cardless board cannot restore its clock** from a log — with no WiFi it starts
> with an unset RTC and shows `Status` instead of the date until the time is set
> from the web UI or the clock editor.

---

## config.ini Reference

```ini
[wifi]
# wifi = join the network below, NTP runs, web UI reachable on the LAN
# ap   = own open hotspot only, no internet/NTP, web UI reachable on the hotspot
# off  = airplane mode — radio fully down, no NTP, no web UI
mode = wifi
ssid = myhomewifi
password = changeme
# Reached at http://<hostname>.local in wifi mode. Must be unique on your
# network — give a second clock its own name, e.g. esp32clock2.
hostname = esp32clock

[clock]
ntp_server = pool.ntp.org
# POSIX timezone string — set once, handles DST automatically forever.
# Netherlands: CET-1CEST,M3.5.0,M10.5.0/3
# UK:          GMT0BST,M3.5.0/1,M10.5.0
# US Eastern:  EST5EDT,M3.2.0,M11.1.0
# US Pacific:  PST8PDT,M3.2.0,M11.1.0
# No DST (Japan): JST-9
tz = CET-1CEST,M3.5.0,M10.5.0/3

[alarm]
enabled = true
time = 07:10
# Number of 4-beep sequences before auto-stop. 0 = beep until screen is touched.
beep_sequences = 5

[timer]
# Last used countdown duration (HH:MM, or HH:MM:SS when seconds are set on
# the AMOLED's round editor). Saved automatically.
duration = 00:05
beep_sequences = 3

[animation]
# Play smile GIF (day) or sleep GIF (night) automatically
# set schedule = false to disable
schedule = true
# Seconds the GIF plays before fading back to the clock (3-60)
duration = 10

[menu]
# Mutes/unmutes Apps Menu math sounds and game audio only
sounds = true

[usb]
# S3 only — ignored on C6 (no USB-OTG peripheral). See "USB Mode — Mouse
# Jiggler" below. Changing this outside the on-device editor still requires a
# reboot to take effect, same as changing it from the touchscreen.
# hid        = mouse only, no serial port
# hid_serial = mouse + Serial debug output (default)
# serial     = Serial debug only, no mouse
mode = hid_serial

[joystick]
# S3 only — the section is never written on a C6, which has an IMU instead.
# External KY-023 on the expansion header. See "KY-023 Joystick (S3 only)".
# Wiring: SW=GPIO8 (P1.20), VRy=GPIO9 (P1.18), VRx=GPIO10 (P1.16),
#         power from 3V3 (P1.6) and GND (P1.3) — never from 5V.
# extra_games: false hides the four tilt games and claims no pins at all.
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
# In USB HID mode, drive the host pointer while the smile GIF is open.
mouse = true
# Pixels per 20 ms at full deflection (1-40).
mouse_speed = 8

[birthdays]
# Comma-separated list of birthdays in DD-MM-YYYY format.
# Only day and month are compared — the year is stored as reference only.
# On a matching day, both the Alarm and Timer replace their normal GIF with
# happybirthday.gif and play the Happy Birthday melody instead of the usual beeps.
# Remove this section (or leave it empty) to disable the Easter egg entirely.
dates = 01-01-1970,06-08-2017

[christmas]
# Use Christmas GIFs and random Christmas tunes for alarms and timers in December.
# Birthdays still take priority. Set false to disable the seasonal feature.
enabled = true

[tennis]
high_score = 0
hard_high_score = 0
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
fall_speed_min_ms = 200
fall_speed_change_ms = 10
paddle_speed_ms = 200
paddle_speed_min_ms = 50
paddle_speed_change_ms = 5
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
words_high_score = 0
words = ["box", "cat", "dog", "cactus", "rainbow"]

[math]
# "Math. Right?" -- swipe (or tilt, or push the joystick) right if the sum is
# right, left if it is wrong. seconds = time per exercise; one mistake or one
# timeout ends the game. Easy: + and - below easy_max. Hard: + and - below
# hard_add_max, plus x and / from the times tables up to table_max (2-12).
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

[fighterjet]
high_score = 0
start_enemies = 2
enemies_per_round = 1
max_enemies = 12
player_health = 100
enemy_health = 30
enemy_fire_distance = 20
enemy_fire_interval = 4
aim_assist_percent = 200
speed_percent = 50
shield_seconds = 5
shield_heal_percent = 10
shield_damage_reduction_percent = 50
shield_cooldown_seconds = 0
turn_tilt_percent = 25
fast_turn_tilt_percent = 50
fire_tilt_percent = 20
invert_turn = false
```

| Section | Key | Default | Description |
|---|---|---|---|
| `[wifi]` | `mode` | `wifi` | `wifi` (join network, NTP on) / `ap` (own hotspot, no NTP) / `off` (airplane mode). Legacy `enabled = true/false` files are still read automatically (`true`→`wifi`, `false`→`ap`) as long as no `mode` key is present, then rewritten to `mode` on the next save. |
| `[wifi]` | `ssid` | `myhomewifi` | WiFi network name |
| `[wifi]` | `password` | `changeme` | WiFi password |
| `[clock]` | `ntp_server` | `pool.ntp.org` | NTP time server |
| `[clock]` | `tz` | `CET-1CEST,M3.5.0,M10.5.0/3` | POSIX timezone string (DST-aware) |
| `[alarm]` | `enabled` | `false` | Enable morning alarm |
| `[alarm]` | `time` | `07:00` | Alarm time (HH:MM) |
| `[alarm]` | `beep_sequences` | `5` | Alarm buzzer repeat count (0 = until touch) |
| `[timer]` | `duration` | `00:00` | Last countdown duration, saved automatically |
| `[timer]` | `beep_sequences` | `3` | Timer buzzer repeat count (0 = until touch) |
| `[animation]` | `schedule` | `true` | Enable periodic GIF animation |
| `[animation]` | `duration` | `10` | Seconds each scheduled GIF plays before fading |
| `[menu]` | `sounds` | `true` | Apps menu and game sounds on/off |
| `[joystick]` | `extra_games` | `false` | **S3 only.** Enable the KY-023 joystick and bring the four tilt games back. Off = no pins claimed. Also togglable from the USB carousel |
| `[joystick]` | `dead_zone_percent` | `18` | Deflection below this reads as centred (1–49) |
| `[joystick]` | `edge_percent` | `90` | Deflection at or past this reads as fully deflected (51–100) |
| `[joystick]` | `paddle_mode` | `direction` | Paddle games: `direction` (push to slide) or `position` (deflection sets and holds the paddle) |
| `[joystick]` | `invert_x` / `invert_y` | `false` | Flip an axis that responds backwards because the module is mounted rotated |
| `[joystick]` | `mouse` | `true` | **S3 only.** Enable joystick pointer and left-click control while the smile GIF is open in a USB HID persona |
| `[joystick]` | `mouse_speed` | `8` | **S3 only.** Pointer speed at full deflection, in pixels per 20 ms (1–40) |
| `[birthdays]` | `dates` | _(empty)_ | Comma-separated birthdays `DD-MM-YYYY`. On a matching day, alarm and timer use `happybirthday.gif` and the Happy Birthday melody. Up to 8 entries. Section may be omitted to disable the Easter egg. |
| `[math]` | `high_score` / `hard_high_score` | `0` / `0` | Math. Right? best scores for Easy and Hard, in correct answers. Written by the game once per game. |
| `[math]` | `seconds` | `30` | Time allowed for each sum (3–120). |
| `[math]` | `easy_max` / `hard_add_max` | `20` / `20` | + and − results stay below this in Easy / Hard (5–100). |
| `[math]` | `table_max` | `10` | Hard: × and ÷ use the times tables up to this (2–12). |
| `[math]` | `tilt_percent` / `invert_tilt` | `35` / `false` | C6 sideways tilt that answers, as a percentage of 1 g (15–90), and an option to swap which side means *right*. |
| `[fighterjet]` | `high_score` | `0` | Best number of rounds survived; written by the game. |
| `[fighterjet]` | `start_enemies` / `enemies_per_round` / `max_enemies` | `2` / `1` / `12` | Set the first round's enemy count, enemies added each round and the enemy cap. |
| `[fighterjet]` | `player_health` / `enemy_health` | `100` / `30` | Player health and hits required to destroy an enemy. |
| `[fighterjet]` | `enemy_fire_distance` / `enemy_fire_interval` | `20` / `4` | How close enemies must be to fire and the interval between their hits (frames at 20 FPS). |
| `[fighterjet]` | `aim_assist_percent` / `speed_percent` | `200` / `50` | Hit-window width (100 is the original game's value) and cruise speed (100 is the original speed). |
| `[fighterjet]` | `shield_seconds` / `shield_heal_percent` / `shield_damage_reduction_percent` / `shield_cooldown_seconds` | `5` / `10` / `50` / `0` | Shield duration, percent of max health restored per second, damage absorbed and wait before reuse. A zero cooldown allows immediate reuse. |
| `[fighterjet]` | `turn_tilt_percent` / `fast_turn_tilt_percent` / `fire_tilt_percent` / `invert_turn` | `25` / `50` / `20` / `false` | C6 IMU turn, fast-turn and firing thresholds (percent of 1 g), plus an option to reverse left/right turning. |

> If `config.ini` is missing the firmware boots with the hardcoded defaults shown above.

---

## Home Screen Touch Zones

The home screen has **four invisible touch zones**. Tap to open a sub-screen. **Long-press anywhere** to open the Carousel settings menu.

```
┌─────────────────────────────────────────┐
│                   │                     │
│   Smile GIF       │    Analog Clock     │
│   (upper-left)    │    (upper-right)    │
│                   │                     │
├───────────────────┼─────────────────────┤
│                   │                     │
│   Status          │    Battery          │
│   (lower-left)    │    (lower-right)    │
│                   │                     │
└─────────────────────────────────────────┘
         LONG-PRESS anywhere → Carousel menu
```

When the countdown timer is running, a small `⏹ MM:SS` label appears in the bottom-left corner. When the alarm is enabled, a 🔔 bell icon with the alarm time appears in the bottom-right corner.

---

## Carousel Settings Menu

Long-press anywhere on the clock face opens the carousel. Use the **◀ ▶** arrows on the left and right edges to cycle through the four items. The current position is shown as dots at the bottom.

```
┌─────────────────────────────────────────┐
│                                         │
│    ◀         [ ICON ]           ▶      │
│                NAME                     │
│             description                 │
│                                         │
│         tap in or hold to exit          │
│                ● ○ ○ ○                  │
└─────────────────────────────────────────┘
```

**Tap** the centre to enter the selected item. **Long-press** anywhere to exit back to the clock.

The four items are Clock (set date+time), Timer (countdown), Alarm (wake-up), and WiFi (on/off toggle).

### Clock editor — set date and time

Opens a two-row editor pre-loaded with the current RTC values:

```
┌─────────────────────────────────────────┐
│          ▲              ▲               │
│        [ HH ]  :  [ MM ]                │  montserrat_48
│          ▼              ▼               │
│  ─────────────────────────────────────  │
│         ▲      ▲        ▲               │
│        [22]  /[Mar]/ [2026]             │  montserrat_16
│         ▼      ▼        ▼               │
│           hold to save & exit           │
└─────────────────────────────────────────┘
```

Adjust all five values with ▲/▼. Day wraps correctly when the month changes (e.g. Jan 31 → Feb clips to 28 or 29). Long-press commits both date and time to the ESP32 RTC via `settimeofday()` and logs the new timestamp to `last_seen.txt`. NTP will correct the time on the next sync when WiFi is available.

### Timer — countdown

Opens the HH:MM editor with a **Ready! / Not yet** toggle. The timer always opens as "Not yet" so you must explicitly enable it before saving.

Long-press with **Ready!** selected starts the countdown immediately and returns to the clock face. The remaining time shows as `⏹ MM:SS` (or `H:MM:SS` for durations over one hour) in the bottom-left corner.

When the countdown reaches zero, any running scheduled animation is first dismissed, then `timer_animation.gif` plays fullscreen and the buzzer sounds `beep_sequences` times. The animation fades out automatically after the last beep.

To stop a running timer: open the carousel → Timer → set to **Not yet** → long-press. The label disappears from the clock face.

### Alarm — wake-up alarm

Opens the HH:MM editor with an **ON / OFF** toggle. Long-press saves to `config.ini`. When enabled, at the configured time any running scheduled animation is first dismissed, then the device raises brightness to 50%, plays `alarm_animation.gif` fullscreen, and sounds the buzzer `beep_sequences` times. The animation fades out automatically after the last beep. Touching the screen dismisses the alarm early.

### WiFi — mode selector

Tap the centre to open a dedicated sub-screen — a three-way selector, not an inline toggle:

```
┌─────────────────────────────────────────┐
│              WiFi mode                  │
│   ◀            WiFi             ▶       │
│           join your network             │
│                 ● ○ ○                   │
│           hold to save & exit           │
└─────────────────────────────────────────┘
```

Use **◀ ▶** to step through **WiFi** (green — joins the configured network, NTP syncs) → **AP** (cyan — own hotspot only, no internet/NTP) → **OFF** (red — airplane mode, radio fully down). Nothing is applied while browsing; **long-press** commits the selection to `config.ini` and applies it immediately — the old mode is always torn down first (radio, NTP client, web server) before the new one starts, so no listener or netif survives the switch. The carousel's WiFi row shows "Currently: WiFi / AP / OFF" colour-coded the same way.

---

## Web Configuration

The device serves a browser-based configuration UI on port 80 whenever the radio is up — reachable in **both WiFi and AP mode** (not in **Off**/airplane mode, since the radio is powered down entirely).

### Connecting

**WiFi mode** (joined to your home network): navigate to `http://esp32clock.local` or the IP shown in the Status screen WiFi popup.

> **Running two clocks on one network?** `esp32clock` is an mDNS hostname, and it
> has to be unique on the LAN — two devices answering to the same `.local` name
> collide, and you reach whichever one replies first. Give the second device its
> own name with `hostname = esp32clock2` under `[wifi]` in its `config.ini`
> (editable from the web UI, then reboot). The AP hotspot name never collides;
> it already carries a per-device MAC suffix.
>
> The value is a DNS label, so only letters, digits and hyphens survive: spaces,
> dots and underscores are converted, uppercase is folded, and an empty or
> unusable value falls back to `esp32clock`. The boot log prints what was
> actually registered, and says so explicitly if mDNS could not claim the name.

**AP mode** (chosen explicitly, or entered automatically as a credential-rescue when the WiFi password keeps getting rejected — see [Resilient WiFi connect](#resilient-wifi-connect) below): the device creates its own hotspot, named `ESP32-Clock-XXXXXX` where `XXXXXX` is a 6-hex-digit suffix derived from the device's own MAC address, so multiple units stay distinguishable. Long-press anywhere → Carousel → WiFi to open the detail popup, which shows:

```
┌───────────────────────────────────┐
│  📶  ESP32-Clock-8AF8A5           │
│  IP  192.168.4.1                  │
│  🔑  Web PIN: 483921              │
│  http://192.168.4.1               │
│                      tap to close │
└───────────────────────────────────┘
```

The hotspot is **open — no WPA2 passphrase**. Joining it needs nothing more than picking it from a WiFi list; the boot-generated PIN is not a WiFi key, it only unlocks the web UI's mutating actions (`POST /config`, `/settime`, `/reboot`). A new PIN is generated on every power cycle — reading it requires physical access to the device screen, so no fixed credential is ever embedded in the firmware.

In **Off** mode, or while a WiFi-mode connection attempt is between retries (radio intentionally powered down — see below), the detail popup shows what the radio is doing instead of a PIN/URL (e.g. "Radio down — clock runs offline" or "Radio off — retry in 47s"), since there is no web UI to reach.

### Resilient WiFi connect

Joining a network no longer uses a blocking scan-and-connect loop. `WiFi.begin()` is fired once (returns in milliseconds) and a WiFi event handler records *why* a disconnect happened, so the retry logic can tell two very different failures apart:

| Failure | Behaviour |
|---|---|
| **Wrong password** (AP actively rejects the credentials) | After 2 rejected attempts, the device stops trying that network and automatically brings up the **AP hotspot** instead, so `config.ini` can be fixed from a phone without a cable. |
| **Network unreachable** (SSID out of range, router off/rebooting) | Association simply times out (15 s). The radio is then powered fully down and the next attempt is scheduled with exponential backoff: 30 s → 60 s → 2 min → 4 min → 8 min, capped at 10 min. A router reboot is usually caught by the first 30 s retry; a device left permanently out of range costs one 15 s radio-on attempt every 10 minutes instead of scanning forever. |

Radio is powered off completely between retries (not just idle) to save battery — an associated-but-idle radio still draws roughly 20 mA, a scanning one far more.

### Web UI

The dark-themed page has several panels:

| Panel | Action |
|---|---|
| **PIN field** | Enter the 6-digit PIN shown on the device. All save/apply/reboot actions require a valid PIN. |
| **config.ini editor** | Textarea pre-filled with the current config. The WiFi password is masked as `••••••••` — leave it unchanged to keep the current password, or type a new value to update it. Tap **Save & Reload** to write the file and apply settings that don't need a reboot (alarm, timer, animation, timezone). WiFi/NTP changes take effect after a reboot. |
| **Bingo Cards** | Opens `/bingo` in a new tab — a printable sheet of tickets for the on-device [Bingo!](#bingo) caller. No PIN needed (read-only, nothing is saved to SD). |
| **Set date & time** | A `datetime-local` picker pre-filled with the current device time. Tap **Apply Time** to set the RTC immediately via `settimeofday()` — no reboot needed. |
| **Reboot** | Reboots the device remotely after PIN confirmation. |
| **Manage Files** | Opens `/files` — browse, download, delete and upload anything on the active storage. See [File manager](#file-manager). |
| **Download Log** | Downloads `/last_seen.txt` — no PIN needed (read-only). |

### File manager

`/files` lists **everything on whichever backend mounted at boot**, so it manages
an SD card and internal flash identically. The listing is flat and recursive —
full paths rather than browsable folders, since the tree is only `config.ini`
plus one GIF directory.

| Element | Behaviour |
|---|---|
| Storage meter | Active backend, file count, used and free KB, plus a usage bar |
| ⬇ per file | Downloads it. **PIN required** |
| ✖ per file | Deletes it, after a browser confirm. **PIN required** |
| Upload | Pick an existing folder and a file. Overwrites same-name files. **PIN required** |

**Free space is guarded three times:** the browser refuses a file bigger than
the reported free space; the server rejects the request up front if
`Content-Length` exceeds free space minus a 16 KB margin; and a running check
aborts mid-stream, closing and **deleting the partial file**. The third layer
exists because `Content-Length` describes the whole multipart body, so it is an
upper bound on the file rather than its size.

Three deliberate restrictions:

- **The listing reaches the root plus two folder levels.** That covers
  `/config.ini` and `/cruzr_emotions/*.gif` with a level to spare. The limit is a
  file-handle budget, not an arbitrary number: the walk holds one directory
  handle open per level, plus one for the file being read and one more if a GIF
  is playing on the device, against the SD library's five. Raising that limit
  would cost about 4 KB of heap per extra slot — each carries its own sector
  cache — which the C6 cannot spare. Anything nested deeper is reported in the
  page rather than silently omitted.
- **Folders are never created**, and directories cannot be deleted. Upload
  targets are chosen from a dropdown of folders that already exist, because
  FFat does not create parent directories on write.
- **Deleting and uploading are refused while a screen is open on the device**
  (HTTP 409). The GIF decoder may still hold that file open, and unlinking it
  underneath FAT risks corrupting the filesystem. Tap back to the clock first.

Nothing is protected by name — with the PIN you can delete `config.ini`. That is
recoverable: `bootstrap_config()` writes a fresh default on the next boot, though
on a cardless board you would have to re-enter WiFi credentials over the AP.

> **Uploading to internal flash stalls the CPU.** Writing FFat means writing the
> same SPI flash the firmware executes from, which briefly disables the
> instruction cache. Expect the display to stutter during an S3 upload. Uploads
> to an SD card are unaffected.

### Printable Bingo Tickets

`GET /bingo` serves a self-contained, printable ticket sheet to pair with the on-device [Bingo!](#bingo) caller — no PIN required, and nothing is written to the SD card. Layout and ticket generation run entirely client-side in the browser; the ESP32 just streams one static page out of flash.

- Tickets are **UK/housie style**, matching the 1–90 caller: 3 rows × 9 columns, 15 numbers per ticket, exactly 5 per row, each column restricted to its own decade (column 1 = 1–9 … column 9 = 80–90).
- A fresh random set is generated every time the page loads. A **New cards** button re-rolls without touching the device at all.
- Choose 4, 6, or 8 tickets per page, then use your browser's Print (Share → Print on mobile).
- The page is light-themed on screen so what you see is what you print, and each ticket avoids being split across a page break.

The exact same generator (same ticket algorithm, ported to `docs/bingo.js`) is also mirrored on the [GitHub Pages site](https://andreimagic.github.io/ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock/bingo.html), so anyone can print a set without owning the hardware — themed to match the rest of the docs site, tickets always rendered paper-white for a faithful print preview. The two copies are independent; mirror any change to the ticket-generation rules in both `BINGO_PAGE` (the `.ino`) and `docs/bingo.js`.

### Security model

- The AP hotspot is **deliberately open** (no WPA2 passphrase) — joining it is meant to be frictionless, since it exists purely to reach the web UI, not to protect a network
- The PIN's job is narrower and different: it authorises the web UI's *mutating* actions only, not joining the hotspot
- The PIN is not persisted — it is regenerated at every boot and never written to storage
- **The PIN is not a secret in transit.** The web UI is plain HTTP, so it travels in cleartext; it is also printed to serial at boot (`[AP] PIN generated:`) and shown on the device's status screen by design. It gates casual tampering by someone within WiFi range, and nothing stronger
- Downloads and uploads carry the PIN in the **query string**, so it also lands in browser history. This is forced rather than chosen: a download is a plain link, and for uploads the multipart body is not parsed into `arg()` until after the whole file has streamed — a form-field PIN could only be checked once the file was already written to flash
- The WiFi password is never transmitted to the browser (masked on GET, re-injected server-side on POST if unchanged). **Downloading `config.ini` from the file manager bypasses that masking**, which is exactly why downloads require the PIN
- All mutating routes (`POST /config`, `POST /settime`, `POST /reboot`, `POST /files/delete`, `POST /files/upload`) and `GET /files/get` return HTTP 403 if the PIN is wrong or absent
- Every web-supplied path is validated before touching the filesystem — anything containing `..`, a backslash, `//`, a quote or a control character is rejected, and paths must be rooted at `/`. This is the file manager's only security boundary, so it deliberately errs strict
- A fresh PIN on every boot means stealing a previous PIN is useless
- Anyone on the open hotspot can still read the config page unauthenticated (as before, over the LAN, and only reachable by being physically close enough to see the AP), but cannot change anything without the PIN shown on the device screen

---

## Sub-screens

### Analog Clock (upper-right tap)
Top-right corner shows an Analog clock, view stays opened and refreshes every minute to display the correct time. Clicking on it will return  to the regular Time view. A filled sector centered on the clock center that starts at the top of the hour (12 o’clock) and sweeps clockwise to the current minute position, visually like a pie chart showing elapsed minutes in the current hour.

**Long-press** on the open analog clock (S3 only) opens the [USB carousel](#usb-mode--mouse-jiggler-s3-only), which holds **USB Mode** and **[macroPad](#macropad--ascii-art-over-usb-s3-only)**.

### USB Mode — Mouse Jiggler (S3 only)
Reached by a long-press on the open analog clock (above). Not present on the C6 build at all — the C6 has no USB-OTG peripheral, only USB-Serial-JTAG, which cannot present USB HID, so `BOARD_HAS_USB_HID` compiles the whole feature out rather than merely hiding it.

A three-item carousel, styled like the [Carousel Settings Menu](#carousel-settings-menu) — left/right to page between **USB Mode**, **macroPad** and **Extra Games**, tap to enter, hold to exit. USB Mode opens a 3-way picker (left/right to cycle, hold to save & exit — same interaction as the WiFi mode editor):

| Mode | Host sees | Serial debug output |
|---|---|---|
| **HID** | mouse **and keyboard**, no serial port | none |
| **HID + Serial** *(default)* | mouse **and keyboard**, plus a serial port | yes |
| **Serial** | serial port only, no mouse or keyboard | yes |

Both HID interfaces register on one shared descriptor, so the host still enumerates a single composite device on a single port. The keyboard is what [macroPad](#macropad--ascii-art-over-usb-s3-only) types with; it is idle unless a script is running.

Changing the mode reboots the device — USB can't swap what it's presenting to the host without a full re-enumeration, so a change is saved and applied on the next boot rather than live. Persisted as `[usb] mode` in `config.ini` (`hid` / `hid_serial` / `serial`).

**Mouse jiggler.** In any HID-enabled mode, opening the smile GIF (top-left tap, see [below](#gif-animations-upper-taps)) arms a timer that, after a 5-second delay, starts sending small randomised relative mouse movements — enough to keep a PC from going idle/locking, without visibly disrupting anything. Each nudge is sent out and then replayed backwards along the same step magnitudes, so the raw movement sums to zero and host pointer acceleration cancels between the two legs. (With the pointer already against a screen edge the outbound leg is clamped by the host and the return leg is not, so a cursor parked in a corner can still shift.) It stops the moment the GIF overlay closes: tapping back to the clock, or long-pressing into the [math gateway](#math-challenge)/apps carousel.

**Extra Games.** The carousel's third item, and the only one that is not about USB — it lives here because this is where the board's hardware settings are. It is a plain in-place toggle, like the Sounds item in the apps carousel: tap it and it flips, green for on and red for off, with no sub-screen to enter. On it claims GPIO 8/9/10 for a [KY-023 joystick](#ky-023-joystick-s3-only) and puts Tennis Letters, Letters Rain and Snake Letters back in the apps carousel; off releases the pins and hides them again. Both directions take effect immediately — no reboot, unlike a USB mode change. Persisted as `[joystick] extra_games` in `config.ini`, and the item does not exist on the C6 build at all (it has an IMU, so it needs no joystick).

**Recovery hatch.** If you pick `HID` and want Serial back for reflashing, hold the **BOOT** button through power-up — the device boots Serial-only for that boot only, without touching the saved mode. (Assumes BOOT is wired to GPIO0, standard for ESP32-S3 dev boards; the C6 variant of this board wires BOOT to GPIO9 instead, so this hasn't been taken for granted — see `board_config.h`.)

### macroPad — ASCII art over USB (S3 only)
The second item on the USB carousel. The clock introduces itself to the computer as a USB keyboard and *types* — one keystroke at a time, at human speed — a text file stored on the device into whatever window has focus.

The point is that you can watch it happen. Open a text editor, tap a picture on the clock, and something the size of a matchbox starts drawing a penguin into your window by pressing keys. It is the same trick every USB keyboard performs, taken apart and made visible, and it is a good first answer to *"how does the computer know what I typed?"* — no toolchain, no IDE, nothing to install. Write a new `.art` file, drop it in `/scripts`, and it shows up in the menu.

Three samples ship in `sd_card_root/scripts/`: **`ASCII_house.art`**, **`ASCII_hut.art`** and **`ASCII_penguin.art`**. Copy the folder to the card, or upload the files through the [file manager](#file-manager) on a cardless board.

**Where scripts live.** `/scripts` on whichever backend is active (SD card, or internal flash on a cardless board). The directory is created automatically at boot, so the [file manager](#file-manager) always has somewhere to upload to.

> **Scripts do not migrate from card to internal flash.** Boot provisioning mirrors GIFs and `config.ini` only, so pulling the card out takes the art with it. To put art on flash: **remove the card**, boot from flash, then upload the files at `/files`. Uploading while a card is inserted writes to the *card*, since the file manager follows whichever backend is live — so with the card still in, you would be filling the storage you are about to remove. There is **no extension filter** — every file in the directory is listed, so `.txt`, `.art` and extensionless files all work. Subdirectories are ignored; the listing is one level deep and caps at 24 entries, showing `4/24+` when more are present.

**Running one.** Tap a script to arm a 3-second countdown, then click into the target window on the host — the device cannot know what has focus, which is the whole reason for the delay. Tapping anywhere during the countdown cancels it. Once typing starts, a progress bar and a `N written · M left` readout track position in the file, and **tapping the screen stops it part-way**.

**Line endings and indentation.** Only the trailing `\r`/`\n` is stripped from each line; leading whitespace is preserved exactly. That matters for ASCII art, where the indentation *is* the picture.

**Choose the target window carefully.** Editors that auto-indent or reformat as you type — VS Code and most IDEs — will mangle careful ASCII spacing on their own, no matter what the device sends. Use a plain text target for anything where the alignment matters: Notepad, `nano`, a browser textarea, or **vim** (verified — in insert mode it does not reflow what arrives; `:set paste` disables `autoindent` outright if your config needs it).

**No keyboard in Serial mode.** A board booted in the `Serial` persona has no keyboard interface at all, so macroPad says so rather than counting down to nothing. Switch to `HID` or `HID + Serial` and reboot.

### Status (lower-left tap)
Title shows today's date (e.g. `Mon 23 Mar 2026`) when the RTC holds a valid time, falling back to `Status` on a fresh unconfigured boot.

**Brightness is adjusted from this screen in 10% steps, two ways:**

- **Swipe left or right** across the screen — decrease / increase. Works on every board.
- **Tilt the device left or right** — same steps, same clamping. Requires an IMU, so C6 only.

The row itself tells you which are available: `(tilt or swipe)` where an IMU
answered at boot, `(swipe to adjust)` where it did not. A swipe is one 10% step —
swipe again for the next. Swiping does **not** close the screen; a tap does.

The WiFi row reflects the live radio state: connected SSID (green), `Connecting...` (amber), `Off (airplane)` (grey) in Off mode, `Retry in Ns` (counting down) while backed off between STA attempts, or `Failed (check password)` after repeated credential rejections. The NTP row is context-aware too — `NTP: synced` / `NTP: not synced` in WiFi mode, `NTP: n/a (AP mode)` in AP mode, and `NTP: off` in Off mode, so an unsynced clock never looks like a fault when the mode itself rules NTP out.

### Battery (lower-right tap)
Shows live battery percentage (using a LiPo discharge curve), voltage to two decimal places, and raw ADC value — all updated every second.

**Long-press** on the battery screen opens a deep-sleep confirmation popup with a 5-second countdown and a **Cancel** button. If not cancelled, the device enters deep sleep.

Battery level is also reflected in the clock face text colour:

| Level | Clock colour |
|---|---|
| > 25% | White |
| 11–25% | Orange |
| ≤ 10% | Red + auto-poweroff countdown (60 s) |

### GIF animations (upper taps)
Opens the corresponding GIF fullscreen. Tap anywhere to return to the clock.

---

## Emotion Tilt — Interactive GIF Mode

Tapping the **upper-left** zone opens the smile GIF as usual. While this GIF is playing, if the IMU is available, tilting the device changes the emotion in real-time without touching the screen:

| Device orientation | GIF shown |
|---|---|
| Upright (flat / normal) | `cruzr_smile.gif` |
| Tilt backwards (top away from you) | `cruzr_sleep.gif` |
| Tilt forward (top toward you) | `cruzr_sad.gif` |
| Tilt left or right | `cruzr_joy.gif` |

The swap happens in-place — the GIF changes without closing the overlay or any visible flicker. The tilt is polled every 400 ms. A threshold of 0.4 g on the X axis (forward/backward) and Y axis (left/right) must be exceeded for the emotion to change, so small accidental movements are ignored.

> **C6 only.** With no IMU the overlay still opens on upper-left tap and plays
> `cruzr_smile.gif`, but it never cycles, so `cruzr_sleep`, `cruzr_sad` and
> `cruzr_joy` are unreachable on the S3. Tap-to-cycle is on the [Roadmap](#roadmap).

Tapping the screen dismisses the animation and returns to the clock, as usual.

**Long-press the smile GIF** to enter the Apps Menu (math gate first).

---

## Apps Menu

### Entry flow

```
Upper-left tap → Smile GIF plays (emotion tilt active)
Long-press GIF → Math challenge gate
  ✓ Correct    → Success melody → Apps carousel
  ✗ Wrong      → Failure tune → Big white "X" (3 s) → Clock
```

### Math challenge

A random arithmetic problem (+ − × ÷, result always < 100) is shown in large font. Four shuffled answer buttons appear below. The correct button plays a 12-note success melody; a wrong tap plays a low two-note failure tune and returns to the clock after 3 seconds.

### Apps carousel

Eleven games plus a sounds toggle when a steering device is available, navigated
with **◀ ▶**. **Tap** to enter, **long-press** to go back.

> **On a board with no steering device, four of the eleven are hidden.** Tennis
> Letters, Letters Rain, Snake Letters and Fighter Jet require tilt or a
> joystick, so the carousel skips them in both directions, leaving seven reachable
> entries. A persisted carousel position pointing at a hidden app is normalised
> when the carousel is built, so it can never strand you on an unreachable entry.
>
> **ToneQuest is the exception** — it swaps input method rather than hiding,
> taking four-way swipes where there is no accelerometer to tilt. See its
> section below. **Math. Right?** is never hidden either: left/right swipes
> answer on every board, and tilt or the joystick are extras.
>
> **A [KY-023 joystick](#ky-023-joystick-s3-only) puts all four back.** On the
> S3, enabling *Extra Games* makes the joystick count as a steering device
> everywhere the IMU used to: the four hidden games reappear, and ToneQuest
> takes the joystick's bubble-level path rather than swipes.
> Pushing the stick left or right pages the carousel, and its button enters
> the highlighted item, exactly as tapping the middle does.
>
> The position dots below the title are drawn one per *reachable* entry and the
> row is re-centred on its own width, so on an S3 without a joystick you get seven
> dots rather than twelve with five that can never light up.

```
┌─────────────────────────────────────────┐
│                                         │
│    ◀     Rock Paper Scissors    ▶      │
│        An interactive ASCII Game        │
│                                         │
│      tap to play  .  hold to exit       │
│              ● ○ ○ ○ ○                  │
└─────────────────────────────────────────┘
```

#### Rock Paper Scissors

Tap to start. The device plays an animated countdown in ASCII art:

```
Ready? → UP "3" → DOWN "3" ♪ → UP "2" → DOWN "2" ♪ → UP "1" → DOWN "1" ♪ → GO! ♪♪
```

Each step is exactly 250 ms. At GO! the CPU's hand is revealed — play against it with your own hand. Tap, **shake**, or **hard-tilt** the device to play again, long-press to exit.

> **ASCII art is left-aligned inside its label.** LVGL's `LV_TEXT_ALIGN_CENTER` centres every line on its own, so art whose lines differ in width shears by half-columns. The art labels use `LV_TEXT_ALIGN_LEFT` and are sized to their content; centring the label object still centres the whole picture on screen. Keep this in mind when adding new ASCII art.

#### Rolling Dice

Tap to start. Three animated rolling frames play at 250 ms each (one beep per frame), then the final face (1–6) is revealed with a high tone. Tap, **shake**, or **hard-tilt** to re-roll.

#### Gyro shake/tilt trigger (RPS & Dice)

While a game is active, the IMU is polled every 150 ms. Two gestures restart the game:

| Gesture | Axis | Threshold |
|---|---|---|
| **Shake** (any direction) | ΔaccelZ between consecutive samples | > 1.8 g |
| **Hard side tilt** | accelY absolute | > 1.0 g |

Both trigger the same `app_screen_start()` as tapping the screen. The watcher starts automatically when RPS or Dice begins and stops when leaving the game.

#### Flip a Coin

Tap anywhere to flip. Instant result with ASCII coin art (heads / tails) and a high-tone beep. Tap to flip again.

#### Metronome

A full-screen BPM metronome driven by **hardware ESP32 timer** for sample-accurate timing — not affected by WiFi polling or LVGL task load.

```
┌─────────────────────────────────────────┐
│  ──────────●──────────  120  BPM        │  ← slider + value
│  [ -1 ]   [ +1 ]   [    START    ]      │  ← buttons
│     ●  ○  ○  ○                          │  ← beat dots
│    [ 2/4 ]  [ 3/4 ]  [ 4/4 ]            │  ← time signature
└─────────────────────────────────────────┘
```

| Control | Action |
|---|---|
| **Slider** | Drag to set BPM (60–240). Live update — changes tempo while running. |
| **−1 / +1 buttons** | Fine-tune BPM one step at a time |
| **START / STOP** | Toggle the metronome on/off |
| **2/4, 3/4, 4/4 tabs** | Change time signature; rebuilds the beat-dot row immediately |
| **Beat dots** | Light up in sync with each beat: 🔴 red for the downbeat (beat 1), 🟢 green for weak beats |

**Tones:** downbeat accent at 1800 Hz, weak beats at 900 Hz, each 25 ms long. The metronome always sounds regardless of the `[menu] sounds` toggle — it is a musical tool, not a game effect.

**Implementation:** `metro_hw_beat_cb()` runs in the ESP32 hardware timer task — it writes directly to `ledcChangeFrequency()` and sets a volatile flag. An LVGL 20 ms poll timer (`metro_dot_poll_cb`) reads the flag and updates the dot colours, keeping all UI work on the LVGL thread.

#### Tennis Letters

A Breakout-style ASCII game where the ball is a cycling letter (a→z). Entering
the game opens a mode carousel; use the arrows, swipe or joystick to choose a
mode, tap (or press the joystick button) to start, and long-press to return to
the Apps carousel.

- **Easy:** The ball follows the same diagonal after every paddle catch, no
  matter where it lands.
- **Hard:** The landing point sets the ball's sideways heading: catches toward
  the paddle's edges send it farther sideways, while a centre catch keeps the
  current direction. Paddle movement at impact adds spin, either accelerating
  or reversing the sideways heading. The ball never travels straight up.
- **Controls:** Tilt left/right to move the paddle. On an S3 with a [KY-023
  joystick](#ky-023-joystick-s3-only), steer with the stick; `[joystick]
  paddle_mode` selects direction or position control. Tap during play to pause,
  tap the pause popup to resume, and tap the game-over popup to play again.
- **Scoring:** Each catch scores one and advances the letter. Completing each
  alphabet (26 catches) plays the success tune. Easy and Hard keep independent
  high scores, shown in-game; the Apps carousel shows the better of the two.
- **Configuration:** `[tennis] high_score` stores the Easy record and
  `[tennis] hard_high_score` stores the Hard record. Older config files do not
  need manual changes; the new Hard record starts at zero and is written on
  the next config save. Paddle size and ball/paddle speed settings remain
  shared between modes.

#### Letters Rain

An ASCII falling-letters game. The target enters first and decoys start on staggered rows; another decoy drops every three fall ticks. Modifiers (`+` / `-` / `*`) follow 3–5 rows behind the letter wave.

- Use the device's **Y-axis tilt** to move the paddle (`___`) and catch the ball. On an S3 with a [joystick](#ky-023-joystick-s3-only), push it left/right instead — `[joystick] paddle_mode` picks between pushing and position-holding.
- Catch the **target letter** (shown capitalised in the status bar, A→Z) to score and spawn the next letter wave. Decoys already falling stay on screen, and the rain continues.
- Catching a **wrong letter** shrinks the paddle by 1.
- Catching `+` enlarges the paddle (max 10); `-` shrinks it (min 3).
- Catching `*` (rare — approx every 20 waves) instantly restores the paddle to its configured default size.
- If the **target letter falls** through without being caught, the game ends.

Each successive target spawns within 5–15 columns of the previous one, keeping the action in a natural zone. Speed increases with every correct catch.

Entering the game first shows a **mode carousel**, the same one Snake Letters uses — page it with the arrows, a swipe or the joystick, tap (or press the joystick button) to play, and long-press (or push the joystick up) to go back:

- **Alphabet** — *Catch the Alphabet!* The target runs A→Z, shown capitalised in the status bar. Catch all 26 to win; the status bar shows `OK!`. Your letter count is saved as `last_score`.
- **Words** — *Catch the words!* The status bar shows a whole word, and you catch its letters **in order**: caught letters turn white, the one you need next is cyan, the rest stay grey. Finishing a word plays the success tune — every word, not just record runs — scores one, and brings in the next word. The list loops forever, so a game only ends when a target gets past you. The popup shows the words you completed and your previous best; beating it saves a new `words_high_score`.

Decoys, modifiers, speed and the paddle behave identically in both modes.

| Key (`[letter_rain]`) | Default | Meaning |
|---|---|---|
| `last_score` | `0` | Letters caught in the last Alphabet game. Written by the game. |
| `words_high_score` | `0` | Words best, in words completed. Written by the game. |
| `words` | `["box", "cat", "dog", "cactus", "rainbow"]` | Words mode list, played in order and looped. Lowercase a-z only (anything else is stripped); up to 24 words of up to 15 letters, which all fit the status bar. A bare `box, cat, dog` list works too. Separate from `[snake] words`. |

#### Snake Letters
Classic snake ASCII game. Steer using tilt — or a [joystick](#ky-023-joystick-s3-only) on an S3, in all four directions. Avoid "distraction" letters that end the game instantly. Look out for modifiers: `-` shrinks the snake, and `/` halves its length.

Entering the game first shows a **mode carousel** — page it with the arrows, a swipe or the joystick, tap (or press the joystick button) to play, and long-press (or push the joystick up) to go back:

- **Alphabet** — *Catch the Alphabet!* Eat a-z in order, looping forever. Distraction letters join in once your score reaches `next_level_score`.
- **Words** — *Fix the words!* The status bar shows a word with one letter blanked (`d_g`); eat the letter that fills it. The blank moves at random each time a word comes round, the list loops forever, and distractions are on from the very first word. Your score is the number of words fixed.

Each mode keeps its own best score, both persisted to `config.ini`. The winning tune plays the first time a run beats its mode's best (and, in Alphabet, every time you finish a-z).

| Key (`[snake]`) | Default | Meaning |
|---|---|---|
| `high_score` | `0` | Alphabet best. Written by the game. |
| `words_high_score` | `0` | Words best, in words fixed. Written by the game. |
| `words` | `["box", "cat", "dog", "cactus", "rainbow"]` | Words mode list, played in order and looped. Lowercase a-z only (anything else is stripped); up to 24 words of up to 15 letters. A bare `box, cat, dog` list works too. |
| `distractions` | `3` | Letters on screen that end the game when touched (0–10). Shared by both modes. |
| `next_level_score` | `10` | Alphabet only: score at which distractions appear. |

#### Bingo!

An on-device number caller for playing classic 1–90 bingo with printed tickets (see [Printable Bingo Tickets](#printable-bingo-tickets) below).

- A large circle in the centre of the screen shows the current ball; a status bar below shows `Previous: X` (left) and `Numbers left: Y` (right).
- **Tap** anywhere, or **tilt left/right**, to draw the next ball.
- Each draw plays a short cycle-and-reveal animation — three amber "peek" frames from the remaining pool followed by the real number in white — with a `Bip-Bip-Bip-Bop` buzzer pattern (silent if `[menu] sounds = false`).
- **Long-press inside the circle** opens a history popup listing every number called so far, in call order. Tap the popup to return to the game; long-press it to exit to the carousel.
- Numbers are drawn from a fresh Fisher-Yates shuffle of 1–90 at the start of each game, so there are never any repeats. Calling all 90 numbers ("full house") plays a success tune.
- **Long-press anywhere outside the circle** exits to the carousel.

#### ToneQuest

A Simon-says tone-memory game, ported from the [Arduino original](https://github.com/andreimagic/ToneQuest_Game) where a joystick picked the directions and four LEDs echoed them. Here the joystick is the IMU and the LEDs are four "sunset" domes rising from the screen edges — but the direction→tone table is the original one, note for note.

```
┌──────────── ▄▄▄▄▄ ─────────────┐   ← UP dome (amber)
│ ▌                            ▐ │
│ ▌LEFT          ○      RIGHT  ▐ │   ← target ring + ball
│ ▌(green)              (blue) ▐ │
├──────────── ▀▀▀▀▀ ─────────────┤   ← DOWN dome (rose)
│ Level: 3                Best: 7│   ← status bar
└────────────────────────────────┘
```

- **Level the device to begin.** The ball is a bubble level: tilt moves it, and the sub-note reads `level the device` until you hold it inside the centre ring for 700 ms. Every new game starts here. *(Swipe build: the sub-note reads `tap to begin . then swipe` and a tap opens the round — there is nothing to level.)*
- **Watch.** The sequence plays back — each step lights its edge as a semicircle that fades out like a sunset, and sounds that edge's tone. Level 1 is four moves.
- **Repeat it.** Roll the ball into each wall in the order just shown. The ball has to come back near the centre between moves (the original joystick's spring return), which is also what stops one long sweep from registering two edges. *(Swipe build: swipe up / down / left / right instead. LVGL delivers at most one gesture per press, so a swipe is inherently one move and no spring return is needed.)*
- **Advance.** A clean sequence plays the success melody, adds one move and starts the next level. The pattern is drawn once per game and only ever revealed a prefix at a time, so level N is always level N−1 plus one new move.
- **Or don't.** A wrong wall plays the failure tune and opens a popup with the level reached and the best ever. Tap it to play again — back to levelling the device — or long-press to exit.
- **The game never ends.** There is no win state; the score *is* the level you reach. Best is persisted to `config.ini` under `[tonequest] high_score` and shown on the carousel card once it is above zero.

| Direction | Tone | Dome |
|---|---|---|
| **UP** | D4 (294 Hz) | Amber |
| **DOWN** | C4 (262 Hz) | Rose |
| **LEFT** | E4 (330 Hz) | Green |
| **RIGHT** | F4 (349 Hz) | Blue |

**Tuning** — `[tonequest]` in `config.ini`:

| Key | Default | Meaning |
|---|---|---|
| `high_score` | `0` | Highest level completed. Written by the game. |
| `start_moves` | `4` | Sequence length at level 1 (1–16). |
| `flash_ms` | `420` | How long each edge stays lit, and its tone sounds, during playback (80–2000). |
| `gap_ms` | `220` | Silence between playback steps (20–2000). |
| `tilt_percent` | `55` | Percent of 1 g of tilt that pins the ball against a wall (30–100). Lower is twitchier and needs less wrist; higher demands a firmer tilt. Ignored in the swipe build. |

#### ToneQuest without an IMU — the swipe build

ToneQuest is the only carousel app that changes input method instead of disappearing where no accelerometer answers. Everything else about the game is identical: same pattern, same levels, same tones, same scoring. Only the way you answer changes.

| | Tilt build (C6) | Swipe build (S3, or a C6 whose IMU went missing) | Joystick (S3, Extra Games on) |
|---|---|---|---|
| **Start gate** | Hold the ball in the ring for 700 ms | Tap anywhere | Hold the stick centred for 700 ms — the sub-note reads `centre the joystick` |
| **Answering** | Roll the ball into a wall | Swipe up / down / left / right | Roll the ball into a wall |
| **Between moves** | Ball must return near centre | Nothing — one gesture per press is already one move | Ball must return near centre |
| **The ball** | Follows tilt continuously | Flies to the wall it was sent to and comes back, on both playback and input | Follows the stick continuously |
| **`tilt_percent`** | Sets how much wrist a wall costs | Ignored | Ignored — `[joystick] edge_percent` does the same job for the stick |

The joystick column is the tilt column with the deflection substituted for the tilt angle: the same span, the same smoothing, the same edge tolerance and the same levelling gate, so the game plays the way it does on a C6 rather than the way it does on a bare S3.

Three LVGL behaviours are handled explicitly in `tq_gesture_cb` / `tq_longpress_cb`, and all three bite silently if you skip them:

1. **`LV_OBJ_FLAG_GESTURE_BUBBLE` must be cleared on the tap zone.** `indev_gesture()` walks *up* from the pressed object for as long as that flag is set, and LVGL sets it on everything created with a parent — so left alone the walk sails past `apps_cont` and delivers to the screen, and the callback never runs.
2. **`LONG_PRESSED` still fires on a slow swipe.** `pr_timestamp` is stamped on press and cleared only on release or press-lost; movement never resets it. A swipe taking longer than `long_press_time` (400 ms) would otherwise quit the game mid-move. `gesture_dir` is the tell — cleared on every new press, set the moment a gesture is recognised — so the long-press handler bails when it is set.
3. **`CLICKED` still fires after a gesture.** Only matters for the tap gate, which is guarded on both the phase and `gesture_dir`.

The gesture threshold is LVGL's default `LV_INDEV_DEF_GESTURE_LIMIT` of 50 px. On a 320×172 panel that is generous horizontally and about 9 mm of travel vertically; `lv_indev_set_gesture_min_distance()` can lower it if vertical swipes feel cramped.

> Scores are not comparable between the two builds — swiping is quicker than tilting, with no return leg. Nothing breaks, since the high score is per-device in `config.ini`, but `Best: 12` means different things on a C6 and an S3.

**Implementation note:** the domes are full circles inside wrapper objects sized to exactly the half that should be visible — LVGL clips children to their parent, so the other half simply never draws. The gradient runs the whole circle, which puts the wall on the 50 % white/hue mix and the crown on the pure hue: white-hot at the horizon, saturated at the top, like a setting sun.

#### Fighter Jet

Fighter Jet is an aerial-combat game: turn to line up enemies, fire while they are in front of you, and survive rounds that add enemies over time. The best score, stored as `[fighterjet] high_score`, is the number of rounds survived.

On the **C6**, the game uses the IMU. Each start and resume begins with a short calibration: hold the device steady, tilt it forward when prompted to set the fire direction, then level it again. Tilt left/right to turn; a stronger tilt turns faster. Tilt forward to fire and backward to brake. The calibration measures the way you naturally hold the board, so the game's forward direction does not depend on a fixed resting angle.

On the **S3**, enable the optional [KY-023 joystick](#ky-023-joystick-s3-only) to make the game available. Push left/right to turn, farther to turn faster, forward to fire and back to brake. Click the stick to raise the shield. The game is hidden from the carousel if neither an IMU nor the enabled joystick is available.

On either board, tap the **centre half** of the playfield to pause or resume; long-press the centre to exit. Tap or hold either **outer quarter** to activate the Healing Force Shield. It surrounds the jet for five seconds by default, restores 10% of maximum health per second, and absorbs half of incoming damage. While active, the jet cannot fire and moves at one-quarter speed, but can still turn. The shield freezes while paused and may be raised again as soon as it ends by default. Tap a game-over popup to restart; long-press to exit.

The `[fighterjet]` section is created automatically when missing. Adjust its difficulty and controls without recompiling:

| Key | Default | Meaning |
|---|---:|---|
| `high_score` | `0` | Best rounds survived; maintained by the game. |
| `start_enemies` | `2` | Enemies in the first round. |
| `enemies_per_round` | `1` | Additional enemies per round. |
| `max_enemies` | `12` | Maximum enemies in a round. |
| `player_health` | `100` | Player's starting and maximum health. |
| `enemy_health` | `30` | Hits needed to destroy an enemy. |
| `enemy_fire_distance` | `20` | Distance inside which an enemy can fire. |
| `enemy_fire_interval` | `4` | Enemy hit interval in frames (20 frames = 1 second). |
| `aim_assist_percent` | `200` | Width of the hit window; `100` is the original value. |
| `speed_percent` | `50` | Cruise speed; `100` is the original speed. |
| `shield_seconds` | `5` | Shield duration. |
| `shield_heal_percent` | `10` | Maximum health restored per second while shielded. |
| `shield_damage_reduction_percent` | `50` | Percentage of incoming damage absorbed by the shield. |
| `shield_cooldown_seconds` | `0` | Delay before reuse; `0` allows immediate reuse. |
| `turn_tilt_percent` | `25` | C6 tilt threshold for a slow turn, as a percentage of 1 g. |
| `fast_turn_tilt_percent` | `50` | C6 tilt threshold for a fast turn, as a percentage of 1 g. |
| `fire_tilt_percent` | `20` | C6 forward-tilt threshold for firing, as a percentage of 1 g. |
| `invert_turn` | `false` | Set `true` if left/right turns feel reversed on the C6. |

#### Math. Right?

A sum appears with an answer that is sometimes right and sometimes wrong. Say which before the countdown runs out:

```
Score: 4            21s            Best: 9      ← status bar
▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬▬                       ← time left, shrinking

                 9 + 5 = 13

< X             swipe or tilt              ✓ >
```

Entering the game opens the shared mode carousel:

| Mode | Sums | Best score |
|---|---|---|
| **Easy** | + and −, results below `easy_max` (default 20) | `[math] high_score` |
| **Hard** | + and − below `hard_add_max`, plus × and ÷ from the times tables up to `table_max` (default 10). Divisions always come out whole | `[math] hard_high_score` |

A correct answer flashes the sum green, beeps, adds a point and shows the next sum. A wrong answer or a timeout turns the sum red, shows the correct result, then opens the usual Game Over / New High Score popup. There is no win state — the score is your run of correct answers. The time bar under the status bar shrinks from green to amber to red, and each sum gets the full `seconds` again.

**Input** — all three are live together, whichever the board has:

| Input | Board | Right / wrong |
|---|---|---|
| **Swipe** | Both | Swipe right / left |
| **Tilt** | C6 | Lean right / left past `tilt_percent` — the same axis as the brightness tilt |
| **Joystick** | S3 with *Extra Games* on | Push right / left. The stick button pauses, resumes and restarts |

After each answer the device (or stick) has to come back towards level before the next sum accepts a tilt, so one held lean cannot answer two sums. If you keep leaning, the hint reads **level the device**. **Tap** pauses the game and hides the sum; **long-press** exits.

The wrong answers are meant to be believable: off by 1–3 for + and −, a neighbouring times-table fact for ×, off by 1–2 for ÷. They are never negative, and in Easy they never reach the result cap, so the size of a number never gives the answer away. The answer shown is right about half the time, and never right (or wrong) more than three times in a row.

Best scores are written to `config.ini` once per game — at game over or on exit — never per answer, to keep flash and SD writes down. The `[math]` section is appended automatically to a `config.ini` written before this game shipped:

| Key | Default | Meaning |
|---|---:|---|
| `high_score` | `0` | Easy best, in correct answers; maintained by the game. |
| `hard_high_score` | `0` | Hard best; maintained by the game. |
| `seconds` | `30` | Time allowed for each sum (3–120). |
| `easy_max` | `20` | Easy: + and − results stay below this (5–100). |
| `hard_add_max` | `20` | Hard: + and − results stay below this (5–100). |
| `table_max` | `10` | Hard: × and ÷ use the times tables up to this (2–12). |
| `tilt_percent` | `35` | C6 sideways tilt that answers, as a percentage of 1 g (15–90). |
| `invert_tilt` | `false` | Set `true` if right and left feel swapped on your unit. |

#### Sounds toggle

The last carousel item — twelfth when a steering device is available, seventh on an S3 without an enabled joystick, since the four steering games are hidden when there is nothing to steer them. Tap to mute/unmute all apps menu and game audio. The setting is saved to `config.ini` under `[menu] sounds`. This does **not** affect alarm, timer, or metronome sounds.

---

## Power Off and Wake

### Powering off
Long-press the battery screen to open the deep-sleep popup. After the countdown (or immediately if not cancelled) the device enters deep sleep drawing ~10 µA.

### Waking up
Press the **RESET** button on the device body. This always causes a clean reboot through the full boot sequence.
Low-battery gate code will check at startup if the battery is > 10%.

> The BOOT button on this board is wired to GPIO9, which is not a low-power GPIO on the ESP32-C6 and cannot trigger a wake-from-deep-sleep interrupt. RESET is the reliable wake method.

### Alarm auto-wake and NTP guard

If an alarm is set **and `[wifi] mode = wifi`**, the firmware calculates the sleep duration and wakes automatically:

- **Alarm > 5 min away:** wakes 5 minutes early so WiFi and NTP have time to sync before the alarm fires
- **Alarm ≤ 5 min away:** wakes 30 seconds early (no time for NTP; relies on RTC drift being minor)

In **AP** or **Off** mode there is no uplink to sync with, so the early-wake margin is skipped entirely — the device always wakes just 30 seconds before the alarm, saving the battery that would otherwise be spent sitting idle for up to 4.5 minutes waiting on a sync that can never happen.

At alarm time, the following logic applies:

| Condition | Behaviour |
|---|---|
| `[wifi] mode = ap` or `off`, fresh wake (uptime ≤ 5 min), never synced | Alarm fires immediately with a **drift warning** instead of the GIF (see below) — there is no correction source, so the RTC's drift since last sync/set is unbounded |
| `[wifi] mode = ap` or `off`, uptime > 5 min (device already running a while) | Alarm fires normally — the one-time drift warning only applies to a fresh deep-sleep wake, not every subsequent firing |
| Device uptime > 5 min (WiFi mode) | Alarm fires normally (was already running, time assumed reliable) |
| Uptime ≤ 5 min, NTP synced | Alarm fires normally (accurate time confirmed) |
| Uptime ≤ 5 min, NTP still possible (WiFi mode) but not yet synced | Alarm held — checked every minute |
| NTP synced while held | Alarm fires immediately |
| NTP ruled out while held (mode switched away from WiFi mid-hold) | Alarm fires immediately with the drift warning, rather than continuing to wait |
| 15 min elapsed, NTP never synced (WiFi mode) | Drift warning: "HELLO! / NTP not in sync / Check the time!" + buzzer |

The drift-warning overlay always sounds the buzzer exactly like a normal alarm — it is never silently skipped, only the GIF is swapped for text. The message differs by cause: `"NTP disabled - time may have drifted. Check a clock nearby!"` when the mode itself rules NTP out (AP/Off), versus the original `"NTP not in sync / Check the time!"` when WiFi mode expected a sync that never arrived.

### Boot behaviour

| Scenario | Splash | Duration | Clock |
|---|---|---|---|
| Cold boot / RESET, WiFi available | `Hello!` | 2.5 s | `--:--` until NTP syncs |
| Cold boot, no WiFi, log exists | `Hello!` | 2.5 s | Time restored from `last_seen.txt` |
| Cold boot, no WiFi, no log | `Hello!` | 2.5 s | `--:--` until manually set |
| Wake from deep sleep (alarm timer) | `Salut!` | 1.0 s | RTC time shown immediately |

---

## Daily Automation Schedule

All times are local time. Automation runs whenever the RTC holds a valid time (epoch > 2026-01-01), regardless of WiFi or NTP status.

| Time | Action |
|---|---|
| 06:00 | Brightness → 10% |
| 06:30 | Brightness → 25% |
| 07:00 | Brightness → 50% |
| Alarm time | Dismiss scheduled GIF, brightness → 50%, `alarm_animation.gif`, buzzer |
| Every N min | Scheduled GIF animation (if enabled; skipped when alarm fires same minute) |
| 19:00 | Brightness → 25% |
| 19:30 | Brightness → 10% |
| 20:00 | Brightness → 1% |
| 20:15 | Sleep GIF starts automatically |
| 21:00 | Sleep GIF closes automatically |

The scheduled GIF and the 20:15 sleep GIF only start on the idle home clock
(digital, or the AMOLED's analog face): never over a game, the Metronome, the
tuner, a menu, an editor or the status / battery screens, and not while the
AMOLED display is off. A skipped one simply waits for the next slot. At 21:00
only the sleep GIF is closed — whatever else is open then stays open.

---

## Scheduled Animation

When `[animation] schedule = true`, a GIF plays automatically on the configured interval and fades back over 800 ms.

| Time of day | GIF played |
|---|---|
| Day (07:00–19:59) | `cruzr_smile.gif` |
| Night (20:00–06:59) | `cruzr_sleep.gif` |

Skipped silently if any screen, overlay, or carousel is already open. Alarm and timer always evict a running scheduled animation before playing their own.

---

## Buzzer Sounds

### Alarm and timer pattern

**4 × (200 ms ON + 100 ms OFF) + 1000 ms pause** = one sequence. `beep_sequences` controls how many repeat before auto-stop (0 = until touch). When finite, the animation fades out automatically after the last beep.

### Birthday override

When today matches a `[birthdays]` entry, the standard alarm/timer beep pattern is **replaced** by a single non-blocking play of the **Happy Birthday to You** melody (~11 seconds, C major, ~90 BPM). The melody is driven by an LVGL timer (no blocking delays) and fades the overlay automatically when it finishes — exactly like a finite beep sequence.

### Apps menu sounds (respects `[menu] sounds`)

| Event | Sound |
|---|---|
| Correct math answer | 12-note ascending melody |
| Wrong math answer | Low two-note failure tune (G4 → C4) |
| RPS down move (×3) | Short A4 beep |
| RPS GO! reveal | High C6 tone |
| Dice rolling frame (×3) | Short A4 beep |
| Dice result reveal | High C6 tone |
| Coin flip result | High C6 tone |
| ToneQuest edge (playback and input) | D4 / C4 / E4 / F4 by direction, `flash_ms` long |
| ToneQuest level cleared | 12-note ascending melody |
| ToneQuest wrong edge | Low two-note failure tune (G4 → C4) |
| Sounds toggle turned ON | High C6 tone (confirmation) |

### Metronome tones (always active, ignores `[menu] sounds`)

| Beat type | Frequency | Duration |
|---|---|---|
| Downbeat (beat 1) | 1800 Hz | 25 ms |
| Weak beat | 900 Hz | 25 ms |

---

## Birthday Easter Egg 🎂

Add a `[birthdays]` section to `config.ini` to unlock a hidden birthday greeting mode.

```ini
[birthdays]
dates = 06-08-2017,20-08-1989,07-09-2017,21-03-1989
```

**How it works:**
- Dates are written in `DD-MM-YYYY` format, comma-separated, up to 8 entries.
- Only the **day and month** are compared at runtime. The year is kept in the file purely as a human-readable reference (e.g. to remember who was born in that year).
- At boot and at every alarm/timer trigger, the firmware calls `is_birthday_today()`, which reads today's local date from the RTC and checks it against every entry.
- If there is a match, **both the Alarm Clock and the Timer Alarm** automatically switch to:
  - 🎂 `happybirthday.gif` — shown fullscreen instead of `alarm_animation.gif` / `timer_animation.gif`
  - 🎵 **Happy Birthday to You** melody played on the buzzer (~11 s, C major, ~90 BPM, fully non-blocking via LVGL timer) instead of the standard 4-beep pattern
- The melody fades the overlay automatically when it finishes, just like a finite beep sequence.
- If `[birthdays]` is absent or `dates` is empty, the feature is completely inactive — no performance overhead.

**SD card:** place `happybirthday.gif` (160 × 86 px, same rules as all other GIFs) at:
```
/cruzr_emotions/happybirthday.gif
```

## Christmas Season 🎄

By default, alarms and timers use a seasonal animation and randomly selected
Christmas tune throughout December, based on the device's local time. Birthday
greetings always take priority. If `christmas.gif` is missing, the usual alarm
or timer animation is used instead.

Disable the seasonal feature in `config.ini` if you prefer:

```ini
[christmas]
enabled = false
```

To use the seasonal animation, place a 160 × 86 px GIF at:
```
/cruzr_emotions/christmas.gif
```

---

## Build & Flash

There are three routes. Flashing a prebuilt release takes a couple of minutes and
needs no toolchain; building from source — in the Arduino IDE or with `make` — is
only necessary if you want to change the firmware.

### Option A — Flash in your browser (recommended, no toolchain)

### 👉 **[Open the browser flasher](https://andreimagic.github.io/ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock/flash.html)**

Connect the board over USB, pick **Stable** or **Edge**, and click **Install**.
It detects whether you've got the ESP32-C6 or the ESP32-S3 and flashes the
matching image automatically — no file to download, no address to set by hand.
Works in **Chrome, Edge, or Firefox 151+** on desktop; Safari still doesn't support WebSerial.

You do not need to erase the flash first — it replaces the bootloader,
partition table and app in a single write, and only prompts to erase (unticked
by default) if you explicitly ask for a clean slate.

#### Prefer a generic tool or the command line?

Every release still publishes the same complete image per board — bootloader,
partition table and application in one file — if you'd rather flash it with
something else:

| Board | Full image |
|---|---|
| ESP32-C6 Touch LCD 1.47 | `firmware-<version>-esp32c6-full.bin` |
| ESP32-S3 Touch LCD 1.47 | `firmware-<version>-esp32s3-full.bin` |

> **The images are chip-specific and not interchangeable.** Flashing the C6 image
> to an S3 (or the reverse) produces a board that does not boot. Check the `esp32c6`
> / `esp32s3` in the filename before you flash.

1. Download the `-full.bin` **for your board** from
   [Releases](https://github.com/andreimagic/ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock/releases).
2. Open **[Espressif's ESP Launchpad](https://espressif.github.io/esp-launchpad/)**
   in **Chrome, Edge, or Firefox 151+**. It flashes over WebSerial, which Safari
   still does not support.
3. Open the **DIY** tab, connect the board over USB, click **Connect** and pick
   its serial port.
4. Select the `.bin` file and set the flash address to **`0x0`**.
5. Click **Program**. The board reboots into the new firmware when it finishes.

> **The address is `0x0`, not `0x1000`.** Both the ESP32-C6 and the ESP32-S3
> place their bootloader at zero, and using `0x1000` produces an image that will
> not boot. `0x1000` belongs to the original ESP32 and the ESP32-S2 only — this is
> **not** an Xtensa-versus-RISC-V distinction, as the S3 is Xtensa and still uses
> `0x0`.

You do not need to erase the flash first — the image replaces the bootloader,
partition table and app in a single write.

Your settings survive it. On a card they live in `/config.ini`, outside flash
entirely. On a cardless board they sit on the internal FFat partition — at
`0x310000` on the C6 and `0x610000` on the S3 — and the release image
deliberately **ends just after the app** (around `0x1ba000`), so nothing above
that offset is touched.

> **Upgrading a C6 from v3.4.0 or earlier: flash the `-full.bin`, not the
> `-app.bin`.** v3.5.0 gave the C6 a new partition table — one 3 MB app slot and
> a 4.9 MB FFat partition, replacing two OTA slots and 1.5 MB of SPIFFS — and
> only the full image writes it. Anything stored in the old SPIFFS partition is
> discarded (the firmware never used it). SD-card content, `config.ini` on the
> card included, is unaffected: with a card inserted, the first boot mirrors the
> GIFs and `config.ini` onto FFat, after which the card can come out. Without a
> card, FFat starts empty and the board shows the usual "GIF not found" and
> default-config fallbacks until you add them.

> **What does still erase FFat**, taking a cardless board's config and GIFs with it:
> **Erase All Flash Before Sketch Upload** (keep it *Disabled*), **Burn
> Bootloader**, and any image that spans the whole chip.
>
> That last one is a live trap for anyone building locally: the ESP32 core pads
> its own `merged.bin` out to the full flash size with `--pad-to-size`, filling
> everything above the app with `0xFF`. Flashing that file at `0x0` blanks the
> FFat partition. The release pipeline trims it at the end of the app before
> publishing, which is why the published `-full.bin` is safe and a raw local
> `merged.bin` is not.

If you prefer a command line, the same images work with
[esptool](https://github.com/espressif/esptool). Only the `--chip` argument and
the filename change; the address is `0x0` for both:

```bash
esptool --chip esp32c6 write-flash 0x0 firmware-<version>-esp32c6-full.bin
```

```bash
esptool --chip esp32s3 write-flash 0x0 firmware-<version>-esp32s3-full.bin
```

> Releases also contain `firmware-<version>-<chip>-app.bin`, the application
> partition on its own, for reflashing over an existing install at `0x10000`.
> **Use esptool for that one, not a browser flasher** — esptool writes exactly the
> offset given and erases only the sectors it touches, whereas a browser tool
> makes it easy to erase the chip or write to the wrong address, either of which
> removes the bootloader and leaves the board unable to boot. It is only valid on
> a board already running that same partition scheme. Recover by flashing the
> matching `-full.bin` at `0x0` again.

### Option B — Build from source

1. Clone the repository:
   ```bash
   git clone https://github.com/andreimagic/ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock.git
   ```
2. Open **Arduino IDE 2.x**
3. Install board support: **File → Preferences → Additional URLs**, add:
   ```
   https://raw.githubusercontent.com/espressif/arduino-esp32/gh-pages/package_esp32_index.json
   ```
   Then open **Tools → Board → Boards Manager**, search `esp32` and install **esp32 by Espressif**.

4. Select and configure the board — **all settings below are mandatory**. Use
   the column for the board you have:

   | Setting | ESP32-C6 | ESP32-S3 |
   |---|---|---|
   | **Board** | `ESP32C6 Dev Module` | `ESP32S3 Dev Module` |
   | **USB CDC On Boot** | `Enabled` | **`Disabled`** |
   | **USB Mode** | — | **`USB-OTG (TinyUSB)`** |
   | **PSRAM** | — | **`OPI PSRAM`** |
   | **Flash Size** | `8MB (64Mb)` | `16MB (128Mb)` |
   | **Partition Scheme** | **`Custom`** — see below | `16M Flash (3MB APP/9.9MB FATFS)` |
   | CPU Frequency | `160MHz (WiFi)` _(recommended)_ | `240MHz (WiFi)` |
   | Flash Frequency | `80MHz` | _(no such menu — see below)_ |
   | Flash Mode | `QIO` | `QIO 80MHz` |
   | Upload Speed | `921600` | `921600` |
   | JTAG Adapter | `Disabled` | `Disabled` |
   | Zigbee Mode | `Disabled` | `Disabled` |
   | Core Debug Level | `None` | `None` |
   | **Erase All Flash Before Upload** | `Disabled` | `Disabled` |

   > **USB CDC On Boot must be Enabled on the C6** — without it the Serial Monitor will not receive any output and the device may not be recognised on the port.
   > **Flash Size and Partition Scheme must match** — the 3MB APP partition is required to fit the firmware with LVGL v9 and all libraries.

   > **C6 partition table.** No partition scheme in the C6 menu pairs a 3 MB app
   > with a FAT partition on 8 MB, so the table lives in this repository, at
   > `partitions/esp32c6-ffat-8MB.csv`: one 3 MB app slot at `0x10000` and a
   > 4.9 MB FFat partition at `0x310000`. To build the C6 in the IDE, select
   > **Partition Scheme = `Custom`** and copy that file to the sketch folder as
   > **`partitions.csv`**. With `Custom` and no `partitions.csv` the build fails
   > outright, which is the intent.
   >
   > **Remove `partitions.csv` again before building the S3.** The core gives a
   > sketch-folder `partitions.csv` priority over the menu on every board, so
   > left in place it would give the S3 the C6's 8 MB table and lose its 9.9 MB
   > FFat. `make` and CI never create that file: they apply the CSV to the C6
   > build only, through `.github/scripts/partition-props.sh`.

   Four S3-specific traps, all of which change the produced binary:

   > **USB CDC On Boot must be `Disabled` on the S3 — the opposite of the C6.**
   > The USB-persona feature (see [USB mode / mouse jiggler](#usb-mode--mouse-jiggler-s3-only))
   > brings its own CDC/HID interfaces up at runtime from the touchscreen menu's
   > choice; if this were Enabled, the core would auto-start a CDC interface
   > before `setup()` even runs, so a "HID only" choice could never truly hide
   > the serial port from the host. Serial output still works normally in the
   > default HID+Serial persona — it just starts a moment later, from inside
   > the sketch instead of before it.
   >
   > **USB Mode must be `USB-OTG (TinyUSB)`, not `Hardware CDC and JTAG`.**
   > Waveshare's setup page pictures Hardware CDC, but the working configuration
   > is USB-OTG. This setting feeds `build.usb_mode`, so the two genuinely
   > produce different firmware — it is not a cosmetic serial-port preference.
   >
   > **PSRAM must be `OPI PSRAM`.** The GIF decoder allocates from
   > `MALLOC_CAP_8BIT`, which only includes the 8 MB PSRAM when it is enabled.
   > Leave it Disabled and the S3 ends up with *less* usable headroom than the C6.
   >
   > **The S3 has no Flash Frequency menu.** It is folded into the Flash Mode
   > label, so `QIO 80MHz` is one choice rather than two settings.

   > **Keep Erase All Flash Before Sketch Upload Disabled** on both boards. A normal
   > upload writes only the bootloader, partition table and app (up to
   > ~`0x1a8fff`), leaving the FFat partition (`0x310000` on the C6, `0x610000`
   > on the S3) intact. Erasing wipes
   > the config and GIFs stored there, which on a cardless board is everything.

5. Set the correct **Port** (e.g. `COM3` on Windows, `/dev/ttyUSB0` on Linux/macOS)
6. Install all libraries listed in [Software Dependencies](#software-dependencies)
7. No `lv_conf.h` edit is needed — see [lv_conf.h Settings](#lv_confh-settings)
8. Place all custom font `.c` files in the sketch folder (see [Custom Fonts](#custom-fonts))
9. Prepare the SD card as described in [SD Card Setup](#sd-card-setup)
10. Open `ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock.ino`, click **Upload**
11. Open Serial Monitor at **115200 baud** to watch the boot log

### Option C — Build locally with `make`

A command-line build that produces the same flashable `-full.bin` a release
ships, without the Arduino IDE. It needs
[arduino-cli](https://arduino.github.io/arduino-cli/) and
[jq](https://jqlang.org/); `make flash` also needs
[esptool](https://github.com/espressif/esptool) (`pip install esptool`).

```bash
make setup        # once: pinned esp32 core, libraries and lv_conf.h
make              # both boards
make esp32s3      # or just one: esp32c6 / esp32s3
```

Each board lands in `dist/firmware-<version>-<chip>-full.bin` — flash it at
**`0x0`** exactly as in [Option A](#option-a--flash-a-prebuilt-release-no-toolchain),
or let `make` do it:

```bash
make flash CHIP=esp32s3 PORT=/dev/cu.usbmodem101
```

| Target | Does |
|---|---|
| `make` | Compiles every board and writes one `-full.bin` per board to `dist/` |
| `make esp32c6` / `make esp32s3` | The same for one board |
| `make flash CHIP=… PORT=…` | Builds that board, then writes its `-full.bin` at `0x0` with esptool (`BAUD=` defaults to `921600`) |
| `make setup` | Installs the core and library versions pinned in `board-targets.json`, and copies `lv_conf.h` into the libraries folder |
| `make clean` | Removes `build/`, `build-out/` and `dist/` |

There are no board settings to pick: the FQBN — every menu option from the
table in Option B — and the pinned versions are read from
[`board-targets.json`](.github/board-targets.json), the same file CI builds
from. The trim is done by
[`build-full-bin.sh`](.devcontainer/scripts/build-full-bin.sh), which
reproduces the release pipeline's step, so the image ends just after the app
and a cardless board's FFat survives the flash.

> **Flash the `dist/` file, not `build-out/<board>/*.merged.bin`.** The
> compile also leaves the core's untrimmed `merged.bin` there, which spans the
> whole chip and wipes FFat — see the warning in Option A.

A GitHub Codespace (`.devcontainer/`) comes with the toolchain already
installed, so `make` works there straight away. It has no USB access, though:
download the `.bin` and flash it from your own machine.

### Continuous integration and releases

Three workflows, all driven from one shared target list:

| File | Trigger | Does |
|---|---|---|
| [`board-targets.json`](.github/board-targets.json) | — | **The single source of truth.** One object per board: FQBN, chip, and pinned library versions |
| `build.yml` | PR / push to `development`, `main` | Compiles every target, reports flash + RAM usage per board, and uploads each board's flashable `-full.bin` as a run artifact |
| `version-check.yml` | PR | Fails the PR unless `FW_VERSION` is bumped above the base branch |
| `release.yml` | push to `main` | Builds every target and replaces the rolling **`edge`** prerelease with a binary set per board, named `firmware-edge-<sha7>-<chip>-…`. No version, and never creates a version tag |
| `release.yml` | push of a `v*` tag | Publishes that tag as a versioned release. Fails unless the tag equals `FW_VERSION` and points at a commit on `main` |
| `release.yml` | manual (*Run workflow*, on `main`) | Tags `FW_VERSION` at `main` and publishes it as a versioned release in the same run. Fails if that tag already exists |

Both `build.yml` and `release.yml` read their matrix from `board-targets.json`
via `fromJSON`, so a board cannot be validated by CI with one set of settings and
then released with another. **Adding a board is one JSON object** — no workflow
edits, matching the one `#elif` block it takes in `board_config.h`.

**Merging to `main` does not cut a version.** It publishes an *edge* build: a
single prerelease tagged `edge` that is deleted and recreated on every merge, so
[`releases/tag/edge`](https://github.com/andreimagic/ESP32_C6_Touch_LCD_1_47_LVGL_Animated_Clock/releases/tag/edge)
always carries the newest `main`. Edge has no version: it is titled
`edge (<commit>)` and its files are named by the short commit hash, e.g.
`firmware-edge-87b38ce-esp32s3-full.bin`. It is never marked *Latest*, so the
release badge and `releases/latest` keep pointing at the last versioned release.

**A version is released only when you ask for it.** Bump `FW_VERSION` and
merge to `main`, then either:

- **From GitHub:** Actions → **Release** → **Run workflow**, branch `main`. It
  builds every board, creates the `FW_VERSION` tag at `main`'s head and
  publishes the release, all in one run.
- **From a terminal:** push the tag yourself, and the release follows:

  ```bash
  git fetch origin
  git tag v3.4.0 origin/main
  git push origin v3.4.0
  ```

Both refuse before building anything if the version is wrong: *Run workflow*
if that tag already exists (bump `FW_VERSION` first), a pushed tag if it does
not match `FW_VERSION` at the tagged commit or points at a commit not yet on
`main`. *Run workflow* creates its tag only after every board has compiled.

The previous edge build is replaced, and a release published, only after
*every* board has compiled (`fail-fast: true`, and publishing lives in a job
that `needs` all of them), so a failure on one board never leaves edge empty or
a tag with a half-built release. A final guard counts the collected `-full.bin`
images against the number of entries in `board-targets.json` before
publishing.

### Expected Boot Log

```
========== BOOT ==========
[BOOT] ESP32-C6-Touch-LCD-1.47  fw v3.3.0
[BOOT] PSRAM no  internal FS no
[BOOT] Wake cause: cold boot / RESET button
[1] Pulling CS pins HIGH...
    Done.
[2] SPI.begin(SCK=1, MISO=3, MOSI=2, CS=4)...
    Done.
[3] Initialising display...
    gfx->begin() OK.
[BL] Backlight init at 50% (PWM=127)
    Display ready.
[4] Initialising touch...
read: 8161
    Touch ready.
[4b] Initialising IMU...
    IMU ready.
[5] Mounting storage...
    SD: CS=4  SCK=1  MISO=3  MOSI=2  speed=4MHz
    SD.begin() returned: true
    SD mounted OK — type: SD  size: 244 MB
    Active storage: SD card
[CFG] Loading /config.ini...
[CFG]   wifi.mode          = wifi
[CFG]   wifi.ssid     = myhomewifi
[CFG]   wifi.password = (hidden)
[CFG]   alarm.enabled      = true
[CFG]   alarm.time         = 07:10
[CFG]   alarm.beep_sequences = 5
[CFG]   timer.duration      = 00:02
[CFG]   timer.beep_sequences = 3
[CFG]   menu.sounds    = true
[CFG] Done. (49 lines read)
[RTC] Restored UTC time from log: 2026-04-07 12:00:00
    Checking for GIF at: /cruzr_emotions/cruzr_smile.gif
    GIF found — 540954 bytes
[6] Initialising LVGL...
[7] Registering LVGL SD filesystem driver...
[7b] Applying WiFi state from config...
[TZ] Applied: CET-1CEST,M3.5.0,M10.5.0/3
[WiFi] Mode WiFi — joining configured network
[WiFi] STA attempt 1 -> SSID 'myhomewifi'
[BAT] Boot check: 4.11V = 91%
[8] Building UI...
========== SETUP DONE ==========
```

That is a C6 with a card inserted. An S3 differs in four places:

```
[BOOT] ESP32-S3-Touch-LCD-1.47  fw v3.3.0
[BOOT] PSRAM yes  internal FS yes (FFat)
...
[4b] No IMU on this board — tilt control disabled.
```

and, when no card is present, step [5] falls through to internal flash instead of
failing (sizes as reported by `FFat`; the partition is 10,354,688 bytes):

```
[5] Mounting storage...
    SD: CS=14  SCK=16  MISO=17  MOSI=15  speed=4MHz
    SD.begin() returned: false
    Retrying at 1 MHz...
    Retry returned: false
    No SD card (not inserted, unformatted, or wiring).
    Falling back to internal flash (FFat)...
    FFat mounted OK — 10112 KB total, <free> KB free
    Active storage: Internal flash (FFat)
```

On a virgin board the `FFat.begin(true)` in that path formats the partition once,
which takes a few seconds — expect a one-off pause on the very first cardless boot.

---

## Troubleshooting

| Symptom | Likely cause | Fix |
|---|---|---|
| Black screen after boot | Display init failed | Check SPI wiring; confirm `gfx->begin() OK` in serial log |
| **S3:** compile error `unsupported target` | Wrong board selected in the IDE | `board_config.h` only knows ESP32-C6 and ESP32-S3; pick `ESP32S3 Dev Module` |
| **S3:** no serial output at all | `USB Mode` set to `Hardware CDC and JTAG` | Set **USB Mode = `USB-OTG (TinyUSB)`** and re-upload — see [Option B](#option-b--build-from-source) |
| **S3:** `PSRAM not enabled` on screen, or `[GIF] ... PSRAM is not enabled` in the serial log | `PSRAM` left `Disabled` | Set **PSRAM = `OPI PSRAM`** and re-upload; the boot log must then say `PSRAM yes`. Do **not** resize the GIF — the asset is fine, the build was not |
| Config and GIFs vanished after upload (cardless board) | **Erase All Flash Before Sketch Upload** was Enabled | Keep it `Disabled`; it wipes the FFat partition holding both |
| **C6:** build fails with no `partitions.csv` | Partition Scheme is `Custom` but the table wasn't copied in | Copy `partitions/esp32c6-ffat-8MB.csv` to the sketch folder as `partitions.csv` — see [Option B](#option-b--build-from-source) |
| **S3:** FFat missing or only ~4.9 MB after a build | A C6 `partitions.csv` was left in the sketch folder | Delete `partitions.csv` and rebuild the S3; it uses the menu's `16M Flash (3MB APP/9.9MB FATFS)` |
| **C6:** `FFat mount failed` right after upgrading | Only the `-app.bin` was flashed, so the old SPIFFS table is still in place | Flash the `-full.bin` at `0x0` — it writes the new partition table |
| **S3:** three games missing from the carousel | Working as intended — no IMU | Tennis Letters, Letters Rain and Snake Letters steer only by tilt. Fit a [KY-023 joystick](#ky-023-joystick-s3-only) and turn on *Extra Games* to get them back |
| **S3:** joystick does nothing | *Extra Games* still off, so no pin is claimed | Long-press the analog clock → page right to **Extra Games** → tap. Or set `[joystick] extra_games = true` in `config.ini` |
| **S3:** joystick moves the wrong way on one axis | The module is rotated relative to the firmware's assumption | Set `[joystick] invert_x` or `invert_y` to `true` — no rewiring needed |
| **S3:** the paddle or ball drifts with the stick at rest | Stick was held, or knocked, while the device booted — the resting centre is measured then | Reboot without touching it. If it persists, raise `[joystick] dead_zone_percent` |
| **S3:** the ball or paddle will not quite reach a wall | `edge_percent` demands more deflection than the module gives | Lower `[joystick] edge_percent` (default 90) |
| **S3:** joystick readings jump around with WiFi on | Wired to an ADC2 pin instead of the documented ones | ADC2 cannot be read while the radio is up — VRx and VRy must be on GPIO 9 and 10 |
| **S3:** linker warning `missing .note.GNU-stack section implies executable stack` | Comes from the Xtensa toolchain's own `libgcc` (`_floatdidf.o`), not this sketch | Harmless — ignore it. It appears on every S3 build with the pinned core and does not affect the firmware |
| `SD card mount failed` | Wrong MISO pin or card not FAT32 | Confirm MISO (GPIO 3 on C6, GPIO 17 on S3); reformat card as FAT32 |
| `GIF not found` | Wrong filename or path | Path is case-sensitive: `/cruzr_emotions/cruzr_smile.gif` |
| Birthday GIF not showing | `happybirthday.gif` absent or wrong date format | Place the file at `/cruzr_emotions/happybirthday.gif` (160×86 px); verify `dates` entries are `DD-MM-YYYY` |
| GIF shows but wrong size | GIF not resized | Resize to 160 × 86 px using ezgif.com/resize |
| `Not enough RAM — resize GIF to 160x86` on screen, or `[GIF] need ~84KB, only N available` in the serial log | GIF still full-size | Must be 160 × 86 px — see [GIF Requirements](#gif-requirements). **On the S3, check the `PSRAM` row above first** — the firmware only names the GIF once it has confirmed PSRAM is up |
| Clock shows `--:--` permanently | No WiFi, no log, no manual set | Set date+time via Carousel → Clock editor |
| Clock shows wrong time after RESET | Log entry is old | Set time manually or re-enable WiFi for NTP sync |
| Clock 1 hour off after DST change | Old `gmt_offset` config or missing `tz` key | Replace `gmt_offset` with `tz = CET-1CEST,M3.5.0,M10.5.0/3` in `config.ini` |
| Status shows "Status" not date | RTC not yet valid | Cold boot with no WiFi and no log; set time via Clock editor |
| Touch zones unresponsive | Touch controller not detected | Check I²C wiring on pins 18/19 |
| IMU not working | Address mismatch or wiring | Confirm `IMU_ADDRESS = 0x6B`; check serial for IMU error code |
| Alarm not firing | `enabled = false` or device was asleep | Set `enabled = true`; check boot log for wakeup cause |
| Web UI returns 403 | Wrong or missing PIN | Read the current PIN from the device screen (long-press → Carousel → WiFi) |
| Web UI not reachable in AP mode | Not connected to the device's hotspot | The AP is open (no password needed) — join `ESP32-Clock-XXXXXX` from your WiFi list (name shown on the device's WiFi detail popup), then navigate to `http://192.168.4.1` |
| Web UI not reachable in WiFi mode | mDNS not resolving | Use the IP address shown in the Status WiFi popup instead of `esp32clock.local` |
| `esp32clock.local` opens the **wrong** clock | Two devices sharing one mDNS hostname | Set a distinct `[wifi] hostname` on one of them — see [Connecting](#connecting) |
| Boot log says mDNS could not claim the hostname | The name is already taken on this network | Change `[wifi] hostname`, or reach the device by IP |
| Web UI unreachable, popup shows "Radio off — retry in Ns" | Backed off after a failed connection attempt | Normal — wait out the countdown, or power-cycle to force an immediate retry |
| Config saved but WiFi not reconnecting | WiFi/NTP changes need a reboot | Use the Reboot button in the web UI after saving |
| Date/time set via web not sticking | RTC drift before next NTP sync | Normal — NTP will correct it at next sync; set `[wifi] mode = ap` or `off` if you want the manual time to persist |
| Alarm rings twice | RTC drift + NTP correction | Fixed in v1.4.1 — NTP guard prevents double-fire |
| Drift warning at alarm time (text instead of GIF) | `[wifi] mode = ap`/`off` (no sync source), or WiFi mode where NTP did not sync within 15 min | Expected in AP/Off mode — there's nothing to sync with. In WiFi mode, check the network; the device woke 5 min early specifically to allow sync |
| WiFi keeps falling back to the AP hotspot | Password in `config.ini` is being rejected (2 failed attempts triggers the rescue) | Join the open `ESP32-Clock-XXXXXX` hotspot, open the web UI, correct the WiFi password, save, then set `[wifi] mode = wifi` again |
| Buzzer plays all tones at same pitch | Active buzzer used, or ESP32 core issue | Use a **passive** buzzer; firmware uses `ledcChangeFrequency()` for pitch control |
| Apps menu not opening | Long-pressing wrong zone | Long-press must be on the **smile GIF** (upper-left tap first, then long-press the GIF) |
| Math challenge not appearing | Smile GIF not open | Must open the smile GIF first by tapping upper-left |
| Font not found (compile error) | Custom `.c` files missing | Generate and place `montserrat_96.c`, `dejavu_mono_8.c`, `dejavu_mono_14.c`, `dejavu_mono_16.c` |
| UI stutters during games/math while reconnecting | Historical issue, pre-v2.7.1 | Fixed in v2.7.1 — `WiFi.begin()` replaced the blocking `WiFiMulti::run()` scan, so reconnect attempts no longer stall LVGL regardless of what's open |
| `last_seen.txt` not created | SD write error or low battery | Check SD card is writable FAT32; battery must be above 3.4V |
| BOOT button doesn't wake from sleep | Hardware limitation | GPIO9 is not an LP GPIO on ESP32-C6; press **RESET** instead |
| Battery % jumps on unplug | ADC reads elevated USB voltage | Normal — LiPo estimate is slightly elevated while USB powers the system |

---

## Architecture Notes

- **No blocking calls in `loop()`** — `loop()` only calls `lv_timer_handler()` + `delay(5)`. All WiFi polling, clock ticks, brightness schedules, buzzer patterns, countdown timer, and animations run as LVGL timer callbacks.
- **Board abstraction** — `board_config.h` selects on `CONFIG_IDF_TARGET_*` (never on `ARDUINO_<BOARD>` variant macros, which depend on the IDE board entry the user picks) and an unsupported target is a deliberate compile error. Beyond pins it exports capability flags — `BOARD_HAS_IMU`, `BOARD_HAS_INTERNAL_FS`, `BOARD_SD_SHARES_LCD_BUS` — and a `BOARD_NEW_LCD_BUS()` macro expanding to the correct `Arduino_DataBus` constructor, so the sketch contains no `#ifdef` per board. Adding a target is one `#elif` block.
- **Storage abstraction** — a single `fs::FS *STORAGE` pointer is resolved once at boot: the SD card if one mounts, otherwise `FFat` where `BOARD_HAS_INTERNAL_FS`. Exactly one backend is ever active and a card always wins. Every one of the 18 call sites goes through the pointer, including `lvgl_sd_open()`, which is the single chokepoint for all `GIF_*_PATH` opens — so the `S:` drive letter behaves identically whichever backend is live. `sdCardAvailable` means literally "a card is mounted"; `storageAvailable` means "some filesystem is mounted"; the two are deliberately not interchangeable.
- **Storage ↔ LVGL filesystem bridge** — a custom `lv_fs_drv_t` registered under drive letter `'S'` forwards all LVGL file operations to whichever backend `STORAGE` points at. This lets `lv_gif_set_src()` open files with the prefix `S:/` from either an SD card or internal flash. Paths are probed with `STORAGE->exists()` before being handed to LVGL, because `lv_gif_set_src()` only logs a warning on a missing file and renders nothing — indistinguishable from a hung black screen.
- **GIF memory management** — the LVGL GIF decoder needs a contiguous block for its canvas. GIFs are pre-scaled to 160×86 px, which costs **84 KB measured** end to end (55 KB canvas + ~29 KB decoder state). The C6's largest free block is ~221 KB with the radio and web server up, so that leaves ~137 KB of headroom; full 320×172 would need ~249 KB and genuinely does not fit. On the S3 the same allocation lands in PSRAM, since that is inside `MALLOC_CAP_8BIT`. The render buffer uses 20 scan lines for good throughput without exhausting RAM.
- **Bootstrapped config** — `bootstrap_config()` writes a complete default `config.ini` from PROGMEM when the active storage has none. Necessary because `save_config()` only rewrites the sections it manages, so `[clock]`, `[animation]` and `[birthdays]` would never appear and the web editor would show a blank textarea on a virgin device. The default WiFi mode is `ap` in all three places it is defined (struct, template, parser fallback), because a device with no valid config has no valid credentials either — and on internal flash the web UI is the only way to enter them.
- **DST-aware timekeeping** — `configTzTime(tz_string, ntp_server)` sets the POSIX TZ env var and starts SNTP in a single call. NTP delivers UTC; `localtime_r()` converts to correct local time including DST transitions automatically. `setenv("TZ", tz_string, 1)` is also called before WiFi starts so offline use (restore from log) is correct too.
- **RTC persistence** — `log_last_seen()` appends a timestamped voltage reading to `/last_seen.txt` every hour, on every config save, and on clock editor use. `restore_time_from_log()` reads the last entry on cold boot. With TZ set, `mktime()` converts local→UTC correctly including DST.
- **Carousel** — a full-screen LVGL modal opened by long-press. Each tap on ◀/▶ calls `lv_obj_clean()` and rebuilds the view in place. The centre zone uses `LV_EVENT_CLICKED` (not `LV_EVENT_PRESSED`) so long-press and tap are mutually exclusive — the editor never opens before the long-press exit fires.
- **Shared editor** — `open_editor()` builds the HH:MM widget for Timer and Alarm. `open_clock_editor()` builds the full two-row date+time widget. `modal_longpress_cb()` dispatches to the correct save function based on `carousel_idx`.
- **Animation priority** — `close_scheduled_gif()` forcefully tears down any scheduled overlay (cancels fade timer, deletes overlay synchronously) before alarm or timer open their GIF. Scheduled animation is also skipped entirely if the alarm fires on the same minute.
- **Apps menu** — `apps_cont` is a global LVGL object separate from `modal_cont` and `overlay_cont`.
- **ASCII games** — all art is rendered using DejaVu Mono fixed-width font via LVGL labels. RPS and Dice use LVGL timer callbacks (`rps_anim_tick_cb`, `dice_anim_tick_cb`) at 250 ms intervals for consistent animation cadence. Buzzer tones use `ledcChangeFrequency()` to switch pitch without re-attaching the PWM channel.
- **Gyro shake/tilt trigger** — `app_gyro_poll_cb()` runs as a 150 ms LVGL timer while RPS or Dice is active. It reads `accelZ` and `accelY` from the QMI8658; a Z-axis spike (|ΔaccelZ| > 1.8 g between samples) detects a physical shake, and a hard side tilt (|accelY| > 1.0 g) detects a roll gesture. Both call `app_screen_start()` identically to a screen tap. The timer is created when the game starts and deleted when leaving.
- **Metronome** — beat timing uses two `esp_timer` hardware timers (`metro_hw_beat_cb`, `metro_hw_off_cb`) running outside the LVGL loop for µs-accurate periods. The beat callback writes directly to `ledcChangeFrequency()` (safe from timer task context) and sets a volatile flag. A 20 ms LVGL poll timer (`metro_dot_poll_cb`) reads the flag and updates dot colours on the LVGL thread. Changing BPM while running stops and restarts the periodic timer with the new `60,000,000 / bpm` µs period. Changing time signature calls `metro_build_ui()` which rebuilds only the dot row, then restarts if it was running.
- **Bingo!** — `bn_shuffle()` runs a single Fisher-Yates pass over 1–90 into `bn_order[]` at game start, so every draw is just `bn_order[bn_count++]` with no "already called?" lookup ever needed. `bn_anim_tick_cb()` (250 ms LVGL timer) drives three cosmetic "peek" frames sampled from the remaining pool before revealing the real, already-fixed next number. Tap, the circle, and tilt (own 150 ms gyro timer, `bn_gyro_tick_cb`, hysteresis-latched on `accelY`) all funnel through the same `bn_start_reveal()`. The `/bingo` web route serves a static `PROGMEM` page — ticket generation and printing happen entirely client-side, so the request costs the ESP32 nothing beyond `send_P()`.
- **Emotion tilt** — `zone_ul_cb` sets `emotion_tilt_active = true` and starts `tilt_timer` after opening the smile GIF. `tilt_poll_cb` branches on this flag: in emotion mode it reads both `accelX` (forward/back) and `accelY` (left/right), determines the desired GIF path, and calls `lv_gif_set_src()` on the existing widget (retrieved from `overlay_cont` user data) only when the path changes. This swaps the animation in-place with no overlay rebuild. Both the flag and the timer are cleared by `overlay_close_event_cb`.
- **Buzzer state machine** — a single 9-step table drives both alarm and timer patterns. `buzzer_fade_after` is set by the caller for finite sequences; `buzzer_stop()` triggers `overlay_fade_and_close()` automatically after the last beep.
- **WiFi state machine** — `wifiMode` (`WM_IDLE` / `CONNECTING` / `STA` / `AP` / `RETRY` / `FAILED` / `OFF`) tracks what the radio is *actually* doing, kept deliberately separate from `cfg.wifi_mode` (what the user asked for) so a config.ini edit over the web can never desync live state. `WiFiMulti` was removed — its `run()` performed a blocking full channel scan (~1.5-3 s) on every poll; plain `WiFi.begin()` is non-blocking and the IDF drives association in its own task, so `loop()` and LVGL are never stalled by a reconnect attempt regardless of what UI is open. A `WiFi.onEvent()` handler records the disconnect reason (`wifi_last_reason`), which `wifi_reason_is_auth()` classifies as a credential rejection or not: repeated auth failures (`WIFI_AUTHFAIL_LIMIT = 2`) trigger the AP rescue, anything else backs off exponentially (`WIFI_RETRY_BASE_MS` 30 s, doubling to a `WIFI_RETRY_MAX_MS` 10 min ceiling) with the radio fully powered down between attempts via `wifi_radio_down()`. `wifi_poll_cb()` is paused outright (`lv_timer_pause`) in the AP/Off/idle steady states rather than polling a fixed interval.
- **Automation gate** — `run_daily_automation()` fires when `now > 2026-01-01` (RTC sanity check) instead of `timeSynced`, so brightness schedules, alarms, and animations all work correctly when WiFi is in AP/Off mode or the time was set manually.
- **Deep sleep & Alarm NTP guard** — `boot_millis` captured at the very start of `setup()`. In WiFi mode, wakes 5 min before alarm when > 5 min away, 30 s when close; AP/Off mode always wakes 30 s early since there is no sync to wait for (`wifi_ntp_possible()` gates this). Holds `alarm_ntp_pending` while a sync is still possible; `show_alarm_warning()` fires the buzzer with a text overlay instead of the GIF if NTP is ruled out by the mode (AP/Off) or times out after 15 min in WiFi mode — the alarm itself is never skipped or delayed, only its visual changes.
- **config.ini** — parsed once at boot with a hand-rolled INI reader (no external library). On save, `[wifi]`, `[alarm]`, `[timer]`, and `[menu]` sections are fully rewritten (using the new `mode = wifi|ap|off` key); all other sections and comments are preserved. A legacy `[wifi] enabled` key (no `mode` key present) is still read and mapped (`true`→`wifi`, `false`→`ap`) for backward compatibility with files from before v2.7.1.
- **Web configuration server** — `WebServer` on port 80, whose routes are registered exactly once (`webRoutesRegistered`) since `WebServer::on()` appends to a linked list and would leak a duplicate handler set on every AP/WiFi mode switch otherwise; `start_web_server()`/`stop_web_server()` just start/stop the listener (and `MDNS.end()`) on top of that fixed route table as the radio comes and goes. The boot-generated PIN (`ap_pin[7]`) is seeded from `esp_timer_get_time()` and authorises the web UI's mutating routes only — the AP hotspot itself (`ap_ssid`, `ESP32-Clock-XXXXXX`) is deliberately open, no WPA2 passphrase. The MAC in that SSID is read straight from eFuse via `esp_read_mac(..., ESP_MAC_WIFI_SOFTAP)` rather than `WiFi.softAPmacAddress()`, which was being called before `softAP()` had created the netif and therefore returned zeros — every device came up as `ESP32-Clock-000000`. This was a latent bug on the C6 too; it simply kept winning the race. `GET /` sends the config textarea with the WiFi password masked; `POST /config` re-injects the real password from RAM if the placeholder is unchanged, then writes to storage and calls `load_config()`. Both that route and `save_config()` write `/config.tmp` and rename it over the original — the previous `remove()`-then-`write()` left a window in which a power cut lost the config outright, which is unrecoverable on a cardless board. The editor also shows a badge naming the active backend (`SD card` or `Internal flash (FFat)`), and `/log` returns an explanatory message rather than a bare 404 when there is no card to read a log from. `POST /settime` parses `YYYY-MM-DDTHH:MM` and calls `settimeofday()` directly. `POST /reboot` calls `ESP.restart()` after flushing the HTTP response. All three POST routes return HTTP 403 on PIN mismatch.

---

## ⚠️ Disclaimer — ASCII Art

Some coin flip ASCII art displayed in the Apps Menu was sourced from [asciiart.eu/video-games/pokemon](https://www.asciiart.eu/video-games/pokemon). All Pokémon characters and names are trademarks of **The Pokémon Company International**. This project is not affiliated with, sponsored by, or endorsed by The Pokémon Company. The art is used here solely for non-commercial, personal, educational purposes.

---

## Roadmap

| Version | Status | Feature |
|---|---|---|
| v1.0 | ✅ released | Clock, alarms, GIF on tap, buzzer, brightness tilt, config.ini |
| v1.1 | ✅ released | Scheduled animation (smile/sleep, configurable interval, 800 ms fade) |
| v1.2 | ✅ released | Carousel settings menu, countdown timer, WiFi toggle, manual time set |
| v1.3.0 | ✅ released | Full date editor, RTC persistence via SD log, animation priority fix, automation without WiFi |
| v1.4.0 | ✅ released | Emotion tilt GIF mode on upper-left tap (smile/sleep/sad/joy via IMU) |
| v1.4.1 | ✅ released | Bugfix: Fix RTC drift after long deep sleep in the event of an alarm set, allow time for NTP sync |
| v1.5.0 | ✅ released | Apps menu: math gate, Rock Paper Scissors, Rolling Dice, Flip a Coin, game sounds, DST-aware timezone |
| v2.0.0 | ✅ released | Analog clock view & low-power startup gate |
| v2.1.0 | ✅ released | Metronome app (60–240 BPM, hardware-timer accuracy, 2/4 3/4 4/4, beat dots); gyro shake/tilt trigger for RPS & Dice |
| v2.2.0 | ✅ released | Birthday Easter egg: `[birthdays]` in config.ini, Happy Birthday melody, `happybirthday.gif` for alarm & timer. Fixed Read/Write config.ini |
| v2.3.0 | ✅ released | PIN-protected web configuration UI — edit config, set RTC, reboot; WPA2 AP with boot-generated PIN |
| v2.4.0 | ✅ released | Tennis Letters game: Breakout-style ASCII game with tilt-controlled paddle and alphabet cycling |
| v2.5.0 | ✅ released | Letters Rain game: letters and modifiers fall in waves; catch the target letter (A→Z) with a gyro paddle while dodging wrong letters |
| v2.6.0 | ✅ released | Snake Letters game: classic snake with alphabet targets, distraction letters, and length modifiers |
| v2.6.1 | ✅ released | Bugfix: Clock editor touch zones re-derived from drawn geometry, fixing dead strips and drift between the HH/mm/date fields; Metronome BPM label right-aligned so digits grow without overlapping the "BPM" unit or the slider |
| v2.7.0 | ✅ released | Bingo! — on-device 1–90 number caller (tap/tilt to draw, cycle-and-reveal animation, call-history popup); web-served printable UK/housie ticket sheets at `/bingo`, linked from the Web Configuration page; same generator mirrored on the docs site at `/bingo.html` |
| v2.7.1 | ✅ released | WiFi configuration redesign — three-way `[wifi] mode = wifi\|ap\|off` (replaces the old on/off toggle) with a carousel sub-screen selector; non-blocking connect state machine with credential-rejection → automatic AP rescue and exponential backoff for unreachable networks (`WiFiMulti` removed); AP hotspot is now **open** and named `ESP32-Clock-XXXXXX` per device — the PIN authorises only the web UI's mutating actions; alarm always fires with a drift-warning overlay instead of the GIF when no time-sync source is available (AP/Off mode, or NTP timeout), and the 5-minute early-wake margin is skipped entirely outside WiFi mode |
| v2.7.2 | ✅ released | Three-stage CI/CD pipeline — compile validation against a pinned toolchain, an `FW_VERSION` guard that fails any PR reusing a released version, and automatic tag-and-release on `main` — plus a weekly canary that rebuilds against the latest upstream core and libraries. One shared tune engine now backs the apps menu and every game, fixing two tune bugs |
| v3.0.0 | ✅ released | **ESP32-S3 support** — one sketch, two boards, all hardware differences in `board_config.h`; storage abstraction that falls back from SD card to the S3's internal FFat partition (with a generated default `config.ini` on a virgin device); **internal-flash provisioning** — GIFs on the card are mirrored onto FFat at boot, so a board provisioned once from a card keeps its animations with the card removed; tilt-only games and emotion cycling hidden at runtime where no IMU answers; **swipe left/right to adjust brightness** on every board; atomic config writes (temp file + rename); AP SSID MAC read from eFuse instead of the not-yet-created softAP netif; missing-GIF paths reported instead of rendering a blank screen; **web file manager** at `/files` — browse, download, delete and upload on either storage backend, with a three-layer free-space guard; **dual-target CI and releases** — every release ships a binary set per board, built from one shared target definition |
| v3.1.0 | ✅ released | **USB Mode / mouse jiggler (S3 only)** — the board can present itself as a USB HID mouse and nudge the cursor at randomised intervals to keep a host awake; three-way persona (`HID` / `HID+Serial` / `Serial`) chosen from a carousel reached by long-pressing the analog clock, persisted as `[usb] mode` and applied on the next boot, since a composite USB descriptor cannot be swapped live; jiggling runs only while the smile GIF is open, starting 5 s after it opens; **hold BOOT through power-up** to force Serial-only for one boot, so a HID-only choice can never lock out reflashing. Requires **USB CDC On Boot = `Disabled`** on the S3 — the opposite of the C6 — because the sketch now brings its own CDC/HID interfaces up itself. Compiled out entirely on the C6, which has no USB-OTG peripheral. Also: a GIF that will not fit now names a disabled **PSRAM** build setting directly instead of blaming the asset size |
| v3.2.0 | ✅ released | **macroPad — ASCII art over USB (S3 only)** — the clock enumerates as a USB keyboard and types a stored text file into whatever window has focus, one keystroke at a time, so the mechanism is visible rather than magic. Ships with three `.art` samples (`ASCII_house`, `ASCII_hut`, `ASCII_penguin`) in `sd_card_root/scripts/`; drop a new file in `/scripts` and it appears in the menu, no toolchain involved. Also: the **mouse jiggler**'s return path is now a mirror of its outbound one — the same step magnitudes replayed backwards rather than a freshly randomised split — so host pointer acceleration applies equally to both legs and the cursor stops creeping over long sessions. Second item on the USB carousel; scripts live in `/scripts` on whichever storage backend is active, listed with no extension filter and created automatically at boot so the [file manager](#file-manager) always has an upload target. Tap a script for a **3-second countdown** — time to click into the target window, since the device cannot know what has focus — then a progress bar tracks position in the file and **tapping the screen stops it part-way**. Only the trailing line ending is stripped, so leading indentation survives intact for ASCII art. The keyboard registers on the same composite descriptor as the jiggler's mouse, so the HID personas now enumerate **mouse and keyboard** on one port; a `Serial`-only boot has no keyboard and says so instead of counting down to nothing. Compiled out entirely on the C6 |
| v3.3.0 | ✅ released | **ToneQuest** — a Simon-says tone-memory game, ported from the [Arduino original](https://github.com/andreimagic/ToneQuest_Game) where a joystick picked the directions and four LEDs echoed them. The joystick is now the IMU and the LEDs are four "sunset" domes rising from the screen edges, but the direction→tone table is the original one note for note (UP D4, DOWN C4, LEFT E4, RIGHT F4). Every game opens on a **bubble level**: hold the ball inside the centre ring for 700 ms and the round begins. Then watch the sequence play back — each step lights its edge as a semicircle that fades out like a setting sun — and roll the ball into the same walls in the same order, coming back near the centre between moves the way the original joystick sprang back. Level 1 is four moves and every level adds one, revealed as a prefix of one pattern drawn per game, so level N is always level N−1 plus one new move. There is no win state: the score *is* the level you reach, persisted as `[tonequest] high_score` and tunable via `start_moves` / `flash_ms` / `gap_ms` / `tilt_percent`. Sits between Bingo! and the sounds toggle. Unlike the other tilt games it does **not** hide where no accelerometer answers &mdash; it takes four-way **swipes** instead, with the ball flying to the wall it was sent to so the screen still reads the same, making it the first app here that swaps input method per board rather than disappearing |
| v3.3.1 | ✅ released | **Improvements** - Ensure GIFs and Scripts folders are created at Boot, allowing users to upload files from the Web interface on a fresh device; Exiting the configuration carousel items with a long-press will now Save and Exit directly to the Clock view |
| v3.3.2 | ✅ released | **Bugfix** - Fix boot panic in ensure_dir() when no storage is mounted |
| v3.4.0 | ✅ released | **KY-023 joystick (S3)** — an optional £2 analog joystick on the expansion header stands in for the IMU the S3 does not have, bringing **Tennis Letters**, **Letters Rain**, **Snake Letters** and **ToneQuest** back to that board. VRy/VRx on GPIO 9/10 (ADC1, so the WiFi radio cannot disturb them) and SW on GPIO 8, powered from 3V3. Opt-in via a new **Extra Games** toggle in the USB carousel, or `[joystick] extra_games` in `config.ini`: until it is on, no pin is claimed, no ADC is read and the four games stay hidden. The resting centre is measured at boot rather than assumed, and each half-travel is scaled against its own span, so an off-centre stick still reaches both walls. Two control schemes, both reusing the games' existing speeds — **direction** (push and it slides, what the tilt does today) and **position** (deflection sets and holds the object, what the bubble level does today) — selectable per paddle game with `paddle_mode`; Snake is four-way direction and ToneQuest is position on both axes, keeping its levelling gate, its tones and its scoring untouched. Tunable via `dead_zone_percent` / `edge_percent`, with `invert_x` / `invert_y` for a module mounted rotated. Left/right on the stick pages the apps carousel (with auto-repeat while held); the button enters the highlighted item, pauses and resumes Tennis Letters, Letters Rain and Snake Letters, and restarts a finished game. The C6 compiles none of it: `BOARD_HAS_JOYSTICK` is 0 there, so the setting does not exist rather than merely being hidden |
| v3.5.0 | ✅ released | **Snake Letters: Words mode** — a new mode carousel lets you choose Alphabet or Words; in Words, catch the missing letter in each configurable word, with a separate persisted high score. **Toolchain refresh and warning cleanup** — pins LVGL 9.6.0 and Arduino_GFX 1.6.8; updates deprecated LVGL configuration and object-flag APIs, and replaces the deprecated Node 20 Arduino CLI setup action with a pinned, checksum-verified CLI install. Clean builds report zero warnings on both boards. **Internal flash on the ESP32-C6** — the C6 gets the same SD-primary, FFat-fallback storage the S3 has. A new partition table (`partitions/esp32c6-ffat-8MB.csv`: one 3 MB app slot plus a 4.9 MB FFat partition) lets a C6 run without a card: GIFs and `config.ini` are mirrored from SD at boot, then used as fallback when the card is removed. Applied to the C6 build only; the S3 partition layout is unchanged. **Upgrading a C6 from v3.4.0 or earlier requires the `-full.bin`** — the `-app.bin` does not write the new table. SD-card settings and GIFs are untouched; a card inserted on first boot is mirrored to FFat. |
| v3.6.0 | ✅ released | **Letters Rain: Alphabet and Words modes** — entering Letters Rain now opens the same mode carousel as Snake Letters (arrows, swipe or joystick to page; tap or the button to play; hold or joystick up to go back). **Words** shows a whole word in the status bar — caught letters white, the next one cyan, the rest grey — and you catch its letters in order; every finished word plays the success tune and scores one, the list loops forever, and the game ends only on a missed target. New `[letter_rain]` keys `words` and `words_high_score`; `last_score` stays the Alphabet letter count. Decoys, modifiers, speed and paddle are unchanged. The mode carousel and the word-list parser are now shared by both games |
| v3.6.1 | ✅ released | **Fix: GIFs fail with "Not enough RAM" when an SD card is inserted** (#77) — on boards with internal flash, FFat stayed mounted next to the card for the whole session and held enough heap that the ESP32-C6 could show one GIF and then no more. It is now mounted only while the card is mirrored at boot, then released. `config.ini` is also no longer re-copied to internal flash on every boot: it is compared byte for byte and copied only when it changed, so the "Copying to internal flash" screen appears only when there is something to copy. Running without a card is unchanged. |
| v3.6.2 | ✅ released | **Letters Rain: scattered waves and continuous rain** — decoys now enter on staggered rows, and another decoy drops every three fall ticks. Decoys keep falling after the target is caught, making each new wave overlap the existing rain. A larger entity pool handles the busier field, while target selection and simultaneous catches are resolved consistently so wrong-letter catches still count as wrong. |
| v3.7.0 | ✅ released | **Tennis Letters: Easy and Hard modes** — Tennis now opens with a mode carousel. Easy keeps its fixed bounce; Hard aims the ball according to where it hits the paddle and adds spin from paddle movement, so the ball cannot be safely parked straight above the paddle. Each mode has its own persisted high score (`[tennis] high_score` and `hard_high_score`); the Apps carousel shows the better record. Existing config files remain compatible, and the shared paddle and speed settings are unchanged. |
| v3.8.0 | ✅ released | **Joystick mouse control (ESP32-S3 only)** — when a KY-023 joystick is enabled and a USB HID persona is active, the stick moves the host pointer while the smile GIF is open and its button left-clicks or drags. Pointer movement and clicks defer the automatic jiggler so it does not interrupt manual use. Configure it with `[joystick] mouse` and `mouse_speed` (1–40, default 8); C6 builds do not include USB HID. |
| v3.8.1 | ✅ released | **Joystick gamepad control (ESP32-S3 only)** — swipe left or right on the jiggler overlay to switch between mouse mode and USB gamepad mode. In gamepad mode, the KY-023 stick controls the host's left analog stick and its button maps to gamepad button A; the existing mouse mode remains available. |
| v3.9.0 | ✅ released | **Fighter Jet.** Tilt- or joystick-controlled aerial combat with IMU calibration, escalating enemy rounds, a persisted rounds-survived score and the Healing Force Shield. The shield restores health and absorbs damage while disabling fire and reducing speed; configure the game under `[fighterjet]`. |
| v3.9.1 | ✅ released | **Christmas Season.** December alarms and timers use `christmas.gif` and randomly selected Christmas tunes; birthday greetings take priority, and a missing seasonal GIF falls back to the regular alarm/timer animation. Set `[christmas] enabled = false` to disable it. |
| v3.10.0 | ✅ released | **Missing-GIF auto-heal.** The Files page now reports missing animation GIFs and provides a PIN-protected **Download Missing GIFs** action with live progress. On WiFi connect, the clock also checks for missing assets and makes one automatic download attempt after a short delay. Files download into the active SD or internal-flash storage, are written temporarily, and are renamed into place only after the download completes and the GIF header is verified. Existing files are skipped; automatic attempts are rate-limited. Downloads are unavailable in AP mode and require enough free memory and, for internal flash, storage space. |
| v3.11.0 | ✅ released | **Math. Right?** A quick-fire arithmetic game: a sum appears with an answer that is sometimes right and sometimes wrong — swipe right or left (or tilt on the C6, or push the KY-023 joystick on the S3) before the per-sum countdown runs out. One mistake or timeout ends the run. Easy (+ −) and Hard (adds × and ÷ from the times tables) keep separate best scores, saved once per game. Tune it under `[math]`, which is added to an existing `config.ini` automatically; it works on both boards and is never hidden. **Fix: ASCII art rendering.** The Rock Paper Scissors countdown and GO! hands and the Rolling Dice frames are now left-aligned inside their labels, so rows no longer shear sideways. |
| v3.11.1 | ✅ released | **Christmas changes** Christmas mode now runs from 7 December to 26 December inclusive, using two new constants, `XMAS_FIRST_DAY` and `XMAS_LAST_DAY`. From 27 December until 6 December the regular alarm and timer GIFs and beeps are used again. Every Christmas alarm or timer now starts with Jingle Bells. If there are more beep sequences, or you've set it to repeat until touched, the later passes pick a random tune that differs from the one before. |
| v4.0.0 | ✅ released | **ESP32-S3 Touch AMOLED 1.75C — a third, round board** (#88). CO5300 466×466 AMOLED, CST9217 touch, AXP2101 power chip, ES8311 speaker, ES7210 microphones and LittleFS storage, all behind `board_config.h` and `board_amoled_drivers.h`; CI builds and releases `-esp32s3-amoled175c-full.bin`, and the web flasher gains a board picker. **Round UI on true black:** home clock, analog clock, status, battery, editors, apps menu, USB menus and popups fill the circle; Metronome (BPM dial), ToneQuest (circular field) and Fighter Jet (3× view to the rim) are round-native; other games scale to the largest rectangle inside the circle. **Buttons:** BOOT = home (on the home clock: the Settings menu), hold BOOT = a scrolling **Settings menu** (Clock, Clock Face, Complications, Timer, Stopwatch, Alarm, WiFi, USB Options, Volume dial, Metronome, Guitar Tuner, Shortcuts, Flashlight); PWR = display on/off with rendering paused, hold PWR = **real power-off** with a "keep holding" countdown; BOOT+PWR = USB download mode. **Button shortcuts:** seven slots — PWR ×2 / ×3 with the screen off and on, BOOT ×2 / ×3, BOOT+PWR click — each set to one of 18 actions (time glance, analog, battery, timer start/stop, stopwatch, alarm on/off, mute, WiFi off/on, deep sleep, flashlight, metronome, tuner, volume, dice, coin, bingo, smile/jiggler, macroPad script) in *Settings → Shortcuts* or `[shortcuts]`. **Pocket-safe touch:** holds, not taps, on the home clock. **Analog home face:** the analog clock becomes a second face of the home screen with the same corners and indicators, switched by a hold on the upper-right quarter or *Settings → Clock Face* and saved as `[menu] clock_face`. **Complications:** battery %, the alarm bell and a mute icon (only while muted) in a strip above the centre, the date and the timer countdown below it, each on or off per face in *Settings → Complications*. **Charging indicator** (⚡, green / light blue) on the battery screen and complication. **Mute badge** at 12 o'clock for the mute shortcut; the Volume dial shows mute and toggles it with a tap on the speaker. **Settings menu**: the centred row grows, gets a rim and a soft glow. **Instant wake:** the panel is cleared to black before it goes dark and lit only once the current frame is drawn, so it never shows a stale time; drawing really stops while dark. **Touch:** a release debounce for the CST9217 and swipe guards on every tap / hold, so swipes no longer end as taps. **Timer with seconds** on a round editor (hour/minute rollers, seconds ring). **Guitar tuner** (YIN pitch detection on the mics) and an Apple-Watch-style **flashlight** (white / flashing / red, swipe, tilt-dimmed). **Cleaner speaker audio:** band-limited tone, 2 ms fades, amp warm-up, and the amp kept on in Metronome, ToneQuest, Math. Right? and Fighter Jet. **All boards:** "Deep sleep" wording; battery screen shows CPU / IMU / charger temperatures; analog clock redraws every second (fixes the late minute hand); Fighter Jet sounds after the GBC port (start, kill boom, hit crunch, round / shield jingles, game-over / new-best tunes) and a shield-deflect ping; scheduled animations only on the idle home clock, and the 21:00 close only closes the sleep GIF; low-battery shutdown countdown fix. Hand-written release highlights from `.github/release-notes/<version>.md`. |
| v4.1.0 | 🚀 new | **Waldo — a step-powered pet (AMOLED).** The QMI8658's hardware step counter counts with the screen off and through deep sleep; today's / yesterday's / lifetime steps in NVS; a steps complication and an adjustable daily goal (default 3,000). **Waldo (WaldoRF)**, a pixel-art robot whose face is a 1.47" LCD, opens with a BOOT click on the home clock: he hatches from a pod in a robot workshop after 1,000 steps, grows from baby to child (hat) to grown-up (explorer; a judo gi all day after a big step day), never dies. Hold left to feed him energy cells earned from steps, hold right to play a random game — Tennis, Rain, Snake, ToneQuest or Math (and come back to him), hold the top for his stats; tilt the device 45° for 1 s and he walks out of view, level it and he walks back. Needs (hungry, bored, sleepy, sick, too hot) as a bubble and a home complication, with a gentle chirp. Seasonal walks while you walk, Waldorf-style pastimes (knitting, drawing, blocks, guitar, drums, reading), Sinterklaas / Christmas / New Year's Eve in his room, a birthday party (cake, bunting, confetti) on the `[birthdays]` dates, nightcap and Zz at night, speech bubbles, milestones. A BOOT hold opens the Settings menu from any screen. |

## License

MIT — do whatever you like with it.