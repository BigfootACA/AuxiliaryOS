/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 *
 * Qualcomm Command DB and RPMh client interfaces.
 */

#ifndef INCLUDE_KERNEL_SOC_QCOM_RPMH_H
#define INCLUDE_KERNEL_SOC_QCOM_RPMH_H
#include<defines.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<kernel/core/driver.h>
#ifdef __cplusplus
extern "C"{
#endif

#define QCOM_RPMH_MAX_PAYLOAD 16U

typedef enum qcom_cmd_db_hw_type{
	QCOM_CMD_DB_HW_INVALID=0,
	QCOM_CMD_DB_HW_ARC=3,
	QCOM_CMD_DB_HW_VRM=4,
	QCOM_CMD_DB_HW_BCM=5,
}qcom_cmd_db_hw_type;

typedef enum qcom_rpmh_state{
	QCOM_RPMH_SLEEP_STATE=0,
	QCOM_RPMH_WAKE_ONLY_STATE=1,
	QCOM_RPMH_ACTIVE_ONLY_STATE=2,
}qcom_rpmh_state;

typedef struct qcom_rpmh_command{
	uint32_t address;
	uint32_t data;
	bool wait;
}qcom_rpmh_command;

extern int qcom_cmd_db_ready(void);
extern int qcom_cmd_db_read_addr(const char*resource,uint32_t*address);
extern int qcom_cmd_db_read_aux_data(const char*resource,const void**data,size_t*length);
extern int qcom_cmd_db_read_slave_id(const char*resource,qcom_cmd_db_hw_type*type);
extern bool qcom_cmd_db_match_resource_addr(uint32_t first,uint32_t second);

extern int qcom_rpmh_write(device*client,qcom_rpmh_state state,const qcom_rpmh_command*commands,size_t count);
extern int qcom_rpmh_write_async(device*client,qcom_rpmh_state state,const qcom_rpmh_command*commands,size_t count);
extern int qcom_rpmh_write_batch(device *client, qcom_rpmh_state state,
				 const qcom_rpmh_command *commands,
				 const size_t *counts, size_t batches);
extern int qcom_rpmh_flush(device *client);
extern int qcom_rpmh_invalidate(device*client);
extern int qcom_rpmh_trace_bcm(device*client,const char*name,uint32_t address);
extern bool qcom_rpmh_client_dormant(device*client);

#ifdef __cplusplus
}
#endif
#endif
