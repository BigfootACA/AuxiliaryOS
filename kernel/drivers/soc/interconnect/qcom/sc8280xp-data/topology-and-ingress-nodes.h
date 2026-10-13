
/* Derived from Linux qcom,sc8280xp.h and drivers/interconnect/qcom/sc8280xp.c. */
#ifndef KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_SC8280XP_DATA_TOPOLOGY_AND_INGRESS_NODES_H
#define KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_SC8280XP_DATA_TOPOLOGY_AND_INGRESS_NODES_H

#include<kernel/soc/qcom/icc-rpmh.h>

#define MASTER_QSPI_0   0
#define MASTER_QUP_1   1
#define MASTER_QUP_2   2
#define MASTER_A1NOC_CFG  3
#define MASTER_IPA   4
#define MASTER_EMAC_1   5
#define MASTER_SDCC_4   6
#define MASTER_UFS_MEM   7
#define MASTER_USB3_0   8
#define MASTER_USB3_1   9
#define MASTER_USB3_MP   10
#define MASTER_USB4_0   11
#define MASTER_USB4_1   12
#define SLAVE_A1NOC_SNOC  13
#define SLAVE_USB_NOC_SNOC  14
#define SLAVE_SERVICE_A1NOC  15
#define MASTER_QDSS_BAM   0
#define MASTER_QUP_0   1
#define MASTER_A2NOC_CFG  2
#define MASTER_CRYPTO   3
#define MASTER_SENSORS_PROC  4
#define MASTER_SP   5
#define MASTER_EMAC   6
#define MASTER_PCIE_0   7
#define MASTER_PCIE_1   8
#define MASTER_PCIE_2A   9
#define MASTER_PCIE_2B   10
#define MASTER_PCIE_3A   11
#define MASTER_PCIE_3B   12
#define MASTER_PCIE_4   13
#define MASTER_QDSS_ETR   14
#define MASTER_SDCC_2   15
#define MASTER_UFS_CARD   16
#define SLAVE_A2NOC_SNOC  17
#define SLAVE_ANOC_PCIE_GEM_NOC  18
#define SLAVE_SERVICE_A2NOC  19
#define MASTER_QUP_CORE_0  1
#define MASTER_QUP_CORE_1  2
#define MASTER_QUP_CORE_2  3
#define SLAVE_QUP_CORE_0  5
#define SLAVE_QUP_CORE_1  6
#define SLAVE_QUP_CORE_2  7
#define MASTER_GEM_NOC_CNOC  0
#define MASTER_GEM_NOC_PCIE_SNOC 1
#define SLAVE_AHB2PHY_0   2
#define SLAVE_AHB2PHY_1   3
#define SLAVE_AHB2PHY_2   4
#define SLAVE_AOSS   5
#define SLAVE_APPSS   6
#define SLAVE_CAMERA_CFG  7
#define SLAVE_CLK_CTL   8
#define SLAVE_CDSP_CFG   9
#define SLAVE_CDSP1_CFG   10
#define SLAVE_RBCPR_CX_CFG  11
#define SLAVE_RBCPR_MMCX_CFG  12
#define SLAVE_RBCPR_MX_CFG  13
#define SLAVE_CPR_NSPCX   14
#define SLAVE_CRYPTO_0_CFG  15
#define SLAVE_CX_RDPM   16
#define SLAVE_DCC_CFG   17
#define SLAVE_DISPLAY_CFG  18
#define SLAVE_DISPLAY1_CFG  19
#define SLAVE_EMAC_CFG   20
#define SLAVE_EMAC1_CFG   21
#define SLAVE_GFX3D_CFG   22
#define SLAVE_HWKM   23
#define SLAVE_IMEM_CFG   24
#define SLAVE_IPA_CFG   25
#define SLAVE_IPC_ROUTER_CFG  26
#define SLAVE_LPASS   27
#define SLAVE_MX_RDPM   28
#define SLAVE_MXC_RDPM   29
#define SLAVE_PCIE_0_CFG  30
#define SLAVE_PCIE_1_CFG  31
#define SLAVE_PCIE_2A_CFG  32
#define SLAVE_PCIE_2B_CFG  33
#define SLAVE_PCIE_3A_CFG  34
#define SLAVE_PCIE_3B_CFG  35
#define SLAVE_PCIE_4_CFG  36
#define SLAVE_PCIE_RSC_CFG  37
#define SLAVE_PDM   38
#define SLAVE_PIMEM_CFG   39
#define SLAVE_PKA_WRAPPER_CFG  40
#define SLAVE_PMU_WRAPPER_CFG  41
#define SLAVE_QDSS_CFG   42
#define SLAVE_QSPI_0   43
#define SLAVE_QUP_0   44
#define SLAVE_QUP_1   45
#define SLAVE_QUP_2   46
#define SLAVE_SDCC_2   47
#define SLAVE_SDCC_4   48
#define SLAVE_SECURITY   49
#define SLAVE_SMMUV3_CFG  50
#define SLAVE_SMSS_CFG   51
#define SLAVE_SPSS_CFG   52
#define SLAVE_TCSR   53
#define SLAVE_TLMM   54
#define SLAVE_UFS_CARD_CFG  55
#define SLAVE_UFS_MEM_CFG  56
#define SLAVE_USB3_0   57
#define SLAVE_USB3_1   58
#define SLAVE_USB3_MP   59
#define SLAVE_USB4_0   60
#define SLAVE_USB4_1   61
#define SLAVE_VENUS_CFG   62
#define SLAVE_VSENSE_CTRL_CFG  63
#define SLAVE_VSENSE_CTRL_R_CFG  64
#define SLAVE_A1NOC_CFG   65
#define SLAVE_A2NOC_CFG   66
#define SLAVE_ANOC_PCIE_BRIDGE_CFG 67
#define SLAVE_DDRSS_CFG   68
#define SLAVE_CNOC_MNOC_CFG  69
#define SLAVE_SNOC_CFG   70
#define SLAVE_SNOC_SF_BRIDGE_CFG 71
#define SLAVE_IMEM   72
#define SLAVE_PIMEM   73
#define SLAVE_SERVICE_CNOC  74
#define SLAVE_PCIE_0   75
#define SLAVE_PCIE_1   76
#define SLAVE_PCIE_2A   77
#define SLAVE_PCIE_2B   78
#define SLAVE_PCIE_3A   79
#define SLAVE_PCIE_3B   80
#define SLAVE_PCIE_4   81
#define SLAVE_QDSS_STM   82
#define SLAVE_SMSS   83
#define SLAVE_TCU   84
#define MASTER_CNOC_DC_NOC  0
#define SLAVE_LLCC_CFG   1
#define SLAVE_GEM_NOC_CFG  2
#define MASTER_GPU_TCU   0
#define MASTER_PCIE_TCU   1
#define MASTER_SYS_TCU   2
#define MASTER_APPSS_PROC  3
#define MASTER_COMPUTE_NOC  4
#define MASTER_COMPUTE_NOC_1  5
#define MASTER_GEM_NOC_CFG  6
#define MASTER_GFX3D   7
#define MASTER_MNOC_HF_MEM_NOC  8
#define MASTER_MNOC_SF_MEM_NOC  9
#define MASTER_ANOC_PCIE_GEM_NOC 10
#define MASTER_SNOC_GC_MEM_NOC  11
#define MASTER_SNOC_SF_MEM_NOC  12
#define SLAVE_GEM_NOC_CNOC  13
#define SLAVE_LLCC   14
#define SLAVE_GEM_NOC_PCIE_CNOC  15
#define SLAVE_SERVICE_GEM_NOC_1  16
#define SLAVE_SERVICE_GEM_NOC_2  17
#define SLAVE_SERVICE_GEM_NOC  18
#define MASTER_CNOC_LPASS_AG_NOC 0
#define MASTER_LPASS_PROC  1
#define SLAVE_LPASS_CORE_CFG  2
#define SLAVE_LPASS_LPI_CFG  3
#define SLAVE_LPASS_MPU_CFG  4
#define SLAVE_LPASS_TOP_CFG  5
#define SLAVE_LPASS_SNOC  6
#define SLAVE_SERVICES_LPASS_AML_NOC 7
#define SLAVE_SERVICE_LPASS_AG_NOC 8
#define MASTER_LLCC   0
#define SLAVE_EBI1   1
#define MASTER_CAMNOC_HF  0
#define MASTER_MDP0   1
#define MASTER_MDP1   2
#define MASTER_MDP_CORE1_0  3
#define MASTER_MDP_CORE1_1  4
#define MASTER_CNOC_MNOC_CFG  5
#define MASTER_ROTATOR   6
#define MASTER_ROTATOR_1  7
#define MASTER_VIDEO_P0   8
#define MASTER_VIDEO_P1   9
#define MASTER_VIDEO_PROC  10
#define MASTER_CAMNOC_ICP  11
#define MASTER_CAMNOC_SF  12
#define SLAVE_MNOC_HF_MEM_NOC  13
#define SLAVE_MNOC_SF_MEM_NOC  14
#define SLAVE_SERVICE_MNOC  15
#define MASTER_CDSP_NOC_CFG  0
#define MASTER_CDSP_PROC  1
#define SLAVE_CDSP_MEM_NOC  2
#define SLAVE_NSP_XFR   3
#define SLAVE_SERVICE_NSP_NOC  4
#define MASTER_CDSPB_NOC_CFG  0
#define MASTER_CDSP_PROC_B  1
#define SLAVE_CDSPB_MEM_NOC  2
#define SLAVE_NSPB_XFR   3
#define SLAVE_SERVICE_NSPB_NOC  4
#define MASTER_A1NOC_SNOC  0
#define MASTER_A2NOC_SNOC  1
#define MASTER_USB_NOC_SNOC  2
#define MASTER_LPASS_ANOC  3
#define MASTER_SNOC_CFG   4
#define MASTER_PIMEM   5
#define MASTER_GIC   6
#define SLAVE_SNOC_GEM_NOC_GC  7
#define SLAVE_SNOC_GEM_NOC_SF  8
#define SLAVE_SERVICE_SNOC  9
static struct qcom_icc_node qhm_qspi;
static struct qcom_icc_node qhm_qup1;
static struct qcom_icc_node qhm_qup2;
static struct qcom_icc_node qnm_a1noc_cfg;
static struct qcom_icc_node qxm_ipa;
static struct qcom_icc_node xm_emac_1;
static struct qcom_icc_node xm_sdc4;
static struct qcom_icc_node xm_ufs_mem;
static struct qcom_icc_node xm_usb3_0;
static struct qcom_icc_node xm_usb3_1;
static struct qcom_icc_node xm_usb3_mp;
static struct qcom_icc_node xm_usb4_host0;
static struct qcom_icc_node xm_usb4_host1;
static struct qcom_icc_node qhm_qdss_bam;
static struct qcom_icc_node qhm_qup0;
static struct qcom_icc_node qnm_a2noc_cfg;
static struct qcom_icc_node qxm_crypto;
static struct qcom_icc_node qxm_sensorss_q6;
static struct qcom_icc_node qxm_sp;
static struct qcom_icc_node xm_emac_0;
static struct qcom_icc_node xm_pcie3_0;
static struct qcom_icc_node xm_pcie3_1;
static struct qcom_icc_node xm_pcie3_2a;
static struct qcom_icc_node xm_pcie3_2b;
static struct qcom_icc_node xm_pcie3_3a;
static struct qcom_icc_node xm_pcie3_3b;
static struct qcom_icc_node xm_pcie3_4;
static struct qcom_icc_node xm_qdss_etr;
static struct qcom_icc_node xm_sdc2;
static struct qcom_icc_node xm_ufs_card;
static struct qcom_icc_node qup0_core_master;
static struct qcom_icc_node qup1_core_master;
static struct qcom_icc_node qup2_core_master;
static struct qcom_icc_node qnm_gemnoc_cnoc;
static struct qcom_icc_node qnm_gemnoc_pcie;
static struct qcom_icc_node qnm_cnoc_dc_noc;
static struct qcom_icc_node alm_gpu_tcu;
static struct qcom_icc_node alm_pcie_tcu;
static struct qcom_icc_node alm_sys_tcu;
static struct qcom_icc_node chm_apps;
static struct qcom_icc_node qnm_cmpnoc0;
static struct qcom_icc_node qnm_cmpnoc1;
static struct qcom_icc_node qnm_gemnoc_cfg;
static struct qcom_icc_node qnm_gpu;
static struct qcom_icc_node qnm_mnoc_hf;
static struct qcom_icc_node qnm_mnoc_sf;
static struct qcom_icc_node qnm_pcie;
static struct qcom_icc_node qnm_snoc_gc;
static struct qcom_icc_node qnm_snoc_sf;
static struct qcom_icc_node qhm_config_noc;
static struct qcom_icc_node qxm_lpass_dsp;
static struct qcom_icc_node llcc_mc;
static struct qcom_icc_node qnm_camnoc_hf;
static struct qcom_icc_node qnm_mdp0_0;
static struct qcom_icc_node qnm_mdp0_1;
static struct qcom_icc_node qnm_mdp1_0;
static struct qcom_icc_node qnm_mdp1_1;
static struct qcom_icc_node qnm_mnoc_cfg;
static struct qcom_icc_node qnm_rot_0;
static struct qcom_icc_node qnm_rot_1;
static struct qcom_icc_node qnm_video0;
static struct qcom_icc_node qnm_video1;
static struct qcom_icc_node qnm_video_cvp;
static struct qcom_icc_node qxm_camnoc_icp;
static struct qcom_icc_node qxm_camnoc_sf;
static struct qcom_icc_node qhm_nsp_noc_config;
static struct qcom_icc_node qxm_nsp;
static struct qcom_icc_node qhm_nspb_noc_config;
static struct qcom_icc_node qxm_nspb;
static struct qcom_icc_node qnm_aggre1_noc;
static struct qcom_icc_node qnm_aggre2_noc;
static struct qcom_icc_node qnm_aggre_usb_noc;
static struct qcom_icc_node qnm_lpass_noc;
static struct qcom_icc_node qnm_snoc_cfg;
static struct qcom_icc_node qxm_pimem;
static struct qcom_icc_node xm_gic;
static struct qcom_icc_node qns_a1noc_snoc;
static struct qcom_icc_node qns_aggre_usb_snoc;
static struct qcom_icc_node srvc_aggre1_noc;
static struct qcom_icc_node qns_a2noc_snoc;
static struct qcom_icc_node qns_pcie_gem_noc;
static struct qcom_icc_node srvc_aggre2_noc;
static struct qcom_icc_node qup0_core_slave;
static struct qcom_icc_node qup1_core_slave;
static struct qcom_icc_node qup2_core_slave;
static struct qcom_icc_node qhs_ahb2phy0;
static struct qcom_icc_node qhs_ahb2phy1;
static struct qcom_icc_node qhs_ahb2phy2;
static struct qcom_icc_node qhs_aoss;
static struct qcom_icc_node qhs_apss;
static struct qcom_icc_node qhs_camera_cfg;
static struct qcom_icc_node qhs_clk_ctl;
static struct qcom_icc_node qhs_compute0_cfg;
static struct qcom_icc_node qhs_compute1_cfg;
static struct qcom_icc_node qhs_cpr_cx;
static struct qcom_icc_node qhs_cpr_mmcx;
static struct qcom_icc_node qhs_cpr_mx;
static struct qcom_icc_node qhs_cpr_nspcx;
static struct qcom_icc_node qhs_crypto0_cfg;
static struct qcom_icc_node qhs_cx_rdpm;
static struct qcom_icc_node qhs_dcc_cfg;
static struct qcom_icc_node qhs_display0_cfg;
static struct qcom_icc_node qhs_display1_cfg;
static struct qcom_icc_node qhs_emac0_cfg;
static struct qcom_icc_node qhs_emac1_cfg;
static struct qcom_icc_node qhs_gpuss_cfg;
static struct qcom_icc_node qhs_hwkm;
static struct qcom_icc_node qhs_imem_cfg;
static struct qcom_icc_node qhs_ipa;
static struct qcom_icc_node qhs_ipc_router;
static struct qcom_icc_node qhs_lpass_cfg;
static struct qcom_icc_node qhs_mx_rdpm;
static struct qcom_icc_node qhs_mxc_rdpm;
static struct qcom_icc_node qhs_pcie0_cfg;
static struct qcom_icc_node qhs_pcie1_cfg;
static struct qcom_icc_node qhs_pcie2a_cfg;
static struct qcom_icc_node qhs_pcie2b_cfg;
static struct qcom_icc_node qhs_pcie3a_cfg;
static struct qcom_icc_node qhs_pcie3b_cfg;
static struct qcom_icc_node qhs_pcie4_cfg;
static struct qcom_icc_node qhs_pcie_rsc_cfg;
static struct qcom_icc_node qhs_pdm;
static struct qcom_icc_node qhs_pimem_cfg;
static struct qcom_icc_node qhs_pka_wrapper_cfg;
static struct qcom_icc_node qhs_pmu_wrapper_cfg;
static struct qcom_icc_node qhs_qdss_cfg;
static struct qcom_icc_node qhs_qspi;
static struct qcom_icc_node qhs_qup0;
static struct qcom_icc_node qhs_qup1;
static struct qcom_icc_node qhs_qup2;
static struct qcom_icc_node qhs_sdc2;
static struct qcom_icc_node qhs_sdc4;
static struct qcom_icc_node qhs_security;
static struct qcom_icc_node qhs_smmuv3_cfg;
static struct qcom_icc_node qhs_smss_cfg;
static struct qcom_icc_node qhs_spss_cfg;
static struct qcom_icc_node qhs_tcsr;
static struct qcom_icc_node qhs_tlmm;
static struct qcom_icc_node qhs_ufs_card_cfg;
static struct qcom_icc_node qhs_ufs_mem_cfg;
static struct qcom_icc_node qhs_usb3_0;
static struct qcom_icc_node qhs_usb3_1;
static struct qcom_icc_node qhs_usb3_mp;
static struct qcom_icc_node qhs_usb4_host_0;
static struct qcom_icc_node qhs_usb4_host_1;
static struct qcom_icc_node qhs_venus_cfg;
static struct qcom_icc_node qhs_vsense_ctrl_cfg;
static struct qcom_icc_node qhs_vsense_ctrl_r_cfg;
static struct qcom_icc_node qns_a1_noc_cfg;
static struct qcom_icc_node qns_a2_noc_cfg;
static struct qcom_icc_node qns_anoc_pcie_bridge_cfg;
static struct qcom_icc_node qns_ddrss_cfg;
static struct qcom_icc_node qns_mnoc_cfg;
static struct qcom_icc_node qns_snoc_cfg;
static struct qcom_icc_node qns_snoc_sf_bridge_cfg;
static struct qcom_icc_node qxs_imem;
static struct qcom_icc_node qxs_pimem;
static struct qcom_icc_node srvc_cnoc;
static struct qcom_icc_node xs_pcie_0;
static struct qcom_icc_node xs_pcie_1;
static struct qcom_icc_node xs_pcie_2a;
static struct qcom_icc_node xs_pcie_2b;
static struct qcom_icc_node xs_pcie_3a;
static struct qcom_icc_node xs_pcie_3b;
static struct qcom_icc_node xs_pcie_4;
static struct qcom_icc_node xs_qdss_stm;
static struct qcom_icc_node xs_smss;
static struct qcom_icc_node xs_sys_tcu_cfg;
static struct qcom_icc_node qhs_llcc;
static struct qcom_icc_node qns_gemnoc;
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
static struct qcom_icc_node qns_sysnoc;
static struct qcom_icc_node srvc_niu_aml_noc;
static struct qcom_icc_node srvc_niu_lpass_agnoc;
static struct qcom_icc_node ebi;
static struct qcom_icc_node qns_mem_noc_hf;
static struct qcom_icc_node qns_mem_noc_sf;
static struct qcom_icc_node srvc_mnoc;
static struct qcom_icc_node qns_nsp_gemnoc;
static struct qcom_icc_node qxs_nsp_xfr;
static struct qcom_icc_node service_nsp_noc;
static struct qcom_icc_node qns_nspb_gemnoc;
static struct qcom_icc_node qxs_nspb_xfr;
static struct qcom_icc_node service_nspb_noc;
static struct qcom_icc_node qns_gemnoc_gc;
static struct qcom_icc_node qns_gemnoc_sf;
static struct qcom_icc_node srvc_snoc;

static struct qcom_icc_node qhm_qspi = {
	.name = "qhm_qspi",
	.channels = 1,
	.buswidth = 4,
	.qosbox = &(const struct qcom_icc_qosbox) {
		.num_ports = 1,
		.port_offsets = { 0x5000 },
		.prio = 2,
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
		.port_offsets = { 0x6000 },
		.prio = 2,
	},
	.num_links = 1,
	.link_nodes = { &qns_a1noc_snoc },
};

static struct qcom_icc_node qhm_qup2 = {
	.name = "qhm_qup2",
	.channels = 1,
	.buswidth = 4,
	.qosbox = &(const struct qcom_icc_qosbox) {
		.num_ports = 1,
		.port_offsets = { 0xc000 },
		.prio = 2,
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

#endif
