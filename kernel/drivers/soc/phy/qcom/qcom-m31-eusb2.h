/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_M31_EUSB2_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_M31_EUSB2_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>

typedef struct qcom_m31_entry{
	uint16_t offset;
	uint32_t mask;
	uint32_t value;
}qcom_m31_entry;

typedef struct qcom_m31_data{
	const qcom_m31_entry*setup;
	unsigned setup_count;
	const qcom_m31_entry*override;
	unsigned override_count;
	const qcom_m31_entry*reset;
	unsigned reset_count;
	unsigned fsel;
	unsigned int supply_count;
	const char*supply_names[3];
	bool legacy;
}qcom_m31_data;

typedef struct qcom_m31_eusb2{
	device*dev;
	uint8_t*base;
	size_t length;
	const qcom_m31_data*data;
	clk*ref_clk;
	reset_control*reset;
	struct regulator*vregs[3];
	clk*ref_clk_src;
	device_mem*eud_enable;
	device_mem*eud_detect;
	qcom_m31_entry*param_override;
	unsigned int param_override_count;
	unsigned int loaded_vregs;
	int voltage_min;
	int voltage_max;
	bool source_clock_enabled;
	bool eud_detect_owned;
	phy*repeater;
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	phy_mode mode;
	unsigned enabled_vregs;
	bool initialized;
	bool repeater_initialized;
	bool clock_enabled;
	bool reset_assert_needed;
}qcom_m31_eusb2;

extern int qcom_m31_eusb2_get_repeater(qcom_m31_eusb2*m31);
extern int qcom_m31_eusb2_init(phy*lane);
extern int qcom_m31_eusb2_exit(phy*lane);
extern int qcom_m31_eusb2_set_mode(phy*lane,phy_mode mode,unsigned submode);
extern int qcom_m31_eusb2_cleanup(qcom_m31_eusb2*m31);

#endif
