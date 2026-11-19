#ifndef PARTMGR_MBR_H
#define PARTMGR_MBR_H

#include <stddef.h>
#include <stdint.h>

#define PARTMGR_MBR_MAX_PARTITIONS 128

typedef int (*partmgr_mbr_read_sector)(void *context, uint64_t lba,
				       void *buffer, size_t size);

struct partmgr_mbr_partition {
	uint64_t start;
	uint64_t count;
	unsigned int number;
	uint8_t type;
	uint8_t bootable;
};

struct partmgr_mbr {
	struct partmgr_mbr_partition partitions[PARTMGR_MBR_MAX_PARTITIONS];
	size_t count;
	uint64_t sectors;
	uint64_t alignment;
	uint64_t extended_start;
	uint64_t extended_count;
	unsigned int extended_number;
	uint8_t extended_type;
	int protective;
	int hybrid;
};

int partmgr_mbr_read(partmgr_mbr_read_sector read_sector, void *context,
		     uint64_t sectors, size_t sector_size, struct partmgr_mbr *table);
int partmgr_mbr_set(struct partmgr_mbr *table, unsigned int number,
		    uint64_t start, uint64_t count, uint8_t type);
int partmgr_mbr_delete(struct partmgr_mbr *table, unsigned int number);
int partmgr_mbr_new(struct partmgr_mbr *table, uint64_t sectors, size_t sector_size);
int partmgr_mbr_set_extended(struct partmgr_mbr *table, unsigned int number,
			     uint64_t start, uint64_t count, uint8_t type);

#endif
