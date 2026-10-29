/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_SOC_QCOM_SPM_H
#define KERNEL_SOC_QCOM_SPM_H

typedef struct device device;

enum pm_sleep_mode{
	PM_SLEEP_MODE_STBY,
	PM_SLEEP_MODE_RET,
	PM_SLEEP_MODE_SPC,
	PM_SLEEP_MODE_PC,
	PM_SLEEP_MODE_NR,
};

extern int qcom_spm_set_low_power_mode(device*dev,enum pm_sleep_mode mode);

#endif
