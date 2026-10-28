/* SPDX-License-Identifier: GPL-2.0 */
#ifndef _QCOM_PCIE_EP_H
#define _QCOM_PCIE_EP_H

#include<kernel/pci/epc.h>
#include<kernel/pci/pci.h>
#include<kernel/soc/clock.h>
#include<kernel/connections/gpio.h>
#include<kernel/soc/phy.h>
#include<kernel/soc/reset.h>
#include"../../dwc-ep/dwc-ep.h"

#define QCOM_PCIE_EP_MAX_CLOCKS 8U
#define QCOM_PCIE_EP_MAX_IRQS 4U

enum qcom_pcie_ep_reg{
	QCOM_PCIE_EP_PARF,
	QCOM_PCIE_EP_DBI,
	QCOM_PCIE_EP_ELBI,
	QCOM_PCIE_EP_ATU,
	QCOM_PCIE_EP_ADDR_SPACE,
	QCOM_PCIE_EP_MMIO,
	QCOM_PCIE_EP_DMA,
	QCOM_PCIE_EP_REGS,
};

enum qcom_pcie_ep_irq{
	QCOM_PCIE_EP_IRQ_GLOBAL,
	QCOM_PCIE_EP_IRQ_PERST,
	QCOM_PCIE_EP_IRQ_DOORBELL,
	QCOM_PCIE_EP_IRQ_DMA,
};

typedef struct qcom_pcie_ep{
	device*dev;
	void*regs[QCOM_PCIE_EP_REGS];
	size_t sizes[QCOM_PCIE_EP_REGS];
	clk*clocks[QCOM_PCIE_EP_MAX_CLOCKS];
	unsigned clock_count;
	unsigned clocks_resolved;
	reset_control*core_reset;
	phy*lane;
	bool lane_initialized;
	gpio_desc*perst;
	unsigned irqs[QCOM_PCIE_EP_MAX_IRQS];
	bool irq_present[QCOM_PCIE_EP_MAX_IRQS];
	unsigned num_lanes;
	unsigned link_events;
	unsigned perst_events;
	dwc_ep dwc;
	bool link_up;
	bool perst_asserted;
	bool registered;
}qcom_pcie_ep;

/* Parse the SM8450 endpoint binding; no register or provider access. */
extern int qcom_pcie_ep_describe(const void*fdt,int node,qcom_pcie_ep*ep);
/* Reject an enabled RC node that claims the same controller window. */
extern int qcom_pcie_ep_roles(qcom_pcie_ep*ep);
extern int qcom_pcie_ep_probe(device*dev);
extern int qcom_pcie_ep_remove(qcom_pcie_ep*ep);
/* Release everything a probe acquired; safe to call on a partial or empty
 * endpoint and idempotent, so every failure path can share it. */
extern void qcom_pcie_ep_release_resources(qcom_pcie_ep*ep);
extern void qcom_pcie_ep_perst(qcom_pcie_ep*ep,bool asserted);

#endif
