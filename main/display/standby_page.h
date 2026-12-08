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

    // 换城市（网页遥控用）：保存到 NVS 并立刻重拉天气
    void SetCity(const std::string& code, const std::string& name);
    std::string CityCode() const;
    std::string CityName() const;

private:
    StandbyPage() = default;
    ~StandbyPage() = default;

    void CreateUiLocked();
    void ApplyWeatherLocked();
    void EnsureCityLoaded();
    static void TimerCallback(lv_timer_t* timer);
    static void WeatherTaskEntry(void* arg);
    void WeatherLoop();
    bool FetchWeather(const std::string& code, std::string& city, std::string& text,
                      std::string& temp, std::string& range, std::string& humidity,
                      std::string& wind, std::string& air);
    // 主源：中国天气网官方数据（免密钥，需带 Referer）
    bool FetchOfficial(const std::string& code, std::string& city, std::string& text,
                       std::string& temp, std::string& range, std::string& humidity,
                       std::string& wind, std::string& air);
    // 备用源：第三方镜像
    bool FetchLegacy(const std::string& code, std::string& city, std::string& text,
                     std::string& temp, std::string& range, std::string& humidity,
                     std::string& wind, std::string& air);
    bool HttpGet(const std::string& url, std::string& body);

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

    // 天气城市（可在网页上改），默认资中县
    mutable std::mutex city_mutex_;
    std::string city_code_ = "101271204";
    std::string city_name_ = "资中县";
    bool city_loaded_ = false;
    volatile bool force_refresh_ = false;  // 网页改了城市，天气任务立即重拉
};

#endif  // STANDBY_PAGE_H
