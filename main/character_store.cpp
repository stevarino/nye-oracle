#include "character_store.hpp"

#include <algorithm>
#include <cstdio>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

namespace oracle {

namespace {
constexpr const char* kTag = "char_store";
constexpr const char* kPartition = "chars";
constexpr const char* kNamespace = "characters";

std::string key_name(const std::string& id)    { return "n_" + id; }
std::string key_voice(const std::string& id)   { return "v_" + id; }
std::string key_context(const std::string& id) { return "c_" + id; }
std::string key_notes(const std::string& id)   { return "w_" + id; }
std::string key_color(const std::string& id)   { return "l_" + id; }

struct NamedColor {
    const char* id;
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

constexpr NamedColor kBasicColors[16] = {
    {"blue",       0,   100, 255},
    {"cyan",       0,   230, 255},
    {"teal",       0,   180, 140},
    {"green",      0,   230, 50},
    {"lime",       140, 255, 0},
    {"yellow",     255, 220, 0},
    {"gold",       255, 165, 0},
    {"orange",     255, 80,  0},
    {"red",        255, 15,  10},
    {"crimson",    220, 0,   55},
    {"pink",       255, 60,  165},
    {"magenta",    255, 0,   220},
    {"purple",     160, 30,  255},
    {"indigo",     75,  0,   255},
    {"white",      255, 255, 255},
    {"warm_white", 255, 195, 110},
};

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

std::string Character::build_system_instruction() const {
    std::string out;
    out.reserve(name.size() + context.size() + voice_notes.size() + 80);
    if (!name.empty()) {
        out += "Character Name: " + name + "\n\n";
    }
    if (!context.empty()) {
        out += "Character Context:\n" + context + "\n\n";
    }
    if (!voice_notes.empty()) {
        out += "Voice & Delivery Notes:\n" + voice_notes + "\n";
    }
    return out;
}

void resolve_character_color(const std::string& color_id, uint8_t& r, uint8_t& g, uint8_t& b) {
    for (const auto& c : kBasicColors) {
        if (color_id == c.id) {
            r = c.r;
            g = c.g;
            b = c.b;
            return;
        }
    }
    r = kBasicColors[0].r;
    g = kBasicColors[0].g;
    b = kBasicColors[0].b;
}

CharacterStore::~CharacterStore() {
    if (mutex_ != nullptr) {
        vSemaphoreDelete(mutex_);
        mutex_ = nullptr;
    }
}

esp_err_t CharacterStore::open_nvs(bool read_write, uint32_t& out_handle) const {
    nvs_handle_t h = 0;
    const nvs_open_mode_t mode = read_write ? NVS_READWRITE : NVS_READONLY;
    esp_err_t err = (partition_name_ != nullptr)
        ? nvs_open_from_partition(partition_name_, kNamespace, mode, &h)
        : nvs_open(kNamespace, mode, &h);
    out_handle = static_cast<uint32_t>(h);
    return err;
}

esp_err_t CharacterStore::init(const std::string& default_voice, const std::string& default_context) {
    if (mutex_ == nullptr) {
        mutex_ = xSemaphoreCreateMutex();
    }

    esp_err_t err = nvs_flash_init_partition(kPartition);
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(kTag, "Formatting '%s' NVS partition", kPartition);
        err = nvs_flash_erase_partition(kPartition);
        if (err == ESP_OK) {
            err = nvs_flash_init_partition(kPartition);
        }
    }

    if (err == ESP_OK) {
        partition_name_ = kPartition;
        ESP_LOGI(kTag, "Using dedicated '%s' NVS partition for characters", kPartition);
    } else {
        partition_name_ = nullptr;
        ESP_LOGW(kTag, "Dedicated '%s' partition unavailable (%s); falling back to default NVS",
                 kPartition, esp_err_to_name(err));
    }

    if (xSemaphoreTake(mutex_, pdMS_TO_TICKS(500)) == pdTRUE) {
        load_from_nvs_locked();
        xSemaphoreGive(mutex_);
    }

    if (characters_.empty()) {
        Character seed;
        seed.name = "NYE Oracle";
        seed.voice = default_voice.empty() ? "Charon" : default_voice;
        seed.context = default_context.empty()
            ? "You are the mystical New Year's Eve Oracle at a costume party. Guests press a button to ask for witty, playful prophecies for the coming year."
            : default_context;
        seed.voice_notes = "Speak with theatrical warmth, dramatic pauses, and a mischievous grin. Keep responses concise (2 to 4 sentences) and punchy for spoken conversation.";
        std::string seeded_id;
        save(seed, true, seeded_id);
        ESP_LOGI(kTag, "Seeded default character '%s' (id=%s)", seed.name.c_str(), seeded_id.c_str());
    }

    Character active;
    if (get_active(active)) {
        ESP_LOGI(kTag, "Loaded %u character(s); active='%s' (id=%s, voice=%s)",
                 static_cast<unsigned>(characters_.size()),
                 active.name.c_str(), active.id.c_str(), active.voice.c_str());
    }
    return ESP_OK;
}

void CharacterStore::load_from_nvs_locked() {
    characters_.clear();
    active_id_.clear();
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
    read_nvs_str(h, "active_id", active_id_);

    std::string index_csv;
    read_nvs_str(h, "index", index_csv);

    size_t pos = 0;
    while (pos < index_csv.size()) {
        size_t comma = index_csv.find(',', pos);
        std::string id = (comma == std::string::npos)
            ? index_csv.substr(pos)
            : index_csv.substr(pos, comma - pos);
        pos = (comma == std::string::npos) ? index_csv.size() : (comma + 1);
        if (id.empty()) continue;

        Character ch;
        ch.id = id;
        read_nvs_str(h, key_name(id).c_str(), ch.name);
        read_nvs_str(h, key_voice(id).c_str(), ch.voice);
        read_nvs_str(h, key_context(id).c_str(), ch.context);
        read_nvs_str(h, key_notes(id).c_str(), ch.voice_notes);
        read_nvs_str(h, key_color(id).c_str(), ch.response_color);
        if (ch.response_color.empty()) {
            ch.response_color = "blue";
        }
        if (!ch.name.empty()) {
            characters_.push_back(std::move(ch));
        }
    }

    nvs_close(h);

    // Ensure active_id_ points to a real character if any exist.
    if (!characters_.empty()) {
        bool found = false;
        for (const auto& c : characters_) {
            if (c.id == active_id_) {
                found = true;
                break;
            }
        }
        if (!found) {
            active_id_ = characters_.front().id;
        }
    }
}

esp_err_t CharacterStore::persist_index_locked(uint32_t raw_h) const {
    nvs_handle_t h = static_cast<nvs_handle_t>(raw_h);
    std::string csv;
    for (size_t i = 0; i < characters_.size(); ++i) {
        if (i > 0) csv.push_back(',');
        csv += characters_[i].id;
    }
    esp_err_t err = nvs_set_str(h, "index", csv.c_str());
    if (err == ESP_OK) err = nvs_set_u32(h, "next_id", next_id_);
    if (err == ESP_OK) err = nvs_set_str(h, "active_id", active_id_.c_str());
    return err;
}

std::vector<Character> CharacterStore::list() const {
    std::vector<Character> copy;
    if (mutex_ != nullptr && xSemaphoreTake(mutex_, pdMS_TO_TICKS(200)) == pdTRUE) {
        copy = characters_;
        xSemaphoreGive(mutex_);
    }
    return copy;
}

std::string CharacterStore::active_id() const {
    std::string id;
    if (mutex_ != nullptr && xSemaphoreTake(mutex_, pdMS_TO_TICKS(200)) == pdTRUE) {
        id = active_id_;
        xSemaphoreGive(mutex_);
    }
    return id;
}

bool CharacterStore::get_active(Character& out) const {
    bool found = false;
    if (mutex_ != nullptr && xSemaphoreTake(mutex_, pdMS_TO_TICKS(200)) == pdTRUE) {
        for (const auto& c : characters_) {
            if (c.id == active_id_) {
                out = c;
                found = true;
                break;
            }
        }
        xSemaphoreGive(mutex_);
    }
    return found;
}

bool CharacterStore::get_by_id(const std::string& id, Character& out) const {
    bool found = false;
    if (mutex_ != nullptr && xSemaphoreTake(mutex_, pdMS_TO_TICKS(200)) == pdTRUE) {
        for (const auto& c : characters_) {
            if (c.id == id) {
                out = c;
                found = true;
                break;
            }
        }
        xSemaphoreGive(mutex_);
    }
    return found;
}

esp_err_t CharacterStore::save(const Character& input, bool activate, std::string& out_id) {
    if (input.name.empty()) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mutex_ == nullptr || xSemaphoreTake(mutex_, pdMS_TO_TICKS(500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    Character ch = input;
    if (ch.voice.empty()) {
        ch.voice = "Fola";
    }
    if (ch.response_color.empty()) {
        ch.response_color = "blue";
    }

    auto it = std::find_if(characters_.begin(), characters_.end(),
                           [&](const Character& c) { return !ch.id.empty() && c.id == ch.id; });
    const bool is_new = (it == characters_.end());
    if (is_new) {
        if (characters_.size() >= kMaxCharacters) {
            xSemaphoreGive(mutex_);
            return ESP_ERR_NO_MEM;
        }
        ch.id = std::to_string(next_id_++);
    }

    uint32_t raw_h = 0;
    esp_err_t err = open_nvs(true, raw_h);
    if (err != ESP_OK) {
        ESP_LOGE(kTag, "open_nvs(RW) failed: %s", esp_err_to_name(err));
        xSemaphoreGive(mutex_);
        return err;
    }
    nvs_handle_t h = static_cast<nvs_handle_t>(raw_h);

    err = nvs_set_str(h, key_name(ch.id).c_str(), ch.name.c_str());
    if (err == ESP_OK) err = nvs_set_str(h, key_voice(ch.id).c_str(), ch.voice.c_str());
    if (err == ESP_OK) err = nvs_set_str(h, key_context(ch.id).c_str(), ch.context.c_str());
    if (err == ESP_OK) err = nvs_set_str(h, key_notes(ch.id).c_str(), ch.voice_notes.c_str());
    if (err == ESP_OK) err = nvs_set_str(h, key_color(ch.id).c_str(), ch.response_color.c_str());

    if (err == ESP_OK) {
        if (is_new) {
            characters_.push_back(ch);
        } else {
            *it = ch;
        }
        if (activate || active_id_.empty()) {
            active_id_ = ch.id;
        }
        err = persist_index_locked(raw_h);
        if (err == ESP_OK) {
            err = nvs_commit(h);
        }
    }

    nvs_close(h);
    out_id = ch.id;
    xSemaphoreGive(mutex_);

    if (err == ESP_OK) {
        ESP_LOGI(kTag, "Saved character '%s' (id=%s, voice=%s, active=%s)",
                 ch.name.c_str(), ch.id.c_str(), ch.voice.c_str(),
                 (activate ? "yes" : "no"));
    }
    return err;
}

esp_err_t CharacterStore::set_active(const std::string& id) {
    if (mutex_ == nullptr || xSemaphoreTake(mutex_, pdMS_TO_TICKS(500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    auto it = std::find_if(characters_.begin(), characters_.end(),
                           [&](const Character& c) { return c.id == id; });
    if (it == characters_.end()) {
        xSemaphoreGive(mutex_);
        return ESP_ERR_NOT_FOUND;
    }

    active_id_ = id;
    std::string active_name = it->name;
    std::string active_voice = it->voice;

    uint32_t raw_h = 0;
    esp_err_t err = open_nvs(true, raw_h);
    if (err == ESP_OK) {
        nvs_handle_t h = static_cast<nvs_handle_t>(raw_h);
        err = nvs_set_str(h, "active_id", active_id_.c_str());
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }

    xSemaphoreGive(mutex_);

    if (err == ESP_OK) {
        ESP_LOGI(kTag, "Activated character '%s' (id=%s, voice=%s)",
                 active_name.c_str(), id.c_str(), active_voice.c_str());
    }
    return err;
}

esp_err_t CharacterStore::remove(const std::string& id) {
    if (mutex_ == nullptr || xSemaphoreTake(mutex_, pdMS_TO_TICKS(500)) != pdTRUE) {
        return ESP_ERR_TIMEOUT;
    }

    auto it = std::find_if(characters_.begin(), characters_.end(),
                           [&](const Character& c) { return c.id == id; });
    if (it == characters_.end()) {
        xSemaphoreGive(mutex_);
        return ESP_ERR_NOT_FOUND;
    }

    std::string removed_name = it->name;
    characters_.erase(it);
    if (active_id_ == id) {
        active_id_ = characters_.empty() ? "" : characters_.front().id;
    }

    uint32_t raw_h = 0;
    esp_err_t err = open_nvs(true, raw_h);
    if (err == ESP_OK) {
        nvs_handle_t h = static_cast<nvs_handle_t>(raw_h);
        nvs_erase_key(h, key_name(id).c_str());
        nvs_erase_key(h, key_voice(id).c_str());
        nvs_erase_key(h, key_context(id).c_str());
        nvs_erase_key(h, key_notes(id).c_str());
        nvs_erase_key(h, key_color(id).c_str());
        err = persist_index_locked(raw_h);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }

    xSemaphoreGive(mutex_);

    if (err == ESP_OK) {
        ESP_LOGI(kTag, "Deleted character '%s' (id=%s)", removed_name.c_str(), id.c_str());
    }
    return err;
}

} // namespace oracle
