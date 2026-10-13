
/* Derived from Linux qcom,sc7280.h and drivers/interconnect/qcom/sc7280.c. */
#ifndef KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_SC7280_DATA_TOPOLOGY_AND_INGRESS_NODES_H
#define KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_SC7280_DATA_TOPOLOGY_AND_INGRESS_NODES_H

#include<kernel/soc/qcom/icc-rpmh.h>

#define MASTER_QSPI_0   0
#define MASTER_QUP_0   1
#define MASTER_QUP_1   2
#define MASTER_A1NOC_CFG   3
#define MASTER_PCIE_0   4
#define MASTER_PCIE_1   5
#define MASTER_SDCC_1   6
#define MASTER_SDCC_2   7
#define MASTER_SDCC_4   8
#define MASTER_UFS_MEM   9
#define MASTER_USB2   10
#define MASTER_USB3_0   11
#define SLAVE_A1NOC_SNOC   12
#define SLAVE_ANOC_PCIE_GEM_NOC   13
#define SLAVE_SERVICE_A1NOC   14
#define MASTER_QDSS_BAM   0
#define MASTER_A2NOC_CFG   1
#define MASTER_CNOC_A2NOC   2
#define MASTER_CRYPTO   3
#define MASTER_IPA   4
#define MASTER_QDSS_ETR   5
#define SLAVE_A2NOC_SNOC   6
#define SLAVE_SERVICE_A2NOC   7
#define MASTER_QUP_CORE_0   0
#define MASTER_QUP_CORE_1  1
#define SLAVE_QUP_CORE_0   2
#define SLAVE_QUP_CORE_1   3
#define MASTER_CNOC3_CNOC2   0
#define MASTER_QDSS_DAP   1
#define SLAVE_AHB2PHY_SOUTH   2
#define SLAVE_AHB2PHY_NORTH   3
#define SLAVE_CAMERA_CFG   4
#define SLAVE_CLK_CTL   5
#define SLAVE_CDSP_CFG   6
#define SLAVE_RBCPR_CX_CFG   7
#define SLAVE_RBCPR_MX_CFG   8
#define SLAVE_CRYPTO_0_CFG   9
#define SLAVE_CX_RDPM   10
#define SLAVE_DCC_CFG   11
#define SLAVE_DISPLAY_CFG   12
#define SLAVE_GFX3D_CFG   13
#define SLAVE_HWKM   14
#define SLAVE_IMEM_CFG   15
#define SLAVE_IPA_CFG   16
#define SLAVE_IPC_ROUTER_CFG   17
#define SLAVE_LPASS   18
#define SLAVE_CNOC_MSS   19
#define SLAVE_MX_RDPM   20
#define SLAVE_PCIE_0_CFG   21
#define SLAVE_PCIE_1_CFG   22
#define SLAVE_PDM   23
#define SLAVE_PIMEM_CFG   24
#define SLAVE_PKA_WRAPPER_CFG   25
#define SLAVE_PMU_WRAPPER_CFG   26
#define SLAVE_QDSS_CFG   27
#define SLAVE_QSPI_0   28
#define SLAVE_QUP_0   29
#define SLAVE_QUP_1   30
#define SLAVE_SDCC_1   31
#define SLAVE_SDCC_2   32
#define SLAVE_SDCC_4   33
#define SLAVE_SECURITY   34
#define SLAVE_TCSR   35
#define SLAVE_TLMM   36
#define SLAVE_UFS_MEM_CFG   37
#define SLAVE_USB2   38
#define SLAVE_USB3_0   39
#define SLAVE_VENUS_CFG   40
#define SLAVE_VSENSE_CTRL_CFG   41
#define SLAVE_A1NOC_CFG   42
#define SLAVE_A2NOC_CFG   43
#define SLAVE_CNOC2_CNOC3   44
#define SLAVE_CNOC_MNOC_CFG   45
#define SLAVE_SNOC_CFG   46
#define MASTER_CNOC2_CNOC3   0
#define MASTER_GEM_NOC_CNOC   1
#define MASTER_GEM_NOC_PCIE_SNOC   2
#define SLAVE_AOSS   3
#define SLAVE_APPSS   4
#define SLAVE_CNOC3_CNOC2   5
#define SLAVE_CNOC_A2NOC   6
#define SLAVE_DDRSS_CFG   7
#define SLAVE_BOOT_IMEM   8
#define SLAVE_IMEM   9
#define SLAVE_PIMEM   10
#define SLAVE_PCIE_0   11
#define SLAVE_PCIE_1   12
#define SLAVE_QDSS_STM   13
#define SLAVE_TCU   14
#define MASTER_CNOC_DC_NOC   0
#define SLAVE_LLCC_CFG   1
#define SLAVE_GEM_NOC_CFG   2
#define MASTER_GPU_TCU   0
#define MASTER_SYS_TCU   1
#define MASTER_APPSS_PROC   2
#define MASTER_COMPUTE_NOC   3
#define MASTER_GEM_NOC_CFG   4
#define MASTER_GFX3D   5
#define MASTER_MNOC_HF_MEM_NOC   6
#define MASTER_MNOC_SF_MEM_NOC   7
#define MASTER_ANOC_PCIE_GEM_NOC   8
#define MASTER_SNOC_GC_MEM_NOC   9
#define MASTER_SNOC_SF_MEM_NOC   10
#define SLAVE_MSS_PROC_MS_MPU_CFG   11
#define SLAVE_MCDMA_MS_MPU_CFG   12
#define SLAVE_GEM_NOC_CNOC   13
#define SLAVE_LLCC   14
#define SLAVE_MEM_NOC_PCIE_SNOC   15
#define SLAVE_SERVICE_GEM_NOC_1   16
#define SLAVE_SERVICE_GEM_NOC_2   17
#define SLAVE_SERVICE_GEM_NOC   18
#define MASTER_CNOC_LPASS_AG_NOC   0
#define SLAVE_LPASS_CORE_CFG   1
#define SLAVE_LPASS_LPI_CFG   2
#define SLAVE_LPASS_MPU_CFG   3
#define SLAVE_LPASS_TOP_CFG   4
#define SLAVE_SERVICES_LPASS_AML_NOC   5
#define SLAVE_SERVICE_LPASS_AG_NOC   6
#define MASTER_LLCC   0
#define SLAVE_EBI1   1
#define MASTER_CNOC_MNOC_CFG   0
#define MASTER_VIDEO_P0   1
#define MASTER_VIDEO_PROC   2
#define MASTER_CAMNOC_HF   3
#define MASTER_CAMNOC_ICP   4
#define MASTER_CAMNOC_SF   5
#define MASTER_MDP0   6
#define SLAVE_MNOC_HF_MEM_NOC   7
#define SLAVE_MNOC_SF_MEM_NOC   8
#define SLAVE_SERVICE_MNOC   9
#define MASTER_CDSP_NOC_CFG   0
#define MASTER_CDSP_PROC   1
#define SLAVE_CDSP_MEM_NOC   2
#define SLAVE_SERVICE_NSP_NOC   3
#define MASTER_A1NOC_SNOC   0
#define MASTER_A2NOC_SNOC   1
#define MASTER_SNOC_CFG   2
#define MASTER_PIMEM   3
#define MASTER_GIC   4
#define SLAVE_SNOC_GEM_NOC_GC   5
#define SLAVE_SNOC_GEM_NOC_SF   6
#define SLAVE_SERVICE_SNOC   7
static struct qcom_icc_node qhm_qspi;
static struct qcom_icc_node qhm_qup0;
static struct qcom_icc_node qhm_qup1;
static struct qcom_icc_node qnm_a1noc_cfg;
static struct qcom_icc_node xm_sdc1;
static struct qcom_icc_node xm_sdc2;
static struct qcom_icc_node xm_sdc4;
static struct qcom_icc_node xm_ufs_mem;
static struct qcom_icc_node xm_usb2;
static struct qcom_icc_node xm_usb3_0;
static struct qcom_icc_node qhm_qdss_bam;
static struct qcom_icc_node qnm_a2noc_cfg;
static struct qcom_icc_node qnm_cnoc_datapath;
static struct qcom_icc_node qxm_crypto;
static struct qcom_icc_node qxm_ipa;
static struct qcom_icc_node xm_pcie3_0;
static struct qcom_icc_node xm_pcie3_1;
static struct qcom_icc_node xm_qdss_etr;
static struct qcom_icc_node qup0_core_master;
static struct qcom_icc_node qup1_core_master;
static struct qcom_icc_node qnm_cnoc3_cnoc2;
static struct qcom_icc_node xm_qdss_dap;
static struct qcom_icc_node qnm_cnoc2_cnoc3;
static struct qcom_icc_node qnm_gemnoc_cnoc;
static struct qcom_icc_node qnm_gemnoc_pcie;
static struct qcom_icc_node qnm_cnoc_dc_noc;
static struct qcom_icc_node alm_gpu_tcu;
static struct qcom_icc_node alm_sys_tcu;
static struct qcom_icc_node chm_apps;
static struct qcom_icc_node qnm_cmpnoc;
static struct qcom_icc_node qnm_gemnoc_cfg;
static struct qcom_icc_node qnm_gpu;
static struct qcom_icc_node qnm_mnoc_hf;
static struct qcom_icc_node qnm_mnoc_sf;
static struct qcom_icc_node qnm_pcie;
static struct qcom_icc_node qnm_snoc_gc;
static struct qcom_icc_node qnm_snoc_sf;
static struct qcom_icc_node qhm_config_noc;
static struct qcom_icc_node llcc_mc;
static struct qcom_icc_node qnm_mnoc_cfg;
static struct qcom_icc_node qnm_video0;
static struct qcom_icc_node qnm_video_cpu;
static struct qcom_icc_node qxm_camnoc_hf;
static struct qcom_icc_node qxm_camnoc_icp;
static struct qcom_icc_node qxm_camnoc_sf;
static struct qcom_icc_node qxm_mdp0;
static struct qcom_icc_node qhm_nsp_noc_config;
static struct qcom_icc_node qxm_nsp;
static struct qcom_icc_node qnm_aggre1_noc;
static struct qcom_icc_node qnm_aggre2_noc;
static struct qcom_icc_node qnm_snoc_cfg;
static struct qcom_icc_node qxm_pimem;
static struct qcom_icc_node xm_gic;
static struct qcom_icc_node qns_a1noc_snoc;
static struct qcom_icc_node srvc_aggre1_noc;
static struct qcom_icc_node qns_a2noc_snoc;
static struct qcom_icc_node qns_pcie_mem_noc;
static struct qcom_icc_node srvc_aggre2_noc;
static struct qcom_icc_node qup0_core_slave;
static struct qcom_icc_node qup1_core_slave;
static struct qcom_icc_node qhs_ahb2phy0;
static struct qcom_icc_node qhs_ahb2phy1;
static struct qcom_icc_node qhs_camera_cfg;
static struct qcom_icc_node qhs_clk_ctl;
static struct qcom_icc_node qhs_compute_cfg;
static struct qcom_icc_node qhs_cpr_cx;
static struct qcom_icc_node qhs_cpr_mx;
static struct qcom_icc_node qhs_crypto0_cfg;
static struct qcom_icc_node qhs_cx_rdpm;
static struct qcom_icc_node qhs_dcc_cfg;
static struct qcom_icc_node qhs_display_cfg;
static struct qcom_icc_node qhs_gpuss_cfg;
static struct qcom_icc_node qhs_hwkm;
static struct qcom_icc_node qhs_imem_cfg;
static struct qcom_icc_node qhs_ipa;
static struct qcom_icc_node qhs_ipc_router;
static struct qcom_icc_node qhs_lpass_cfg;
static struct qcom_icc_node qhs_mss_cfg;
static struct qcom_icc_node qhs_mx_rdpm;
static struct qcom_icc_node qhs_pcie0_cfg;
static struct qcom_icc_node qhs_pcie1_cfg;
static struct qcom_icc_node qhs_pdm;
static struct qcom_icc_node qhs_pimem_cfg;
static struct qcom_icc_node qhs_pka_wrapper_cfg;
static struct qcom_icc_node qhs_pmu_wrapper_cfg;
static struct qcom_icc_node qhs_qdss_cfg;
static struct qcom_icc_node qhs_qspi;
static struct qcom_icc_node qhs_qup0;
static struct qcom_icc_node qhs_qup1;
static struct qcom_icc_node qhs_sdc1;
static struct qcom_icc_node qhs_sdc2;
static struct qcom_icc_node qhs_sdc4;
static struct qcom_icc_node qhs_security;
static struct qcom_icc_node qhs_tcsr;
static struct qcom_icc_node qhs_tlmm;
static struct qcom_icc_node qhs_ufs_mem_cfg;
static struct qcom_icc_node qhs_usb2;
static struct qcom_icc_node qhs_usb3_0;
static struct qcom_icc_node qhs_venus_cfg;
static struct qcom_icc_node qhs_vsense_ctrl_cfg;
static struct qcom_icc_node qns_a1_noc_cfg;
static struct qcom_icc_node qns_a2_noc_cfg;
static struct qcom_icc_node qns_cnoc2_cnoc3;
static struct qcom_icc_node qns_mnoc_cfg;
static struct qcom_icc_node qns_snoc_cfg;
static struct qcom_icc_node qhs_aoss;
static struct qcom_icc_node qhs_apss;
static struct qcom_icc_node qns_cnoc3_cnoc2;
static struct qcom_icc_node qns_cnoc_a2noc;
static struct qcom_icc_node qns_ddrss_cfg;
static struct qcom_icc_node qxs_boot_imem;
static struct qcom_icc_node qxs_imem;
static struct qcom_icc_node qxs_pimem;
static struct qcom_icc_node xs_pcie_0;
static struct qcom_icc_node xs_pcie_1;
static struct qcom_icc_node xs_qdss_stm;
static struct qcom_icc_node xs_sys_tcu_cfg;
static struct qcom_icc_node qhs_llcc;
static struct qcom_icc_node qns_gemnoc;
static struct qcom_icc_node qhs_mdsp_ms_mpu_cfg;
static struct qcom_icc_node qhs_modem_ms_mpu_cfg;
static struct qcom_icc_node qns_gem_noc_cnoc;
static struct qcom_icc_node qns_llcc;
static struct qcom_icc_node qns_pcie;
static struct qcom_icc_node srvc_even_gemnoc;
static struct qcom_icc_node srvc_odd_gemnoc;
static struct qcom_icc_node srvc_sys_gemnoc;
static struct qcom_icc_node qhs_lpass_core;
static struct qcom_icc_node qhs_lpass_lpi;
static struct qcom_icc_node qhs_lpass_mpu;
static struct qcom_icc_node qhs_lpass_top;
static struct qcom_icc_node srvc_niu_aml_noc;
static struct qcom_icc_node srvc_niu_lpass_agnoc;
static struct qcom_icc_node ebi;
static struct qcom_icc_node qns_mem_noc_hf;
static struct qcom_icc_node qns_mem_noc_sf;
static struct qcom_icc_node srvc_mnoc;
static struct qcom_icc_node qns_nsp_gemnoc;
static struct qcom_icc_node service_nsp_noc;
static struct qcom_icc_node qns_gemnoc_gc;
static struct qcom_icc_node qns_gemnoc_sf;
static struct qcom_icc_node srvc_snoc;

static struct qcom_icc_node qhm_qspi = {
	.name = "qhm_qspi",
	.channels = 1,
	.buswidth = 4,
	.qosbox = &(const struct qcom_icc_qosbox) {
		.num_ports = 1,
		.port_offsets = { 0x7000 },
		.prio = 2,
		.urg_fwd = 0,
	},
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node qhm_qup0 = {
	.name = "qhm_qup0",
	.channels = 1,
	.buswidth = 4,
	.qosbox = &(const struct qcom_icc_qosbox) {
		.num_ports = 1,
		.port_offsets = { 0x11000 },
		.prio = 2,
		.urg_fwd = 0,
	},
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node qhm_qup1 = {
	.name = "qhm_qup1",
	.channels = 1,
	.buswidth = 4,
	.qosbox = &(const struct qcom_icc_qosbox) {
		.num_ports = 1,
		.port_offsets = { 0x8000 },
		.prio = 2,
		.urg_fwd = 0,
	},
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node qnm_a1noc_cfg = {
	.name = "qnm_a1noc_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &srvc_aggre1_noc },
};

static struct qcom_icc_node xm_sdc1 = {
	.name = "xm_sdc1",
	.channels = 1,
	.buswidth = 8,
	.qosbox = &(const struct qcom_icc_qosbox) {
		.num_ports = 1,
		.port_offsets = { 0xc000 },
		.prio = 2,
		.urg_fwd = 0,
	},
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node xm_sdc2 = {
	.name = "xm_sdc2",
	.channels = 1,
	.buswidth = 8,
	.qosbox = &(const struct qcom_icc_qosbox) {
		.num_ports = 1,
		.port_offsets = { 0xe000 },
		.prio = 2,
		.urg_fwd = 0,
	},
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node xm_sdc4 = {
	.name = "xm_sdc4",
	.channels = 1,
	.buswidth = 8,
	.qosbox = &(const struct qcom_icc_qosbox) {
		.num_ports = 1,
		.port_offsets = { 0x9000 },
		.prio = 2,
		.urg_fwd = 0,
	},
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node xm_ufs_mem = {
	.name = "xm_ufs_mem",
	.channels = 1,
	.buswidth = 8,
	.qosbox = &(const struct qcom_icc_qosbox) {
		.num_ports = 1,
		.port_offsets = { 0xa000 },
		.prio = 2,
		.urg_fwd = 0,
	},
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node xm_usb2 = {
	.name = "xm_usb2",
	.channels = 1,
	.buswidth = 8,
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node xm_usb3_0 = {
	.name = "xm_usb3_0",
	.channels = 1,
	.buswidth = 8,
	.qosbox = &(const struct qcom_icc_qosbox) {
		.num_ports = 1,
		.port_offsets = { 0xb000 },
		.prio = 2,
		.urg_fwd = 0,
	},
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node qhm_qdss_bam = {
	.name = "qhm_qdss_bam",
	.channels = 1,
	.buswidth = 4,
	.qosbox = &(const struct qcom_icc_qosbox) {
		.num_ports = 1,
		.port_offsets = { 0x18000 },
		.prio = 2,
		.urg_fwd = 0,
	},
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

static struct qcom_icc_node qnm_a2noc_cfg = {
	.name = "qnm_a2noc_cfg",
	.channels = 1,
	.buswidth = 4,
	.num_links = 1,
	.link_nodes = { &srvc_aggre2_noc },
};

static struct qcom_icc_node qnm_cnoc_datapath = {
	.name = "qnm_cnoc_datapath",
	.channels = 1,
	.buswidth = 8,
	.qosbox = &(const struct qcom_icc_qosbox) {
		.num_ports = 1,
		.port_offsets = { 0x1c000 },
		.prio = 2,
		.urg_fwd = 0,
	},
	.num_links = 1,
	.link_nodes = { &qns_a2noc_snoc },
};

#endif
