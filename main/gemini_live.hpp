#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

#include "config_store.hpp"
#include "esp_err.h"
#include "ws_client.hpp"

namespace oracle {

class GeminiLiveClient {
public:
    using AudioCallback = std::function<esp_err_t(const int16_t* pcm_24k, size_t sample_count)>;
    using ShouldAbortCallback = std::function<bool()>;

    GeminiLiveClient() = default;
    ~GeminiLiveClient() = default;

    GeminiLiveClient(const GeminiLiveClient&) = delete;
    GeminiLiveClient& operator=(const GeminiLiveClient&) = delete;

    esp_err_t connect(const OracleConfig& cfg);
    void disconnect();
    bool is_connected() const { return ready_ && ws_.is_connected(); }

    // Handles incoming pings or server-initiated close while idle.
    void poll_idle();

    // Manual push-to-talk VAD turn control.
    esp_err_t start_turn();
    esp_err_t send_audio_chunk(const int16_t* pcm_16k, size_t sample_count);
    esp_err_t end_turn();

    // Receives streamed 24 kHz PCM response chunks until turnComplete, abort, or timeout.
    esp_err_t receive_turn(const AudioCallback& on_audio,
                           const ShouldAbortCallback& should_abort,
                           size_t& out_audio_samples);

private:
    WsClient ws_;
    bool ready_ = false;
};

} // namespace oracle
