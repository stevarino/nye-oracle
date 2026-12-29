#include "wifi_store.hpp"

#include <algorithm>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

namespace oracle {

namespace {
constexpr const char* kTag = "wifi_store";
constexpr const char* kPartition = "chars";
constexpr const char* kNamespace = "wifi_nets";

std::string key_ssid(const std::string& id) { return "s_" + id; }
std::string key_pass(const std::string& id) { return "p_" + id; }

void read_nvs_str(nvs_handle_t h, const char* key, std::string& out) {
    out.clear();
    size_t required = 0;
    if (nvs_get_str(h, key, nullptr, &required) == ESP_OK && required > 1) {
        std::string tmp(required - 1, '\0');
        if (nvs_get_str(h, key, tmp.data(), &required) == ESP_OK) {
            out = std::move(tmp);
        }
    }
}
} // namespace

WifiStore::~WifiStore() {
    if (mutex_ != nullptr) {
        vSemaphoreDelete(mutex_);
        mutex_ = nullptr;
    }
}

esp_err_t WifiStore::open_nvs(bool read_write, uint32_t& out_handle) const {
    nvs_handle_t h = 0;
    const nvs_open_mode_t mode = read_write ? NVS_READWRITE : NVS_READONLY;
    esp_err_t err = (partition_name_ != nullptr)
        ? nvs_open_from_partition(partition_name_, kNamespace, mode, &h)
        : nvs_open(kNamespace, mode, &h);
    out_handle = static_cast<uint32_t>(h);
    return err;
}

esp_err_t WifiStore::init(const std::string& default_ssid, const std::string& default_password) {
    if (mutex_ == nullptr) {
        mutex_ = xSemaphoreCreateMutex();
    }

    esp_err_t err = nvs_flash_init_partition(kPartition);
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        err = nvs_flash_erase_partition(kPartition);
        if (err == ESP_OK) {
            err = nvs_flash_init_partition(kPartition);
        }
    }
    partition_name_ = (err == ESP_OK) ? kPartition : nullptr;

    if (xSemaphoreTake(mutex_, pdMS_TO_TICKS(500)) == pdTRUE) {
        load_from_nvs_locked();
        xSemaphoreGive(mutex_);
    }

    if (networks_.empty() && !default_ssid.empty()) {
        WifiNetwork seed;
        seed.ssid = default_ssid;
        seed.password = default_password;
        std::string id;
        save(seed, default_password.empty(), id);
        ESP_LOGI(kTag, "Seeded initial WiFi network '%s' from Kconfig (id=%s)",
                 seed.ssid.c_str(), id.c_str());
    }

    ESP_LOGI(kTag, "Loaded %u saved WiFi network(s)", static_cast<unsigned>(networks_.size()));
    return ESP_OK;
}

void WifiStore::load_from_nvs_locked() {
    networks_.clear();
    next_id_ = 1;

    uint32_t raw_h = 0;
    if (open_nvs(false, raw_h) != ESP_OK) {
        return;
    }
    nvs_handle_t h = static_cast<nvs_handle_t>(raw_h);

    uint32_t stored_next = 1;
    if (nvs_get_u32(h, "next_id", &stored_next) == ESP_OK && stored_next >= 1) {
        next_id_ = stored_next;
    }

    std::string order_csv;
    read_nvs_str(h, "order", order_csv);

    size_t pos = 0;
    while (pos < order_csv.size()) {
        size_t comma = order_csv.find(',', pos);
        std::string id = (comma == std::string::npos)
            ? order_csv.substr(pos)
            : order_csv.substr(pos, comma - pos);
        pos = (comma == std::string::npos) ? order_csv.size() : (comma + 1);
        if (id.empty()) continue;

        WifiNetwork net;
        net.id = id;
        read_nvs_str(h, key_ssid(id).c_str(), net.ssid);
        read_nvs_str(h, key_pass(id).c_str(), net.password);
        if (!net.ssid.empty()) {
            networks_.push_back(std::move(net));
        }
    }

    nvs_close(h);
}

esp_err_t WifiStore::persist_order_locked(uint32_t raw_handle) const {
    nvs_handle_t h = static_cast<nvs_handle_t>(raw_handle);
    std::string csv;
    for (size_t i = 0; i < networks_.size(); ++i) {
        if (i > 0) csv.push_back(',');
        csv += networks_[i].id;
    }
    esp_err_t err = nvs_set_str(h, "order", csv.c_str());
    if (err == ESP_OK) err = nvs_set_u32(h, "next_id", next_id_);
    return err;
}

std::vector<WifiNetwork> WifiStore::list() const {
    std::vector<WifiNetwork> copy;
    if (mutex_ != nullptr && xSemaphoreTake(mutex_, pdMS_TO_TICKS(200)) == pdTRUE) {
        copy = networks_;
        xSemaphoreGive(mutex_);
    }
    return copy;
}

esp_err_t WifiStore::save(const WifiNetwork& input, bool clear_password, std::string& out_id) {
    if (input.ssid.empty() || input.ssid.size() > 32 || input.password.size() > 64) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mutex_ == nullptr || xSemaphoreTake(mutex_, pdMS_TO_TICKS(500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    WifiNetwork net = input;
    auto it = std::find_if(networks_.begin(), networks_.end(),
                           [&](const WifiNetwork& n) { return !net.id.empty() && n.id == net.id; });
    const bool is_new = (it == networks_.end());
    if (is_new) {
        if (networks_.size() >= kMaxNetworks) {
            xSemaphoreGive(mutex_);
            return ESP_ERR_NO_MEM;
        }
        net.id = std::to_string(next_id_++);
    } else {
        // When updating an existing network, empty password preserves old password unless clear_password=true.
        if (clear_password) {
            net.password.clear();
        } else if (net.password.empty()) {
            net.password = it->password;
        }
    }

    uint32_t raw_h = 0;
    esp_err_t err = open_nvs(true, raw_h);
    if (err != ESP_OK) {
        xSemaphoreGive(mutex_);
        return err;
    }
    nvs_handle_t h = static_cast<nvs_handle_t>(raw_h);

    err = nvs_set_str(h, key_ssid(net.id).c_str(), net.ssid.c_str());
    if (err == ESP_OK) err = nvs_set_str(h, key_pass(net.id).c_str(), net.password.c_str());

    if (err == ESP_OK) {
        if (is_new) {
            networks_.push_back(net);
        } else {
            *it = net;
        }
        err = persist_order_locked(raw_h);
        if (err == ESP_OK) err = nvs_commit(h);
    }

    nvs_close(h);
    out_id = net.id;
    xSemaphoreGive(mutex_);

    if (err == ESP_OK) {
        ESP_LOGI(kTag, "Saved WiFi '%s' (id=%s, %s)",
                 net.ssid.c_str(), net.id.c_str(),
                 net.password.empty() ? "open" : "secured");
    }
    return err;
}

esp_err_t WifiStore::move(const std::string& id, int delta) {
    if (delta == 0) return ESP_OK;
    if (mutex_ == nullptr || xSemaphoreTake(mutex_, pdMS_TO_TICKS(500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    auto it = std::find_if(networks_.begin(), networks_.end(),
                           [&](const WifiNetwork& n) { return n.id == id; });
    if (it == networks_.end()) {
        xSemaphoreGive(mutex_);
        return ESP_ERR_NOT_FOUND;
    }

    const int cur = static_cast<int>(it - networks_.begin());
    const int dst = std::clamp(cur + delta, 0, static_cast<int>(networks_.size()) - 1);
    if (cur == dst) {
        xSemaphoreGive(mutex_);
        return ESP_OK;
    }

    std::swap(networks_[cur], networks_[dst]);

    uint32_t raw_h = 0;
    esp_err_t err = open_nvs(true, raw_h);
    if (err == ESP_OK) {
        nvs_handle_t h = static_cast<nvs_handle_t>(raw_h);
        err = persist_order_locked(raw_h);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }

    xSemaphoreGive(mutex_);
    return err;
}

esp_err_t WifiStore::remove(const std::string& id) {
    if (mutex_ == nullptr || xSemaphoreTake(mutex_, pdMS_TO_TICKS(500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    auto it = std::find_if(networks_.begin(), networks_.end(),
                           [&](const WifiNetwork& n) { return n.id == id; });
    if (it == networks_.end()) {
        xSemaphoreGive(mutex_);
        return ESP_ERR_NOT_FOUND;
    }

    std::string removed_ssid = it->ssid;
    networks_.erase(it);

    uint32_t raw_h = 0;
    esp_err_t err = open_nvs(true, raw_h);
    if (err == ESP_OK) {
        nvs_handle_t h = static_cast<nvs_handle_t>(raw_h);
        nvs_erase_key(h, key_ssid(id).c_str());
        nvs_erase_key(h, key_pass(id).c_str());
        err = persist_order_locked(raw_h);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }

    xSemaphoreGive(mutex_);

    if (err == ESP_OK) {
        ESP_LOGI(kTag, "Removed WiFi '%s' (id=%s)", removed_ssid.c_str(), id.c_str());
    }
    return err;
}

} // namespace oracle
