/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH12K_HW_H
#define ATH12K_HW_H
#include<kernel/bus/mhi.h>
struct ath12k_ce_config;
struct ath12k_dp_config;

struct ath12k_hw_params{
	const char*name,*fw_dir,*cnss_dir;
	uint16_t device_id;
	uint32_t qmi_instance;
	uint32_t window_reg,pcie_hot_reset;
	uint32_t sram_start,sram_end,sbl_log_size;
	size_t rddm_size;
	uint64_t cnss_features;
	/* Linux hw_params->internal_sleep_clock: send the WLFW nm_modem caps. */
	bool internal_sleep_clock;
	bool download_aux_ucode,single_pdev,current_cc;
	const mhi_controller_config*mhi_config;
	const struct ath12k_ce_config*ce;
	const struct ath12k_dp_config*dp;
};

extern const struct ath12k_hw_params*ath12k_hw_params_find(uint16_t vendor,uint16_t device,unsigned major);
#endif
