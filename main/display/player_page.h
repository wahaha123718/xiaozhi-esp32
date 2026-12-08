#ifndef PLAYER_PAGE_H
#define PLAYER_PAGE_H

#include <lvgl.h>

/**
 * 播放页：放歌时覆盖在待机页上面，用同一张背景图当底，
 * 顶上一行歌名 + 歌手，中间五行歌词（当前行墨绿放大），底部短进度条 + 右侧倒计时。
 * 不放歌时自己收起，把屏幕还给待机页。
 */
class PlayerPage {
public:
    static PlayerPage& GetInstance();

    // 幂等：第一次调用时建 UI 和定时器（必须在 LVGL 线程里调）
    void EnsureCreated();

private:
    PlayerPage() = default;
    ~PlayerPage() = default;

    void CreateUi();
    void Apply();
    void Show();
    void Hide();
    static void TimerCallback(lv_timer_t* timer);

    lv_obj_t* root_ = nullptr;
    lv_obj_t* bg_obj_ = nullptr;
    lv_obj_t* title_label_ = nullptr;
    lv_obj_t* artist_label_ = nullptr;
    lv_obj_t* lyric_labels_[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
    lv_obj_t* big_title_ = nullptr;
    lv_obj_t* big_artist_ = nullptr;
    lv_obj_t* bar_ = nullptr;
    lv_obj_t* countdown_label_ = nullptr;
    lv_timer_t* timer_ = nullptr;

    bool visible_ = false;
    bool created_ = false;
    int last_pos_ = -1;
    int pos_stuck_ms_ = 0;
};

#endif  // PLAYER_PAGE_H
