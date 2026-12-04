/*
 * Copyright (C) 2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 */

#ifndef _KERNEL_PHY_H
#define _KERNEL_PHY_H
#include<stdbool.h>
#include<stdint.h>
#include<kernel/core/driver.h>
#include <kernel/task/sync.h>
#ifdef __cplusplus
extern "C"{
#endif

typedef struct phy phy;
typedef struct phy_ops phy_ops;
typedef struct phy_provider phy_provider;
typedef struct phy_configure_opts_hdmi phy_configure_opts_hdmi;
typedef struct phy_configure_opts_dp phy_configure_opts_dp;
typedef struct phy_configure_opts_mipi_dphy phy_configure_opts_mipi_dphy;
typedef struct phy_configure_opts_ufs phy_configure_opts_ufs;
typedef struct phy_configure_opts_pcie phy_configure_opts_pcie;
typedef struct phy_hdmi_controller_ops phy_hdmi_controller_ops;

#define PHY_HDMI_MODE_TMDS 0U
#define PHY_HDMI_MODE_FRL  1U
#define PHY_SUBMODE_DP      0U
#define PHY_SUBMODE_EDP     1U
#define PHY_USB_ORIENTATION_UNKNOWN 0U
#define PHY_USB_ORIENTATION_NORMAL  1U
#define PHY_USB_ORIENTATION_REVERSE 2U

typedef enum phy_mode{
	PHY_MODE_INVALID,
	PHY_MODE_USB_HOST,
	PHY_MODE_USB_HOST_LS,
	PHY_MODE_USB_HOST_FS,
	PHY_MODE_USB_HOST_HS,
	PHY_MODE_USB_HOST_SS,
	PHY_MODE_USB_DEVICE,
	PHY_MODE_USB_DEVICE_LS,
	PHY_MODE_USB_DEVICE_FS,
	PHY_MODE_USB_DEVICE_HS,
	PHY_MODE_USB_DEVICE_SS,
	PHY_MODE_USB_OTG,
	PHY_MODE_HDMI,
	PHY_MODE_MIPI_DPHY,
	PHY_MODE_DP,
	PHY_MODE_PCIE,
	PHY_MODE_UFS_HS_A,
	PHY_MODE_UFS_HS_B,
	PHY_MODE_LVDS,
}phy_mode;

/* PCIe controller role passed as the PHY submode. */
#define PHY_MODE_PCIE_RC          20U
#define PHY_MODE_PCIE_EP          21U
#define PHY_MODE_PCIE_BIFURCATION 22U

#if defined(HAVE_bool)&&defined(HAVE_uint8_t)&&defined(HAVE_uint16_t)&&\
	defined(HAVE_uint32_t)&&defined(HAVE_uint64_t)
struct phy_hdmi_controller_ops{
	int(*i2c_set_addr)(void*controller,uint8_t address);
	int(*i2c_write)(void*controller,uint16_t data,uint8_t address);
	void(*gen2_pddq)(void*controller,bool enable);
	void(*gen2_txpwron)(void*controller,bool enable);
	void(*gen2_reset)(void*controller);
};

struct phy_configure_opts_hdmi{
	uint64_t pixel_clock;
	uint32_t flags;
	void*controller;
	const phy_hdmi_controller_ops*controller_ops;
	/* TMDS character rate may differ from the pixel clock for deep color. */
	uint64_t tmds_char_rate;
	unsigned bpc;
	/* FRL parameters are used when the PHY HDMI submode is FRL. */
	uint8_t frl_rate_per_lane;
	uint8_t frl_lanes;
};

struct phy_configure_opts_dp{
	unsigned link_rate;
	unsigned lanes;
	unsigned voltage[4];
	unsigned pre[4];
	bool ssc:1;
	bool set_rate:1;
	bool set_lanes:1;
	bool set_voltages:1;
};

/* MIPI D-PHY v1.2 timing parameters. Time values are in picoseconds. */
struct phy_configure_opts_mipi_dphy{
	uint32_t clk_miss;
	uint32_t clk_post;
	uint32_t clk_pre;
	uint32_t clk_prepare;
	uint32_t clk_settle;
	uint32_t clk_term_en;
	uint32_t clk_trail;
	uint32_t clk_zero;
	uint32_t d_term_en;
	uint32_t eot;
	uint32_t hs_exit;
	uint32_t hs_prepare;
	uint32_t hs_settle;
	uint32_t hs_skip;
	uint32_t hs_trail;
	uint32_t hs_zero;
	uint32_t init;
	uint32_t lpx;
	uint32_t ta_get;
	uint32_t ta_go;
	uint32_t ta_sure;
	uint32_t wakeup;
	uint64_t hs_clk_rate;
	uint64_t lp_clk_rate;
	uint8_t lanes;
};

struct phy_configure_opts_ufs{
	bool set_rx_linecfg;
	bool rx_linecfg_enabled;
};

struct phy_configure_opts_pcie{
	unsigned lanes;
};

extern int phy_mipi_dphy_get_default_config(uint64_t pixel_clock,unsigned bpp,unsigned lanes,phy_configure_opts_mipi_dphy*config);
extern int phy_mipi_dphy_get_default_config_for_hsclk(uint64_t hs_clk_rate,unsigned lanes,phy_configure_opts_mipi_dphy*config);
extern int phy_mipi_dphy_config_validate(const phy_configure_opts_mipi_dphy*config);
#endif

#if defined(HAVE_device)&&defined(HAVE_uint32_t)&&defined(HAVE_uint64_t)&&defined(HAVE_bool)
enum phy_cleanup_phase {
	PHY_CLEANUP_INIT = BIT(0),
	PHY_CLEANUP_POWER = BIT(1),
};

struct phy_ops{
	int(*init)(phy*lane);
	void(*exit)(phy*lane);
	int(*power_on)(phy*lane);
	void(*power_off)(phy*lane);
	int(*set_mode)(phy*lane,phy_mode mode,unsigned submode);
	int(*configure)(phy*lane,const void*options);
	int(*apply_usb_config)(phy*lane,unsigned*generation,bool*retrain);
	int(*finish_usb_config)(phy*lane,bool commit);
	int (*exit_checked)(phy *lane);
	int (*power_off_checked)(phy *lane);
};

struct phy{
	device*dev;
	device*consumer;
	const phy_ops*ops;
	void*private;
	uint32_t id;
	/* Some bindings expose each PHY as a child of the provider node. */
	int of_node;
	unsigned init_count;
	unsigned power_count;
	phy_mode mode;
	unsigned submode;
	bool registered;
	bool of_node_valid;
	phy_provider *provider;
	unsigned int get_count;
	unsigned int active_ops;
	unsigned int cleanup_pending;
	unsigned int transition;
	unsigned int usb_orientation_generation;
	bool usb_orientation_events;
};

typedef phy*(*phy_xlate_fn)(
	phy_provider*provider,const uint32_t*args,unsigned count
);

struct phy_provider{
	device*dev;
	phy**phys;
	unsigned count;
	unsigned cells;
	phy_xlate_fn xlate;
	phy_provider*next;
	bool registered;
	mutex lock;
	unsigned int active_ops;
};

extern int phy_provider_register(phy_provider*provider);
extern int phy_provider_unregister(phy_provider*provider);
extern phy*phy_get(device*consumer,const char*name);
extern phy*phy_get_optional(device*consumer,const char*name);
extern phy*phy_get_fixed(device*consumer,const char*property,unsigned index,unsigned cells);
extern phy*phy_get_fixed_from_node(device*consumer,of_node*node,const char*property,unsigned index,unsigned cells);
int phy_put_checked(phy *lane);
int phy_exit_checked(phy *lane);
int phy_power_off_checked(phy *lane);
/* Init/on callbacks mark failed rollback before returning their error. */
int phy_mark_cleanup_pending(phy *lane, unsigned int phases);
bool phy_cleanup_pending(phy *lane, unsigned int phases);
extern void phy_put(phy*lane);
extern int phy_init(phy*lane);
extern void phy_exit(phy*lane);
extern int phy_power_on(phy*lane);
extern void phy_power_off(phy*lane);
extern int phy_set_mode(phy*lane,phy_mode mode,unsigned submode);
extern int phy_configure(phy*lane,const void*options);
/* The USB controller must be quiesced before applying a pending PHY change. */
extern int phy_apply_usb_config(phy*lane,unsigned*generation,bool*retrain);
extern int phy_finish_usb_config(phy*lane,bool commit);
#endif

#ifdef __cplusplus
}
#endif
#endif
