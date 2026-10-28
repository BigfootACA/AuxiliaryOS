/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_GLYMUR_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_GLYMUR_EXPECTED_H

static const qcom_icc_expected_fabric glymur_expected_fabrics[]={
	{"qcom,glymur-aggre1-noc","qnoc-glymur",5,1},
	{"qcom,glymur-aggre2-noc","qnoc-glymur",4,0},
	{"qcom,glymur-aggre3-noc","qnoc-glymur",10,0},
	{"qcom,glymur-aggre4-noc","qnoc-glymur",5,1},
	{"qcom,glymur-clk-virt","qnoc-glymur",6,3},
	{"qcom,glymur-cnoc-cfg","qnoc-glymur",52,2},
	{"qcom,glymur-cnoc-main","qnoc-glymur",9,1},
	{"qcom,glymur-hscnoc","qnoc-glymur",19,2},
	{"qcom,glymur-lpass-ag-noc","qnoc-glymur",2,0},
	{"qcom,glymur-lpass-lpiaon-noc","qnoc-glymur",2,1},
	{"qcom,glymur-lpass-lpicx-noc","qnoc-glymur",2,0},
	{"qcom,glymur-mc-virt","qnoc-glymur",2,2},
	{"qcom,glymur-mmss-noc","qnoc-glymur",14,2},
	{"qcom,glymur-nsinoc","qnoc-glymur",3,0},
	{"qcom,glymur-nsp-noc","qnoc-glymur",2,1},
	{"qcom,glymur-oobm-ss-noc","qnoc-glymur",2,0},
	{"qcom,glymur-pcie-east-anoc","qnoc-glymur",6,1},
	{"qcom,glymur-pcie-east-slv-noc","qnoc-glymur",7,1},
	{"qcom,glymur-pcie-west-anoc","qnoc-glymur",8,1},
	{"qcom,glymur-pcie-west-slv-noc","qnoc-glymur",9,1},
	{"qcom,glymur-system-noc","qnoc-glymur",6,5},
};

static const qcom_icc_expected_route glymur_expected_routes[]={
	{"xm_ufs_mem","ebi"},
	{"xm_sdc2","ebi"},
	{"xm_usb2_0","ebi"},
	{"alm_pcie_qtc","ebi"},
	{"qnm_mdp","ebi"},
};

#endif
