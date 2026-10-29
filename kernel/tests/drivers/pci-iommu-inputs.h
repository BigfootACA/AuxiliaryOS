/* SPDX-License-Identifier: LGPL-3.0-or-later */
struct pci_iommu_input {
	const char *name;
	uint32_t rid, sid, output_mask, count, cells, mask;
	bool has_mask, coherent, legacy;
};

static const struct pci_iommu_input pci_iommu_inputs[] = {
	{
		.name = "mainline", .rid = 0x500, .sid = 0x1400,
		.output_mask = 0, .count = 1, .cells = 2, .mask = 0xffffffff,
		.has_mask = false, .coherent = true,
	},
	{
		.name = "downstream", .rid = 0x500, .sid = 0x1401,
		.output_mask = 0, .count = 1, .cells = 2, .mask = 0xffffffff,
		.has_mask = false, .coherent = true,
	},
	{
		.name = "one-cell", .rid = 0x500, .sid = 0x1420,
		.count = 1, .cells = 1, .mask = 0xffffffff,
		.has_mask = false, .coherent = true,
	},
	{
		.name = "legacy-map", .rid = 0x500, .sid = 0x1401,
		.count = 1, .cells = 2, .mask = 0xffffffff,
		.has_mask = false, .coherent = true, .legacy = true,
	},
	{
		.name = "masked-spec", .rid = 0x500, .sid = 0x1401,
		.output_mask = 3, .count = 1, .cells = 2, .mask = 0xff00,
		.has_mask = true, .coherent = true,
	},
};
