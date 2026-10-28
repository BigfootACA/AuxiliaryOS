/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) 2018-2021 The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#ifndef ATH12K_WMI_H
#define ATH12K_WMI_H
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>

#define ATH12K_WMI_MAX_MODES 6U
#define ATH12K_WMI_MAX_PHYS 3U
#define ATH12K_WMI_SERVICE_READY 1U
#define ATH12K_WMI_READY 2U
#define ATH12K_WMI_SERVICE_AVAILABLE 3U
#define ATH12K_WMI_SERVICE_EXT 0x4009U
#define ATH12K_WMI_SERVICE_EXT2 0x4022U
#define ATH12K_WMI_DIAGNOSTIC 0x1d011U

enum ath12k_wmi_tag{
	ATH12K_WMI_ARRAY_U32=16,ATH12K_WMI_ARRAY_BYTES=17,ATH12K_WMI_ARRAY_STRUCT=18,
	ATH12K_WMI_TAG_SERVICE=32,ATH12K_WMI_TAG_READY=35,
	ATH12K_WMI_TAG_SERVICE_EXT=428,ATH12K_WMI_TAG_MAC_PHY=528,
	ATH12K_WMI_TAG_MODE=529,ATH12K_WMI_TAG_SOC_MODES=530,
	ATH12K_WMI_TAG_REG_PHY=531,ATH12K_WMI_TAG_SOC_PHYS=532,
	ATH12K_WMI_TAG_SERVICE_AVAILABLE=559,
	ATH12K_WMI_TAG_SERVICE_EXT2=820,
};

struct ath12k_wmi_service{
	uint32_t version,abi[6],phy,fragment_entries,rf_chains,ht,vht,vht_mcs;
	uint32_t min_power,max_power,system,min_packet,max_beacon,mem_requests,max_scan;
	uint32_t board,board_info[5],max_macs,sub_features,dbs_modes,chainmask,default_dbs,msdu_desc;
};

struct ath12k_wmi_mac_phy{
	uint32_t mode,pdev,phy,flags,bands,density;
	uint32_t bw2g,ht2g,vht2g,vht_mcs2g,he2g,he_mcs2g,tx2g,rx2g;
	uint32_t bw5g,ht5g,vht5g,vht_mcs5g,he5g,he_mcs5g,tx5g,rx5g;
	uint32_t he_phy2g[3],he_phy5g[3],ppet2g[10],ppet5g[10];
	uint32_t chain_table,lmac,he_ext2g,he_ext5g,he_internal,wireless;
	uint32_t low2g,high2g,low5g,high5g,nss_ratio;
};

struct ath12k_wmi_ext{
	uint32_t scan_flags,firmware_flags,ppet[10],he,density,max_filters,version;
	uint32_t max_nlo,max_bssid,he_ext;
};

struct ath12k_wmi_ext2{
	uint32_t reg_db,power2g,power5g,peer_caps,puncture,max_ofdma,max_mumimo,target_flags;
	uint32_t eht_mac[2],max_link_peers,max_msdu_queues,default_msdu_queues;
};

struct ath12k_wmi_reg_phy{
	uint32_t phy,domain,domain_ext,cap1,cap2,wireless,low2g,high2g,low5g,high5g;
};

struct ath12k_wmi_mode{uint32_t id,phys,config;};

struct ath12k_wmi_radio_caps{
	unsigned pdev,phy,lmac,bands,phy2g,phy5g;
	unsigned low2g,high2g,low5g,high5g;
};

struct ath12k_wmi_resource{
	uint32_t header,num_vdevs,num_peers,num_offload_peers,num_offload_reorder_buffs;
	uint32_t num_peer_keys,num_tids,ast_skid_limit,tx_chain_mask,rx_chain_mask;
	uint32_t rx_timeout_pri[4],rx_decap_mode,scan_max_pending_req,bmiss_offload_max_vdev;
	uint32_t roam_offload_max_vdev,roam_offload_max_ap_profiles,num_mcast_groups;
	uint32_t num_mcast_table_elems,mcast2ucast_mode,tx_dbg_log_size,num_wds_entries;
	uint32_t dma_burst_size,mac_aggr_delim,rx_skip_defrag_timeout_dup_detection_check;
	uint32_t vow_config,gtk_offload_max_vdev,num_msdu_desc,max_frag_entries;
	uint32_t num_tdls_vdevs,num_tdls_conn_table_entries,beacon_tx_offload_max_vdev;
	uint32_t num_multicast_filter_entries,num_wow_filters,num_keep_alive_pattern;
	uint32_t keep_alive_pattern_size,max_tdls_concurrent_sleep_sta,max_tdls_concurrent_buffer_sta;
	uint32_t wmi_send_separate,num_ocb_vdevs,num_ocb_channels,num_ocb_schedules,flag1;
	uint32_t smart_ant_cap,bk_minfree,be_minfree,vi_minfree,vo_minfree,alloc_frag_desc_for_data_pkt;
	uint32_t num_ns_ext_tuples_cfg,bpf_instruction_size,max_bssid_rx_filters,use_pdev_id;
	uint32_t max_num_dbs_scan_duty_cycle,max_num_group_keys,peer_map_unmap_version;
	uint32_t sched_params,twt_ap_pdev_count,twt_ap_sta_count,max_nlo_ssids,num_pkt_filters;
	uint32_t num_max_sta_vdevs,max_bssid_indicator,ul_resp_config,msdu_flow_override_config0;
	uint32_t msdu_flow_override_config1,flags2,host_service_flags,max_rnr_neighbours;
	uint32_t ema_max_vap_cnt,ema_max_profile_period;
};

struct ath12k_wmi_caps{
	struct ath12k_wmi_service service;
	struct ath12k_wmi_mode modes[ATH12K_WMI_MAX_MODES];
	struct ath12k_wmi_mac_phy mac[ATH12K_WMI_MAX_MODES*ATH12K_WMI_MAX_PHYS];
	struct ath12k_wmi_reg_phy reg[ATH12K_WMI_MAX_PHYS];
	uint32_t services[16],reg_db,target_flags;
	unsigned num_modes,num_mac,num_reg,num_phys;
	bool service_seen,extended,extended2,ready;
	uint8_t address[6];
};

typedef int(*ath12k_wmi_tlv_fn)(unsigned tag,const void*data,size_t length,void*context);
extern int ath12k_wmi_tlvs(const void*data,size_t length,ath12k_wmi_tlv_fn visit,void*context);
/* Callers discard capability state after a malformed event. */
extern int ath12k_wmi_event(struct ath12k_wmi_caps*caps,const void*data,size_t length);
extern bool ath12k_wmi_service_supported(const struct ath12k_wmi_caps*caps,unsigned service);
extern bool ath12k_wmi_capabilities_ready(const struct ath12k_wmi_caps*caps);
struct ath12k_dp_config;
extern void ath12k_wmi_resources_wcn7850(const struct ath12k_dp_config*config,
	const struct ath12k_wmi_caps*caps,struct ath12k_wmi_resource*resource);
extern int ath12k_wmi_init_command(const struct ath12k_dp_config*config,
	const struct ath12k_wmi_caps*caps,void*data,size_t capacity,size_t*length);
extern int ath12k_wmi_dbs_command(const struct ath12k_wmi_caps*caps,
	void*data,size_t capacity,size_t*length);
extern int ath12k_wmi_select_mode(const struct ath12k_wmi_caps*caps,unsigned*mode);
extern int ath12k_wmi_select_radio(const struct ath12k_wmi_caps*caps,bool single_pdev,
	struct ath12k_wmi_radio_caps*radio);
#endif
