/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include"qcom-dsi-phy.h"

static const qcom_dsi_phy_variant phy_28nm_hpm={
	.name="28nm-hpm",
	.generation=QCOM_DSI_PHY_28NM,
	.min_pll_rate=350000000ULL,
	.max_pll_rate=750000000ULL,
	.supplies={"vddio"},
	.supply_loads={100000},
	.supply_count=1,
	.has_regulator_resource=true,
};

static const qcom_dsi_phy_variant phy_28nm_lp={
	.name="28nm-lp",
	.generation=QCOM_DSI_PHY_28NM,
	.min_pll_rate=350000000ULL,
	.max_pll_rate=750000000ULL,
	.supplies={"vddio"},
	.supply_loads={100000},
	.supply_count=1,
	.quirks=DSI_PHY_QUIRK_28NM_LP,
	.has_regulator_resource=true,
};

static const qcom_dsi_phy_variant phy_28nm_8226={
	.name="28nm-8226",
	.generation=QCOM_DSI_PHY_28NM,
	.min_pll_rate=350000000ULL,
	.max_pll_rate=750000000ULL,
	.supplies={"vddio"},
	.supply_loads={100000},
	.supply_count=1,
	.quirks=DSI_PHY_QUIRK_28NM_8226,
	.has_regulator_resource=true,
};

static const qcom_dsi_phy_variant phy_20nm={
	.name="20nm",
	.generation=QCOM_DSI_PHY_20NM,
	.min_pll_rate=300000000ULL,
	.max_pll_rate=1500000000ULL,
	.supplies={"vddio","vcca"},
	.supply_loads={100000,10000},
	.supply_count=2,
	.has_regulator_resource=true,
};

static const qcom_dsi_phy_variant phy_28nm_8960={
	.name="28nm-8960",
	.generation=QCOM_DSI_PHY_28NM_8960,
	.min_pll_rate=600000000ULL,
	.max_pll_rate=1200000000ULL,
	.supplies={"vddio"},
	.supply_loads={100000},
	.supply_count=1,
	.has_regulator_resource=true,
};

static const qcom_dsi_phy_variant phy_14nm={
	.name="14nm",
	.generation=QCOM_DSI_PHY_14NM,
	.min_pll_rate=1300000000ULL,
	.max_pll_rate=2600000000ULL,
	.supplies={"vcca"},
	.supply_loads={17000},
	.supply_count=1,
	.has_lane_resource=true,
};

static const qcom_dsi_phy_variant phy_14nm_660={
	.name="14nm-660",
	.generation=QCOM_DSI_PHY_14NM,
	.min_pll_rate=1300000000ULL,
	.max_pll_rate=2600000000ULL,
	.supplies={"vcca"},
	.supply_loads={73400},
	.supply_count=1,
	.has_lane_resource=true,
};

static const qcom_dsi_phy_variant phy_14nm_2290={
	.name="14nm-2290",
	.generation=QCOM_DSI_PHY_14NM,
	.min_pll_rate=1300000000ULL,
	.max_pll_rate=2600000000ULL,
	.has_lane_resource=true,
};

static const qcom_dsi_phy_variant phy_14nm_6150={
	.name="14nm-6150",
	.generation=QCOM_DSI_PHY_14NM,
	.min_pll_rate=1300000000ULL,
	.max_pll_rate=2600000000ULL,
	.supplies={"vdda"},
	.supply_loads={36000},
	.supply_count=1,
	.has_lane_resource=true,
};

static const qcom_dsi_phy_variant phy_10nm={
	.name="10nm",
	.generation=QCOM_DSI_PHY_10NM,
	.min_pll_rate=1000000000ULL,
	.max_pll_rate=3500000000ULL,
	.supplies={"vdds"},
	.supply_loads={36000},
	.supply_count=1,
	.has_lane_resource=true,
};

static const qcom_dsi_phy_variant phy_10nm_downstream={
	.name="10nm downstream",
	.generation=QCOM_DSI_PHY_10NM,
	.min_pll_rate=1000000000ULL,
	.max_pll_rate=3500000000ULL,
	.supplies={"gdsc","vdda-0p9"},
	.supply_loads={0,36000},
	.supply_count=2,
	.lane_offset=0x200,
	.pll_inside_phy=true,
	.iface_clk_optional=true,
	.downstream_pll_provider=true,
};

static const qcom_dsi_phy_variant phy_10nm_8998={
	.name="10nm-8998",
	.generation=QCOM_DSI_PHY_10NM,
	.min_pll_rate=1000000000ULL,
	.max_pll_rate=3500000000ULL,
	.supplies={"vdds"},
	.supply_loads={36000},
	.supply_count=1,
	.quirks=DSI_PHY_QUIRK_10NM_OLD,
	.has_lane_resource=true,
};

static const qcom_dsi_phy_variant phy_7nm_v40={
	.name="7nm-v4.0",
	.generation=QCOM_DSI_PHY_7NM,
	.min_pll_rate=1000000000ULL,
	.max_pll_rate=3500000000ULL,
	.supplies={"vdds"},
	.supply_loads={36000},
	.supply_count=1,
	.quirks=DSI_PHY_QUIRK_V4_0,
	.has_lane_resource=true,
	.supports_cphy=true,
};

static const qcom_dsi_phy_variant phy_7nm_v41={
	.name="7nm-v4.1",
	.generation=QCOM_DSI_PHY_7NM,
	.min_pll_rate=600000000ULL,
	.max_pll_rate=5000000000ULL,
	.supplies={"vdds"},
	.supply_loads={36000},
	.supply_count=1,
	.quirks=DSI_PHY_QUIRK_V4_1,
	.has_lane_resource=true,
	.supports_cphy=true,
};

static const qcom_dsi_phy_variant phy_7nm_7280={
	.name="7nm-7280",
	.generation=QCOM_DSI_PHY_7NM,
	.min_pll_rate=600000000ULL,
	.max_pll_rate=5000000000ULL,
	.supplies={"vdds"},
	.supply_loads={37550},
	.supply_count=1,
	.quirks=DSI_PHY_QUIRK_V4_1,
	.has_lane_resource=true,
	.supports_cphy=true,
};

static const qcom_dsi_phy_variant phy_7nm_6375={
	.name="7nm-6375",
	.generation=QCOM_DSI_PHY_7NM,
	.min_pll_rate=600000000ULL,
	.max_pll_rate=5000000000ULL,
	.quirks=DSI_PHY_QUIRK_V4_1,
	.has_lane_resource=true,
	.supports_cphy=true,
};

static const qcom_dsi_phy_variant phy_5nm_v42={
	.name="5nm-v4.2",
	.generation=QCOM_DSI_PHY_7NM,
	.min_pll_rate=600000000ULL,
	.max_pll_rate=5000000000ULL,
	.supplies={"vdds"},
	.supply_loads={37550},
	.supply_count=1,
	.quirks=DSI_PHY_QUIRK_V4_2,
	.has_lane_resource=true,
	.supports_cphy=true,
};

static const qcom_dsi_phy_variant phy_5nm_8775p={
	.name="5nm-8775p",
	.generation=QCOM_DSI_PHY_7NM,
	.min_pll_rate=600000000ULL,
	.max_pll_rate=5000000000ULL,
	.supplies={"vdds"},
	.supply_loads={48000},
	.supply_count=1,
	.quirks=DSI_PHY_QUIRK_V4_2,
	.has_lane_resource=true,
	.supports_cphy=true,
};

static const qcom_dsi_phy_variant phy_5nm_v43={
	.name="5nm-v4.3",
	.generation=QCOM_DSI_PHY_7NM,
	.min_pll_rate=600000000ULL,
	.max_pll_rate=5000000000ULL,
	.supplies={"vdds"},
	.supply_loads={97800},
	.supply_count=1,
	.quirks=DSI_PHY_QUIRK_V4_3,
	.has_lane_resource=true,
	.supports_cphy=true,
};

static const qcom_dsi_phy_variant phy_5nm_sar2130p={
	.name="5nm-sar2130p",
	.generation=QCOM_DSI_PHY_7NM,
	.min_pll_rate=600000000ULL,
	.max_pll_rate=5000000000ULL,
	.supplies={"vdds"},
	.supply_loads={97800},
	.supply_count=1,
	.quirks=DSI_PHY_QUIRK_V5_2,
	.has_lane_resource=true,
	.supports_cphy=true,
};

static const qcom_dsi_phy_variant phy_4nm_8550={
	.name="4nm-8550",
	.generation=QCOM_DSI_PHY_7NM,
	.min_pll_rate=600000000ULL,
	.max_pll_rate=5000000000ULL,
	.supplies={"vdds"},
	.supply_loads={98400},
	.supply_count=1,
	.quirks=DSI_PHY_QUIRK_V5_2,
	.has_lane_resource=true,
	.supports_cphy=true,
};

static const qcom_dsi_phy_variant phy_4nm_8650={
	.name="4nm-8650",
	.generation=QCOM_DSI_PHY_7NM,
	.min_pll_rate=600000000ULL,
	.max_pll_rate=5000000000ULL,
	.supplies={"vdds"},
	.supply_loads={98000},
	.supply_count=1,
	.quirks=DSI_PHY_QUIRK_V5_2,
	.has_lane_resource=true,
	.supports_cphy=true,
};

static const qcom_dsi_phy_variant phy_3nm_v72={
	.name="3nm-v7.2",
	.generation=QCOM_DSI_PHY_7NM,
	.min_pll_rate=600000000ULL,
	.max_pll_rate=5000000000ULL,
	.supplies={"vdds"},
	.supply_loads={98000},
	.supply_count=1,
	.quirks=DSI_PHY_QUIRK_V7_2,
	.has_lane_resource=true,
	.supports_cphy=true,
};

static const qcom_dsi_phy_variant phy_3nm_v72_kaanapali={
	.name="3nm-v7.2 Kaanapali",
	.id_shift=14,
	.generation=QCOM_DSI_PHY_7NM,
	.min_pll_rate=600000000ULL,
	.max_pll_rate=5000000000ULL,
	.supplies={"vdds"},
	.supply_loads={98000},
	.supply_count=1,
	.quirks=DSI_PHY_QUIRK_V7_2,
	.has_lane_resource=true,
	.supports_cphy=true,
};

static unsigned dsi_phy_v52_clock_id_base(fdt tree,unsigned id){
	/* Kera numbers the two PLL outputs from zero at each PHY phandle. */
	if(tree&&fdt_node_check_compatible(tree,0,"qcom,kera")==0)return 0;
	return id*DSI_PHY_CLOCK_COUNT;
}

/* Downstream maps the lanes inside "dsi_phy" and names the PLL window "pll_base". */
static const qcom_dsi_phy_variant phy_4nm_v52_downstream={
	.name="4nm-v5.2 downstream",
	.generation=QCOM_DSI_PHY_7NM,
	.min_pll_rate=600000000ULL,
	.max_pll_rate=5000000000ULL,
	.supplies={"vdda-0p9"},
	.supply_loads={98400},
	.supply_count=1,
	.lane_offset=0x200,
	.quirks=DSI_PHY_QUIRK_V5_2,
	.supports_cphy=true,
	.iface_clk_optional=true,
	.clock_id_base=dsi_phy_v52_clock_id_base,
};

static const qcom_dsi_phy_variant phy_3nm_v72_downstream={
	.name="3nm-v7.2 downstream",
	.generation=QCOM_DSI_PHY_7NM,
	.min_pll_rate=600000000ULL,
	.max_pll_rate=5000000000ULL,
	.supplies={"vdda-0p9"},
	.supply_loads={98000},
	.supply_count=1,
	.lane_offset=0x200,
	.quirks=DSI_PHY_QUIRK_V7_2,
	.supports_cphy=true,
	.iface_clk_optional=true,
};

/* Keep this table in lock-step with Linux msm/dsi/phy/dsi_phy.c. */
const of_match qcom_dsi_phy_of_match[]={
	{"qcom,dsi-phy-v5.2",&phy_4nm_v52_downstream},
	{"qcom,dsi-phy-v7.2",&phy_3nm_v72_downstream},
	{"qcom,dsi-phy-v3.0",&phy_10nm_downstream},
	{"qcom,dsi-phy-28nm-hpm",&phy_28nm_hpm},
	{"qcom,dsi-phy-28nm-hpm-fam-b",&phy_28nm_hpm},
	{"qcom,dsi-phy-28nm-lp",&phy_28nm_lp},
	{"qcom,dsi-phy-28nm-8226",&phy_28nm_8226},
	{"qcom,dsi-phy-28nm-8937",&phy_28nm_lp},
	{"qcom,dsi-phy-20nm",&phy_20nm},
	{"qcom,dsi-phy-28nm-8960",&phy_28nm_8960},
	{"qcom,dsi-phy-14nm",&phy_14nm},
	{"qcom,dsi-phy-14nm-2290",&phy_14nm_2290},
	{"qcom,dsi-phy-14nm-660",&phy_14nm_660},
	{"qcom,dsi-phy-14nm-8953",&phy_14nm},
	{"qcom,sm6125-dsi-phy-14nm",&phy_14nm_2290},
	{"qcom,sm6150-dsi-phy-14nm",&phy_14nm_6150},
	{"qcom,dsi-phy-10nm",&phy_10nm},
	{"qcom,dsi-phy-10nm-8998",&phy_10nm_8998},
	{"qcom,dsi-phy-7nm",&phy_7nm_v41},
	{"qcom,dsi-phy-7nm-8150",&phy_7nm_v40},
	{"qcom,sa8775p-dsi-phy-5nm",&phy_5nm_8775p},
	{"qcom,sar2130p-dsi-phy-5nm",&phy_5nm_sar2130p},
	{"qcom,sc7280-dsi-phy-7nm",&phy_7nm_7280},
	{"qcom,sm6375-dsi-phy-7nm",&phy_7nm_6375},
	{"qcom,sm8350-dsi-phy-5nm",&phy_5nm_v42},
	{"qcom,sm8450-dsi-phy-5nm",&phy_5nm_v43},
	{"qcom,sm8550-dsi-phy-4nm",&phy_4nm_8550},
	{"qcom,sm8650-dsi-phy-4nm",&phy_4nm_8650},
	{"qcom,sm8750-dsi-phy-3nm",&phy_3nm_v72},
	{"qcom,kaanapali-dsi-phy-3nm",&phy_3nm_v72_kaanapali},
	/* The SC8280XP DTS uses this string before the mainline fallback. */
	{"qcom,sc8280xp-dsi-phy-5nm",&phy_5nm_v42},
	{NULL,NULL},
};
