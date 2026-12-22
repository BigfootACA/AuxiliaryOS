/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <auxinstall/crypto-params.h>
#include <auxinstall/errors.h>
#include <auxinstall/meta.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int valid_name(const char *name)
{
	size_t length;

	if (!name || !*name)
		return 0;
	length = strlen(name);
	return length < AUX_INSTALL_META_NAME_MAX && !strchr(name, '/') &&
		strcmp(name, ".") && strcmp(name, "..") && name[0] != '.';
}

static int write_all(int fd, const void *data, size_t size)
{
	const uint8_t *bytes = data;

	while (size) {
		ssize_t count = write(fd, bytes, size);

		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			return count < 0 ? -errno : -EIO;
		bytes += count;
		size -= (size_t)count;
	}
	return 0;
}

int aux_install_meta_read(int dirfd, const char *name, void *data,
	size_t capacity, size_t *size)
{
	struct stat info;
	int fd, error = 0;
	size_t used = 0;

	if (dirfd < 0 || !valid_name(name) || (!data && capacity) || !size)
		return AUX_INSTALL_E_ARGUMENT;
	*size = 0;
	fd = openat(dirfd, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return -errno;
	if (fstat(fd, &info) < 0)
		error = -errno;
	else if (!S_ISREG(info.st_mode) || info.st_size < 0)
		error = -EINVAL;
	else if ((uint64_t)info.st_size > capacity)
		error = AUX_INSTALL_E_LIMIT;
	while (!error && used < (size_t)info.st_size) {
		ssize_t count = read(fd, (uint8_t *)data + used,
			(size_t)info.st_size - used);

		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0) {
			error = count < 0 ? -errno : -EIO;
			break;
		}
		used += (size_t)count;
	}
	if (!error)
		*size = used;
	if (close(fd) < 0 && !error)
		error = -errno;
	return error;
}

int aux_install_meta_write(int dirfd, const char *name, const void *data,
	size_t size)
{
	static unsigned sequence;
	char temporary[48];
	int fd, error;

	if (dirfd < 0 || !valid_name(name) || (!data && size))
		return AUX_INSTALL_E_ARGUMENT;
	if (snprintf(temporary, sizeof(temporary), ".%s.%u", name,
		++sequence) >= (int)sizeof(temporary))
		return AUX_INSTALL_E_LIMIT;
	fd = openat(dirfd, temporary, O_WRONLY | O_CREAT | O_EXCL |
		O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
		return -errno;
	error = write_all(fd, data, size);
	if (!error && fsync(fd) < 0)
		error = -errno;
	if (close(fd) < 0 && !error)
		error = -errno;
	if (!error && renameat(dirfd, temporary, dirfd, name) < 0)
		error = -errno;
	if (!error && fsync(dirfd) < 0)
		error = -errno;
	if (error)
		(void)unlinkat(dirfd, temporary, 0);
	return error;
}

static void completion_digest(const uint8_t *data,
	uint8_t digest[AUX_INSTALL_SHA256_SIZE])
{
	struct aux_install_sha256 sha;

	aux_install_sha256_init(&sha);
	(void)aux_install_sha256_update(&sha, data,
		offsetof(struct aux_install_completion_record, record_sha256));
	aux_install_sha256_final(&sha, digest);
}

int aux_install_completion_decode(const void *data, size_t size,
	struct aux_install_completion_record *record)
{
	struct aux_install_completion_record decoded;
	uint8_t digest[AUX_INSTALL_SHA256_SIZE];

	if (!data || !record)
		return AUX_INSTALL_E_ARGUMENT;
	if (size != sizeof(decoded))
		return AUX_INSTALL_E_FORMAT;
	memcpy(&decoded, data, sizeof(decoded));
	if (memcmp(decoded.magic, AUX_INSTALL_COMPLETION_MAGIC, 8) ||
		decoded.version != AUX_INSTALL_COMPLETION_VERSION ||
		decoded.size != AUX_INSTALL_COMPLETION_SIZE || decoded.slot >= 2U ||
		decoded.phase != AUX_INSTALL_COMPLETION_PHASE_COMMITTED ||
		decoded.reserved[0] || decoded.reserved[1] || !decoded.generation ||
		!decoded.manifest_version)
		return AUX_INSTALL_E_FORMAT;
	completion_digest((const uint8_t *)&decoded, digest);
	if (memcmp(decoded.record_sha256, digest, sizeof(digest)))
		return AUX_INSTALL_E_DIGEST;
	*record = decoded;
	return AUX_INSTALL_OK;
}

void aux_install_completion_encode(struct aux_install_completion_record *record)
{
	if (!record)
		return;
	memcpy(record->magic, AUX_INSTALL_COMPLETION_MAGIC, 8);
	record->version = AUX_INSTALL_COMPLETION_VERSION;
	record->size = AUX_INSTALL_COMPLETION_SIZE;
	memset(record->record_sha256, 0, sizeof(record->record_sha256));
	completion_digest((const uint8_t *)record, record->record_sha256);
}

int aux_install_meta_read_completion(int dirfd,
	struct aux_install_completion_record *record)
{
	uint8_t data[AUX_INSTALL_COMPLETION_SIZE];
	size_t size = 0;
	int error;

	error = aux_install_meta_read(dirfd, AUX_INSTALL_META_COMPLETION_NAME,
		data, sizeof(data), &size);
	if (error)
		return error;
	return aux_install_completion_decode(data, size, record);
}

int aux_install_meta_read_default_boot(int dirfd, unsigned *slot)
{
	uint8_t data[1];
	size_t size = 0;
	int error;

	if (!slot)
		return AUX_INSTALL_E_ARGUMENT;
	error = aux_install_meta_read(dirfd, AUX_INSTALL_META_DEFAULT_BOOT_NAME,
		data, sizeof(data), &size);
	if (error)
		return error;
	if (size != sizeof(data) || data[0] >= 2U)
		return AUX_INSTALL_E_FORMAT;
	*slot = data[0];
	return AUX_INSTALL_OK;
}

int aux_install_meta_update_default_boot(int dirfd, unsigned slot)
{
	uint8_t data;

	if (slot >= 2U)
		return AUX_INSTALL_E_ARGUMENT;
	data = (uint8_t)slot;
	return aux_install_meta_write(dirfd, AUX_INSTALL_META_DEFAULT_BOOT_NAME,
		&data, sizeof(data));
}

int aux_install_manifest_digest(const void *data, size_t size,
	uint8_t digest[AUX_INSTALL_SHA256_SIZE])
{
	struct aux_install_sha256 sha;

	if ((!data && size) || !digest)
		return AUX_INSTALL_E_ARGUMENT;
	aux_install_sha256_init(&sha);
	if (aux_install_sha256_update(&sha, data, size))
		return AUX_INSTALL_E_LIMIT;
	aux_install_sha256_final(&sha, digest);
	return AUX_INSTALL_OK;
}

int aux_install_slot_manifest_digest(const void *data, size_t size,
	struct aux_install_slot_manifest *manifest,
	uint8_t digest[AUX_INSTALL_SHA256_SIZE])
{
	int error;

	error = aux_install_slot_manifest_decode(data, size, manifest);
	if (error)
		return error;
	return aux_install_manifest_digest(data, size, digest);
}

int aux_install_meta_commit_success(int dirfd,
	const struct aux_install_completion_record *record,
	const void *manifest, size_t manifest_size,
	const void *slot_manifest, size_t slot_manifest_size,
	unsigned default_slot)
{
	struct aux_install_completion_record committed;
	struct aux_install_slot_manifest decoded;
	uint8_t manifest_digest[AUX_INSTALL_SHA256_SIZE];
	uint8_t slot_digest[AUX_INSTALL_SHA256_SIZE];
	int error;

	if (!record || !manifest || !manifest_size || !slot_manifest ||
		!slot_manifest_size || default_slot >= 2U || record->slot >= 2U)
		return AUX_INSTALL_E_ARGUMENT;
	error = aux_install_slot_manifest_digest(slot_manifest,
		slot_manifest_size, &decoded, slot_digest);
	if (error)
		return error;
	if (memcmp(record->install_id, decoded.install_id,
		sizeof(record->install_id)))
		return AUX_INSTALL_E_BINDING;
	error = aux_install_manifest_digest(manifest, manifest_size,
		manifest_digest);
	if (error)
		return error;
	if (memcmp(record->manifest_sha256, manifest_digest,
		sizeof(manifest_digest)) ||
		memcmp(record->slot_manifest_sha256, slot_digest, sizeof(slot_digest)))
		return AUX_INSTALL_E_DIGEST;
	committed = *record;
	committed.phase = AUX_INSTALL_COMPLETION_PHASE_COMMITTED;
	memcpy(committed.manifest_sha256, manifest_digest,
		sizeof(committed.manifest_sha256));
	memcpy(committed.slot_manifest_sha256, slot_digest,
		sizeof(committed.slot_manifest_sha256));
	aux_install_completion_encode(&committed);
	error = aux_install_meta_write(dirfd,
		AUX_INSTALL_META_SIGNED_MANIFEST_NAME,
		manifest, manifest_size);
	if (error)
		return error;
	error = aux_install_meta_write(dirfd, "slot-manifest.json",
		slot_manifest, slot_manifest_size);
	if (error)
		return error;
	error = aux_install_meta_update_default_boot(dirfd, default_slot);
	if (error)
		return error;
	error = aux_install_meta_update_floor(dirfd, committed.manifest_version);
	if (error)
		return error;
	return aux_install_meta_write(dirfd, AUX_INSTALL_META_COMPLETION_NAME,
		&committed, sizeof(committed));
}

int aux_install_meta_read_floor(int dirfd, uint64_t *floor)
{
	uint8_t record[AUX_INSTALL_VERSION_FLOOR_SIZE];
	size_t size = 0;
	int error;

	error = aux_install_meta_read(dirfd, AUX_INSTALL_META_FLOOR_NAME,
		&record, sizeof(record), &size);
	if (error)
		return error;
	return aux_install_version_floor_decode(&record, size, floor);
}

int aux_install_meta_check_durable(int dirfd)
{
	struct stat info;

	if (dirfd < 0)
		return AUX_INSTALL_E_ARGUMENT;
	if (fstat(dirfd, &info) < 0)
		return -errno;
	return S_ISDIR(info.st_mode) ? AUX_INSTALL_OK : AUX_INSTALL_E_ROLLBACK;
}

int aux_install_meta_is_pristine(int dirfd)
{
	uint64_t floor;
	int error;

	if (dirfd < 0)
		return AUX_INSTALL_E_ARGUMENT;
	error = aux_install_meta_read_floor(dirfd, &floor);
	return error == -ENOENT ? AUX_INSTALL_OK :
		error ? error : AUX_INSTALL_E_ROLLBACK;
}

int aux_install_meta_update_floor(int dirfd, uint64_t floor)
{
	uint8_t record[AUX_INSTALL_META_FLOOR_SIZE];
	uint64_t current;
	int error;

	error = aux_install_meta_read_floor(dirfd, &current);
	if (error)
		return error;
	if (floor < current)
		return AUX_INSTALL_E_ROLLBACK;
	aux_install_version_floor_encode(record, floor);
	return aux_install_meta_write(dirfd, AUX_INSTALL_META_FLOOR_NAME,
		record, sizeof(record));
}
