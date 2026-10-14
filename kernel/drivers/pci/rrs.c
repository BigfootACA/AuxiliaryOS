// SPDX-License-Identifier: LGPL-3.0-or-later
/* Configuration Request Retry Status handling adapted from Linux PCI. */

#include <errno.h>
#include "pci-internal.h"
#include <kernel/core/kernel.h>

int pci_enable_rrs_sv(pci_dev *dev)
{
	uint16_t flags, capability, control;
	int saved_errno = errno;
	int r = 0;

	if (!dev || !dev->pcie_cap)
		goto out;
	r = pci_read_config_word(dev, dev->pcie_cap + PCI_EXP_FLAGS, &flags);
	if (r || (flags & PCI_EXP_FLAGS_TYPE) != (PCI_EXP_TYPE_ROOT_PORT << 4))
		goto out;
	r = pci_read_config_word(dev, dev->pcie_cap + PCI_EXP_RTCAP, &capability);
	if (r || !(capability & PCI_EXP_RTCAP_RRS_SV))
		goto out;
	r = pci_read_config_word(dev, dev->pcie_cap + PCI_EXP_RTCTL, &control);
	if (r || (control & PCI_EXP_RTCTL_RRS_SVE))
		goto out;
	r = pci_write_config_word(dev, dev->pcie_cap + PCI_EXP_RTCTL,
				  control | PCI_EXP_RTCTL_RRS_SVE);
out:
	/* This optional capability must not poison successful device discovery. */
	errno = saved_errno;
	return r;
}

int pci_wait_vendor_id(pci_bus *bus, uint8_t devfn, uint32_t *id,
			unsigned int timeout_ms, struct pci_vendor_retry *retry)
{
	struct pci_vendor_retry state = { .attempts = 1 };
	unsigned int limit = MIN(timeout_ms, PCI_VENDOR_RETRY_MAX_MS);
	unsigned int delay = 1;
	unsigned int step;
	unsigned int vendor;
	int r;

	if (!retry)
		retry = &state;
	*retry = state;
	if (!bus || !id)
		return EINVAL;
	for (;;) {
		vendor = *id & 0xffffU;
		if (!vendor || vendor == 0xffffU)
			return ENODEV;
		if (vendor != 1U)
			return 0;
		if (retry->waited_ms == limit)
			return ETIMEDOUT;
		step = MIN(delay, limit - retry->waited_ms);
		msleep(step);
		retry->waited_ms += step;
		r = pci_bus_read_config(bus, devfn, PCI_VENDOR_ID, 4, id);
		retry->attempts++;
		if (r)
			return r;
		delay = MIN(delay * 2U, PCI_VENDOR_RETRY_MAX_MS);
	}
}
