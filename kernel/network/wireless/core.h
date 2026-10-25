/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _WIRELESS_CORE_H
#define _WIRELESS_CORE_H
#include<kernel/net/cfg80211.h>

extern int cfg80211_bus_register(struct wiphy*wiphy);
extern void cfg80211_bus_unregister(struct wiphy*wiphy);
extern void cfg80211_event(struct wireless_dev*wdev,const char*type,int status,const void*frame,size_t len,bool private);
extern int cfg80211_start_scan(struct wiphy*wiphy,const struct cfg80211_scan_request*req);
extern int cfg80211_authenticate(struct wireless_dev*wdev,struct cfg80211_auth_request*req);
extern int cfg80211_associate(struct wireless_dev*wdev,struct cfg80211_assoc_request*req);
extern void cfg80211_write_bss(ipcbus_writer*w,const struct cfg80211_bss*bss);
#endif
