/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_POWER_PMDOMAIN_QCOM_RPMHPD_TYPES_H
#define KERNEL_DRIVERS_POWER_PMDOMAIN_QCOM_RPMHPD_TYPES_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/power/power_domain.h>
#include<kernel/soc/qcom/rpmh.h>
#include"qcom-rpmhpd.h"
#include"qcom-rpmhpd-bus.h"

#define RPMH_ARC_MAX_LEVELS 32U
#define RPMHPD_MAX_DOMAINS  32U

struct rpmhpd{
	device*dev;
	power_domain pd;
	power_domain*parent;
	struct rpmhpd*peer;
	bool active_only;
	unsigned corner;
	unsigned active_corner;
	unsigned enable_corner;
	uint32_t level[RPMH_ARC_MAX_LEVELS];
	size_t level_count;
	bool enabled;
	const char*res_name;
	uint32_t addr;
	bool state_synced;
	ipcbus_kproperty*bus_votes;
	rpmhpd_vote votes[RPMHPD_VOTE_HISTORY];
	unsigned vote_count,next_vote;
};

struct rpmhpd_desc{
	struct rpmhpd**rpmhpds;
	size_t num_pds;
};

#endif
