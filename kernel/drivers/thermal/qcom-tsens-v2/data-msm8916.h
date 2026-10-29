/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_THERMAL_QCOM_TSENS_V2_DATA_MSM8916_H
#define KERNEL_DRIVERS_THERMAL_QCOM_TSENS_V2_DATA_MSM8916_H

#include"tsens.h"

#define TSENS_8916_CALIB_SHIFT 3U

static const tsens_legacy_format tsens_8916_legacy={
	.base_len=7,
	.base_shift=3,
	.sp_len=5,
	.mode={.index=0,.shift=29},
	.invalid={.index=0,.shift=31},
	.base={{.index=0,.shift=0},{.index=1,.shift=25}},
	.sp={
		{{.index=0,.shift=7},{.index=0,.shift=12}},
		{{.index=0,.shift=17},{.index=0,.shift=22}},
		{{.index=0,.shift=27},{.index=1,.shift=0}},
		{{.index=1,.shift=5},{.index=1,.shift=10}},
		{{.index=1,.shift=15},{.index=1,.shift=20}},
	},
};

#endif
