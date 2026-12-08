/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <auxinstall/slot.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static const char *const firmware_bases[] = {
	"xbl", "xbl_config", "abl", "tz", "hyp", "devcfg", "qupfw",
	"qupv3fw", "aop", "aop_config", "cpucp", "imagefv", "shrm",
	"uefi", "multiimgoem", "dsp", "cmnlib", "cmnlib64",
};

static const char *const excluded_bases[] = {
	"boot", "init_boot", "vendor_boot", "dtbo", "vbmeta",
	"vbmeta_system", "recovery", "super",
};

static const char *const denied_bases[] = {
	"modem", "modemst1", "modemst2", "fsg", "persist", "keymaster",
	"keystore", "tzdata", "rpm", "rpmb", "devinfo", "modem_x",
	"keymaster_x", "keystore_x",
};

static bool base_matches(const char *name, const char *const *list,
	size_t count)
{
	if (!name || !*name)
		return false;
	for (size_t i = 0; i < count; i++)
		if (!strcmp(name, list[i]))
			return true;
	return false;
}

static uint16_t journal_tag(const uint64_t old_attributes[AUX_SLOT_COUNT],
	const uint64_t new_attributes[AUX_SLOT_COUNT], unsigned source_slot,
	unsigned target_slot, uint8_t old_lun, uint8_t target_lun)
{
	uint8_t data[4U * sizeof(uint64_t) + 4U] = {0};
	uint32_t crc;
	memcpy(data, old_attributes, 2U * sizeof(uint64_t));
	memcpy(data + 2U * sizeof(uint64_t), new_attributes,
		2U * sizeof(uint64_t));
	data[4U * sizeof(uint64_t)] = (uint8_t)source_slot;
	data[4U * sizeof(uint64_t) + 1U] = (uint8_t)target_slot;
	data[4U * sizeof(uint64_t) + 2U] = old_lun;
	data[4U * sizeof(uint64_t) + 3U] = target_lun;
	crc = aux_slot_crc32c(data, sizeof(data));
	return (uint16_t)(crc ? crc : 1U);
}

static unsigned field(uint64_t raw, uint64_t mask, unsigned shift)
{
	return (unsigned)((raw & mask) >> shift);
}

int aux_slot_decode_attributes(uint64_t raw,
	struct aux_slot_attributes *decoded)
{
	if (!decoded)
		return -EINVAL;
	*decoded = (struct aux_slot_attributes){
		.raw = raw,
		.priority = field(raw, AUX_SLOT_PRIORITY_MASK,
			AUX_SLOT_PRIORITY_SHIFT),
		.active = !!(raw & AUX_SLOT_ACTIVE_BIT),
		.retry = field(raw, AUX_SLOT_RETRY_MASK, AUX_SLOT_RETRY_SHIFT),
		.successful = !!(raw & AUX_SLOT_SUCCESSFUL_BIT),
		.unbootable = !!(raw & AUX_SLOT_UNBOOTABLE_BIT),
	};
	return 0;
}

uint64_t aux_slot_set_attributes(uint64_t old, unsigned priority,
	bool active, unsigned retry, bool successful, bool unbootable)
{
	uint64_t managed;
	if (priority > 3U || retry > 7U)
		return old;
	managed = ((uint64_t)priority << AUX_SLOT_PRIORITY_SHIFT) |
		(active ? AUX_SLOT_ACTIVE_BIT : 0) |
		((uint64_t)retry << AUX_SLOT_RETRY_SHIFT) |
		(successful ? AUX_SLOT_SUCCESSFUL_BIT : 0) |
		(unbootable ? AUX_SLOT_UNBOOTABLE_BIT : 0);
	return (old & ~AUX_SLOT_MANAGED_MASK) | managed;
}

uint64_t aux_slot_default_attributes(uint64_t old, bool active)
{
	return aux_slot_set_attributes(old, active ? 3U : 2U, active, 0,
		true, false);
}

uint64_t aux_slot_one_shot_attributes(uint64_t old, bool active,
	bool target)
{
	return aux_slot_set_attributes(old, target ? 3U : 2U, active,
		target ? 7U : 0U, true, false);
}

uint64_t aux_slot_new_write_attributes(uint64_t old, bool active)
{
	(void)active;
	return aux_slot_set_attributes(old, 0, false, 0, false, true);
}

uint64_t aux_slot_verified_write_attributes(uint64_t old, bool active,
	bool default_slot)
{
	return aux_slot_set_attributes(old, default_slot ? 3U : 2U, active, 7U,
		false, false);
}

static bool slot_bootable(const struct aux_slot_attributes *slot)
{
	return slot->priority > 0U && !slot->unbootable &&
		(slot->successful || slot->retry > 0U);
}

int aux_slot_validate_pair(const uint64_t attributes[AUX_SLOT_COUNT],
	unsigned active_slot)
{
	struct aux_slot_attributes decoded[AUX_SLOT_COUNT];
	if (!attributes || active_slot >= AUX_SLOT_COUNT)
		return -EINVAL;
	for (unsigned i = 0; i < AUX_SLOT_COUNT; i++) {
		if (aux_slot_decode_attributes(attributes[i], &decoded[i]))
			return -EINVAL;
		if (decoded[i].active != (i == active_slot))
			return -EPERM;
	}
	if (!slot_bootable(&decoded[active_slot]))
		return -EPERM;
	return 0;
}

int aux_slot_validate_activation_pair(
	const uint64_t attributes[AUX_SLOT_COUNT], unsigned active_slot)
{
	struct aux_slot_attributes decoded[AUX_SLOT_COUNT];
	if (aux_slot_validate_pair(attributes, active_slot))
		return -EPERM;
	for (unsigned i = 0; i < AUX_SLOT_COUNT; i++) {
		if (aux_slot_decode_attributes(attributes[i], &decoded[i]) ||
			!slot_bootable(&decoded[i]))
			return -EPERM;
	}
	return 0;
}

int aux_slot_plan_reboot_other(const uint64_t current[AUX_SLOT_COUNT],
	unsigned source_slot, uint8_t old_boot_lun,
	struct aux_slot_transaction *transaction)
{
	unsigned target_slot;
	if (!current || !transaction || source_slot >= AUX_SLOT_COUNT ||
		old_boot_lun < 1U || old_boot_lun > 2U)
		return -EINVAL;
	if (old_boot_lun != source_slot + 1U)
		return -ESTALE;
	target_slot = source_slot ^ 1U;
	if (aux_slot_validate_pair(current, source_slot))
		return -EPERM;
	{
		struct aux_slot_attributes target;
		if (aux_slot_decode_attributes(current[target_slot], &target) ||
			!slot_bootable(&target))
			return -EPERM;
	}
	*transaction = (struct aux_slot_transaction){
		.old_attributes = {current[0], current[1]},
		.source_slot = source_slot,
		.target_slot = target_slot,
		.old_boot_lun = old_boot_lun,
		.target_boot_lun = (uint8_t)(target_slot + 1U),
	};
	transaction->new_attributes[source_slot] =
		aux_slot_one_shot_attributes(current[source_slot], false, false);
	{
		struct aux_slot_attributes target;

		if (aux_slot_decode_attributes(current[target_slot], &target))
			return -EPERM;
		transaction->new_attributes[target_slot] = aux_slot_set_attributes(
			current[target_slot], 3U, true,
			target.successful ? 7U : target.retry, target.successful, false);
	}
	if (aux_slot_validate_pair(transaction->new_attributes, target_slot))
		return -EPERM;
	return 0;
}

int aux_slot_plan_new_install(const uint64_t current[AUX_SLOT_COUNT],
	unsigned source_slot, unsigned target_slot, bool make_default,
	uint64_t staged[AUX_SLOT_COUNT], uint64_t verified[AUX_SLOT_COUNT])
{
	if (!current || !staged || !verified || source_slot >= AUX_SLOT_COUNT ||
		target_slot >= AUX_SLOT_COUNT || source_slot == target_slot ||
		aux_slot_validate_pair(current, source_slot))
		return -EINVAL;
	memcpy(staged, current, sizeof(uint64_t) * AUX_SLOT_COUNT);
	staged[target_slot] = aux_slot_new_write_attributes(
		current[target_slot], false);
	if (aux_slot_validate_pair(staged, source_slot))
		return -EPERM;
	verified[source_slot] = aux_slot_set_attributes(current[source_slot],
		make_default ? 2U : 2U, !make_default, 0, true, false);
	verified[target_slot] = aux_slot_verified_write_attributes(
		current[target_slot], make_default, make_default);
	return aux_slot_validate_activation_pair(verified,
		make_default ? target_slot : source_slot);
}

int aux_slot_plan_verified_activation(
	const uint64_t current[AUX_SLOT_COUNT], unsigned source_slot,
	unsigned target_slot, uint8_t old_boot_lun,
	struct aux_slot_transaction *transaction)
{
	struct aux_slot_attributes target;
	if (!current || !transaction || source_slot >= AUX_SLOT_COUNT ||
		target_slot >= AUX_SLOT_COUNT || source_slot == target_slot ||
		old_boot_lun != source_slot + 1U ||
		aux_slot_validate_pair(current, source_slot) ||
		aux_slot_decode_attributes(current[target_slot], &target) ||
		target.active || target.priority || target.retry ||
		target.successful || !target.unbootable)
		return -EPERM;
	*transaction = (struct aux_slot_transaction){
		.old_attributes = {current[0], current[1]},
		.source_slot = source_slot,
		.target_slot = target_slot,
		.old_boot_lun = old_boot_lun,
		.target_boot_lun = (uint8_t)(target_slot + 1U),
	};
	transaction->new_attributes[source_slot] = aux_slot_set_attributes(
		current[source_slot], 2U, false, 0, true, false);
	transaction->new_attributes[target_slot] =
		aux_slot_verified_write_attributes(current[target_slot], true, true);
	return aux_slot_validate_activation_pair(transaction->new_attributes,
		target_slot);
}

int aux_slot_plan_boot_failure(
	const uint64_t current[AUX_SLOT_COUNT], unsigned active_slot,
	uint64_t next[AUX_SLOT_COUNT], unsigned *fallback_slot)
{
	struct aux_slot_attributes active, fallback;
	unsigned other;

	if (!current || !next || !fallback_slot || active_slot >= AUX_SLOT_COUNT ||
		aux_slot_validate_pair(current, active_slot) ||
		aux_slot_decode_attributes(current[active_slot], &active))
		return -EINVAL;
	if (active.successful)
		return -EALREADY;
	memcpy(next, current, sizeof(uint64_t) * AUX_SLOT_COUNT);
	other = active_slot ^ 1U;
	if (active.retry > 1U) {
		next[active_slot] = aux_slot_set_attributes(current[active_slot],
			active.priority, true, active.retry - 1U, false, false);
		*fallback_slot = active_slot;
		return aux_slot_validate_pair(next, active_slot);
	}
	if (aux_slot_decode_attributes(current[other], &fallback) ||
		!slot_bootable(&fallback))
		return -EPERM;
	next[active_slot] = aux_slot_set_attributes(current[active_slot], 0,
		false, 0, false, true);
	next[other] = aux_slot_set_attributes(current[other], 3, true, 0,
		true, false);
	*fallback_slot = other;
	return aux_slot_validate_pair(next, other);
}

enum aux_slot_firmware_class aux_slot_firmware_classify(const char *name)
{
	char base[AUX_SLOT_NAME_MAX];
	const char *suffix;
	size_t length;
	if (!name || !*name)
		return AUX_SLOT_FIRMWARE_DENY;
	length = strlen(name);
	if (length >= sizeof(base))
		return AUX_SLOT_FIRMWARE_DENY;
	strcpy(base, name);
	suffix = strrchr(base, '_');
	if (suffix && (suffix[1] == 'a' || suffix[1] == 'b') && !suffix[2])
		base[suffix - base] = 0;
	if (base_matches(base, denied_bases,
		sizeof(denied_bases) / sizeof(denied_bases[0])))
		return AUX_SLOT_FIRMWARE_DENY;
	if (base_matches(base, excluded_bases,
		sizeof(excluded_bases) / sizeof(excluded_bases[0])))
		return AUX_SLOT_FIRMWARE_EXCLUDED;
	if (base_matches(base, firmware_bases,
		sizeof(firmware_bases) / sizeof(firmware_bases[0])))
		return AUX_SLOT_FIRMWARE_ALLOW;
	return AUX_SLOT_FIRMWARE_EXCLUDED;
}

int aux_slot_firmware_name(const char *base, unsigned slot,
	char output[AUX_SLOT_NAME_MAX])
{
	size_t length;
	if (!base || !output || slot >= AUX_SLOT_COUNT || strchr(base, '/'))
		return -EINVAL;
	length = strlen(base);
	if (!length || length + 3U > AUX_SLOT_NAME_MAX)
		return -ENAMETOOLONG;
	if (length >= 2U && base[length - 2U] == '_' &&
		(base[length - 1U] == 'a' || base[length - 1U] == 'b'))
		return -EINVAL;
	if (aux_slot_firmware_classify(base) != AUX_SLOT_FIRMWARE_ALLOW)
		return -EPERM;
	if (snprintf(output, AUX_SLOT_NAME_MAX, "%s_%c", base, 'a' + slot) < 0)
		return -EINVAL;
	return 0;
}

size_t aux_slot_firmware_count(void)
{
	return sizeof(firmware_bases) / sizeof(firmware_bases[0]);
}

const char *aux_slot_firmware_base(size_t index)
{
	return index < aux_slot_firmware_count() ? firmware_bases[index] : NULL;
}

uint32_t aux_slot_crc32c(const void *data, size_t length)
{
	const uint8_t *bytes = data;
	uint32_t crc = UINT32_MAX;
	if (!data && length)
		return 0;
	for (size_t i = 0; i < length; i++) {
		crc ^= bytes[i];
		for (unsigned bit = 0; bit < 8U; bit++)
			crc = (crc >> 1) ^ (0x82f63b78U & -(crc & 1U));
	}
	return ~crc;
}

void aux_slot_journal_seal(struct aux_slot_journal_record *record)
{
	uint64_t old_attributes[AUX_SLOT_COUNT], new_attributes[AUX_SLOT_COUNT];
	uint8_t old_lun, target_lun;
	uint16_t tag;
	if (!record)
		return;
	memcpy(record->magic, AUX_SLOT_JOURNAL_MAGIC, 8U);
	record->version = AUX_SLOT_JOURNAL_VERSION;
	record->size = AUX_SLOT_JOURNAL_SIZE;
	old_lun = (uint8_t)(record->flags & AUX_SLOT_JOURNAL_OLD_LUN_MASK);
	target_lun = (uint8_t)((record->flags & AUX_SLOT_JOURNAL_TARGET_LUN_MASK) >>
		AUX_SLOT_JOURNAL_TARGET_LUN_SHIFT);
	memcpy(old_attributes, record->old_attributes, sizeof(old_attributes));
	memcpy(new_attributes, record->new_attributes, sizeof(new_attributes));
	tag = journal_tag(old_attributes, new_attributes,
		record->source_slot, record->target_slot, old_lun, target_lun);
	record->flags = (record->flags & ~AUX_SLOT_JOURNAL_TAG_MASK) |
		((uint32_t)tag << AUX_SLOT_JOURNAL_TAG_SHIFT);
	record->crc32c = 0;
	record->crc32c = aux_slot_crc32c(record,
		offsetof(struct aux_slot_journal_record, crc32c));
}

bool aux_slot_journal_valid(const struct aux_slot_journal_record *record)
{
	uint64_t old_attributes[AUX_SLOT_COUNT], new_attributes[AUX_SLOT_COUNT];
	uint32_t crc;
	if (!record || memcmp(record->magic, AUX_SLOT_JOURNAL_MAGIC, 8U) ||
		record->version != AUX_SLOT_JOURNAL_VERSION ||
		record->size != AUX_SLOT_JOURNAL_SIZE ||
		record->source_slot >= AUX_SLOT_COUNT ||
		record->target_slot >= AUX_SLOT_COUNT ||
		record->source_slot == record->target_slot ||
		record->stage > AUX_SLOT_STAGE_RECOVERY ||
		(record->flags & AUX_SLOT_JOURNAL_OLD_LUN_MASK) < 1U ||
		(record->flags & AUX_SLOT_JOURNAL_OLD_LUN_MASK) > 2U ||
		((record->flags & AUX_SLOT_JOURNAL_TARGET_LUN_MASK) >>
		 AUX_SLOT_JOURNAL_TARGET_LUN_SHIFT) < 1U ||
		((record->flags & AUX_SLOT_JOURNAL_TARGET_LUN_MASK) >>
			 AUX_SLOT_JOURNAL_TARGET_LUN_SHIFT) > 2U ||
		(record->flags & AUX_SLOT_JOURNAL_TAG_MASK) == 0U ||
		((record->flags & AUX_SLOT_JOURNAL_OLD_LUN_MASK) !=
			record->source_slot + 1U) ||
		(((record->flags & AUX_SLOT_JOURNAL_TARGET_LUN_MASK) >>
			AUX_SLOT_JOURNAL_TARGET_LUN_SHIFT) != record->target_slot + 1U))
		return false;
	memcpy(old_attributes, record->old_attributes, sizeof(old_attributes));
	memcpy(new_attributes, record->new_attributes, sizeof(new_attributes));
	if ((uint16_t)(record->flags >> AUX_SLOT_JOURNAL_TAG_SHIFT) != journal_tag(
			old_attributes, new_attributes, record->source_slot,
			record->target_slot,
			(uint8_t)(record->flags & AUX_SLOT_JOURNAL_OLD_LUN_MASK),
			(uint8_t)((record->flags & AUX_SLOT_JOURNAL_TARGET_LUN_MASK) >>
				AUX_SLOT_JOURNAL_TARGET_LUN_SHIFT)))
		return false;
	crc = aux_slot_crc32c(record,
		offsetof(struct aux_slot_journal_record, crc32c));
	return crc == record->crc32c;
}

void aux_slot_activation_seal(struct aux_slot_activation_record *record)
{
	if (!record)
		return;
	memcpy(record->magic, AUX_SLOT_ACTIVATION_MAGIC, 8U);
	record->version = AUX_SLOT_ACTIVATION_VERSION;
	record->size = AUX_SLOT_ACTIVATION_SIZE;
	record->crc32c = 0;
	record->crc32c = aux_slot_crc32c(record,
					 offsetof(struct aux_slot_activation_record, crc32c));
}

bool aux_slot_activation_valid(const struct aux_slot_activation_record *record)
{
	uint8_t value = 0;
	uint32_t crc;

	if (!record || memcmp(record->magic, AUX_SLOT_ACTIVATION_MAGIC, 8U) ||
	    record->version != AUX_SLOT_ACTIVATION_VERSION ||
		record->size != AUX_SLOT_ACTIVATION_SIZE || record->target_slot >= 2U ||
		(record->state != AUX_SLOT_ACTIVATION_PENDING &&
		 record->state != AUX_SLOT_ACTIVATION_COMPLETE) ||
		record->reserved[0] || record->reserved[1])
		return false;
	for (size_t index = 0; index < sizeof(record->padding); index++)
		value |= record->padding[index];
	if (value)
		return false;
	crc = aux_slot_crc32c(record,
			      offsetof(struct aux_slot_activation_record, crc32c));
	return crc == record->crc32c;
}

int aux_slot_journal_choose(
	const struct aux_slot_journal_record copies[AUX_SLOT_JOURNAL_COPIES],
	struct aux_slot_journal_record *chosen)
{
	bool valid[2];
	if (!copies || !chosen)
		return -EINVAL;
	valid[0] = aux_slot_journal_valid(&copies[0]);
	valid[1] = aux_slot_journal_valid(&copies[1]);
	if (!valid[0] && !valid[1])
		return -ENOENT;
	if (valid[0] && (!valid[1] || copies[0].generation >= copies[1].generation))
		*chosen = copies[0];
	else
		*chosen = copies[1];
	return 0;
}

static int write_journal(struct aux_slot_transaction *transaction,
	const struct aux_slot_transaction_ops *ops, enum aux_slot_stage stage)
{
	struct aux_slot_journal_record record = {
		.generation = ++transaction->generation,
		.source_slot = (uint8_t)transaction->source_slot,
		.target_slot = (uint8_t)transaction->target_slot,
		.stage = (uint8_t)stage,
		.firmware_index = (uint8_t)transaction->firmware_index,
		.flags = (uint32_t)transaction->old_boot_lun |
			((uint32_t)transaction->target_boot_lun <<
			 AUX_SLOT_JOURNAL_TARGET_LUN_SHIFT),
	};
	memcpy(record.old_attributes, transaction->old_attributes,
		sizeof(record.old_attributes));
	memcpy(record.new_attributes, transaction->new_attributes,
		sizeof(record.new_attributes));
	if (!ops->journal_write)
		return -ENOTSUP;
	aux_slot_journal_seal(&record);
	if (ops->journal_write(ops->opaque, &record))
		return -EIO;
	if (ops->journal_read) {
		struct aux_slot_journal_record readback;
		if (ops->journal_read(ops->opaque, &readback) ||
			!aux_slot_journal_valid(&readback) ||
			readback.generation != record.generation ||
			readback.stage != record.stage ||
			memcmp(&readback, &record, sizeof(record)))
			return -EILSEQ;
	}
	return 0;
}

static int read_lun(const struct aux_slot_transaction_ops *ops,
	uint8_t *value)
{
	if (!ops->boot_lun_read || !value)
		return -ENOTSUP;
	return ops->boot_lun_read(ops->opaque, value);
}

static int recover(struct aux_slot_transaction *transaction,
	const struct aux_slot_transaction_ops *ops, bool gpt_may_have_changed,
	bool lun_may_have_changed)
{
	uint64_t attributes[AUX_SLOT_COUNT];
	uint8_t lun;
	int error, restore_error = 0;
	if (write_journal(transaction, ops, AUX_SLOT_STAGE_RECOVERY))
		restore_error = -EUCLEAN;
	if (gpt_may_have_changed && ops->gpt_write) {
		error = ops->gpt_write(ops->opaque, transaction->old_attributes);
		if (error || !ops->gpt_readback)
			restore_error = -EUCLEAN;
		else {
			error = ops->gpt_readback(ops->opaque, attributes);
			if (error || memcmp(attributes, transaction->old_attributes,
				sizeof(attributes)))
				restore_error = -EUCLEAN;
		}
	} else if (gpt_may_have_changed)
		restore_error = -EUCLEAN;
	if (lun_may_have_changed && ops->boot_lun_write && ops->boot_lun_read) {
		error = ops->boot_lun_write(ops->opaque,
			transaction->old_boot_lun);
		if (error || read_lun(ops, &lun) || lun != transaction->old_boot_lun)
			restore_error = -EUCLEAN;
	} else if (lun_may_have_changed)
		restore_error = -EUCLEAN;
	return restore_error ? restore_error : -EIO;
}

static int commit_boot_lun(struct aux_slot_transaction *transaction,
	const struct aux_slot_transaction_ops *ops)
{
	uint8_t lun;
	int error;
	if (write_journal(transaction, ops, AUX_SLOT_STAGE_BOOT_LUN_WRITE)) {
		error = -EIO;
		if (recover(transaction, ops, true, false) == -EUCLEAN)
			return -EUCLEAN;
		return error;
	}
	error = ops->boot_lun_write(ops->opaque, transaction->target_boot_lun);
	if (error)
		goto failure;
	if (write_journal(transaction, ops, AUX_SLOT_STAGE_BOOT_LUN_VERIFY)) {
		error = -EIO;
		goto failure;
	}
	error = read_lun(ops, &lun);
	if (error || lun != transaction->target_boot_lun) {
		error = error ? error : -EILSEQ;
		goto failure;
	}
	if (write_journal(transaction, ops, AUX_SLOT_STAGE_COMPLETE)) {
		error = -EIO;
		goto failure;
	}
	return 0;
failure:
	if (recover(transaction, ops, true, true) == -EUCLEAN)
		return -EUCLEAN;
	return error;
}

int aux_slot_transaction_run(struct aux_slot_transaction *transaction,
	const struct aux_slot_transaction_ops *ops, bool dry_run)
{
	uint64_t attributes[AUX_SLOT_COUNT];
	uint8_t lun;
	unsigned completed;
	int error;
	if (!transaction || !ops || !ops->gpt_read || !ops->gpt_readback ||
		!ops->sync_firmware)
		return -EINVAL;
	if (!dry_run && (!ops->journal_write || !ops->journal_read || !ops->gpt_write ||
		!ops->boot_lun_read || !ops->boot_lun_write))
		return -ENOTSUP;
	if (!dry_run && !transaction->generation && ops->journal_read) {
		struct aux_slot_journal_record previous;
		error = ops->journal_read(ops->opaque, &previous);
		if (!error)
			transaction->generation = previous.generation;
		else if (error != -ENOENT)
			return error;
	}
	error = ops->gpt_read(ops->opaque, attributes);
	if (error)
		return error;
	if (memcmp(attributes, transaction->old_attributes, sizeof(attributes)))
		return -ESTALE;
	error = read_lun(ops, &lun);
	if (error || lun != transaction->old_boot_lun)
		return error ? error : -ESTALE;
	if (dry_run) {
		printf("auxslot: would write GPT boot_a attributes %#llx -> %#llx\n",
			(unsigned long long)transaction->old_attributes[0],
			(unsigned long long)transaction->new_attributes[0]);
		printf("auxslot: would write GPT boot_b attributes %#llx -> %#llx\n",
			(unsigned long long)transaction->old_attributes[1],
			(unsigned long long)transaction->new_attributes[1]);
		printf("auxslot: would write UFS bBootLunEn %u -> %u\n",
			transaction->old_boot_lun, transaction->target_boot_lun);
		if (ops->firmware_count) {
			unsigned count = ops->firmware_count(ops->opaque);
			for (unsigned index = 0; index < count; index++) {
				error = ops->sync_firmware(ops->opaque,
					transaction->source_slot, transaction->target_slot,
					index, true, &completed);
				if (error)
					return error;
				if (completed != index + 1U)
					return -EPROTO;
			}
			return 0;
		}
		return ops->sync_firmware(ops->opaque, transaction->source_slot,
			transaction->target_slot, 0, true, &completed);
	}
	if (write_journal(transaction, ops, AUX_SLOT_STAGE_JOURNAL))
		return -EIO;
	if (ops->firmware_count) {
		unsigned count = ops->firmware_count(ops->opaque);
		while (transaction->firmware_index < count) {
			error = ops->sync_firmware(ops->opaque, transaction->source_slot,
				transaction->target_slot, transaction->firmware_index, false,
				&completed);
			if (error)
				return error;
			if (completed <= transaction->firmware_index || completed > count)
				return -EPROTO;
			transaction->firmware_index = completed;
			if (write_journal(transaction, ops,
				AUX_SLOT_STAGE_FIRMWARE_COPY))
				return -EIO;
		}
	} else {
		error = ops->sync_firmware(ops->opaque, transaction->source_slot,
			transaction->target_slot, transaction->firmware_index, false,
			&completed);
		transaction->firmware_index = completed;
		if (error)
			return error;
		if (write_journal(transaction, ops, AUX_SLOT_STAGE_FIRMWARE_COPY))
			return -EIO;
	}
	if (write_journal(transaction, ops, AUX_SLOT_STAGE_FIRMWARE_VERIFY))
		return -EIO;
	error = ops->gpt_read(ops->opaque, attributes);
	if (error)
		return error;
	if (memcmp(attributes, transaction->old_attributes, sizeof(attributes)))
		return -ESTALE;
	error = read_lun(ops, &lun);
	if (error)
		return error;
	if (lun != transaction->old_boot_lun)
		return -ESTALE;
	if (write_journal(transaction, ops, AUX_SLOT_STAGE_GPT_COMMIT))
		return -EIO;
	if (ops->gpt_write(ops->opaque, transaction->new_attributes)) {
		error = -EIO;
		goto gpt_failure;
	}
	if (write_journal(transaction, ops, AUX_SLOT_STAGE_GPT_VERIFY)) {
		error = -EIO;
		goto gpt_failure;
	}
	error = ops->gpt_readback(ops->opaque, attributes);
	if (error || memcmp(attributes, transaction->new_attributes,
		sizeof(attributes))) {
		error = error ? error : -EILSEQ;
		goto gpt_failure;
	}
	return commit_boot_lun(transaction, ops);
gpt_failure:
	if (recover(transaction, ops, true, false) == -EUCLEAN)
		return -EUCLEAN;
	return error;
}

int aux_slot_transaction_resume(struct aux_slot_transaction *transaction,
	const struct aux_slot_journal_record *record,
	const struct aux_slot_transaction_ops *ops)
{
	uint64_t attributes[AUX_SLOT_COUNT];
	uint8_t lun;
	bool old_attributes, new_attributes;
	if (!transaction || !record || !ops || !aux_slot_journal_valid(record))
		return -EINVAL;
	if (record->stage >= AUX_SLOT_STAGE_RECOVERY)
		return -EUCLEAN;
	if (ops->firmware_count &&
		record->firmware_index > ops->firmware_count(ops->opaque))
		return -EUCLEAN;
	transaction->source_slot = record->source_slot;
	transaction->target_slot = record->target_slot;
	transaction->old_boot_lun =
		(uint8_t)(record->flags & AUX_SLOT_JOURNAL_OLD_LUN_MASK);
	transaction->target_boot_lun =
		(uint8_t)((record->flags & AUX_SLOT_JOURNAL_TARGET_LUN_MASK) >>
			 AUX_SLOT_JOURNAL_TARGET_LUN_SHIFT);
	memcpy(transaction->old_attributes, record->old_attributes,
		sizeof(transaction->old_attributes));
	memcpy(transaction->new_attributes, record->new_attributes,
		sizeof(transaction->new_attributes));
	transaction->firmware_index = record->firmware_index;
	transaction->generation = record->generation;
	if (aux_slot_validate_pair(transaction->old_attributes,
		transaction->source_slot) ||
		aux_slot_validate_pair(transaction->new_attributes,
		transaction->target_slot))
		return -EUCLEAN;
	if (!ops->gpt_read || !ops->gpt_readback || !ops->boot_lun_read ||
		!ops->boot_lun_write)
		return -ENOTSUP;
	if (ops->gpt_read(ops->opaque, attributes))
		return -EIO;
	if (ops->boot_lun_read(ops->opaque, &lun))
		return -EIO;
	old_attributes = !memcmp(attributes, transaction->old_attributes,
		sizeof(attributes));
	new_attributes = !memcmp(attributes, transaction->new_attributes,
		sizeof(attributes));
	if (new_attributes && lun == transaction->target_boot_lun)
		return write_journal(transaction, ops, AUX_SLOT_STAGE_COMPLETE);
	if (new_attributes && lun == transaction->old_boot_lun)
		return commit_boot_lun(transaction, ops);
	if (old_attributes && lun == transaction->target_boot_lun) {
		if (ops->boot_lun_write(ops->opaque, transaction->old_boot_lun) ||
			read_lun(ops, &lun) || lun != transaction->old_boot_lun)
			return -EUCLEAN;
		return aux_slot_transaction_run(transaction, ops, false);
	}
	if (!old_attributes || lun != transaction->old_boot_lun)
		return -EUCLEAN;
	return aux_slot_transaction_run(transaction, ops, false);
}
