#include "standby_page.h"

#include "board.h"
#include "display.h"
#include "http.h"
#include "settings.h"

#include <cJSON.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_partition.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <time.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

// 固件内置的中文子集字体（由 lv_font_conv 生成，见 font_simhei_*.c）
LV_FONT_DECLARE(font_simhei_16);
LV_FONT_DECLARE(font_simhei_20);
// 直接借“对话气泡”用的那套内置中文字体来显示歌名：
// 它就是小爱说话时屏幕上的字，常用汉字都齐，不用另外塞字库。
LV_FONT_DECLARE(font_noto_sans_basic_16_4);
// 大号时间用的数字字体（bahnschrift 72，仅含数字与冒号，体积很小）
LV_FONT_DECLARE(font_time_72);

// 背景图：240x320 RGB565 原始数据，由 CMake EMBED_FILES 打进固件
extern const uint8_t bg_standby_start[] asm("_binary_bg_standby_bin_start");
extern const uint8_t bg_standby_end[] asm("_binary_bg_standby_bin_end");

#define TAG "StandbyPage"

namespace {

// 中国天气网镜像（免密钥）。城市代码存在设置里，默认 101271204 = 四川内江资中县，
// 可以在手机网页上换，换完写入 NVS，断电不丢。
constexpr const char* kWeatherHost = "http://t.weather.itboy.net/api/weather/city/";
// 主源：中国天气网官方数据（d1.weather.com.cn），免密钥、纯 HTTP、支持全国所有区县代码。
// 它要求带 Referer，否则返回 403。镜像站经常限流 403，所以把官方放第一位。
constexpr const char* kD1Host = "http://d1.weather.com.cn";
constexpr const char* kWeatherReferer = "http://www.weather.com.cn/";
constexpr const char* kWeatherUa =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) "
    "Chrome/120.0.0.0 Safari/537.36";
constexpr const char* kDefaultCityCode = "101271204";
constexpr int kRefreshMinutes = 20;  // 成功后的刷新间隔
constexpr int kRetryMinutes = 5;     // 失败后的重试间隔
constexpr int kScreenW = 240;
constexpr int kScreenH = 320;
constexpr size_t kBgBytes = static_cast<size_t>(kScreenW) * kScreenH * 2;  // 153600
constexpr uint32_t kBgMagic = 0x42474231;  // "BGB1"，标记 bg 分区里有有效背景
// 背景写盘时只擦这么多：4 字节标记 + 像素，够用又不至于擦掉整个分区
constexpr size_t kBgEraseBytes = ((kBgBytes + 4 + 4095) / 4096) * 4096;
// 下面整块信息统一用的左边距：城市行、分隔线、湿度/风力/空气都从这里起，
// 左边形成一条竖线，看着整齐（不再各按内容宽度居中）。
constexpr int kLeftX = 30;

// 配色（压在照片上，需要高饱和 + 黑色描边才看得清）
constexpr uint32_t kColorDate = 0x222222;     // 深灰
constexpr uint32_t kColorTime = 0x121212;     // 近黑（大号时间）
constexpr uint32_t kColorTemp = 0x121212;     // 近黑（温度区间）
constexpr uint32_t kColorWeather = 0x1F3A4D;  // 深蓝灰
constexpr uint32_t kColorCity = 0x121212;     // 近黑（城市名）
constexpr uint32_t kColorHumidity = 0x0F5B45; // 墨绿
constexpr uint32_t kColorWind = 0x3A2A5C;     // 深紫
constexpr uint32_t kColorAir = 0x2E5410;      // 深橄榄

lv_image_dsc_t bg_dsc;
lv_style_t outline_small;
lv_style_t outline_big;
bool styles_ready = false;

const char* WeekName(int wday) {
    static const char* kNames[] = {"周日", "周一", "周二", "周三",
                                   "周四", "周五", "周六"};
    return (wday >= 0 && wday < 7) ? kNames[wday] : "";
}

// 从 "高温 28℃" 里取出 "28"
std::string PickNumber(const char* raw) {
    if (raw == nullptr) {
        return "";
    }
    std::string out;
    for (const char* p = raw; *p != '\0'; ++p) {
        if (*p >= '0' && *p <= '9') {
            out.push_back(*p);
        } else if (!out.empty()) {
            break;
        }
    }
    return out;
}

const char* JsonString(cJSON* obj, const char* key) {
    cJSON* item = cJSON_GetObjectItem(obj, key);
    return cJSON_IsString(item) ? item->valuestring : nullptr;
}

// 官方接口返回的是 "var dataSK={...};" 这种 JS，取第一个 { 到最后一个 } 之间的内容
bool ExtractJsonObject(const std::string& body, std::string& out) {
    size_t begin = body.find('{');
    size_t end = body.rfind('}');
    if (begin == std::string::npos || end == std::string::npos || end <= begin) {
        return false;
    }
    out = body.substr(begin, end - begin + 1);
    return true;
}

// 空气质量指数转中文等级（和国标的六档一致）
std::string AqiLabel(int aqi) {
    if (aqi <= 0) {
        return "";
    }
    if (aqi <= 50) {
        return "优";
    }
    if (aqi <= 100) {
        return "良";
    }
    if (aqi <= 150) {
        return "轻度污染";
    }
    if (aqi <= 200) {
        return "中度污染";
    }
    if (aqi <= 300) {
        return "重度污染";
    }
    return "严重污染";
}

// 黑色描边：文字直接压在照片上，没有底色板，全靠这层描边保证可读
void EnsureStyles() {
    if (styles_ready) {
        return;
    }
    lv_style_init(&outline_small);
    lv_style_set_text_outline_stroke_width(&outline_small, 2);
    lv_style_set_text_outline_stroke_color(&outline_small, lv_color_hex(0xFFFFFF));
    lv_style_set_text_outline_stroke_opa(&outline_small, LV_OPA_90);

    lv_style_init(&outline_big);
    lv_style_set_text_outline_stroke_width(&outline_big, 3);
    lv_style_set_text_outline_stroke_color(&outline_big, lv_color_hex(0xFFFFFF));
    lv_style_set_text_outline_stroke_opa(&outline_big, LV_OPA_90);
    styles_ready = true;
}

// 建一个居中标签（默认左上对齐再由调用方调整）
lv_obj_t* MakeLabel(lv_obj_t* parent, const lv_font_t* font, uint32_t color, lv_align_t align,
                    int x, int y, const lv_style_t* outline) {
    lv_obj_t* label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_add_style(label, outline, 0);
    lv_label_set_text(label, "");
    lv_obj_align(label, align, x, y);
    return label;
}

}  // namespace

StandbyPage& StandbyPage::GetInstance() {
    static StandbyPage instance;
    return instance;
}

void StandbyPage::CreateUiLocked() {
    if (root_ != nullptr) {
        return;
    }
    EnsureStyles();

    // 透明容器：不设背景，照片直接透出来
    root_ = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(root_);
    lv_obj_set_size(root_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(root_, 0, 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_TRANSP, 0);
    lv_obj_clear_flag(root_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);

    // 整屏背景图（240x320，RGB565，直接从 flash 读，不占 RAM）
    bg_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    bg_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    bg_dsc.header.flags = 0;
    bg_dsc.header.w = kScreenW;
    bg_dsc.header.h = kScreenH;
    bg_dsc.header.stride = kScreenW * 2;
    bg_dsc.data_size = (uint32_t)(bg_standby_end - bg_standby_start);
    bg_dsc.data = bg_standby_start;

    bg_obj_ = lv_image_create(root_);
    lv_obj_set_pos(bg_obj_, 0, 0);
    // 有用户自定义背景就用它，没有就用固件里带的那张
    LoadUserBackground();
    ApplyBackgroundSrc();

    // 上方：大号时间 -> 日期（日期在时间下面）
    time_label_ = MakeLabel(root_, &font_time_72, kColorTime, LV_ALIGN_TOP_MID, 0, 30,
                            &outline_big);
    lv_label_set_text(time_label_, "--:--");

    date_label_ = MakeLabel(root_, &font_simhei_20, kColorDate, LV_ALIGN_TOP_MID, 0, 107,
                            &outline_small);
    lv_label_set_text(date_label_, "--");

    // 正在播放：一行小字“歌名 · 歌手”，没放歌时隐藏。
    // 不做播放页、不做歌词，就在这一行交代清楚在放什么。
    song_label_ = MakeLabel(root_, &font_noto_sans_basic_16_4, kColorCity, LV_ALIGN_TOP_MID, 0, 136,
                            &outline_small);
    lv_obj_set_width(song_label_, 216);
    lv_obj_set_style_text_align(song_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(song_label_, LV_LABEL_LONG_DOT);
    lv_obj_add_flag(song_label_, LV_OBJ_FLAG_HIDDEN);

    // 中部：城市 / 天气现象 / 温度区间，三行竖排，全部左对齐
    weather_label_ = MakeLabel(root_, &font_simhei_20, kColorCity, LV_ALIGN_TOP_LEFT, kLeftX, 160,
                               &outline_small);
    text_label_ = MakeLabel(root_, &font_simhei_20, kColorWeather, LV_ALIGN_TOP_LEFT, kLeftX, 184,
                            &outline_small);
    range_label_ = MakeLabel(root_, &font_simhei_20, kColorTemp, LV_ALIGN_TOP_LEFT, kLeftX, 208,
                             &outline_small);
    lv_label_set_text(range_label_, "--~--度");

    // 分隔线
    divider_ = lv_obj_create(root_);
    lv_obj_remove_style_all(divider_);
    lv_obj_set_size(divider_, 180, 1);
    lv_obj_set_style_bg_color(divider_, lv_color_hex(0x303030), 0);
    lv_obj_set_style_bg_opa(divider_, LV_OPA_50, 0);
    lv_obj_align(divider_, LV_ALIGN_TOP_LEFT, kLeftX, 240);

    // 下方：湿度 / 风力 / 空气质量，三行统一左对齐（左边一条竖线，跟城市行齐平）
    humidity_label_ = MakeLabel(root_, &font_simhei_16, kColorHumidity, LV_ALIGN_TOP_LEFT, kLeftX,
                                246, &outline_small);
    wind_label_ = MakeLabel(root_, &font_simhei_16, kColorWind, LV_ALIGN_TOP_LEFT, kLeftX, 267,
                            &outline_small);
    air_label_ = MakeLabel(root_, &font_simhei_16, kColorAir, LV_ALIGN_TOP_LEFT, kLeftX, 288,
                           &outline_small);

    timer_ = lv_timer_create(&StandbyPage::TimerCallback, 1000, this);
    ESP_LOGI(TAG, "standby ui created (bg %u bytes)", (unsigned)bg_dsc.data_size);
}

void StandbyPage::Show() {
    auto display = Board::GetInstance().GetDisplay();
    if (display == nullptr) {
        return;
    }
    DisplayLockGuard lock(display);
    CreateUiLocked();
    if (root_ == nullptr) {
        return;
    }
    if (!visible_) {
        lv_obj_clear_flag(root_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(root_);
        visible_ = true;
        TimerCallback(timer_);
    }
}

void StandbyPage::Hide() {
    if (!visible_ || root_ == nullptr) {
        visible_ = false;
        return;
    }
    auto display = Board::GetInstance().GetDisplay();
    if (display == nullptr) {
        return;
    }
    DisplayLockGuard lock(display);
    lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
    visible_ = false;
}

void StandbyPage::OnTimeSynced() {
    if (!time_synced_) {
        time_synced_ = true;
        ESP_LOGI(TAG, "sntp synced, clock is now trusted");
    }
}

void StandbyPage::TimerCallback(lv_timer_t* timer) {
    if (timer == nullptr) {
        return;
    }
    auto* self = static_cast<StandbyPage*>(lv_timer_get_user_data(timer));
    if (self == nullptr) {
        return;
    }

    time_t now = time(nullptr);
    struct tm timeinfo;
    localtime_r(&now, &timeinfo);
    // 必须"本次开机后 SNTP 同步成功过"才算有效时间。
    // 只看年份是不够的：主控复位（非断电）时 RTC 会留着上次的旧时间，
    // 屏幕上就会显示一个像是真的、其实过期的时间（用户反馈的"开机时间错"）。
    bool time_ok = self->time_synced_ && (timeinfo.tm_year + 1900) >= 2024;

    if (self->time_label_ != nullptr) {
        char buf[32];
        if (!time_ok) {
            lv_label_set_text(self->time_label_, "--:--");
        } else {
            snprintf(buf, sizeof(buf), "%02d:%02d", timeinfo.tm_hour, timeinfo.tm_min);
            lv_label_set_text(self->time_label_, buf);
        }
    }

    if (self->date_label_ != nullptr) {
        char buf[64];
        if (!time_ok) {
            lv_label_set_text(self->date_label_, "--");
        } else {
            snprintf(buf, sizeof(buf), "%d月%d日 %s", timeinfo.tm_mon + 1, timeinfo.tm_mday,
                     WeekName(timeinfo.tm_wday));
            lv_label_set_text(self->date_label_, buf);
        }
    }

    self->ApplyWeatherLocked();

    // 放歌时显示“歌名 · 歌手”，停歌自动隐藏
    if (self->song_dirty_) {
        self->song_dirty_ = false;
        std::string text;
        {
            std::lock_guard<std::mutex> lock(self->song_mutex_);
            text = self->song_text_;
        }
        if (self->song_label_ != nullptr) {
            if (text.empty()) {
                lv_obj_add_flag(self->song_label_, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_label_set_text(self->song_label_, text.c_str());
                lv_obj_clear_flag(self->song_label_, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }

    // 网页传了新背景：在 LVGL 线程里换，避免跨线程操作控件
    if (self->bg_pending_) {
        self->bg_pending_ = false;
        self->ApplyBackgroundSrc();
    }
}

void StandbyPage::SetNowPlaying(const std::string& title, const std::string& artist) {
    std::string text;
    if (!title.empty()) {
        text = title;
        if (!artist.empty()) {
            text += " · ";
            text += artist;
        }
    }
    {
        std::lock_guard<std::mutex> lock(song_mutex_);
        if (song_text_ == text) {
            return;
        }
        song_text_ = text;
    }
    song_dirty_ = true;
}

void StandbyPage::ApplyWeatherLocked() {
    std::string city, text, temp, range, humidity, wind, air;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!weather_dirty_) {
            return;
        }
        city = pending_city_;
        text = pending_text_;
        temp = pending_temp_;
        range = pending_range_;
        humidity = pending_humidity_;
        wind = pending_wind_;
        air = pending_air_;
        weather_dirty_ = false;
    }

    if (temp_label_ != nullptr && !temp.empty()) {
        std::string shown = temp + "°";
        lv_label_set_text(temp_label_, shown.c_str());
    }
    if (weather_label_ != nullptr && !city.empty()) {
        lv_label_set_text(weather_label_, city.c_str());
    }
    if (text_label_ != nullptr && !text.empty()) {
        lv_label_set_text(text_label_, text.c_str());
    }
    if (range_label_ != nullptr && !range.empty()) {
        lv_label_set_text(range_label_, range.c_str());
    }
    if (humidity_label_ != nullptr && !humidity.empty()) {
        std::string line = "湿度 " + humidity;
        lv_label_set_text(humidity_label_, line.c_str());
    }
    if (wind_label_ != nullptr && !wind.empty()) {
        lv_label_set_text(wind_label_, wind.c_str());
    }
    if (air_label_ != nullptr && !air.empty()) {
        std::string line = "空气 " + air;
        lv_label_set_text(air_label_, line.c_str());
    }
}

void StandbyPage::StartWeatherTask() {
    if (weather_task_started_) {
        return;
    }
    weather_task_started_ = true;
    xTaskCreate(&StandbyPage::WeatherTaskEntry, "standby_weather", 6144, this, 3, nullptr);
}

void StandbyPage::WeatherTaskEntry(void* arg) {
    auto* self = static_cast<StandbyPage*>(arg);
    if (self != nullptr) {
        self->WeatherLoop();
    }
    vTaskDelete(nullptr);
}

void StandbyPage::WeatherLoop() {
    // 等网络和 DNS 稳定
    vTaskDelay(pdMS_TO_TICKS(8000));
    while (true) {
        EnsureCityLoaded();
        std::string code;
        {
            std::lock_guard<std::mutex> lock(city_mutex_);
            code = city_code_;
        }
        std::string city, text, temp, range, humidity, wind, air;
        bool ok = FetchWeather(code, city, text, temp, range, humidity, wind, air);
        if (ok) {
            // 屏幕上的城市名优先用用户选的（网页上保存的名字），接口名字只在没选时补上
            std::string shown_city;
            {
                std::lock_guard<std::mutex> lock(city_mutex_);
                shown_city = city_name_;
                if (shown_city.empty()) {
                    shown_city = city;
                    city_name_ = city;
                }
            }
            {
                std::lock_guard<std::mutex> lock(mutex_);
                pending_city_ = shown_city;
                pending_text_ = text;
                pending_temp_ = temp;
                pending_range_ = range;
                pending_humidity_ = humidity;
                pending_wind_ = wind;
                pending_air_ = air;
                weather_dirty_ = true;
            }
            ESP_LOGI(TAG, "weather: %s %s %s %s %s %s %s", city.c_str(), text.c_str(),
                     range.c_str(), temp.c_str(), humidity.c_str(), wind.c_str(), air.c_str());
        } else {
            ESP_LOGW(TAG, "weather fetch failed");
        }

        // 分段等待：网页上一改城市就立刻跳出重拉，不用等满 20 分钟
        int seconds = (ok ? kRefreshMinutes : kRetryMinutes) * 60;
        for (int i = 0; i < seconds; ++i) {
            if (force_refresh_) {
                break;
            }
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
        force_refresh_ = false;
    }
}

namespace {

// bg 分区：放用户自定义的背景图（240x320 RGB565，153600 字节 + 4 字节标记）
const esp_partition_t* FindBgPartition() {
    return esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "bg");
}

}  // namespace

void StandbyPage::LoadUserBackground() {
    auto* part = FindBgPartition();
    if (part == nullptr) {
        // 老分区表（assets 占满 8M）里没有 bg 分区，直接用固件自带的那张
        ESP_LOGW(TAG, "no bg partition, built-in background only");
        return;
    }
    uint32_t magic = 0;
    if (esp_partition_read(part, 0, &magic, sizeof(magic)) != ESP_OK || magic != kBgMagic) {
        return;  // 从没传过背景，保持内置那张
    }
    if (user_bg_ == nullptr) {
        user_bg_ = static_cast<uint8_t*>(heap_caps_malloc(kBgBytes, MALLOC_CAP_SPIRAM));
        if (user_bg_ == nullptr) {
            user_bg_ = static_cast<uint8_t*>(heap_caps_malloc(kBgBytes, MALLOC_CAP_8BIT));
        }
        if (user_bg_ == nullptr) {
            ESP_LOGE(TAG, "no memory for user background");
            return;
        }
    }
    if (esp_partition_read(part, sizeof(magic), user_bg_, kBgBytes) != ESP_OK) {
        ESP_LOGE(TAG, "read user background failed");
        return;
    }
    user_bg_valid_ = true;
    ESP_LOGI(TAG, "user background loaded from flash");
}

void StandbyPage::ApplyBackgroundSrc() {
    if (bg_obj_ == nullptr) {
        return;
    }
    if (!user_bg_valid_ || user_bg_ == nullptr) {
        lv_image_set_src(bg_obj_, &bg_dsc);
        return;
    }
    memset(&user_bg_dsc, 0, sizeof(user_bg_dsc));
    user_bg_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    user_bg_dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    user_bg_dsc.header.w = kScreenW;
    user_bg_dsc.header.h = kScreenH;
    user_bg_dsc.header.stride = kScreenW * 2;
    user_bg_dsc.data_size = kBgBytes;
    user_bg_dsc.data = user_bg_;
    lv_image_set_src(bg_obj_, &user_bg_dsc);
}

bool StandbyPage::SetUserBackground(const uint8_t* rgb565, size_t len) {
    if (rgb565 == nullptr || len != kBgBytes) {
        return false;
    }
    auto* part = FindBgPartition();
    if (part == nullptr) {
        ESP_LOGE(TAG, "no bg partition in current firmware layout");
        return false;
    }
    if (user_bg_ == nullptr) {
        user_bg_ = static_cast<uint8_t*>(heap_caps_malloc(kBgBytes, MALLOC_CAP_SPIRAM));
        if (user_bg_ == nullptr) {
            user_bg_ = static_cast<uint8_t*>(heap_caps_malloc(kBgBytes, MALLOC_CAP_8BIT));
        }
        if (user_bg_ == nullptr) {
            ESP_LOGE(TAG, "no memory for user background");
            return false;
        }
    }
    memcpy(user_bg_, rgb565, kBgBytes);

    uint32_t magic = kBgMagic;
    esp_err_t err = esp_partition_erase_range(part, 0, kBgEraseBytes);
    if (err == ESP_OK) {
        err = esp_partition_write(part, 0, &magic, sizeof(magic));
    }
    if (err == ESP_OK) {
        err = esp_partition_write(part, sizeof(magic), user_bg_, kBgBytes);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "write background to flash failed: %s", esp_err_to_name(err));
    }
    // 内存里的已经换好了，即使落盘失败这次也能看到效果
    user_bg_valid_ = true;
    bg_pending_ = true;
    ESP_LOGI(TAG, "user background applied (%s)", err == ESP_OK ? "saved" : "ram only");
    return true;
}

void StandbyPage::ResetUserBackground() {
    if (auto* part = FindBgPartition()) {
        // 只擦掉标记所在的第一块扇区，让"有效"标记失效即可
        esp_partition_erase_range(part, 0, 4096);
    }
    user_bg_valid_ = false;
    bg_pending_ = true;
    ESP_LOGI(TAG, "user background reset to built-in");
}

void StandbyPage::EnsureCityLoaded() {
    std::lock_guard<std::mutex> lock(city_mutex_);
    if (city_loaded_) {
        return;
    }
    Settings settings("weather");
    std::string code = settings.GetString("city_code", kDefaultCityCode);
    std::string name = settings.GetString("city_name", "资中县");
    if (!code.empty()) {
        city_code_ = code;
    }
    if (!name.empty()) {
        city_name_ = name;
    }
    city_loaded_ = true;
}

void StandbyPage::SetCity(const std::string& code, const std::string& name) {
    if (code.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(city_mutex_);
        city_code_ = code;
        if (!name.empty()) {
            city_name_ = name;
        }
        city_loaded_ = true;
    }
    Settings settings("weather", true);
    settings.SetString("city_code", code);
    if (!name.empty()) {
        settings.SetString("city_name", name);
    }
    force_refresh_ = true;
    ESP_LOGI(TAG, "city -> %s (%s)", code.c_str(), name.c_str());
}

std::string StandbyPage::CityCode() const {
    const_cast<StandbyPage*>(this)->EnsureCityLoaded();
    std::lock_guard<std::mutex> lock(city_mutex_);
    return city_code_;
}

std::string StandbyPage::CityName() const {
    const_cast<StandbyPage*>(this)->EnsureCityLoaded();
    std::lock_guard<std::mutex> lock(city_mutex_);
    return city_name_;
}

const lv_image_dsc_t* StandbyPage::BackgroundSrc() const {
    return user_bg_valid_ ? &user_bg_dsc : &bg_dsc;
}

bool StandbyPage::HttpGet(const std::string& url, std::string& body) {    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        return false;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        return false;
    }
    http->SetTimeout(10000);
    http->SetHeader("User-Agent", kWeatherUa);
    http->SetHeader("Referer", kWeatherReferer);

    // 任何返回路径都必须 Close()，否则跑久了会漏 socket，设备会断网
    if (auto opened = http->Open("GET", url); !opened) {
        http->Close();
        return false;
    }
    auto status = http->GetStatusCode();
    if (!status || *status != 200) {
        http->Close();
        return false;
    }
    body = http->ReadAll();
    http->Close();
    return !body.empty();
}

// 先问官方，官方不通再退到镜像，两个都失败才认为这次没取到
bool StandbyPage::FetchWeather(const std::string& code, std::string& city, std::string& text,
                               std::string& temp, std::string& range, std::string& humidity,
                               std::string& wind, std::string& air) {
    if (FetchOfficial(code, city, text, temp, range, humidity, wind, air)) {
        return true;
    }
    ESP_LOGW(TAG, "official source failed, trying mirror");
    return FetchLegacy(code, city, text, temp, range, humidity, wind, air);
}

bool StandbyPage::FetchOfficial(const std::string& code, std::string& city, std::string& text,
                                std::string& temp, std::string& range, std::string& humidity,
                                std::string& wind, std::string& air) {
    std::string raw, json;

    // 今天：最高/最低温、天气现象（"阴转多云"）、风向
    if (!HttpGet(std::string(kD1Host) + "/dingzhi/" + code + ".html", raw) ||
        !ExtractJsonObject(raw, json)) {
        return false;
    }
    cJSON* root = cJSON_Parse(json.c_str());
    if (root == nullptr) {
        return false;
    }
    cJSON* info = cJSON_GetObjectItem(root, "weatherinfo");
    if (!cJSON_IsObject(info)) {
        cJSON_Delete(root);
        return false;
    }
    std::string hi = PickNumber(JsonString(info, "temp"));   // 形如 "11℃"
    std::string lo = PickNumber(JsonString(info, "tempn"));  // 形如 "8℃"
    if (const char* weather = JsonString(info, "weather")) {
        text = weather;
    }
    if (const char* name = JsonString(info, "cityname")) {
        city = name;
    }
    if (const char* wd = JsonString(info, "wd")) {
        wind = wd;
    }
    if (!lo.empty() && !hi.empty()) {
        range = lo + "~" + hi + "度";
    }
    cJSON_Delete(root);

    // 实时：气温 / 湿度 / 风向风级 / 空气质量
    if (HttpGet(std::string(kD1Host) + "/sk_2d/" + code + ".html", raw) &&
        ExtractJsonObject(raw, json)) {
        cJSON* sk = cJSON_Parse(json.c_str());
        if (sk != nullptr) {
            if (const char* t = JsonString(sk, "temp")) {
                temp = t;
            }
            if (const char* sd = JsonString(sk, "SD")) {
                humidity = sd;
            }
            if (const char* wd = JsonString(sk, "WD")) {
                wind = wd;
            }
            if (const char* ws = JsonString(sk, "WS")) {
                if (!wind.empty()) {
                    wind += " ";
                }
                wind += ws;
            }
            if (const char* aqi = JsonString(sk, "aqi")) {
                air = AqiLabel(std::atoi(aqi));
            }
            cJSON_Delete(sk);
        }
    }
    return !text.empty() || !range.empty() || !temp.empty();
}

bool StandbyPage::FetchLegacy(const std::string& code, std::string& city, std::string& text,
                              std::string& temp, std::string& range, std::string& humidity,
                              std::string& wind, std::string& air) {
    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        return false;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        return false;
    }
    http->SetTimeout(10000);

    // 城市代码可以在网页上改，所以 URL 现拼
    std::string url = std::string(kWeatherHost) + code;

    // 注意：任何返回路径都必须 Close()，否则会漏 socket，跑久了设备会断网
    if (auto opened = http->Open("GET", url); !opened) {
        http->Close();
        return false;
    }
    auto status = http->GetStatusCode();
    if (!status || *status != 200) {
        http->Close();
        return false;
    }

    std::string body = http->ReadAll();
    http->Close();
    if (body.empty()) {
        return false;
    }

    cJSON* root = cJSON_Parse(body.c_str());
    if (root == nullptr) {
        return false;
    }

    bool ok = false;
    cJSON* data = cJSON_GetObjectItem(root, "data");
    cJSON* city_info = cJSON_GetObjectItem(root, "cityInfo");
    if (cJSON_IsObject(data)) {
        if (const char* wendu = JsonString(data, "wendu")) {
            temp = wendu;
        }
        if (const char* shidu = JsonString(data, "shidu")) {
            humidity = shidu;
        }
        if (const char* quality = JsonString(data, "quality")) {
            air = quality;
        }
        cJSON* forecast = cJSON_GetObjectItem(data, "forecast");
        if (cJSON_IsArray(forecast)) {
            cJSON* today = cJSON_GetArrayItem(forecast, 0);
            if (cJSON_IsObject(today)) {
                const char* type = JsonString(today, "type");
                text = type ? type : "";
                std::string hi = PickNumber(JsonString(today, "high"));
                std::string lo = PickNumber(JsonString(today, "low"));
                if (!hi.empty() && !lo.empty()) {
                    range = lo + "~" + hi + "度";
                }
                const char* fx = JsonString(today, "fx");
                const char* fl = JsonString(today, "fl");
                wind = fx ? fx : "";
                if (fl != nullptr && fl[0] != '\0') {
                    if (!wind.empty()) {
                        wind += " ";
                    }
                    wind += fl;
                }
            }
        }
        ok = !temp.empty();
    }
    if (cJSON_IsObject(city_info)) {
        if (const char* name = JsonString(city_info, "city")) {
            city = name;
        }
    }

    cJSON_Delete(root);
    return ok;
}
