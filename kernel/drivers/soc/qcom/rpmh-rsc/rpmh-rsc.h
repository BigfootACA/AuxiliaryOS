/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_QCOM_RPMH_RSC_RPMH_RSC_H
#define KERNEL_DRIVERS_SOC_QCOM_RPMH_RSC_RPMH_RSC_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<stdio.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/log.h>
#include<kernel/time/timer.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/qcom/rpmh.h>
#include<kernel/soc/clock.h>
#include<kernel/task/sync.h>
#include<platform.h>

#define RPMH_TCS_TYPE_COUNT       5U
#define RPMH_SLEEP_TCS            0U
#define RPMH_WAKE_TCS             1U
#define RPMH_ACTIVE_TCS           2U
#define RPMH_CONTROL_TCS          3U
#define RPMH_FAST_PATH_TCS        4U
#define RPMH_MAX_TCS              32U
#define RPMH_MAX_CLOCKS           2U
#define RPMH_MAX_TCS_PER_TYPE     3U
#define RPMH_MAX_COMMANDS         16U
#define RPMH_MAX_STATIC_SLOTS     (RPMH_MAX_TCS_PER_TYPE*RPMH_MAX_COMMANDS)
#define RPMH_CACHE_ENTRIES        (RPMH_MAX_STATIC_SLOTS*2U)
#define RPMH_BATCH_ENTRIES        8U

#define RPMH_DRV_ID               0x00U
#define RPMH_DRV_NUM_TCS_MASK     0x3fU
#define RPMH_DRV_NUM_TCS_SHIFT    6U
#define RPMH_DRV_NCPT_MASK        0x1fU
#define RPMH_DRV_NCPT_SHIFT       27U
#define RPMH_TCS_AMC_ENABLE       BIT(16)
#define RPMH_TCS_AMC_TRIGGER      BIT(24)
#define RPMH_CMD_MSGID_LEN        8U
#define RPMH_CMD_MSGID_RESP_REQ   BIT(8)
#define RPMH_CMD_MSGID_WRITE      BIT(16)
#define RPMH_CMD_STATUS_COMPLETE  BIT(16)

typedef struct rpmh_register_layout{
	uint16_t tcs_stride;
	uint16_t command_stride;
	uint16_t solver_config;
	uint16_t parent_child_config;
	uint16_t irq_enable;
	uint16_t irq_status;
	uint16_t irq_clear;
	uint16_t wait_for_completion;
	uint16_t control;
	uint16_t status;
	uint16_t command_enable;
	uint16_t command_msgid;
	uint16_t command_address;
	uint16_t command_data;
	uint16_t command_status;
}rpmh_register_layout;

typedef struct rpmh_tcs_group{
	uint8_t type;
	uint8_t offset;
	uint8_t count;
	uint8_t commands_per_tcs;
	uint64_t slots;
}rpmh_tcs_group;

typedef struct rpmh_cache_entry{
	uint32_t address;
	uint32_t data;
	uint8_t state;
	uint8_t slot;
	bool valid;
	bool batch;
}rpmh_cache_entry;

typedef struct rpmh_batch_entry {
	qcom_rpmh_command commands[RPMH_MAX_COMMANDS];
	uint8_t state;
	uint8_t count;
	bool valid;
	bool sent;
} rpmh_batch_entry;

typedef struct rpmh_rsc{
	device*dev;
	struct rpmh_rsc*owner;
	mutex startup_lock;
	bool started;
	unsigned timeouts;
	of_node drv;
	of_node channel;
	uint8_t*base;
	uint8_t*tcs_base;
	size_t size;
	size_t tcs_size;
	uint8_t driver_id;
	uint8_t major;
	uint8_t minor;
	uint8_t total_tcs;
	// TCS spacing: the layout's, or qcom,tcs-distance
	uint16_t tcs_stride;
	const rpmh_register_layout*registers;
	rpmh_tcs_group groups[RPMH_TCS_TYPE_COUNT];
	rpmh_cache_entry cache[RPMH_CACHE_ENTRIES];
	rpmh_batch_entry batches[RPMH_BATCH_ENTRIES];
	uint32_t tcs_in_use;
	unsigned active_users;
	bool dirty;
	spinlock lock;
	struct rpmh_rsc*next;
	// the further DRVs of the same RSC, allocated by its first one
	struct rpmh_rsc*sibling;
	// the interface clocks of a display or camera RSC, held by its first DRV
	clk*clocks[RPMH_MAX_CLOCKS];
	unsigned clock_count;
	bool registered;
}rpmh_rsc;

extern const rpmh_register_layout rpmh_layout_v2;
extern const rpmh_register_layout rpmh_layout_v3;
extern uint32_t rpmh_read(rpmh_rsc*rsc,size_t offset);
extern int rpmh_tcs_checked_write(rpmh_rsc*rsc,size_t offset,uint32_t value);
extern device_mem*rpmh_resource_by_name(device*dev,const char*name);
extern int rpmh_register_controller(rpmh_rsc*rsc);
extern int rpmh_unregister_controller(rpmh_rsc*rsc);
extern int rpmh_rsc_start(rpmh_rsc*rsc);
extern int rpmh_parse_tcs_config(rpmh_rsc*rsc);
extern rpmh_cache_entry *rpmh_cache_find(rpmh_rsc *rsc,
					 qcom_rpmh_state state,
					 uint32_t address);
extern rpmh_cache_entry *rpmh_cache_alloc(rpmh_rsc *rsc);
extern rpmh_batch_entry *rpmh_batch_alloc(rpmh_rsc *rsc);

#endif
