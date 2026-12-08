#include "remote_control.h"

#include "board.h"
#include "city_table.h"
#include "music_api.h"
#include "remote_page.h"
#include "settings.h"
#include "standby_page.h"

#include <esp_heap_caps.h>
#include <esp_http_server.h>
#include <esp_log.h>

#include <cstdlib>
#include <cstring>
#include <string>

#define TAG "Remote"

namespace {

httpd_handle_t g_server = nullptr;
constexpr size_t kMaxBody = 256;

int HexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// 表单里的中文来自 encodeURIComponent，是 %XX 形式的 UTF-8
std::string UrlDecode(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i) {
        if (in[i] == '+') {
            out.push_back(' ');
        } else if (in[i] == '%' && i + 2 < in.size() && HexVal(in[i + 1]) >= 0 &&
                   HexVal(in[i + 2]) >= 0) {
            out.push_back(static_cast<char>(HexVal(in[i + 1]) * 16 + HexVal(in[i + 2])));
            i += 2;
        } else {
            out.push_back(in[i]);
        }
    }
    return out;
}

std::string FormValue(const std::string& body, const char* key) {
    std::string k = std::string(key) + "=";
    size_t pos = body.find(k);
    if (pos == std::string::npos) {
        return "";
    }
    if (pos != 0 && body[pos - 1] != '&') {
        return "";
    }
    pos += k.size();
    size_t end = body.find('&', pos);
    return UrlDecode(body.substr(pos, end == std::string::npos ? std::string::npos : end - pos));
}

std::string ReadBody(httpd_req_t* req) {
    char buf[kMaxBody];
    int total = req->content_len < static_cast<int>(sizeof(buf) - 1) ? req->content_len
                                                                   : sizeof(buf) - 1;
    if (total <= 0) {
        return "";
    }
    int got = httpd_req_recv(req, buf, total);
    if (got <= 0) {
        return "";
    }
    buf[got] = '\0';
    return std::string(buf, got);
}

esp_err_t SendJson(httpd_req_t* req, const std::string& json) {
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, json.c_str(), json.size());
}

esp_err_t RootHandler(httpd_req_t* req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    return httpd_resp_send(req, kRemotePageHtml, HTTPD_RESP_USE_STRLEN);
}

esp_err_t CitiesHandler(httpd_req_t* req) {
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
    return httpd_resp_send(req, kCityTableJson, HTTPD_RESP_USE_STRLEN);
}

esp_err_t StateHandler(httpd_req_t* req) {
    auto& page = StandbyPage::GetInstance();
    int brightness = 0;
    if (auto* bl = Board::GetInstance().GetBacklight()) {
        brightness = bl->brightness();
    }
    std::string json = "{\"ok\":true,\"code\":\"" + page.CityCode() + "\",\"name\":\"" +
                       page.CityName() + "\",\"brightness\":" + std::to_string(brightness) + "}";
    return SendJson(req, json);
}

esp_err_t CityPostHandler(httpd_req_t* req) {
    std::string body = ReadBody(req);
    std::string code = FormValue(body, "code");
    std::string name = FormValue(body, "name");
    if (code.empty() || code.size() > 12) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "code missing");
        return ESP_FAIL;
    }
    StandbyPage::GetInstance().SetCity(code, name);
    ESP_LOGI(TAG, "city -> %s %s", code.c_str(), name.c_str());
    return SendJson(req, "{\"ok\":true}");
}

esp_err_t BrightnessPostHandler(httpd_req_t* req) {
    std::string body = ReadBody(req);
    std::string v = FormValue(body, "v");
    int value = v.empty() ? -1 : std::atoi(v.c_str());
    if (value < 1 || value > 100) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad value");
        return ESP_FAIL;
    }
    if (auto* bl = Board::GetInstance().GetBacklight()) {
        bl->SetBrightness(static_cast<uint8_t>(value), true);  // true = 写入设置，断电不丢
        ESP_LOGI(TAG, "brightness -> %d", value);
    }
    return SendJson(req, "{\"ok\":true}");
}

esp_err_t BgPostHandler(httpd_req_t* req) {
    constexpr size_t kExpect = 240 * 320 * 2;  // 153600 字节 RGB565
    if (req->content_len != static_cast<int>(kExpect)) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "expect 153600 bytes");
        return ESP_FAIL;
    }
    // 153KB，优先放 PSRAM，实在没有再用内部 RAM
    auto* buf = static_cast<uint8_t*>(heap_caps_malloc(kExpect, MALLOC_CAP_SPIRAM));
    if (buf == nullptr) {
        buf = static_cast<uint8_t*>(heap_caps_malloc(kExpect, MALLOC_CAP_8BIT));
    }
    if (buf == nullptr) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
        return ESP_FAIL;
    }

    size_t got = 0;
    int timeouts = 3;
    while (got < kExpect) {
        int n = httpd_req_recv(req, reinterpret_cast<char*>(buf) + got, kExpect - got);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) {
            if (--timeouts < 0) {
                free(buf);
                httpd_resp_send_err(req, HTTPD_408_REQ_TIMEOUT, "recv timeout");
                return ESP_FAIL;
            }
            continue;
        }
        if (n <= 0) {
            free(buf);
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "recv failed");
            return ESP_FAIL;
        }
        got += static_cast<size_t>(n);
    }

    bool ok = StandbyPage::GetInstance().SetUserBackground(buf, kExpect);
    free(buf);
    if (!ok) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "save failed");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "background updated (%u bytes)", static_cast<unsigned>(kExpect));
    return SendJson(req, "{\"ok\":true}");
}

esp_err_t BgResetHandler(httpd_req_t* req) {
    StandbyPage::GetInstance().ResetUserBackground();
    return SendJson(req, "{\"ok\":true}");
}

}  // namespace

void RemoteControl::Start() {
    if (g_server != nullptr) {
        return;
    }
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 6144;
    config.max_uri_handlers = 16;
    config.lru_purge_enable = true;
    config.server_port = 80;
    config.recv_wait_timeout = 20;  // 传背景图有 153KB，默认 5 秒不够

    if (httpd_start(&g_server, &config) != ESP_OK) {
        ESP_LOGE(TAG, "http server start failed");
        g_server = nullptr;
        return;
    }

    httpd_uri_t root = {};
    root.uri = "/";
    root.method = HTTP_GET;
    root.handler = RootHandler;

    httpd_uri_t cities = {};
    cities.uri = "/cities.json";
    cities.method = HTTP_GET;
    cities.handler = CitiesHandler;

    httpd_uri_t state = {};
    state.uri = "/api/state";
    state.method = HTTP_GET;
    state.handler = StateHandler;

    httpd_uri_t city = {};
    city.uri = "/api/city";
    city.method = HTTP_POST;
    city.handler = CityPostHandler;

    httpd_uri_t brightness = {};
    brightness.uri = "/api/brightness";
    brightness.method = HTTP_POST;
    brightness.handler = BrightnessPostHandler;

    httpd_uri_t bg = {};
    bg.uri = "/api/bg";
    bg.method = HTTP_POST;
    bg.handler = BgPostHandler;

    httpd_uri_t bg_reset = {};
    bg_reset.uri = "/api/bg/reset";
    bg_reset.method = HTTP_POST;
    bg_reset.handler = BgResetHandler;

    httpd_register_uri_handler(g_server, &root);
    httpd_register_uri_handler(g_server, &cities);
    httpd_register_uri_handler(g_server, &state);
    httpd_register_uri_handler(g_server, &city);
    httpd_register_uri_handler(g_server, &brightness);
    httpd_register_uri_handler(g_server, &bg);
    httpd_register_uri_handler(g_server, &bg_reset);
    RegisterMusicHandlers(g_server);
    ESP_LOGI(TAG, "http control server ready on port 80");
}
