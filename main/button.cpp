#include "button.hpp"

#include "esp_log.h"
#include "esp_timer.h"

namespace oracle {

namespace {
constexpr const char* kTag = "button";
} // namespace

esp_err_t Button::init(gpio_num_t gpio, uint32_t debounce_ms) {
    gpio_ = gpio;
    debounce_us_ = static_cast<int64_t>(debounce_ms) * 1000;

    gpio_config_t cfg{};
    cfg.pin_bit_mask = (1ULL << static_cast<uint32_t>(gpio));
    cfg.mode = GPIO_MODE_INPUT;
    cfg.pull_up_en = GPIO_PULLUP_ENABLE;
    cfg.pull_down_en = GPIO_PULLDOWN_DISABLE;
    cfg.intr_type = GPIO_INTR_DISABLE;

    esp_err_t err = gpio_config(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "gpio_config(GPIO %d) failed: %s",
                 static_cast<int>(gpio), esp_err_to_name(err));
        return err;
    }

    const bool raw = (gpio_get_level(gpio_) == 0);
    last_raw_pressed_ = raw;
    stable_pressed_ = raw;
    last_change_us_ = esp_timer_get_time();

    ESP_LOGI(kTag, "Push-to-talk button initialized on GPIO %d (active-low, pull-up enabled)",
             static_cast<int>(gpio));
    return ESP_OK;
}

bool Button::update() {
    if (gpio_ == GPIO_NUM_NC) {
        return false;
    }
    const bool raw = (gpio_get_level(gpio_) == 0);
    const int64_t now = esp_timer_get_time();

    if (raw != last_raw_pressed_) {
        last_raw_pressed_ = raw;
        last_change_us_ = now;
    } else if ((now - last_change_us_) >= debounce_us_) {
        stable_pressed_ = raw;
    }

    return stable_pressed_;
}

} // namespace oracle
