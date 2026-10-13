#ifndef KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_SDM845_DATA_MASTER_AND_CONFIG_NODES_H
#define KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_SDM845_DATA_MASTER_AND_CONFIG_NODES_H

#include "topology-and-ingress-nodes.h"

static struct qcom_icc_node qhm_tic = {
	.name = "qhm_tic",
	.channels = 1,
	.buswidth = 4,
	.num_links = 43,
	.link_nodes = { &qhs_a1_noc_cfg,
			&qhs_a2_noc_cfg,
			&qhs_aop,
			&qhs_aoss,
			&qhs_camera_cfg,
			&qhs_clk_ctl,
			&qhs_compute_dsp_cfg,
			&qhs_cpr_cx,
			&qhs_crypto0_cfg,
			&qhs_dcc_cfg,
			&qhs_ddrss_cfg,
			&qhs_display_cfg,
			&qhs_glm,
			&qhs_gpuss_cfg,
			&qhs_imem_cfg,
			&qhs_ipa,
			&qhs_mnoc_cfg,
			&qhs_pcie0_cfg,
			&qhs_pcie_gen3_cfg,
			&qhs_pdm,
			&qhs_phy_refgen_south,
			&qhs_pimem_cfg,
			&qhs_prng,
			&qhs_qdss_cfg,
			&qhs_qupv3_north,
			&qhs_qupv3_south,
			&qhs_sdc2,
			&qhs_sdc4,
			&qhs_snoc_cfg,
			&qhs_spdm,
			&qhs_spss_cfg,
			&qhs_tcsr,
			&qhs_tlmm_north,
			&qhs_tlmm_south,
			&qhs_tsif,
			&qhs_ufs_card_cfg,
			&qhs_ufs_mem_cfg,
			&qhs_usb3_0,
			&qhs_usb3_1,
			&qhs_venus_cfg,
			&qhs_vsense_ctrl_cfg,
			&qns_cnoc_a2noc,
			&srvc_cnoc },
};

static struct qcom_icc_node qnm_snoc = {
	.name = "qnm_snoc",
	.channels = 1,
	.buswidth = 8,
	.num_links = 42,
	.link_nodes = { &qhs_a1_noc_cfg,
			&qhs_a2_noc_cfg,
			&qhs_aop,
			&qhs_aoss,
			&qhs_camera_cfg,
			&qhs_clk_ctl,
			&qhs_compute_dsp_cfg,
			&qhs_cpr_cx,
			&qhs_crypto0_cfg,
			&qhs_dcc_cfg,
			&qhs_ddrss_cfg,
			&qhs_display_cfg,
			&qhs_glm,
			&qhs_gpuss_cfg,
			&qhs_imem_cfg,
			&qhs_ipa,
			&qhs_mnoc_cfg,
			&qhs_pcie0_cfg,
			&qhs_pcie_gen3_cfg,
			&qhs_pdm,
			&qhs_phy_refgen_south,
			&qhs_pimem_cfg,
			&qhs_prng,
			&qhs_qdss_cfg,
			&qhs_qupv3_north,
			&qhs_qupv3_south,
			&qhs_sdc2,
			&qhs_sdc4,
			&qhs_snoc_cfg,
			&qhs_spdm,
			&qhs_spss_cfg,
			&qhs_tcsr,
			&qhs_tlmm_north,
			&qhs_tlmm_south,
			&qhs_tsif,
			&qhs_ufs_card_cfg,
			&qhs_ufs_mem_cfg,
			&qhs_usb3_0,
			&qhs_usb3_1,
			&qhs_venus_cfg,
			&qhs_vsense_ctrl_cfg,
			&srvc_cnoc },
};

static struct qcom_icc_node xm_qdss_dap = {
	.name = "xm_qdss_dap",
	.channels = 1,
	.buswidth = 8,
	.num_links = 43,
	.link_nodes = { &qhs_a1_noc_cfg,
			&qhs_a2_noc_cfg,
			&qhs_aop,
			&qhs_aoss,
			&qhs_camera_cfg,
			&qhs_clk_ctl,
			&qhs_compute_dsp_cfg,
			&qhs_cpr_cx,
			&qhs_crypto0_cfg,
			&qhs_dcc_cfg,
			&qhs_ddrss_cfg,
			&qhs_display_cfg,
			&qhs_glm,
			&qhs_gpuss_cfg,
			&qhs_imem_cfg,
			&qhs_ipa,
			&qhs_mnoc_cfg,
			&qhs_pcie0_cfg,
			&qhs_pcie_gen3_cfg,
			&qhs_pdm,
			&qhs_phy_refgen_south,
			&qhs_pimem_cfg,
			&qhs_prng,
			&qhs_qdss_cfg,
			&qhs_qupv3_north,
			&qhs_qupv3_south,
			&qhs_sdc2,
			&qhs_sdc4,
			&qhs_snoc_cfg,
			&qhs_spdm,
			&qhs_spss_cfg,
			&qhs_tcsr,
			&qhs_tlmm_north,
			&qhs_tlmm_south,
			&qhs_tsif,
			&qhs_ufs_card_cfg,
			&qhs_ufs_mem_cfg,
			&qhs_usb3_0,
			&qhs_usb3_1,
			&qhs_venus_cfg,
			&qhs_vsense_ctrl_cfg,
			&qns_cnoc_a2noc,
			&srvc_cnoc },
};

static struct qcom_icc_node qhm_cnoc = {
	.name = "qhm_cnoc",
	.channels = 1,
	.buswidth = 4,
	.num_links = 2,
	.link_nodes = { &qhs_llcc,
			&qhs_memnoc },
};

static struct qcom_icc_node acm_l3 = {
	.name = "acm_l3",
	.channels = 1,
	.buswidth = 16,
	.num_links = 3,
	.link_nodes = { &qns_gladiator_sodv,
			&qns_gnoc_memnoc,
			&srvc_gnoc },
};

static struct qcom_icc_node pm_gnoc_cfg = {
	.name = "pm_gnoc_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &srvc_gnoc },
};

static struct qcom_icc_node llcc_mc = {
	.name = "llcc_mc",
	.channels = 4,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &ebi },
};

static struct qcom_icc_node acm_tcu = {
	.name = "acm_tcu",
	.channels = 1,
	.buswidth = 8,
	.num_links = 3,
	.link_nodes = { &qns_apps_io,
			&qns_llcc,
			&qns_memnoc_snoc },
};

static struct qcom_icc_node qhm_memnoc_cfg = {
	.name = "qhm_memnoc_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 2,
	.link_nodes = { &qhs_mdsp_ms_mpu_cfg,
			&srvc_memnoc },
};

static struct qcom_icc_node qnm_apps = {
	.name = "qnm_apps",
	.channels = 2,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_llcc },
};

static struct qcom_icc_node qnm_mnoc_hf = {
	.name = "qnm_mnoc_hf",
	.channels = 2,
	.buswidth = 32,
	.num_links = 2,
	.link_nodes = { &qns_apps_io,
			&qns_llcc },
};

static struct qcom_icc_node qnm_mnoc_sf = {
	.name = "qnm_mnoc_sf",
	.channels = 1,
	.buswidth = 32,
	.num_links = 3,
	.link_nodes = { &qns_apps_io,
			&qns_llcc,
			&qns_memnoc_snoc },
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
	.num_links = 2,
	.link_nodes = { &qns_apps_io,
			&qns_llcc },
};

static struct qcom_icc_node qxm_gpu = {
	.name = "qxm_gpu",
	.channels = 2,
	.buswidth = 32,
	.num_links = 3,
	.link_nodes = { &qns_apps_io,
			&qns_llcc,
			&qns_memnoc_snoc },
};

static struct qcom_icc_node qhm_mnoc_cfg = {
	.name = "qhm_mnoc_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &srvc_mnoc },
};

static struct qcom_icc_node qxm_camnoc_hf0 = {
	.name = "qxm_camnoc_hf0",
	.channels = 1,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_mem_noc_hf },
};

static struct qcom_icc_node qxm_camnoc_hf1 = {
	.name = "qxm_camnoc_hf1",
	.channels = 1,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns_mem_noc_hf },
};

static struct qcom_icc_node qxm_camnoc_sf = {
	.name = "qxm_camnoc_sf",
	.channels = 1,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns2_mem_noc },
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
	.link_nodes = { &qns2_mem_noc },
};

static struct qcom_icc_node qxm_venus0 = {
	.name = "qxm_venus0",
	.channels = 1,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns2_mem_noc },
};

static struct qcom_icc_node qxm_venus1 = {
	.name = "qxm_venus1",
	.channels = 1,
	.buswidth = 32,
	.num_links = 1,
	.link_nodes = { &qns2_mem_noc },
};

static struct qcom_icc_node qxm_venus_arm9 = {
	.name = "qxm_venus_arm9",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns2_mem_noc },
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
	.num_links = 6,
	.link_nodes = { &qhs_apss,
			&qns_cnoc,
			&qns_memnoc_sf,
			&qxs_imem,
			&qxs_pimem,
			&xs_qdss_stm },
};

static struct qcom_icc_node qnm_aggre2_noc = {
	.name = "qnm_aggre2_noc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 9,
	.link_nodes = { &qhs_apss,
			&qns_cnoc,
			&qns_memnoc_sf,
			&qxs_imem,
			&qxs_pcie,
			&qxs_pcie_gen3,
			&qxs_pimem,
			&xs_qdss_stm,
			&xs_sys_tcu_cfg },
};

static struct qcom_icc_node qnm_gladiator_sodv = {
	.name = "qnm_gladiator_sodv",
	.channels = 1,
	.buswidth = 8,
	.num_links = 8,
	.link_nodes = { &qhs_apss,
			&qns_cnoc,
			&qxs_imem,
			&qxs_pcie,
			&qxs_pcie_gen3,
			&qxs_pimem,
			&xs_qdss_stm,
			&xs_sys_tcu_cfg },
};

static struct qcom_icc_node qnm_memnoc = {
	.name = "qnm_memnoc",
	.channels = 1,
	.buswidth = 8,
	.num_links = 5,
	.link_nodes = { &qhs_apss,
			&qns_cnoc,
			&qxs_imem,
			&qxs_pimem,
			&xs_qdss_stm },
};

static struct qcom_icc_node qnm_pcie_anoc = {
	.name = "qnm_pcie_anoc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 5,
	.link_nodes = { &qhs_apss,
			&qns_cnoc,
			&qns_memnoc_sf,
			&qxs_imem,
			&xs_qdss_stm },
};

static struct qcom_icc_node qxm_pimem = {
	.name = "qxm_pimem",
	.channels = 1,
	.buswidth = 8,
	.num_links = 2,
	.link_nodes = { &qns_memnoc_gc,
			&qxs_imem },
};

static struct qcom_icc_node xm_gic = {
	.name = "xm_gic",
	.channels = 1,
	.buswidth = 8,
	.num_links = 2,
	.link_nodes = { &qns_memnoc_gc,
			&qxs_imem },
};

static struct qcom_icc_node qns_a1noc_snoc = {
	.name = "qns_a1noc_snoc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 1,
	.link_nodes = { &qnm_aggre1_noc },
};

#endif
