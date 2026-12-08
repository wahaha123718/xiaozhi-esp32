#ifndef STANDBY_PAGE_H
#define STANDBY_PAGE_H

#include <lvgl.h>

#include <mutex>
#include <string>

/**
 * 待机页：大号时间 + 日期星期 + 天气。
 * 覆盖在 lv_layer_top() 上，不影响原有聊天界面。
 */
class StandbyPage {
public:
    static StandbyPage& GetInstance();

    void Show();
    void Hide();
    bool IsVisible() const { return visible_; }

    // 启动后台天气拉取任务（幂等，只有第一次生效）
    void StartWeatherTask();

private:
    StandbyPage() = default;
    ~StandbyPage() = default;

    void CreateUiLocked();
    void ApplyWeatherLocked();
    static void TimerCallback(lv_timer_t* timer);
    static void WeatherTaskEntry(void* arg);
    void WeatherLoop();
    bool FetchWeather(std::string& city, std::string& text, std::string& temp);

    lv_obj_t* root_ = nullptr;
    lv_obj_t* time_label_ = nullptr;
    lv_obj_t* date_label_ = nullptr;
    lv_obj_t* weather_label_ = nullptr;
    lv_obj_t* temp_label_ = nullptr;
    lv_timer_t* timer_ = nullptr;

    bool visible_ = false;
    bool weather_task_started_ = false;

    mutable std::mutex mutex_;
    std::string pending_city_;
    std::string pending_text_;
    std::string pending_temp_;
    bool weather_dirty_ = false;
};

#endif  // STANDBY_PAGE_H
