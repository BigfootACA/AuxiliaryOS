/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _WIRELESS_CORE_H
#define _WIRELESS_CORE_H
#include<kernel/net/cfg80211.h>

struct cfg80211_scan_tracker{
	unsigned refs;
	uint64_t instance,started,completed;
};

extern int cfg80211_bus_register(struct wiphy*wiphy);
extern void cfg80211_bus_unregister(struct wiphy*wiphy);
extern void cfg80211_event(struct wireless_dev*wdev,const char*type,int status,const void*frame,size_t len,bool private);
extern int cfg80211_start_scan(struct wiphy*wiphy,const struct cfg80211_scan_request*req);
extern int cfg80211_authenticate(struct wireless_dev*wdev,struct cfg80211_auth_request*req);
extern int cfg80211_associate(struct wireless_dev*wdev,struct cfg80211_assoc_request*req);
extern void cfg80211_write_bss(ipcbus_writer*w,const struct cfg80211_bss*bss);
extern int cfg80211_rsn_connect(struct wireless_dev*d,ipcbus_view req);
extern void cfg80211_rsn_init(struct wireless_dev*d);
extern void cfg80211_rsn_stop(struct wireless_dev*d);
extern void cfg80211_rsn_free(struct wireless_dev*d);
extern void cfg80211_rsn_scan_done(struct wireless_dev*d,bool aborted);
extern bool cfg80211_rsn_auth(struct wireless_dev*d,const uint8_t*frame,size_t len,uint16_t status);
extern void cfg80211_rsn_assoc(struct wireless_dev*d,uint16_t status);
extern void cfg80211_rsn_rx(struct wireless_dev*d,const uint8_t*frame,size_t len);
extern void cfg80211_rsn_lost(struct wireless_dev*d,int error);
extern void cfg80211_rsn_timeout(struct wireless_dev*d);
extern void cfg80211_rsn_status(struct wireless_dev*d,ipcbus_writer*w);
extern bool cfg80211_rsn_managed(struct wireless_dev*d);
#endif
