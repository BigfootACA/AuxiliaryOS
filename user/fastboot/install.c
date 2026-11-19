/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include "../../kernel/drivers/usb/gadget/fastboot/fastboot.h"
#include "install.h"

#ifndef BLKGETSIZE64
#define BLKGETSIZE64 _IOR(0x12, 114, size_t)
#endif
#ifndef BLKSSZGET
#define BLKSSZGET 0x1268
#endif

#define INSTALL_IO_CHUNK (64U * 1024U)
#define INSTALL_MANIFEST_LINE 256U

typedef struct install_target {
	int fd;
	uint64_t capacity;
	unsigned block;
} install_target;

typedef struct write_context {
	install_state *state;
	int fd;
	uint64_t capacity;
	unsigned block;
	install_stream_hasher *hasher;
} write_context;

typedef struct verify_context {
	int fd;
	uint64_t capacity;
} verify_context;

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

static install_partition *find_partition(install_state *state, const char *name)
{
	for (size_t i = 0; i < state->partition_count; i++)
		if (!strcmp(state->partitions[i].name, name))
			return &state->partitions[i];
	return NULL;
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
			const char *guid)
{
	install_partition *entry;
	char normalized[INSTALL_GUID_TEXT];
	bool have_guid = guid && strcmp(guid, "-");
	if (state->partition_count >= INSTALL_MAX_PARTITIONS)
		return E2BIG;
	if (!valid_name(name) || install_partition_name_protected(name) ||
	    find_partition(state, name))
		return EINVAL;
	if (have_guid && !normalize_guid(guid, normalized))
		return EINVAL;
	entry = &state->partitions[state->partition_count++];
	strcpy(entry->name, name);
	if (have_guid) {
		strcpy(entry->guid, normalized);
		entry->have_guid = true;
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

static int parse_manifest(install_state *state, FILE *file)
{
	char line[INSTALL_MANIFEST_LINE];
	int error = 0;
	while (fgets(line, sizeof(line), file)) {
		char *save = NULL, *kind, *name, *guid, *extra;
		char *comment = strchr(line, '#');
		if (comment) *comment = 0;
		kind = strtok_r(line, " \t\r\n", &save);
		if (!kind) continue;
		name = strtok_r(NULL, " \t\r\n", &save);
		guid = strtok_r(NULL, " \t\r\n", &save);
		extra = strtok_r(NULL, " \t\r\n", &save);
		if (extra) { error = EINVAL; break; }
		if (!strcmp(kind, "partition") && name && guid)
			error = manifest_add(state, name, guid);
		else if (!strcmp(kind, "deny-guid") && name && !guid)
			error = manifest_deny(state, name);
		else
			error = EINVAL;
		if (error) break;
	}
	return error;
}

static int load_manifest(install_state *state, const char *path)
{
	struct stat st;
	FILE *file;
	int error;
	if (!path || !*path) {
		state->manifest_path[0] = 0;
		return 0;
	}
	snprintf(state->manifest_path, sizeof(state->manifest_path), "%s", path);
	if ((file = fopen(path, "r")) == NULL)
		return errno == ENOENT ? 0 : errno;
	if (fstat(fileno(file), &st) || !S_ISREG(st.st_mode) ||
	    (!state->test_mode && st.st_uid != 0))
		error = EACCES;
	else
		error = parse_manifest(state, file);
	fclose(file);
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
	char path[INSTALL_PATH_MAX];
	uint64_t capacity;
	int block, error;
	memset(target, 0, sizeof(*target));
	target->fd = -1;
	if ((error = resolve_partition(state, name, path, sizeof(path))))
		return error;
	if ((target->fd = open(path, O_RDWR | O_CLOEXEC)) < 0)
		return errno;
	if (ioctl(target->fd, BLKGETSIZE64, &capacity) < 0 ||
	    ioctl(target->fd, BLKSSZGET, &block) < 0) {
		error = errno;
		goto fail;
	}
	if (!capacity || block <= 0 || (block & (block - 1))) {
		error = EINVAL;
		goto fail;
	}
	target->capacity = capacity;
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

static int target_write_block(install_target *target, uint64_t offset,
			      const uint8_t *data, size_t length)
{
	uint8_t *block_buffer = NULL;
	uint64_t first = offset - offset % target->block;
	uint64_t end = offset + length;
	int error = 0;
	if (offset % target->block == 0 && length % target->block == 0)
		return write_all_at(target->fd, data, length, offset);
	if (!(block_buffer = malloc(target->block)))
		return ENOMEM;
	for (uint64_t at = first; at < end; at += target->block) {
		size_t block_length = (size_t)target->block;
		uint64_t copy_start = at < offset ? offset : at;
		uint64_t copy_end = at + target->block < offset + length ?
			at + target->block : offset + length;
		size_t source = (size_t)(copy_start - at);
		size_t origin = (size_t)(copy_start - offset);
		size_t amount = (size_t)(copy_end - copy_start);
		if ((error = read_all_at(target->fd, block_buffer, block_length, at)))
			break;
		memcpy(block_buffer + source, data + origin, amount);
		if ((error = write_all_at(target->fd, block_buffer, block_length, at)))
			break;
	}
	free(block_buffer);
	return error;
}

static int target_emit(void *private, uint64_t offset, const uint8_t *data,
		       size_t length)
{
	write_context *context = private;
	int error;
	if (!data)
		return 0;
	if (offset > context->capacity || length > context->capacity - offset)
		return EFBIG;
	if (context->hasher) {
		int error = install_stream_hasher_update(context->hasher, data,
							 length);
		if (error)
			return -error;
	}
	if ((error = target_write_block(&(install_target) {
			.fd = context->fd, .capacity = context->capacity,
			.block = context->block,
		}, offset, data, length)))
		return error;
	return 0;
}

static int target_verify(void *private, uint64_t offset, const uint8_t *data,
			 size_t length)
{
	verify_context *context = private;
	uint8_t buffer[2048];
	if (!data)
		return 0;
	if (offset > context->capacity || length > context->capacity - offset)
		return EFBIG;
	while (length) {
		size_t part = length < sizeof(buffer) ? length : sizeof(buffer);
		int error = read_all_at(context->fd, buffer, part, offset);
		if (error)
			return error;
		if (memcmp(buffer, data, part))
			return EIO;
		data += part;
		offset += part;
		length -= part;
	}
	return 0;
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
}

static int download_begin(void *private, uint64_t size)
{
	install_state *state = private;
	char path[] = "/tmp/fastboot-image-XXXXXX";
	if (state->downloading)
		return EBUSY;
	install_drop_download(state);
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
		install_drop_download(state);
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

static int flash(void *private, const char *name)
{
	install_state *state = private;
	install_target target;
	write_context writer = { .state = state, .fd = -1 };
	verify_context verifier;
	uint64_t written = 0, verified = 0;
	install_stream_measurement measurement;
	install_stream_expectation expectation = {
		.have_sha256 = state->have_expected_image,
	};
	int error;
	if (state->have_expected_image)
		memcpy(expectation.sha256, state->expected_image,
		       sizeof(expectation.sha256));
	if (!state->downloaded || state->image_fd < 0)
		return EINVAL;
	if ((error = target_open(state, name, &target)))
		goto fail;
	writer.fd = target.fd;
	writer.capacity = target.capacity;
	writer.block = target.block;
	if (!(writer.hasher = install_stream_hasher_begin(
		      INSTALL_STREAM_DECODED_OUTPUT))) {
		error = errno;
		goto close_target;
	}
	if ((error = fastboot_image(state->image_fd, target.capacity,
				    target_emit, &writer, &written)))
		goto finish_hash;
	if ((error = -install_stream_hasher_finish(writer.hasher,
						  &measurement))) {
		writer.hasher = NULL;
		goto finish_hash;
	}
	writer.hasher = NULL;
	if (written != measurement.length)
		error = EIO;
	else if (state->have_expected_image)
		error = -install_stream_verify(INSTALL_STREAM_DECODED_OUTPUT,
					       &measurement, &expectation);
	if (error)
		goto finish_hash;
	if (fsync(target.fd) < 0) {
		error = errno;
		goto finish_hash;
	}
	if (lseek(state->image_fd, 0, SEEK_SET) < 0) {
		error = errno;
		goto finish_hash;
	}
	verifier.fd = target.fd;
	verifier.capacity = target.capacity;
	if ((error = fastboot_image(state->image_fd, target.capacity,
				    target_verify, &verifier, &verified)))
		goto finish_hash;
	if (written != verified) {
		error = EIO;
		goto finish_hash;
	}
	state->have_expected_image = false;
	state->flashes_ok++;
	state->last_error[0] = 0;
	install_drop_download(state);
	target_close(&target);
	return 0;
finish_hash:
	install_stream_hasher_abort(writer.hasher);
	writer.hasher = NULL;
close_target:
	target_close(&target);
fail:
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
	uint8_t *buffer = NULL;
	uint64_t offset = 0;
	int error;
	if (state->downloading)
		return EBUSY;
	if ((error = target_open(state, name, &target)))
		goto fail;
	if (!(buffer = calloc(1, INSTALL_IO_CHUNK))) {
		error = ENOMEM;
		goto fail;
	}
	while (offset < target.capacity) {
		size_t length = target.capacity - offset < INSTALL_IO_CHUNK ?
			(size_t)(target.capacity - offset) : INSTALL_IO_CHUNK;
		if ((error = write_all_at(target.fd, buffer, length, offset)))
			goto fail;
		offset += length;
	}
	if (fsync(target.fd) < 0) {
		error = errno;
		goto fail;
	}
	state->erases_ok++;
	state->last_error[0] = 0;
	error = 0;
out:
	free(buffer);
	target_close(&target);
	return error;
fail:
	record_error(state, "erase", error);
	state->erases_failed++;
	goto out;
}

static int reboot(void *private, const char *target)
{
	install_state *state = private;
	snprintf(state->reboot_target, sizeof(state->reboot_target), "%s",
		 target ? target : "");
	state->reboot_pending = true;
	return 0;
}

static int manifest_from_download(install_state *state)
{
	FILE *file;
	int fd, error;
	if (!state->test_mode || !state->downloaded || state->image_fd < 0)
		return ENOTSUP;
	state->partition_count = 0;
	state->deny_guid_count = 0;
	if (lseek(state->image_fd, 0, SEEK_SET) < 0)
		return errno;
	if ((fd = dup(state->image_fd)) < 0)
		return errno;
	if (!(file = fdopen(fd, "r"))) {
		error = errno;
		close(fd);
		return error;
	}
	error = parse_manifest(state, file);
	fclose(file);
	if (error)
		state->partition_count = state->deny_guid_count = 0;
	refresh_allowlist(state);
	install_drop_download(state);
	if (!error)
		state->authorize_pending = true, state->last_error[0] = 0;
	else
		record_error(state, "install-manifest", error);
	return error;
}

static int oem(void *private, const char *command, char *value, size_t length)
{
	install_state *state = private;
	char text[160], *save = NULL, *word, *argument;
	if (!value || !length)
		return EINVAL;
	value[0] = 0;
	if (strlen(command) >= sizeof(text))
		return E2BIG;
	strcpy(text, command);
	word = strtok_r(text, " \t", &save);
	argument = strtok_r(NULL, " \t", &save);
	if (!word)
		return EINVAL;
	if (!strcmp(word, "sha256")) {
		if (!parse_digest(argument, state->expected_download))
			return EINVAL;
		state->have_expected_download = true;
		return 0;
	}
	if (!strcmp(word, "image-sha256")) {
		if (!parse_digest(argument, state->expected_image))
			return EINVAL;
		state->have_expected_image = true;
		return 0;
	}
	if (!strcmp(word, "done") && !argument && state->test_mode) {
		state->done = true;
		return 0;
	}
	if (!strcmp(word, "install-manifest") && !argument)
		return manifest_from_download(state);
	if (!strcmp(word, "install-commit") && !argument) {
		if (!state->test_mode || state->downloading)
			return ENOTSUP;
		state->committed = true;
		state->last_error[0] = 0;
		return 0;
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
			 state->erases_failed, state->last_error);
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
		snprintf(value, length, "a");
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
			 state->flashes_failed + state->erases_failed);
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

int install_init(install_state *state, const char *manifest_path, bool test_mode)
{
	int error;
	if (!state)
		return EINVAL;
	memset(state, 0, sizeof(*state));
	state->image_fd = -1;
	state->test_mode = test_mode;
	if ((error = load_manifest(state, manifest_path)))
		return error;
	refresh_allowlist(state);
	state->backend = (fastboot_backend) {
		.getvar = getvar,
		.download_begin = download_begin,
		.download_data = download_data,
		.download_end = download_end,
		.flash = flash,
		.erase = erase,
		.reboot = reboot,
		.oem = oem,
		.private = state,
	};
	return 0;
}

void install_cleanup(install_state *state)
{
	if (!state) return;
	install_drop_download(state);
}

fastboot_backend *install_backend(install_state *state)
{
	return &state->backend;
}

bool install_take_reboot(install_state *state, char *target, size_t length)
{
	if (!state->reboot_pending)
		return false;
	state->reboot_pending = false;
	snprintf(target, length, "%s", state->reboot_target);
	return true;
}

int install_handle_event(install_state *state, const fastboot_bridge_event *event,
			 const char **code, const char **value)
{
	uint64_t size;
	int error = 0;
	*code = "FAIL";
	*value = "";
	if (!strcmp(event->kind, "getvar")) {
		error = getvar(state, event->text ?: "", state->bridge_value,
			       sizeof(state->bridge_value));
		if (!error) *value = state->bridge_value;
	} else if (!strcmp(event->kind, "download-begin")) {
		if (event->data_size != sizeof(size))
			error = EINVAL;
		else {
			memcpy(&size, event->data, sizeof(size));
			error = download_begin(state, size);
		}
	} else if (!strcmp(event->kind, "download-data")) {
		error = download_data(state, event->data, event->data_size);
	} else if (!strcmp(event->kind, "download-end")) {
		error = download_end(state);
	} else if (!strcmp(event->kind, "flash")) {
		error = flash(state, event->text ?: "");
	} else if (!strcmp(event->kind, "erase")) {
		error = erase(state, event->text ?: "");
	} else if (!strcmp(event->kind, "reboot")) {
		error = reboot(state, event->text ?: "");
	} else if (!strcmp(event->kind, "oem")) {
		error = oem(state, event->text ?: "", state->bridge_value,
			    sizeof(state->bridge_value));
		if (!error) *value = state->bridge_value;
	} else {
		error = EINVAL;
	}
	if (!error)
		*code = "OKAY";
	return error;
}
