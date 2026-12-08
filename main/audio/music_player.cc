#include "music_player.h"

#include "application.h"  // GetAudioService()：把 PCM 交给主板输出
#include "audio_codec.h"
#include "display/standby_page.h"  // 待机页一行“歌名 · 歌手”
#include "board.h"

#include <esp_crt_bundle.h>
// MP3 只能走裸解码器：simple_dec 的默认注册里根本没有 MP3（只有 wav/m4a/ogg/ts），
// 官方注释也写了“只用 MP3 就直接调 esp_mp3_dec_*，别走通用接口”。
#include <esp_audio_dec.h>
#include <esp_mp3_dec.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/stream_buffer.h>
#include <freertos/task.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>

#define TAG "Music"

namespace {

constexpr size_t kInBufSize = 8 * 1024;    // 网络读缓冲
constexpr size_t kOutBufSize = 16 * 1024;  // 一帧 PCM 输出缓冲
constexpr int kStackSize = 12 * 1024;
constexpr size_t kRingBytes = 1024 * 1024;  // 下载环形缓冲 1MB（PSRAM），约 60 秒的歌

// 歌词里这些是制作名单，不要显示
const char* kCreditWords[] = {"作词", "作曲", "编曲", "制作", "录音", "混音", "母带", "和声",
                              "吉他", "贝斯", "鼓",   "监制", "出品", "统筹", "发行"};

// 线性插值重采样（单声道）。phase/prev 跨块传递，保证块与块之间不断点。
void ResampleLinear(const std::vector<int16_t>& in, int in_rate, int out_rate, double& phase,
                    int16_t& prev, std::vector<int16_t>& out) {
    out.clear();
    const int n = static_cast<int>(in.size());
    if (n <= 0 || in_rate <= 0 || out_rate <= 0) {
        return;
    }
    if (in_rate == out_rate) {
        out = in;
        phase = 0.0;
        prev = in[n - 1];
        return;
    }
    const double step = static_cast<double>(in_rate) / static_cast<double>(out_rate);
    double pos = phase;
    if (pos < 0.0) {
        pos = 0.0;
    }
    out.reserve(static_cast<size_t>(n / step) + 2);
    while (pos < n - 1) {
        int i = static_cast<int>(pos);
        if (i < 0) {
            i = 0;
        }
        double t = pos - i;
        int16_t a = (i == 0) ? prev : in[i - 1];
        int16_t b = in[i];
        out.push_back(static_cast<int16_t>(a + (b - a) * t));
        pos += step;
    }
    phase = pos - (n - 1);
    if (phase < 0.0) {
        phase = 0.0;
    }
    prev = in[n - 1];
}

bool LooksLikeCredit(const std::string& s) {
    for (const char* w : kCreditWords) {
        if (s.find(w) != std::string::npos) {
            return true;
        }
    }
    return false;
}

std::string Trim(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) {
        return "";
    }
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

// 极简 JSON 字符串取值：找到 "key":"..." 并取出转义后的内容
bool JsonStringValue(const std::string& json, const std::string& key, std::string& out) {
    std::string needle = "\"" + key + "\":\"";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) {
        return false;
    }
    pos += needle.size();
    std::string result;
    for (size_t i = pos; i < json.size(); ++i) {
        char c = json[i];
        if (c == '\\' && i + 1 < json.size()) {
            char n = json[i + 1];
            if (n == 'n') {
                result.push_back('\n');
            } else if (n == 't') {
                result.push_back('\t');
            } else if (n == 'r') {
                result.push_back('\r');
            } else if (n == 'u') {
                // \uXXXX：中文歌词里基本用不到，跳过四个 hex
                i += 4;
            } else {
                result.push_back(n);
            }
            ++i;
        } else if (c == '"') {
            out = result;
            return true;
        } else {
            result.push_back(c);
        }
    }
    return false;
}

}  // namespace

namespace {

// 302 的 Location 头只能从事件回调里捞，get_header 拿不到响应头
struct RedirectCtx {
    char location[512];
};

esp_err_t RedirectEventHandler(esp_http_client_event_t* evt) {
    if (evt == nullptr) {
        return ESP_OK;
    }
    if (evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key != nullptr &&
        evt->header_value != nullptr) {
        if (strncasecmp(evt->header_key, "Location", 8) == 0) {
            auto* ctx = static_cast<RedirectCtx*>(evt->user_data);
            if (ctx != nullptr) {
                snprintf(ctx->location, sizeof(ctx->location), "%s", evt->header_value);
            }
        }
    }
    return ESP_OK;
}

}  // namespace

// ---------------------------------------------------------------------------
// 下载任务：只干一件事——把歌的字节流灌进环形缓冲。
//
// 为什么必须单独一个任务：喇叭写入是“实时阻塞”的（写 48ms 的音频就要卡住 48ms），
// 如果读网络和写喇叭挤在同一个任务里，写的时候完全没空读，网络那边就断供；
// 实测单线程时每秒只能解出 3~4 千个样本（应该 24000），歌听着像卡带。
// 拆成两个任务后，下载一直在后台补数据，播放那边只管按节奏取，互不干扰。
// ---------------------------------------------------------------------------
struct DownloadCtx {
    std::string url;
    StreamBufferHandle_t sb = nullptr;  // 环形缓冲（PSRAM），下载方写、播放方读
    std::atomic<bool> stop{false};
    std::atomic<bool> done{false};  // 读到结尾（正常结束或出错都算）
    std::atomic<bool> exited{false};
    std::atomic<int> content_len{0};
};

void DownloadTaskEntry(void* arg) {
    auto* ctx = static_cast<DownloadCtx*>(arg);
    uint8_t* buf = static_cast<uint8_t*>(heap_caps_malloc(4096, MALLOC_CAP_SPIRAM));
    if (buf == nullptr) {
        buf = static_cast<uint8_t*>(malloc(4096));
    }
    esp_http_client_handle_t client = nullptr;
    std::string cur = ctx->url;
    bool have_stream = false;

    if (buf != nullptr) {
        // 自己跟 302（网易云外链跳到 CDN），最多 4 跳
        for (int hop = 0; hop < 4 && !have_stream && !ctx->stop.load(); ++hop) {
            if (client != nullptr) {
                esp_http_client_close(client);
                esp_http_client_cleanup(client);
                client = nullptr;
            }
            esp_http_client_config_t cfg = {};
            cfg.url = cur.c_str();
            cfg.timeout_ms = 2000;  // 短一点：停止时能尽快退出，不拖住收尾
            cfg.buffer_size = 4096;
            cfg.keep_alive_enable = false;
            cfg.user_agent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64)";
            cfg.crt_bundle_attach = esp_crt_bundle_attach;
            static RedirectCtx redirect_ctx;
            redirect_ctx.location[0] = '\0';
            cfg.user_data = &redirect_ctx;
            cfg.event_handler = RedirectEventHandler;
            client = esp_http_client_init(&cfg);
            if (client == nullptr) {
                ESP_LOGE(TAG, "http init failed");
                break;
            }
            esp_http_client_set_header(client, "Referer", "https://music.163.com/");
            esp_http_client_set_header(client, "Accept", "*/*");
            if (esp_http_client_open(client, 0) != ESP_OK) {
                ESP_LOGE(TAG, "http open failed");
                break;
            }
            int64_t content_len = esp_http_client_fetch_headers(client);
            int status = esp_http_client_get_status_code(client);
            if (status >= 300 && status < 400) {
                std::string next(redirect_ctx.location);
                if (!next.empty()) {
                    ESP_LOGI(TAG, "redirect %d -> %s", status, next.c_str());
                    if (next.rfind("http", 0) == 0) {
                        cur = next;
                    } else if (next[0] == '/') {
                        size_t p = cur.find("://");
                        size_t slash = p == std::string::npos ? std::string::npos : cur.find('/', p + 3);
                        cur = (slash == std::string::npos ? cur : cur.substr(0, slash)) + next;
                    }
                    continue;
                }
                ESP_LOGW(TAG, "redirect without location, status %d", status);
                break;
            }
            ESP_LOGI(TAG, "stream status %d, content_len %d", status, static_cast<int>(content_len));
            if (content_len > 0) {
                ctx->content_len.store(static_cast<int>(content_len));
            }
            have_stream = true;
        }
    }

    while (have_stream && !ctx->stop.load()) {
        int n = esp_http_client_read(client, reinterpret_cast<char*>(buf), 4096);
        if (n > 0) {
            size_t off = 0;
            while (off < static_cast<size_t>(n) && !ctx->stop.load()) {
                size_t w = xStreamBufferSend(ctx->sb, buf + off, static_cast<size_t>(n) - off,
                                             pdMS_TO_TICKS(100));
                off += w;
            }
        } else if (n == 0) {
            if (esp_http_client_is_complete_data_received(client)) {
                break;
            }
            if (ctx->stop.load()) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(50));
        } else {
            ESP_LOGW(TAG, "read error %d", n);
            break;
        }
    }

    if (buf != nullptr) {
        free(buf);
    }
    ctx->done.store(true);
    ctx->exited.store(true);
    vTaskDelete(nullptr);
}

MusicPlayer& MusicPlayer::GetInstance() {
    static MusicPlayer instance;
    return instance;
}

std::string MusicPlayer::title() const {
    std::lock_guard<std::mutex> lock(info_mutex_);
    return title_;
}

std::string MusicPlayer::artist() const {
    std::lock_guard<std::mutex> lock(info_mutex_);
    return artist_;
}

void MusicPlayer::SetVolume(int v) {
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    volume_.store(v);
    ESP_LOGI(TAG, "music volume -> %d", v);
}

bool MusicPlayer::PlayUrl(const std::string& url, const std::string& title,
                          const std::string& artist, int duration_ms_hint) {
    if (url.empty()) {
        return false;
    }
    // 先让上一首退出，避免两路同时往喇叭写
    stop_requested_.store(true);
    for (int i = 0; i < 60 && active_.load(); ++i) {
        vTaskDelay(pdMS_TO_TICKS(25));
    }
    stop_requested_.store(false);
    paused_.store(false);
    position_ms_.store(0);
    duration_ms_.store(duration_ms_hint);
    lyric_index_.store(-1);
    {
        std::lock_guard<std::mutex> lock(info_mutex_);
        title_ = title;
        artist_ = artist;
    }

    {
        std::lock_guard<std::mutex> lock(session_mutex_);
        active_.store(true);
        session_.fetch_add(1);
    }

    auto* arg = new std::string(url);
    if (xTaskCreate(PlayTaskEntry, "music_play", kStackSize, arg, 4, nullptr) != pdPASS) {
        delete arg;
        active_.store(false);
        ESP_LOGE(TAG, "create play task failed");
        return false;
    }
    ESP_LOGI(TAG, "play: %s - %s", title.c_str(), artist.c_str());
    return true;
}

void MusicPlayer::Stop() {
    if (!active_.load()) {
        return;
    }
    stop_requested_.store(true);
    ESP_LOGI(TAG, "stop requested");
}

void MusicPlayer::TogglePause() {
    SetPaused(!paused_.load());
}

void MusicPlayer::SetPaused(bool paused) {
    if (!active_.load()) {
        return;
    }
    paused_.store(paused);
    ESP_LOGI(TAG, "%s", paused ? "paused" : "resumed");
}

void MusicPlayer::PlayTaskEntry(void* arg) {
    auto* url = static_cast<std::string*>(arg);
    std::string target = *url;
    delete url;
    // 待机页显示“歌名 · 歌手”（不做播放页、不做歌词）
    StandbyPage::GetInstance().SetNowPlaying(GetInstance().title(), GetInstance().artist());
    GetInstance().PlayLoop(target);
    // 放完/停了就收起来，别在待机页上留残留
    StandbyPage::GetInstance().SetNowPlaying("", "");
    vTaskDelete(nullptr);
}

void MusicPlayer::PlayLoop(std::string url) {
    AudioCodec* codec = Board::GetInstance().GetAudioCodec();
    if (codec == nullptr) {
        ESP_LOGE(TAG, "no audio codec");
        active_.store(false);
        return;
    }

    void* dec = nullptr;
    uint8_t* in_buf = nullptr;
    uint8_t* out_buf = nullptr;
    int original_rate = codec->output_sample_rate();
    // 喇叭的固定输出采样率（这块板是 24k），音乐一律重采样到这个值。
    // 只读这个值，绝不改时钟；PCM 交给主板后由主板自己的输出逻辑送喇叭。
    int out_rate = original_rate > 0 ? original_rate : 24000;
    std::vector<int16_t> pcm;
    std::vector<int16_t> rs_buf;
    double rs_phase = 0.0;
    int16_t rs_prev = 0;
    int decoded_bytes_total = 0;
    int rate = original_rate > 0 ? original_rate : 16000;
    int channels = 1;

    do {
        // 网络下载交给独立任务（DownloadTaskEntry），本任务只负责解码 + 交给主板。
        // 必须拆开：主板播放队列满时 push 会阻塞（队列只有 2 帧 ≈ 120ms），
        // 阻塞期间如果还要自己去读网络，网络就断供——实测每秒只解出 3~4 千样本。
        auto* ctx = new DownloadCtx();
        ctx->url = url;
        ctx->sb = xStreamBufferCreateWithCaps(kRingBytes, 1, MALLOC_CAP_SPIRAM);
        if (ctx->sb == nullptr) {
            ctx->sb = xStreamBufferCreateWithCaps(kRingBytes, 1, MALLOC_CAP_8BIT);
        }
        if (ctx->sb == nullptr) {
            ESP_LOGE(TAG, "no memory for ring buffer");
            delete ctx;
            break;
        }
        if (xTaskCreate(DownloadTaskEntry, "music_dl", 8 * 1024, ctx, 4, nullptr) != pdPASS) {
            ESP_LOGE(TAG, "create download task failed");
            vStreamBufferDelete(ctx->sb);
            delete ctx;
            break;
        }
        // 等它连上（最多 3 秒），主要是为了拿 content_len 估时长
        for (int i = 0; i < 60; ++i) {
            if (ctx->content_len.load() > 0 || ctx->done.load()) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        if (ctx->done.load() && ctx->content_len.load() <= 0) {
            ESP_LOGW(TAG, "stream not available");
            ctx->stop.store(true);
            for (int i = 0; i < 150 && !ctx->exited.load(); ++i) {
                vTaskDelay(pdMS_TO_TICKS(20));
            }
            if (ctx->exited.load()) {
                vStreamBufferDelete(ctx->sb);
                delete ctx;
            }
            break;
        }
        int64_t content_len = ctx->content_len.load();
        if (content_len <= 0) {
            ESP_LOGW(TAG, "no content length");
        }

        esp_audio_err_t open_err = esp_mp3_dec_open(nullptr, 0, &dec);
        if (open_err != ESP_AUDIO_ERR_OK || dec == nullptr) {
            ESP_LOGE(TAG, "mp3 decoder open failed, err %d", static_cast<int>(open_err));
            break;
        }
        ESP_LOGI(TAG, "mp3 decoder ready");

        in_buf = static_cast<uint8_t*>(heap_caps_malloc(kInBufSize, MALLOC_CAP_SPIRAM));
        out_buf = static_cast<uint8_t*>(heap_caps_malloc(kOutBufSize, MALLOC_CAP_SPIRAM));
        if (in_buf == nullptr || out_buf == nullptr) {
            in_buf = in_buf ? in_buf : static_cast<uint8_t*>(heap_caps_malloc(kInBufSize, MALLOC_CAP_8BIT));
            out_buf = out_buf ? out_buf : static_cast<uint8_t*>(heap_caps_malloc(kOutBufSize, MALLOC_CAP_8BIT));
        }
        if (in_buf == nullptr || out_buf == nullptr) {
            ESP_LOGE(TAG, "no memory for buffers");
            break;
        }

        bool rate_switched = false;
        bool fmt_logged = false;
        uint32_t avail = 0;  // 缓冲里还没被解码器吃掉的字节（一帧可能被 8K 边界切断）
        bool eos = false;
        int eof_guard = 0;
        // 诊断：到底写进了多少样本、花了多少毫秒。用它算 I2S 真实消费速率，
        // 比猜配置靠谱（声音快一倍就是这里的数字对不上设的采样率）。
        int64_t diag_t0 = esp_timer_get_time();
        long long diag_samples = 0;
        int diag_blocks = 0;
        int stall = 0;
        while (!stop_requested_.load()) {
            if (paused_.load()) {
                vTaskDelay(pdMS_TO_TICKS(50));
                continue;
            }

            // 1) 从环形缓冲取数据（下载任务在后台一直补，慢网络也不会卡住播放）
            if (!eos && avail < kInBufSize) {
                size_t n = xStreamBufferReceive(ctx->sb, in_buf + avail,
                                                kInBufSize - avail, pdMS_TO_TICKS(200));
                if (n > 0) {
                    avail += static_cast<uint32_t>(n);
                    eof_guard = 0;
                } else if (ctx->done.load() && xStreamBufferIsEmpty(ctx->sb)) {
                    eos = true;   // 下载结束且缓冲取空：这首歌放完了
                }
                if (n == 0) {
                    continue;
                }
            }
            if (avail == 0) {
                if (eos) {
                    break;
                }
                continue;
            }

            // 2) 解一帧
            esp_audio_dec_in_raw_t raw = {};
            raw.buffer = in_buf;
            raw.len = avail;
            esp_audio_dec_out_frame_t frame = {};
            frame.buffer = out_buf;
            frame.len = kOutBufSize;
            esp_audio_dec_info_t info = {};
            esp_audio_err_t err = esp_mp3_dec_decode(dec, &raw, &frame, &info);

            if (err == ESP_AUDIO_ERR_BUFF_NOT_ENOUGH) {
                ESP_LOGW(TAG, "out buffer too small, need %u", static_cast<unsigned>(frame.needed_size));
                break;
            }
            if (raw.consumed > 0 && raw.consumed <= avail) {
                memmove(in_buf, in_buf + raw.consumed, avail - raw.consumed);
                avail -= raw.consumed;
            }
            if (err != ESP_AUDIO_ERR_OK || frame.decoded_size == 0) {
                if (raw.consumed == 0) {
                    // 数据不够一整帧：要么继续读，要么（缓冲已满时）丢一个字节重新对齐同步字
                    if (avail >= kInBufSize) {
                        memmove(in_buf, in_buf + 1, avail - 1);
                        avail -= 1;
                    } else if (eos) {
                        break;
                    }
                    if (++stall > 4000) {
                        ESP_LOGW(TAG, "decode stalled, give up");
                        break;
                    }
                }
                continue;
            }
            stall = 0;

            if (info.sample_rate > 0) {
                rate = static_cast<int>(info.sample_rate);
            }
            if (info.channel > 0) {
                channels = info.channel;
            }
            if (!rate_switched) {
                // 不动 I2S 采样率，也不自己去开关喇叭输出：PCM 交给主板，
                // 由主板自己的输出任务负责开关和写喇叭。
                ESP_LOGI(TAG, "music %d Hz -> speaker %d Hz (resample), %d ch", rate,
                         out_rate, channels);
                rate_switched = true;
            } else if (!fmt_logged) {
                fmt_logged = true;
                ESP_LOGI(TAG, "dec: %d Hz %d ch %d bit %d kbps frame %d, decoded %u B",
                         static_cast<int>(info.sample_rate), static_cast<int>(info.channel),
                         static_cast<int>(info.bits_per_sample), static_cast<int>(info.bitrate),
                         static_cast<int>(info.frame_size), static_cast<unsigned>(frame.decoded_size));
            }

            // 解码器可能吐 16 位也可能吐 32 位 PCM，按实际位深取，不然声音会快一倍还发破。
            // 声道不迷信 info.channel（各版本含义不一致），直接按“一帧采样点数”判断：
            // MP3 一帧最多 1152 个采样（MPEG2 是 576），解出超过 1500 就说明是双声道交错。
            int bps = info.bits_per_sample > 0 ? static_cast<int>(info.bits_per_sample) : 16;
            int bytes_per_sample = bps >= 32 ? 4 : 2;
            int total = static_cast<int>(frame.decoded_size / bytes_per_sample);
            bool stereo = total > 1500;
            int frames = stereo ? total / 2 : total;
            int samples = frames;
            pcm.resize(frames);
            if (bps >= 32) {
                const auto* src32 = reinterpret_cast<const int32_t*>(frame.buffer);
                // 32 位 PCM 一般是左对齐（低 16 位是 0），但也可能只有低位是有效数据，
                // 看一下峰值决定要不要右移，不然会变无声
                int shift = 16;
                int32_t peak = 0;
                int probe = total < 64 ? total : 64;
                for (int i = 0; i < probe; ++i) {
                    int32_t a = src32[i] < 0 ? -src32[i] : src32[i];
                    if (a > peak) {
                        peak = a;
                    }
                }
                if (peak > 0 && peak < (1 << 14)) {
                    shift = 0;
                }
                for (int i = 0; i < frames; ++i) {
                    int32_t v = stereo ? (src32[i * 2] + src32[i * 2 + 1]) / 2 : src32[i];
                    pcm[i] = static_cast<int16_t>(v >> shift);
                }
            } else {
                const auto* src = reinterpret_cast<const int16_t*>(frame.buffer);
                for (int i = 0; i < frames; ++i) {
                    int32_t v = stereo ? (static_cast<int32_t>(src[i * 2]) + src[i * 2 + 1]) / 2
                                       : src[i];
                    pcm[i] = static_cast<int16_t>(v);
                }
            }

            // 重采样到喇叭固定的采样率（24k）。这一段是修“声音快一倍、失真”的关键：
            // 之前是把 44.1k 的 PCM 直接当 24k 灌进去，等于 1.8 倍速。
            ResampleLinear(pcm, rate, out_rate, rs_phase, rs_prev, rs_buf);

            // 软件音量（不动 codec 的 output_volume_，免得把助手音量也改了）
            int vol = volume_.load();
            if (vol < 100) {
                int32_t factor = (vol * vol * 65536) / 10000;  // 与 codec 的平方曲线一致
                for (auto& s : rs_buf) {
                    int32_t v = (static_cast<int32_t>(s) * factor) >> 16;
                    s = static_cast<int16_t>(v > 32767 ? 32767 : (v < -32768 ? -32768 : v));
                }
            }

            if (stop_requested_.load()) {
                break;
            }
            // 交给主板：和助手说话走同一个播放队列、同一条输出路径。
            // 我们不碰 I2S、不改采样率、不自己开关输出，也不复制声道。
            samples = static_cast<int>(rs_buf.size());
            Application::GetInstance().GetAudioService().PushPcmToPlayback(std::move(rs_buf));
            rs_buf.clear();

            diag_samples += samples;
            ++diag_blocks;
            if ((diag_blocks % 100) == 0) {
                int64_t el = (esp_timer_get_time() - diag_t0) / 1000;
                if (el > 0) {
                    ESP_LOGI(TAG,
                             "rate check: %lld samples / %lld ms = %d/s (speaker %d Hz), in %d Hz, %d ch",
                             diag_samples, (long long)el,
                             static_cast<int>(diag_samples * 1000 / el), out_rate, rate, channels);
                }
            }
            decoded_bytes_total += frames * static_cast<int>(sizeof(int16_t));
            if (rate > 0) {
                position_ms_.store(decoded_bytes_total / (rate * 2 / 1000));
            }
            if (duration_ms_.load() <= 0 && content_len > 0) {
                // 没给时长就按 mp3 的 128kbps 粗估一个，够倒计时用
                duration_ms_.store(static_cast<int>(content_len * 8 / 128));
            }
        }
        ESP_LOGI(TAG, "playback ended, consumed %d bytes pcm", decoded_bytes_total);

        // 收尾：先让下载任务退出，再释放缓冲。它可能正卡在 send 上，reset 一下把它唤醒。
        ctx->stop.store(true);
        for (int i = 0; i < 150 && !ctx->exited.load(); ++i) {
            xStreamBufferReset(ctx->sb);
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        if (ctx->exited.load()) {
            vStreamBufferDelete(ctx->sb);
            delete ctx;
        } else {
            // 极端情况：网络读卡住没退出来。宁可漏这点内存，也不能提前释放它的 ctx
            ESP_LOGW(TAG, "download task still running, leak ctx");
        }
    } while (false);

    if (dec != nullptr) {
        esp_mp3_dec_close(dec);
    }
    if (in_buf != nullptr) {
        free(in_buf);
    }
    if (out_buf != nullptr) {
        free(out_buf);
    }
    // 采样率全程没动过（音乐是软件重采样到 24k 的），喇叭输出也不由我们开关，
    // 所以这里什么都不用恢复——助手那条路完全没被碰过。
    stop_requested_.store(false);
    paused_.store(false);
    position_ms_.store(0);
    active_.store(false);
    ESP_LOGI(TAG, "player task exit, heap %u", static_cast<unsigned>(esp_get_free_heap_size()));
}

std::string MusicPlayer::ProbeOutput(int rate) {
    // 注意：这里绝不改采样率。之前 probe 会切 44.1k，测完再切回来，
    // 结果把助手的 24k 配置带坏（小爱同学说话也变调）。现在只按现状测速。
    (void)rate;
    AudioCodec* codec = Board::GetInstance().GetAudioCodec();
    if (codec == nullptr) {
        return "{\"ok\":false,\"err\":\"no codec\"}";
    }
    if (!codec->output_enabled()) {
        codec->EnableOutput(true);
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    int out_rate = codec->output_sample_rate();
    if (out_rate <= 0) {
        return "{\"ok\":false,\"err\":\"no rate\"}";
    }

    // 441Hz 正弦、音量压得很低（约 2%），够测时序又不会吵人。
    // 这里故意按“单声道原样”写（和助手说话完全相同的方式），
    // 用来量喇叭硬件到底多快把 1 秒数据吃掉：took_ms≈500 就是硬件跑两倍速。
    constexpr int kChunk = 512;
    std::vector<int16_t> buf(kChunk);
    int total = out_rate;  // out_rate 个单声道样本 = 1 秒
    int sent = 0;
    int chunks = 0;
    int64_t t0 = esp_timer_get_time();
    double phase = 0.0;
    while (sent < total) {
        int n = total - sent;
        if (n > kChunk) {
            n = kChunk;
        }
        buf.resize(n);
        for (int i = 0; i < n; ++i) {
            buf[i] = static_cast<int16_t>(sin(phase) * 700.0);
            phase += 2.0 * M_PI * 441.0 / out_rate;
            if (phase > 2.0 * M_PI) {
                phase -= 2.0 * M_PI;
            }
        }
        codec->OutputData(buf);
        sent += n;
        ++chunks;
    }
    int took = static_cast<int>((esp_timer_get_time() - t0) / 1000);

    char json[192];
    snprintf(json, sizeof(json),
             "{\"ok\":true,\"speaker_hz\":%d,\"expect_ms\":1000,\"took_ms\":%d,"
             "\"chunks\":%d,\"ratio\":%.2f}",
             out_rate, took, chunks, took / 1000.0);
    ESP_LOGI(TAG, "probe %s", json);
    return std::string(json);
}

void MusicPlayer::LoadLyric(const std::string& song_id) {
    LoadLyricUrl("https://music.163.com/api/song/lyric?id=" + song_id + "&lv=1&kv=0&tv=0");
}

void MusicPlayer::LoadLyricUrl(const std::string& url) {
    if (url.empty()) {
        return;
    }
    ClearLyric();
    auto* arg = new std::string(url);
    if (xTaskCreate(LyricTaskEntry, "music_lyric", 8 * 1024, arg, 3, nullptr) != pdPASS) {
        delete arg;
        ESP_LOGW(TAG, "create lyric task failed");
    }
}

void MusicPlayer::ClearLyric() {
    std::lock_guard<std::mutex> lock(lyric_mutex_);
    lyric_.clear();
    lyric_index_.store(-1);
}

bool MusicPlayer::has_lyric() {
    std::lock_guard<std::mutex> lock(lyric_mutex_);
    return !lyric_.empty();
}

void MusicPlayer::LyricTaskEntry(void* arg) {
    auto* url = static_cast<std::string*>(arg);
    std::string target = *url;
    delete url;
    GetInstance().LyricLoop(target);
    vTaskDelete(nullptr);
}

void MusicPlayer::LyricLoop(std::string url) {
    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.timeout_ms = 10000;
    cfg.buffer_size = 2048;
    cfg.user_agent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64)";
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr) {
        return;
    }
    esp_http_client_set_header(client, "Referer", "https://music.163.com/");

    std::string body;
    body.reserve(16384);
    if (esp_http_client_open(client, 0) == ESP_OK) {
        esp_http_client_fetch_headers(client);
        char buf[1024];
        int n;
        while ((n = esp_http_client_read(client, buf, sizeof(buf))) > 0) {
            body.append(buf, n);
            if (body.size() > 256 * 1024) {
                break;
            }
        }
    }
    esp_http_client_close(client);
    esp_http_client_cleanup(client);

    if (body.empty()) {
        ESP_LOGW(TAG, "lyric fetch empty");
        return;
    }
    std::string lrc;
    if (!JsonStringValue(body, "lyric", lrc) || lrc.empty()) {
        ESP_LOGI(TAG, "no lyric for %s", url.c_str());
        return;
    }

    std::vector<LyricLine> lines;
    size_t pos = 0;
    while (pos < lrc.size()) {
        size_t nl = lrc.find('\n', pos);
        std::string line = lrc.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? lrc.size() : nl + 1;

        std::vector<int> stamps;
        size_t i = 0;
        while (i < line.size() && line[i] == '[') {
            int mm = 0, ss = 0, frac = 0;
            if (sscanf(line.c_str() + i, "[%d:%d.%d]", &mm, &ss, &frac) >= 2) {
                int ms = mm * 60000 + ss * 1000;
                // 小数位可能是 .95（两位）也可能是 .950（三位）
                ms += frac * (frac < 100 ? 10 : 1);
                stamps.push_back(ms);
                size_t close = line.find(']', i);
                if (close == std::string::npos) {
                    i = line.size();
                    break;
                }
                i = close + 1;
            } else {
                break;
            }
        }
        std::string text = Trim(line.substr(i));
        if (text.empty() || LooksLikeCredit(text) || stamps.empty()) {
            continue;
        }
        for (int ms : stamps) {
            lines.push_back({ms, text});
        }
    }

    if (lines.empty()) {
        ESP_LOGI(TAG, "lyric parsed empty for %s", url.c_str());
        return;
    }
    std::sort(lines.begin(), lines.end(),
              [](const LyricLine& a, const LyricLine& b) { return a.ms < b.ms; });

    std::lock_guard<std::mutex> lock(lyric_mutex_);
    lyric_ = std::move(lines);
    lyric_index_.store(-1);
    ESP_LOGI(TAG, "lyric loaded: %u lines", static_cast<unsigned>(lyric_.size()));
}

std::string MusicPlayer::LyricAt(int n) {
    std::lock_guard<std::mutex> lock(lyric_mutex_);
    if (lyric_.empty()) {
        return "";
    }
    int now = position_ms_.load();
    int idx = -1;
    for (size_t i = 0; i < lyric_.size(); ++i) {
        if (lyric_[i].ms <= now) {
            idx = static_cast<int>(i);
        } else {
            break;
        }
    }
    lyric_index_.store(idx);
    int target = idx + n;
    if (target < 0 || target >= static_cast<int>(lyric_.size())) {
        return "";
    }
    return lyric_[target].text;
}
