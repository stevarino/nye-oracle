#include "tailscale_manager.hpp"

#include <ctime>

#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "sdkconfig.h"

namespace oracle {

namespace {
constexpr const char* kTag = "tailscale";
} // namespace

TailscaleManager::~TailscaleManager() {
    stop();
    if (mutex_ != nullptr) {
        vSemaphoreDelete(mutex_);
        mutex_ = nullptr;
    }
}

esp_err_t TailscaleManager::init() {
    if (mutex_ == nullptr) {
        mutex_ = xSemaphoreCreateMutex();
    }

    // Keep internal MicroLink / WireGuard chatter to warnings and errors only;
    // high-level lifecycle milestones are logged cleanly under the "tailscale" tag.
    static constexpr const char* kQuietTags[] = {
        "ml_coord", "ml_coord_tls", "ml_h2", "ml_noise",
        "wg", "ml_wg_mgr", "ml_wg_ts", "ml_net_io",
        "ml_derp", "ml_stun", "ml_peer_nvs", "ml_filter", "microlink",
    };
    for (const char* tag : kQuietTags) {
        esp_log_level_set(tag, ESP_LOG_WARN);
    }

    status_.has_stored_creds = microlink_has_stored_credentials();
    return ESP_OK;
}

const char* TailscaleManager::state_to_str(microlink_state_t state) {
    switch (state) {
        case ML_STATE_IDLE:         return "idle";
        case ML_STATE_WIFI_WAIT:    return "wifi_wait";
        case ML_STATE_CONNECTING:   return "connecting";
        case ML_STATE_REGISTERING:  return "registering";
        case ML_STATE_CONNECTED:    return "connected";
        case ML_STATE_RECONNECTING: return "reconnecting";
        case ML_STATE_AUTH_FAILED:  return "auth_failed";
        case ML_STATE_NEEDS_LOGIN:  return "needs_login";
        case ML_STATE_ERROR:
        default:                    return "error";
    }
}

void TailscaleManager::ensure_sntp_started() {
    if (sntp_started_) {
        return;
    }
    esp_sntp_config_t sntp_cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    if (esp_netif_sntp_init(&sntp_cfg) == ESP_OK) {
        sntp_started_ = true;
        ESP_LOGI(kTag, "Syncing clock via SNTP (pool.ntp.org)...");
        esp_netif_sntp_sync_wait(pdMS_TO_TICKS(3000));
    }
}

void TailscaleManager::state_callback(microlink_t* ml, microlink_state_t state, void* user_data) {
    auto* self = static_cast<TailscaleManager*>(user_data);
    if (self == nullptr) return;

    std::string vpn_ip;
    std::string auth_url;
    int peers = 0;

    if (ml != nullptr) {
        const uint32_t ip = microlink_get_vpn_ip(ml);
        if (ip != 0) {
            char buf[20]{};
            microlink_ip_to_str(ip, buf);
            vpn_ip = buf;
        }
        if (state == ML_STATE_NEEDS_LOGIN) {
            char url_buf[MICROLINK_AUTH_URL_MAX]{};
            if (microlink_get_auth_url(ml, url_buf, sizeof(url_buf)) == ESP_OK) {
                auth_url = url_buf;
            }
        }
        peers = microlink_get_peer_count(ml);
    }

    const char* s = state_to_str(state);

    if (self->mutex_ != nullptr && xSemaphoreTake(self->mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
        self->status_.state = s;
        self->status_.connected = (state == ML_STATE_CONNECTED);
        self->status_.vpn_ip = vpn_ip;
        self->status_.auth_url = auth_url;
        self->status_.peer_count = peers;
        if (state == ML_STATE_CONNECTED) {
            self->status_.has_stored_creds = true;
        }
        xSemaphoreGive(self->mutex_);
    }

    if (state == ML_STATE_CONNECTED) {
        ESP_LOGI(kTag, "Tailscale CONNECTED! VPN IP: http://%s:%d/ (peers=%d)",
                 vpn_ip.c_str(), CONFIG_ORACLE_HTTP_PORT, peers);
    } else if (state == ML_STATE_NEEDS_LOGIN && !auth_url.empty()) {
        ESP_LOGW(kTag, "Tailscale login required — open this URL to authorize device: %s",
                 auth_url.c_str());
    } else if (state == ML_STATE_AUTH_FAILED) {
        ESP_LOGE(kTag, "Tailscale auth failed — check or regenerate your auth key on /wifi");
    } else {
        ESP_LOGI(kTag, "Tailscale state -> %s", s);
    }
}

void TailscaleManager::stop() {
    if (ml_ != nullptr) {
        ESP_LOGI(kTag, "Stopping Tailscale...");
        microlink_destroy(ml_);
        ml_ = nullptr;
    }
    running_ = false;
    if (mutex_ != nullptr && xSemaphoreTake(mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
        status_.enabled = false;
        status_.connected = false;
        status_.state = "disabled";
        status_.vpn_ip.clear();
        status_.auth_url.clear();
        status_.peer_count = 0;
        xSemaphoreGive(mutex_);
    }
}

esp_err_t TailscaleManager::apply_config(const OracleConfig& cfg, bool force_restart) {
    if (!cfg.tailscale_enabled) {
        stop();
        return ESP_OK;
    }

    const std::string host = cfg.tailscale_hostname.empty() ? "nye-oracle" : cfg.tailscale_hostname;

    if (running_ && ml_ != nullptr && !force_restart &&
        host == active_hostname_ && cfg.tailscale_auth_key == active_auth_key_) {
        ESP_LOGI(kTag, "Rebinding Tailscale to active network interface...");
        return microlink_rebind(ml_);
    }

    if (ml_ != nullptr) {
        microlink_destroy(ml_);
        ml_ = nullptr;
        running_ = false;
    }

    ensure_sntp_started();

    // MicroLink stores raw const char* pointers from microlink_config_t (shallow copy),
    // so persist both strings in member fields BEFORE calling microlink_init().
    active_hostname_ = host;
    active_auth_key_ = cfg.tailscale_auth_key;

    if (!active_auth_key_.empty() && active_auth_key_.rfind("tskey-api-", 0) == 0) {
        ESP_LOGW(kTag, "Provided key starts with 'tskey-api-' (API access token); Tailscale device registration requires an Auth Key ('tskey-auth-...') or leaving it blank for interactive login");
    }

    microlink_config_t ml_cfg{};
    ml_cfg.auth_key = active_auth_key_.empty() ? nullptr : active_auth_key_.c_str();
    ml_cfg.device_name = active_hostname_.c_str();
    ml_cfg.enable_derp = true;
    ml_cfg.enable_stun = true;
    ml_cfg.enable_disco = true;
    ml_cfg.max_peers = CONFIG_ML_MAX_PEERS;

    ESP_LOGI(kTag, "Initializing Tailscale (hostname='%s', auth=%s, key_len=%u)...",
             active_hostname_.c_str(),
             active_auth_key_.empty()
                 ? (microlink_has_stored_credentials() ? "stored session" : "interactive login")
                 : "auth key",
             static_cast<unsigned>(active_auth_key_.size()));

    ml_ = microlink_init(&ml_cfg);
    if (ml_ == nullptr) {
        ESP_LOGE(kTag, "microlink_init failed");
        if (mutex_ != nullptr && xSemaphoreTake(mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
            status_.enabled = true;
            status_.connected = false;
            status_.state = "error";
            xSemaphoreGive(mutex_);
        }
        return ESP_FAIL;
    }

    microlink_set_state_callback(ml_, &TailscaleManager::state_callback, this);

    if (mutex_ != nullptr && xSemaphoreTake(mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
        status_.enabled = true;
        status_.connected = false;
        status_.state = "connecting";
        status_.vpn_ip.clear();
        status_.auth_url.clear();
        xSemaphoreGive(mutex_);
    }

    esp_err_t err = microlink_start(ml_);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "microlink_start failed: %s", esp_err_to_name(err));
        microlink_destroy(ml_);
        ml_ = nullptr;
        return err;
    }

    running_ = true;
    return ESP_OK;
}

void TailscaleManager::on_network_changed() {
    if (running_ && ml_ != nullptr) {
        ESP_LOGI(kTag, "WiFi changed -> rebinding Tailscale");
        microlink_rebind(ml_);
    }
}

esp_err_t TailscaleManager::factory_reset() {
    stop();
    ESP_LOGW(kTag, "Resetting Tailscale identity/keys in NVS...");
    esp_err_t err = microlink_factory_reset();
    if (mutex_ != nullptr && xSemaphoreTake(mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
        status_.has_stored_creds = false;
        xSemaphoreGive(mutex_);
    }
    return err;
}

TailscaleStatus TailscaleManager::status() const {
    TailscaleStatus copy;
    if (mutex_ != nullptr && xSemaphoreTake(mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
        copy = status_;
        if (ml_ != nullptr && copy.connected) {
            copy.peer_count = microlink_get_peer_count(ml_);
        }
        xSemaphoreGive(mutex_);
    }
    return copy;
}

} // namespace oracle
