/* SPDX-License-Identifier: LGPL-3.0-or-later */
/* Synopsys DesignWare Cores Mobile Storage Host Controller variants. */

#include "dwcmshc.h"

#include <errno.h>
#include <kernel/core/of.h>
#include <kernel/core/regmap.h>

#define DWCMSHC_HOST_CTRL3 0x08U
#define DWCMSHC_EMMC_CONTROL 0x2cU
#define DWCMSHC_EMMC_ATCTRL 0x40U
#define DWCMSHC_CARD_IS_EMMC BIT(0)
#define DWCMSHC_MISC_CON 0x81cU
#define DWCMSHC_MISC_INTCLK BIT(1)

#define DWCMSHC_PHY_BASE 0x300U
#define PHY_CNFG (DWCMSHC_PHY_BASE+0x00U)
#define PHY_CMDPAD (DWCMSHC_PHY_BASE+0x04U)
#define PHY_DATAPAD (DWCMSHC_PHY_BASE+0x06U)
#define PHY_CLKPAD (DWCMSHC_PHY_BASE+0x08U)
#define PHY_STBPAD (DWCMSHC_PHY_BASE+0x0aU)
#define PHY_RSTNPAD (DWCMSHC_PHY_BASE+0x0cU)
#define PHY_SDCLKDL_CNFG (DWCMSHC_PHY_BASE+0x1dU)
#define PHY_SDCLKDL_DC (DWCMSHC_PHY_BASE+0x1eU)
#define PHY_SMPLDL (DWCMSHC_PHY_BASE+0x20U)
#define PHY_DLL_CTRL (DWCMSHC_PHY_BASE+0x24U)
#define PHY_CNFG_RSTN BIT(0)
#define PHY_CNFG_PWRGOOD BIT(1)
#define PHY_PAD_RXSEL_1V8 1U
#define PHY_PAD_RXSEL_3V3 2U
#define PHY_PAD_PULLUP (1U<<3)
#define PHY_PAD_PULLDOWN (2U<<3)
#define PHY_PAD_SLEW_P(v) ((uint32_t)(v)<<5)
#define PHY_PAD_SLEW_N(v) ((uint32_t)(v)<<9)
#define PHY_CNFG_PAD_SP(v) ((uint32_t)(v)<<16)
#define PHY_CNFG_PAD_SN(v) ((uint32_t)(v)<<20)
#define PHY_SDCLKDL_UPDATE BIT(4)
#define PHY_SDCLKDL_EXTDLY BIT(0)
#define PHY_SMPLDL_EXTDLY BIT(0)
#define PHY_SMPLDL_BYPASS BIT(1)
#define PHY_DLL_ENABLE BIT(0)

#define CV18XX_MSHC_CTRL 0x00U
#define CV18XX_EMMC_FUNC BIT(0)
#define CV18XX_LATENCY_1T BIT(1)
#define CV18XX_PHY_TX_RX_DLY 0x40U
#define CV18XX_PHY_CONFIG 0x4cU
#define CV18XX_PHY_TX_BPS BIT(0)

#define HPE_SCGSYNCDIS BIT(18)
#define EIC7700_CLOCK_STABLE (BIT(28)|BIT(16)|BIT(8)|BIT(0))
#define EIC7700_VOLTAGE_STABLE BIT(0)
#define K230_SD0_CTRL 0x00U
#define K230_SD0_VOLT_STABLE BIT(4)
#define K230_SD0_WRITE_PROT BIT(6)
#define K230_SD1_CTRL 0x08U
#define K230_SD1_VOLT_STABLE BIT(0)
#define K230_SD1_WRITE_PROT BIT(2)

static void dwc_phy_basic(dwcmshc *d,bool sg2042)
{
	uint32_t rx=d->fixed_1v8?PHY_PAD_RXSEL_1V8:PHY_PAD_RXSEL_3V3;
	uint32_t slew_n=sg2042?2U:3U;
	uint32_t value;

	value=PHY_CNFG_PAD_SP(sg2042?9U:12U)|PHY_CNFG_PAD_SN(sg2042?8U:12U);
	if(sg2042)value|=PHY_CNFG_PWRGOOD;
	dwc_write32(d,PHY_CNFG,value);
	value=rx|PHY_PAD_PULLUP|PHY_PAD_SLEW_P(3)|PHY_PAD_SLEW_N(slew_n);
	dwc_write16(d,PHY_CMDPAD,(uint16_t)value);
	dwc_write16(d,PHY_DATAPAD,(uint16_t)value);
	dwc_write16(d,PHY_RSTNPAD,(uint16_t)value);
	value=rx|PHY_PAD_SLEW_P(3)|PHY_PAD_SLEW_N(slew_n);
	dwc_write16(d,PHY_CLKPAD,(uint16_t)value);
	value=rx|PHY_PAD_PULLDOWN|PHY_PAD_SLEW_P(3)|PHY_PAD_SLEW_N(slew_n);
	dwc_write16(d,PHY_STBPAD,(uint16_t)value);
	dwc_write8(d,PHY_SDCLKDL_CNFG,PHY_SDCLKDL_UPDATE|(sg2042?PHY_SDCLKDL_EXTDLY:0));
	dwc_write8(d,PHY_SDCLKDL_DC,sg2042?10U:0x32U);
	dwc_write8(d,PHY_SDCLKDL_CNFG,sg2042?PHY_SDCLKDL_EXTDLY:0);
	dwc_write8(d,PHY_SMPLDL,sg2042?PHY_SMPLDL_BYPASS:PHY_SMPLDL_EXTDLY);
	dwc_write32(d,PHY_CNFG,dwc_read32(d,PHY_CNFG)|PHY_CNFG_RSTN);
	if(!sg2042)dwc_write8(d,PHY_DLL_CTRL,PHY_DLL_ENABLE);
}

void dwc_variant_after_reset(dwcmshc *d)
{
	uint32_t value;

	if(d->cfg->rockchip){
		dwc_write32(d,DWCMSHC_MISC_CON,dwc_read32(d,DWCMSHC_MISC_CON)|DWCMSHC_MISC_INTCLK);
		return;
	}
	switch(d->cfg->type){
	case DWCMSHC_CV18XX:
		value=dwc_read32(d,d->vendor_area1+CV18XX_MSHC_CTRL);
		if(dwc_dt_bool(d->host.dev,"non-removable"))value|=CV18XX_EMMC_FUNC;
		value|=CV18XX_LATENCY_1T;
		dwc_write32(d,d->vendor_area1+CV18XX_MSHC_CTRL,value);
		dwc_write32(d,d->vendor_area1+CV18XX_PHY_CONFIG,dwc_read32(d,d->vendor_area1+CV18XX_PHY_CONFIG)|CV18XX_PHY_TX_BPS);
		dwc_write32(d,d->vendor_area1+CV18XX_PHY_TX_RX_DLY,(1U<<8)|(1U<<24));
		break;
	case DWCMSHC_TH1520:
		dwc_phy_basic(d,false);
		break;
	case DWCMSHC_SG2042:
		dwc_phy_basic(d,true);
		break;
	case DWCMSHC_EIC7700:
	case DWCMSHC_K230_EMMC:
		dwc_phy_basic(d,false);
		break;
	case DWCMSHC_K230_SDIO:
		dwc_write32(d,d->vendor_area1+DWCMSHC_HOST_CTRL3,0);
		break;
	case DWCMSHC_HPE_GSC:
		value=dwc_read32(d,d->vendor_area1+DWCMSHC_HOST_CTRL3);
		dwc_write32(d,d->vendor_area1+DWCMSHC_HOST_CTRL3,value&~BIT(0));
		dwc_write32(d,d->vendor_area1+DWCMSHC_EMMC_ATCTRL,BIT(0)|BIT(2)|BIT(16)|(3U<<17)|(3U<<19)|(2U<<24));
		dwc_write16(d,d->vendor_area1+DWCMSHC_EMMC_CONTROL,dwc_read16(d,d->vendor_area1+DWCMSHC_EMMC_CONTROL)|DWCMSHC_CARD_IS_EMMC);
		break;
	default:
		break;
	}
}

int dwc_variant_syscon(dwcmshc *d)
{
	of_phandle_args args;
	regmap *map;
	uint32_t value;
	unsigned reg;
	uint32_t bits;
	int r;

	if(d->cfg->type==DWCMSHC_HPE_GSC){
		if((r=of_parse_phandle_with_fixed_args(&d->host.dev->of,"hpe,gxp-sysreg",1,0,&args)))return r;
		map=syscon_node_to_regmap(&args.node);
		if(!map)return errno?:EPROBE_DEFER;
		return regmap_update_bits(map,args.args[0],HPE_SCGSYNCDIS,HPE_SCGSYNCDIS);
	}
	if(d->cfg->type==DWCMSHC_EIC7700){
		if((r=of_parse_phandle_with_fixed_args(&d->host.dev->of,"eswin,hsp-sp-csr",2,0,&args)))return r;
		map=syscon_node_to_regmap(&args.node);
		if(!map)return errno?:EPROBE_DEFER;
		if((r=regmap_write(map,args.args[0],EIC7700_CLOCK_STABLE)))return r;
		return regmap_write(map,args.args[1],EIC7700_VOLTAGE_STABLE);
	}
	if(d->cfg->type!=DWCMSHC_K230_EMMC&&d->cfg->type!=DWCMSHC_K230_SDIO)return 0;
	map=syscon_regmap_lookup_by_phandle(d->host.dev,"canaan,usb-phy");
	if(!map)return errno?:EPROBE_DEFER;
	reg=d->cfg->type==DWCMSHC_K230_EMMC?K230_SD0_CTRL:K230_SD1_CTRL;
	bits=d->cfg->type==DWCMSHC_K230_EMMC?K230_SD0_VOLT_STABLE|K230_SD0_WRITE_PROT:K230_SD1_VOLT_STABLE|K230_SD1_WRITE_PROT;
	if((r=regmap_read(map,reg,&value)))return r;
	return regmap_write(map,reg,value|bits);
}
