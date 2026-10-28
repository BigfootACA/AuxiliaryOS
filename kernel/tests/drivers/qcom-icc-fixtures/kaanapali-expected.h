/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_KAANAPALI_EXPECTED_H
#define KERNEL_TESTS_DRIVERS_QCOM_ICC_FIXTURES_KAANAPALI_EXPECTED_H

static const qcom_icc_expected_fabric kaanapali_expected_fabrics[]={
	{"qcom,kaanapali-aggre-noc","qnoc-kaanapali",17,1},
	{"qcom,kaanapali-clk-virt","qnoc-kaanapali",10,5},
	{"qcom,kaanapali-cnoc-cfg","qnoc-kaanapali",36,2},
	{"qcom,kaanapali-cnoc-main","qnoc-kaanapali",13,1},
	{"qcom,kaanapali-gem-noc","qnoc-kaanapali",17,3},
	{"qcom,kaanapali-lpass-ag-noc","qnoc-kaanapali",2,0},
	{"qcom,kaanapali-lpass-lpiaon-noc","qnoc-kaanapali",2,1},
	{"qcom,kaanapali-lpass-lpicx-noc","qnoc-kaanapali",2,0},
	{"qcom,kaanapali-mc-virt","qnoc-kaanapali",2,2},
	{"qcom,kaanapali-mmss-noc","qnoc-kaanapali",15,2},
	{"qcom,kaanapali-nsp-noc","qnoc-kaanapali",2,1},
	{"qcom,kaanapali-pcie-anoc","qnoc-kaanapali",4,1},
	{"qcom,kaanapali-system-noc","qnoc-kaanapali",5,3},
};

static const qcom_icc_expected_route kaanapali_expected_routes[]={
	{"xm_ufs_mem","ebi"},
	{"xm_sdc2","ebi"},
	{"xm_usb3","ebi"},
	{"qnm_pcie","ebi"},
	{"qnm_mdp","ebi"},
};


#endif
