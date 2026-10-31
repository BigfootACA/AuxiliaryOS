/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PINCTRL_SUNXI_SUNXI_PINCTRL_H
#define KERNEL_DRIVERS_CONNECTIONS_PINCTRL_SUNXI_SUNXI_PINCTRL_H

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
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/connections/gpio.h>
#include<kernel/core/irq.h>
#include<kernel/core/log.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/power/regulator.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<platform.h>

#define SUNXI_MAX_GROUPS 256
#define SUNXI_MAX_GROUP_PINS 32
#define SUNXI_MAX_BANKS 11
#define SUNXI_MAX_IRQ_BANKS 8
#define SUNXI_DT_MAX_PINS 1024U
#define SUNXI_DT_MAX_IRQS 512U
#define SUNXI_DT_MAX_FUNCTIONS 128U
#define SUNXI_BANK_SIZE 0x24U
#define SUNXI_MUX 0x00
#define SUNXI_DATA 0x10
#define SUNXI_DLEVEL 0x14
#define SUNXI_PULL 0x1c
#define SUNXI_IRQ_CFG 0x200U
#define SUNXI_IRQ_CTRL 0x210U
#define SUNXI_IRQ_STATUS 0x214U
#define SUNXI_IRQ_DEBOUNCE 0x218U
#define SUNXI_IRQ_BANK_SIZE 0x20U
#define SUNXI_IRQS_PER_BANK 32U
#define SUNXI_IRQ_EDGE_RISING 0U
#define SUNXI_IRQ_EDGE_FALLING 1U
#define SUNXI_IRQ_LEVEL_HIGH 2U
#define SUNXI_IRQ_LEVEL_LOW 3U
#define SUNXI_IRQ_EDGE_BOTH 4U
#define SUNXI_POW_MODE_SEL 0x340U
#define SUNXI_POW_MODE_CTL 0x344U

typedef enum sunxi_io_bias{
	SUNXI_IO_BIAS_NONE,
	SUNXI_IO_BIAS_POW_MODE_CTL,
}sunxi_io_bias;

typedef struct sunxi_mux_entry{
	uint16_t pin;
	uint8_t mux;
	const char*function;
}sunxi_mux_entry;

typedef struct sunxi_mux_table{
	const sunxi_mux_entry*entries;
	size_t count;
}sunxi_mux_table;

typedef struct sunxi_irq_entry{
	uint16_t pin;
	uint8_t bank;
	uint8_t line;
	uint8_t mux;
}sunxi_irq_entry;

typedef struct sunxi_soc_data{
	int(*prepare)(struct sunxi_soc_data*soc);
	const sunxi_mux_entry*mux;
	size_t mux_count;
	const sunxi_mux_table*mux_tables;
	size_t mux_table_count;
	const char*const*functions;
	unsigned function_count;
	const uint32_t*valid;
	unsigned banks;
	unsigned base_bank;
	const sunxi_irq_entry*irq;
	size_t irq_count;
	const uint8_t*irq_bank_map;
	unsigned irq_banks;
	bool irq_read_needs_mux;
	sunxi_io_bias io_bias;
}sunxi_soc_data;

/* Storage for one pin table parsed from an internal data blob. */
typedef struct sunxi_pinctrl_dt_storage{
	sunxi_mux_entry mux[SUNXI_DT_MAX_PINS];
	sunxi_irq_entry irq[SUNXI_DT_MAX_IRQS];
	const char*functions[SUNXI_DT_MAX_FUNCTIONS];
	uint32_t valid[SUNXI_MAX_BANKS];
	uint8_t irq_map[SUNXI_MAX_IRQ_BANKS];
}sunxi_pinctrl_dt_storage;

/* kernel/drivers/connections/pinctrl/sunxi/sunxi-pinctrl/sunxi-pinctrl-dt.c */
extern int sunxi_pinctrl_dt_load(const void*blob,size_t size,
	sunxi_soc_data*soc,sunxi_pinctrl_dt_storage*storage,const char*name);

struct sunxi_pinctrl_data;

typedef struct sunxi_irq_parent{
	struct sunxi_pinctrl_data*controller;
	unsigned bank;
	unsigned irq;
	bool registered;
}sunxi_irq_parent;

typedef struct sunxi_pinctrl_data{
	device*dev;
	uintn_t base;
	clk*clock;
	const sunxi_soc_data*soc;
	unsigned banks;
	spinlock lock;
	mutex supply_lock;
	regulator*supplies[SUNXI_MAX_BANKS];
	bool supply_checked[SUNXI_MAX_BANKS];
	irq_chip irqchip;
	irq_domain*domain;
	sunxi_irq_parent irq_parent[SUNXI_MAX_IRQ_BANKS];
	gpio_chip chip;
	pinctrl_dev*pctldev;
	pinctrl_desc desc;
	pinctrl_pin_desc pins[SUNXI_MAX_BANKS*32];
	char pin_names[SUNXI_MAX_BANKS*32][8];
	unsigned group_pins[SUNXI_MAX_GROUPS][SUNXI_MAX_GROUP_PINS];
	unsigned group_count;
	unsigned group_sizes[SUNXI_MAX_GROUPS];
	char group_names[SUNXI_MAX_GROUPS][64];
	const char*group_name_ptrs[SUNXI_MAX_GROUPS];
}sunxi_pinctrl_data;

extern const sunxi_soc_data sun8i_h3_data;
extern const sunxi_soc_data sun8i_h3_r_data;
extern sunxi_soc_data sun50i_h616_data;
extern const sunxi_soc_data sun50i_h616_r_data;
extern const sunxi_soc_data suniv_f1c100s_data;

extern uint32_t sunxi_read(sunxi_pinctrl_data*d,unsigned off);
extern void sunxi_write(sunxi_pinctrl_data*d,unsigned off,uint32_t value);
extern unsigned sunxi_bank(unsigned offset);
extern unsigned sunxi_pin(unsigned offset);
extern unsigned sunxi_irq_hw_bank(const sunxi_pinctrl_data*d,unsigned bank);
extern unsigned sunxi_irq_cfg_reg(const sunxi_pinctrl_data*d,unsigned hwirq);
extern unsigned sunxi_irq_ctrl_reg(const sunxi_pinctrl_data*d,unsigned bank);
extern unsigned sunxi_irq_status_reg(const sunxi_pinctrl_data*d,unsigned bank);
extern bool sunxi_pin_valid(const sunxi_pinctrl_data*d,unsigned offset);
extern const sunxi_irq_entry*sunxi_irq_by_pin(const sunxi_pinctrl_data*d,unsigned pin);
extern const sunxi_irq_entry*sunxi_irq_by_hwirq(const sunxi_pinctrl_data*d,unsigned hwirq);
extern int sunxi_mux_lookup(const sunxi_pinctrl_data*d,unsigned pin,const char*function,unsigned*mux);
extern uint32_t sunxi_mux_read(sunxi_pinctrl_data*d,unsigned offset);
extern void sunxi_mux_write_locked(sunxi_pinctrl_data*d,unsigned offset,unsigned mux);
extern void sunxi_mux_write(sunxi_pinctrl_data*d,unsigned offset,unsigned mux);
extern int sunxi_set_io_bias(sunxi_pinctrl_data*d,unsigned bank,regulator*supply);
extern int sunxi_supply_enable(sunxi_pinctrl_data*d,unsigned bank);
extern int sunxi_supply_scan(sunxi_pinctrl_data*d);
extern int sunxi_supply_release(sunxi_pinctrl_data*d);
extern int sunxi_setup_debounce(sunxi_pinctrl_data*d);
extern int sunxi_gpio_request(gpio_chip*chip,unsigned offset);
extern void sunxi_gpio_free(gpio_chip*chip,unsigned offset);
extern int sunxi_gpio_direction(gpio_chip*chip,unsigned offset);
extern int sunxi_gpio_input(gpio_chip*chip,unsigned offset);
extern int sunxi_gpio_output(gpio_chip*chip,unsigned offset,bool value);
extern int sunxi_gpio_get(gpio_chip*chip,unsigned offset);
extern int sunxi_gpio_set(gpio_chip*chip,unsigned offset,bool value);

extern const gpio_ops sunxi_gpio_ops;
extern const pinctrl_ops sunxi_pinctrl_ops;
extern void sunxi_irq_disable(irq_data*data);
extern void sunxi_irq_enable(irq_data*data);
extern void sunxi_irq_eoi(irq_data*data,uint64_t token);
extern int sunxi_irq_set_type(irq_data*data,irq_type type);
extern const irq_domain_ops sunxi_irq_domain_ops;
extern bool sunxi_irq_cascade(unsigned irq,void*arg);
extern int sunxi_soc_validate(sunxi_pinctrl_data*d,uint64_t length);
extern int sunxi_irq_release(sunxi_pinctrl_data*d);
extern int sunxi_parse_groups(sunxi_pinctrl_data*d,device*dev);

#endif
