/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _KERNEL_NET_MAC80211_H
#define _KERNEL_NET_MAC80211_H
#include<kernel/net/cfg80211.h>
#include<kernel/core/skbuff.h>

#define IEEE80211_FTYPE_MGMT 0x0000U
#define IEEE80211_FTYPE_DATA 0x0008U
#define IEEE80211_STYPE_ASSOC_REQ 0x0000U
#define IEEE80211_STYPE_ASSOC_RESP 0x0010U
#define IEEE80211_STYPE_PROBE_REQ 0x0040U
#define IEEE80211_STYPE_PROBE_RESP 0x0050U
#define IEEE80211_STYPE_BEACON 0x0080U
#define IEEE80211_STYPE_DISASSOC 0x00a0U
#define IEEE80211_STYPE_AUTH 0x00b0U
#define IEEE80211_STYPE_DEAUTH 0x00c0U
#define IEEE80211_FCTL_TODS 0x0100U
#define IEEE80211_FCTL_FROMDS 0x0200U
#define IEEE80211_FCTL_MOREFRAGS 0x0400U
#define IEEE80211_FCTL_RETRY 0x0800U
#define IEEE80211_FCTL_PROTECTED 0x4000U
#define IEEE80211_RX_DECRYPTED 1U
#define IEEE80211_RX_8023 2U
#define IEEE80211_RX_PN_VALID 4U
#define IEEE80211_RX_IV_STRIPPED 8U
#define IEEE80211_RX_MIC_STRIPPED 16U
#define IEEE80211_RX_MMIC_STRIPPED 32U
#define IEEE80211_RX_PN_VALIDATED 64U
/* The hardware found a TKIP Michael MIC mismatch; the frame is never delivered. */
#define IEEE80211_RX_MMIC_ERROR 128U

struct ieee80211_hdr{
	uint16_t frame_control,duration_id;
	uint8_t addr1[6],addr2[6],addr3[6];
	uint16_t seq_ctrl;
}__attribute__((packed));

struct ieee80211_rx_status{
	uint64_t pn;
	uint32_t freq,flag;
	int32_t signal;
	uint8_t keyidx,tid;
};

#define IEEE80211_SKB_RXCB(_skb) ((struct ieee80211_rx_status*)(_skb)->cb)

struct ieee80211_hw;
enum ieee80211_ac_numbers{IEEE80211_AC_VO,IEEE80211_AC_VI,IEEE80211_AC_BE,IEEE80211_AC_BK,IEEE80211_NUM_ACS};

struct ieee80211_tx_queue_params{
	uint16_t cw_min,cw_max,txop;
	uint8_t aifs;
	bool acm;
};

struct ieee80211_vif{
	struct wireless_dev*wdev;
	uint8_t addr[6],bssid[6];
	uint16_t aid,assoc_capability;
	bool assoc,wme;
	struct ieee80211_tx_queue_params tx_conf[IEEE80211_NUM_ACS];
	void*drv_priv;
};

struct ieee80211_key_conf{
	uint32_t cipher;
	uint8_t keyidx,keylen;
	bool pairwise;
	uint8_t key[32];
	uint8_t rx_pn[6];
};

enum set_key_cmd{SET_KEY,DISABLE_KEY};

struct ieee80211_ops{
	int(*set_country)(struct ieee80211_hw*hw,const uint8_t alpha2[2]);
	int(*set_indoor)(struct ieee80211_hw*hw,bool indoor);
	int(*start)(struct ieee80211_hw*hw);
	void(*stop)(struct ieee80211_hw*hw);
	int(*add_interface)(struct ieee80211_hw*hw,struct ieee80211_vif*vif);
	void(*remove_interface)(struct ieee80211_hw*hw,struct ieee80211_vif*vif);
	int(*config)(struct ieee80211_hw*hw,uint32_t freq);
	int(*conf_tx)(struct ieee80211_hw*hw,struct ieee80211_vif*vif,
		const struct ieee80211_tx_queue_params params[IEEE80211_NUM_ACS]);
	/* tx consumes skb, including on failure; RX is queued through rx_irqsafe. */
	int(*tx)(struct ieee80211_hw*hw,struct ieee80211_vif*vif,struct sk_buff*skb);
	int(*prepare_peer)(struct ieee80211_hw*hw,struct ieee80211_vif*vif);
	int(*bss_info_changed)(struct ieee80211_hw*hw,struct ieee80211_vif*vif);
	int(*set_key)(struct ieee80211_hw*hw,enum set_key_cmd cmd,struct ieee80211_vif*vif,struct ieee80211_key_conf*key);
	int(*set_station_authorized)(struct ieee80211_hw*hw,struct ieee80211_vif*vif,bool authorized);
	int(*hw_scan)(struct ieee80211_hw*hw,struct cfg80211_scan_request*request);
	void(*cancel_hw_scan)(struct ieee80211_hw*hw);
	/* Optional: waits, bounded by the driver, until frames already handed over have left. */
	int(*flush)(struct ieee80211_hw*hw);
};

struct ieee80211_hw{
	struct wiphy*wiphy;
	void*priv;
	size_t vif_data_size;
	bool tx_encap_offload;
};

extern struct ieee80211_hw*ieee80211_alloc_hw(size_t priv_size,const struct ieee80211_ops*ops);
extern int ieee80211_register_hw(struct ieee80211_hw*hw);
extern int ieee80211_unregister_hw(struct ieee80211_hw*hw);
extern void ieee80211_free_hw(struct ieee80211_hw*hw);
extern struct ieee80211_hw*wiphy_to_ieee80211_hw(struct wiphy*wiphy);
extern void ieee80211_rx_irqsafe(struct ieee80211_hw*hw,struct sk_buff*skb);
extern void ieee80211_flush_queues(struct ieee80211_hw*hw);
/* Queues completion in mac80211 task context; cookie rejects stale events. */
extern void ieee80211_scan_completed(struct ieee80211_hw*hw,uint64_t cookie,bool aborted);
#ifdef CONFIG_FULL_SELFTEST
extern void ieee80211_test_hold_scan(struct ieee80211_hw *hw);
extern void ieee80211_test_hold_hardware_scan(struct ieee80211_hw *hw);
extern bool ieee80211_test_hardware_scan_cancelled(void);
#endif
#endif
