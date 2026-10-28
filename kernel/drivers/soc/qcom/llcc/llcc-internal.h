/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_SOC_QCOM_LLCC_LLCC_INTERNAL_H
#define KERNEL_DRIVERS_SOC_QCOM_LLCC_LLCC_INTERNAL_H

#define TAG "qcom-llcc"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/asm.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/storage/eeprom.h>
#include<kernel/soc/qcom/llcc.h>
#include<platform.h>

typedef uint32_t u32;

typedef struct llcc_slice_config{
	u32 usecase_id;
	u32 slice_id;
	u32 max_cap;
	u32 priority;
	bool fixed_size;
	u32 bonus_ways;
	u32 res_ways;
	u32 cache_mode;
	u32 probe_target_ways;
	bool dis_cap_alloc;
	bool retain_on_pc;
	bool activate_on_init;
	bool write_scid_en;
	bool write_scid_cacheable_en;
	bool stale_en;
	bool stale_cap_en;
	bool mru_uncap_en;
	bool mru_rollover;
	bool alloc_oneway_en;
	bool ovcap_en;
	bool ovcap_prio;
	bool vict_prio;
	u32 parent_slice_id;
}llcc_slice_config;

typedef struct qcom_llcc_config{
	const llcc_slice_config*sct_data;
	const u32*reg_offset;
	const llcc_edac_reg_offset*edac_reg_offset;
	u32 max_cap_shift;
	u32 num_banks;
	/* Total system cache in KiB, zero when unknown. */
	u32 cache_kb;
	int size;
	bool firmware_sct;
	bool skip_llcc_cfg;
	bool no_edac;
	bool irq_configured;
	bool no_broadcast_register;
}qcom_llcc_config;

typedef struct qcom_sct_config{
	const qcom_llcc_config*llcc_config;
	int num_config;
}qcom_sct_config;

enum llcc_reg_offset{
	LLCC_COMMON_HW_INFO,
	LLCC_COMMON_STATUS0,
	LLCC_TRP_ATTR0_CFG,
	LLCC_TRP_ATTR1_CFG,
	LLCC_TRP_ATTR2_CFG,
	LLCC_TRP_ATTR3_CFG,
	LLCC_TRP_SID_DIS_CAP_ALLOC,
	LLCC_TRP_ALGO_STALE_EN,
	LLCC_TRP_ALGO_STALE_CAP_EN,
	LLCC_TRP_ALGO_MRU0,
	LLCC_TRP_ALGO_MRU1,
	LLCC_TRP_ALGO_ALLOC0,
	LLCC_TRP_ALGO_ALLOC1,
	LLCC_TRP_ALGO_ALLOC2,
	LLCC_TRP_ALGO_ALLOC3,
	LLCC_TRP_WRS_EN,
	LLCC_TRP_WRS_CACHEABLE_EN,
};

typedef struct llcc_firmware_slices{
	llcc_slice_config *slices;
	bool *active_on_boot;
	size_t count;
} llcc_firmware_slices;

typedef struct qcom_llcc{
	device*dev;
	const qcom_llcc_config*config;
	const llcc_slice_config*slices;
	llcc_slice_config *firmware_slices;
	llcc_slice_desc*descs;
	size_t num_slices;
	size_t num_banks;
	llcc_mmio_region banks[QCOM_LLCC_MAX_BANKS];
	llcc_mmio_region broadcast;
	llcc_mmio_region broadcast_and;
	qcom_llcc_edac*edac;
	u32 version;
	mutex lock;
	bool registered;
	bool removing;
}qcom_llcc;

extern int llcc_probe(device*dev);
extern int llcc_remove(device*dev);
extern int llcc_sct_import(device *dev, const void *buffer, size_t length,
			   llcc_firmware_slices *result);
extern int llcc_firmware_sct_load(device *dev, llcc_firmware_slices *result);
extern void llcc_firmware_slices_free(llcc_firmware_slices *slices);

#endif
