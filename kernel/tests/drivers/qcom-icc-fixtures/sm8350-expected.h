/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SM8350_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SM8350_EXPECTED_H

static const qcom_icc_expected_fabric sm8350_expected_fabrics[]={
	{"qcom,sm8350-aggre1-noc","qnoc-sm8350",9,0},
	{"qcom,sm8350-aggre2-noc","qnoc-sm8350",14,4},
	{"qcom,sm8350-config-noc","qnoc-sm8350",61,5},
	{"qcom,sm8350-dc-noc","qnoc-sm8350",3,0},
	{"qcom,sm8350-gem-noc","qnoc-sm8350",19,4},
	{"qcom,sm8350-lpass-ag-noc","qnoc-sm8350",7,0},
	{"qcom,sm8350-mc-virt","qnoc-sm8350",2,2},
	{"qcom,sm8350-mmss-noc","qnoc-sm8350",13,4},
	{"qcom,sm8350-compute-noc","qnoc-sm8350",4,2},
	{"qcom,sm8350-system-noc","qnoc-sm8350",8,4},
};

static const qcom_icc_expected_route sm8350_expected_routes[]={
	{"xm_ufs_card","ebi"},
	{"xm_sdc2","ebi"},
	{"xm_usb3_0","ebi"},
	{"qnm_pcie","ebi"},
	{"qxm_mdp0","ebi"},
};

#endif
