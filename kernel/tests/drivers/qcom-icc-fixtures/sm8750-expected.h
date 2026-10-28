/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SM8750_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SM8750_EXPECTED_H

static const qcom_icc_expected_fabric sm8750_expected_fabrics[]={
	{"qcom,sm8750-aggre1-noc","qnoc-sm8750",7,0},
	{"qcom,sm8750-aggre2-noc","qnoc-sm8750",10,1},
	{"qcom,sm8750-clk-virt","qnoc-sm8750",6,3},
	{"qcom,sm8750-config-noc","qnoc-sm8750",34,2},
	{"qcom,sm8750-cnoc-main","qnoc-sm8750",15,1},
	{"qcom,sm8750-gem-noc","qnoc-sm8750",17,3},
	{"qcom,sm8750-lpass-ag-noc","qnoc-sm8750",2,0},
	{"qcom,sm8750-lpass-lpiaon-noc","qnoc-sm8750",2,1},
	{"qcom,sm8750-lpass-lpicx-noc","qnoc-sm8750",2,0},
	{"qcom,sm8750-mc-virt","qnoc-sm8750",2,2},
	{"qcom,sm8750-mmss-noc","qnoc-sm8750",14,2},
	{"qcom,sm8750-nsp-noc","qnoc-sm8750",2,1},
	{"qcom,sm8750-pcie-anoc","qnoc-sm8750",4,1},
	{"qcom,sm8750-system-noc","qnoc-sm8750",3,3},
};

static const qcom_icc_expected_route sm8750_expected_routes[]={
	{"xm_ufs_mem","ebi"},
	{"xm_sdc2","ebi"},
	{"xm_usb3_0","ebi"},
	{"xm_pcie3","ebi"},
	{"qnm_mdp","ebi"},
};

#endif
