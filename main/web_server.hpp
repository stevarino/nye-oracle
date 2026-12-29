#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "character_store.hpp"
#include "config_store.hpp"
#include "esp_err.h"
#include "esp_http_server.h"
#include "tailscale_manager.hpp"
#include "wifi_manager.hpp"
#include "wifi_store.hpp"

namespace oracle {

struct DeviceStatus {
    const char* state = "idle";
    std::string ip_address;
    std::string wifi_ssid;
    std::string wifi_detail;
    bool wifi_upstream = false;
    bool ts_enabled = false;
    bool ts_connected = false;
    std::string ts_state;
    std::string ts_vpn_ip;
    std::string ts_auth_url;
    bool gemini_connected = false;
    bool loopback_mode = false;
    std::string active_character_id;
    std::string active_character_name;
    std::string active_character_voice;
    uint32_t uptime_sec = 0;
    uint32_t recordings_count = 0;
    uint32_t last_recording_ms = 0;
    int16_t last_peak_amplitude = 0;
    int battery_mv = 0;
    int battery_pct = -1;
    uint32_t free_heap_bytes = 0;
    uint32_t free_psram_bytes = 0;
};

struct AudioSnapshot {
    const int16_t* samples = nullptr;
    size_t sample_count = 0;
    uint32_t sample_rate_hz = 16000;
};

class WebServer {
public:
    using StatusProvider = std::function<DeviceStatus()>;
    using TestToneCallback = std::function<void()>;
    using WavProvider = std::function<AudioSnapshot()>;
    using ConfigGetter = std::function<OracleConfig()>;
    using ConfigSetter = std::function<esp_err_t(const OracleConfig&)>;
    using ResetSessionCallback = std::function<void()>;
    using CharactersLister = std::function<std::vector<Character>()>;
    using ActiveCharIdGetter = std::function<std::string()>;
    using CharacterSaver = std::function<esp_err_t(const Character&, bool activate, std::string& out_id)>;
    using CharacterActivator = std::function<esp_err_t(const std::string& id)>;
    using CharacterDeleter = std::function<esp_err_t(const std::string& id)>;
    using WifiLister = std::function<std::vector<WifiNetwork>()>;
    using WifiSaver = std::function<esp_err_t(const WifiNetwork&, bool clear_pass, std::string& out_id)>;
    using WifiMover = std::function<esp_err_t(const std::string& id, int delta)>;
    using WifiDeleter = std::function<esp_err_t(const std::string& id)>;
    using WifiReconnector = std::function<void()>;
    using WifiScanner = std::function<std::vector<ScannedAp>()>;
    using WifiStatusGetter = std::function<WifiStatusInfo()>;
    using TailscaleStatusGetter = std::function<TailscaleStatus()>;
    using TailscaleConfigSetter = std::function<esp_err_t(bool enabled, const std::string& hostname,
                                                          const std::string& auth_key, bool clear_key)>;
    using TailscaleResetter = std::function<void()>;

    struct Callbacks {
        StatusProvider get_status;
        TestToneCallback on_test_tone;
        WavProvider get_wav;
        ConfigGetter get_config;
        ConfigSetter set_config;
        ResetSessionCallback on_reset_session;
        CharactersLister list_characters;
        ActiveCharIdGetter get_active_character_id;
        CharacterSaver save_character;
        CharacterActivator activate_character;
        CharacterDeleter delete_character;
        WifiLister list_wifi;
        WifiSaver save_wifi;
        WifiMover move_wifi;
        WifiDeleter delete_wifi;
        WifiReconnector reconnect_wifi;
        WifiScanner scan_wifi;
        WifiStatusGetter get_wifi_status;
        TailscaleStatusGetter get_tailscale_status;
        TailscaleConfigSetter set_tailscale_config;
        TailscaleResetter reset_tailscale;
    };

    WebServer() = default;
    ~WebServer();

    WebServer(const WebServer&) = delete;
    WebServer& operator=(const WebServer&) = delete;

    esp_err_t start(Callbacks&& callbacks);
    void stop();
    bool is_running() const { return server_ != nullptr; }

private:
    static esp_err_t read_body(httpd_req_t* req, size_t max_bytes, std::string& out);

    static esp_err_t handle_index(httpd_req_t* req);
    static esp_err_t handle_characters_page(httpd_req_t* req);
    static esp_err_t handle_wifi_page(httpd_req_t* req);
    static esp_err_t handle_logs(httpd_req_t* req);
    static esp_err_t handle_logs_clear(httpd_req_t* req);
    static esp_err_t handle_status(httpd_req_t* req);
    static esp_err_t handle_test_tone(httpd_req_t* req);
    static esp_err_t handle_recording_wav(httpd_req_t* req);
    static esp_err_t handle_get_config(httpd_req_t* req);
    static esp_err_t handle_post_config(httpd_req_t* req);
    static esp_err_t handle_reset_session(httpd_req_t* req);
    static esp_err_t handle_list_characters(httpd_req_t* req);
    static esp_err_t handle_save_character(httpd_req_t* req);
    static esp_err_t handle_activate_character(httpd_req_t* req);
    static esp_err_t handle_delete_character(httpd_req_t* req);
    static esp_err_t handle_list_wifi(httpd_req_t* req);
    static esp_err_t handle_save_wifi(httpd_req_t* req);
    static esp_err_t handle_move_wifi(httpd_req_t* req);
    static esp_err_t handle_delete_wifi(httpd_req_t* req);
    static esp_err_t handle_reconnect_wifi(httpd_req_t* req);
    static esp_err_t handle_scan_wifi(httpd_req_t* req);
    static esp_err_t handle_get_tailscale(httpd_req_t* req);
    static esp_err_t handle_post_tailscale(httpd_req_t* req);
    static esp_err_t handle_reset_tailscale(httpd_req_t* req);

    httpd_handle_t server_ = nullptr;
    Callbacks cb_{};
};

} // namespace oracle
