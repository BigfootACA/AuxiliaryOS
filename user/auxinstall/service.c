/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "service.h"
#include "wasm.h"

#include <auxinstall/crypto-params.h>
#include <auxinstall/hashtree.h>
#include <auxinstall/provider.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#define AUXINSTALL_BLOCK_SIZE 512U
#define AUXINSTALL_GPT_ENTRIES 128U
#define AUXINSTALL_GPT_ENTRY_SIZE 128U
#define AUXINSTALL_GPT_TABLE_OFFSET (2U * AUXINSTALL_BLOCK_SIZE)
#define AUXINSTALL_GPT_HEADER_SIZE AUXINSTALL_BLOCK_SIZE
#define AUXINSTALL_ESP_PARTITION "esp"
#define AUXINSTALL_BLKROGET 0x125eU
#define AUXINSTALL_STATMOUNT_BUFFER_SIZE 4096U
static char result_event[AUX_INSTALL_EVENT_LINE_MAX];

void auxinstall_service_init(struct auxinstall_service *service, int output_fd)
{
	if (!service)
		return;
	memset(service, 0, sizeof(*service));
	service->device_fd = -1;
	service->target_partition_fd = -1;
	service->esp_dir_fd = -1;
	service->source_artifact_fd = -1;
	service->output_fd = output_fd;
	for (unsigned int index = 0; index < AUXINSTALL_MAX_HANDLES; index++)
		service->handles[index] = -1;
}

static int read_all_fd(int fd, void *data, size_t size, uint64_t offset)
{
	uint8_t *bytes = data;

	while (size) {
		ssize_t count = pread(fd, bytes, size, (off_t)offset);

		if (count < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (!count)
			return EIO;
		bytes += count;
		offset += (uint64_t)count;
		size -= (size_t)count;
	}
	return 0;
}

static int hex_value(char byte)
{
	if (byte >= '0' && byte <= '9')
		return byte - '0';
	if (byte >= 'a' && byte <= 'f')
		return byte - 'a' + 10;
	if (byte >= 'A' && byte <= 'F')
		return byte - 'A' + 10;
	return -1;
}

static int decode_hex(const char *text, uint8_t *out, size_t size)
{
	for (size_t index = 0; index < size; index++) {
		int high = hex_value(text[index * 2]);
		int low = hex_value(text[index * 2 + 1]);

		if (high < 0 || low < 0)
			return EINVAL;
		out[index] = (uint8_t)((high << 4) | low);
	}
	return 0;
}

static void hex_encode(const uint8_t *data, size_t size, char *out)
{
	static const char digits[] = "0123456789abcdef";

	for (size_t index = 0; index < size; index++) {
		out[index * 2] = digits[data[index] >> 4];
		out[index * 2 + 1] = digits[data[index] & 15];
	}
	out[size * 2] = 0;
}

static int make_install_id(const uint8_t id[AUX_INSTALL_UUID_SIZE], char out[37])
{
	static const char digits[] = "0123456789abcdef";
	unsigned output = 0;

	for (unsigned index = 0; index < AUX_INSTALL_UUID_SIZE; index++) {
		if (index == 4 || index == 6 || index == 8 || index == 10)
			out[output++] = '-';
		out[output++] = digits[id[index] >> 4];
		out[output++] = digits[id[index] & 15];
	}
	out[output] = 0;
	return output == 36 ? 0 : EINVAL;
}

static int parse_install_id(const char *text, uint8_t id[AUX_INSTALL_UUID_SIZE])
{
	char compact[33];
	unsigned output = 0;

	if (!text || strlen(text) != 36)
		return EINVAL;
	for (unsigned index = 0; index < 36; index++) {
		if (index == 8 || index == 13 || index == 18 || index == 23) {
			if (text[index] != '-')
				return EINVAL;
			continue;
		}
		if (hex_value(text[index]) < 0)
			return EINVAL;
		compact[output++] = text[index];
	}
	compact[output] = 0;
	return decode_hex(compact, id, AUX_INSTALL_UUID_SIZE);
}

static int load_regular_file(const char *path, uint8_t **data, size_t *size,
	size_t limit)
{
	struct stat info;
	uint8_t *buffer;
	int fd, error;

	if (!path || !data || !size)
		return EINVAL;
	*data = NULL;
	*size = 0;
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return errno;
	if (fstat(fd, &info) || info.st_size < 0 || (uint64_t)info.st_size > limit ||
		!S_ISREG(info.st_mode)) {
		error = errno ? errno : EINVAL;
		close(fd);
		return error;
	}
	buffer = malloc((size_t)info.st_size ? (size_t)info.st_size : 1);
	if (!buffer) {
		close(fd);
		return ENOMEM;
	}
	error = read_all_fd(fd, buffer, (size_t)info.st_size, 0);
	close(fd);
	if (error) {
		free(buffer);
		return error;
	}
	*data = buffer;
	*size = (size_t)info.st_size;
	return 0;
}

static int manifest_digest(struct auxinstall_service *service)
{
	struct aux_install_sha256 sha;

	aux_install_sha256_init(&sha);
	if (aux_install_sha256_update(&sha, service->manifest_bytes,
			service->manifest_size))
		return EIO;
	aux_install_sha256_final(&sha, service->manifest_sha256);
	return 0;
}

int auxinstall_load_report_key(struct auxinstall_service *service)
{
	size_t size = 0;
	struct stat info;
	int fd, error;

	if (!service)
		return EINVAL;
	fd = open("/etc/auxinstall/report.key", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd >= 0) {
		error = fstat(fd, &info);
		if (!error && (!S_ISREG(info.st_mode) || (info.st_mode & 0777) != 0400))
			error = EACCES;
		if (!error && (info.st_uid || info.st_gid))
			error = EACCES;
		if (!error && info.st_size == AUXINSTALL_REPORT_KEY_SIZE) {
			error = read_all_fd(fd, service->report_key,
				AUXINSTALL_REPORT_KEY_SIZE, 0);
			size = AUXINSTALL_REPORT_KEY_SIZE;
		} else if (!error) {
			error = EINVAL;
		}
		close(fd);
		if (!error && size == AUXINSTALL_REPORT_KEY_SIZE)
			return 0;
		return error ? error : EIO;
	}
	if (errno != ENOENT)
		return errno;
	return ENOENT;
}

static int load_board_serial(struct auxinstall_service *service)
{
	uint8_t *data = NULL;
	size_t size = 0;
	int error;

	error = load_regular_file("/etc/auxinstall/board.serial", &data, &size,
		sizeof(service->board_serial) - 1);
	if (error)
		return error;
	if (!size || data[size - 1] == '\n' || memchr(data, 0, size)) {
		free(data);
		return EINVAL;
	}
	memcpy(service->board_serial, data, size);
	service->board_serial_size = size;
	free(data);
	return 0;
}

int auxinstall_load_manifest(struct auxinstall_service *service, const char *name)
{
	char path[sizeof(AUXINSTALL_SOURCE_ROOT) + AUX_INSTALL_NAME_MAX + 2];
	uint64_t floor;
	int error;

	if (!service || !name || strcmp(name, AUX_PROVIDER_MANIFEST_NAME))
		return EINVAL;
	if (service->resume && !service->journal.sequence)
		return ENOENT;
	if (snprintf(path, sizeof(path), "%s/%s", AUXINSTALL_SOURCE_ROOT, name) < 0)
		return EOVERFLOW;
	error = load_regular_file(path, &service->manifest_bytes,
		&service->manifest_size, AUX_INSTALL_MANIFEST_ENVELOPE_MAX);
	if (error)
		return error;
	/* The status service can start before esysmgr mounts the metadata device. */
	error = auxinstall_floor_provision();
	if (error) {
		free(service->manifest_bytes);
		service->manifest_bytes = NULL;
		return error;
	}
	error = auxinstall_floor_read(&floor);
	if (error) {
		free(service->manifest_bytes);
		service->manifest_bytes = NULL;
		return error;
	}
	service->floor = floor;
	service->floor_valid = true;
	if (service->resume && service->journal.sequence) {
		uint8_t binding_id[AUX_INSTALL_UUID_SIZE];

		if (parse_install_id(service->journal.install_id, binding_id)) {
			free(service->manifest_bytes);
			service->manifest_bytes = NULL;
			return EINVAL;
		}
		error = aux_install_manifest_verify(service->manifest_bytes,
			service->manifest_size, 0, auxinstall_manifest_key_lookup, NULL,
			&service->manifest);
		if (!error && (service->manifest.version != service->journal.manifest_version ||
			memcmp(service->manifest.install_id, binding_id, sizeof(binding_id))))
			error = AUX_INSTALL_E_ROLLBACK;
	} else {
		error = aux_install_manifest_verify(service->manifest_bytes,
			service->manifest_size, floor, auxinstall_manifest_key_lookup, NULL,
			&service->manifest);
	}
	if (error) {
		free(service->manifest_bytes);
		service->manifest_bytes = NULL;
		return error;
	}
	error = manifest_digest(service);
	if (!error && service->resume) {
		char manifest_sha256[65];

		hex_encode(service->manifest_sha256, sizeof(service->manifest_sha256),
			manifest_sha256);
		if (strcmp(manifest_sha256, service->journal.manifest_sha256))
			error = AUX_INSTALL_E_ROLLBACK;
	}
	if (!error && (load_board_serial(service) ||
		auxinstall_load_report_key(service)))
		error = EINVAL;
	if (error) {
		free(service->manifest_bytes);
		service->manifest_bytes = NULL;
		return error;
	}
	service->have_manifest = true;
	service->have_install_id = true;
	return 0;
}

static int emit_next(struct auxinstall_service *service, const char *json)
{
	const char *data = json;
	size_t length = strlen(json);
	int fd;

	if (!service || service->output_fd < 0)
		return 0;
	fd = service->output_fd;

	while (length) {
		ssize_t written = write(fd, data, length);

		if (written < 0) {
			if (errno == EINTR)
				continue;
			return EIO;
		}
		if (!written)
			return EIO;
		data += written;
		length -= (size_t)written;
	}
	if (write(fd, "\n", 1) != 1)
		return EIO;
	return 0;
}

static uint64_t next_event_sequence(struct auxinstall_service *service)
{
	uint64_t base = service->journal.sequence > service->journal.event_sequence ?
		service->journal.sequence : service->journal.event_sequence;

	service->journal.event_sequence = base + 1;
	return service->journal.event_sequence;
}

void auxinstall_emit_step(struct auxinstall_service *service, const char *id,
	const char *state, unsigned item, bool has_item)
{
	char install_id[39];
	char event[512];
	uint64_t sequence = next_event_sequence(service);

	if (auxinstall_event_install_id(service->have_install_id,
		service->manifest.install_id, install_id, sizeof(install_id)))
		return;
	if (has_item)
		snprintf(event, sizeof(event),
			"{\"v\":1,\"t\":\"step\",\"seq\":%llu,\"install_id\":%s,"
			"\"id\":\"%s\",\"state\":\"%s\",\"item\":%u}",
			(unsigned long long)sequence, install_id, id, state, item);
	else
		snprintf(event, sizeof(event),
			"{\"v\":1,\"t\":\"step\",\"seq\":%llu,\"install_id\":%s,"
			"\"id\":\"%s\",\"state\":\"%s\"}",
			(unsigned long long)sequence, install_id, id, state);
	(void)emit_next(service, event);
}

void auxinstall_emit_progress(struct auxinstall_service *service, uint64_t done,
	uint64_t total, unsigned item, bool has_item)
{
	char install_id[39];
	char event[512];
	uint64_t sequence = next_event_sequence(service);

	if (auxinstall_event_install_id(service->have_install_id,
		service->manifest.install_id, install_id, sizeof(install_id)))
		return;
	if (has_item)
		snprintf(event, sizeof(event),
			"{\"v\":1,\"t\":\"progress\",\"seq\":%llu,\"install_id\":%s,"
			"\"item\":%u,\"done\":%llu,\"total\":%llu}",
			(unsigned long long)sequence, install_id, item,
			(unsigned long long)done, (unsigned long long)total);
	else
		snprintf(event, sizeof(event),
			"{\"v\":1,\"t\":\"progress\",\"seq\":%llu,\"install_id\":%s,"
			"\"done\":%llu,\"total\":%llu}",
			(unsigned long long)sequence, install_id,
			(unsigned long long)done, (unsigned long long)total);
	(void)emit_next(service, event);
}

void auxinstall_emit_log(struct auxinstall_service *service, const char *level,
	const char *message)
{
	char install_id[39];
	char event[512];
	uint64_t sequence = next_event_sequence(service);

	if (auxinstall_event_install_id(service->have_install_id,
		service->manifest.install_id, install_id, sizeof(install_id)))
		return;
	if (!message)
		message = "";
	if (strlen(message) > AUX_INSTALL_EVENT_TEXT_MAX)
		message = "diagnostic truncated";
	snprintf(event, sizeof(event),
		"{\"v\":1,\"t\":\"log\",\"seq\":%llu,\"install_id\":%s,"
		"\"level\":\"%s\",\"msg\":\"%s\"}",
		(unsigned long long)sequence, install_id, level, message);
	(void)emit_next(service, event);
}

void auxinstall_emit_result(struct auxinstall_service *service, bool ok, int code,
	const char *message)
{
	char install_id[39];
	uint64_t sequence = next_event_sequence(service);

	if (auxinstall_event_install_id(service->have_install_id,
		service->manifest.install_id, install_id, sizeof(install_id)))
		return;
	if (message && *message)
		snprintf(result_event, sizeof(result_event),
			"{\"v\":1,\"t\":\"result\",\"seq\":%llu,\"install_id\":%s,"
			"\"ok\":%s,\"code\":%d,\"message\":\"%s\"}",
			(unsigned long long)sequence, install_id, ok ? "true" : "false", code,
			message);
	else
		snprintf(result_event, sizeof(result_event),
			"{\"v\":1,\"t\":\"result\",\"seq\":%llu,\"install_id\":%s,"
			"\"ok\":%s,\"code\":%d}",
			(unsigned long long)sequence, install_id, ok ? "true" : "false", code);
	(void)emit_next(service, result_event);
}

static void hmac_sha256(uint8_t out[AUX_INSTALL_SHA256_SIZE],
	const uint8_t key[AUXINSTALL_REPORT_KEY_SIZE], const void *data, size_t size)
{
	uint8_t ipad[64], opad[64], inner[AUX_INSTALL_SHA256_SIZE];
	struct aux_install_sha256 sha;

	for (unsigned index = 0; index < sizeof(ipad); index++) {
		uint8_t value = index < AUXINSTALL_REPORT_KEY_SIZE ? key[index] : 0;

		ipad[index] = value ^ 0x36;
		opad[index] = value ^ 0x5c;
	}
	aux_install_sha256_init(&sha);
	aux_install_sha256_update(&sha, ipad, sizeof(ipad));
	aux_install_sha256_update(&sha, data, size);
	aux_install_sha256_final(&sha, inner);
	aux_install_sha256_init(&sha);
	aux_install_sha256_update(&sha, opad, sizeof(opad));
	aux_install_sha256_update(&sha, inner, sizeof(inner));
	aux_install_sha256_final(&sha, out);
	aux_install_wipe(ipad, sizeof(ipad));
	aux_install_wipe(opad, sizeof(opad));
	aux_install_wipe(inner, sizeof(inner));
}

int auxinstall_attest(struct auxinstall_service *service, unsigned phase, int result_code)
{
	uint8_t serial_hash[AUX_INSTALL_SHA256_SIZE], input[10 + 1 + 16 + 32 + 4 + 8 + 8];
	uint8_t mac[AUX_INSTALL_SHA256_SIZE];
	struct aux_install_sha256 sha;
	char install_id[37], serial_hex[65], mac_hex[65], event[512];
	uint64_t event_sequence, journal_sequence;

	if (!service || !service->have_install_id ||
		(phase != AUX_INSTALL_ATTEST_PREFLIGHT && phase != AUX_INSTALL_ATTEST_RESULT))
		return EINVAL;
	aux_install_sha256_init(&sha);
	aux_install_sha256_update(&sha, service->board_serial, service->board_serial_size);
	aux_install_sha256_final(&sha, serial_hash);
	event_sequence = next_event_sequence(service);
	journal_sequence = service->journal.sequence;
	memcpy(input, AUX_INSTALL_ATTEST_LABEL, 10);
	input[10] = (uint8_t)phase;
	memcpy(input + 11, service->manifest.install_id, 16);
	memcpy(input + 27, serial_hash, 32);
	input[59] = (uint8_t)(result_code >> 24);
	input[60] = (uint8_t)(result_code >> 16);
	input[61] = (uint8_t)(result_code >> 8);
	input[62] = (uint8_t)result_code;
	for (unsigned index = 0; index < 8; index++)
		input[63 + index] = (uint8_t)(journal_sequence >> (56 - index * 8));
	for (unsigned index = 0; index < 8; index++)
		input[71 + index] = (uint8_t)(event_sequence >> (56 - index * 8));
	hmac_sha256(mac, service->report_key, input, sizeof(input));
	make_install_id(service->manifest.install_id, install_id);
	hex_encode(serial_hash, sizeof(serial_hash), serial_hex);
	hex_encode(mac, sizeof(mac), mac_hex);
	snprintf(event, sizeof(event),
		"{\"v\":1,\"t\":\"attest\",\"phase\":\"%s\",\"seq\":%llu,"
		"\"install_id\":\"%s\",\"board_serial_sha256\":\"%s\","
		"\"result_code\":%d,\"journal_seq\":%llu,\"mac\":\"%s\"}",
		phase == AUX_INSTALL_ATTEST_PREFLIGHT ? "preflight" : "result",
		(unsigned long long)event_sequence, install_id, serial_hex, result_code,
		(unsigned long long)journal_sequence, mac_hex);
	return emit_next(service, event);
}

static int artifact_at(const struct aux_install_manifest *manifest, size_t index,
	struct aux_install_artifact *artifact)
{
	return aux_install_manifest_artifact(manifest, index, artifact) == AUX_INSTALL_OK ?
		0 : EINVAL;
}

static int target_artifact(struct auxinstall_service *service, unsigned *index,
	struct aux_install_artifact *artifact)
{
	for (size_t position = 0; position < service->manifest.artifact_count; position++) {
		if (artifact_at(&service->manifest, position, artifact))
			return EINVAL;
		if ((artifact->role == AUX_INSTALL_ROLE_BOOT_IMAGE ||
			artifact->role == AUX_INSTALL_ROLE_PARTITION_IMAGE) &&
			artifact->target_partition.size) {
			*index = (unsigned)position;
			return 0;
		}
	}
	return ENOENT;
}

static int provider_path(const struct aux_install_artifact *artifact, char *path,
	size_t capacity)
{
	if (!artifact || !path || artifact->name.size >= AUX_INSTALL_NAME_MAX)
		return EINVAL;
	memcpy(path, AUXINSTALL_SOURCE_ROOT, sizeof(AUXINSTALL_SOURCE_ROOT) - 1);
	path[sizeof(AUXINSTALL_SOURCE_ROOT) - 1] = '/';
	memcpy(path + sizeof(AUXINSTALL_SOURCE_ROOT), artifact->name.data,
		artifact->name.size);
	path[sizeof(AUXINSTALL_SOURCE_ROOT) + artifact->name.size] = 0;
	return sizeof(AUXINSTALL_SOURCE_ROOT) + artifact->name.size < capacity ? 0 : EOVERFLOW;
}

static int open_artifact(const struct aux_install_artifact *artifact, int *fd)
{
	char path[sizeof(AUXINSTALL_SOURCE_ROOT) + AUX_INSTALL_NAME_MAX + 2];
	struct stat info;
	int result;

	result = provider_path(artifact, path, sizeof(path));
	if (result)
		return result;
	*fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (*fd < 0)
		return errno;
	if (fstat(*fd, &info) || !S_ISREG(info.st_mode) || info.st_size < 0 ||
		(uint64_t)info.st_size != artifact->plain_size) {
		result = errno ? errno : EINVAL;
		close(*fd);
		*fd = -1;
		return result;
	}
	return 0;
}

static int gpt_name(const uint8_t entry[AUXINSTALL_GPT_ENTRY_SIZE],
	char name[37])
{
	unsigned length = 0;
	bool present = false;

	for (unsigned byte = 0; byte < 16; byte++)
		present |= entry[byte] != 0;
	if (!present)
		return ENOENT;
	for (unsigned character = 0; character < 36; character++) {
		uint16_t value = (uint16_t)entry[56 + character * 2] |
			(uint16_t)entry[57 + character * 2] << 8;

		if (!value)
			break;
		if (value > 0x7f || length + 1 >= 37)
			return EINVAL;
		name[length++] = (char)value;
	}
	name[length] = 0;
	return 0;
}

static void gpt_range(const uint8_t entry[AUXINSTALL_GPT_ENTRY_SIZE],
	uint64_t *start, uint64_t *end)
{
	*start = 0;
	*end = 0;
	for (unsigned byte = 0; byte < 8; byte++) {
		*start |= (uint64_t)entry[32 + byte] << (byte * 8);
		*end |= (uint64_t)entry[40 + byte] << (byte * 8);
	}
}

static int artifact_at(const struct aux_install_manifest *manifest,
	size_t index, struct aux_install_artifact *artifact);

static bool gpt_guid_present(const uint8_t guid[16])
{
	for (unsigned index = 0; index < 16; index++)
		if (guid[index])
			return true;
	return false;
}

static unsigned manifest_esp_count(const struct auxinstall_service *service)
{
	unsigned count = 0;

	for (size_t index = 0; index < service->manifest.artifact_count; index++) {
		struct aux_install_artifact artifact;

		if (artifact_at(&service->manifest, index, &artifact))
			return 0;
		if (artifact.target_partition.size == sizeof(AUXINSTALL_ESP_PARTITION) - 1 &&
			!memcmp(artifact.target_partition.data, AUXINSTALL_ESP_PARTITION,
				sizeof(AUXINSTALL_ESP_PARTITION) - 1))
			count++;
	}
	return count;
}

static int auxinstall_open_esp_dir(struct auxinstall_service *service)
{
	struct stat info;
	int fd, error;

	if (!service)
		return EINVAL;
	if (service->esp_dir_fd >= 0)
		return 0;
	if (manifest_esp_count(service) != 1 ||
		!gpt_guid_present(service->esp_partition_guid))
		return EPERM;
	fd = open(AUXINSTALL_ESP_MOUNT, O_RDONLY | O_DIRECTORY | O_CLOEXEC |
		O_NOFOLLOW);
	if (fd < 0)
		return errno;
	error = fstat(fd, &info) ? errno : 0;
	if (!error && (!S_ISDIR(info.st_mode) || info.st_uid || info.st_gid ||
		(info.st_mode & 0777) != 0700))
		error = EACCES;
	if (error) {
		close(fd);
		return error;
	}
	service->esp_dir_fd = fd;
	return 0;
}

static int auxinstall_boot_metadata(
	const struct aux_install_host_action_context *context,
	struct aux_install_host_boot_metadata *metadata)
{
	const struct auxinstall_service *service;
	int target_fd;

	if (!context || !metadata || !context->service)
		return EINVAL;
	target_fd = context->target_partition_fd >= 0 ? context->target_partition_fd :
		context->windows_target_partition_fd;
	if (target_fd < 0)
		return EINVAL;
	service = context->service;
	memcpy(metadata->disk_guid, service->disk_guid,
		sizeof(metadata->disk_guid));
	memcpy(metadata->target_partition_guid, service->target_partition_guid,
		sizeof(metadata->target_partition_guid));
	memcpy(metadata->esp_partition_guid, service->esp_partition_guid,
		sizeof(metadata->esp_partition_guid));
	metadata->esp_partition_number = service->esp_partition_number;
	metadata->esp_start_lba = service->esp_start_lba;
	metadata->esp_size_lba = service->esp_size_lba;
	metadata->target_partition_fd = target_fd;
	return 0;
}

static int auxinstall_source_artifact(
	const struct aux_install_host_action_context *context, int *fd,
	uint64_t *size)
{
	const struct auxinstall_service *service;

	if (!context || !fd || !size || !context->service)
		return EINVAL;
	service = context->service;
	if (service->source_artifact_fd < 0)
		return EBADF;
	*fd = service->source_artifact_fd;
	*size = service->source_artifact_size;
	return 0;
}

static int find_windows_artifact(const struct auxinstall_service *service,
	struct aux_install_artifact *artifact)
{
	unsigned found = 0;

	for (size_t index = 0; index < service->manifest.artifact_count; index++) {
		struct aux_install_artifact candidate;

		if (artifact_at(&service->manifest, index, &candidate))
			return EINVAL;
		if (candidate.role != AUX_INSTALL_ROLE_WINDOWS_IMAGE ||
			!candidate.target_partition.size)
			continue;
		if (found++)
			return EEXIST;
		*artifact = candidate;
	}
	return found ? 0 : ENOENT;
}

static int auxinstall_prepare_host_context(struct auxinstall_service *service,
	unsigned action, unsigned item, struct aux_install_host_action_context *context,
	int *target_fd, int *windows_target_fd, int *source_fd)
{
	struct aux_install_artifact artifact, windows_artifact;
	uint8_t current_target_guid[16] = {0};
	int error;

	if (!service || !context || !target_fd || !windows_target_fd || !source_fd ||
		item >= service->manifest.artifact_count)
		return EINVAL;
	*target_fd = -1;
	*windows_target_fd = -1;
	*source_fd = -1;
	if (artifact_at(&service->manifest, item, &artifact))
		return EINVAL;
	if ((action == AUX_INSTALL_HOST_INSTALL_DRIVERS &&
		artifact.role != AUX_INSTALL_ROLE_DRIVER_PACK) ||
		(action != AUX_INSTALL_HOST_INSTALL_DRIVERS &&
		 artifact.role == AUX_INSTALL_ROLE_DRIVER_PACK))
		return EINVAL;
	if (artifact.target_partition.size &&
		(artifact.role == AUX_INSTALL_ROLE_WINDOWS_IMAGE ||
		 artifact.role == AUX_INSTALL_ROLE_PARTITION_IMAGE)) {
		error = auxinstall_open_target_partition(service, &artifact, target_fd);
		if (error)
			return error;
		memcpy(current_target_guid, service->target_partition_guid,
			sizeof(current_target_guid));
	}
	if (artifact.role == AUX_INSTALL_ROLE_WINDOWS_IMAGE) {
		*windows_target_fd = *target_fd;
		memcpy(service->windows_target_partition_guid,
			service->target_partition_guid,
			sizeof(service->windows_target_partition_guid));
	} else {
		error = find_windows_artifact(service, &windows_artifact);
		if (error)
			goto fail;
		error = auxinstall_open_target_partition(service, &windows_artifact,
			windows_target_fd);
		if (error)
			goto fail;
		memcpy(service->windows_target_partition_guid,
			service->target_partition_guid,
			sizeof(service->windows_target_partition_guid));
	}
	if (*target_fd >= 0)
		memcpy(service->target_partition_guid, current_target_guid,
			sizeof(service->target_partition_guid));
	else
		memcpy(service->target_partition_guid,
			service->windows_target_partition_guid,
			sizeof(service->target_partition_guid));
	error = open_artifact(&artifact, source_fd);
	if (error)
		goto fail;
	service->source_artifact_fd = *source_fd;
	service->source_artifact_size = artifact.plain_size;
	error = auxinstall_open_esp_dir(service);
	if (error) {
		goto fail;
	}
	context->service = service;
	context->item = item;
	context->esp_dir_fd = service->esp_dir_fd;
	context->target_partition_fd = *target_fd;
	context->windows_target_partition_fd = *windows_target_fd;
	context->get_boot_metadata = auxinstall_boot_metadata;
	context->get_source_artifact = auxinstall_source_artifact;
	return 0;

fail:
	if (*source_fd >= 0) {
		close(*source_fd);
		*source_fd = -1;
	}
	if (*windows_target_fd >= 0 && *windows_target_fd != *target_fd) {
		close(*windows_target_fd);
		*windows_target_fd = -1;
	}
	if (*target_fd >= 0) {
		close(*target_fd);
		*target_fd = -1;
	}
	return error;
}

static int running_slot(void)
{
	static char cmdline[4096];
	int fd = open("/proc/cmdline", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	bool slot_a, slot_b;
	ssize_t size;

	if (fd < 0)
		return -errno;
	size = read(fd, cmdline, sizeof(cmdline) - 1);
	close(fd);
	if (size <= 0)
		return -EIO;
	cmdline[size] = 0;
	slot_a = strstr(cmdline, "androidboot.slot_suffix=_a") != NULL;
	slot_b = strstr(cmdline, "androidboot.slot_suffix=_b") != NULL;
	if (slot_a != slot_b)
		return slot_a ? 'a' : 'b';
	return slot_a ? -EINVAL : -ENOENT;
}

struct auxinstall_target {
	uint64_t start;
	uint64_t end;
	unsigned index;
	uint8_t guid[16];
};

/* A transaction that began and is not over owns the slots it recorded when it started. */
static bool transaction_bound(const struct auxinstall_service *service)
{
	return service->journal.sequence && !auxinstall_journal_over(&service->journal);
}

static int open_device(struct auxinstall_service *service, struct stat *info)
{
	int read_only;

	if (service->device_fd < 0) {
		strcpy(service->device_path, "/dev/vda");
		service->device_fd = open(service->device_path, O_RDONLY | O_CLOEXEC |
			O_NOFOLLOW);
		if (service->device_fd < 0)
			return errno;
	}
	if (fstat(service->device_fd, info) || !S_ISBLK(info->st_mode))
		return ENOTBLK;
	if (ioctl(service->device_fd, AUXINSTALL_BLKROGET, &read_only) < 0)
		return errno;
	if (read_only)
		return EROFS;
	return 0;
}

static int target_partition_mounted(dev_t device)
{
	uint64_t mount_ids[32], cursor = 0;
	struct mnt_id_req request = {
		.size = MNT_ID_REQ_SIZE_VER1,
		.mnt_id = LSMT_ROOT,
	};
	struct statmount *mount_info;
	int error = 0;

	mount_info = calloc(1, AUXINSTALL_STATMOUNT_BUFFER_SIZE);
	if (!mount_info)
		return ENOMEM;
	for (;;) {
		ssize_t count;

		request.mnt_id = LSMT_ROOT;
		request.param = cursor;
		errno = 0;
		count = listmount(&request, mount_ids,
			sizeof(mount_ids) / sizeof(mount_ids[0]), 0);
		if (count < 0) {
			error = errno ?: EIO;
			break;
		}
		if (!count)
			break;
		if ((size_t)count > sizeof(mount_ids) / sizeof(mount_ids[0])) {
			error = EIO;
			break;
		}
		for (ssize_t index = 0; index < count; index++) {
			memset(mount_info, 0, AUXINSTALL_STATMOUNT_BUFFER_SIZE);
			request.mnt_id = mount_ids[index];
			request.param = STATMOUNT_SB_BASIC;
			errno = 0;
			if (statmount(&request, mount_info,
				AUXINSTALL_STATMOUNT_BUFFER_SIZE, 0) < 0) {
				error = errno ?: EIO;
				goto done;
			}
			if (mount_info->size < sizeof(*mount_info) ||
				mount_info->size > AUXINSTALL_STATMOUNT_BUFFER_SIZE ||
				!(mount_info->mask & STATMOUNT_SB_BASIC)) {
				error = EIO;
				goto done;
			}
			if (makedev(mount_info->sb_dev_major, mount_info->sb_dev_minor) ==
				device) {
				error = EBUSY;
				goto done;
			}
		}
		if ((size_t)count < sizeof(mount_ids) / sizeof(mount_ids[0]))
			break;
		if (mount_ids[count - 1] <= cursor) {
			error = EIO;
			break;
		}
		cursor = mount_ids[count - 1];
	}
done:
	free(mount_info);
	return error;
}

static int device_identity(const struct stat *info, char *identity, size_t capacity)
{
	int length = snprintf(identity, capacity, "vda:%u:%u",
		major(info->st_rdev), minor(info->st_rdev));

	return length < 0 || (size_t)length >= capacity ? EOVERFLOW : 0;
}

static int target_candidate(const char *name, const char *label, size_t size)
{
	if (!strcmp(name, label))
		return 0;
	if (!strncmp(name, label, size) && name[size] == '_' &&
		(name[size + 1] == 'a' || name[size + 1] == 'b') && !name[size + 2])
		return name[size + 1] == 'a' ? 1 : 2;
	return -1;
}

/*
 * Resolve a manifest partition label against the GPT of the install disk.
 * A label that has an _a/_b partition pair names the slot which is not
 * running, any other label must match exactly one partition. The slot of
 * the running system is never a target and userdata is never overlapped.
 */
static int resolve_target(struct auxinstall_service *service,
	const struct aux_install_artifact *artifact, int slot,
	struct auxinstall_target *target)
{
	static uint8_t header[AUXINSTALL_GPT_HEADER_SIZE], entry[AUXINSTALL_GPT_ENTRY_SIZE];
	static uint8_t esp_guid[16];
	static char label[37];
	struct auxinstall_target found[3] = {{0}};
	bool present[3] = {false, false, false};
	uint64_t table_lba = 0, disk_last_lba = 0, userdata_start = 0, userdata_end = 0;
	bool have_userdata = false, have_esp = false;
	size_t size;
	int error, choice;

	if (!service || !artifact || !target || service->device_fd < 0 ||
		!artifact->target_partition.data || !artifact->target_partition.size ||
		artifact->target_partition.size >= sizeof(label) || !artifact->plain_size ||
		(artifact->role != AUX_INSTALL_ROLE_BOOT_IMAGE &&
		 artifact->role != AUX_INSTALL_ROLE_WINDOWS_IMAGE &&
		 artifact->role != AUX_INSTALL_ROLE_PARTITION_IMAGE))
		return EINVAL;
	size = artifact->target_partition.size;
	for (size_t index = 0; index < size; index++) {
		uint8_t value = artifact->target_partition.data[index];

		if (value < 0x21 || value > 0x7e)
			return EINVAL;
		label[index] = (char)value;
	}
	label[size] = 0;
	if (strcmp(label, "userdata") == 0)
		return EPERM;
	if (read_all_fd(service->device_fd, header, sizeof(header), AUXINSTALL_BLOCK_SIZE) ||
		memcmp(header, "EFI PART", 8))
		return EINVAL;
	memcpy(service->disk_guid, header + 56, sizeof(service->disk_guid));
	if (!gpt_guid_present(service->disk_guid))
		return EINVAL;
	memset(service->esp_partition_guid, 0,
		sizeof(service->esp_partition_guid));
	service->esp_partition_number = 0;
	service->esp_start_lba = 0;
	service->esp_size_lba = 0;
	for (unsigned byte = 0; byte < 8; byte++) {
		table_lba |= (uint64_t)header[72 + byte] << (byte * 8);
		disk_last_lba |= (uint64_t)header[48 + byte] << (byte * 8);
	}
	for (unsigned index = 0; index < AUXINSTALL_GPT_ENTRIES; index++) {
		char name[37];
		uint64_t start, end;
		int candidate;

		error = read_all_fd(service->device_fd, entry, sizeof(entry),
			table_lba * AUXINSTALL_BLOCK_SIZE +
			(uint64_t)index * AUXINSTALL_GPT_ENTRY_SIZE);
		if (error)
			return error;
		error = gpt_name(entry, name);
		if (error == ENOENT)
			continue;
		if (error)
			return error;
		gpt_range(entry, &start, &end);
		if (end < start || end > disk_last_lba)
			return EINVAL;
		if (!strcmp(name, "userdata")) {
			if (have_userdata)
				return EINVAL;
			userdata_start = start;
			userdata_end = end;
			have_userdata = true;
		}
		if (!strcmp(name, AUXINSTALL_ESP_PARTITION)) {
			if (have_esp || !gpt_guid_present(entry + 16))
				return EINVAL;
			memcpy(esp_guid, entry + 16, sizeof(esp_guid));
			service->esp_partition_number = index + 1;
			service->esp_start_lba = start;
			service->esp_size_lba = end - start + 1;
			have_esp = true;
		}
		candidate = target_candidate(name, label, size);
		if (candidate < 0)
			continue;
		if (present[candidate])
			return EEXIST;
		found[candidate] = (struct auxinstall_target){
			.start = start,
			.end = end,
			.index = index,
		};
		memcpy(found[candidate].guid, entry + 16, sizeof(found[candidate].guid));
		present[candidate] = true;
	}
	if (!have_userdata)
		return EPERM;
	if (present[1] && present[2]) {
		if (present[0])
			return EEXIST;
		if (slot < 0)
			return EPERM;
		choice = slot == 'a' ? 2 : 1;
		if (transaction_bound(service)) {
			/*
			 * A started transaction keeps the slot it was bound to. If the board
			 * booted that slot meanwhile, writing the other one would hit the
			 * old system, so refuse instead of following the running slot.
			 */
			if (service->journal.target_slot == slot)
				return EPERM;
			choice = service->journal.target_slot == 'a' ? 1 : 2;
		}
	} else if (present[0]) {
		bool suffixed = size >= 2 && label[size - 2] == '_' &&
			(label[size - 1] == 'a' || label[size - 1] == 'b');

		choice = 0;
		if (suffixed) {
			if (slot < 0)
				return EPERM;
			if (label[size - 1] == slot)
				return EBUSY;
			if (transaction_bound(service) && label[size - 1] != service->journal.target_slot)
				return EPERM;
		} else if (artifact->role == AUX_INSTALL_ROLE_BOOT_IMAGE) {
			return EPERM;
		}
	} else {
		return EPERM;
	}
	*target = found[choice];
	if (!gpt_guid_present(target->guid) ||
		target->end - target->start + 1 > UINT64_MAX / AUXINSTALL_BLOCK_SIZE ||
		(target->end - target->start + 1) * AUXINSTALL_BLOCK_SIZE <
		artifact->plain_size)
		return EPERM;
	if (artifact->role == AUX_INSTALL_ROLE_BOOT_IMAGE) {
		if (target->start <= userdata_end && target->end >= userdata_start)
			return EPERM;
	} else if (target->start <= userdata_end) {
		return EPERM;
	}
	{
		char path[32];
		struct stat root_info;
		struct stat partition_info;

		if (fstat(service->device_fd, &root_info) < 0)
			return errno;
		if (snprintf(path, sizeof(path), "/dev/vda%u", target->index + 1) < 0)
			return EOVERFLOW;
		if (stat(path, &partition_info) < 0)
			return errno;
		if (!S_ISBLK(partition_info.st_mode) ||
			major(partition_info.st_rdev) != major(root_info.st_rdev) ||
			partition_info.st_rdev == root_info.st_rdev)
			return ENODEV;
		error = target_partition_mounted(partition_info.st_rdev);
		if (error)
			return error;
	}
	if (have_esp)
		memcpy(service->esp_partition_guid, esp_guid,
			sizeof(service->esp_partition_guid));
	return 0;
}

static int find_target(struct auxinstall_service *service)
{
	struct aux_install_artifact artifact;
	struct auxinstall_target target;
	char identity[sizeof(service->journal.device_id)];
	struct stat info;
	int slot, error;

	error = open_device(service, &info);
	if (error)
		return error;
	error = device_identity(&info, identity, sizeof(identity));
	if (error)
		return error;
	if (transaction_bound(service) && strcmp(service->journal.device_id, identity))
		return EXDEV;
	memcpy(service->journal.device_id, identity, strlen(identity) + 1);
	slot = running_slot();
	if (slot < 0)
		return EPERM;
	if (transaction_bound(service)) {
		if (service->journal.target_slot == slot) {
			auxinstall_emit_log(service, AUX_INSTALL_LOG_ERROR,
				"the transaction target slot is the running slot");
			return EPERM;
		}
		service->active_slot = service->journal.active_slot;
		service->target_slot = service->journal.target_slot;
	} else {
		service->active_slot = (char)slot;
		service->target_slot = slot == 'a' ? 'b' : 'a';
	}
	for (size_t index = 0; index < service->manifest.artifact_count; index++) {
		if (artifact_at(&service->manifest, index, &artifact))
			return EINVAL;
		if (artifact.role != AUX_INSTALL_ROLE_BOOT_IMAGE ||
			!artifact.target_partition.size)
			continue;
		error = resolve_target(service, &artifact, slot, &target);
		if (error)
			return error;
	}
	return 0;
}

int auxinstall_open_target_partition(struct auxinstall_service *service,
	const struct aux_install_artifact *artifact, int *fd)
{
	static struct stat root_info, partition_info;
	static char path[32];
	struct auxinstall_target target;
	char identity[sizeof(service->journal.device_id)];
	int partition_fd, error;

	if (!service || !artifact || !fd)
		return EINVAL;
	error = open_device(service, &root_info);
	if (error)
		return error;
	error = device_identity(&root_info, identity, sizeof(identity));
	if (error)
		return error;
	if (!service->journal.sequence || strcmp(service->journal.device_id, identity))
		return EPERM;
	error = resolve_target(service, artifact, running_slot(), &target);
	if (error)
		return error;
	if (snprintf(path, sizeof(path), "/dev/vda%u", target.index + 1) < 0)
		return EOVERFLOW;
	partition_fd = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
	if (partition_fd < 0)
		return errno;
	if (fstat(partition_fd, &partition_info) || !S_ISBLK(partition_info.st_mode) ||
		major(partition_info.st_rdev) != major(root_info.st_rdev) ||
		partition_info.st_rdev == root_info.st_rdev) {
		error = errno ? errno : EACCES;
		close(partition_fd);
		return error;
	}
	memcpy(service->target_partition_guid, target.guid,
		sizeof(service->target_partition_guid));
	service->target_size = (target.end - target.start + 1) * AUXINSTALL_BLOCK_SIZE;
	*fd = partition_fd;
	return 0;
}

static int load_plain_hashtree(const struct auxinstall_service *service,
	const struct aux_install_artifact *artifact, uint8_t **data, size_t *size,
	struct aux_install_hashtree *tree)
{
	struct aux_install_artifact tree_artifact;
	int fd = -1, error;

	if (!service || !artifact || !data || !size || !tree)
		return EINVAL;
	*data = NULL;
	*size = 0;
	*tree = (struct aux_install_hashtree){0};
	if (!artifact->hashtree.name.data)
		return 0;
	for (size_t index = 0; index < service->manifest.artifact_count; index++) {
		if (artifact_at(&service->manifest, index, &tree_artifact))
			return EINVAL;
		if (tree_artifact.role == AUX_INSTALL_ROLE_HASH_TREE &&
			tree_artifact.name.size == artifact->hashtree.name.size &&
			!memcmp(tree_artifact.name.data, artifact->hashtree.name.data,
				tree_artifact.name.size))
			break;
		if (index + 1 == service->manifest.artifact_count)
			return ENOENT;
	}
	error = open_artifact(&tree_artifact, &fd);
	if (error)
		return error;
	*data = malloc((size_t)tree_artifact.plain_size);
	if (!*data) {
		close(fd);
		return ENOMEM;
	}
	error = read_all_fd(fd, *data, (size_t)tree_artifact.plain_size, 0);
	close(fd);
	if (error || aux_install_hashtree_open(*data,
		(size_t)tree_artifact.plain_size, artifact->plain_size,
		&artifact->hashtree, tree) != AUX_INSTALL_OK) {
		free(*data);
		*data = NULL;
		return error ? error : EBADMSG;
	}
	*size = (size_t)tree_artifact.plain_size;
	return 0;
}

static int copy_plain(struct auxinstall_service *service,
	const struct aux_install_artifact *artifact, int source, bool verify)
{
	uint8_t *plain;
	uint8_t *tree_data = NULL;
	size_t tree_size = 0;
	struct aux_install_hashtree tree;
	uint64_t offset = 0;
	int error;

	plain = malloc(AUX_INSTALL_CHUNK_SIZE);
	if (!plain)
		return ENOMEM;
	error = load_plain_hashtree(service, artifact, &tree_data, &tree_size, &tree);
	if (error)
		goto done;
	for (; offset < artifact->plain_size;) {
		uint64_t remain = artifact->plain_size - offset;
		size_t count = remain > AUX_INSTALL_CHUNK_SIZE ? AUX_INSTALL_CHUNK_SIZE :
			(size_t)remain;

		error = read_all_fd(source, plain, count, offset);
		if (error)
			break;
		/*
		 * Plain content is checked against the manifest. A chunked artifact has
		 * no plaintext digest there: the root-only auxfs child authenticates each
		 * chunk with the artifact key before it serves this mount.
		 */
		if (tree_data) {
			if (aux_install_hashtree_leaf_verify(&tree,
				offset / AUX_INSTALL_HASHTREE_LEAF_SIZE, plain,
				count) != AUX_INSTALL_OK)
				error = EBADMSG;
		} else if (artifact->encoding == AUX_INSTALL_PLAIN) {
			uint8_t expected[AUX_INSTALL_SHA256_SIZE];
			uint8_t actual[AUX_INSTALL_SHA256_SIZE];
			struct aux_install_sha256 hash;

			aux_install_sha256_init(&hash);
			aux_install_sha256_update(&hash, plain, count);
			aux_install_sha256_final(&hash, actual);
			if (!artifact->plain_chunk_count ||
				aux_install_artifact_plain_hash(artifact,
					offset / AUX_INSTALL_CHUNK_SIZE, expected) != AUX_INSTALL_OK ||
				memcmp(expected, actual, sizeof(actual)))
				error = EBADMSG;
		}
		if (error)
			break;
		if (verify) {
			int device = service->target_partition_fd >= 0 ?
				service->target_partition_fd : service->device_fd;
			uint8_t *readback = malloc(count);
			if (!readback)
				error = ENOMEM;
			else {
				error = read_all_fd(device, readback, count,
					service->target_offset + offset);
				if (!error && memcmp(plain, readback, count))
					error = EBADMSG;
				free(readback);
			}
		} else {
			int device = service->target_partition_fd >= 0 ?
				service->target_partition_fd : service->device_fd;

			if (service->target_offset > UINT64_MAX - offset ||
				pwrite(device, plain, count,
					(off_t)(service->target_offset + offset)) !=
					(ssize_t)count)
				error = errno ? errno : EIO;
		}
		if (error)
			break;
		offset += count;
		auxinstall_emit_progress(service, offset, artifact->plain_size,
			service->current_item, true);
	}
	if (!error && offset != artifact->plain_size)
		error = EIO;
	done:
	aux_install_wipe(plain, AUX_INSTALL_CHUNK_SIZE);
	free(plain);
	if (tree_data) {
		aux_install_wipe(tree_data, tree_size);
		free(tree_data);
	}
	return error;
}

int auxinstall_run_module(struct auxinstall_service *service)
{
	struct aux_install_artifact artifact = {0};
	uint8_t *module = NULL;
	unsigned module_item = 0;
	int source = -1, error;
	char detail[256];

	for (size_t index = 0; index < service->manifest.artifact_count; index++) {
		if (artifact_at(&service->manifest, index, &artifact))
			return EINVAL;
		if (artifact.role == AUX_INSTALL_ROLE_MODULE) {
			module_item = (unsigned)index;
			break;
		}
	}
	if (artifact.role != AUX_INSTALL_ROLE_MODULE || artifact.encoding != AUX_INSTALL_SEALED)
		return ENOENT;
	error = open_artifact(&artifact, &source);
	if (error)
		return error;
	module = malloc((size_t)artifact.plain_size);
	if (!module)
		error = ENOMEM;
	else {
		error = read_all_fd(source, module, (size_t)artifact.plain_size, 0);
	}
	close(source);
	if (error)
		goto out;
	service->current_item = module_item;
	error = auxinstall_run_wasm(service, module, (size_t)artifact.plain_size,
		detail, sizeof(detail));
	if (error) {
		char message[512];

		snprintf(message, sizeof(message), "wasm error=%d: %s", error,
			detail[0] ? detail : "no detail");
		auxinstall_emit_log(service, AUX_INSTALL_LOG_ERROR, message);
		if (error < AUXINSTALL_WASM_ERROR_RUNTIME ||
			error > AUXINSTALL_WASM_ERROR_LAST)
			error = error == AUX_INSTALL_HOST_E_IO ? EIO : EINVAL;
	}
out:
	if (module)
		aux_install_wipe(module, (size_t)artifact.plain_size);
	free(module);
	return error;
}

int auxinstall_write_item(struct auxinstall_service *service, unsigned item)
{
	struct aux_install_artifact artifact;
	int source = -1, error;

	if (!service || item >= service->manifest.artifact_count ||
		artifact_at(&service->manifest, item, &artifact))
		return EINVAL;
	if (service->journal.item_complete[item])
		return 0;
	if (artifact.encoding != AUX_INSTALL_CHUNKED || !artifact.target_partition.size)
		return EINVAL;
	error = auxinstall_open_target_partition(service, &artifact,
		&service->target_partition_fd);
	if (error)
		return error;
	if (artifact.plain_size > service->target_size) {
		close(service->target_partition_fd);
		service->target_partition_fd = -1;
		return EINVAL;
	}
	service->target_offset = 0;
	error = open_artifact(&artifact, &source);
	if (error)
		return error;
	error = auxinstall_journal_item(&service->journal, AUXINSTALL_JOURNAL_INTENT,
			item, AUX_INSTALL_HOST_WRITE_IMAGE);
	if (!error)
		error = copy_plain(service, &artifact, source, false);
	if (!error && fsync(service->target_partition_fd))
		error = errno;
	if (!error)
		error = auxinstall_journal_item(&service->journal, AUXINSTALL_JOURNAL_COMPLETE,
			item, AUX_INSTALL_HOST_WRITE_IMAGE);
	close(source);
	close(service->target_partition_fd);
	service->target_partition_fd = -1;
	return error;
}

int auxinstall_verify_item(struct auxinstall_service *service, unsigned item)
{
	struct aux_install_artifact artifact;
	int source = -1, error;

	if (!service || item >= service->manifest.artifact_count ||
		artifact_at(&service->manifest, item, &artifact))
		return EINVAL;
	if (service->journal.item_readback[item])
		return 0;
	error = auxinstall_open_target_partition(service, &artifact,
		&service->target_partition_fd);
	if (error)
		return error;
	service->target_offset = 0;
	error = open_artifact(&artifact, &source);
	if (error)
		return error;
	error = auxinstall_journal_item(&service->journal,
			AUXINSTALL_JOURNAL_VERIFY_INTENT, item,
			AUX_INSTALL_HOST_VERIFY_IMAGE);
	if (!error)
	error = copy_plain(service, &artifact, source, true);
	if (!error) {
		char payload[32];
		int length = snprintf(payload, sizeof(payload), "{\"item\":%u}", item);

		error = length < 0 || (size_t)length >= sizeof(payload) ? EOVERFLOW :
			auxinstall_journal_append(&service->journal,
			AUXINSTALL_JOURNAL_READBACK, payload, (size_t)length);
	}
	if (!error)
		service->journal.item_readback[item] = true;
	close(source);
	close(service->target_partition_fd);
	service->target_partition_fd = -1;
	return error;
}

int auxinstall_host_action(struct auxinstall_service *service, unsigned action,
	unsigned item)
{
	struct aux_install_host_action_context context = {
		.service = service,
		.item = item,
		.esp_dir_fd = -1,
		.target_partition_fd = -1,
		.windows_target_partition_fd = -1,
	};
	int target_fd = -1, windows_target_fd = -1, source_fd = -1;
	int error, extension;

	if (!service || service->command == AUX_INSTALL_COMMAND_PREFLIGHT)
		return AUX_INSTALL_HOST_E_POLICY;
	if (item >= service->manifest.artifact_count)
		return AUX_INSTALL_HOST_E_ARGUMENT;
	service->current_item = item;
	if (action < AUX_INSTALL_HOST_ACTION_EXTENSION_MIN ||
		!aux_install_host_action_registered(action))
		extension = AUX_INSTALL_HOST_E_UNSUPPORTED;
	else {
		error = auxinstall_prepare_host_context(service, action, item, &context,
			&target_fd, &windows_target_fd, &source_fd);
		if (error) {
			(void)auxinstall_journal_state(&service->journal,
				AUXINSTALL_TX_INTERRUPTED);
			return AUX_INSTALL_HOST_E_POLICY;
		}
		extension = aux_install_host_action_dispatch(&context, action);
		if (source_fd >= 0)
			close(source_fd);
		service->source_artifact_fd = -1;
		if (windows_target_fd >= 0 && windows_target_fd != target_fd)
			close(windows_target_fd);
		if (target_fd >= 0)
			close(target_fd);
	}
	if (extension != AUX_INSTALL_HOST_E_UNSUPPORTED) {
		if (extension != AUX_INSTALL_HOST_OK)
			(void)auxinstall_journal_state(&service->journal,
				AUXINSTALL_TX_INTERRUPTED);
		return extension;
	}
	if (action == AUX_INSTALL_HOST_WRITE_IMAGE)
		error = auxinstall_write_item(service, item);
	else if (action == AUX_INSTALL_HOST_VERIFY_IMAGE)
		error = auxinstall_verify_item(service, item);
	else
		return AUX_INSTALL_HOST_E_UNSUPPORTED;
	if (error) {
		char message[96];

		snprintf(message, sizeof(message), "action %u on item %u failed: error %d",
			action, item, error);
		(void)auxinstall_journal_state(&service->journal, AUXINSTALL_TX_INTERRUPTED);
		auxinstall_emit_log(service, AUX_INSTALL_LOG_ERROR, message);
		return AUX_INSTALL_HOST_E_IO;
	}
	return AUX_INSTALL_HOST_OK;
}

int auxinstall_preflight(struct auxinstall_service *service)
{
	unsigned target;
	struct aux_install_artifact artifact;
	int error;

	if (!service || !service->have_manifest)
		return EINVAL;
	if (service->manifest.plan.userdata_mode == AUX_INSTALL_USERDATA_SHRINK)
		return EOPNOTSUPP;
	if (target_artifact(service, &target, &artifact))
		return EINVAL;
	if (artifact.plain_size == 0 || artifact.plain_size > AUXINSTALL_GPT_ENTRIES * 1024U * 1024U)
		return EINVAL;
	error = find_target(service);
	if (error)
		return error == EPERM || error == EBUSY ? error : ENODEV;
	(void)target;
	return 0;
}

int auxinstall_run(struct auxinstall_service *service)
{
	int error;

	if (!service)
		return EINVAL;
	/* A finished transaction cannot be resumed, and an unfinished one cannot be replaced. */
	if (service->resume && auxinstall_journal_over(&service->journal))
		return EALREADY;
	if (!service->resume && service->journal.sequence &&
		!auxinstall_journal_over(&service->journal))
		return EALREADY;
	error = auxinstall_preflight(service);
	if (error)
		return error;
	if (!service->resume) {
		char install_id[37];
		char manifest_sha256[65];

		/* The last transaction is over: this one gets a journal of its own. */
		if (service->journal.sequence) {
			error = auxinstall_journal_restart(&service->journal);
			if (error)
				return error;
		}
		make_install_id(service->manifest.install_id, install_id);
		hex_encode(service->manifest_sha256, sizeof(service->manifest_sha256),
			manifest_sha256);
		error = auxinstall_journal_binding(&service->journal, install_id,
			service->manifest.version, manifest_sha256, service->active_slot,
			service->target_slot, service->journal.device_id);
		if (error)
			return error;
	}
	error = auxinstall_journal_state(&service->journal, AUXINSTALL_TX_RUNNING);
	if (error)
		return error;
	auxinstall_emit_step(service, AUX_INSTALL_STEP_PREPARE,
		AUX_INSTALL_STEP_RUNNING, 0, false);
	error = auxinstall_run_module(service);
	if (error)
		return error;
	if (auxinstall_journal_finish(&service->journal, AUXINSTALL_TX_COMPLETED,
			AUX_INSTALL_EXIT_OK) ||
		auxinstall_floor_write(service->manifest.version))
		return EIO;
	auxinstall_emit_step(service, AUX_INSTALL_STEP_COMPLETE, AUX_INSTALL_STEP_DONE, 0, false);
	return 0;
}

int auxinstall_abort(struct auxinstall_service *service)
{
	if (!service || !service->journal.sequence)
		return ENOENT;
	if (service->journal.state == AUXINSTALL_TX_COMPLETED ||
		service->journal.state == AUXINSTALL_TX_ABORTED)
		return 0;
	if (auxinstall_journal_finish(&service->journal, AUXINSTALL_TX_ABORTED,
			AUX_INSTALL_EXIT_ABORTED))
		return EIO;
	return 0;
}

int auxinstall_status_command(struct auxinstall_service *service)
{
	if (!service || !service->journal.sequence)
		return ENOENT;
	return 0;
}

int auxinstall_start_status_server(void)
{
	return 0;
}

int auxinstall_status_server_loop(void)
{
	return 0;
}
