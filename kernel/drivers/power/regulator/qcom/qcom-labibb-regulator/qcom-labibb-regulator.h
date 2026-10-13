/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_POWER_REGULATOR_QCOM_QCOM_LABIBB_REGULATOR_QCOM_LABIBB_REGULATOR_H
#define KERNEL_DRIVERS_POWER_REGULATOR_QCOM_QCOM_LABIBB_REGULATOR_QCOM_LABIBB_REGULATOR_H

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
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/core/irq.h>
#include<kernel/soc/spmi.h>
#include<kernel/power/regulator.h>

#define REG_PERPH_TYPE                    0x04U
#define QCOM_LAB_TYPE                     0x24U
#define QCOM_IBB_TYPE                     0x20U
#define PMI8998_LAB_REG_BASE              0xde00U
#define PMI8998_IBB_REG_BASE              0xdc00U
#define REG_LABIBB_STATUS1                0x08U
#define LABIBB_STATUS1_SC                 BIT(6)
#define LABIBB_STATUS1_VREG_OK            BIT(7)
#define REG_LABIBB_INT_SET_TYPE           0x11U
#define REG_LABIBB_INT_POLARITY_HIGH      0x12U
#define REG_LABIBB_INT_POLARITY_LOW       0x13U
#define REG_LABIBB_INT_LATCHED_CLR        0x14U
#define REG_LABIBB_INT_EN_SET             0x15U
#define REG_LABIBB_INT_EN_CLR             0x16U
#define LABIBB_INT_VREG_OK                BIT(0)
#define REG_LABIBB_VOLTAGE                0x41U
#define LABIBB_VOLTAGE_OVERRIDE_EN        BIT(7)
#define LAB_VOLTAGE_SET_MASK              0x0fU
#define IBB_VOLTAGE_SET_MASK              0x3fU
#define REG_LABIBB_ENABLE_CTL             0x46U
#define LABIBB_CONTROL_ENABLE             BIT(7)
#define LAB_ENABLE_CTL_MASK               BIT(7)
#define IBB_ENABLE_CTL_MASK               (BIT(7)|BIT(6))
#define REG_LABIBB_PD_CTL                 0x47U
#define LAB_PD_CTL_MASK                   0x03U
#define IBB_PD_CTL_MASK                   (BIT(0)|BIT(7))
#define LAB_PD_CTL_STRONG_PULL            BIT(0)
#define IBB_PD_CTL_HALF_STRENGTH          BIT(0)
#define IBB_PD_CTL_EN                     BIT(7)
#define REG_LABIBB_CURRENT_LIMIT          0x4bU
#define LAB_CURRENT_LIMIT_MASK            0x07U
#define IBB_CURRENT_LIMIT_MASK            0x1fU
#define LAB_CURRENT_LIMIT_OVERRIDE_EN     BIT(3)
#define LABIBB_CURRENT_LIMIT_EN           BIT(7)
#define REG_IBB_PWRUP_PWRDN_CTL_1         0x58U
#define IBB_CTL_1_DISCHARGE_EN            BIT(2)
#define REG_LABIBB_SOFT_START_CTL         0x5fU
#define REG_LABIBB_SEC_ACCESS             0xd0U
#define LABIBB_SEC_UNLOCK_CODE            0xa5U
#define LABIBB_RAIL_COUNT                 2U
#define LABIBB_IRQ_SC                     0U
#define LABIBB_IRQ_OCP                    1U
#define LABIBB_IRQ_COUNT                  2U
#define LABIBB_EVENT_SC                   BIT(0)
#define LABIBB_EVENT_LAB_OCP              BIT(1)
#define LABIBB_EVENT_IBB_OCP              BIT(2)
#define LABIBB_ENABLE_POLL_US             1000U
#define LAB_ENABLE_TIME_US                2000U
#define IBB_ENABLE_TIME_US                10000U
#define LABIBB_OFF_ON_DELAY_US            1000U
#define LABIBB_SC_RECOVERY_MS             250U
#define LABIBB_OCP_RECOVERY_MS            500U
#define LABIBB_MAX_SC_COUNT               3U
#define LABIBB_MAX_OCP_COUNT              4U

typedef struct labibb_info{
	const char*name;
	uint16_t base;
	uint8_t type;
	uint8_t enable_mask;
	uint8_t vsel_mask;
	uint8_t current_mask;
	uint32_t min_uv;
	uint32_t step_uv;
	unsigned voltages;
	unsigned enable_time_us;
	uint32_t current_min_ua;
	uint32_t current_step_ua;
	unsigned current_selectors;
	uint8_t current_override;
}labibb_info;

typedef struct qcom_labibb qcom_labibb;

typedef struct labibb_rail{
	qcom_labibb*chip;
	const labibb_info*info;
	of_node node;
	uint16_t base;
	regulator_desc desc;
	regulator_dev*rdev;
	unsigned irq[LABIBB_IRQ_COUNT];
	bool irq_registered[LABIBB_IRQ_COUNT];
	bool ocp_configured;
	bool requested_enabled;
}labibb_rail;

struct qcom_labibb{
	device*dev;
	spmi_device spmi;
	labibb_rail rails[LABIBB_RAIL_COUNT];
	regulator_dev*rdevs[LABIBB_RAIL_COUNT];
	mutex io_lock;
	spinlock event_lock;
	wait_queue event_wait;
	task*worker;
	uint32_t pending_events;
	bool downstream_binding;
	bool stopping;
};

extern const labibb_info labibb_infos[LABIBB_RAIL_COUNT];
extern const regulator_ops labibb_ops;
extern int labibb_update_rail(labibb_rail*rail,unsigned offset,uint8_t mask,uint8_t value);
extern bool labibb_property(of_node*node,const char*name);
extern int labibb_enable_locked(labibb_rail*rail);
extern int labibb_configure_rail(labibb_rail*rail);
extern int labibb_check_sc(qcom_labibb*chip);
extern int labibb_check_ocp(labibb_rail*rail);
extern int labibb_ocp_hw(labibb_rail*rail,bool enable);
extern bool labibb_stopping(qcom_labibb*chip);
extern void labibb_enable_sc_irqs(qcom_labibb*chip);

#endif
