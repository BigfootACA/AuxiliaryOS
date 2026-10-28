/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SM8150_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SM8150_EXPECTED_H

static const qcom_icc_expected_fabric sm8150_expected_fabrics[]={
	{"qcom,sm8150-aggre1-noc","qnoc-sm8150",8,2},
	{"qcom,sm8150-aggre2-noc","qnoc-sm8150",18,4},
	{"qcom,sm8150-camnoc-virt","qnoc-sm8150",4,1},
	{"qcom,sm8150-compute-noc","qnoc-sm8150",2,2},
	{"qcom,sm8150-config-noc","qnoc-sm8150",54,1},
	{"qcom,sm8150-dc-noc","qnoc-sm8150",3,0},
	{"qcom,sm8150-gem-noc","qnoc-sm8150",17,5},
	{"qcom,sm8150-mc-virt","qnoc-sm8150",2,2},
	{"qcom,sm8150-mmss-noc","qnoc-sm8150",13,4},
	{"qcom,sm8150-system-noc","qnoc-sm8150",17,11},
};

static const qcom_icc_expected_route sm8150_expected_routes[]={
	{"xm_ufs_mem","ebi"},
	{"xm_sdc2","ebi"},
	{"xm_usb3_0","ebi"},
	{"qnm_pcie","ebi"},
	{"qxm_mdp0","ebi"},
};

#endif
