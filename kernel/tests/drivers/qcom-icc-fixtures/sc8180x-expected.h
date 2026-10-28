/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SC8180X_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SC8180X_EXPECTED_H

static const qcom_icc_expected_fabric sc8180x_expected_fabrics[]={
	{"qcom,sc8180x-aggre1-noc","qnoc-sc8180x",9,2},
	{"qcom,sc8180x-aggre2-noc","qnoc-sc8180x",21,2},
	{"qcom,sc8180x-camnoc-virt","qnoc-sc8180x",4,1},
	{"qcom,sc8180x-compute-noc","qnoc-sc8180x",2,2},
	{"qcom,sc8180x-config-noc","qnoc-sc8180x",57,1},
	{"qcom,sc8180x-gem-noc","qnoc-sc8180x",18,3},
	{"qcom,sc8180x-mc-virt","qnoc-sc8180x",2,2},
	{"qcom,sc8180x-mmss-noc","qnoc-sc8180x",13,3},
	{"qcom,sc8180x-qup-virt","qnoc-sc8180x",6,1},
	{"qcom,sc8180x-system-noc","qnoc-sc8180x",19,9},
};

static const qcom_icc_expected_route sc8180x_expected_routes[]={
	{"mas_xm_ufs_card","slv_ebi"},
	{"mas_xm_sdc2","slv_ebi"},
	{"mas_xm_usb3_0","slv_ebi"},
	{"mas_qnm_pcie","slv_ebi"},
	{"mas_qxm_mdp0","slv_ebi"},
};

#endif
