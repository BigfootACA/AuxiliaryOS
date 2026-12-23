/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _MAC80211_I_H
#define _MAC80211_I_H
#include<endian.h>
#include<kernel/net/mac80211.h>
#include<kernel/crypt/crypto.h>
#include<kernel/task/sync.h>

struct ieee80211_key{
	struct ieee80211_key_conf conf;
	uint64_t tx_pn,rx_pn;
	uint64_t hw_rx_pn[17];
	bool valid,offloaded;
};

enum ieee80211_rx_result{
	IEEE80211_RX_DELIVER,IEEE80211_RX_CONTROL,IEEE80211_RX_STATE,IEEE80211_RX_FREQ,
	IEEE80211_RX_DS,IEEE80211_RX_BSSID,IEEE80211_RX_DEST,IEEE80211_RX_FRAGMENT,
	IEEE80211_RX_QOS,IEEE80211_RX_TYPE,IEEE80211_RX_KEY,IEEE80211_RX_DECRYPT,
	IEEE80211_RX_DUPLICATE,IEEE80211_RX_SNAP,IEEE80211_RX_LENGTH,IEEE80211_RX_REPLAY,
	IEEE80211_RX_UNAUTHORIZED,IEEE80211_RX_PLAINTEXT,IEEE80211_RX_STOPPED,
	IEEE80211_RX_VERSION,IEEE80211_RX_QUEUE_FULL,IEEE80211_RX_ETHERNET,IEEE80211_RX_MIC_FAILURE,
	IEEE80211_RX_RESULT_COUNT,
};

struct ieee80211_local{
	struct ieee80211_hw hw;
	const struct ieee80211_ops*ops;
	struct wireless_dev wdev;
	struct ieee80211_vif vif;
	workqueue*workqueue;
	work_struct rx_work;
	delayed_work scan_work,mlme_work;
	struct sk_buff_head rx_queue;
	bool started,accepting,added,stopping;
	uint32_t freq;
	uint16_t sequence,rx_sequence;
	bool rx_sequence_valid,wmm_requested;
	size_t scan_channel;
	uint64_t scan_cookie,scan_due,mlme_deadline;
	spinlock scan_lock;
	completion scan_done;
	bool hw_scanning,scan_complete,scan_aborted,scan_cancelled;
	struct ieee80211_key keys[9];
	uint64_t rx_results[IEEE80211_RX_RESULT_COUNT];
	unsigned rx_logged[2][3];
};

static inline struct ieee80211_local*hw_to_local(struct ieee80211_hw*hw){
	return container_of(hw,struct ieee80211_local,hw);
}

static inline uint16_t ieee80211_get_le16(const void*data){
	uint16_t v;
	memcpy(&v,data,2);
	return le16toh(v);
}

static inline void ieee80211_put_le16(void*data,uint16_t v){
	v=htole16(v);
	memcpy(data,&v,2);
}

extern const struct cfg80211_ops mac80211_config_ops;
extern void ieee80211_rx_work(work_struct*work);
extern bool ieee80211_rx_replay(struct ieee80211_key*key,const struct ieee80211_rx_status*status);
extern void ieee80211_scan_work(work_struct*work);
extern void ieee80211_mlme_work(work_struct*work);
extern int ieee80211_scan(struct wiphy*p,struct cfg80211_scan_request*req);
extern void ieee80211_abort_scan(struct wiphy*p);
extern int ieee80211_config_channel(struct ieee80211_local*local,uint32_t freq);
extern struct sk_buff*ieee80211_mgmt_frame(struct ieee80211_local*local,uint16_t type,const uint8_t*dest,const uint8_t*bssid,size_t body_len);
extern int ieee80211_mgd_auth(struct wiphy*p,struct wireless_dev*d,struct cfg80211_auth_request*req);
extern int ieee80211_mgd_assoc(struct wiphy*p,struct wireless_dev*d,struct cfg80211_assoc_request*req);
extern int ieee80211_mgd_deauth(struct wiphy*p,struct wireless_dev*d,uint16_t reason);
extern void ieee80211_rx_mgmt_frame(struct ieee80211_local*local,struct sk_buff*skb);
extern bool ieee80211_wmm_params(const void*ies,size_t length,
	struct ieee80211_tx_queue_params params[IEEE80211_NUM_ACS]);
extern int ieee80211_wmm_config(struct ieee80211_local*local,const void*ies,size_t length);
extern void ieee80211_clear_keys(struct ieee80211_local*local);
extern int ieee80211_subif_start_xmit(net_device*dev,const void*data,size_t len);
extern int ieee80211_tx_ethernet(struct ieee80211_local*local,const uint8_t*data,size_t len,bool control,bool unencrypted);
extern int ieee80211_ccmp_encrypt(struct ieee80211_key*key,struct sk_buff*skb);
extern int ieee80211_ccmp_decrypt(struct ieee80211_key*key,struct sk_buff*skb);
extern int ieee80211_bip_protect(struct ieee80211_key*key,struct sk_buff*skb);
extern int ieee80211_bip_verify(struct ieee80211_key*key,struct sk_buff*skb);
#endif
