/*
 * qmi8658_pedo_test — QMI8658 step-counter bench test for the
 * Waveshare ESP32-S3-Touch-AMOLED-1.75C (serial output only, the screen stays dark)
 *
 *  Test 1: which QMI8658 is fitted — WHO_AM_I (0x00) and REVISION (0x01).
 *  Test 2: SensorLib's own qmi8658_pedometer example, unchanged in its sensor
 *          setup (6DOF, +-4 g, 112 Hz, the example's "debug profile",
 *          entry 1), run by the library code rather than the clock firmware.
 *
 * Every 2 s it prints the chip step count, the raw STEP_CNT registers and the
 * accelerometer magnitude (so a dead bus and a dead step engine can be told
 * apart). Walk around, or move it up and down at walking pace (1-2 Hz).
 *
 * Flash the app image at 0x10000: Waldo's progress (NVS) is kept. Flash the
 * clock's app image at 0x10000 again afterwards.
 *
 * Build: Arduino core 3.3.x, SensorLib 0.5.2, board "ESP32S3 Dev Module",
 * USB CDC as for the clock firmware.
 */
#include <Arduino.h>
#include <Wire.h>
#include <ImuDrv.hpp>            // SensorLib 0.5 API (as the example)

#define IMU_SDA   15      // shared bus with touch / AXP2101 (board_config.h)
#define IMU_SCL   14
#define IMU_ADDR  0x6B

SensorQMI8658 imu;

static uint8_t rd(uint8_t reg)
{
  Wire.beginTransmission(IMU_ADDR); Wire.write(reg);
  if (Wire.endTransmission(false) != 0) return 0xEE;
  if (Wire.requestFrom((uint16_t)IMU_ADDR, (uint8_t)1) != 1) return 0xEE;
  return Wire.read();
}

void setup()
{
  Serial.begin(115200);
  const uint32_t t0 = millis();
  while (!Serial && millis() - t0 < 4000) delay(10);   // don't hang without a monitor
  delay(500);
  Serial.println("\n=== QMI8658 step-counter test ===");

  // ---- Test 1: chip identity ----------------------------------------------
  Wire.begin(IMU_SDA, IMU_SCL, 400000);
  const uint8_t who = rd(0x00), rev = rd(0x01);
  Serial.printf("[TEST1] WHO_AM_I = 0x%02X (expect 0x05)   REVISION = 0x%02X\n", who, rev);
  Wire.end();

  // ---- Test 2: SensorLib's pedometer example --------------------------------
  if (!imu.begin(Wire, IMU_ADDR, IMU_SDA, IMU_SCL)) {
    Serial.println("[TEST2] imu.begin FAILED — check address / bus");
    return;
  }
  Serial.printf("[TEST2] chip id via SensorLib: 0x%02X\n", imu.getChipID());

  imu.configAccel(AccelFullScaleRange::FS_4G, 112.0f);
  imu.configGyro(GyroFullScaleRange::FS_1000_DPS, 112.0f);
  imu.enableAccel();
  imu.enableGyro();

  // The example's debug profile, verbatim: sample_cnt 50, peak2peak 80 mg,
  // peak 60 mg, time_up 400, time_low 8, entry 1, precision 0, sig_count 1
  const bool cfg_ok = imu.configPedometer(50, 80, 60, 400, 8, 1, 0, 1);
  Serial.printf("[TEST2] configPedometer: %s\n", cfg_ok ? "OK" : "FAIL");
  imu.resetStepCount();
  const bool ped_ok = imu.enablePedometer();         // no IRQ pin on this board: polled
  Serial.printf("[TEST2] enablePedometer: %s\n", ped_ok ? "OK" : "FAIL");

  Serial.println("[TEST2] register snapshot:");
  imu.dumpRegisters();
  Serial.println("[TEST2] walk now (or move it up/down at 1-2 Hz)...\n");
}

void loop()
{
  static uint32_t last = 0;
  static float lo = 99, hi = 0;
  imu.update();
  AccelerometerData a;
  if (imu.readAccel(a)) {
    const float g = sqrtf(a.mps2.x * a.mps2.x + a.mps2.y * a.mps2.y + a.mps2.z * a.mps2.z) / 9.80665f;
    lo = min(lo, g); hi = max(hi, g);
  }
  if (millis() - last >= 2000) {
    last = millis();
    const uint32_t steps = imu.getStepCount();
    // STEP_CNT_LOW / MID / HIGH = 0x5A..0x5C; STATUS1 0x2F; CTRL8 0x09
    Serial.printf("[STEPS] lib %lu | reg 5A..5C %02X %02X %02X | STATUS1 %02X CTRL8 %02X | |a| %d..%d mg\n",
                  (unsigned long)steps, rd(0x5A), rd(0x5B), rd(0x5C), rd(0x2F), rd(0x09),
                  (int)(lo * 1000), (int)(hi * 1000));
    lo = 99; hi = 0;
  }
  delay(10);
}
