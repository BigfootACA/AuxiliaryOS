/* SPDX-License-Identifier: GPL-2.0-or-later */

#define TAG "allwinner-usb2phy"
#include"allwinner-usb2-internal.h"

static const sunxi_usb2_cfg suniv_f1c100s_cfg={
	.disc_threshold=3,
	.phyctl_offset=SUNXI_USB_PHYCTL_A10,
	.dedicated_clocks=true,
};

static const sunxi_usb2_cfg sun4i_a10_cfg={
	.disc_threshold=3,
	.phyctl_offset=SUNXI_USB_PHYCTL_A10,
};

static const sunxi_usb2_cfg sun5i_a13_cfg={
	.disc_threshold=2,
	.phyctl_offset=SUNXI_USB_PHYCTL_A10,
};

static const sunxi_usb2_cfg sun6i_a31_cfg={
	.disc_threshold=3,
	.phyctl_offset=SUNXI_USB_PHYCTL_A10,
	.dedicated_clocks=true,
	.poll_vbusen=true,
};

static const sunxi_usb2_cfg sun7i_a20_cfg={
	.disc_threshold=2,
	.phyctl_offset=SUNXI_USB_PHYCTL_A10,
};

static const sunxi_usb2_cfg sun8i_a23_cfg={
	.disc_threshold=3,
	.phyctl_offset=SUNXI_USB_PHYCTL_A10,
	.dedicated_clocks=true,
	.poll_vbusen=true,
};

static const sunxi_usb2_cfg sun8i_a33_cfg={
	.disc_threshold=3,
	.phyctl_offset=SUNXI_USB_PHYCTL_A33,
	.dedicated_clocks=true,
	.poll_vbusen=true,
};

static const sunxi_usb2_cfg sun8i_a83t_cfg={
	.hsic_index=2,
	.phyctl_offset=SUNXI_USB_PHYCTL_A33,
	.dedicated_clocks=true,
	.siddq_in_base=true,
};

static const sunxi_usb2_cfg sun8i_h3_cfg={
	.disc_threshold=3,
	.phyctl_offset=SUNXI_USB_PHYCTL_A33,
	.hci_phy_ctl_clear=SUNXI_USB_PHY_CTL_H3_SIDDQ,
	.dedicated_clocks=true,
	.phy0_dual_route=true,
};

static const sunxi_usb2_cfg sun8i_r40_cfg={
	.disc_threshold=3,
	.phyctl_offset=SUNXI_USB_PHYCTL_A33,
	.hci_phy_ctl_clear=SUNXI_USB_PHY_CTL_H3_SIDDQ,
	.dedicated_clocks=true,
	.phy0_dual_route=true,
};

static const sunxi_usb2_cfg sun8i_v3s_cfg={
	.disc_threshold=3,
	.phyctl_offset=SUNXI_USB_PHYCTL_A33,
	.hci_phy_ctl_clear=SUNXI_USB_PHY_CTL_H3_SIDDQ,
	.dedicated_clocks=true,
	.phy0_dual_route=true,
};

static const sunxi_usb2_cfg sun20i_d1_cfg={
	.phyctl_offset=SUNXI_USB_PHYCTL_A33,
	.hci_phy_ctl_clear=SUNXI_USB_PHY_CTL_SIDDQ,
	.dedicated_clocks=true,
	.phy0_dual_route=true,
	.siddq_in_base=true,
};

static const sunxi_usb2_cfg sun50i_a64_cfg={
	.disc_threshold=3,
	.phyctl_offset=SUNXI_USB_PHYCTL_A33,
	.hci_phy_ctl_clear=SUNXI_USB_PHY_CTL_H3_SIDDQ,
	.dedicated_clocks=true,
	.phy0_dual_route=true,
};

static const sunxi_usb2_cfg sun50i_h6_cfg={
	.phyctl_offset=SUNXI_USB_PHYCTL_A33,
	.missing_phys=BIT(1)|BIT(2),
	.dedicated_clocks=true,
	.phy0_dual_route=true,
	.siddq_in_base=true,
};

static const sunxi_usb2_cfg sun50i_h616_cfg={
	.disc_threshold=3,
	.phyctl_offset=SUNXI_USB_PHYCTL_A33,
	.hci_phy_ctl_clear=SUNXI_USB_PHY_CTL_SIDDQ,
	.dedicated_clocks=true,
	.phy0_dual_route=true,
	.needs_phy2_siddq=true,
	.siddq_in_base=true,
};

static of_match sunxi_usb2_of_match[]={
	{"allwinner,sun4i-a10-usb-phy",&sun4i_a10_cfg},
	{"allwinner,sun5i-a13-usb-phy",&sun5i_a13_cfg},
	{"allwinner,sun6i-a31-usb-phy",&sun6i_a31_cfg},
	{"allwinner,sun7i-a20-usb-phy",&sun7i_a20_cfg},
	{"allwinner,sun8i-a23-usb-phy",&sun8i_a23_cfg},
	{"allwinner,sun8i-a33-usb-phy",&sun8i_a33_cfg},
	{"allwinner,sun8i-a83t-usb-phy",&sun8i_a83t_cfg},
	{"allwinner,sun8i-h3-usb-phy",&sun8i_h3_cfg},
	{"allwinner,sun8i-r40-usb-phy",&sun8i_r40_cfg},
	{"allwinner,sun8i-v3s-usb-phy",&sun8i_v3s_cfg},
	{"allwinner,sun20i-d1-usb-phy",&sun20i_d1_cfg},
	{"allwinner,sun50i-a64-usb-phy",&sun50i_a64_cfg},
	{"allwinner,sun50i-h6-usb-phy",&sun50i_h6_cfg},
	{"allwinner,sun50i-h616-usb-phy",&sun50i_h616_cfg},
	{"allwinner,suniv-f1c100s-usb-phy",&suniv_f1c100s_cfg},
	{NULL,NULL},
};

static driver sunxi_usb2_driver={
	.id="allwinner-usb2phy",
	.name="Allwinner USB2 PHY",
	.type=DRIVER_GENERIC,
	.data_size=sizeof(sunxi_usb2_phy),
	.probe=sunxi_usb2_probe,
	.remove=sunxi_usb2_remove,
	.of=sunxi_usb2_of_match,
	.features={
		.mmio=true,
		.translatable=true,
	},
};

REGISTER_DRIVER(sunxi_usb2_driver);
