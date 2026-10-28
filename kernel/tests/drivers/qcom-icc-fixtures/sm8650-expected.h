/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SM8650_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SM8650_EXPECTED_H

static const qcom_icc_expected_fabric sm8650_expected_fabrics[]={
	{"qcom,sm8650-aggre1-noc","qnoc-sm8650",7,0},
	{"qcom,sm8650-aggre2-noc","qnoc-sm8650",9,1},
	{"qcom,sm8650-clk-virt","qnoc-sm8650",6,3},
	{"qcom,sm8650-config-noc","qnoc-sm8650",47,1},
	{"qcom,sm8650-cnoc-main","qnoc-sm8650",13,1},
	{"qcom,sm8650-gem-noc","qnoc-sm8650",17,2},
	{"qcom,sm8650-lpass-ag-noc","qnoc-sm8650",2,0},
	{"qcom,sm8650-lpass-lpiaon-noc","qnoc-sm8650",2,1},
	{"qcom,sm8650-lpass-lpicx-noc","qnoc-sm8650",2,0},
	{"qcom,sm8650-mc-virt","qnoc-sm8650",2,2},
	{"qcom,sm8650-mmss-noc","qnoc-sm8650",13,2},
	{"qcom,sm8650-nsp-noc","qnoc-sm8650",2,1},
	{"qcom,sm8650-pcie-anoc","qnoc-sm8650",5,1},
	{"qcom,sm8650-system-noc","qnoc-sm8650",4,3},
};

static const qcom_icc_expected_route sm8650_expected_routes[]={
	{"xm_ufs_mem","ebi"},
	{"xm_sdc2","ebi"},
	{"xm_usb3_0","ebi"},
	{"qnm_pcie","ebi"},
	{"qnm_mdp","ebi"},
};


#endif
