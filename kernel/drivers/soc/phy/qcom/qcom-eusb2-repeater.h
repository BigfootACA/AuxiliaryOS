/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_EUSB2_REPEATER_H
#define KERNEL_DRIVERS_SOC_PHY_QCOM_QCOM_EUSB2_REPEATER_H

#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/soc/phy.h>
#include<kernel/soc/spmi.h>
#include<kernel/power/regulator.h>

typedef struct qcom_eusb2_init{
	uint8_t reg;
	uint8_t value;
}qcom_eusb2_init;

typedef struct qcom_eusb2_cfg{
	const qcom_eusb2_init*init;
	unsigned init_count;
	const char*const*supplies;
	unsigned supply_count;
}qcom_eusb2_cfg;

typedef struct qcom_eusb2_repeater{
	device*dev;
	spmi_device spmi;
	const qcom_eusb2_cfg*cfg;
	regulator*supplies[2];
	uint32_t base;
	phy lane;
	phy*lanes[1];
	phy_provider provider;
	phy_mode mode;
	unsigned enabled_supplies;
	bool initialized;
}qcom_eusb2_repeater;

extern int qcom_eusb2_read_tuning(qcom_eusb2_repeater*rptr);
extern int qcom_eusb2_write_override(qcom_eusb2_repeater*rptr,bool host);

#endif
