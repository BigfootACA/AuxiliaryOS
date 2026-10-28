/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm RPM power-domain definitions, adapted from Linux rpmpd.c.
 */

#ifndef KERNEL_DRIVERS_POWER_PMDOMAIN_QCOM_RPMPD_RPMPD_H
#define KERNEL_DRIVERS_POWER_PMDOMAIN_QCOM_RPMPD_RPMPD_H

#include<defines.h>
#include<stdint.h>
#include<stdbool.h>
#include<kernel/power/power_domain.h>
#include<kernel/soc/qcom/smd-rpm.h>

#define RPMPD_SMPA 0x61706d73U
#define RPMPD_LDOA 0x616f646cU
#define RPMPD_SMPB 0x62706d73U
#define RPMPD_LDOB 0x626f646cU
#define RPMPD_RWCX 0x78637772U
#define RPMPD_RWMX 0x786d7772U
#define RPMPD_RWLC 0x636c7772U
#define RPMPD_RWLM 0x6d6c7772U
#define RPMPD_RWSC 0x63737772U
#define RPMPD_RWSM 0x6d737772U
#define RPMPD_RWGX 0x78677772U

#define RPMPD_KEY_CORNER 0x6e726f63U
#define RPMPD_KEY_ENABLE 0x6e657773U
#define RPMPD_KEY_FLOOR_CORNER 0x00636676U
#define RPMPD_KEY_FLOOR_LEVEL 0x006c6676U
#define RPMPD_KEY_LEVEL 0x6c766c76U
#define RPMPD_MAX_DOMAINS 10U

struct rpmpd_hw{
	const char*name;
	uint32_t res_type;
	uint32_t res_id;
	uint32_t key;
	int8_t peer;
	int8_t parent;
	bool active_only;
};

struct rpmpd_desc{
	const struct rpmpd_hw*hw;
	size_t num_domains;
	uint32_t max_state;
};

extern int rpmpd_core_probe(device*dev);
extern int rpmpd_core_remove(device*dev);
extern void qcom_rpmpd_test_boot_sync(bool synced);
extern void qcom_rpmpd_test_sync_state(void);

struct rpmpd{
	const struct rpmpd_hw*hw;
	const struct rpmpd_desc*desc;
	device*dev;
	struct qcom_smd_rpm*rpm;
	struct rpmpd*peer;
	struct rpmpd*parent;
	power_domain pd;
	uint32_t corner;
	bool enabled;
	bool state_synced;
};

typedef struct rpmpd_provider_data{
	power_domain_provider provider;
	power_domain*domains[RPMPD_MAX_DOMAINS];
	struct rpmpd rpmpds[RPMPD_MAX_DOMAINS];
	const struct rpmpd_desc*desc;
	struct qcom_smd_rpm*rpm;
	struct rpmpd_provider_data*next;
}rpmpd_provider_data;

#endif
