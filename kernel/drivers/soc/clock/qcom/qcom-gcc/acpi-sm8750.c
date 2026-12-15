/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* SM8750 clock branches the published devices ask for. */

#include"qcom-gcc-types.h"
#include<kernel/firmware/acpi-dt.h>
#include<kernel/soc/qcom/acpi.h>
#include"acpi.h"
#if defined(ACPI_DT_HOST)&&defined(DSDT_CAMERA_POWER)
#include"qcom-gcc-sdm845-controllers.h"
#include"qcom-gcc-sm8750.h"
#endif

/*
 * Global clock controller. The index is the binding's (qcom,sm8750-gcc.h);
 * offset and bit are the register that ungates the branch. Voteable branches
 * share a register and differ only in the bit. Only branches some device
 * asks for are listed: the generator names anything it cannot place.
 */
#define GCC_AGGRE_NOC_PCIE_AXI_CLK 0
#define GCC_AGGRE_UFS_PHY_AXI_CLK 1
#define GCC_AGGRE_USB3_PRIM_AXI_CLK 3
#define GCC_CFG_NOC_USB3_PRIM_AXI_CLK 11
#define GCC_CNOC_PCIE_SF_AXI_CLK 12
#define GCC_DDRSS_PCIE_SF_QTB_CLK 14
#define GCC_DISP_HF_AXI_CLK 16
#define GCC_PCIE_0_AUX_CLK 37
#define GCC_PCIE_0_CFG_AHB_CLK 39
#define GCC_PCIE_0_MSTR_AXI_CLK 40
#define GCC_PCIE_0_SLV_AXI_CLK 45
#define GCC_PCIE_0_SLV_Q2A_AXI_CLK 46
#define GCC_QUPV3_I2C_CORE_CLK 62
#define GCC_QUPV3_I2C_S0_CLK 63
#define GCC_QUPV3_I2C_S3_CLK 69
#define GCC_QUPV3_I2C_S4_CLK 71
#define GCC_QUPV3_WRAP1_S2_CLK 92
#define GCC_QUPV3_WRAP1_S3_CLK 94
#define GCC_QUPV3_WRAP1_S4_CLK 96
#define GCC_QUPV3_WRAP1_S5_CLK 98
#define GCC_QUPV3_WRAP1_S6_CLK 100
#define GCC_QUPV3_WRAP1_S7_CLK 102
#define GCC_QUPV3_WRAP2_S0_CLK 109
#define GCC_QUPV3_WRAP2_S1_CLK 111
#define GCC_QUPV3_WRAP2_S2_CLK 113
#define GCC_QUPV3_WRAP2_S3_CLK 115
#define GCC_QUPV3_WRAP2_S5_CLK 119
#define GCC_QUPV3_WRAP2_S6_CLK 121
#define GCC_QUPV3_WRAP2_S7_CLK 123
#define GCC_QUPV3_WRAP_1_M_AHB_CLK 125
#define GCC_QUPV3_WRAP_1_S_AHB_CLK 126
#define GCC_SDCC2_AHB_CLK 131
#define GCC_SDCC2_APPS_CLK 132
#define GCC_UFS_PHY_AHB_CLK 137
#define GCC_UFS_PHY_AXI_CLK 138
#define GCC_UFS_PHY_ICE_CORE_CLK 141
#define GCC_UFS_PHY_PHY_AUX_CLK 143
#define GCC_UFS_PHY_RX_SYMBOL_0_CLK 147
#define GCC_UFS_PHY_RX_SYMBOL_1_CLK 149
#define GCC_UFS_PHY_TX_SYMBOL_0_CLK 151
#define GCC_UFS_PHY_UNIPRO_CORE_CLK 153
#define GCC_USB30_PRIM_MASTER_CLK 156
#define GCC_USB30_PRIM_MOCK_UTMI_CLK 158
#define GCC_USB30_PRIM_SLEEP_CLK 161

static const acpi_clock_branch gcc_sm8750_branches[]={
	{GCC_AGGRE_NOC_PCIE_AXI_CLK,0x52000,1U<<12},
	{GCC_CNOC_PCIE_SF_AXI_CLK,0x52008,1U<<6},
	{GCC_DDRSS_PCIE_SF_QTB_CLK,0x52000,1U<<19},
	{GCC_DISP_HF_AXI_CLK,0x27008,1U<<0},
	{GCC_PCIE_0_AUX_CLK,0x52008,1U<<3},
	{GCC_PCIE_0_CFG_AHB_CLK,0x52008,1U<<2},
	{GCC_PCIE_0_MSTR_AXI_CLK,0x52008,1U<<1},
	{GCC_PCIE_0_SLV_AXI_CLK,0x52008,1U<<0},
	{GCC_PCIE_0_SLV_Q2A_AXI_CLK,0x52008,1U<<5},
	{GCC_AGGRE_UFS_PHY_AXI_CLK,0x770f0,1U<<0},
	{GCC_AGGRE_USB3_PRIM_AXI_CLK,0x39090,1U<<0},
	{GCC_CFG_NOC_USB3_PRIM_AXI_CLK,0x3908c,1U<<0},
	{GCC_QUPV3_I2C_CORE_CLK,0x52008,1U<<8},
	{GCC_QUPV3_I2C_S0_CLK,0x52008,1U<<10},
	{GCC_QUPV3_I2C_S3_CLK,0x52008,1U<<13},
	{GCC_QUPV3_I2C_S4_CLK,0x52008,1U<<14},
	{GCC_QUPV3_WRAP1_S2_CLK,0x52008,1U<<24},
	{GCC_QUPV3_WRAP1_S3_CLK,0x52008,1U<<25},
	{GCC_QUPV3_WRAP1_S4_CLK,0x52008,1U<<26},
	{GCC_QUPV3_WRAP1_S5_CLK,0x52008,1U<<27},
	{GCC_QUPV3_WRAP1_S6_CLK,0x52008,1U<<28},
	{GCC_QUPV3_WRAP1_S7_CLK,0x52010,1U<<16},
	{GCC_QUPV3_WRAP2_S0_CLK,0x52010,1U<<4},
	{GCC_QUPV3_WRAP2_S1_CLK,0x52010,1U<<5},
	{GCC_QUPV3_WRAP2_S2_CLK,0x52010,1U<<6},
	{GCC_QUPV3_WRAP2_S3_CLK,0x52010,1U<<7},
	{GCC_QUPV3_WRAP2_S5_CLK,0x52010,1U<<9},
	{GCC_QUPV3_WRAP2_S6_CLK,0x52010,1U<<10},
	{GCC_QUPV3_WRAP2_S7_CLK,0x52010,1U<<17},
	{GCC_QUPV3_WRAP_1_M_AHB_CLK,0x52008,1U<<20},
	{GCC_QUPV3_WRAP_1_S_AHB_CLK,0x52008,1U<<21},
	{GCC_SDCC2_AHB_CLK,0x14014,1U<<0},
	{GCC_SDCC2_APPS_CLK,0x14004,1U<<0},
	{GCC_UFS_PHY_AHB_CLK,0x77028,1U<<0},
	{GCC_UFS_PHY_AXI_CLK,0x77018,1U<<0},
	{GCC_UFS_PHY_ICE_CORE_CLK,0x7707c,1U<<0},
	{GCC_UFS_PHY_PHY_AUX_CLK,0x770bc,1U<<0},
	{GCC_UFS_PHY_RX_SYMBOL_0_CLK,0x77030,1U<<0},
	{GCC_UFS_PHY_RX_SYMBOL_1_CLK,0x770d8,1U<<0},
	{GCC_UFS_PHY_TX_SYMBOL_0_CLK,0x7702c,1U<<0},
	{GCC_UFS_PHY_UNIPRO_CORE_CLK,0x7706c,1U<<0},
	{GCC_USB30_PRIM_MASTER_CLK,0x39018,1U<<0},
	{GCC_USB30_PRIM_MOCK_UTMI_CLK,0x3902c,1U<<0},
	{GCC_USB30_PRIM_SLEEP_CLK,0x39028,1U<<0},
};

/*
 * Display clock controller: what the display subsystem and its controllers
 * name. Pixel and link clocks come from root generators this does not set
 * up, so they carry a rate only if firmware lit a display before handover.
 */
#define DISP_CC_MDSS_AHB_CLK 6
#define DISP_CC_MDSS_BYTE0_CLK 8
#define DISP_CC_MDSS_BYTE0_INTF_CLK 11
#define DISP_CC_MDSS_DPTX0_AUX_CLK 16
#define DISP_CC_MDSS_DPTX0_LINK_CLK 19
#define DISP_CC_MDSS_DPTX0_LINK_INTF_CLK 22
#define DISP_CC_MDSS_DPTX0_PIXEL0_CLK 23
#define DISP_CC_MDSS_ESC0_CLK 60
#define DISP_CC_MDSS_MDP_CLK 65
#define DISP_CC_MDSS_MDP_LUT_CLK 68
#define DISP_CC_MDSS_VSYNC_CLK 79

static const acpi_clock_branch dispcc_sm8750_branches[]={
	{DISP_CC_MDSS_AHB_CLK,0x80b0,1U<<0},
	{DISP_CC_MDSS_BYTE0_CLK,0x8034,1U<<0},
	{DISP_CC_MDSS_BYTE0_INTF_CLK,0x8038,1U<<0},
	{DISP_CC_MDSS_DPTX0_AUX_CLK,0x8064,1U<<0},
	{DISP_CC_MDSS_DPTX0_LINK_CLK,0x804c,1U<<0},
	{DISP_CC_MDSS_DPTX0_LINK_INTF_CLK,0x8054,1U<<0},
	{DISP_CC_MDSS_DPTX0_PIXEL0_CLK,0x805c,1U<<0},
	{DISP_CC_MDSS_ESC0_CLK,0x8044,1U<<0},
	{DISP_CC_MDSS_MDP_CLK,0x8010,1U<<0},
	{DISP_CC_MDSS_MDP_LUT_CLK,0x8020,1U<<0},
	{DISP_CC_MDSS_VSYNC_CLK,0x8030,1U<<0},
};

/*
 * Video clock controller, kept apart so it can be left out on its own: on a
 * part firmware has not brought up, ungating does nothing and the register
 * may not answer at all.
 */
#define VIDEO_CC_MVS0_CLK 2
#define VIDEO_CC_MVS0_FREERUN_CLK 5
#define VIDEO_CC_MVS0_SHIFT_CLK 6
#define VIDEO_CC_MVS0C_CLK 7
#define VIDEO_CC_MVS0C_FREERUN_CLK 9
#define VIDEO_CC_MVS0C_SHIFT_CLK 10

static const acpi_clock_branch videocc_sm8750_branches[]={
	{VIDEO_CC_MVS0_CLK,0x807c,1U<<0},
	{VIDEO_CC_MVS0_FREERUN_CLK,0x808c,1U<<0},
	{VIDEO_CC_MVS0_SHIFT_CLK,0x80d8,1U<<0},
	{VIDEO_CC_MVS0C_CLK,0x804c,1U<<0},
	{VIDEO_CC_MVS0C_FREERUN_CLK,0x805c,1U<<0},
	{VIDEO_CC_MVS0C_SHIFT_CLK,0x80dc,1U<<0},
};

/* GPU clock controller: the HLOS vote that keeps the GPU SMMU clocked. */
#define GPU_CC_HLOS1_VOTE_GPU_SMMU_CLK 17

static const acpi_clock_branch gpucc_sm8750_branches[]={
	{GPU_CC_HLOS1_VOTE_GPU_SMMU_CLK,0x7000,1U<<0},
};

static const acpi_clock_controller gcc_sm8750={
	.compatible="qcom,sm8750-gcc",
	.branches=gcc_sm8750_branches,
	.count=ARRAY_SIZE(gcc_sm8750_branches),
};

static const acpi_clock_controller dispcc_sm8750={
	.compatible="qcom,sm8750-dispcc",
	.branches=dispcc_sm8750_branches,
	.count=ARRAY_SIZE(dispcc_sm8750_branches),
};

static const acpi_clock_controller videocc_sm8750={
	.compatible="qcom,sm8750-videocc",
	.branches=videocc_sm8750_branches,
	.count=ARRAY_SIZE(videocc_sm8750_branches),
};

static const acpi_clock_controller gpucc_sm8750={
	.compatible="qcom,sm8750-gpucc",
	.branches=gpucc_sm8750_branches,
	.count=ARRAY_SIZE(gpucc_sm8750_branches),
};

const acpi_clock_controller*const acpi_clock_controllers[]={
	&gcc_sm8750,
	&dispcc_sm8750,
	&videocc_sm8750,
	&gpucc_sm8750,
};

const size_t acpi_clock_controller_count=ARRAY_SIZE(acpi_clock_controllers);

#ifdef DSDT_CAMERA_POWER
#define SM8750_CAMERA_AHB 0x26004
#define SM8750_CAMERA_HF_AXI 0x26014
#define SM8750_CAMERA_XO 0x26034
#define SM8750_MCLK_AHB 0xa0004

static const qcom_gcc_profile*camera_provider_profile(bool gcc){
#ifdef ACPI_DT_HOST
	return gcc?&sm8750_profile:&sm8750_cam_profile;
#else
	const qcom_gcc_profile_group*g=gcc?&qcom_gcc_sm8750_profiles:&qcom_gcc_sdm845_profiles;
	const char*name=gcc?"qcom,sm8750-gcc":"qcom,sm8750-camcc";
	for(size_t i=0;i<g->count;i++)
		if(!strcmp(g->profiles[i]->compatible,name))return g->profiles[i];
	return NULL;
#endif
}

static bool camera_keep_enabled(const dsdt_camera_resource*r){
	if(r->type!=CAMERA_CLOCK&&r->type!=CAMERA_GCC&&r->type!=CAMERA_MCLK_AHB)return false;
	bool gcc=r->type!=CAMERA_CLOCK;
	const qcom_gcc_profile*p=camera_provider_profile(gcc);
	if(!p)return true;
	/* Some GCC branches exist only in the mandatory initialization list. */
	for(unsigned i=0;i<p->num_inits;i++){
		const qcom_gcc_reg_init*init=p->inits+i;
		if(gcc&&!init->bank&&init->reg==r->value&&(init->mask&init->value&1))return true;
	}
	for(unsigned i=0;i<p->num_clocks;i++){
		const qcom_gcc_clock_desc*c=p->clocks+i;
		if(c->name&&!strcmp(c->name,r->name))return !!(c->flags&QCOM_CLK_NO_DISABLE);
	}
	return true;
}

/* The top domain needs its reference clocks before the bus clocks. */
static const dsdt_camera_resource sm8750_camera_resources[]={
	{CAMERA_RAIL,"/arc/client/rail_mmcx",64},
	{CAMERA_RAIL,"/arc/client/rail_mxc",64},
	{CAMERA_GCC,"gcc_camera_xo_clk",SM8750_CAMERA_XO},
	{CAMERA_GCC,"gcc_camera_ahb_clk",SM8750_CAMERA_AHB},
	{CAMERA_CLOCK,"cam_cc_drv_xo_clk",0},
	{CAMERA_CLOCK,"cam_cc_drv_ahb_clk",0},
	{CAMERA_CLOCK,"cam_cc_gdsc_clk",0},
	{CAMERA_DOMAIN,"cam_cc_titan_top_gdsc",0},
	{CAMERA_GCC,"gcc_camera_hf_axi_clk",SM8750_CAMERA_HF_AXI},
	{CAMERA_CLOCK,"cam_cc_cam_top_ahb_clk",0},
	{CAMERA_CLOCK,"cam_cc_cam_top_fast_ahb_clk",0},
	{CAMERA_CLOCK,"cam_cc_core_ahb_clk",0},
	{CAMERA_MCLK_AHB,"gcc_cam_bist_mclk_ahb_clk",SM8750_MCLK_AHB},
};

const dsdt_camera_soc dsdt_sm8750_camera={
	.compatible="qcom,sm8750",
	.gcc="qcom,sm8750-gcc",
	.ahb=SM8750_CAMERA_AHB,
	.hf_axi=SM8750_CAMERA_HF_AXI,
	.xo=SM8750_CAMERA_XO,
	.mclk_ahb=SM8750_MCLK_AHB,
	.titan=0x1134c,
	.top_ahb=0x113ac,
	.phy_rate=400000000,
	.pll_min_uv=1200000,
	.pll_max_uv=1256000,
	.analog_min_uv=880000,
	.analog_max_uv=920000,
	.resources=sm8750_camera_resources,
	.count=ARRAY_SIZE(sm8750_camera_resources),
	.keep_enabled=camera_keep_enabled,
};

static const qcom_gcc_profile*camera_profile(const void*fdt,int provider){
	if(!acpi_dt_is_enabled(fdt,provider))return NULL;
	if(!acpi_dt_is_compatible(fdt,provider,"qcom,sm8750-camcc")&&
	   !acpi_dt_is_compatible(fdt,provider,"qcom,sm8750-cambistmclkcc"))return NULL;
#ifdef ACPI_DT_HOST
	/* The offline generator does not link the live clock driver. */
	if(acpi_dt_is_compatible(fdt,provider,sm8750_cam_profile.compatible))return &sm8750_cam_profile;
	return &sm8750_cambistmclk_profile;
#else
	const qcom_gcc_profile_group*group=&qcom_gcc_sdm845_profiles;
	for(size_t i=0;i<group->count;i++){
		const qcom_gcc_profile*p=group->profiles[i];
		if(acpi_dt_is_compatible(fdt,provider,p->compatible))return p;
	}
	return NULL;
#endif
}

const char*dsdt_qcom_camera_clock(const void*fdt,int provider,uint32_t id,uint32_t*rate,uint32_t*cbcr){
	if(provider<0||!rate||!cbcr)return NULL;
	const qcom_gcc_profile*p=camera_profile(fdt,provider);
	if(!p||id>=p->num_clocks)return NULL;
	const qcom_gcc_clock_desc*branch=p->clocks+id;
	if(!branch->name||branch->type!=QCOM_CLK_BRANCH||branch->parent_count!=1||
	   branch->parent_start>=p->num_parents)return NULL;
	int parent=p->parents[branch->parent_start].internal;
	if(parent<0||(unsigned)parent>=p->num_clocks)return NULL;
	const qcom_gcc_clock_desc*root=p->clocks+parent;
	if(root->type!=QCOM_CLK_RCG2||root->rate_start+root->rate_count>p->num_rates)return NULL;
	if(!*rate&&root->rate_count==1)*rate=p->rates[root->rate_start].rate;
	if(branch->bank||branch->reg!=branch->halt_reg||branch->mask!=1)return NULL;
	for(size_t i=0;i<root->rate_count;i++){
		if(p->rates[root->rate_start+i].rate!=*rate)continue;
		*cbcr=branch->reg;
		return branch->name;
	}
	return NULL;
}

/* Resolve the source named by each downstream client's LowSVS row. The
 * CPAS fabric, decoder and pixel processor have independent rate tables. */
static uint32_t camera_lowsvs(const void*fdt,int node){
	int n=fdt_stringlist_count(fdt,node,"clock-names");
	int rows=fdt_stringlist_count(fdt,node,"clock-cntl-level");
	int row=fdt_stringlist_search(fdt,node,"clock-cntl-level","lowsvs");
	const char*src=fdt_stringlist_get(fdt,node,"src-clock-name",0,NULL);
	int col=src?fdt_stringlist_search(fdt,node,"clock-names",src):-1;
	int length;
	const uint32_t*rates=fdt_getprop(fdt,node,"clock-rates",&length);
	if(!rates||row<0||row>=rows||col<0||col>=n||n>128||rows>32||
	   length!=(int)(rows*n*sizeof(uint32_t)))return 0;
	return fdt32_to_cpu(rates[row*n+col]);
}

static bool camera_gate_lookup(const void*fdt,int provider,const qcom_gcc_profile*profile,
                               const char*name,uint32_t rate,dsdt_camera_gate*gate){
	uint64_t base,size;
	if(!profile||provider<0||!acpi_dt_is_enabled(fdt,provider)||
	   !acpi_dt_is_compatible(fdt,provider,profile->compatible)||
	   acpi_dt_get_reg(fdt,provider,0,&base,&size)||size<4)return false;
	for(unsigned i=0;i<profile->num_clocks;i++){
		const qcom_gcc_clock_desc*c=profile->clocks+i;
		if(!c->name||strcmp(c->name,name))continue;
		if(c->type!=QCOM_CLK_BRANCH||c->bank||c->mask!=1||!c->reg||
		   c->reg!=c->halt_reg||c->reg>size-4||c->hwcg_bit>=32)return false;
		uint32_t hwcg=c->hwcg_reg==c->reg?1U<<c->hwcg_bit:0;
		*gate=(dsdt_camera_gate){c->name,c->reg,rate,hwcg,provider};
		return true;
	}
	return false;
}

bool dsdt_sm8750_camera_pipeline(const void*fdt,int cam,int cpas,int csid,int ife,
                                 dsdt_camera_pipeline*result){
	/* QMIP and debug XO are shared CPAS infrastructure. Q-channel
	 * requests can remain unacknowledged even with both AXI gates open. */
	static const char*const fabric[]={
		"gcc_camera_sf_axi_clk","gcc_qmip_camera_rt_ahb_clk","gcc_qmip_camera_nrt_ahb_clk",
		"gcc_qmip_camera_cmd_ahb_clk","cam_cc_qdss_debug_xo_clk","cam_cc_camnoc_xo_clk",
		"cam_cc_camnoc_dcd_xo_clk","cam_cc_camnoc_nrt_axi_clk","cam_cc_camnoc_rt_axi_clk",
		"cam_cc_csid_clk","cam_cc_csid_csiphy_rx_clk"
	};
	static const char*const tfe[]={
		"cam_cc_tfe_0_main_fast_ahb_clk","cam_cc_tfe_0_main_clk","cam_cc_camnoc_rt_tfe_0_main_clk",
		"cam_cc_tfe_0_bayer_fast_ahb_clk","cam_cc_tfe_0_bayer_clk","cam_cc_camnoc_rt_tfe_0_bayer_clk"
	};
	const qcom_gcc_profile*cc=camera_provider_profile(false);
	const qcom_gcc_profile*global=camera_provider_profile(true);
	int gcc=acpi_dt_find_compatible(fdt,"qcom,sm8750-gcc");
	uint32_t axi=camera_lowsvs(fdt,cpas),rx=camera_lowsvs(fdt,csid),pixel=camera_lowsvs(fdt,ife);
	uint64_t min_ib;
	if(!cc||!global||!axi||!rx||!pixel||
	   acpi_dt_get_integer(fdt,cpas,"camnoc-axi-min-ib-bw",&min_ib)||!min_ib||min_ib>UINT32_MAX)
		return false;
	result->min_ib=(uint32_t)min_ib;
	for(size_t i=0;i<ARRAY_SIZE(fabric);i++){
		bool g=!strncmp(fabric[i],"gcc_",4);
		uint32_t rate=!strcmp(fabric[i],"cam_cc_camnoc_rt_axi_clk")?axi:
		              !strcmp(fabric[i],"cam_cc_csid_clk")?rx:0;
		if(!camera_gate_lookup(fdt,g?gcc:cam,g?global:cc,fabric[i],rate,&result->fabric[i]))return false;
	}
	for(size_t i=0;i<ARRAY_SIZE(tfe);i++)
		if(!camera_gate_lookup(fdt,cam,cc,tfe[i],!strcmp(tfe[i],"cam_cc_tfe_0_main_clk")?pixel:0,
		                       &result->tfe[i]))return false;
	for(unsigned i=0;i<cc->num_gdscs;i++){
		const qcom_gcc_gdsc_desc*domain=cc->gdscs+i;
		if(!domain->name||strcmp(domain->name,"cam_cc_tfe_0_gdsc")||domain->bank)continue;
		result->tfe_domain=domain->name;
		result->tfe_gdscr=domain->gdscr;
		return true;
	}
	return false;
}
#endif
