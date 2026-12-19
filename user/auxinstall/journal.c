/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "journal.h"
#include <auxinstall/crypto-params.h>
#include <auxinstall/meta.h>
#include <auxinstall/partition.h>
#include <install/block-target.h>
#include <install/protected-partition.h>
#include <kernel/storage/block-partition.h>

#include <errno.h>
#include <fcntl.h>
#include <ipcbus.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/ioctl.h>
#include <sys/pidfd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define AUXINSTALL_HEADER_SIZE 24U

static uint16_t load16(const uint8_t *bytes)
{
	return (uint16_t)bytes[0] | (uint16_t)bytes[1] << 8;
}

static uint32_t load32(const uint8_t *bytes)
{
	return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
		(uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static uint64_t load64(const uint8_t *bytes)
{
	uint64_t value = 0;

	for (unsigned index = 0; index < 8; index++)
		value |= (uint64_t)bytes[index] << (index * 8);
	return value;
}

static uint64_t load_be64(const uint8_t *bytes)
{
	uint64_t value = 0;

	for (unsigned index = 0; index < 8; index++)
		value = (value << 8) | bytes[index];
	return value;
}

static void store16(uint8_t *bytes, uint16_t value)
{
	bytes[0] = (uint8_t)value;
	bytes[1] = (uint8_t)(value >> 8);
}

static void store32(uint8_t *bytes, uint32_t value)
{
	for (unsigned index = 0; index < 4; index++)
		bytes[index] = (uint8_t)(value >> (index * 8));
}

static void store64(uint8_t *bytes, uint64_t value)
{
	for (unsigned index = 0; index < 8; index++)
		bytes[index] = (uint8_t)(value >> (index * 8));
}

static uint32_t crc32c(const void *data, size_t size, uint32_t crc)
{
	const uint8_t *bytes = data;

	while (size--) {
		crc ^= *bytes++;
		for (unsigned bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0x82f63b78U & -(crc & 1U));
	}
	return crc;
}

static int write_all(int fd, const void *data, size_t size)
{
	const uint8_t *bytes = data;

	while (size) {
		ssize_t written = write(fd, bytes, size);

		if (written < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (!written)
			return EIO;
		bytes += written;
		size -= (size_t)written;
	}
	return 0;
}

static int read_all(int fd, void *data, size_t size, off_t offset)
{
	uint8_t *bytes = data;

	while (size) {
		ssize_t received = pread(fd, bytes, size, offset);

		if (received < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (!received)
			return EIO;
		bytes += received;
		offset += received;
		size -= (size_t)received;
	}
	return 0;
}

static const char *state_text(enum auxinstall_transaction_state state)
{
	static const char *const names[] = {
		"new", "running", "interrupted", "aborted", "completed", "failed"
	};

	return state <= AUXINSTALL_TX_FAILED ? names[state] : "failed";
}

static const char *field_find(const char *json, size_t length,
	const char *needle)
{
	size_t size = strlen(needle);

	if (size > length)
		return NULL;
	for (size_t offset = 0; offset <= length - size; offset++)
		if (!memcmp(json + offset, needle, size))
			return json + offset;
	return NULL;
}

static bool state_terminal(enum auxinstall_transaction_state state)
{
	return state == AUXINSTALL_TX_ABORTED || state == AUXINSTALL_TX_COMPLETED ||
		state == AUXINSTALL_TX_FAILED;
}

const char *auxinstall_state_name(enum auxinstall_transaction_state state)
{
	return state_text(state);
}

bool auxinstall_journal_over(const struct auxinstall_journal *journal)
{
	return journal->sequence && state_terminal(journal->state);
}

static int field_string(const char *json, size_t length, const char *name,
	char *out, size_t capacity)
{
	char needle[64];
	const char *start, *end;
	int count;

	count = snprintf(needle, sizeof(needle), "\"%s\":\"", name);
	if (count < 0 || (size_t)count >= sizeof(needle))
		return EINVAL;
	start = field_find(json, length, needle);
	if (!start)
		return EINVAL;
	start += count;
	end = memchr(start, '"', length - (size_t)(start - json));
	if (!end || (size_t)(end - start) >= capacity)
		return EINVAL;
	memcpy(out, start, (size_t)(end - start));
	out[end - start] = 0;
	return 0;
}

static int field_uint(const char *json, size_t length, const char *name,
	uint64_t *value)
{
	char needle[64];
	const char *start, *end;
	char *number_end;
	int count;

	count = snprintf(needle, sizeof(needle), "\"%s\":", name);
	if (count < 0 || (size_t)count >= sizeof(needle))
		return EINVAL;
	start = field_find(json, length, needle);
	if (!start)
		return EINVAL;
	start += count;
	end = json + length;
	*value = 0;
	number_end = (char *)start;
	while (number_end < end && *number_end >= '0' && *number_end <= '9') {
		unsigned digit = (unsigned)(*number_end - '0');

		if (*value > (UINT64_MAX - digit) / 10)
			return EINVAL;
		*value = *value * 10 + digit;
		number_end++;
	}
	if (number_end == start || number_end > end)
		return EINVAL;
	if (number_end < end && *number_end != ',' && *number_end != '}')
		return EINVAL;
	return 0;
}

static int parse_binding(struct auxinstall_journal *journal, const char *payload,
	size_t length)
{
	uint64_t version;
	char slot[2], target[2];

	if (field_string(payload, length, "install_id", journal->install_id,
			 sizeof(journal->install_id)) ||
		field_uint(payload, length, "version", &version) ||
		field_string(payload, length, "manifest_sha256", journal->manifest_sha256,
			     sizeof(journal->manifest_sha256)) ||
		field_string(payload, length, "device_id", journal->device_id,
			     sizeof(journal->device_id)))
		return EINVAL;
	journal->manifest_version = version;
	if (strlen(journal->install_id) != 36 || strlen(journal->manifest_sha256) != 64 ||
		strlen(journal->device_id) == 0)
		return EINVAL;
	if (field_string(payload, length, "active_slot", slot, sizeof(slot)) ||
		field_string(payload, length, "target_slot", target, sizeof(target)) ||
		(slot[0] != 'a' && slot[0] != 'b') ||
		(target[0] != 'a' && target[0] != 'b') || slot[0] == target[0])
		return EINVAL;
	journal->active_slot = slot[0];
	journal->target_slot = target[0];
	return 0;
}

static int item_fields(const char *payload, size_t length, unsigned *item,
	unsigned *action)
{
	uint64_t item_value, action_value;

	if (field_uint(payload, length, "item", &item_value) ||
		field_uint(payload, length, "action", &action_value) || item_value >= 128 ||
		action_value > UINT32_MAX)
		return EINVAL;
	*item = (unsigned)item_value;
	*action = (unsigned)action_value;
	return 0;
}

static int parse_record(struct auxinstall_journal *journal, uint16_t type,
	const char *payload, size_t length, uint64_t sequence)
{
	uint64_t value;
	unsigned item, action;
	char state[16];

	if (type == AUXINSTALL_JOURNAL_BINDING) {
		if (sequence != 1 || journal->sequence)
			return EUCLEAN;
		return parse_binding(journal, payload, length);
	}
	if (!journal->sequence)
		return EUCLEAN;
	switch (type) {
	case AUXINSTALL_JOURNAL_INTENT:
		if (item_fields(payload, length, &item, &action))
			return EINVAL;
		journal->item_intent[item] = true;
		journal->item_action[item] = action;
		journal->item_state[item] = 1;
		return 0;
	case AUXINSTALL_JOURNAL_COMPLETE:
		if (item_fields(payload, length, &item, &action) ||
			!journal->item_intent[item] || journal->item_action[item] != action)
			return EINVAL;
		journal->item_complete[item] = true;
		journal->item_state[item] = 2;
		return 0;
	case AUXINSTALL_JOURNAL_VERIFY_INTENT:
		if (item_fields(payload, length, &item, &action))
			return EINVAL;
		journal->item_intent[item] = true;
		journal->item_action[item] = action;
		return 0;
	case AUXINSTALL_JOURNAL_READBACK:
		if (field_uint(payload, length, "item", &value) || value >= 128)
			return EINVAL;
		journal->item_readback[value] = true;
		journal->item_state[value] = 3;
		return 0;
	case AUXINSTALL_JOURNAL_STATE:
		if (field_string(payload, length, "state", state, sizeof(state)))
			return EINVAL;
		if (!strcmp(state, "running"))
			journal->state = AUXINSTALL_TX_RUNNING;
		else if (!strcmp(state, "interrupted"))
			journal->state = AUXINSTALL_TX_INTERRUPTED;
		else if (!strcmp(state, "aborted"))
			journal->state = AUXINSTALL_TX_ABORTED;
		else if (!strcmp(state, "completed"))
			journal->state = AUXINSTALL_TX_COMPLETED;
		else if (!strcmp(state, "failed"))
			journal->state = AUXINSTALL_TX_FAILED;
		else
			return EINVAL;
		/* A terminal state carries its result, so no cut can leave one without the other. */
		if (state_terminal(journal->state)) {
			if (field_uint(payload, length, "code", &value) || value > INT32_MAX)
				return EINVAL;
			journal->result = (int)value;
		} else if (field_find(payload, length, "\"code\":")) {
			return EINVAL;
		}
		return 0;
	case AUXINSTALL_JOURNAL_EVENT:
		if (field_uint(payload, length, "seq", &value) || value != sequence)
			return EINVAL;
		journal->event_sequence = sequence;
		return 0;
	default:
		return EINVAL;
	}
}

static int recover_buffer(struct auxinstall_journal *journal, uint8_t *buffer,
	size_t size, bool repair)
{
	size_t offset = 0, complete = 0;
	uint64_t expected = 1;

	while (offset < size) {
		uint8_t *header;
		uint32_t payload_size, checksum, actual;
		uint64_t sequence;
		int error;

		if (size - offset < AUXINSTALL_HEADER_SIZE) {
			complete = offset;
			break;
		}
		header = buffer + offset;
		if (memcmp(header, "AUXJ", 4) || load16(header + 4) != 1)
			return EUCLEAN;
		payload_size = load32(header + 8);
		sequence = load64(header + 12);
		if (payload_size > size - offset - AUXINSTALL_HEADER_SIZE) {
			complete = offset;
			break;
		}
		if (payload_size > 65536 || sequence != expected)
			return EUCLEAN;
		checksum = load32(header + 20);
		actual = crc32c(header, 20, 0xffffffffU);
		actual = crc32c(header + AUXINSTALL_HEADER_SIZE,
				payload_size, actual) ^ 0xffffffffU;
		if (actual != checksum)
			return EUCLEAN;
		error = parse_record(journal, load16(header + 6),
			(const char *)header + AUXINSTALL_HEADER_SIZE, payload_size, sequence);
		if (error)
			return error;
		journal->sequence = sequence;
		expected++;
		offset += AUXINSTALL_HEADER_SIZE + payload_size;
		complete = offset;
	}
	/* Only the worker that owns the journal may cut a torn tail record. */
	if (complete < size && repair) {
		if (ftruncate(journal->fd, (off_t)complete) || fdatasync(journal->fd))
			return errno;
	}
	return 0;
}

static int load_journal(struct auxinstall_journal *journal, bool repair)
{
	struct stat info;
	uint8_t *buffer = NULL;
	int error;

	if (!journal || journal->fd < 0 || fstat(journal->fd, &info))
		return EINVAL;
	if (info.st_size < 0 || (uint64_t)info.st_size > AUXINSTALL_JOURNAL_MAX)
		return EFBIG;
	if (!info.st_size)
		return 0;
	buffer = malloc((size_t)info.st_size);
	if (!buffer)
		return ENOMEM;
	error = read_all(journal->fd, buffer, (size_t)info.st_size, 0);
	if (!error)
		error = recover_buffer(journal, buffer, (size_t)info.st_size, repair);
	free(buffer);
	return error;
}

int auxinstall_journal_recover(struct auxinstall_journal *journal)
{
	return load_journal(journal, true);
}

/* A new directory entry is only durable once the directory that holds it is synced. */
static int sync_directory(const char *path)
{
	int fd = open(path, O_RDONLY | O_DIRECTORY | O_CLOEXEC), error = 0;

	if (fd < 0)
		return errno;
	if (fsync(fd))
		error = errno;
	close(fd);
	return error;
}

static int make_state_directory(void)
{
	static const struct {
		const char *path;
		const char *parent;
		mode_t mode;
	} levels[] = {
		{"/var", "/", 0755},
		{"/var/lib", "/var", 0755},
		{AUXINSTALL_STATE_DIRECTORY, "/var/lib", 0700},
	};

	for (unsigned index = 0; index < sizeof(levels) / sizeof(levels[0]); index++) {
		int error;

		if (mkdir(levels[index].path, levels[index].mode)) {
			if (errno != EEXIST)
				return errno;
			continue;
		}
		error = sync_directory(levels[index].parent);
		if (error)
			return error;
	}
	return 0;
}

/*
 * Read the records that are complete right now without touching the file.
 * A record a worker is still appending is simply not there yet. The result
 * has no descriptor, so it cannot be appended to.
 */
int auxinstall_journal_view(struct auxinstall_journal *journal)
{
	int error;

	if (!journal)
		return EINVAL;
	*journal = (struct auxinstall_journal){.fd = -1};
	journal->fd = open(AUXINSTALL_JOURNAL_PATH, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (journal->fd < 0)
		return errno == ENOENT ? 0 : errno;
	error = load_journal(journal, false);
	close(journal->fd);
	journal->fd = -1;
	return error;
}

/*
 * Take the lock that serializes transaction changes and floor provisioning.
 * The kernel drops it when that process ends, so it also holds across a restart
 * of the service. The descriptor stays open until the process exits. Call it
 * once per process: closing any descriptor of the file releases the lock.
 */
int auxinstall_journal_lock(int *fd)
{
	struct flock lock = {.l_type = F_WRLCK, .l_whence = SEEK_SET, .l_len = 1};
	int handle, error;

	if (!fd)
		return EINVAL;
	error = make_state_directory();
	if (error)
		return error;
	handle = open(AUXINSTALL_WORKER_LOCK_PATH, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (handle < 0)
		return errno;
	if (fcntl(handle, F_SETLK, &lock)) {
		error = errno == EAGAIN || errno == EACCES ? EBUSY : errno;
		close(handle);
		return error;
	}
	*fd = handle;
	return 0;
}

int auxinstall_journal_holder(pid_t *pid)
{
	struct flock lock = {.l_type = F_WRLCK, .l_whence = SEEK_SET, .l_len = 1};
	int handle, error = 0;

	if (!pid)
		return EINVAL;
	*pid = 0;
	handle = open(AUXINSTALL_WORKER_LOCK_PATH, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (handle < 0)
		return errno == ENOENT ? 0 : errno;
	if (fcntl(handle, F_GETLK, &lock))
		error = errno;
	else if (lock.l_type != F_UNLCK)
		*pid = lock.l_pid;
	close(handle);
	return error;
}

/*
 * Ask the process that owns the transaction to stop and wait until it has. The pid
 * may be gone, or reused, by the time a signal is sent: the signal goes through a
 * pidfd, and only once the lock is seen to still belong to that pid.
 */
int auxinstall_journal_stop_holder(int timeout)
{
	struct pollfd event;
	pid_t pid = 0, owner = 0;
	int fd, error;

	error = auxinstall_journal_holder(&pid);
	if (error || pid <= 0 || pid == getpid())
		return error;
	fd = pidfd_open(pid, 0);
	if (fd < 0)
		return errno == ESRCH ? 0 : errno;
	error = auxinstall_journal_holder(&owner);
	if (error || owner != pid) {
		close(fd);
		return error;
	}
	if (pidfd_send_signal(fd, SIGTERM, NULL, 0)) {
		error = errno == ESRCH ? 0 : errno;
		close(fd);
		return error;
	}
	event = (struct pollfd){.fd = fd, .events = POLLIN};
	do {
		error = poll(&event, 1, timeout);
	} while (error < 0 && errno == EINTR);
	close(fd);
	return error < 0 ? errno : error == 0 ? ETIMEDOUT : 0;
}

int auxinstall_journal_open(struct auxinstall_journal *journal)
{
	struct stat info;
	int error;

	if (!journal)
		return EINVAL;
	*journal = (struct auxinstall_journal){.fd = -1};
	error = make_state_directory();
	if (error)
		return error;
	journal->fd = open(AUXINSTALL_JOURNAL_PATH,
		O_RDWR | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (journal->fd < 0)
		return errno;
	/* An empty journal may be new: its entry must be durable before any record follows. */
	if (fstat(journal->fd, &info))
		error = errno;
	else if (!info.st_size)
		error = sync_directory(AUXINSTALL_STATE_DIRECTORY);
	if (!error)
		error = auxinstall_journal_recover(journal);
	if (error) {
		close(journal->fd);
		journal->fd = -1;
		return error;
	}
	return 0;
}

/*
 * Start the next transaction once the last one is over. The new, empty journal is
 * made durable beside the old one and then replaces it in one rename, so a power
 * cut leaves one or the other, never a mixture. The device identity stays.
 */
int auxinstall_journal_restart(struct auxinstall_journal *journal)
{
	char device_id[sizeof(journal->device_id)];
	int fd, error;

	if (!journal || journal->fd < 0 || !auxinstall_journal_over(journal))
		return EINVAL;
	(void)unlink(AUXINSTALL_JOURNAL_NEXT_PATH);
	fd = open(AUXINSTALL_JOURNAL_NEXT_PATH,
		O_RDWR | O_CREAT | O_EXCL | O_APPEND | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
		return errno;
	if (fsync(fd) || rename(AUXINSTALL_JOURNAL_NEXT_PATH, AUXINSTALL_JOURNAL_PATH)) {
		error = errno;
		close(fd);
		(void)unlink(AUXINSTALL_JOURNAL_NEXT_PATH);
		return error;
	}
	error = sync_directory(AUXINSTALL_STATE_DIRECTORY);
	if (error) {
		close(fd);
		return error;
	}
	memcpy(device_id, journal->device_id, sizeof(device_id));
	close(journal->fd);
	*journal = (struct auxinstall_journal){.fd = fd};
	memcpy(journal->device_id, device_id, sizeof(device_id));
	return 0;
}

void auxinstall_journal_close(struct auxinstall_journal *journal)
{
	if (journal && journal->fd >= 0) {
		close(journal->fd);
		journal->fd = -1;
	}
}

int auxinstall_journal_append(struct auxinstall_journal *journal,
	uint16_t type, const char *payload, size_t length)
{
	uint8_t *record;
	uint32_t checksum;
	uint64_t sequence;
	int error;

	if (!journal || journal->fd < 0 || !payload || length > 65536 || !type)
		return EINVAL;
	sequence = journal->sequence + 1;
	/* Header and payload go out in one write, so no reader sees a header alone. */
	record = malloc(AUXINSTALL_HEADER_SIZE + length);
	if (!record)
		return ENOMEM;
	memcpy(record, "AUXJ", 4);
	store16(record + 4, 1);
	store16(record + 6, type);
	store32(record + 8, (uint32_t)length);
	store64(record + 12, sequence);
	memcpy(record + AUXINSTALL_HEADER_SIZE, payload, length);
	checksum = crc32c(record, 20, 0xffffffffU);
	checksum = crc32c(record + AUXINSTALL_HEADER_SIZE, length, checksum) ^ 0xffffffffU;
	store32(record + 20, checksum);
	error = write_all(journal->fd, record, AUXINSTALL_HEADER_SIZE + length);
	free(record);
	if (!error && fdatasync(journal->fd))
		error = errno;
	if (!error)
		journal->sequence = sequence;
	return error;
}

int auxinstall_journal_binding(struct auxinstall_journal *journal,
	const char *install_id, uint64_t manifest_version, const char *manifest_sha256,
	char active_slot, char target_slot, const char *device_id)
{
	char payload[320];
	int length, error;

	if (!journal || journal->sequence || !install_id || !manifest_sha256 ||
		!device_id || (active_slot != 'a' && active_slot != 'b') ||
		(target_slot != 'a' && target_slot != 'b') || active_slot == target_slot)
		return journal && journal->sequence ? EEXIST : EINVAL;
	length = snprintf(payload, sizeof(payload),
		"{\"install_id\":\"%s\",\"version\":%llu,"
		"\"manifest_sha256\":\"%s\",\"active_slot\":\"%c\","
		"\"target_slot\":\"%c\",\"device_id\":\"%s\"}", install_id,
		(unsigned long long)manifest_version, manifest_sha256, active_slot, target_slot,
		device_id);
	if (length < 0 || (size_t)length >= sizeof(payload))
		return EOVERFLOW;
	error = auxinstall_journal_append(journal, AUXINSTALL_JOURNAL_BINDING,
		payload, (size_t)length);
	if (error)
		return error;
	/* Keep what a later recovery would parse, so this process sees the same binding. */
	journal->manifest_version = manifest_version;
	journal->active_slot = active_slot;
	journal->target_slot = target_slot;
	snprintf(journal->install_id, sizeof(journal->install_id), "%s", install_id);
	snprintf(journal->manifest_sha256, sizeof(journal->manifest_sha256), "%s", manifest_sha256);
	return 0;
}

int auxinstall_journal_item(struct auxinstall_journal *journal, uint16_t type,
	unsigned item, unsigned action)
{
	char payload[96];
	int length;

	if (item >= 128 || (type != AUXINSTALL_JOURNAL_INTENT &&
		type != AUXINSTALL_JOURNAL_COMPLETE && type != AUXINSTALL_JOURNAL_VERIFY_INTENT))
		return EINVAL;
	length = snprintf(payload, sizeof(payload), "{\"item\":%u,\"action\":%u}",
		item, action);
	if (length < 0 || (size_t)length >= sizeof(payload))
		return EOVERFLOW;
	return auxinstall_journal_append(journal, type, payload, (size_t)length);
}

int auxinstall_journal_state(struct auxinstall_journal *journal,
	enum auxinstall_transaction_state state)
{
	char payload[48];
	int length;

	if (state < AUXINSTALL_TX_RUNNING || state > AUXINSTALL_TX_FAILED || state_terminal(state))
		return EINVAL;
	length = snprintf(payload, sizeof(payload), "{\"state\":\"%s\"}",
		state_text(state));
	if (length < 0 || (size_t)length >= sizeof(payload))
		return EOVERFLOW;
	if (auxinstall_journal_append(journal, AUXINSTALL_JOURNAL_STATE,
			payload, (size_t)length))
		return errno ? errno : EIO;
	journal->state = state;
	return 0;
}

/* End the transaction: the state and its result are one record, durable together. */
int auxinstall_journal_finish(struct auxinstall_journal *journal,
	enum auxinstall_transaction_state state, int result)
{
	char payload[64];
	int length, error;

	if (!state_terminal(state) || result < 0)
		return EINVAL;
	length = snprintf(payload, sizeof(payload), "{\"state\":\"%s\",\"code\":%d}",
		state_text(state), result);
	if (length < 0 || (size_t)length >= sizeof(payload))
		return EOVERFLOW;
	error = auxinstall_journal_append(journal, AUXINSTALL_JOURNAL_STATE,
		payload, (size_t)length);
	if (error)
		return error;
	journal->state = state;
	journal->result = result;
	return 0;
}

#define AUXINSTALL_STATMOUNT_BUFFER_SIZE 4096U
#define AUXINSTALL_META_DEVICE_PATH "/dev/block/by-name/auxos_meta"

static int verify_metadata_mount(int parent);

static int open_metadata_root(void)
{
	int parent, error;

	parent = open("/auxos_meta", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	if (parent < 0)
		return -1;
	error = verify_metadata_mount(parent);
	if (error) {
		close(parent);
		errno = error;
		return -1;
	}
	return parent;
}

static int validate_meta_directory(int directory)
{
	struct stat info;

	if (fstat(directory, &info) < 0)
		return errno;
	if (!S_ISDIR(info.st_mode) || info.st_uid != 0 || (info.st_mode & 0022))
		return EACCES;
	return 0;
}

static int open_floor_directory(void)
{
	int parent, directory, error;

	parent = open_metadata_root();
	if (parent < 0)
		return -1;
	directory = openat(parent, "auxinstall",
		O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	error = errno;
	close(parent);
	if (directory < 0) {
		errno = error;
		return -1;
	}
	error = validate_meta_directory(directory);
	if (error) {
		close(directory);
		errno = error;
		return -1;
	}
	return directory;
}

static const char *statmount_string(
	const struct statmount *mount_info, uint32_t offset
)
{
	size_t strings, available;
	const char *value;

	if (!mount_info || mount_info->size < sizeof(*mount_info) ||
	    mount_info->size > AUXINSTALL_STATMOUNT_BUFFER_SIZE)
		return NULL;
	strings = mount_info->size - sizeof(*mount_info);
	if (offset >= strings)
		return NULL;
	value = mount_info->str + offset;
	available = strings - offset;
	if (strnlen(value, available) >= available)
		return NULL;
	return value;
}

static int verify_metadata_device(dev_t mounted_device)
{
	install_block_target_info target = {0};
	ipcbus_result result = {0};
	struct stat partition_info, parent_info;
	char type_guid[INSTALL_PARTITION_GUID_TEXT_SIZE];
	char parent_path[sizeof("/dev/") + INSTALL_BLOCK_PARENT_MAX];
	char bus_path[sizeof("/kernel/block/") + INSTALL_BLOCK_PARENT_MAX];
	bool removable;
	int fd = -1, bus = -1, error = ENODEV;

	fd = open(AUXINSTALL_META_DEVICE_PATH, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno;
	if (fstat(fd, &partition_info) < 0) {
		error = errno;
		goto done;
	}
	if (!S_ISBLK(partition_info.st_mode) || partition_info.st_rdev != mounted_device ||
		ioctl(fd, INSTALL_BLOCK_QUERY, &target) < 0 ||
		target.version != INSTALL_BLOCK_QUERY_VERSION ||
		target.scheme != BLK_PARTITION_GPT ||
		!(target.flags & INSTALL_BLOCK_TARGET_HAS_PARENT) ||
		strcmp(target.label, AUX_INSTALL_AUXOS_META_PARTITION_NAME) ||
		!install_protected_partition_guid_format(target.type_guid, type_guid) ||
		strcmp(type_guid, AUX_INSTALL_AUXOS_META_PARTITION_TYPE_GUID) ||
		!target.parent[0] || strchr(target.parent, '/') ||
		strnlen(target.parent, sizeof(target.parent)) == sizeof(target.parent))
		goto done;
	/* /dev/block/by-name is the boot disk's label namespace, not by-partlabel. */
	if (snprintf(parent_path, sizeof(parent_path), "/dev/%s", target.parent) >=
			(int)sizeof(parent_path) || stat(parent_path, &parent_info) < 0 ||
		!S_ISBLK(parent_info.st_mode))
		goto done;
	bus = ipcbus_create();
	if (bus < 0) {
		error = errno;
		goto done;
	}
	if (snprintf(bus_path, sizeof(bus_path), "/kernel/block/%s", target.parent) >=
		(int)sizeof(bus_path))
		goto done;
	if (ipcbus_read_property(bus, bus_path, "Info", &result) < 0) {
		error = errno;
		goto done;
	}
	if (result.status < 0) {
		error = -result.status;
		goto done;
	}
	if (!ipcbus_view_bool(ipcbus_view_get(result.value, "removable"), &removable) ||
		!ipcbus_view_is_null(ipcbus_view_get(result.value, "parent")) || removable)
		goto done;
	error = 0;
done:
	if (bus >= 0) {
		ipcbus_result_release(bus, &result);
		ipcbus_destroy(bus);
	}
	if (fd >= 0)
		close(fd);
	return error;
}

static int verify_metadata_mount(int parent)
{
	static const uint64_t statmount_fields = STATMOUNT_SB_BASIC |
		STATMOUNT_MNT_BASIC | STATMOUNT_MNT_ROOT | STATMOUNT_MNT_POINT |
		STATMOUNT_FS_TYPE | STATMOUNT_SB_SOURCE;
	uint64_t mount_ids[32], cursor = 0;
	struct mnt_id_req request = {
		.size = MNT_ID_REQ_SIZE_VER1,
		.mnt_id = LSMT_ROOT,
	};
	struct stat parent_info;
	struct statmount *mount_info;
	int error = ENOENT;

	if (fstat(parent, &parent_info) < 0)
		return errno;
	if (!(mount_info = calloc(1, AUXINSTALL_STATMOUNT_BUFFER_SIZE)))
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
			const char *target, *root, *filesystem, *source;

			memset(mount_info, 0, AUXINSTALL_STATMOUNT_BUFFER_SIZE);
			request.mnt_id = mount_ids[index];
			request.param = statmount_fields;
			errno = 0;
			if (statmount(&request, mount_info,
				AUXINSTALL_STATMOUNT_BUFFER_SIZE, 0) < 0) {
				error = errno ?: EIO;
				goto done;
			}
			if (mount_info->size < sizeof(*mount_info) ||
			    mount_info->size > AUXINSTALL_STATMOUNT_BUFFER_SIZE ||
			    (mount_info->mask & statmount_fields) != statmount_fields) {
				error = EIO;
				goto done;
			}
			target = statmount_string(mount_info, mount_info->mnt_point);
			if (!target) {
				error = EIO;
				goto done;
			}
			if (strcmp(target, "/auxos_meta"))
				continue;
			root = statmount_string(mount_info, mount_info->mnt_root);
			filesystem = statmount_string(mount_info, mount_info->fs_type);
			source = statmount_string(mount_info, mount_info->sb_source);
			if (!root || !filesystem || !source || strcmp(root, "/") ||
			    makedev(mount_info->sb_dev_major, mount_info->sb_dev_minor) !=
				parent_info.st_dev) {
				error = ENODEV;
				goto done;
			}
			if (!strcmp(filesystem, "tmpfs") && !strcmp(source, "tmpfs")) {
#ifdef AUXINSTALL_TEST_ALLOW_TMPFS
				error = 0;
#else
				error = ENODEV;
#endif
				goto done;
			}
			if (strcmp(filesystem, "ext4") ||
				strcmp(source, AUXINSTALL_META_DEVICE_PATH)) {
				error = ENODEV;
				goto done;
			}
			error = verify_metadata_device(makedev(mount_info->sb_dev_major,
				mount_info->sb_dev_minor));
			goto done;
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

static int read_floor_at(int directory, uint64_t *value)
{
	uint8_t record[AUXINSTALL_FLOOR_SIZE], digest[AUX_INSTALL_SHA256_SIZE];
	struct stat info;
	int fd, error = 0;

	if (!value)
		return EINVAL;
	fd = openat(directory, AUX_INSTALL_META_FLOOR_NAME,
		O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return errno;
	if (fstat(fd, &info))
		error = errno;
	else if (!S_ISREG(info.st_mode) || info.st_size != sizeof(record))
		error = EINVAL;
	else
		error = read_all(fd, record, sizeof(record), 0);
	if (!error) {
		struct aux_install_sha256 sha;

		if (memcmp(record, AUXINSTALL_FLOOR_MAGIC, 8))
			error = EINVAL;
		else {
			aux_install_sha256_init(&sha);
			aux_install_sha256_update(&sha, record, 16);
			aux_install_sha256_final(&sha, digest);
			if (memcmp(digest, record + 16, sizeof(digest)))
				error = EINVAL;
			else
				*value = load_be64(record + 8);
		}
	}
	close(fd);
	return error;
}

int auxinstall_floor_read(uint64_t *value)
{
	int directory, error;

	if (!value)
		return EINVAL;
	directory = open_floor_directory();
	if (directory < 0)
		return errno;
	error = read_floor_at(directory, value);
	close(directory);
	return error;
}

static int read_floor_init_marker(int directory)
{
	uint8_t marker[sizeof(AUXINSTALL_FLOOR_INIT_MAGIC) - 1];
	struct stat info;
	int fd, error = 0;

	fd = openat(directory, AUXINSTALL_FLOOR_INIT_NAME,
		O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return errno;
	if (fstat(fd, &info) < 0)
		error = errno;
	else if (!S_ISREG(info.st_mode) || info.st_uid != 0 ||
		(info.st_mode & 0022) || info.st_size != sizeof(marker))
		error = EINVAL;
	else
		error = read_all(fd, marker, sizeof(marker), 0);
	if (!error && memcmp(marker, AUXINSTALL_FLOOR_INIT_MAGIC, sizeof(marker)))
		error = EINVAL;
	close(fd);
	return error;
}

static int write_floor_init_marker(int directory)
{
	int fd, error;

	fd = openat(directory, AUXINSTALL_FLOOR_INIT_NAME,
		O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
		return errno == EEXIST ? read_floor_init_marker(directory) : errno;
	error = write_all(fd, (const uint8_t *)AUXINSTALL_FLOOR_INIT_MAGIC,
		sizeof(AUXINSTALL_FLOOR_INIT_MAGIC) - 1);
	if (!error && fdatasync(fd))
		error = errno;
	if (close(fd) && !error)
		error = errno;
	if (!error && fsync(directory))
		error = errno;
	return error;
}

#define AUXINSTALL_DIRECTORY_BUFFER_SIZE 1024U

struct auxinstall_linux_dirent64 {
	uint64_t ino;
	int64_t offset;
	unsigned short record_length;
	unsigned char type;
	char name[];
};

_Static_assert(offsetof(struct auxinstall_linux_dirent64, name) == 19,
	"Linux directory entry name offset mismatch");

static int meta_directory_is_empty(int directory)
{
	uint8_t buffer[AUXINSTALL_DIRECTORY_BUFFER_SIZE];
	ssize_t length;
	int fd, error = 0;

	fd = openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return errno;
	while ((length = getdents64(fd, buffer, sizeof(buffer))) > 0) {
		for (size_t offset = 0; offset < (size_t)length;) {
			struct auxinstall_linux_dirent64 *entry =
				(void *)(buffer + offset);
			size_t header = offsetof(struct auxinstall_linux_dirent64, name);
			size_t name_size;

			if ((size_t)length - offset < header + 1 ||
			    entry->record_length < header + 1 ||
			    entry->record_length > (size_t)length - offset) {
				error = EIO;
				break;
			}
			name_size = entry->record_length - header;
			if (strnlen(entry->name, name_size) == name_size) {
				error = EIO;
				break;
			}
			if (strcmp(entry->name, ".") && strcmp(entry->name, "..")) {
				error = EEXIST;
				break;
			}
			offset += entry->record_length;
		}
		if (error)
			break;
	}
	if (!error && length < 0)
		error = errno;
	close(fd);
	return error;
}

static bool floor_temporary_name(const char *name)
{
	char prefix[sizeof(AUX_INSTALL_META_FLOOR_NAME) + 2];
	const char *suffix;

	if (snprintf(prefix, sizeof(prefix), ".%s.",
		AUX_INSTALL_META_FLOOR_NAME) >= (int)sizeof(prefix) ||
		strncmp(name, prefix, strlen(prefix)))
		return false;
	suffix = name + strlen(prefix);
	if (!*suffix)
		return false;
	for (const char *at = suffix; *at; at++)
		if (*at < '0' || *at > '9')
			return false;
	return true;
}

static int clear_floor_temporaries(int directory)
{
	uint8_t buffer[AUXINSTALL_DIRECTORY_BUFFER_SIZE];
	ssize_t length;
	int fd, error = 0;

	fd = openat(directory, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return errno;
	while ((length = getdents64(fd, buffer, sizeof(buffer))) > 0) {
		for (size_t offset = 0; offset < (size_t)length;) {
			struct auxinstall_linux_dirent64 *entry =
				(void *)(buffer + offset);
			size_t header = offsetof(struct auxinstall_linux_dirent64, name);
			size_t name_size;

			if ((size_t)length - offset < header + 1 ||
				entry->record_length < header + 1 ||
				entry->record_length > (size_t)length - offset) {
				error = EIO;
				break;
			}
			name_size = entry->record_length - header;
			if (strnlen(entry->name, name_size) == name_size) {
				error = EIO;
				break;
			}
			if (floor_temporary_name(entry->name) &&
				unlinkat(directory, entry->name, 0) && errno != ENOENT) {
				error = errno;
				break;
			}
			offset += entry->record_length;
		}
		if (error)
			break;
	}
	if (!error && length < 0)
		error = errno;
	close(fd);
	return error;
}

int auxinstall_floor_provision(void)
{
	uint8_t record[AUXINSTALL_FLOOR_SIZE];
	uint64_t floor;
	int parent, directory, fd, error, floor_error, marker_error;

	parent = open_metadata_root();
	if (parent < 0)
		return errno;
	directory = openat(parent, "auxinstall",
		O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	if (directory < 0 && errno == ENOENT) {
		if (mkdirat(parent, "auxinstall", 0700) && errno != EEXIST) {
			error = errno;
			close(parent);
			return error;
		}
		directory = openat(parent, "auxinstall",
			O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
	}
	close(parent);
	if (directory < 0)
		return errno;
	error = validate_meta_directory(directory);
	if (error) {
		close(directory);
		return error;
	}
	floor_error = read_floor_at(directory, &floor);
	if (floor_error && floor_error != ENOENT) {
		close(directory);
		return floor_error;
	}
	marker_error = read_floor_init_marker(directory);
	if (marker_error != ENOENT && marker_error) {
		close(directory);
		return marker_error;
	}
	if (!floor_error) {
		error = marker_error ? write_floor_init_marker(directory) : 0;
		close(directory);
		return error;
	}
	if (!marker_error) {
		close(directory);
		return EEXIST;
	}
	error = meta_directory_is_empty(directory);
	if (error) {
		close(directory);
		return error;
	}
	aux_install_version_floor_encode(record, 0);
	fd = openat(directory, AUX_INSTALL_META_FLOOR_NAME,
		O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0) {
		error = errno;
		if (error == EEXIST)
			error = read_floor_at(directory, &floor);
	} else {
		error = write_all(fd, record, sizeof(record));
		if (!error && fdatasync(fd))
			error = errno;
		if (close(fd) && !error)
			error = errno;
		if (!error && fsync(directory))
			error = errno;
		if (error)
			(void)unlinkat(directory, AUX_INSTALL_META_FLOOR_NAME, 0);
	}
	if (!error)
		error = write_floor_init_marker(directory);
	close(directory);
	return error;
}

/*
 * A transaction that completed but was cut off before the floor followed still
 * counts: raise the floor before anything new is admitted or the journal replaced.
 */
int auxinstall_floor_recover(const struct auxinstall_journal *journal)
{
	uint64_t floor;
	int error;

	if (!journal || !auxinstall_journal_over(journal) ||
		journal->state != AUXINSTALL_TX_COMPLETED || journal->result ||
		!journal->manifest_version)
		return 0;
	error = auxinstall_floor_read(&floor);
	if (error || floor >= journal->manifest_version)
		return error;
	return auxinstall_floor_write(journal->manifest_version);
}

int auxinstall_floor_write(uint64_t value)
{
	int directory, error;

	if (!value)
		return EINVAL;
	directory = open_floor_directory();
	if (directory < 0)
		return errno;
	error = clear_floor_temporaries(directory);
	if (!error)
		error = aux_install_meta_update_floor(directory, value);
	if (error < 0)
		error = -error;
	close(directory);
	return error;
}
