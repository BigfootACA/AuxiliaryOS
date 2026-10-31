/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_POWER_REGULATOR_QCOM_QCOM_RPMH_REGULATOR_DOWNSTREAM_REGULATOR_H
#define KERNEL_DRIVERS_POWER_REGULATOR_QCOM_QCOM_RPMH_REGULATOR_DOWNSTREAM_REGULATOR_H

#include"qcom-rpmh-regulator.h"
#include<kernel/task/sync.h>

#define RPMH_DOWNSTREAM_MAX_LEVELS 32U
#define RPMH_DOWNSTREAM_MAX_MODES  5U
#define RPMH_DOWNSTREAM_REG_COUNT  4U

typedef enum rpmh_downstream_type{
	RPMH_DOWNSTREAM_VRM=1,
	RPMH_DOWNSTREAM_ARC,
	RPMH_DOWNSTREAM_XOB,
	/* A PBS sequence trigger: an enable vote only, in the first register. */
	RPMH_DOWNSTREAM_PBS,
}rpmh_downstream_type;

#define RPMH_DOWNSTREAM_ENABLE_REG(type) ((type)==RPMH_DOWNSTREAM_PBS?0U:1U)

typedef struct rpmh_downstream_mode{
	uint32_t generic;
	uint32_t hardware;
	uint32_t framework;
	uint32_t min_load_uA;
}rpmh_downstream_mode;

struct rpmh_downstream_data;

typedef struct rpmh_downstream_rail{
	struct rpmh_downstream_data*data;
	of_node node;
	regulator_desc desc;
	regulator_dev*rdev;
	char*name;
	char*supply_name;
	uint32_t request[RPMH_DOWNSTREAM_REG_COUNT];
	uint32_t valid,bypass_request,bypass_valid;
	unsigned set;
	unsigned selector;
	unsigned mode;
	bool enabled,bypassed;
}rpmh_downstream_rail;

typedef struct rpmh_downstream_data{
	device*dev;
	char*resource_name;
	uint32_t address;
	rpmh_downstream_type type;
	mutex lock;
	rpmh_downstream_rail rails[RPMH_REGULATOR_MAX_RAILS];
	regulator_dev*rdevs[RPMH_REGULATOR_MAX_RAILS];
	rpmh_downstream_mode modes[RPMH_DOWNSTREAM_MAX_MODES];
	uint32_t levels[RPMH_DOWNSTREAM_MAX_LEVELS];
	unsigned count;
	unsigned mode_count;
	unsigned level_count;
	bool always_wait_for_ack;
	bool sleep_request_sent;
	bool state_synced;
	bool boot_vote_sent;
	bool bypass_supported;
	struct rpmh_downstream_data*next;
}rpmh_downstream_data;

extern const regulator_ops rpmh_downstream_vrm_ops;
extern const regulator_ops rpmh_downstream_arc_ops;
extern const regulator_ops rpmh_downstream_xob_ops;
extern int rpmh_downstream_update(rpmh_downstream_rail*rail,bool wait);
extern int rpmh_downstream_sync(rpmh_downstream_data*data);

#endif
