/* SPDX-License-Identifier: GPL-2.0 */
#ifndef KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_NANENG_COMBPHY_DATA_RK3576_H
#define KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_NANENG_COMBPHY_DATA_RK3576_H

#ifndef ROCKCHIP_COMBPHY_CONTROLLER_CONTEXT
#include"../rockchip-naneng-combphy/combphy-hardware.h"
#endif

static int rk3576_combphy_cfg(struct rockchip_combphy_priv *priv)
{
	const struct rockchip_combphy_grfcfg *cfg = priv->cfg->grfcfg;
	unsigned long rate;
	u32 val;

	switch (priv->type) {
	case PHY_TYPE_PCIE:
		/* Set SSC downward spread spectrum */
		val = FIELD_PREP(RK3568_PHYREG32_SSC_MASK, RK3568_PHYREG32_SSC_DOWNWARD);
		rockchip_combphy_updatel(priv, RK3568_PHYREG32_SSC_MASK, val, RK3568_PHYREG32);

		rockchip_combphy_param_write(priv->phy_grf, &cfg->con0_for_pcie, true);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->con1_for_pcie, true);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->con2_for_pcie, true);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->con3_for_pcie, true);
		break;

	case PHY_TYPE_USB3:
		/* Set SSC downward spread spectrum */
		val = FIELD_PREP(RK3568_PHYREG32_SSC_MASK, RK3568_PHYREG32_SSC_DOWNWARD);
		rockchip_combphy_updatel(priv, RK3568_PHYREG32_SSC_MASK, val, RK3568_PHYREG32);

		/* Enable adaptive CTLE for USB3.0 Rx */
		val = readl(priv->mmio + RK3568_PHYREG15);
		val |= RK3568_PHYREG15_CTLE_EN;
		writel(val, priv->mmio + RK3568_PHYREG15);

		/* Set PLL KVCO fine tuning signals */
		rockchip_combphy_updatel(priv, RK3568_PHYREG33_PLL_KVCO_MASK, BIT(3),
			RK3568_PHYREG33);

		/* Set PLL LPF R1 to su_trim[10:7]=1001 */
		writel(RK3568_PHYREG12_PLL_LPF_ADJ_VALUE, priv->mmio + RK3568_PHYREG12);

		/* Set PLL input clock divider 1/2 */
		val = FIELD_PREP(RK3568_PHYREG6_PLL_DIV_MASK, RK3568_PHYREG6_PLL_DIV_2);
		rockchip_combphy_updatel(priv, RK3568_PHYREG6_PLL_DIV_MASK, val, RK3568_PHYREG6);

		/* Set PLL loop divider */
		writel(RK3568_PHYREG18_PLL_LOOP, priv->mmio + RK3568_PHYREG18);

		/* Set PLL KVCO to min and set PLL charge pump current to max */
		writel(RK3568_PHYREG11_SU_TRIM_0_7, priv->mmio + RK3568_PHYREG11);

		/* Set Rx squelch input filler bandwidth */
		writel(RK3576_PHYREG21_RX_SQUELCH_VAL, priv->mmio + RK3576_PHYREG21);

		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_txcomp_sel, false);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_txelec_sel, false);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->usb_mode_set, true);
		break;

	case PHY_TYPE_SATA:
		/* Enable adaptive CTLE for SATA Rx */
		val = readl(priv->mmio + RK3568_PHYREG15);
		val |= RK3568_PHYREG15_CTLE_EN;
		writel(val, priv->mmio + RK3568_PHYREG15);

		/* Set tx_rterm = 50 ohm and rx_rterm = 43.5 ohm */
		val = RK3568_PHYREG7_TX_RTERM_50OHM << RK3568_PHYREG7_TX_RTERM_SHIFT;
		val |= RK3568_PHYREG7_RX_RTERM_44OHM << RK3568_PHYREG7_RX_RTERM_SHIFT;
		writel(val, priv->mmio + RK3568_PHYREG7);

		rockchip_combphy_param_write(priv->phy_grf, &cfg->con0_for_sata, true);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->con1_for_sata, true);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->con2_for_sata, true);
		rockchip_combphy_param_write(priv->phy_grf, &cfg->con3_for_sata, true);
		rockchip_combphy_param_write(priv->pipe_grf, &cfg->pipe_con0_for_sata, true);
		rockchip_combphy_param_write(priv->pipe_grf, &cfg->pipe_con1_for_sata, true);
		break;

	default:
		dev_err(priv->dev, "incompatible PHY type\n");
		return -EINVAL;
	}

	rate = clk_get_rate(priv->refclk);

	switch (rate) {
	case REF_CLOCK_24MHz:
		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_clk_24m, true);
		if (priv->type == PHY_TYPE_USB3 || priv->type == PHY_TYPE_SATA) {
			/* Set ssc_cnt[9:0]=0101111101 & 31.5KHz */
			val = FIELD_PREP(RK3568_PHYREG15_SSC_CNT_MASK, RK3568_PHYREG15_SSC_CNT_VALUE);
			rockchip_combphy_updatel(priv, RK3568_PHYREG15_SSC_CNT_MASK, val, RK3568_PHYREG15);

			writel(RK3568_PHYREG16_SSC_CNT_VALUE, priv->mmio + RK3568_PHYREG16);
		} else if (priv->type == PHY_TYPE_PCIE) {
			/* PLL KVCO tuning fine */
			val = FIELD_PREP(RK3568_PHYREG33_PLL_KVCO_MASK, RK3576_PHYREG33_PLL_KVCO_VALUE);
			rockchip_combphy_updatel(priv, RK3568_PHYREG33_PLL_KVCO_MASK, val, RK3568_PHYREG33);

			/* Set up rx_pck invert and rx msb to disable */
			writel(0x00, priv->mmio + RK3588_PHYREG27);

			/*
			 * Set up SU adjust signal:
			 * su_trim[7:0],   PLL KVCO adjust bits[2:0] to min
			 * su_trim[15:8],  PLL LPF R1 adujst bits[9:7]=3'b011
			 * su_trim[31:24], CKDRV adjust
			 */
			writel(0x90, priv->mmio + RK3568_PHYREG11);
			writel(0x02, priv->mmio + RK3568_PHYREG12);
			writel(0x57, priv->mmio + RK3568_PHYREG14);

			writel(RK3568_PHYREG16_SSC_CNT_VALUE, priv->mmio + RK3568_PHYREG16);
		}
		break;

	case REF_CLOCK_25MHz:
		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_clk_25m, true);
		break;

	case REF_CLOCK_100MHz:
		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_clk_100m, true);
		if (priv->type == PHY_TYPE_PCIE) {
			/* gate_tx_pck_sel length select work for L1SS */
			writel(0xc0, priv->mmio + RK3576_PHYREG30);

			/* PLL KVCO tuning fine */
			val = FIELD_PREP(RK3568_PHYREG33_PLL_KVCO_MASK, RK3576_PHYREG33_PLL_KVCO_VALUE);
			rockchip_combphy_updatel(priv, RK3568_PHYREG33_PLL_KVCO_MASK, val, RK3568_PHYREG33);

			/* Set up rx_trim: PLL LPF C1 85pf R1 1.25kohm */
			writel(0x4c, priv->mmio + RK3588_PHYREG27);

			/*
			 * Set up SU adjust signal:
			 * su_trim[7:0],   PLL KVCO adjust bits[2:0] to min
			 * su_trim[15:8],  bypass PLL loop divider code, and
			 *                 PLL LPF R1 adujst bits[9:7]=3'b101
			 * su_trim[23:16], CKRCV adjust
			 * su_trim[31:24], CKDRV adjust
			 */
			writel(0x90, priv->mmio + RK3568_PHYREG11);
			writel(0x43, priv->mmio + RK3568_PHYREG12);
			writel(0x88, priv->mmio + RK3568_PHYREG13);
			writel(0x56, priv->mmio + RK3568_PHYREG14);
		} else if (priv->type == PHY_TYPE_SATA) {
			/* downward spread spectrum +500ppm */
			val = FIELD_PREP(RK3568_PHYREG32_SSC_DIR_MASK, RK3568_PHYREG32_SSC_DOWNWARD);
			val |= FIELD_PREP(RK3568_PHYREG32_SSC_OFFSET_MASK, RK3568_PHYREG32_SSC_OFFSET_500PPM);
			rockchip_combphy_updatel(priv, RK3568_PHYREG32_SSC_MASK, val, RK3568_PHYREG32);

			/* ssc ppm adjust to 3500ppm */
			rockchip_combphy_updatel(priv, RK3576_PHYREG10_SSC_PCM_MASK, RK3576_PHYREG10_SSC_PCM_3500PPM, RK3576_PHYREG10);
		}
		break;

	default:
		dev_err(priv->dev, "Unsupported rate: %lu\n", rate);
		return -EINVAL;
	}

	if (priv->ext_refclk) {
		rockchip_combphy_param_write(priv->phy_grf, &cfg->pipe_clk_ext, true);
		if (priv->type == PHY_TYPE_PCIE && rate == REF_CLOCK_100MHz) {
			val = FIELD_PREP(RK3568_PHYREG33_PLL_KVCO_MASK, RK3576_PHYREG33_PLL_KVCO_VALUE);
			rockchip_combphy_updatel(priv, RK3568_PHYREG33_PLL_KVCO_MASK, val, RK3568_PHYREG33);

			/* Set up rx_trim: PLL LPF C1 85pf R1 2.5kohm */
			writel(0x0c, priv->mmio + RK3588_PHYREG27);

			/*
			 * Set up SU adjust signal:
			 * su_trim[7:0],   PLL KVCO adjust bits[2:0] to min
			 * su_trim[15:8],  bypass PLL loop divider code, and
			 *                 PLL LPF R1 adujst bits[9:7]=3'b101.
			 * su_trim[23:16], CKRCV adjust
			 * su_trim[31:24], CKDRV adjust
			 */
			writel(0x90, priv->mmio + RK3568_PHYREG11);
			writel(0x43, priv->mmio + RK3568_PHYREG12);
			writel(0x88, priv->mmio + RK3568_PHYREG13);
			writel(0x56, priv->mmio + RK3568_PHYREG14);
		}
	}

	if (priv->enable_ssc) {
		val = readl(priv->mmio + RK3568_PHYREG8);
		val |= RK3568_PHYREG8_SSC_EN;
		writel(val, priv->mmio + RK3568_PHYREG8);

		if (priv->type == PHY_TYPE_PCIE && rate == REF_CLOCK_24MHz) {
			/* Set PLL loop divider */
			writel(0x00, priv->mmio + RK3576_PHYREG17);
			writel(RK3568_PHYREG18_PLL_LOOP, priv->mmio + RK3568_PHYREG18);

			/* Set up rx_pck invert and rx msb to disable */
			writel(0x00, priv->mmio + RK3588_PHYREG27);

			/*
			 * Set up SU adjust signal:
			 * su_trim[7:0],   PLL KVCO adjust bits[2:0] to min
			 * su_trim[15:8],  PLL LPF R1 adujst bits[9:7]=3'b101
			 * su_trim[23:16], CKRCV adjust
			 * su_trim[31:24], CKDRV adjust
			 */
			writel(0x90, priv->mmio + RK3568_PHYREG11);
			writel(0x02, priv->mmio + RK3568_PHYREG12);
			writel(0x08, priv->mmio + RK3568_PHYREG13);
			writel(0x57, priv->mmio + RK3568_PHYREG14);
			writel(0x40, priv->mmio + RK3568_PHYREG15);

			writel(RK3568_PHYREG16_SSC_CNT_VALUE, priv->mmio + RK3568_PHYREG16);

			val = FIELD_PREP(RK3568_PHYREG33_PLL_KVCO_MASK, RK3576_PHYREG33_PLL_KVCO_VALUE);
			writel(val, priv->mmio + RK3568_PHYREG33);
		}
	}

	return 0;
}

static const struct rockchip_combphy_grfcfg rk3576_combphy_grfcfgs = {
	/* pipe-phy-grf */
	.pcie_mode_set  = { 0x0000, 5, 0, 0x00, 0x11 },
	.usb_mode_set  = { 0x0000, 5, 0, 0x00, 0x04 },
	.pipe_rxterm_set = { 0x0000, 12, 12, 0x00, 0x01 },
	.pipe_txelec_set = { 0x0004, 1, 1, 0x00, 0x01 },
	.pipe_txcomp_set = { 0x0004, 4, 4, 0x00, 0x01 },
	.pipe_clk_24m  = { 0x0004, 14, 13, 0x00, 0x00 },
	.pipe_clk_25m  = { 0x0004, 14, 13, 0x00, 0x01 },
	.pipe_clk_100m  = { 0x0004, 14, 13, 0x00, 0x02 },
	.pipe_phymode_sel = { 0x0008, 1, 1, 0x00, 0x01 },
	.pipe_rate_sel  = { 0x0008, 2, 2, 0x00, 0x01 },
	.pipe_rxterm_sel = { 0x0008, 8, 8, 0x00, 0x01 },
	.pipe_txelec_sel = { 0x0008, 12, 12, 0x00, 0x01 },
	.pipe_txcomp_sel = { 0x0008, 15, 15, 0x00, 0x01 },
	.pipe_clk_ext  = { 0x000c, 9, 8, 0x02, 0x01 },
	.pipe_phy_status = { 0x0034, 6, 6, 0x01, 0x00 },
	.con0_for_pcie  = { 0x0000, 15, 0, 0x00, 0x1000 },
	.con1_for_pcie  = { 0x0004, 15, 0, 0x00, 0x0000 },
	.con2_for_pcie  = { 0x0008, 15, 0, 0x00, 0x0101 },
	.con3_for_pcie  = { 0x000c, 15, 0, 0x00, 0x0200 },
	.con0_for_sata  = { 0x0000, 15, 0, 0x00, 0x0129 },
	.con1_for_sata  = { 0x0004, 15, 0, 0x00, 0x0000 },
	.con2_for_sata  = { 0x0008, 15, 0, 0x00, 0x80c1 },
	.con3_for_sata  = { 0x000c, 15, 0, 0x00, 0x0407 },
	/* php-grf */
	.pipe_con0_for_sata = { 0x001C, 2, 0, 0x00, 0x2 },
	.pipe_con1_for_sata = { 0x0020, 2, 0, 0x00, 0x2 },
};

static const struct rockchip_combphy_cfg rk3576_combphy_cfgs = {
	.num_phys = 2,
	.phy_ids = {
		0x2b050000,
		0x2b060000
	},
	.grfcfg  = &rk3576_combphy_grfcfgs,
	.combphy_cfg = rk3576_combphy_cfg,
};

#endif
