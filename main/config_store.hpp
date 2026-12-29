#pragma once

#include <string>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace oracle {

struct OracleConfig {
    std::string api_key;
    std::string model;
    std::string voice;
    std::string system_prompt;
    int mic_gain_shift = 12;
    int speaker_volume_pct = 50;
    bool loopback_only = false;
    int apa106_count = 4;
    int apa106_brightness_pct = 50;
    bool apa106_idle_glow = true;
    bool tailscale_enabled = false;
    std::string tailscale_hostname;
    std::string tailscale_auth_key;
};

class ConfigStore {
public:
    ConfigStore() = default;
    ~ConfigStore();

    ConfigStore(const ConfigStore&) = delete;
    ConfigStore& operator=(const ConfigStore&) = delete;

    // Loads Kconfig defaults and overlays any values saved in NVS.
    esp_err_t init();

    OracleConfig get() const;

    // Saves updated fields to NVS (empty secret keys preserve existing values unless cleared).
    esp_err_t update(const OracleConfig& next,
                     bool keep_existing_key_if_empty = true,
                     bool clear_tailscale_key = false);

private:
    mutable SemaphoreHandle_t mutex_ = nullptr;
    OracleConfig cfg_{};
};

} // namespace oracle
