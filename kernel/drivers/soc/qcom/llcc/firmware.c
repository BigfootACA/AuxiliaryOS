// SPDX-License-Identifier: LGPL-3.0-or-later

#include "llcc-internal.h"
#include <kernel/mm/fault.h>
#include <kernel/mm/memory.h>

#define LLCC_SCT_HEADER_SIZE 64U
#define LLCC_SCT_DESC_SIZE 8U
#define LLCC_SCT_LAYOUT_VERSION1 1U
#define LLCC_SCT_DONE 0x00534354444f4e45ULL
#define LLCC_SCT_FAIL 0x005343544641494cULL
#define LLCC_SCT_ACT_ON_BOOT 25U

static uint32_t sct_le32(const uint8_t *buffer)
{
	return (uint32_t)buffer[0] | (uint32_t)buffer[1] << 8 |
	       (uint32_t)buffer[2] << 16 | (uint32_t)buffer[3] << 24;
}

static uint64_t sct_le64(const uint8_t *buffer)
{
	return (uint64_t)sct_le32(buffer) | (uint64_t)sct_le32(buffer + 4) << 32;
}

void llcc_firmware_slices_free(llcc_firmware_slices *slices)
{
	if (!slices)
		return;
	free(slices->slices);
	free(slices->active_on_boot);
	memzero(slices, sizeof(*slices));
}

static int llcc_sct_verify(device *dev, const uint8_t *buffer, uint32_t *count,
			   uint32_t *scid_max)
{
	uint64_t program_status = sct_le64(buffer);
	uint64_t version = sct_le64(buffer + 8);

	if (program_status == LLCC_SCT_FAIL) {
		dev_err(dev, "LLCC SCT failed: code %llu param %llu version %u",
			(unsigned long long)sct_le64(buffer + 16),
			(unsigned long long)sct_le64(buffer + 24), (unsigned)(version & 0xffU));
		return EINVAL;
	}
	if (program_status != LLCC_SCT_DONE) {
		dev_err(dev, "LLCC SCT has an unknown status");
		return EINVAL;
	}
	if ((version & 0xffU) != LLCC_SCT_LAYOUT_VERSION1) {
		dev_err(dev, "LLCC SCT has an unsupported version %u", (unsigned)(version & 0xffU));
		return EINVAL;
	}
	*count = sct_le32(buffer + 56);
	*scid_max = sct_le32(buffer + 60);
	return 0;
}

int llcc_sct_import(device *dev, const void *buffer, size_t length,
		    llcc_firmware_slices *result)
{
	const uint8_t *data = buffer;
	llcc_slice_config *slices = NULL;
	bool *active = NULL;
	uint32_t count, scid_max;
	int r;

	if (unlikely(!dev || !buffer || !result))
		return EINVAL;
	memzero(result, sizeof(*result));
	if (length < LLCC_SCT_HEADER_SIZE)
		return ERANGE;
	r = llcc_sct_verify(dev, data, &count, &scid_max);
	if (r)
		return r;
	if (count > scid_max) {
		dev_err(dev, "LLCC SCT descriptor count %u exceeds SCID maximum %u",
			count, scid_max);
		return EINVAL;
	}
	if (count > (length - LLCC_SCT_HEADER_SIZE) / LLCC_SCT_DESC_SIZE) {
		dev_err(dev, "LLCC SCT descriptor count %u exceeds the mapping", count);
		return ERANGE;
	}
	if (count) {
		slices = zalloc((size_t)count * sizeof(*slices));
		active = zalloc((size_t)count * sizeof(*active));
		if (!slices || !active) {
			r = ENOMEM;
			goto fail;
		}
	}
	for (uint32_t i = 0; i < count; i++) {
		const uint8_t *desc = data + LLCC_SCT_HEADER_SIZE + (size_t)i * LLCC_SCT_DESC_SIZE;
		uint32_t properties = sct_le32(desc + 4);

		slices[i].slice_id = (uint32_t)desc[0] | (uint32_t)desc[1] << 8;
		slices[i].usecase_id = (uint32_t)desc[2] | (uint32_t)desc[3] << 8;
		/* The firmware slice size unit is not defined; keep it unknown. */
		slices[i].max_cap = 0;
		active[i] = !!(properties & BIT(LLCC_SCT_ACT_ON_BOOT));
	}
	for (uint32_t i = 0; i < count; i++)
		for (uint32_t j = 0; j < i; j++)
			if (slices[i].usecase_id == slices[j].usecase_id ||
			    slices[i].slice_id == slices[j].slice_id) {
				dev_err(dev, "LLCC SCT has duplicate slice descriptors");
				r = EINVAL;
				goto fail;
			}
	result->slices = slices;
	result->active_on_boot = active;
	result->count = count;
	dev_info(dev, "LLCC SCT revision %u with %u slices", (unsigned)data[32], count);
	return 0;

fail:
	free(slices);
	free(active);
	return r;
}

int llcc_firmware_sct_load(device *dev, llcc_firmware_slices *result)
{
	memory_map_flags flags = { .num = MEM_FLAG_RO | MEM_FLAG_UNCACHED };
	of_phandle_args region;
	uint64_t base, size;
	uintn_t aligned;
	size_t delta, span, total;
	void *mapping;
	int r;

	if (unlikely(!dev || !result))
		return EINVAL;
	memzero(result, sizeof(*result));
	r = of_parse_phandle_with_fixed_args(&dev->of, "memory-region", 0, 0, &region);
	if (r)
		return r;
	if (!of_get_reg(&region.node, 0, &base, &size) || !size ||
	    of_get_reg(&region.node, 1, NULL, NULL))
		return EINVAL;
	if (base > UINTN_MAX || size > SIZE_MAX)
		return ERANGE;
	aligned = (uintn_t)base & ~(uintn_t)(PAGE_SIZE - 1U);
	delta = (size_t)((uintn_t)base - aligned);
	if ((size_t)size > SIZE_MAX - delta)
		return EOVERFLOW;
	span = delta + (size_t)size;
	if (span > SIZE_MAX - (PAGE_SIZE - 1U))
		return EOVERFLOW;
	total = round_up(span, PAGE_SIZE);
	mapping = vmap_phys(aligned, total, MEM_RESERVED, flags);
	if (!mapping)
		return errno ?: ENOMEM;
	r = llcc_sct_import(dev, (const uint8_t *)mapping + delta, (size_t)size, result);
	vfree(mapping);
	return r;
}
