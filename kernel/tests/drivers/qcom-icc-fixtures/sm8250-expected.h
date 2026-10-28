/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SM8250_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SM8250_EXPECTED_H

static const qcom_icc_expected_fabric sm8250_expected_fabrics[]={
	{"qcom,sm8250-aggre1-noc","qnoc-sm8250",13,1},
	{"qcom,sm8250-aggre2-noc","qnoc-sm8250",14,2},
	{"qcom,sm8250-compute-noc","qnoc-sm8250",2,2},
	{"qcom,sm8250-config-noc","qnoc-sm8250",52,1},
	{"qcom,sm8250-dc-noc","qnoc-sm8250",3,0},
	{"qcom,sm8250-gem-noc","qnoc-sm8250",17,4},
	{"qcom,sm8250-mc-virt","qnoc-sm8250",2,2},
	{"qcom,sm8250-mmss-noc","qnoc-sm8250",13,4},
	{"qcom,sm8250-npu-noc","qnoc-sm8250",13,0},
	{"qcom,sm8250-qup-virt","qnoc-sm8250",6,1},
	{"qcom,sm8250-system-noc","qnoc-sm8250",19,11},
};

static const qcom_icc_expected_route sm8250_expected_routes[]={
	{"xm_ufs_card","ebi"},
	{"xm_sdc2","ebi"},
	{"xm_usb3_0","ebi"},
	{"qnm_pcie","ebi"},
	{"qxm_mdp0","ebi"},
};


#endif
