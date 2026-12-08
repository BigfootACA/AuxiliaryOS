/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <auxinstall/slot-backend.h>
#include <errno.h>
#include <fcntl.h>
#include <ipcbus.h>
#include <install-stream.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <gpt.h>

#define BLKSSZGET 0x1268U
#define COPY_BUFFER_SIZE (64U * 1024U)

static int backend_error(int error)
{
	return error ? -error : -EIO;
}

static int backend_reload(struct aux_slot_backend *backend)
{
	struct gpt *table;
	if (gpt_load_recover(backend->fd, backend->sector_size, &table) < 0) {
		int saved = errno;

		if (saved == EILSEQ && backend->journal_fd >= 0) {
			struct aux_slot_journal_record journal;

			if (!aux_slot_backend_read_journal(backend, &journal) &&
				journal.stage == AUX_SLOT_STAGE_GPT_COMMIT &&
				!gpt_load_recover_prefer(backend->fd,
					backend->sector_size, GPT_COPY_BACKUP, &table))
				saved = 0;
		}
		if (saved)
			return backend_error(saved);
	}
	gpt_free(backend->table);
	backend->table = table;
	return 0;
}

static int backend_journal_io(int fd, void *data, size_t size,
	off_t offset, bool write)
{
	uint8_t *bytes = data;
	while (size) {
		ssize_t count = write ? pwrite(fd, bytes, size, offset) :
			pread(fd, bytes, size, offset);
		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			return backend_error(count < 0 ? errno : EIO);
		bytes += count;
		size -= (size_t)count;
		offset += count;
	}
	return 0;
}

static bool bytes_zero(const uint8_t *bytes, size_t size)
{
	uint8_t value = 0;

	for (size_t index = 0; index < size; index++)
		value |= bytes[index];
	return !value;
}

void aux_slot_firmware_record_seal(struct aux_slot_firmware_record *record)
{
	if (!record)
		return;
	memset(record->magic, 0, sizeof(record->magic));
	memcpy(record->magic, AUX_SLOT_FIRMWARE_RECORD_MAGIC,
		strlen(AUX_SLOT_FIRMWARE_RECORD_MAGIC));
	record->version = AUX_SLOT_FIRMWARE_RECORD_VERSION;
	record->size = AUX_SLOT_FIRMWARE_RECORD_SIZE;
	record->crc32c = 0;
	record->crc32c = aux_slot_crc32c(record,
		offsetof(struct aux_slot_firmware_record, crc32c));
}

bool aux_slot_firmware_record_valid(
	const struct aux_slot_firmware_record *record)
{
	struct aux_slot_firmware_record copy;

	if (!record || memcmp(record->magic, AUX_SLOT_FIRMWARE_RECORD_MAGIC,
		strlen(AUX_SLOT_FIRMWARE_RECORD_MAGIC)) ||
		record->version != AUX_SLOT_FIRMWARE_RECORD_VERSION ||
		record->size != AUX_SLOT_FIRMWARE_RECORD_SIZE ||
		record->index >= AUX_SLOT_FIRMWARE_MAX ||
		record->source_slot >= AUX_SLOT_COUNT ||
		record->target_slot >= AUX_SLOT_COUNT ||
		record->source_slot == record->target_slot ||
		record->state > 1U || bytes_zero(record->source_type,
		sizeof(record->source_type)) || bytes_zero(record->source_guid,
		sizeof(record->source_guid)) || bytes_zero(record->target_type,
		sizeof(record->target_type)) || bytes_zero(record->target_guid,
		sizeof(record->target_guid)) ||
		record->source_first_lba > record->source_last_lba ||
		record->target_first_lba > record->target_last_lba ||
	bytes_zero(record->source_sha256, sizeof(record->source_sha256)) ||
	bytes_zero(record->target_before_sha256,
		sizeof(record->target_before_sha256)) ||
	(record->state && bytes_zero(record->target_after_sha256,
		sizeof(record->target_after_sha256))))
		return false;
	if (!bytes_zero(record->reserved, sizeof(record->reserved)))
		return false;
	copy = *record;
	copy.crc32c = 0;
	return aux_slot_crc32c(&copy,
		offsetof(struct aux_slot_firmware_record, crc32c)) ==
		record->crc32c;
}

static bool backend_firmware_record_empty(
	const struct aux_slot_firmware_record *record)
{
	return !record || bytes_zero((const uint8_t *)record,
		AUX_SLOT_FIRMWARE_RECORD_SIZE);
}

static int backend_clear_firmware_records(struct aux_slot_backend *backend)
{
	uint8_t zero[AUX_SLOT_FIRMWARE_RECORD_SIZE] = {0};

	if (!backend || backend->journal_fd < 0)
		return -ENOTSUP;
	for (unsigned index = 0; index < AUX_SLOT_FIRMWARE_MAX; index++) {
		int error = backend_journal_io(backend->journal_fd, zero, sizeof(zero),
			(off_t)AUX_SLOT_FIRMWARE_RECORD_OFFSET +
				(off_t)index * AUX_SLOT_FIRMWARE_RECORD_SIZE, true);

		if (error)
			return error;
	}
	if (fsync(backend->journal_fd) < 0)
		return backend_error(errno);
	memset(backend->firmware, 0, sizeof(backend->firmware));
	memset(backend->firmware_valid, 0, sizeof(backend->firmware_valid));
	return 0;
}

static int backend_load_firmware_records(struct aux_slot_backend *backend)
{
	if (!backend || backend->journal_fd < 0)
		return 0;
	for (unsigned index = 0; index < AUX_SLOT_FIRMWARE_MAX; index++) {
		struct aux_slot_firmware_record record;
		off_t offset = (off_t)AUX_SLOT_FIRMWARE_RECORD_OFFSET +
			(off_t)index * AUX_SLOT_FIRMWARE_RECORD_SIZE;
		ssize_t count;

		do
			count = pread(backend->journal_fd, &record, sizeof(record), offset);
		while (count < 0 && errno == EINTR);
		if (count == 0)
			continue;
		if (count != (ssize_t)sizeof(record))
			continue;
		if (backend_firmware_record_empty(&record))
			continue;
		if (record.index != index || !aux_slot_firmware_record_valid(&record))
			continue;
		backend->firmware[index] = record;
		backend->firmware_valid[index] = true;
	}
	return 0;
}

static int backend_write_firmware_record(struct aux_slot_backend *backend,
	const struct aux_slot_firmware_record *record)
{
	struct aux_slot_firmware_record verify;
	off_t offset;
	int error;

	if (!backend || backend->journal_fd < 0 || !record ||
		!aux_slot_firmware_record_valid(record))
		return -EINVAL;
	offset = (off_t)AUX_SLOT_FIRMWARE_RECORD_OFFSET +
		(off_t)record->index * AUX_SLOT_FIRMWARE_RECORD_SIZE;
	error = backend_journal_io(backend->journal_fd, (void *)record,
		sizeof(*record), offset, true);
	if (error || fsync(backend->journal_fd) < 0)
		return error ? error : backend_error(errno);
	error = backend_journal_io(backend->journal_fd, &verify, sizeof(verify),
		offset, false);
	if (error || memcmp(&verify, record, sizeof(verify)))
		return error ? error : -EILSEQ;
	backend->firmware[record->index] = *record;
	backend->firmware_valid[record->index] = true;
	return 0;
}

static int backend_journal_write(void *opaque,
	const struct aux_slot_journal_record *record)
{
	struct aux_slot_backend *backend = opaque;
	struct aux_slot_journal_record verify;
	off_t offset;
	int error;
	if (!backend || backend->journal_fd < 0 || !record)
		return -ENOTSUP;
	if (record->stage == AUX_SLOT_STAGE_JOURNAL && !record->firmware_index) {
		error = backend_clear_firmware_records(backend);
		if (error)
			return error;
	}
	offset = (off_t)(record->generation % AUX_SLOT_JOURNAL_COPIES) *
		AUX_SLOT_JOURNAL_SIZE;
	error = backend_journal_io(backend->journal_fd, (void *)record,
		AUX_SLOT_JOURNAL_SIZE, offset, true);
	if (error || fsync(backend->journal_fd) < 0)
		return error ? error : backend_error(errno);
	error = backend_journal_io(backend->journal_fd, &verify,
		AUX_SLOT_JOURNAL_SIZE, offset, false);
	if (error || memcmp(&verify, record, sizeof(verify)))
		return error ? error : -EILSEQ;
	return 0;
}

static int backend_journal_read(void *opaque,
	struct aux_slot_journal_record *record)
{
	return aux_slot_backend_read_journal(opaque, record);
}

int aux_slot_backend_read_journal(struct aux_slot_backend *backend,
	struct aux_slot_journal_record *record)
{
	struct aux_slot_journal_record copies[AUX_SLOT_JOURNAL_COPIES];
	if (!backend || backend->journal_fd < 0 || !record)
		return -ENOTSUP;
	for (unsigned index = 0; index < AUX_SLOT_JOURNAL_COPIES; index++) {
		int error = backend_journal_io(backend->journal_fd, &copies[index],
			AUX_SLOT_JOURNAL_SIZE,
			(off_t)index * AUX_SLOT_JOURNAL_SIZE, false);
		if (error)
			memset(&copies[index], 0, sizeof(copies[index]));
	}
	return aux_slot_journal_choose(copies, record);
}

int aux_slot_backend_activation_read(struct aux_slot_backend *backend,
				     struct aux_slot_activation_record *record)
{
	ssize_t count;

	if (!backend || backend->journal_fd < 0 || !record)
		return -ENOTSUP;
	do
		count = pread(backend->journal_fd, record, sizeof(*record),
			      AUX_SLOT_ACTIVATION_RECORD_OFFSET);
	while (count < 0 && errno == EINTR);
	if (count == 0)
		return -ENOENT;
	if (count != (ssize_t)sizeof(*record) ||
	    !aux_slot_activation_valid(record))
		return -ENOENT;
	return 0;
}

int aux_slot_backend_activation_write(struct aux_slot_backend *backend,
				      const struct aux_slot_activation_record *record)
{
	struct aux_slot_activation_record verify;
	int error;

	if (!backend || backend->journal_fd < 0 || !record ||
	    !aux_slot_activation_valid(record))
		return -EINVAL;
	error = backend_journal_io(backend->journal_fd, (void *)record,
				   sizeof(*record), AUX_SLOT_ACTIVATION_RECORD_OFFSET, true);
	if (error || fsync(backend->journal_fd) < 0)
		return error ? error : backend_error(errno);
	error = backend_journal_io(backend->journal_fd, &verify, sizeof(verify),
				   AUX_SLOT_ACTIVATION_RECORD_OFFSET, false);
	if (error || memcmp(&verify, record, sizeof(verify)))
		return error ? error : -EILSEQ;
	return 0;
}

static int backend_entry(struct aux_slot_backend *backend, unsigned slot,
	struct gpt_entry *entry)
{
	if (slot >= AUX_SLOT_COUNT || gpt_get(backend->table,
		backend->entry_index[slot], entry) < 0)
		return backend_error(errno);
	return 0;
}

static int backend_gpt_read(void *opaque,
	uint64_t attributes[AUX_SLOT_COUNT])
{
	struct aux_slot_backend *backend = opaque;
	struct gpt_entry entry;
	int error;
	if (!backend || !attributes)
		return -EINVAL;
	error = backend_reload(backend);
	if (error)
		return error;
	for (unsigned slot = 0; slot < AUX_SLOT_COUNT; slot++) {
		error = backend_entry(backend, slot, &entry);
		if (error)
			return error;
		attributes[slot] = entry.attributes;
	}
	return 0;
}

static int backend_gpt_readback(void *opaque,
	uint64_t attributes[AUX_SLOT_COUNT])
{
	return backend_gpt_read(opaque, attributes);
}

static int backend_gpt_write(void *opaque,
	const uint64_t attributes[AUX_SLOT_COUNT])
{
	struct aux_slot_backend *backend = opaque;
	struct gpt_entry entry;
	int error;
	if (!backend || !attributes)
		return -EINVAL;
	error = backend_reload(backend);
	if (error)
		return error;
	for (unsigned slot = 0; slot < AUX_SLOT_COUNT; slot++) {
		error = backend_entry(backend, slot, &entry);
		if (error)
			return error;
		if ((entry.attributes ^ attributes[slot]) &
			~AUX_SLOT_MANAGED_MASK)
			return -EPERM;
		if (gpt_set_attributes(backend->table, backend->entry_index[slot],
			attributes[slot]) < 0)
			return backend_error(errno);
	}
	if (gpt_commit(backend->table) < 0)
		return backend_error(errno);
	return backend_reload(backend);
}

static int backend_call_lun(struct aux_slot_backend *backend,
	const char *method, bool write, uint8_t *read_value, uint8_t write_value)
{
	ipcbus_writer request;
	ipcbus_result result = {0};
	const void *bytes;
	size_t length;
	int error;
	if (!backend || backend->bus < 0 || !backend->block_path[0])
		return -ENOTSUP;
	ipcbus_writer_init(&request, NULL, 0);
	ipcbus_write_map_begin(&request);
	ipcbus_write_key(&request, "instance");
	ipcbus_write_int(&request, backend->block_instance);
	if (write) {
		ipcbus_write_key(&request, "value");
		ipcbus_write_int(&request, write_value);
	}
	ipcbus_write_map_end(&request);
	error = ipcbus_writer_finish(&request, &bytes, &length);
	if (error)
		error = -error;
	else if (ipcbus_call_method_writer(backend->bus, backend->block_path,
		method, &request, &result) < 0)
		error = -errno;
	ipcbus_writer_fini(&request);
	if (!error && result.status < 0)
		error = result.status;
	else if (!write) {
		int64_t value;
		if (!ipcbus_view_int(result.value, &value) || value < 1 || value > 2)
			error = -EPROTO;
		else if (read_value)
			*read_value = (uint8_t)value;
	}
	ipcbus_result_release(backend->bus, &result);
	return error;
}

static int backend_boot_lun_read(void *opaque, uint8_t *value)
{
	return backend_call_lun(opaque, "UfsBootLunRead", false, value, 0);
}

static int backend_boot_lun_write(void *opaque, uint8_t value)
{
	uint8_t before;
	int error;
	if (value < 1U || value > 2U)
		return -EINVAL;
	error = backend_boot_lun_read(opaque, &before);
	if (error)
		return error;
	error = backend_call_lun(opaque, "UfsBootLunWrite", true, NULL, value);
	if (error)
		return error;
	return 0;
}

static int backend_measure(struct aux_slot_backend *backend,
	const struct gpt_entry *entry, install_stream_measurement *measurement)
{
	uint64_t first = entry->first_lba * backend->sector_size;
	uint64_t length = (entry->last_lba - entry->first_lba + 1U) *
		backend->sector_size;
	return install_stream_measure_fd(INSTALL_STREAM_TARGET_RANGE, backend->fd,
		first, length, measurement);
}

static int backend_measure_image(struct aux_slot_backend *backend,
	const struct gpt_entry *entry, uint64_t bytes,
	install_stream_measurement *measurement)
{
	uint64_t first;

	if (!backend || !entry || !measurement || !bytes ||
		entry->first_lba > entry->last_lba ||
		(entry->last_lba - entry->first_lba + 1U) > UINT64_MAX /
			backend->sector_size ||
		bytes > (entry->last_lba - entry->first_lba + 1U) *
			(uint64_t)backend->sector_size)
		return -EINVAL;
	first = entry->first_lba * (uint64_t)backend->sector_size;
	return install_stream_measure_fd(INSTALL_STREAM_TARGET_RANGE, backend->fd,
		first, bytes, measurement);
}

static int backend_copy(struct aux_slot_backend *backend,
	const struct gpt_entry *source, const struct gpt_entry *target)
{
	uint8_t *buffer;
	uint64_t source_offset = source->first_lba * backend->sector_size;
	uint64_t target_offset = target->first_lba * backend->sector_size;
	uint64_t length = (source->last_lba - source->first_lba + 1U) *
		backend->sector_size;
	if (!(buffer = malloc(COPY_BUFFER_SIZE)))
		return -ENOMEM;
	for (uint64_t done = 0; done < length;) {
		size_t chunk = (size_t)((length - done) < COPY_BUFFER_SIZE ?
			length - done : COPY_BUFFER_SIZE);
		ssize_t got = pread(backend->fd, buffer, chunk,
			(off_t)(source_offset + done));
		if (got != (ssize_t)chunk) {
			int error = got < 0 ? errno : EIO;
			free(buffer);
			return backend_error(error);
		}
		for (size_t written = 0; written < chunk;) {
			ssize_t count = pwrite(backend->fd, buffer + written,
				chunk - written, (off_t)(target_offset + done + written));
			if (count < 0 && errno == EINTR)
				continue;
			if (count <= 0) {
				int error = count < 0 ? errno : EIO;
				free(buffer);
				return backend_error(error);
			}
			written += (size_t)count;
		}
		done += chunk;
	}
	free(buffer);
	return fsync(backend->fd) < 0 ? backend_error(errno) : 0;
}

static void backend_print_hash(const char *name,
	const install_stream_measurement *measurement)
{
	printf("auxslot: read %s bytes=%llu sha256=", name,
		(unsigned long long)measurement->length);
	for (unsigned i = 0; i < INSTALL_STREAM_SHA256_SIZE; i++)
		printf("%02x", measurement->sha256[i]);
	putchar('\n');
}

static int backend_find(struct aux_slot_backend *backend, const char *name,
	struct gpt_entry *entry)
{
	for (size_t index = 0; index < gpt_count(backend->table); index++) {
		if (gpt_get(backend->table, index, entry) < 0) {
			if (errno == ENOENT)
				continue;
			return backend_error(errno);
		}
		if (!strcmp(entry->name, name))
			return 0;

	}
	return -ENOENT;
}

int aux_slot_backend_verify_partitions(struct aux_slot_backend *backend,
				       const struct aux_slot_activate_partition *partitions,
	size_t partition_count, unsigned int target_slot)
{
	int error;

	if (!backend || !partitions || !partition_count || target_slot >= 2U)
		return -EINVAL;
	error = backend_reload(backend);
	if (error)
		return error;
	for (size_t index = 0; index < partition_count; index++) {
		char name[AUX_SLOT_NAME_MAX];
		struct gpt_entry entry;
		install_stream_measurement measurement;
		size_t length = partitions[index].name_length;

		if (!partitions[index].name || !length || length >= sizeof(name))
			return -EINVAL;
		if (length >= 2U && partitions[index].name[length - 2U] == '_' &&
		    (partitions[index].name[length - 1U] == 'a' ||
			 partitions[index].name[length - 1U] == 'b')) {
			if (partitions[index].name[length - 1U] != 'a' + target_slot)
				return -EINVAL;
			memcpy(name, partitions[index].name, length);
			name[length] = 0;
		} else {
			if (length + 2U >= sizeof(name))
				return -EINVAL;
			memcpy(name, partitions[index].name, length);
			name[length] = '_';
			name[length + 1U] = (char)('a' + target_slot);
			name[length + 2U] = 0;
		}
		error = backend_find(backend, name, &entry);
		if (error)
			return error;
		if (entry.first_lba > entry.last_lba)
			return -EILSEQ;
		if ((entry.last_lba - entry.first_lba + 1U) > UINT64_MAX /
			backend->sector_size)
			return -EOVERFLOW;
		if (partitions[index].partition_bytes !=
			(entry.last_lba - entry.first_lba + 1U) * backend->sector_size)
			return -EILSEQ;
		if (!partitions[index].image_bytes ||
			partitions[index].image_bytes > partitions[index].partition_bytes)
			return -EILSEQ;
		error = backend_measure_image(backend, &entry,
			partitions[index].image_bytes, &measurement);
		if (error)
			return error;
		if (measurement.length != partitions[index].image_bytes ||
			memcmp(measurement.sha256, partitions[index].image_sha256,
			   AUX_SLOT_SHA256_SIZE))
			return -EILSEQ;
		error = backend_measure(backend, &entry, &measurement);
		if (error || measurement.length != partitions[index].partition_bytes ||
			(error = memcmp(measurement.sha256,
				partitions[index].partition_sha256,
				AUX_SLOT_SHA256_SIZE)))
			return error ? error : -EILSEQ;
	}
	return 0;
}

static int backend_activation_read(void *opaque,
				   struct aux_slot_activation_record *record)
{
	return aux_slot_backend_activation_read(opaque, record);
}

static int backend_activation_write(void *opaque,
				    const struct aux_slot_activation_record *record)
{
	return aux_slot_backend_activation_write(opaque, record);
}

static unsigned backend_firmware_count(void *opaque)
{
	(void)opaque;
	return (unsigned)aux_slot_firmware_count();
}

static void backend_make_firmware_record(
	struct aux_slot_firmware_record *record, unsigned index,
	unsigned source_slot, unsigned target_slot, const struct gpt_entry *source,
	const struct gpt_entry *target, const install_stream_measurement *source_hash,
	const install_stream_measurement *target_hash)
{
	*record = (struct aux_slot_firmware_record){
		.index = (uint8_t)index,
		.source_slot = (uint8_t)source_slot,
		.target_slot = (uint8_t)target_slot,
		.source_first_lba = source->first_lba,
		.source_last_lba = source->last_lba,
		.target_first_lba = target->first_lba,
		.target_last_lba = target->last_lba,
	};
	memcpy(record->source_type, source->type, sizeof(record->source_type));
	memcpy(record->source_guid, source->guid, sizeof(record->source_guid));
	memcpy(record->target_type, target->type, sizeof(record->target_type));
	memcpy(record->target_guid, target->guid, sizeof(record->target_guid));
	memcpy(record->source_sha256, source_hash->sha256,
		sizeof(record->source_sha256));
	memcpy(record->target_before_sha256, target_hash->sha256,
		sizeof(record->target_before_sha256));
	aux_slot_firmware_record_seal(record);
}

static bool backend_firmware_record_matches(
	const struct aux_slot_firmware_record *record, unsigned index,
	unsigned source_slot, unsigned target_slot, const struct gpt_entry *source,
	const struct gpt_entry *target, const install_stream_measurement *source_hash,
	const install_stream_measurement*target_hash, bool check_before)
{
	struct aux_slot_firmware_record expected;

	backend_make_firmware_record(&expected, index, source_slot, target_slot,
		source, target, source_hash, target_hash);
	if (!record || !aux_slot_firmware_record_valid(record))
		return false;
	return record->index == expected.index &&
		record->source_slot == expected.source_slot &&
		record->target_slot == expected.target_slot &&
		!memcmp(record->source_type, expected.source_type,
			sizeof(record->source_type)) &&
		!memcmp(record->source_guid, expected.source_guid,
			sizeof(record->source_guid)) &&
		!memcmp(record->target_type, expected.target_type,
			sizeof(record->target_type)) &&
		!memcmp(record->target_guid, expected.target_guid,
			sizeof(record->target_guid)) &&
		record->source_first_lba == expected.source_first_lba &&
		record->source_last_lba == expected.source_last_lba &&
		record->target_first_lba == expected.target_first_lba &&
		record->target_last_lba == expected.target_last_lba &&
		!memcmp(record->source_sha256, expected.source_sha256,
			sizeof(record->source_sha256)) &&
		(!check_before || !memcmp(record->target_before_sha256,
			expected.target_before_sha256,
			sizeof(record->target_before_sha256)));
}

static int backend_sync_firmware(void *opaque, unsigned source_slot,
	unsigned target_slot, unsigned start_index, bool dry_run,
	unsigned *completed_index)
{
	struct aux_slot_backend *backend = opaque;
	const char *base = aux_slot_firmware_base(start_index);
	char source_name[AUX_SLOT_NAME_MAX], target_name[AUX_SLOT_NAME_MAX];
	struct gpt_entry source, target;
	install_stream_measurement source_hash, target_hash;
	struct aux_slot_firmware_record record;
	bool retry_record = false;
	int error;
	if (!backend || !completed_index || source_slot >= AUX_SLOT_COUNT ||
		target_slot >= AUX_SLOT_COUNT || !base)
		return -EINVAL;
	if (aux_slot_firmware_name(base, source_slot, source_name) < 0 ||
		aux_slot_firmware_name(base, target_slot, target_name) < 0)
		return -EPERM;
	error = backend_find(backend, source_name, &source);
	if (error)
		return error;
	error = backend_find(backend, target_name, &target);
	if (error)
		return error;
	if (source.last_lba - source.first_lba != target.last_lba - target.first_lba)
		return -EOVERFLOW;
	error = backend_measure(backend, &source, &source_hash);
	if (error)
		return error;
	error = backend_measure(backend, &target, &target_hash);
	if (error)
		return error;
	if (backend->firmware_valid[start_index] &&
		!backend_firmware_record_matches(&backend->firmware[start_index],
			start_index, source_slot, target_slot, &source, &target,
			&source_hash, &target_hash, true)) {
		if (backend->firmware[start_index].state ||
			!backend_firmware_record_matches(&backend->firmware[start_index],
				start_index, source_slot, target_slot, &source, &target,
				&source_hash, &target_hash, false))
			return -EUCLEAN;
		retry_record = true;
	}
	if (backend->firmware_valid[start_index] &&
		backend->firmware[start_index].state &&
		!memcmp(backend->firmware[start_index].target_after_sha256,
			target_hash.sha256, sizeof(target_hash.sha256))) {
		*completed_index = start_index + 1U;
		return 0;
	}
	backend_make_firmware_record(&record, start_index, source_slot, target_slot,
		&source, &target, &source_hash, &target_hash);
	if (source_hash.length == target_hash.length &&
		!memcmp(source_hash.sha256, target_hash.sha256,
			INSTALL_STREAM_SHA256_SIZE)) {
		if (!dry_run) {
			record.state = 1;
			memcpy(record.target_after_sha256, target_hash.sha256,
				sizeof(record.target_after_sha256));
			aux_slot_firmware_record_seal(&record);
			error = backend_write_firmware_record(backend, &record);
			if (error)
				return error;
		}
		if (dry_run) {
			backend_print_hash(source_name, &source_hash);
			backend_print_hash(target_name, &target_hash);
			printf("auxslot: would skip %s -> %s (hash matches)\n",
				source_name, target_name);
		}
		*completed_index = start_index + 1U;
		return 0;
	}
	if (dry_run) {
		backend_print_hash(source_name, &source_hash);
		backend_print_hash(target_name, &target_hash);
	}
	if (!dry_run && (!backend->firmware_valid[start_index] || retry_record)) {
		error = backend_write_firmware_record(backend, &record);
		if (error)
			return error;
	}
	printf("auxslot: %s %s -> %s%s\n", dry_run ? "would copy" : "copy",
		source_name, target_name, dry_run ? "" : " and verify");
	if (!dry_run) {
		error = backend_copy(backend, &source, &target);
		if (error)
			return error;
		error = backend_measure(backend, &target, &target_hash);
		if (error)
			return error;
		if (target_hash.length != source_hash.length ||
			memcmp(target_hash.sha256, source_hash.sha256,
				INSTALL_STREAM_SHA256_SIZE))
			return -EILSEQ;
		memcpy(record.target_after_sha256, target_hash.sha256,
			sizeof(record.target_after_sha256));
		record.state = 1;
		aux_slot_firmware_record_seal(&record);
		error = backend_write_firmware_record(backend, &record);
		if (error)
			return error;
	}
	*completed_index = start_index + 1U;
	return 0;
}

static const struct aux_slot_transaction_ops backend_ops = {
	.journal_write = backend_journal_write,
	.journal_read = backend_journal_read,
	.firmware_count = backend_firmware_count,
	.sync_firmware = backend_sync_firmware,
	.gpt_read = backend_gpt_read,
	.gpt_write = backend_gpt_write,
	.gpt_readback = backend_gpt_readback,
	.boot_lun_read = backend_boot_lun_read,
	.boot_lun_write = backend_boot_lun_write,
	.activation_read = backend_activation_read,
	.activation_write = backend_activation_write,
};

int aux_slot_backend_init(struct aux_slot_backend *backend, int fd, int bus,
	uint64_t block_instance, int journal_fd, const char *block_name)
{
	int sector = 512;
	int error;
	struct gpt_entry entry;
	if (!backend || fd < 0 || !block_name || !*block_name ||
		strlen(block_name) >= sizeof(backend->block_name))
		return -EINVAL;
	*backend = (struct aux_slot_backend){.fd = fd, .bus = bus,
		.journal_fd = journal_fd,
		.block_instance = block_instance,
		.sector_size = sizeof(uint8_t) * 512U};
	if (ioctl(fd, BLKSSZGET, &sector) == 0 && sector >= 512)
		backend->sector_size = (unsigned)sector;
	strcpy(backend->block_name, block_name);
	if (snprintf(backend->block_path, sizeof(backend->block_path),
		"/kernel/block/%s", block_name) >= (int)sizeof(backend->block_path))
		return -ENAMETOOLONG;
	error = backend_reload(backend);
	if (error)
		return error;
	for (unsigned slot = 0; slot < AUX_SLOT_COUNT; slot++) {
		char name[AUX_SLOT_NAME_MAX];
		int find_error;
		bool found = false;
		if (snprintf(name, sizeof(name), "boot_%c", 'a' + slot) >=
			(int)sizeof(name)) {
			aux_slot_backend_close(backend);
			return -ENAMETOOLONG;
		}
		find_error = backend_find(backend, name, &entry);
		if (find_error) {
			aux_slot_backend_close(backend);
			return find_error;
		}
		for (size_t index = 0; index < gpt_count(backend->table); index++) {
			if (gpt_get(backend->table, index, &entry) == 0 &&
				!strcmp(entry.name, name)) {
				backend->entry_index[slot] = index;
				found = true;
				break;
			}
		}
		if (!found) {
			aux_slot_backend_close(backend);
			return -ENOENT;
		}
	}
	if (backend_load_firmware_records(backend)) {
		aux_slot_backend_close(backend);
		return -EUCLEAN;
	}
	return 0;
}

void aux_slot_backend_close(struct aux_slot_backend *backend)
{
	if (!backend)
		return;
	gpt_free(backend->table);
	backend->table = NULL;
}

struct aux_slot_transaction_ops aux_slot_backend_operations(
	struct aux_slot_backend *backend)
{
	struct aux_slot_transaction_ops operations = backend_ops;
	operations.opaque = backend;
	return operations;
}
