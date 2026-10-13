/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef INCLUDE_KERNEL_SOC_QCOM_PMIC_H
#define INCLUDE_KERNEL_SOC_QCOM_PMIC_H

#include<stdbool.h>

#define COMMON_SUBTYPE          0x00U
#define PM8941_SUBTYPE          0x01U
#define PM8841_SUBTYPE          0x02U
#define PM8019_SUBTYPE          0x03U
#define PM8226_SUBTYPE          0x04U
#define PM8110_SUBTYPE          0x05U
#define PMA8084_SUBTYPE         0x06U
#define PMI8962_SUBTYPE         0x07U
#define PMD9635_SUBTYPE         0x08U
#define PM8994_SUBTYPE          0x09U
#define PMI8994_SUBTYPE         0x0aU
#define PM8916_SUBTYPE          0x0bU
#define PM8004_SUBTYPE          0x0cU
#define PM8909_SUBTYPE          0x0dU
#define PM8028_SUBTYPE          0x0eU
#define PM8901_SUBTYPE          0x0fU
#define PM8950_SUBTYPE          0x10U
#define PMI8950_SUBTYPE         0x11U
#define PMK8001_SUBTYPE         0x12U
#define PMI8996_SUBTYPE         0x13U
#define PM8998_SUBTYPE          0x14U
#define PMI8998_SUBTYPE         0x15U
#define PM8005_SUBTYPE          0x18U
#define PM8937_SUBTYPE          0x19U
#define PM660L_SUBTYPE          0x1aU
#define PM660_SUBTYPE           0x1bU
#define PM8150_SUBTYPE          0x1eU
#define PM8150L_SUBTYPE         0x1fU
#define PM8150B_SUBTYPE         0x20U
#define PMK8002_SUBTYPE         0x21U
#define PM8009_SUBTYPE          0x24U
#define PMI632_SUBTYPE          0x25U
#define PM8150C_SUBTYPE         0x26U
#define PM6150_SUBTYPE          0x28U
#define SMB2351_SUBTYPE         0x29U
#define PM8008_SUBTYPE          0x2cU
#define PM6125_SUBTYPE          0x2dU
#define PM7250B_SUBTYPE         0x2eU
#define PMK8350_SUBTYPE         0x2fU
#define PMR735B_SUBTYPE         0x34U
#define PM6350_SUBTYPE          0x36U
#define PM4125_SUBTYPE          0x37U
#define PMM8650AU_SUBTYPE       0x4eU
#define PMM8650AU_PSAIL_SUBTYPE 0x4fU

#define PMI8998_FAB_ID_SMIC 0x11U
#define PMI8998_FAB_ID_GF   0x30U

#define PM660_FAB_ID_GF   0x0U
#define PM660_FAB_ID_TSMC 0x2U
#define PM660_FAB_ID_MX   0x3U

typedef struct device device;

typedef struct qcom_spmi_pmic{
	unsigned type;
	unsigned subtype;
	unsigned major;
	unsigned minor;
	unsigned rev2;
	unsigned fab_id;
	const char*name;
	bool valid;
}qcom_spmi_pmic;

extern const qcom_spmi_pmic*qcom_pmic_get(device*consumer);

#endif
