#ifndef REMOTE_CONTROL_H
#define REMOTE_CONTROL_H

/**
 * 局域网网页遥控：设备在 80 端口起一个 HTTP 服务，
 * 手机连同一个 Wi-Fi、浏览器打开设备 IP 就能改城市天气和屏幕亮度。
 */
class RemoteControl {
public:
    // 幂等，联网后调用一次即可
    static void Start();
};

#endif  // REMOTE_CONTROL_H
