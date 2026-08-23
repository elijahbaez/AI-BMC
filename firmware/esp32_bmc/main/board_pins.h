#ifndef AI_BMC_BOARD_PINS_H
#define AI_BMC_BOARD_PINS_H

#include "sdkconfig.h"

/* Phase 1: Core Power Control & HIL Loopback */
#define AIBMC_PIN_PWR_SW       CONFIG_AIBMC_GPIO_PWR_SW
#define AIBMC_PIN_VBUS_SENSE   CONFIG_AIBMC_GPIO_VBUS_SENSE
#define AIBMC_PIN_HIL_LOOPBACK CONFIG_AIBMC_GPIO_HIL_LOOPBACK

/*
 * Reserved Pin Map for Subsequent Phases (Freenove ESP32-S3-WROOM CAM safe GPIOs;
 * avoids USB OTG GPIO19/20, Octal PSRAM GPIO33-37, strapping GPIO0/3/45/46, RGB GPIO48):
 *   Phase 2 OneWire DS18B20 : GPIO 4
 *   Phase 2 I2C OLED        : SDA = GPIO 5, SCL = GPIO 6
 *   Phase 2 I2S INMP441     : BCLK = GPIO 7, WS = GPIO 15, DOUT = GPIO 16
 *   Phase 3 FPGA SPI (JA)   : CS_n = GPIO 10, MOSI = GPIO 11, MISO = GPIO 13,
 *                             SCLK = GPIO 12, DONE_IRQ = GPIO 21
 */

#endif /* AI_BMC_BOARD_PINS_H */
