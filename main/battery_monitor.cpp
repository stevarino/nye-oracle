#include "battery_monitor.hpp"

#include <algorithm>
#include <array>
#include <cmath>

#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

namespace oracle {

namespace {
constexpr const char* kTag = "battery";
constexpr adc_atten_t kAtten = ADC_ATTEN_DB_12;
constexpr size_t kSampleCount = 16;
constexpr uint32_t kSampleSpacingMs = 2; // 16 * 2 ms = 32 ms window to outlast WiFi TX bursts
constexpr float kEmaAlpha = 0.06f;       // Slow percentage smoothing (~33 s time constant @ 2 s period)

// Piecewise-linear 1S Li-ion / LiPo discharge curve (1S2P has identical voltage).
struct CurvePoint {
    int mv;
    int pct;
};
constexpr CurvePoint kLiIonCurve[] = {
    {4200, 100},
    {4100,  90},
    {4000,  80},
    {3920,  70},
    {3850,  60},
    {3800,  50},
    {3750,  40},
    {3700,  30},
    {3620,  20},
    {3500,  10},
    {3300,   3},
    {3200,   0},
};
} // namespace

BatteryMonitor::~BatteryMonitor() {
    if (cali_handle_ != nullptr) {
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
        adc_cali_delete_scheme_curve_fitting(cali_handle_);
#endif
        cali_handle_ = nullptr;
    }
    if (adc_handle_ != nullptr) {
        adc_oneshot_del_unit(adc_handle_);
        adc_handle_ = nullptr;
    }
}

esp_err_t BatteryMonitor::init(gpio_num_t gpio) {
    adc_unit_t unit = ADC_UNIT_1;
    esp_err_t err = adc_oneshot_io_to_channel(gpio, &unit, &channel_);
    if (err != ESP_OK || unit != ADC_UNIT_1) {
        ESP_LOGE(kTag, "GPIO %d is not a valid ADC1 pin (%s)",
                 static_cast<int>(gpio), esp_err_to_name(err));
        return ESP_ERR_INVALID_ARG;
    }

    adc_oneshot_unit_init_cfg_t unit_cfg{};
    unit_cfg.unit_id = unit;
    unit_cfg.ulp_mode = ADC_ULP_MODE_DISABLE;
    err = adc_oneshot_new_unit(&unit_cfg, &adc_handle_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "adc_oneshot_new_unit failed: %s", esp_err_to_name(err));
        return err;
    }

    adc_oneshot_chan_cfg_t chan_cfg{};
    chan_cfg.atten = kAtten;
    chan_cfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    err = adc_oneshot_config_channel(adc_handle_, channel_, &chan_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "adc_oneshot_config_channel failed: %s", esp_err_to_name(err));
        return err;
    }

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cali_cfg{};
    cali_cfg.unit_id = unit;
    cali_cfg.chan = channel_;
    cali_cfg.atten = kAtten;
    cali_cfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    if (adc_cali_create_scheme_curve_fitting(&cali_cfg, &cali_handle_) == ESP_OK) {
        calibrated_ = true;
    }
#endif

    initialized_ = true;
    const auto first = sample();
    ESP_LOGI(kTag, "Battery monitor ready on GPIO %d (ADC1_CH%d, %s, ratio=%.3fx) -> %.2f V (%d%%)",
             static_cast<int>(gpio),
             static_cast<int>(channel_),
             calibrated_ ? "eFuse calibrated" : "uncalibrated",
             static_cast<double>(CONFIG_ORACLE_BATTERY_DIVIDER_MILLI) / 1000.0,
             static_cast<double>(first.voltage_mv) / 1000.0,
             first.percent);
    return ESP_OK;
}

int BatteryMonitor::voltage_to_percent_1s(int mv) {
    if (mv < 2000) {
        return -1; // Divider disconnected or unpowered
    }
    if (mv >= kLiIonCurve[0].mv) {
        return 100;
    }
    constexpr size_t kCount = sizeof(kLiIonCurve) / sizeof(kLiIonCurve[0]);
    if (mv <= kLiIonCurve[kCount - 1].mv) {
        return 0;
    }
    for (size_t i = 0; i + 1 < kCount; ++i) {
        const auto& hi = kLiIonCurve[i];
        const auto& lo = kLiIonCurve[i + 1];
        if (mv <= hi.mv && mv >= lo.mv) {
            const int span_mv = hi.mv - lo.mv;
            const int span_pct = hi.pct - lo.pct;
            return lo.pct + ((mv - lo.mv) * span_pct + span_mv / 2) / span_mv;
        }
    }
    return 0;
}

BatteryReading BatteryMonitor::sample() {
    BatteryReading out{};
    if (!initialized_ || adc_handle_ == nullptr) {
        return out;
    }

    std::array<int, kSampleCount> samples{};
    size_t valid_count = 0;
    for (size_t i = 0; i < kSampleCount; ++i) {
        int raw = 0;
        // Dummy read first to settle the SAR ADC sample-and-hold cap through the 50 kOhm divider
        (void)adc_oneshot_read(adc_handle_, channel_, &raw);
        if (adc_oneshot_read(adc_handle_, channel_, &raw) == ESP_OK) {
            int pin_mv = 0;
            if (calibrated_ && cali_handle_ != nullptr) {
                adc_cali_raw_to_voltage(cali_handle_, raw, &pin_mv);
            } else {
                // Fallback linear approximation for 12-bit ADC at 12 dB attenuation (~3100 mV FS)
                pin_mv = (raw * 3100) / 4095;
            }
            samples[valid_count++] = pin_mv;
        }
        if (i + 1 < kSampleCount) {
            vTaskDelay(pdMS_TO_TICKS(kSampleSpacingMs));
        }
    }

    if (valid_count == 0) {
        return latest();
    }

    // Upper-middle band (50th-87th percentile): load bursts (WiFi TX / LEDs) only pull
    // battery voltage down, while dropping the top 12% rejects upward EMI spikes.
    std::sort(samples.begin(), samples.begin() + valid_count);
    const size_t lo = valid_count / 2;
    const size_t hi = std::max(lo + 1, valid_count - std::max<size_t>(1, valid_count / 8));
    int64_t sum = 0;
    size_t kept = 0;
    for (size_t i = lo; i < hi; ++i) {
        sum += samples[i];
        ++kept;
    }
    const int avg_pin_mv = static_cast<int>(sum / static_cast<int64_t>(kept));
    const float batt_mv = (static_cast<float>(avg_pin_mv) *
                           static_cast<float>(CONFIG_ORACLE_BATTERY_DIVIDER_MILLI)) / 1000.0f;

    out.voltage_mv = static_cast<int>(std::lround(batt_mv));

    const int raw_pct = voltage_to_percent_1s(out.voltage_mv);
    if (raw_pct < 0) {
        has_ema_ = false;
        out.percent = -1;
        out.valid = false;
    } else {
        if (!has_ema_ || (std::lround(smoothed_pct_) <= 0 && raw_pct > 0)) {
            // Snap immediately on first reading or when a battery is newly connected
            // after previously averaging 0%, avoiding false low-battery warnings.
            smoothed_pct_ = static_cast<float>(raw_pct);
            has_ema_ = true;
        } else {
            smoothed_pct_ = kEmaAlpha * static_cast<float>(raw_pct) + (1.0f - kEmaAlpha) * smoothed_pct_;
        }
        out.percent = std::clamp(static_cast<int>(std::lround(smoothed_pct_)), 0, 100);
        out.valid = true;
    }

    latest_mv_.store(out.voltage_mv);
    latest_pct_.store(out.percent);
    latest_valid_.store(out.valid);
    return out;
}

BatteryReading BatteryMonitor::latest() const {
    return BatteryReading{
        latest_mv_.load(),
        latest_pct_.load(),
        latest_valid_.load(),
    };
}

} // namespace oracle
