/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_USB_DWC3_DWC3_QCOM_H
#define KERNEL_DRIVERS_USB_DWC3_DWC3_QCOM_H

#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/soc/interconnect.h>
#include<kernel/usb/usb-common.h>

#define QCOM_DWC3_QSCRATCH_OFFSET 0xf8800U
#define QCOM_DWC3_QSCRATCH_SIZE   0x400U
#define QCOM_DWC3_MAX_PORTS       4U
#define QCOM_DWC3_PWR_EVENT_L2_IN  (1U<<4)
#define QCOM_DWC3_PWR_EVENT_L2_OUT (1U<<5)

typedef enum qcom_dwc3_layout{
	QCOM_DWC3_LAYOUT_NONE,
	QCOM_DWC3_LAYOUT_FLAT,
	QCOM_DWC3_LAYOUT_LEGACY,
	QCOM_DWC3_LAYOUT_VENDOR,
}qcom_dwc3_layout;

typedef enum qcom_dwc3_node_kind{
	QCOM_DWC3_NODE_NONE,
	QCOM_DWC3_NODE_FLAT,
	QCOM_DWC3_NODE_WRAPPER,
	QCOM_DWC3_NODE_CHILD,
}qcom_dwc3_node_kind;

typedef struct qcom_dwc3_window{
	device_mem*resource;
	uint8_t*base;
	size_t length;
}qcom_dwc3_window;

typedef enum qcom_dwc3_port_state{
	QCOM_DWC3_PORT_UNKNOWN,
	QCOM_DWC3_PORT_DISCONNECTED,
	QCOM_DWC3_PORT_CONNECTED,
	QCOM_DWC3_PORT_SUSPENDED,
}qcom_dwc3_port_state;

typedef struct qcom_dwc3_port{
	int usb2_phy;
	int usb3_phy;
	int qusb2_irq;
	int dp_hs_irq;
	int dm_hs_irq;
	int ss_irq;
	usb_speed speed;
	qcom_dwc3_port_state state;
	bool have_usb2;
	bool have_usb3;
	bool have_wake_irqs;
}qcom_dwc3_port;

typedef struct qcom_dwc3_mmio_ops{
	uint32_t(*read)(void*context,uint32_t offset);
	void(*write)(void*context,uint32_t offset,uint32_t value);
}qcom_dwc3_mmio_ops;

typedef struct qcom_dwc3_binding{
	qcom_dwc3_layout layout;
	qcom_dwc3_window core;
	qcom_dwc3_window qscratch;
	qcom_dwc3_window auxiliary;
	qcom_dwc3_port ports[QCOM_DWC3_MAX_PORTS];
	const qcom_dwc3_mmio_ops*mmio;
	void*mmio_context;
	fdt tree;
	int node;
	int child;
	int metadata_node;
	unsigned controller_irq;
	unsigned port_count;
	unsigned usb2_count;
	unsigned usb3_count;
	bool multiport;
	bool vbus_override;
	bool vbus_override_valid;
}qcom_dwc3_binding;

/* The controller states the downstream core clock rates apply to. */
typedef enum qcom_dwc3_core_state{
	QCOM_DWC3_CORE_CONNECTED,
	QCOM_DWC3_CORE_HIGH_SPEED,
	QCOM_DWC3_CORE_DISCONNECTED,
}qcom_dwc3_core_state;

/* qcom,core-clk-rate and its -hs and -disconnected variants, set before enable. */
typedef struct qcom_dwc3_core_clock{
	struct clk*clock;
	uint32_t rate;
	uint32_t rate_hs;
	uint32_t rate_disconnected;
	uint32_t applied;
}qcom_dwc3_core_clock;

typedef struct qcom_dwc3_interconnect{
	icc_path*ddr;
	icc_path*apps;
}qcom_dwc3_interconnect;

typedef struct qcom_dwc3_power_events{
	qcom_dwc3_layout layout;
	unsigned count;
	uint32_t offsets[QCOM_DWC3_MAX_PORTS];
}qcom_dwc3_power_events;

extern int qcom_dwc3_node_classify(fdt tree,int node,qcom_dwc3_node_kind*kind);
extern const qcom_dwc3_power_events*qcom_dwc3_power_events_get(
	qcom_dwc3_layout layout
);
extern int qcom_dwc3_binding_parse(device*dev,qcom_dwc3_binding*binding);
extern int qcom_dwc3_ports_parse(
	fdt tree,int node,int phy_node,qcom_dwc3_binding*binding
);
extern int qcom_dwc3_port_wake_irqs(
	const qcom_dwc3_port*port,unsigned*irqs,irq_type*types,unsigned*count
);
extern int qcom_dwc3_select_utmi_clk(qcom_dwc3_binding*binding);
extern int qcom_dwc3_set_vbus_override(qcom_dwc3_binding*binding,bool enabled);
extern int qcom_dwc3_interconnect_prepare(device*dev,qcom_dwc3_interconnect*interconnect);
extern void qcom_dwc3_interconnect_release(qcom_dwc3_interconnect*interconnect);
extern int qcom_dwc3_legacy_set_vbus_override(device*child,bool enabled);
extern bool qcom_dwc3_child_of_wrapper(device*child);
extern int qcom_dwc3_legacy_child_device_mode(device*dev,bool*device_mode);
extern qcom_dwc3_core_state qcom_dwc3_probe_core_state(bool device_mode,bool high_speed_only_host);
extern int qcom_dwc3_core_clock_prepare(device*dev,qcom_dwc3_core_clock*core,qcom_dwc3_core_state state);
extern int qcom_dwc3_core_clock_state(qcom_dwc3_core_clock*core,qcom_dwc3_core_state state);
extern void qcom_dwc3_core_clock_release(qcom_dwc3_core_clock*core);
extern int qcom_dwc3_legacy_core_clock_state(device*child,qcom_dwc3_core_state state);
extern qcom_dwc3_core_clock*qcom_dwc3_wrapper_core_clock(device*wrapper);
extern bool qcom_dwc3_speed_high_only(const char*speed);

#endif
