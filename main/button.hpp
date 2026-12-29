#pragma once

#include <cstdint>

#include "driver/gpio.h"
#include "esp_err.h"

namespace oracle {

class Button {
public:
    Button() = default;

    esp_err_t init(gpio_num_t gpio, uint32_t debounce_ms = 30);

    // Samples the GPIO and updates the debounced state; returns true if pressed.
    bool update();

    bool is_pressed() const { return stable_pressed_; }

private:
    gpio_num_t gpio_ = GPIO_NUM_NC;
    int64_t debounce_us_ = 30'000;
    bool last_raw_pressed_ = false;
    bool stable_pressed_ = false;
    int64_t last_change_us_ = 0;
};

} // namespace oracle
