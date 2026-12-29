#include "rgb_led.hpp"

#include <algorithm>
#include <cmath>

#include "esp_log.h"
#include "esp_rom_sys.h"

namespace oracle {

namespace {
constexpr const char* kTag = "rgb_led";
constexpr uint32_t kRmtResolutionHz = 20'000'000; // 20 MHz -> 50 ns per tick
constexpr float kTwoPi = 6.28318530718f;

uint8_t scale_u8(uint8_t val, int pct) {
    return static_cast<uint8_t>((static_cast<int>(val) * std::clamp(pct, 0, 100)) / 100);
}
} // namespace

RgbLed::~RgbLed() {
    if (tx_chan_ != nullptr) {
        rmt_disable(tx_chan_);
        rmt_del_channel(tx_chan_);
        tx_chan_ = nullptr;
    }
    if (bytes_encoder_ != nullptr) {
        rmt_del_encoder(bytes_encoder_);
        bytes_encoder_ = nullptr;
    }
}

esp_err_t RgbLed::init(gpio_num_t gpio, LedProtocol protocol, size_t num_leds) {
    protocol_ = protocol;
    num_leds_ = std::min(num_leds, kMaxLeds);
    prev_tx_leds_ = std::max<size_t>(num_leds_, 1);
    buf_.assign(kMaxLeds * 3, 0);

    rmt_tx_channel_config_t tx_cfg{};
    tx_cfg.gpio_num = gpio;
    tx_cfg.clk_src = RMT_CLK_SRC_DEFAULT;
    tx_cfg.resolution_hz = kRmtResolutionHz;
    tx_cfg.mem_block_symbols = 64;
    tx_cfg.trans_queue_depth = 4;

    esp_err_t err = rmt_new_tx_channel(&tx_cfg, &tx_chan_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "rmt_new_tx_channel(GPIO %d) failed: %s",
                 static_cast<int>(gpio), esp_err_to_name(err));
        return err;
    }

    // Timing at 20 MHz (50 ns/tick):
    //   WS2812B (~800 kHz):
    //     Bit 0: 400 ns HIGH (8 ticks),  800 ns LOW (16 ticks)
    //     Bit 1: 800 ns HIGH (16 ticks), 400 ns LOW (8 ticks)
    //   APA106 (~585 kHz):
    //     Bit 0: 350 ns HIGH (7 ticks),  1360 ns LOW (27 ticks)
    //     Bit 1: 1360 ns HIGH (27 ticks), 350 ns LOW (7 ticks)
    rmt_bytes_encoder_config_t enc_cfg{};
    enc_cfg.bit0.level0 = 1;
    enc_cfg.bit0.level1 = 0;
    enc_cfg.bit1.level0 = 1;
    enc_cfg.bit1.level1 = 0;
    if (protocol_ == LedProtocol::kApa106) {
        enc_cfg.bit0.duration0 = 7;
        enc_cfg.bit0.duration1 = 27;
        enc_cfg.bit1.duration0 = 27;
        enc_cfg.bit1.duration1 = 7;
    } else {
        enc_cfg.bit0.duration0 = 8;
        enc_cfg.bit0.duration1 = 16;
        enc_cfg.bit1.duration0 = 16;
        enc_cfg.bit1.duration1 = 8;
    }
    enc_cfg.flags.msb_first = 1;

    err = rmt_new_bytes_encoder(&enc_cfg, &bytes_encoder_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "rmt_new_bytes_encoder failed: %s", esp_err_to_name(err));
        return err;
    }

    err = rmt_enable(tx_chan_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "rmt_enable failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(kTag, "%s LED initialized on GPIO %d (%u LED%s)",
             protocol_ == LedProtocol::kApa106 ? "APA106" : "WS2812",
             static_cast<int>(gpio),
             static_cast<unsigned>(num_leds_),
             num_leds_ == 1 ? "" : "s");
    return off();
}

void RgbLed::set_count(size_t num_leds) {
    const size_t clamped = std::min(num_leds, kMaxLeds);
    if (clamped < num_leds_) {
        // Blank LEDs beyond the new count so old pixels don't stay stuck lit.
        for (size_t i = clamped; i < num_leds_; ++i) {
            set_pixel(i, 0, 0, 0);
        }
        prev_tx_leds_ = std::max(prev_tx_leds_, num_leds_);
    }
    num_leds_ = clamped;
}

void RgbLed::set_pixel(size_t index, uint8_t r, uint8_t g, uint8_t b) {
    if (index >= kMaxLeds || buf_.size() < kMaxLeds * 3) {
        return;
    }
    const size_t off = index * 3;
    if (protocol_ == LedProtocol::kApa106) {
        // APA106 expects RGB byte order.
        buf_[off + 0] = r;
        buf_[off + 1] = g;
        buf_[off + 2] = b;
    } else {
        // WS2812B expects GRB byte order.
        buf_[off + 0] = g;
        buf_[off + 1] = r;
        buf_[off + 2] = b;
    }
}

void RgbLed::fill(uint8_t r, uint8_t g, uint8_t b) {
    for (size_t i = 0; i < num_leds_; ++i) {
        set_pixel(i, r, g, b);
    }
}

esp_err_t RgbLed::show() {
    if (tx_chan_ == nullptr || bytes_encoder_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    const size_t tx_leds = std::max(num_leds_, prev_tx_leds_);
    if (tx_leds == 0) {
        return ESP_OK;
    }

    rmt_transmit_config_t tx_cfg{};
    tx_cfg.loop_count = 0;
    tx_cfg.flags.eot_level = 0;

    esp_err_t err = rmt_transmit(tx_chan_, bytes_encoder_, buf_.data(), tx_leds * 3, &tx_cfg);
    if (err != ESP_OK) {
        return err;
    }

    err = rmt_tx_wait_all_done(tx_chan_, pdMS_TO_TICKS(100));
    if (err == ESP_OK) {
        // Hold line low >50 us to latch WS2812B / APA106 frame.
        esp_rom_delay_us(80);
        prev_tx_leds_ = num_leds_;
    }
    return err;
}

esp_err_t RgbLed::set_color(uint8_t r, uint8_t g, uint8_t b) {
    fill(r, g, b);
    return show();
}

// ============================================================================
// Apa106Animator
// ============================================================================

Apa106Animator::~Apa106Animator() {
    stop();
    if (mutex_ != nullptr) {
        vSemaphoreDelete(mutex_);
        mutex_ = nullptr;
    }
}

esp_err_t Apa106Animator::init(gpio_num_t gpio, size_t num_leds, int brightness_pct,
                               bool idle_glow, RgbLed* onboard_led) {
    onboard_led_ = onboard_led;
    if (mutex_ == nullptr) {
        mutex_ = xSemaphoreCreateMutex();
    }

    num_leds_.store(std::min(num_leds, RgbLed::kMaxLeds));
    brightness_pct_.store(std::clamp(brightness_pct, 0, 100));
    idle_glow_.store(idle_glow);
    mode_.store(LedMode::kOff);

    if (gpio == GPIO_NUM_NC || static_cast<int>(gpio) < 0) {
        ESP_LOGI(kTag, "External APA106 strip disabled (GPIO=%d)", static_cast<int>(gpio));
    } else {
        esp_err_t err = strip_.init(gpio, LedProtocol::kApa106, num_leds_.load());
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "APA106 strip init failed on GPIO %d; continuing with onboard LED only",
                     static_cast<int>(gpio));
        }
    }

    if (!strip_.is_initialized() && (onboard_led_ == nullptr || !onboard_led_->is_initialized())) {
        return ESP_OK;
    }

    stop_requested_.store(false);
    // Low priority (2) on Core 1 so audio_play (9) and network tasks are never impacted.
    BaseType_t ok = xTaskCreatePinnedToCore(
        &Apa106Animator::task_entry, "apa106_anim", 3072, this, 2, &task_, 1);
    if (ok != pdPASS) {
        task_ = nullptr;
        ESP_LOGE(kTag, "Failed to start LED animation task");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void Apa106Animator::stop() {
    if (task_ != nullptr) {
        stop_requested_.store(true);
        for (int i = 0; i < 30 && task_ != nullptr; ++i) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    if (strip_.is_initialized()) {
        strip_.off();
    }
    if (onboard_led_ != nullptr && onboard_led_->is_initialized()) {
        onboard_led_->off();
    }
}

void Apa106Animator::set_mode(LedMode mode) {
    mode_.store(mode);
}

void Apa106Animator::set_response_color(uint8_t r, uint8_t g, uint8_t b) {
    const uint32_t packed = (static_cast<uint32_t>(r) << 16) |
                            (static_cast<uint32_t>(g) << 8) |
                            static_cast<uint32_t>(b);
    response_rgb_.store(packed);
}

void Apa106Animator::update_settings(size_t num_leds, int brightness_pct, bool idle_glow) {
    const size_t clamped_count = std::min(num_leds, RgbLed::kMaxLeds);
    num_leds_.store(clamped_count);
    brightness_pct_.store(std::clamp(brightness_pct, 0, 100));
    idle_glow_.store(idle_glow);
    if (strip_.is_initialized() && mutex_ != nullptr &&
        xSemaphoreTake(mutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
        strip_.set_count(clamped_count);
        if (clamped_count == 0) {
            strip_.show();
        }
        xSemaphoreGive(mutex_);
    }
}

void Apa106Animator::trigger_low_battery_pulse() {
    low_batt_frames_.store(10); // ~400 ms red heartbeat pulse
}

void Apa106Animator::task_entry(void* arg) {
    auto* self = static_cast<Apa106Animator*>(arg);
    self->run_loop();
}

void Apa106Animator::run_loop() {
    uint32_t frame = 0;
    while (!stop_requested_.load()) {
        const size_t count = num_leds_.load();
        const int bri = brightness_pct_.load();
        const bool idle_glow = idle_glow_.load();
        const LedMode mode = mode_.load();

        uint8_t ob_r = 0, ob_g = 0, ob_b = 0;

        if (mutex_ != nullptr && xSemaphoreTake(mutex_, pdMS_TO_TICKS(20)) == pdTRUE) {
            if (strip_.is_initialized() && strip_.count() != count) {
                strip_.set_count(count);
            }
            render_frame(frame, mode, count, bri, idle_glow, ob_r, ob_g, ob_b);
            if (strip_.is_initialized() && count > 0) {
                strip_.show();
            }
            if (onboard_led_ != nullptr && onboard_led_->is_initialized()) {
                onboard_led_->set_color(ob_r, ob_g, ob_b);
            }
            xSemaphoreGive(mutex_);
        }

        ++frame;
        vTaskDelay(pdMS_TO_TICKS(40)); // 25 FPS
    }

    if (strip_.is_initialized()) {
        strip_.off();
    }
    if (onboard_led_ != nullptr && onboard_led_->is_initialized()) {
        onboard_led_->off();
    }
    task_ = nullptr;
    vTaskDelete(nullptr);
}

void Apa106Animator::render_frame(uint32_t frame, LedMode mode, size_t count,
                                  int brightness_pct, bool idle_glow,
                                  uint8_t& out_onboard_r, uint8_t& out_onboard_g,
                                  uint8_t& out_onboard_b) {
    out_onboard_r = 0;
    out_onboard_g = 0;
    out_onboard_b = 0;

    // Low-battery red pulse override while idle or off
    int lb = low_batt_frames_.load();
    if (lb > 0 && (mode == LedMode::kIdle || mode == LedMode::kOff)) {
        low_batt_frames_.store(lb - 1);
        const float env = std::sin((static_cast<float>(lb) / 10.0f) * 3.14159265f);
        const uint8_t r = scale_u8(static_cast<uint8_t>(220.0f * env), brightness_pct);
        if (count > 0) strip_.fill(r, 0, 0);
        out_onboard_r = static_cast<uint8_t>(40.0f * env);
        return;
    }

    const float t = static_cast<float>(frame) * 0.04f; // seconds

    switch (mode) {
        case LedMode::kOff: {
            if (count > 0) strip_.fill(0, 0, 0);
            break;
        }

        case LedMode::kIdle: {
            if (!idle_glow || brightness_pct <= 0) {
                if (count > 0) strip_.fill(0, 0, 0);
                return;
            }
            // Subtle, slow mystical indigo-to-gold breathing shimmer (only when Gemini is connected)
            for (size_t i = 0; i < count; ++i) {
                const float phase = t * 0.9f + static_cast<float>(i) * (kTwoPi / std::max<size_t>(count, 1));
                const float breath = 0.25f + 0.75f * (0.5f + 0.5f * std::sin(phase));
                const float warm = 0.5f + 0.5f * std::sin(t * 0.35f + static_cast<float>(i) * 0.5f);
                const uint8_t r = scale_u8(static_cast<uint8_t>((35.0f + 55.0f * warm) * breath), brightness_pct);
                const uint8_t g = scale_u8(static_cast<uint8_t>((12.0f + 32.0f * warm) * breath), brightness_pct);
                const uint8_t b = scale_u8(static_cast<uint8_t>((75.0f - 45.0f * warm) * breath), brightness_pct);
                strip_.set_pixel(i, r, g, b);
            }
            break;
        }

        case LedMode::kConnecting: {
            // Warm amber breathing pulse
            const float pulse = 0.25f + 0.75f * (0.5f + 0.5f * std::sin(t * 4.5f));
            const uint8_t r = scale_u8(static_cast<uint8_t>(255.0f * pulse), brightness_pct);
            const uint8_t g = scale_u8(static_cast<uint8_t>(140.0f * pulse), brightness_pct);
            if (count > 0) strip_.fill(r, g, 0);
            out_onboard_r = static_cast<uint8_t>(48.0f * pulse);
            out_onboard_g = static_cast<uint8_t>(26.0f * pulse);
            break;
        }

        case LedMode::kRecording: {
            // Listening mode: mid-intensity white throb
            const float throb = 0.25f + 0.35f * (0.5f + 0.5f * std::sin(t * 7.0f));
            const uint8_t v = scale_u8(static_cast<uint8_t>(255.0f * throb), brightness_pct);
            if (count > 0) strip_.fill(v, v, v);
            const uint8_t ob = static_cast<uint8_t>(55.0f * throb);
            out_onboard_r = ob;
            out_onboard_g = ob;
            out_onboard_b = ob;
            break;
        }

        case LedMode::kThinking: {
            // Waiting mode: low-intensity white throb
            const float throb = 0.05f + 0.13f * (0.5f + 0.5f * std::sin(t * 4.0f));
            const uint8_t v = scale_u8(static_cast<uint8_t>(255.0f * throb), brightness_pct);
            if (count > 0) strip_.fill(v, v, v);
            const uint8_t ob = static_cast<uint8_t>(45.0f * throb);
            out_onboard_r = ob;
            out_onboard_g = ob;
            out_onboard_b = ob;
            break;
        }

        case LedMode::kPlaying: {
            // Responding mode: shimmer/pulse in the active character's chosen color
            const uint32_t packed = response_rgb_.load();
            const float base_r = static_cast<float>((packed >> 16) & 0xFFu);
            const float base_g = static_cast<float>((packed >> 8) & 0xFFu);
            const float base_b = static_cast<float>(packed & 0xFFu);

            for (size_t i = 0; i < count; ++i) {
                const float w1 = 0.5f + 0.5f * std::sin(t * 7.5f + static_cast<float>(i) * 1.25f);
                const float w2 = 0.5f + 0.5f * std::sin(t * 4.3f - static_cast<float>(i) * 0.75f);
                const float energy = 0.35f + 0.65f * (0.6f * w1 + 0.4f * w2);
                const uint8_t r = scale_u8(static_cast<uint8_t>(base_r * energy), brightness_pct);
                const uint8_t g = scale_u8(static_cast<uint8_t>(base_g * energy), brightness_pct);
                const uint8_t b = scale_u8(static_cast<uint8_t>(base_b * energy), brightness_pct);
                strip_.set_pixel(i, r, g, b);
            }
            const float ob_energy = 0.55f + 0.45f * (0.5f + 0.5f * std::sin(t * 6.5f));
            out_onboard_r = static_cast<uint8_t>((base_r * 0.30f) * ob_energy);
            out_onboard_g = static_cast<uint8_t>((base_g * 0.30f) * ob_energy);
            out_onboard_b = static_cast<uint8_t>((base_b * 0.30f) * ob_energy);
            break;
        }

        case LedMode::kError:
        default: {
            // Fast red alert pulse
            const float blink = (frame % 6 < 3) ? 1.0f : 0.15f;
            const uint8_t r = scale_u8(static_cast<uint8_t>(255.0f * blink), brightness_pct);
            if (count > 0) strip_.fill(r, 0, 0);
            out_onboard_r = static_cast<uint8_t>(80.0f * blink);
            break;
        }
    }
}

} // namespace oracle
