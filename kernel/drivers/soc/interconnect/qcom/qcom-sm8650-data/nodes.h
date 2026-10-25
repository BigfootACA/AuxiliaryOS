/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_QCOM_SM8650_DATA_NODES_H
#define KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_QCOM_SM8650_DATA_NODES_H

#include<kernel/soc/qcom/icc-rpmh.h>
#include"ids.h"

/* Derived from Linux drivers/interconnect/qcom/sm8650.c. */
static struct qcom_icc_node qhm_qspi,qhm_qup1,qxm_qup02,xm_sdc4,xm_ufs_mem,xm_usb3_0;
static struct qcom_icc_node qhm_qdss_bam,qhm_qup2,qxm_crypto,qxm_ipa,qxm_sp;
static struct qcom_icc_node xm_qdss_etr_0,xm_qdss_etr_1,xm_sdc2;
static struct qcom_icc_node qup0_core_master,qup1_core_master,qup2_core_master;
static struct qcom_icc_node qsm_cfg,qnm_gemnoc_cnoc,qnm_gemnoc_pcie;
static struct qcom_icc_node alm_gpu_tcu,alm_sys_tcu,alm_ubwc_p_tcu,chm_apps;
static struct qcom_icc_node qnm_gpu,qnm_lpass_gemnoc,qnm_mdsp;
static struct qcom_icc_node qnm_mnoc_hf,qnm_mnoc_sf,qnm_nsp_gemnoc,qnm_pcie;
static struct qcom_icc_node qnm_snoc_sf,qnm_ubwc_p,xm_gic;
static struct qcom_icc_node qnm_lpiaon_noc,qnm_lpass_lpinoc,qxm_lpinoc_dsp_axim;
static struct qcom_icc_node llcc_mc,qnm_camnoc_hf,qnm_camnoc_icp,qnm_camnoc_sf;
static struct qcom_icc_node qnm_mdp,qnm_vapss_hcp,qnm_video;
static struct qcom_icc_node qnm_video_cv_cpu,qnm_video_cvp,qnm_video_v_cpu;
static struct qcom_icc_node qsm_mnoc_cfg,qnm_nsp,qsm_pcie_anoc_cfg;
static struct qcom_icc_node xm_pcie3_0,xm_pcie3_1;
static struct qcom_icc_node qnm_aggre1_noc,qnm_aggre2_noc,qnm_apss_noc;
static struct qcom_icc_node qns_a1noc_snoc,qns_a2noc_snoc;
static struct qcom_icc_node qup0_core_slave,qup1_core_slave,qup2_core_slave;
static struct qcom_icc_node qhs_ahb2phy0,qhs_ahb2phy1,qhs_camera_cfg,qhs_clk_ctl;
static struct qcom_icc_node qhs_cpr_cx,qhs_cpr_hmx,qhs_cpr_mmcx,qhs_cpr_mxa;
static struct qcom_icc_node qhs_cpr_mxc,qhs_cpr_nspcx,qhs_crypto0_cfg,qhs_cx_rdpm;
static struct qcom_icc_node qhs_display_cfg,qhs_gpuss_cfg,qhs_i2c;
static struct qcom_icc_node qhs_i3c_ibi0_cfg,qhs_i3c_ibi1_cfg,qhs_imem_cfg;
static struct qcom_icc_node qhs_mss_cfg,qhs_mx_2_rdpm,qhs_mx_rdpm;
static struct qcom_icc_node qhs_pcie0_cfg,qhs_pcie1_cfg,qhs_pcie_rscc,qhs_pdm;
static struct qcom_icc_node qhs_prng,qhs_qdss_cfg,qhs_qspi,qhs_qup02;
static struct qcom_icc_node qhs_qup1,qhs_qup2,qhs_sdc2,qhs_sdc4;
static struct qcom_icc_node qhs_spss_cfg,qhs_tcsr,qhs_tlmm,qhs_ufs_mem_cfg;
static struct qcom_icc_node qhs_usb3_0,qhs_venus_cfg,qhs_vsense_ctrl_cfg;
static struct qcom_icc_node qss_mnoc_cfg,qss_nsp_qtb_cfg,qss_pcie_anoc_cfg;
static struct qcom_icc_node srvc_cnoc_cfg,xs_qdss_stm,xs_sys_tcu_cfg;
static struct qcom_icc_node qhs_aoss,qhs_ipa,qhs_ipc_router,qhs_tme_cfg;
static struct qcom_icc_node qss_apss,qss_cfg,qss_ddrss_cfg,qxs_imem;
static struct qcom_icc_node srvc_cnoc_main,xs_pcie_0,xs_pcie_1;
static struct qcom_icc_node qns_gem_noc_cnoc,qns_llcc,qns_pcie;
static struct qcom_icc_node qns_lpass_ag_noc_gemnoc,qns_lpass_aggnoc;
static struct qcom_icc_node qns_lpi_aon_noc,ebi,qns_mem_noc_hf,qns_mem_noc_sf;
static struct qcom_icc_node srvc_mnoc,qns_nsp_gemnoc,qns_pcie_mem_noc;
static struct qcom_icc_node srvc_pcie_aggre_noc,qns_gemnoc_sf;

static struct qcom_icc_node qhm_qspi={.name="qhm_qspi",.channels=1,.buswidth=4,.num_links=1,.link_nodes={&qns_a1noc_snoc}};
static struct qcom_icc_node qhm_qup1={.name="qhm_qup1",.channels=1,.buswidth=4,.num_links=1,.link_nodes={&qns_a1noc_snoc}};
static struct qcom_icc_node qxm_qup02={.name="qxm_qup02",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&qns_a1noc_snoc}};
static struct qcom_icc_node xm_sdc4={.name="xm_sdc4",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&qns_a1noc_snoc}};
static struct qcom_icc_node xm_ufs_mem={.name="xm_ufs_mem",.channels=1,.buswidth=16,.num_links=1,.link_nodes={&qns_a1noc_snoc}};
static struct qcom_icc_node xm_usb3_0={.name="xm_usb3_0",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&qns_a1noc_snoc}};

static struct qcom_icc_node qhm_qdss_bam={.name="qhm_qdss_bam",.channels=1,.buswidth=4,.num_links=1,.link_nodes={&qns_a2noc_snoc}};
static struct qcom_icc_node qhm_qup2={.name="qhm_qup2",.channels=1,.buswidth=4,.num_links=1,.link_nodes={&qns_a2noc_snoc}};
static struct qcom_icc_node qxm_crypto={.name="qxm_crypto",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&qns_a2noc_snoc}};
static struct qcom_icc_node qxm_ipa={.name="qxm_ipa",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&qns_a2noc_snoc}};
static struct qcom_icc_node qxm_sp={.name="qxm_sp",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&qns_a2noc_snoc}};
static struct qcom_icc_node xm_qdss_etr_0={.name="xm_qdss_etr_0",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&qns_a2noc_snoc}};
static struct qcom_icc_node xm_qdss_etr_1={.name="xm_qdss_etr_1",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&qns_a2noc_snoc}};
static struct qcom_icc_node xm_sdc2={.name="xm_sdc2",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&qns_a2noc_snoc}};

static struct qcom_icc_node qup0_core_master={.name="qup0_core_master",.channels=1,.buswidth=4,.num_links=1,.link_nodes={&qup0_core_slave}};
static struct qcom_icc_node qup1_core_master={.name="qup1_core_master",.channels=1,.buswidth=4,.num_links=1,.link_nodes={&qup1_core_slave}};
static struct qcom_icc_node qup2_core_master={.name="qup2_core_master",.channels=1,.buswidth=4,.num_links=1,.link_nodes={&qup2_core_slave}};

static struct qcom_icc_node qsm_cfg={
	.name="qsm_cfg",.channels=1,.buswidth=4,.num_links=46,.link_nodes={
		&qhs_ahb2phy0,&qhs_ahb2phy1,&qhs_camera_cfg,&qhs_clk_ctl,
		&qhs_cpr_cx,&qhs_cpr_hmx,&qhs_cpr_mmcx,&qhs_cpr_mxa,
		&qhs_cpr_mxc,&qhs_cpr_nspcx,&qhs_crypto0_cfg,&qhs_cx_rdpm,
		&qhs_display_cfg,&qhs_gpuss_cfg,&qhs_i2c,&qhs_i3c_ibi0_cfg,
		&qhs_i3c_ibi1_cfg,&qhs_imem_cfg,&qhs_mss_cfg,&qhs_mx_2_rdpm,
		&qhs_mx_rdpm,&qhs_pcie0_cfg,&qhs_pcie1_cfg,&qhs_pcie_rscc,
		&qhs_pdm,&qhs_prng,&qhs_qdss_cfg,&qhs_qspi,&qhs_qup02,
		&qhs_qup1,&qhs_qup2,&qhs_sdc2,&qhs_sdc4,&qhs_spss_cfg,
		&qhs_tcsr,&qhs_tlmm,&qhs_ufs_mem_cfg,&qhs_usb3_0,
		&qhs_venus_cfg,&qhs_vsense_ctrl_cfg,&qss_mnoc_cfg,
		&qss_nsp_qtb_cfg,&qss_pcie_anoc_cfg,&srvc_cnoc_cfg,
		&xs_qdss_stm,&xs_sys_tcu_cfg,
	},
};

static struct qcom_icc_node qnm_gemnoc_cnoc={
	.name="qnm_gemnoc_cnoc",.channels=1,.buswidth=16,.num_links=9,.link_nodes={
		&qhs_aoss,&qhs_ipa,&qhs_ipc_router,&qhs_tme_cfg,&qss_apss,
		&qss_cfg,&qss_ddrss_cfg,&qxs_imem,&srvc_cnoc_main,
	},
};
static struct qcom_icc_node qnm_gemnoc_pcie={
	.name="qnm_gemnoc_pcie",.channels=1,.buswidth=16,.num_links=2,
	.link_nodes={&xs_pcie_0,&xs_pcie_1},
};

static struct qcom_icc_node alm_gpu_tcu={.name="alm_gpu_tcu",.channels=1,.buswidth=8,.num_links=2,.link_nodes={&qns_gem_noc_cnoc,&qns_llcc}};
static struct qcom_icc_node alm_sys_tcu={.name="alm_sys_tcu",.channels=1,.buswidth=8,.num_links=2,.link_nodes={&qns_gem_noc_cnoc,&qns_llcc}};
static struct qcom_icc_node alm_ubwc_p_tcu={.name="alm_ubwc_p_tcu",.channels=1,.buswidth=8,.num_links=2,.link_nodes={&qns_gem_noc_cnoc,&qns_llcc}};
static struct qcom_icc_node chm_apps={.name="chm_apps",.channels=3,.buswidth=32,.num_links=3,.link_nodes={&qns_gem_noc_cnoc,&qns_llcc,&qns_pcie}};
static struct qcom_icc_node qnm_gpu={.name="qnm_gpu",.channels=2,.buswidth=32,.num_links=2,.link_nodes={&qns_gem_noc_cnoc,&qns_llcc}};
static struct qcom_icc_node qnm_lpass_gemnoc={.name="qnm_lpass_gemnoc",.channels=1,.buswidth=16,.num_links=3,.link_nodes={&qns_gem_noc_cnoc,&qns_llcc,&qns_pcie}};
static struct qcom_icc_node qnm_mdsp={.name="qnm_mdsp",.channels=1,.buswidth=16,.num_links=3,.link_nodes={&qns_gem_noc_cnoc,&qns_llcc,&qns_pcie}};
static struct qcom_icc_node qnm_mnoc_hf={.name="qnm_mnoc_hf",.channels=2,.buswidth=32,.num_links=2,.link_nodes={&qns_gem_noc_cnoc,&qns_llcc}};
static struct qcom_icc_node qnm_mnoc_sf={.name="qnm_mnoc_sf",.channels=2,.buswidth=32,.num_links=2,.link_nodes={&qns_gem_noc_cnoc,&qns_llcc}};
static struct qcom_icc_node qnm_nsp_gemnoc={.name="qnm_nsp_gemnoc",.channels=2,.buswidth=32,.num_links=3,.link_nodes={&qns_gem_noc_cnoc,&qns_llcc,&qns_pcie}};
static struct qcom_icc_node qnm_pcie={.name="qnm_pcie",.channels=1,.buswidth=16,.num_links=2,.link_nodes={&qns_gem_noc_cnoc,&qns_llcc}};
static struct qcom_icc_node qnm_snoc_sf={.name="qnm_snoc_sf",.channels=1,.buswidth=16,.num_links=3,.link_nodes={&qns_gem_noc_cnoc,&qns_llcc,&qns_pcie}};
static struct qcom_icc_node qnm_ubwc_p={.name="qnm_ubwc_p",.channels=1,.buswidth=32,.num_links=1,.link_nodes={&qns_llcc}};
static struct qcom_icc_node xm_gic={.name="xm_gic",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&qns_llcc}};
static struct qcom_icc_node qnm_lpiaon_noc={.name="qnm_lpiaon_noc",.channels=1,.buswidth=16,.num_links=1,.link_nodes={&qns_lpass_ag_noc_gemnoc}};
static struct qcom_icc_node qnm_lpass_lpinoc={.name="qnm_lpass_lpinoc",.channels=1,.buswidth=16,.num_links=1,.link_nodes={&qns_lpass_aggnoc}};
static struct qcom_icc_node qxm_lpinoc_dsp_axim={.name="qxm_lpinoc_dsp_axim",.channels=1,.buswidth=16,.num_links=1,.link_nodes={&qns_lpi_aon_noc}};
static struct qcom_icc_node llcc_mc={.name="llcc_mc",.channels=4,.buswidth=4,.num_links=1,.link_nodes={&ebi}};

static struct qcom_icc_node qnm_camnoc_hf={.name="qnm_camnoc_hf",.channels=2,.buswidth=32,.num_links=1,.link_nodes={&qns_mem_noc_hf}};
static struct qcom_icc_node qnm_camnoc_icp={.name="qnm_camnoc_icp",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&qns_mem_noc_sf}};
static struct qcom_icc_node qnm_camnoc_sf={.name="qnm_camnoc_sf",.channels=2,.buswidth=32,.num_links=1,.link_nodes={&qns_mem_noc_sf}};
static struct qcom_icc_node qnm_mdp={.name="qnm_mdp",.channels=2,.buswidth=32,.num_links=1,.link_nodes={&qns_mem_noc_hf}};
static struct qcom_icc_node qnm_vapss_hcp={.name="qnm_vapss_hcp",.channels=1,.buswidth=32,.num_links=1,.link_nodes={&qns_mem_noc_sf}};
static struct qcom_icc_node qnm_video={.name="qnm_video",.channels=2,.buswidth=32,.num_links=1,.link_nodes={&qns_mem_noc_sf}};
static struct qcom_icc_node qnm_video_cv_cpu={.name="qnm_video_cv_cpu",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&qns_mem_noc_sf}};
static struct qcom_icc_node qnm_video_cvp={.name="qnm_video_cvp",.channels=2,.buswidth=32,.num_links=1,.link_nodes={&qns_mem_noc_sf}};
static struct qcom_icc_node qnm_video_v_cpu={.name="qnm_video_v_cpu",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&qns_mem_noc_sf}};
static struct qcom_icc_node qsm_mnoc_cfg={.name="qsm_mnoc_cfg",.channels=1,.buswidth=4,.num_links=1,.link_nodes={&srvc_mnoc}};
static struct qcom_icc_node qnm_nsp={.name="qnm_nsp",.channels=2,.buswidth=32,.num_links=1,.link_nodes={&qns_nsp_gemnoc}};
static struct qcom_icc_node qsm_pcie_anoc_cfg={.name="qsm_pcie_anoc_cfg",.channels=1,.buswidth=4,.num_links=1,.link_nodes={&srvc_pcie_aggre_noc}};
static struct qcom_icc_node xm_pcie3_0={.name="xm_pcie3_0",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&qns_pcie_mem_noc}};
static struct qcom_icc_node xm_pcie3_1={.name="xm_pcie3_1",.channels=1,.buswidth=16,.num_links=1,.link_nodes={&qns_pcie_mem_noc}};

static struct qcom_icc_node qnm_aggre1_noc={.name="qnm_aggre1_noc",.channels=1,.buswidth=16,.num_links=1,.link_nodes={&qns_gemnoc_sf}};
static struct qcom_icc_node qnm_aggre2_noc={.name="qnm_aggre2_noc",.channels=1,.buswidth=16,.num_links=1,.link_nodes={&qns_gemnoc_sf}};
static struct qcom_icc_node qnm_apss_noc={.name="qnm_apss_noc",.channels=1,.buswidth=4,.num_links=1,.link_nodes={&qns_gemnoc_sf}};
static struct qcom_icc_node qns_a1noc_snoc={.name="qns_a1noc_snoc",.channels=1,.buswidth=16,.num_links=1,.link_nodes={&qnm_aggre1_noc}};
static struct qcom_icc_node qns_a2noc_snoc={.name="qns_a2noc_snoc",.channels=1,.buswidth=16,.num_links=1,.link_nodes={&qnm_aggre2_noc}};

static struct qcom_icc_node qup0_core_slave={.name="qup0_core_slave",.channels=1,.buswidth=4};
static struct qcom_icc_node qup1_core_slave={.name="qup1_core_slave",.channels=1,.buswidth=4};
static struct qcom_icc_node qup2_core_slave={.name="qup2_core_slave",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_ahb2phy0={.name="qhs_ahb2phy0",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_ahb2phy1={.name="qhs_ahb2phy1",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_camera_cfg={.name="qhs_camera_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_clk_ctl={.name="qhs_clk_ctl",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_cpr_cx={.name="qhs_cpr_cx",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_cpr_hmx={.name="qhs_cpr_hmx",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_cpr_mmcx={.name="qhs_cpr_mmcx",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_cpr_mxa={.name="qhs_cpr_mxa",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_cpr_mxc={.name="qhs_cpr_mxc",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_cpr_nspcx={.name="qhs_cpr_nspcx",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_crypto0_cfg={.name="qhs_crypto0_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_cx_rdpm={.name="qhs_cx_rdpm",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_display_cfg={.name="qhs_display_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_gpuss_cfg={.name="qhs_gpuss_cfg",.channels=1,.buswidth=8};
static struct qcom_icc_node qhs_i2c={.name="qhs_i2c",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_i3c_ibi0_cfg={.name="qhs_i3c_ibi0_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_i3c_ibi1_cfg={.name="qhs_i3c_ibi1_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_imem_cfg={.name="qhs_imem_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_mss_cfg={.name="qhs_mss_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_mx_2_rdpm={.name="qhs_mx_2_rdpm",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_mx_rdpm={.name="qhs_mx_rdpm",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_pcie0_cfg={.name="qhs_pcie0_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_pcie1_cfg={.name="qhs_pcie1_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_pcie_rscc={.name="qhs_pcie_rscc",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_pdm={.name="qhs_pdm",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_prng={.name="qhs_prng",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_qdss_cfg={.name="qhs_qdss_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_qspi={.name="qhs_qspi",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_qup02={.name="qhs_qup02",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_qup1={.name="qhs_qup1",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_qup2={.name="qhs_qup2",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_sdc2={.name="qhs_sdc2",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_sdc4={.name="qhs_sdc4",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_spss_cfg={.name="qhs_spss_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_tcsr={.name="qhs_tcsr",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_tlmm={.name="qhs_tlmm",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_ufs_mem_cfg={.name="qhs_ufs_mem_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_usb3_0={.name="qhs_usb3_0",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_venus_cfg={.name="qhs_venus_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_vsense_ctrl_cfg={.name="qhs_vsense_ctrl_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qss_mnoc_cfg={.name="qss_mnoc_cfg",.channels=1,.buswidth=4,.num_links=1,.link_nodes={&qsm_mnoc_cfg}};
static struct qcom_icc_node qss_nsp_qtb_cfg={.name="qss_nsp_qtb_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qss_pcie_anoc_cfg={.name="qss_pcie_anoc_cfg",.channels=1,.buswidth=4,.num_links=1,.link_nodes={&qsm_pcie_anoc_cfg}};
static struct qcom_icc_node srvc_cnoc_cfg={.name="srvc_cnoc_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node xs_qdss_stm={.name="xs_qdss_stm",.channels=1,.buswidth=4};
static struct qcom_icc_node xs_sys_tcu_cfg={.name="xs_sys_tcu_cfg",.channels=1,.buswidth=8};

static struct qcom_icc_node qhs_aoss={.name="qhs_aoss",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_ipa={.name="qhs_ipa",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_ipc_router={.name="qhs_ipc_router",.channels=1,.buswidth=4};
static struct qcom_icc_node qhs_tme_cfg={.name="qhs_tme_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qss_apss={.name="qss_apss",.channels=1,.buswidth=4};
static struct qcom_icc_node qss_cfg={.name="qss_cfg",.channels=1,.buswidth=4,.num_links=1,.link_nodes={&qsm_cfg}};
static struct qcom_icc_node qss_ddrss_cfg={.name="qss_ddrss_cfg",.channels=1,.buswidth=4};
static struct qcom_icc_node qxs_imem={.name="qxs_imem",.channels=1,.buswidth=8};
static struct qcom_icc_node srvc_cnoc_main={.name="srvc_cnoc_main",.channels=1,.buswidth=4};
static struct qcom_icc_node xs_pcie_0={.name="xs_pcie_0",.channels=1,.buswidth=8};
static struct qcom_icc_node xs_pcie_1={.name="xs_pcie_1",.channels=1,.buswidth=16};
static struct qcom_icc_node qns_gem_noc_cnoc={.name="qns_gem_noc_cnoc",.channels=1,.buswidth=16,.num_links=1,.link_nodes={&qnm_gemnoc_cnoc}};
static struct qcom_icc_node qns_llcc={.name="qns_llcc",.channels=4,.buswidth=16,.num_links=1,.link_nodes={&llcc_mc}};
static struct qcom_icc_node qns_pcie={.name="qns_pcie",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&qnm_gemnoc_pcie}};
static struct qcom_icc_node qns_lpass_ag_noc_gemnoc={.name="qns_lpass_ag_noc_gemnoc",.channels=1,.buswidth=16,.num_links=1,.link_nodes={&qnm_lpass_gemnoc}};
static struct qcom_icc_node qns_lpass_aggnoc={.name="qns_lpass_aggnoc",.channels=1,.buswidth=16,.num_links=1,.link_nodes={&qnm_lpiaon_noc}};
static struct qcom_icc_node qns_lpi_aon_noc={.name="qns_lpi_aon_noc",.channels=1,.buswidth=16,.num_links=1,.link_nodes={&qnm_lpass_lpinoc}};
static struct qcom_icc_node ebi={.name="ebi",.channels=4,.buswidth=4};
static struct qcom_icc_node qns_mem_noc_hf={.name="qns_mem_noc_hf",.channels=2,.buswidth=32,.num_links=1,.link_nodes={&qnm_mnoc_hf}};
static struct qcom_icc_node qns_mem_noc_sf={.name="qns_mem_noc_sf",.channels=2,.buswidth=32,.num_links=1,.link_nodes={&qnm_mnoc_sf}};
static struct qcom_icc_node srvc_mnoc={.name="srvc_mnoc",.channels=1,.buswidth=4};
static struct qcom_icc_node qns_nsp_gemnoc={.name="qns_nsp_gemnoc",.channels=2,.buswidth=32,.num_links=1,.link_nodes={&qnm_nsp_gemnoc}};
static struct qcom_icc_node qns_pcie_mem_noc={.name="qns_pcie_mem_noc",.channels=1,.buswidth=16,.num_links=1,.link_nodes={&qnm_pcie}};
static struct qcom_icc_node srvc_pcie_aggre_noc={.name="srvc_pcie_aggre_noc",.channels=1,.buswidth=4};
static struct qcom_icc_node qns_gemnoc_sf={.name="qns_gemnoc_sf",.channels=1,.buswidth=16,.num_links=1,.link_nodes={&qnm_snoc_sf}};

#endif
