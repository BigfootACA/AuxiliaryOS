/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_HAWI_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_HAWI_EXPECTED_H

static const qcom_icc_expected_fabric hawi_expected_fabrics[]={
	{"qcom,hawi-aggre1-noc","qnoc-hawi",15,1},
	{"qcom,hawi-clk-virt","qnoc-hawi",12,6},
	{"qcom,hawi-cnoc-main","qnoc-hawi",12,1},
	{"qcom,hawi-gem-noc","qnoc-hawi",17,3},
	{"qcom,hawi-llclpi-noc","qnoc-hawi",5,1},
	{"qcom,hawi-lpass-ag-noc","qnoc-hawi",2,0},
	{"qcom,hawi-lpass-lpiaon-noc","qnoc-hawi",3,1},
	{"qcom,hawi-lpass-lpicx-noc","qnoc-hawi",2,0},
	{"qcom,hawi-mc-virt","qnoc-hawi",4,3},
	{"qcom,hawi-mmss-noc","qnoc-hawi",13,2},
	{"qcom,hawi-nsp-noc","qnoc-hawi",2,1},
	{"qcom,hawi-pcie-anoc","qnoc-hawi",5,1},
	{"qcom,hawi-stdst-cfg","qnoc-hawi",38,2},
	{"qcom,hawi-stdst-main","qnoc-hawi",7,0},
	{"qcom,hawi-system-noc","qnoc-hawi",4,2},
};
static const qcom_icc_expected_route hawi_expected_routes[]={
	{"xm_ufs_mem","ebi"},
	{"xm_sdc2","ebi"},
	{"xm_usb3","ebi"},
	{"qnm_pcie","ebi"},
	{"qnm_mdp","ebi"},
};


#endif
