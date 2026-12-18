/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#include"hw.h"
#include"transport.h"
#include"dp.h"
#include<kernel/soc/qcom/mdt-loader.h>

static const mhi_channel_config ath12k_mhi_channels_wcn7850[]={
	{.num=20,.name="IPCR",.num_elements=64,.event_ring=1,.dir=DMA_TO_DEVICE,.ee_mask=BIT(MHI_EE_AMSS)},
	{.num=21,.name="IPCR",.num_elements=64,.event_ring=1,.dir=DMA_FROM_DEVICE,.ee_mask=BIT(MHI_EE_AMSS)},
};

static const mhi_event_config ath12k_mhi_events_wcn7850[]={
	{.num_elements=32,.irq=1},
	{.num_elements=256,.irq=2,.irq_moderation_ms=1},
};

static const mhi_controller_config ath12k_mhi_config_wcn7850={
	.max_channels=128,.num_channels=ARRAY_SIZE(ath12k_mhi_channels_wcn7850),
	.ch_cfg=ath12k_mhi_channels_wcn7850,.num_events=ARRAY_SIZE(ath12k_mhi_events_wcn7850),
	.event_cfg=ath12k_mhi_events_wcn7850,
};

static const struct ath12k_hw_params ath12k_hw_params[]={
	{.name="wcn7850",.fw_dir="ath12k/WCN7850/hw2.0",.device_id=0x1107,
	 .cnss_dir=QCOM_FIRMWARE_PARTITION_DIR "/kiwi",
	 .qmi_instance=1,.window_reg=0x310c,.pcie_hot_reset=0x1e40304,
	 .rddm_size=0x780000,
	 .sram_start=0x1400000,.sram_end=0x1800000,.sbl_log_size=48,
	 .cnss_features=BIT(3)|BIT(4),.internal_sleep_clock=true,
	 .mhi_config=&ath12k_mhi_config_wcn7850,.ce=&ath12k_ce_wcn7850,
	 .dp=&ath12k_dp_wcn7850,.single_pdev=true,.current_cc=true},
	{.name="wcn7860",.fw_dir="ath12k/WCN7860/hw2.0",.device_id=0x110e,
	 .cnss_dir=QCOM_FIRMWARE_PARTITION_DIR "/peach",
	 .qmi_instance=1,.window_reg=0x3278,
	 .rddm_size=0x780000,
	 .sram_start=0x1400000,.sram_end=0x1868000,.sbl_log_size=0x1000,
	 .cnss_features=BIT(4)|BIT(6),.internal_sleep_clock=true,.download_aux_ucode=true,
	 .mhi_config=&ath12k_mhi_config_wcn7850,.ce=&ath12k_ce_wcn7850,.dp=&ath12k_dp_wcn7860,
	 .single_pdev=true,.current_cc=true},
};

const struct ath12k_hw_params*ath12k_hw_params_find(uint16_t vendor,uint16_t device,unsigned major){
	if(vendor!=0x17cb||major!=2)return NULL;
	for(unsigned i=0;i<ARRAY_SIZE(ath12k_hw_params);i++)
		if(ath12k_hw_params[i].device_id==device)return &ath12k_hw_params[i];
	return NULL;
}
