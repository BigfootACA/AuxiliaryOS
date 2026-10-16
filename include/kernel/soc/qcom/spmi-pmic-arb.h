/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_SOC_QCOM_SPMI_PMIC_ARB_H
#define KERNEL_SOC_QCOM_SPMI_PMIC_ARB_H

#include<stdint.h>

/* The version and features registers a probed arbiter read at its core base. */
extern int qcom_spmi_pmic_arb_identity(uint64_t core,uint32_t*version,uint32_t*features);

#endif
