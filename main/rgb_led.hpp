#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "driver/gpio.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace oracle {

enum class LedProtocol {
    kWs2812, // GRB byte order, ~800 kHz (400 ns / 800 ns)
    kApa106, // RGB byte order, ~585 kHz (350 ns / 1360 ns)
};

enum class LedMode : int {
    kOff = 0,       // Disconnected from Gemini -> LEDs off
    kIdle = 1,      // Connected to Gemini -> subtle idle glow
    kConnecting = 2,
    kRecording = 3, // Listening -> bright red throb
    kThinking = 4,  // Waiting -> faint red throb
    kPlaying = 5,   // Responding -> active character's configured color
    kError = 6,
};

class RgbLed {
public:
    static constexpr size_t kMaxLeds = 64;

    RgbLed() = default;
    ~RgbLed();

    RgbLed(const RgbLed&) = delete;
    RgbLed& operator=(const RgbLed&) = delete;

    esp_err_t init(gpio_num_t gpio, LedProtocol protocol = LedProtocol::kWs2812, size_t num_leds = 1);
    bool is_initialized() const { return tx_chan_ != nullptr && bytes_encoder_ != nullptr; }

    void set_count(size_t num_leds);
    size_t count() const { return num_leds_; }

    void set_pixel(size_t index, uint8_t r, uint8_t g, uint8_t b);
    void fill(uint8_t r, uint8_t g, uint8_t b);
    esp_err_t show();

    esp_err_t set_color(uint8_t r, uint8_t g, uint8_t b);
    esp_err_t off() { return set_color(0, 0, 0); }

private:
    rmt_channel_handle_t tx_chan_ = nullptr;
    rmt_encoder_handle_t bytes_encoder_ = nullptr;
    LedProtocol protocol_ = LedProtocol::kWs2812;
    size_t num_leds_ = 1;
    size_t prev_tx_leds_ = 1;
    std::vector<uint8_t> buf_;
};

// Lightweight Core 1 animation task for an external APA106 daisy chain.
class Apa106Animator {
public:
    Apa106Animator() = default;
    ~Apa106Animator();

    Apa106Animator(const Apa106Animator&) = delete;
    Apa106Animator& operator=(const Apa106Animator&) = delete;

    esp_err_t init(gpio_num_t gpio, size_t num_leds, int brightness_pct, bool idle_glow,
                   RgbLed* onboard_led = nullptr);
    void stop();

    void set_mode(LedMode mode);
    void set_response_color(uint8_t r, uint8_t g, uint8_t b);
    void update_settings(size_t num_leds, int brightness_pct, bool idle_glow);
    void trigger_low_battery_pulse();

private:
    static void task_entry(void* arg);
    void run_loop();
    void render_frame(uint32_t frame, LedMode mode, size_t count, int brightness_pct,
                      bool idle_glow, uint8_t& out_onboard_r, uint8_t& out_onboard_g,
                      uint8_t& out_onboard_b);

    RgbLed strip_;
    RgbLed* onboard_led_ = nullptr;
    SemaphoreHandle_t mutex_ = nullptr;
    TaskHandle_t task_ = nullptr;
    std::atomic<bool> stop_requested_{false};
    std::atomic<LedMode> mode_{LedMode::kOff};
    std::atomic<size_t> num_leds_{0};
    std::atomic<int> brightness_pct_{50};
    std::atomic<bool> idle_glow_{true};
    std::atomic<uint32_t> response_rgb_{0x0064FFu}; // Default blue
    std::atomic<int> low_batt_frames_{0};
};

} // namespace oracle
