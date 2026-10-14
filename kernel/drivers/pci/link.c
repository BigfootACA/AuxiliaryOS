// SPDX-License-Identifier: LGPL-3.0-or-later
/* Initial downstream configuration delays adapted from Linux PCI. */

#include <errno.h>
#include "pci-internal.h"
#include <kernel/core/kernel.h>

#define PCI_LINK_WAIT_MS 1000U
#define PCI_LINK_CONFIG_DELAY_MS 100U

int pci_bridge_wait_ready(pci_dev *dev)
{
	uint32_t capability;
	uint16_t flags, status;
	unsigned int type, elapsed = 0;
	int r;

	if (!dev)
		return EINVAL;
	if (!dev->pcie_cap)
		return 0;
	r = pci_read_config_word(dev, dev->pcie_cap + PCI_EXP_FLAGS, &flags);
	if (r)
		return r;
	type = (flags & PCI_EXP_FLAGS_TYPE) >> 4;
	if (type != PCI_EXP_TYPE_ROOT_PORT && type != PCI_EXP_TYPE_DOWNSTREAM)
		return 0;
	r = pci_read_config_dword(dev, dev->pcie_cap + PCI_EXP_LNKCAP, &capability);
	if (r)
		return r;
	if (!(capability & PCI_EXP_LNKCAP_DLLLARC)) {
		msleep(PCI_LINK_WAIT_MS + PCI_LINK_CONFIG_DELAY_MS);
		return 0;
	}
	for (;;) {
		r = pci_read_config_word(dev, dev->pcie_cap + PCI_EXP_LNKSTA, &status);
		if (r)
			return r;
		if (status & PCI_EXP_LNKSTA_DLLLA)
			break;
		if (elapsed == PCI_LINK_WAIT_MS)
			return ETIMEDOUT;
		msleep(10);
		elapsed += 10;
	}
	/* PCIe 6.6.1 requires 100 ms after link activation before configuration. */
	msleep(PCI_LINK_CONFIG_DELAY_MS);
	return 0;
}

int pci_wait_reset_vendor(pci_bus *bus, uint8_t devfn, uint32_t *id,
			  struct pci_vendor_retry *retry)
{
	const unsigned int limit = PCI_LINK_WAIT_MS - PCI_LINK_CONFIG_DELAY_MS;
	unsigned int delay = 1, step, type;
	uint32_t capability;
	uint16_t flags, status;
	pci_dev *bridge;
	int r;

	if (!bus || !id || !retry)
		return EINVAL;
	*retry = (struct pci_vendor_retry) { .attempts = 1 };
	bridge = bus->self;
	if (!bus->domain || !bus->domain->host ||
	    !bus->domain->host->scan_after_reset || devfn || !bridge ||
	    !bridge->pcie_cap || ((*id & 0xffffU) && (*id & 0xffffU) != 0xffffU))
		return 0;
	r = pci_read_config_word(bridge, bridge->pcie_cap + PCI_EXP_FLAGS, &flags);
	if (r)
		return r;
	type = (flags & PCI_EXP_FLAGS_TYPE) >> 4;
	if (type != PCI_EXP_TYPE_ROOT_PORT && type != PCI_EXP_TYPE_DOWNSTREAM)
		return 0;
	r = pci_read_config_dword(bridge, bridge->pcie_cap + PCI_EXP_LNKCAP,
				 &capability);
	if (r)
		return r;
	/* Without reporting the preceding link wait already covered 1100 ms. */
	if (!(capability & PCI_EXP_LNKCAP_DLLLARC))
		return 0;
	while (!(*id & 0xffffU) || (*id & 0xffffU) == 0xffffU) {
		if (retry->waited_ms == limit)
			return ENODEV;
		r = pci_read_config_word(bridge, bridge->pcie_cap + PCI_EXP_LNKSTA,
					 &status);
		if (r)
			return r;
		if (!(status & PCI_EXP_LNKSTA_DLLLA))
			return ENODEV;
		step = MIN(delay, limit - retry->waited_ms);
		msleep(step);
		retry->waited_ms += step;
		r = pci_bus_read_config(bus, devfn, PCI_VENDOR_ID, 4, id);
		retry->attempts++;
		if (r)
			return r;
		delay = MIN(delay * 2U, limit);
	}
	return 0;
}
