/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _ALLWINNER_USB2_INTERNAL_H
#define _ALLWINNER_USB2_INTERNAL_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<stdio.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/soc/clock.h>
#include<kernel/connections/gpio.h>
#include<kernel/soc/phy.h>
#include<kernel/power/regulator.h>
#include<kernel/soc/reset.h>
#include<kernel/core/spinlock.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<platform.h>

#define SUNXI_USB_MAX_PHYS             4U

#define SUNXI_USB_ISCR                 0x00U
#define SUNXI_USB_PHYCTL_A10           0x04U
#define SUNXI_USB_PHYCTL_A33           0x10U
#define SUNXI_USB_OTGCTL               0x20U
#define SUNXI_USB_HCI_PHY_CTL          0x10U

#define SUNXI_USB_PHYCTL_DATA          BIT(7)
#define SUNXI_USB_OTGCTL_ROUTE_MUSB    BIT(0)

#define SUNXI_USB_AHB_ICHR8_EN         BIT(10)
#define SUNXI_USB_AHB_INCR4_BURST_EN   BIT(9)
#define SUNXI_USB_AHB_INCRX_ALIGN_EN   BIT(8)
#define SUNXI_USB_ULPI_BYPASS_EN       BIT(0)
#define SUNXI_USB_EHCI_HS_FORCE        BIT(20)
#define SUNXI_USB_HSIC_CONNECT_INT     BIT(16)
#define SUNXI_USB_HSIC                 BIT(1)

#define SUNXI_USB_ISCR_ID_PULLUP_EN    BIT(17)
#define SUNXI_USB_ISCR_DPDM_PULLUP_EN  BIT(16)
#define SUNXI_USB_ISCR_FORCE_ID_MASK   (3U<<14)
#define SUNXI_USB_ISCR_FORCE_ID_LOW    (2U<<14)
#define SUNXI_USB_ISCR_FORCE_ID_HIGH   (3U<<14)
#define SUNXI_USB_ISCR_FORCE_VBUS_MASK (3U<<12)
#define SUNXI_USB_ISCR_FORCE_VBUS_LOW  (2U<<12)
#define SUNXI_USB_ISCR_FORCE_VBUS_HIGH (3U<<12)

#define SUNXI_USB_PHY_RES45_CAL_EN     0x0cU
#define SUNXI_USB_PHY_TX_AMPLITUDE     0x20U
#define SUNXI_USB_PHY_DISCON_THRESHOLD 0x2aU
#define SUNXI_USB_PHY_SQUELCH_DETECT   0x3cU

#define SUNXI_USB_PHY_CTL_VBUSVLDEXT   BIT(5)
#define SUNXI_USB_PHY_CTL_SIDDQ        BIT(3)
#define SUNXI_USB_PHY_CTL_H3_SIDDQ     BIT(1)

typedef struct sunxi_usb2_phy sunxi_usb2_phy;
typedef struct sunxi_usb2_lane sunxi_usb2_lane;

typedef struct sunxi_usb2_cfg{
	int hsic_index;
	uint8_t disc_threshold;
	uint8_t phyctl_offset;
	uint8_t missing_phys;
	uint32_t hci_phy_ctl_clear;
	bool dedicated_clocks;
	bool phy0_dual_route;
	bool needs_phy2_siddq;
	bool siddq_in_base;
	bool poll_vbusen;
}sunxi_usb2_cfg;

struct sunxi_usb2_lane{
	sunxi_usb2_phy*parent;
	phy generic;
	clk*clock;
	clk*clock2;
	reset_control*reset;
	regulator*vbus;
	uint8_t*pmu;
	unsigned index;
	unsigned resource_users;
	bool resources_on;
	bool vbus_on;
};

struct sunxi_usb2_phy{
	device*dev;
	const sunxi_usb2_cfg*cfg;
	uint8_t*base;
	size_t length;
	sunxi_usb2_lane lanes[SUNXI_USB_MAX_PHYS];
	phy*phys[SUNXI_USB_MAX_PHYS];
	phy_provider provider;
	gpio_desc*id_gpio;
	gpio_desc*vbus_gpio;
	spinlock register_lock;
	mutex resource_lock;
	phy_mode requested_mode;
	unsigned lane_count;
	bool provider_registered;
};

extern device_mem*sunxi_usb2_named_resource(device*dev,const char*name,unsigned fallback);
extern int sunxi_usb2_lane_resources_release(sunxi_usb2_lane*lane);
extern int sunxi_usb2_lane_vbus_disable(sunxi_usb2_lane*lane);
extern const phy_ops sunxi_usb2_ops;
extern phy*sunxi_usb2_xlate(phy_provider*provider,const uint32_t*args,unsigned count);
extern int sunxi_usb2_probe(device*dev);
extern int sunxi_usb2_remove(device*dev);

#endif
