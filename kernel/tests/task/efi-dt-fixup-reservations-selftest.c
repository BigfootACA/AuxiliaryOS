// SPDX-License-Identifier: LGPL-3.0-or-later

#define TAG "efi-dt-fixup-reservations-test"
#include "../../uefi/providers/dt-fixup/reservations.h"
#include <kernel/core/log.h>
#include <kernel/mm/page.h>
#include <kernel/tests/selftest.h>
#include <libfdt.h>
#include <stdlib.h>

static unsigned int passed, failed;

static void check(bool success, const char *description)
{
	if (success) {
		passed++;
	} else {
		failed++;
		log_error("FAIL: %s", description);
	}
}

static int efi_dt_fixup_reservations_selftest(void)
{
	const size_t size = 256 * 1024;
	uint8_t *tree = malloc(size);
	dt_reservations reservations = { 0 };
	int parent, node;
	fdt64_t reg[] = {
		cpu_to_fdt64(0x100000),
		cpu_to_fdt64(0x1000),
	};

	if (!tree)
		return ENOMEM;
	if (fdt_create_empty_tree(tree, size) ||
		fdt_setprop_u32(tree, 0, "#address-cells", 2) ||
		fdt_setprop_u32(tree, 0, "#size-cells", 2)) {
		check(false, "create a non-no-map reserved-memory fixture");
	} else {
		parent = fdt_add_subnode(tree, 0, "reserved-memory");
		if (parent < 0 || fdt_setprop_u32(tree, parent, "#address-cells", 2) ||
			fdt_setprop_u32(tree, parent, "#size-cells", 2) ||
			fdt_setprop_empty(tree, parent, "ranges")) {
			check(false, "create a non-no-map reserved-memory fixture");
			parent = -1;
		}
		if (parent >= 0) {
			node = fdt_add_subnode(tree, parent, "region@100000");
			if (node < 0 || fdt_setprop(tree, node, "reg", reg, sizeof(reg)) ||
				fdt_pack(tree)) {
				check(false, "create a non-no-map reserved-memory fixture");
				parent = -1;
			}
		}
		if (parent >= 0) {
			efi_status status = dt_fixup_collect(tree, &reservations);
			check(status == EFI_SUCCESS && reservations.count == 1 &&
				reservations.ranges[0].type == efi_reserved_memory_type,
				"ordinary reserved-memory remains EFI reserved memory");
			free(reservations.ranges);
			reservations = (dt_reservations){ 0 };
		}
	}
	if (fdt_create_empty_tree(tree, size) ||
		fdt_add_mem_rsv(tree, 0x200000, 0x2000) ||
		fdt_add_mem_rsv(tree, 0x201000, 0x1000) || fdt_pack(tree)) {
		check(false, "create overlapping DT reservations");
	} else {
		check(dt_fixup_collect(tree, &reservations) == EFI_INVALID_PARAMETER,
			"overlapping DT reservations are rejected");
		free(reservations.ranges);
		reservations = (dt_reservations){ 0 };
	}
	if (fdt_create_empty_tree(tree, size)) {
		check(false, "create the reservation capacity fixture");
	} else {
		for (unsigned int index = 0; index < 4097; index++) {
			if (fdt_add_mem_rsv(tree,
				0x400000 + (uint64_t)index * 0x2000, PAGE_SIZE)) {
				check(false, "populate the reservation capacity fixture");
				break;
			}
		}
		if (!fdt_pack(tree))
			check(dt_fixup_collect(tree, &reservations) == EFI_OUT_OF_RESOURCES,
				"reservation capacity failure is reported before apply");
		free(reservations.ranges);
	}
	free(tree);
	log_info("EFI DT reservation self test done: %u passed, %u failed", passed, failed);
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(efi_dt_fixup_reservations, "efi-dt-fixup-reservations",
	"EFI DT reservation validation", efi_dt_fixup_reservations_selftest,
	SELFTEST_EXPLICIT);
