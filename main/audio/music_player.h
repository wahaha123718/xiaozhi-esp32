#ifndef MUSIC_PLAYER_H
#define MUSIC_PLAYER_H

#include <atomic>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

/**
 * 在线音乐播放器：从 http 直链拉 mp3 流，软件解码成 PCM，直接喂给喇叭。
 *
 * 设计要点（很重要，别改坏）：
 *  - 只有一个播放任务，歌放完 / 停止 / 出错都自己退出，不留常驻循环。
 *  - 放歌时把喇叭采样率切到 44.1k，退出前一定切回助手用的 16k，
 *    否则之后说话的语速音调全会变。
 *  - 网络连接、解码器、PCM 缓冲都在任务退出时统一释放（一进一出配平）。
 *  - 音量走软件增益，不动 AudioCodec 的 output_volume_，
 *    这样调音乐音量不会把助手说话的声音一起改掉。
 */
class MusicPlayer {
public:
    struct LyricLine {
        int ms;
        std::string text;
    };

    static MusicPlayer& GetInstance();

    // 播一个 mp3 直链。title/artist 只用于屏幕显示。
    bool PlayUrl(const std::string& url, const std::string& title, const std::string& artist,
                 int duration_ms_hint = 0);
    void Stop();
    void TogglePause();
    void SetPaused(bool paused);

    bool active() const { return active_.load(); }
    bool paused() const { return paused_.load(); }
    int position_ms() const { return position_ms_.load(); }
    int duration_ms() const { return duration_ms_.load(); }
    std::string title() const;
    std::string artist() const;

    int volume() const { return volume_.load(); }
    void SetVolume(int v);  // 0-100

    // 自检：把喇叭切到 rate，写“1 秒”的 PCM，返回 JSON（实际耗时 / 期望 1000ms）。
    // 用来确认 I2S 真实帧率对不对：took_ms 若是 500 左右，说明硬件跑的是两倍速。
    std::string ProbeOutput(int rate);

    // 歌词：按 song_id 异步拉（免登录接口，LRC 格式）
    void LoadLyric(const std::string& song_id);
    // 直接给歌词接口地址（遥控页改了音乐源时用这个）
    void LoadLyricUrl(const std::string& url);
    void ClearLyric();
    bool has_lyric();
    // 相对当前进度偏移 n 行的歌词（n = -2..+2），越界返回空串
    std::string LyricAt(int n);

private:
    MusicPlayer() = default;
    ~MusicPlayer() = default;

    static void PlayTaskEntry(void* arg);
    void PlayLoop(std::string url);
    static void LyricTaskEntry(void* arg);
    void LyricLoop(std::string url);

    std::atomic<bool> active_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> stop_requested_{false};
    std::atomic<int> position_ms_{0};
    std::atomic<int> duration_ms_{0};
    std::atomic<int> volume_{70};
    std::atomic<uint32_t> session_{0};
    std::atomic<int> lyric_index_{-1};

    mutable std::mutex info_mutex_;
    std::string title_;
    std::string artist_;

    mutable std::mutex lyric_mutex_;
    std::vector<LyricLine> lyric_;
    bool lyric_dirty_ = false;

    std::mutex session_mutex_;
};

#endif  // MUSIC_PLAYER_H
