/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_MILOS_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_MILOS_EXPECTED_H

static const qcom_icc_expected_fabric milos_expected_fabrics[]={
	{"qcom,milos-aggre1-noc","qnoc-milos",4,0},
	{"qcom,milos-aggre2-noc","qnoc-milos",10,1},
	{"qcom,milos-clk-virt","qnoc-milos",4,2},
	{"qcom,milos-cnoc-cfg","qnoc-milos",36,2},
	{"qcom,milos-cnoc-main","qnoc-milos",18,2},
	{"qcom,milos-gem-noc","qnoc-milos",16,2},
	{"qcom,milos-lpass-ag-noc","qnoc-milos",2,0},
	{"qcom,milos-mc-virt","qnoc-milos",2,2},
	{"qcom,milos-mmss-noc","qnoc-milos",11,2},
	{"qcom,milos-nsp-noc","qnoc-milos",2,1},
	{"qcom,milos-pcie-anoc","qnoc-milos",5,1},
	{"qcom,milos-system-noc","qnoc-milos",8,4},
};

static const qcom_icc_expected_route milos_expected_routes[]={
	{"xm_ufs_mem","ebi"},
	{"xm_sdc1","ebi"},
	{"xm_usb3_0","ebi"},
	{"qnm_pcie","ebi"},
	{"qnm_mdp","ebi"},
};

#endif
