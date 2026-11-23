/* SPDX-License-Identifier: LGPL-3.0-or-later */

#include"reservations.h"
#include<kernel/mm/page.h>
#include<libfdt.h>
#include<stdlib.h>
#include<string.h>

#define DT_RESERVATION_LIMIT 4096U

static efi_status add_range(efi_memory_reservation *ranges, size_t capacity,
	size_t *count, uint64_t address, uint64_t size, efi_memory_type type)
{
	if (!size)
		return EFI_SUCCESS;
	if (address > UINTN_MAX || size > UINTN_MAX - address)
		return EFI_INVALID_PARAMETER;
	uint64_t end = address + size;
	if (end > UINTN_MAX - (PAGE_SIZE - 1))
		return EFI_INVALID_PARAMETER;
	uintn_t first = (uintn_t)address & ~((uintn_t)PAGE_SIZE - 1);
	uintn_t last = ((uintn_t)end + PAGE_SIZE - 1) &
		~((uintn_t)PAGE_SIZE - 1);
	if (last <= first)
		return EFI_INVALID_PARAMETER;
	if (*count >= capacity)
		return EFI_OUT_OF_RESOURCES;
	for (size_t index = 0; index < *count; index++) {
		const efi_memory_reservation *previous = &ranges[index];
		uintn_t previous_end = previous->address +
			previous->pages * PAGE_SIZE;

		if (first < previous_end && previous->address < last)
			return EFI_INVALID_PARAMETER;
	}
	ranges[(*count)++] = (efi_memory_reservation){
		.address = first,
		.pages = (last - first) / PAGE_SIZE,
		.type = type,
	};
	return EFI_SUCCESS;
}

static uint64_t read_cells(const fdt32_t *cells, int count)
{
	uint64_t value = 0;

	for (int index = 0; index < count; index++)
		value = (value << 32) | fdt32_to_cpu(cells[index]);
	return value;
}

efi_status dt_fixup_collect(const void *tree, dt_reservations *reservations)
{
	size_t capacity = DT_RESERVATION_LIMIT, count = 0;
	if (!tree || !reservations)
		return EFI_INVALID_PARAMETER;
	reservations->ranges = NULL;
	reservations->count = 0;
	if (capacity > SIZE_MAX / sizeof(efi_memory_reservation))
		return EFI_OUT_OF_RESOURCES;
	efi_memory_reservation *ranges = malloc(capacity * sizeof(*ranges));
	if (!ranges)
		return EFI_OUT_OF_RESOURCES;
	efi_status status = EFI_SUCCESS;
	int entries = fdt_num_mem_rsv(tree);
	if (entries < 0) {
		status = EFI_INVALID_PARAMETER;
		goto out;
	}
	for (int index = 0; index < entries; index++) {
		uint64_t address, size;
		if (fdt_get_mem_rsv(tree, index, &address, &size)) {
			status = EFI_INVALID_PARAMETER;
			goto out;
		}
		status = add_range(ranges, capacity, &count, address, size,
			efi_reserved_memory_type);
		if (status != EFI_SUCCESS)
			goto out;
	}
	int parent = fdt_path_offset(tree, "/reserved-memory");
	if (parent == -FDT_ERR_NOTFOUND)
		goto reserve;
	if (parent < 0) {
		status = EFI_INVALID_PARAMETER;
		goto out;
	}
	int address_cells = fdt_address_cells(tree, parent);
	int size_cells = fdt_size_cells(tree, parent);
	int ranges_length;
	const void *translation = fdt_getprop(tree, parent, "ranges",
		&ranges_length);
	if (address_cells < 1 || address_cells > 2 || size_cells < 1 ||
		size_cells > 2 || address_cells != fdt_address_cells(tree, 0) ||
		size_cells != fdt_size_cells(tree, 0) || !translation || ranges_length) {
		status = EFI_INVALID_PARAMETER;
		goto out;
	}
	int node = fdt_first_subnode(tree, parent);
	for (; node >= 0; node = fdt_next_subnode(tree, node)) {
		int length;
		const char *enabled = fdt_getprop(tree, node, "status", &length);
		if (enabled) {
			if (!length || enabled[length - 1]) {
				status = EFI_INVALID_PARAMETER;
				goto out;
			}
			if (strcmp(enabled, "okay") && strcmp(enabled, "ok"))
				continue;
		} else if (length != -FDT_ERR_NOTFOUND) {
			status = EFI_INVALID_PARAMETER;
			goto out;
		}
		const fdt32_t *reg = fdt_getprop(tree, node, "reg", &length);
		if (!reg) {
			if (length != -FDT_ERR_NOTFOUND) {
				status = EFI_INVALID_PARAMETER;
				goto out;
			}
			continue;
		}
		int cells = address_cells + size_cells;
		if (length <= 0 || length % (cells * (int)sizeof(*reg))) {
			status = EFI_INVALID_PARAMETER;
			goto out;
		}
		for (int offset = 0; offset < length / (int)sizeof(*reg);
			offset += cells) {
			uint64_t address = read_cells(reg + offset, address_cells);
			uint64_t size = read_cells(reg + offset + address_cells,
				size_cells);
			status = add_range(ranges, capacity, &count, address, size,
				efi_reserved_memory_type);
			if (status != EFI_SUCCESS)
				goto out;
		}
	}
	if (node != -FDT_ERR_NOTFOUND) {
		status = EFI_INVALID_PARAMETER;
		goto out;
	}
reserve:
	reservations->ranges = ranges;
	reservations->count = count;
	return EFI_SUCCESS;
out:
	free(ranges);
	return status;
}
