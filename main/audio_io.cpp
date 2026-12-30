#include "audio_io.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "pins.hpp"
#include "sdkconfig.h"

namespace oracle {

namespace {
constexpr const char* kTag = "audio_io";
constexpr size_t kMicChunkSamples = 256;          // 16 ms @ 16 kHz
constexpr size_t kTxChunkSamples = 512;           // ~21.3 ms @ 24 kHz
constexpr size_t kWarmupSamples = 1920;           // 120 ms INMP441 wake-up settle discard (typ 83 ms)
constexpr size_t kFadeSamples = 120;              // 5 ms fade-in @ 24 kHz
constexpr size_t kFallbackSeconds = 2;
constexpr size_t kPlayRingPsramSamples = 262144;  // 512 KB (~10.9 s @ 24 kHz)
constexpr size_t kPlayRingFallbackSamples = 16384;// 32 KB (~0.68 s @ 24 kHz)
constexpr size_t kTxDmaDescNum = 8;
constexpr size_t kTxDmaFrameNum = 512;
constexpr float kDcBlockCoeff = 0.995f;
} // namespace

AudioIO::~AudioIO() {
    finish_stream_playback(true);

    if (rx_chan_ != nullptr) {
        if (rx_enabled_) {
            i2s_channel_disable(rx_chan_);
        }
        i2s_del_channel(rx_chan_);
        rx_chan_ = nullptr;
    }
    if (tx_chan_ != nullptr) {
        if (tx_enabled_) {
            i2s_channel_disable(tx_chan_);
        }
        i2s_del_channel(tx_chan_);
        tx_chan_ = nullptr;
    }
    if (record_buf_ != nullptr) {
        heap_caps_free(record_buf_);
        record_buf_ = nullptr;
    }
    if (play_ring_ != nullptr) {
        heap_caps_free(play_ring_);
        play_ring_ = nullptr;
    }
    if (play_mutex_ != nullptr) {
        vSemaphoreDelete(play_mutex_);
        play_mutex_ = nullptr;
    }
    if (play_done_sem_ != nullptr) {
        vSemaphoreDelete(play_done_sem_);
        play_done_sem_ = nullptr;
    }
}

esp_err_t AudioIO::init() {
    play_mutex_ = xSemaphoreCreateMutex();
    play_done_sem_ = xSemaphoreCreateBinary();
    if (play_mutex_ == nullptr || play_done_sem_ == nullptr) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = allocate_buffers();
    if (err != ESP_OK) {
        return err;
    }
    err = init_microphone();
    if (err != ESP_OK) {
        return err;
    }
    err = init_speaker();
    if (err != ESP_OK) {
        return err;
    }
    return ESP_OK;
}

esp_err_t AudioIO::allocate_buffers() {
    // 1. Recording buffer (16 kHz mono)
    const size_t desired_samples =
        static_cast<size_t>(CONFIG_ORACLE_MAX_RECORD_SECONDS) * kMicSampleRateHz;
    const size_t desired_bytes = desired_samples * sizeof(int16_t);

    record_buf_ = static_cast<int16_t*>(
        heap_caps_malloc(desired_bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (record_buf_ != nullptr) {
        max_samples_ = desired_samples;
        ESP_LOGI(kTag, "Allocated %u KB mic buffer in PSRAM (max %d s @ %lu Hz)",
                 static_cast<unsigned>(desired_bytes / 1024),
                 CONFIG_ORACLE_MAX_RECORD_SECONDS,
                 static_cast<unsigned long>(kMicSampleRateHz));
    } else {
        const size_t fallback_samples = kFallbackSeconds * kMicSampleRateHz;
        const size_t fallback_bytes = fallback_samples * sizeof(int16_t);
        record_buf_ = static_cast<int16_t*>(
            heap_caps_malloc(fallback_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (record_buf_ == nullptr) {
            ESP_LOGE(kTag, "Failed to allocate audio recording buffer");
            return ESP_ERR_NO_MEM;
        }
        max_samples_ = fallback_samples;
        ESP_LOGW(kTag, "PSRAM unavailable; allocated %u KB fallback mic buffer",
                 static_cast<unsigned>(fallback_bytes / 1024));
    }

    // 2. Playback jitter ring buffer (24 kHz mono)
    play_ring_ = static_cast<int16_t*>(
        heap_caps_malloc(kPlayRingPsramSamples * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (play_ring_ != nullptr) {
        play_ring_cap_ = kPlayRingPsramSamples;
        ESP_LOGI(kTag, "Allocated %u KB playback jitter buffer in PSRAM (~%.1f s @ %lu Hz)",
                 static_cast<unsigned>((play_ring_cap_ * sizeof(int16_t)) / 1024),
                 static_cast<double>(play_ring_cap_) / static_cast<double>(kSpkSampleRateHz),
                 static_cast<unsigned long>(kSpkSampleRateHz));
    } else {
        play_ring_ = static_cast<int16_t*>(
            heap_caps_malloc(kPlayRingFallbackSamples * sizeof(int16_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        if (play_ring_ == nullptr) {
            ESP_LOGE(kTag, "Failed to allocate playback jitter buffer");
            return ESP_ERR_NO_MEM;
        }
        play_ring_cap_ = kPlayRingFallbackSamples;
    }

    return ESP_OK;
}

esp_err_t AudioIO::init_microphone() {
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = 12; // ~384 ms DMA cushion during WiFi streaming
    chan_cfg.dma_frame_num = 512;

    esp_err_t err = i2s_new_channel(&chan_cfg, nullptr, &rx_chan_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "i2s_new_channel(RX) failed: %s", esp_err_to_name(err));
        return err;
    }

    i2s_std_config_t std_cfg{};
    std_cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(kMicSampleRateHz);
    std_cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
        I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO);
#if CONFIG_ORACLE_MIC_CHANNEL_LEFT
    std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_LEFT;
#else
    std_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_RIGHT;
#endif
    std_cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    std_cfg.gpio_cfg.bclk = pins::kMicSck;
    std_cfg.gpio_cfg.ws = pins::kMicWs;
    std_cfg.gpio_cfg.dout = I2S_GPIO_UNUSED;
    std_cfg.gpio_cfg.din = pins::kMicSd;

    err = i2s_channel_init_std_mode(rx_chan_, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "i2s_channel_init_std_mode(RX) failed: %s", esp_err_to_name(err));
        return err;
    }

    gpio_set_pull_mode(pins::kMicSd, GPIO_PULLDOWN_ONLY);

    ESP_LOGI(kTag, "INMP441 mic ready on I2S0 @ %lu Hz (SCK=%d, WS=%d, SD=%d, slot=%s)",
             static_cast<unsigned long>(kMicSampleRateHz),
             static_cast<int>(pins::kMicSck),
             static_cast<int>(pins::kMicWs),
             static_cast<int>(pins::kMicSd),
             CONFIG_ORACLE_MIC_CHANNEL_LEFT ? "LEFT" : "RIGHT");
    return ESP_OK;
}

esp_err_t AudioIO::init_speaker() {
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    chan_cfg.dma_desc_num = kTxDmaDescNum;
    chan_cfg.dma_frame_num = kTxDmaFrameNum;
    chan_cfg.auto_clear = true;

    esp_err_t err = i2s_new_channel(&chan_cfg, &tx_chan_, nullptr);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "i2s_new_channel(TX) failed: %s", esp_err_to_name(err));
        return err;
    }

    i2s_std_config_t std_cfg{};
    std_cfg.clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(kSpkSampleRateHz);
    std_cfg.slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(
        I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO);
    // 32-bit slots + 32-bit WS (50% duty) => BCK = 64 * 24 kHz = 1.536 MHz,
    // satisfying PCM5102A's >=1.024 MHz internal PLL floor (with SCK tied to GND)
    // while keeping 16-bit PCM sample buffers and full NS4168 compatibility.
    std_cfg.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
    std_cfg.slot_cfg.ws_width = I2S_SLOT_BIT_WIDTH_32BIT;
    std_cfg.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    std_cfg.gpio_cfg.bclk = pins::kSpkBclk;
    std_cfg.gpio_cfg.ws = pins::kSpkLrclk;
    std_cfg.gpio_cfg.dout = pins::kSpkDin;
    std_cfg.gpio_cfg.din = I2S_GPIO_UNUSED;

    err = i2s_channel_init_std_mode(tx_chan_, &std_cfg);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "i2s_channel_init_std_mode(TX) failed: %s", esp_err_to_name(err));
        return err;
    }

    ESP_LOGI(kTag, "I2S DAC/speaker ready on I2S1 @ %lu Hz (64*Fs BCK=%d, LCK=%d, DIN=%d)",
             static_cast<unsigned long>(kSpkSampleRateHz),
             static_cast<int>(pins::kSpkBclk),
             static_cast<int>(pins::kSpkLrclk),
             static_cast<int>(pins::kSpkDin));
    return ESP_OK;
}

int32_t AudioIO::sanitize_inmp441_sample(int32_t raw_val, bool& repaired) {
    uint32_t u = static_cast<uint32_t>(raw_val) & 0xFFFFFF00u;
    if ((u & 0xC0000000u) == 0x40000000u) {
        u |= 0x80000000u;
        repaired = true;
    } else {
        repaired = false;
    }
    return static_cast<int32_t>(u);
}

esp_err_t AudioIO::start_recording(int gain_shift) {
    if (rx_chan_ == nullptr || record_buf_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    gain_shift = std::clamp(gain_shift, 8, 16);
    recorded_samples_ = 0;
    stats_ = CaptureStats{};
    sum_squares_ = 0;
    dc_prev_x_ = 0.0f;
    dc_prev_y_ = 0.0f;

    esp_err_t err = i2s_channel_enable(rx_chan_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "i2s_channel_enable(RX) failed: %s", esp_err_to_name(err));
        return err;
    }
    rx_enabled_ = true;

    int32_t raw[kMicChunkSamples];
    size_t discarded = 0;
    while (discarded < kWarmupSamples) {
        size_t bytes_read = 0;
        if (i2s_channel_read(rx_chan_, raw, sizeof(raw), &bytes_read, pdMS_TO_TICKS(100)) != ESP_OK) {
            break;
        }
        const size_t n = bytes_read / sizeof(int32_t);
        for (size_t i = 0; i < n; ++i) {
            bool repaired = false;
            const int32_t clean_raw = sanitize_inmp441_sample(raw[i], repaired);
            const float x = static_cast<float>(clean_raw >> gain_shift);
            const float y = x - dc_prev_x_ + kDcBlockCoeff * dc_prev_y_;
            dc_prev_x_ = x;
            dc_prev_y_ = y;
        }
        discarded += n;
    }

    return ESP_OK;
}

esp_err_t AudioIO::read_mic_chunk(int16_t* out_pcm, size_t max_out, size_t& out_count, int gain_shift) {
    out_count = 0;
    if (!rx_enabled_ || record_buf_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    gain_shift = std::clamp(gain_shift, 8, 16);

    const size_t request_samples =
        (out_pcm != nullptr && max_out > 0) ? std::min(max_out, kMicChunkSamples) : kMicChunkSamples;

    int32_t raw[kMicChunkSamples];
    size_t bytes_read = 0;
    esp_err_t err = i2s_channel_read(
        rx_chan_, raw, request_samples * sizeof(int32_t), &bytes_read, pdMS_TO_TICKS(100));
    if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
        ESP_LOGW(kTag, "i2s_channel_read warning: %s", esp_err_to_name(err));
        return err;
    }

    const size_t samples_read = bytes_read / sizeof(int32_t);
    for (size_t i = 0; i < samples_read; ++i) {
        bool repaired = false;
        const int32_t clean_raw = sanitize_inmp441_sample(raw[i], repaired);
        if (repaired) {
            ++stats_.msb_repaired;
        }

        const float x = static_cast<float>(clean_raw >> gain_shift);
        const float y = x - dc_prev_x_ + kDcBlockCoeff * dc_prev_y_;
        dc_prev_x_ = x;
        dc_prev_y_ = y;

        int32_t rounded = static_cast<int32_t>(std::lround(y));
        if (rounded > 32767 || rounded < -32768) {
            ++stats_.clipped_samples;
            rounded = std::clamp<int32_t>(rounded, -32768, 32767);
        }
        const int16_t sample = static_cast<int16_t>(rounded);

        if (out_pcm != nullptr && out_count < max_out) {
            out_pcm[out_count++] = sample;
        }
        if (recorded_samples_ < max_samples_) {
            record_buf_[recorded_samples_++] = sample;
        }

        const int16_t abs_val = static_cast<int16_t>(std::min<int32_t>(std::abs(rounded), 32767));
        if (abs_val > stats_.peak) {
            stats_.peak = abs_val;
        }
        sum_squares_ += static_cast<uint64_t>(rounded) * static_cast<uint64_t>(rounded);
        ++stats_.samples;
    }

    return ESP_OK;
}

esp_err_t AudioIO::stop_recording() {
    if (rx_enabled_ && rx_chan_ != nullptr) {
        esp_err_t err = i2s_channel_disable(rx_chan_);
        rx_enabled_ = false;
        stats_.duration_ms = static_cast<uint32_t>((stats_.samples * 1000ULL) / kMicSampleRateHz);
        if (stats_.samples > 0) {
            stats_.rms = static_cast<int16_t>(
                std::sqrt(static_cast<double>(sum_squares_) / static_cast<double>(stats_.samples)));
        }
        return err;
    }
    return ESP_OK;
}

esp_err_t AudioIO::start_stream_playback(int volume_pct, uint32_t prebuffer_ms) {
    if (play_ring_ == nullptr || play_mutex_ == nullptr || play_done_sem_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    if (play_task_ != nullptr) {
        finish_stream_playback(true);
    }

    xSemaphoreTake(play_mutex_, portMAX_DELAY);
    play_ring_read_ = 0;
    play_ring_write_ = 0;
    play_ring_count_ = 0;
    xSemaphoreGive(play_mutex_);

    // Clear any stale semaphore token
    xSemaphoreTake(play_done_sem_, 0);

    stream_volume_pct_.store(std::clamp(volume_pct, 0, 100));
    stream_prebuffer_samples_ = std::min<size_t>(
        (static_cast<size_t>(kSpkSampleRateHz) * prebuffer_ms) / 1000,
        play_ring_cap_ / 2);
    stream_finished_.store(false);
    stream_abort_.store(false);
    stream_underruns_.store(0);

    // Pin I2S speaker playback task to Core 1 at priority 9 (above MicroLink's
    // ml_wg_mgr at prio 7) so WiFi/TLS/WireGuard never starve I2S DMA.
    BaseType_t ok = xTaskCreatePinnedToCore(
        &AudioIO::playback_task_entry, "audio_play", 4096, this, 9, &play_task_, 1);
    if (ok != pdPASS) {
        play_task_ = nullptr;
        ESP_LOGE(kTag, "Failed to create Core 1 playback task");
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void AudioIO::set_stream_volume(int volume_pct) {
    stream_volume_pct_.store(std::clamp(volume_pct, 0, 100));
}

esp_err_t AudioIO::push_stream_pcm(const int16_t* mono_24k, size_t sample_count) {
    if (play_ring_ == nullptr || play_task_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    if (mono_24k == nullptr || sample_count == 0) {
        return ESP_OK;
    }

    size_t offset = 0;
    while (offset < sample_count && !stream_abort_.load()) {
        size_t pushed = 0;
        if (xSemaphoreTake(play_mutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
            const size_t free_space = play_ring_cap_ - play_ring_count_;
            const size_t to_copy = std::min(free_space, sample_count - offset);
            if (to_copy > 0) {
                const size_t first = std::min(to_copy, play_ring_cap_ - play_ring_write_);
                std::memcpy(play_ring_ + play_ring_write_, mono_24k + offset, first * sizeof(int16_t));
                if (to_copy > first) {
                    std::memcpy(play_ring_, mono_24k + offset + first, (to_copy - first) * sizeof(int16_t));
                }
                play_ring_write_ = (play_ring_write_ + to_copy) % play_ring_cap_;
                play_ring_count_ += to_copy;
                pushed = to_copy;
            }
            xSemaphoreGive(play_mutex_);
        }

        offset += pushed;
        if (offset < sample_count) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }

    return ESP_OK;
}

esp_err_t AudioIO::finish_stream_playback(bool abort_immediately,
                                          const std::function<bool()>& should_abort) {
    if (play_task_ == nullptr) {
        return ESP_OK;
    }
    if (abort_immediately) {
        stream_abort_.store(true);
    }
    stream_finished_.store(true);

    // Wait for Core 1 playback task to finish draining & shut down I2S TX cleanly.
    while (xSemaphoreTake(play_done_sem_, pdMS_TO_TICKS(20)) != pdTRUE) {
        if (should_abort && should_abort()) {
            stream_abort_.store(true);
        }
    }
    play_task_ = nullptr;
    return ESP_OK;
}

void AudioIO::playback_task_entry(void* arg) {
    static_cast<AudioIO*>(arg)->run_playback_task();
}

void AudioIO::run_playback_task() {
    // 1. Pre-buffer jitter cushion before starting I2S clock so WiFi jitter won't starve DMA.
    while (!stream_abort_.load()) {
        size_t buffered = 0;
        if (xSemaphoreTake(play_mutex_, pdMS_TO_TICKS(20)) == pdTRUE) {
            buffered = play_ring_count_;
            xSemaphoreGive(play_mutex_);
        }
        if (buffered >= stream_prebuffer_samples_ || stream_finished_.load()) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }

    bool started = false;
    bool rebuffering = false;
    // If an underrun ever occurs mid-utterance, rebuild a 350 ms cushion before
    // resuming so one network hiccup doesn't turn into rapid micro-stutters.
    const size_t rebuffer_target = std::min<size_t>(
        (static_cast<size_t>(kSpkSampleRateHz) * 350) / 1000,
        stream_prebuffer_samples_);
    int16_t local_chunk[kTxChunkSamples];

    while (!stream_abort_.load()) {
        size_t popped = 0;
        if (xSemaphoreTake(play_mutex_, pdMS_TO_TICKS(20)) == pdTRUE) {
            if (rebuffering && !stream_finished_.load() && play_ring_count_ < rebuffer_target) {
                popped = 0;
            } else {
                if (rebuffering && play_ring_count_ > 0) {
                    rebuffering = false;
                    playback_samples_written_ = 0; // Soft 5 ms fade-in on resume (no click)
                }
                popped = std::min(kTxChunkSamples, play_ring_count_);
                if (popped > 0) {
                    const size_t first = std::min(popped, play_ring_cap_ - play_ring_read_);
                    std::memcpy(local_chunk, play_ring_ + play_ring_read_, first * sizeof(int16_t));
                    if (popped > first) {
                        std::memcpy(local_chunk + first, play_ring_, (popped - first) * sizeof(int16_t));
                    }
                    play_ring_read_ = (play_ring_read_ + popped) % play_ring_cap_;
                    play_ring_count_ -= popped;
                }
            }
            xSemaphoreGive(play_mutex_);
        }

        if (popped > 0) {
            if (!started) {
                if (begin_playback() != ESP_OK) {
                    break;
                }
                started = true;
            }
            if (write_playback_pcm(local_chunk, popped, stream_volume_pct_.load()) != ESP_OK) {
                break;
            }
        } else {
            if (stream_finished_.load()) {
                break;
            }
            if (started) {
                if (!rebuffering) {
                    rebuffering = true;
                }
                stream_underruns_.fetch_add(1);
                // Write a short silent frame while re-building jitter cushion
                std::memset(local_chunk, 0, sizeof(local_chunk));
                write_playback_pcm(local_chunk, 128, 0);
            } else {
                vTaskDelay(pdMS_TO_TICKS(5));
            }
        }
    }

    if (started) {
        end_playback();
    }

    xSemaphoreGive(play_done_sem_);
    vTaskDelete(nullptr);
}

void AudioIO::flush_tx_silence() {
    int16_t zero_chunk[kTxChunkSamples * 2]{};
    const size_t chunks_to_flush = (kTxDmaDescNum * kTxDmaFrameNum) / kTxChunkSamples + 1;
    for (size_t i = 0; i < chunks_to_flush; ++i) {
        size_t bytes_written = 0;
        i2s_channel_write(tx_chan_, zero_chunk, sizeof(zero_chunk),
                          &bytes_written, pdMS_TO_TICKS(200));
    }
}

esp_err_t AudioIO::begin_playback() {
    if (tx_chan_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    if (tx_enabled_) {
        return ESP_OK;
    }
    esp_err_t err = i2s_channel_enable(tx_chan_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "i2s_channel_enable(TX) failed: %s", esp_err_to_name(err));
        return err;
    }
    tx_enabled_ = true;
    playback_samples_written_ = 0;
    return ESP_OK;
}

esp_err_t AudioIO::write_playback_pcm(const int16_t* mono_24k, size_t sample_count, int volume_pct) {
    if (!tx_enabled_ || tx_chan_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    if (mono_24k == nullptr || sample_count == 0) {
        return ESP_OK;
    }

    const int32_t vol = std::clamp(volume_pct, 0, 100);
    int16_t stereo_chunk[kTxChunkSamples * 2];

    size_t idx = 0;
    while (idx < sample_count) {
        const size_t count = std::min(kTxChunkSamples, sample_count - idx);
        for (size_t i = 0; i < count; ++i) {
            int32_t s = (static_cast<int32_t>(mono_24k[idx + i]) * vol) / 100;
            if (playback_samples_written_ < kFadeSamples) {
                s = (s * static_cast<int32_t>(playback_samples_written_)) /
                    static_cast<int32_t>(kFadeSamples);
            }
            const int16_t out = static_cast<int16_t>(std::clamp<int32_t>(s, -32768, 32767));
            stereo_chunk[i * 2] = out;
            stereo_chunk[i * 2 + 1] = out;
            ++playback_samples_written_;
        }

        size_t bytes_written = 0;
        esp_err_t err = i2s_channel_write(tx_chan_, stereo_chunk, count * 2 * sizeof(int16_t),
                                          &bytes_written, pdMS_TO_TICKS(1000));
        if (err != ESP_OK) {
            ESP_LOGE(kTag, "i2s_channel_write failed: %s", esp_err_to_name(err));
            return err;
        }
        idx += count;
    }

    return ESP_OK;
}

esp_err_t AudioIO::end_playback() {
    if (!tx_enabled_ || tx_chan_ == nullptr) {
        return ESP_OK;
    }
    flush_tx_silence();
    esp_err_t err = i2s_channel_disable(tx_chan_);
    tx_enabled_ = false;
    return err;
}

esp_err_t AudioIO::play_recorded(int volume_pct) {
    if (record_buf_ == nullptr || recorded_samples_ == 0) {
        ESP_LOGW(kTag, "No audio samples recorded; skipping playback");
        return ESP_OK;
    }

    esp_err_t err = begin_playback();
    if (err != ESP_OK) {
        return err;
    }

    int16_t out_24k[kTxChunkSamples];
    size_t out_len = 0;
    for (size_t i = 0; i + 1 < recorded_samples_; i += 2) {
        const int16_t s0 = record_buf_[i];
        const int16_t s1 = record_buf_[i + 1];
        const int16_t s_mid = static_cast<int16_t>((static_cast<int32_t>(s0) + static_cast<int32_t>(s1)) / 2);

        if (out_len + 3 > kTxChunkSamples) {
            err = write_playback_pcm(out_24k, out_len, volume_pct);
            if (err != ESP_OK) break;
            out_len = 0;
        }
        out_24k[out_len++] = s0;
        out_24k[out_len++] = s_mid;
        out_24k[out_len++] = s1;
    }
    if (err == ESP_OK && out_len > 0) {
        err = write_playback_pcm(out_24k, out_len, volume_pct);
    }

    esp_err_t end_err = end_playback();
    return (err != ESP_OK) ? err : end_err;
}

esp_err_t AudioIO::play_test_tone(uint32_t freq_hz, uint32_t duration_ms, int volume_pct) {
    esp_err_t err = begin_playback();
    if (err != ESP_OK) {
        return err;
    }

    const size_t total = (static_cast<size_t>(kSpkSampleRateHz) * duration_ms) / 1000;
    constexpr float kTwoPi = 6.28318530717958647692f;
    const float w = kTwoPi * static_cast<float>(freq_hz) / static_cast<float>(kSpkSampleRateHz);
    const float cw = std::cos(w);
    const float sw = std::sin(w);
    constexpr float kBaseAmp = 8192.0f;

    float re = 1.0f;
    float im = 0.0f;

    int16_t mono_chunk[kTxChunkSamples];
    size_t idx = 0;
    while (idx < total) {
        const size_t count = std::min(kTxChunkSamples, total - idx);
        for (size_t i = 0; i < count; ++i) {
            const size_t pos = idx + i;
            float env = 1.0f;
            if ((total - pos) <= kFadeSamples) {
                env = static_cast<float>(total - pos - 1) / static_cast<float>(kFadeSamples);
            }
            const float val = im * kBaseAmp * env;
            mono_chunk[i] = static_cast<int16_t>(
                std::clamp<int32_t>(static_cast<int32_t>(std::lround(val)), -32768, 32767));
            const float next_re = re * cw - im * sw;
            const float next_im = re * sw + im * cw;
            re = next_re;
            im = next_im;
        }
        err = write_playback_pcm(mono_chunk, count, volume_pct);
        if (err != ESP_OK) {
            break;
        }
        vTaskDelay(1);
        idx += count;
    }

    esp_err_t end_err = end_playback();
    return (err != ESP_OK) ? err : end_err;
}

esp_err_t AudioIO::play_startup_chime(int volume_pct) {
    if (volume_pct <= 0) {
        return ESP_OK;
    }
    esp_err_t err = begin_playback();
    if (err != ESP_OK) {
        return err;
    }

    // Brief 480 ms ascending major-triad bell chime (C5 -> E5 -> G5)
    // Uses recursive damped phasor oscillators (zero sinf/expf in the sample loop).
    struct NoteCfg {
        float freq_hz;
        uint32_t start_ms;
        float decay_sec;
        float amp;
    };
    static constexpr NoteCfg kNoteCfg[3] = {
        {523.25f, 0,   0.16f, 0.55f}, // C5
        {659.25f, 95,  0.17f, 0.60f}, // E5
        {783.99f, 190, 0.22f, 0.70f}, // G5
    };
    struct Osc {
        size_t start_sample;
        float re, im;
        float dr, di;
        float re2, im2;
        float dr2, di2;
        float amp;
    };

    constexpr float kTwoPi = 6.28318530717958647692f;
    constexpr float kFs = static_cast<float>(kSpkSampleRateHz);
    constexpr size_t kAttackSamples = (kSpkSampleRateHz * 6) / 1000; // 6 ms soft attack
    constexpr uint32_t kDurationMs = 480;
    const size_t total = (static_cast<size_t>(kSpkSampleRateHz) * kDurationMs) / 1000;
    constexpr float kBaseAmp = 9000.0f;

    Osc oscs[3]{};
    for (int k = 0; k < 3; ++k) {
        const auto& nc = kNoteCfg[k];
        const float w = kTwoPi * nc.freq_hz / kFs;
        const float dec = std::exp(-1.0f / (nc.decay_sec * kFs));
        oscs[k].start_sample = (static_cast<size_t>(kSpkSampleRateHz) * nc.start_ms) / 1000;
        oscs[k].re = 1.0f;
        oscs[k].im = 0.0f;
        oscs[k].dr = std::cos(w) * dec;
        oscs[k].di = std::sin(w) * dec;
        oscs[k].re2 = 1.0f;
        oscs[k].im2 = 0.0f;
        oscs[k].dr2 = std::cos(2.0f * w) * dec;
        oscs[k].di2 = std::sin(2.0f * w) * dec;
        oscs[k].amp = nc.amp;
    }

    int16_t mono_chunk[kTxChunkSamples];
    size_t idx = 0;
    while (idx < total) {
        const size_t count = std::min(kTxChunkSamples, total - idx);
        for (size_t i = 0; i < count; ++i) {
            const size_t pos = idx + i;
            float mix = 0.0f;
            for (auto& o : oscs) {
                if (pos < o.start_sample) continue;
                const size_t rel = pos - o.start_sample;
                const float attack = (rel < kAttackSamples)
                    ? (static_cast<float>(rel) / static_cast<float>(kAttackSamples))
                    : 1.0f;
                mix += o.amp * attack * (o.im + 0.18f * o.im2);
                const float nre = o.re * o.dr - o.im * o.di;
                const float nim = o.re * o.di + o.im * o.dr;
                o.re = nre;
                o.im = nim;
                const float nre2 = o.re2 * o.dr2 - o.im2 * o.di2;
                const float nim2 = o.re2 * o.di2 + o.im2 * o.dr2;
                o.re2 = nre2;
                o.im2 = nim2;
            }
            if ((total - pos) <= kFadeSamples) {
                mix *= static_cast<float>(total - pos - 1) / static_cast<float>(kFadeSamples);
            }
            const int32_t sample = std::clamp<int32_t>(
                static_cast<int32_t>(std::lround(mix * kBaseAmp)), -32768, 32767);
            mono_chunk[i] = static_cast<int16_t>(sample);
        }
        err = write_playback_pcm(mono_chunk, count, volume_pct);
        if (err != ESP_OK) {
            break;
        }
        vTaskDelay(1);
        idx += count;
    }

    esp_err_t end_err = end_playback();
    return (err != ESP_OK) ? err : end_err;
}

} // namespace oracle
