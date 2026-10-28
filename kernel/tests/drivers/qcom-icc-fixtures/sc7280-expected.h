/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SC7280_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SC7280_EXPECTED_H

static const qcom_icc_expected_fabric sc7280_expected_fabrics[]={
	{"qcom,sc7280-aggre1-noc","qnoc-sc7280",15,3},
	{"qcom,sc7280-aggre2-noc","qnoc-sc7280",8,1},
	{"qcom,sc7280-clk-virt","qnoc-sc7280",4,2},
	{"qcom,sc7280-cnoc2","qnoc-sc7280",47,2},
	{"qcom,sc7280-cnoc3","qnoc-sc7280",15,4},
	{"qcom,sc7280-dc-noc","qnoc-sc7280",3,0},
	{"qcom,sc7280-gem-noc","qnoc-sc7280",19,4},
	{"qcom,sc7280-lpass-ag-noc","qnoc-sc7280",7,0},
	{"qcom,sc7280-mc-virt","qnoc-sc7280",2,2},
	{"qcom,sc7280-mmss-noc","qnoc-sc7280",10,4},
	{"qcom,sc7280-nsp-noc","qnoc-sc7280",4,2},
	{"qcom,sc7280-system-noc","qnoc-sc7280",8,4},
};

static const qcom_icc_expected_route sc7280_expected_routes[]={
	{"xm_ufs_mem","ebi"},
	{"xm_sdc1","ebi"},
	{"xm_usb2","ebi"},
	{"qnm_pcie","ebi"},
	{"qxm_mdp0","ebi"},
};


#endif
