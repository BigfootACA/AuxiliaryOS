/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_QCOM_SM8650_DATA_BCMS_H
#define KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_QCOM_SM8650_DATA_BCMS_H

#include"nodes.h"

static qcom_icc_bcm bcm_acv={.name="ACV",.enable_mask=BIT(0),.num_nodes=1,.nodes={&ebi}};
static qcom_icc_bcm bcm_ce0={.name="CE0",.num_nodes=1,.nodes={&qxm_crypto}};
static qcom_icc_bcm bcm_cn0={
	.name="CN0",.enable_mask=BIT(0),.keepalive=true,.num_nodes=59,.nodes={
		&qsm_cfg,&qhs_ahb2phy0,&qhs_ahb2phy1,&qhs_camera_cfg,
		&qhs_clk_ctl,&qhs_cpr_cx,&qhs_cpr_hmx,&qhs_cpr_mmcx,
		&qhs_cpr_mxa,&qhs_cpr_mxc,&qhs_cpr_nspcx,&qhs_crypto0_cfg,
		&qhs_cx_rdpm,&qhs_display_cfg,&qhs_gpuss_cfg,&qhs_i2c,
		&qhs_i3c_ibi0_cfg,&qhs_i3c_ibi1_cfg,&qhs_imem_cfg,
		&qhs_mss_cfg,&qhs_mx_2_rdpm,&qhs_mx_rdpm,&qhs_pcie0_cfg,
		&qhs_pcie1_cfg,&qhs_pcie_rscc,&qhs_pdm,&qhs_prng,
		&qhs_qdss_cfg,&qhs_qspi,&qhs_qup02,&qhs_qup1,&qhs_qup2,
		&qhs_sdc2,&qhs_sdc4,&qhs_spss_cfg,&qhs_tcsr,&qhs_tlmm,
		&qhs_ufs_mem_cfg,&qhs_usb3_0,&qhs_venus_cfg,
		&qhs_vsense_ctrl_cfg,&qss_mnoc_cfg,&qss_nsp_qtb_cfg,
		&qss_pcie_anoc_cfg,&srvc_cnoc_cfg,&xs_qdss_stm,
		&xs_sys_tcu_cfg,&qnm_gemnoc_cnoc,&qnm_gemnoc_pcie,&qhs_aoss,
		&qhs_ipa,&qhs_ipc_router,&qhs_tme_cfg,&qss_apss,&qss_cfg,
		&qss_ddrss_cfg,&qxs_imem,&srvc_cnoc_main,&xs_pcie_0,
		&xs_pcie_1,
	},
};
static qcom_icc_bcm bcm_co0={.name="CO0",.enable_mask=BIT(0),.num_nodes=2,.nodes={&qnm_nsp,&qns_nsp_gemnoc}};
static qcom_icc_bcm bcm_lp0={.name="LP0",.num_nodes=2,.nodes={&qnm_lpass_lpinoc,&qns_lpass_aggnoc}};
static qcom_icc_bcm bcm_mc0={.name="MC0",.keepalive=true,.num_nodes=1,.nodes={&ebi}};
static qcom_icc_bcm bcm_mm0={.name="MM0",.num_nodes=1,.nodes={&qns_mem_noc_hf}};
static qcom_icc_bcm bcm_mm1={
	.name="MM1",.enable_mask=BIT(0),.num_nodes=8,.nodes={
		&qnm_camnoc_hf,&qnm_camnoc_icp,&qnm_camnoc_sf,&qnm_vapss_hcp,
		&qnm_video_cv_cpu,&qnm_video_cvp,&qnm_video_v_cpu,&qns_mem_noc_sf,
	},
};
static qcom_icc_bcm bcm_qup0={.name="QUP0",.keepalive=true,.vote_scale=1,.num_nodes=1,.nodes={&qup0_core_slave}};
static qcom_icc_bcm bcm_qup1={.name="QUP1",.keepalive=true,.vote_scale=1,.num_nodes=1,.nodes={&qup1_core_slave}};
static qcom_icc_bcm bcm_qup2={.name="QUP2",.keepalive=true,.vote_scale=1,.num_nodes=1,.nodes={&qup2_core_slave}};
static qcom_icc_bcm bcm_sh0={.name="SH0",.keepalive=true,.num_nodes=1,.nodes={&qns_llcc}};
static qcom_icc_bcm bcm_sh1={
	.name="SH1",.enable_mask=BIT(0),.num_nodes=15,.nodes={
		&alm_gpu_tcu,&alm_sys_tcu,&alm_ubwc_p_tcu,&chm_apps,&qnm_gpu,
		&qnm_mdsp,&qnm_mnoc_hf,&qnm_mnoc_sf,&qnm_nsp_gemnoc,
		&qnm_pcie,&qnm_snoc_sf,&qnm_ubwc_p,&xm_gic,
		&qns_gem_noc_cnoc,&qns_pcie,
	},
};
static qcom_icc_bcm bcm_sn0={.name="SN0",.keepalive=true,.num_nodes=1,.nodes={&qns_gemnoc_sf}};
static qcom_icc_bcm bcm_sn2={.name="SN2",.num_nodes=1,.nodes={&qnm_aggre1_noc}};
static qcom_icc_bcm bcm_sn3={.name="SN3",.num_nodes=1,.nodes={&qnm_aggre2_noc}};
static qcom_icc_bcm bcm_sn4={.name="SN4",.num_nodes=1,.nodes={&qns_pcie_mem_noc}};

#endif
