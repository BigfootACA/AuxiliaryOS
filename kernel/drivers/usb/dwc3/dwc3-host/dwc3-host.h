/*
 * Copyright (C) 2023-2026 BigfootACA <bigfoot@classfun.cn>
 * SPDX-License-Identifier: LGPL-3.0-or-later
 * DWC3 dual-role host integration private definitions
 */

#ifndef KERNEL_DRIVERS_USB_DWC3_DWC3_HOST_DWC3_HOST_H
#define KERNEL_DRIVERS_USB_DWC3_DWC3_HOST_DWC3_HOST_H

#include<defines.h>
#include<assert.h>
#include<errno.h>
#include<limits.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<list.h>
#include<libfdt.h>
#include<kernel/core/kernel.h>
#include<kernel/core/log.h>
#include<kernel/task/task.h>
#include<kernel/task/sync.h>
#include<kernel/mm/mmio.h>
#include<kernel/core/fdt.h>
#include<kernel/core/of.h>
#include<kernel/core/sections.h>
#include<kernel/core/initdata.h>
#include<kernel/core/driver.h>
#include<kernel/usb/usb.h>
#include<kernel/soc/dma-handoff.h>
#include<kernel/soc/iommu.h>
#include<kernel/core/device-handoff.h>
#include<platform.h>
#include"../../host/xhci.h"
#include"../dwc3-qcom.h"
#include"../dwc3-gadget.h"

#define DWC3_GCTL                       0xc110
#define DWC3_GUCTL1                     0xc11c
#define DWC3_GSNPSID                    0xc120
#define DWC3_GHWPARAMS0                 0xc140
#define DWC3_GHWPARAMS3                 0xc14c
#define DWC3_VER_NUMBER                 0xc1a0
#define DWC3_GUSB2PHYCFG(n)             (0xc200U+(n)*4U)
#define DWC3_GUSB3PIPECTL(n)            (0xc2c0U+(n)*4U)
#define DWC3_DCTL                       0xc704U
#define DWC3_GCTL_PRTCAP_MASK           (3U<<12)
#define DWC3_GCTL_PRTCAP_HOST           BIT(12)
#define DWC3_GCTL_PRTCAP_DEVICE         (2U<<12)
#define DWC3_GCTL_PRTCAP_OTG            (3U<<12)
#define DWC3_GCTL_CORESOFTRESET         BIT(11)
#define DWC3_GCTL_SCALEDOWN_MASK        (3U<<4)
#define DWC3_GCTL_DSBLCLKGTNG           BIT(0)
#define DWC3_PHY_SOFT_RESET             BIT(31)
#define DWC3_GUSB2PHYCFG_FREECLK        BIT(30)
#define DWC3_GUSB2PHYCFG_USBTRDTIM_MASK (0xfU<<10)
#define DWC3_GUSB2PHYCFG_ENBLSLPM       BIT(8)
#define DWC3_GUSB2PHYCFG_SUSPHY         BIT(6)
#define DWC3_GUSB2PHYCFG_PHYIF          BIT(3)
#define DWC3_GUSB3PIPECTL_DISRXDETINP3  BIT(28)
#define DWC3_GUSB3PIPECTL_DEPOCHANGE    BIT(18)
#define DWC3_GUSB3PIPECTL_SUSPHY        BIT(17)
#define DWC3_DCTL_RUN_STOP              BIT(31)
#define DWC3_DCTL_CSFTRST               BIT(30)
#define DWC3_GHWPARAMS0_MODE_MASK       3U
#define DWC3_GHWPARAMS0_MODE_GADGET     0U
#define DWC3_GHWPARAMS0_MODE_HOST       1U
#define DWC3_GHWPARAMS0_MODE_DRD        2U
#define DWC3_GUCTL1_TX_IPGAP_DIS        BIT(28)
#define DWC3_GUCTL1_PARKMODE_DISABLE_SS BIT(17)
#define DWC3_GUCTL1_DEV_L1_EXIT_BY_HW    BIT(24)
#define DWC3_GUCTL1_DEV_DECOUPLE_L1L2_EVT BIT(31)
#define DWC31_REVISION_190A             0x3139302aU

#define DWC3_USB2_MAX_PORTS             15
#define DWC3_USB3_MAX_PORTS             4
#define DWC3_PHY_NAME_COUNT             21
#define XHCI_EXT_CAP_PROTOCOL           2
typedef struct dwc3_host{
	xhci_controller xhci;
	device_dma_handoff handoff;
	device_debug_yield debug_yield;
	usb_hcd_resources resources;
	qcom_dwc3_interconnect interconnect;
	qcom_dwc3_binding qcom_binding;
	usb_role_switch*role_switch;
	usb_role_switch*connector_switch;
	dwc3_gadget*gadget;
	task*role_task;
	wait_queue role_wait;
	device*dev;
	uint8_t*base;
	size_t length;
	usb_role current_role;
	usb_role core_role;
	int current_orientation;
	unsigned orientation_generations[DWC3_PHY_NAME_COUNT];
	mutex role_lock;
	bool qcom;
	bool xhci_active;
	bool gadget_active;
	bool resources_ready;
	bool core_ready;
	bool removing;
	bool role_dirty;
	bool role_stopping;
	bool role_initialized;
	/* A boot debugger owns the controller: no role change touches it. */
	bool yielded;
	/* Role requests received while the debugger owns the controller. */
	usb_role yielded_role;
	bool legacy_extcon;
}dwc3_host;

extern const char*const dwc3_phy_names[DWC3_PHY_NAME_COUNT];
int dwc3_device_soft_reset(device *dev, uint8_t *base, size_t length, dwc3_gadget *gadget);
/* The register windows a boot debugger drives once the host is yielded, at most max. */
extern size_t dwc3_host_debug_windows(const dwc3_host*host,device_debug_mmio*windows,size_t max);
extern bool dwc3_of_bool(device*dev,const char*name);
extern int dwc3_qcom_prepare(device*dev,usb_hcd_resources*resources,qcom_dwc3_binding*binding);
extern int dwc3_qcom_port_l2_status(
	qcom_dwc3_binding*binding,unsigned port,bool*in_l2,bool*out_l2
);
extern void dwc3_qcom_update_ports(dwc3_host*host);
extern int dwc3_prepare_core(device*dev,uint8_t*base,size_t length,usb_role initial_role);
extern void dwc3_setup_global_control(device *dev, uint8_t *base);
extern bool dwc3_role_soft_reset_required(const dwc3_host*host,usb_role role);
extern usb_role dwc3_clamp_role(usb_role core_role,usb_role requested);
extern int dwc3_get_initial_role(
	device*dev,uint32_t hwparams0,bool have_hwparams,
	usb_role*role,bool*dynamic,bool*legacy_extcon
);
extern phy_mode dwc3_role_phy_mode(usb_role role);
extern unsigned dwc3_phy_orientation_submode(int orientation);
extern int dwc3_apply_role(dwc3_host*host,usb_role requested);
extern void dwc3_host_core_clock(dwc3_host*host,usb_role role);
extern int dwc3_host_debug_yield_register(dwc3_host*host);
extern int dwc3_host_debug_yield_unregister(dwc3_host*host);
extern int dwc3_refresh_orientation(dwc3_host*host);
extern bool dwc3_has_orientation_phy(const dwc3_host*host);
extern int dwc3_start_connector_monitor(dwc3_host*host);
extern int dwc3_stop_connector_monitor(dwc3_host*host);
#ifdef CONFIG_SELFTEST
extern void dwc3_test_emulate_device_reset(device*dev);
#endif

#endif
