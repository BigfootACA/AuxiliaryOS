/* SPDX-License-Identifier: LGPL-3.0-or-later */

#ifndef KERNEL_DRIVERS_SOC_QCOM_LLCC_DATA_REGISTER_LAYOUTS_H
#define KERNEL_DRIVERS_SOC_QCOM_LLCC_DATA_REGISTER_LAYOUTS_H

#include"../llcc/llcc-internal.h"

static const struct llcc_edac_reg_offset llcc_v1_edac_reg_offset = {
	.trp_ecc_error_status0 = 0x20344,
	.trp_ecc_error_status1 = 0x20348,
	.trp_ecc_sb_err_syn0 = 0x2034c,
	.trp_ecc_db_err_syn0 = 0x20370,
	.trp_ecc_error_cntr_clear = 0x20440,
	.trp_interrupt_0_status = 0x20480,
	.trp_interrupt_0_clear = 0x20484,
	.trp_interrupt_0_enable = 0x20488,
	.cmn_status0 = 0x3000c,
	.cmn_interrupt_0_enable = 0x3001c,
	.cmn_interrupt_2_enable = 0x3003c,
	.drp_ecc_error_cfg = 0x40000,
	.drp_ecc_error_cntr_clear = 0x40004,
	.drp_interrupt_status = 0x41000,
	.drp_interrupt_clear = 0x41008,
	.drp_interrupt_enable = 0x4100c,
	.drp_ecc_error_status0 = 0x42044,
	.drp_ecc_error_status1 = 0x42048,
	.drp_ecc_sb_err_syn0 = 0x4204c,
	.drp_ecc_db_err_syn0 = 0x42070,
};

static const struct llcc_edac_reg_offset llcc_v2_1_edac_reg_offset = {
	.trp_ecc_error_status0 = 0x20344,
	.trp_ecc_error_status1 = 0x20348,
	.trp_ecc_sb_err_syn0 = 0x2034c,
	.trp_ecc_db_err_syn0 = 0x20370,
	.trp_ecc_error_cntr_clear = 0x20440,
	.trp_interrupt_0_status = 0x20480,
	.trp_interrupt_0_clear = 0x20484,
	.trp_interrupt_0_enable = 0x20488,
	.cmn_status0 = 0x3400c,
	.cmn_interrupt_0_enable = 0x3401c,
	.cmn_interrupt_2_enable = 0x3403c,
	.drp_ecc_error_cfg = 0x50000,
	.drp_ecc_error_cntr_clear = 0x50004,
	.drp_interrupt_status = 0x50020,
	.drp_interrupt_clear = 0x50028,
	.drp_interrupt_enable = 0x5002c,
	.drp_ecc_error_status0 = 0x520f4,
	.drp_ecc_error_status1 = 0x520f8,
	.drp_ecc_sb_err_syn0 = 0x520fc,
	.drp_ecc_db_err_syn0 = 0x52120,
};

static const struct llcc_edac_reg_offset llcc_v6_edac_reg_offset = {
	.trp_ecc_error_status0 = 0x47448,
	.trp_ecc_error_status1 = 0x47450,
	.trp_ecc_sb_err_syn0 = 0x47490,
	.trp_ecc_db_err_syn0 = 0x474d0,
	.trp_ecc_error_cntr_clear = 0x47444,
	.trp_interrupt_0_status = 0x47600,
	.trp_interrupt_0_clear = 0x47604,
	.trp_interrupt_0_enable = 0x47608,
	.cmn_status0 = 0x6400c,
	.cmn_interrupt_0_enable = 0x6401c,
	.cmn_interrupt_2_enable = 0x6403c,
	.drp_ecc_error_cfg = 0x80000,
	.drp_ecc_error_cntr_clear = 0x80004,
	.drp_interrupt_status = 0x80020,
	.drp_interrupt_clear = 0x80028,
	.drp_interrupt_enable = 0x8002c,
	.drp_ecc_error_status0 = 0x820f4,
	.drp_ecc_error_status1 = 0x820f8,
	.drp_ecc_sb_err_syn0 = 0x820fc,
	.drp_ecc_db_err_syn0 = 0x82120,
};

static const u32 llcc_v1_reg_offset[] = {
	[LLCC_COMMON_HW_INFO] = 0x00030000,
	[LLCC_COMMON_STATUS0] = 0x0003000c,
};

static const u32 llcc_v2_1_reg_offset[] = {
	[LLCC_COMMON_HW_INFO] = 0x00034000,
	[LLCC_COMMON_STATUS0] = 0x0003400c,
};

static const u32 llcc_v6_reg_offset[] = {
	[LLCC_COMMON_HW_INFO] = 0x00064000,
	[LLCC_COMMON_STATUS0] = 0x0006400c,
	[LLCC_TRP_ATTR0_CFG] = 0x00041000,
	[LLCC_TRP_ATTR1_CFG] = 0x00041008,
	[LLCC_TRP_ATTR2_CFG] = 0x00041010,
	[LLCC_TRP_ATTR3_CFG] = 0x00041014,
	[LLCC_TRP_SID_DIS_CAP_ALLOC] = 0x00042000,
	[LLCC_TRP_ALGO_STALE_EN] = 0x00042008,
	[LLCC_TRP_ALGO_STALE_CAP_EN] = 0x00042010,
	[LLCC_TRP_ALGO_MRU0] = 0x00042018,
	[LLCC_TRP_ALGO_MRU1] = 0x00042020,
	[LLCC_TRP_ALGO_ALLOC0] = 0x00042028,
	[LLCC_TRP_ALGO_ALLOC1] = 0x00042030,
	[LLCC_TRP_ALGO_ALLOC2] = 0x00042038,
	[LLCC_TRP_ALGO_ALLOC3] = 0x00042040,
	[LLCC_TRP_WRS_EN] = 0x00042080,
	[LLCC_TRP_WRS_CACHEABLE_EN] = 0x00042088,
};

#endif
