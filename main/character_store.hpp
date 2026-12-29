#pragma once

#include <string>
#include <vector>

#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace oracle {

struct Character {
    std::string id;
    std::string name;
    std::string voice;
    std::string context;
    std::string voice_notes;
    std::string response_color = "blue";

    // Combines name, context, and voice notes into a Gemini systemInstruction.
    std::string build_system_instruction() const;
};

// Maps one of the 16 basic color IDs (e.g. "blue", "gold", "purple") to RGB.
// Falls back to blue if unknown or empty.
void resolve_character_color(const std::string& color_id, uint8_t& r, uint8_t& g, uint8_t& b);

class CharacterStore {
public:
    static constexpr size_t kMaxCharacters = 32;

    CharacterStore() = default;
    ~CharacterStore();

    CharacterStore(const CharacterStore&) = delete;
    CharacterStore& operator=(const CharacterStore&) = delete;

    // Initializes the dedicated "chars" NVS partition (falling back to default NVS)
    // and seeds a default NYE Oracle character if no characters exist yet.
    esp_err_t init(const std::string& default_voice, const std::string& default_context);

    std::vector<Character> list() const;
    std::string active_id() const;
    bool get_active(Character& out) const;
    bool get_by_id(const std::string& id, Character& out) const;

    // Creates a new character (if ch.id is empty) or updates an existing one.
    // Populates out_id with the saved character's ID.
    esp_err_t save(const Character& ch, bool activate, std::string& out_id);
    esp_err_t set_active(const std::string& id);
    esp_err_t remove(const std::string& id);

private:
    esp_err_t open_nvs(bool read_write, uint32_t& out_handle) const;
    esp_err_t persist_index_locked(uint32_t handle) const;
    void load_from_nvs_locked();

    mutable SemaphoreHandle_t mutex_ = nullptr;
    const char* partition_name_ = nullptr; // nullptr means default NVS partition
    std::vector<Character> characters_;
    std::string active_id_;
    uint32_t next_id_ = 1;
};

} // namespace oracle
