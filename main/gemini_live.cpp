#include "gemini_live.hpp"

#include <cstring>
#include <vector>

#include "codec_utils.hpp"
#include "esp_log.h"
#include "esp_timer.h"

namespace oracle {

namespace {
constexpr const char* kTag = "gemini_live";
constexpr const char* kGeminiHost = "generativelanguage.googleapis.com";
constexpr int kGeminiPort = 443;
constexpr const char* kGeminiWsPathPrefix =
    "/ws/google.ai.generativelanguage.v1beta.GenerativeService.BidiGenerateContent?key=";

bool has_true_flag(const std::string& json, const char* key) {
    const std::string needle = std::string("\"") + key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return false;
    pos += needle.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t' || json[pos] == ':')) {
        ++pos;
    }
    return json.compare(pos, 4, "true") == 0;
}

void extract_transcription(const std::string& json, const char* section_key, std::string& acc) {
    const std::string needle = std::string("\"") + section_key + "\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return;
    // Limit search window to this sub-object (up to closing brace)
    const size_t close_brace = json.find('}', pos);
    std::string text;
    size_t end_pos = 0;
    if (codec::json_extract_string(json, "text", pos, text, &end_pos)) {
        if (close_brace == std::string::npos || end_pos <= close_brace + 1) {
            acc += text;
        }
    }
}

} // namespace

void GeminiLiveClient::disconnect() {
    ready_ = false;
    ws_.close();
}

esp_err_t GeminiLiveClient::connect(const OracleConfig& cfg) {
    disconnect();

    if (cfg.api_key.empty()) {
        ESP_LOGW(kTag, "Gemini API key is empty");
        return ESP_ERR_INVALID_ARG;
    }

    const std::string path = std::string(kGeminiWsPathPrefix) + cfg.api_key;
    esp_err_t err = ws_.connect(kGeminiHost, kGeminiPort, path);
    if (err != ESP_OK) {
        return err;
    }

    std::string model = cfg.model.empty() ? "gemini-live-1" : cfg.model;
    if (model.rfind("models/", 0) != 0) {
        model = "models/" + model;
    }
    const std::string voice = cfg.voice.empty() ? "Charon" : cfg.voice;

    std::string setup_json;
    setup_json.reserve(512 + cfg.system_prompt.size());
    setup_json += "{\"setup\":{";
    setup_json += "\"model\":\"" + codec::json_escape(model) + "\",";
    setup_json += "\"generationConfig\":{";
    setup_json += "\"responseModalities\":[\"AUDIO\"],";
    setup_json += "\"speechConfig\":{\"voiceConfig\":{\"prebuiltVoiceConfig\":{";
    setup_json += "\"voiceName\":\"" + codec::json_escape(voice) + "\"";
    setup_json += "}}}";
    setup_json += "},";
    if (!cfg.system_prompt.empty()) {
        setup_json += "\"systemInstruction\":{\"parts\":[{\"text\":\"";
        setup_json += codec::json_escape(cfg.system_prompt);
        setup_json += "\"}]},";
    }
    setup_json += "\"realtimeInputConfig\":{\"automaticActivityDetection\":{\"disabled\":true}},";
    setup_json += "\"inputAudioTranscription\":{},";
    setup_json += "\"outputAudioTranscription\":{}";
    setup_json += "}}";

    ESP_LOGI(kTag, "Sending Gemini Live setup (model='%s', voice='%s')...",
             model.c_str(), voice.c_str());

    err = ws_.send_text(setup_json);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "Failed to send setup message");
        disconnect();
        return err;
    }

    // Wait for setupComplete acknowledgment (Gemini Live sends JSON in binary or text frames).
    std::string reply;
    uint8_t opcode = 0;
    const auto st = ws_.recv_message(reply, opcode, 10000);
    if (st != WsClient::RecvStatus::kOk) {
        ESP_LOGE(kTag, "Did not receive setupComplete from Gemini (status=%d)", static_cast<int>(st));
        disconnect();
        return ESP_FAIL;
    }

    if (reply.find("\"setupComplete\"") == std::string::npos) {
        ESP_LOGE(kTag, "Unexpected setup response: %.256s", reply.c_str());
        disconnect();
        return ESP_FAIL;
    }

    ready_ = true;
    ESP_LOGI(kTag, "Gemini Live session ready!");
    return ESP_OK;
}

void GeminiLiveClient::poll_idle() {
    if (!is_connected()) {
        return;
    }
    std::string msg;
    uint8_t opcode = 0;
    const auto st = ws_.recv_message(msg, opcode, 5);
    if (st == WsClient::RecvStatus::kClosed || st == WsClient::RecvStatus::kError) {
        ESP_LOGW(kTag, "Idle Gemini session closed; will reconnect on next press");
        disconnect();
    } else if (st == WsClient::RecvStatus::kOk && !msg.empty()) {
        ESP_LOGD(kTag, "Idle server message (%u bytes)", static_cast<unsigned>(msg.size()));
    }
}

esp_err_t GeminiLiveClient::start_turn() {
    if (!is_connected()) {
        return ESP_ERR_INVALID_STATE;
    }
    static constexpr const char kStart[] = "{\"realtimeInput\":{\"activityStart\":{}}}";
    return ws_.send_text(kStart, sizeof(kStart) - 1);
}

esp_err_t GeminiLiveClient::send_audio_chunk(const int16_t* pcm_16k, size_t sample_count) {
    if (!is_connected() || pcm_16k == nullptr || sample_count == 0) {
        return ESP_ERR_INVALID_STATE;
    }

    const std::string b64 = codec::base64_encode(
        reinterpret_cast<const uint8_t*>(pcm_16k), sample_count * sizeof(int16_t));

    std::string msg;
    msg.reserve(b64.size() + 96);
    msg += "{\"realtimeInput\":{\"audio\":{\"mimeType\":\"audio/pcm;rate=16000\",\"data\":\"";
    msg += b64;
    msg += "\"}}}";

    esp_err_t err = ws_.send_text(msg);
    if (err != ESP_OK) {
        disconnect();
    }
    return err;
}

esp_err_t GeminiLiveClient::end_turn() {
    if (!is_connected()) {
        return ESP_ERR_INVALID_STATE;
    }
    static constexpr const char kEnd[] = "{\"realtimeInput\":{\"activityEnd\":{}}}";
    return ws_.send_text(kEnd, sizeof(kEnd) - 1);
}

esp_err_t GeminiLiveClient::receive_turn(const AudioCallback& on_audio,
                                         const ShouldAbortCallback& should_abort,
                                         size_t& out_audio_samples) {
    out_audio_samples = 0;
    if (!is_connected()) {
        return ESP_ERR_INVALID_STATE;
    }

    std::string msg;
    std::string b64_audio;
    std::vector<uint8_t> pcm_bytes;
    std::string user_transcript;
    std::string model_transcript;

    int64_t last_activity_us = esp_timer_get_time();
    constexpr int64_t kResponseTimeoutUs = 25'000'000LL; // 25 seconds max wait

    while (true) {
        if (should_abort && should_abort()) {
            ESP_LOGI(kTag, "Playback interrupted by user");
            break;
        }

        uint8_t opcode = 0;
        const auto st = ws_.recv_message(msg, opcode, 100);
        if (st == WsClient::RecvStatus::kTimeout) {
            if ((esp_timer_get_time() - last_activity_us) > kResponseTimeoutUs) {
                ESP_LOGW(kTag, "Timed out waiting for Gemini response");
                return ESP_ERR_TIMEOUT;
            }
            continue;
        }
        if (st == WsClient::RecvStatus::kClosed || st == WsClient::RecvStatus::kError) {
            ESP_LOGW(kTag, "Gemini connection ended during turn (status=%d)", static_cast<int>(st));
            disconnect();
            return (out_audio_samples > 0) ? ESP_OK : ESP_FAIL;
        }

        last_activity_us = esp_timer_get_time();

        // Check for API-level error payload
        if (msg.find("\"error\"") != std::string::npos) {
            std::string err_msg;
            if (codec::json_extract_string(msg, "message", 0, err_msg)) {
                ESP_LOGE(kTag, "Gemini API error: %s", err_msg.c_str());
            } else {
                ESP_LOGE(kTag, "Gemini error payload: %.256s", msg.c_str());
            }
            return ESP_FAIL;
        }

        extract_transcription(msg, "inputTranscription", user_transcript);
        extract_transcription(msg, "outputTranscription", model_transcript);

        // Extract every inlineData audio chunk in this serverContent message.
        size_t search_pos = 0;
        while (true) {
            const size_t inline_pos = msg.find("\"inlineData\"", search_pos);
            if (inline_pos == std::string::npos) {
                break;
            }
            size_t end_pos = 0;
            if (!codec::json_extract_string(msg, "data", inline_pos, b64_audio, &end_pos)) {
                break;
            }
            search_pos = end_pos;

            if (!b64_audio.empty()) {
                const size_t decoded_bytes = codec::base64_decode(
                    b64_audio.data(), b64_audio.size(), pcm_bytes);
                // Filter tiny leading all-zero PCM chunks (<= 4 bytes) per Live API best practices.
                if (out_audio_samples == 0 && decoded_bytes <= 4) {
                    bool all_zero = true;
                    for (size_t i = 0; i < decoded_bytes; ++i) {
                        if (pcm_bytes[i] != 0) {
                            all_zero = false;
                            break;
                        }
                    }
                    if (all_zero) {
                        continue;
                    }
                }
                const size_t num_samples = decoded_bytes / sizeof(int16_t);
                if (num_samples > 0 && on_audio) {
                    esp_err_t play_err = on_audio(
                        reinterpret_cast<const int16_t*>(pcm_bytes.data()), num_samples);
                    if (play_err != ESP_OK) {
                        return play_err;
                    }
                    out_audio_samples += num_samples;
                }
            }
        }

        if (has_true_flag(msg, "turnComplete") || has_true_flag(msg, "interrupted")) {
            break;
        }
    }

    if (!user_transcript.empty()) {
        ESP_LOGI(kTag, "You: %s", user_transcript.c_str());
    }
    if (!model_transcript.empty()) {
        ESP_LOGI(kTag, "Oracle: %s", model_transcript.c_str());
    }

    return ESP_OK;
}

} // namespace oracle
