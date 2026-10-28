/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SC8280XP_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SC8280XP_EXPECTED_H

static const qcom_icc_expected_fabric sc8280xp_expected_fabrics[]={
	{"qcom,sc8280xp-aggre1-noc","qnoc-sc8280xp",16,2},
	{"qcom,sc8280xp-aggre2-noc","qnoc-sc8280xp",20,3},
	{"qcom,sc8280xp-clk-virt","qnoc-sc8280xp",8,3},
	{"qcom,sc8280xp-config-noc","qnoc-sc8280xp",85,6},
	{"qcom,sc8280xp-dc-noc","qnoc-sc8280xp",3,0},
	{"qcom,sc8280xp-gem-noc","qnoc-sc8280xp",19,2},
	{"qcom,sc8280xp-lpass-ag-noc","qnoc-sc8280xp",9,1},
	{"qcom,sc8280xp-mc-virt","qnoc-sc8280xp",2,2},
	{"qcom,sc8280xp-mmss-noc","qnoc-sc8280xp",16,2},
	{"qcom,sc8280xp-nspa-noc","qnoc-sc8280xp",5,2},
	{"qcom,sc8280xp-nspb-noc","qnoc-sc8280xp",5,2},
	{"qcom,sc8280xp-system-noc","qnoc-sc8280xp",10,6},
};

static const qcom_icc_expected_route sc8280xp_expected_routes[]={
	{"xm_ufs_card","ebi"},
	{"xm_sdc2","ebi"},
	{"qnm_aggre_usb_noc","ebi"},
	{"alm_pcie_tcu","ebi"},
	{"qnm_mdp0_0","ebi"},
};


#endif
