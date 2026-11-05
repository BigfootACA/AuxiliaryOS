#ifndef KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_GCC_SC8280XP_CONTROLLERS_DISPLAY1_LPASS_H
#define KERNEL_DRIVERS_SOC_CLOCK_QCOM_QCOM_GCC_SC8280XP_CONTROLLERS_DISPLAY1_LPASS_H
#include "display-rates-parents.h"
static const qcom_gcc_clock_desc sc8280xp_disp1_clocks[79]={
	[0]={"disp1_cc_pll0",QCOM_CLK_PLL,0,0U,0x0U,0x0U,0x0U,0x0U,0x0U,2U,16U,0U,0U,0U,0U,0U,0U,0U,165U,1U},
	[1]={"disp1_cc_pll1",QCOM_CLK_PLL,0,0U,0x1000U,0x0U,0x0U,0x0U,0x0U,2U,16U,0U,0U,0U,0U,0U,0U,0U,166U,1U},
	[2]={"disp1_cc_pll1_out_even",QCOM_CLK_PLL_POSTDIV,0,0U,0x100cU,0x0U,0x0U,0x0U,0x0U,8U,4U,0U,0U,0U,0U,0U,0U,1U,167U,1U},
	[3]={"disp1_cc_pll2",QCOM_CLK_PLL,0,0U,0x9000U,0x0U,0x0U,0x0U,0x0U,2U,16U,0U,0U,0U,0U,0U,0U,0U,168U,1U},
	[4]={"disp1_cc_mdss_ahb1_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x20c0U,0x1U,0x20c0U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,0U,1U},
	[5]={"disp1_cc_mdss_ahb_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x20bcU,0x1U,0x20bcU,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,1U,1U},
	[6]={"disp1_cc_mdss_ahb_clk_src",QCOM_CLK_RCG2,QCOM_CLK_RCG_SHARED,0U,0x2364U,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,0U,3U,2U,3U},
	[7]={"disp1_cc_mdss_byte0_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2044U,0x1U,0x2044U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,5U,1U},
	[8]={"disp1_cc_mdss_byte0_clk_src",QCOM_CLK_RCG2_BYTE,QCOM_CLK_RATE_PARENT,0U,0x213cU,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,3U,0U,6U,5U},
	[9]={"disp1_cc_mdss_byte0_div_clk_src",QCOM_CLK_DIV,0,0U,0x2154U,0x0U,0x0U,0x0U,0x0U,0U,4U,0U,0U,0U,0U,0U,0U,0U,11U,1U},
	[10]={"disp1_cc_mdss_byte0_intf_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2048U,0x1U,0x2048U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,12U,1U},
	[11]={"disp1_cc_mdss_byte1_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x204cU,0x1U,0x204cU,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,13U,1U},
	[12]={"disp1_cc_mdss_byte1_clk_src",QCOM_CLK_RCG2_BYTE,QCOM_CLK_RATE_PARENT,0U,0x2158U,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,3U,0U,14U,5U},
	[13]={"disp1_cc_mdss_byte1_div_clk_src",QCOM_CLK_DIV,0,0U,0x2170U,0x0U,0x0U,0x0U,0x0U,0U,4U,0U,0U,0U,0U,0U,0U,0U,19U,1U},
	[14]={"disp1_cc_mdss_byte1_intf_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2050U,0x1U,0x2050U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,20U,1U},
	[15]={"disp1_cc_mdss_dptx0_aux_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x206cU,0x1U,0x206cU,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,21U,1U},
	[16]={"disp1_cc_mdss_dptx0_aux_clk_src",QCOM_CLK_RCG2,0,0U,0x2238U,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,3U,1U,22U,1U},
	[17]={"disp1_cc_mdss_dptx0_link_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x205cU,0x1U,0x205cU,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,23U,1U},
	[18]={"disp1_cc_mdss_dptx0_link_clk_src",QCOM_CLK_RCG2_BYTE,QCOM_CLK_RATE_PARENT,0U,0x21a4U,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,4U,0U,24U,6U},
	[19]={"disp1_cc_mdss_dptx0_link_div_clk_src",QCOM_CLK_DIV_RO,QCOM_CLK_RATE_PARENT,0U,0x21bcU,0x0U,0x0U,0x0U,0x0U,0U,4U,0U,0U,0U,0U,0U,0U,0U,30U,1U},
	[20]={"disp1_cc_mdss_dptx0_link_intf_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2060U,0x1U,0x2060U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,31U,1U},
	[21]={"disp1_cc_mdss_dptx0_pixel0_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2070U,0x1U,0x2070U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,32U,1U},
	[22]={"disp1_cc_mdss_dptx0_pixel0_clk_src",QCOM_CLK_RCG2_DP,QCOM_CLK_RATE_PARENT,0U,0x21d8U,0x0U,0x0U,0x0U,0x0U,16U,5U,0U,0U,0U,0U,0U,4U,0U,33U,7U},
	[23]={"disp1_cc_mdss_dptx0_pixel1_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2074U,0x1U,0x2074U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,40U,1U},
	[24]={"disp1_cc_mdss_dptx0_pixel1_clk_src",QCOM_CLK_RCG2_DP,QCOM_CLK_RATE_PARENT,0U,0x21f0U,0x0U,0x0U,0x0U,0x0U,16U,5U,0U,0U,0U,0U,0U,4U,0U,41U,7U},
	[25]={"disp1_cc_mdss_dptx0_usb_router_link_intf_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2064U,0x1U,0x2064U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,48U,1U},
	[26]={"disp1_cc_mdss_dptx1_aux_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x20a0U,0x1U,0x20a0U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,49U,1U},
	[27]={"disp1_cc_mdss_dptx1_aux_clk_src",QCOM_CLK_RCG2,0,0U,0x22d0U,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,4U,1U,50U,1U},
	[28]={"disp1_cc_mdss_dptx1_link_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2084U,0x1U,0x2084U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,51U,1U},
	[29]={"disp1_cc_mdss_dptx1_link_clk_src",QCOM_CLK_RCG2_BYTE,QCOM_CLK_RATE_PARENT,0U,0x2268U,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,5U,0U,52U,6U},
	[30]={"disp1_cc_mdss_dptx1_link_div_clk_src",QCOM_CLK_DIV_RO,QCOM_CLK_RATE_PARENT,0U,0x2280U,0x0U,0x0U,0x0U,0x0U,0U,4U,0U,0U,0U,0U,0U,0U,0U,58U,1U},
	[31]={"disp1_cc_mdss_dptx1_link_intf_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2088U,0x1U,0x2088U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,59U,1U},
	[32]={"disp1_cc_mdss_dptx1_pixel0_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2078U,0x1U,0x2078U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,60U,1U},
	[33]={"disp1_cc_mdss_dptx1_pixel0_clk_src",QCOM_CLK_RCG2_DP,QCOM_CLK_RATE_PARENT,0U,0x2250U,0x0U,0x0U,0x0U,0x0U,16U,5U,0U,0U,0U,0U,0U,5U,0U,61U,7U},
	[34]={"disp1_cc_mdss_dptx1_pixel1_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x236cU,0x1U,0x236cU,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,68U,1U},
	[35]={"disp1_cc_mdss_dptx1_pixel1_clk_src",QCOM_CLK_RCG2_DP,QCOM_CLK_RATE_PARENT,0U,0x2370U,0x0U,0x0U,0x0U,0x0U,16U,5U,0U,0U,0U,0U,0U,5U,0U,69U,7U},
	[36]={"disp1_cc_mdss_dptx1_usb_router_link_intf_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x208cU,0x1U,0x208cU,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,76U,1U},
	[37]={"disp1_cc_mdss_dptx2_aux_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x20a4U,0x1U,0x20a4U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,77U,1U},
	[38]={"disp1_cc_mdss_dptx2_aux_clk_src",QCOM_CLK_RCG2,0,0U,0x22e8U,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,5U,1U,78U,1U},
	[39]={"disp1_cc_mdss_dptx2_link_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2090U,0x1U,0x2090U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,79U,1U},
	[40]={"disp1_cc_mdss_dptx2_link_clk_src",QCOM_CLK_RCG2_BYTE,QCOM_CLK_RATE_PARENT,0U,0x2284U,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,6U,0U,80U,6U},
	[41]={"disp1_cc_mdss_dptx2_link_div_clk_src",QCOM_CLK_DIV_RO,QCOM_CLK_RATE_PARENT,0U,0x229cU,0x0U,0x0U,0x0U,0x0U,0U,4U,0U,0U,0U,0U,0U,0U,0U,86U,1U},
	[42]={"disp1_cc_mdss_dptx2_link_intf_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2094U,0x1U,0x2094U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,87U,1U},
	[43]={"disp1_cc_mdss_dptx2_pixel0_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x207cU,0x1U,0x207cU,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,88U,1U},
	[44]={"disp1_cc_mdss_dptx2_pixel0_clk_src",QCOM_CLK_RCG2_DP,QCOM_CLK_RATE_PARENT,0U,0x2208U,0x0U,0x0U,0x0U,0x0U,16U,5U,0U,0U,0U,0U,0U,6U,0U,89U,7U},
	[45]={"disp1_cc_mdss_dptx2_pixel1_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2080U,0x1U,0x2080U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,96U,1U},
	[46]={"disp1_cc_mdss_dptx2_pixel1_clk_src",QCOM_CLK_RCG2_DP,QCOM_CLK_RATE_PARENT,0U,0x2220U,0x0U,0x0U,0x0U,0x0U,16U,5U,0U,0U,0U,0U,0U,6U,0U,97U,7U},
	[47]={"disp1_cc_mdss_dptx3_aux_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x20b8U,0x1U,0x20b8U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,104U,1U},
	[48]={"disp1_cc_mdss_dptx3_aux_clk_src",QCOM_CLK_RCG2,0,0U,0x234cU,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,6U,1U,105U,1U},
	[49]={"disp1_cc_mdss_dptx3_link_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x20acU,0x1U,0x20acU,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,106U,1U},
	[50]={"disp1_cc_mdss_dptx3_link_clk_src",QCOM_CLK_RCG2_BYTE,QCOM_CLK_RATE_PARENT,0U,0x2318U,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,7U,0U,107U,6U},
	[51]={"disp1_cc_mdss_dptx3_link_div_clk_src",QCOM_CLK_DIV_RO,QCOM_CLK_RATE_PARENT,0U,0x2330U,0x0U,0x0U,0x0U,0x0U,0U,4U,0U,0U,0U,0U,0U,0U,0U,113U,1U},
	[52]={"disp1_cc_mdss_dptx3_link_intf_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x20b0U,0x1U,0x20b0U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,114U,1U},
	[53]={"disp1_cc_mdss_dptx3_pixel0_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x20a8U,0x1U,0x20a8U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,115U,1U},
	[54]={"disp1_cc_mdss_dptx3_pixel0_clk_src",QCOM_CLK_RCG2_DP,QCOM_CLK_RATE_PARENT,0U,0x2300U,0x0U,0x0U,0x0U,0x0U,16U,5U,0U,0U,0U,0U,0U,7U,0U,116U,7U},
	[55]={"disp1_cc_mdss_esc0_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2054U,0x1U,0x2054U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,123U,1U},
	[56]={"disp1_cc_mdss_esc0_clk_src",QCOM_CLK_RCG2,0,0U,0x2174U,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,7U,1U,124U,3U},
	[57]={"disp1_cc_mdss_esc1_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2058U,0x1U,0x2058U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,127U,1U},
	[58]={"disp1_cc_mdss_esc1_clk_src",QCOM_CLK_RCG2,0,0U,0x218cU,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,8U,1U,128U,3U},
	[59]={"disp1_cc_mdss_mdp1_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2014U,0x1U,0x2014U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,131U,1U},
	[60]={"disp1_cc_mdss_mdp_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x200cU,0x1U,0x200cU,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,132U,1U},
	[61]={
		"disp1_cc_mdss_mdp_clk_src",QCOM_CLK_RCG2,QCOM_CLK_RCG_SHARED|QCOM_CLK_RCG_NO_INIT_PARK,0U,0x20f4U,0x0U,0x0U,0x0U,0x0U,
		0U,5U,0U,0U,0U,0U,0U,9U,9U,133U,5U
	},
	[62]={"disp1_cc_mdss_mdp_lut1_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2034U,0x1U,0x2034U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,138U,1U},
	[63]={"disp1_cc_mdss_mdp_lut_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x202cU,0x1U,0x202cU,0x0U,0x0U,0U,0U,0U,128U,0U,2U,0U,0U,0U,139U,1U},
	[64]={"disp1_cc_mdss_non_gdsc_ahb_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x4004U,0x1U,0x4004U,0x0U,0x0U,0U,0U,0U,128U,0U,2U,0U,0U,0U,140U,1U},
	[65]={"disp1_cc_mdss_pclk0_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2004U,0x1U,0x2004U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,141U,1U},
	[66]={"disp1_cc_mdss_pclk0_clk_src",QCOM_CLK_RCG2_PIXEL,QCOM_CLK_RATE_PARENT,0U,0x20c4U,0x0U,0x0U,0x0U,0x0U,8U,5U,0U,0U,0U,0U,0U,18U,0U,142U,5U},
	[67]={"disp1_cc_mdss_pclk1_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2008U,0x1U,0x2008U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,147U,1U},
	[68]={"disp1_cc_mdss_pclk1_clk_src",QCOM_CLK_RCG2_PIXEL,QCOM_CLK_RATE_PARENT,0U,0x20dcU,0x0U,0x0U,0x0U,0x0U,8U,5U,0U,0U,0U,0U,0U,18U,0U,148U,5U},
	[69]={"disp1_cc_mdss_rot1_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2024U,0x1U,0x2024U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,153U,1U},
	[70]={"disp1_cc_mdss_rot_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x201cU,0x1U,0x201cU,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,154U,1U},
	[71]={"disp1_cc_mdss_rot_clk_src",QCOM_CLK_RCG2,QCOM_CLK_RCG_SHARED,0U,0x210cU,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,18U,6U,155U,5U},
	[72]={"disp1_cc_mdss_rscc_ahb_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x400cU,0x1U,0x400cU,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,160U,1U},
	[73]={"disp1_cc_mdss_rscc_vsync_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x4008U,0x1U,0x4008U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,161U,1U},
	[74]={"disp1_cc_mdss_vsync1_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x2040U,0x1U,0x2040U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,162U,1U},
	[75]={"disp1_cc_mdss_vsync_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x203cU,0x1U,0x203cU,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,163U,1U},
	[76]={"disp1_cc_mdss_vsync_clk_src",QCOM_CLK_RCG2,0,0U,0x2124U,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,24U,1U,164U,1U},
	[77]={"disp1_cc_sleep_clk",QCOM_CLK_BRANCH,QCOM_CLK_RATE_PARENT,0U,0x6078U,0x1U,0x6078U,0x0U,0x0U,0U,0U,0U,0U,0U,2U,0U,0U,0U,169U,1U},
	[78]={"disp1_cc_sleep_clk_src",QCOM_CLK_RCG2,0,0U,0x6060U,0x0U,0x0U,0x0U,0x0U,0U,5U,0U,0U,0U,0U,0U,25U,1U,170U,1U},
};
static const qcom_gcc_reset_desc sc8280xp_disp1_resets[2]={
	[0]={0x2000U,0U,0x0U,1U,0U,true},
	[1]={0x4000U,0U,0x0U,1U,0U,true},
};
static const qcom_gcc_gdsc_desc sc8280xp_disp1_gdscs[2]={
	[0]={"disp1_mdss_gdsc",0x3000U,0x0U,0x0U,0x0U,0x0U,NULL,QCOM_GDSC_RETAIN_FF | QCOM_GDSC_HW_CTRL,0U,5U,2U,2U,15U,-1,0U,0U,0U,0U,false},
	[1]={"disp1_mdss_int2_gdsc",0xa000U,0x0U,0x0U,0x0U,0x0U,NULL,QCOM_GDSC_RETAIN_FF | QCOM_GDSC_HW_CTRL,0U,5U,2U,2U,15U,-1,0U,0U,0U,0U,false},
};
static const uint32_t sc8280xp_disp1_gdsc_cxcs[]={
	0U,
};
static const uint16_t sc8280xp_disp1_gdsc_resets[]={
	0U,
};
static const qcom_gcc_profile sc8280xp_disp1_profile={
	"qcom,sc8280xp-dispcc1",sc8280xp_disp1_clocks,79U,sc8280xp_disp1_parents,171U,sc8280xp_disp1_rates,ARRAY_SIZE(sc8280xp_disp1_rates),
	sc8280xp_disp1_dividers,ARRAY_SIZE(sc8280xp_disp1_dividers),sc8280xp_disp1_resets,2U,sc8280xp_disp1_gdscs,2U,sc8280xp_disp1_gdsc_cxcs,0U,
	sc8280xp_disp1_gdsc_resets,0U,sc8280xp_disp1_pll_configs,3U,sc8280xp_disp1_inits,1U,1U,false
};

static const qcom_gcc_rate sc8280xp_lpass_audio_rates[]={
	{0},
};
static const qcom_gcc_divider sc8280xp_lpass_audio_dividers[]={
	{0},
};
static const qcom_gcc_parent_desc sc8280xp_lpass_audio_parents[]={
	{0},
};
static const qcom_gcc_clock_desc sc8280xp_lpass_audio_clocks[1]={
};
static const qcom_gcc_reset_desc sc8280xp_lpass_audio_resets[3]={
	[0]={0xa0U,1U,0x0U,1U,0U,true},
	[1]={0xb0U,1U,0x0U,1U,0U,true},
	[2]={0xd8U,1U,0x0U,1U,0U,true},
};
static const qcom_gcc_gdsc_desc sc8280xp_lpass_audio_gdscs[1]={
};
static const uint32_t sc8280xp_lpass_audio_gdsc_cxcs[]={
	0U,
};
static const uint16_t sc8280xp_lpass_audio_gdsc_resets[]={
	0U,
};
static const qcom_gcc_profile sc8280xp_lpass_audio_profile={
	"qcom,sc8280xp-lpassaudiocc",sc8280xp_lpass_audio_clocks,0U,sc8280xp_lpass_audio_parents,0U,sc8280xp_lpass_audio_rates,
	ARRAY_SIZE(sc8280xp_lpass_audio_rates),sc8280xp_lpass_audio_dividers,ARRAY_SIZE(sc8280xp_lpass_audio_dividers),sc8280xp_lpass_audio_resets,3U,
	sc8280xp_lpass_audio_gdscs,0U,sc8280xp_lpass_audio_gdsc_cxcs,0U,sc8280xp_lpass_audio_gdsc_resets,0U,NULL,0U,NULL,0U,1U,false
};

static const qcom_gcc_rate sc8280xp_lpass_rates[]={
	{0},
};
static const qcom_gcc_divider sc8280xp_lpass_dividers[]={
	{0},
};
static const qcom_gcc_parent_desc sc8280xp_lpass_parents[]={
	{0},
};
static const qcom_gcc_clock_desc sc8280xp_lpass_clocks[1]={
};
static const qcom_gcc_reset_desc sc8280xp_lpass_resets[1]={
	[0]={0xc010U,1U,0x0U,1U,0U,true},
};
static const qcom_gcc_gdsc_desc sc8280xp_lpass_gdscs[1]={
};
static const uint32_t sc8280xp_lpass_gdsc_cxcs[]={
	0U,
};
static const uint16_t sc8280xp_lpass_gdsc_resets[]={
	0U,
};
static const qcom_gcc_profile sc8280xp_lpass_profile={
	"qcom,sc8280xp-lpasscc",sc8280xp_lpass_clocks,0U,sc8280xp_lpass_parents,0U,sc8280xp_lpass_rates,ARRAY_SIZE(sc8280xp_lpass_rates),
	sc8280xp_lpass_dividers,ARRAY_SIZE(sc8280xp_lpass_dividers),sc8280xp_lpass_resets,1U,sc8280xp_lpass_gdscs,0U,sc8280xp_lpass_gdsc_cxcs,0U,
	sc8280xp_lpass_gdsc_resets,0U,NULL,0U,NULL,0U,1U,false
};
#endif
