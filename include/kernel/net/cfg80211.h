/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_NET_CFG80211_H
#define _KERNEL_NET_CFG80211_H
#include<kernel/net/netdevice.h>
#include<kernel/ipc/ipcbus.h>
#include<kernel/task/workqueue.h>
#include<kernel/crypt/sae.h>

#define IEEE80211_MAX_SSID_LEN 32
#define CFG80211_MAX_IE_LEN 1024
#define CFG80211_MAX_CHANNELS 64
#define CFG80211_MAX_BSS 64
#define IEEE80211_CHAN_DISABLED 1U
#define IEEE80211_CHAN_NO_IR 2U
#define IEEE80211_CHAN_RADAR 4U
#define WLAN_CIPHER_SUITE_TKIP 0x000fac02U
#define WLAN_CIPHER_SUITE_CCMP 0x000fac04U
#define WLAN_CIPHER_SUITE_AES_CMAC 0x000fac06U

struct wiphy;
struct wireless_dev;
struct cfg80211_rsn;
struct device;
struct rfkill;
struct ieee80211_channel{
	uint32_t center_freq;
	uint32_t flags;
	int max_power;
};

struct cfg80211_bss{
	uint8_t bssid[6],ssid[IEEE80211_MAX_SSID_LEN];
	uint8_t ssid_len;
	uint16_t capability,beacon_interval;
	uint32_t freq;
	int32_t signal;
	uint64_t seen;
	size_t ie_len;
	uint8_t ies[CFG80211_MAX_IE_LEN];
};

struct cfg80211_scan_request{
	uint64_t cookie;
	uint8_t ssid[IEEE80211_MAX_SSID_LEN];
	size_t ssid_len,n_channels;
	uint32_t freqs[CFG80211_MAX_CHANNELS];
	bool active;
};

struct cfg80211_auth_request{
	struct cfg80211_bss*bss;
	uint16_t auth_type;
	const uint8_t*auth_data;
	size_t auth_data_len;
};

struct cfg80211_assoc_request{
	struct cfg80211_bss*bss;
	const uint8_t*ie;
	size_t ie_len;
	bool privacy,mfp;
};

struct key_params{
	uint32_t cipher;
	const uint8_t*key,*seq;
	size_t key_len,seq_len;
};

enum cfg80211_sta_state{
	CFG80211_IDLE,
	CFG80211_AUTHENTICATING,
	CFG80211_AUTHENTICATED,
	CFG80211_ASSOCIATING,
	CFG80211_ASSOCIATED,
};

/* Callbacks and notifications run in task context with wiphy->lock held. */
struct cfg80211_ops{
	int(*set_country)(struct wiphy*wiphy,const uint8_t alpha2[2]);
	int(*set_indoor)(struct wiphy*wiphy,bool indoor);
	int(*scan)(struct wiphy*wiphy,struct cfg80211_scan_request*request);
	void(*abort_scan)(struct wiphy*wiphy);
	int(*auth)(struct wiphy*wiphy,struct wireless_dev*wdev,struct cfg80211_auth_request*req);
	int(*assoc)(struct wiphy*wiphy,struct wireless_dev*wdev,struct cfg80211_assoc_request*req);
	int(*disconnect)(struct wiphy*wiphy,struct wireless_dev*wdev,uint16_t reason);
	int(*add_key)(struct wiphy*wiphy,struct wireless_dev*wdev,uint8_t index,bool pairwise,struct key_params*params);
	int(*del_key)(struct wiphy*wiphy,struct wireless_dev*wdev,uint8_t index,bool pairwise);
	int(*set_station)(struct wiphy*wiphy,struct wireless_dev*wdev,bool authorized);
	int(*control_port_tx)(struct wiphy*wiphy,struct wireless_dev*wdev,const uint8_t*data,size_t len,bool unencrypted);
	int(*mgmt_tx)(struct wiphy*wiphy,struct wireless_dev*wdev,const uint8_t*data,size_t len);
};

struct wireless_dev{
	struct wiphy*wiphy;
	net_device*netdev;
	enum cfg80211_sta_state state;
	struct cfg80211_bss bss;
	bool authorized,privacy,mfp,connecting;
	crypto_sae*sae;
	struct cfg80211_rsn*rsn;
	delayed_work rsn_work;
	uint16_t auth_type;
	uint64_t owner,sequence;
	ipcbus_kwatch*watch;
	ipcbus_kchannel*events;
	ipcbus_kproperty*state_prop;
	ipcbus_kproperty*device_prop,*instance_prop;
	ipcbus_kproperty*interface_prop,*rfkill_prop;
	ipcbus_kmethod*methods[17];
	size_t n_methods;
	char path[64];
	uint8_t assoc_ie[CFG80211_MAX_IE_LEN];
	size_t assoc_ie_len;
	/* TKIP countermeasures outlive a connection: the last Michael failure and the block end. */
	uint64_t mic_failure_ms,tkip_blocked_ms;
};

struct cfg80211_scan_tracker;
struct wiphy{
	mutex lock;
	const struct cfg80211_ops*ops;
	void*priv;
	struct wiphy*next;
	unsigned index;
	bool registered,closing,scanning;
	bool reg_pending,reg_requested,indoor;
	uint8_t country[2],requested_country[2];
	int reg_status;
	uint64_t reg_generation;
	struct ieee80211_channel reg_channels[CFG80211_MAX_CHANNELS];
	char name[16];
	uint8_t perm_addr[6];
	const struct ieee80211_channel*channels;
	size_t n_channels;
	uint32_t ciphers[4];
	size_t n_ciphers;
	uint32_t auth_types;
	bool mfp;
	struct wireless_dev*wdev;
	struct cfg80211_bss bss[CFG80211_MAX_BSS];
	size_t n_bss;
	struct cfg80211_scan_request scan_req;
	uint64_t scan_cookie,scan_generation;
	struct cfg80211_scan_tracker*scan_tracker;
	ipcbus_kproperty*info,*regulatory;
	ipcbus_kproperty*device_prop,*instance_prop;
	ipcbus_kproperty*interface_prop,*rfkill_prop;
	struct device*dev;
	struct rfkill*radio;
};

extern struct wiphy*wiphy_new(const struct cfg80211_ops*ops,size_t priv_size);
extern int wiphy_register(struct wiphy*wiphy);
extern void wiphy_unregister(struct wiphy*wiphy);
extern void wiphy_free(struct wiphy*wiphy);
extern const struct ieee80211_channel*ieee80211_get_channel(struct wiphy*wiphy,uint32_t freq);
extern bool cfg80211_valid_ies(const uint8_t*ies,size_t len);
extern int cfg80211_inform_bss(struct wiphy*wiphy,uint32_t freq,int32_t signal,const uint8_t*bssid,uint16_t capability,uint16_t interval,const uint8_t*ies,size_t len);
extern struct cfg80211_bss*cfg80211_get_bss(struct wiphy*wiphy,const uint8_t*bssid,uint32_t freq);
extern void cfg80211_scan_done(struct wiphy*wiphy,uint64_t cookie,bool aborted);
extern int cfg80211_scan_tracker_get(const char*path,ipcbus_kconn*owner,struct cfg80211_scan_tracker**out);
extern void cfg80211_scan_tracker_put(struct cfg80211_scan_tracker*tracker);
extern uint64_t cfg80211_scan_tracker_instance(struct cfg80211_scan_tracker*tracker);
extern uint64_t cfg80211_scan_tracker_started(struct cfg80211_scan_tracker*tracker);
extern bool cfg80211_scan_tracker_completed(struct cfg80211_scan_tracker*tracker,uint64_t cookie);
#ifdef CONFIG_FULL_SELFTEST
extern void cfg80211_test_drop_scan_event(struct wiphy*wiphy);
#endif
extern bool cfg80211_netdev_is_wireless(net_device*netdev);
extern void cfg80211_rx_auth(struct wireless_dev*wdev,const uint8_t*frame,size_t len,uint16_t status,bool complete);
extern void cfg80211_rx_assoc_resp(struct wireless_dev*wdev,const uint8_t*frame,size_t len,uint16_t status);
extern void cfg80211_disconnected(struct wireless_dev*wdev,uint16_t reason);
/* A TKIP group frame from addr failed Michael verification; its TSC was not a replay. */
extern void cfg80211_michael_mic_failure(struct wireless_dev*wdev,const uint8_t*addr,unsigned keyidx,uint64_t tsc);
extern void cfg80211_mgmt_timeout(struct wireless_dev*wdev);
extern void cfg80211_rx_control_port(struct wireless_dev*wdev,const uint8_t*frame,size_t len);
extern void cfg80211_rx_mgmt(struct wireless_dev*wdev,const uint8_t*frame,size_t len);
extern void cfg80211_update_state(struct wireless_dev*wdev);
extern bool cfg80211_valid_country(const uint8_t alpha2[2]);
extern int cfg80211_set_country(struct wiphy*wiphy,const uint8_t alpha2[2]);
extern int cfg80211_set_indoor(struct wiphy*wiphy,bool indoor);
extern void cfg80211_regulatory_block(struct wiphy*wiphy);
extern int cfg80211_regulatory_update(struct wiphy*wiphy,const struct ieee80211_channel*channels,
	size_t count,const uint8_t alpha2[2]);
extern void cfg80211_regulatory_done(struct wiphy*wiphy,int status);
extern void cfg80211_regulatory_timeout(struct wiphy*wiphy);
#endif
