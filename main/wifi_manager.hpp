#pragma once

#include <atomic>
#include <functional>
#include <string>
#include <vector>

#include "esp_err.h"
#include "esp_event.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "wifi_store.hpp"

namespace oracle {

struct ScannedAp {
    std::string ssid;
    int rssi = 0;
    bool open = false;
};

struct WifiStatusInfo {
    bool connected = false;
    bool upstream_ok = false;
    std::string ssid;
    std::string ip_address;
    std::string state_detail; // e.g., "online", "portal agreed", "no upstream", "connecting"
};

class WifiManager {
public:
    using ReadyCallback = std::function<void(const WifiStatusInfo&)>;

    WifiManager() = default;
    ~WifiManager();

    WifiManager(const WifiManager&) = delete;
    WifiManager& operator=(const WifiManager&) = delete;

    esp_err_t start(WifiStore* store, ReadyCallback on_ready);

    // Triggers an immediate reconnection pass starting from priority #1.
    void trigger_reconnect();

    // Connects specifically to a saved network (or falls through if it fails).
    std::vector<ScannedAp> scan_nearby();

    bool is_connected() const { return connected_.load(); }
    bool has_upstream() const { return upstream_ok_.load(); }
    std::string ip_address() const;
    WifiStatusInfo status() const;

private:
    static void event_handler(void* arg, esp_event_base_t event_base,
                              int32_t event_id, void* event_data);
    static void supervisor_entry(void* arg);

    void supervisor_loop();
    bool connect_single_network(const WifiNetwork& net, int max_attempts);
    void set_state_info(bool conn, bool upstream, const std::string& ssid,
                        const std::string& ip, const std::string& detail);

    WifiStore* store_ = nullptr;
    ReadyCallback on_ready_;

    std::atomic<bool> connected_{false};
    std::atomic<bool> upstream_ok_{false};
    std::atomic<bool> trying_connect_{false};

    mutable SemaphoreHandle_t info_mutex_ = nullptr;
    SemaphoreHandle_t scan_mutex_ = nullptr;
    EventGroupHandle_t events_ = nullptr;
    TaskHandle_t supervisor_task_ = nullptr;

    std::string ssid_;
    std::string ip_address_;
    std::string state_detail_ = "idle";
};

} // namespace oracle
