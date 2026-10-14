/* SPDX-License-Identifier: LGPL-3.0-or-later */
struct pci_iommu_input {
	const char *name;
	uint32_t rid, sid, count, cells, mask;
	bool has_mask, coherent;
};

static const struct pci_iommu_input pci_iommu_inputs[] = {
	{
		.name = "mainline", .rid = 0x500, .sid = 0x1400,
		.count = 1, .cells = 2, .mask = 0xffffffff,
		.has_mask = false, .coherent = true,
	},
	{
		.name = "downstream", .rid = 0x500, .sid = 0x1401,
		.count = 1, .cells = 2, .mask = 0xffffffff,
		.has_mask = false, .coherent = true,
	},
};
