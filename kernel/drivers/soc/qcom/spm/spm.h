/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_QCOM_SPM_SPM_H
#define KERNEL_DRIVERS_SOC_QCOM_SPM_SPM_H

#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/qcom/spm.h>

#define SPM_CTL_INDEX       0x7fU
#define SPM_CTL_INDEX_SHIFT 4U
#define SPM_CTL_EN          BIT(0)
#define SPM_SEQ_BYTES       64U
#define SPM_POLL_RETRIES    100U

typedef struct qcom_spm qcom_spm;
typedef struct qcom_spm_data qcom_spm_data;

enum spm_reg{
	SPM_REG_CFG,
	SPM_REG_SPM_CTL,
	SPM_REG_DLY,
	SPM_REG_PMIC_DLY,
	SPM_REG_PMIC_DATA_0,
	SPM_REG_PMIC_DATA_1,
	SPM_REG_VCTL,
	SPM_REG_SEQ_ENTRY,
	SPM_REG_STS0,
	SPM_REG_STS1,
	SPM_REG_PMIC_STS,
	SPM_REG_AVS_CTL,
	SPM_REG_AVS_LIMIT,
	SPM_REG_RST,
	SPM_REG_NR,
};

struct qcom_spm_data{
	uint16_t reg_offset[SPM_REG_NR];
	uint32_t spm_cfg;
	uint32_t spm_dly;
	uint32_t pmic_dly;
	uint32_t pmic_data[2];
	uint32_t avs_ctl;
	uint32_t avs_limit;
	uint8_t seq[SPM_SEQ_BYTES];
	uint8_t seq_len;
	uint8_t start_index[PM_SLEEP_MODE_NR];
};

struct qcom_spm{
	device*dev;
	uint8_t*base;
	size_t size;
	const qcom_spm_data*data;
	uint32_t(*read32)(void*context,const void*address);
	void(*write32)(void*context,void*address,uint32_t value);
	void*io_context;
};

extern const qcom_spm_data qcom_spm_msm8916_cpu;

extern int qcom_spm_set_mode(qcom_spm*spm,enum pm_sleep_mode mode);

#endif
