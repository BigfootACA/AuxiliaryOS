/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_RPM_CLOCK_QCOM_RPM_CLOCK_H
#define KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_RPM_CLOCK_QCOM_RPM_CLOCK_H

#include<defines.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/qcom/smd-rpm.h>
#include<kernel/task/sync.h>

/* RPM resource types and keys, as used by Linux clk-smd-rpm. */
#define QCOM_RPM_CLK_BUS          0x316b6c63U
#define QCOM_RPM_CLK_MEM          0x326b6c63U
#define QCOM_RPM_CLK_MISC         0x306b6c63U
#define QCOM_RPM_CLK_BUF_A        0x616b6c63U
#define QCOM_RPM_CLK_AGGR         0x72676761U
#define QCOM_RPM_CLK_IPA          0x617069U
#define QCOM_RPM_CLK_CE           0x6563U
#define QCOM_RPM_CLK_MMAXI        0x69786d6dU

#define QCOM_RPM_KEY_RATE         0x007a484bU
#define QCOM_RPM_KEY_ENABLE       0x62616e45U
#define QCOM_RPM_KEY_STATE        0x54415453U
#define QCOM_RPM_KEY_SOFTWARE     0x6e657773U
#define QCOM_RPM_KEY_PIN_CTRL     0x62636370U
#define QCOM_RPM_SCALING_ENABLE_ID 2U
#define QCOM_RPM_XO_RATE           19200000ULL

#define QCOM_RPM_CLOCK_CRITICAL    BIT(0)
#define QCOM_RPM_CLOCK_BRANCH      BIT(1)
#define QCOM_RPM_CLOCK_ACTIVE_ONLY BIT(2)

typedef struct qcom_rpm_clock_desc{
	const char*name;
	uint16_t clock_id;
	uint32_t type;
	uint32_t id;
	uint32_t key;
	uint32_t rate;
	uint8_t flags;
}qcom_rpm_clock_desc;

typedef struct qcom_rpm_clock_profile{
	const char*compatible;
	const qcom_rpm_clock_desc*clocks;
	unsigned num_clocks;
	const qcom_rpm_clock_desc*const*icc_clocks;
	unsigned num_icc_clocks;
}qcom_rpm_clock_profile;

typedef struct qcom_rpm_clock_profile_group{
	const qcom_rpm_clock_profile*const*profiles;
	unsigned count;
}qcom_rpm_clock_profile_group;

typedef struct qcom_rpm_clock{
	clk_hw hw;
	struct qcom_rpm_clock_data*owner;
	struct qcom_rpm_clock*peer;
	const qcom_rpm_clock_desc*desc;
	uint32_t rate;
	bool enabled;
}qcom_rpm_clock;

typedef struct qcom_rpm_clock_data{
	device*dev;
	struct qcom_smd_rpm*rpm;
	const qcom_rpm_clock_profile*profile;
	clk*parent;
	clk_hw*parent_hw;
	clk_fixed_rate fixed_parent;
	qcom_rpm_clock*clocks;
	clk_hw**hws;
	clk_hw**registered;
	unsigned num_clocks;
	unsigned registered_count;
	clk_provider provider;
	mutex lock;
}qcom_rpm_clock_data;

extern const qcom_rpm_clock_profile*qcom_rpm_clock_find_profile(
	const qcom_rpm_clock_profile_group*group,const char*compatible);
extern const of_match qcom_rpm_clock_of_match[];
extern const qcom_rpm_clock_profile_group qcom_rpm_clock_sdm660_profiles;
extern const clk_ops qcom_rpm_clock_ops;
extern int qcom_rpm_clock_probe(device*dev);
extern int qcom_rpm_clock_remove(device*dev);

#endif
