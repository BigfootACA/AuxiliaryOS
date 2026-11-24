/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Qualcomm TLMM data definitions, adapted from Linux pinctrl-msm.h.
 */

#ifndef _KERNEL_DRIVERS_PINCTRL_QCOM_MSM_H
#define _KERNEL_DRIVERS_PINCTRL_QCOM_MSM_H

#include<defines.h>
#include<assert.h>
#include<stddef.h>
#include<stdint.h>
#include<stdbool.h>

typedef union of_node of_node;

#include<kernel/connections/pinctrl.h>

#define PINFUNCTION_FLAG_GPIO BIT(0)
#define PINFUNCTION_FLAG_DERIVED BIT(1)

struct pingroup{
	const char*name;
	const unsigned*pins;
	size_t npins;
};

struct pinfunction{
	const char*name;
	const char*const*groups;
	size_t ngroups;
	unsigned long flags;
};

#define PINCTRL_PIN(number_,name_) \
	{.number=(number_),.name=(name_)}

#define PINCTRL_PINGROUP(name_,pins_,npins_) \
	(struct pingroup){.name=(name_),.pins=(pins_),.npins=(npins_)}

#define PINCTRL_PINFUNCTION(name_,groups_,ngroups_) \
	(struct pinfunction){.name=(name_),.groups=(groups_),.ngroups=(ngroups_)}

#define PINCTRL_GPIO_PINFUNCTION(name_,groups_,ngroups_) \
	(struct pinfunction){.name=(name_),.groups=(groups_),.ngroups=(ngroups_), \
		.flags=PINFUNCTION_FLAG_GPIO}

#define MSM_PIN_FUNCTION(name_) \
	[msm_mux_##name_]=PINCTRL_PINFUNCTION(#name_,name_##_groups,ARRAY_SIZE(name_##_groups))

#define MSM_GPIO_PIN_FUNCTION(name_) \
	[msm_mux_##name_]=PINCTRL_GPIO_PINFUNCTION(#name_,name_##_groups,ARRAY_SIZE(name_##_groups))

struct msm_pingroup{
	struct pingroup grp;
	const unsigned*funcs;
	unsigned nfuncs;

	uint32_t ctl_reg;
	uint32_t io_reg;
	uint32_t intr_cfg_reg;
	uint32_t intr_status_reg;
	uint32_t intr_target_reg;

	unsigned tile;
	int mux_bit;
	int pull_bit;
	int drv_bit;
	int i2c_pull_bit;
	int od_bit;
	int egpio_enable;
	int egpio_present;
	int oe_bit;
	int in_bit;
	int out_bit;
	int intr_enable_bit;
	int intr_status_bit;
	bool intr_ack_high;
	int intr_wakeup_present_bit;
	int intr_wakeup_enable_bit;
	int intr_target_bit;
	unsigned intr_target_width;
	unsigned intr_target_kpss_val;
	int intr_raw_status_bit;
	int intr_polarity_bit;
	int intr_detection_bit;
	int intr_detection_width;
};

struct msm_gpio_wakeirq_map{
	unsigned gpio;
	unsigned wakeirq;
};

struct msm_function_alias{
	const char*alias;
	const char*function;
};

struct msm_pinctrl_soc_data{
	const pinctrl_pin_desc*pins;
	unsigned npins;
	const struct pinfunction*functions;
	unsigned nfunctions;
	const struct msm_pingroup*groups;
	unsigned ngroups;
	unsigned ngpios;
	bool pull_no_keeper;
	const char*const*tiles;
	unsigned ntiles;
	const int*reserved_gpios;
	const struct msm_gpio_wakeirq_map*wakeirq_map;
	unsigned nwakeirq_map;
	bool wakeirq_dual_edge_errata;
	unsigned gpio_func;
	unsigned egpio_func;
	/* Where the register map starts in a single-tile reg window. */
	uint32_t reg_base;
	/* Names another binding gives a function, beyond its lane and instance suffixes. */
	const struct msm_function_alias*function_aliases;
	unsigned nfunction_aliases;
};

extern const struct msm_pinctrl_soc_data qcom_msm8916_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_msm8998_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_sdm660_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_sdm845_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_sdm845_v2_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_sc7280_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_sc8280xp_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_sc8180x_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_x1e80100_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_glymur_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_mahua_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_milos_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_eliza_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_eliza_downstream_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_maili_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_hawi_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_sm8250_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_sm8150_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_sm8350_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_sm8450_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_sm8550_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_sm8550_downstream_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_sm8550_downstream_pinctrl_v2;
extern const struct msm_pinctrl_soc_data qcom_sm8650_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_sm8650_downstream_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_sm8750_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_sm8750_downstream_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_kaanapali_pinctrl;
extern const struct msm_pinctrl_soc_data qcom_canoe_pinctrl;

#endif
