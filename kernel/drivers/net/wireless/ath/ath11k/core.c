/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include<string.h>
#include"core.h"

static const mhi_channel_config ath11k_mhi_channels[]={
	{.num=20,.name="IPCR",.num_elements=64,.event_ring=1,.dir=DMA_TO_DEVICE,.ee_mask=BIT(MHI_EE_AMSS)},
	{.num=21,.name="IPCR",.num_elements=64,.event_ring=1,.dir=DMA_FROM_DEVICE,.ee_mask=BIT(MHI_EE_AMSS)},
};

static const mhi_event_config ath11k_mhi_events[]={
	{.num_elements=32,.irq=1},
	{.num_elements=256,.irq=2,.irq_moderation_ms=1},
};

static const mhi_controller_config ath11k_mhi_config={
	.max_channels=128,.num_channels=ARRAY_SIZE(ath11k_mhi_channels),
	.ch_cfg=ath11k_mhi_channels,.num_events=ARRAY_SIZE(ath11k_mhi_events),
	.event_cfg=ath11k_mhi_events,
};

static const ath11k_hw_params ath11k_hw_table[]={
	{.device=0x1101,.name="qcn9074",.firmware_directory="ath11k/QCN9074/hw1.0",
	 .mhi_config=&ath11k_mhi_config,.qmi_instance=7,.m3=true},
	{.device=0x1103,.name="wcn6855",.firmware_directory="ath11k/WCN6855/hw2.0",
	 .mhi_config=&ath11k_mhi_config,.qmi_instance=1,.internal_clock=true,.regdb=true,.m3=true},
	{.name="wcn6750",.firmware_directory="ath11k/WCN6750/hw1.0",
	 .compatible="qcom,wcn6750-wifi",.qmi_instance=3,.fixed_memory=true,.regdb=true},
};

const ath11k_hw_params*ath11k_hw_lookup(uint16_t vendor,uint16_t device){
	if(vendor!=0x17cb||!device)return NULL;
	for(unsigned i=0;i<ARRAY_SIZE(ath11k_hw_table);i++)
		if(ath11k_hw_table[i].device==device)return &ath11k_hw_table[i];
	return NULL;
}

const ath11k_hw_params*ath11k_hw_of_lookup(const char*compatible){
	if(!compatible)return NULL;
	for(unsigned i=0;i<ARRAY_SIZE(ath11k_hw_table);i++)
		if(ath11k_hw_table[i].compatible&&!strcmp(compatible,ath11k_hw_table[i].compatible))
			return &ath11k_hw_table[i];
	return NULL;
}
