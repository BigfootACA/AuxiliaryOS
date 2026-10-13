/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef _ROCKCHIP_GPIO_H
#define _ROCKCHIP_GPIO_H

#include<defines.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/irq.h>
#include<kernel/core/driver.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/soc/clock.h>

#define RK_GPIO_LINES 32U

typedef struct rk_gpio_regs{
	uint16_t port_dr;
	uint16_t port_ddr;
	uint16_t int_en;
	uint16_t int_mask;
	uint16_t int_type;
	uint16_t int_polarity;
	uint16_t int_bothedge;
	uint16_t int_status;
	uint16_t debounce;
	uint16_t dbclk_div_en;
	uint16_t dbclk_div_con;
	uint16_t port_eoi;
	uint16_t ext_port;
	uint16_t version_id;
}rk_gpio_regs;

typedef struct rk_gpio{
	device*dev;
	uint8_t*base;
	const rk_gpio_regs*regs;
	spinlock lock;
	clk*pclk;
	clk*dbclk;
	pinctrl_dev*pinctrl;
	unsigned pin_base;
	int gpio_base;
	uint32_t toggle_edge;
	bool v2;
	bool has_pin_range;
	gpio_chip gpio;
	irq_chip irqchip;
	irq_domain*domain;
	unsigned parent_irq;
	bool parent_registered;
}rk_gpio;

extern uint32_t rk_gpio_read(rk_gpio*bank,unsigned reg);
extern void rk_gpio_write(rk_gpio*bank,unsigned reg,uint32_t value);
extern unsigned rk_gpio_read_bit(rk_gpio*bank,unsigned reg,unsigned bit);
extern void rk_gpio_write_bit(rk_gpio*bank,unsigned reg,unsigned bit,bool value);
extern int rk_gpio_irq_setup(rk_gpio*bank);
extern void rk_gpio_irq_release(rk_gpio*bank);

#endif
