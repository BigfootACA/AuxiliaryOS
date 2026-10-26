/* SPDX-License-Identifier: GPL-2.0-only */
/* Derived from downstream sun.c: PCIe CRM HW client 0. */
#ifndef QCOM_SM8750_CESTA_DATA_H
#define QCOM_SM8750_CESTA_DATA_H

static qcom_icc_node crm_pcie,crm_pcie_mem,crm_gem,crm_llcc,crm_mc,crm_ebi;

static qcom_icc_node crm_pcie={
	.name="pcie-crm-master",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&crm_pcie_mem},
};
static qcom_icc_node crm_pcie_mem={
	.name="pcie-crm-gem-slave",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&crm_gem},
};
static qcom_icc_node crm_gem={
	.name="pcie-crm-gem-master",.channels=1,.buswidth=8,.num_links=1,.link_nodes={&crm_llcc},
};
static qcom_icc_node crm_llcc={
	.name="pcie-crm-llcc",.channels=4,.buswidth=16,.num_links=1,.link_nodes={&crm_mc},
};
static qcom_icc_node crm_mc={
	.name="pcie-crm-mc",.channels=4,.buswidth=4,.num_links=1,.link_nodes={&crm_ebi},
};
static qcom_icc_node crm_ebi={.name="pcie-crm-ebi",.channels=4,.buswidth=4};

static qcom_icc_bcm crm_sn4={
	.name="SN4",.voter_idx=1,.crm_node=3,.num_nodes=1,.nodes={&crm_pcie_mem},
};
static qcom_icc_bcm crm_sh0={
	.name="SH0",.voter_idx=1,.crm_node=1,.num_nodes=1,.nodes={&crm_llcc},
};
static qcom_icc_bcm crm_sh1={
	.name="SH1",.voter_idx=1,.crm_node=2,.enable_mask=1,.num_nodes=1,.nodes={&crm_gem},
};
static qcom_icc_bcm crm_mc0={
	.name="MC0",.voter_idx=1,.crm_node=0,.num_nodes=1,.nodes={&crm_ebi},
};
static qcom_icc_bcm crm_acv={
	.name="ACV",.voter_idx=1,.crm_node=5,.enable_mask=1,.num_nodes=1,.nodes={&crm_ebi},
};

enum{
	CRM_PCIE_MASTER=ARRAY_SIZE(pcie_anoc_nodes),CRM_PCIE_SLAVE,
	CRM_GEM_MASTER=ARRAY_SIZE(gem_noc_nodes),CRM_GEM_SLAVE,
	CRM_MC_MASTER=ARRAY_SIZE(mc_virt_nodes),CRM_MC_SLAVE,
};

static const qcom_icc_id_map crm_pcie_ids[]={{5003,CRM_PCIE_MASTER},{5515,CRM_PCIE_SLAVE}};
static const qcom_icc_id_map crm_gem_ids[]={{5002,CRM_GEM_MASTER},{5514,CRM_GEM_SLAVE}};
static const qcom_icc_id_map crm_mc_ids[]={{5001,CRM_MC_MASTER},{5512,CRM_MC_SLAVE}};

static qcom_icc_node*const cesta_pcie_nodes[]={
	[MASTER_PCIE_ANOC_CFG]=&qsm_pcie_anoc_cfg,[MASTER_PCIE_0]=&xm_pcie3,
	[SLAVE_ANOC_PCIE_GEM_NOC]=&qns_pcie_mem_noc,[SLAVE_SERVICE_PCIE_ANOC]=&srvc_pcie_aggre_noc,
	[CRM_PCIE_MASTER]=&crm_pcie,[CRM_PCIE_SLAVE]=&crm_pcie_mem,
};
static qcom_icc_node*const cesta_gem_nodes[]={
	[MASTER_GPU_TCU]=&alm_gpu_tcu,[MASTER_SYS_TCU]=&alm_sys_tcu,[MASTER_APPSS_PROC]=&chm_apps,
	[MASTER_GFX3D]=&qnm_gpu,[MASTER_LPASS_GEM_NOC]=&qnm_lpass_gemnoc,[MASTER_MSS_PROC]=&qnm_mdsp,
	[MASTER_MNOC_HF_MEM_NOC]=&qnm_mnoc_hf,[MASTER_MNOC_SF_MEM_NOC]=&qnm_mnoc_sf,
	[MASTER_COMPUTE_NOC]=&qnm_nsp_gemnoc,[MASTER_ANOC_PCIE_GEM_NOC]=&qnm_pcie,
	[MASTER_SNOC_SF_MEM_NOC]=&qnm_snoc_sf,[MASTER_UBWC_P]=&qnm_ubwc_p,[MASTER_GIC]=&xm_gic,
	[SLAVE_UBWC_P]=&chs_ubwc_p,[SLAVE_GEM_NOC_CNOC]=&qns_gem_noc_cnoc,
	[SLAVE_LLCC]=&qns_llcc,[SLAVE_MEM_NOC_PCIE_SNOC]=&qns_pcie,
	[CRM_GEM_MASTER]=&crm_gem,[CRM_GEM_SLAVE]=&crm_llcc,
};
static qcom_icc_node*const cesta_mc_nodes[]={
	[MASTER_LLCC]=&llcc_mc,[SLAVE_EBI1]=&ebi,[CRM_MC_MASTER]=&crm_mc,[CRM_MC_SLAVE]=&crm_ebi,
};
static qcom_icc_bcm*const cesta_pcie_bcms[]={&bcm_sn4,&crm_sn4};
static qcom_icc_bcm*const cesta_gem_bcms[]={&bcm_sh0,&bcm_sh1,&bcm_ubw0,&crm_sh0,&crm_sh1};
static qcom_icc_bcm*const cesta_mc_bcms[]={&bcm_acv,&bcm_mc0,&crm_acv,&crm_mc0};
static const char*const cesta_voters[]={"hlos","pcie_crm_hw_0"};

static const qcom_icc_desc sun_cesta_pcie={
	.downstream_ids=sm8750_downstream_ids,.num_downstream_ids=ARRAY_SIZE(sm8750_downstream_ids),
	.extra_downstream_ids=crm_pcie_ids,.num_extra_downstream_ids=ARRAY_SIZE(crm_pcie_ids),
	.nodes=cesta_pcie_nodes,.num_nodes=ARRAY_SIZE(cesta_pcie_nodes),
	.bcms=cesta_pcie_bcms,.num_bcms=ARRAY_SIZE(cesta_pcie_bcms),
	.voters=cesta_voters,.num_voters=ARRAY_SIZE(cesta_voters),
};
static const qcom_icc_desc sun_cesta_gem={
	.downstream_ids=sm8750_downstream_ids,.num_downstream_ids=ARRAY_SIZE(sm8750_downstream_ids),
	.extra_downstream_ids=crm_gem_ids,.num_extra_downstream_ids=ARRAY_SIZE(crm_gem_ids),
	.nodes=cesta_gem_nodes,.num_nodes=ARRAY_SIZE(cesta_gem_nodes),
	.bcms=cesta_gem_bcms,.num_bcms=ARRAY_SIZE(cesta_gem_bcms),
	.voters=cesta_voters,.num_voters=ARRAY_SIZE(cesta_voters),
};
static const qcom_icc_desc sun_cesta_mc={
	.downstream_ids=sm8750_downstream_ids,.num_downstream_ids=ARRAY_SIZE(sm8750_downstream_ids),
	.extra_downstream_ids=crm_mc_ids,.num_extra_downstream_ids=ARRAY_SIZE(crm_mc_ids),
	.nodes=cesta_mc_nodes,.num_nodes=ARRAY_SIZE(cesta_mc_nodes),
	.bcms=cesta_mc_bcms,.num_bcms=ARRAY_SIZE(cesta_mc_bcms),
	.voters=cesta_voters,.num_voters=ARRAY_SIZE(cesta_voters),
};
#endif
