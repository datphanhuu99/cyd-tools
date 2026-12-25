/* net: bật Wi-Fi vừa đủ để lấy giờ NTP (hoặc quét mạng) rồi tắt, trả lại RAM. */
#pragma once
#include <stdbool.h>
#include <stddef.h>

typedef enum { NET_NOCFG, NET_SCAN, NET_CONNECT, NET_NTP, NET_OK, NET_ERR_WIFI, NET_ERR_NTP } net_state_t;

void net_init(const char *tz, const char *ntp);
void net_set_wifi(const char *ssid, const char *pass); /* đổi mạng + lấy giờ ngay; ssid rỗng = tắt */
void net_scan(void);
bool net_scan_result(char *out, size_t size); /* true một lần khi có kết quả: "ssid1\nssid2" */
net_state_t net_state(void);
bool net_time_valid(void); /* đã lấy được giờ ít nhất một lần từ lúc bật */
