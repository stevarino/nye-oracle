#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>

#include "driver/i2s_std.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

namespace oracle {

struct CaptureStats {
    size_t samples = 0;
    uint32_t duration_ms = 0;
    int16_t peak = 0;
    int16_t rms = 0;
    size_t clipped_samples = 0;
    size_t msb_repaired = 0;
};

class AudioIO {
public:
    static constexpr uint32_t kMicSampleRateHz = 16000;
    static constexpr uint32_t kSpkSampleRateHz = 24000;

    AudioIO() = default;
    ~AudioIO();

    AudioIO(const AudioIO&) = delete;
    AudioIO& operator=(const AudioIO&) = delete;

    esp_err_t init();

    // Recording lifecycle (INMP441 on I2S_NUM_0 RX @ 16 kHz)
    esp_err_t start_recording(int gain_shift);
    esp_err_t read_mic_chunk(int16_t* out_pcm, size_t max_out, size_t& out_count, int gain_shift);
    esp_err_t stop_recording();

    // Decoupled, PSRAM-buffered streaming playback (runs I2S TX on Core 1)
    esp_err_t start_stream_playback(int volume_pct, uint32_t prebuffer_ms = 350);
    void set_stream_volume(int volume_pct);
    esp_err_t push_stream_pcm(const int16_t* mono_24k, size_t sample_count);
    esp_err_t finish_stream_playback(bool abort_immediately = false,
                                     const std::function<bool()>& should_abort = nullptr);
    uint32_t stream_underruns() const { return stream_underruns_.load(); }

    // Direct synchronous playback helpers
    esp_err_t begin_playback();
    esp_err_t write_playback_pcm(const int16_t* mono_24k, size_t sample_count, int volume_pct);
    esp_err_t end_playback();
    esp_err_t play_recorded(int volume_pct);
    esp_err_t play_test_tone(uint32_t freq_hz = 440, uint32_t duration_ms = 1000, int volume_pct = 50);
    esp_err_t play_startup_chime(int volume_pct = 50);

    const int16_t* recorded_data() const { return record_buf_; }
    size_t recorded_samples() const { return recorded_samples_; }
    size_t max_samples() const { return max_samples_; }
    uint32_t recorded_duration_ms() const {
        return static_cast<uint32_t>((recorded_samples_ * 1000ULL) / kMicSampleRateHz);
    }
    const CaptureStats& capture_stats() const { return stats_; }
    bool is_buffer_full() const { return recorded_samples_ >= max_samples_; }

private:
    static int32_t sanitize_inmp441_sample(int32_t raw_val, bool& repaired);
    static void playback_task_entry(void* arg);

    esp_err_t init_microphone();
    esp_err_t init_speaker();
    esp_err_t allocate_buffers();
    void flush_tx_silence();
    void run_playback_task();

    i2s_chan_handle_t rx_chan_ = nullptr;
    i2s_chan_handle_t tx_chan_ = nullptr;
    bool rx_enabled_ = false;
    bool tx_enabled_ = false;
    size_t playback_samples_written_ = 0;

    // Recording buffer (16 kHz mono)
    int16_t* record_buf_ = nullptr;
    size_t max_samples_ = 0;
    size_t recorded_samples_ = 0;
    CaptureStats stats_{};
    uint64_t sum_squares_ = 0;

    // 1st-order floating-point DC-blocking filter state for INMP441 capture
    float dc_prev_x_ = 0.0f;
    float dc_prev_y_ = 0.0f;

    // Decoupled 24 kHz PSRAM playback jitter ring buffer
    int16_t* play_ring_ = nullptr;
    size_t play_ring_cap_ = 0;
    size_t play_ring_read_ = 0;
    size_t play_ring_write_ = 0;
    size_t play_ring_count_ = 0;
    SemaphoreHandle_t play_mutex_ = nullptr;
    SemaphoreHandle_t play_done_sem_ = nullptr;
    TaskHandle_t play_task_ = nullptr;
    std::atomic<int> stream_volume_pct_{50};
    size_t stream_prebuffer_samples_ = 8400;
    std::atomic<bool> stream_finished_{false};
    std::atomic<bool> stream_abort_{false};
    std::atomic<uint32_t> stream_underruns_{0};
};

} // namespace oracle
