#pragma once

#include "driver/gpio.h"
#include "sdkconfig.h"

namespace oracle::pins {

// INMP441 I2S Omnidirectional Microphone (I2S_NUM_0 RX)
inline constexpr gpio_num_t kMicSck = GPIO_NUM_39; // BCLK
inline constexpr gpio_num_t kMicWs  = GPIO_NUM_40; // LRCLK / WS
inline constexpr gpio_num_t kMicSd  = GPIO_NUM_21; // DOUT from mic -> ESP32 DIN

// NS4168 I2S Speaker / Amp (I2S_NUM_1 TX)
inline constexpr gpio_num_t kSpkBclk  = GPIO_NUM_2;  // BCLK
inline constexpr gpio_num_t kSpkLrclk = GPIO_NUM_1;  // LRCLK / WS
inline constexpr gpio_num_t kSpkDin   = GPIO_NUM_38; // ESP32 DOUT -> amp DIN

// Push-to-Talk Button (pulled high, active low on press)
inline constexpr gpio_num_t kButton = GPIO_NUM_4;

// Onboard WS2812 RGB LED (configurable via Kconfig, default GPIO 48)
inline constexpr gpio_num_t kRgbLed = static_cast<gpio_num_t>(CONFIG_ORACLE_RGB_LED_GPIO);

// External APA106 LED daisy chain (configurable via Kconfig, default GPIO 5; -1 to disable)
inline constexpr gpio_num_t kApa106Led =
    (CONFIG_ORACLE_APA106_GPIO >= 0) ? static_cast<gpio_num_t>(CONFIG_ORACLE_APA106_GPIO)
                                     : GPIO_NUM_NC;

// Battery Voltage Monitor (1S2P via 100k / 100k divider -> ADC1_CH9)
inline constexpr gpio_num_t kBatteryAdc = GPIO_NUM_10;

} // namespace oracle::pins
