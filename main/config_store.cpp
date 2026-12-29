#include "config_store.hpp"

#include <algorithm>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

namespace oracle {

namespace {
constexpr const char* kTag = "cfg_store";
constexpr const char* kNvsNamespace = "oracle_cfg";

void read_nvs_string(nvs_handle_t h, const char* key, std::string& out) {
    size_t required = 0;
    if (nvs_get_str(h, key, nullptr, &required) == ESP_OK && required > 1) {
        std::string tmp(required - 1, '\0');
        if (nvs_get_str(h, key, tmp.data(), &required) == ESP_OK) {
            out = std::move(tmp);
        }
    }
}
} // namespace

ConfigStore::~ConfigStore() {
    if (mutex_ != nullptr) {
        vSemaphoreDelete(mutex_);
        mutex_ = nullptr;
    }
}

esp_err_t ConfigStore::init() {
    if (mutex_ == nullptr) {
        mutex_ = xSemaphoreCreateMutex();
    }

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(kTag, "Erasing and re-initializing NVS flash");
        err = nvs_flash_erase();
        if (err == ESP_OK) {
            err = nvs_flash_init();
        }
    }
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "nvs_flash_init failed: %s", esp_err_to_name(err));
        return err;
    }

    // Start from Kconfig defaults
    OracleConfig loaded;
    loaded.api_key = CONFIG_ORACLE_GEMINI_API_KEY;
    loaded.model = CONFIG_ORACLE_GEMINI_MODEL;
    loaded.voice = CONFIG_ORACLE_GEMINI_VOICE;
    loaded.system_prompt = CONFIG_ORACLE_SYSTEM_PROMPT;
    loaded.mic_gain_shift = CONFIG_ORACLE_MIC_GAIN_SHIFT;
    loaded.speaker_volume_pct = CONFIG_ORACLE_SPEAKER_VOLUME_PCT;
    loaded.loopback_only = false;
    loaded.apa106_count = CONFIG_ORACLE_APA106_COUNT;
    loaded.apa106_brightness_pct = CONFIG_ORACLE_APA106_BRIGHTNESS_PCT;
    loaded.apa106_idle_glow = true;
#if CONFIG_ORACLE_TAILSCALE_ENABLE
    loaded.tailscale_enabled = true;
#else
    loaded.tailscale_enabled = (std::string(CONFIG_ORACLE_TAILSCALE_AUTH_KEY).size() > 0);
#endif
    loaded.tailscale_hostname = CONFIG_ORACLE_TAILSCALE_HOSTNAME;
    loaded.tailscale_auth_key = CONFIG_ORACLE_TAILSCALE_AUTH_KEY;

    // Overlay any user-saved values from NVS
    nvs_handle_t handle = 0;
    if (nvs_open(kNvsNamespace, NVS_READONLY, &handle) == ESP_OK) {
        read_nvs_string(handle, "api_key", loaded.api_key);
        read_nvs_string(handle, "model", loaded.model);
        read_nvs_string(handle, "voice", loaded.voice);
        read_nvs_string(handle, "prompt", loaded.system_prompt);
        read_nvs_string(handle, "ts_host", loaded.tailscale_hostname);
        read_nvs_string(handle, "ts_key", loaded.tailscale_auth_key);

        int32_t val = 0;
        if (nvs_get_i32(handle, "mic_shift", &val) == ESP_OK) {
            loaded.mic_gain_shift = std::clamp<int>(static_cast<int>(val), 8, 16);
        }
        if (nvs_get_i32(handle, "spk_vol", &val) == ESP_OK) {
            loaded.speaker_volume_pct = std::clamp<int>(static_cast<int>(val), 0, 100);
        }
        if (nvs_get_i32(handle, "apa_cnt", &val) == ESP_OK) {
            loaded.apa106_count = std::clamp<int>(static_cast<int>(val), 0, 64);
        }
        if (nvs_get_i32(handle, "apa_bri", &val) == ESP_OK) {
            loaded.apa106_brightness_pct = std::clamp<int>(static_cast<int>(val), 0, 100);
        }
        uint8_t lb = 0;
        if (nvs_get_u8(handle, "loopback", &lb) == ESP_OK) {
            loaded.loopback_only = (lb != 0);
        }
        uint8_t apa_idle = 1;
        if (nvs_get_u8(handle, "apa_idle", &apa_idle) == ESP_OK) {
            loaded.apa106_idle_glow = (apa_idle != 0);
        }
        uint8_t ts_en = 0;
        if (nvs_get_u8(handle, "ts_en", &ts_en) == ESP_OK) {
            loaded.tailscale_enabled = (ts_en != 0);
        }
        nvs_close(handle);
    }

    if (xSemaphoreTake(mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
        cfg_ = std::move(loaded);
        xSemaphoreGive(mutex_);
    }

    ESP_LOGI(kTag, "Config loaded: model='%s', voice='%s', key=%s, mic_shift=%d, vol=%d%%, loopback=%s",
             cfg_.model.c_str(),
             cfg_.voice.c_str(),
             cfg_.api_key.empty() ? "<unset>" : "<set>",
             cfg_.mic_gain_shift,
             cfg_.speaker_volume_pct,
             cfg_.loopback_only ? "on" : "off");
    return ESP_OK;
}

OracleConfig ConfigStore::get() const {
    OracleConfig copy;
    if (mutex_ != nullptr && xSemaphoreTake(mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
        copy = cfg_;
        xSemaphoreGive(mutex_);
    }
    return copy;
}

esp_err_t ConfigStore::update(const OracleConfig& next,
                              bool keep_existing_key_if_empty,
                              bool clear_tailscale_key) {
    OracleConfig merged = next;
    merged.mic_gain_shift = std::clamp(merged.mic_gain_shift, 8, 16);
    merged.speaker_volume_pct = std::clamp(merged.speaker_volume_pct, 0, 100);
    merged.apa106_count = std::clamp(merged.apa106_count, 0, 64);
    merged.apa106_brightness_pct = std::clamp(merged.apa106_brightness_pct, 0, 100);

    if (mutex_ != nullptr && xSemaphoreTake(mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
        if (keep_existing_key_if_empty && merged.api_key.empty()) {
            merged.api_key = cfg_.api_key;
        }
        if (clear_tailscale_key) {
            merged.tailscale_auth_key.clear();
        } else if (keep_existing_key_if_empty && merged.tailscale_auth_key.empty()) {
            merged.tailscale_auth_key = cfg_.tailscale_auth_key;
        }
        if (merged.model.empty()) {
            merged.model = cfg_.model;
        }
        if (merged.voice.empty()) {
            merged.voice = cfg_.voice;
        }
        if (merged.tailscale_hostname.empty()) {
            merged.tailscale_hostname = "nye-oracle";
        }
        cfg_ = merged;
        xSemaphoreGive(mutex_);
    }

    nvs_handle_t handle = 0;
    esp_err_t err = nvs_open(kNvsNamespace, NVS_READWRITE, &handle);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "nvs_open(RW) failed: %s", esp_err_to_name(err));
        return err;
    }

    nvs_set_str(handle, "api_key", merged.api_key.c_str());
    nvs_set_str(handle, "model", merged.model.c_str());
    nvs_set_str(handle, "voice", merged.voice.c_str());
    nvs_set_str(handle, "prompt", merged.system_prompt.c_str());
    nvs_set_i32(handle, "mic_shift", merged.mic_gain_shift);
    nvs_set_i32(handle, "spk_vol", merged.speaker_volume_pct);
    nvs_set_i32(handle, "apa_cnt", merged.apa106_count);
    nvs_set_i32(handle, "apa_bri", merged.apa106_brightness_pct);
    nvs_set_u8(handle, "apa_idle", merged.apa106_idle_glow ? 1 : 0);
    nvs_set_u8(handle, "loopback", merged.loopback_only ? 1 : 0);
    nvs_set_u8(handle, "ts_en", merged.tailscale_enabled ? 1 : 0);
    nvs_set_str(handle, "ts_host", merged.tailscale_hostname.c_str());
    nvs_set_str(handle, "ts_key", merged.tailscale_auth_key.c_str());
    err = nvs_commit(handle);
    nvs_close(handle);

    if (err == ESP_OK) {
        ESP_LOGI(kTag, "Saved config to NVS (model='%s', voice='%s', vol=%d%%, shift=%d, loopback=%s)",
                 merged.model.c_str(), merged.voice.c_str(),
                 merged.speaker_volume_pct, merged.mic_gain_shift,
                 merged.loopback_only ? "on" : "off");
    }
    return err;
}

} // namespace oracle
