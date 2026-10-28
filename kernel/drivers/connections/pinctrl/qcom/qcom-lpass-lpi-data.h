/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _QCOM_LPASS_LPI_DATA_H
#define _QCOM_LPASS_LPI_DATA_H

#include<defines.h>
#include<assert.h>
#include<limits.h>
#include<stdint.h>
#include<stdbool.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/connections/pinctrl.h>

#define LPI_NO_SLEW                             (-1)
#define LPI_FLAG_SLEW_RATE_SAME_REG             BIT(0)
#define LPI_FLAG_USE_PREDEFINED_PIN_OFFSET       BIT(1)
#define LPI_MUX__                                UINT_MAX

typedef struct lpi_group{
	unsigned pin;
	int slew_offset;
	unsigned functions[5];
	unsigned pin_offset;
}lpi_group;

typedef struct lpi_function{
	unsigned selector;
	const char*name;
	const char*const*groups;
	unsigned num_groups;
}lpi_function;

typedef struct lpi_variant{
	const pinctrl_pin_desc*pins;
	unsigned num_pins;
	const lpi_group*groups;
	unsigned num_groups;
	const lpi_function*functions;
	unsigned num_functions;
	unsigned flags;
}lpi_variant;

#define PINCTRL_PIN(number_,name_) { .number=(number_),.name=(name_) }

#define LPI_PINGROUP(id_,slew_,f1_,f2_,f3_,f4_) { \
	.pin=(id_), \
	.slew_offset=(slew_), \
	.functions={ \
		LPI_MUX_gpio,LPI_MUX_##f1_,LPI_MUX_##f2_, \
		LPI_MUX_##f3_,LPI_MUX_##f4_ \
	}, \
	.pin_offset=0 \
}

#define LPI_PINGROUP_OFFSET(id_,slew_,f1_,f2_,f3_,f4_,offset_) { \
	.pin=(id_), \
	.slew_offset=(slew_), \
	.functions={ \
		LPI_MUX_gpio,LPI_MUX_##f1_,LPI_MUX_##f2_, \
		LPI_MUX_##f3_,LPI_MUX_##f4_ \
	}, \
	.pin_offset=(offset_) \
}

#define LPI_FUNCTION(fname_) [LPI_MUX_##fname_] = { \
	.selector=LPI_MUX_##fname_, \
	.name=#fname_, \
	.groups=fname_##_groups, \
	.num_groups=ARRAY_SIZE(fname_##_groups) \
}

extern const lpi_variant qcom_lpass_lpi_milos_variant;
extern const lpi_variant qcom_lpass_lpi_sdm660_variant;
extern const lpi_variant qcom_lpass_lpi_sdm670_variant;
extern const lpi_variant qcom_lpass_lpi_sm4250_variant;
extern const lpi_variant qcom_lpass_lpi_sm6115_variant;
extern const lpi_variant qcom_lpass_lpi_sm8250_variant;
extern const lpi_variant qcom_lpass_lpi_sm8450_variant;
extern const lpi_variant qcom_lpass_lpi_sm8550_variant;
extern const lpi_variant qcom_lpass_lpi_sm8650_variant;
extern const lpi_variant sc7280_variant;
extern const lpi_variant sc8280xp_variant;

#endif
