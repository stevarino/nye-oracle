#include "ws_client.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sys/select.h>
#include <vector>

#include "codec_utils.hpp"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"

namespace oracle {

namespace {
constexpr const char* kTag = "ws_client";
constexpr size_t kMaxMessageBytes = 2 * 1024 * 1024; // 2 MB cap (in PSRAM)
} // namespace

WsClient::~WsClient() {
    close();
}

void WsClient::close() {
    if (tls_ != nullptr) {
        if (connected_) {
            send_frame(0x8, nullptr, 0); // Best-effort Close frame
        }
        esp_tls_conn_destroy(tls_);
        tls_ = nullptr;
    }
    connected_ = false;
}

esp_err_t WsClient::connect(const std::string& host, int port, const std::string& path) {
    close();

    esp_tls_cfg_t cfg{};
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    cfg.timeout_ms = 10000;

    tls_ = esp_tls_init();
    if (tls_ == nullptr) {
        ESP_LOGE(kTag, "esp_tls_init failed");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(kTag, "Connecting TLS to %s:%d...", host.c_str(), port);
    int ret = esp_tls_conn_new_sync(host.c_str(), static_cast<int>(host.size()), port, &cfg, tls_);
    if (ret != 1) {
        ESP_LOGE(kTag, "TLS connection to %s:%d failed (ret=%d)", host.c_str(), port, ret);
        esp_tls_conn_destroy(tls_);
        tls_ = nullptr;
        return ESP_FAIL;
    }

    // RFC 6455 HTTP Upgrade handshake
    uint8_t nonce[16];
    esp_fill_random(nonce, sizeof(nonce));
    const std::string ws_key = codec::base64_encode(nonce, sizeof(nonce));

    std::string req;
    req.reserve(256 + path.size() + host.size());
    req += "GET " + path + " HTTP/1.1\r\n";
    req += "Host: " + host + "\r\n";
    req += "Upgrade: websocket\r\n";
    req += "Connection: Upgrade\r\n";
    req += "Sec-WebSocket-Key: " + ws_key + "\r\n";
    req += "Sec-WebSocket-Version: 13\r\n\r\n";

    if (write_all(reinterpret_cast<const uint8_t*>(req.data()), req.size()) != ESP_OK) {
        ESP_LOGE(kTag, "Failed to send WebSocket upgrade request");
        close();
        return ESP_FAIL;
    }

    // Read HTTP response headers byte-by-byte until \r\n\r\n so no frame bytes are lost.
    std::string headers;
    headers.reserve(512);
    while (headers.size() < 4096) {
        uint8_t ch = 0;
        if (read_exact(&ch, 1, 10000) != RecvStatus::kOk) {
            ESP_LOGE(kTag, "Timed out / closed reading WebSocket upgrade headers");
            close();
            return ESP_FAIL;
        }
        headers.push_back(static_cast<char>(ch));
        const size_t n = headers.size();
        if (n >= 4 && headers[n - 4] == '\r' && headers[n - 3] == '\n' &&
            headers[n - 2] == '\r' && headers[n - 1] == '\n') {
            break;
        }
    }

    const size_t line_end = headers.find("\r\n");
    const std::string status_line = (line_end != std::string::npos) ? headers.substr(0, line_end) : headers;
    if (status_line.find(" 101 ") == std::string::npos) {
        ESP_LOGE(kTag, "WebSocket handshake rejected: %s", status_line.c_str());
        // Read a short error body snippet if available to aid debugging.
        char err_buf[256]{};
        ssize_t n = esp_tls_conn_read(tls_, err_buf, sizeof(err_buf) - 1);
        if (n > 0) {
            err_buf[n] = '\0';
            ESP_LOGE(kTag, "Server response: %s", err_buf);
        }
        close();
        return ESP_FAIL;
    }

    connected_ = true;
    ESP_LOGI(kTag, "WebSocket connected (%s)", status_line.c_str());
    return ESP_OK;
}

esp_err_t WsClient::write_all(const uint8_t* data, size_t len) {
    if (tls_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t sent = 0;
    const int64_t deadline = esp_timer_get_time() + 10'000'000LL;
    while (sent < len) {
        ssize_t ret = esp_tls_conn_write(tls_, data + sent, len - sent);
        if (ret > 0) {
            sent += static_cast<size_t>(ret);
            continue;
        }
        if (ret == ESP_TLS_ERR_SSL_WANT_WRITE || ret == ESP_TLS_ERR_SSL_WANT_READ) {
            if (esp_timer_get_time() >= deadline) {
                ESP_LOGE(kTag, "TLS write timeout");
                return ESP_ERR_TIMEOUT;
            }
            continue;
        }
        ESP_LOGE(kTag, "esp_tls_conn_write failed (ret=%d)", static_cast<int>(ret));
        connected_ = false;
        return ESP_FAIL;
    }
    return ESP_OK;
}

WsClient::RecvStatus WsClient::read_exact(uint8_t* dst, size_t len, int timeout_ms) {
    if (tls_ == nullptr) {
        return RecvStatus::kClosed;
    }

    size_t got = 0;
    const int64_t deadline = esp_timer_get_time() + static_cast<int64_t>(timeout_ms) * 1000LL;

    while (got < len) {
        const ssize_t avail = esp_tls_get_bytes_avail(tls_);
        if (avail <= 0) {
            int sockfd = -1;
            if (esp_tls_get_conn_sockfd(tls_, &sockfd) != ESP_OK || sockfd < 0) {
                connected_ = false;
                return RecvStatus::kClosed;
            }

            const int64_t now = esp_timer_get_time();
            int64_t rem_us = deadline - now;
            if (rem_us <= 0) {
                return (got == 0) ? RecvStatus::kTimeout : RecvStatus::kError;
            }
            // Wait in short slices (<=50 ms) so caller responsiveness stays high.
            const int64_t slice_us = std::min<int64_t>(rem_us, 50'000LL);
            struct timeval tv{};
            tv.tv_sec = static_cast<time_t>(slice_us / 1'000'000LL);
            tv.tv_usec = static_cast<suseconds_t>(slice_us % 1'000'000LL);

            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(sockfd, &rfds);
            int sel = select(sockfd + 1, &rfds, nullptr, nullptr, &tv);
            if (sel < 0) {
                connected_ = false;
                return RecvStatus::kError;
            }
            if (sel == 0) {
                if (esp_timer_get_time() >= deadline) {
                    return (got == 0) ? RecvStatus::kTimeout : RecvStatus::kError;
                }
                continue;
            }
        }

        ssize_t ret = esp_tls_conn_read(tls_, dst + got, len - got);
        if (ret > 0) {
            got += static_cast<size_t>(ret);
            continue;
        }
        if (ret == ESP_TLS_ERR_SSL_WANT_READ || ret == ESP_TLS_ERR_SSL_WANT_WRITE) {
            if (esp_timer_get_time() >= deadline) {
                return (got == 0) ? RecvStatus::kTimeout : RecvStatus::kError;
            }
            continue;
        }
        // ret == 0 (clean EOF) or fatal TLS error
        connected_ = false;
        return (ret == 0) ? RecvStatus::kClosed : RecvStatus::kError;
    }

    return RecvStatus::kOk;
}

esp_err_t WsClient::send_frame(uint8_t opcode, const uint8_t* payload, size_t len) {
    if (!connected_ || tls_ == nullptr) {
        return ESP_ERR_INVALID_STATE;
    }

    uint8_t header[14];
    size_t hdr_len = 0;
    header[hdr_len++] = static_cast<uint8_t>(0x80u | (opcode & 0x0Fu)); // FIN=1

    if (len <= 125) {
        header[hdr_len++] = static_cast<uint8_t>(0x80u | len); // MASK=1
    } else if (len <= 65535) {
        header[hdr_len++] = static_cast<uint8_t>(0x80u | 126u);
        header[hdr_len++] = static_cast<uint8_t>((len >> 8) & 0xFFu);
        header[hdr_len++] = static_cast<uint8_t>(len & 0xFFu);
    } else {
        header[hdr_len++] = static_cast<uint8_t>(0x80u | 127u);
        uint64_t l64 = static_cast<uint64_t>(len);
        for (int shift = 56; shift >= 0; shift -= 8) {
            header[hdr_len++] = static_cast<uint8_t>((l64 >> shift) & 0xFFu);
        }
    }

    uint8_t mask[4];
    esp_fill_random(mask, sizeof(mask));
    std::memcpy(header + hdr_len, mask, 4);
    hdr_len += 4;

    esp_err_t err = write_all(header, hdr_len);
    if (err != ESP_OK) {
        return err;
    }

    if (len > 0 && payload != nullptr) {
        // Mask and transmit in 2 KB chunks to avoid large stack/heap allocations.
        uint8_t masked[2048];
        size_t offset = 0;
        while (offset < len) {
            const size_t chunk = std::min(sizeof(masked), len - offset);
            for (size_t i = 0; i < chunk; ++i) {
                masked[i] = payload[offset + i] ^ mask[(offset + i) & 3u];
            }
            err = write_all(masked, chunk);
            if (err != ESP_OK) {
                return err;
            }
            offset += chunk;
        }
    }

    return ESP_OK;
}

esp_err_t WsClient::send_text(const char* data, size_t len) {
    return send_frame(0x1, reinterpret_cast<const uint8_t*>(data), len);
}

WsClient::RecvStatus WsClient::recv_message(std::string& out_payload, uint8_t& out_opcode, int timeout_ms) {
    out_payload.clear();
    out_opcode = 0;

    if (!connected_ || tls_ == nullptr) {
        return RecvStatus::kClosed;
    }

    bool assembling = false;

    while (true) {
        uint8_t hdr[2];
        // Wait `timeout_ms` for the first frame; once mid-message allow up to 10 s for continuation.
        const int wait_ms = assembling ? 10000 : timeout_ms;
        RecvStatus st = read_exact(hdr, 2, wait_ms);
        if (st != RecvStatus::kOk) {
            return st;
        }

        const bool fin = (hdr[0] & 0x80u) != 0;
        const uint8_t opcode = hdr[0] & 0x0Fu;
        const bool masked = (hdr[1] & 0x80u) != 0;
        uint64_t payload_len = hdr[1] & 0x7Fu;

        if (payload_len == 126) {
            uint8_t ext[2];
            st = read_exact(ext, 2, 5000);
            if (st != RecvStatus::kOk) return st;
            payload_len = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
        } else if (payload_len == 127) {
            uint8_t ext[8];
            st = read_exact(ext, 8, 5000);
            if (st != RecvStatus::kOk) return st;
            payload_len = 0;
            for (int i = 0; i < 8; ++i) {
                payload_len = (payload_len << 8) | ext[i];
            }
        }

        uint8_t mask[4]{};
        if (masked) {
            st = read_exact(mask, 4, 5000);
            if (st != RecvStatus::kOk) return st;
        }

        if (payload_len > kMaxMessageBytes) {
            ESP_LOGE(kTag, "Incoming WS frame too large (%llu bytes)",
                     static_cast<unsigned long long>(payload_len));
            close();
            return RecvStatus::kError;
        }

        const size_t flen = static_cast<size_t>(payload_len);

        // Control frames (opcode >= 0x8) may be interleaved inside fragmented messages.
        if (opcode >= 0x8) {
            std::vector<uint8_t> ctrl(flen);
            if (flen > 0) {
                st = read_exact(ctrl.data(), flen, 5000);
                if (st != RecvStatus::kOk) return st;
                if (masked) {
                    for (size_t i = 0; i < flen; ++i) ctrl[i] ^= mask[i & 3u];
                }
            }
            if (opcode == 0x9) {
                // Ping -> reply Pong
                send_frame(0xA, ctrl.data(), ctrl.size());
                continue;
            }
            if (opcode == 0xA) {
                // Unsolicited Pong -> ignore
                continue;
            }
            if (opcode == 0x8) {
                // Close frame
                uint16_t code = 1005;
                std::string reason;
                if (ctrl.size() >= 2) {
                    code = static_cast<uint16_t>((ctrl[0] << 8) | ctrl[1]);
                    if (ctrl.size() > 2) {
                        reason.assign(reinterpret_cast<const char*>(ctrl.data() + 2), ctrl.size() - 2);
                    }
                }
                ESP_LOGW(kTag, "WebSocket closed by server (code=%u, reason='%s')",
                         static_cast<unsigned>(code), reason.c_str());
                close();
                return RecvStatus::kClosed;
            }
            continue;
        }

        if (!assembling) {
            out_opcode = opcode;
            assembling = true;
        }

        if (out_payload.size() + flen > kMaxMessageBytes) {
            ESP_LOGE(kTag, "Assembled WS message exceeds limit");
            close();
            return RecvStatus::kError;
        }

        const size_t old_size = out_payload.size();
        out_payload.resize(old_size + flen);
        if (flen > 0) {
            st = read_exact(reinterpret_cast<uint8_t*>(out_payload.data() + old_size), flen, 10000);
            if (st != RecvStatus::kOk) {
                return st;
            }
            if (masked) {
                for (size_t i = 0; i < flen; ++i) {
                    out_payload[old_size + i] = static_cast<char>(
                        static_cast<uint8_t>(out_payload[old_size + i]) ^ mask[i & 3u]);
                }
            }
        }

        if (fin) {
            return RecvStatus::kOk;
        }
    }
}

} // namespace oracle
