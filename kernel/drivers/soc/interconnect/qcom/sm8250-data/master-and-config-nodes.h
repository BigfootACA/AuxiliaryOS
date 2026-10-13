#ifndef KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_SM8250_DATA_MASTER_AND_CONFIG_NODES_H
#define KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_SM8250_DATA_MASTER_AND_CONFIG_NODES_H

#include "topology-and-ingress-nodes.h"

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
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_pcie_mem_noc },
};

static struct qcom_icc_node xm_qdss_etr = {
	.name = "xm_qdss_etr",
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

static struct qcom_icc_node xm_ufs_card = {
	.name = "xm_ufs_card",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node qnm_npu = {
	.name = "qnm_npu",
	.channels = 2,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_cdsp_mem_noc },
};

static struct qcom_icc_node qnm_snoc = {
	.name = "qnm_snoc",
	.channels = 1,
	.buswidth = 8,
	.num_links = 49,
	.link_nodes = { &qhs_compute_dsp,
			&qhs_camera_cfg,
			&qhs_tlmm1,
			&qhs_tlmm0,
			&qhs_sdc4,
			&qhs_tlmm2,
			&qhs_sdc2,
			&qhs_mnoc_cfg,
			&qhs_ufs_mem_cfg,
			&qhs_snoc_cfg,
			&qhs_pdm,
			&qhs_cx_rdpm,
			&qhs_pcie1_cfg,
			&qhs_a2_noc_cfg,
			&qhs_qdss_cfg,
			&qhs_display_cfg,
			&qhs_pcie_modem_cfg,
			&qhs_tcsr,
			&qhs_dcc_cfg,
			&qhs_ddrss_cfg,
			&qhs_ipc_router,
			&qhs_pcie0_cfg,
			&qhs_cpr_mmcx,
			&qhs_npu_cfg,
			&qhs_ahb2phy0,
			&qhs_ahb2phy1,
			&qhs_gpuss_cfg,
			&qhs_venus_cfg,
			&qhs_tsif,
			&qhs_ipa,
			&qhs_imem_cfg,
			&qhs_usb3_0,
			&srvc_cnoc,
			&qhs_ufs_card_cfg,
			&qhs_usb3_1,
			&qhs_lpass_cfg,
			&qhs_cpr_cx,
			&qhs_a1_noc_cfg,
			&qhs_aoss,
			&qhs_prng,
			&qhs_vsense_ctrl_cfg,
			&qhs_qspi,
			&qhs_crypto0_cfg,
			&qhs_pimem_cfg,
			&qhs_cpr_mx,
			&qhs_qup0,
			&qhs_qup1,
			&qhs_qup2,
			&qhs_clk_ctl },
};

static struct qcom_icc_node xm_qdss_dap = {
	.name = "xm_qdss_dap",
	.channels = 1,
	.buswidth = 8,
	.num_links = 50,
	.link_nodes = { &qhs_compute_dsp,
			&qhs_camera_cfg,
			&qhs_tlmm1,
			&qhs_tlmm0,
			&qhs_sdc4,
			&qhs_tlmm2,
			&qhs_sdc2,
			&qhs_mnoc_cfg,
			&qhs_ufs_mem_cfg,
			&qhs_snoc_cfg,
			&qhs_pdm,
			&qhs_cx_rdpm,
			&qhs_pcie1_cfg,
			&qhs_a2_noc_cfg,
			&qhs_qdss_cfg,
			&qhs_display_cfg,
			&qhs_pcie_modem_cfg,
			&qhs_tcsr,
			&qhs_dcc_cfg,
			&qhs_ddrss_cfg,
			&qhs_ipc_router,
			&qns_cnoc_a2noc,
			&qhs_pcie0_cfg,
			&qhs_cpr_mmcx,
			&qhs_npu_cfg,
			&qhs_ahb2phy0,
			&qhs_ahb2phy1,
			&qhs_gpuss_cfg,
			&qhs_venus_cfg,
			&qhs_tsif,
			&qhs_ipa,
			&qhs_imem_cfg,
			&qhs_usb3_0,
			&srvc_cnoc,
			&qhs_ufs_card_cfg,
			&qhs_usb3_1,
			&qhs_lpass_cfg,
			&qhs_cpr_cx,
			&qhs_a1_noc_cfg,
			&qhs_aoss,
			&qhs_prng,
			&qhs_vsense_ctrl_cfg,
			&qhs_qspi,
			&qhs_crypto0_cfg,
			&qhs_pimem_cfg,
			&qhs_cpr_mx,
			&qhs_qup0,
			&qhs_qup1,
			&qhs_qup2,
			&qhs_clk_ctl },
};

static struct qcom_icc_node qhm_cnoc_dc_noc = {
	.name = "qhm_cnoc_dc_noc",
	.channels = 1,
	.buswidth = 4,
	.num_links = 2,
	.link_nodes = { &qhs_memnoc,
			&qhs_llcc },
};

static struct qcom_icc_node alm_gpu_tcu = {
	.name = "alm_gpu_tcu",
	.channels = 1,
	.buswidth = 8,
	.num_links = 2,
	.link_nodes = { &qns_llcc,
			&qns_gem_noc_snoc },
};

static struct qcom_icc_node alm_sys_tcu = {
	.name = "alm_sys_tcu",
	.channels = 1,
	.buswidth = 8,
	.num_links = 2,
	.link_nodes = { &qns_llcc,
			&qns_gem_noc_snoc },
};

static struct qcom_icc_node chm_apps = {
	.name = "chm_apps",
	.channels = 2,
	.buswidth = 32,
	.num_links = 3,
	.link_nodes = { &qns_llcc,
			&qns_gem_noc_snoc,
			&qns_sys_pcie },
};

static struct qcom_icc_node qhm_gemnoc_cfg = {
	.name = "qhm_gemnoc_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 3,
	.link_nodes = { &srvc_odd_gemnoc,
			&srvc_even_gemnoc,
			&srvc_sys_gemnoc },
};

static struct qcom_icc_node qnm_cmpnoc = {
	.name = "qnm_cmpnoc",
	.channels = 2,
	.buswidth = 32,
	.num_links = 2,
	.link_nodes = { &qns_llcc,
			&qns_gem_noc_snoc },
};

static struct qcom_icc_node qnm_gpu = {
	.name = "qnm_gpu",
	.channels = 2,
	.buswidth = 32,
	.num_links = 2,
	.link_nodes = { &qns_llcc,
			&qns_gem_noc_snoc },
};

static struct qcom_icc_node qnm_mnoc_hf = {
	.name = "qnm_mnoc_hf",
	.channels = 2,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_llcc },
};

static struct qcom_icc_node qnm_mnoc_sf = {
	.name = "qnm_mnoc_sf",
	.channels = 2,
	.buswidth = 32,
	.num_links = 2,
	.link_nodes = { &qns_llcc,
			&qns_gem_noc_snoc },
};

static struct qcom_icc_node qnm_pcie = {
	.name = "qnm_pcie",
	.channels = 1,
	.buswidth = 16,
	.num_links = 2,
	.link_nodes = { &qns_llcc,
			&qns_gem_noc_snoc },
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
	.link_nodes = { &qns_llcc,
			&qns_gem_noc_snoc,
			&qns_sys_pcie },
};

static struct qcom_icc_node llcc_mc = {
	.name = "llcc_mc",
	.channels = 4,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &ebi },
};

static struct qcom_icc_node qhm_mnoc_cfg = {
	.name = "qhm_mnoc_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &srvc_mnoc },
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

static struct qcom_icc_node qnm_video0 = {
	.name = "qnm_video0",
	.channels = 1,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_mem_noc_sf },
};

static struct qcom_icc_node qnm_video1 = {
	.name = "qnm_video1",
	.channels = 1,
	.buswidth = 32,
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

static struct qcom_icc_node qxm_mdp0 = {
	.name = "qxm_mdp0",
	.channels = 1,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_mem_noc_hf },
};

static struct qcom_icc_node qxm_mdp1 = {
	.name = "qxm_mdp1",
	.channels = 1,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_mem_noc_hf },
};

static struct qcom_icc_node qxm_rot = {
	.name = "qxm_rot",
	.channels = 1,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_mem_noc_sf },
};

static struct qcom_icc_node amm_npu_sys = {
	.name = "amm_npu_sys",
	.channels = 4,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_npu_sys },
};

static struct qcom_icc_node amm_npu_sys_cdp_w = {
	.name = "amm_npu_sys_cdp_w",
	.channels = 2,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qns_npu_sys },
};

static struct qcom_icc_node qhm_cfg = {
	.name = "qhm_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 9,
	.link_nodes = { &srvc_noc,
			&qhs_isense,
			&qhs_llm,
			&qhs_dma_bwmon,
			&qhs_cp,
			&qhs_tcm,
			&qhs_cal_dp0,
			&qhs_cal_dp1,
			&qhs_dpm },
};

static struct qcom_icc_node qhm_snoc_cfg = {
	.name = "qhm_snoc_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &srvc_snoc },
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

static struct qcom_icc_node qnm_gemnoc = {
	.name = "qnm_gemnoc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 6,
	.link_nodes = { &qxs_pimem,
			&qxs_imem,
			&qhs_apss,
			&qns_cnoc,
			&xs_sys_tcu_cfg,
			&xs_qdss_stm },
};

static struct qcom_icc_node qnm_gemnoc_pcie = {
	.name = "qnm_gemnoc_pcie",
	.channels = 1,
	.buswidth = 8,
	.num_links = 3,
	.link_nodes = { &xs_pcie_modem,
			&xs_pcie_0,
			&xs_pcie_1 },
};

#endif
