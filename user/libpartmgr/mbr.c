#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "mbr.h"

static uint32_t mbr_le32(const uint8_t *data)
{
	return (uint32_t)data[0] | (uint32_t)data[1] << 8 |
		(uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}

static int mbr_extended(uint8_t type)
{
	return type == 0x05 || type == 0x0f || type == 0x85;
}

static int mbr_range(uint64_t start, uint64_t count, uint64_t limit)
{
	return count && start < limit && count <= limit - start;
}

static int mbr_overlaps(uint64_t first, uint64_t first_count,
			uint64_t second, uint64_t second_count)
{
	return first < second + second_count && second < first + first_count;
}

static int mbr_add(struct partmgr_mbr *table, const uint8_t *entry,
		   uint64_t start, uint64_t count, unsigned int number)
{
	struct partmgr_mbr_partition *partition;

	for (size_t index = 0; index < table->count; index++) {
		partition = &table->partitions[index];
		if (mbr_overlaps(start, count, partition->start, partition->count))
			return EINVAL;
	}
	if (table->count == PARTMGR_MBR_MAX_PARTITIONS)
		return ENOSPC;
	if (entry[0] != 0 && entry[0] != 0x80)
		return EINVAL;
	partition = &table->partitions[table->count++];
	partition->start = start;
	partition->count = count;
	partition->number = number;
	partition->type = entry[4];
	partition->bootable = entry[0] == 0x80;
	return 0;
}

static int mbr_logical(partmgr_mbr_read_sector read_sector, void *context,
		       size_t sector_size, uint8_t *sector, uint64_t base,
		       uint64_t length, struct partmgr_mbr *table)
{
	uint64_t visited[PARTMGR_MBR_MAX_PARTITIONS];
	uint64_t current = base, end = base + length;
	size_t visited_count = 0;
	unsigned int number = 5;

	for (;;) {
		const uint8_t *data, *link;
		uint64_t start, count, next;
		int error;

		for (size_t index = 0; index < visited_count; index++)
			if (visited[index] == current)
				return ELOOP;
		for (size_t index = 0; index < table->count; index++)
			if (mbr_overlaps(current, 1, table->partitions[index].start,
					 table->partitions[index].count))
				return EINVAL;
		if (visited_count == PARTMGR_MBR_MAX_PARTITIONS)
			return ELOOP;
		visited[visited_count++] = current;
		error = read_sector(context, current, sector, sector_size);
		if (error)
			return error;
		if (sector[510] != 0x55 || sector[511] != 0xaa)
			return EINVAL;
		data = sector + 446;
		link = data + 16;
		if (sector[478 + 4] || sector[494 + 4])
			return EINVAL;
		if (data[4]) {
			start = current + mbr_le32(data + 8);
			count = mbr_le32(data + 12);
			if (mbr_extended(data[4]) || data[4] == 0xee)
				return EINVAL;
			if (start <= current || start < base || !mbr_range(start, count, end))
				return ERANGE;
			for (size_t index = 0; index < visited_count; index++)
				if (mbr_overlaps(start, count, visited[index], 1))
					return EINVAL;
			error = mbr_add(table, data, start, count, number++);
			if (error)
				return error;
		}
		if (!link[4])
			return 0;
		if (!mbr_extended(link[4]))
			return EINVAL;
		next = base + mbr_le32(link + 8);
		count = mbr_le32(link + 12);
		if (next < base || !mbr_range(next, count, end))
			return ERANGE;
		current = next;
	}
}

int partmgr_mbr_read(partmgr_mbr_read_sector read_sector, void *context,
		     uint64_t sectors, size_t sector_size, struct partmgr_mbr *table)
{
	uint64_t base = 0, length = 0;
	uint8_t *sector;
	int error, nonprotective = 0;

	if (!read_sector || !table || !sectors || sector_size < 512)
		return EINVAL;
	memset(table, 0, sizeof(*table));
	table->sectors = sectors;
	table->alignment = sector_size >= 1048576 ? 1 : (1048576 + sector_size - 1) / sector_size;
	sector = malloc(sector_size);
	if (!sector)
		return ENOMEM;
	error = read_sector(context, 0, sector, sector_size);
	if (error)
		goto out;
	if (sector[510] != 0x55 || sector[511] != 0xaa) {
		error = EINVAL;
		goto out;
	}
	for (unsigned int index = 0; index < 4; index++) {
		const uint8_t *entry = sector + 446 + index * 16;
		uint64_t start = mbr_le32(entry + 8), count = mbr_le32(entry + 12);

		if (!entry[4])
			continue;
		if (entry[4] == 0xee) {
			table->protective = 1;
			continue;
		}
		nonprotective = 1;
		if (!mbr_range(start, count, sectors) || !start) {
			error = ERANGE;
			goto out;
		}
		if (mbr_extended(entry[4])) {
			if (length) {
				error = EINVAL;
				goto out;
			}
			base = start;
			length = count;
			table->extended_start = start;
			table->extended_count = count;
			table->extended_number = index + 1;
			table->extended_type = entry[4];
		} else {
			error = mbr_add(table, entry, start, count, index + 1);
			if (error)
				goto out;
		}
	}
	table->hybrid = table->protective && nonprotective;
	if (length && !table->protective) {
		for (size_t index = 0; index < table->count; index++) {
			if (mbr_overlaps(base, length, table->partitions[index].start,
					 table->partitions[index].count)) {
				error = EINVAL;
				goto out;
			}
		}
		error = mbr_logical(read_sector, context, sector_size, sector, base, length, table);
	}
out:
	free(sector);
	return error;
}
