/* SPDX-License-Identifier: GPL-2.0 */
/* Rockchip Naneng multi-protocol combo PHY, adapted from Linux mainline. */

#define TAG "rockchip-naneng-combphy"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/kernel.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/soc/phy.h>
#include<kernel/core/regmap.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<platform.h>
#include"combphy.h"

#define HZ_PER_MHZ 1000000UL
#define GENMASK(_high,_low) \
	((uint32_t)BITMASK_SHIFT((_high)-(_low)+1,(_low)))
#define FIELD_PREP(_mask,_value) \
	((((uint32_t)(_value))<<__builtin_ctz((uint32_t)(_mask)))& \
	(uint32_t)(_mask))

#define PHY_NONE        0U
#define PHY_TYPE_SATA   1U
#define PHY_TYPE_PCIE   2U
#define PHY_TYPE_USB3   4U
#define PHY_TYPE_SGMII  8U
#define PHY_TYPE_QSGMII 9U

#define BIT_WRITEABLE_SHIFT 16
#define REF_CLOCK_24MHz (24*HZ_PER_MHZ)
#define REF_CLOCK_25MHz (25*HZ_PER_MHZ)
#define REF_CLOCK_100MHz (100*HZ_PER_MHZ)

/* RK3528 COMBO PHY REG */
#define RK3528_PHYREG5 0x14
#define RK3528_PHYREG5_GATE_TX_PCK_SEL BIT(3)
#define RK3528_PHYREG5_GATE_TX_PCK_DLY_PLL_OFF BIT(3)
#define RK3528_PHYREG6 0x18
#define RK3528_PHYREG6_PLL_KVCO GENMASK(12,10)
#define RK3528_PHYREG6_PLL_KVCO_VALUE 0x2
#define RK3528_PHYREG6_SSC_DIR GENMASK(5,4)
#define RK3528_PHYREG6_SSC_UPWARD 0
#define RK3528_PHYREG6_SSC_DOWNWARD 1

#define RK3528_PHYREG40 0x100
#define RK3528_PHYREG40_SSC_EN BIT(20)
#define RK3528_PHYREG40_SSC_CNT GENMASK(10,0)
#define RK3528_PHYREG40_SSC_CNT_VALUE 0x17d

#define RK3528_PHYREG42 0x108
#define RK3528_PHYREG42_CKDRV_CLK_SEL BIT(29)
#define RK3528_PHYREG42_CKDRV_CLK_PLL 0
#define RK3528_PHYREG42_CKDRV_CLK_CKRCV 1
#define RK3528_PHYREG42_PLL_LPF_R1_ADJ GENMASK(10,7)
#define RK3528_PHYREG42_PLL_LPF_R1_ADJ_VALUE 0x9
#define RK3528_PHYREG42_PLL_CHGPUMP_CUR_ADJ GENMASK(6,4)
#define RK3528_PHYREG42_PLL_CHGPUMP_CUR_ADJ_VALUE 0x7
#define RK3528_PHYREG42_PLL_KVCO_ADJ GENMASK(2,0)
#define RK3528_PHYREG42_PLL_KVCO_ADJ_VALUE 0x0

#define RK3528_PHYREG80 0x200
#define RK3528_PHYREG80_CTLE_EN BIT(17)

#define RK3528_PHYREG81 0x204
#define RK3528_PHYREG81_CDR_PHASE_PATH_GAIN_2X BIT(5)
#define RK3528_PHYREG81_SLEW_RATE_CTRL GENMASK(2,0)
#define RK3528_PHYREG81_SLEW_RATE_CTRL_SLOW 0x7

#define RK3528_PHYREG83 0x20c
#define RK3528_PHYREG83_RX_SQUELCH GENMASK(2,0)
#define RK3528_PHYREG83_RX_SQUELCH_VALUE 0x6

#define RK3528_PHYREG86 0x218
#define RK3528_PHYREG86_RTERM_DET_CLK_EN BIT(14)

/* RK3568 COMBO PHY REG */
#define RK3568_PHYREG6 0x14
#define RK3568_PHYREG6_PLL_DIV_MASK GENMASK(7,6)
#define RK3568_PHYREG6_PLL_DIV_SHIFT 6
#define RK3568_PHYREG6_PLL_DIV_2 1

#define RK3568_PHYREG7 0x18
#define RK3568_PHYREG7_TX_RTERM_MASK GENMASK(7,4)
#define RK3568_PHYREG7_TX_RTERM_SHIFT 4
#define RK3568_PHYREG7_TX_RTERM_50OHM 8
#define RK3568_PHYREG7_RX_RTERM_MASK GENMASK(3,0)
#define RK3568_PHYREG7_RX_RTERM_SHIFT 0
#define RK3568_PHYREG7_RX_RTERM_44OHM 15

#define RK3568_PHYREG8 0x1C
#define RK3568_PHYREG8_SSC_EN BIT(4)

#define RK3568_PHYREG11 0x28
#define RK3568_PHYREG11_SU_TRIM_0_7 0xF0

#define RK3568_PHYREG12 0x2C
#define RK3568_PHYREG12_PLL_LPF_ADJ_VALUE 4

#define RK3568_PHYREG13 0x30
#define RK3568_PHYREG13_RESISTER_MASK GENMASK(5,4)
#define RK3568_PHYREG13_RESISTER_SHIFT 0x4
#define RK3568_PHYREG13_RESISTER_HIGH_Z 3
#define RK3568_PHYREG13_CKRCV_AMP0 BIT(7)

#define RK3568_PHYREG14 0x34
#define RK3568_PHYREG14_CKRCV_AMP1 BIT(0)

#define RK3568_PHYREG15 0x38
#define RK3568_PHYREG15_CTLE_EN BIT(0)
#define RK3568_PHYREG15_SSC_CNT_MASK GENMASK(7,6)
#define RK3568_PHYREG15_SSC_CNT_SHIFT 6
#define RK3568_PHYREG15_SSC_CNT_VALUE 1

#define RK3568_PHYREG16 0x3C
#define RK3568_PHYREG16_SSC_CNT_VALUE 0x5f

#define RK3568_PHYREG18 0x44
#define RK3568_PHYREG18_PLL_LOOP 0x32

#define RK3568_PHYREG30 0x74
#define RK3568_PHYREG30_GATE_TX_PCK_SEL         BIT(7)
#define RK3568_PHYREG30_GATE_TX_PCK_DLY_PLL_OFF BIT(7)

#define RK3568_PHYREG32 0x7C
#define RK3568_PHYREG32_SSC_MASK GENMASK(7,4)
#define RK3568_PHYREG32_SSC_DIR_MASK GENMASK(5,4)
#define RK3568_PHYREG32_SSC_DIR_SHIFT 4
#define RK3568_PHYREG32_SSC_UPWARD 0
#define RK3568_PHYREG32_SSC_DOWNWARD 1
#define RK3568_PHYREG32_SSC_OFFSET_MASK GENMASK(7,6)
#define RK3568_PHYREG32_SSC_OFFSET_SHIFT 6
#define RK3568_PHYREG32_SSC_OFFSET_500PPM 1

#define RK3568_PHYREG33 0x80
#define RK3568_PHYREG33_PLL_KVCO_MASK GENMASK(4,2)
#define RK3568_PHYREG33_PLL_KVCO_SHIFT 2
#define RK3568_PHYREG33_PLL_KVCO_VALUE 2
#define RK3576_PHYREG33_PLL_KVCO_VALUE 4

/* RK3588 COMBO PHY registers */
#define RK3588_PHYREG27 0x6C
#define RK3588_PHYREG27_RX_TRIM 0x4C

/* RK3576 COMBO PHY registers */
#define RK3576_PHYREG10 0x24
#define RK3576_PHYREG10_SSC_PCM_MASK GENMASK(3,0)
#define RK3576_PHYREG10_SSC_PCM_3500PPM 7

#define RK3576_PHYREG17 0x40

#define RK3576_PHYREG21 0x50
#define RK3576_PHYREG21_RX_SQUELCH_VAL 0x0D

#define RK3576_PHYREG30 0x74

static void rockchip_combphy_updatel(struct rockchip_combphy_priv*priv,uint32_t mask,uint32_t value,unsigned reg){
	uint32_t old;
	if(
		unlikely(
			!priv||reg>priv->mmio_length||
			sizeof(uint32_t)>priv->mmio_length-reg
		)
	){
		if(priv)
			dev_err(priv->dev,"MMIO register 0x%x is outside PHY resource",reg);
		return;
	}
	old=mmio_read32(priv->mmio+reg);
	mmio_write32(priv->mmio+reg,(old&~mask)|(value&mask));
}

static int rockchip_combphy_param_write(regmap*base,const struct combphy_reg*reg,bool enable){
	uint32_t mask,value;
	if(unlikely(!base||!reg||reg->bitstart>reg->bitend||reg->bitend>=BIT_WRITEABLE_SHIFT))return EINVAL;
	mask=GENMASK(reg->bitend,reg->bitstart);
	value=(enable?reg->enable:reg->disable)<<reg->bitstart;
	return regmap_write(base,reg->offset,(mask<<BIT_WRITEABLE_SHIFT)|(value&mask));
}

#define readl(_address) mmio_read32((void*)(_address))
#define writel(_value,_address) \
	mmio_write32((void*)(_address),(uint32_t)(_value))

#define ROCKCHIP_COMBPHY_CONTROLLER_CONTEXT
#include"../rockchip-naneng-combphy-data.h"
#undef ROCKCHIP_COMBPHY_CONTROLLER_CONTEXT

#undef writel
#undef readl

static int rockchip_combphy_enable_clocks(struct rockchip_combphy_priv*priv){
	unsigned i;
	int r;
	for(i=0;i<priv->num_clks;i++){
		if((r=clk_prepare_enable(priv->clks[i]))!=0){
			while(i)
				clk_disable_unprepare(priv->clks[--i]);
			return r;
		}
	}
	return 0;
}

static void rockchip_combphy_disable_clocks(struct rockchip_combphy_priv*priv){
	for(unsigned i=priv->num_clks;i;i--)
		clk_disable_unprepare(priv->clks[i-1]);
}

static int rockchip_combphy_ready(struct rockchip_combphy_priv*priv,uint32_t*ready){
	const struct combphy_reg*status=&priv->cfg->grfcfg->pipe_phy_status;
	uint32_t mask,value;
	int r;
	if(unlikely(status->bitstart>status->bitend||status->bitend>=32))return EINVAL;
	if((r=regmap_read(priv->phy_grf,status->offset,&value))!=0)return r;
	mask=GENMASK(status->bitend,status->bitstart);
	*ready=(value&mask)>>status->bitstart;
	return 0;
}

static int rockchip_combphy_init(phy*lane){
	struct rockchip_combphy_priv*priv=lane?lane->private:NULL;
	const struct combphy_reg*status;
	uint32_t ready=0;
	int r;
	if(unlikely(!priv||!priv->cfg||priv->type==PHY_NONE))return EINVAL;
	if((r=rockchip_combphy_enable_clocks(priv))!=0){
		dev_err(priv->dev,"failed to enable PHY clocks");
		return r;
	}
	switch(priv->type){
	case PHY_TYPE_PCIE:
	case PHY_TYPE_USB3:
	case PHY_TYPE_SATA:
	case PHY_TYPE_SGMII:
	case PHY_TYPE_QSGMII:
		if(priv->cfg->combphy_cfg)r=priv->cfg->combphy_cfg(priv);
		else r=ENOTSUP;
		if(r<0)r=-r;
		break;
	default:
		r=EINVAL;
		break;
	}
	if(r){
		dev_err(priv->dev,"failed to configure PHY type 0x%x",priv->type);
		goto fail_clocks;
	}
	if((r=reset_control_deassert(priv->phy_rst))!=0)goto fail_clocks;
	if(priv->type==PHY_TYPE_USB3){
		status=&priv->cfg->grfcfg->pipe_phy_status;
		for(unsigned elapsed=0;elapsed<=1000;elapsed+=10){
			if((r=rockchip_combphy_ready(priv,&ready))!=0)goto fail_reset;
			if(ready==status->enable)break;
			if(elapsed==1000){
				dev_warn(priv->dev,"timed out waiting for USB3 PHY ready");
				break;
			}
			usleep(10);
		}
	}
	priv->initialized=true;
	return 0;

fail_reset:
	(void)reset_control_assert(priv->phy_rst);
fail_clocks:
	rockchip_combphy_disable_clocks(priv);
	return r;
}

static void rockchip_combphy_exit(phy*lane){
	struct rockchip_combphy_priv*priv=lane?lane->private:NULL;
	if(!priv||!priv->initialized)return;
	rockchip_combphy_disable_clocks(priv);
	(void)reset_control_assert(priv->phy_rst);
	priv->initialized=false;
}

static int rockchip_combphy_power_on(phy*lane){
	struct rockchip_combphy_priv*priv=lane?lane->private:NULL;
	if(!priv)return EINVAL;
	if(priv->supply)return regulator_enable(priv->supply);
	return 0;
}

static void rockchip_combphy_power_off(phy*lane){
	struct rockchip_combphy_priv*priv=lane?lane->private:NULL;
	if(priv&&priv->supply)(void)regulator_disable(priv->supply);
}

const phy_ops rockchip_combphy_ops={
	.init=rockchip_combphy_init,
	.exit=rockchip_combphy_exit,
	.power_on=rockchip_combphy_power_on,
	.power_off=rockchip_combphy_power_off,
};

phy*rockchip_combphy_xlate(phy_provider*provider,const uint32_t*args,unsigned count){
	struct rockchip_combphy_priv*priv;
	uint32_t type;
	if(unlikely(!provider||!provider->phys||!provider->phys[0]||!args||count!=1)){
		SETERR(EINVAL);
		return NULL;
	}
	priv=provider->phys[0]->private;
	type=args[0];
	switch(type){
	case PHY_TYPE_PCIE:
	case PHY_TYPE_USB3:
	case PHY_TYPE_SATA:
	case PHY_TYPE_SGMII:
	case PHY_TYPE_QSGMII:
		break;
	default:
		SETERR(EINVAL);
		return NULL;
	}
	if(priv->type!=PHY_NONE&&priv->type!=type)
		dev_warn(priv->dev,"PHY type %u overwrites previous type %u",(unsigned)type,(unsigned)priv->type);
	priv->type=(u8)type;
	return &priv->lane;
}

size_t rockchip_combphy_minimum_size(const struct rockchip_combphy_cfg*cfg){
	if(cfg==&rk3528_combphy_cfgs)return RK3528_PHYREG86+sizeof(uint32_t);
	return RK3568_PHYREG33+sizeof(uint32_t);
}

const of_match rockchip_combphy_of_match[]={
	{"rockchip,rk3528-naneng-combphy",&rk3528_combphy_cfgs},
	{"rockchip,rk3562-naneng-combphy",&rk3562_combphy_cfgs},
	{"rockchip,rk3568-naneng-combphy",&rk3568_combphy_cfgs},
	{"rockchip,rk3576-naneng-combphy",&rk3576_combphy_cfgs},
	{"rockchip,rk3588-naneng-combphy",&rk3588_combphy_cfgs},
	{NULL,NULL},
};
