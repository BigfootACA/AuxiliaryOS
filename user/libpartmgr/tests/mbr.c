#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../mbr.h"

struct fixture_sector {
	uint64_t lba;
	uint8_t data[4096];
};

struct fixture {
	struct fixture_sector sectors[4];
	size_t sector_size;
};

static int read_sector(void *context, uint64_t lba, void *buffer, size_t size)
{
	struct fixture *fixture = context;

	if (size != fixture->sector_size)
		return EINVAL;
	for (size_t index = 0; index < 4; index++) {
		if (fixture->sectors[index].lba == lba) {
			memcpy(buffer, fixture->sectors[index].data, size);
			return 0;
		}
	}
	return EIO;
}

static void entry(uint8_t *sector, unsigned int slot, uint8_t type,
		  uint32_t start, uint32_t count)
{
	uint8_t *item = sector + 446 + slot * 16;

	item[4] = type;
	for (unsigned int index = 0; index < 4; index++) {
		item[8 + index] = (uint8_t)(start >> (index * 8));
		item[12 + index] = (uint8_t)(count >> (index * 8));
	}
}

static int expect(int condition, const char *message)
{
	if (!condition)
		fprintf(stderr, "FAIL: %s\n", message);
	return !condition;
}

static int test_mbr(size_t sector_size)
{
	struct fixture fixture = { .sector_size = sector_size };
	struct partmgr_mbr table;
	int failed = 0;

	fixture.sectors[0].lba = 0;
	fixture.sectors[1].lba = 100;
	fixture.sectors[2].lba = 300;
	fixture.sectors[3].lba = 500;
	for (size_t index = 0; index < 4; index++) {
		fixture.sectors[index].data[510] = 0x55;
		fixture.sectors[index].data[511] = 0xaa;
	}
	entry(fixture.sectors[0].data, 0, 0x83, 8, 40);
	entry(fixture.sectors[0].data, 1, 0x0f, 100, 800);
	entry(fixture.sectors[1].data, 0, 0x83, 1, 80);
	entry(fixture.sectors[1].data, 1, 0x0f, 200, 600);
	entry(fixture.sectors[2].data, 0, 0x82, 1, 80);
	entry(fixture.sectors[2].data, 1, 0x0f, 400, 400);
	entry(fixture.sectors[3].data, 0, 0x83, 1, 80);
	failed += expect(partmgr_mbr_read(read_sector, &fixture, 1000, sector_size, &table) == 0,
			 "read primary and extended partitions");
	failed += expect(table.count == 4 && table.partitions[0].number == 1 &&
			 table.partitions[1].number == 5 && table.partitions[2].number == 6 &&
			 table.partitions[3].number == 7 && table.partitions[3].start == 501,
			 "logical links use the extended base and Linux partition numbers");
	entry(fixture.sectors[3].data, 1, 0x0f, 200, 600);
	failed += expect(partmgr_mbr_read(read_sector, &fixture, 1000, sector_size, &table) == ELOOP,
			 "reject a cyclic EBR chain");
	entry(fixture.sectors[3].data, 1, 0, 0, 0);
	entry(fixture.sectors[2].data, 0, 0x82, 700, 80);
	failed += expect(partmgr_mbr_read(read_sector, &fixture, 1000, sector_size, &table) == ERANGE,
			 "reject a logical partition outside its container");
	entry(fixture.sectors[2].data, 0, 0x82, 1, 80);
	entry(fixture.sectors[3].data, 0, 0x83, 1, 80);
	entry(fixture.sectors[0].data, 2, 0x83, 25, 40);
	failed += expect(partmgr_mbr_read(read_sector, &fixture, 1000, sector_size, &table) == EINVAL,
			 "reject overlapping primary partitions");
	entry(fixture.sectors[0].data, 2, 0x83, 150, 40);
	failed += expect(partmgr_mbr_read(read_sector, &fixture, 1000, sector_size, &table) == EINVAL,
			 "reject primary partitions overlapping the extended container");
	entry(fixture.sectors[0].data, 2, 0, 0, 0);
	entry(fixture.sectors[1].data, 0, 0x83, 1, 250);
	failed += expect(partmgr_mbr_read(read_sector, &fixture, 1000, sector_size, &table) == EINVAL,
			 "reject logical partitions overlapping another EBR");
	return failed;
}

static int test_protective(void)
{
	struct fixture fixture = { .sector_size = 512 };
	struct partmgr_mbr table;
	int failed = 0;

	fixture.sectors[0].data[510] = 0x55;
	fixture.sectors[0].data[511] = 0xaa;
	entry(fixture.sectors[0].data, 0, 0xee, 1, 999);
	failed += expect(partmgr_mbr_read(read_sector, &fixture, 1000, 512, &table) == 0 &&
			 table.protective && !table.hybrid, "identify a protective MBR");
	entry(fixture.sectors[0].data, 1, 0x83, 20, 40);
	failed += expect(partmgr_mbr_read(read_sector, &fixture, 1000, 512, &table) == 0 &&
			 table.protective && table.hybrid, "identify a hybrid MBR");
	fixture.sectors[0].data[510] = 0;
	failed += expect(partmgr_mbr_read(read_sector, &fixture, 1000, 512, &table) == EINVAL,
			 "reject an invalid MBR signature");
	return failed;
}

int main(void)
{
	int failed = test_mbr(512) + test_mbr(4096) + test_protective();

	if (!failed)
		puts("MBR fixture tests passed");
	return failed != 0;
}
