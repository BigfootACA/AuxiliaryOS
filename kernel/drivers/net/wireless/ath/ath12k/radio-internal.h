/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_RADIO_INTERNAL_H
#define ATH12K_RADIO_INTERNAL_H
#include<kernel/net/mac80211.h>
#include"pci.h"
#include"transport.h"
#include"wmi-control.h"
#include"dp.h"

struct ath12k_radio{
	struct ath12k_pci*ar;
	struct ieee80211_hw*hw;
	const char*stage;
	workqueue*queue,*events_queue;
	delayed_work work,events_work;
	struct sk_buff_head state_events;
	struct ieee80211_channel channels[64];
	struct ath12k_wmi_radio_caps radio;
	unsigned pdev,phy,lmac,chains,frequency,num_channels,scan_id;
	unsigned trace_commands,event_losses;
	unsigned data_logged[4],ba_logged[3];
	struct ath12k_trace_budget network_rx;
	uint64_t deadline,scan_cookie,scan_deadline,management_rx,data_rx,data_drops;
	uint64_t management_types[16],association_rx[16],association_started;
	uint64_t management_invalid,association_invalid;
	uint64_t reg_generation,reg_deadline;
	struct ath12k_peer_map peer;
	uint64_t reorder[ATH12K_DP_PEER_TIDS];
	bool peer_created,up,assoc_confirm,indoor;
	bool authorized,scan_cancelled;
	bool created,started,registered,stopping,failed,described,checked;
};

extern void ath12k_radio_events(work_struct*work);
#ifdef CONFIG_FULL_SELFTEST
extern void ath12k_radio_test_cancel_scan(struct ieee80211_hw*hw);
extern int ath12k_radio_test_start_scan(struct ieee80211_hw*hw,struct cfg80211_scan_request*request);
extern int ath12k_radio_test_event(struct ath12k_radio*radio,const struct sk_buff*skb);
#endif
#endif
