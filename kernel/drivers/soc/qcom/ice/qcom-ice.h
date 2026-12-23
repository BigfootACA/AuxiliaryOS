/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SOC_QCOM_ICE_QCOM_ICE_H
#define KERNEL_DRIVERS_SOC_QCOM_ICE_QCOM_ICE_H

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
#include<value.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/kernel.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/time/timer.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/cmdline.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/storage/block.h>
#include<kernel/soc/qcom/ice.h>
#include<kernel/soc/qcom/scm.h>
#include<platform.h>

#define QCOM_ICE_HWKM_V1                    1U
#define QCOM_ICE_HWKM_V2                    2U
#define QCOM_ICE_HWKM_WRAPPED_KEY_SIZE_V1   68U
#define QCOM_ICE_HWKM_WRAPPED_KEY_SIZE_V2   100U

#define QCOM_ICE_REG_CONTROL                0x0000U
#define QCOM_ICE_LEGACY_MODE_ENABLED        BIT(0)
#define QCOM_ICE_REG_VERSION                0x0008U
#define QCOM_ICE_REG_FUSE_SETTING           0x0010U
#define QCOM_ICE_FUSE_SETTING_MASK          BIT(0)
#define QCOM_ICE_FORCE_HW_KEY0_MASK         BIT(1)
#define QCOM_ICE_FORCE_HW_KEY1_MASK         BIT(2)
#define QCOM_ICE_REG_BIST_STATUS            0x0070U
#define QCOM_ICE_BIST_STATUS_MASK           (UINT32_C(0xf)<<28)
#define QCOM_ICE_REG_ADVANCED_CONTROL       0x1000U
#define QCOM_ICE_LOW_POWER_ENABLE           0x00007000U
#define QCOM_ICE_OPTIMIZATION_ENABLE        0x0d807100U

#define QCOM_ICE_REG_CRYPTOCFG_BASE         0x4040U
#define QCOM_ICE_REG_CRYPTOCFG_SIZE         0x0080U
#define QCOM_ICE_REG_CRYPTOCFG(slot) (QCOM_ICE_REG_CRYPTOCFG_BASE+(size_t)QCOM_ICE_REG_CRYPTOCFG_SIZE*(slot))
#define QCOM_ICE_HWKM_CFG_ENABLE            BIT(31)
#define QCOM_ICE_HWKM_CFG_AES_256_XTS       (3U<<8)

#define QCOM_ICE_HWKM_OFFSET                0x8000U
#define QCOM_ICE_REG_HWKM_VERSION           QCOM_ICE_HWKM_OFFSET
#define QCOM_ICE_REG_HWKM_TZ_KM_CTL         (QCOM_ICE_HWKM_OFFSET+0x1000U)
#define QCOM_ICE_HWKM_DISABLE_CRC_CHECKS    (BIT(1)|BIT(2))
#define QCOM_ICE_HWKM_V1_LEGACY_MODE        BIT(5)
#define QCOM_ICE_REG_HWKM_TZ_KM_STATUS      (QCOM_ICE_HWKM_OFFSET+0x1004U)
#define QCOM_ICE_HWKM_KT_CLEAR_DONE         BIT(0)
#define QCOM_ICE_HWKM_BOOT_LIST0_DONE       BIT(1)
#define QCOM_ICE_HWKM_BOOT_LIST1_DONE       BIT(2)
#define QCOM_ICE_HWKM_CRYPTO_BIST_DONE(v)   ((v)==QCOM_ICE_HWKM_V1?BIT(14):BIT(7))
#define QCOM_ICE_HWKM_BIST_DONE(v)          ((v)==QCOM_ICE_HWKM_V1?BIT(16):BIT(9))
#define QCOM_ICE_REG_HWKM_IRQ_STATUS        (QCOM_ICE_HWKM_OFFSET+0x2008U)
#define QCOM_ICE_HWKM_CLEAR_RESPONSE_FIFO   BIT(3)
#define QCOM_ICE_REG_HWKM_BBAC0             (QCOM_ICE_HWKM_OFFSET+0x5000U)
#define QCOM_ICE_REG_HWKM_BBAC_COUNT        5U
#define QCOM_ICE_HWKM_MIN_LENGTH            (QCOM_ICE_REG_HWKM_BBAC0+QCOM_ICE_REG_HWKM_BBAC_COUNT*sizeof(uint32_t))
#define QCOM_ICE_BIST_TIMEOUT_US            5000U
#define QCOM_ICE_BIST_POLL_US               50U

typedef struct qcom_ice_wrapped_ops{
	/* Called with state_lock held: never call back into ICE, the storage host or its profile. */
	int(*set)(void*data,uint32_t index,const uint8_t*key,size_t size,bool*retained);
	int(*clear)(void*data,uint32_t index);
}qcom_ice_wrapped_ops;

struct qcom_ice{
	device*dev;
	uint8_t*base;
	size_t length;
	clk**clocks;
	unsigned clock_count;
	spinlock lock;
	/* Leaf lock: the clock and HWKM state, held until a slot that relied on it is written. */
	mutex state_lock;
	unsigned users;
	uint8_t hwkm_version;
	uint32_t hwkm_ip_version;
	const qcom_ice_wrapped_ops*wrapped_ops;
	void*wrapped_data;
	bool provider;
	bool ready;
	bool removing;
	bool clocks_enabled;
	bool hardware_supported;
	bool key_programming_available;
	bool use_hwkm;
	bool hwkm_initialized;
	bool wrapped_retained;
};

extern const qcom_ice_wrapped_ops qcom_ice_wrapped_native_ops;

extern void qcom_ice_secure_clear(void*buffer,size_t size);
extern device_mem*qcom_ice_named_resource(device*dev,const char*name);
extern int qcom_ice_get_clocks(qcom_ice*ice);
extern void qcom_ice_put_clocks(qcom_ice*ice);
extern int qcom_ice_check_supported(qcom_ice*ice);
extern int qcom_ice_get_reference(qcom_ice*ice);
extern int qcom_ice_translate_slot(const qcom_ice*ice,unsigned slot,uint32_t*translated);
extern int qcom_ice_disable_slot(qcom_ice*ice,unsigned slot);

#endif
