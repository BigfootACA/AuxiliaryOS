/* SPDX-License-Identifier: GPL-2.0-only */
/* Adapted from Linux drivers/interconnect/qcom/sm8550.c. */
#ifndef KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_SM8550_DATA_CATALOG_H
#define KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_SM8550_DATA_CATALOG_H

#include<kernel/soc/qcom/icc-rpmh.h>
#include "../sm8550-ids.h"

static struct qcom_icc_node qhm_qspi;
static struct qcom_icc_node qhm_qup1;
static struct qcom_icc_node xm_sdc4;
static struct qcom_icc_node xm_ufs_mem;
static struct qcom_icc_node xm_usb3_0;
static struct qcom_icc_node qhm_qdss_bam;
static struct qcom_icc_node qhm_qup2;
static struct qcom_icc_node qxm_crypto;
static struct qcom_icc_node qxm_ipa;
static struct qcom_icc_node qxm_sp;
static struct qcom_icc_node xm_qdss_etr_0;
static struct qcom_icc_node xm_qdss_etr_1;
static struct qcom_icc_node xm_sdc2;
static struct qcom_icc_node qup0_core_master;
static struct qcom_icc_node qup1_core_master;
static struct qcom_icc_node qup2_core_master;
static struct qcom_icc_node qsm_cfg;
static struct qcom_icc_node qnm_gemnoc_cnoc;
static struct qcom_icc_node qnm_gemnoc_pcie;
static struct qcom_icc_node alm_gpu_tcu;
static struct qcom_icc_node alm_sys_tcu;
static struct qcom_icc_node chm_apps;
static struct qcom_icc_node qnm_gpu;
static struct qcom_icc_node qnm_lpass_gemnoc;
static struct qcom_icc_node qnm_mdsp;
static struct qcom_icc_node qnm_mnoc_hf;
static struct qcom_icc_node qnm_mnoc_sf;
static struct qcom_icc_node qnm_nsp_gemnoc;
static struct qcom_icc_node qnm_pcie;
static struct qcom_icc_node qnm_snoc_gc;
static struct qcom_icc_node qnm_snoc_sf;
static struct qcom_icc_node qnm_lpiaon_noc;
static struct qcom_icc_node qnm_lpass_lpinoc;
static struct qcom_icc_node qxm_lpinoc_dsp_axim;
static struct qcom_icc_node llcc_mc;
static struct qcom_icc_node qnm_camnoc_hf;
static struct qcom_icc_node qnm_camnoc_icp;
static struct qcom_icc_node qnm_camnoc_sf;
static struct qcom_icc_node qnm_mdp;
static struct qcom_icc_node qnm_vapss_hcp;
static struct qcom_icc_node qnm_video;
static struct qcom_icc_node qnm_video_cv_cpu;
static struct qcom_icc_node qnm_video_cvp;
static struct qcom_icc_node qnm_video_v_cpu;
static struct qcom_icc_node qsm_mnoc_cfg;
static struct qcom_icc_node qxm_nsp;
static struct qcom_icc_node qsm_pcie_anoc_cfg;
static struct qcom_icc_node xm_pcie3_0;
static struct qcom_icc_node xm_pcie3_1;
static struct qcom_icc_node qhm_gic;
static struct qcom_icc_node qnm_aggre1_noc;
static struct qcom_icc_node qnm_aggre2_noc;
static struct qcom_icc_node xm_gic;
static struct qcom_icc_node qns_a1noc_snoc;
static struct qcom_icc_node qns_a2noc_snoc;
static struct qcom_icc_node qup0_core_slave;
static struct qcom_icc_node qup1_core_slave;
static struct qcom_icc_node qup2_core_slave;
static struct qcom_icc_node qhs_ahb2phy0;
static struct qcom_icc_node qhs_ahb2phy1;
static struct qcom_icc_node qhs_apss;
static struct qcom_icc_node qhs_camera_cfg;
static struct qcom_icc_node qhs_clk_ctl;
static struct qcom_icc_node qhs_cpr_cx;
static struct qcom_icc_node qhs_cpr_mmcx;
static struct qcom_icc_node qhs_cpr_mxa;
static struct qcom_icc_node qhs_cpr_mxc;
static struct qcom_icc_node qhs_cpr_nspcx;
static struct qcom_icc_node qhs_crypto0_cfg;
static struct qcom_icc_node qhs_cx_rdpm;
static struct qcom_icc_node qhs_display_cfg;
static struct qcom_icc_node qhs_gpuss_cfg;
static struct qcom_icc_node qhs_i2c;
static struct qcom_icc_node qhs_imem_cfg;
static struct qcom_icc_node qhs_ipa;
static struct qcom_icc_node qhs_ipc_router;
static struct qcom_icc_node qhs_mss_cfg;
static struct qcom_icc_node qhs_mx_rdpm;
static struct qcom_icc_node qhs_pcie0_cfg;
static struct qcom_icc_node qhs_pcie1_cfg;
static struct qcom_icc_node qhs_pdm;
static struct qcom_icc_node qhs_pimem_cfg;
static struct qcom_icc_node qhs_prng;
static struct qcom_icc_node qhs_qdss_cfg;
static struct qcom_icc_node qhs_qspi;
static struct qcom_icc_node qhs_qup1;
static struct qcom_icc_node qhs_qup2;
static struct qcom_icc_node qhs_sdc2;
static struct qcom_icc_node qhs_sdc4;
static struct qcom_icc_node qhs_spss_cfg;
static struct qcom_icc_node qhs_tcsr;
static struct qcom_icc_node qhs_tlmm;
static struct qcom_icc_node qhs_ufs_mem_cfg;
static struct qcom_icc_node qhs_usb3_0;
static struct qcom_icc_node qhs_venus_cfg;
static struct qcom_icc_node qhs_vsense_ctrl_cfg;
static struct qcom_icc_node qss_lpass_qtb_cfg;
static struct qcom_icc_node qss_mnoc_cfg;
static struct qcom_icc_node qss_nsp_qtb_cfg;
static struct qcom_icc_node qss_pcie_anoc_cfg;
static struct qcom_icc_node xs_qdss_stm;
static struct qcom_icc_node xs_sys_tcu_cfg;
static struct qcom_icc_node qhs_aoss;
static struct qcom_icc_node qhs_tme_cfg;
static struct qcom_icc_node qss_cfg;
static struct qcom_icc_node qss_ddrss_cfg;
static struct qcom_icc_node qxs_boot_imem;
static struct qcom_icc_node qxs_imem;
static struct qcom_icc_node xs_pcie_0;
static struct qcom_icc_node xs_pcie_1;
static struct qcom_icc_node qns_gem_noc_cnoc;
static struct qcom_icc_node qns_llcc;
static struct qcom_icc_node qns_pcie;
static struct qcom_icc_node qns_lpass_ag_noc_gemnoc;
static struct qcom_icc_node qns_lpass_aggnoc;
static struct qcom_icc_node qns_lpi_aon_noc;
static struct qcom_icc_node ebi;
static struct qcom_icc_node qns_mem_noc_hf;
static struct qcom_icc_node qns_mem_noc_sf;
static struct qcom_icc_node srvc_mnoc;
static struct qcom_icc_node qns_nsp_gemnoc;
static struct qcom_icc_node qns_pcie_mem_noc;
static struct qcom_icc_node srvc_pcie_aggre_noc;
static struct qcom_icc_node qns_gemnoc_gc;
static struct qcom_icc_node qns_gemnoc_sf;
static struct qcom_icc_node qnm_mnoc_hf_disp;
static struct qcom_icc_node qnm_pcie_disp;
static struct qcom_icc_node llcc_mc_disp;
static struct qcom_icc_node qnm_mdp_disp;
static struct qcom_icc_node qns_llcc_disp;
static struct qcom_icc_node ebi_disp;
static struct qcom_icc_node qns_mem_noc_hf_disp;
static struct qcom_icc_node qnm_mnoc_hf_cam_ife_0;
static struct qcom_icc_node qnm_mnoc_sf_cam_ife_0;
static struct qcom_icc_node qnm_pcie_cam_ife_0;
static struct qcom_icc_node llcc_mc_cam_ife_0;
static struct qcom_icc_node qnm_camnoc_hf_cam_ife_0;
static struct qcom_icc_node qnm_camnoc_icp_cam_ife_0;
static struct qcom_icc_node qnm_camnoc_sf_cam_ife_0;
static struct qcom_icc_node qns_llcc_cam_ife_0;
static struct qcom_icc_node ebi_cam_ife_0;
static struct qcom_icc_node qns_mem_noc_hf_cam_ife_0;
static struct qcom_icc_node qns_mem_noc_sf_cam_ife_0;
static struct qcom_icc_node qnm_mnoc_hf_cam_ife_1;
static struct qcom_icc_node qnm_mnoc_sf_cam_ife_1;
static struct qcom_icc_node qnm_pcie_cam_ife_1;
static struct qcom_icc_node llcc_mc_cam_ife_1;
static struct qcom_icc_node qnm_camnoc_hf_cam_ife_1;
static struct qcom_icc_node qnm_camnoc_icp_cam_ife_1;
static struct qcom_icc_node qnm_camnoc_sf_cam_ife_1;
static struct qcom_icc_node qns_llcc_cam_ife_1;
static struct qcom_icc_node ebi_cam_ife_1;
static struct qcom_icc_node qns_mem_noc_hf_cam_ife_1;
static struct qcom_icc_node qns_mem_noc_sf_cam_ife_1;
static struct qcom_icc_node qnm_mnoc_hf_cam_ife_2;
static struct qcom_icc_node qnm_mnoc_sf_cam_ife_2;
static struct qcom_icc_node qnm_pcie_cam_ife_2;
static struct qcom_icc_node llcc_mc_cam_ife_2;
static struct qcom_icc_node qnm_camnoc_hf_cam_ife_2;
static struct qcom_icc_node qnm_camnoc_icp_cam_ife_2;
static struct qcom_icc_node qnm_camnoc_sf_cam_ife_2;
static struct qcom_icc_node qns_llcc_cam_ife_2;
static struct qcom_icc_node ebi_cam_ife_2;
static struct qcom_icc_node qns_mem_noc_hf_cam_ife_2;
static struct qcom_icc_node qns_mem_noc_sf_cam_ife_2;

static struct qcom_icc_node qhm_qspi = {
	.name = "qhm_qspi",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node qhm_qup1 = {
	.name = "qhm_qup1",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node xm_sdc4 = {
	.name = "xm_sdc4",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node xm_ufs_mem = {
	.name = "xm_ufs_mem",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node xm_usb3_0 = {
	.name = "xm_usb3_0",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node qhm_qdss_bam = {
	.name = "qhm_qdss_bam",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node qhm_qup2 = {
	.name = "qhm_qup2",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node qxm_crypto = {
	.name = "qxm_crypto",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node qxm_ipa = {
	.name = "qxm_ipa",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node qxm_sp = {
	.name = "qxm_sp",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node xm_qdss_etr_0 = {
	.name = "xm_qdss_etr_0",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node xm_qdss_etr_1 = {
	.name = "xm_qdss_etr_1",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node xm_sdc2 = {
	.name = "xm_sdc2",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node qup0_core_master = {
	.name = "qup0_core_master",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &qup0_core_slave },
};

static struct qcom_icc_node qup1_core_master = {
	.name = "qup1_core_master",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &qup1_core_slave },
};

static struct qcom_icc_node qup2_core_master = {
	.name = "qup2_core_master",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &qup2_core_slave },
};

static struct qcom_icc_node qsm_cfg = {
	.name = "qsm_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 44,
	.link_nodes = { &qhs_ahb2phy0, &qhs_ahb2phy1,
			&qhs_apss, &qhs_camera_cfg,
			&qhs_clk_ctl, &qhs_cpr_cx,
			&qhs_cpr_mmcx, &qhs_cpr_mxa,
			&qhs_cpr_mxc, &qhs_cpr_nspcx,
			&qhs_crypto0_cfg, &qhs_cx_rdpm,
			&qhs_display_cfg, &qhs_gpuss_cfg,
			&qhs_i2c, &qhs_imem_cfg,
			&qhs_ipa, &qhs_ipc_router,
			&qhs_mss_cfg, &qhs_mx_rdpm,
			&qhs_pcie0_cfg, &qhs_pcie1_cfg,
			&qhs_pdm, &qhs_pimem_cfg,
			&qhs_prng, &qhs_qdss_cfg,
			&qhs_qspi, &qhs_qup1,
			&qhs_qup2, &qhs_sdc2,
			&qhs_sdc4, &qhs_spss_cfg,
			&qhs_tcsr, &qhs_tlmm,
			&qhs_ufs_mem_cfg, &qhs_usb3_0,
			&qhs_venus_cfg, &qhs_vsense_ctrl_cfg,
			&qss_lpass_qtb_cfg, &qss_mnoc_cfg,
			&qss_nsp_qtb_cfg, &qss_pcie_anoc_cfg,
			&xs_qdss_stm, &xs_sys_tcu_cfg },
};

static struct qcom_icc_node qnm_gemnoc_cnoc = {
	.name = "qnm_gemnoc_cnoc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 6,
	.link_nodes = { &qhs_aoss, &qhs_tme_cfg,
			&qss_cfg, &qss_ddrss_cfg,
			&qxs_boot_imem, &qxs_imem },
};

static struct qcom_icc_node qnm_gemnoc_pcie = {
	.name = "qnm_gemnoc_pcie",
	.channels = 1,
	.buswidth = 8,
	.num_links = 2,
	.link_nodes = { &xs_pcie_0, &xs_pcie_1 },
};

static struct qcom_icc_node alm_gpu_tcu = {
	.name = "alm_gpu_tcu",
	.channels = 1,
	.buswidth = 8,
	.num_links = 2,
	.link_nodes = { &qns_gem_noc_cnoc, &qns_llcc },
};

static struct qcom_icc_node alm_sys_tcu = {
	.name = "alm_sys_tcu",
	.channels = 1,
	.buswidth = 8,
	.num_links = 2,
	.link_nodes = { &qns_gem_noc_cnoc, &qns_llcc },
};

static struct qcom_icc_node chm_apps = {
	.name = "chm_apps",
	.channels = 3,
	.buswidth = 32,
	.num_links = 3,
	.link_nodes = { &qns_gem_noc_cnoc, &qns_llcc,
			&qns_pcie },
};

static struct qcom_icc_node qnm_gpu = {
	.name = "qnm_gpu",
	.channels = 2,
	.buswidth = 32,
	.num_links = 2,
	.link_nodes = { &qns_gem_noc_cnoc, &qns_llcc },
};

static struct qcom_icc_node qnm_lpass_gemnoc = {
	.name = "qnm_lpass_gemnoc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 3,
	.link_nodes = { &qns_gem_noc_cnoc, &qns_llcc,
			&qns_pcie },
};

static struct qcom_icc_node qnm_mdsp = {
	.name = "qnm_mdsp",
	.channels = 1,
	.buswidth = 16,
	.num_links = 3,
	.link_nodes = { &qns_gem_noc_cnoc, &qns_llcc,
			&qns_pcie },
};

static struct qcom_icc_node qnm_mnoc_hf = {
	.name = "qnm_mnoc_hf",
	.channels = 2,
	.buswidth = 32,
	.num_links = 2,
	.link_nodes = { &qns_gem_noc_cnoc, &qns_llcc },
};

static struct qcom_icc_node qnm_mnoc_sf = {
	.name = "qnm_mnoc_sf",
	.channels = 2,
	.buswidth = 32,
	.num_links = 2,
	.link_nodes = { &qns_gem_noc_cnoc, &qns_llcc },
};

static struct qcom_icc_node qnm_nsp_gemnoc = {
	.name = "qnm_nsp_gemnoc",
	.channels = 2,
	.buswidth = 32,
	.num_links = 2,
	.link_nodes = { &qns_gem_noc_cnoc, &qns_llcc },
};

static struct qcom_icc_node qnm_pcie = {
	.name = "qnm_pcie",
	.channels = 1,
	.buswidth = 16,
	.num_links = 2,
	.link_nodes = { &qns_gem_noc_cnoc, &qns_llcc },
};

static struct qcom_icc_node qnm_snoc_gc = {
	.name = "qnm_snoc_gc",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_llcc },
};

static struct qcom_icc_node qnm_snoc_sf = {
	.name = "qnm_snoc_sf",
	.channels = 1,
	.buswidth = 16,
	.num_links = 3,
	.link_nodes = { &qns_gem_noc_cnoc, &qns_llcc,
			&qns_pcie },
};

static struct qcom_icc_node qnm_lpiaon_noc = {
	.name = "qnm_lpiaon_noc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qns_lpass_ag_noc_gemnoc },
};

static struct qcom_icc_node qnm_lpass_lpinoc = {
	.name = "qnm_lpass_lpinoc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qns_lpass_aggnoc },
};

static struct qcom_icc_node qxm_lpinoc_dsp_axim = {
	.name = "qxm_lpinoc_dsp_axim",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qns_lpi_aon_noc },
};

static struct qcom_icc_node llcc_mc = {
	.name = "llcc_mc",
	.channels = 4,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &ebi },
};

static struct qcom_icc_node qnm_camnoc_hf = {
	.name = "qnm_camnoc_hf",
	.channels = 2,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_mem_noc_hf },
};

static struct qcom_icc_node qnm_camnoc_icp = {
	.name = "qnm_camnoc_icp",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_mem_noc_sf },
};

static struct qcom_icc_node qnm_camnoc_sf = {
	.name = "qnm_camnoc_sf",
	.channels = 2,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_mem_noc_sf },
};

static struct qcom_icc_node qnm_mdp = {
	.name = "qnm_mdp",
	.channels = 2,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_mem_noc_hf },
};

static struct qcom_icc_node qnm_vapss_hcp = {
	.name = "qnm_vapss_hcp",
	.channels = 1,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_mem_noc_sf },
};

static struct qcom_icc_node qnm_video = {
	.name = "qnm_video",
	.channels = 2,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_mem_noc_sf },
};

static struct qcom_icc_node qnm_video_cv_cpu = {
	.name = "qnm_video_cv_cpu",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_mem_noc_sf },
};

static struct qcom_icc_node qnm_video_cvp = {
	.name = "qnm_video_cvp",
	.channels = 1,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_mem_noc_sf },
};

static struct qcom_icc_node qnm_video_v_cpu = {
	.name = "qnm_video_v_cpu",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_mem_noc_sf },
};

static struct qcom_icc_node qsm_mnoc_cfg = {
	.name = "qsm_mnoc_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &srvc_mnoc },
};

static struct qcom_icc_node qxm_nsp = {
	.name = "qxm_nsp",
	.channels = 2,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_nsp_gemnoc },
};

static struct qcom_icc_node qsm_pcie_anoc_cfg = {
	.name = "qsm_pcie_anoc_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &srvc_pcie_aggre_noc },
};

static struct qcom_icc_node xm_pcie3_0 = {
	.name = "xm_pcie3_0",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_pcie_mem_noc },
};

static struct qcom_icc_node xm_pcie3_1 = {
	.name = "xm_pcie3_1",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qns_pcie_mem_noc },
};

static struct qcom_icc_node qhm_gic = {
	.name = "qhm_gic",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &qns_gemnoc_sf },
};

static struct qcom_icc_node qnm_aggre1_noc = {
	.name = "qnm_aggre1_noc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qns_gemnoc_sf },
};

static struct qcom_icc_node qnm_aggre2_noc = {
	.name = "qnm_aggre2_noc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qns_gemnoc_sf },
};

static struct qcom_icc_node xm_gic = {
	.name = "xm_gic",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_gemnoc_gc },
};

static struct qcom_icc_node qns_a1noc_snoc = {
	.name = "qns_a1noc_snoc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qnm_aggre1_noc },
};

static struct qcom_icc_node qns_a2noc_snoc = {
	.name = "qns_a2noc_snoc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qnm_aggre2_noc },
};

static struct qcom_icc_node qup0_core_slave = {
	.name = "qup0_core_slave",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qup1_core_slave = {
	.name = "qup1_core_slave",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qup2_core_slave = {
	.name = "qup2_core_slave",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_ahb2phy0 = {
	.name = "qhs_ahb2phy0",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_ahb2phy1 = {
	.name = "qhs_ahb2phy1",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_apss = {
	.name = "qhs_apss",
	.channels = 1,
	.buswidth = 8,
};

static struct qcom_icc_node qhs_camera_cfg = {
	.name = "qhs_camera_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_clk_ctl = {
	.name = "qhs_clk_ctl",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_cpr_cx = {
	.name = "qhs_cpr_cx",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_cpr_mmcx = {
	.name = "qhs_cpr_mmcx",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_cpr_mxa = {
	.name = "qhs_cpr_mxa",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_cpr_mxc = {
	.name = "qhs_cpr_mxc",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_cpr_nspcx = {
	.name = "qhs_cpr_nspcx",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_crypto0_cfg = {
	.name = "qhs_crypto0_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_cx_rdpm = {
	.name = "qhs_cx_rdpm",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_display_cfg = {
	.name = "qhs_display_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_gpuss_cfg = {
	.name = "qhs_gpuss_cfg",
	.channels = 1,
	.buswidth = 8,
};

static struct qcom_icc_node qhs_i2c = {
	.name = "qhs_i2c",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_imem_cfg = {
	.name = "qhs_imem_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_ipa = {
	.name = "qhs_ipa",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_ipc_router = {
	.name = "qhs_ipc_router",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_mss_cfg = {
	.name = "qhs_mss_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_mx_rdpm = {
	.name = "qhs_mx_rdpm",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_pcie0_cfg = {
	.name = "qhs_pcie0_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_pcie1_cfg = {
	.name = "qhs_pcie1_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_pdm = {
	.name = "qhs_pdm",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_pimem_cfg = {
	.name = "qhs_pimem_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_prng = {
	.name = "qhs_prng",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_qdss_cfg = {
	.name = "qhs_qdss_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_qspi = {
	.name = "qhs_qspi",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_qup1 = {
	.name = "qhs_qup1",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_qup2 = {
	.name = "qhs_qup2",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_sdc2 = {
	.name = "qhs_sdc2",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_sdc4 = {
	.name = "qhs_sdc4",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_spss_cfg = {
	.name = "qhs_spss_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_tcsr = {
	.name = "qhs_tcsr",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_tlmm = {
	.name = "qhs_tlmm",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_ufs_mem_cfg = {
	.name = "qhs_ufs_mem_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_usb3_0 = {
	.name = "qhs_usb3_0",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_venus_cfg = {
	.name = "qhs_venus_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_vsense_ctrl_cfg = {
	.name = "qhs_vsense_ctrl_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qss_lpass_qtb_cfg = {
	.name = "qss_lpass_qtb_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qss_mnoc_cfg = {
	.name = "qss_mnoc_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &qsm_mnoc_cfg },
};

static struct qcom_icc_node qss_nsp_qtb_cfg = {
	.name = "qss_nsp_qtb_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qss_pcie_anoc_cfg = {
	.name = "qss_pcie_anoc_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &qsm_pcie_anoc_cfg },
};

static struct qcom_icc_node xs_qdss_stm = {
	.name = "xs_qdss_stm",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node xs_sys_tcu_cfg = {
	.name = "xs_sys_tcu_cfg",
	.channels = 1,
	.buswidth = 8,
};

static struct qcom_icc_node qhs_aoss = {
	.name = "qhs_aoss",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qhs_tme_cfg = {
	.name = "qhs_tme_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qss_cfg = {
	.name = "qss_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &qsm_cfg },
};

static struct qcom_icc_node qss_ddrss_cfg = {
	.name = "qss_ddrss_cfg",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qxs_boot_imem = {
	.name = "qxs_boot_imem",
	.channels = 1,
	.buswidth = 8,
};

static struct qcom_icc_node qxs_imem = {
	.name = "qxs_imem",
	.channels = 1,
	.buswidth = 8,
};

static struct qcom_icc_node xs_pcie_0 = {
	.name = "xs_pcie_0",
	.channels = 1,
	.buswidth = 8,
};

static struct qcom_icc_node xs_pcie_1 = {
	.name = "xs_pcie_1",
	.channels = 1,
	.buswidth = 16,
};

static struct qcom_icc_node qns_gem_noc_cnoc = {
	.name = "qns_gem_noc_cnoc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qnm_gemnoc_cnoc },
};

static struct qcom_icc_node qns_llcc = {
	.name = "qns_llcc",
	.channels = 4,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &llcc_mc },
};

static struct qcom_icc_node qns_pcie = {
	.name = "qns_pcie",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qnm_gemnoc_pcie },
};

static struct qcom_icc_node qns_lpass_ag_noc_gemnoc = {
	.name = "qns_lpass_ag_noc_gemnoc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qnm_lpass_gemnoc },
};

static struct qcom_icc_node qns_lpass_aggnoc = {
	.name = "qns_lpass_aggnoc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qnm_lpiaon_noc },
};

static struct qcom_icc_node qns_lpi_aon_noc = {
	.name = "qns_lpi_aon_noc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qnm_lpass_lpinoc },
};

static struct qcom_icc_node ebi = {
	.name = "ebi",
	.channels = 4,
	.buswidth = 4,
};

static struct qcom_icc_node qns_mem_noc_hf = {
	.name = "qns_mem_noc_hf",
	.channels = 2,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qnm_mnoc_hf },
};

static struct qcom_icc_node qns_mem_noc_sf = {
	.name = "qns_mem_noc_sf",
	.channels = 2,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qnm_mnoc_sf },
};

static struct qcom_icc_node srvc_mnoc = {
	.name = "srvc_mnoc",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qns_nsp_gemnoc = {
	.name = "qns_nsp_gemnoc",
	.channels = 2,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qnm_nsp_gemnoc },
};

static struct qcom_icc_node qns_pcie_mem_noc = {
	.name = "qns_pcie_mem_noc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qnm_pcie },
};

static struct qcom_icc_node srvc_pcie_aggre_noc = {
	.name = "srvc_pcie_aggre_noc",
	.channels = 1,
	.buswidth = 4,
};

static struct qcom_icc_node qns_gemnoc_gc = {
	.name = "qns_gemnoc_gc",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qnm_snoc_gc },
};

static struct qcom_icc_node qns_gemnoc_sf = {
	.name = "qns_gemnoc_sf",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qnm_snoc_sf },
};

static struct qcom_icc_node qnm_mnoc_hf_disp = {
	.name = "qnm_mnoc_hf_disp",
	.channels = 2,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_llcc_disp },
};

static struct qcom_icc_node qnm_pcie_disp = {
	.name = "qnm_pcie_disp",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qns_llcc_disp },
};

static struct qcom_icc_node llcc_mc_disp = {
	.name = "llcc_mc_disp",
	.channels = 4,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &ebi_disp },
};

static struct qcom_icc_node qnm_mdp_disp = {
	.name = "qnm_mdp_disp",
	.channels = 2,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_mem_noc_hf_disp },
};

static struct qcom_icc_node qns_llcc_disp = {
	.name = "qns_llcc_disp",
	.channels = 4,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &llcc_mc_disp },
};

static struct qcom_icc_node ebi_disp = {
	.name = "ebi_disp",
	.channels = 4,
	.buswidth = 4,
};

static struct qcom_icc_node qns_mem_noc_hf_disp = {
	.name = "qns_mem_noc_hf_disp",
	.channels = 2,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qnm_mnoc_hf_disp },
};

#define SM8550_IFE_LINKS(n) \
	static struct qcom_icc_node qnm_mnoc_hf_cam_ife_##n = { \
		.name = "qnm_mnoc_hf_cam_ife_" #n, \
		.channels = 2, \
		.buswidth = 32, \
		.num_links = 1, \
		.link_nodes = { &qns_llcc_cam_ife_##n }, \
	}; \
	static struct qcom_icc_node qnm_mnoc_sf_cam_ife_##n = { \
		.name = "qnm_mnoc_sf_cam_ife_" #n, \
		.channels = 2, \
		.buswidth = 32, \
		.num_links = 1, \
		.link_nodes = { &qns_llcc_cam_ife_##n }, \
	}; \
	static struct qcom_icc_node qnm_pcie_cam_ife_##n = { \
		.name = "qnm_pcie_cam_ife_" #n, \
		.channels = 1, \
		.buswidth = 16, \
		.num_links = 1, \
		.link_nodes = { &qns_llcc_cam_ife_##n }, \
	}; \
	static struct qcom_icc_node llcc_mc_cam_ife_##n = { \
		.name = "llcc_mc_cam_ife_" #n, \
		.channels = 4, \
		.buswidth = 4, \
		.num_links = 1, \
		.link_nodes = { &ebi_cam_ife_##n }, \
	}; \
	static struct qcom_icc_node qnm_camnoc_hf_cam_ife_##n = { \
		.name = "qnm_camnoc_hf_cam_ife_" #n, \
		.channels = 2, \
		.buswidth = 32, \
		.num_links = 1, \
		.link_nodes = { &qns_mem_noc_hf_cam_ife_##n }, \
	}; \
	static struct qcom_icc_node qnm_camnoc_icp_cam_ife_##n = { \
		.name = "qnm_camnoc_icp_cam_ife_" #n, \
		.channels = 1, \
		.buswidth = 8, \
		.num_links = 1, \
		.link_nodes = { &qns_mem_noc_sf_cam_ife_##n }, \
	}; \
	static struct qcom_icc_node qnm_camnoc_sf_cam_ife_##n = { \
		.name = "qnm_camnoc_sf_cam_ife_" #n, \
		.channels = 2, \
		.buswidth = 32, \
		.num_links = 1, \
		.link_nodes = { &qns_mem_noc_sf_cam_ife_##n }, \
	}; \
	static struct qcom_icc_node qns_llcc_cam_ife_##n = { \
		.name = "qns_llcc_cam_ife_" #n, \
		.channels = 4, \
		.buswidth = 16, \
		.num_links = 1, \
		.link_nodes = { &llcc_mc_cam_ife_##n }, \
	}; \
	static struct qcom_icc_node ebi_cam_ife_##n = { \
		.name = "ebi_cam_ife_" #n, \
		.channels = 4, \
		.buswidth = 4, \
	}; \
	static struct qcom_icc_node qns_mem_noc_hf_cam_ife_##n = { \
		.name = "qns_mem_noc_hf_cam_ife_" #n, \
		.channels = 2, \
		.buswidth = 32, \
		.num_links = 1, \
		.link_nodes = { &qnm_mnoc_hf_cam_ife_##n }, \
	}; \
	static struct qcom_icc_node qns_mem_noc_sf_cam_ife_##n = { \
		.name = "qns_mem_noc_sf_cam_ife_" #n, \
		.channels = 2, \
		.buswidth = 32, \
		.num_links = 1, \
		.link_nodes = { &qnm_mnoc_sf_cam_ife_##n }, \
	};

SM8550_IFE_LINKS(0)
SM8550_IFE_LINKS(1)
SM8550_IFE_LINKS(2)

#undef SM8550_IFE_LINKS

static struct qcom_icc_bcm bcm_acv = {
	.name = "ACV",
	.enable_mask = 0x8,
	.perf_mode_mask = 0x2,
	.num_nodes = 1,
	.nodes = { &ebi },
};

static struct qcom_icc_bcm bcm_ce0 = {
	.name = "CE0",
	.num_nodes = 1,
	.nodes = { &qxm_crypto },
};

static struct qcom_icc_bcm bcm_cn0 = {
	.name = "CN0",
	.enable_mask = 0x1,
	.keepalive = true,
	.num_nodes = 54,
	.nodes = { &qsm_cfg, &qhs_ahb2phy0,
		   &qhs_ahb2phy1, &qhs_apss,
		   &qhs_camera_cfg, &qhs_clk_ctl,
		   &qhs_cpr_cx, &qhs_cpr_mmcx,
		   &qhs_cpr_mxa, &qhs_cpr_mxc,
		   &qhs_cpr_nspcx, &qhs_crypto0_cfg,
		   &qhs_cx_rdpm, &qhs_gpuss_cfg,
		   &qhs_i2c, &qhs_imem_cfg,
		   &qhs_ipa, &qhs_ipc_router,
		   &qhs_mss_cfg, &qhs_mx_rdpm,
		   &qhs_pcie0_cfg, &qhs_pcie1_cfg,
		   &qhs_pdm, &qhs_pimem_cfg,
		   &qhs_prng, &qhs_qdss_cfg,
		   &qhs_qspi, &qhs_qup1,
		   &qhs_qup2, &qhs_sdc2,
		   &qhs_sdc4, &qhs_spss_cfg,
		   &qhs_tcsr, &qhs_tlmm,
		   &qhs_ufs_mem_cfg, &qhs_usb3_0,
		   &qhs_venus_cfg, &qhs_vsense_ctrl_cfg,
		   &qss_lpass_qtb_cfg, &qss_mnoc_cfg,
		   &qss_nsp_qtb_cfg, &qss_pcie_anoc_cfg,
		   &xs_qdss_stm, &xs_sys_tcu_cfg,
		   &qnm_gemnoc_cnoc, &qnm_gemnoc_pcie,
		   &qhs_aoss, &qhs_tme_cfg,
		   &qss_cfg, &qss_ddrss_cfg,
		   &qxs_boot_imem, &qxs_imem,
		   &xs_pcie_0, &xs_pcie_1 },
};

static struct qcom_icc_bcm bcm_cn1 = {
	.name = "CN1",
	.num_nodes = 1,
	.nodes = { &qhs_display_cfg },
};

static struct qcom_icc_bcm bcm_cn0_downstream = {
	.name = "CN0",
	.enable_mask = 0x1,
	.keepalive = true,
	.num_nodes = 51,
	.nodes = { &qsm_cfg, &qhs_ahb2phy0,
		   &qhs_ahb2phy1, &qhs_apss,
		   &qhs_camera_cfg, &qhs_clk_ctl,
		   &qhs_cpr_cx, &qhs_cpr_mmcx,
		   &qhs_cpr_mxa, &qhs_cpr_mxc,
		   &qhs_cpr_nspcx, &qhs_crypto0_cfg,
		   &qhs_cx_rdpm, &qhs_gpuss_cfg,
		   &qhs_imem_cfg, &qhs_ipa,
		   &qhs_ipc_router, &qhs_mss_cfg,
		   &qhs_mx_rdpm, &qhs_pcie0_cfg,
		   &qhs_pcie1_cfg, &qhs_pdm,
		   &qhs_pimem_cfg, &qhs_prng,
		   &qhs_qdss_cfg, &qhs_qspi,
		   &qhs_sdc2, &qhs_sdc4,
		   &qhs_spss_cfg, &qhs_tcsr,
		   &qhs_tlmm, &qhs_ufs_mem_cfg,
		   &qhs_usb3_0, &qhs_venus_cfg,
		   &qhs_vsense_ctrl_cfg, &qss_lpass_qtb_cfg,
		   &qss_mnoc_cfg, &qss_nsp_qtb_cfg,
		   &qss_pcie_anoc_cfg, &xs_qdss_stm,
		   &xs_sys_tcu_cfg, &qnm_gemnoc_cnoc,
		   &qnm_gemnoc_pcie, &qhs_aoss,
		   &qhs_tme_cfg, &qss_cfg,
		   &qss_ddrss_cfg, &qxs_boot_imem,
		   &qxs_imem, &xs_pcie_0,
		   &xs_pcie_1 },
};

static struct qcom_icc_bcm bcm_cn1_downstream = {
	.name = "CN1",
	.num_nodes = 4,
	.nodes = { &qhs_display_cfg, &qhs_i2c,
		   &qhs_qup1, &qhs_qup2 },
};

static struct qcom_icc_bcm bcm_co0 = {
	.name = "CO0",
	.enable_mask = 0x1,
	.num_nodes = 2,
	.nodes = { &qxm_nsp, &qns_nsp_gemnoc },
};

static struct qcom_icc_bcm bcm_lp0 = {
	.name = "LP0",
	.num_nodes = 2,
	.nodes = { &qnm_lpass_lpinoc, &qns_lpass_aggnoc },
};

static struct qcom_icc_bcm bcm_mc0 = {
	.name = "MC0",
	.keepalive = true,
	.num_nodes = 1,
	.nodes = { &ebi },
};

static struct qcom_icc_bcm bcm_mm0 = {
	.name = "MM0",
	.num_nodes = 1,
	.nodes = { &qns_mem_noc_hf },
};

static struct qcom_icc_bcm bcm_mm1 = {
	.name = "MM1",
	.enable_mask = 0x1,
	.num_nodes = 8,
	.nodes = { &qnm_camnoc_hf, &qnm_camnoc_icp,
		   &qnm_camnoc_sf, &qnm_vapss_hcp,
		   &qnm_video_cv_cpu, &qnm_video_cvp,
		   &qnm_video_v_cpu, &qns_mem_noc_sf },
};

static struct qcom_icc_bcm bcm_qup0 = {
	.name = "QUP0",
	.keepalive = true,
	.vote_scale = 1,
	.num_nodes = 1,
	.nodes = { &qup0_core_slave },
};

static struct qcom_icc_bcm bcm_qup1 = {
	.name = "QUP1",
	.keepalive = true,
	.vote_scale = 1,
	.num_nodes = 1,
	.nodes = { &qup1_core_slave },
};

static struct qcom_icc_bcm bcm_qup2 = {
	.name = "QUP2",
	.keepalive = true,
	.vote_scale = 1,
	.num_nodes = 1,
	.nodes = { &qup2_core_slave },
};

static struct qcom_icc_bcm bcm_sh0 = {
	.name = "SH0",
	.keepalive = true,
	.num_nodes = 1,
	.nodes = { &qns_llcc },
};

static struct qcom_icc_bcm bcm_sh1 = {
	.name = "SH1",
	.enable_mask = 0x1,
	.num_nodes = 13,
	.nodes = { &alm_gpu_tcu, &alm_sys_tcu,
		   &chm_apps, &qnm_gpu,
		   &qnm_mdsp, &qnm_mnoc_hf,
		   &qnm_mnoc_sf, &qnm_nsp_gemnoc,
		   &qnm_pcie, &qnm_snoc_gc,
		   &qnm_snoc_sf, &qns_gem_noc_cnoc,
		   &qns_pcie },
};

static struct qcom_icc_bcm bcm_sn0 = {
	.name = "SN0",
	.keepalive = true,
	.num_nodes = 1,
	.nodes = { &qns_gemnoc_sf },
};

static struct qcom_icc_bcm bcm_sn1 = {
	.name = "SN1",
	.enable_mask = 0x1,
	.num_nodes = 3,
	.nodes = { &qhm_gic, &xm_gic,
		   &qns_gemnoc_gc },
};

static struct qcom_icc_bcm bcm_sn2 = {
	.name = "SN2",
	.num_nodes = 1,
	.nodes = { &qnm_aggre1_noc },
};

static struct qcom_icc_bcm bcm_sn3 = {
	.name = "SN3",
	.num_nodes = 1,
	.nodes = { &qnm_aggre2_noc },
};

static struct qcom_icc_bcm bcm_sn7 = {
	.name = "SN7",
	.num_nodes = 1,
	.nodes = { &qns_pcie_mem_noc },
};

static struct qcom_icc_bcm bcm_acv_disp = {
	.name = "ACV",
	.voter_idx = 1,
	.enable_mask = 0x1,
	.perf_mode_mask = 0x2,
	.num_nodes = 1,
	.nodes = { &ebi_disp },
};

static struct qcom_icc_bcm bcm_mc0_disp = {
	.name = "MC0",
	.voter_idx = 1,
	.num_nodes = 1,
	.nodes = { &ebi_disp },
};

static struct qcom_icc_bcm bcm_mm0_disp = {
	.name = "MM0",
	.voter_idx = 1,
	.num_nodes = 1,
	.nodes = { &qns_mem_noc_hf_disp },
};

static struct qcom_icc_bcm bcm_sh0_disp = {
	.name = "SH0",
	.voter_idx = 1,
	.num_nodes = 1,
	.nodes = { &qns_llcc_disp },
};

static struct qcom_icc_bcm bcm_sh1_disp = {
	.name = "SH1",
	.voter_idx = 1,
	.enable_mask = 0x1,
	.num_nodes = 2,
	.nodes = { &qnm_mnoc_hf_disp, &qnm_pcie_disp },
};

#define SM8550_IFE_BCMS(n,idx) \
	static struct qcom_icc_bcm bcm_acv_cam_ife_##n = { \
		.name = "ACV", \
		.voter_idx = idx, \
		.num_nodes = 1, \
		.nodes = { &ebi_cam_ife_##n }, \
	}; \
	static struct qcom_icc_bcm bcm_mc0_cam_ife_##n = { \
		.name = "MC0", \
		.voter_idx = idx, \
		.num_nodes = 1, \
		.nodes = { &ebi_cam_ife_##n }, \
	}; \
	static struct qcom_icc_bcm bcm_mm0_cam_ife_##n = { \
		.name = "MM0", \
		.voter_idx = idx, \
		.num_nodes = 1, \
		.nodes = { &qns_mem_noc_hf_cam_ife_##n }, \
	}; \
	static struct qcom_icc_bcm bcm_mm1_cam_ife_##n = { \
		.name = "MM1", \
		.voter_idx = idx, \
		.enable_mask = 0x1, \
		.num_nodes = 4, \
		.nodes = { &qnm_camnoc_hf_cam_ife_##n, &qnm_camnoc_icp_cam_ife_##n, \
			&qnm_camnoc_sf_cam_ife_##n, &qns_mem_noc_sf_cam_ife_##n }, \
	}; \
	static struct qcom_icc_bcm bcm_sh0_cam_ife_##n = { \
		.name = "SH0", \
		.voter_idx = idx, \
		.num_nodes = 1, \
		.nodes = { &qns_llcc_cam_ife_##n }, \
	}; \
	static struct qcom_icc_bcm bcm_sh1_cam_ife_##n = { \
		.name = "SH1", \
		.voter_idx = idx, \
		.enable_mask = 0x1, \
		.num_nodes = 3, \
		.nodes = { &qnm_mnoc_hf_cam_ife_##n, &qnm_mnoc_sf_cam_ife_##n, \
			&qnm_pcie_cam_ife_##n }, \
	};

SM8550_IFE_BCMS(0,2)
SM8550_IFE_BCMS(1,3)
SM8550_IFE_BCMS(2,4)

#undef SM8550_IFE_BCMS

/* Downstream numbers nodes globally; each provider maps only the IDs it owns. */
static const qcom_icc_id_map sm8550_aggre1_noc_downstream_ids[]={
	{6,MASTER_QSPI_0},{7,MASTER_QUP_1},{50,MASTER_SDCC_4},{51,MASTER_UFS_MEM},{52,MASTER_USB3_0},{553,SLAVE_A1NOC_SNOC},
};

static const qcom_icc_id_map sm8550_aggre2_noc_downstream_ids[]={
	{5,MASTER_QDSS_BAM},{8,MASTER_QUP_2},{39,MASTER_CRYPTO},{40,MASTER_IPA},{43,MASTER_SP},
	{47,MASTER_QDSS_ETR},{48,MASTER_QDSS_ETR_1},{49,MASTER_SDCC_2},{554,SLAVE_A2NOC_SNOC},
};

static const qcom_icc_id_map sm8550_clk_virt_downstream_ids[]={
	{36,MASTER_QUP_CORE_0},{37,MASTER_QUP_CORE_1},{38,MASTER_QUP_CORE_2},
	{573,SLAVE_QUP_CORE_0},{574,SLAVE_QUP_CORE_1},{575,SLAVE_QUP_CORE_2},
};

static const qcom_icc_id_map sm8550_config_noc_downstream_ids[]={
	{33,MASTER_CNOC_CFG},{513,SLAVE_AHB2PHY_SOUTH},{514,SLAVE_AHB2PHY_NORTH},{516,SLAVE_APPSS},{517,SLAVE_CAMERA_CFG},
	{518,SLAVE_CLK_CTL},{519,SLAVE_RBCPR_CX_CFG},{520,SLAVE_RBCPR_MMCX_CFG},{521,SLAVE_RBCPR_MXA_CFG},{522,SLAVE_RBCPR_MXC_CFG},
	{523,SLAVE_CPR_NSPCX},{524,SLAVE_CRYPTO_0_CFG},{525,SLAVE_CX_RDPM},{526,SLAVE_DISPLAY_CFG},{527,SLAVE_GFX3D_CFG},
	{528,SLAVE_I2C},{529,SLAVE_IMEM_CFG},{530,SLAVE_IPA_CFG},{531,SLAVE_IPC_ROUTER_CFG},{532,SLAVE_CNOC_MSS},
	{533,SLAVE_MX_RDPM},{534,SLAVE_PCIE_0_CFG},{535,SLAVE_PCIE_1_CFG},{536,SLAVE_PDM},{537,SLAVE_PIMEM_CFG},
	{538,SLAVE_PRNG},{539,SLAVE_QDSS_CFG},{540,SLAVE_QSPI_0},{541,SLAVE_QUP_1},{542,SLAVE_QUP_2},
	{543,SLAVE_SDCC_2},{544,SLAVE_SDCC_4},{545,SLAVE_SPSS_CFG},{546,SLAVE_TCSR},{547,SLAVE_TLMM},
	{549,SLAVE_UFS_MEM_CFG},{550,SLAVE_USB3_0},{551,SLAVE_VENUS_CFG},{552,SLAVE_VSENSE_CTRL_CFG},{569,SLAVE_LPASS_QTB_CFG},
	{570,SLAVE_CNOC_MNOC_CFG},{571,SLAVE_NSP_QTB_CFG},{572,SLAVE_PCIE_ANOC_CFG},{582,SLAVE_QDSS_STM},{583,SLAVE_TCU},
};

static const qcom_icc_id_map sm8550_cnoc_main_downstream_ids[]={
	{14,MASTER_GEM_NOC_CNOC},{15,MASTER_GEM_NOC_PCIE_SNOC},{515,SLAVE_AOSS},{548,SLAVE_TME_CFG},{567,SLAVE_CNOC_CFG},
	{568,SLAVE_DDRSS_CFG},{576,SLAVE_BOOT_IMEM},{577,SLAVE_IMEM},{580,SLAVE_PCIE_0},{581,SLAVE_PCIE_1},
};

static const qcom_icc_id_map sm8550_gem_noc_downstream_ids[]={
	{0,MASTER_GPU_TCU},{1,MASTER_SYS_TCU},{2,MASTER_APPSS_PROC},{16,MASTER_GFX3D},{17,MASTER_LPASS_GEM_NOC},
	{21,MASTER_MSS_PROC},{22,MASTER_MNOC_HF_MEM_NOC},{23,MASTER_MNOC_SF_MEM_NOC},{24,MASTER_COMPUTE_NOC},{25,MASTER_ANOC_PCIE_GEM_NOC},
	{26,MASTER_SNOC_GC_MEM_NOC},{27,MASTER_SNOC_SF_MEM_NOC},{555,SLAVE_GEM_NOC_CNOC},{558,SLAVE_LLCC},{565,SLAVE_MEM_NOC_PCIE_SNOC},
	{1002,MASTER_MNOC_HF_MEM_NOC_DISP},{1003,MASTER_ANOC_PCIE_GEM_NOC_DISP},{1513,SLAVE_LLCC_DISP},
	{2004,MASTER_MNOC_HF_MEM_NOC_CAM_IFE_0},{2005,MASTER_MNOC_SF_MEM_NOC_CAM_IFE_0},{2006,MASTER_ANOC_PCIE_GEM_NOC_CAM_IFE_0},{2513,SLAVE_LLCC_CAM_IFE_0},
	{3004,MASTER_MNOC_HF_MEM_NOC_CAM_IFE_1},{3005,MASTER_MNOC_SF_MEM_NOC_CAM_IFE_1},{3006,MASTER_ANOC_PCIE_GEM_NOC_CAM_IFE_1},{3513,SLAVE_LLCC_CAM_IFE_1},
	{4004,MASTER_MNOC_HF_MEM_NOC_CAM_IFE_2},{4005,MASTER_MNOC_SF_MEM_NOC_CAM_IFE_2},{4006,MASTER_ANOC_PCIE_GEM_NOC_CAM_IFE_2},{4513,SLAVE_LLCC_CAM_IFE_2},
};

static const qcom_icc_id_map sm8550_lpass_ag_noc_downstream_ids[]={
	{19,MASTER_LPIAON_NOC},{559,SLAVE_LPASS_GEM_NOC},
};

static const qcom_icc_id_map sm8550_lpass_lpiaon_noc_downstream_ids[]={
	{18,MASTER_LPASS_LPINOC},{560,SLAVE_LPIAON_NOC_LPASS_AG_NOC},
};

static const qcom_icc_id_map sm8550_lpass_lpicx_noc_downstream_ids[]={
	{41,MASTER_LPASS_PROC},{561,SLAVE_LPICX_NOC_LPIAON_NOC},
};

static const qcom_icc_id_map sm8550_mc_virt_downstream_ids[]={
	{3,MASTER_LLCC},{512,SLAVE_EBI1},{1000,MASTER_LLCC_DISP},{1512,SLAVE_EBI1_DISP},
	{2000,MASTER_LLCC_CAM_IFE_0},{2512,SLAVE_EBI1_CAM_IFE_0},{3000,MASTER_LLCC_CAM_IFE_1},{3512,SLAVE_EBI1_CAM_IFE_1},
	{4000,MASTER_LLCC_CAM_IFE_2},{4512,SLAVE_EBI1_CAM_IFE_2},
};

static const qcom_icc_id_map sm8550_mmss_noc_downstream_ids[]={
	{11,MASTER_CAMNOC_HF},{12,MASTER_CAMNOC_ICP},{13,MASTER_CAMNOC_SF},{20,MASTER_MDP},{28,MASTER_CDSP_HCP},
	{29,MASTER_VIDEO},{30,MASTER_VIDEO_CV_PROC},{31,MASTER_VIDEO_PROC},{32,MASTER_VIDEO_V_PROC},{34,MASTER_CNOC_MNOC_CFG},
	{562,SLAVE_MNOC_HF_MEM_NOC},{563,SLAVE_MNOC_SF_MEM_NOC},{578,SLAVE_SERVICE_MNOC},{1001,MASTER_MDP_DISP},{1514,SLAVE_MNOC_HF_MEM_NOC_DISP},
	{2001,MASTER_CAMNOC_HF_CAM_IFE_0},{2002,MASTER_CAMNOC_ICP_CAM_IFE_0},{2003,MASTER_CAMNOC_SF_CAM_IFE_0},{2514,SLAVE_MNOC_HF_MEM_NOC_CAM_IFE_0},{2515,SLAVE_MNOC_SF_MEM_NOC_CAM_IFE_0},
	{3001,MASTER_CAMNOC_HF_CAM_IFE_1},{3002,MASTER_CAMNOC_ICP_CAM_IFE_1},{3003,MASTER_CAMNOC_SF_CAM_IFE_1},{3514,SLAVE_MNOC_HF_MEM_NOC_CAM_IFE_1},{3515,SLAVE_MNOC_SF_MEM_NOC_CAM_IFE_1},
	{4001,MASTER_CAMNOC_HF_CAM_IFE_2},{4002,MASTER_CAMNOC_ICP_CAM_IFE_2},{4003,MASTER_CAMNOC_SF_CAM_IFE_2},{4514,SLAVE_MNOC_HF_MEM_NOC_CAM_IFE_2},{4515,SLAVE_MNOC_SF_MEM_NOC_CAM_IFE_2},
};

static const qcom_icc_id_map sm8550_nsp_noc_downstream_ids[]={
	{42,MASTER_CDSP_PROC},{564,SLAVE_CDSP_MEM_NOC},
};

static const qcom_icc_id_map sm8550_pcie_anoc_downstream_ids[]={
	{35,MASTER_PCIE_ANOC_CFG},{45,MASTER_PCIE_0},{46,MASTER_PCIE_1},{566,SLAVE_ANOC_PCIE_GEM_NOC},{579,SLAVE_SERVICE_PCIE_ANOC},
};

static const qcom_icc_id_map sm8550_system_noc_downstream_ids[]={
	{4,MASTER_GIC_AHB},{9,MASTER_A1NOC_SNOC},{10,MASTER_A2NOC_SNOC},{44,MASTER_GIC},{556,SLAVE_SNOC_GEM_NOC_GC},{557,SLAVE_SNOC_GEM_NOC_SF},
};

static const char*const sm8550_shared_voters[]={
	"hlos","disp","cam_ife_0","cam_ife_1","cam_ife_2",
};

#define SM8550_DESC_DOWNSTREAM_IDS(_ids) \
	.downstream_ids=_ids, \
	.num_downstream_ids=ARRAY_SIZE(_ids),

#define SM8550_DESC_DOWNSTREAM_IDS_SHARED(_ids) \
	SM8550_DESC_DOWNSTREAM_IDS(_ids) \
	.voters = sm8550_shared_voters, \
	.num_voters = ARRAY_SIZE(sm8550_shared_voters),

#define SM8550_DESC_IDS
#define SM8550_DESC_DOWNSTREAM(_name,_nodes,_bcms,_ids) \
	static const struct qcom_icc_desc _name={ \
		SM8550_DESC_DOWNSTREAM_IDS(_ids) \
		.nodes=_nodes, \
		.num_nodes=ARRAY_SIZE(_nodes), \
		.bcms=_bcms, \
		.num_bcms=ARRAY_SIZE(_bcms), \
	}

static struct qcom_icc_bcm * const aggre1_noc_bcms[] = {
};

static struct qcom_icc_node * const aggre1_noc_nodes[] = {
	[MASTER_QSPI_0] = &qhm_qspi,
	[MASTER_QUP_1] = &qhm_qup1,
	[MASTER_SDCC_4] = &xm_sdc4,
	[MASTER_UFS_MEM] = &xm_ufs_mem,
	[MASTER_USB3_0] = &xm_usb3_0,
	[SLAVE_A1NOC_SNOC] = &qns_a1noc_snoc,
};

static const struct qcom_icc_desc sm8550_aggre1_noc = {
	SM8550_DESC_IDS
	.nodes = aggre1_noc_nodes,
	.num_nodes = ARRAY_SIZE(aggre1_noc_nodes),
	.bcms = aggre1_noc_bcms,
	.num_bcms = ARRAY_SIZE(aggre1_noc_bcms),
};

static struct qcom_icc_bcm * const aggre2_noc_bcms[] = {
	&bcm_ce0,
};

static struct qcom_icc_node * const aggre2_noc_nodes[] = {
	[MASTER_QDSS_BAM] = &qhm_qdss_bam,
	[MASTER_QUP_2] = &qhm_qup2,
	[MASTER_CRYPTO] = &qxm_crypto,
	[MASTER_IPA] = &qxm_ipa,
	[MASTER_SP] = &qxm_sp,
	[MASTER_QDSS_ETR] = &xm_qdss_etr_0,
	[MASTER_QDSS_ETR_1] = &xm_qdss_etr_1,
	[MASTER_SDCC_2] = &xm_sdc2,
	[SLAVE_A2NOC_SNOC] = &qns_a2noc_snoc,
};

static const struct qcom_icc_desc sm8550_aggre2_noc = {
	SM8550_DESC_IDS
	.nodes = aggre2_noc_nodes,
	.num_nodes = ARRAY_SIZE(aggre2_noc_nodes),
	.bcms = aggre2_noc_bcms,
	.num_bcms = ARRAY_SIZE(aggre2_noc_bcms),
};

static struct qcom_icc_bcm * const clk_virt_bcms[] = {
	&bcm_qup0,
	&bcm_qup1,
	&bcm_qup2,
};

static struct qcom_icc_node * const clk_virt_nodes[] = {
	[MASTER_QUP_CORE_0] = &qup0_core_master,
	[MASTER_QUP_CORE_1] = &qup1_core_master,
	[MASTER_QUP_CORE_2] = &qup2_core_master,
	[SLAVE_QUP_CORE_0] = &qup0_core_slave,
	[SLAVE_QUP_CORE_1] = &qup1_core_slave,
	[SLAVE_QUP_CORE_2] = &qup2_core_slave,
};

static const struct qcom_icc_desc sm8550_clk_virt = {
	SM8550_DESC_IDS
	.nodes = clk_virt_nodes,
	.num_nodes = ARRAY_SIZE(clk_virt_nodes),
	.bcms = clk_virt_bcms,
	.num_bcms = ARRAY_SIZE(clk_virt_bcms),
};

static struct qcom_icc_bcm * const config_noc_bcms[] = {
	&bcm_cn0,
	&bcm_cn1,
};

static struct qcom_icc_node * const config_noc_nodes[] = {
	[MASTER_CNOC_CFG] = &qsm_cfg,
	[SLAVE_AHB2PHY_SOUTH] = &qhs_ahb2phy0,
	[SLAVE_AHB2PHY_NORTH] = &qhs_ahb2phy1,
	[SLAVE_APPSS] = &qhs_apss,
	[SLAVE_CAMERA_CFG] = &qhs_camera_cfg,
	[SLAVE_CLK_CTL] = &qhs_clk_ctl,
	[SLAVE_RBCPR_CX_CFG] = &qhs_cpr_cx,
	[SLAVE_RBCPR_MMCX_CFG] = &qhs_cpr_mmcx,
	[SLAVE_RBCPR_MXA_CFG] = &qhs_cpr_mxa,
	[SLAVE_RBCPR_MXC_CFG] = &qhs_cpr_mxc,
	[SLAVE_CPR_NSPCX] = &qhs_cpr_nspcx,
	[SLAVE_CRYPTO_0_CFG] = &qhs_crypto0_cfg,
	[SLAVE_CX_RDPM] = &qhs_cx_rdpm,
	[SLAVE_DISPLAY_CFG] = &qhs_display_cfg,
	[SLAVE_GFX3D_CFG] = &qhs_gpuss_cfg,
	[SLAVE_I2C] = &qhs_i2c,
	[SLAVE_IMEM_CFG] = &qhs_imem_cfg,
	[SLAVE_IPA_CFG] = &qhs_ipa,
	[SLAVE_IPC_ROUTER_CFG] = &qhs_ipc_router,
	[SLAVE_CNOC_MSS] = &qhs_mss_cfg,
	[SLAVE_MX_RDPM] = &qhs_mx_rdpm,
	[SLAVE_PCIE_0_CFG] = &qhs_pcie0_cfg,
	[SLAVE_PCIE_1_CFG] = &qhs_pcie1_cfg,
	[SLAVE_PDM] = &qhs_pdm,
	[SLAVE_PIMEM_CFG] = &qhs_pimem_cfg,
	[SLAVE_PRNG] = &qhs_prng,
	[SLAVE_QDSS_CFG] = &qhs_qdss_cfg,
	[SLAVE_QSPI_0] = &qhs_qspi,
	[SLAVE_QUP_1] = &qhs_qup1,
	[SLAVE_QUP_2] = &qhs_qup2,
	[SLAVE_SDCC_2] = &qhs_sdc2,
	[SLAVE_SDCC_4] = &qhs_sdc4,
	[SLAVE_SPSS_CFG] = &qhs_spss_cfg,
	[SLAVE_TCSR] = &qhs_tcsr,
	[SLAVE_TLMM] = &qhs_tlmm,
	[SLAVE_UFS_MEM_CFG] = &qhs_ufs_mem_cfg,
	[SLAVE_USB3_0] = &qhs_usb3_0,
	[SLAVE_VENUS_CFG] = &qhs_venus_cfg,
	[SLAVE_VSENSE_CTRL_CFG] = &qhs_vsense_ctrl_cfg,
	[SLAVE_LPASS_QTB_CFG] = &qss_lpass_qtb_cfg,
	[SLAVE_CNOC_MNOC_CFG] = &qss_mnoc_cfg,
	[SLAVE_NSP_QTB_CFG] = &qss_nsp_qtb_cfg,
	[SLAVE_PCIE_ANOC_CFG] = &qss_pcie_anoc_cfg,
	[SLAVE_QDSS_STM] = &xs_qdss_stm,
	[SLAVE_TCU] = &xs_sys_tcu_cfg,
};

static const struct qcom_icc_desc sm8550_config_noc = {
	SM8550_DESC_IDS
	.nodes = config_noc_nodes,
	.num_nodes = ARRAY_SIZE(config_noc_nodes),
	.bcms = config_noc_bcms,
	.num_bcms = ARRAY_SIZE(config_noc_bcms),
};

static struct qcom_icc_bcm * const config_noc_downstream_bcms[] = {
	&bcm_cn0_downstream,
	&bcm_cn1_downstream,
};

static const struct qcom_icc_desc sm8550_config_noc_downstream = {
	SM8550_DESC_DOWNSTREAM_IDS(sm8550_config_noc_downstream_ids)
	.nodes = config_noc_nodes,
	.num_nodes = ARRAY_SIZE(config_noc_nodes),
	.bcms = config_noc_downstream_bcms,
	.num_bcms = ARRAY_SIZE(config_noc_downstream_bcms),
};

static struct qcom_icc_bcm * const cnoc_main_bcms[] = {
	&bcm_cn0,
};

static struct qcom_icc_node * const cnoc_main_nodes[] = {
	[MASTER_GEM_NOC_CNOC] = &qnm_gemnoc_cnoc,
	[MASTER_GEM_NOC_PCIE_SNOC] = &qnm_gemnoc_pcie,
	[SLAVE_AOSS] = &qhs_aoss,
	[SLAVE_TME_CFG] = &qhs_tme_cfg,
	[SLAVE_CNOC_CFG] = &qss_cfg,
	[SLAVE_DDRSS_CFG] = &qss_ddrss_cfg,
	[SLAVE_BOOT_IMEM] = &qxs_boot_imem,
	[SLAVE_IMEM] = &qxs_imem,
	[SLAVE_PCIE_0] = &xs_pcie_0,
	[SLAVE_PCIE_1] = &xs_pcie_1,
};

static const struct qcom_icc_desc sm8550_cnoc_main = {
	SM8550_DESC_IDS
	.nodes = cnoc_main_nodes,
	.num_nodes = ARRAY_SIZE(cnoc_main_nodes),
	.bcms = cnoc_main_bcms,
	.num_bcms = ARRAY_SIZE(cnoc_main_bcms),
};

static struct qcom_icc_bcm * const cnoc_main_downstream_bcms[] = {
	&bcm_cn0_downstream,
};

static const struct qcom_icc_desc sm8550_cnoc_main_downstream = {
	SM8550_DESC_DOWNSTREAM_IDS(sm8550_cnoc_main_downstream_ids)
	.nodes = cnoc_main_nodes,
	.num_nodes = ARRAY_SIZE(cnoc_main_nodes),
	.bcms = cnoc_main_downstream_bcms,
	.num_bcms = ARRAY_SIZE(cnoc_main_downstream_bcms),
};

static struct qcom_icc_bcm * const gem_noc_bcms[] = {
	&bcm_sh0,
	&bcm_sh1,
};

static struct qcom_icc_bcm * const gem_noc_downstream_bcms[] = {
	&bcm_sh0,
	&bcm_sh1,
	&bcm_sh0_disp,
	&bcm_sh1_disp,
	&bcm_sh0_cam_ife_0,
	&bcm_sh1_cam_ife_0,
	&bcm_sh0_cam_ife_1,
	&bcm_sh1_cam_ife_1,
	&bcm_sh0_cam_ife_2,
	&bcm_sh1_cam_ife_2,
};

static struct qcom_icc_node * const gem_noc_nodes[] = {
	[MASTER_GPU_TCU] = &alm_gpu_tcu,
	[MASTER_SYS_TCU] = &alm_sys_tcu,
	[MASTER_APPSS_PROC] = &chm_apps,
	[MASTER_GFX3D] = &qnm_gpu,
	[MASTER_LPASS_GEM_NOC] = &qnm_lpass_gemnoc,
	[MASTER_MSS_PROC] = &qnm_mdsp,
	[MASTER_MNOC_HF_MEM_NOC] = &qnm_mnoc_hf,
	[MASTER_MNOC_SF_MEM_NOC] = &qnm_mnoc_sf,
	[MASTER_COMPUTE_NOC] = &qnm_nsp_gemnoc,
	[MASTER_ANOC_PCIE_GEM_NOC] = &qnm_pcie,
	[MASTER_SNOC_GC_MEM_NOC] = &qnm_snoc_gc,
	[MASTER_SNOC_SF_MEM_NOC] = &qnm_snoc_sf,
	[SLAVE_GEM_NOC_CNOC] = &qns_gem_noc_cnoc,
	[SLAVE_LLCC] = &qns_llcc,
	[SLAVE_MEM_NOC_PCIE_SNOC] = &qns_pcie,
};

static struct qcom_icc_node * const gem_noc_downstream_nodes[] = {
	[MASTER_GPU_TCU] = &alm_gpu_tcu,
	[MASTER_SYS_TCU] = &alm_sys_tcu,
	[MASTER_APPSS_PROC] = &chm_apps,
	[MASTER_GFX3D] = &qnm_gpu,
	[MASTER_LPASS_GEM_NOC] = &qnm_lpass_gemnoc,
	[MASTER_MSS_PROC] = &qnm_mdsp,
	[MASTER_MNOC_HF_MEM_NOC] = &qnm_mnoc_hf,
	[MASTER_MNOC_SF_MEM_NOC] = &qnm_mnoc_sf,
	[MASTER_COMPUTE_NOC] = &qnm_nsp_gemnoc,
	[MASTER_ANOC_PCIE_GEM_NOC] = &qnm_pcie,
	[MASTER_SNOC_GC_MEM_NOC] = &qnm_snoc_gc,
	[MASTER_SNOC_SF_MEM_NOC] = &qnm_snoc_sf,
	[SLAVE_GEM_NOC_CNOC] = &qns_gem_noc_cnoc,
	[SLAVE_LLCC] = &qns_llcc,
	[SLAVE_MEM_NOC_PCIE_SNOC] = &qns_pcie,
	[MASTER_MNOC_HF_MEM_NOC_DISP] = &qnm_mnoc_hf_disp,
	[MASTER_ANOC_PCIE_GEM_NOC_DISP] = &qnm_pcie_disp,
	[SLAVE_LLCC_DISP] = &qns_llcc_disp,
	[MASTER_MNOC_HF_MEM_NOC_CAM_IFE_0] = &qnm_mnoc_hf_cam_ife_0,
	[MASTER_MNOC_SF_MEM_NOC_CAM_IFE_0] = &qnm_mnoc_sf_cam_ife_0,
	[MASTER_ANOC_PCIE_GEM_NOC_CAM_IFE_0] = &qnm_pcie_cam_ife_0,
	[SLAVE_LLCC_CAM_IFE_0] = &qns_llcc_cam_ife_0,
	[MASTER_MNOC_HF_MEM_NOC_CAM_IFE_1] = &qnm_mnoc_hf_cam_ife_1,
	[MASTER_MNOC_SF_MEM_NOC_CAM_IFE_1] = &qnm_mnoc_sf_cam_ife_1,
	[MASTER_ANOC_PCIE_GEM_NOC_CAM_IFE_1] = &qnm_pcie_cam_ife_1,
	[SLAVE_LLCC_CAM_IFE_1] = &qns_llcc_cam_ife_1,
	[MASTER_MNOC_HF_MEM_NOC_CAM_IFE_2] = &qnm_mnoc_hf_cam_ife_2,
	[MASTER_MNOC_SF_MEM_NOC_CAM_IFE_2] = &qnm_mnoc_sf_cam_ife_2,
	[MASTER_ANOC_PCIE_GEM_NOC_CAM_IFE_2] = &qnm_pcie_cam_ife_2,
	[SLAVE_LLCC_CAM_IFE_2] = &qns_llcc_cam_ife_2,
};

static const struct qcom_icc_desc sm8550_gem_noc = {
	SM8550_DESC_IDS
	.nodes = gem_noc_nodes,
	.num_nodes = ARRAY_SIZE(gem_noc_nodes),
	.bcms = gem_noc_bcms,
	.num_bcms = ARRAY_SIZE(gem_noc_bcms),
};

static const struct qcom_icc_desc sm8550_gem_noc_downstream = {
	SM8550_DESC_DOWNSTREAM_IDS_SHARED(sm8550_gem_noc_downstream_ids)
	.nodes = gem_noc_downstream_nodes,
	.num_nodes = ARRAY_SIZE(gem_noc_downstream_nodes),
	.bcms = gem_noc_downstream_bcms,
	.num_bcms = ARRAY_SIZE(gem_noc_downstream_bcms),
};

static struct qcom_icc_bcm * const lpass_ag_noc_bcms[] = {
};

static struct qcom_icc_node * const lpass_ag_noc_nodes[] = {
	[MASTER_LPIAON_NOC] = &qnm_lpiaon_noc,
	[SLAVE_LPASS_GEM_NOC] = &qns_lpass_ag_noc_gemnoc,
};

static const struct qcom_icc_desc sm8550_lpass_ag_noc = {
	SM8550_DESC_IDS
	.nodes = lpass_ag_noc_nodes,
	.num_nodes = ARRAY_SIZE(lpass_ag_noc_nodes),
	.bcms = lpass_ag_noc_bcms,
	.num_bcms = ARRAY_SIZE(lpass_ag_noc_bcms),
};

static struct qcom_icc_bcm * const lpass_lpiaon_noc_bcms[] = {
	&bcm_lp0,
};

static struct qcom_icc_node * const lpass_lpiaon_noc_nodes[] = {
	[MASTER_LPASS_LPINOC] = &qnm_lpass_lpinoc,
	[SLAVE_LPIAON_NOC_LPASS_AG_NOC] = &qns_lpass_aggnoc,
};

static const struct qcom_icc_desc sm8550_lpass_lpiaon_noc = {
	SM8550_DESC_IDS
	.nodes = lpass_lpiaon_noc_nodes,
	.num_nodes = ARRAY_SIZE(lpass_lpiaon_noc_nodes),
	.bcms = lpass_lpiaon_noc_bcms,
	.num_bcms = ARRAY_SIZE(lpass_lpiaon_noc_bcms),
};

static struct qcom_icc_bcm * const lpass_lpicx_noc_bcms[] = {
};

static struct qcom_icc_node * const lpass_lpicx_noc_nodes[] = {
	[MASTER_LPASS_PROC] = &qxm_lpinoc_dsp_axim,
	[SLAVE_LPICX_NOC_LPIAON_NOC] = &qns_lpi_aon_noc,
};

static const struct qcom_icc_desc sm8550_lpass_lpicx_noc = {
	SM8550_DESC_IDS
	.nodes = lpass_lpicx_noc_nodes,
	.num_nodes = ARRAY_SIZE(lpass_lpicx_noc_nodes),
	.bcms = lpass_lpicx_noc_bcms,
	.num_bcms = ARRAY_SIZE(lpass_lpicx_noc_bcms),
};

static struct qcom_icc_bcm * const mc_virt_bcms[] = {
	&bcm_acv,
	&bcm_mc0,
};

static struct qcom_icc_bcm * const mc_virt_downstream_bcms[] = {
	&bcm_acv,
	&bcm_mc0,
	&bcm_acv_disp,
	&bcm_mc0_disp,
	&bcm_acv_cam_ife_0,
	&bcm_mc0_cam_ife_0,
	&bcm_acv_cam_ife_1,
	&bcm_mc0_cam_ife_1,
	&bcm_acv_cam_ife_2,
	&bcm_mc0_cam_ife_2,
};

static struct qcom_icc_node * const mc_virt_nodes[] = {
	[MASTER_LLCC] = &llcc_mc,
	[SLAVE_EBI1] = &ebi,
};

static struct qcom_icc_node * const mc_virt_downstream_nodes[] = {
	[MASTER_LLCC] = &llcc_mc,
	[SLAVE_EBI1] = &ebi,
	[MASTER_LLCC_DISP] = &llcc_mc_disp,
	[SLAVE_EBI1_DISP] = &ebi_disp,
	[MASTER_LLCC_CAM_IFE_0] = &llcc_mc_cam_ife_0,
	[SLAVE_EBI1_CAM_IFE_0] = &ebi_cam_ife_0,
	[MASTER_LLCC_CAM_IFE_1] = &llcc_mc_cam_ife_1,
	[SLAVE_EBI1_CAM_IFE_1] = &ebi_cam_ife_1,
	[MASTER_LLCC_CAM_IFE_2] = &llcc_mc_cam_ife_2,
	[SLAVE_EBI1_CAM_IFE_2] = &ebi_cam_ife_2,
};

static const struct qcom_icc_desc sm8550_mc_virt = {
	SM8550_DESC_IDS
	.nodes = mc_virt_nodes,
	.num_nodes = ARRAY_SIZE(mc_virt_nodes),
	.bcms = mc_virt_bcms,
	.num_bcms = ARRAY_SIZE(mc_virt_bcms),
};

static const struct qcom_icc_desc sm8550_mc_virt_downstream = {
	SM8550_DESC_DOWNSTREAM_IDS_SHARED(sm8550_mc_virt_downstream_ids)
	.nodes = mc_virt_downstream_nodes,
	.num_nodes = ARRAY_SIZE(mc_virt_downstream_nodes),
	.bcms = mc_virt_downstream_bcms,
	.num_bcms = ARRAY_SIZE(mc_virt_downstream_bcms),
};

static struct qcom_icc_bcm * const mmss_noc_bcms[] = {
	&bcm_mm0,
	&bcm_mm1,
};

static struct qcom_icc_bcm * const mmss_noc_downstream_bcms[] = {
	&bcm_mm0,
	&bcm_mm1,
	&bcm_mm0_disp,
	&bcm_mm0_cam_ife_0,
	&bcm_mm1_cam_ife_0,
	&bcm_mm0_cam_ife_1,
	&bcm_mm1_cam_ife_1,
	&bcm_mm0_cam_ife_2,
	&bcm_mm1_cam_ife_2,
};

static struct qcom_icc_node * const mmss_noc_nodes[] = {
	[MASTER_CAMNOC_HF] = &qnm_camnoc_hf,
	[MASTER_CAMNOC_ICP] = &qnm_camnoc_icp,
	[MASTER_CAMNOC_SF] = &qnm_camnoc_sf,
	[MASTER_MDP] = &qnm_mdp,
	[MASTER_CDSP_HCP] = &qnm_vapss_hcp,
	[MASTER_VIDEO] = &qnm_video,
	[MASTER_VIDEO_CV_PROC] = &qnm_video_cv_cpu,
	[MASTER_VIDEO_PROC] = &qnm_video_cvp,
	[MASTER_VIDEO_V_PROC] = &qnm_video_v_cpu,
	[MASTER_CNOC_MNOC_CFG] = &qsm_mnoc_cfg,
	[SLAVE_MNOC_HF_MEM_NOC] = &qns_mem_noc_hf,
	[SLAVE_MNOC_SF_MEM_NOC] = &qns_mem_noc_sf,
	[SLAVE_SERVICE_MNOC] = &srvc_mnoc,
};

static struct qcom_icc_node * const mmss_noc_downstream_nodes[] = {
	[MASTER_CAMNOC_HF] = &qnm_camnoc_hf,
	[MASTER_CAMNOC_ICP] = &qnm_camnoc_icp,
	[MASTER_CAMNOC_SF] = &qnm_camnoc_sf,
	[MASTER_MDP] = &qnm_mdp,
	[MASTER_CDSP_HCP] = &qnm_vapss_hcp,
	[MASTER_VIDEO] = &qnm_video,
	[MASTER_VIDEO_CV_PROC] = &qnm_video_cv_cpu,
	[MASTER_VIDEO_PROC] = &qnm_video_cvp,
	[MASTER_VIDEO_V_PROC] = &qnm_video_v_cpu,
	[MASTER_CNOC_MNOC_CFG] = &qsm_mnoc_cfg,
	[SLAVE_MNOC_HF_MEM_NOC] = &qns_mem_noc_hf,
	[SLAVE_MNOC_SF_MEM_NOC] = &qns_mem_noc_sf,
	[SLAVE_SERVICE_MNOC] = &srvc_mnoc,
	[MASTER_MDP_DISP] = &qnm_mdp_disp,
	[SLAVE_MNOC_HF_MEM_NOC_DISP] = &qns_mem_noc_hf_disp,
	[MASTER_CAMNOC_HF_CAM_IFE_0] = &qnm_camnoc_hf_cam_ife_0,
	[MASTER_CAMNOC_ICP_CAM_IFE_0] = &qnm_camnoc_icp_cam_ife_0,
	[MASTER_CAMNOC_SF_CAM_IFE_0] = &qnm_camnoc_sf_cam_ife_0,
	[SLAVE_MNOC_HF_MEM_NOC_CAM_IFE_0] = &qns_mem_noc_hf_cam_ife_0,
	[SLAVE_MNOC_SF_MEM_NOC_CAM_IFE_0] = &qns_mem_noc_sf_cam_ife_0,
	[MASTER_CAMNOC_HF_CAM_IFE_1] = &qnm_camnoc_hf_cam_ife_1,
	[MASTER_CAMNOC_ICP_CAM_IFE_1] = &qnm_camnoc_icp_cam_ife_1,
	[MASTER_CAMNOC_SF_CAM_IFE_1] = &qnm_camnoc_sf_cam_ife_1,
	[SLAVE_MNOC_HF_MEM_NOC_CAM_IFE_1] = &qns_mem_noc_hf_cam_ife_1,
	[SLAVE_MNOC_SF_MEM_NOC_CAM_IFE_1] = &qns_mem_noc_sf_cam_ife_1,
	[MASTER_CAMNOC_HF_CAM_IFE_2] = &qnm_camnoc_hf_cam_ife_2,
	[MASTER_CAMNOC_ICP_CAM_IFE_2] = &qnm_camnoc_icp_cam_ife_2,
	[MASTER_CAMNOC_SF_CAM_IFE_2] = &qnm_camnoc_sf_cam_ife_2,
	[SLAVE_MNOC_HF_MEM_NOC_CAM_IFE_2] = &qns_mem_noc_hf_cam_ife_2,
	[SLAVE_MNOC_SF_MEM_NOC_CAM_IFE_2] = &qns_mem_noc_sf_cam_ife_2,
};

static const struct qcom_icc_desc sm8550_mmss_noc = {
	SM8550_DESC_IDS
	.nodes = mmss_noc_nodes,
	.num_nodes = ARRAY_SIZE(mmss_noc_nodes),
	.bcms = mmss_noc_bcms,
	.num_bcms = ARRAY_SIZE(mmss_noc_bcms),
};

static const struct qcom_icc_desc sm8550_mmss_noc_downstream = {
	SM8550_DESC_DOWNSTREAM_IDS_SHARED(sm8550_mmss_noc_downstream_ids)
	.nodes = mmss_noc_downstream_nodes,
	.num_nodes = ARRAY_SIZE(mmss_noc_downstream_nodes),
	.bcms = mmss_noc_downstream_bcms,
	.num_bcms = ARRAY_SIZE(mmss_noc_downstream_bcms),
};

static struct qcom_icc_bcm * const nsp_noc_bcms[] = {
	&bcm_co0,
};

static struct qcom_icc_node * const nsp_noc_nodes[] = {
	[MASTER_CDSP_PROC] = &qxm_nsp,
	[SLAVE_CDSP_MEM_NOC] = &qns_nsp_gemnoc,
};

static const struct qcom_icc_desc sm8550_nsp_noc = {
	SM8550_DESC_IDS
	.nodes = nsp_noc_nodes,
	.num_nodes = ARRAY_SIZE(nsp_noc_nodes),
	.bcms = nsp_noc_bcms,
	.num_bcms = ARRAY_SIZE(nsp_noc_bcms),
};

static struct qcom_icc_bcm * const pcie_anoc_bcms[] = {
	&bcm_sn7,
};

static struct qcom_icc_node * const pcie_anoc_nodes[] = {
	[MASTER_PCIE_ANOC_CFG] = &qsm_pcie_anoc_cfg,
	[MASTER_PCIE_0] = &xm_pcie3_0,
	[MASTER_PCIE_1] = &xm_pcie3_1,
	[SLAVE_ANOC_PCIE_GEM_NOC] = &qns_pcie_mem_noc,
	[SLAVE_SERVICE_PCIE_ANOC] = &srvc_pcie_aggre_noc,
};

static const struct qcom_icc_desc sm8550_pcie_anoc = {
	SM8550_DESC_IDS
	.nodes = pcie_anoc_nodes,
	.num_nodes = ARRAY_SIZE(pcie_anoc_nodes),
	.bcms = pcie_anoc_bcms,
	.num_bcms = ARRAY_SIZE(pcie_anoc_bcms),
};

static struct qcom_icc_bcm * const system_noc_bcms[] = {
	&bcm_sn0,
	&bcm_sn1,
	&bcm_sn2,
	&bcm_sn3,
};

static struct qcom_icc_node * const system_noc_nodes[] = {
	[MASTER_GIC_AHB] = &qhm_gic,
	[MASTER_A1NOC_SNOC] = &qnm_aggre1_noc,
	[MASTER_A2NOC_SNOC] = &qnm_aggre2_noc,
	[MASTER_GIC] = &xm_gic,
	[SLAVE_SNOC_GEM_NOC_GC] = &qns_gemnoc_gc,
	[SLAVE_SNOC_GEM_NOC_SF] = &qns_gemnoc_sf,
};

static const struct qcom_icc_desc sm8550_system_noc = {
	SM8550_DESC_IDS
	.nodes = system_noc_nodes,
	.num_nodes = ARRAY_SIZE(system_noc_nodes),
	.bcms = system_noc_bcms,
	.num_bcms = ARRAY_SIZE(system_noc_bcms),
};

SM8550_DESC_DOWNSTREAM(sm8550_aggre1_noc_downstream,aggre1_noc_nodes,aggre1_noc_bcms,sm8550_aggre1_noc_downstream_ids);
SM8550_DESC_DOWNSTREAM(sm8550_aggre2_noc_downstream,aggre2_noc_nodes,aggre2_noc_bcms,sm8550_aggre2_noc_downstream_ids);
SM8550_DESC_DOWNSTREAM(sm8550_clk_virt_downstream,clk_virt_nodes,clk_virt_bcms,sm8550_clk_virt_downstream_ids);
SM8550_DESC_DOWNSTREAM(sm8550_lpass_ag_noc_downstream,lpass_ag_noc_nodes,lpass_ag_noc_bcms,sm8550_lpass_ag_noc_downstream_ids);
SM8550_DESC_DOWNSTREAM(sm8550_lpass_lpiaon_noc_downstream,lpass_lpiaon_noc_nodes,lpass_lpiaon_noc_bcms,sm8550_lpass_lpiaon_noc_downstream_ids);
SM8550_DESC_DOWNSTREAM(sm8550_lpass_lpicx_noc_downstream,lpass_lpicx_noc_nodes,lpass_lpicx_noc_bcms,sm8550_lpass_lpicx_noc_downstream_ids);
SM8550_DESC_DOWNSTREAM(sm8550_nsp_noc_downstream,nsp_noc_nodes,nsp_noc_bcms,sm8550_nsp_noc_downstream_ids);
SM8550_DESC_DOWNSTREAM(sm8550_pcie_anoc_downstream,pcie_anoc_nodes,pcie_anoc_bcms,sm8550_pcie_anoc_downstream_ids);
SM8550_DESC_DOWNSTREAM(sm8550_system_noc_downstream,system_noc_nodes,system_noc_bcms,sm8550_system_noc_downstream_ids);

static of_match qnoc_of_match[]={
	{"qcom,sm8550-aggre1-noc",&sm8550_aggre1_noc},
	{"qcom,sm8550-aggre2-noc",&sm8550_aggre2_noc},
	{"qcom,sm8550-clk-virt",&sm8550_clk_virt},
	{"qcom,sm8550-config-noc",&sm8550_config_noc},
	{"qcom,sm8550-cnoc-main",&sm8550_cnoc_main},
	{"qcom,sm8550-gem-noc",&sm8550_gem_noc},
	{"qcom,sm8550-lpass-ag-noc",&sm8550_lpass_ag_noc},
	{"qcom,sm8550-lpass-lpiaon-noc",&sm8550_lpass_lpiaon_noc},
	{"qcom,sm8550-lpass-lpicx-noc",&sm8550_lpass_lpicx_noc},
	{"qcom,sm8550-mc-virt",&sm8550_mc_virt},
	{"qcom,sm8550-mmss-noc",&sm8550_mmss_noc},
	{"qcom,sm8550-nsp-noc",&sm8550_nsp_noc},
	{"qcom,sm8550-pcie-anoc",&sm8550_pcie_anoc},
	{"qcom,sm8550-system-noc",&sm8550_system_noc},
	{"qcom,kalama-aggre1_noc",&sm8550_aggre1_noc_downstream},
	{"qcom,kalama-aggre2_noc",&sm8550_aggre2_noc_downstream},
	{"qcom,kalama-clk_virt",&sm8550_clk_virt_downstream},
	{"qcom,kalama-cnoc_cfg",&sm8550_config_noc_downstream},
	{"qcom,kalama-cnoc_main",&sm8550_cnoc_main_downstream},
	{"qcom,kalama-gem_noc",&sm8550_gem_noc_downstream},
	{"qcom,kalama-lpass_ag_noc",&sm8550_lpass_ag_noc_downstream},
	{"qcom,kalama-lpass_lpiaon_noc",&sm8550_lpass_lpiaon_noc_downstream},
	{"qcom,kalama-lpass_lpicx_noc",&sm8550_lpass_lpicx_noc_downstream},
	{"qcom,kalama-mc_virt",&sm8550_mc_virt_downstream},
	{"qcom,kalama-mmss_noc",&sm8550_mmss_noc_downstream},
	{"qcom,kalama-nsp_noc",&sm8550_nsp_noc_downstream},
	{"qcom,kalama-pcie_anoc",&sm8550_pcie_anoc_downstream},
	{"qcom,kalama-system_noc",&sm8550_system_noc_downstream},
	{}
};

#endif
