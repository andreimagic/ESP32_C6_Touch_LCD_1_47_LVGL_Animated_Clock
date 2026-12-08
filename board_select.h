/*
 * board_select.h — pick the board variant when the chip alone cannot tell.
 *
 * The ESP32-C6 and ESP32-S3 LCD boards are told apart automatically by
 * board_config.h from CONFIG_IDF_TARGET_*. The ESP32-S3-Touch-AMOLED-1.75C is
 * ALSO an ESP32-S3, so the compiler has no way to tell it from the S3 LCD
 * board. It has to be asked for, in one of two ways:
 *
 *   arduino-cli / CI / make
 *       Pass -DBOARD_AMOLED_175C=1 (board-targets.json does this through its
 *       "build-flags" field). Leave this file alone.
 *
 *   Arduino IDE
 *       The IDE has no field for extra compiler flags, so uncomment the line
 *       below, select "ESP32S3 Dev Module", and build. Comment it out again
 *       before building for the S3 LCD board — otherwise the LCD board gets an
 *       AMOLED image and boots to a black screen.
 */

#pragma once

// #define BOARD_AMOLED_175C 1
