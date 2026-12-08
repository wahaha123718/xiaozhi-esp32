#ifndef STANDBY_PAGE_H
#define STANDBY_PAGE_H

#include <lvgl.h>

#include <mutex>
#include <string>

/**
 * 待机页：大号时间 + 日期星期 + 天气详情，覆盖在 lv_layer_top() 上。
 * 中文字形来自固件内置的 simhei 子集字体（font_simhei_16 / font_simhei_20）。
 */
class StandbyPage {
public:
    static StandbyPage& GetInstance();

    void Show();
    void Hide();
    bool IsVisible() const { return visible_; }

    // 启动后台天气拉取任务（幂等，只有第一次生效）
    void StartWeatherTask();

    // SNTP 同步成功回调（由 application.cc 的 sync_cb 调用）。
    // 在第一次同步成功之前，屏幕上只显示占位符，避免露出复位残留的旧时间。
    void OnTimeSynced();

private:
    StandbyPage() = default;
    ~StandbyPage() = default;

    void CreateUiLocked();
    void ApplyWeatherLocked();
    static void TimerCallback(lv_timer_t* timer);
    static void WeatherTaskEntry(void* arg);
    void WeatherLoop();
    bool FetchWeather(std::string& city, std::string& text, std::string& temp,
                      std::string& range, std::string& humidity, std::string& wind,
                      std::string& air);

    lv_obj_t* root_ = nullptr;
    lv_obj_t* time_label_ = nullptr;
    lv_obj_t* date_label_ = nullptr;
    lv_obj_t* weather_label_ = nullptr;
    lv_obj_t* text_label_ = nullptr;
    lv_obj_t* range_label_ = nullptr;
    lv_obj_t* temp_label_ = nullptr;
    lv_obj_t* city_label_ = nullptr;
    lv_obj_t* humidity_label_ = nullptr;
    lv_obj_t* wind_label_ = nullptr;
    lv_obj_t* air_label_ = nullptr;
    lv_obj_t* divider_ = nullptr;
    lv_timer_t* timer_ = nullptr;

    bool visible_ = false;
    bool weather_task_started_ = false;
    // 本次开机后是否已成功对过一次时（volatile：跨任务写、LVGL 定时器读）
    volatile bool time_synced_ = false;

    mutable std::mutex mutex_;
    std::string pending_city_;
    std::string pending_text_;
    std::string pending_temp_;
    std::string pending_range_;
    std::string pending_humidity_;
    std::string pending_wind_;
    std::string pending_air_;
    bool weather_dirty_ = false;
};

#endif  // STANDBY_PAGE_H
