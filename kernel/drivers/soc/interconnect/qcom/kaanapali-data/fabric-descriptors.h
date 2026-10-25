/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_KAANAPALI_DATA_FABRIC_DESCRIPTORS_H
#define KERNEL_DRIVERS_SOC_INTERCONNECT_QCOM_KAANAPALI_DATA_FABRIC_DESCRIPTORS_H

#include "nodes-and-bcms.h"
#include "downstream-ids.h"

static const struct qcom_icc_desc kaanapali_canoe_aggre_noc={
	.downstream_ids=kaanapali_aggre_noc_downstream_ids,
	.num_downstream_ids=ARRAY_SIZE(kaanapali_aggre_noc_downstream_ids),
	.config=&kaanapali_aggre_noc_regmap_config,
	.nodes=aggre_noc_nodes,
	.num_nodes=ARRAY_SIZE(aggre_noc_nodes),
	.bcms=aggre_noc_bcms,
	.num_bcms=ARRAY_SIZE(aggre_noc_bcms),
	.qos_requires_clocks=true,
};

static const struct qcom_icc_desc kaanapali_canoe_clk_virt={
	.downstream_ids=kaanapali_clk_virt_downstream_ids,
	.num_downstream_ids=ARRAY_SIZE(kaanapali_clk_virt_downstream_ids),
	.nodes=clk_virt_nodes,
	.num_nodes=ARRAY_SIZE(clk_virt_nodes),
	.bcms=clk_virt_bcms,
	.num_bcms=ARRAY_SIZE(clk_virt_bcms),
};

static const struct qcom_icc_desc kaanapali_canoe_cnoc_cfg={
	.downstream_ids=kaanapali_cnoc_cfg_downstream_ids,
	.num_downstream_ids=ARRAY_SIZE(kaanapali_cnoc_cfg_downstream_ids),
	.config=&kaanapali_cnoc_cfg_regmap_config,
	.nodes=cnoc_cfg_nodes,
	.num_nodes=ARRAY_SIZE(cnoc_cfg_nodes),
	.bcms=cnoc_cfg_bcms,
	.num_bcms=ARRAY_SIZE(cnoc_cfg_bcms),
};

static const struct qcom_icc_desc kaanapali_canoe_cnoc_main={
	.downstream_ids=kaanapali_cnoc_main_downstream_ids,
	.num_downstream_ids=ARRAY_SIZE(kaanapali_cnoc_main_downstream_ids),
	.config=&kaanapali_cnoc_main_regmap_config,
	.nodes=cnoc_main_nodes,
	.num_nodes=ARRAY_SIZE(cnoc_main_nodes),
	.bcms=cnoc_main_bcms,
	.num_bcms=ARRAY_SIZE(cnoc_main_bcms),
};

static const struct qcom_icc_desc kaanapali_canoe_gem_noc={
	.downstream_ids=kaanapali_gem_noc_downstream_ids,
	.num_downstream_ids=ARRAY_SIZE(kaanapali_gem_noc_downstream_ids),
	.config=&kaanapali_gem_noc_regmap_config,
	.nodes=gem_noc_nodes,
	.num_nodes=ARRAY_SIZE(gem_noc_nodes),
	.bcms=gem_noc_bcms,
	.num_bcms=ARRAY_SIZE(gem_noc_bcms),
};

static const struct qcom_icc_desc kaanapali_canoe_lpass_ag_noc={
	.downstream_ids=kaanapali_lpass_ag_noc_downstream_ids,
	.num_downstream_ids=ARRAY_SIZE(kaanapali_lpass_ag_noc_downstream_ids),
	.config=&kaanapali_lpass_ag_noc_regmap_config,
	.nodes=lpass_ag_noc_nodes,
	.num_nodes=ARRAY_SIZE(lpass_ag_noc_nodes),
};

static const struct qcom_icc_desc kaanapali_canoe_lpass_lpiaon_noc={
	.downstream_ids=kaanapali_lpass_lpiaon_noc_downstream_ids,
	.num_downstream_ids=ARRAY_SIZE(kaanapali_lpass_lpiaon_noc_downstream_ids),
	.config=&kaanapali_lpass_lpiaon_noc_regmap_config,
	.nodes=lpass_lpiaon_noc_nodes,
	.num_nodes=ARRAY_SIZE(lpass_lpiaon_noc_nodes),
	.bcms=lpass_lpiaon_noc_bcms,
	.num_bcms=ARRAY_SIZE(lpass_lpiaon_noc_bcms),
};

static const struct qcom_icc_desc kaanapali_canoe_lpass_lpicx_noc={
	.downstream_ids=kaanapali_lpass_lpicx_noc_downstream_ids,
	.num_downstream_ids=ARRAY_SIZE(kaanapali_lpass_lpicx_noc_downstream_ids),
	.config=&kaanapali_lpass_lpicx_noc_regmap_config,
	.nodes=lpass_lpicx_noc_nodes,
	.num_nodes=ARRAY_SIZE(lpass_lpicx_noc_nodes),
};

static const struct qcom_icc_desc kaanapali_canoe_mc_virt={
	.downstream_ids=kaanapali_mc_virt_downstream_ids,
	.num_downstream_ids=ARRAY_SIZE(kaanapali_mc_virt_downstream_ids),
	.unsupported_ids=kaanapali_mc_virt_unsupported_ids,
	.num_unsupported_ids=ARRAY_SIZE(kaanapali_mc_virt_unsupported_ids),
	.nodes=mc_virt_nodes,
	.num_nodes=ARRAY_SIZE(mc_virt_nodes),
	.bcms=mc_virt_bcms,
	.num_bcms=ARRAY_SIZE(mc_virt_bcms),
};

static const struct qcom_icc_desc kaanapali_canoe_mmss_noc={
	.downstream_ids=kaanapali_mmss_noc_downstream_ids,
	.num_downstream_ids=ARRAY_SIZE(kaanapali_mmss_noc_downstream_ids),
	.unsupported_ids=kaanapali_mmss_noc_unsupported_ids,
	.num_unsupported_ids=ARRAY_SIZE(kaanapali_mmss_noc_unsupported_ids),
	.config=&kaanapali_mmss_noc_regmap_config,
	.nodes=mmss_noc_nodes,
	.num_nodes=ARRAY_SIZE(mmss_noc_nodes),
	.bcms=mmss_noc_bcms,
	.num_bcms=ARRAY_SIZE(mmss_noc_bcms),
};

static const struct qcom_icc_desc kaanapali_canoe_nsp_noc={
	.downstream_ids=kaanapali_nsp_noc_downstream_ids,
	.num_downstream_ids=ARRAY_SIZE(kaanapali_nsp_noc_downstream_ids),
	.config=&kaanapali_nsp_noc_regmap_config,
	.nodes=nsp_noc_nodes,
	.num_nodes=ARRAY_SIZE(nsp_noc_nodes),
	.bcms=nsp_noc_bcms,
	.num_bcms=ARRAY_SIZE(nsp_noc_bcms),
};

static const struct qcom_icc_desc kaanapali_canoe_pcie_anoc={
	.downstream_ids=kaanapali_pcie_anoc_downstream_ids,
	.num_downstream_ids=ARRAY_SIZE(kaanapali_pcie_anoc_downstream_ids),
	.unsupported_ids=kaanapali_pcie_anoc_unsupported_ids,
	.num_unsupported_ids=ARRAY_SIZE(kaanapali_pcie_anoc_unsupported_ids),
	.config=&kaanapali_pcie_anoc_regmap_config,
	.nodes=pcie_anoc_nodes,
	.num_nodes=ARRAY_SIZE(pcie_anoc_nodes),
	.bcms=pcie_anoc_bcms,
	.num_bcms=ARRAY_SIZE(pcie_anoc_bcms),
	.qos_requires_clocks=true,
};

static const struct qcom_icc_desc kaanapali_canoe_system_noc={
	.downstream_ids=kaanapali_system_noc_downstream_ids,
	.num_downstream_ids=ARRAY_SIZE(kaanapali_system_noc_downstream_ids),
	.config=&kaanapali_system_noc_regmap_config,
	.nodes=system_noc_nodes,
	.num_nodes=ARRAY_SIZE(system_noc_nodes),
	.bcms=system_noc_bcms,
	.num_bcms=ARRAY_SIZE(system_noc_bcms),
};

static of_match qnoc_of_match[]={
	{"qcom,kaanapali-aggre-noc",&kaanapali_aggre_noc},
	{"qcom,kaanapali-clk-virt",&kaanapali_clk_virt},
	{"qcom,kaanapali-cnoc-cfg",&kaanapali_cnoc_cfg},
	{"qcom,kaanapali-cnoc-main",&kaanapali_cnoc_main},
	{"qcom,kaanapali-gem-noc",&kaanapali_gem_noc},
	{"qcom,kaanapali-lpass-ag-noc",&kaanapali_lpass_ag_noc},
	{"qcom,kaanapali-lpass-lpiaon-noc",&kaanapali_lpass_lpiaon_noc},
	{"qcom,kaanapali-lpass-lpicx-noc",&kaanapali_lpass_lpicx_noc},
	{"qcom,kaanapali-mc-virt",&kaanapali_mc_virt},
	{"qcom,kaanapali-mmss-noc",&kaanapali_mmss_noc},
	{"qcom,kaanapali-nsp-noc",&kaanapali_nsp_noc},
	{"qcom,kaanapali-pcie-anoc",&kaanapali_pcie_anoc},
	{"qcom,kaanapali-system-noc",&kaanapali_system_noc},
	{"qcom,canoe-aggre_noc",&kaanapali_canoe_aggre_noc},
	{"qcom,canoe-clk_virt",&kaanapali_canoe_clk_virt},
	{"qcom,canoe-cnoc_cfg",&kaanapali_canoe_cnoc_cfg},
	{"qcom,canoe-cnoc_main",&kaanapali_canoe_cnoc_main},
	{"qcom,canoe-gem_noc",&kaanapali_canoe_gem_noc},
	{"qcom,canoe-lpass_ag_noc",&kaanapali_canoe_lpass_ag_noc},
	{"qcom,canoe-lpass_lpiaon_noc",&kaanapali_canoe_lpass_lpiaon_noc},
	{"qcom,canoe-lpass_lpicx_noc",&kaanapali_canoe_lpass_lpicx_noc},
	{"qcom,canoe-mc_virt",&kaanapali_canoe_mc_virt},
	{"qcom,canoe-mmss_noc",&kaanapali_canoe_mmss_noc},
	{"qcom,canoe-nsp_noc",&kaanapali_canoe_nsp_noc},
	{"qcom,canoe-pcie_anoc",&kaanapali_canoe_pcie_anoc},
	{"qcom,canoe-system_noc",&kaanapali_canoe_system_noc},
	{}
};

#endif
