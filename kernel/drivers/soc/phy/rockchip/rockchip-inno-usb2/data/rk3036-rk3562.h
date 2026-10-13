/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_INNO_USB2_RK3036_RK3562_H
#define KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_INNO_USB2_RK3036_RK3562_H

#include"../rockchip-usb2phy.h"
/* Register configuration tables derived from Linux phy-rockchip-inno-usb2.c. */
/* RK3036 through RK3562 configuration groups. */
static const struct rockchip_usb2phy_cfg rk3036_phy_cfgs[] = {
	{
		.reg = 0x17c,
		.num_ports = 2,
		.phy_tuning = rk3128_usb2phy_tuning,
		.clkout_ctl = { 0x017c, 11, 11, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus = { 0x017c, 8, 0, 0, 0x1d1 },
				.bvalid_det_en = { 0x017c, 14, 14, 0, 1 },
				.bvalid_det_st = { 0x017c, 15, 15, 0, 1 },
				.bvalid_det_clr = { 0x017c, 15, 15, 0, 1 },
				.ls_det_en = { 0x017c, 12, 12, 0, 1 },
				.ls_det_st = { 0x017c, 13, 13, 0, 1 },
				.ls_det_clr = { 0x017c, 13, 13, 0, 1 },
				.utmi_bvalid = { 0x014c, 8, 8, 0, 1 },
				.utmi_id = { 0x014c, 11, 11, 0, 1 },
				.utmi_ls = { 0x014c, 10, 9, 0, 1 },

			},
			[USB2PHY_PORT_HOST] = {
				.phy_sus = { 0x0194, 8, 0, 0, 0x1d1 },
				.ls_det_en = { 0x0194, 14, 14, 0, 1 },
				.ls_det_st = { 0x0194, 15, 15, 0, 1 },
				.ls_det_clr = { 0x0194, 15, 15, 0, 1 }
			}
		},
	},
	{ /* sentinel */ }
};

static const struct rockchip_usb2phy_cfg rk3128_phy_cfgs[] = {
	{
		.reg = 0x17c,
		.num_ports = 2,
		.phy_tuning = rk3128_usb2phy_tuning,
		.clkout_ctl = { 0x0190, 15, 15, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus = { 0x017c, 8, 0, 0, 0x1d1 },
				.bvalid_det_en = { 0x017c, 14, 14, 0, 1 },
				.bvalid_det_st = { 0x017c, 15, 15, 0, 1 },
				.bvalid_det_clr = { 0x017c, 15, 15, 0, 1 },
				.idfall_det_en  = { 0x01a0, 2, 2, 0, 1 },
				.idfall_det_st  = { 0x01a0, 3, 3, 0, 1 },
				.idfall_det_clr = { 0x01a0, 3, 3, 0, 1 },
				.idrise_det_en  = { 0x01a0, 0, 0, 0, 1 },
				.idrise_det_st  = { 0x01a0, 1, 1, 0, 1 },
				.idrise_det_clr = { 0x01a0, 1, 1, 0, 1 },
				.ls_det_en = { 0x017c, 12, 12, 0, 1 },
				.ls_det_st = { 0x017c, 13, 13, 0, 1 },
				.ls_det_clr = { 0x017c, 13, 13, 0, 1 },
				.utmi_bvalid = { 0x014c, 5, 5, 0, 1 },
				.utmi_id = { 0x014c, 8, 8, 0, 1 },
				.utmi_ls = { 0x014c, 7, 6, 0, 1 },
			},
			[USB2PHY_PORT_HOST] = {
				.phy_sus = { 0x0194, 8, 0, 0, 0x1d1 },
				.ls_det_en = { 0x0194, 14, 14, 0, 1 },
				.ls_det_st = { 0x0194, 15, 15, 0, 1 },
				.ls_det_clr = { 0x0194, 15, 15, 0, 1 }
			}
		},
		.chg_det = {
			.opmode  = { 0x017c, 3, 0, 5, 1 },
			.cp_det  = { 0x02c0, 6, 6, 0, 1 },
			.dcp_det = { 0x02c0, 5, 5, 0, 1 },
			.dp_det  = { 0x02c0, 7, 7, 0, 1 },
			.idm_sink_en = { 0x0184, 8, 8, 0, 1 },
			.idp_sink_en = { 0x0184, 7, 7, 0, 1 },
			.idp_src_en = { 0x0184, 9, 9, 0, 1 },
			.rdm_pdwn_en = { 0x0184, 10, 10, 0, 1 },
			.vdm_src_en = { 0x0184, 12, 12, 0, 1 },
			.vdp_src_en = { 0x0184, 11, 11, 0, 1 },
		},
	},
	{ /* sentinel */ }
};

static const struct rockchip_usb2phy_cfg rk3228_phy_cfgs[] = {
	{
		.reg = 0x760,
		.num_ports = 2,
		.clkout_ctl = { 0x0768, 4, 4, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus = { 0x0760, 15, 0, 0, 0x1d1 },
				.bvalid_det_en = { 0x0680, 3, 3, 0, 1 },
				.bvalid_det_st = { 0x0690, 3, 3, 0, 1 },
				.bvalid_det_clr = { 0x06a0, 3, 3, 0, 1 },
				.idfall_det_en = { 0x0680, 6, 6, 0, 1 },
				.idfall_det_st = { 0x0690, 6, 6, 0, 1 },
				.idfall_det_clr = { 0x06a0, 6, 6, 0, 1 },
				.idrise_det_en = { 0x0680, 5, 5, 0, 1 },
				.idrise_det_st = { 0x0690, 5, 5, 0, 1 },
				.idrise_det_clr = { 0x06a0, 5, 5, 0, 1 },
				.ls_det_en = { 0x0680, 2, 2, 0, 1 },
				.ls_det_st = { 0x0690, 2, 2, 0, 1 },
				.ls_det_clr = { 0x06a0, 2, 2, 0, 1 },
				.utmi_bvalid = { 0x0480, 4, 4, 0, 1 },
				.utmi_id = { 0x0480, 1, 1, 0, 1 },
				.utmi_ls = { 0x0480, 3, 2, 0, 1 },
			},
			[USB2PHY_PORT_HOST] = {
				.phy_sus = { 0x0764, 15, 0, 0, 0x1d1 },
				.ls_det_en = { 0x0680, 4, 4, 0, 1 },
				.ls_det_st = { 0x0690, 4, 4, 0, 1 },
				.ls_det_clr = { 0x06a0, 4, 4, 0, 1 }
			}
		},
		.chg_det = {
			.opmode  = { 0x0760, 3, 0, 5, 1 },
			.cp_det  = { 0x0884, 4, 4, 0, 1 },
			.dcp_det = { 0x0884, 3, 3, 0, 1 },
			.dp_det  = { 0x0884, 5, 5, 0, 1 },
			.idm_sink_en = { 0x0768, 8, 8, 0, 1 },
			.idp_sink_en = { 0x0768, 7, 7, 0, 1 },
			.idp_src_en = { 0x0768, 9, 9, 0, 1 },
			.rdm_pdwn_en = { 0x0768, 10, 10, 0, 1 },
			.vdm_src_en = { 0x0768, 12, 12, 0, 1 },
			.vdp_src_en = { 0x0768, 11, 11, 0, 1 },
		},
	},
	{
		.reg = 0x800,
		.num_ports = 2,
		.clkout_ctl = { 0x0808, 4, 4, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus = { 0x800, 15, 0, 0, 0x1d1 },
				.ls_det_en = { 0x0684, 0, 0, 0, 1 },
				.ls_det_st = { 0x0694, 0, 0, 0, 1 },
				.ls_det_clr = { 0x06a4, 0, 0, 0, 1 }
			},
			[USB2PHY_PORT_HOST] = {
				.phy_sus = { 0x804, 15, 0, 0, 0x1d1 },
				.ls_det_en = { 0x0684, 1, 1, 0, 1 },
				.ls_det_st = { 0x0694, 1, 1, 0, 1 },
				.ls_det_clr = { 0x06a4, 1, 1, 0, 1 }
			}
		},
	},
	{ /* sentinel */ }
};

static const struct rockchip_usb2phy_cfg rk3308_phy_cfgs[] = {
	{
		.reg = 0x100,
		.num_ports = 2,
		.clkout_ctl = { 0x108, 4, 4, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus = { 0x0100, 8, 0, 0, 0x1d1 },
				.bvalid_det_en = { 0x3020, 3, 2, 0, 3 },
				.bvalid_det_st = { 0x3024, 3, 2, 0, 3 },
				.bvalid_det_clr = { 0x3028, 3, 2, 0, 3 },
				.idfall_det_en = { 0x3020, 5, 5, 0, 1 },
				.idfall_det_st = { 0x3024, 5, 5, 0, 1 },
				.idfall_det_clr = { 0x3028, 5, 5, 0, 1 },
				.idrise_det_en = { 0x3020, 4, 4, 0, 1 },
				.idrise_det_st = { 0x3024, 4, 4, 0, 1 },
				.idrise_det_clr = { 0x3028, 4, 4, 0, 1 },
				.ls_det_en = { 0x3020, 0, 0, 0, 1 },
				.ls_det_st = { 0x3024, 0, 0, 0, 1 },
				.ls_det_clr = { 0x3028, 0, 0, 0, 1 },
				.utmi_avalid = { 0x0120, 10, 10, 0, 1 },
				.utmi_bvalid = { 0x0120, 9, 9, 0, 1 },
				.utmi_id = { 0x0120, 6, 6, 0, 1 },
				.utmi_ls = { 0x0120, 5, 4, 0, 1 },
			},
			[USB2PHY_PORT_HOST] = {
				.phy_sus = { 0x0104, 8, 0, 0, 0x1d1 },
				.ls_det_en = { 0x3020, 1, 1, 0, 1 },
				.ls_det_st = { 0x3024, 1, 1, 0, 1 },
				.ls_det_clr = { 0x3028, 1, 1, 0, 1 },
				.utmi_ls = { 0x0120, 17, 16, 0, 1 },
				.utmi_hstdet = { 0x0120, 19, 19, 0, 1 }
			}
		},
		.chg_det = {
			.opmode  = { 0x0100, 3, 0, 5, 1 },
			.cp_det  = { 0x0120, 24, 24, 0, 1 },
			.dcp_det = { 0x0120, 23, 23, 0, 1 },
			.dp_det  = { 0x0120, 25, 25, 0, 1 },
			.idm_sink_en = { 0x0108, 8, 8, 0, 1 },
			.idp_sink_en = { 0x0108, 7, 7, 0, 1 },
			.idp_src_en = { 0x0108, 9, 9, 0, 1 },
			.rdm_pdwn_en = { 0x0108, 10, 10, 0, 1 },
			.vdm_src_en = { 0x0108, 12, 12, 0, 1 },
			.vdp_src_en = { 0x0108, 11, 11, 0, 1 },
		},
	},
	{ /* sentinel */ }
};

static const struct rockchip_usb2phy_cfg rk3328_phy_cfgs[] = {
	{
		.reg = 0x100,
		.num_ports = 2,
		.clkout_ctl = { 0x108, 4, 4, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus = { 0x0100, 15, 0, 0, 0x1d1 },
				.bvalid_det_en = { 0x0110, 3, 2, 0, 3 },
				.bvalid_det_st = { 0x0114, 3, 2, 0, 3 },
				.bvalid_det_clr = { 0x0118, 3, 2, 0, 3 },
				.idfall_det_en = { 0x0110, 5, 5, 0, 1 },
				.idfall_det_st = { 0x0114, 5, 5, 0, 1 },
				.idfall_det_clr = { 0x0118, 5, 5, 0, 1 },
				.idrise_det_en = { 0x0110, 4, 4, 0, 1 },
				.idrise_det_st = { 0x0114, 4, 4, 0, 1 },
				.idrise_det_clr = { 0x0118, 4, 4, 0, 1 },
				.ls_det_en = { 0x0110, 0, 0, 0, 1 },
				.ls_det_st = { 0x0114, 0, 0, 0, 1 },
				.ls_det_clr = { 0x0118, 0, 0, 0, 1 },
				.utmi_avalid = { 0x0120, 10, 10, 0, 1 },
				.utmi_bvalid = { 0x0120, 9, 9, 0, 1 },
				.utmi_id = { 0x0120, 6, 6, 0, 1 },
				.utmi_ls = { 0x0120, 5, 4, 0, 1 },
			},
			[USB2PHY_PORT_HOST] = {
				.phy_sus = { 0x104, 15, 0, 0, 0x1d1 },
				.ls_det_en = { 0x110, 1, 1, 0, 1 },
				.ls_det_st = { 0x114, 1, 1, 0, 1 },
				.ls_det_clr = { 0x118, 1, 1, 0, 1 },
				.utmi_ls = { 0x120, 17, 16, 0, 1 },
				.utmi_hstdet = { 0x120, 19, 19, 0, 1 }
			}
		},
		.chg_det = {
			.opmode  = { 0x0100, 3, 0, 5, 1 },
			.cp_det  = { 0x0120, 24, 24, 0, 1 },
			.dcp_det = { 0x0120, 23, 23, 0, 1 },
			.dp_det  = { 0x0120, 25, 25, 0, 1 },
			.idm_sink_en = { 0x0108, 8, 8, 0, 1 },
			.idp_sink_en = { 0x0108, 7, 7, 0, 1 },
			.idp_src_en = { 0x0108, 9, 9, 0, 1 },
			.rdm_pdwn_en = { 0x0108, 10, 10, 0, 1 },
			.vdm_src_en = { 0x0108, 12, 12, 0, 1 },
			.vdp_src_en = { 0x0108, 11, 11, 0, 1 },
		},
	},
	{ /* sentinel */ }
};

static const struct rockchip_usb2phy_cfg rk3366_phy_cfgs[] = {
	{
		.reg = 0x700,
		.num_ports = 2,
		.clkout_ctl = { 0x0724, 15, 15, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_HOST] = {
				.phy_sus = { 0x0728, 15, 0, 0, 0x1d1 },
				.ls_det_en = { 0x0680, 4, 4, 0, 1 },
				.ls_det_st = { 0x0690, 4, 4, 0, 1 },
				.ls_det_clr = { 0x06a0, 4, 4, 0, 1 },
				.utmi_ls = { 0x049c, 14, 13, 0, 1 },
				.utmi_hstdet = { 0x049c, 12, 12, 0, 1 }
			}
		},
	},
	{ /* sentinel */ }
};

static const struct rockchip_usb2phy_cfg rk3399_phy_cfgs[] = {
	{
		.reg  = 0xe450,
		.num_ports = 2,
		.clkout_ctl = { 0xe450, 4, 4, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus = { 0xe454, 1, 0, 2, 1 },
				.bvalid_det_en = { 0xe3c0, 3, 3, 0, 1 },
				.bvalid_det_st = { 0xe3e0, 3, 3, 0, 1 },
				.bvalid_det_clr = { 0xe3d0, 3, 3, 0, 1 },
				.idfall_det_en = { 0xe3c0, 5, 5, 0, 1 },
				.idfall_det_st = { 0xe3e0, 5, 5, 0, 1 },
				.idfall_det_clr = { 0xe3d0, 5, 5, 0, 1 },
				.idrise_det_en = { 0xe3c0, 4, 4, 0, 1 },
				.idrise_det_st = { 0xe3e0, 4, 4, 0, 1 },
				.idrise_det_clr = { 0xe3d0, 4, 4, 0, 1 },
				.utmi_avalid = { 0xe2ac, 7, 7, 0, 1 },
				.utmi_bvalid = { 0xe2ac, 12, 12, 0, 1 },
				.utmi_id = { 0xe2ac, 8, 8, 0, 1 },
			},
			[USB2PHY_PORT_HOST] = {
				.phy_sus = { 0xe458, 1, 0, 0x2, 0x1 },
				.ls_det_en = { 0xe3c0, 6, 6, 0, 1 },
				.ls_det_st = { 0xe3e0, 6, 6, 0, 1 },
				.ls_det_clr = { 0xe3d0, 6, 6, 0, 1 },
				.utmi_ls = { 0xe2ac, 22, 21, 0, 1 },
				.utmi_hstdet = { 0xe2ac, 23, 23, 0, 1 }
			}
		},
		.chg_det = {
			.opmode  = { 0xe454, 3, 0, 5, 1 },
			.cp_det  = { 0xe2ac, 2, 2, 0, 1 },
			.dcp_det = { 0xe2ac, 1, 1, 0, 1 },
			.dp_det  = { 0xe2ac, 0, 0, 0, 1 },
			.idm_sink_en = { 0xe450, 8, 8, 0, 1 },
			.idp_sink_en = { 0xe450, 7, 7, 0, 1 },
			.idp_src_en = { 0xe450, 9, 9, 0, 1 },
			.rdm_pdwn_en = { 0xe450, 10, 10, 0, 1 },
			.vdm_src_en = { 0xe450, 12, 12, 0, 1 },
			.vdp_src_en = { 0xe450, 11, 11, 0, 1 },
		},
	},
	{
		.reg  = 0xe460,
		.num_ports = 2,
		.clkout_ctl = { 0xe460, 4, 4, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus        = { 0xe464, 1, 0, 2, 1 },
				.bvalid_det_en  = { 0xe3c0, 8, 8, 0, 1 },
				.bvalid_det_st  = { 0xe3e0, 8, 8, 0, 1 },
				.bvalid_det_clr = { 0xe3d0, 8, 8, 0, 1 },
				.idfall_det_en = { 0xe3c0, 10, 10, 0, 1 },
				.idfall_det_st = { 0xe3e0, 10, 10, 0, 1 },
				.idfall_det_clr = { 0xe3d0, 10, 10, 0, 1 },
				.idrise_det_en = { 0xe3c0, 9, 9, 0, 1 },
				.idrise_det_st = { 0xe3e0, 9, 9, 0, 1 },
				.idrise_det_clr = { 0xe3d0, 9, 9, 0, 1 },
				.utmi_avalid = { 0xe2ac, 10, 10, 0, 1 },
				.utmi_bvalid    = { 0xe2ac, 16, 16, 0, 1 },
				.utmi_id = { 0xe2ac, 11, 11, 0, 1 },
			},
			[USB2PHY_PORT_HOST] = {
				.phy_sus = { 0xe468, 1, 0, 0x2, 0x1 },
				.ls_det_en = { 0xe3c0, 11, 11, 0, 1 },
				.ls_det_st = { 0xe3e0, 11, 11, 0, 1 },
				.ls_det_clr = { 0xe3d0, 11, 11, 0, 1 },
				.utmi_ls = { 0xe2ac, 26, 25, 0, 1 },
				.utmi_hstdet = { 0xe2ac, 27, 27, 0, 1 }
			}
		},
	},
	{ /* sentinel */ }
};

static const struct rockchip_usb2phy_cfg rk3528_phy_cfgs[] = {
	{
		.reg = 0xffdf0000,
		.num_ports = 2,
		.clkout_ctl = { 0x041c, 7, 2, 0, 0x27 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus = { 0x004c, 8, 0, 0, 0x1d1 },
				.bvalid_det_en = { 0x0074, 2, 2, 0, 1 },
				.bvalid_det_st = { 0x0078, 2, 2, 0, 1 },
				.bvalid_det_clr = { 0x007c, 2, 2, 0, 1 },
				.idfall_det_en = { 0x0074, 5, 5, 0, 1 },
				.idfall_det_st = { 0x0078, 5, 5, 0, 1 },
				.idfall_det_clr = { 0x007c, 5, 5, 0, 1 },
				.idrise_det_en = { 0x0074, 4, 4, 0, 1 },
				.idrise_det_st = { 0x0078, 4, 4, 0, 1 },
				.idrise_det_clr = { 0x007c, 4, 4, 0, 1 },
				.ls_det_en = { 0x0074, 0, 0, 0, 1 },
				.ls_det_st = { 0x0078, 0, 0, 0, 1 },
				.ls_det_clr = { 0x007c, 0, 0, 0, 1 },
				.utmi_avalid = { 0x006c, 1, 1, 0, 1 },
				.utmi_bvalid = { 0x006c, 0, 0, 0, 1 },
				.utmi_id = { 0x006c, 6, 6, 0, 1 },
				.utmi_ls = { 0x006c, 5, 4, 0, 1 },
			},
			[USB2PHY_PORT_HOST] = {
				.phy_sus = { 0x005c, 8, 0, 0x1d2, 0x1d1 },
				.ls_det_en = { 0x0090, 0, 0, 0, 1 },
				.ls_det_st = { 0x0094, 0, 0, 0, 1 },
				.ls_det_clr = { 0x0098, 0, 0, 0, 1 },
				.utmi_ls = { 0x006c, 13, 12, 0, 1 },
				.utmi_hstdet = { 0x006c, 15, 15, 0, 1 }
			}
		},
		.chg_det = {
			.opmode  = { 0x004c, 3, 0, 5, 1 },
			.cp_det  = { 0x006c, 19, 19, 0, 1 },
			.dcp_det = { 0x006c, 18, 18, 0, 1 },
			.dp_det  = { 0x006c, 20, 20, 0, 1 },
			.idm_sink_en = { 0x0058, 1, 1, 0, 1 },
			.idp_sink_en = { 0x0058, 0, 0, 0, 1 },
			.idp_src_en = { 0x0058, 2, 2, 0, 1 },
			.rdm_pdwn_en = { 0x0058, 3, 3, 0, 1 },
			.vdm_src_en = { 0x0058, 5, 5, 0, 1 },
			.vdp_src_en = { 0x0058, 4, 4, 0, 1 },
		},
	},
	{ /* sentinel */ }
};

static const struct rockchip_usb2phy_cfg rk3562_phy_cfgs[] = {
	{
		.reg = 0xff740000,
		.num_ports = 2,
		.clkout_ctl = { 0x0108, 4, 4, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus = { 0x0100, 8, 0, 0, 0x1d1 },
				.bvalid_det_en = { 0x0110, 2, 2, 0, 1 },
				.bvalid_det_st = { 0x0114, 2, 2, 0, 1 },
				.bvalid_det_clr = { 0x0118, 2, 2, 0, 1 },
				.idfall_det_en = { 0x0110, 5, 5, 0, 1 },
				.idfall_det_st = { 0x0114, 5, 5, 0, 1 },
				.idfall_det_clr = { 0x0118, 5, 5, 0, 1 },
				.idrise_det_en = { 0x0110, 4, 4, 0, 1 },
				.idrise_det_st = { 0x0114, 4, 4, 0, 1 },
				.idrise_det_clr = { 0x0118, 4, 4, 0, 1 },
				.ls_det_en = { 0x0110, 0, 0, 0, 1 },
				.ls_det_st = { 0x0114, 0, 0, 0, 1 },
				.ls_det_clr = { 0x0118, 0, 0, 0, 1 },
				.utmi_avalid = { 0x0120, 10, 10, 0, 1 },
				.utmi_bvalid = { 0x0120, 9, 9, 0, 1 },
				.utmi_ls = { 0x0120, 5, 4, 0, 1 },
			},
			[USB2PHY_PORT_HOST] = {
				.phy_sus = { 0x0104, 8, 0, 0x1d2, 0x1d1 },
				.ls_det_en = { 0x0110, 1, 1, 0, 1 },
				.ls_det_st = { 0x0114, 1, 1, 0, 1 },
				.ls_det_clr = { 0x0118, 1, 1, 0, 1 },
				.utmi_ls = { 0x0120, 17, 16, 0, 1 },
				.utmi_hstdet = { 0x0120, 19, 19, 0, 1 }
			}
		},
		.chg_det = {
			.cp_det  = { 0x0120, 24, 24, 0, 1 },
			.dcp_det = { 0x0120, 23, 23, 0, 1 },
			.dp_det  = { 0x0120, 25, 25, 0, 1 },
			.idm_sink_en = { 0x0108, 8, 8, 0, 1 },
			.idp_sink_en = { 0x0108, 7, 7, 0, 1 },
			.idp_src_en = { 0x0108, 9, 9, 0, 1 },
			.rdm_pdwn_en = { 0x0108, 10, 10, 0, 1 },
			.vdm_src_en = { 0x0108, 12, 12, 0, 1 },
			.vdp_src_en = { 0x0108, 11, 11, 0, 1 },
		},
	},
	{ /* sentinel */ }
};

#endif
