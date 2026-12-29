#include "wifi_manager.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <map>

#include "captive_portal.hpp"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"

namespace oracle {

namespace {
constexpr const char* kTag = "wifi_mgr";
constexpr EventBits_t kBitGotIp       = BIT0;
constexpr EventBits_t kBitDisconnected = BIT1;
constexpr EventBits_t kBitReconnectReq = BIT2;
constexpr EventBits_t kBitStaStarted   = BIT3;
} // namespace

WifiManager::~WifiManager() {
    if (supervisor_task_ != nullptr) {
        vTaskDelete(supervisor_task_);
        supervisor_task_ = nullptr;
    }
    if (events_ != nullptr) {
        vEventGroupDelete(events_);
        events_ = nullptr;
    }
    if (info_mutex_ != nullptr) {
        vSemaphoreDelete(info_mutex_);
        info_mutex_ = nullptr;
    }
    if (scan_mutex_ != nullptr) {
        vSemaphoreDelete(scan_mutex_);
        scan_mutex_ = nullptr;
    }
}

esp_err_t WifiManager::start(WifiStore* store, ReadyCallback on_ready) {
    store_ = store;
    on_ready_ = std::move(on_ready);
    info_mutex_ = xSemaphoreCreateMutex();
    scan_mutex_ = xSemaphoreCreateMutex();
    events_ = xEventGroupCreate();

    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }

    esp_netif_create_default_wifi_sta();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init_cfg);
    if (err != ESP_OK) {
        return err;
    }

    err = esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &WifiManager::event_handler, this, nullptr);
    if (err != ESP_OK) return err;

    err = esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &WifiManager::event_handler, this, nullptr);
    if (err != ESP_OK) return err;

    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) return err;

    err = esp_wifi_start();
    if (err != ESP_OK) return err;

    BaseType_t ok = xTaskCreatePinnedToCore(
        &WifiManager::supervisor_entry, "wifi_sup", 8192, this, 4, &supervisor_task_, 0);
    if (ok != pdPASS) {
        ESP_LOGE(kTag, "Failed to start WiFi supervisor task");
        return ESP_ERR_NO_MEM;
    }

    return ESP_OK;
}

void WifiManager::trigger_reconnect() {
    if (events_ != nullptr) {
        ESP_LOGI(kTag, "WiFi failover reconnect requested");
        xEventGroupSetBits(events_, kBitReconnectReq);
    }
}

std::string WifiManager::ip_address() const {
    std::string out;
    if (info_mutex_ != nullptr && xSemaphoreTake(info_mutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
        out = ip_address_;
        xSemaphoreGive(info_mutex_);
    }
    return out;
}

WifiStatusInfo WifiManager::status() const {
    WifiStatusInfo info;
    info.connected = connected_.load();
    info.upstream_ok = upstream_ok_.load();
    if (info_mutex_ != nullptr && xSemaphoreTake(info_mutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
        info.ssid = ssid_;
        info.ip_address = ip_address_;
        info.state_detail = state_detail_;
        xSemaphoreGive(info_mutex_);
    }
    return info;
}

void WifiManager::set_state_info(bool conn, bool upstream, const std::string& ssid,
                                 const std::string& ip, const std::string& detail) {
    connected_.store(conn);
    upstream_ok_.store(upstream);
    if (info_mutex_ != nullptr && xSemaphoreTake(info_mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
        ssid_ = ssid;
        ip_address_ = ip;
        state_detail_ = detail;
        xSemaphoreGive(info_mutex_);
    }
}

void WifiManager::event_handler(void* arg, esp_event_base_t event_base,
                                int32_t event_id, void* event_data) {
    auto* self = static_cast<WifiManager*>(arg);
    if (event_base == WIFI_EVENT) {
        if (event_id == WIFI_EVENT_STA_START) {
            xEventGroupSetBits(self->events_, kBitStaStarted);
        } else if (event_id == WIFI_EVENT_STA_DISCONNECTED) {
            const auto* disc = static_cast<const wifi_event_sta_disconnected_t*>(event_data);
            if (!self->trying_connect_.load()) {
                ESP_LOGW(kTag, "WiFi disconnected (reason=%d)", disc ? static_cast<int>(disc->reason) : -1);
                self->set_state_info(false, false, "", "", "disconnected");
            }
            xEventGroupClearBits(self->events_, kBitGotIp);
            xEventGroupSetBits(self->events_, kBitDisconnected);
        }
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        const auto* evt = static_cast<const ip_event_got_ip_t*>(event_data);
        char ip_buf[32];
        std::snprintf(ip_buf, sizeof(ip_buf), IPSTR, IP2STR(&evt->ip_info.ip));
        if (self->info_mutex_ != nullptr && xSemaphoreTake(self->info_mutex_, pdMS_TO_TICKS(50)) == pdTRUE) {
            self->ip_address_ = ip_buf;
            xSemaphoreGive(self->info_mutex_);
        }
        self->connected_.store(true);
        xEventGroupClearBits(self->events_, kBitDisconnected);
        xEventGroupSetBits(self->events_, kBitGotIp);
    }
}

bool WifiManager::connect_single_network(const WifiNetwork& net, int max_attempts) {
    wifi_config_t wifi_cfg{};
    std::strncpy(reinterpret_cast<char*>(wifi_cfg.sta.ssid),
                 net.ssid.c_str(), sizeof(wifi_cfg.sta.ssid) - 1);
    std::strncpy(reinterpret_cast<char*>(wifi_cfg.sta.password),
                 net.password.c_str(), sizeof(wifi_cfg.sta.password) - 1);
    wifi_cfg.sta.threshold.authmode =
        net.password.empty() ? WIFI_AUTH_OPEN : WIFI_AUTH_WPA_WPA2_PSK;
    wifi_cfg.sta.pmf_cfg.capable = true;
    wifi_cfg.sta.pmf_cfg.required = false;

    trying_connect_.store(true);
    set_state_info(false, false, net.ssid, "", "connecting");

    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(150));

    if (esp_wifi_set_config(WIFI_IF_STA, &wifi_cfg) != ESP_OK) {
        trying_connect_.store(false);
        return false;
    }

    for (int attempt = 1; attempt <= max_attempts; ++attempt) {
        if ((xEventGroupGetBits(events_) & kBitReconnectReq) != 0) {
            trying_connect_.store(false);
            return false;
        }

        xEventGroupClearBits(events_, kBitGotIp | kBitDisconnected);
        ESP_LOGI(kTag, "Connecting to '%s' (%s, attempt %d/%d)...",
                 net.ssid.c_str(),
                 net.password.empty() ? "open" : "secured",
                 attempt, max_attempts);

        if (esp_wifi_connect() != ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }

        const EventBits_t bits = xEventGroupWaitBits(
            events_,
            kBitGotIp | kBitDisconnected | kBitReconnectReq,
            pdFALSE,
            pdFALSE,
            pdMS_TO_TICKS(10000));

        if ((bits & kBitReconnectReq) != 0) {
            trying_connect_.store(false);
            return false;
        }
        if ((bits & kBitGotIp) != 0) {
            trying_connect_.store(false);
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(400));
    }

    trying_connect_.store(false);
    return false;
}

void WifiManager::supervisor_entry(void* arg) {
    static_cast<WifiManager*>(arg)->supervisor_loop();
}

void WifiManager::supervisor_loop() {
    xEventGroupWaitBits(events_, kBitStaStarted, pdFALSE, pdTRUE, pdMS_TO_TICKS(5000));

    while (true) {
        xEventGroupClearBits(events_, kBitReconnectReq);

        const std::vector<WifiNetwork> networks = (store_ != nullptr) ? store_->list() : std::vector<WifiNetwork>{};
        if (networks.empty()) {
            set_state_info(false, false, "", "", "no networks configured");
            ESP_LOGW(kTag, "No WiFi networks configured. Set one in menuconfig or /wifi.");
            xEventGroupWaitBits(events_, kBitReconnectReq, pdTRUE, pdFALSE, pdMS_TO_TICKS(30000));
            continue;
        }

        int lan_fallback_idx = -1;
        bool achieved_upstream = false;
        bool aborted_for_reload = false;

        for (size_t i = 0; i < networks.size(); ++i) {
            if ((xEventGroupGetBits(events_) & kBitReconnectReq) != 0) {
                aborted_for_reload = true;
                break;
            }

            const auto& net = networks[i];
            if (!connect_single_network(net, 2)) {
                if ((xEventGroupGetBits(events_) & kBitReconnectReq) != 0) {
                    aborted_for_reload = true;
                    break;
                }
                ESP_LOGW(kTag, "Failed to associate/DHCP on '%s'; falling through...", net.ssid.c_str());
                continue;
            }

            const std::string ip = ip_address();
            ESP_LOGI(kTag, "Connected to '%s' (IP: %s) — checking upstream / captive portal...",
                     net.ssid.c_str(), ip.c_str());
            set_state_info(true, false, net.ssid, ip, "checking upstream");

            // Notify immediately so the web server starts on LAN IP right away
            if (on_ready_) {
                on_ready_(status());
            }

            const UpstreamResult up = check_and_agree_captive_portal();
            if (up == UpstreamResult::kOnline || up == UpstreamResult::kPortalAgreed) {
                const std::string detail = (up == UpstreamResult::kPortalAgreed) ? "portal agreed" : "online";
                set_state_info(true, true, net.ssid, ip, detail);
                ESP_LOGI(kTag, "WiFi ready on '%s' (%s, IP: %s)", net.ssid.c_str(), detail.c_str(), ip.c_str());
                if (on_ready_) {
                    on_ready_(status());
                }
                achieved_upstream = true;
                break;
            }

            if (lan_fallback_idx < 0) {
                lan_fallback_idx = static_cast<int>(i);
            }
            const char* reason = (up == UpstreamResult::kPortalFailed) ? "captive portal blocked" : "no upstream internet";
            set_state_info(true, false, net.ssid, ip, reason);

            if (i + 1 < networks.size()) {
                ESP_LOGW(kTag, "'%s' has %s; falling through to next saved network...",
                         net.ssid.c_str(), reason);
            } else {
                ESP_LOGW(kTag, "'%s' has %s (last network in list)", net.ssid.c_str(), reason);
            }
        }

        if (aborted_for_reload) {
            continue;
        }

        if (achieved_upstream) {
            // Connected with verified internet! Wait until disconnect or user-triggered reconnect.
            xEventGroupWaitBits(events_, kBitDisconnected | kBitReconnectReq, pdTRUE, pdFALSE, portMAX_DELAY);
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }

        // No network had upstream internet; keep LAN access on the first working LAN network
        // so the user can still reach the Web UI (/wifi) while retrying periodically.
        if (lan_fallback_idx >= 0) {
            const auto& fb = networks[static_cast<size_t>(lan_fallback_idx)];
            if (!connected_.load() || status().ssid != fb.ssid) {
                ESP_LOGW(kTag, "Keeping LAN-only fallback on '%s' so Web UI stays reachable; retrying list in 45s",
                         fb.ssid.c_str());
                if (connect_single_network(fb, 1)) {
                    const std::string ip = ip_address();
                    set_state_info(true, false, fb.ssid, ip, "LAN only (no upstream)");
                    if (on_ready_) {
                        on_ready_(status());
                    }
                }
            } else {
                ESP_LOGW(kTag, "Staying on '%s' (LAN only); retrying ordered WiFi list in 45s",
                         fb.ssid.c_str());
            }
        } else {
            ESP_LOGW(kTag, "No saved WiFi networks reachable; retrying in 15s");
        }

        const uint32_t retry_ms = (lan_fallback_idx >= 0) ? 45000 : 15000;
        xEventGroupWaitBits(events_, kBitReconnectReq, pdTRUE, pdFALSE, pdMS_TO_TICKS(retry_ms));
    }
}

std::vector<ScannedAp> WifiManager::scan_nearby() {
    std::vector<ScannedAp> results;
    if (scan_mutex_ == nullptr || xSemaphoreTake(scan_mutex_, pdMS_TO_TICKS(500)) != pdTRUE) {
        return results;
    }

    wifi_scan_config_t scan_cfg{};
    scan_cfg.show_hidden = false;
    scan_cfg.scan_type = WIFI_SCAN_TYPE_ACTIVE;

    esp_err_t err = esp_wifi_scan_start(&scan_cfg, true);
    if (err == ESP_OK) {
        uint16_t count = 0;
        esp_wifi_scan_get_ap_num(&count);
        const uint16_t limit = std::min<uint16_t>(count, 24);
        if (limit > 0) {
            std::vector<wifi_ap_record_t> recs(limit);
            uint16_t actual = limit;
            if (esp_wifi_scan_get_ap_records(&actual, recs.data()) == ESP_OK) {
                std::map<std::string, ScannedAp> dedup;
                for (uint16_t i = 0; i < actual; ++i) {
                    std::string ssid(reinterpret_cast<const char*>(recs[i].ssid));
                    if (ssid.empty()) continue;
                    const bool is_open = (recs[i].authmode == WIFI_AUTH_OPEN);
                    auto it = dedup.find(ssid);
                    if (it == dedup.end() || recs[i].rssi > it->second.rssi) {
                        dedup[ssid] = ScannedAp{ssid, recs[i].rssi, is_open};
                    }
                }
                for (auto& kv : dedup) {
                    results.push_back(std::move(kv.second));
                }
                std::sort(results.begin(), results.end(),
                          [](const ScannedAp& a, const ScannedAp& b) { return a.rssi > b.rssi; });
            }
        }
    } else {
        ESP_LOGW(kTag, "WiFi scan failed: %s", esp_err_to_name(err));
    }

    xSemaphoreGive(scan_mutex_);
    return results;
}

} // namespace oracle
