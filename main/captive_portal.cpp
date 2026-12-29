#include "captive_portal.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace oracle {

namespace {

constexpr const char* kTag = "portal";
constexpr const char* kProbeUrl = "http://connectivitycheck.gstatic.com/generate_204";
constexpr size_t kMaxBodyBytes = 24 * 1024;

struct HttpResponse {
    int status = -1;
    std::string location;
    std::string cookies;
    std::string body;
};

std::string to_lower(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

bool iequals(const char* a, const char* b) {
    while (*a && *b) {
        if (std::tolower(static_cast<unsigned char>(*a)) !=
            std::tolower(static_cast<unsigned char>(*b))) {
            return false;
        }
        ++a;
        ++b;
    }
    return *a == '\0' && *b == '\0';
}

std::string url_encode(const std::string& s) {
    std::string out;
    out.reserve(s.size() * 2);
    for (unsigned char c : s) {
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else if (c == ' ') {
            out.push_back('+');
        } else {
            char buf[4];
            std::snprintf(buf, sizeof(buf), "%%%02X", c);
            out += buf;
        }
    }
    return out;
}

// Resolves relative/root-relative URL against base URL.
std::string resolve_url(const std::string& base, const std::string& ref) {
    if (ref.empty()) return base;
    if (ref.rfind("http://", 0) == 0 || ref.rfind("https://", 0) == 0) {
        return ref;
    }
    const size_t scheme_end = base.find("://");
    if (scheme_end == std::string::npos) return ref;
    const size_t host_start = scheme_end + 3;
    const size_t path_start = base.find('/', host_start);
    const std::string origin = (path_start == std::string::npos) ? base : base.substr(0, path_start);

    if (ref.rfind("//", 0) == 0) {
        return base.substr(0, scheme_end + 1) + ref;
    }
    if (ref[0] == '/') {
        return origin + ref;
    }
    if (ref[0] == '?') {
        const size_t q = base.find('?');
        return ((q == std::string::npos) ? base : base.substr(0, q)) + ref;
    }
    if (path_start == std::string::npos) {
        return origin + "/" + ref;
    }
    const size_t last_slash = base.rfind('/');
    return base.substr(0, last_slash + 1) + ref;
}

esp_err_t http_evt_handler(esp_http_client_event_t* evt) {
    auto* resp = static_cast<HttpResponse*>(evt->user_data);
    if (resp == nullptr) return ESP_OK;

    if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key && evt->header_value) {
        if (iequals(evt->header_key, "Location")) {
            resp->location = evt->header_value;
        } else if (iequals(evt->header_key, "Set-Cookie")) {
            // Keep only the `name=value` part before ';'
            std::string cookie = evt->header_value;
            const size_t semi = cookie.find(';');
            if (semi != std::string::npos) {
                cookie.resize(semi);
            }
            if (!cookie.empty()) {
                if (!resp->cookies.empty()) resp->cookies += "; ";
                resp->cookies += cookie;
            }
        }
    } else if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data && evt->data_len > 0) {
        if (resp->body.size() < kMaxBodyBytes) {
            const size_t space = kMaxBodyBytes - resp->body.size();
            const size_t n = std::min(space, static_cast<size_t>(evt->data_len));
            resp->body.append(static_cast<const char*>(evt->data), n);
        }
    }
    return ESP_OK;
}

bool http_request(const std::string& url,
                  esp_http_client_method_t method,
                  const std::string& post_body,
                  const std::string& cookies,
                  HttpResponse& out) {
    out = HttpResponse{};

    esp_http_client_config_t cfg{};
    cfg.url = url.c_str();
    cfg.method = method;
    cfg.timeout_ms = 6000;
    cfg.disable_auto_redirect = true;
    cfg.event_handler = http_evt_handler;
    cfg.user_data = &out;
    cfg.buffer_size = 2048;
    cfg.buffer_size_tx = 2048;
    cfg.crt_bundle_attach = esp_crt_bundle_attach;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr) {
        return false;
    }

    esp_http_client_set_header(client, "User-Agent",
                               "Mozilla/5.0 (Linux; Android 14) AppleWebKit/537.36");
    if (!cookies.empty()) {
        esp_http_client_set_header(client, "Cookie", cookies.c_str());
    }
    if (method == HTTP_METHOD_POST) {
        esp_http_client_set_header(client, "Content-Type", "application/x-www-form-urlencoded");
        esp_http_client_set_post_field(client, post_body.c_str(), static_cast<int>(post_body.size()));
    }

    esp_err_t err = esp_http_client_perform(client);
    if (err == ESP_OK) {
        out.status = esp_http_client_get_status_code(client);
    }
    esp_http_client_cleanup(client);
    return err == ESP_OK;
}

// Extracts an HTML attribute value (case-insensitive attr name) from a single tag string `<...>`.
bool get_html_attr(const std::string& tag, const std::string& attr_lower, std::string& out_val) {
    out_val.clear();
    const std::string low = to_lower(tag);
    size_t pos = 0;
    while (pos < low.size()) {
        pos = low.find(attr_lower, pos);
        if (pos == std::string::npos) return false;
        // Require whitespace before attribute name
        if (pos > 0 && !std::isspace(static_cast<unsigned char>(low[pos - 1]))) {
            pos += attr_lower.size();
            continue;
        }
        size_t p = pos + attr_lower.size();
        while (p < low.size() && std::isspace(static_cast<unsigned char>(low[p]))) ++p;
        if (p >= low.size() || low[p] != '=') {
            pos = p;
            continue;
        }
        ++p;
        while (p < low.size() && std::isspace(static_cast<unsigned char>(low[p]))) ++p;
        if (p >= low.size()) return false;

        if (tag[p] == '"' || tag[p] == '\'') {
            const char quote = tag[p++];
            const size_t end = tag.find(quote, p);
            if (end == std::string::npos) return false;
            out_val = tag.substr(p, end - p);
            return true;
        } else {
            size_t end = p;
            while (end < tag.size() && !std::isspace(static_cast<unsigned char>(tag[end])) && tag[end] != '>') {
                ++end;
            }
            out_val = tag.substr(p, end - p);
            return true;
        }
    }
    return false;
}

// Checks for `<meta http-equiv="refresh" content="0;url=...">`
bool extract_meta_refresh_url(const std::string& html, std::string& out_url) {
    const std::string low = to_lower(html);
    size_t pos = 0;
    while ((pos = low.find("<meta", pos)) != std::string::npos) {
        const size_t end = html.find('>', pos);
        if (end == std::string::npos) break;
        const std::string tag = html.substr(pos, end - pos + 1);
        std::string equiv;
        if (get_html_attr(tag, "http-equiv", equiv) && to_lower(equiv) == "refresh") {
            std::string content;
            if (get_html_attr(tag, "content", content)) {
                const std::string clow = to_lower(content);
                const size_t u = clow.find("url=");
                if (u != std::string::npos) {
                    out_url = content.substr(u + 4);
                    while (!out_url.empty() && (out_url.front() == '\'' || out_url.front() == '"' || out_url.front() == ' ')) {
                        out_url.erase(out_url.begin());
                    }
                    while (!out_url.empty() && (out_url.back() == '\'' || out_url.back() == '"' || out_url.back() == ' ')) {
                        out_url.pop_back();
                    }
                    return !out_url.empty();
                }
            }
        }
        pos = end + 1;
    }
    return false;
}

// Attempts to find and submit an agreement/login HTML form on the captive portal page.
bool try_submit_portal_form(const std::string& page_url,
                            const std::string& html,
                            std::string& cookies) {
    const std::string low = to_lower(html);
    const size_t form_start = low.find("<form");
    if (form_start == std::string::npos) return false;
    const size_t form_open_end = html.find('>', form_start);
    if (form_open_end == std::string::npos) return false;
    size_t form_end = low.find("</form>", form_open_end);
    if (form_end == std::string::npos) form_end = html.size();

    const std::string form_tag = html.substr(form_start, form_open_end - form_start + 1);
    std::string action, method;
    get_html_attr(form_tag, "action", action);
    get_html_attr(form_tag, "method", method);
    const bool is_post = (to_lower(method) == "post");
    std::string target_url = resolve_url(page_url, action);

    std::vector<std::pair<std::string, std::string>> fields;
    bool submit_added = false;

    size_t pos = form_open_end + 1;
    while (pos < form_end) {
        const size_t inp = low.find("<input", pos);
        if (inp == std::string::npos || inp >= form_end) break;
        const size_t inp_end = html.find('>', inp);
        if (inp_end == std::string::npos || inp_end > form_end) break;

        const std::string tag = html.substr(inp, inp_end - inp + 1);
        std::string type, name, value;
        get_html_attr(tag, "type", type);
        get_html_attr(tag, "name", name);
        get_html_attr(tag, "value", value);
        const std::string t = to_lower(type);

        if (!name.empty()) {
            if (t == "checkbox") {
                // Automatically tick "I agree to terms" checkboxes
                fields.emplace_back(name, value.empty() ? "on" : value);
            } else if (t == "submit") {
                if (!submit_added) {
                    fields.emplace_back(name, value.empty() ? "Accept" : value);
                    submit_added = true;
                }
            } else if (t == "hidden" || t == "radio" || t.empty() || t == "text") {
                if (t != "text" || !value.empty()) {
                    fields.emplace_back(name, value);
                }
            }
        }
        pos = inp_end + 1;
    }

    // Also check `<button type="submit" name="..." value="...">`
    if (!submit_added) {
        size_t bpos = form_open_end + 1;
        while (bpos < form_end) {
            const size_t btn = low.find("<button", bpos);
            if (btn == std::string::npos || btn >= form_end) break;
            const size_t btn_end = html.find('>', btn);
            if (btn_end == std::string::npos || btn_end > form_end) break;
            const std::string tag = html.substr(btn, btn_end - btn + 1);
            std::string name, value;
            if (get_html_attr(tag, "name", name) && !name.empty()) {
                get_html_attr(tag, "value", value);
                fields.emplace_back(name, value.empty() ? "1" : value);
                break;
            }
            bpos = btn_end + 1;
        }
    }

    std::string encoded;
    for (size_t i = 0; i < fields.size(); ++i) {
        if (i > 0) encoded.push_back('&');
        encoded += url_encode(fields[i].first) + "=" + url_encode(fields[i].second);
    }

    ESP_LOGI(kTag, "Submitting captive portal form (%s %s, %u fields)",
             is_post ? "POST" : "GET", target_url.c_str(), static_cast<unsigned>(fields.size()));

    HttpResponse resp;
    if (is_post) {
        if (!http_request(target_url, HTTP_METHOD_POST, encoded, cookies, resp)) {
            return false;
        }
    } else {
        std::string get_url = target_url;
        if (!encoded.empty()) {
            get_url += (get_url.find('?') == std::string::npos) ? "?" : "&";
            get_url += encoded;
        }
        if (!http_request(get_url, HTTP_METHOD_GET, "", cookies, resp)) {
            return false;
        }
    }

    if (!resp.cookies.empty()) {
        if (!cookies.empty()) cookies += "; ";
        cookies += resp.cookies;
    }

    // Follow up to 2 post-submit redirects if needed to finalize session grant
    for (int hop = 0; hop < 2 && resp.status >= 300 && resp.status < 400 && !resp.location.empty(); ++hop) {
        target_url = resolve_url(target_url, resp.location);
        if (!http_request(target_url, HTTP_METHOD_GET, "", cookies, resp)) break;
    }
    return true;
}

// Fallback: find an `<a href="...">` link that looks like an accept/continue button.
bool try_click_portal_link(const std::string& page_url,
                           const std::string& html,
                           const std::string& cookies) {
    static constexpr const char* kKeywords[] = {
        "accept", "agree", "continue", "connect", "login",
        "allow", "grant", "proceed", "enter", "splash", "auth"
    };

    const std::string low = to_lower(html);
    size_t pos = 0;
    while ((pos = low.find("<a ", pos)) != std::string::npos) {
        const size_t open_end = html.find('>', pos);
        if (open_end == std::string::npos) break;
        const size_t close_a = low.find("</a>", open_end);
        const std::string tag = html.substr(pos, open_end - pos + 1);
        const std::string inner = (close_a != std::string::npos && close_a - open_end < 128)
            ? to_lower(html.substr(open_end + 1, close_a - open_end - 1))
            : "";

        std::string href;
        if (get_html_attr(tag, "href", href) && !href.empty() && href[0] != '#' &&
            to_lower(href).rfind("javascript:", 0) != 0) {
            const std::string hlow = to_lower(href);
            bool matched = false;
            for (const char* kw : kKeywords) {
                if (hlow.find(kw) != std::string::npos || inner.find(kw) != std::string::npos) {
                    matched = true;
                    break;
                }
            }
            if (matched) {
                const std::string target = resolve_url(page_url, href);
                ESP_LOGI(kTag, "Following captive portal accept link: %s", target.c_str());
                HttpResponse resp;
                return http_request(target, HTTP_METHOD_GET, "", cookies, resp);
            }
        }
        pos = open_end + 1;
    }
    return false;
}

} // namespace

UpstreamResult check_and_agree_captive_portal() {
    HttpResponse probe;
    if (!http_request(kProbeUrl, HTTP_METHOD_GET, "", "", probe)) {
        ESP_LOGW(kTag, "Upstream connectivity probe failed (no network/DNS)");
        return UpstreamResult::kNoInternet;
    }

    if (probe.status == 204) {
        ESP_LOGI(kTag, "Upstream internet verified (HTTP 204)");
        return UpstreamResult::kOnline;
    }

    ESP_LOGW(kTag, "Captive portal detected (HTTP %d); attempting auto-agreement...", probe.status);

    std::string current_url = kProbeUrl;
    std::string cookies = probe.cookies;
    HttpResponse page = std::move(probe);

    // Follow up to 4 redirects to reach the portal splash page
    for (int hop = 0; hop < 4; ++hop) {
        if (page.status >= 300 && page.status < 400 && !page.location.empty()) {
            current_url = resolve_url(current_url, page.location);
            ESP_LOGI(kTag, "Portal redirect -> %s", current_url.c_str());
            if (!http_request(current_url, HTTP_METHOD_GET, "", cookies, page)) {
                return UpstreamResult::kPortalFailed;
            }
            if (!page.cookies.empty()) {
                if (!cookies.empty()) cookies += "; ";
                cookies += page.cookies;
            }
            continue;
        }
        std::string meta_url;
        if (extract_meta_refresh_url(page.body, meta_url) &&
            to_lower(page.body).find("<form") == std::string::npos) {
            current_url = resolve_url(current_url, meta_url);
            ESP_LOGI(kTag, "Portal meta-refresh -> %s", current_url.c_str());
            if (!http_request(current_url, HTTP_METHOD_GET, "", cookies, page)) {
                return UpstreamResult::kPortalFailed;
            }
            continue;
        }
        break;
    }

    bool acted = try_submit_portal_form(current_url, page.body, cookies);
    if (!acted) {
        acted = try_click_portal_link(current_url, page.body, cookies);
    }

    if (!acted) {
        ESP_LOGW(kTag, "Could not find an auto-agreement form or link on captive portal (%s)",
                 current_url.c_str());
        return UpstreamResult::kPortalFailed;
    }

    // Give the gateway firewall a moment to activate access, then re-verify upstream.
    vTaskDelay(pdMS_TO_TICKS(1500));

    HttpResponse verify;
    if (http_request(kProbeUrl, HTTP_METHOD_GET, "", "", verify) && verify.status == 204) {
        ESP_LOGI(kTag, "Captive portal accepted! Upstream internet verified (HTTP 204)");
        return UpstreamResult::kPortalAgreed;
    }

    ESP_LOGW(kTag, "Portal submitted, but upstream check still returned HTTP %d", verify.status);
    return UpstreamResult::kPortalFailed;
}

} // namespace oracle
