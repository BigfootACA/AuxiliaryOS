/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <install/block-target.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include "../../kernel/drivers/usb/gadget/fastboot/fastboot.h"
#include "install.h"

#define INSTALL_MANIFEST_LINE 256U
#define INSTALL_MANIFEST_MAX (64U * 1024U)
#define INSTALL_TMP_RESERVE (32U * 1024U * 1024U)

typedef struct install_target {
	int fd;
	uint64_t capacity;
	unsigned block;
	uint8_t unique_guid[16];
	bool have_guid;
	char label[INSTALL_NAME_MAX];
	char path[INSTALL_PATH_MAX];
} install_target;

typedef struct decode_context {
	install_state *state;
	int target_fd;
	int temp_fd;
	uint64_t limit;
	install_stream_hasher *hasher;
} decode_context;

static void record_error(install_state *state, const char *operation, int error)
{
	snprintf(state->last_error, sizeof(state->last_error), "%s: %s",
		 operation, strerror(error));
}

static bool hex_value(char c, uint8_t *value)
{
	if (c >= '0' && c <= '9') *value = (uint8_t)(c - '0');
	else if (c >= 'a' && c <= 'f') *value = (uint8_t)(c - 'a' + 10);
	else if (c >= 'A' && c <= 'F') *value = (uint8_t)(c - 'A' + 10);
	else return false;
	return true;
}

static bool parse_digest(const char *text, uint8_t digest[32])
{
	uint8_t high, low;
	if (!text || strlen(text) != 64)
		return false;
	for (size_t i = 0; i < 32; i++) {
		if (!hex_value(text[i * 2], &high) ||
		    !hex_value(text[i * 2 + 1], &low))
			return false;
		digest[i] = (uint8_t)((high << 4) | low);
	}
	return true;
}

static bool normalize_guid(const char *text, char out[INSTALL_GUID_TEXT])
{
	uint8_t guid[INSTALL_PARTITION_GUID_SIZE];
	if (!text || install_partition_guid_parse(text, guid) < 0 ||
	    install_partition_guid_format(guid, out) < 0)
		return false;
	return true;
}

static bool valid_name(const char *name)
{
	if (!name || !name[0] || strlen(name) >= INSTALL_NAME_MAX)
		return false;
	for (const char *p = name; *p; p++)
		if (*p == '/' || *p == ':' || *p == ' ' || *p == '\t' ||
		    *p == '\n' || *p == '\r')
			return false;
	return true;
}

static bool oem_split(char *text, char **word, char **argument)
{
	char *save = NULL;
	*word = strtok_r(text, " \t", &save);
	*argument = strtok_r(NULL, " \t", &save);
	return *word && !strtok_r(NULL, " \t", &save);
}

static install_partition *find_partition(install_state *state, const char *name)
{
	for (size_t i = 0; i < state->partition_count; i++)
		if (!strcmp(state->partitions[i].name, name))
			return &state->partitions[i];
	return NULL;
}

static uint64_t workspace_available(install_state *state)
{
	struct statvfs fs;
	if (state && state->have_test_workspace)
		return state->test_workspace_available;
	if (statvfs("/tmp", &fs) < 0)
		return 0;
	return (uint64_t)fs.f_bavail * fs.f_frsize;
}

static bool guid_denied(install_state *state, const char *guid)
{
	if (!guid || !guid[0])
		return false;
	for (size_t i = 0; i < state->deny_guid_count; i++)
		if (!strcasecmp(state->deny_guids[i], guid))
			return true;
	return false;
}

static int manifest_add(install_state *state, const char *name,
			const char *guid, const char *digest)
{
	install_partition *entry;
	char normalized[INSTALL_GUID_TEXT];
	uint8_t parsed[32];
	bool have_guid = guid && strcmp(guid, "-");
	if (digest && !parse_digest(digest, parsed))
		return EINVAL;
	if (state->partition_count >= INSTALL_MAX_PARTITIONS)
		return E2BIG;
	if (!have_guid || !valid_name(name) ||
	    install_partition_name_protected(name))
		return EINVAL;
	if (!normalize_guid(guid, normalized))
		return EINVAL;
	entry = find_partition(state, name);
	if (entry && strcmp(entry->guid, normalized))
		return EINVAL;
	if (!entry) {
		entry = &state->partitions[state->partition_count++];
		memset(entry, 0, sizeof(*entry));
		strcpy(entry->name, name);
		strcpy(entry->guid, normalized);
		entry->have_guid = true;
	}
	if (digest) {
		for (size_t i = 0; i < entry->digest_count; i++)
			if (!memcmp(entry->digests[i], parsed, sizeof(parsed)))
				return 0;
		if (entry->digest_count >= INSTALL_MAX_TRUSTED_DIGESTS)
			return E2BIG;
		memcpy(entry->digests[entry->digest_count++], parsed,
		       sizeof(parsed));
	}
	return 0;
}

static int manifest_deny(install_state *state, const char *guid)
{
	char normalized[INSTALL_GUID_TEXT];
	if (state->deny_guid_count >= INSTALL_MAX_DENY_GUIDS ||
	    !normalize_guid(guid, normalized))
		return EINVAL;
	strcpy(state->deny_guids[state->deny_guid_count++], normalized);
	return 0;
}

static void refresh_allowlist(install_state *state)
{
	for (size_t i = 0; i < state->partition_count; i++) {
		state->allow_names[i] = state->partitions[i].name;
		state->allow_guids[i] = state->partitions[i].have_guid ?
			state->partitions[i].guid : "";
	}
	state->allow_count = state->partition_count;
}

static void manifest_reset(install_state *state)
{
	memset(state->partitions, 0, sizeof(state->partitions));
	memset(state->deny_guids, 0, sizeof(state->deny_guids));
	memset(state->allow_names, 0, sizeof(state->allow_names));
	memset(state->allow_guids, 0, sizeof(state->allow_guids));
	state->partition_count = 0;
	state->deny_guid_count = 0;
	state->allow_count = 0;
	state->authorization_verified = false;
	state->active_slot = -1;
}

static int parse_manifest_buffer(install_state *state, const uint8_t *data,
				 size_t length)
{
	char line[INSTALL_MANIFEST_LINE];
	size_t position = 0;
	int error = 0;
	manifest_reset(state);
	while (position < length) {
		const uint8_t *start = data + position;
		const uint8_t *newline = memchr(start, '\n', length - position);
		size_t line_length = newline ? (size_t)(newline - start) :
			length - position;
		char *save = NULL, *kind, *name, *guid, *digest, *extra;
		char *comment;
		if (line_length >= sizeof(line) ||
		    memchr(start, 0, line_length)) {
			error = line_length >= sizeof(line) ? E2BIG : EINVAL;
			break;
		}
		memcpy(line, start, line_length);
		line[line_length] = 0;
		if (line_length && line[line_length - 1] == '\r')
			line[line_length - 1] = 0;
		position += line_length + (newline ? 1U : 0U);
		comment = strchr(line, '#');
		if (comment) *comment = 0;
		kind = strtok_r(line, " \t\r\n", &save);
		if (!kind) continue;
		name = strtok_r(NULL, " \t\r\n", &save);
		guid = strtok_r(NULL, " \t\r\n", &save);
		digest = strtok_r(NULL, " \t\r\n", &save);
		extra = strtok_r(NULL, " \t\r\n", &save);
		if (extra) { error = EINVAL; break; }
		if (!strcmp(kind, "partition") && name && guid)
			error = manifest_add(state, name, guid, digest);
		else if (!strcmp(kind, "deny-guid") && name && !guid)
			error = manifest_deny(state, name);
		else
			error = EINVAL;
		if (error) break;
	}
	if (error)
		manifest_reset(state);
	return error;
}

static int read_manifest_file(const char *path, uint8_t **buffer_out,
			      size_t *length_out)
{
	struct stat st;
	uint8_t *buffer;
	size_t done = 0;
	ssize_t got;
	int fd, error;
	*buffer_out = NULL;
	*length_out = 0;
	if ((fd = open(path, O_RDONLY | O_CLOEXEC)) < 0)
		return errno;
	if (fstat(fd, &st) < 0) {
		error = errno;
		close(fd);
		return error;
	}
	if (!S_ISREG(st.st_mode) || st.st_size < 0 ||
	    (uint64_t)st.st_size > INSTALL_MANIFEST_MAX) {
		error = (uint64_t)st.st_size > INSTALL_MANIFEST_MAX ?
			E2BIG : EACCES;
		close(fd);
		return error;
	}
	if (!(buffer = malloc((size_t)st.st_size + 1U))) {
		close(fd);
		return ENOMEM;
	}
	while (done < (size_t)st.st_size) {
		got = read(fd, buffer + done, (size_t)st.st_size - done);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0) {
			error = got < 0 ? errno : EIO;
			free(buffer);
			close(fd);
			return error;
		}
		done += (size_t)got;
	}
	close(fd);
	buffer[done] = 0;
	*buffer_out = buffer;
	*length_out = done;
	return 0;
}

static int load_manifest(install_state *state, const char *path)
{
	struct stat st;
	uint8_t *buffer;
	size_t length;
	int fd, error;
	manifest_reset(state);
	if (!path || !*path) {
		state->manifest_path[0] = 0;
		return 0;
	}
	snprintf(state->manifest_path, sizeof(state->manifest_path), "%s", path);
	if ((fd = open(path, O_RDONLY | O_CLOEXEC)) < 0)
		return errno == ENOENT ? 0 : errno;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) ||
	    (!state->selftest_backend && st.st_uid != 0)) {
		close(fd);
		return EACCES;
	}
	close(fd);
	if ((error = read_manifest_file(path, &buffer, &length)))
		return error;
	error = parse_manifest_buffer(state, buffer, length);
	free(buffer);
	return error;
}

static int resolve_partition(install_state *state, const char *name,
			     char *path, size_t length)
{
	install_partition *entry;
	struct stat label, uuid;
	char by_uuid[INSTALL_PATH_MAX];
	int used;
	if (!valid_name(name) || install_partition_name_protected(name))
		return EACCES;
	entry = find_partition(state, name);
	if (!entry || (entry->have_guid && guid_denied(state, entry->guid)))
		return EACCES;
	used = snprintf(path, length, "/dev/disk/by-partlabel/%s", name);
	if (used < 0 || (size_t)used >= length)
		return ENAMETOOLONG;
	if (stat(path, &label) || !S_ISBLK(label.st_mode))
		return ENODEV;
	if (entry->have_guid) {
		used = snprintf(by_uuid, sizeof(by_uuid),
				"/dev/disk/by-partuuid/%s", entry->guid);
		if (used < 0 || (size_t)used >= sizeof(by_uuid))
			return ENAMETOOLONG;
		if (stat(by_uuid, &uuid) || !S_ISBLK(uuid.st_mode) ||
		    uuid.st_rdev != label.st_rdev)
			return EACCES;
	}
	return 0;
}

static int target_open(install_state *state, const char *name,
		       install_target *target)
{
	install_partition *entry;
	install_block_target_info info;
	int block, error;
	memset(target, 0, sizeof(*target));
	target->fd = -1;
	if ((error = resolve_partition(state, name, target->path,
				       sizeof(target->path))))
		return error;
	entry = find_partition(state, name);
	if (!entry)
		return EACCES;
	strcpy(target->label, entry->name);
	if (entry->have_guid) {
		if (install_partition_guid_parse(entry->guid, target->unique_guid) < 0)
			return EACCES;
		target->have_guid = true;
	}
	if ((target->fd = open(target->path, O_RDWR | O_CLOEXEC)) < 0)
		return errno;
	if (ioctl(target->fd, INSTALL_BLOCK_QUERY, &info) < 0 ||
	    ioctl(target->fd, INSTALL_BLOCK_SSZGET, &block) < 0) {
		error = errno;
		goto fail;
	}
	if (info.version != INSTALL_BLOCK_QUERY_VERSION ||
	    !info.capacity_bytes || block <= 0 || (block & (block - 1))) {
		error = EINVAL;
		goto fail;
	}
	if (strcmp(info.label, target->label) ||
	    (target->have_guid &&
	     memcmp(info.unique_guid, target->unique_guid, 16))) {
		error = EACCES;
		goto fail;
	}
	target->capacity = info.capacity_bytes;
	target->block = (unsigned)block;
	return 0;
fail:
	close(target->fd);
	target->fd = -1;
	return error;
}

static void target_close(install_target *target)
{
	if (target->fd >= 0)
		close(target->fd);
	target->fd = -1;
}

static int write_all_at(int fd, const void *buffer, size_t length, uint64_t at)
{
	const uint8_t *cursor = buffer;
	while (length) {
		ssize_t used = pwrite(fd, cursor, length, (off_t)at);
		if (used < 0 && errno == EINTR)
			continue;
		if (used <= 0)
			return used < 0 ? errno : EIO;
		cursor += used;
		length -= (size_t)used;
		at += (uint64_t)used;
	}
	return 0;
}

static int read_all_at(int fd, void *buffer, size_t length, uint64_t at)
{
	uint8_t *cursor = buffer;
	while (length) {
		ssize_t used = pread(fd, cursor, length, (off_t)at);
		if (used < 0 && errno == EINTR)
			continue;
		if (used <= 0)
			return used < 0 ? errno : EIO;
		cursor += used;
		length -= (size_t)used;
		at += (uint64_t)used;
	}
	return 0;
}

static int decode_emit(void *private, uint64_t offset, const uint8_t *data,
		       size_t length)
{
	decode_context *context = private;
	uint8_t buffer[2048];
	if (offset > context->limit || length > context->limit - offset)
		return ENOSPC;
	if (!data) {
		while (length) {
			size_t part = length < sizeof(buffer) ? length :
				sizeof(buffer);
			int error = read_all_at(context->target_fd, buffer, part,
						offset);
			if (error)
				return error;
			if (context->hasher &&
			    (error = install_stream_hasher_update(
				     context->hasher, buffer, part)))
				return -error;
			if ((error = write_all_at(context->temp_fd, buffer, part,
						  offset)))
				return error;
			offset += part;
			length -= part;
		}
		return 0;
	}
	if (context->hasher) {
		int error = install_stream_hasher_update(context->hasher, data,
							 length);
		if (error)
			return -error;
	}
	return write_all_at(context->temp_fd, data, length, offset);
}

void install_drop_download(install_state *state)
{
	install_stream_hasher_abort(state->download_hasher);
	state->download_hasher = NULL;
	if (state->image_fd >= 0)
		close(state->image_fd);
	state->image_fd = -1;
	state->downloading = false;
	state->downloaded = false;
	state->download_size = 0;
	state->download_received = 0;
	state->staged_token = 0;
	state->staged_generation = 0;
	state->expected_image_token = 0;
	state->have_expected_image = false;
	state->have_expected_download = false;
}

void install_abort_download(install_state *state, int error)
{
	bool active;
	if (!state)
		return;
	active = state->downloading;
	install_drop_download(state);
	state->have_expected_download = false;
	state->have_expected_image = false;
	if (!active)
		return;
	record_error(state, "download", error);
	state->downloads_failed++;
}

static int download_begin(void *private, uint64_t size, uint64_t token)
{
	install_state *state = private;
	char path[] = "/tmp/fastboot-image-XXXXXX";
	uint64_t available = workspace_available(state);
	uint8_t expected[32];
	bool have_expected = state->have_expected_download;
	if (have_expected)
		memcpy(expected, state->expected_download, sizeof(expected));
	if (size > FASTBOOT_DOWNLOAD_MAX || available <= INSTALL_TMP_RESERVE ||
	    size > available - INSTALL_TMP_RESERVE)
		return ENOSPC;
	if (state->have_expected_image)
		return EBUSY;
	if (state->downloading)
		install_abort_download(state, ECANCELED);
	else
		install_drop_download(state);
	if (have_expected) {
		memcpy(state->expected_download, expected, sizeof(expected));
		state->have_expected_download = true;
	} else
		state->have_expected_download = false;
	state->staged_token = token;
	if ((state->image_fd = mkstemp(path)) < 0)
		return errno;
	unlink(path);
	state->download_size = size;
	state->downloading = true;
	if (!(state->download_hasher = install_stream_hasher_begin(
		      INSTALL_STREAM_ENCODED_SOURCE))) {
		install_drop_download(state);
		return errno;
	}
	return 0;
}

static int download_data(void *private, const void *data, size_t length)
{
	install_state *state = private;
	int error;
	if (!state->downloading || state->image_fd < 0)
		return EINVAL;
	if (length > state->download_size - state->download_received) {
		install_abort_download(state, EOVERFLOW);
		return EINVAL;
	}
	if ((error = write_all_at(state->image_fd, data, length,
				  state->download_received)))
		goto fail;
	if ((error = -install_stream_hasher_update(state->download_hasher, data,
						   length))) {
		goto fail;
	}
	state->download_received += length;
	return 0;
fail:
	install_drop_download(state);
	return error;
}

static int download_end(void *private)
{
	install_state *state = private;
	install_stream_measurement measurement;
	install_stream_expectation expectation = {
		.have_length = true,
		.length = state->download_size,
		.have_sha256 = state->have_expected_download,
	};
	install_stream_hasher *hasher = state->download_hasher;
	int error = 0;
	if (state->have_expected_download)
		memcpy(expectation.sha256, state->expected_download,
		       sizeof(expectation.sha256));
	if (!state->downloading || state->image_fd < 0 ||
	    state->download_received != state->download_size || !hasher)
		error = EINVAL;
	state->download_hasher = NULL;
	if (!error) {
		error = -install_stream_hasher_finish(hasher, &measurement);
		if (!error)
			error = -install_stream_verify(
				INSTALL_STREAM_ENCODED_SOURCE, &measurement,
				&expectation);
	} else
		install_stream_hasher_abort(hasher);
	if (state->test_download_delay_ms) {
		unsigned delay = state->test_download_delay_ms;
		state->test_download_delay_ms = 0;
		usleep(delay * 1000U);
	}
	state->have_expected_download = false;
	if (!error && lseek(state->image_fd, 0, SEEK_SET) < 0)
		error = errno;
	state->downloading = false;
	if (error) {
		record_error(state, "download", error);
		state->downloads_failed++;
		install_drop_download(state);
		return error;
	}
	state->downloaded = true;
	state->downloads_ok++;
	state->last_error[0] = 0;
	return 0;
}

static int writer_errno(install_writer_status status)
{
	return status == INSTALL_WRITER_POLICY ? EACCES :
		status == INSTALL_WRITER_BOUNDS ? EFBIG :
		status == INSTALL_WRITER_SOURCE ? EBADMSG :
		status == INSTALL_WRITER_VERIFY ? EBADMSG :
		status == INSTALL_WRITER_STORAGE ? ENOSPC : EIO;
}

static void writer_progress(void *opaque, uint64_t done, uint64_t total)
{
	install_state *state = opaque;
	(void)done;
	(void)total;
	if (state->progress)
		state->progress(state->progress_private);
}

static int trusted_digest(install_state *state, install_partition *entry,
			  uint8_t digest[32])
{
	if (!state->authorization_verified || !entry || !entry->digest_count)
		return EACCES;
	if (state->have_expected_image) {
		for (size_t i = 0; i < entry->digest_count; i++)
			if (!memcmp(entry->digests[i], state->expected_image, 32)) {
				memcpy(digest, entry->digests[i], 32);
				return 0;
			}
		return EACCES;
	}
	if (entry->digest_count != 1)
		return EACCES;
	memcpy(digest, entry->digests[0], 32);
	return 0;
}

static int flash(void *private, const char *name, uint64_t token)
{
	install_state *state = private;
	install_target target;
	install_partition *entry;
	decode_context decoder = { .state = state, .target_fd = -1, .temp_fd = -1 };
	install_partition_authorization authorization = {
		.verified = state->authorization_verified,
		.allow_labels = state->allow_names,
		.allow_label_count = state->allow_count,
		.active_slot = state->active_slot,
	};
	install_writer_options options = {0};
	install_writer_result result;
	install_stream_measurement measurement;
	install_stream_expectation expectation = {
		.have_sha256 = true,
	};
	install_writer_status status;
	uint8_t denied[INSTALL_MAX_DENY_GUIDS * INSTALL_PARTITION_GUID_SIZE];
	uint8_t expected[32];
	char temporary[] = "/tmp/fastboot-decode-XXXXXX";
	uint64_t written = 0;
	uint64_t available, space, limit, codec_budget, backup;
	bool detailed = false;
	int error = 0;
	if (!state->downloaded || state->image_fd < 0 || !token ||
	    token != state->staged_token) {
		install_drop_download(state);
		return EINVAL;
	}
	if (state->have_expected_image && state->expected_image_token != token) {
		install_drop_download(state);
		return ESTALE;
	}
	entry = find_partition(state, name);
	if ((error = trusted_digest(state, entry, expected))) {
		snprintf(state->last_error, sizeof(state->last_error),
			 "trusted-digest %s: %s", name, strerror(error));
		detailed = true;
		goto fail;
	}
	memcpy(expectation.sha256, expected, sizeof(expectation.sha256));
	if ((error = target_open(state, name, &target)))
		goto fail;
	available = workspace_available(state);
	if (available <= INSTALL_TMP_RESERVE) {
		error = ENOSPC;
		goto close_target;
	}
	codec_budget = (available - INSTALL_TMP_RESERVE) / 2;
	if (codec_budget > (128U * 1024U * 1024U))
		codec_budget = 128U * 1024U * 1024U;
	limit = available - INSTALL_TMP_RESERVE - codec_budget;
	if (available <= UINT64_MAX - state->download_size)
		space = available + state->download_size;
	else
		space = UINT64_MAX;
	if (limit > target.capacity)
		limit = target.capacity;
	if (!limit) {
		error = ENOSPC;
		goto close_target;
	}
	decoder.limit = limit;
	if ((decoder.temp_fd = mkstemp(temporary)) < 0) {
		error = errno;
		goto close_target;
	}
	unlink(temporary);
	decoder.target_fd = target.fd;
	if (!(decoder.hasher = install_stream_hasher_begin(
		      INSTALL_STREAM_DECODED_OUTPUT))) {
		error = errno;
		goto close_temp;
	}
	if ((error = fastboot_image(state->image_fd, target.capacity, limit,
				    codec_budget, decode_emit, &decoder,
				    &written))) {
		goto abort_hash;
	}
	if ((error = -install_stream_hasher_finish(decoder.hasher,
						  &measurement))) {
		decoder.hasher = NULL;
		goto close_temp;
	}
	decoder.hasher = NULL;
	if (written != measurement.length)
		error = EIO;
	else
		error = -install_stream_verify(INSTALL_STREAM_DECODED_OUTPUT,
					       &measurement, &expectation);
	if (error)
		goto close_temp;
	backup = written;
	if (backup > UINT64_MAX - (target.block - 1U))
		backup = UINT64_MAX;
	else
		backup = (backup + target.block - 1U) / target.block *
			target.block;
	if (space <= written || space - written <= backup ||
	    space - written - backup < INSTALL_TMP_RESERVE) {
		error = ENOSPC;
		goto close_temp;
	}
	if (fsync(decoder.temp_fd) < 0) {
		error = errno;
		goto close_temp;
	}
	if (state->test_flash_delay_ms) {
		unsigned delay = state->test_flash_delay_ms;
		state->test_flash_delay_ms = 0;
		usleep(delay * 1000U);
	}
	install_drop_download(state);
	options = (install_writer_options) {
		.source_fd = decoder.temp_fd,
		.target_path = target.path,
		.expected_label = target.label,
		.expected_unique_guid = target.have_guid ? target.unique_guid : NULL,
		.offset = 0,
		.have_source_length = true,
		.source_length = written,
		.have_source_sha256 = true,
		.verify_readback = true,
		.unique_guids = denied,
		.unique_guid_count = state->deny_guid_count,
		.authorization = &authorization,
		.progress = writer_progress,
		.progress_opaque = state,
	};
	if (state->have_test_writer_identity) {
		options.expected_label = target.label;
		options.expected_unique_guid = state->test_writer_guid;
	}
	memcpy(options.source_sha256, expected, sizeof(options.source_sha256));
	for (size_t i = 0; i < state->deny_guid_count; i++)
		(void)install_partition_guid_parse(state->deny_guids[i],
						   denied + i * INSTALL_PARTITION_GUID_SIZE);
	status = install_writer_run(&options, &result);
	if (status != INSTALL_WRITER_OK) {
		snprintf(state->last_error, sizeof(state->last_error),
			 "flash: %s auth=%d allow=%zu slot=%d label=%s",
			 install_writer_status_name(status),
			 state->authorization_verified, state->allow_count,
			 state->active_slot, target.label);
		detailed = true;
		error = writer_errno(status);
		goto close_temp;
	}
	state->have_expected_image = false;
	state->flashes_ok++;
	state->last_error[0] = 0;
	install_drop_download(state);
	close(decoder.temp_fd);
	target_close(&target);
	return 0;
abort_hash:
	install_stream_hasher_abort(decoder.hasher);
	decoder.hasher = NULL;
close_temp:
	close(decoder.temp_fd);
close_target:
	target_close(&target);
fail:
	if (!detailed)
		record_error(state, "flash", error);
	state->have_expected_image = false;
	state->flashes_failed++;
	install_drop_download(state);
	return error;
}

static int erase(void *private, const char *name)
{
	install_state *state = private;
	install_target target;
	install_partition_authorization authorization = {
		.verified = state->authorization_verified,
		.allow_labels = state->allow_names,
		.allow_label_count = state->allow_count,
		.active_slot = state->active_slot,
	};
	install_writer_options options = {0};
	install_writer_result result;
	install_writer_status status;
	uint8_t denied[INSTALL_MAX_DENY_GUIDS * INSTALL_PARTITION_GUID_SIZE];
	char temporary[] = "/tmp/fastboot-erase-XXXXXX";
	uint64_t available;
	int temp = -1, error = 0;
	bool detailed = false;
	if (state->downloading)
		return EBUSY;
	if (!state->authorization_verified)
		return EACCES;
	if ((error = target_open(state, name, &target)))
		goto fail;
	if (target.capacity > INT64_MAX) {
		error = EOVERFLOW;
		goto fail_target;
	}
	available = workspace_available(state);
	if (target.capacity > available ||
	    available - target.capacity < INSTALL_TMP_RESERVE) {
		error = ENOSPC;
		goto fail_target;
	}
	if ((temp = mkstemp(temporary)) < 0) {
		error = errno;
		goto fail_target;
	}
	unlink(temporary);
	if (ftruncate(temp, (off_t)target.capacity) < 0) {
		error = errno;
		goto fail_temp;
	}
	for (size_t i = 0; i < state->deny_guid_count; i++)
		(void)install_partition_guid_parse(state->deny_guids[i],
						   denied + i * INSTALL_PARTITION_GUID_SIZE);
	options = (install_writer_options) {
		.source_fd = temp,
		.target_path = target.path,
		.expected_label = target.label,
		.expected_unique_guid = target.have_guid ? target.unique_guid : NULL,
		.offset = 0,
		.have_source_length = true,
		.source_length = target.capacity,
		.verify_readback = true,
		.unique_guids = denied,
		.unique_guid_count = state->deny_guid_count,
		.authorization = &authorization,
		.progress = writer_progress,
		.progress_opaque = state,
	};
	status = install_writer_run(&options, &result);
	if (status != INSTALL_WRITER_OK) {
		snprintf(state->last_error, sizeof(state->last_error),
			 "erase: %s", install_writer_status_name(status));
		detailed = true;
		error = writer_errno(status);
		goto fail_temp;
	}
	state->erases_ok++;
	state->last_error[0] = 0;
	close(temp);
	target_close(&target);
	return 0;
fail_temp:
	close(temp);
fail_target:
	target_close(&target);
fail:
	if (!detailed)
		record_error(state, "erase", error);
	state->erases_failed++;
	return error;
}

static int reboot(void *private, const char *target)
{
	(void)private;
	(void)target;
	return ENOTSUP;
}

static int manifest_from_download(install_state *state)
{
	uint8_t *buffer = NULL;
	struct stat st;
	int error, active_slot;
	ssize_t got;
	uint64_t done = 0;
	if (!state->downloaded || state->image_fd < 0 || !state->verify_manifest) {
		install_drop_download(state);
		return ENOTSUP;
	}
	manifest_reset(state);
	if (fstat(state->image_fd, &st) < 0) {
		install_drop_download(state);
		return errno;
	}
	if (st.st_size < 0 || (uint64_t)st.st_size > INSTALL_MANIFEST_MAX) {
		install_drop_download(state);
		return E2BIG;
	}
	if (!(buffer = malloc((size_t)st.st_size + 1U))) {
		install_drop_download(state);
		return ENOMEM;
	}
	while (done < (uint64_t)st.st_size) {
		got = pread(state->image_fd, buffer + done,
			    (size_t)((uint64_t)st.st_size - done), (off_t)done);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0) {
			error = got < 0 ? errno : EIO;
			goto out;
		}
		done += (uint64_t)got;
	}
	if ((error = state->verify_manifest(state->verify_manifest_private,
					     buffer, (size_t)st.st_size,
					     &active_slot)))
		goto out;
	error = parse_manifest_buffer(state, buffer, (size_t)st.st_size);
	if (!error)
		error = install_authorize_session(state, active_slot);
	else
		manifest_reset(state);
	refresh_allowlist(state);
	install_drop_download(state);
	if (!error)
		state->authorize_pending = true, state->last_error[0] = 0;
	else
		record_error(state, "install-manifest", error);
out:
	if (error)
		install_drop_download(state);
	free(buffer);
	return error;
}

static int oem(void *private, const char *command, char *value, size_t length)
{
	install_state *state = private;
	char text[160], *word, *argument;
	if (!value || !length)
		return EINVAL;
	value[0] = 0;
	if (strlen(command) >= sizeof(text))
		return E2BIG;
	strcpy(text, command);
	if (!oem_split(text, &word, &argument))
		return EINVAL;
	if (!strcmp(word, "sha256")) {
		if (!parse_digest(argument, state->expected_download))
			return EINVAL;
		state->have_expected_download = true;
		return 0;
	}
	if (!strcmp(word, "image-sha256")) {
		if (!state->downloaded || state->staged_token == 0 ||
		    !parse_digest(argument, state->expected_image))
			return EINVAL;
		state->have_expected_image = true;
		state->expected_image_token = state->staged_token;
		return 0;
	}
	if (!strcmp(word, "test-delay") && argument && state->selftest_backend) {
		char *end;
		unsigned long delay = strtoul(argument, &end, 10);
		if (*end || delay > 60000)
			return EINVAL;
		state->test_flash_delay_ms = (unsigned)delay;
		return 0;
	}
	if (!strcmp(word, "test-download-delay") && argument &&
	    state->selftest_backend) {
		char *end;
		unsigned long delay = strtoul(argument, &end, 10);
		if (*end || delay > 60000)
			return EINVAL;
		state->test_download_delay_ms = (unsigned)delay;
		return 0;
	}
	if (!strcmp(word, "test-space") && argument && state->selftest_backend) {
		char *end;
		unsigned long long size = strtoull(argument, &end, 0);
		if (!strcmp(argument, "default")) {
			state->have_test_workspace = false;
			state->test_workspace_available = 0;
			return 0;
		}
		if (*end)
			return EINVAL;
		state->test_workspace_available = size;
		state->have_test_workspace = true;
		return 0;
	}
	if (!strcmp(word, "test-active-slot") && argument &&
	    state->selftest_backend) {
		if (!strcmp(argument, "a")) state->active_slot = 0;
		else if (!strcmp(argument, "b")) state->active_slot = 1;
		else if (!strcmp(argument, "none")) state->active_slot = -1;
		else return EINVAL;
		return 0;
	}
	if (!strcmp(word, "test-writer-guid") && argument &&
	    state->selftest_backend) {
		if (!strcmp(argument, "clear")) {
			state->have_test_writer_identity = false;
			return 0;
		}
		if (install_partition_guid_parse(argument,
						 state->test_writer_guid) < 0)
			return EINVAL;
		state->have_test_writer_identity = true;
		return 0;
	}
	if (!strcmp(word, "done") && !argument && state->selftest_control) {
		state->done = true;
		return 0;
	}
	if (!strcmp(word, "install-manifest") && !argument) {
		int error = manifest_from_download(state);
		if (error)
			record_error(state, "install-manifest", error);
		return error;
	}
	if (!strcmp(word, "install-commit") && !argument) {
		state->commit_failed++;
		record_error(state, "install-commit", ENOTSUP);
		return ENOTSUP;
	}
	if (!strcmp(word, "status") && !argument) {
		snprintf(value, length,
			 "install-state=%s\ninstall-committed=%u\n"
			 "install-flashes=%u\ninstall-failed=%u\n"
			 "install-error=%s",
			 state->downloading ? "download" :
			 state->downloaded ? "downloaded" :
			 state->committed ? "committed" : "idle",
			 state->committed, state->flashes_ok,
			 state->downloads_failed + state->flashes_failed +
			 state->erases_failed + state->commit_failed,
			 state->last_error);
		return 0;
	}
	return EINVAL;
}

static int getvar(void *private, const char *name, char *value, size_t length)
{
	install_state *state = private;
	install_target target;
	char prefix[] = "partition-size:";
	char part[INSTALL_NAME_MAX];
	int used, error;
	if (!strcmp(name, "version") || !strcmp(name, "version-bootloader")) {
		snprintf(value, length, "0.4");
		return 0;
	}
	if (!strcmp(name, "product") || !strcmp(name, "serialno")) {
		snprintf(value, length, "aux");
		return 0;
	}
	if (!strcmp(name, "max-download-size")) {
		snprintf(value, length, "0x10000000");
		return 0;
	}
	if (!strcmp(name, "current-slot")) {
		if (state->active_slot < 0 || state->active_slot > 1)
			return ENOENT;
		snprintf(value, length, "%c", state->active_slot ? 'b' : 'a');
		return 0;
	}
	if (!strcmp(name, "slot-count")) {
		snprintf(value, length, "1");
		return 0;
	}
	if (!strcmp(name, "install-state")) {
		snprintf(value, length, "%s",
			 state->downloading ? "download" :
			 state->downloaded ? "downloaded" :
			 state->committed ? "committed" : "idle");
		return 0;
	}
	if (!strcmp(name, "install-committed")) {
		snprintf(value, length, "%u", state->committed);
		return 0;
	}
	if (!strcmp(name, "install-flashes")) {
		snprintf(value, length, "%u", state->flashes_ok);
		return 0;
	}
	if (!strcmp(name, "install-failed")) {
		snprintf(value, length, "%u", state->downloads_failed +
			 state->flashes_failed + state->erases_failed +
			 state->commit_failed);
		return 0;
	}
	if (!strcmp(name, "install-error")) {
		snprintf(value, length, "%s", state->last_error);
		return 0;
	}
	if (!strncmp(name, prefix, sizeof(prefix) - 1)) {
		snprintf(part, sizeof(part), "%s", name + sizeof(prefix) - 1);
		if ((error = target_open(state, part, &target)))
			return error;
		used = snprintf(value, length, "0x%llx",
				(unsigned long long)target.capacity);
		target_close(&target);
		return used < 0 || (size_t)used >= length ? EOVERFLOW : 0;
	}
	if (!strncmp(name, "partition-type:", 15)) {
		snprintf(part, sizeof(part), "%s", name + 15);
		if (!find_partition(state, part) ||
		    install_partition_name_protected(part))
			return ENOENT;
		snprintf(value, length, "raw");
		return 0;
	}
	if (!strncmp(name, "has-slot:", 9) || !strncmp(name, "is-logical:", 11)) {
		const char *part = name + (name[0] == 'h' ? 9 : 11);
		if (!find_partition(state, part))
			return ENOENT;
		snprintf(value, length, "no");
		return 0;
	}
	return ENOENT;
}

int install_init(install_state *state, const char *manifest_path,
		 bool selftest_backend,
		 bool selftest_control)
{
	int error;
	if (!state)
		return EINVAL;
	memset(state, 0, sizeof(*state));
	state->image_fd = -1;
	state->selftest_backend = selftest_backend;
	state->selftest_control = selftest_control;
	state->active_slot = -1;
	if ((error = load_manifest(state, manifest_path)))
		return error;
	refresh_allowlist(state);
	return 0;
}

int install_authorize_session(install_state *state, int active_slot)
{
	if (!state || active_slot < 0 || active_slot > 1)
		return EINVAL;
	state->authorization_verified = true;
	state->active_slot = active_slot;
	return 0;
}

void install_reset_session(install_state *state)
{
	if (!state)
		return;
	install_drop_download(state);
	manifest_reset(state);
	state->authorize_pending = false;
	state->committed = false;
	state->last_error[0] = 0;
}

void install_cleanup(install_state *state)
{
	if (!state) return;
	install_drop_download(state);
}

static bool staged_event_valid(const install_state *state,
			       const fastboot_bridge_event *event)
{
	return state->staged_token && event->token == state->staged_token &&
		event->generation == state->staged_generation;
}

int install_handle_event(install_state *state, const fastboot_bridge_event *event,
			 const char **value)
{
	uint64_t size;
	int error = 0;
	*value = "";
	if (!strcmp(event->kind, "getvar")) {
		error = getvar(state, event->text ?: "", state->event_value,
			       sizeof(state->event_value));
		if (!error) *value = state->event_value;
	} else if (!strcmp(event->kind, "download-begin")) {
		if (state->downloading || state->downloaded || state->staged_token) {
			error = EBUSY;
		} else if (event->data_size != sizeof(size) || !event->token) {
			error = EINVAL;
		} else {
			memcpy(&size, event->data, sizeof(size));
			if (event->size != size)
				error = EINVAL;
			else {
				error = download_begin(state, size, event->token);
				if (!error)
					state->staged_generation =
						event->generation;
				else {
					install_drop_download(state);
					state->staged_generation = 0;
				}
			}
		}
	} else if (!strcmp(event->kind, "download-data")) {
		if (!staged_event_valid(state, event))
			error = ESTALE;
		else if (event->size != event->data_size)
			error = EINVAL;
		else
			error = download_data(state, event->data, event->data_size);
	} else if (!strcmp(event->kind, "download-end")) {
		error = staged_event_valid(state, event) ?
			download_end(state) : ESTALE;
	} else if (!strcmp(event->kind, "download-abort")) {
		if (staged_event_valid(state, event) ||
		    (!event->token && state->staged_generation &&
		     event->generation == state->staged_generation))
			install_abort_download(state, ECANCELED);
		else
			error = ESTALE;
	} else if (!strcmp(event->kind, "flash")) {
		error = staged_event_valid(state, event) ?
			flash(state, event->text ?: "", event->token) : ESTALE;
	} else if (!strcmp(event->kind, "erase")) {
		error = erase(state, event->text ?: "");
	} else if (!strcmp(event->kind, "reboot")) {
		error = reboot(state, event->text ?: "");
	} else if (!strcmp(event->kind, "oem")) {
		char text[160], *word, *argument;
		bool manifest, image_sha;
		if (snprintf(text, sizeof(text), "%s", event->text ?: "") >=
		    (int)sizeof(text) || !oem_split(text, &word, &argument))
			error = EINVAL;
		else {
			manifest = !strcmp(word, "install-manifest") && !argument;
			image_sha = !strcmp(word, "image-sha256") && argument;
			if ((manifest || image_sha) &&
			    !staged_event_valid(state, event)) {
				error = ESTALE;
			} else {
				error = oem(state, event->text ?: "",
					    state->event_value,
					    sizeof(state->event_value));
				if (error && (manifest || image_sha))
					install_abort_download(state, error);
			}
		}
		if (!error) *value = state->event_value;
	} else {
		error = EINVAL;
	}
	return error;
}
