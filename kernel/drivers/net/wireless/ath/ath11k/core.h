/* SPDX-License-Identifier: BSD-3-Clause-Clear */
#ifndef ATH11K_CORE_H
#define ATH11K_CORE_H
#include<kernel/bus/mhi.h>

typedef struct ath11k_hw_params{
	uint16_t device;
	const char*name,*firmware_directory,*compatible;
	const mhi_controller_config*mhi_config;
	uint32_t qmi_instance;
	bool fixed_memory,internal_clock,regdb,m3;
}ath11k_hw_params;

extern const ath11k_hw_params*ath11k_hw_lookup(uint16_t vendor,uint16_t device);
extern const ath11k_hw_params*ath11k_hw_of_lookup(const char*compatible);
#endif
