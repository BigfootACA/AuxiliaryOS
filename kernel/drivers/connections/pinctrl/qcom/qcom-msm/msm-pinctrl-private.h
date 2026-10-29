/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_CONNECTIONS_PINCTRL_QCOM_QCOM_MSM_PINCTRL_PRIVATE_H
#define KERNEL_DRIVERS_CONNECTIONS_PINCTRL_QCOM_QCOM_MSM_PINCTRL_PRIVATE_H

#define TAG "pinctrl-qcom-msm"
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
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/spinlock.h>
#include<kernel/core/irq.h>
#include<kernel/connections/gpio.h>
#include<kernel/connections/pinctrl.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<platform.h>
#include"../qcom-msm.h"

#define MSM_TLMM_MAX_GPIOS 512U
#define MSM_TLMM_MAX_TILES 4U
#define MSM_NO_PULL         0U
#define MSM_PULL_DOWN       1U
#define MSM_KEEPER          2U
#define MSM_PULL_UP         3U

typedef struct msm_pinctrl{
	device*dev;
	const struct msm_pinctrl_soc_data*soc;
	struct pinfunction*derived_functions;
	uint8_t*bases[MSM_TLMM_MAX_TILES];
	size_t sizes[MSM_TLMM_MAX_TILES];
	unsigned nbases;
	spinlock lock;
	pinctrl_dev*pctldev;
	pinctrl_desc desc;
	gpio_chip gpio;
	irq_chip irqchip;
	irq_domain*domain;
	irq_domain*summary_parent_domain;
	irq_domain*wakeup_domain;
	unsigned summary_irq;
	unsigned summary_users;
	bool summary_registered;
	bool reserved[MSM_TLMM_MAX_GPIOS];
	bool irq_active[MSM_TLMM_MAX_GPIOS];
	bool irq_summary_enabled[MSM_TLMM_MAX_GPIOS];
	bool irq_direct[MSM_TLMM_MAX_GPIOS];
	bool irq_dual_edge[MSM_TLMM_MAX_GPIOS];
	bool irq_wakeup_owned[MSM_TLMM_MAX_GPIOS];
	bool irq_masked_for_mux[MSM_TLMM_MAX_GPIOS];
	bool ever_gpio[MSM_TLMM_MAX_GPIOS];
}msm_pinctrl;

typedef struct msm_dt_config{
	int pull;
	int drive;
	int direction;
}msm_dt_config;

extern int msm_parse_dt_config(of_node*node,msm_dt_config*config);

extern bool msm_reg_fits(const msm_pinctrl*p,const struct msm_pingroup*g,uint32_t reg);
extern uint32_t msm_read(msm_pinctrl*p,const struct msm_pingroup*g,uint32_t reg);
extern void msm_write(msm_pinctrl*p,const struct msm_pingroup*g,uint32_t reg,uint32_t value);
extern uint32_t msm_intr_target_reg(const struct msm_pingroup*g);
extern bool msm_irq_capable(const struct msm_pingroup*g);
extern bool msm_gpio_valid(msm_pinctrl*p,unsigned pin);
extern int msm_group_by_name(msm_pinctrl*p,const char*name,unsigned*out);
extern int msm_group_by_pin(msm_pinctrl*p,unsigned pin,unsigned*out);
extern int msm_function_by_name(msm_pinctrl*p,const char*name,unsigned*out);
extern int msm_mux_position(const struct msm_pingroup*g,unsigned function,unsigned*position);
extern unsigned msm_mux_mask(unsigned nfuncs);
extern void msm_ack_irq_locked(msm_pinctrl*p,const struct msm_pingroup*g);
extern irq_data*msm_irq_data_for_pin(msm_pinctrl*p,unsigned pin);
extern void msm_irq_enable_line(msm_pinctrl*p,irq_data*data);
extern void msm_irq_disable_line(msm_pinctrl*p,irq_data*data);
extern void msm_gpio_irq_enable(irq_data*data);
extern void msm_gpio_irq_disable(irq_data*data);
extern void msm_gpio_irq_eoi(irq_data*data,uint64_t token);
extern int msm_gpio_irq_set_type(irq_data*data,irq_type type);
extern int msm_gpio_irq_set_affinity(irq_data*data,uint64_t cpu_mask);
extern int msm_irq_translate(irq_domain*domain,const irq_fwspec*spec,uint64_t*hwirq,irq_type*type);
extern const struct msm_gpio_wakeirq_map*msm_wake_map(msm_pinctrl*p,unsigned pin);
extern int msm_wakeup_transfer_acquire(msm_pinctrl*p,unsigned pin);
extern void msm_wakeup_transfer_release(msm_pinctrl*p,unsigned pin);
extern int msm_gpio_direction_input_raw(msm_pinctrl*p,unsigned pin);

extern int msm_irq_map(irq_domain*domain,irq_data*data);
extern void msm_irq_unmap(irq_domain*domain,irq_data*data);
extern bool msm_irq_cascade(unsigned irq,void*arg);
extern int msm_set_mux_position(msm_pinctrl*p,unsigned group,unsigned position);
extern int msm_set_mux_selector(msm_pinctrl*p,unsigned function,unsigned group);
extern int msm_set_output(msm_pinctrl*p,const struct msm_pingroup*g,bool value,bool enable);
extern int msm_set_oe(msm_pinctrl*p,const struct msm_pingroup*g,bool enable);
extern int msm_config_group(msm_pinctrl*p,unsigned group,enum pin_config_param param,uint32_t argument);
extern int msm_get_groups_count(pinctrl_dev*pctldev);
extern const char*msm_get_group_name(pinctrl_dev*pctldev,unsigned selector);
extern int msm_get_group_pins(pinctrl_dev*pctldev,unsigned selector,const unsigned**pins,unsigned*num_pins);
extern int msm_get_functions_count(pinctrl_dev*pctldev);
extern const char*msm_get_function_name(pinctrl_dev*pctldev,unsigned selector);
extern int msm_get_function_groups(pinctrl_dev*pctldev,unsigned selector,const char*const**groups,unsigned*num_groups);
extern int msm_build_derived_functions(msm_pinctrl*p);
extern int msm_pinctrl_set_mux(pinctrl_dev*pctldev,unsigned function,unsigned group);
extern int msm_pinctrl_gpio_request(pinctrl_dev*pctldev,unsigned pin);
extern int msm_pinctrl_gpio_direction(pinctrl_dev*pctldev,unsigned pin,bool input);
extern int msm_pinctrl_pin_config(pinctrl_dev*pctldev,unsigned pin,enum pin_config_param param,uint32_t argument);
extern int msm_pinctrl_group_config(pinctrl_dev*pctldev,unsigned group,enum pin_config_param param,uint32_t argument);
extern int msm_apply_dt_leaf(msm_pinctrl*p,of_node*node);
extern const irq_domain_ops msm_irq_domain_ops;

#endif
