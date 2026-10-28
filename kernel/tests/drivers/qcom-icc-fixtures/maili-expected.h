/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_MAILI_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_MAILI_EXPECTED_H

static const qcom_icc_expected_fabric maili_expected_fabrics[]={
	{"qcom,maili-aggre-noc","qnoc-maili",16,1},
	{"qcom,maili-clk-virt","qnoc-maili",14,7},
	{"qcom,maili-cnoc-main","qnoc-maili",12,1},
	{"qcom,maili-gem-noc","qnoc-maili",17,3},
	{"qcom,maili-llclpi-noc","qnoc-maili",5,1},
	{"qcom,maili-lpass-ag-noc","qnoc-maili",2,0},
	{"qcom,maili-lpass-lpiaon-noc","qnoc-maili",3,1},
	{"qcom,maili-lpass-lpicx-noc","qnoc-maili",2,0},
	{"qcom,maili-mc-virt","qnoc-maili",4,3},
	{"qcom,maili-mmss-noc","qnoc-maili",13,2},
	{"qcom,maili-nsp-noc","qnoc-maili",2,1},
	{"qcom,maili-pcie-anoc","qnoc-maili",5,1},
	{"qcom,maili-stdst-cfg","qnoc-maili",40,2},
	{"qcom,maili-stdst-main","qnoc-maili",8,0},
	{"qcom,maili-system-noc","qnoc-maili",4,2},
};
static const qcom_icc_expected_route maili_expected_routes[]={
	{"xm_ufs_mem","ebi"},
	{"xm_sdc2","ebi"},
	{"xm_usb3","ebi"},
	{"qnm_pcie","ebi"},
	{"qnm_mdp","ebi"},
};


#endif
