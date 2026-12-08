#include "standby_page.h"

#include "board.h"
#include "display.h"
#include "http.h"

#include <cJSON.h>
#include <esp_log.h>
#include <esp_sntp.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <time.h>

#include <cstdio>
#include <cstring>

LV_FONT_DECLARE(BUILTIN_TEXT_FONT);

#define TAG "StandbyPage"

namespace {

// 中国天气网镜像（免密钥）。101271204 = 四川内江资中县，改这里即可换城市。
constexpr const char* kWeatherUrl = "http://t.weather.itboy.net/api/weather/city/101271204";
constexpr int kRefreshMinutes = 20;

const char* WeekName(int wday) {
    static const char* kNames[] = {"周日", "周一", "周二", "周三", "周四", "周五", "周六"};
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

}  // namespace

StandbyPage& StandbyPage::GetInstance() {
    static StandbyPage instance;
    return instance;
}

void StandbyPage::CreateUiLocked() {
    if (root_ != nullptr) {
        return;
    }

    root_ = lv_obj_create(lv_layer_top());
    lv_obj_remove_style_all(root_);
    lv_obj_set_size(root_, LV_PCT(100), LV_PCT(100));
    lv_obj_set_pos(root_, 0, 0);
    lv_obj_set_style_bg_color(root_, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_clear_flag(root_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);

    time_label_ = lv_label_create(root_);
    lv_obj_set_style_text_font(time_label_, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(time_label_, lv_color_hex(0x1F2328), 0);
    lv_label_set_text(time_label_, "--:--");
    lv_obj_align(time_label_, LV_ALIGN_TOP_MID, 0, 46);

    date_label_ = lv_label_create(root_);
    lv_obj_set_style_text_font(date_label_, &BUILTIN_TEXT_FONT, 0);
    lv_obj_set_style_text_color(date_label_, lv_color_hex(0x6B7280), 0);
    lv_label_set_text(date_label_, "");
    lv_obj_align(date_label_, LV_ALIGN_TOP_MID, 0, 116);

    temp_label_ = lv_label_create(root_);
    lv_obj_set_style_text_font(temp_label_, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(temp_label_, lv_color_hex(0x0B6BCB), 0);
    lv_label_set_text(temp_label_, "--°");
    lv_obj_align(temp_label_, LV_ALIGN_TOP_MID, 0, 152);

    weather_label_ = lv_label_create(root_);
    lv_obj_set_style_text_font(weather_label_, &BUILTIN_TEXT_FONT, 0);
    lv_obj_set_style_text_color(weather_label_, lv_color_hex(0x4B5563), 0);
    lv_label_set_text(weather_label_, "天气 --");
    lv_obj_align(weather_label_, LV_ALIGN_TOP_MID, 0, 196);

    timer_ = lv_timer_create(&StandbyPage::TimerCallback, 1000, this);
    ESP_LOGI(TAG, "standby ui created");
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

void StandbyPage::TimerCallback(lv_timer_t* timer) {
    if (timer == nullptr) {
        return;
    }
    auto* self = static_cast<StandbyPage*>(timer->user_data);
    if (self == nullptr) {
        return;
    }

    time_t now = time(nullptr);
    struct tm timeinfo;
    localtime_r(&now, &timeinfo);

    if (self->time_label_ != nullptr) {
        char buf[32];
        if (timeinfo.tm_year + 1900 < 2024) {
            lv_label_set_text(self->time_label_, "--:--");
        } else {
            snprintf(buf, sizeof(buf), "%02d:%02d", timeinfo.tm_hour, timeinfo.tm_min);
            lv_label_set_text(self->time_label_, buf);
        }
    }

    if (self->date_label_ != nullptr) {
        char buf[64];
        if (timeinfo.tm_year + 1900 < 2024) {
            lv_label_set_text(self->date_label_, "");
        } else {
            snprintf(buf, sizeof(buf), "%d月%d日 %s", timeinfo.tm_mon + 1, timeinfo.tm_mday,
                     WeekName(timeinfo.tm_wday));
            lv_label_set_text(self->date_label_, buf);
        }
    }

    self->ApplyWeatherLocked();
}

void StandbyPage::ApplyWeatherLocked() {
    std::string city;
    std::string text;
    std::string temp;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!weather_dirty_) {
            return;
        }
        city = pending_city_;
        text = pending_text_;
        temp = pending_temp_;
        weather_dirty_ = false;
    }

    if (temp_label_ != nullptr && !temp.empty()) {
        std::string shown = temp + "°";
        lv_label_set_text(temp_label_, shown.c_str());
    }
    if (weather_label_ != nullptr) {
        std::string line;
        if (!city.empty()) {
            line += city;
        }
        if (!text.empty()) {
            if (!line.empty()) {
                line += "  ";
            }
            line += text;
        }
        if (!line.empty()) {
            lv_label_set_text(weather_label_, line.c_str());
        }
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
    // 等网络和 TLS 栈稳定
    vTaskDelay(pdMS_TO_TICKS(8000));
    while (true) {
        std::string city;
        std::string text;
        std::string temp;
        if (FetchWeather(city, text, temp)) {
            std::lock_guard<std::mutex> lock(mutex_);
            pending_city_ = city;
            pending_text_ = text;
            pending_temp_ = temp;
            weather_dirty_ = true;
            ESP_LOGI(TAG, "weather: %s %s %s", city.c_str(), text.c_str(), temp.c_str());
        } else {
            ESP_LOGW(TAG, "weather fetch failed");
        }
        vTaskDelay(pdMS_TO_TICKS(kRefreshMinutes * 60 * 1000));
    }
}

bool StandbyPage::FetchWeather(std::string& city, std::string& text, std::string& temp) {
    auto network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        return false;
    }
    auto http = network->CreateHttp(0);
    if (http == nullptr) {
        return false;
    }

    if (auto opened = http->Open("GET", kWeatherUrl); !opened) {
        return false;
    }
    auto status = http->GetStatusCode();
    if (!status || *status != 200) {
        return false;
    }

    std::string body = http->ReadAll();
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
        cJSON* wendu = cJSON_GetObjectItem(data, "wendu");
        if (cJSON_IsString(wendu)) {
            temp = wendu->valuestring;
        }
        cJSON* forecast = cJSON_GetObjectItem(data, "forecast");
        if (cJSON_IsArray(forecast)) {
            cJSON* today = cJSON_GetArrayItem(forecast, 0);
            if (cJSON_IsObject(today)) {
                cJSON* type = cJSON_GetObjectItem(today, "type");
                cJSON* high = cJSON_GetObjectItem(today, "high");
                cJSON* low = cJSON_GetObjectItem(today, "low");
                if (cJSON_IsString(type)) {
                    text = type->valuestring;
                }
                std::string hi = PickNumber(cJSON_IsString(high) ? high->valuestring : nullptr);
                std::string lo = PickNumber(cJSON_IsString(low) ? low->valuestring : nullptr);
                if (!hi.empty() && !lo.empty()) {
                    text += " " + lo + "~" + hi + "度";
                }
            }
        }
        ok = !temp.empty();
    }
    if (cJSON_IsObject(city_info)) {
        cJSON* name = cJSON_GetObjectItem(city_info, "city");
        if (cJSON_IsString(name)) {
            city = name->valuestring;
        }
    }

    cJSON_Delete(root);
    return ok;
}
