/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_POWER_REGULATOR_AXP313A_REGULATOR_H
#define KERNEL_DRIVERS_POWER_REGULATOR_AXP313A_REGULATOR_H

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
#include<kernel/core/kernel.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/connections/i2c.h>
#include<kernel/core/irq.h>
#include<kernel/interaction/input/input.h>
#include<kernel/core/reboot.h>
#include<kernel/power/regulator.h>

#define AXP313A_MAX_RAILS          6U
#define AXP313A_OUTPUT_CONTROL     0x10U
#define AXP313A_DCDC1_CONTROL      0x13U
#define AXP313A_DCDC2_CONTROL      0x14U
#define AXP313A_DCDC3_CONTROL      0x15U
#define AXP313A_ALDO1_CONTROL      0x16U
#define AXP313A_DLDO1_CONTROL      0x17U
#define AXP313A_SHUTDOWN_CONTROL   0x1aU
#define AXP313A_IRQ_ENABLE         0x20U
#define AXP313A_IRQ_STATE          0x21U
#define AXP323_DCDC_MODE_CONTROL2  0x22U
#define AXP313A_IRQ_PEK_RISE       BIT(7)
#define AXP313A_IRQ_PEK_FALL       BIT(6)
#define AXP313A_IRQ_PEK_SHORT      BIT(5)
#define AXP313A_IRQ_PEK_LONG       BIT(4)
#define AXP313A_IRQ_PEK_EDGES      (AXP313A_IRQ_PEK_RISE|AXP313A_IRQ_PEK_FALL)
#define AXP313A_IRQ_PEK_EVENTS     (AXP313A_IRQ_PEK_EDGES|AXP313A_IRQ_PEK_SHORT|AXP313A_IRQ_PEK_LONG)
#define AXP313A_IRQ_VALID          0xfdU
#define AXP313A_DCDC_VSEL_MASK     0x7fU
#define AXP313A_LDO_VSEL_MASK      0x1fU

typedef enum axp313a_variant{
	AXP313A_VARIANT=1,
	AXP323_VARIANT,
}axp313a_variant;

typedef struct axp313a_range{
	uint32_t min_uV;
	uint8_t min_sel;
	uint8_t max_sel;
	uint32_t step_uV;
}axp313a_range;

typedef struct axp313a_rail_info{
	const char*name;
	const char*supply;
	const axp313a_range*ranges;
	uint8_t range_count;
	uint8_t voltage_reg;
	uint8_t voltage_mask;
	uint8_t enable_mask;
	uint16_t n_voltages;
	uint32_t fixed_uV;
}axp313a_rail_info;

typedef struct axp313a_data axp313a_data;

typedef struct axp313a_rail{
	axp313a_data*pmic;
	const axp313a_rail_info*info;
	regulator_desc desc;
	regulator_dev*rdev;
}axp313a_rail;

struct axp313a_data{
	i2c_client*client;
	device*dev;
	of_node node;
	axp313a_variant variant;
	mutex lock;
	completion pek_event;
	task*pek_worker;
	input_dev pek_input;
	unsigned pek_irq;
	irq_type pek_irq_type;
	axp313a_rail rails[AXP313A_MAX_RAILS];
	unsigned rail_count;
	bool reboot_registered;
	bool pek_worker_started;
	bool pek_irq_registered;
	bool pek_input_registered;
	bool pek_hw_enabled;
	bool pek_stopping;
	bool pek_pending;
	bool pek_pressed;
};

extern const axp313a_rail_info axp313a_rails[AXP313A_MAX_RAILS];
extern const regulator_ops axp313a_ops;
extern int axp313a_read(axp313a_data*data,uint8_t reg,uint8_t*value);
extern int axp313a_init_irqs(axp313a_data*data);
extern int axp313a_stop_pek(axp313a_data*data);
extern int axp313a_start_pek(axp313a_data*data);
extern int axp313a_register_poweroff(axp313a_data*data);
extern int axp313a_unregister_poweroff(axp313a_data*data);

#endif
