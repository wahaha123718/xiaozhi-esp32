#include "player_page.h"

#include "application.h"
#include "board.h"
#include "display.h"
#include "music_player.h"
#include "standby_page.h"

#include <esp_log.h>

#include <cstdio>
#include <string>

#define TAG "PlayerPage"

LV_FONT_DECLARE(font_lyric_16);
LV_FONT_DECLARE(font_lyric_20);

namespace {

constexpr int kScreenW = 240;
constexpr int kScreenH = 320;

// 配色跟着待机页走：深色字压在照片上，全靠白描边咬住
constexpr uint32_t kColorTitle = 0x121212;
constexpr uint32_t kColorArtist = 0x3A3A3A;
constexpr uint32_t kColorLyric = 0x2A2A2A;
constexpr uint32_t kColorLyricCurrent = 0x0E6B4F;  // 墨绿，当前唱到的那句
constexpr uint32_t kColorCountdown = 0x222222;

// 五行歌词的纵向位置（当前行在中间，第三行）
constexpr int kLyricY[5] = {58, 106, 154, 202, 250};
constexpr int kCurrentRow = 2;

lv_obj_t* MakeLabel(lv_obj_t* parent, const lv_font_t* font, uint32_t color, int outline,
                    lv_align_t align, int x, int y, int width) {
    lv_obj_t* label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    lv_obj_set_style_text_outline_stroke_color(label, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_text_outline_stroke_width(label, outline, 0);
    lv_obj_set_style_text_outline_stroke_opa(label, LV_OPA_90, 0);
    lv_obj_set_width(label, width);
    lv_obj_set_style_text_align(label, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(label, "");
    lv_obj_align(label, align, x, y);
    return label;
}

std::string FormatCountdown(int remain_ms) {
    if (remain_ms < 0) {
        remain_ms = 0;
    }
    int total = remain_ms / 1000;
    int m = total / 60;
    int s = total % 60;
    char buf[16];
    snprintf(buf, sizeof(buf), "%d:%02d", m, s);
    return buf;
}

}  // namespace

PlayerPage& PlayerPage::GetInstance() {
    static PlayerPage instance;
    return instance;
}

void PlayerPage::EnsureCreated() {
    if (created_) {
        return;
    }
    // 这个方法会被联网回调（主任务）调用，必得上 LVGL 锁，
    // 否则和 lvgl_port 的刷屏任务抢对象，迟早花屏或崩。
    auto display = Board::GetInstance().GetDisplay();
    if (display == nullptr) {
        return;
    }
    DisplayLockGuard lock(display);
    CreateUi();
    created_ = true;
}

void PlayerPage::CreateUi() {
    if (root_ != nullptr) {
        return;
    }
    root_ = lv_obj_create(lv_layer_top());
    lv_obj_set_size(root_, kScreenW, kScreenH);
    lv_obj_set_pos(root_, 0, 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(root_, 0, 0);
    lv_obj_set_style_pad_all(root_, 0, 0);
    lv_obj_clear_flag(root_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);

    // 背景：和待机页同一张图，手机上换背景这里跟着变
    bg_obj_ = lv_image_create(root_);
    lv_obj_set_pos(bg_obj_, 0, 0);
    const lv_image_dsc_t* src = StandbyPage::GetInstance().BackgroundSrc();
    if (src != nullptr) {
        lv_image_set_src(bg_obj_, src);
    }

    // 顶部一行：歌名 + 歌手
    title_label_ = MakeLabel(root_, &font_lyric_20, kColorTitle, 3, LV_ALIGN_TOP_MID, 0, 8, 150);
    artist_label_ = MakeLabel(root_, &font_lyric_16, kColorArtist, 3, LV_ALIGN_TOP_MID, 0, 12, 150);

    // 五行歌词
    for (int i = 0; i < 5; ++i) {
        bool cur = (i == kCurrentRow);
        lyric_labels_[i] = MakeLabel(root_, cur ? &font_lyric_20 : &font_lyric_16,
                                     cur ? kColorLyricCurrent : kColorLyric, cur ? 3 : 2,
                                     LV_ALIGN_TOP_MID, 0, kLyricY[i], 228);
    }

    // 没有歌词时的大字版
    big_title_ = MakeLabel(root_, &font_lyric_20, kColorTitle, 3, LV_ALIGN_CENTER, 0, -14, 228);
    big_artist_ = MakeLabel(root_, &font_lyric_16, kColorArtist, 3, LV_ALIGN_CENTER, 0, 18, 228);
    lv_obj_add_flag(big_title_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(big_artist_, LV_OBJ_FLAG_HIDDEN);

    // 底部：短进度条在左，右侧倒计时
    bar_ = lv_bar_create(root_);
    lv_obj_set_size(bar_, 132, 5);
    lv_obj_align(bar_, LV_ALIGN_BOTTOM_LEFT, 16, -12);
    lv_bar_set_range(bar_, 0, 1000);
    lv_bar_set_value(bar_, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(bar_, lv_color_hex(0xFFFFFF), LV_PART_MAIN);
    lv_obj_set_style_bg_opa(bar_, LV_OPA_40, LV_PART_MAIN);
    lv_obj_set_style_radius(bar_, 3, LV_PART_MAIN);
    lv_obj_set_style_bg_color(bar_, lv_color_hex(kColorLyricCurrent), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(bar_, LV_OPA_COVER, LV_PART_INDICATOR);
    lv_obj_set_style_radius(bar_, 3, LV_PART_INDICATOR);

    countdown_label_ = MakeLabel(root_, &font_lyric_16, kColorCountdown, 3, LV_ALIGN_BOTTOM_RIGHT,
                                 -12, -8, 90);
    lv_obj_set_style_text_align(countdown_label_, LV_TEXT_ALIGN_RIGHT, 0);

    // 子控件的鼠标/焦点事件全关掉，别把触摸（如果以后加）抢走
    lv_obj_add_flag(root_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(root_, LV_OBJ_FLAG_CLICKABLE);

    timer_ = lv_timer_create(TimerCallback, 350, this);
    ESP_LOGI(TAG, "player page created");
}

void PlayerPage::TimerCallback(lv_timer_t* timer) {
    auto* self = static_cast<PlayerPage*>(lv_timer_get_user_data(timer));
    if (self == nullptr) {
        return;
    }
    auto& mp = MusicPlayer::GetInstance();
    bool active = mp.active();

    // 播放卡死兜底：进度 8 秒不动就认为这条播放链路挂了，主动收掉，
    // 不然屏幕会一直钉在播放页，回不到待机也回不到对话（真机上出过）。
    int pos = mp.position_ms();
    if (active && !mp.paused()) {
        if (pos == self->last_pos_) {
            self->pos_stuck_ms_ += 350;
        } else {
            self->pos_stuck_ms_ = 0;
        }
        if (self->pos_stuck_ms_ > 8000) {
            ESP_LOGW(TAG, "playback stuck at %d ms, stopping", pos);
            mp.Stop();
            self->pos_stuck_ms_ = 0;
        }
    } else {
        self->pos_stuck_ms_ = 0;
    }
    self->last_pos_ = pos;

    // 只有“在放歌 + 设备空闲”才占屏。用户一喊“小爱同学”，
    // 立刻让位给聊天气泡，否则播放页会一直压在最前面，看着像回不去。
    bool idle = Application::GetInstance().GetDeviceState() == kDeviceStateIdle;
    bool should_show = active && idle;
    if (should_show && !self->visible_) {
        self->Show();
    } else if (!should_show && self->visible_) {
        self->Hide();
    }
    if (self->visible_) {
        if (self->root_ != nullptr) {
            lv_obj_move_foreground(self->root_);
        }
        self->Apply();
    }
}

void PlayerPage::Show() {
    EnsureCreated();
    StandbyPage::GetInstance().Hide();
    lv_obj_clear_flag(root_, LV_OBJ_FLAG_HIDDEN);
    // 背景可能刚被手机换过，重新取一次
    const lv_image_dsc_t* src = StandbyPage::GetInstance().BackgroundSrc();
    if (src != nullptr && bg_obj_ != nullptr) {
        lv_image_set_src(bg_obj_, src);
    }
    visible_ = true;
    Apply();
}

void PlayerPage::Hide() {
    if (root_ != nullptr) {
        lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
    }
    visible_ = false;
    // 只有设备空闲时才把待机页放回来，聊天中不要盖住气泡
    if (Application::GetInstance().GetDeviceState() == kDeviceStateIdle) {
        StandbyPage::GetInstance().Show();
    }
}

void PlayerPage::Apply() {
    auto& mp = MusicPlayer::GetInstance();

    std::string title = mp.title();
    std::string artist = mp.artist();

    lv_label_set_text(title_label_, title.c_str());
    lv_label_set_text(artist_label_, artist.c_str());
    // 歌名和歌手同一行：歌名先摆中间偏左，歌手接在它右边
    lv_obj_align(title_label_, LV_ALIGN_TOP_MID, -30, 8);
    lv_obj_align_to(artist_label_, title_label_, LV_ALIGN_OUT_RIGHT_MID, 8, 2);

    bool has_lyric = mp.has_lyric();
    for (int i = 0; i < 5; ++i) {
        if (has_lyric) {
            lv_obj_clear_flag(lyric_labels_[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(lyric_labels_[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (has_lyric) {
        lv_obj_add_flag(big_title_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(big_artist_, LV_OBJ_FLAG_HIDDEN);
        for (int i = 0; i < 5; ++i) {
            std::string line = mp.LyricAt(i - kCurrentRow);
            lv_label_set_text(lyric_labels_[i], line.c_str());
        }
    } else {
        lv_obj_clear_flag(big_title_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_clear_flag(big_artist_, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_text(big_title_, title.c_str());
        lv_label_set_text(big_artist_, artist.c_str());
    }

    int pos = mp.position_ms();
    int dur = mp.duration_ms();
    int value = 0;
    if (dur > 0) {
        value = static_cast<int>(static_cast<int64_t>(pos) * 1000 / dur);
        if (value > 1000) {
            value = 1000;
        }
    }
    lv_bar_set_value(bar_, value, LV_ANIM_OFF);

    std::string cd = FormatCountdown(dur > 0 ? dur - pos : 0);
    lv_label_set_text(countdown_label_, cd.c_str());
}
