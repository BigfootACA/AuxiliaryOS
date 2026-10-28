/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SM8550_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SM8550_EXPECTED_H

static const qcom_icc_expected_fabric sm8550_expected_fabrics[]={
	{"qcom,sm8550-aggre1-noc","qnoc-sm8550",6,0},
	{"qcom,sm8550-aggre2-noc","qnoc-sm8550",9,1},
	{"qcom,sm8550-clk-virt","qnoc-sm8550",6,3},
	{"qcom,sm8550-config-noc","qnoc-sm8550",45,2},
	{"qcom,sm8550-cnoc-main","qnoc-sm8550",10,1},
	{"qcom,sm8550-gem-noc","qnoc-sm8550",15,2},
	{"qcom,sm8550-lpass-ag-noc","qnoc-sm8550",2,0},
	{"qcom,sm8550-lpass-lpiaon-noc","qnoc-sm8550",2,1},
	{"qcom,sm8550-lpass-lpicx-noc","qnoc-sm8550",2,0},
	{"qcom,sm8550-mc-virt","qnoc-sm8550",2,2},
	{"qcom,sm8550-mmss-noc","qnoc-sm8550",13,2},
	{"qcom,sm8550-nsp-noc","qnoc-sm8550",2,1},
	{"qcom,sm8550-pcie-anoc","qnoc-sm8550",5,1},
	{"qcom,sm8550-system-noc","qnoc-sm8550",6,4},
};

static const qcom_icc_expected_route sm8550_expected_routes[]={
	{"xm_ufs_mem","ebi"},
	{"xm_sdc2","ebi"},
	{"xm_usb3_0","ebi"},
	{"qnm_pcie","ebi"},
	{"qnm_mdp","ebi"},
};


#endif
