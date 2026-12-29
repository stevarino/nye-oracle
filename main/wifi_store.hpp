#pragma once

#include <string>
#include <vector>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace oracle {

struct WifiNetwork {
    std::string id;
    std::string ssid;
    std::string password; // Empty string = open network
};

class WifiStore {
public:
    static constexpr size_t kMaxNetworks = 16;

    WifiStore() = default;
    ~WifiStore();

    WifiStore(const WifiStore&) = delete;
    WifiStore& operator=(const WifiStore&) = delete;

    // Initializes NVS storage and seeds entry #1 from Kconfig WiFi settings if empty.
    esp_err_t init(const std::string& default_ssid, const std::string& default_password);

    // Returns networks in priority order (index 0 = highest priority).
    std::vector<WifiNetwork> list() const;

    // Adds a new network (if net.id is empty) or updates an existing entry.
    // When editing an existing entry, if keep_existing_password is true and net.password is empty,
    // the previously stored password is kept; set clear_password=true to switch to open network.
    esp_err_t save(const WifiNetwork& net, bool clear_password, std::string& out_id);

    // Moves a network up (delta = -1) or down (delta = +1) in priority order.
    esp_err_t move(const std::string& id, int delta);

    // Removes a network by ID.
    esp_err_t remove(const std::string& id);

private:
    esp_err_t open_nvs(bool read_write, uint32_t& out_handle) const;
    esp_err_t persist_order_locked(uint32_t raw_handle) const;
    void load_from_nvs_locked();

    mutable SemaphoreHandle_t mutex_ = nullptr;
    const char* partition_name_ = nullptr;
    std::vector<WifiNetwork> networks_;
    uint32_t next_id_ = 1;
};

} // namespace oracle
