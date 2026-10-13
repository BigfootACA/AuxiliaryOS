/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_NANENG_COMBPHY_DATA_RK3528_RK3562_H
#define KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_NANENG_COMBPHY_DATA_RK3528_RK3562_H

#ifndef ROCKCHIP_COMBPHY_CONTROLLER_CONTEXT
#include"../rockchip-naneng-combphy/combphy-hardware.h"
#endif

static int rk3528_combphy_cfg(struct rockchip_combphy_priv *priv)
{
	const struct rockchip_combphy_grfcfg *cfg = priv->cfg->grfcfg;
	unsigned long rate;
	u32 mask;
	u32 val;

	/* Set SSC downward spread spectrum */
	val = FIELD_PREP(RK3528_PHYREG6_SSC_DIR, RK3528_PHYREG6_SSC_DOWNWARD);
	rockchip_combphy_updatel(priv, RK3528_PHYREG6_SSC_DIR, val, RK3528_PHYREG6);

	switch (priv->type) {
	case PHY_TYPE_PCIE:
		rockchip_combphy_param_write(priv->phy_grf, &cfg->con0_for_pcie, true);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->con1_for_pcie, true);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->con2_for_pcie, true);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->con3_for_pcie, true);
		break;
	case PHY_TYPE_USB3:
		/* Enable adaptive CTLE for USB3.0 Rx */
		rockchip_combphy_updatel(priv, RK3528_PHYREG80_CTLE_EN, RK3528_PHYREG80_CTLE_EN, RK3528_PHYREG80);

		/* Set slow slew rate control for PI */
		val = FIELD_PREP(RK3528_PHYREG81_SLEW_RATE_CTRL, RK3528_PHYREG81_SLEW_RATE_CTRL_SLOW);
		rockchip_combphy_updatel(priv, RK3528_PHYREG81_SLEW_RATE_CTRL, val, RK3528_PHYREG81);

		/* Set CDR phase path with 2x gain */
		rockchip_combphy_updatel(priv, RK3528_PHYREG81_CDR_PHASE_PATH_GAIN_2X, RK3528_PHYREG81_CDR_PHASE_PATH_GAIN_2X, RK3528_PHYREG81);

		/* Set Rx squelch input filler bandwidth */
		val = FIELD_PREP(RK3528_PHYREG83_RX_SQUELCH, RK3528_PHYREG83_RX_SQUELCH_VALUE);
		rockchip_combphy_updatel(priv, RK3528_PHYREG83_RX_SQUELCH, val, RK3528_PHYREG83);

		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_txcomp_sel, false);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_txelec_sel, false);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->usb_mode_set, true);
		rockchip_combphy_param_write(priv->pipe_grf, &cfg->u3otg0_port_en, true);
		break;
	default:
		dev_err(priv->dev, "incompatible PHY type\n");
		return -EINVAL;
	}

	rate = clk_get_rate(priv->refclk);

	switch (rate) {
	case REF_CLOCK_24MHz:
		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_clk_24m, true);
		if (priv->type == PHY_TYPE_USB3) {
			/* Set ssc_cnt[10:0]=00101111101 & 31.5KHz */
			val = FIELD_PREP(RK3528_PHYREG40_SSC_CNT, RK3528_PHYREG40_SSC_CNT_VALUE);
			rockchip_combphy_updatel(priv, RK3528_PHYREG40_SSC_CNT, val, RK3528_PHYREG40);
		} else if (priv->type == PHY_TYPE_PCIE) {
			/* tx_trim[14]=1, Enable the counting clock of the rterm detect */
			rockchip_combphy_updatel(priv, RK3528_PHYREG86_RTERM_DET_CLK_EN, RK3528_PHYREG86_RTERM_DET_CLK_EN, RK3528_PHYREG86);
		}
		break;
	case REF_CLOCK_100MHz:
		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_clk_100m, true);
		if (priv->type == PHY_TYPE_PCIE) {
			/* Gate_tx_pck_sel length select for L1ss support */
			rockchip_combphy_updatel(priv, RK3528_PHYREG5_GATE_TX_PCK_SEL, RK3528_PHYREG5_GATE_TX_PCK_DLY_PLL_OFF, RK3528_PHYREG5);

			/* PLL KVCO tuning fine */
			val = FIELD_PREP(RK3528_PHYREG6_PLL_KVCO, RK3528_PHYREG6_PLL_KVCO_VALUE);
			rockchip_combphy_updatel(priv, RK3528_PHYREG6_PLL_KVCO, val, RK3528_PHYREG6);

			/* su_trim[6:4]=111, [10:7]=1001, [2:0]=000, swing 650mv */
			writel(0x570804f0, priv->mmio + RK3528_PHYREG42);
		}
		break;
	default:
		dev_err(priv->dev, "Unsupported rate: %lu\n", rate);
		return -EINVAL;
	}

	if (priv->ext_refclk) {
		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_clk_ext, true);

		if (priv->type == PHY_TYPE_PCIE && rate == REF_CLOCK_100MHz) {
			val = FIELD_PREP(RK3528_PHYREG42_CKDRV_CLK_SEL, RK3528_PHYREG42_CKDRV_CLK_CKRCV);
			val |= FIELD_PREP(RK3528_PHYREG42_PLL_LPF_R1_ADJ, RK3528_PHYREG42_PLL_LPF_R1_ADJ_VALUE);
			val |= FIELD_PREP(RK3528_PHYREG42_PLL_CHGPUMP_CUR_ADJ, RK3528_PHYREG42_PLL_CHGPUMP_CUR_ADJ_VALUE);
			val |= FIELD_PREP(RK3528_PHYREG42_PLL_KVCO_ADJ, RK3528_PHYREG42_PLL_KVCO_ADJ_VALUE);
			mask = RK3528_PHYREG42_CKDRV_CLK_SEL | RK3528_PHYREG42_PLL_LPF_R1_ADJ |
			RK3528_PHYREG42_PLL_CHGPUMP_CUR_ADJ | RK3528_PHYREG42_PLL_KVCO_ADJ;
			rockchip_combphy_updatel(priv, mask, val, RK3528_PHYREG42);

			val = FIELD_PREP(RK3528_PHYREG6_PLL_KVCO, RK3528_PHYREG6_PLL_KVCO_VALUE);
			rockchip_combphy_updatel(priv, RK3528_PHYREG6_PLL_KVCO, val, RK3528_PHYREG6);
		}
	}

	if (priv->type == PHY_TYPE_PCIE && priv->enable_ssc)
		rockchip_combphy_updatel(priv, RK3528_PHYREG40_SSC_EN, RK3528_PHYREG40_SSC_EN, RK3528_PHYREG40);

	return 0;
}

static const struct rockchip_combphy_grfcfg rk3528_combphy_grfcfgs = {
	/* pipe-phy-grf */
	.pcie_mode_set  = { 0x0000, 5, 0, 0x00, 0x11 },
	.usb_mode_set  = { 0x0000, 5, 0, 0x00, 0x04 },
	.pipe_rxterm_set = { 0x0000, 12, 12, 0x00, 0x01 },
	.pipe_txelec_set = { 0x0004, 1, 1, 0x00, 0x01 },
	.pipe_txcomp_set = { 0x0004, 4, 4, 0x00, 0x01 },
	.pipe_clk_24m  = { 0x0004, 14, 13, 0x00, 0x00 },
	.pipe_clk_100m  = { 0x0004, 14, 13, 0x00, 0x02 },
	.pipe_rxterm_sel = { 0x0008, 8, 8, 0x00, 0x01 },
	.pipe_txelec_sel = { 0x0008, 12, 12, 0x00, 0x01 },
	.pipe_txcomp_sel = { 0x0008, 15, 15, 0x00, 0x01 },
	.pipe_clk_ext  = { 0x000c, 9, 8, 0x02, 0x01 },
	.pipe_phy_status = { 0x0034, 6, 6, 0x01, 0x00 },
	.con0_for_pcie  = { 0x0000, 15, 0, 0x00, 0x110 },
	.con1_for_pcie  = { 0x0004, 15, 0, 0x00, 0x00 },
	.con2_for_pcie  = { 0x0008, 15, 0, 0x00, 0x101 },
	.con3_for_pcie  = { 0x000c, 15, 0, 0x00, 0x0200 },
	/* pipe-grf */
	.u3otg0_port_en  = { 0x0044, 15, 0, 0x0181, 0x1100 },
};

static const struct rockchip_combphy_cfg rk3528_combphy_cfgs = {
	.num_phys = 1,
	.phy_ids = {
		0xffdc0000,
	},
	.grfcfg  = &rk3528_combphy_grfcfgs,
	.combphy_cfg = rk3528_combphy_cfg,
};

static int rk3562_combphy_cfg(struct rockchip_combphy_priv *priv)
{
	const struct rockchip_combphy_grfcfg *cfg = priv->cfg->grfcfg;
	unsigned long rate;
	u32 val;

	switch (priv->type) {
	case PHY_TYPE_PCIE:
		/* Set SSC downward spread spectrum */
		val = RK3568_PHYREG32_SSC_DOWNWARD << RK3568_PHYREG32_SSC_DIR_SHIFT;
		rockchip_combphy_updatel(priv, RK3568_PHYREG32_SSC_MASK, val, RK3568_PHYREG32);

		rockchip_combphy_param_write(priv->phy_grf, &cfg->con0_for_pcie, true);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->con1_for_pcie, true);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->con2_for_pcie, true);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->con3_for_pcie, true);
		break;
	case PHY_TYPE_USB3:
		/* Set SSC downward spread spectrum */
		val = RK3568_PHYREG32_SSC_DOWNWARD << RK3568_PHYREG32_SSC_DIR_SHIFT;
		rockchip_combphy_updatel(priv, RK3568_PHYREG32_SSC_MASK, val, RK3568_PHYREG32);

		/* Enable adaptive CTLE for USB3.0 Rx */
		rockchip_combphy_updatel(priv, RK3568_PHYREG15_CTLE_EN, RK3568_PHYREG15_CTLE_EN, RK3568_PHYREG15);

		/* Set PLL KVCO fine tuning signals */
		rockchip_combphy_updatel(priv, RK3568_PHYREG33_PLL_KVCO_MASK, BIT(3), RK3568_PHYREG33);

		/* Set PLL LPF R1 to su_trim[10:7]=1001 */
		writel(RK3568_PHYREG12_PLL_LPF_ADJ_VALUE, priv->mmio + RK3568_PHYREG12);

		/* Set PLL input clock divider 1/2 */
		val = FIELD_PREP(RK3568_PHYREG6_PLL_DIV_MASK, RK3568_PHYREG6_PLL_DIV_2);
		rockchip_combphy_updatel(priv, RK3568_PHYREG6_PLL_DIV_MASK, val, RK3568_PHYREG6);

		/* Set PLL loop divider */
		writel(RK3568_PHYREG18_PLL_LOOP, priv->mmio + RK3568_PHYREG18);

		/* Set PLL KVCO to min and set PLL charge pump current to max */
		writel(RK3568_PHYREG11_SU_TRIM_0_7, priv->mmio + RK3568_PHYREG11);

		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_sel_usb, true);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_txcomp_sel, false);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_txelec_sel, false);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->usb_mode_set, true);
		break;
	default:
		dev_err(priv->dev, "incompatible PHY type\n");
		return -EINVAL;
	}

	rate = clk_get_rate(priv->refclk);

	switch (rate) {
	case REF_CLOCK_24MHz:
		if (priv->type == PHY_TYPE_USB3) {
			/* Set ssc_cnt[9:0]=0101111101 & 31.5KHz */
			val = FIELD_PREP(RK3568_PHYREG15_SSC_CNT_MASK, RK3568_PHYREG15_SSC_CNT_VALUE);
			rockchip_combphy_updatel(priv, RK3568_PHYREG15_SSC_CNT_MASK, val, RK3568_PHYREG15);

			writel(RK3568_PHYREG16_SSC_CNT_VALUE, priv->mmio + RK3568_PHYREG16);
		}
		break;
	case REF_CLOCK_25MHz:
		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_clk_25m, true);
		break;
	case REF_CLOCK_100MHz:
		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_clk_100m, true);
		if (priv->type == PHY_TYPE_PCIE) {
			/* Gate_tx_pck_sel length select for L1ss support */
			rockchip_combphy_updatel(priv, RK3568_PHYREG30_GATE_TX_PCK_SEL, RK3568_PHYREG30_GATE_TX_PCK_DLY_PLL_OFF, RK3568_PHYREG30);
			/* PLL KVCO tuning fine */
			val = FIELD_PREP(RK3568_PHYREG33_PLL_KVCO_MASK, RK3568_PHYREG33_PLL_KVCO_VALUE);
			rockchip_combphy_updatel(priv, RK3568_PHYREG33_PLL_KVCO_MASK, val, RK3568_PHYREG33);

			/* Enable controlling random jitter, aka RMJ */
			writel(0x4, priv->mmio + RK3568_PHYREG12);

			val = RK3568_PHYREG6_PLL_DIV_2 << RK3568_PHYREG6_PLL_DIV_SHIFT;
			rockchip_combphy_updatel(priv, RK3568_PHYREG6_PLL_DIV_MASK, val, RK3568_PHYREG6);

			writel(0x32, priv->mmio + RK3568_PHYREG18);
			writel(0xf0, priv->mmio + RK3568_PHYREG11);
		}
		break;
	default:
		dev_err(priv->dev, "Unsupported rate: %lu\n", rate);
		return -EINVAL;
	}

	if (priv->ext_refclk) {
		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_clk_ext, true);
		if (priv->type == PHY_TYPE_PCIE && rate == REF_CLOCK_100MHz) {
			val = RK3568_PHYREG13_RESISTER_HIGH_Z << RK3568_PHYREG13_RESISTER_SHIFT;
			val |= RK3568_PHYREG13_CKRCV_AMP0;
			rockchip_combphy_updatel(priv, RK3568_PHYREG13_RESISTER_MASK, val, RK3568_PHYREG13);

			val = readl(priv->mmio + RK3568_PHYREG14);
			val |= RK3568_PHYREG14_CKRCV_AMP1;
			writel(val, priv->mmio + RK3568_PHYREG14);
		}
	}

	if (priv->enable_ssc) {
		val = readl(priv->mmio + RK3568_PHYREG8);
		val |= RK3568_PHYREG8_SSC_EN;
		writel(val, priv->mmio + RK3568_PHYREG8);
	}

	return 0;
}

static const struct rockchip_combphy_grfcfg rk3562_combphy_grfcfgs = {
	/* pipe-phy-grf */
	.pcie_mode_set  = { 0x0000, 5, 0, 0x00, 0x11 },
	.usb_mode_set  = { 0x0000, 5, 0, 0x00, 0x04 },
	.pipe_rxterm_set = { 0x0000, 12, 12, 0x00, 0x01 },
	.pipe_txelec_set = { 0x0004, 1, 1, 0x00, 0x01 },
	.pipe_txcomp_set = { 0x0004, 4, 4, 0x00, 0x01 },
	.pipe_clk_25m  = { 0x0004, 14, 13, 0x00, 0x01 },
	.pipe_clk_100m  = { 0x0004, 14, 13, 0x00, 0x02 },
	.pipe_phymode_sel = { 0x0008, 1, 1, 0x00, 0x01 },
	.pipe_rate_sel  = { 0x0008, 2, 2, 0x00, 0x01 },
	.pipe_rxterm_sel = { 0x0008, 8, 8, 0x00, 0x01 },
	.pipe_txelec_sel = { 0x0008, 12, 12, 0x00, 0x01 },
	.pipe_txcomp_sel = { 0x0008, 15, 15, 0x00, 0x01 },
	.pipe_clk_ext  = { 0x000c, 9, 8, 0x02, 0x01 },
	.pipe_sel_usb  = { 0x000c, 14, 13, 0x00, 0x01 },
	.pipe_phy_status = { 0x0034, 6, 6, 0x01, 0x00 },
	.con0_for_pcie  = { 0x0000, 15, 0, 0x00, 0x1000 },
	.con1_for_pcie  = { 0x0004, 15, 0, 0x00, 0x0000 },
	.con2_for_pcie  = { 0x0008, 15, 0, 0x00, 0x0101 },
	.con3_for_pcie  = { 0x000c, 15, 0, 0x00, 0x0200 },
};

static const struct rockchip_combphy_cfg rk3562_combphy_cfgs = {
	.num_phys = 1,
	.phy_ids = {
		0xff750000
	},
	.grfcfg  = &rk3562_combphy_grfcfgs,
	.combphy_cfg = rk3562_combphy_cfg,
};

#endif
