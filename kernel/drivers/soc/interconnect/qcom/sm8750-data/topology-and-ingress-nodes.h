
/* Derived from Linux qcom,sm8750-rpmh.h and drivers/interconnect/qcom/sm8750.c. */
#ifndef KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_SM8750_DATA_TOPOLOGY_AND_INGRESS_NODES_H
#define KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_SM8750_DATA_TOPOLOGY_AND_INGRESS_NODES_H

#include<kernel/soc/qcom/icc-rpmh.h>

#define MASTER_QSPI_0    0
#define MASTER_QUP_1    1
#define MASTER_QUP_3    2
#define MASTER_SDCC_4    3
#define MASTER_UFS_MEM    4
#define MASTER_USB3_0    5
#define SLAVE_A1NOC_SNOC   6
#define MASTER_QDSS_BAM    0
#define MASTER_QUP_2    1
#define MASTER_CRYPTO    2
#define MASTER_IPA    3
#define MASTER_SOCCP_AGGR_NOC   4
#define MASTER_SP    5
#define MASTER_QDSS_ETR    6
#define MASTER_QDSS_ETR_1   7
#define MASTER_SDCC_2    8
#define SLAVE_A2NOC_SNOC   9
#define MASTER_QUP_CORE_0   0
#define MASTER_QUP_CORE_1   1
#define MASTER_QUP_CORE_2   2
#define SLAVE_QUP_CORE_0   3
#define SLAVE_QUP_CORE_1   4
#define SLAVE_QUP_CORE_2   5
#define MASTER_CNOC_CFG    0
#define SLAVE_AHB2PHY_SOUTH   1
#define SLAVE_AHB2PHY_NORTH   2
#define SLAVE_CAMERA_CFG   3
#define SLAVE_CLK_CTL    4
#define SLAVE_CRYPTO_0_CFG   5
#define SLAVE_DISPLAY_CFG   6
#define SLAVE_EVA_CFG    7
#define SLAVE_GFX3D_CFG    8
#define SLAVE_I2C    9
#define SLAVE_I3C_IBI0_CFG   10
#define SLAVE_I3C_IBI1_CFG   11
#define SLAVE_IMEM_CFG    12
#define SLAVE_CNOC_MSS    13
#define SLAVE_PCIE_CFG    14
#define SLAVE_PRNG    15
#define SLAVE_QDSS_CFG    16
#define SLAVE_QSPI_0    17
#define SLAVE_QUP_3    18
#define SLAVE_QUP_1    19
#define SLAVE_QUP_2    20
#define SLAVE_SDCC_2    21
#define SLAVE_SDCC_4    22
#define SLAVE_SPSS_CFG    23
#define SLAVE_TCSR    24
#define SLAVE_TLMM    25
#define SLAVE_UFS_MEM_CFG   26
#define SLAVE_USB3_0    27
#define SLAVE_VENUS_CFG    28
#define SLAVE_VSENSE_CTRL_CFG   29
#define SLAVE_CNOC_MNOC_CFG   30
#define SLAVE_PCIE_ANOC_CFG   31
#define SLAVE_QDSS_STM    32
#define SLAVE_TCU    33
#define MASTER_GEM_NOC_CNOC   0
#define MASTER_GEM_NOC_PCIE_SNOC  1
#define SLAVE_AOSS    2
#define SLAVE_IPA_CFG    3
#define SLAVE_IPC_ROUTER_CFG   4
#define SLAVE_SOCCP    5
#define SLAVE_TME_CFG    6
#define SLAVE_APPSS    7
#define SLAVE_CNOC_CFG    8
#define SLAVE_DDRSS_CFG    9
#define SLAVE_BOOT_IMEM    10
#define SLAVE_IMEM    11
#define SLAVE_BOOT_IMEM_2   12
#define SLAVE_SERVICE_CNOC   13
#define SLAVE_PCIE_0    14
#define MASTER_GPU_TCU    0
#define MASTER_SYS_TCU    1
#define MASTER_APPSS_PROC   2
#define MASTER_GFX3D    3
#define MASTER_LPASS_GEM_NOC   4
#define MASTER_MSS_PROC    5
#define MASTER_MNOC_HF_MEM_NOC   6
#define MASTER_MNOC_SF_MEM_NOC   7
#define MASTER_COMPUTE_NOC   8
#define MASTER_ANOC_PCIE_GEM_NOC  9
#define MASTER_SNOC_SF_MEM_NOC   10
#define MASTER_UBWC_P    11
#define MASTER_GIC    12
#define SLAVE_UBWC_P    13
#define SLAVE_GEM_NOC_CNOC   14
#define SLAVE_LLCC    15
#define SLAVE_MEM_NOC_PCIE_SNOC   16
#define MASTER_LPIAON_NOC   0
#define SLAVE_LPASS_GEM_NOC   1
#define MASTER_LPASS_LPINOC   0
#define SLAVE_LPIAON_NOC_LPASS_AG_NOC  1
#define MASTER_LPASS_PROC   0
#define SLAVE_LPICX_NOC_LPIAON_NOC  1
#define MASTER_LLCC    0
#define SLAVE_EBI1    1
#define MASTER_CAMNOC_HF   0
#define MASTER_CAMNOC_NRT_ICP_SF  1
#define MASTER_CAMNOC_RT_CDM_SF   2
#define MASTER_CAMNOC_SF   3
#define MASTER_MDP    4
#define MASTER_CDSP_HCP    5
#define MASTER_VIDEO_CV_PROC   6
#define MASTER_VIDEO_EVA   7
#define MASTER_VIDEO_MVP   8
#define MASTER_VIDEO_V_PROC   9
#define MASTER_CNOC_MNOC_CFG   10
#define SLAVE_MNOC_HF_MEM_NOC   11
#define SLAVE_MNOC_SF_MEM_NOC   12
#define SLAVE_SERVICE_MNOC   13
#define MASTER_CDSP_PROC   0
#define SLAVE_CDSP_MEM_NOC   1
#define MASTER_PCIE_ANOC_CFG   0
#define MASTER_PCIE_0    1
#define SLAVE_ANOC_PCIE_GEM_NOC   2
#define SLAVE_SERVICE_PCIE_ANOC   3
#define MASTER_A1NOC_SNOC   0
#define MASTER_A2NOC_SNOC   1
#define SLAVE_SNOC_GEM_NOC_SF   2
static struct qcom_icc_node qhm_qspi;
static struct qcom_icc_node qhm_qup1;
static struct qcom_icc_node qxm_qup02;
static struct qcom_icc_node xm_sdc4;
static struct qcom_icc_node xm_ufs_mem;
static struct qcom_icc_node xm_usb3_0;
static struct qcom_icc_node qhm_qdss_bam;
static struct qcom_icc_node qhm_qup2;
static struct qcom_icc_node qxm_crypto;
static struct qcom_icc_node qxm_ipa;
static struct qcom_icc_node qxm_soccp;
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
static struct qcom_icc_node qnm_snoc_sf;
static struct qcom_icc_node qnm_ubwc_p;
static struct qcom_icc_node xm_gic;
static struct qcom_icc_node qnm_lpiaon_noc;
static struct qcom_icc_node qnm_lpass_lpinoc;
static struct qcom_icc_node qnm_lpinoc_dsp_qns4m;
static struct qcom_icc_node llcc_mc;
static struct qcom_icc_node qnm_camnoc_hf;
static struct qcom_icc_node qnm_camnoc_nrt_icp_sf;
static struct qcom_icc_node qnm_camnoc_rt_cdm_sf;
static struct qcom_icc_node qnm_camnoc_sf;
static struct qcom_icc_node qnm_mdp;
static struct qcom_icc_node qnm_vapss_hcp;
static struct qcom_icc_node qnm_video_cv_cpu;
static struct qcom_icc_node qnm_video_eva;
static struct qcom_icc_node qnm_video_mvp;
static struct qcom_icc_node qnm_video_v_cpu;
static struct qcom_icc_node qsm_mnoc_cfg;
static struct qcom_icc_node qnm_nsp;
static struct qcom_icc_node qsm_pcie_anoc_cfg;
static struct qcom_icc_node xm_pcie3;
static struct qcom_icc_node qnm_aggre1_noc;
static struct qcom_icc_node qnm_aggre2_noc;
static struct qcom_icc_node qns_a1noc_snoc;
static struct qcom_icc_node qns_a2noc_snoc;
static struct qcom_icc_node qup0_core_slave;
static struct qcom_icc_node qup1_core_slave;
static struct qcom_icc_node qup2_core_slave;
static struct qcom_icc_node qhs_ahb2phy0;
static struct qcom_icc_node qhs_ahb2phy1;
static struct qcom_icc_node qhs_camera_cfg;
static struct qcom_icc_node qhs_clk_ctl;
static struct qcom_icc_node qhs_crypto0_cfg;
static struct qcom_icc_node qhs_display_cfg;
static struct qcom_icc_node qhs_eva_cfg;
static struct qcom_icc_node qhs_gpuss_cfg;
static struct qcom_icc_node qhs_i2c;
static struct qcom_icc_node qhs_i3c_ibi0_cfg;
static struct qcom_icc_node qhs_i3c_ibi1_cfg;
static struct qcom_icc_node qhs_imem_cfg;
static struct qcom_icc_node qhs_mss_cfg;
static struct qcom_icc_node qhs_pcie_cfg;
static struct qcom_icc_node qhs_prng;
static struct qcom_icc_node qhs_qdss_cfg;
static struct qcom_icc_node qhs_qspi;
static struct qcom_icc_node qhs_qup02;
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
static struct qcom_icc_node qss_mnoc_cfg;
static struct qcom_icc_node qss_pcie_anoc_cfg;
static struct qcom_icc_node xs_qdss_stm;
static struct qcom_icc_node xs_sys_tcu_cfg;
static struct qcom_icc_node qhs_aoss;
static struct qcom_icc_node qhs_ipa;
static struct qcom_icc_node qhs_ipc_router;
static struct qcom_icc_node qhs_soccp;
static struct qcom_icc_node qhs_tme_cfg;
static struct qcom_icc_node qns_apss;
static struct qcom_icc_node qss_cfg;
static struct qcom_icc_node qss_ddrss_cfg;
static struct qcom_icc_node qxs_boot_imem;
static struct qcom_icc_node qxs_imem;
static struct qcom_icc_node qxs_modem_boot_imem;
static struct qcom_icc_node srvc_cnoc_main;
static struct qcom_icc_node xs_pcie;
static struct qcom_icc_node chs_ubwc_p;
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
static struct qcom_icc_node qns_gemnoc_sf;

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

static struct qcom_icc_node qxm_qup02 = {
	.name = "qxm_qup02",
	.channels = 1,
	.buswidth = 8,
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

static struct qcom_icc_node qxm_soccp = {
	.name = "qxm_soccp",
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
	.num_links = 33,
	.link_nodes = { &qhs_ahb2phy0, &qhs_ahb2phy1,
			&qhs_camera_cfg, &qhs_clk_ctl,
			&qhs_crypto0_cfg, &qhs_display_cfg,
			&qhs_eva_cfg, &qhs_gpuss_cfg,
			&qhs_i2c, &qhs_i3c_ibi0_cfg,
			&qhs_i3c_ibi1_cfg, &qhs_imem_cfg,
			&qhs_mss_cfg, &qhs_pcie_cfg,
			&qhs_prng, &qhs_qdss_cfg,
			&qhs_qspi, &qhs_qup02,
			&qhs_qup1, &qhs_qup2,
			&qhs_sdc2, &qhs_sdc4,
			&qhs_spss_cfg, &qhs_tcsr,
			&qhs_tlmm, &qhs_ufs_mem_cfg,
			&qhs_usb3_0, &qhs_venus_cfg,
			&qhs_vsense_ctrl_cfg, &qss_mnoc_cfg,
			&qss_pcie_anoc_cfg, &xs_qdss_stm,
			&xs_sys_tcu_cfg },
};

static struct qcom_icc_node qnm_gemnoc_cnoc = {
	.name = "qnm_gemnoc_cnoc",
	.channels = 1,
	.buswidth = 16,
	.num_links = 12,
	.link_nodes = { &qhs_aoss, &qhs_ipa,
			&qhs_ipc_router, &qhs_soccp,
			&qhs_tme_cfg, &qns_apss,
			&qss_cfg, &qss_ddrss_cfg,
			&qxs_boot_imem, &qxs_imem,
			&qxs_modem_boot_imem, &srvc_cnoc_main },
};

static struct qcom_icc_node qnm_gemnoc_pcie = {
	.name = "qnm_gemnoc_pcie",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &xs_pcie },
};

static struct qcom_icc_node alm_gpu_tcu = {
	.name = "alm_gpu_tcu",
	.channels = 1,
	.buswidth = 8,
	.num_links = 2,
	.link_nodes = { &qns_gem_noc_cnoc, &qns_llcc },
};

#endif
