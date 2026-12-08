#ifndef MUSIC_API_H
#define MUSIC_API_H

#include <esp_http_server.h>

/**
 * 手机遥控页的音乐接口。
 * 取歌地址做成模板存进 NVS，网易云哪天关了，在手机上改一行地址就行，不用重刷固件。
 */
void RegisterMusicHandlers(httpd_handle_t server);

#endif  // MUSIC_API_H
