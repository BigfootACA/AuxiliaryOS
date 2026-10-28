/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SM8450_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SM8450_EXPECTED_H

static const qcom_icc_expected_fabric sm8450_expected_fabrics[]={
	{"qcom,sm8450-aggre1-noc","qnoc-sm8450",8,0},
	{"qcom,sm8450-aggre2-noc","qnoc-sm8450",13,1},
	{"qcom,sm8450-clk-virt","qnoc-sm8450",6,3},
	{"qcom,sm8450-config-noc","qnoc-sm8450",55,1},
	{"qcom,sm8450-gem-noc","qnoc-sm8450",18,4},
	{"qcom,sm8450-lpass-ag-noc","qnoc-sm8450",9,0},
	{"qcom,sm8450-mc-virt","qnoc-sm8450",4,4},
	{"qcom,sm8450-mmss-noc","qnoc-sm8450",18,4},
	{"qcom,sm8450-nsp-noc","qnoc-sm8450",4,1},
	{"qcom,sm8450-pcie-anoc","qnoc-sm8450",5,1},
	{"qcom,sm8450-system-noc","qnoc-sm8450",10,5},
};

static const qcom_icc_expected_route sm8450_expected_routes[]={
	{"xm_ufs_mem","ebi"},
	{"xm_sdc2","ebi"},
	{"xm_usb3_0","ebi"},
	{"qnm_pcie","ebi"},
	{"qnm_mdp","ebi"},
};

#endif
