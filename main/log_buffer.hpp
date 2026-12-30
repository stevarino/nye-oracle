#pragma once

#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <string>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace oracle {

class LogBuffer {
public:
    static constexpr size_t kCapacity = 32 * 1024;

    static LogBuffer& instance();

    // Hooks ESP-IDF's log output while preserving console output.
    void install();

    // Appends raw text (ANSI escape sequences are stripped).
    void append(const char* data, size_t len);

    // Reads bytes written since `since_offset`, updating `out_next_offset`.
    void read_since(uint64_t since_offset, std::string& out, uint64_t& out_next_offset);

    // Clears buffered log text while advancing the offset baseline.
    void clear();

private:
    LogBuffer() = default;

    static int vprintf_hook(const char* fmt, va_list args);
    void append_char_locked(char c);

    char* buffer_ = nullptr;
    size_t capacity_ = 0;
    char scratch_[512]{};
    size_t write_pos_ = 0;
    size_t stored_ = 0;
    uint64_t total_written_ = 0;

    SemaphoreHandle_t mutex_ = nullptr;
    vprintf_like_t original_vprintf_ = nullptr;
    bool installed_ = false;
};

} // namespace oracle
