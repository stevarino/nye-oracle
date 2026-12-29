#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "esp_err.h"
#include "esp_tls.h"

namespace oracle {

class WsClient {
public:
    enum class RecvStatus {
        kOk,
        kTimeout,
        kClosed,
        kError,
    };

    WsClient() = default;
    ~WsClient();

    WsClient(const WsClient&) = delete;
    WsClient& operator=(const WsClient&) = delete;

    esp_err_t connect(const std::string& host, int port, const std::string& path);
    void close();

    bool is_connected() const { return connected_ && tls_ != nullptr; }

    esp_err_t send_text(const char* data, size_t len);
    esp_err_t send_text(const std::string& s) { return send_text(s.data(), s.size()); }

    // Receives a complete WebSocket text or binary message (reassembling fragments
    // and automatically answering Ping frames with Pong).
    RecvStatus recv_message(std::string& out_payload, uint8_t& out_opcode, int timeout_ms);

private:
    esp_err_t write_all(const uint8_t* data, size_t len);
    RecvStatus read_exact(uint8_t* dst, size_t len, int timeout_ms);
    esp_err_t send_frame(uint8_t opcode, const uint8_t* payload, size_t len);

    esp_tls_t* tls_ = nullptr;
    bool connected_ = false;
};

} // namespace oracle
