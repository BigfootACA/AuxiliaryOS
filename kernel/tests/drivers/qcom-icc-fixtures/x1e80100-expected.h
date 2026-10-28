/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_X1E80100_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_X1E80100_EXPECTED_H

static const qcom_icc_expected_fabric x1e80100_expected_fabrics[]={
	{"qcom,x1e80100-aggre1-noc","qnoc-x1e80100",5,0},
	{"qcom,x1e80100-aggre2-noc","qnoc-x1e80100",8,1},
	{"qcom,x1e80100-clk-virt","qnoc-x1e80100",8,3},
	{"qcom,x1e80100-cnoc-cfg","qnoc-x1e80100",48,2},
	{"qcom,x1e80100-cnoc-main","qnoc-x1e80100",16,1},
	{"qcom,x1e80100-gem-noc","qnoc-x1e80100",15,2},
	{"qcom,x1e80100-lpass-ag-noc","qnoc-x1e80100",2,0},
	{"qcom,x1e80100-lpass-lpiaon-noc","qnoc-x1e80100",2,1},
	{"qcom,x1e80100-lpass-lpicx-noc","qnoc-x1e80100",2,0},
	{"qcom,x1e80100-mc-virt","qnoc-x1e80100",2,2},
	{"qcom,x1e80100-mmss-noc","qnoc-x1e80100",13,2},
	{"qcom,x1e80100-nsp-noc","qnoc-x1e80100",2,1},
	{"qcom,x1e80100-pcie-center-anoc","qnoc-x1e80100",3,1},
	{"qcom,x1e80100-pcie-north-anoc","qnoc-x1e80100",4,0},
	{"qcom,x1e80100-pcie-south-anoc","qnoc-x1e80100",6,0},
	{"qcom,x1e80100-system-noc","qnoc-x1e80100",5,4},
	{"qcom,x1e80100-usb-center-anoc","qnoc-x1e80100",3,0},
	{"qcom,x1e80100-usb-north-anoc","qnoc-x1e80100",3,0},
	{"qcom,x1e80100-usb-south-anoc","qnoc-x1e80100",7,0},
};

static const qcom_icc_expected_route x1e80100_expected_routes[]={
	{"xm_ufs_mem","ebi"},
	{"xm_sdc2","ebi"},
	{"qnm_aggre_usb_north_snoc","ebi"},
	{"alm_pcie_tcu","ebi"},
	{"qnm_mdp","ebi"},
};

#endif
