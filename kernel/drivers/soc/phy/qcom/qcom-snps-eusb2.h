/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_SNPS_EUSB2_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_SNPS_EUSB2_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>

typedef struct qcom_snps_eusb2_variant{
	bool legacy;
}qcom_snps_eusb2_variant;

typedef struct qcom_snps_eusb2{
	device*dev;
	const qcom_snps_eusb2_variant*data;
	uint8_t*base;
	size_t length;
	clk*ref_clk;
	clk*ref_clk_src;
	reset_control*reset;
	struct regulator*vregs[2];
	device_mem*eud_enable;
	device_mem*eud_detect;
	phy*repeater;
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	phy_mode mode;
	unsigned enabled_vregs;
	int voltage_min;
	int voltage_max;
	bool initialized;
	bool repeater_initialized;
	bool clock_enabled;
	bool source_clock_enabled;
}qcom_snps_eusb2;

extern int qcom_snps_eusb2_power(qcom_snps_eusb2*phy,bool on);
extern int qcom_snps_eusb2_hw_init(qcom_snps_eusb2*phy);
extern int qcom_snps_eusb2_cleanup(qcom_snps_eusb2*phy);
extern int qcom_snps_eusb2_get_repeater(qcom_snps_eusb2*phy);
extern int qcom_snps_eusb2_init(phy*lane);
extern int qcom_snps_eusb2_exit(phy*lane);
extern int qcom_snps_eusb2_set_mode(phy*lane,phy_mode mode,unsigned submode);

#endif
