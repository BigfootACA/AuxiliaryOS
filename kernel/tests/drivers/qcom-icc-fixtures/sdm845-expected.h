/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SDM845_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_SDM845_EXPECTED_H

static const qcom_icc_expected_fabric sdm845_expected_fabrics[]={
	{"qcom,sdm845-aggre1-noc","qnoc-sdm845",11,2},
	{"qcom,sdm845-aggre2-noc","qnoc-sdm845",13,3},
	{"qcom,sdm845-config-noc","qnoc-sdm845",47,1},
	{"qcom,sdm845-dc-noc","qnoc-sdm845",3,0},
	{"qcom,sdm845-gladiator-noc","qnoc-sdm845",5,0},
	{"qcom,sdm845-mem-noc","qnoc-sdm845",15,7},
	{"qcom,sdm845-mmss-noc","qnoc-sdm845",17,4},
	{"qcom,sdm845-system-noc","qnoc-sdm845",19,14},
};

static const qcom_icc_expected_route sdm845_expected_routes[]={
	{"xm_ufs_mem","ebi"},
	{"xm_sdc2","ebi"},
	{"xm_usb3_0","ebi"},
	{"xm_pcie_0","ebi"},
	{"qxm_mdp0","ebi"},
};

#endif
