/* SPDX-License-Identifier: BSD-3-Clause-Clear */
/* Copyright (c) 2018-2021 The Linux Foundation. All rights reserved.
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 */
#include<defines.h>
#include"dp.h"
#include"wmi.h"

void ath12k_wmi_resources_wcn7850(const struct ath12k_dp_config*c,
	const struct ath12k_wmi_caps*caps,struct ath12k_wmi_resource*r){
	*r=(struct ath12k_wmi_resource){
		.num_vdevs=c->vdevs,.num_peers=c->peers,.num_tids=c->tids,
		.num_offload_peers=3,.num_offload_reorder_buffs=3,.num_peer_keys=2,
		.ast_skid_limit=16,.tx_chain_mask=BIT(caps->service.rf_chains)-1,
		.rx_chain_mask=BIT(caps->service.rf_chains)-1,.rx_timeout_pri={100,100,100,40},
		.rx_decap_mode=1,.scan_max_pending_req=4,.bmiss_offload_max_vdev=3,
		.roam_offload_max_vdev=3,.roam_offload_max_ap_profiles=8,.tx_dbg_log_size=1024,
		.gtk_offload_max_vdev=2,.num_msdu_desc=0x400,.max_frag_entries=10,
		.num_tdls_vdevs=1,.num_tdls_conn_table_entries=8,.beacon_tx_offload_max_vdev=2,
		.num_multicast_filter_entries=32,.num_wow_filters=22,.use_pdev_id=1,
		.peer_map_unmap_version=1,.flag1=BIT(5)|BIT(18),
		/* Next-DTIM count calculation; firmware AST indication disabled. */
		.flags2=BIT(9)|BIT(18),
	};
	/* Peer metadata V1A (2) when the firmware supports V1A/V1B, else what it reports. */
	unsigned metadata=ath12k_wmi_service_supported(caps,365)?2:caps->target_flags&3;
	r->flags2|=metadata<<4;
	if(ath12k_wmi_service_supported(caps,281))r->host_service_flags|=BIT(4);
}
