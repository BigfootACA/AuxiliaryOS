/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_INNO_USB2_RK3568_RV1108_H
#define KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_INNO_USB2_RK3568_RV1108_H

#include"../rockchip-usb2phy.h"
/* RK3568 through RV1108 configuration groups. */

static const struct rockchip_usb2phy_cfg rk3568_phy_cfgs[] = {
	{
		.reg = 0xfe8a0000,
		.num_ports = 2,
		.clkout_ctl = { 0x0008, 4, 4, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus = { 0x0000, 8, 0, 0, 0x1d1 },
				.bvalid_det_en = { 0x0080, 3, 2, 0, 3 },
				.bvalid_det_st = { 0x0084, 3, 2, 0, 3 },
				.bvalid_det_clr = { 0x0088, 3, 2, 0, 3 },
				.idfall_det_en = { 0x0080, 5, 5, 0, 1 },
				.idfall_det_st = { 0x0084, 5, 5, 0, 1 },
				.idfall_det_clr = { 0x0088, 5, 5, 0, 1 },
				.idrise_det_en = { 0x0080, 4, 4, 0, 1 },
				.idrise_det_st = { 0x0084, 4, 4, 0, 1 },
				.idrise_det_clr = { 0x0088, 4, 4, 0, 1 },
				.utmi_avalid = { 0x00c0, 10, 10, 0, 1 },
				.utmi_bvalid = { 0x00c0, 9, 9, 0, 1 },
				.utmi_id = { 0x00c0, 6, 6, 0, 1 },
			},
			[USB2PHY_PORT_HOST] = {
				/* Select suspend control from controller */
				.phy_sus = { 0x0004, 8, 0, 0x1d2, 0x1d2 },
				.ls_det_en = { 0x0080, 1, 1, 0, 1 },
				.ls_det_st = { 0x0084, 1, 1, 0, 1 },
				.ls_det_clr = { 0x0088, 1, 1, 0, 1 },
				.utmi_ls = { 0x00c0, 17, 16, 0, 1 },
				.utmi_hstdet = { 0x00c0, 19, 19, 0, 1 }
			}
		},
		.chg_det = {
			.opmode  = { 0x0000, 3, 0, 5, 1 },
			.cp_det  = { 0x00c0, 24, 24, 0, 1 },
			.dcp_det = { 0x00c0, 23, 23, 0, 1 },
			.dp_det  = { 0x00c0, 25, 25, 0, 1 },
			.idm_sink_en = { 0x0008, 8, 8, 0, 1 },
			.idp_sink_en = { 0x0008, 7, 7, 0, 1 },
			.idp_src_en = { 0x0008, 9, 9, 0, 1 },
			.rdm_pdwn_en = { 0x0008, 10, 10, 0, 1 },
			.vdm_src_en = { 0x0008, 12, 12, 0, 1 },
			.vdp_src_en = { 0x0008, 11, 11, 0, 1 },
		},
	},
	{
		.reg = 0xfe8b0000,
		.num_ports = 2,
		.clkout_ctl = { 0x0008, 4, 4, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus = { 0x0000, 8, 0, 0x1d2, 0x1d1 },
				.ls_det_en = { 0x0080, 0, 0, 0, 1 },
				.ls_det_st = { 0x0084, 0, 0, 0, 1 },
				.ls_det_clr = { 0x0088, 0, 0, 0, 1 },
				.utmi_ls = { 0x00c0, 5, 4, 0, 1 },
				.utmi_hstdet = { 0x00c0, 7, 7, 0, 1 }
			},
			[USB2PHY_PORT_HOST] = {
				.phy_sus = { 0x0004, 8, 0, 0x1d2, 0x1d1 },
				.ls_det_en = { 0x0080, 1, 1, 0, 1 },
				.ls_det_st = { 0x0084, 1, 1, 0, 1 },
				.ls_det_clr = { 0x0088, 1, 1, 0, 1 },
				.utmi_ls = { 0x00c0, 17, 16, 0, 1 },
				.utmi_hstdet = { 0x00c0, 19, 19, 0, 1 }
			}
		},
	},
	{ /* sentinel */ }
};

static const struct rockchip_usb2phy_cfg rk3576_phy_cfgs[] = {
	{
		.reg = 0x0,
		.num_ports = 1,
		.phy_tuning = rk3576_usb2phy_tuning,
		.clkout_ctl = { 0x0008, 0, 0, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus = { 0x0000, 8, 0, 0, 0x1d1 },
				.bvalid_det_en = { 0x00c0, 1, 1, 0, 1 },
				.bvalid_det_st = { 0x00c4, 1, 1, 0, 1 },
				.bvalid_det_clr = { 0x00c8, 1, 1, 0, 1 },
				.ls_det_en = { 0x00c0, 0, 0, 0, 1 },
				.ls_det_st = { 0x00c4, 0, 0, 0, 1 },
				.ls_det_clr = { 0x00c8, 0, 0, 0, 1 },
				.disfall_en = { 0x00c0, 6, 6, 0, 1 },
				.disfall_st = { 0x00c4, 6, 6, 0, 1 },
				.disfall_clr = { 0x00c8, 6, 6, 0, 1 },
				.disrise_en = { 0x00c0, 5, 5, 0, 1 },
				.disrise_st = { 0x00c4, 5, 5, 0, 1 },
				.disrise_clr = { 0x00c8, 5, 5, 0, 1 },
				.utmi_avalid = { 0x0080, 1, 1, 0, 1 },
				.utmi_bvalid = { 0x0080, 0, 0, 0, 1 },
				.utmi_ls = { 0x0080, 5, 4, 0, 1 },
			}
		},
		.chg_det = {
			.cp_det  = { 0x0080, 8, 8, 0, 1 },
			.dcp_det = { 0x0080, 8, 8, 0, 1 },
			.dp_det  = { 0x0080, 9, 9, 1, 0 },
			.idm_sink_en = { 0x0010, 5, 5, 1, 0 },
			.idp_sink_en = { 0x0010, 5, 5, 0, 1 },
			.idp_src_en = { 0x0010, 14, 14, 0, 1 },
			.rdm_pdwn_en = { 0x0010, 14, 14, 0, 1 },
			.vdm_src_en = { 0x0010, 7, 6, 0, 3 },
			.vdp_src_en = { 0x0010, 7, 6, 0, 3 },
		},
	},
	{
		.reg = 0x2000,
		.num_ports = 1,
		.phy_tuning = rk3576_usb2phy_tuning,
		.clkout_ctl = { 0x2008, 0, 0, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus = { 0x2000, 8, 0, 0, 0x1d1 },
				.bvalid_det_en = { 0x20c0, 1, 1, 0, 1 },
				.bvalid_det_st = { 0x20c4, 1, 1, 0, 1 },
				.bvalid_det_clr = { 0x20c8, 1, 1, 0, 1 },
				.ls_det_en = { 0x20c0, 0, 0, 0, 1 },
				.ls_det_st = { 0x20c4, 0, 0, 0, 1 },
				.ls_det_clr = { 0x20c8, 0, 0, 0, 1 },
				.disfall_en = { 0x20c0, 6, 6, 0, 1 },
				.disfall_st = { 0x20c4, 6, 6, 0, 1 },
				.disfall_clr = { 0x20c8, 6, 6, 0, 1 },
				.disrise_en = { 0x20c0, 5, 5, 0, 1 },
				.disrise_st = { 0x20c4, 5, 5, 0, 1 },
				.disrise_clr = { 0x20c8, 5, 5, 0, 1 },
				.utmi_avalid = { 0x2080, 1, 1, 0, 1 },
				.utmi_bvalid = { 0x2080, 0, 0, 0, 1 },
				.utmi_ls = { 0x2080, 5, 4, 0, 1 },
			}
		},
		.chg_det = {
			.cp_det  = { 0x2080, 8, 8, 0, 1 },
			.dcp_det = { 0x2080, 8, 8, 0, 1 },
			.dp_det  = { 0x2080, 9, 9, 1, 0 },
			.idm_sink_en = { 0x2010, 5, 5, 1, 0 },
			.idp_sink_en = { 0x2010, 5, 5, 0, 1 },
			.idp_src_en = { 0x2010, 14, 14, 0, 1 },
			.rdm_pdwn_en = { 0x2010, 14, 14, 0, 1 },
			.vdm_src_en = { 0x2010, 7, 6, 0, 3 },
			.vdp_src_en = { 0x2010, 7, 6, 0, 3 },
		},
	},
	{ /* sentinel */ }
};

static const struct rockchip_usb2phy_cfg rk3588_phy_cfgs[] = {
	{
		.reg = 0x0000,
		.num_ports = 1,
		.phy_tuning = rk3588_usb2phy_tuning,
		.clkout_ctl = { 0x0000, 0, 0, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus = { 0x000c, 11, 11, 0, 1 },
				.bvalid_det_en = { 0x0080, 1, 1, 0, 1 },
				.bvalid_det_st = { 0x0084, 1, 1, 0, 1 },
				.bvalid_det_clr = { 0x0088, 1, 1, 0, 1 },
				.ls_det_en = { 0x0080, 0, 0, 0, 1 },
				.ls_det_st = { 0x0084, 0, 0, 0, 1 },
				.ls_det_clr = { 0x0088, 0, 0, 0, 1 },
				.disfall_en = { 0x0080, 6, 6, 0, 1 },
				.disfall_st = { 0x0084, 6, 6, 0, 1 },
				.disfall_clr = { 0x0088, 6, 6, 0, 1 },
				.disrise_en = { 0x0080, 5, 5, 0, 1 },
				.disrise_st = { 0x0084, 5, 5, 0, 1 },
				.disrise_clr = { 0x0088, 5, 5, 0, 1 },
				.utmi_avalid = { 0x00c0, 7, 7, 0, 1 },
				.utmi_bvalid = { 0x00c0, 6, 6, 0, 1 },
				.utmi_ls = { 0x00c0, 10, 9, 0, 1 },
			}
		},
		.chg_det = {
			.cp_det  = { 0x00c0, 0, 0, 0, 1 },
			.dcp_det = { 0x00c0, 0, 0, 0, 1 },
			.dp_det  = { 0x00c0, 1, 1, 1, 0 },
			.idm_sink_en = { 0x0008, 5, 5, 1, 0 },
			.idp_sink_en = { 0x0008, 5, 5, 0, 1 },
			.idp_src_en = { 0x0008, 14, 14, 0, 1 },
			.rdm_pdwn_en = { 0x0008, 14, 14, 0, 1 },
			.vdm_src_en = { 0x0008, 7, 6, 0, 3 },
			.vdp_src_en = { 0x0008, 7, 6, 0, 3 },
		},
	},
	{
		.reg = 0x4000,
		.num_ports = 1,
		.phy_tuning = rk3588_usb2phy_tuning,
		.clkout_ctl = { 0x0000, 0, 0, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus = { 0x000c, 11, 11, 0, 1 },
				.bvalid_det_en = { 0x0080, 1, 1, 0, 1 },
				.bvalid_det_st = { 0x0084, 1, 1, 0, 1 },
				.bvalid_det_clr = { 0x0088, 1, 1, 0, 1 },
				.ls_det_en = { 0x0080, 0, 0, 0, 1 },
				.ls_det_st = { 0x0084, 0, 0, 0, 1 },
				.ls_det_clr = { 0x0088, 0, 0, 0, 1 },
				.disfall_en = { 0x0080, 6, 6, 0, 1 },
				.disfall_st = { 0x0084, 6, 6, 0, 1 },
				.disfall_clr = { 0x0088, 6, 6, 0, 1 },
				.disrise_en = { 0x0080, 5, 5, 0, 1 },
				.disrise_st = { 0x0084, 5, 5, 0, 1 },
				.disrise_clr = { 0x0088, 5, 5, 0, 1 },
				.utmi_avalid = { 0x00c0, 7, 7, 0, 1 },
				.utmi_bvalid = { 0x00c0, 6, 6, 0, 1 },
				.utmi_ls = { 0x00c0, 10, 9, 0, 1 },
			}
		},
		.chg_det = {
			.cp_det  = { 0x00c0, 0, 0, 0, 1 },
			.dcp_det = { 0x00c0, 0, 0, 0, 1 },
			.dp_det  = { 0x00c0, 1, 1, 1, 0 },
			.idm_sink_en = { 0x0008, 5, 5, 1, 0 },
			.idp_sink_en = { 0x0008, 5, 5, 0, 1 },
			.idp_src_en = { 0x0008, 14, 14, 0, 1 },
			.rdm_pdwn_en = { 0x0008, 14, 14, 0, 1 },
			.vdm_src_en = { 0x0008, 7, 6, 0, 3 },
			.vdp_src_en = { 0x0008, 7, 6, 0, 3 },
		},
	},
	{
		.reg = 0x8000,
		.num_ports = 1,
		.phy_tuning = rk3588_usb2phy_tuning,
		.clkout_ctl = { 0x0000, 0, 0, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_HOST] = {
				.phy_sus = { 0x0008, 2, 2, 0, 1 },
				.ls_det_en = { 0x0080, 0, 0, 0, 1 },
				.ls_det_st = { 0x0084, 0, 0, 0, 1 },
				.ls_det_clr = { 0x0088, 0, 0, 0, 1 },
				.disfall_en = { 0x0080, 6, 6, 0, 1 },
				.disfall_st = { 0x0084, 6, 6, 0, 1 },
				.disfall_clr = { 0x0088, 6, 6, 0, 1 },
				.disrise_en = { 0x0080, 5, 5, 0, 1 },
				.disrise_st = { 0x0084, 5, 5, 0, 1 },
				.disrise_clr = { 0x0088, 5, 5, 0, 1 },
				.utmi_ls = { 0x00c0, 10, 9, 0, 1 },
			}
		},
	},
	{
		.reg = 0xc000,
		.num_ports = 1,
		.phy_tuning = rk3588_usb2phy_tuning,
		.clkout_ctl = { 0x0000, 0, 0, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_HOST] = {
				.phy_sus = { 0x0008, 2, 2, 0, 1 },
				.ls_det_en = { 0x0080, 0, 0, 0, 1 },
				.ls_det_st = { 0x0084, 0, 0, 0, 1 },
				.ls_det_clr = { 0x0088, 0, 0, 0, 1 },
				.disfall_en = { 0x0080, 6, 6, 0, 1 },
				.disfall_st = { 0x0084, 6, 6, 0, 1 },
				.disfall_clr = { 0x0088, 6, 6, 0, 1 },
				.disrise_en = { 0x0080, 5, 5, 0, 1 },
				.disrise_st = { 0x0084, 5, 5, 0, 1 },
				.disrise_clr = { 0x0088, 5, 5, 0, 1 },
				.utmi_ls = { 0x00c0, 10, 9, 0, 1 },
			}
		},
	},
	{ /* sentinel */ }
};

static const struct rockchip_usb2phy_cfg rv1108_phy_cfgs[] = {
	{
		.reg = 0x100,
		.num_ports = 2,
		.clkout_ctl = { 0x108, 4, 4, 1, 0 },
		.port_cfgs = {
			[USB2PHY_PORT_OTG] = {
				.phy_sus = { 0x0100, 15, 0, 0, 0x1d1 },
				.bvalid_det_en = { 0x0680, 3, 3, 0, 1 },
				.bvalid_det_st = { 0x0690, 3, 3, 0, 1 },
				.bvalid_det_clr = { 0x06a0, 3, 3, 0, 1 },
				.ls_det_en = { 0x0680, 2, 2, 0, 1 },
				.ls_det_st = { 0x0690, 2, 2, 0, 1 },
				.ls_det_clr = { 0x06a0, 2, 2, 0, 1 },
				.utmi_bvalid = { 0x0804, 10, 10, 0, 1 },
				.utmi_ls = { 0x0804, 13, 12, 0, 1 },
			},
			[USB2PHY_PORT_HOST] = {
				.phy_sus = { 0x0104, 15, 0, 0, 0x1d1 },
				.ls_det_en = { 0x0680, 4, 4, 0, 1 },
				.ls_det_st = { 0x0690, 4, 4, 0, 1 },
				.ls_det_clr = { 0x06a0, 4, 4, 0, 1 },
				.utmi_ls = { 0x0804, 9, 8, 0, 1 },
				.utmi_hstdet = { 0x0804, 7, 7, 0, 1 }
			}
		},
		.chg_det = {
			.opmode  = { 0x0100, 3, 0, 5, 1 },
			.cp_det  = { 0x0804, 1, 1, 0, 1 },
			.dcp_det = { 0x0804, 0, 0, 0, 1 },
			.dp_det  = { 0x0804, 2, 2, 0, 1 },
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
