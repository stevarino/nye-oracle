#include "rgb_led.hpp"

#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"

namespace oracle {

namespace {
constexpr const char* kTag = "rgb_led";
constexpr uint32_t kRmtResolutionHz = 10'000'000; // 10 MHz -> 100 ns per tick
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

esp_err_t RgbLed::init(gpio_num_t gpio) {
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

    // WS2812B timing at 100 ns/tick:
    //   Bit 0: 400 ns HIGH, 800 ns LOW
    //   Bit 1: 800 ns HIGH, 400 ns LOW
    rmt_bytes_encoder_config_t enc_cfg{};
    enc_cfg.bit0.level0 = 1;
    enc_cfg.bit0.duration0 = 4;
    enc_cfg.bit0.level1 = 0;
    enc_cfg.bit0.duration1 = 8;
    enc_cfg.bit1.level0 = 1;
    enc_cfg.bit1.duration0 = 8;
    enc_cfg.bit1.level1 = 0;
    enc_cfg.bit1.duration1 = 4;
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

    ESP_LOGI(kTag, "WS2812 RGB LED initialized on GPIO %d", static_cast<int>(gpio));
    return off();
}

esp_err_t RgbLed::set_color(uint8_t r, uint8_t g, uint8_t b) {
    if (tx_chan_ == nullptr || bytes_encoder_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    // WS2812B expects GRB byte order.
    const uint8_t grb[3] = {g, r, b};

    rmt_transmit_config_t tx_cfg{};
    tx_cfg.loop_count = 0;
    tx_cfg.flags.eot_level = 0;

    esp_err_t err = rmt_transmit(tx_chan_, bytes_encoder_, grb, sizeof(grb), &tx_cfg);
    if (err != ESP_OK) {
        return err;
    }

    err = rmt_tx_wait_all_done(tx_chan_, pdMS_TO_TICKS(100));
    if (err == ESP_OK) {
        // Hold line low >50 us to latch WS2812B frame.
        esp_rom_delay_us(60);
    }
    return err;
}

} // namespace oracle
