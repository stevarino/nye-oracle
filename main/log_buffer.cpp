#include "log_buffer.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "esp_heap_caps.h"

namespace oracle {

LogBuffer& LogBuffer::instance() {
    static LogBuffer inst;
    return inst;
}

void LogBuffer::install() {
    if (installed_) {
        return;
    }
    if (buffer_ == nullptr) {
        buffer_ = static_cast<char*>(heap_caps_malloc(kCapacity, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (buffer_ != nullptr) {
            capacity_ = kCapacity;
        } else {
            constexpr size_t kFallback = 4 * 1024;
            buffer_ = static_cast<char*>(heap_caps_malloc(kFallback, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
            capacity_ = (buffer_ != nullptr) ? kFallback : 0;
        }
    }
    if (mutex_ == nullptr) {
        mutex_ = xSemaphoreCreateMutex();
    }
    original_vprintf_ = esp_log_set_vprintf(&LogBuffer::vprintf_hook);
    installed_ = true;
}

int LogBuffer::vprintf_hook(const char* fmt, va_list args) {
    auto& self = instance();

    va_list copy;
    va_copy(copy, args);

    int ret = 0;
    if (self.original_vprintf_ != nullptr) {
        ret = self.original_vprintf_(fmt, args);
    } else {
        ret = std::vprintf(fmt, args);
    }

    if (!xPortInIsrContext() && self.mutex_ != nullptr) {
        if (xSemaphoreTake(self.mutex_, pdMS_TO_TICKS(10)) == pdTRUE) {
            int n = std::vsnprintf(self.scratch_, sizeof(self.scratch_), fmt, copy);
            if (n > 0) {
                size_t len = std::min(static_cast<size_t>(n), sizeof(self.scratch_) - 1);
                bool in_escape = false;
                for (size_t i = 0; i < len; ++i) {
                    const char c = self.scratch_[i];
                    if (!in_escape) {
                        if (c == '\x1b') {
                            in_escape = true;
                            continue;
                        }
                        if (c != '\r') {
                            self.append_char_locked(c);
                        }
                    } else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
                        in_escape = false;
                    }
                }
            }
            xSemaphoreGive(self.mutex_);
        }
    }

    va_end(copy);
    return ret;
}

void LogBuffer::append_char_locked(char c) {
    if (buffer_ == nullptr || capacity_ == 0) {
        return;
    }
    buffer_[write_pos_] = c;
    write_pos_ = (write_pos_ + 1) % capacity_;
    if (stored_ < capacity_) {
        ++stored_;
    }
    ++total_written_;
}

void LogBuffer::append(const char* data, size_t len) {
    if (data == nullptr || len == 0 || mutex_ == nullptr || xPortInIsrContext()) {
        return;
    }
    if (xSemaphoreTake(mutex_, pdMS_TO_TICKS(10)) != pdTRUE) {
        return;
    }

    // Strip ANSI CSI escape sequences (e.g., "\x1b[0;32m") so HTML logs stay clean.
    bool in_escape = false;
    for (size_t i = 0; i < len; ++i) {
        const char c = data[i];
        if (!in_escape) {
            if (c == '\x1b') {
                in_escape = true;
                continue;
            }
            if (c != '\r') {
                append_char_locked(c);
            }
        } else {
            if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) {
                in_escape = false;
            }
        }
    }

    xSemaphoreGive(mutex_);
}

void LogBuffer::read_since(uint64_t since_offset, std::string& out, uint64_t& out_next_offset) {
    out.clear();
    out_next_offset = since_offset;

    if (mutex_ == nullptr || buffer_ == nullptr || capacity_ == 0) {
        return;
    }
    if (xSemaphoreTake(mutex_, pdMS_TO_TICKS(100)) != pdTRUE) {
        return;
    }

    // Detect device reboot when a browser tab stayed open with a higher offset.
    if (since_offset > total_written_) {
        since_offset = 0;
    }

    const uint64_t oldest_offset = total_written_ - static_cast<uint64_t>(stored_);
    const uint64_t start_offset = std::max(since_offset, oldest_offset);
    out_next_offset = total_written_;

    if (start_offset < total_written_) {
        const size_t bytes_to_read = static_cast<size_t>(total_written_ - start_offset);
        const size_t start_pos =
            (write_pos_ + capacity_ - bytes_to_read) % capacity_;

        out.reserve(bytes_to_read);
        const size_t first_chunk = std::min(bytes_to_read, capacity_ - start_pos);
        out.append(&buffer_[start_pos], first_chunk);
        if (bytes_to_read > first_chunk) {
            out.append(&buffer_[0], bytes_to_read - first_chunk);
        }
    }

    xSemaphoreGive(mutex_);
}

void LogBuffer::clear() {
    if (mutex_ == nullptr) {
        return;
    }
    if (xSemaphoreTake(mutex_, pdMS_TO_TICKS(100)) == pdTRUE) {
        stored_ = 0;
        xSemaphoreGive(mutex_);
    }
}

} // namespace oracle
