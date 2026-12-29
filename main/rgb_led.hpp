#pragma once

#include <cstdint>

#include "driver/gpio.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_err.h"

namespace oracle {

class RgbLed {
public:
    RgbLed() = default;
    ~RgbLed();

    RgbLed(const RgbLed&) = delete;
    RgbLed& operator=(const RgbLed&) = delete;

    esp_err_t init(gpio_num_t gpio);
    esp_err_t set_color(uint8_t r, uint8_t g, uint8_t b);
    esp_err_t off() { return set_color(0, 0, 0); }

private:
    rmt_channel_handle_t tx_chan_ = nullptr;
    rmt_encoder_handle_t bytes_encoder_ = nullptr;
};

} // namespace oracle
