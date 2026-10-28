/* SPDX-License-Identifier: LGPL-3.0-or-later */
#ifndef KERNEL_DRIVERS_USB_DWC3_DWC3_QCOM_H
#define KERNEL_DRIVERS_USB_DWC3_DWC3_QCOM_H

#include<stdbool.h>
#include<kernel/core/driver.h>
#include<kernel/soc/interconnect.h>

#define QCOM_DWC3_QSCRATCH_OFFSET 0xf8800U
#define QCOM_DWC3_QSCRATCH_SIZE   0x400U
#define QCOM_DWC3_MAX_PORTS       4U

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

typedef struct qcom_dwc3_port{
	unsigned usb2_phy;
	unsigned usb3_phy;
	unsigned dp_hs_irq;
	unsigned dm_hs_irq;
	unsigned ss_irq;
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
	unsigned controller_irq;
	unsigned port_count;
	bool vbus_override;
	bool vbus_override_valid;
}qcom_dwc3_binding;

typedef struct qcom_dwc3_interconnect{
	icc_path*ddr;
	icc_path*apps;
}qcom_dwc3_interconnect;

extern int qcom_dwc3_node_classify(fdt tree,int node,qcom_dwc3_node_kind*kind);
extern int qcom_dwc3_binding_parse(device*dev,qcom_dwc3_binding*binding);
extern int qcom_dwc3_select_utmi_clk(qcom_dwc3_binding*binding);
extern int qcom_dwc3_set_vbus_override(qcom_dwc3_binding*binding,bool enabled);
extern int qcom_dwc3_interconnect_prepare(device*dev,qcom_dwc3_interconnect*interconnect);
extern void qcom_dwc3_interconnect_release(qcom_dwc3_interconnect*interconnect);
extern int qcom_dwc3_legacy_set_vbus_override(device*child,bool enabled);

#endif
