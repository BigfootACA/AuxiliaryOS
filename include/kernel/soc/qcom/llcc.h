/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef INCLUDE_KERNEL_SOC_QCOM_LLCC_H
#define INCLUDE_KERNEL_SOC_QCOM_LLCC_H
#include<defines.h>
#include<stdbool.h>
#include<stddef.h>
#include<stdint.h>

typedef struct device device;

#define LLCC_CPUSS             1U
#define LLCC_VIDSC0            2U
#define LLCC_VIDSC1            3U
#define LLCC_ROTATOR           4U
#define LLCC_VOICE             5U
#define LLCC_AUDIO             6U
#define LLCC_MDMHPGRW          7U
#define LLCC_MDM               8U
#define LLCC_MODHW             9U
#define LLCC_CMPT              10U
#define LLCC_GPUHTW            11U
#define LLCC_GPU               12U
#define LLCC_MMUHWT            13U
#define LLCC_CMPTDMA           15U
#define LLCC_DISP              16U
#define LLCC_VIDFW             17U
#define LLCC_CAMFW             18U
#define LLCC_MDMHPFX           20U
#define LLCC_MDMPNG            21U
#define LLCC_AUDHW             22U
#define LLCC_NPU               23U
#define LLCC_WLHW              24U
#define LLCC_PIMEM             25U
#define LLCC_ECC               26U
#define LLCC_CVP               28U
#define LLCC_MODPE             29U
#define LLCC_APTCM             30U
#define LLCC_WRCACHE           31U
#define LLCC_CVPFW             32U
#define LLCC_CPUSS1            33U
#define LLCC_CAMEXP0           34U
#define LLCC_CPUMTE            35U
#define LLCC_CPUHWT            36U
#define LLCC_MDMCLAD2          37U
#define LLCC_CAMEXP1           38U
#define LLCC_CMPTHCP           39U
#define LLCC_LCPDARE           40U
#define LLCC_AENPU             45U
#define LLCC_ISLAND1           46U
#define LLCC_ISLAND2           47U
#define LLCC_ISLAND3           48U
#define LLCC_ISLAND4           49U
#define LLCC_CAMEXP2           50U
#define LLCC_CAMEXP3           51U
#define LLCC_CAMEXP4           52U
#define LLCC_DISP_WB           53U
#define LLCC_DISP_1            54U
#define LLCC_VIEYE             57U
#define LLCC_VIDPTH            58U
#define LLCC_GPUMV             59U
#define LLCC_EVA_LEFT          60U
#define LLCC_EVA_RIGHT         61U
#define LLCC_EVAGAIN           62U
#define LLCC_VIPTH             63U
#define LLCC_VIDVSP            64U
#define LLCC_DISP_LEFT         65U
#define LLCC_DISP_RIGHT        66U
#define LLCC_EVCS_LEFT         67U
#define LLCC_EVCS_RIGHT        68U
#define LLCC_SPAD              69U
#define LLCC_VIDDEC            70U
#define LLCC_CAMOFE            71U
#define LLCC_CAMRTIP           72U
#define LLCC_CAMSRTIP          73U
#define LLCC_CAMRTRF           74U
#define LLCC_CAMSRTRF          75U
#define LLCC_OOBM_NS           81U
#define LLCC_OOBM_S            82U
#define LLCC_VIDEO_APV         83U
#define LLCC_COMPUTE1          87U
#define LLCC_CPUSS_OPP         88U
#define LLCC_CPUSSMPAM         89U
#define LLCC_VIDSC_VSP1        91U
#define LLCC_CAM_IPE_STROV     92U
#define LLCC_CAM_OFE_STROV     93U
#define LLCC_CPUSS_HEU         94U
#define LLCC_PCIE_TCU          97U
#define LLCC_MDM_PNG_FIXED     100U

typedef struct llcc_slice_desc{
	uint32_t slice_id;
	size_t slice_size;
	unsigned refcount;
}llcc_slice_desc;

#define QCOM_LLCC_MAX_BANKS 16U

typedef struct llcc_mmio_region{
	uint8_t*base;
	size_t size;
}llcc_mmio_region;

typedef struct llcc_edac_reg_offset{
	uint32_t trp_ecc_error_status0;
	uint32_t trp_ecc_error_status1;
	uint32_t trp_ecc_sb_err_syn0;
	uint32_t trp_ecc_db_err_syn0;
	uint32_t trp_ecc_error_cntr_clear;
	uint32_t trp_interrupt_0_status;
	uint32_t trp_interrupt_0_clear;
	uint32_t trp_interrupt_0_enable;
	uint32_t cmn_status0;
	uint32_t cmn_interrupt_0_enable;
	uint32_t cmn_interrupt_2_enable;
	uint32_t drp_ecc_error_cfg;
	uint32_t drp_ecc_error_cntr_clear;
	uint32_t drp_interrupt_status;
	uint32_t drp_interrupt_clear;
	uint32_t drp_interrupt_enable;
	uint32_t drp_ecc_error_status0;
	uint32_t drp_ecc_error_status1;
	uint32_t drp_ecc_sb_err_syn0;
	uint32_t drp_ecc_db_err_syn0;
}llcc_edac_reg_offset;

typedef struct qcom_llcc_edac qcom_llcc_edac;

extern llcc_slice_desc*llcc_slice_getd(uint32_t usecase_id);
extern void llcc_slice_putd(llcc_slice_desc*desc);
extern int llcc_slice_activate(llcc_slice_desc*desc);
extern int llcc_slice_deactivate(llcc_slice_desc*desc);
extern int llcc_get_slice_id(const llcc_slice_desc*desc);
extern size_t llcc_get_slice_size(const llcc_slice_desc*desc);
/* The system cache's size and the ways the CPUs may use. */
extern int qcom_llcc_system_cache(uint64_t*bytes,unsigned*ways);

extern int qcom_llcc_edac_register(
	device*dev,const llcc_mmio_region*banks,size_t num_banks,
	const llcc_mmio_region*broadcast,const llcc_edac_reg_offset*offsets,
	bool irq_configured,qcom_llcc_edac**result
);
extern void qcom_llcc_edac_unregister(qcom_llcc_edac*edac);

#endif
