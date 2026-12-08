/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <auxinstall/slot.h>
#include <auxinstall/slot-backend.h>
#include <auxinstall/partition.h>
#include <errno.h>
#include <fcntl.h>
#include <gpt.h>
#include <install-stream.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static unsigned checks;
static unsigned failures;

static void check(bool condition, const char *name)
{
	checks++;
	if (!condition)
		failures++;
	printf("auxslot: %s: %s\n", condition ? "ok" : "FAIL", name);
}

struct fixture {
	uint64_t attributes[2];
	uint8_t lun;
	unsigned journal_stage;
	unsigned journal_calls;
	unsigned sync_calls;
	unsigned gpt_writes;
	unsigned gpt_readbacks;
	unsigned lun_writes;
	unsigned fail_stage;
	bool corrupt_readback;
	struct aux_slot_activation_record activation;
	bool activation_valid;
	struct aux_slot_journal_record journal[AUX_SLOT_JOURNAL_COPIES];
	bool journal_valid[AUX_SLOT_JOURNAL_COPIES];
};

static int journal_write(void *opaque,
	const struct aux_slot_journal_record *record)
{
	struct fixture *fixture = opaque;
	fixture->journal_calls++;
	fixture->journal_stage = record->stage;
	if (fixture->fail_stage == record->stage)
		return -5;
	fixture->journal[(unsigned)(record->generation %
		AUX_SLOT_JOURNAL_COPIES)] = *record;
	fixture->journal_valid[(unsigned)(record->generation %
		AUX_SLOT_JOURNAL_COPIES)] = true;
	return 0;
}

static int journal_read(void *opaque, struct aux_slot_journal_record *record)
{
	struct fixture *fixture = opaque;
	struct aux_slot_journal_record copies[AUX_SLOT_JOURNAL_COPIES] = {0};
	for (unsigned index = 0; index < AUX_SLOT_JOURNAL_COPIES; index++)
		if (fixture->journal_valid[index])
			copies[index] = fixture->journal[index];
	return aux_slot_journal_choose(copies, record);
}

static int activation_read(void *opaque,
			   struct aux_slot_activation_record *record)
{
	struct fixture *fixture = opaque;

	if (!fixture->activation_valid)
		return -ENOENT;
	*record = fixture->activation;
	return 0;
}

static int activation_write(void *opaque,
			    const struct aux_slot_activation_record *record)
{
	struct fixture *fixture = opaque;

	if (!record || !aux_slot_activation_valid(record))
		return -EINVAL;
	fixture->activation = *record;
	fixture->activation_valid = true;
	return 0;
}

static int sync_firmware(void *opaque, unsigned source_slot,
	unsigned target_slot, unsigned start_index, bool dry_run,
	unsigned *completed_index)
{
	struct fixture *fixture = opaque;
	(void)source_slot;
	(void)target_slot;
	(void)start_index;
	(void)dry_run;
	fixture->sync_calls++;
	*completed_index = 18;
	if (fixture->fail_stage == AUX_SLOT_STAGE_FIRMWARE_COPY)
		return -5;
	return 0;
}

static int gpt_read(void *opaque, uint64_t attributes[2])
{
	struct fixture *fixture = opaque;
	memcpy(attributes, fixture->attributes, sizeof(fixture->attributes));
	return 0;
}

static int gpt_write(void *opaque, const uint64_t attributes[2])
{
	struct fixture *fixture = opaque;
	fixture->gpt_writes++;
	if (fixture->fail_stage == AUX_SLOT_STAGE_GPT_COMMIT)
		return -5;
	memcpy(fixture->attributes, attributes, sizeof(fixture->attributes));
	return 0;
}

static int gpt_readback(void *opaque, uint64_t attributes[2])
{
	struct fixture *fixture = opaque;
	fixture->gpt_readbacks++;
	memcpy(attributes, fixture->attributes, sizeof(fixture->attributes));
	if (fixture->corrupt_readback)
		attributes[1] ^= AUX_SLOT_ACTIVE_BIT;
	if (fixture->fail_stage == AUX_SLOT_STAGE_GPT_VERIFY)
		return -5;
	return 0;
}

static int boot_lun_read(void *opaque, uint8_t *value)
{
	struct fixture *fixture = opaque;
	*value = fixture->lun;
	return 0;
}

static int boot_lun_write(void *opaque, uint8_t value)
{
	struct fixture *fixture = opaque;
	fixture->lun_writes++;
	if (fixture->fail_stage == AUX_SLOT_STAGE_BOOT_LUN_WRITE)
		return -5;
	fixture->lun = value;
	return 0;
}

static struct aux_slot_transaction_ops operations(struct fixture *fixture)
{
	return (struct aux_slot_transaction_ops){
		.opaque = fixture,
		.journal_write = journal_write,
		.journal_read = journal_read,
		.sync_firmware = sync_firmware,
		.gpt_read = gpt_read,
		.gpt_write = gpt_write,
		.gpt_readback = gpt_readback,
		.boot_lun_read = boot_lun_read,
		.boot_lun_write = boot_lun_write,
		.activation_read = activation_read,
		.activation_write = activation_write,
	};
}

static struct fixture initial_fixture(void)
{
	return (struct fixture){
		.attributes = {
			aux_slot_default_attributes(UINT64_C(0x8000000000000123), true),
			aux_slot_default_attributes(UINT64_C(0x4000000000000456), false),
		},
		.lun = 1,
	};
}

static void test_attributes(void)
{
	struct fixture fixture = initial_fixture();
	struct aux_slot_transaction transaction;
	struct aux_slot_attributes decoded;
	uint64_t expected[2];
	check(!aux_slot_decode_attributes(fixture.attributes[0], &decoded) &&
		decoded.priority == 3 && decoded.active && decoded.successful &&
		!decoded.unbootable, "decode Qualcomm slot bits");
	check(aux_slot_validate_pair(fixture.attributes, 0) == 0,
		"accept one active bootable slot");
	expected[0] = aux_slot_one_shot_attributes(fixture.attributes[0], false,
		false);
	expected[1] = aux_slot_one_shot_attributes(fixture.attributes[1], true,
		true);
	check(!aux_slot_plan_reboot_other(fixture.attributes, 0, 1,
		&transaction) && !memcmp(transaction.new_attributes, expected,
		sizeof(expected)) && transaction.target_boot_lun == 2,
		"plan one-shot target and boot LUN");
	{
		uint64_t unbootable[2] = {
			fixture.attributes[0],
			aux_slot_new_write_attributes(fixture.attributes[1], false),
		};
		check(aux_slot_plan_reboot_other(unbootable, 0, 1,
			&transaction) == -EPERM,
			"reject reboot to an unbootable target");
	}
	check(aux_slot_plan_reboot_other(fixture.attributes, 0, 2,
		&transaction) == -ESTALE,
		"reject a boot LUN that does not identify the active slot");
	check(aux_slot_validate_pair(expected, 1) == 0,
		"planned target keeps a bootable fallback");
	check((aux_slot_new_write_attributes(fixture.attributes[1], false) &
		AUX_SLOT_MANAGED_MASK) == AUX_SLOT_UNBOOTABLE_BIT,
		"new slot is unbootable before verification");
	struct aux_slot_attributes verified;
	check(!aux_slot_decode_attributes(aux_slot_verified_write_attributes(
		fixture.attributes[1], false, false), &verified) &&
		verified.priority == 2 && verified.retry == 7 && !verified.active &&
		!verified.successful && !verified.unbootable,
		"verified slot gets retry budget without becoming default");
	check(!aux_slot_decode_attributes(aux_slot_verified_write_attributes(
		fixture.attributes[1], true, true), &verified) &&
		verified.priority == 3 && verified.retry == 7 && verified.active &&
		!verified.successful && !verified.unbootable,
		"verified slot gets default priority when selected");
	expected[0] = fixture.attributes[0] | AUX_SLOT_ACTIVE_BIT;
	expected[1] = fixture.attributes[1] | AUX_SLOT_ACTIVE_BIT;
	check(aux_slot_validate_pair(expected, 0) == -EPERM,
		"reject two active slots");
	expected[1] = aux_slot_set_attributes(fixture.attributes[1], 0, false,
		0, false, true);
	check(aux_slot_validate_pair(expected, 0) == 0,
		"allow an unbootable inactive slot");
	expected[0] = aux_slot_set_attributes(fixture.attributes[0], 0, true,
		0, false, true);
	check(aux_slot_validate_pair(expected, 0) == -EPERM,
		"reject an unbootable active slot");
	uint64_t staged[2], verified_pair[2];
	check(!aux_slot_plan_new_install(fixture.attributes, 0, 1, true,
		staged, verified_pair) &&
		(staged[1] & AUX_SLOT_UNBOOTABLE_BIT) &&
		!(staged[1] & AUX_SLOT_SUCCESSFUL_BIT) &&
		!(verified_pair[1] & AUX_SLOT_SUCCESSFUL_BIT) &&
		!(verified_pair[1] & AUX_SLOT_UNBOOTABLE_BIT) &&
		aux_slot_validate_activation_pair(verified_pair, 1) == 0,
		"new install stages unbootable then verifies before activation");
	check(!aux_slot_plan_verified_activation(staged, 0, 1, 1,
		&transaction) &&
		!memcmp(transaction.new_attributes, verified_pair,
			sizeof(verified_pair)) && transaction.target_boot_lun == 2,
		"verified activation consumes only an unbootable staged target");
	uint64_t bad_fallback[2];
	memcpy(bad_fallback, fixture.attributes, sizeof(bad_fallback));
	bad_fallback[0] = aux_slot_set_attributes(bad_fallback[0], 0, true,
		0, false, true);
	check(aux_slot_plan_new_install(bad_fallback, 0, 1, true, staged,
		verified_pair) < 0, "new install rejects an unbootable fallback");
	{
		uint64_t trial_target = aux_slot_set_attributes(
			fixture.attributes[1], 2, false, 1, false, false);
		uint64_t trial_pair[2] = {fixture.attributes[0], trial_target};
		struct aux_slot_attributes decoded_trial;
		unsigned int fallback_slot;

		check(!aux_slot_plan_reboot_other(trial_pair, 0, 1, &transaction) &&
			!aux_slot_decode_attributes(transaction.new_attributes[1],
				&decoded_trial) && !decoded_trial.successful &&
			decoded_trial.retry == 1 &&
			!aux_slot_plan_boot_failure(transaction.new_attributes, 1,
				staged, &fallback_slot),
			"trial target keeps retry state for production rollback");
	}
	{
		uint64_t failed_pair[2];
		unsigned fallback_slot;
		uint64_t trial = aux_slot_set_attributes(fixture.attributes[1], 2,
			true, 1, false, false);
		uint64_t trial_pair[2] = {
			aux_slot_default_attributes(fixture.attributes[0], false), trial};

		check(!aux_slot_plan_boot_failure(trial_pair, 1, failed_pair,
			&fallback_slot) && fallback_slot == 0 &&
			(failed_pair[1] & AUX_SLOT_UNBOOTABLE_BIT) &&
			(failed_pair[0] & AUX_SLOT_ACTIVE_BIT),
			"failed trial exhausts retry budget and rolls back");
	}
}

static void test_policy(void)
{
	char name[AUX_SLOT_NAME_MAX];
	check(sizeof(struct aux_slot_firmware_record) ==
		AUX_SLOT_FIRMWARE_RECORD_SIZE &&
		AUX_SLOT_FIRMWARE_RECORD_OFFSET == 2U * AUX_SLOT_JOURNAL_SIZE,
		"keep durable firmware identity records after phase journal copies");
	check(!strcmp(AUX_INSTALL_AUXOS_META_PARTITION_NAME, "auxos_meta") &&
		!strcmp(AUX_INSTALL_AUXOS_META_PARTITION_TYPE_GUID,
			"79d566d7-2ee7-4eeb-b3f8-3c6f404417a0") &&
		AUX_INSTALL_AUXOS_META_PARTITION_SIZE == 4U * 1024U * 1024U &&
		AUX_INSTALL_AUXOS_META_PARTITION_ALIGNMENT == 1024U * 1024U,
		"keep the auxos_meta partition contract stable");
	check(aux_slot_firmware_classify("abl_a") == AUX_SLOT_FIRMWARE_ALLOW &&
		aux_slot_firmware_classify("keymaster_b") == AUX_SLOT_FIRMWARE_DENY &&
		aux_slot_firmware_classify("recovery_a") == AUX_SLOT_FIRMWARE_EXCLUDED &&
		aux_slot_firmware_classify("modem_a") == AUX_SLOT_FIRMWARE_DENY,
		"classify firmware allowlist and denylist");
	check(!aux_slot_firmware_name("abl", 1, name) && !strcmp(name, "abl_b"),
		"construct fixed slot partition name");
	check(!aux_slot_firmware_name("xbl_config", 0, name) &&
		!strcmp(name, "xbl_config_a"),
		"allow firmware names with an internal underscore");
	check(aux_slot_firmware_name("abl_a", 1, name) < 0 &&
		aux_slot_firmware_name("keymaster", 1, name) < 0,
		"reject suffix injection and TEE data");
}

static void test_journal(void)
{
	struct aux_slot_journal_record copies[2] = {
		{.generation = 2, .source_slot = 0, .target_slot = 1,
			.stage = AUX_SLOT_STAGE_GPT_VERIFY, .flags = 1U | (2U << 8)},
		{.generation = 1, .source_slot = 0, .target_slot = 1,
			.stage = AUX_SLOT_STAGE_FIRMWARE_COPY, .flags = 1U | (2U << 8)},
	};
	struct aux_slot_journal_record chosen;
	aux_slot_journal_seal(&copies[0]);
	aux_slot_journal_seal(&copies[1]);
	check(sizeof(copies[0]) == AUX_SLOT_JOURNAL_SIZE,
		"keep a fixed-size durable slot journal record");
	check(aux_slot_journal_valid(&copies[0]) &&
		!aux_slot_journal_choose(copies, &chosen) && chosen.generation == 2,
		"choose newest valid journal copy");
	copies[0].crc32c ^= 1U;
	check(aux_slot_journal_valid(&copies[1]) &&
		!aux_slot_journal_choose(copies, &chosen) && chosen.generation == 1,
		"fall back to older journal copy after torn write");
}

static void test_gpt_commit_recovery(void)
{
	char disk_path[] = "/run/auxslot-gpt.XXXXXX";
	char journal_path[] = "/run/auxslot-journal.XXXXXX";
	uint64_t old[AUX_SLOT_COUNT] = {
		(UINT64_C(3) << AUX_SLOT_PRIORITY_SHIFT) | AUX_SLOT_ACTIVE_BIT |
			AUX_SLOT_SUCCESSFUL_BIT,
		(UINT64_C(2) << AUX_SLOT_PRIORITY_SHIFT) |
			AUX_SLOT_SUCCESSFUL_BIT,
	};
	uint64_t next[AUX_SLOT_COUNT] = {
		(UINT64_C(2) << AUX_SLOT_PRIORITY_SHIFT) | AUX_SLOT_SUCCESSFUL_BIT,
		(UINT64_C(3) << AUX_SLOT_PRIORITY_SHIFT) | AUX_SLOT_ACTIVE_BIT |
			(UINT64_C(7) << AUX_SLOT_RETRY_SHIFT),
	};
	uint64_t actual[AUX_SLOT_COUNT];
	struct aux_slot_journal_record record = {
		.generation = 1,
		.source_slot = 0,
		.target_slot = 1,
		.stage = AUX_SLOT_STAGE_GPT_COMMIT,
		.flags = 1U | (2U << AUX_SLOT_JOURNAL_TARGET_LUN_SHIFT),
	};
	static struct aux_slot_backend backend;
	struct aux_slot_transaction_ops operations;
	gpt *table = NULL;
	gpt_region header, entries;
	gpt_entry entry = {
		.type = {1},
		.guid = {1},
		.first_lba = 2048,
		.last_lba = 4095,
		.attributes = 0,
	};
	uint8_t disk_guid[16] = {1};
	uint8_t *saved_header = NULL, *saved_entries = NULL;
	int fd = -1, journal_fd = -1, error = -EIO;
	bool prepared = false, recovered = false;

	fd = mkstemp(disk_path);
	journal_fd = mkstemp(journal_path);
	if (fd < 0 || journal_fd < 0 || ftruncate(fd, 16 * 1024 * 1024) < 0 ||
		ftruncate(journal_fd, AUX_SLOT_ACTIVATION_RECORD_OFFSET +
			AUX_SLOT_ACTIVATION_SIZE) < 0 ||
		gpt_create(fd, 512, disk_guid, &table) < 0)
		goto out;
	entry.attributes = old[0];
	memcpy(entry.name, "boot_a", sizeof("boot_a"));
	if (gpt_set_entry(table, 0, &entry) < 0) {
		error = -errno;
		goto out;
	}
	entry.guid[0] = 2;
	entry.first_lba = 4096;
	entry.last_lba = 6143;
	entry.attributes = old[1];
	memcpy(entry.name, "boot_b", sizeof("boot_b"));
	if (gpt_set_entry(table, 1, &entry) < 0 || gpt_commit(table) < 0)
		goto out;
	gpt_free(table);
	table = NULL;
	if (gpt_load(fd, 512, &table) < 0 ||
		gpt_regions(table, GPT_COPY_PRIMARY, &header, &entries) < 0)
		goto out;
	saved_header = malloc(header.size);
	saved_entries = malloc(entries.size);
	if (!saved_header || !saved_entries ||
		pread(fd, saved_header, header.size, header.offset) !=
			(ssize_t)header.size ||
		pread(fd, saved_entries, entries.size, entries.offset) !=
			(ssize_t)entries.size ||
		gpt_set_attributes(table, 0, next[0]) < 0 ||
		gpt_set_attributes(table, 1, next[1]) < 0 || gpt_commit(table) < 0 ||
		pwrite(fd, saved_entries, entries.size, entries.offset) !=
			(ssize_t)entries.size ||
		pwrite(fd, saved_header, header.size, header.offset) !=
			(ssize_t)header.size || fsync(fd) < 0)
		goto out;
	gpt_free(table);
	table = NULL;
	memcpy(record.old_attributes, old, sizeof(old));
	memcpy(record.new_attributes, next, sizeof(next));
	aux_slot_journal_seal(&record);
	if (pwrite(journal_fd, &record, sizeof(record), AUX_SLOT_JOURNAL_SIZE) !=
		(ssize_t)sizeof(record) || fsync(journal_fd) < 0)
		goto out;
	prepared = true;
	backend = (struct aux_slot_backend){.fd = -1, .journal_fd = -1};
	error = aux_slot_backend_init(&backend, fd, -1, 0, journal_fd, "fixture");
	if (!error) {
		operations = aux_slot_backend_operations(&backend);
		recovered = !operations.gpt_read(operations.opaque, actual) &&
			!memcmp(actual, next, sizeof(next));
		aux_slot_backend_close(&backend);
	}
out:
	if (table)
		gpt_free(table);
	if (fd >= 0)
		close(fd);
	if (journal_fd >= 0)
		close(journal_fd);
	if (fd >= 0)
		unlink(disk_path);
	if (journal_fd >= 0)
		unlink(journal_path);
	free(saved_header);
	free(saved_entries);
	check(prepared && recovered,
		"GPT_COMMIT resumes from the backup after an interrupted mirror write");
}

static void test_firmware_resume(void)
{
	char disk_path[] = "/run/auxslot-fw.XXXXXX";
	char journal_path[] = "/run/auxslot-fw-journal.XXXXXX";
	static struct aux_slot_backend backend;
	struct aux_slot_transaction_ops operations;
	struct aux_slot_firmware_record record = {
		.index = 0,
		.source_slot = 0,
		.target_slot = 1,
	};
	install_stream_measurement source_hash, target_hash;
	gpt *table = NULL;
	gpt_entry entry = {
		.type = {1},
		.guid = {1},
	};
	uint8_t disk_guid[16] = {2};
	uint8_t source_data[512], target_data[512];
	uint8_t readback[sizeof(source_data)];
	unsigned int completed = 0;
	int fd = -1, journal_fd = -1, error = -EIO;
	bool prepared = false, resumed = false;

	memset(source_data, 0x5a, sizeof(source_data));
	memset(target_data, 0xa5, sizeof(target_data));
	fd = mkstemp(disk_path);
	journal_fd = mkstemp(journal_path);
	if (fd < 0 || journal_fd < 0 || ftruncate(fd, 16 * 1024 * 1024) < 0 ||
		ftruncate(journal_fd, AUX_SLOT_ACTIVATION_RECORD_OFFSET +
			AUX_SLOT_ACTIVATION_SIZE) < 0 ||
		gpt_create(fd, 512, disk_guid, &table) < 0)
		goto out;
	entry.first_lba = 2048;
	entry.last_lba = 4095;
	strcpy(entry.name, "boot_a");
	if (gpt_set_entry(table, 0, &entry) < 0)
		goto out;
	entry.guid[0] = 2;
	entry.first_lba = 4096;
	entry.last_lba = 6143;
	strcpy(entry.name, "boot_b");
	if (gpt_set_entry(table, 1, &entry) < 0) {
		error = -errno;
		goto out;
	}
	entry.guid[0] = 3;
	entry.first_lba = 8192;
	entry.last_lba = 8192;
	strcpy(entry.name, "xbl_a");
	if (gpt_set_entry(table, 2, &entry) < 0) {
		error = -errno;
		goto out;
	}
	entry.guid[0] = 4;
	entry.first_lba = 10240;
	entry.last_lba = 10240;
	strcpy(entry.name, "xbl_b");
	if (gpt_set_entry(table, 3, &entry) < 0 || gpt_commit(table) < 0) {
		error = -errno;
		goto out;
	}
	if (pwrite(fd, source_data, sizeof(source_data), 8192U * 512U) !=
		(ssize_t)sizeof(source_data) ||
		pwrite(fd, target_data, sizeof(target_data), 10240U * 512U) !=
		(ssize_t)sizeof(target_data) || fsync(fd) < 0 ||
		install_stream_measure_fd(INSTALL_STREAM_TARGET_RANGE, fd,
			8192U * 512U, sizeof(source_data), &source_hash) < 0 ||
		install_stream_measure_fd(INSTALL_STREAM_TARGET_RANGE, fd,
			10240U * 512U, sizeof(target_data), &target_hash) < 0)
		goto out;
	memcpy(record.source_type, (uint8_t[16]){ 1 }, 16);
	memcpy(record.source_guid, (uint8_t[16]){ 3 }, 16);
	memcpy(record.target_type, (uint8_t[16]){ 1 }, 16);
	memcpy(record.target_guid, (uint8_t[16]){ 4 }, 16);
	record.source_first_lba = 8192;
	record.source_last_lba = 8192;
	record.target_first_lba = 10240;
	record.target_last_lba = 10240;
	memcpy(record.source_sha256, source_hash.sha256,
		sizeof(record.source_sha256));
	memcpy(record.target_before_sha256, target_hash.sha256,
		sizeof(record.target_before_sha256));
	aux_slot_firmware_record_seal(&record);
	if (pwrite(journal_fd, &record, sizeof(record),
		AUX_SLOT_FIRMWARE_RECORD_OFFSET) != (ssize_t)sizeof(record) ||
		fsync(journal_fd) < 0 || pwrite(fd, source_data, 17,
			10240U * 512U) != 17 || fsync(fd) < 0)
		goto out;
	prepared = true;
	backend = (struct aux_slot_backend){.fd = -1, .journal_fd = -1};
	error = aux_slot_backend_init(&backend, fd, -1, 0, journal_fd, "fixture");
	if (!error) {
		operations = aux_slot_backend_operations(&backend);
		error = operations.sync_firmware(operations.opaque, 0, 1, 0,
			false, &completed);
		resumed = !error && completed == 1 &&
			pread(fd, readback, sizeof(readback), 10240U * 512U) ==
			(ssize_t)sizeof(readback) &&
			!memcmp(readback, source_data, sizeof(readback));
		aux_slot_backend_close(&backend);
	}
out:
	if (table)
		gpt_free(table);
	if (fd >= 0)
		close(fd);
	if (journal_fd >= 0)
		close(journal_fd);
	if (fd >= 0)
		unlink(disk_path);
	if (journal_fd >= 0)
		unlink(journal_path);
	check(prepared && resumed,
		"state-zero AUXFW1 retries a target changed during power loss");
}

static void test_transactions(void)
{
	struct fixture fixture = initial_fixture();
	struct aux_slot_transaction transaction;
	struct aux_slot_transaction_ops ops = operations(&fixture);
	uint64_t old[2];
	memcpy(old, fixture.attributes, sizeof(old));
	check(!aux_slot_plan_reboot_other(old, 0, fixture.lun, &transaction) &&
		!aux_slot_transaction_run(&transaction, &ops, true) &&
		!memcmp(fixture.attributes, old, sizeof(old)) && fixture.lun == 1 &&
		fixture.gpt_writes == 0 && fixture.lun_writes == 0 &&
		fixture.journal_calls == 0,
		"dry-run performs reads but no writes");
	struct aux_slot_transaction_ops missing_journal = ops;
	missing_journal.journal_write = NULL;
	fixture = initial_fixture();
	check(!aux_slot_plan_reboot_other(fixture.attributes, 0, fixture.lun,
		&transaction) && aux_slot_transaction_run(&transaction,
		&missing_journal, false) == -ENOTSUP && fixture.gpt_writes == 0 &&
		fixture.lun_writes == 0,
		"non-dry-run refuses a missing durable journal before mutation");
	struct aux_slot_transaction_ops missing_journal_read = ops;
	missing_journal_read.journal_read = NULL;
	fixture = initial_fixture();
	check(!aux_slot_plan_reboot_other(fixture.attributes, 0, fixture.lun,
		&transaction) && aux_slot_transaction_run(&transaction,
			&missing_journal_read, false) == -ENOTSUP && fixture.gpt_writes == 0,
		"non-dry-run refuses a journal without durable readback");
	fixture = initial_fixture();
	ops = operations(&fixture);
	check(!aux_slot_plan_reboot_other(fixture.attributes, 0, fixture.lun,
		&transaction) && !aux_slot_transaction_run(&transaction, &ops, false) &&
		fixture.attributes[1] == transaction.new_attributes[1] && fixture.lun == 2,
		"commit firmware, GPT, then boot LUN");
	fixture = initial_fixture();
	ops = operations(&fixture);
	check(!aux_slot_plan_reboot_other(fixture.attributes, 0, fixture.lun,
		&transaction), "prepare interruption fixtures");
	fixture.fail_stage = AUX_SLOT_STAGE_BOOT_LUN_WRITE;
	check(aux_slot_transaction_run(&transaction, &ops, false) < 0 &&
		!memcmp(fixture.attributes, old, sizeof(old)) && fixture.lun == 1,
		"boot LUN failure restores old GPT and LUN");
	fixture = initial_fixture();
	ops = operations(&fixture);
	check(!aux_slot_plan_reboot_other(fixture.attributes, 0, fixture.lun,
		&transaction), "prepare completion journal failure fixture");
	fixture.fail_stage = AUX_SLOT_STAGE_COMPLETE;
	check(aux_slot_transaction_run(&transaction, &ops, false) < 0 &&
		!memcmp(fixture.attributes, old, sizeof(old)) && fixture.lun == 1,
		"completion journal failure restores GPT and LUN");
	fixture = initial_fixture();
	ops = operations(&fixture);
	check(!aux_slot_plan_reboot_other(fixture.attributes, 0, fixture.lun,
		&transaction), "prepare GPT commit journal failure fixture");
	fixture.fail_stage = AUX_SLOT_STAGE_GPT_COMMIT;
	check(aux_slot_transaction_run(&transaction, &ops, false) < 0 &&
		fixture.gpt_writes == 0 && fixture.lun_writes == 0 &&
		!memcmp(fixture.attributes, old, sizeof(old)) && fixture.lun == 1,
		"GPT sector writes require a durable commit phase");
	fixture = initial_fixture();
	ops = operations(&fixture);
		check(!aux_slot_plan_reboot_other(fixture.attributes, 0, fixture.lun,
		&transaction), "prepare resume fixture");
	memcpy(fixture.attributes, transaction.new_attributes,
		sizeof(fixture.attributes));
	fixture.lun = transaction.target_boot_lun;
	struct aux_slot_journal_record record = {
		.generation = 8, .source_slot = 0, .target_slot = 1,
		.stage = AUX_SLOT_STAGE_GPT_VERIFY, .firmware_index = 18,
		.flags = 1U | (2U << 8),
	};
	memcpy(record.old_attributes, transaction.old_attributes,
		sizeof(record.old_attributes));
	memcpy(record.new_attributes, transaction.new_attributes,
		sizeof(record.new_attributes));
	aux_slot_journal_seal(&record);
	check(!aux_slot_transaction_resume(&transaction, &record, &ops),
		"resume committed GPT and boot LUN state");
	fixture = initial_fixture();
	ops = operations(&fixture);
	check(!aux_slot_plan_reboot_other(fixture.attributes, 0, fixture.lun,
		&transaction), "prepare post-GPT interruption fixture");
	memcpy(fixture.attributes, transaction.new_attributes,
		sizeof(fixture.attributes));
	record.stage = AUX_SLOT_STAGE_FIRMWARE_VERIFY;
	record.generation = 9;
	aux_slot_journal_seal(&record);
	check(!aux_slot_transaction_resume(&transaction, &record, &ops) &&
		fixture.lun == transaction.target_boot_lun &&
		!memcmp(fixture.attributes, transaction.new_attributes,
			sizeof(fixture.attributes)),
		"resume after GPT commit before boot LUN journal");
}

static void test_activation_contract(void)
{
	static const char *const names[] = {
		"boot", "init_boot", "vendor_boot", "dtbo", "vbmeta",
	};
	struct aux_slot_activate_partition partitions[5] = {0};
	struct aux_slot_activate_req request = {0};
	struct aux_slot_activate_result result;
	struct fixture fixture = initial_fixture();
	struct aux_slot_transaction_ops ops = operations(&fixture);

	for (unsigned int index = 0; index < 5U; index++) {
		partitions[index].name = names[index];
		partitions[index].name_length = strlen(names[index]);
		partitions[index].image_bytes = 4096;
		memset(partitions[index].image_sha256, (int)index + 1,
		       sizeof(partitions[index].image_sha256));
		partitions[index].partition_bytes = 4096;
		memset(partitions[index].partition_sha256, (int)index + 1,
		       sizeof(partitions[index].partition_sha256));
	}
	{
		uint64_t staged[AUX_SLOT_COUNT], verified[AUX_SLOT_COUNT];
		struct aux_slot_attributes staged_target;

		check(!aux_slot_plan_new_install(fixture.attributes, 0, 1, false,
			staged, verified) &&
			!aux_slot_decode_attributes(staged[1], &staged_target) &&
			staged_target.unbootable && !staged_target.successful,
			"production staging writer prepares the inactive target");
		memcpy(fixture.attributes, staged, sizeof(fixture.attributes));
	}
	request = (struct aux_slot_activate_req){
		.target_slot = 'b',
		.partitions = partitions,
		.partition_count = 5,
		.operations = &ops,
	};
	memset(request.install_id, 0x11, sizeof(request.install_id));
	memset(request.manifest_sha256, 0x22,
	       sizeof(request.manifest_sha256));
	fixture.fail_stage = AUX_SLOT_STAGE_GPT_VERIFY;
	check(aux_slot_activate_verified(&request, &result) == EIO &&
	      !result.already_done, "activation records a partial transaction");
	request.install_id[0] = 0x33;
	check(aux_slot_activate_verified(&request, &result) == EBUSY,
	      "different activation id is busy while a transaction is pending");
	request.install_id[0] = 0x11;
	fixture.fail_stage = 0;
	check(!aux_slot_activate_verified(&request, &result) &&
	      !result.already_done && result.stage == AUX_SLOT_STAGE_COMPLETE,
		"same activation id resumes a partial transaction");
	check(!aux_slot_activate_verified(&request, &result) &&
	      result.already_done, "completed activation is idempotent");
	{
		uint64_t failed[AUX_SLOT_COUNT];
		unsigned int fallback;

		fixture.attributes[0] = aux_slot_set_attributes(
			fixture.attributes[0], 2U, false, 0, true, false);
		fixture.attributes[1] = aux_slot_set_attributes(
			fixture.attributes[1], 3U, true, 1, false, false);
		fixture.lun = 2;
		check(!aux_slot_plan_boot_failure(fixture.attributes, 1, failed,
			&fallback) && fallback == 0,
			"boot-failed invalidates the completed target");
		memcpy(fixture.attributes, failed, sizeof(fixture.attributes));
		fixture.lun = 1;
		check(!aux_slot_activate_verified(&request, &result) &&
			!result.already_done && fixture.activation.target_slot == 1,
			"completed activation reruns after its target is rolled back");
	}
	{
		uint64_t staged[AUX_SLOT_COUNT], verified[AUX_SLOT_COUNT];

		fixture.attributes[0] = aux_slot_set_attributes(
			fixture.attributes[0], 2U, true, 0, true, false);
		fixture.attributes[1] = aux_slot_set_attributes(
			fixture.attributes[1], 0U, false, 0, false, true);
		fixture.lun = 1;
		check(!aux_slot_plan_new_install(fixture.attributes, 0, 1, false,
			staged, verified),
			"stage after boot-failed rollback");
		memcpy(fixture.attributes, staged, sizeof(fixture.attributes));
		request.target_slot = 'b';
		request.install_id[0] = 0x44;
		fixture.fail_stage = AUX_SLOT_STAGE_JOURNAL;
		check(aux_slot_activate_verified(&request, &result) == EIO &&
			fixture.activation.state == AUX_SLOT_ACTIVATION_PENDING,
			"lost first journal leaves a pending activation record");
		fixture.fail_stage = 0;
		request.install_id[0] = 0x44;
		request.manifest_sha256[0] = 0x99;
		check(aux_slot_activate_verified(&request, &result) == EINVAL,
			"stale pending activation rejects a same-id digest change");
		request.manifest_sha256[0] = 0x22;
		request.install_id[0] = 0x55;
		check(!aux_slot_activate_verified(&request, &result) &&
			fixture.activation.state == AUX_SLOT_ACTIVATION_COMPLETE &&
			fixture.activation.target_slot == 1,
			"stale pending activation can be replaced after power loss");
	}
	{
		uint64_t staged[AUX_SLOT_COUNT], verified[AUX_SLOT_COUNT];

		fixture.lun = 2;
		check(!aux_slot_plan_new_install(fixture.attributes, 1, 0, false,
			staged, verified), "stage the same package on the other slot");
		memcpy(fixture.attributes, staged, sizeof(fixture.attributes));
		request.target_slot = 'a';
		check(!aux_slot_activate_verified(&request, &result) &&
			fixture.activation.state == AUX_SLOT_ACTIVATION_COMPLETE &&
			fixture.activation.target_slot == 0,
			"completed activation may reuse an install id on the other slot");
	}
	fixture.lun = 1;
	{
		uint64_t staged[AUX_SLOT_COUNT], verified[AUX_SLOT_COUNT];

		check(!aux_slot_plan_new_install(fixture.attributes, 0, 1, false,
			staged, verified), "stage a digest-mismatched package");
		memcpy(fixture.attributes, staged, sizeof(fixture.attributes));
		request.target_slot = 'b';
		request.manifest_sha256[0] = 0x99;
		check(aux_slot_activate_verified(&request, &result) == EINVAL,
			"same install id rejects a different manifest digest");
		request.manifest_sha256[0] = 0x22;
		check(!aux_slot_activate_verified(&request, &result) &&
			fixture.activation.target_slot == 1,
			"same install id accepts the matching manifest digest");
	}
}

static void test_interruptions(void)
{
	static const enum aux_slot_stage stages[] = {
		AUX_SLOT_STAGE_JOURNAL,
		AUX_SLOT_STAGE_FIRMWARE_COPY,
		AUX_SLOT_STAGE_FIRMWARE_VERIFY,
		AUX_SLOT_STAGE_GPT_COMMIT,
		AUX_SLOT_STAGE_GPT_VERIFY,
		AUX_SLOT_STAGE_BOOT_LUN_WRITE,
		AUX_SLOT_STAGE_BOOT_LUN_VERIFY,
		AUX_SLOT_STAGE_COMPLETE,
	};
	for (size_t i = 0; i < sizeof(stages) / sizeof(stages[0]); i++) {
		struct fixture fixture = initial_fixture();
		struct aux_slot_transaction transaction;
		struct aux_slot_transaction_ops ops = operations(&fixture);
		uint64_t old[AUX_SLOT_COUNT];
		memcpy(old, fixture.attributes, sizeof(old));
		check(!aux_slot_plan_reboot_other(old, 0, fixture.lun, &transaction),
			"prepare each interruption point");
		fixture.fail_stage = stages[i];
		check(aux_slot_transaction_run(&transaction, &ops, false) < 0,
			"interruption returns an error for every transaction stage");
		if (stages[i] == AUX_SLOT_STAGE_COMPLETE) {
			check(fixture.lun == 1 &&
				aux_slot_validate_pair(fixture.attributes, 0) == 0,
				"completion journal loss restores the original bootable slot");
		} else {
			check(fixture.lun == 1 &&
				aux_slot_validate_pair(fixture.attributes, 0) == 0 &&
				!((fixture.attributes[0] ^ old[0]) & ~AUX_SLOT_MANAGED_MASK) &&
				!((fixture.attributes[1] ^ old[1]) & ~AUX_SLOT_MANAGED_MASK),
				"interruption preserves the original Android slot and unrelated bits");
		}
	}
}

int main(void)
{
	test_attributes();
	test_policy();
	test_journal();
	test_gpt_commit_recovery();
	test_firmware_resume();
	test_transactions();
	test_activation_contract();
	test_interruptions();
	printf("auxslot: %u checks, %u failures\n", checks, failures);
	return failures ? 1 : 0;
}
