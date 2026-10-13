/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SOC_QCOM_QCOM_STATS_H
#define KERNEL_DRIVERS_SOC_QCOM_QCOM_STATS_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdarg.h>
#include<stdbool.h>
#include<stdio.h>
#include<stdlib.h>
#include<string.h>
#include<sys/stat.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/time/timer.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/fs/filesystem.h>
#include<kernel/fs/devtmpfs.h>
#include<kernel/soc/qcom/aoss.h>
#include<kernel/soc/qcom/smem.h>
#include<platform.h>

#define QCOM_STATS_CHAR_MAJOR       242U
#define QCOM_STATS_MAX_DEVICES      64U
#define RPM_DYNAMIC_ADDR            0x14U
#define RPM_DYNAMIC_ADDR_MASK       0xffffU
#define STAT_TYPE_OFFSET            0x00U
#define STAT_COUNT_OFFSET           0x04U
#define STAT_LAST_ENTERED_OFFSET    0x08U
#define STAT_LAST_EXITED_OFFSET     0x10U
#define STAT_ACCUMULATED_OFFSET     0x18U
#define STAT_CLIENT_VOTES_OFFSET    0x20U
#define STAT_RECORD_SIZE            0x20U
#define STAT_APPENDED_SIZE          0x10U
#define DDR_STATS_MAGIC             UINT32_C(0xa1157a75)
#define DDR_STATS_MAX_MODES         20U
#define DDR_STATS_MAGIC_OFFSET      0x00U
#define DDR_STATS_COUNT_OFFSET      0x04U
#define DDR_STATS_ENTRIES_OFFSET    0x08U
#define DDR_STATS_ENTRY_SIZE        0x10U

typedef struct qcom_stats_config{
	size_t stats_offset;
	size_t ddr_stats_offset;
	unsigned records;
	bool appended;
	bool dynamic_offset;
	bool subsystem_smem;
}qcom_stats_config;

typedef struct qcom_stats_subsystem{
	const char*name;
	unsigned item;
	unsigned pid;
}qcom_stats_subsystem;

typedef struct qcom_stats{
	device*dev;
	const qcom_stats_config*config;
	uint8_t*base;
	size_t size;
	uint8_t*offset_base;
	size_t offset_size;
	qmp*qmp_handle;
	spinlock lock;
	unsigned users;
	unsigned index;
	char name[48];
	bool index_reserved;
	bool registered;
	bool ready;
	bool removing;
}qcom_stats;

typedef struct qcom_stats_file{
	qcom_stats*stats;
	char*snapshot;
	size_t length;
}qcom_stats_file;

typedef struct stats_builder{
	char*data;
	size_t length;
	size_t capacity;
}stats_builder;

extern const qcom_stats_config rpm_dynamic_config;
extern const qcom_stats_config rpm_dba0_config;
extern const qcom_stats_config rpmh_sdm845_config;
extern const qcom_stats_config rpmh_config;
extern void stats_release_index(unsigned index);
extern int qcom_stats_probe(device*dev);

#endif
