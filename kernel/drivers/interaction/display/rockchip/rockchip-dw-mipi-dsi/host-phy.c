/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip DesignWare DSI transmitter PHY programming. */

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stddef.h>
#include<stdint.h>
#include<kernel/mm/mmio.h>
#include"rockchip-dsi.h"
#include"rockchip-dsi-registers.h"

#define BYPASS_VCO_RANGE BIT(7)
#define VCO_RANGE_CON_SEL(v) (((v)&7U)<<3)
#define VCO_IN_CAP_CON_LOW BIT(1)
#define REF_BIAS_CUR_SEL BIT(0)
#define CP_PROGRAM_EN BIT(7)
#define LPF_PROGRAM_EN BIT(6)
#define HSFREQRANGE_SEL(v) (((v)&0x3fU)<<1)
#define INPUT_DIVIDER(v) (((v)-1U)&0x7fU)
#define LOOP_DIV_LOW_SEL(v) (((v)-1U)&0x1fU)
#define LOOP_DIV_HIGH_SEL(v) ((((v)-1U)>>5)&0x0fU)
#define PLL_LOOP_DIV_EN BIT(5)
#define PLL_INPUT_DIV_EN BIT(4)
#define POWER_CONTROL BIT(6)
#define INTERNAL_REG_CURRENT BIT(3)
#define BIAS_BLOCK_ON BIT(2)
#define BANDGAP_ON BIT(0)
#define TER_RESISTOR_HIGH BIT(7)
#define LEVEL_SHIFTERS_ON BIT(6)
#define TER_CAL_DONE BIT(5)
#define SETRD_MAX (7U<<2)
#define POWER_MANAGE BIT(1)
#define TER_RESISTORS_ON BIT(0)
#define BIASEXTR_SEL(v) ((v)&7U)
#define BANDGAP_SEL(v) ((v)&7U)
#define TLP_PROGRAM_EN BIT(7)
#define THS_PRE_PROGRAM_EN BIT(7)
#define THS_ZERO_PROGRAM_EN BIT(6)

#define PLL_BIAS_CUR_SEL_CAP_VCO_CONTROL 0x10U
#define PLL_CP_CONTROL_PLL_LOCK_BYPASS 0x11U
#define PLL_LPF_AND_CP_CONTROL 0x12U
#define PLL_INPUT_DIVIDER_RATIO 0x17U
#define PLL_LOOP_DIVIDER_RATIO 0x18U
#define PLL_INPUT_AND_LOOP_DIVIDER_RATIOS_CONTROL 0x19U
#define BANDGAP_AND_BIAS_CONTROL 0x20U
#define TERMINATION_RESISTER_CONTROL 0x21U
#define AFE_BIAS_BANDGAP_ANALOG_PROGRAMMABILITY 0x22U
#define HS_RX_CONTROL_OF_LANE_0 0x44U
#define HS_TX_CLOCK_LANE_REQUEST_STATE_TIME_CONTROL 0x60U
#define HS_TX_CLOCK_LANE_PREPARE_STATE_TIME_CONTROL 0x61U
#define HS_TX_CLOCK_LANE_HS_ZERO_STATE_TIME_CONTROL 0x62U
#define HS_TX_CLOCK_LANE_TRAIL_STATE_TIME_CONTROL 0x63U
#define HS_TX_CLOCK_LANE_EXIT_STATE_TIME_CONTROL 0x64U
#define HS_TX_CLOCK_LANE_POST_TIME_CONTROL 0x65U
#define HS_TX_DATA_LANE_REQUEST_STATE_TIME_CONTROL 0x70U
#define HS_TX_DATA_LANE_PREPARE_STATE_TIME_CONTROL 0x71U
#define HS_TX_DATA_LANE_HS_ZERO_STATE_TIME_CONTROL 0x72U
#define HS_TX_DATA_LANE_TRAIL_STATE_TIME_CONTROL 0x73U
#define HS_TX_DATA_LANE_EXIT_STATE_TIME_CONTROL 0x74U

typedef struct rk_dsi_hs_timing{
	unsigned max_mbps;
	dw_mipi_dsi_dphy_timing timing;
}rk_dsi_hs_timing;

static const rk_dsi_phy_range rockchip_dsi_phy_ranges[]={
	{89,0x00,0x1,0x2},{99,0x10,0x1,0x2},{109,0x20,0x1,0x2},
	{129,0x01,0x1,0x1},{139,0x11,0x1,0x1},{149,0x21,0x1,0x1},
	{169,0x02,0x9,0x2},{179,0x12,0x9,0x2},{199,0x22,0x9,0x2},
	{219,0x03,0x2,0x2},{239,0x13,0x2,0x2},{249,0x23,0x2,0x2},
	{269,0x04,0x9,0x4},{299,0x14,0x9,0x4},{329,0x05,0x1,0x1},
	{359,0x15,0x1,0x1},{399,0x25,0x1,0x1},{449,0x06,0x6,0x4},
	{499,0x16,0x6,0x4},{549,0x07,0x6,0x8},{599,0x17,0x6,0x8},
	{649,0x08,0x6,0x4},{699,0x18,0x6,0x4},{749,0x09,0x6,0x4},
	{799,0x19,0x6,0x4},{849,0x29,0x6,0x4},{899,0x39,0x6,0x4},
	{949,0x0a,0xb,0x10},{999,0x1a,0xb,0x10},{1049,0x2a,0xb,0x10},
	{1099,0x3a,0xb,0x10},{1149,0x0b,0xb,0x8},{1199,0x1b,0xb,0x8},
	{1249,0x2b,0xb,0x8},{1299,0x3b,0xb,0x8},{1349,0x0c,0xb,0x8},
	{1399,0x1c,0xb,0x8},{1449,0x2c,0xb,0x8},{1500,0x3c,0xb,0x8},
};

#define RK_DSI_HS_TIMING(m,cl,ck,dl,dk) {m,{dk,dl,ck,cl}}
static const rk_dsi_hs_timing rockchip_dsi_hs_timings[]={
	RK_DSI_HS_TIMING(90,32,20,26,13),RK_DSI_HS_TIMING(100,35,23,28,14),
	RK_DSI_HS_TIMING(110,32,22,26,13),RK_DSI_HS_TIMING(130,31,20,27,13),
	RK_DSI_HS_TIMING(140,33,22,26,14),RK_DSI_HS_TIMING(150,33,21,26,14),
	RK_DSI_HS_TIMING(170,32,20,27,13),RK_DSI_HS_TIMING(180,36,23,30,15),
	RK_DSI_HS_TIMING(200,40,22,33,15),RK_DSI_HS_TIMING(220,40,22,33,15),
	RK_DSI_HS_TIMING(240,44,24,36,16),RK_DSI_HS_TIMING(250,48,24,38,17),
	RK_DSI_HS_TIMING(270,48,24,38,17),RK_DSI_HS_TIMING(300,50,27,41,18),
	RK_DSI_HS_TIMING(330,56,28,45,18),RK_DSI_HS_TIMING(360,59,28,48,19),
	RK_DSI_HS_TIMING(400,61,30,50,20),RK_DSI_HS_TIMING(450,67,31,55,21),
	RK_DSI_HS_TIMING(500,73,31,59,22),RK_DSI_HS_TIMING(550,79,36,63,24),
	RK_DSI_HS_TIMING(600,83,37,68,25),RK_DSI_HS_TIMING(650,90,38,73,27),
	RK_DSI_HS_TIMING(700,95,40,77,28),RK_DSI_HS_TIMING(750,102,40,84,28),
	RK_DSI_HS_TIMING(800,106,42,87,30),RK_DSI_HS_TIMING(850,113,44,93,31),
	RK_DSI_HS_TIMING(900,118,47,98,32),RK_DSI_HS_TIMING(950,124,47,102,34),
	RK_DSI_HS_TIMING(1000,130,49,107,35),RK_DSI_HS_TIMING(1050,135,51,111,37),
	RK_DSI_HS_TIMING(1100,139,51,114,38),RK_DSI_HS_TIMING(1150,146,54,120,40),
	RK_DSI_HS_TIMING(1200,153,57,125,41),RK_DSI_HS_TIMING(1250,158,58,130,42),
	RK_DSI_HS_TIMING(1300,163,58,135,44),RK_DSI_HS_TIMING(1350,168,60,140,45),
	RK_DSI_HS_TIMING(1400,172,64,144,47),RK_DSI_HS_TIMING(1450,176,65,148,48),
	RK_DSI_HS_TIMING(1500,181,66,153,50),
};

const rk_dsi_phy_range*rockchip_dsi_phy_range_find(unsigned lane_mbps){
	for(size_t i=0;i<ARRAY_SIZE(rockchip_dsi_phy_ranges);i++)
		if(lane_mbps<=rockchip_dsi_phy_ranges[i].max_mbps)return &rockchip_dsi_phy_ranges[i];
	return NULL;
}

void rockchip_dsi_phy_test_write(rockchip_dw_dsi*dsi,uint8_t code,uint8_t data){
	mmio_write32(dsi->base+RK_DSI_PHY_TST_CTRL0,RK_PHY_TESTCLK);
	mmio_write32(dsi->base+RK_DSI_PHY_TST_CTRL1,RK_PHY_TESTEN|(uint32_t)code);
	mmio_write32(dsi->base+RK_DSI_PHY_TST_CTRL0,0);
	mmio_write32(dsi->base+RK_DSI_PHY_TST_CTRL1,data);
	mmio_write32(dsi->base+RK_DSI_PHY_TST_CTRL0,RK_PHY_TESTCLK);
}

static unsigned rockchip_dsi_ns_to_byte_clock(rockchip_dw_dsi*dsi,unsigned ns){
	return (ns*dsi->lane_mbps+7999U)/8000U;
}

static unsigned rockchip_dsi_ns_to_ui(rockchip_dw_dsi*dsi,unsigned ns){
	return (ns*dsi->lane_mbps+999U)/1000U;
}

static int rockchip_dsi_program_internal_phy(rockchip_dw_dsi*dsi){
	const rk_dsi_phy_range*entry=rockchip_dsi_phy_range_find(dsi->lane_mbps);
	unsigned vco=dsi->lane_mbps<200U?0U:MIN(7U,(dsi->lane_mbps+100U)/200U);
	int r=0;
	if(!entry)return ERANGE;
	if(dsi->phy_cfg&&(r=clk_prepare_enable(dsi->phy_cfg)))return r;
	rockchip_dsi_phy_test_write(
		dsi,
		PLL_BIAS_CUR_SEL_CAP_VCO_CONTROL,
		BYPASS_VCO_RANGE|VCO_RANGE_CON_SEL(vco)|VCO_IN_CAP_CON_LOW|REF_BIAS_CUR_SEL
	);
	rockchip_dsi_phy_test_write(dsi,PLL_CP_CONTROL_PLL_LOCK_BYPASS,entry->icpctrl&0xfU);
	rockchip_dsi_phy_test_write(dsi,PLL_LPF_AND_CP_CONTROL,CP_PROGRAM_EN|LPF_PROGRAM_EN|(entry->lpfctrl&0x3fU));
	rockchip_dsi_phy_test_write(dsi,HS_RX_CONTROL_OF_LANE_0,HSFREQRANGE_SEL(entry->hsfreqrange));
	rockchip_dsi_phy_test_write(dsi,PLL_INPUT_DIVIDER_RATIO,INPUT_DIVIDER(dsi->input_div));
	rockchip_dsi_phy_test_write(dsi,PLL_LOOP_DIVIDER_RATIO,LOOP_DIV_LOW_SEL(dsi->feedback_div));
	rockchip_dsi_phy_test_write(dsi,PLL_INPUT_AND_LOOP_DIVIDER_RATIOS_CONTROL,PLL_LOOP_DIV_EN|PLL_INPUT_DIV_EN);
	rockchip_dsi_phy_test_write(dsi,PLL_LOOP_DIVIDER_RATIO,BIT(7)|LOOP_DIV_HIGH_SEL(dsi->feedback_div));
	rockchip_dsi_phy_test_write(dsi,PLL_INPUT_AND_LOOP_DIVIDER_RATIOS_CONTROL,PLL_LOOP_DIV_EN|PLL_INPUT_DIV_EN);
	rockchip_dsi_phy_test_write(dsi,AFE_BIAS_BANDGAP_ANALOG_PROGRAMMABILITY,BIASEXTR_SEL(7));
	rockchip_dsi_phy_test_write(dsi,AFE_BIAS_BANDGAP_ANALOG_PROGRAMMABILITY,BIT(7)|BANDGAP_SEL(7));
	rockchip_dsi_phy_test_write(dsi,BANDGAP_AND_BIAS_CONTROL,POWER_CONTROL|INTERNAL_REG_CURRENT|BIAS_BLOCK_ON|BANDGAP_ON);
	rockchip_dsi_phy_test_write(dsi,TERMINATION_RESISTER_CONTROL,TER_CAL_DONE|SETRD_MAX|TER_RESISTORS_ON);
	rockchip_dsi_phy_test_write(
		dsi,
		TERMINATION_RESISTER_CONTROL,
		TER_RESISTOR_HIGH|LEVEL_SHIFTERS_ON|SETRD_MAX|POWER_MANAGE|TER_RESISTORS_ON
	);
	rockchip_dsi_phy_test_write(dsi,HS_TX_CLOCK_LANE_REQUEST_STATE_TIME_CONTROL,TLP_PROGRAM_EN|rockchip_dsi_ns_to_byte_clock(dsi,500));
	rockchip_dsi_phy_test_write(dsi,HS_TX_CLOCK_LANE_PREPARE_STATE_TIME_CONTROL,THS_PRE_PROGRAM_EN|rockchip_dsi_ns_to_ui(dsi,40));
	rockchip_dsi_phy_test_write(dsi,HS_TX_CLOCK_LANE_HS_ZERO_STATE_TIME_CONTROL,THS_ZERO_PROGRAM_EN|rockchip_dsi_ns_to_byte_clock(dsi,300));
	rockchip_dsi_phy_test_write(dsi,HS_TX_CLOCK_LANE_TRAIL_STATE_TIME_CONTROL,THS_PRE_PROGRAM_EN|rockchip_dsi_ns_to_ui(dsi,100));
	rockchip_dsi_phy_test_write(dsi,HS_TX_CLOCK_LANE_EXIT_STATE_TIME_CONTROL,BIT(5)|rockchip_dsi_ns_to_byte_clock(dsi,100));
	rockchip_dsi_phy_test_write(dsi,HS_TX_CLOCK_LANE_POST_TIME_CONTROL,BIT(5)|(rockchip_dsi_ns_to_byte_clock(dsi,60)+7U));
	rockchip_dsi_phy_test_write(dsi,HS_TX_DATA_LANE_REQUEST_STATE_TIME_CONTROL,TLP_PROGRAM_EN|rockchip_dsi_ns_to_byte_clock(dsi,500));
	rockchip_dsi_phy_test_write(dsi,HS_TX_DATA_LANE_PREPARE_STATE_TIME_CONTROL,THS_PRE_PROGRAM_EN|(rockchip_dsi_ns_to_ui(dsi,50)+20U));
	rockchip_dsi_phy_test_write(dsi,HS_TX_DATA_LANE_HS_ZERO_STATE_TIME_CONTROL,THS_ZERO_PROGRAM_EN|(rockchip_dsi_ns_to_byte_clock(dsi,140)+2U));
	rockchip_dsi_phy_test_write(dsi,HS_TX_DATA_LANE_TRAIL_STATE_TIME_CONTROL,THS_PRE_PROGRAM_EN|(rockchip_dsi_ns_to_ui(dsi,60)+8U));
	rockchip_dsi_phy_test_write(dsi,HS_TX_DATA_LANE_EXIT_STATE_TIME_CONTROL,BIT(5)|rockchip_dsi_ns_to_byte_clock(dsi,100));
	if(dsi->phy_cfg)clk_disable_unprepare(dsi->phy_cfg);
	return 0;
}

static int rockchip_dsi_phy_init(void*private){
	rockchip_dw_dsi*dsi=private;
	int r;
	if(!dsi)return EINVAL;
	if(!dsi->dphy)return rockchip_dsi_program_internal_phy(dsi);
	if((r=phy_init(dsi->dphy)))return r;
	if((r=phy_set_mode(dsi->dphy,PHY_MODE_MIPI_DPHY,0))||(r=phy_configure(dsi->dphy,&dsi->dphy_config))){
		phy_exit(dsi->dphy);
		return r;
	}
	return 0;
}

static void rockchip_dsi_phy_exit(void*private){
	rockchip_dw_dsi*dsi=private;
	if(dsi&&dsi->dphy)phy_exit(dsi->dphy);
}

static int rockchip_dsi_phy_power_on(void*private){
	rockchip_dw_dsi*dsi=private;
	if(dsi&&dsi->dphy)return phy_power_on(dsi->dphy);
	return 0;
}

static void rockchip_dsi_phy_power_off(void*private){
	rockchip_dw_dsi*dsi=private;
	if(dsi&&dsi->dphy)phy_power_off(dsi->dphy);
}

static int rockchip_dsi_phy_get_lane_mbps(
	void*private,const display_timing*mode,uint32_t mode_flags,unsigned lanes,uint32_t format,unsigned*lane_mbps
){
	rockchip_dw_dsi*dsi=private;
	uint64_t pixel_rate,target_rate,fin,best_rate=0,best_delta=UINT64_MAX;
	unsigned bpp,min_prediv,max_prediv,best_prediv=0,best_fbdiv=0;
	int r;
	(void)mode_flags;
	if(!dsi||!mode||!lane_mbps||!lanes||!(bpp=rockchip_dsi_format_bpp(format)))return EINVAL;
	pixel_rate=(uint64_t)mode->clock_khz*1000U;
	if(pixel_rate>UINT64_MAX/bpp)return EOVERFLOW;
	target_rate=(pixel_rate*bpp*10U+(uint64_t)lanes*8U-1U)/((uint64_t)lanes*8U);
	if(target_rate<80000000ULL)target_rate=80000000ULL;
	if(target_rate>1500000000ULL)return ERANGE;
	dsi->format=format;
	if(dsi->dphy){
		r=phy_mipi_dphy_get_default_config_for_hsclk(
			target_rate,
			lanes,
			&dsi->dphy_config
		);
		if(r)return r;
		dsi->lane_mbps=(unsigned)((target_rate+999999U)/1000000U);
		*lane_mbps=dsi->lane_mbps;
		return 0;
	}
	if(!(fin=clk_get_rate(dsi->ref)))return EIO;
	min_prediv=(unsigned)((fin+40000000U-1U)/40000000U);
	max_prediv=(unsigned)(fin/5000000U);
	for(unsigned prediv=MAX(1U,min_prediv);prediv<=max_prediv;prediv++){
		uint64_t scaled=target_rate*prediv;
		unsigned fbdiv=(unsigned)((scaled+fin/2U)/fin);
		uint64_t rate,delta;
		if(fbdiv&1U)fbdiv++;
		if(fbdiv<6U||fbdiv>512U)continue;
		rate=fin*fbdiv/prediv;
		if(rate<80000000ULL||rate>1500000000ULL)continue;
		delta=rate>target_rate?rate-target_rate:target_rate-rate;
		if(delta<best_delta){
			best_delta=delta;
			best_rate=rate;
			best_prediv=prediv;
			best_fbdiv=fbdiv;
		}
	}
	if(!best_rate)return ERANGE;
	dsi->input_div=best_prediv;
	dsi->feedback_div=best_fbdiv;
	dsi->lane_mbps=(unsigned)((best_rate+999999U)/1000000U);
	*lane_mbps=dsi->lane_mbps;
	return 0;
}

static int rockchip_dsi_phy_get_timing(void*private,unsigned lane_mbps,dw_mipi_dsi_dphy_timing*timing){
	(void)private;
	if(!timing)return EINVAL;
	for(size_t i=0;i<ARRAY_SIZE(rockchip_dsi_hs_timings);i++)if(lane_mbps<rockchip_dsi_hs_timings[i].max_mbps){
		*timing=rockchip_dsi_hs_timings[i].timing;
		return 0;
	}
	*timing=rockchip_dsi_hs_timings[ARRAY_SIZE(rockchip_dsi_hs_timings)-1U].timing;
	return 0;
}

const dw_mipi_dsi_phy_ops rockchip_dsi_phy_ops={
	.init=rockchip_dsi_phy_init,
	.exit=rockchip_dsi_phy_exit,
	.power_on=rockchip_dsi_phy_power_on,
	.power_off=rockchip_dsi_phy_power_off,
	.get_lane_mbps=rockchip_dsi_phy_get_lane_mbps,
	.get_timing=rockchip_dsi_phy_get_timing,
};
