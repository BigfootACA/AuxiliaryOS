/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <auxinstall/slot.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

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
};

static int journal_write(void *opaque,
	const struct aux_slot_journal_record *record)
{
	struct fixture *fixture = opaque;
	fixture->journal_calls++;
	fixture->journal_stage = record->stage;
	if (fixture->fail_stage == record->stage)
		return -5;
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
		.sync_firmware = sync_firmware,
		.gpt_read = gpt_read,
		.gpt_write = gpt_write,
		.gpt_readback = gpt_readback,
		.boot_lun_read = boot_lun_read,
		.boot_lun_write = boot_lun_write,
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
}

static void test_policy(void)
{
	char name[AUX_SLOT_NAME_MAX];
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
			check(fixture.lun == transaction.target_boot_lun &&
				aux_slot_validate_pair(fixture.attributes, 1) == 0,
				"completion journal loss leaves the committed target bootable");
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
	test_transactions();
	test_interruptions();
	printf("auxslot: %u checks, %u failures\n", checks, failures);
	return failures ? 1 : 0;
}
