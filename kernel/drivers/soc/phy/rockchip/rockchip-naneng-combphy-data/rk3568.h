/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_NANENG_COMBPHY_DATA_RK3568_H
#define KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_NANENG_COMBPHY_DATA_RK3568_H

#ifndef ROCKCHIP_COMBPHY_CONTROLLER_CONTEXT
#include"../rockchip-naneng-combphy/combphy-hardware.h"
#endif

static int rk3568_combphy_cfg(struct rockchip_combphy_priv *priv)
{
	const struct rockchip_combphy_grfcfg *cfg=priv->cfg->grfcfg;
	unsigned long rate;
	u32 val;

	switch(priv->type){
	case PHY_TYPE_PCIE:
		val=RK3568_PHYREG32_SSC_DOWNWARD<<RK3568_PHYREG32_SSC_DIR_SHIFT;
		rockchip_combphy_updatel(priv,RK3568_PHYREG32_SSC_MASK,val,RK3568_PHYREG32);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->con0_for_pcie,true);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->con1_for_pcie,true);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->con2_for_pcie,true);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->con3_for_pcie,true);
		break;
	case PHY_TYPE_USB3:
		val=RK3568_PHYREG32_SSC_DOWNWARD<<RK3568_PHYREG32_SSC_DIR_SHIFT;
		rockchip_combphy_updatel(priv,RK3568_PHYREG32_SSC_MASK,val,RK3568_PHYREG32);
		val=readl(priv->mmio+RK3568_PHYREG15);
		val|=RK3568_PHYREG15_CTLE_EN;
		writel(val,priv->mmio+RK3568_PHYREG15);
		val=RK3568_PHYREG33_PLL_KVCO_VALUE<<RK3568_PHYREG33_PLL_KVCO_SHIFT;
		rockchip_combphy_updatel(priv,RK3568_PHYREG33_PLL_KVCO_MASK,val,RK3568_PHYREG33);
		writel(RK3568_PHYREG12_PLL_LPF_ADJ_VALUE,priv->mmio+RK3568_PHYREG12);
		val=RK3568_PHYREG6_PLL_DIV_2<<RK3568_PHYREG6_PLL_DIV_SHIFT;
		rockchip_combphy_updatel(priv,RK3568_PHYREG6_PLL_DIV_MASK,val,RK3568_PHYREG6);
		writel(RK3568_PHYREG18_PLL_LOOP,priv->mmio+RK3568_PHYREG18);
		writel(RK3568_PHYREG11_SU_TRIM_0_7,priv->mmio+RK3568_PHYREG11);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->pipe_sel_usb,true);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->pipe_txcomp_sel,false);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->pipe_txelec_sel,false);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->usb_mode_set,true);
		switch(priv->id){
		case 0:
			rockchip_combphy_param_write(priv->pipe_grf,&cfg->u3otg0_port_en,true);
			break;
		case 1:
			rockchip_combphy_param_write(priv->pipe_grf,&cfg->u3otg1_port_en,true);
			break;
		}
		break;
	case PHY_TYPE_SATA:
		val=readl(priv->mmio+RK3568_PHYREG15);
		val|=RK3568_PHYREG15_CTLE_EN;
		writel(val,priv->mmio+RK3568_PHYREG15);
		val=RK3568_PHYREG7_TX_RTERM_50OHM<<RK3568_PHYREG7_TX_RTERM_SHIFT;
		val|=RK3568_PHYREG7_RX_RTERM_44OHM<<RK3568_PHYREG7_RX_RTERM_SHIFT;
		writel(val,priv->mmio+RK3568_PHYREG7);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->con0_for_sata,true);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->con1_for_sata,true);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->con2_for_sata,true);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->con3_for_sata,true);
		rockchip_combphy_param_write(priv->pipe_grf,&cfg->pipe_con0_for_sata,true);
		break;
	case PHY_TYPE_SGMII:
		rockchip_combphy_param_write(priv->pipe_grf,&cfg->pipe_xpcs_phy_ready,true);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->pipe_phymode_sel,true);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->pipe_sel_qsgmii,true);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->sgmii_mode_set,true);
		break;
	case PHY_TYPE_QSGMII:
		rockchip_combphy_param_write(priv->pipe_grf,&cfg->pipe_xpcs_phy_ready,true);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->pipe_phymode_sel,true);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->pipe_rate_sel,true);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->pipe_sel_qsgmii,true);
		rockchip_combphy_param_write(priv->phy_grf,&cfg->qsgmii_mode_set,true);
		break;
	default:
		dev_err(priv->dev,"incompatible PHY type");
		return EINVAL;
	}

	rate=clk_get_rate(priv->refclk);
	switch(rate){
	case REF_CLOCK_24MHz:
		if(priv->type==PHY_TYPE_USB3||priv->type==PHY_TYPE_SATA){
			val=RK3568_PHYREG15_SSC_CNT_VALUE<<RK3568_PHYREG15_SSC_CNT_SHIFT;
			rockchip_combphy_updatel(priv,RK3568_PHYREG15_SSC_CNT_MASK,val,RK3568_PHYREG15);
			writel(RK3568_PHYREG16_SSC_CNT_VALUE,priv->mmio+RK3568_PHYREG16);
		}
		break;
	case REF_CLOCK_25MHz:
		rockchip_combphy_param_write(priv->phy_grf,&cfg->pipe_clk_25m,true);
		break;
	case REF_CLOCK_100MHz:
		rockchip_combphy_param_write(priv->phy_grf,&cfg->pipe_clk_100m,true);
		if(priv->type==PHY_TYPE_PCIE){
			val=RK3568_PHYREG33_PLL_KVCO_VALUE<<RK3568_PHYREG33_PLL_KVCO_SHIFT;
			rockchip_combphy_updatel(priv,RK3568_PHYREG33_PLL_KVCO_MASK,val,RK3568_PHYREG33);
			writel(RK3568_PHYREG12_PLL_LPF_ADJ_VALUE,priv->mmio+RK3568_PHYREG12);
			val=RK3568_PHYREG6_PLL_DIV_2<<RK3568_PHYREG6_PLL_DIV_SHIFT;
			rockchip_combphy_updatel(priv,RK3568_PHYREG6_PLL_DIV_MASK,val,RK3568_PHYREG6);
			writel(RK3568_PHYREG18_PLL_LOOP,priv->mmio+RK3568_PHYREG18);
			writel(RK3568_PHYREG11_SU_TRIM_0_7,priv->mmio+RK3568_PHYREG11);
		}else if(priv->type==PHY_TYPE_SATA){
			val=RK3568_PHYREG32_SSC_DOWNWARD<<RK3568_PHYREG32_SSC_DIR_SHIFT;
			val|=RK3568_PHYREG32_SSC_OFFSET_500PPM<<RK3568_PHYREG32_SSC_OFFSET_SHIFT;
			rockchip_combphy_updatel(priv,RK3568_PHYREG32_SSC_MASK,val,RK3568_PHYREG32);
		}
		break;
	default:
		dev_err(priv->dev,"unsupported rate: %lu",rate);
		return EINVAL;
	}

	if(priv->ext_refclk){
		rockchip_combphy_param_write(priv->phy_grf,&cfg->pipe_clk_ext,true);
		if(priv->type==PHY_TYPE_PCIE&&rate==REF_CLOCK_100MHz){
			val=RK3568_PHYREG13_RESISTER_HIGH_Z<<RK3568_PHYREG13_RESISTER_SHIFT;
			val|=RK3568_PHYREG13_CKRCV_AMP0;
			rockchip_combphy_updatel(priv,RK3568_PHYREG13_RESISTER_MASK,val,RK3568_PHYREG13);
			val=readl(priv->mmio+RK3568_PHYREG14);
			val|=RK3568_PHYREG14_CKRCV_AMP1;
			writel(val,priv->mmio+RK3568_PHYREG14);
		}
	}
	if(priv->enable_ssc){
		val=readl(priv->mmio+RK3568_PHYREG8);
		val|=RK3568_PHYREG8_SSC_EN;
		writel(val,priv->mmio+RK3568_PHYREG8);
	}
	return 0;
}

static const struct rockchip_combphy_grfcfg rk3568_combphy_grfcfgs={
	.pcie_mode_set={0x0000,5,0,0x00,0x11},
	.usb_mode_set={0x0000,5,0,0x00,0x04},
	.sgmii_mode_set={0x0000,5,0,0x00,0x01},
	.qsgmii_mode_set={0x0000,5,0,0x00,0x21},
	.pipe_rxterm_set={0x0000,12,12,0x00,0x01},
	.pipe_txelec_set={0x0004,1,1,0x00,0x01},
	.pipe_txcomp_set={0x0004,4,4,0x00,0x01},
	.pipe_clk_25m={0x0004,14,13,0x00,0x01},
	.pipe_clk_100m={0x0004,14,13,0x00,0x02},
	.pipe_phymode_sel={0x0008,1,1,0x00,0x01},
	.pipe_rate_sel={0x0008,2,2,0x00,0x01},
	.pipe_rxterm_sel={0x0008,8,8,0x00,0x01},
	.pipe_txelec_sel={0x0008,12,12,0x00,0x01},
	.pipe_txcomp_sel={0x0008,15,15,0x00,0x01},
	.pipe_clk_ext={0x000c,9,8,0x02,0x01},
	.pipe_sel_usb={0x000c,14,13,0x00,0x01},
	.pipe_sel_qsgmii={0x000c,15,13,0x00,0x07},
	.pipe_phy_status={0x0034,6,6,0x01,0x00},
	.con0_for_pcie={0x0000,15,0,0x00,0x1000},
	.con1_for_pcie={0x0004,15,0,0x00,0x0000},
	.con2_for_pcie={0x0008,15,0,0x00,0x0101},
	.con3_for_pcie={0x000c,15,0,0x00,0x0200},
	.con0_for_sata={0x0000,15,0,0x00,0x0119},
	.con1_for_sata={0x0004,15,0,0x00,0x0040},
	.con2_for_sata={0x0008,15,0,0x00,0x80c3},
	.con3_for_sata={0x000c,15,0,0x00,0x4407},
	.pipe_con0_for_sata={0x0000,15,0,0x00,0x2220},
	.pipe_xpcs_phy_ready={0x0040,2,2,0x00,0x01},
	.u3otg0_port_en={0x0104,15,0,0x0181,0x1100},
	.u3otg1_port_en={0x0144,15,0,0x0181,0x1100},
};

static const struct rockchip_combphy_cfg rk3568_combphy_cfgs={
	.num_phys=3,
	.phy_ids={0xfe820000,0xfe830000,0xfe840000},
	.grfcfg=&rk3568_combphy_grfcfgs,
	.combphy_cfg=rk3568_combphy_cfg,
};

#endif
