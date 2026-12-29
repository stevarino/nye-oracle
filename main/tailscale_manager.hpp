#pragma once

#include <atomic>
#include <string>

#include "config_store.hpp"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "microlink.h"

namespace oracle {

struct TailscaleStatus {
    bool enabled = false;
    bool connected = false;
    bool has_stored_creds = false;
    std::string state = "disabled";
    std::string vpn_ip;
    std::string auth_url;
    int peer_count = 0;
};

class TailscaleManager {
public:
    TailscaleManager() = default;
    ~TailscaleManager();

    TailscaleManager(const TailscaleManager&) = delete;
    TailscaleManager& operator=(const TailscaleManager&) = delete;

    esp_err_t init();

    // Starts, rebinds (on WiFi switch), or stops MicroLink according to `cfg`.
    esp_err_t apply_config(const OracleConfig& cfg, bool force_restart = false);

    // Notifies MicroLink that the underlying WiFi interface changed.
    void on_network_changed();

    // Stops Tailscale and erases stored MicroLink machine/WireGuard keys from NVS.
    esp_err_t factory_reset();

    void stop();
    TailscaleStatus status() const;

private:
    static void state_callback(microlink_t* ml, microlink_state_t state, void* user_data);
    static const char* state_to_str(microlink_state_t state);
    void ensure_sntp_started();

    mutable SemaphoreHandle_t mutex_ = nullptr;
    microlink_t* ml_ = nullptr;
    bool sntp_started_ = false;
    bool running_ = false;
    std::string active_hostname_;
    std::string active_auth_key_;

    TailscaleStatus status_{};
};

} // namespace oracle
