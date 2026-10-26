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
#endif
