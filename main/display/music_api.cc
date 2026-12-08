#include "music_api.h"

#include "music_player.h"
#include "settings.h"

#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#define TAG "MusicApi"

namespace {

constexpr size_t kMaxBody = 1024;

// 取歌地址都做成模板，{q} 填搜索词、{id} 填歌曲 ID。
// 默认是网易云免登录的那套，将来坏了在手机上改这里就行。
constexpr const char* kDefaultSearch =
    "https://music.163.com/api/search/get?s={q}&type=1&limit=12";
constexpr const char* kDefaultStream =
    "https://music.163.com/song/media/outer/url?id={id}.mp3";
constexpr const char* kDefaultLyric =
    "https://music.163.com/api/song/lyric?id={id}&lv=1&kv=0&tv=0";

struct MusicSource {
    std::string search;
    std::string stream;
    std::string lyric;
};

MusicSource LoadSource() {
    Settings settings("music", false);
    MusicSource s;
    s.search = settings.GetString("search", kDefaultSearch);
    s.stream = settings.GetString("stream", kDefaultStream);
    s.lyric = settings.GetString("lyric", kDefaultLyric);
    return s;
}

void SaveSource(const MusicSource& s) {
    Settings settings("music", true);
    settings.SetString("search", s.search);
    settings.SetString("stream", s.stream);
    settings.SetString("lyric", s.lyric);
}

std::string ReplaceAll(std::string text, const std::string& from, const std::string& to) {
    if (from.empty()) {
        return text;
    }
    size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        pos += to.size();
    }
    return text;
}

std::string UrlEncode(const std::string& in) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(in.size() * 3);
    for (unsigned char c : in) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

int HexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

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
    // httpd_req_recv 一次不一定读满，要循环读，否则长歌名会被截断
    int got = 0;
    while (got < total) {
        int n = httpd_req_recv(req, buf + got, total - got);
        if (n <= 0) {
            break;
        }
        got += n;
    }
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

// 拉一个 http(s) 文本接口，把响应原样带回来（搜索结果是 JSON，设备不解析，交给手机）
bool HttpGetText(const std::string& url, std::string& out, size_t max_size = 64 * 1024) {
    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.timeout_ms = 12000;
    cfg.buffer_size = 2048;
    cfg.user_agent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64)";
    // 网易云是 https，必须挂证书包，否则握手直接失败
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr) {
        return false;
    }
    esp_http_client_set_header(client, "Referer", "https://music.163.com/");
    esp_http_client_set_header(client, "Accept", "application/json, text/plain, */*");
    bool ok = false;
    if (esp_http_client_open(client, 0) == ESP_OK) {
        esp_http_client_fetch_headers(client);
        char buf[1024];
        int n;
        while ((n = esp_http_client_read(client, buf, sizeof(buf))) > 0) {
            out.append(buf, n);
            if (out.size() > max_size) {
                break;
            }
        }
        ok = !out.empty();
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    return ok;
}

std::string JsonEscape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (char c : in) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
            out.push_back(c);
        } else if (c == '\n') {
            out += "\\n";
        } else {
            out.push_back(c);
        }
    }
    return out;
}

esp_err_t MusicStateHandler(httpd_req_t* req) {
    auto& mp = MusicPlayer::GetInstance();
    std::string json = "{\"ok\":true,\"active\":";
    json += mp.active() ? "true" : "false";
    json += ",\"paused\":";
    json += mp.paused() ? "true" : "false";
    json += ",\"pos\":" + std::to_string(mp.position_ms());
    json += ",\"dur\":" + std::to_string(mp.duration_ms());
    json += ",\"volume\":" + std::to_string(mp.volume());
    json += ",\"title\":\"" + JsonEscape(mp.title()) + "\"";
    json += ",\"artist\":\"" + JsonEscape(mp.artist()) + "\"}";
    return SendJson(req, json);
}

esp_err_t MusicSearchHandler(httpd_req_t* req) {
    std::string q = FormValue(ReadBody(req), "q");
    if (q.empty()) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "q missing");
        return ESP_FAIL;
    }
    MusicSource src = LoadSource();
    std::string url = ReplaceAll(src.search, "{q}", UrlEncode(q));
    std::string body;
    if (!HttpGetText(url, body)) {
        ESP_LOGW(TAG, "search failed: %s", url.c_str());
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "search failed");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, body.c_str(), body.size());
}

esp_err_t MusicPlayHandler(httpd_req_t* req) {
    std::string body = ReadBody(req);
    std::string id = FormValue(body, "id");
    std::string name = FormValue(body, "name");
    std::string artist = FormValue(body, "artist");
    int dur = std::atoi(FormValue(body, "dur").c_str());
    if (id.empty()) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "id missing");
        return ESP_FAIL;
    }
    MusicSource src = LoadSource();
    std::string url = ReplaceAll(src.stream, "{id}", id);
    if (!MusicPlayer::GetInstance().PlayUrl(url, name, artist, dur)) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "play failed");
        return ESP_FAIL;
    }
    MusicPlayer::GetInstance().LoadLyricUrl(ReplaceAll(src.lyric, "{id}", id));
    ESP_LOGI(TAG, "play id=%s %s - %s", id.c_str(), name.c_str(), artist.c_str());
    return SendJson(req, "{\"ok\":true}");
}

esp_err_t MusicCtlHandler(httpd_req_t* req) {
    std::string body = ReadBody(req);
    std::string action = FormValue(body, "action");
    auto& mp = MusicPlayer::GetInstance();
    if (action == "pause") {
        mp.SetPaused(true);
    } else if (action == "resume") {
        mp.SetPaused(false);
    } else if (action == "stop") {
        mp.Stop();
    } else if (action == "volume") {
        mp.SetVolume(std::atoi(FormValue(body, "v").c_str()));
    } else {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad action");
        return ESP_FAIL;
    }
    return SendJson(req, "{\"ok\":true}");
}

esp_err_t MusicSourceHandler(httpd_req_t* req) {
    if (req->method == HTTP_GET) {
        MusicSource s = LoadSource();
        std::string json = "{\"ok\":true,\"search\":\"" + JsonEscape(s.search) + "\",\"stream\":\"" +
                           JsonEscape(s.stream) + "\",\"lyric\":\"" + JsonEscape(s.lyric) + "\"}";
        return SendJson(req, json);
    }
    std::string body = ReadBody(req);
    MusicSource s = LoadSource();
    std::string search = FormValue(body, "search");
    std::string stream = FormValue(body, "stream");
    std::string lyric = FormValue(body, "lyric");
    if (!search.empty()) s.search = search;
    if (!stream.empty()) s.stream = stream;
    if (!lyric.empty()) s.lyric = lyric;
    SaveSource(s);
    ESP_LOGI(TAG, "music source updated");
    return SendJson(req, "{\"ok\":true}");
}

esp_err_t MusicProbeHandler(httpd_req_t* req) {
    // 查 I2S 真实速率：写 1 秒 PCM，看实际花了多少毫秒
    int rate = 44100;
    char q[32];
    if (httpd_req_get_url_query_len(req) > 0 &&
        httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        std::string query(q);
        std::string r = FormValue(query, "rate");
        if (!r.empty()) {
            rate = std::atoi(r.c_str());
        }
    }
    std::string json = MusicPlayer::GetInstance().ProbeOutput(rate);
    return SendJson(req, json);
}

}  // namespace

void RegisterMusicHandlers(httpd_handle_t server) {
    static httpd_uri_t state = {};
    state.uri = "/api/music/state";
    state.method = HTTP_GET;
    state.handler = MusicStateHandler;
    httpd_register_uri_handler(server, &state);

    static httpd_uri_t search = {};
    search.uri = "/api/music/search";
    search.method = HTTP_POST;
    search.handler = MusicSearchHandler;
    httpd_register_uri_handler(server, &search);

    static httpd_uri_t play = {};
    play.uri = "/api/music/play";
    play.method = HTTP_POST;
    play.handler = MusicPlayHandler;
    httpd_register_uri_handler(server, &play);

    static httpd_uri_t ctl = {};
    ctl.uri = "/api/music/ctl";
    ctl.method = HTTP_POST;
    ctl.handler = MusicCtlHandler;
    httpd_register_uri_handler(server, &ctl);

    static httpd_uri_t source_get = {};
    source_get.uri = "/api/music/source";
    source_get.method = HTTP_GET;
    source_get.handler = MusicSourceHandler;
    httpd_register_uri_handler(server, &source_get);

    // HTTP_ANY 是个 int 宏，C++ 里塞不进 http_method 枚举，所以 GET/POST 各注册一次
    static httpd_uri_t source_post = {};
    source_post.uri = "/api/music/source";
    source_post.method = HTTP_POST;
    source_post.handler = MusicSourceHandler;
    httpd_register_uri_handler(server, &source_post);

    static httpd_uri_t probe = {};
    probe.uri = "/api/music/probe";
    probe.method = HTTP_GET;
    probe.handler = MusicProbeHandler;
    httpd_register_uri_handler(server, &probe);

    ESP_LOGI(TAG, "music api registered");
}