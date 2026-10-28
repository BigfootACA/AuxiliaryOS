// SPDX-License-Identifier: LGPL-3.0-or-later
#define TAG "qcom-cmd-db-test"

#include<defines.h>
#include<errno.h>
#include<stdint.h>
#include<stddef.h>
#include<stdbool.h>
#include<stdlib.h>
#include<string.h>
#include<kernel/core/driver.h>
#include<kernel/core/log.h>
#include<kernel/soc/qcom/rpmh.h>
#include<kernel/tests/selftest.h>

#define CMD_DB_TEST_FIXED_SIZE (8U+8U*16U+8U)
#define CMD_DB_TEST_ENTRY_SIZE 24U
#define CMD_DB_TEST_ENTRIES    6U
#define CMD_DB_TEST_DATA_OFFSET (CMD_DB_TEST_ENTRY_SIZE*CMD_DB_TEST_ENTRIES)
#define CMD_DB_TEST_STORAGE    512U

/* Test-only Command DB state ownership. */
extern const void *qcom_cmd_db_test_snapshot(size_t *size);
extern bool qcom_cmd_db_test_restore(
	const void *owned, const void *database, size_t size
);

typedef struct __attribute__((packed)) cmd_db_test_resource {
	uint8_t slave_id[2];
	uint8_t header_offset[2];
	uint8_t data_offset[2];
	uint8_t count[2];
	uint8_t version[2];
	uint8_t reserved[6];
} cmd_db_test_resource;

typedef struct __attribute__((packed)) cmd_db_test_entry {
	uint8_t id[8];
	uint8_t priority[8];
	uint8_t address[4];
	uint8_t length[2];
	uint8_t offset[2];
} cmd_db_test_entry;

typedef struct __attribute__((packed)) cmd_db_test_header {
	uint8_t version[4];
	uint8_t magic[4];
	cmd_db_test_resource resources[8];
	uint8_t checksum[4];
	uint8_t reserved[4];
	uint8_t data[];
} cmd_db_test_header;

typedef struct cmd_db_test_fixture {
	uint8_t storage[CMD_DB_TEST_STORAGE];
	device_mem res;
	device *dev;
	bool installed;
} cmd_db_test_fixture;

static void cmd_db_test_le16(uint8_t value[2], uint16_t number)
{
	value[0] = (uint8_t)number;
	value[1] = (uint8_t)(number>>8);
}

static void cmd_db_test_le32(uint8_t value[4], uint32_t number)
{
	value[0] = (uint8_t)number;
	value[1] = (uint8_t)(number>>8);
	value[2] = (uint8_t)(number>>16);
	value[3] = (uint8_t)(number>>24);
}

static cmd_db_test_header *cmd_db_test_header_at(cmd_db_test_fixture *fixture)
{
	return (cmd_db_test_header *)fixture->storage;
}

static void cmd_db_test_resource_init(
	cmd_db_test_header *header, unsigned int index, uint16_t slave,
	uint16_t offset, uint16_t count
)
{
	cmd_db_test_resource *resource = &header->resources[index];

	cmd_db_test_le16(resource->slave_id, slave);
	cmd_db_test_le16(resource->header_offset, offset);
	cmd_db_test_le16(resource->data_offset, CMD_DB_TEST_DATA_OFFSET);
	cmd_db_test_le16(resource->count, count);
	cmd_db_test_le16(resource->version, 1);
}

static void cmd_db_test_entry_init(
	cmd_db_test_entry*entry, const char *id, uint32_t address,
	uint16_t length, uint16_t offset
)
{
	size_t size = strlen(id);

	if (size > sizeof(entry->id))
		size = sizeof(entry->id);
	memcpy(entry->id, id, size);
	cmd_db_test_le32(entry->address, address);
	cmd_db_test_le16(entry->length, length);
	cmd_db_test_le16(entry->offset, offset);
}

static void cmd_db_test_build(cmd_db_test_fixture *fixture)
{
	cmd_db_test_header *header = cmd_db_test_header_at(fixture);
	cmd_db_test_entry *entries = (cmd_db_test_entry *)header->data;

	memzero(fixture->storage, sizeof(fixture->storage));
	cmd_db_test_le32(header->version, 1);
	header->magic[0] = 0xdb;
	header->magic[1] = 0x30;
	header->magic[2] = 0x03;
	header->magic[3] = 0x0c;
	cmd_db_test_resource_init(header, 0, QCOM_CMD_DB_HW_ARC, 0, 2);
	cmd_db_test_resource_init(header, 1, QCOM_CMD_DB_HW_VRM,
		2U*CMD_DB_TEST_ENTRY_SIZE, 2);
	cmd_db_test_resource_init(header, 2, QCOM_CMD_DB_HW_BCM,
		4U*CMD_DB_TEST_ENTRY_SIZE, 2);
	cmd_db_test_entry_init(&entries[0], "arc.lvl", 0x00031234U, 2, 0);
	cmd_db_test_entry_init(&entries[1], "arc.mx", 0x00030004U, 0, 2);
	cmd_db_test_entry_init(&entries[2], "vrm.vfc", 0x00040040U, 4, 2);
	cmd_db_test_entry_init(&entries[3], "vrm.ldo", 0x00040080U, 0, 6);
	cmd_db_test_entry_init(&entries[4], "bcm.vcd", 0x00051234U, 3, 6);
	cmd_db_test_entry_init(&entries[5], "bcm.alt", 0x00050004U, 0, 9);
	header->data[CMD_DB_TEST_DATA_OFFSET+0] = 0x11;
	header->data[CMD_DB_TEST_DATA_OFFSET+1] = 0x22;
	header->data[CMD_DB_TEST_DATA_OFFSET+2] = 0xa0;
	header->data[CMD_DB_TEST_DATA_OFFSET+3] = 0xa1;
	header->data[CMD_DB_TEST_DATA_OFFSET+4] = 0xa2;
	header->data[CMD_DB_TEST_DATA_OFFSET+5] = 0xa3;
	header->data[CMD_DB_TEST_DATA_OFFSET+6] = 0x01;
	header->data[CMD_DB_TEST_DATA_OFFSET+7] = 0x02;
	header->data[CMD_DB_TEST_DATA_OFFSET+8] = 0x03;
	fixture->res = (device_mem){
		.base = (uintptr_t)fixture->storage,
		.real = (uintptr_t)fixture->storage,
		.length = sizeof(fixture->storage),
	};
}

static int cmd_db_test_probe(
	cmd_db_test_fixture *fixture, void *memory, size_t size
)
{
	const driver *cmd_db = driver_find_by_id("qcom-cmd-db");
	int r;

	if (!cmd_db)
		return ENODEV;
	fixture->dev = device_create_by_driver(cmd_db);
	if (!fixture->dev)
		return ENOMEM;
	fixture->res = (device_mem){
		.base = (uintptr_t)memory,
		.real = (uintptr_t)memory,
		.length = size,
	};
	fixture->dev->res = &fixture->res;
	r = driver_call_probe(fixture->dev);
	if (!r)
		fixture->installed = true;
	return r;
}

static void cmd_db_test_free(cmd_db_test_fixture *fixture)
{
	if (!fixture->dev)
		return;
	if (fixture->installed)
		(void)driver_call_remove(fixture->dev);
	free(fixture->dev);
	fixture->dev = NULL;
}

static bool cmd_db_test_aux(
	const char *name, const uint8_t *expected, size_t expected_size
)
{
	const void *data = (const void *)1;
	size_t length = 1;
	int r = qcom_cmd_db_read_aux_data(name, &data, &length);
	return r == 0 && length == expected_size && data &&
		(!expected_size || !memcmp(data, expected, expected_size));
}

static int qcom_cmd_db_selftest(void)
{
	cmd_db_test_fixture valid = {0}, other = {0}, bad = {0};
	cmd_db_test_header *header;
	cmd_db_test_entry *entries;
	const driver *cmd_db = driver_find_by_id("qcom-cmd-db");
	const void *saved;
	const void *aux;
	size_t saved_size, length;
	uint32_t address;
	qcom_cmd_db_hw_type type;
	unsigned int passed = 0, failed = 0;
	device *missing = NULL;
	bool detached = false;
	uint32_t old_address = 0;
	int old_ready, old_lookup;
	static const uint8_t arc_aux[] = {0x11, 0x22};
	static const uint8_t vrm_aux[] = {0xa0, 0xa1, 0xa2, 0xa3};
	static const uint8_t bcm_aux[] = {0x01, 0x02, 0x03};

#define check(condition, what) do { \
	if (condition) \
		passed++; \
	else { \
		failed++; \
		log_error("FAIL: %s", what); \
	} \
} while (0)

	saved = qcom_cmd_db_test_snapshot(&saved_size);
	old_ready = qcom_cmd_db_ready();
	old_lookup = qcom_cmd_db_read_addr("arc.lvl", &old_address);
	detached = qcom_cmd_db_test_restore(saved, NULL, 0);
	check(detached, "detach the Command DB for lifecycle tests");
	if (!detached)
		goto out;
	address = 0xffffffffU;
	check(qcom_cmd_db_ready() == EPROBE_DEFER &&
		qcom_cmd_db_read_addr("arc.lvl", &address) == EPROBE_DEFER &&
		address == 0,
		"defer Command DB consumers before the database is published");

	missing = cmd_db?device_create_by_driver(cmd_db):NULL;
	check(missing && driver_call_probe(missing) == ENOENT,
		"reject a Command DB device without a reserved memory resource");
	free(missing);
	missing = NULL;

	cmd_db_test_build(&bad);
	header = cmd_db_test_header_at(&bad);
	header->magic[0] = 0;
	check(cmd_db_test_probe(&bad, bad.storage, sizeof(bad.storage)) == EINVAL &&
		!bad.installed, "reject an invalid Command DB magic");
	cmd_db_test_free(&bad);

	memzero(bad.storage, sizeof(bad.storage));
	check(cmd_db_test_probe(&bad, bad.storage, CMD_DB_TEST_FIXED_SIZE-1) == EINVAL &&
		!bad.installed, "reject a truncated Command DB reservation");
	cmd_db_test_free(&bad);

	cmd_db_test_build(&bad);
	header = cmd_db_test_header_at(&bad);
	header->resources[0].header_offset[0] = 0xff;
	header->resources[0].header_offset[1] = 0xff;
	check(cmd_db_test_probe(&bad, bad.storage, sizeof(bad.storage)) == EOVERFLOW &&
		!bad.installed, "reject an out-of-range Command DB entry header");
	cmd_db_test_free(&bad);

	cmd_db_test_build(&bad);
	header = cmd_db_test_header_at(&bad);
	header->resources[0].count[0] = 0xff;
	header->resources[0].count[1] = 0xff;
	check(cmd_db_test_probe(&bad, bad.storage, sizeof(bad.storage)) == EOVERFLOW &&
		!bad.installed, "reject an overflowing Command DB entry count");
	cmd_db_test_free(&bad);

	cmd_db_test_build(&bad);
	header = cmd_db_test_header_at(&bad);
	entries = (cmd_db_test_entry *)header->data;
	entries[4].length[0] = 0xff;
	entries[4].length[1] = 0xff;
	check(cmd_db_test_probe(&bad, bad.storage, sizeof(bad.storage)) == EOVERFLOW &&
		!bad.installed, "reject out-of-range Command DB auxiliary data");
	cmd_db_test_free(&bad);

	cmd_db_test_build(&valid);
	check(cmd_db_test_probe(&valid, valid.storage, sizeof(valid.storage)) == 0 &&
		valid.installed, "publish a valid ARC, VRM and BCM Command DB");
	check(qcom_cmd_db_ready() == 0, "report the published Command DB ready");
	address = 0;
	check(qcom_cmd_db_read_addr("arc.lvl", &address) == 0 && address == 0x00031234U,
		"read an ARC resource address");
	address = 0;
	check(qcom_cmd_db_read_addr("vrm.vfc", &address) == 0 && address == 0x00040040U,
		"read a VRM resource address");
	address = 0;
	check(qcom_cmd_db_read_addr("bcm.vcd", &address) == 0 && address == 0x00051234U,
		"read a BCM resource address");
	type = QCOM_CMD_DB_HW_INVALID;
	check(qcom_cmd_db_read_slave_id("arc.lvl", &type) == 0 && type == QCOM_CMD_DB_HW_ARC,
		"decode the ARC slave type");
	type = QCOM_CMD_DB_HW_INVALID;
	check(qcom_cmd_db_read_slave_id("vrm.vfc", &type) == 0 && type == QCOM_CMD_DB_HW_VRM,
		"decode the VRM slave type");
	type = QCOM_CMD_DB_HW_INVALID;
	check(qcom_cmd_db_read_slave_id("bcm.vcd", &type) == 0 && type == QCOM_CMD_DB_HW_BCM,
		"decode the BCM slave type");
	check(cmd_db_test_aux("arc.lvl", arc_aux, sizeof(arc_aux)) &&
		cmd_db_test_aux("vrm.vfc", vrm_aux, sizeof(vrm_aux)) &&
		cmd_db_test_aux("bcm.vcd", bcm_aux, sizeof(bcm_aux)),
		"return auxiliary data for all three Command DB resource types");
	aux = (const void *)1;
	length = 1;
	check(qcom_cmd_db_read_aux_data("missing", &aux, &length) == ENODEV && !aux && !length,
		"reject an unknown resource without exposing auxiliary data");

	cmd_db_test_build(&other);
	header = cmd_db_test_header_at(&other);
	entries = (cmd_db_test_entry *)header->data;
	memcpy(entries[0].id, "other", 5);
	address = 0;
	check(cmd_db_test_probe(&other, other.storage, sizeof(other.storage)) == EEXIST &&
		!other.installed, "reject a second Command DB mapping");
	check(qcom_cmd_db_read_addr("arc.lvl", &address) == 0 && address == 0x00031234U &&
		qcom_cmd_db_read_addr("other", &address) == ENODEV,
		"leave the first Command DB mapping unchanged");
	cmd_db_test_free(&other);

	header = cmd_db_test_header_at(&valid);
	entries = (cmd_db_test_entry *)header->data;
	entries[4].length[0] = 0xff;
	entries[4].length[1] = 0xff;
	aux = (const void *)1;
	length = 1;
	check(qcom_cmd_db_read_aux_data("bcm.vcd", &aux, &length) == EOVERFLOW &&
		!aux && !length, "reject an auxiliary range corrupted after probe");
	entries[4].length[0] = 3;
	entries[4].length[1] = 0;

	header->resources[0].header_offset[0] = 0xff;
	header->resources[0].header_offset[1] = 0xff;
	address = 0;
	check(qcom_cmd_db_read_addr("arc.lvl", &address) == EOVERFLOW && address == 0,
		"reject an entry range corrupted after probe");
	header->resources[0].header_offset[0] = 0;
	header->resources[0].header_offset[1] = 0;

	header->magic[0] = 0;
	aux = (const void *)1;
	length = 1;
	check(qcom_cmd_db_ready() == EINVAL &&
		qcom_cmd_db_read_addr("arc.lvl", &address) == EINVAL &&
		qcom_cmd_db_read_aux_data("arc.lvl", &aux, &length) == EINVAL &&
		!aux && !length, "reject all queries after the Command DB magic changes");
	header->magic[0] = 0xdb;

	check(qcom_cmd_db_match_resource_addr(0x00040040U, 0x00040040U) &&
		qcom_cmd_db_match_resource_addr(0x000c1234U, 0x000c1235U) &&
		!qcom_cmd_db_match_resource_addr(0x00031234U, 0x00031235U) &&
		!qcom_cmd_db_match_resource_addr(0x00040000U, 0x00040010U),
		"match VRM aliases with the three-bit slave field only");

out:
	if (detached)
		check(qcom_cmd_db_test_restore(NULL, saved, saved_size),
		      "restore the original Command DB mapping");
	cmd_db_test_free(&valid);
	cmd_db_test_free(&other);
	cmd_db_test_free(&bad);
	free(missing);
	check(!detached || (qcom_cmd_db_ready() == old_ready &&
		qcom_cmd_db_read_addr("arc.lvl", &address) == old_lookup &&
		address == old_address), "observe the original Command DB after restore");
	check(cmd_db, "find the production Command DB driver");
	log_info("Qualcomm Command DB self test: %u passed, %u failed", passed, failed);
#undef check
	return failed ? EIO : 0;
}

REGISTER_DRIVER_SELFTEST(qcom_cmd_db, "qcom-cmd-db",
	"Qualcomm Command DB format, lifetime and address matching",
	qcom_cmd_db_selftest, SELFTEST_DEFAULT);
