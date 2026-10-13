/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Rockchip Innosilicon MIPI-DSI/LVDS combo PHY. */
#define TAG "rockchip-inno-dsidphy"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<string.h>
#include<limits.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/soc/reset.h>
#define INNO_MASK(_high,_low) \
	((uint32_t)BITMASK_SHIFT((_high)-(_low)+1U,(_low)))
#define INNO_UPDATE(_value,_high,_low) \
	(((uint32_t)(_value)<<(_low))&INNO_MASK((_high),(_low)))
#define INNO_PHY_REG(_first,_second) \
	(((((uint32_t)(_first)&7U)<<5)|((uint32_t)(_second)&0x1fU))*4U)
#define ANA_BANDGAP_POWER BIT(7)
#define ANA_LANE_ENABLE INNO_MASK(6,2)
#define ANA_CLOCK_ENABLE BIT(6)
#define ANA_POWER_WORK INNO_MASK(1,0)
#define ANA_POWER_ENABLE 1U
#define ANA_POWER_DISABLE 2U
#define ANA_SYNC_RESET BIT(2)
#define ANA_LDO_POWER_DOWN BIT(1)
#define ANA_PLL_POWER_DOWN BIT(0)
#define ANA_FBDIV_HIGH BIT(5)
#define ANA_PREDIV INNO_MASK(4,0)
#define ANA_FBDIV_LOW INNO_MASK(7,0)
#define ANA_PLL_POST_DIV BIT(5)
#define ANA_SAMPLE_REVERSE BIT(4)
#define ANA_CLOCK_VOD INNO_MASK(3,0)
#define ANA_PRE_EMPHASIS_ENABLE (BIT(6)|BIT(5))
#define ANA_PRE_EMPHASIS_RANGE INNO_MASK(7,6)
#define ANA_PLL_MODE INNO_MASK(6,5)
#define ANA_PLL_MODE_MIPI BIT(5)
#define DIG_RESET_NORMAL BIT(0)
#define LANE_LPX INNO_MASK(5,0)
#define LANE_HS_ZERO_HIGH BIT(7)
#define LANE_HS_PREPARE INNO_MASK(6,0)
#define LANE_HS_ZERO_LOW INNO_MASK(5,0)
#define LANE_HS_TRAIL INNO_MASK(6,0)
#define LANE_HS_EXIT_LOW INNO_MASK(4,0)
#define LANE_CLK_POST_LOW INNO_MASK(3,0)
#define LANE_WAKEUP_HIGH INNO_MASK(1,0)
#define LANE_WAKEUP_LOW INNO_MASK(7,0)
#define LANE_CLK_PRE INNO_MASK(3,0)
#define LANE_CLK_POST_HIGH INNO_MASK(7,6)
#define LANE_TA_GO INNO_MASK(5,0)
#define LANE_HS_EXIT_HIGH BIT(6)
#define LANE_TA_SURE INNO_MASK(5,0)
#define LANE_TA_WAIT INNO_MASK(5,0)
#define LVDS_DIG_RESET BIT(2)
#define LVDS_DIG_ENABLE BIT(7)
#define LVDS_MODE_ENABLE INNO_MASK(2,0)
#define LVDS_MODE_LVDS BIT(1)
#define LVDS_MODE_MIPI BIT(0)
#define LVDS_LANE_ENABLE INNO_MASK(7,3)
#define LVDS_ALL_LANES INNO_MASK(7,3)
#define LVDS_PLL_POWER_DOWN BIT(2)
#define LVDS_BANDGAP_POWER_DOWN BIT(0)
typedef enum inno_register_part{
	INNO_ANALOG,INNO_DIGITAL,INNO_CLOCK_LANE,INNO_DATA0_LANE,
	INNO_DATA1_LANE,INNO_DATA2_LANE,INNO_DATA3_LANE,INNO_LVDS,
}inno_register_part;
typedef struct inno_dphy_timing{
	uint64_t rate;
	uint8_t lpx;
	uint8_t hs_prepare;
	uint8_t clk_hs_zero;
	uint8_t data_hs_zero;
	uint8_t hs_trail;
}inno_dphy_timing;

typedef struct inno_dsidphy_variant{
	const char*name;
	const inno_dphy_timing*timings;
	size_t timing_count;
	uint64_t max_rate;
	unsigned max_lanes;
	bool extended_timing;
	bool pre_emphasis;
}inno_dsidphy_variant;

typedef struct inno_dsidphy{
	device*dev;
	const inno_dsidphy_variant*variant;
	uint8_t*base;
	clk*ref;
	clk*pclk;
	reset_control*apb_reset;
	phy lane;
	phy*phys[1];
	phy_provider provider;
	phy_mode mode;
	phy_configure_opts_mipi_dphy config;
	uint64_t pll_rate;
	unsigned prediv;
	unsigned fbdiv;
	bool clocks_on;
	bool powered;
}inno_dsidphy;

static const inno_dphy_timing inno_timing_1g[]={
	{110000000ULL,0x00,0x20,0x16,0x02,0x22},
	{150000000ULL,0x00,0x06,0x16,0x03,0x45},
	{200000000ULL,0x00,0x18,0x17,0x04,0x0b},
	{250000000ULL,0x00,0x05,0x17,0x05,0x16},
	{300000000ULL,0x00,0x51,0x18,0x06,0x2c},
	{400000000ULL,0x00,0x64,0x19,0x07,0x33},
	{500000000ULL,0x00,0x20,0x1b,0x07,0x4e},
	{600000000ULL,0x00,0x6a,0x1d,0x08,0x3a},
	{700000000ULL,0x00,0x3e,0x1e,0x08,0x6a},
	{800000000ULL,0x00,0x21,0x1f,0x09,0x29},
	{1000000000ULL,0x00,0x09,0x20,0x09,0x27},
};

static const inno_dphy_timing inno_timing_1_5g[]={
	{110000000ULL,0x02,0x7f,0x16,0x02,0x02},
	{150000000ULL,0x02,0x7f,0x16,0x03,0x02},
	{200000000ULL,0x02,0x7f,0x17,0x04,0x02},
	{250000000ULL,0x02,0x7f,0x17,0x05,0x04},
	{300000000ULL,0x02,0x7f,0x18,0x06,0x04},
	{400000000ULL,0x03,0x7e,0x19,0x07,0x04},
	{500000000ULL,0x03,0x7c,0x1b,0x07,0x08},
	{600000000ULL,0x03,0x70,0x1d,0x08,0x10},
	{700000000ULL,0x05,0x40,0x1e,0x08,0x30},
	{800000000ULL,0x05,0x02,0x1f,0x09,0x30},
	{1000000000ULL,0x05,0x08,0x20,0x09,0x30},
	{1200000000ULL,0x06,0x03,0x32,0x14,0x0f},
	{1400000000ULL,0x09,0x03,0x32,0x14,0x0f},
	{1500000000ULL,0x0d,0x42,0x36,0x0e,0x0f},
};

static const inno_dphy_timing inno_timing_2_5g[]={
	{110000000ULL,0x02,0x7f,0x16,0x02,0x02},
	{150000000ULL,0x02,0x7f,0x16,0x03,0x02},
	{200000000ULL,0x02,0x7f,0x17,0x04,0x02},
	{250000000ULL,0x02,0x7f,0x17,0x05,0x04},
	{300000000ULL,0x02,0x7f,0x18,0x06,0x04},
	{400000000ULL,0x03,0x7e,0x19,0x07,0x04},
	{500000000ULL,0x03,0x7c,0x1b,0x07,0x08},
	{600000000ULL,0x03,0x70,0x1d,0x08,0x10},
	{700000000ULL,0x05,0x40,0x1e,0x08,0x30},
	{800000000ULL,0x05,0x02,0x1f,0x09,0x30},
	{1000000000ULL,0x05,0x08,0x20,0x09,0x30},
	{1200000000ULL,0x06,0x03,0x32,0x14,0x0f},
	{1400000000ULL,0x09,0x03,0x32,0x14,0x0f},
	{1600000000ULL,0x0d,0x42,0x36,0x0e,0x0f},
	{1800000000ULL,0x0e,0x47,0x7a,0x0e,0x0f},
	{2000000000ULL,0x11,0x64,0x7a,0x0e,0x0b},
	{2200000000ULL,0x13,0x64,0x7e,0x15,0x0b},
	{2400000000ULL,0x13,0x33,0x7f,0x15,0x6a},
	{2500000000ULL,0x15,0x54,0x7f,0x15,0x6a},
};

static const inno_dsidphy_variant inno_variant_1g={
	"1.0GHz",inno_timing_1g,ARRAY_SIZE(inno_timing_1g),
	1000000000ULL,4,false,false,
};
static const inno_dsidphy_variant inno_variant_1_5g={
	"1.5GHz",inno_timing_1_5g,ARRAY_SIZE(inno_timing_1_5g),
	1500000000ULL,2,false,true,
};
static const inno_dsidphy_variant inno_variant_2_5g={
	"2.5GHz",inno_timing_2_5g,ARRAY_SIZE(inno_timing_2_5g),
	2500000000ULL,4,true,false,
};

static inline void inno_update(inno_dsidphy*d,inno_register_part part,unsigned reg,uint32_t mask,uint32_t value){
	uint8_t*address=d->base+INNO_PHY_REG(part,reg);
	mmio_write32(address,(mmio_read32(address)&~mask)|(value&mask));
}

static int inno_enable_clocks(inno_dsidphy*d){
	int r;
	if(d->clocks_on)return 0;
	CHKRET(clk_prepare_enable(d->pclk));
	if((r=clk_prepare_enable(d->ref))!=0){
		clk_disable_unprepare(d->pclk);return r;
	}
	d->clocks_on=true;
	return 0;
}

static void inno_disable_clocks(inno_dsidphy*d){
	if(!d||!d->clocks_on)return;
	clk_disable_unprepare(d->ref);
	clk_disable_unprepare(d->pclk);
	d->clocks_on=false;
}

static int inno_pll_calculate(inno_dsidphy*d,uint64_t rate){
	uint64_t parent=clk_get_rate(d->ref),fref,target,best=0;
	uint64_t best_delta=UINT64_MAX;
	unsigned min_prediv,max_prediv,best_prediv=0,best_fbdiv=0;
	if(!parent||parent<2U)RET(EIO);
	fref=parent/2U,target=MIN(rate,1000000000ULL);
	min_prediv=(unsigned)MAX(1ULL,(fref+39999999U)/40000000U);
	max_prediv=(unsigned)MIN(31ULL,fref/5000000U);
	for(unsigned prediv=min_prediv;prediv<=max_prediv;prediv++){
		uint64_t scaled=target*prediv;
		unsigned fbdiv=(unsigned)(scaled/fref);
		uint64_t actual,delta;
		if(fbdiv==15U||fbdiv<12U||fbdiv>511U)continue;
		actual=fref*fbdiv/prediv;
		delta=actual>target?actual-target:target-actual;
		if(delta<best_delta){
			best=actual,best_delta=delta;
			best_prediv=prediv,best_fbdiv=fbdiv;
			if(!delta)break;
		}
	}
	if(!best)RET(ERANGE);
	d->prediv=best_prediv,d->fbdiv=best_fbdiv,d->pll_rate=best;
	return 0;
}

static const inno_dphy_timing*inno_find_timing(inno_dsidphy*d,uint64_t rate){
	for(size_t i=0;i<d->variant->timing_count;i++)
		if(rate<=d->variant->timings[i].rate)return &d->variant->timings[i];
	return &d->variant->timings[d->variant->timing_count-1U];
}

static void inno_program_lane(inno_dsidphy*d,inno_register_part part,const inno_dphy_timing*t,uint64_t byte_period,uint64_t esc_period,bool clock_lane){
	const phy_configure_opts_mipi_dphy*c=&d->config;
	uint64_t hs_exit=(c->hs_exit+byte_period-1U)/byte_period;
	uint64_t clk_post=(c->clk_post+byte_period-1U)/byte_period;
	uint64_t ta_go=(c->ta_go+esc_period-1U)/esc_period;
	uint64_t ta_sure=(c->ta_sure+esc_period-1U)/esc_period;
	uint64_t ta_wait=(c->ta_get+esc_period-1U)/esc_period;
	unsigned lpx,hs_zero=clock_lane?t->clk_hs_zero:t->data_hs_zero;
	if(d->variant->max_rate==1000000000ULL){
		lpx=(unsigned)((c->lpx+byte_period-1U)/byte_period);
		if(lpx>=2U)lpx-=2U;
	}else lpx=t->lpx;
	inno_update(d,part,0x05,LANE_LPX,INNO_UPDATE(lpx,5,0));
	inno_update(d,part,0x06,LANE_HS_PREPARE,INNO_UPDATE(t->hs_prepare,6,0));
	if(d->variant->extended_timing)
		inno_update(d,part,0x06,LANE_HS_ZERO_HIGH,INNO_UPDATE(hs_zero>>6,7,7));
	inno_update(d,part,0x07,LANE_HS_ZERO_LOW,INNO_UPDATE(hs_zero,5,0));
	inno_update(d,part,0x08,LANE_HS_TRAIL,INNO_UPDATE(t->hs_trail,6,0));
	if(d->variant->extended_timing)
		inno_update(d,part,0x11,LANE_HS_EXIT_HIGH,INNO_UPDATE(hs_exit>>5,6,6));
	inno_update(d,part,0x09,LANE_HS_EXIT_LOW,INNO_UPDATE(hs_exit,4,0));
	if(d->variant->extended_timing)
		inno_update(d,part,0x10,LANE_CLK_POST_HIGH,INNO_UPDATE(clk_post>>4,7,6));
	inno_update(d,part,0x0a,LANE_CLK_POST_LOW,INNO_UPDATE(clk_post,3,0));
	inno_update(d,part,0x0e,LANE_CLK_PRE,INNO_UPDATE((c->clk_pre+7U)/8U,3,0));
	inno_update(d,part,0x0c,LANE_WAKEUP_HIGH,INNO_UPDATE(3,1,0));
	inno_update(d,part,0x0d,LANE_WAKEUP_LOW,0xffU);
	inno_update(d,part,0x10,LANE_TA_GO,INNO_UPDATE(ta_go,5,0));
	inno_update(d,part,0x11,LANE_TA_SURE,INNO_UPDATE(ta_sure,5,0));
	inno_update(d,part,0x12,LANE_TA_WAIT,INNO_UPDATE(ta_wait,5,0));
}

static int inno_program_mipi(inno_dsidphy*d){
	const inno_dphy_timing*t;
	uint64_t txbyte,txesc,byte_period,esc_period;
	unsigned esc_div;
	uint32_t lanes;
	CHKRET(inno_pll_calculate(d,d->config.hs_clk_rate));
	t=inno_find_timing(d,d->config.hs_clk_rate);
	inno_update(d,INNO_LVDS,0x03,LVDS_MODE_ENABLE,LVDS_MODE_MIPI);
	inno_update(d,INNO_ANALOG,0x03,ANA_PREDIV,INNO_UPDATE(d->prediv,4,0));
	inno_update(d,INNO_ANALOG,0x03,ANA_FBDIV_HIGH,INNO_UPDATE(d->fbdiv>>8,5,5));
	inno_update(d,INNO_ANALOG,0x04,ANA_FBDIV_LOW,d->fbdiv&0xffU);
	if(d->variant->extended_timing){
		inno_update(d,INNO_ANALOG,0x08,ANA_PLL_POST_DIV,ANA_PLL_POST_DIV);
		inno_update(d,INNO_ANALOG,0x0b,ANA_CLOCK_VOD,ANA_CLOCK_VOD);
	}else if(d->variant->pre_emphasis){
		inno_update(d,INNO_ANALOG,0x18,ANA_PRE_EMPHASIS_ENABLE,ANA_PRE_EMPHASIS_ENABLE);
		inno_update(d,INNO_ANALOG,0x19,ANA_PRE_EMPHASIS_RANGE,INNO_UPDATE(1,7,6));
		inno_update(d,INNO_ANALOG,0x1a,ANA_PRE_EMPHASIS_RANGE,INNO_UPDATE(1,7,6));
		inno_update(d,INNO_ANALOG,0x1b,ANA_PRE_EMPHASIS_RANGE,INNO_UPDATE(1,7,6));
		inno_update(d,INNO_ANALOG,0x0b,ANA_CLOCK_VOD,ANA_CLOCK_VOD);
	}
	inno_update(d,INNO_ANALOG,0x01,ANA_LDO_POWER_DOWN|ANA_PLL_POWER_DOWN,0);
	inno_update(d,INNO_ANALOG,0x01,ANA_SYNC_RESET,ANA_SYNC_RESET);
	usleep(1);
	inno_update(d,INNO_ANALOG,0x01,ANA_SYNC_RESET,0);
	inno_update(d,INNO_DIGITAL,0x00,DIG_RESET_NORMAL,0);
	usleep(1);
	inno_update(d,INNO_DIGITAL,0x00,DIG_RESET_NORMAL,DIG_RESET_NORMAL);
	txbyte=d->pll_rate/8U;
	if(!txbyte)RET(ERANGE);
	esc_div=(unsigned)((txbyte+19999999U)/20000000U);
	txesc=txbyte/MAX(1U,esc_div);
	if(!txesc)RET(ERANGE);
	byte_period=(1000000000000ULL+txbyte-1U)/txbyte;
	esc_period=(1000000000000ULL+txesc-1U)/txesc;
	for(unsigned part=INNO_CLOCK_LANE;part<=INNO_DATA3_LANE;part++)
		inno_program_lane(d,(inno_register_part)part,t,byte_period,esc_period,part==INNO_CLOCK_LANE);
	lanes=((uint32_t)BIT(d->config.lanes)-1U)<<2;
	inno_update(d,INNO_ANALOG,0x00,ANA_LANE_ENABLE,ANA_CLOCK_ENABLE|lanes);
	return 0;
}

static void inno_program_lvds(inno_dsidphy*d){
	inno_update(d,INNO_ANALOG,0x08,ANA_SAMPLE_REVERSE|ANA_PLL_POST_DIV,ANA_SAMPLE_REVERSE);
	inno_update(d,INNO_LVDS,0x03,LVDS_MODE_ENABLE,LVDS_MODE_LVDS);
	inno_update(d,INNO_ANALOG,0x03,ANA_PREDIV,INNO_UPDATE(2,4,0));
	inno_update(d,INNO_ANALOG,0x03,ANA_FBDIV_HIGH,INNO_UPDATE(28U>>8,5,5));
	inno_update(d,INNO_ANALOG,0x04,ANA_FBDIV_LOW,28U);
	inno_update(d,INNO_LVDS,0x08,0xffU,0xfcU);
	inno_update(d,INNO_LVDS,0x0b,LVDS_PLL_POWER_DOWN|LVDS_BANDGAP_POWER_DOWN,0);
	usleep(20000);
	inno_update(d,INNO_ANALOG,0x1e,ANA_PLL_MODE,0);
	inno_update(d,INNO_LVDS,0x00,LVDS_DIG_RESET,0);
	usleep(1);
	inno_update(d,INNO_LVDS,0x00,LVDS_DIG_RESET,LVDS_DIG_RESET);
	inno_update(d,INNO_LVDS,0x01,LVDS_DIG_ENABLE,LVDS_DIG_ENABLE);
	inno_update(d,INNO_LVDS,0x0b,LVDS_LANE_ENABLE,LVDS_ALL_LANES);
}

static int inno_set_mode(phy*lane,phy_mode mode,unsigned submode){
	inno_dsidphy*d=lane?lane->private:NULL;
	(void)submode;
	if(unlikely(!d))RET(EINVAL);
	if(d->powered)RET(EBUSY);
	if(mode!=PHY_MODE_MIPI_DPHY&&mode!=PHY_MODE_LVDS)RET(EINVAL);
	d->mode=mode;
	return 0;
}

static int inno_configure(phy*lane,const void*options){
	inno_dsidphy*d=lane?lane->private:NULL;
	const phy_configure_opts_mipi_dphy*config=options;
	if(unlikely(!d||!config||d->mode!=PHY_MODE_MIPI_DPHY))RET(EINVAL);
	if(d->powered)RET(EBUSY);
	CHKRET(phy_mipi_dphy_config_validate(config));
	if(config->lanes>d->variant->max_lanes||config->hs_clk_rate<80000000ULL||config->hs_clk_rate>d->variant->max_rate)RET(ERANGE);
	d->config=*config;
	return 0;
}

static int inno_power_on(phy*lane){
	inno_dsidphy*d=lane?lane->private:NULL;
	int r;
	if(unlikely(!d||d->mode==PHY_MODE_INVALID))RET(EINVAL);
	if(d->powered)return 0;
	if(d->mode==PHY_MODE_MIPI_DPHY&&!d->config.hs_clk_rate)RET(EINVAL);
	CHKRET(inno_enable_clocks(d));
	inno_update(d,INNO_ANALOG,0x00,ANA_BANDGAP_POWER,0);
	inno_update(d,INNO_ANALOG,0x00,ANA_POWER_WORK,INNO_UPDATE(ANA_POWER_ENABLE,1,0));
	if(d->mode==PHY_MODE_MIPI_DPHY)r=inno_program_mipi(d);
	else inno_program_lvds(d),r=0;
	if(r){
		inno_update(d,INNO_ANALOG,0x00,ANA_POWER_WORK,INNO_UPDATE(ANA_POWER_DISABLE,1,0));
		inno_update(d,INNO_ANALOG,0x00,ANA_BANDGAP_POWER,ANA_BANDGAP_POWER);
		inno_disable_clocks(d);
		return r;
	}
	d->powered=true;
	return 0;
}

static void inno_power_off(phy*lane){
	inno_dsidphy*d=lane?lane->private:NULL;
	if(!d||!d->powered)return;
	inno_update(d,INNO_ANALOG,0x00,ANA_LANE_ENABLE,0);
	inno_update(d,INNO_ANALOG,0x01,ANA_LDO_POWER_DOWN|ANA_PLL_POWER_DOWN,ANA_LDO_POWER_DOWN|ANA_PLL_POWER_DOWN);
	inno_update(d,INNO_ANALOG,0x00,ANA_POWER_WORK,INNO_UPDATE(ANA_POWER_DISABLE,1,0));
	inno_update(d,INNO_ANALOG,0x00,ANA_BANDGAP_POWER,ANA_BANDGAP_POWER);
	inno_update(d,INNO_LVDS,0x0b,LVDS_LANE_ENABLE,0);
	inno_update(d,INNO_LVDS,0x01,LVDS_DIG_ENABLE,0);
	inno_update(d,INNO_LVDS,0x0b,LVDS_PLL_POWER_DOWN|LVDS_BANDGAP_POWER_DOWN,LVDS_PLL_POWER_DOWN|LVDS_BANDGAP_POWER_DOWN);
	d->powered=false;
	inno_disable_clocks(d);
}

static const phy_ops inno_dsidphy_ops={.power_on=inno_power_on,.power_off=inno_power_off,.set_mode=inno_set_mode,.configure=inno_configure};

static void inno_release(inno_dsidphy*d){
	if(!d)return;
	inno_power_off(&d->lane);
	if(d->apb_reset)(void)reset_control_assert(d->apb_reset);
	reset_control_put(d->apb_reset),d->apb_reset=NULL;
	clk_put(d->ref),d->ref=NULL;
	clk_put(d->pclk),d->pclk=NULL;
}

static int inno_dsidphy_probe(device*dev){
	inno_dsidphy*d;
	const inno_dsidphy_variant*variant;
	uint32_t cells;
	int r;
	if(unlikely(!dev||!(d=dev->data)||!dev->of.match||!(variant=dev->of.match->data)||!dev->res||dev->res->length<0x400U))
		RET(ENODEV);
	if(of_read_u32(&dev->of,"#phy-cells",&cells)<0||cells)RET(EINVAL);
	d->dev=dev,d->variant=variant;
	d->base=(uint8_t*)(uintptr_t)dev->res->base;
	d->ref=clk_get(dev,"ref"),d->pclk=clk_get(dev,"pclk");
	if(!d->ref||!d->pclk){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	d->apb_reset=reset_control_get(dev,"apb");
	if(!d->apb_reset){
		r=errno?:EPROBE_DEFER;
		goto fail;
	}
	if((r=clk_prepare_enable(d->pclk))!=0)goto fail;
	r=reset_control_assert(d->apb_reset);
	if(!r){
		usleep(1);
		r=reset_control_deassert(d->apb_reset);
	}
	clk_disable_unprepare(d->pclk);
	if(r)goto fail;
	d->lane=(phy){.dev=dev,.ops=&inno_dsidphy_ops,.private=d};
	d->phys[0]=&d->lane;
	d->provider=(phy_provider){.dev=dev,.phys=d->phys,.count=1,.cells=0};
	if((r=phy_provider_register(&d->provider))!=0)goto fail;
	dev_info(dev,"Innosilicon DSI/LVDS PHY (%s, %u lanes)",variant->name,variant->max_lanes);
	return 0;
fail:
	inno_release(d);
	return r;
}

static int inno_dsidphy_remove(device*dev){
	inno_dsidphy*d=dev?dev->data:NULL;
	int r;
	if(unlikely(!d))RET(EINVAL);
	if(d->provider.registered&&(r=phy_provider_unregister(&d->provider))!=0)return r;
	inno_release(d);
	return 0;
}

static const of_match inno_dsidphy_of_match[]={
	{"rockchip,px30-dsi-dphy",&inno_variant_1g},
	{"rockchip,rk3128-dsi-dphy",&inno_variant_1g},
	{"rockchip,rk3368-dsi-dphy",&inno_variant_1g},
	{"rockchip,rk3506-dsi-dphy",&inno_variant_1_5g},
	{"rockchip,rk3568-dsi-dphy",&inno_variant_2_5g},
	{"rockchip,rv1126-dsi-dphy",&inno_variant_2_5g},
	{NULL,NULL},
};

static driver inno_dsidphy_driver={
	.id="rockchip-inno-dsidphy",
	.name="Rockchip Innosilicon DSI/LVDS PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(inno_dsidphy),
	.probe=inno_dsidphy_probe,
	.remove=inno_dsidphy_remove,
	.of=(of_match*)inno_dsidphy_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(inno_dsidphy_driver);
