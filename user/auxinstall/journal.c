/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "journal.h"
#include <auxinstall/crypto-params.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

static void store_be64(uint8_t *bytes, uint64_t value)
{
	for (unsigned index = 0; index < 8; index++)
		bytes[7 - index] = (uint8_t)(value >> (index * 8));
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
 * Take the lock that marks the one process allowed to mutate the transaction.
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

static int open_state_directory(void)
{
	int fd;

	fd = open("/var/lib/auxinstall", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	return fd;
}

int auxinstall_floor_read(uint64_t *value)
{
	uint8_t record[AUXINSTALL_FLOOR_SIZE], digest[AUX_INSTALL_SHA256_SIZE];
	int fd, error = 0;
	ssize_t size;

	if (!value)
		return EINVAL;
	*value = 0;
	fd = open(AUXINSTALL_FLOOR_PATH, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return errno == ENOENT ? 0 : errno;
	size = read(fd, record, sizeof(record));
	if (size < 0)
		error = errno;
	else if (size != (ssize_t)sizeof(record))
		error = EINVAL;
	else {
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
	uint8_t record[AUXINSTALL_FLOOR_SIZE], digest[AUX_INSTALL_SHA256_SIZE];
	char temp[sizeof(AUXINSTALL_FLOOR_PATH) + 8];
	int fd, directory, error;
	struct aux_install_sha256 sha;

	if (!value)
		return EINVAL;
	memset(record, 0, sizeof(record));
	memcpy(record, AUXINSTALL_FLOOR_MAGIC, 8);
	store_be64(record + 8, value);
	aux_install_sha256_init(&sha);
	aux_install_sha256_update(&sha, record, 16);
	aux_install_sha256_final(&sha, digest);
	memcpy(record + 16, digest, sizeof(digest));
	if (snprintf(temp, sizeof(temp), "%s.tmp", AUXINSTALL_FLOOR_PATH) < 0)
		return EOVERFLOW;
	(void)unlink(temp);
	fd = open(temp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
		return errno;
	error = write_all(fd, record, sizeof(record));
	if (!error && fdatasync(fd))
		error = errno;
	if (close(fd) && !error)
		error = errno;
	if (error) {
		(void)unlink(temp);
		return error;
	}
	if (rename(temp, AUXINSTALL_FLOOR_PATH)) {
		error = errno;
		(void)unlink(temp);
		return error;
	}
	directory = open_state_directory();
	if (directory < 0)
		return errno;
	error = fsync(directory) ? errno : 0;
	close(directory);
	return error;
}
