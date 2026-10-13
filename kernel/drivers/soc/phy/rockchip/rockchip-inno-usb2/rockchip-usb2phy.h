/* SPDX-License-Identifier: GPL-2.0-or-later */

#ifndef KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_USB2PHY_H
#define KERNEL_DRIVERS_SOC_PHY_ROCKCHIP_USB2PHY_H

#define TAG "rockchip-usb2phy"
#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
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

#define BIT_WRITEABLE_SHIFT 16
#define ROCKCHIP_USB2PHY_MAX_CLOCKS 8
#define RK_GENMASK(_hi,_lo) \
	((uint32_t)BITMASK_SHIFT((_hi)-(_lo)+1,(_lo)))

typedef struct rockchip_usb2phy rockchip_usb2phy;
typedef struct rockchip_usb2phy_port rockchip_usb2phy_port;

enum rockchip_usb2phy_port_id{
	USB2PHY_PORT_OTG,
	USB2PHY_PORT_HOST,
	USB2PHY_NUM_PORTS,
};

struct usb2phy_reg{
	unsigned offset;
	unsigned bitend;
	unsigned bitstart;
	unsigned disable;
	unsigned enable;
};

struct rockchip_chg_det_reg{
	struct usb2phy_reg cp_det;
	struct usb2phy_reg dcp_det;
	struct usb2phy_reg dp_det;
	struct usb2phy_reg idm_sink_en;
	struct usb2phy_reg idp_sink_en;
	struct usb2phy_reg idp_src_en;
	struct usb2phy_reg rdm_pdwn_en;
	struct usb2phy_reg vdm_src_en;
	struct usb2phy_reg vdp_src_en;
	struct usb2phy_reg opmode;
};

struct rockchip_usb2phy_port_cfg{
	struct usb2phy_reg phy_sus;
	struct usb2phy_reg bvalid_det_en;
	struct usb2phy_reg bvalid_det_st;
	struct usb2phy_reg bvalid_det_clr;
	struct usb2phy_reg disfall_en;
	struct usb2phy_reg disfall_st;
	struct usb2phy_reg disfall_clr;
	struct usb2phy_reg disrise_en;
	struct usb2phy_reg disrise_st;
	struct usb2phy_reg disrise_clr;
	struct usb2phy_reg idfall_det_en;
	struct usb2phy_reg idfall_det_st;
	struct usb2phy_reg idfall_det_clr;
	struct usb2phy_reg idrise_det_en;
	struct usb2phy_reg idrise_det_st;
	struct usb2phy_reg idrise_det_clr;
	struct usb2phy_reg ls_det_en;
	struct usb2phy_reg ls_det_st;
	struct usb2phy_reg ls_det_clr;
	struct usb2phy_reg utmi_avalid;
	struct usb2phy_reg utmi_bvalid;
	struct usb2phy_reg utmi_id;
	struct usb2phy_reg utmi_ls;
	struct usb2phy_reg utmi_hstdet;
};

struct rockchip_usb2phy_cfg{
	unsigned reg;
	unsigned num_ports;
	int(*phy_tuning)(rockchip_usb2phy*rphy);
	struct usb2phy_reg clkout_ctl;
	const struct rockchip_usb2phy_port_cfg port_cfgs[USB2PHY_NUM_PORTS];
	const struct rockchip_chg_det_reg chg_det;
};

typedef struct rockchip_usb2phy_cfg_set{
	const struct rockchip_usb2phy_cfg*cfgs;
	unsigned count;
}rockchip_usb2phy_cfg_set;

struct rockchip_usb2phy_port{
	rockchip_usb2phy*rphy;
	const struct rockchip_usb2phy_port_cfg*cfg;
	device supply_consumer;
	regulator*supply;
	phy lane;
	unsigned id;
	bool suspended;
};

struct rockchip_usb2phy{
	device*dev;
	regmap*grf;
	const struct rockchip_usb2phy_cfg*cfg;
	reset_control*reset;
	clk*input_clocks[ROCKCHIP_USB2PHY_MAX_CLOCKS];
	unsigned input_clock_count;
	rockchip_usb2phy_port ports[USB2PHY_NUM_PORTS];
	phy*lanes[USB2PHY_NUM_PORTS];
	phy_provider provider;
	char clk_name[64];
	clk_hw clk480m_hw;
	clk_hw*clk480m_parent[1];
	clk_hw*clock_hws[1];
	clk internal_clk;
	clk_provider clock_provider;
	bool clock_hw_registered;
	bool clock_provider_registered;
};

extern int rk3128_usb2phy_tuning(rockchip_usb2phy*rphy);
extern int rk3576_usb2phy_tuning(rockchip_usb2phy*rphy);
extern int rk3588_usb2phy_tuning(rockchip_usb2phy*rphy);
extern int rockchip_usb2phy_probe(device*dev);

#endif
