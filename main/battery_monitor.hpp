#pragma once

#include <atomic>
#include <cstdint>

#include "driver/gpio.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_err.h"

namespace oracle {

struct BatteryReading {
    int voltage_mv = 0;  // Estimated battery voltage in millivolts
    int percent = -1;    // 0..100, or -1 if no battery detected (<2.0 V)
    bool valid = false;
};

class BatteryMonitor {
public:
    BatteryMonitor() = default;
    ~BatteryMonitor();

    BatteryMonitor(const BatteryMonitor&) = delete;
    BatteryMonitor& operator=(const BatteryMonitor&) = delete;

    esp_err_t init(gpio_num_t gpio);

    // Samples ADC1 (trimmed mean of 16 reads); reports live voltage and EMA-smoothed percentage.
    BatteryReading sample();

    // Thread-safe access to the latest cached reading.
    BatteryReading latest() const;

private:
    static int voltage_to_percent_1s(int mv);

    adc_oneshot_unit_handle_t adc_handle_ = nullptr;
    adc_cali_handle_t cali_handle_ = nullptr;
    adc_channel_t channel_ = ADC_CHANNEL_4;
    bool calibrated_ = false;
    bool initialized_ = false;

    float smoothed_pct_ = 0.0f;
    bool has_ema_ = false;

    std::atomic<int> latest_mv_{0};
    std::atomic<int> latest_pct_{-1};
    std::atomic<bool> latest_valid_{false};
};

} // namespace oracle
