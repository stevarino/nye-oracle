#include <algorithm>
#include <atomic>
#include <cstdint>

#include "audio_io.hpp"
#include "battery_monitor.hpp"
#include "button.hpp"
#include "character_store.hpp"
#include "config_store.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "gemini_live.hpp"
#include "log_buffer.hpp"
#include "pins.hpp"
#include "rgb_led.hpp"
#include "sdkconfig.h"
#include "tailscale_manager.hpp"
#include "web_server.hpp"
#include "wifi_manager.hpp"
#include "wifi_store.hpp"

namespace {

constexpr const char* kTag = "nye_oracle";
constexpr size_t kLiveBatchSamples = 1024;     // 64 ms @ 16 kHz during live streaming
constexpr size_t kCatchupBatchSamples = 4096;  // 256 ms @ 16 kHz while catching up buffered audio

enum class AppState : int {
    kIdle = 0,
    kConnecting = 1,
    kRecording = 2,
    kThinking = 3,
    kPlaying = 4,
};

const char* state_to_string(AppState state) {
    switch (state) {
        case AppState::kConnecting: return "connecting";
        case AppState::kRecording:  return "recording";
        case AppState::kThinking:   return "thinking";
        case AppState::kPlaying:    return "playing";
        case AppState::kIdle:
        default:                    return "idle";
    }
}

// Lightweight background connector so TLS + WebSocket setup overlaps with mic capture.
struct BgConnectJob {
    oracle::GeminiLiveClient* gemini = nullptr;
    oracle::OracleConfig cfg{};
    SemaphoreHandle_t done_sem = nullptr;
    std::atomic<bool> running{false};
    std::atomic<bool> succeeded{false};

    void start(oracle::GeminiLiveClient* client, const oracle::OracleConfig& config) {
        if (running.load()) return;
        gemini = client;
        cfg = config;
        succeeded.store(false);
        running.store(true);
        xSemaphoreTake(done_sem, 0);

        BaseType_t ok = xTaskCreatePinnedToCore(
            &BgConnectJob::task_entry, "gemini_conn", 12288, this, 6, nullptr, 0);
        if (ok != pdPASS) {
            ESP_LOGE(kTag, "Failed to spawn background connect task");
            running.store(false);
            xSemaphoreGive(done_sem);
        }
    }

    bool wait_finished(uint32_t timeout_ms) {
        if (!running.load()) return true;
        return xSemaphoreTake(done_sem, pdMS_TO_TICKS(timeout_ms)) == pdTRUE;
    }

    static void task_entry(void* arg) {
        auto* self = static_cast<BgConnectJob*>(arg);
        esp_err_t err = self->gemini->connect(self->cfg);
        self->succeeded.store(err == ESP_OK);
        self->running.store(false);
        xSemaphoreGive(self->done_sem);
        vTaskDelete(nullptr);
    }
};

// Temporarily raises the current task's priority during active voice turns so
// Gemini Live WebSocket RX/TX outranks Tailscale background tasks (prio 5-7),
// while staying below lwIP (18) and WiFi (23).
struct ScopedTaskPriority {
    UBaseType_t prev;
    explicit ScopedTaskPriority(UBaseType_t target) : prev(uxTaskPriorityGet(nullptr)) {
        if (target > prev) {
            vTaskPrioritySet(nullptr, target);
        }
    }
    ~ScopedTaskPriority() {
        vTaskPrioritySet(nullptr, prev);
    }
};

} // namespace

extern "C" void app_main(void) {
    // Capture all ESP-IDF logs into the web-accessible ring buffer from the start.
    oracle::LogBuffer::instance().install();

    ESP_LOGI(kTag, "=== NYE Oracle starting ===");
    ESP_LOGI(kTag, "Heap free: %u KB internal, %u KB PSRAM",
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024));

    static oracle::ConfigStore config_store;
    static oracle::CharacterStore char_store;
    static oracle::WifiStore wifi_store;
    static oracle::RgbLed led;
    static oracle::Apa106Animator apa106;
    static oracle::Button button;
    static oracle::BatteryMonitor battery;
    static oracle::AudioIO audio;
    static oracle::WifiManager wifi;
    static oracle::TailscaleManager tailscale;
    static oracle::WebServer web_server;
    static oracle::GeminiLiveClient gemini;
    static BgConnectJob bg_connect;
    bg_connect.done_sem = xSemaphoreCreateBinary();

    static std::atomic<AppState> app_state{AppState::kIdle};
    static std::atomic<uint32_t> turns_count{0};
    static std::atomic<uint32_t> last_recording_ms{0};
    static std::atomic<int16_t> last_peak{0};
    static std::atomic<bool> test_tone_requested{false};
    static std::atomic<bool> session_reset_requested{false};
    static std::atomic<bool> wifi_got_ip_pending{false};
    static std::atomic<bool> tailscale_apply_pending{false};
    static std::atomic<bool> tailscale_reset_pending{false};

    ESP_ERROR_CHECK(config_store.init());
    ESP_ERROR_CHECK(tailscale.init());
    {
        const auto boot_cfg = config_store.get();
        ESP_ERROR_CHECK(char_store.init(boot_cfg.voice, boot_cfg.system_prompt));
    }
    ESP_ERROR_CHECK(wifi_store.init(CONFIG_ORACLE_WIFI_SSID, CONFIG_ORACLE_WIFI_PASSWORD));

    if (led.init(oracle::pins::kRgbLed, oracle::LedProtocol::kWs2812, 1) != ESP_OK) {
        ESP_LOGW(kTag, "RGB LED init failed; continuing without onboard LED");
    }
    {
        const auto boot_cfg = config_store.get();
        if (apa106.init(oracle::pins::kApa106Led,
                        static_cast<size_t>(boot_cfg.apa106_count),
                        boot_cfg.apa106_brightness_pct,
                        boot_cfg.apa106_idle_glow,
                        led.is_initialized() ? &led : nullptr) != ESP_OK) {
            ESP_LOGW(kTag, "LED animator init failed; continuing without LED animations");
        }
    }

    auto sync_character_color = []() {
        oracle::Character active;
        uint8_t r = 0, g = 100, b = 255;
        if (char_store.get_active(active)) {
            oracle::resolve_character_color(active.response_color, r, g, b);
        }
        apa106.set_response_color(r, g, b);
    };
    sync_character_color();

    auto idle_visual_mode = []() -> oracle::LedMode {
        if (bg_connect.running.load()) {
            return oracle::LedMode::kConnecting;
        }
        return gemini.is_connected() ? oracle::LedMode::kIdle : oracle::LedMode::kOff;
    };

    auto set_visual_mode = [&](oracle::LedMode mode) {
        if (mode == oracle::LedMode::kIdle) {
            mode = idle_visual_mode();
        }
        apa106.set_mode(mode);
    };

    ESP_ERROR_CHECK(button.init(oracle::pins::kButton));
    if (battery.init(oracle::pins::kBatteryAdc) != ESP_OK) {
        ESP_LOGW(kTag, "Battery monitor init failed; continuing without battery telemetry");
    }
    ESP_ERROR_CHECK(audio.init());

    // Builds the effective Gemini configuration by overlaying the active character.
    auto effective_config = []() -> oracle::OracleConfig {
        oracle::OracleConfig cfg = config_store.get();
        oracle::Character active;
        if (char_store.get_active(active)) {
            if (!active.voice.empty()) {
                cfg.voice = active.voice;
            }
            cfg.system_prompt = active.build_system_instruction();
        }
        return cfg;
    };

    auto status_provider = []() -> oracle::DeviceStatus {
        const auto cfg = config_store.get();
        const auto winfo = wifi.status();
        const auto tsinfo = tailscale.status();
        oracle::Character active;
        const bool has_active = char_store.get_active(active);

        oracle::DeviceStatus st;
        st.state = state_to_string(app_state.load());
        st.ip_address = winfo.ip_address;
        st.wifi_ssid = winfo.ssid;
        st.wifi_detail = winfo.state_detail;
        st.wifi_upstream = winfo.upstream_ok;
        st.ts_enabled = cfg.tailscale_enabled;
        st.ts_connected = tsinfo.connected;
        st.ts_state = tsinfo.state;
        st.ts_vpn_ip = tsinfo.vpn_ip;
        st.ts_auth_url = tsinfo.auth_url;
        st.gemini_connected = !bg_connect.running.load() && gemini.is_connected();
        st.loopback_mode = cfg.loopback_only || cfg.api_key.empty();
        if (has_active) {
            st.active_character_id = active.id;
            st.active_character_name = active.name;
            st.active_character_voice = active.voice;
        }
        st.uptime_sec = static_cast<uint32_t>(esp_timer_get_time() / 1'000'000ULL);
        st.recordings_count = turns_count.load();
        st.last_recording_ms = last_recording_ms.load();
        const auto batt = battery.latest();
        st.last_peak_amplitude = last_peak.load();
        st.battery_mv = batt.voltage_mv;
        st.battery_pct = batt.percent;
        st.speaker_volume_pct = cfg.speaker_volume_pct;
        st.free_heap_bytes = static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
        st.free_psram_bytes = static_cast<uint32_t>(heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
        return st;
    };

    // Keep WiFi callbacks lightweight: set atomic flags for app_main's 16 KB stack.
    esp_err_t wifi_err = wifi.start(&wifi_store, [](const oracle::WifiStatusInfo& info) {
        if (info.connected && !info.ip_address.empty()) {
            wifi_got_ip_pending.store(true);
        }
        if (info.upstream_ok) {
            session_reset_requested.store(true);
            tailscale_apply_pending.store(true);
        }
    });
    if (wifi_err != ESP_OK) {
        ESP_LOGE(kTag, "WiFi initialization failed (%s); continuing offline",
                 esp_err_to_name(wifi_err));
    }

    ESP_LOGI(kTag, "Ready! Hold the button on GPIO %d to speak.",
             static_cast<int>(oracle::pins::kButton));

    int idle_ticks = 0;
    int batt_ticks = 0;
    int low_batt_warn_ticks = 0;
    bool startup_chime_played = false;

    while (true) {
        // Start WebServer from app_main's 16 KB stack once WiFi obtains an IP.
        if (wifi_got_ip_pending.exchange(false)) {
            const std::string ip = wifi.ip_address();
            if (!web_server.is_running()) {
                ESP_LOGI(kTag, "Web UI ready: http://%s:%d/ (Characters: /characters, WiFi: /wifi, Logs: /logs)",
                         ip.c_str(), CONFIG_ORACLE_HTTP_PORT);
                oracle::WebServer::Callbacks cbs;
                cbs.get_status = status_provider;
                cbs.on_test_tone = []() { test_tone_requested.store(true); };
                cbs.get_config = []() { return config_store.get(); };
                cbs.set_config = [](const oracle::OracleConfig& next) {
                    audio.set_stream_volume(next.speaker_volume_pct);
                    apa106.update_settings(static_cast<size_t>(next.apa106_count),
                                           next.apa106_brightness_pct,
                                           next.apa106_idle_glow);
                    esp_err_t err = config_store.update(next, true);
                    if (err == ESP_OK) {
                        session_reset_requested.store(true);
                    }
                    return err;
                };
                cbs.set_volume = [](int volume_pct) {
                    const int clamped = std::clamp(volume_pct, 0, 100);
                    audio.set_stream_volume(clamped);
                    auto next = config_store.get();
                    if (next.speaker_volume_pct == clamped) {
                        return ESP_OK;
                    }
                    next.speaker_volume_pct = clamped;
                    return config_store.update(next, true);
                };
                cbs.on_reset_session = []() {
                    ESP_LOGI(kTag, "Session reset requested via Web UI");
                    session_reset_requested.store(true);
                };
                cbs.list_characters = []() { return char_store.list(); };
                cbs.get_active_character_id = []() { return char_store.active_id(); };
                cbs.save_character = [sync_character_color](const oracle::Character& ch, bool activate, std::string& out_id) {
                    const std::string prev_active = char_store.active_id();
                    esp_err_t err = char_store.save(ch, activate, out_id);
                    if (err == ESP_OK && (activate || out_id == prev_active)) {
                        sync_character_color();
                        session_reset_requested.store(true);
                    }
                    return err;
                };
                cbs.activate_character = [sync_character_color](const std::string& id) {
                    esp_err_t err = char_store.set_active(id);
                    if (err == ESP_OK) {
                        sync_character_color();
                        session_reset_requested.store(true);
                    }
                    return err;
                };
                cbs.delete_character = [sync_character_color](const std::string& id) {
                    const bool was_active = (id == char_store.active_id());
                    esp_err_t err = char_store.remove(id);
                    if (err == ESP_OK && was_active) {
                        sync_character_color();
                        session_reset_requested.store(true);
                    }
                    return err;
                };
                cbs.list_wifi = []() { return wifi_store.list(); };
                cbs.save_wifi = [](const oracle::WifiNetwork& net, bool clear_pass, std::string& out_id) {
                    return wifi_store.save(net, clear_pass, out_id);
                };
                cbs.move_wifi = [](const std::string& id, int delta) {
                    return wifi_store.move(id, delta);
                };
                cbs.delete_wifi = [](const std::string& id) {
                    return wifi_store.remove(id);
                };
                cbs.reconnect_wifi = []() { wifi.trigger_reconnect(); };
                cbs.scan_wifi = []() { return wifi.scan_nearby(); };
                cbs.get_wifi_status = []() { return wifi.status(); };
                cbs.get_tailscale_status = []() { return tailscale.status(); };
                cbs.set_tailscale_config = [](bool enabled, const std::string& hostname,
                                              const std::string& auth_key, bool clear_key) {
                    auto next = config_store.get();
                    next.tailscale_enabled = enabled;
                    if (!hostname.empty()) next.tailscale_hostname = hostname;
                    next.tailscale_auth_key = auth_key;
                    esp_err_t err = config_store.update(next, true, clear_key);
                    if (err == ESP_OK) {
                        tailscale_apply_pending.store(true);
                    }
                    return err;
                };
                cbs.reset_tailscale = []() {
                    tailscale_reset_pending.store(true);
                };
                web_server.start(std::move(cbs));
            }
        }

        // Handle Tailscale identity reset or config apply / WiFi rebind
        if (tailscale_reset_pending.exchange(false)) {
            tailscale.factory_reset();
            if (wifi.has_upstream()) {
                tailscale.apply_config(config_store.get(), true);
            }
        }
        if (tailscale_apply_pending.exchange(false)) {
            const auto cfg = config_store.get();
            if (!cfg.tailscale_enabled) {
                tailscale.stop();
            } else if (wifi.has_upstream()) {
                tailscale.apply_config(cfg, false);
            }
        }

        // Handle Web UI session reset, character switch, or initial pre-connect
        // Non-blocking: connects in the background so the button remains immediately responsive!
        if (session_reset_requested.exchange(false)) {
            if (bg_connect.running.load()) {
                bg_connect.wait_finished(12000);
            }
            gemini.disconnect();
            const auto cfg = effective_config();
            if (wifi.is_connected() && !cfg.loopback_only && !cfg.api_key.empty()) {
                oracle::Character active;
                if (char_store.get_active(active)) {
                    ESP_LOGI(kTag, "Background-connecting Gemini with character '%s' (voice=%s)...",
                             active.name.c_str(), active.voice.c_str());
                }
                bg_connect.start(&gemini, cfg);
            }
        }

        // Handle Web UI 440 Hz speaker test tone
        if (test_tone_requested.exchange(false)) {
            const auto cfg = config_store.get();
            app_state.store(AppState::kPlaying);
            set_visual_mode(oracle::LedMode::kPlaying);
            ESP_LOGI(kTag, "Playing 440 Hz test tone (1000 ms, vol=%d%%)...",
                     cfg.speaker_volume_pct);
            esp_err_t tone_err = audio.play_test_tone(440, 1000, cfg.speaker_volume_pct);
            if (tone_err != ESP_OK) {
                ESP_LOGE(kTag, "Test tone error: %s", esp_err_to_name(tone_err));
            } else {
                ESP_LOGI(kTag, "Test tone complete");
            }
            set_visual_mode(oracle::LedMode::kIdle);
            app_state.store(AppState::kIdle);
            continue;
        }

        // Keep idle WebSocket alive (only when background connect isn't touching it)
        if (++idle_ticks >= 10) {
            idle_ticks = 0;
            if (!bg_connect.running.load()) {
                gemini.poll_idle();
            }
        }

        // Keep idle LED strictly linked to live Gemini connection (on when connected, off when dropped)
        const oracle::LedMode current_idle_mode = idle_visual_mode();
        apa106.set_mode(current_idle_mode);

        // Play a brief one-shot startup chime once initially connected
        if (!startup_chime_played) {
            const auto cfg = config_store.get();
            const bool expect_gemini = !cfg.loopback_only && !cfg.api_key.empty();
            const bool ready_for_chime = expect_gemini
                ? (current_idle_mode == oracle::LedMode::kIdle)
                : wifi.is_connected();
            if (ready_for_chime) {
                startup_chime_played = true;
                ESP_LOGI(kTag, "Connected -> playing startup chime (vol=%d%%)", cfg.speaker_volume_pct);
                audio.play_startup_chime(cfg.speaker_volume_pct);
            }
        }

        // Sample battery voltage every ~2 s while idle (away from speaker/mic peak loads)
        if (++batt_ticks >= 200) {
            batt_ticks = 0;
            const auto b = battery.sample();
            if (b.valid && b.percent <= 15) {
                if (++low_batt_warn_ticks >= 5) { // Every ~10 s
                    low_batt_warn_ticks = 0;
                    ESP_LOGW(kTag, "Low battery: %d%% (%.2f V)", b.percent,
                             static_cast<double>(b.voltage_mv) / 1000.0);
                    apa106.trigger_low_battery_pulse();
                }
            } else {
                low_batt_warn_ticks = 0;
            }
        }

        if (!button.update()) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }

        // --- Button pressed: start recording IMMEDIATELY (zero wait for network!) ---
        ScopedTaskPriority voice_turn_priority(8);
        const int64_t press_start_us = esp_timer_get_time();
        const auto cfg = effective_config();
        const bool use_gemini =
            wifi.is_connected() && !cfg.loopback_only && !cfg.api_key.empty();
        const bool was_connected_on_press = !bg_connect.running.load() && gemini.is_connected();

        app_state.store(AppState::kRecording);
        set_visual_mode(was_connected_on_press || !use_gemini
                            ? oracle::LedMode::kRecording
                            : oracle::LedMode::kConnecting);

        bool turn_started = false;
        bool reconnect_attempted = false;
        size_t streamed_samples = 0;

        // Kick off background reconnect in parallel if not already connected or connecting.
        if (use_gemini && !bg_connect.running.load() && !gemini.is_connected()) {
            reconnect_attempted = true;
            ESP_LOGI(kTag, "Button pressed while disconnected -> reconnecting Gemini in background");
            bg_connect.start(&gemini, cfg);
        } else {
            ESP_LOGI(kTag, "Button pressed -> recording %s",
                     use_gemini ? "& streaming to Gemini" : "(local loopback)");
        }

        if (audio.start_recording(cfg.mic_gain_shift) != ESP_OK) {
            ESP_LOGE(kTag, "Failed to start recording");
            set_visual_mode(oracle::LedMode::kError);
            while (button.update()) {
                vTaskDelay(pdMS_TO_TICKS(10));
            }
            set_visual_mode(oracle::LedMode::kIdle);
            app_state.store(AppState::kIdle);
            continue;
        }

        // Capture loop: always records into PSRAM; streams & catches up whenever Gemini is ready.
        constexpr uint32_t kWakeTapThresholdMs = 500;
        bool switched_to_recording_led = (was_connected_on_press || !use_gemini);
        while (button.update()) {
            size_t got = 0;
            audio.read_mic_chunk(nullptr, 0, got, cfg.mic_gain_shift);

            const uint32_t held_ms =
                static_cast<uint32_t>((esp_timer_get_time() - press_start_us) / 1000ULL);
            if (!switched_to_recording_led && held_ms >= kWakeTapThresholdMs) {
                switched_to_recording_led = true;
                set_visual_mode(oracle::LedMode::kRecording);
            }

            if (!use_gemini || bg_connect.running.load()) {
                continue;
            }

            // Don't open a Gemini turn during a brief wake-up tap while disconnected.
            if (!was_connected_on_press && held_ms < kWakeTapThresholdMs) {
                continue;
            }

            // If a previously connected socket died right before/during this turn,
            // seamlessly reconnect in the background and replay from sample 0!
            if (!gemini.is_connected()) {
                if (!reconnect_attempted) {
                    reconnect_attempted = true;
                    turn_started = false;
                    streamed_samples = 0;
                    ESP_LOGW(kTag, "Gemini disconnected; reconnecting in background while recording");
                    bg_connect.start(&gemini, cfg);
                }
                continue;
            }

            if (!turn_started) {
                if (gemini.start_turn() == ESP_OK) {
                    turn_started = true;
                } else {
                    ESP_LOGW(kTag, "start_turn failed on stale socket; reconnecting in background");
                    gemini.disconnect();
                    continue;
                }
            }

            const size_t available = audio.recorded_samples() - streamed_samples;
            if (available >= kLiveBatchSamples) {
                // Send larger chunks (up to 256 ms) when catching up, 64 ms when live.
                const size_t to_send = std::min(available, kCatchupBatchSamples);
                if (gemini.send_audio_chunk(audio.recorded_data() + streamed_samples, to_send) == ESP_OK) {
                    streamed_samples += to_send;
                } else {
                    ESP_LOGW(kTag, "Audio send failed mid-recording; will reconnect & replay from PSRAM");
                    gemini.disconnect();
                    turn_started = false;
                    streamed_samples = 0;
                }
            }
        }

        audio.stop_recording();

        const uint32_t hold_ms =
            static_cast<uint32_t>((esp_timer_get_time() - press_start_us) / 1000ULL);

        // Brief tap while disconnected from Gemini wakes the connection without sending audio.
        if (use_gemini && !was_connected_on_press && hold_ms < kWakeTapThresholdMs) {
            ESP_LOGI(kTag, "Brief tap while disconnected (%lu ms) -> reconnecting Gemini without sending audio",
                     static_cast<unsigned long>(hold_ms));
            set_visual_mode(oracle::LedMode::kIdle); // Light red throb while reconnecting, then idle glow
            app_state.store(AppState::kIdle);
            continue;
        }

        const auto& st = audio.capture_stats();
        turns_count.fetch_add(1);
        last_recording_ms.store(st.duration_ms);
        last_peak.store(st.peak);

        ESP_LOGI(kTag, "Button released -> %u samples (%lu ms), peak=%d, rms=%d, clipped=%u (streamed=%u)",
                 static_cast<unsigned>(st.samples),
                 static_cast<unsigned long>(st.duration_ms),
                 static_cast<int>(st.peak),
                 static_cast<int>(st.rms),
                 static_cast<unsigned>(st.clipped_samples),
                 static_cast<unsigned>(streamed_samples));

        if (audio.recorded_samples() == 0) {
            ESP_LOGW(kTag, "Recording too short (0 samples); ignoring");
            set_visual_mode(oracle::LedMode::kIdle);
            app_state.store(AppState::kIdle);
            continue;
        }

        if (use_gemini) {
            app_state.store(AppState::kThinking);
            set_visual_mode(oracle::LedMode::kThinking); // Faint red throb (waiting)

            // Wait for any in-flight background reconnect to finish.
            if (bg_connect.running.load()) {
                ESP_LOGI(kTag, "Waiting for background Gemini connection to finish...");
                bg_connect.wait_finished(15000);
            }

            // If still not connected (e.g. stale socket detected right at release), try once now.
            if (!gemini.is_connected() && !reconnect_attempted) {
                reconnect_attempted = true;
                turn_started = false;
                streamed_samples = 0;
                gemini.connect(cfg);
            }

            bool send_ok = gemini.is_connected();
            if (send_ok && !turn_started) {
                if (gemini.start_turn() == ESP_OK) {
                    turn_started = true;
                } else {
                    // One final retry if the pre-connected socket timed out just before release
                    ESP_LOGW(kTag, "Stale socket on release; reconnecting and sending full recording...");
                    gemini.disconnect();
                    streamed_samples = 0;
                    if (gemini.connect(cfg) == ESP_OK && gemini.start_turn() == ESP_OK) {
                        turn_started = true;
                    } else {
                        send_ok = false;
                    }
                }
            }

            // Catch up any remaining buffered audio from PSRAM (covers 100% of speech during connect!).
            const size_t total_samples = audio.recorded_samples();
            if (send_ok && streamed_samples < total_samples) {
                const size_t remaining_ms =
                    ((total_samples - streamed_samples) * 1000ULL) / oracle::AudioIO::kMicSampleRateHz;
                if (remaining_ms >= 100) {
                    ESP_LOGI(kTag, "Catching up %u ms of buffered speech to Gemini...",
                             static_cast<unsigned>(remaining_ms));
                }
                while (streamed_samples < total_samples) {
                    const size_t to_send = std::min(total_samples - streamed_samples, kCatchupBatchSamples);
                    if (gemini.send_audio_chunk(audio.recorded_data() + streamed_samples, to_send) != ESP_OK) {
                        send_ok = false;
                        break;
                    }
                    streamed_samples += to_send;
                }
            }

            if (!send_ok || gemini.end_turn() != ESP_OK) {
                ESP_LOGE(kTag, "Could not deliver recording to Gemini");
                gemini.disconnect();
                set_visual_mode(oracle::LedMode::kError);
                vTaskDelay(pdMS_TO_TICKS(400));
                set_visual_mode(oracle::LedMode::kIdle);
                app_state.store(AppState::kIdle);
                continue;
            }

            ESP_LOGI(kTag, "Waiting for Oracle response...");

            bool playback_started = false;
            bool aborted = false;
            size_t reply_samples = 0;
            size_t rx_chunks = 0;
            int64_t last_chunk_us = 0;
            uint32_t max_gap_ms = 0;

            esp_err_t rx_err = gemini.receive_turn(
                [&](const int16_t* pcm_24k, size_t count) -> esp_err_t {
                    const int64_t now_us = esp_timer_get_time();
                    if (last_chunk_us != 0) {
                        const uint32_t gap_ms = static_cast<uint32_t>((now_us - last_chunk_us) / 1000LL);
                        if (gap_ms > max_gap_ms) max_gap_ms = gap_ms;
                    }
                    last_chunk_us = now_us;
                    ++rx_chunks;

                    if (!playback_started) {
                        playback_started = true;
                        app_state.store(AppState::kPlaying);
                        sync_character_color();
                        set_visual_mode(oracle::LedMode::kPlaying); // Active character's response color
                        esp_err_t berr = audio.start_stream_playback(cfg.speaker_volume_pct, 900);
                        if (berr != ESP_OK) return berr;
                    }
                    return audio.push_stream_pcm(pcm_24k, count);
                },
                [&]() -> bool {
                    if (button.update()) {
                        aborted = true;
                        return true;
                    }
                    return false;
                },
                reply_samples);

            if (playback_started) {
                audio.finish_stream_playback(aborted, [&]() { return button.update(); });
            }

            if (rx_err != ESP_OK) {
                ESP_LOGE(kTag, "Gemini response failed (%s)", esp_err_to_name(rx_err));
                set_visual_mode(oracle::LedMode::kError);
                vTaskDelay(pdMS_TO_TICKS(400));
            } else {
                const uint32_t reply_ms = static_cast<uint32_t>(
                    (reply_samples * 1000ULL) / oracle::AudioIO::kSpkSampleRateHz);
                ESP_LOGI(kTag, "Oracle finished speaking (%lu ms audio, chunks=%u, max_gap=%lu ms, underruns=%lu)",
                         static_cast<unsigned long>(reply_ms),
                         static_cast<unsigned>(rx_chunks),
                         static_cast<unsigned long>(max_gap_ms),
                         static_cast<unsigned long>(audio.stream_underruns()));
            }
        } else {
            app_state.store(AppState::kPlaying);
            set_visual_mode(oracle::LedMode::kPlaying);
            ESP_LOGI(kTag, "Replaying local recording over speaker...");
            esp_err_t play_err = audio.play_recorded(cfg.speaker_volume_pct);
            if (play_err != ESP_OK) {
                ESP_LOGE(kTag, "Playback error: %s", esp_err_to_name(play_err));
            } else {
                ESP_LOGI(kTag, "Playback complete");
            }
        }

        set_visual_mode(oracle::LedMode::kIdle);
        app_state.store(AppState::kIdle);
    }
}
