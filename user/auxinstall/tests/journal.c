// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../journal.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <auxinstall/meta.h>
#include <auxinstall/manifest.h>

#define TEST_INSTALL_ID "00112233-4455-6677-8899-aabbccddeeff"
#define TEST_SHA256 "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"

static unsigned int checks;
static unsigned int failures;

static void check(int condition, const char *name)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL auxinstall journal: %s\n", name);
	}
}

static int make_directory(const char *path)
{
	return mkdir(path, 0700) == 0 || errno == EEXIST;
}

static uint32_t crc32c(const uint8_t *bytes, size_t size, uint32_t crc)
{
	while (size--) {
		crc ^= *bytes++;
		for (unsigned bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0x82f63b78U & -(crc & 1U));
	}
	return crc;
}

static void put_le(uint8_t *bytes, uint64_t value, unsigned size)
{
	for (unsigned index = 0; index < size; index++)
		bytes[index] = (uint8_t)(value >> (index * 8));
}

static off_t journal_size(void)
{
	struct stat info;

	return stat(AUXINSTALL_JOURNAL_PATH, &info) ? -1 : info.st_size;
}

static size_t make_record(uint8_t *record, uint16_t type, uint64_t sequence, const char *payload)
{
	size_t size = strlen(payload);

	memcpy(record, "AUXJ", 4);
	put_le(record + 4, 1, 2);
	put_le(record + 6, type, 2);
	put_le(record + 8, size, 4);
	put_le(record + 12, sequence, 8);
	memcpy(record + 24, payload, size);
	put_le(record + 20, crc32c(record + 24, size, crc32c(record, 20, 0xffffffffU)) ^ 0xffffffffU, 4);
	return 24 + size;
}

static int write_journal(const uint8_t *bytes, size_t size)
{
	int fd = open(AUXINSTALL_JOURNAL_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	ssize_t written = fd < 0 ? -1 : write(fd, bytes, size);

	if (fd >= 0)
		close(fd);
	return written == (ssize_t)size;
}

static int start_journal(struct auxinstall_journal *journal)
{
	(void)unlink(AUXINSTALL_JOURNAL_PATH);
	return !auxinstall_journal_open(journal) &&
		!auxinstall_journal_binding(journal, TEST_INSTALL_ID, 1, TEST_SHA256, 'a', 'b', "vda:254:0") &&
		!auxinstall_journal_state(journal, AUXINSTALL_TX_RUNNING);
}

static void test_floor(void)
{
	static const char *const stale_temporary[] = {
		".version-floor.1", ".version-floor.27"
	};
	uint64_t floor = 0;
	int fd, directory, error;

	(void)unlink(AUXINSTALL_FLOOR_PATH);
	(void)unlink(AUXINSTALL_FLOOR_PATH ".tmp");
	(void)unlink(AUXINSTALL_FLOOR_INIT_PATH);
	if (mkdir("/auxos_meta", 0755) && errno != EEXIST) {
		check(false, "create the metadata mount point");
		return;
	}
	check(auxinstall_floor_provision() == ENOENT,
		"an unmounted metadata directory cannot be provisioned");
	check(access(AUXINSTALL_FLOOR_PATH, F_OK) < 0 && errno == ENOENT &&
		access(AUXINSTALL_FLOOR_INIT_PATH, F_OK) < 0 && errno == ENOENT,
		"an absent metadata partition creates neither the floor nor its marker");
	if (mount("tmpfs", "/auxos_meta", "tmpfs", 0, NULL)) {
		check(false, "mount isolated metadata for floor tests");
		(void)rmdir("/auxos_meta");
		return;
	}
	error = auxinstall_floor_read(&floor);
	check(error == ENOENT, "a missing version floor is rejected");
	check(!auxinstall_floor_provision() && !auxinstall_floor_read(&floor) && !floor,
		"the trusted service provisions a zero floor on first install");
	directory = open("/auxos_meta/auxinstall", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	check(directory >= 0, "open the provisioned floor directory");
	for (size_t index = 0; index < sizeof(stale_temporary) /
		sizeof(*stale_temporary); index++) {
		fd = directory < 0 ? -1 : openat(directory, stale_temporary[index],
			O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		check(fd >= 0, "leave a library temporary floor behind");
		if (fd >= 0)
			close(fd);
	}
	if (directory >= 0)
		close(directory);
	error = auxinstall_floor_write(7);
	if (error)
		printf("auxinstall journal: floor write failed with error %d\n", error);
	check(!error, "the next change recovers a stale library temporary floor");
	check(!auxinstall_floor_read(&floor) && floor == 7, "the new floor is durable");
	check(!auxinstall_floor_write(9) && !auxinstall_floor_read(&floor) && floor == 9,
		"the floor can rise again");
	check(!auxinstall_floor_provision() && !auxinstall_floor_read(&floor) && floor == 9,
		"first-install provisioning never lowers an existing floor");
	for (size_t index = 0; index < sizeof(stale_temporary) /
		sizeof(*stale_temporary); index++) {
		char path[128];

		snprintf(path, sizeof(path), "/auxos_meta/auxinstall/%s",
			stale_temporary[index]);
		errno = 0;
		check(access(path, F_OK) < 0 && errno == ENOENT,
			"stale library temporary floors are cleared");
	}
	(void)unlink(AUXINSTALL_FLOOR_PATH);
	error = auxinstall_floor_provision();
	check(error == EEXIST && auxinstall_floor_read(&floor) == ENOENT,
		"a deleted version floor is not re-provisioned as zero");
	(void)unlink(AUXINSTALL_FLOOR_PATH);
	fd = open(AUXINSTALL_FLOOR_PATH, O_WRONLY | O_CREAT | O_EXCL, 0600);
	check(fd >= 0, "create a damaged version floor record");
	if (fd >= 0) {
		uint8_t damaged[AUXINSTALL_FLOOR_SIZE] = {0};
		ssize_t written = write(fd, damaged, sizeof(damaged));

		close(fd);
		check(written == (ssize_t)sizeof(damaged),
			"write the damaged version floor record");
	}
	check(auxinstall_floor_provision() == EINVAL &&
		auxinstall_floor_read(&floor) == EINVAL,
		"a damaged version floor remains fail-closed and is not reset to zero");
	(void)unlink(AUXINSTALL_FLOOR_PATH);
	(void)unlink(AUXINSTALL_FLOOR_INIT_PATH);
}

static void test_metadata_floor(void)
{
	uint8_t record[AUX_INSTALL_VERSION_FLOOR_SIZE];
	uint64_t floor = 0;
	int directory;

	if (mkdir("/tmp/auxinstall-meta-selftest", 0700) && errno != EEXIST) {
		check(false, "create metadata test directory");
		return;
	}
	directory = open("/tmp/auxinstall-meta-selftest", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	check(directory >= 0, "open metadata test directory");
	if (directory < 0)
		return;
	unlinkat(directory, AUX_INSTALL_META_FLOOR_NAME, 0);
	check(aux_install_meta_update_floor(directory, 1) == -ENOENT,
		"metadata floor update refuses an unprovisioned directory");
	aux_install_version_floor_encode(record, 0);
	check(!aux_install_meta_write(directory, AUX_INSTALL_META_FLOOR_NAME,
			record, sizeof(record)) &&
	      !aux_install_meta_update_floor(directory, 7) &&
	      !aux_install_meta_read_floor(directory, &floor) && floor == 7,
		"metadata floor update advances a provisioned record");
	check(aux_install_meta_update_floor(directory, 6) == AUX_INSTALL_E_ROLLBACK &&
	      !aux_install_meta_read_floor(directory, &floor) && floor == 7,
		"metadata floor update never lowers the record");
	close(directory);
}

/* A status reader must not repair a record that a worker is still appending. */
static void test_view(void)
{
	static const char payload[] = "{\"state\":\"interrupted\"}";
	struct auxinstall_journal journal, view;
	uint8_t record[24 + sizeof(payload) - 1];
	off_t size;
	int fd;

	/* The record the worker is about to append, as a header and a payload. */
	make_record(record, AUXINSTALL_JOURNAL_STATE, 3, payload);

	(void)unlink(AUXINSTALL_JOURNAL_PATH);
	check(!auxinstall_journal_view(&view) && !view.sequence && view.fd < 0,
		"a missing journal reads as empty without being created");
	check(access(AUXINSTALL_JOURNAL_PATH, F_OK) < 0, "viewing does not create the journal");
	check(!auxinstall_journal_open(&journal) &&
		!auxinstall_journal_binding(&journal, TEST_INSTALL_ID, 1, TEST_SHA256, 'a', 'b',
			"vda:254:0") &&
		!auxinstall_journal_state(&journal, AUXINSTALL_TX_RUNNING), "write the first records");
	check(journal.active_slot == 'a' && journal.target_slot == 'b' &&
		!strcmp(journal.install_id, TEST_INSTALL_ID),
		"the writer sees the binding it recorded");
	auxinstall_journal_close(&journal);
	fd = open(AUXINSTALL_JOURNAL_PATH, O_WRONLY | O_APPEND);
	check(fd >= 0 && write(fd, record, 24) == 24, "a worker has written a header only");
	size = journal_size();
	check(!auxinstall_journal_view(&view) && view.sequence == 2 &&
		view.state == AUXINSTALL_TX_RUNNING, "the view shows the complete records");
	check(journal_size() == size, "the view leaves the pending record alone");
	check(fd >= 0 && write(fd, record + 24, sizeof(payload) - 1) == (ssize_t)sizeof(payload) - 1,
		"the worker finishes its record");
	if (fd >= 0)
		close(fd);
	check(!auxinstall_journal_view(&view) && view.sequence == 3 &&
		view.state == AUXINSTALL_TX_INTERRUPTED, "the finished record is valid");
	check(!auxinstall_journal_open(&journal) && journal.sequence == 3,
		"the owner finds the whole journal intact");
	check(auxinstall_journal_append(&view, AUXINSTALL_JOURNAL_STATE, payload, 1) == EINVAL,
		"a view cannot be appended to");
	auxinstall_journal_close(&journal);
	(void)unlink(AUXINSTALL_JOURNAL_PATH);
}

/* A terminal state and its result are one record: no cut shows one without the other. */
static void test_terminal(void)
{
	static const char *const malformed[] = {
		"{\"state\":\"aborted\"}",
		"{\"state\":\"running\",\"code\":3}",
	};
	struct auxinstall_journal journal, view;
	off_t before, full;
	uint8_t *bytes;
	unsigned bad = 0;
	int fd;

	check(start_journal(&journal), "write the records of a running transaction");
	check(auxinstall_journal_state(&journal, AUXINSTALL_TX_ABORTED) == EINVAL &&
		auxinstall_journal_finish(&journal, AUXINSTALL_TX_RUNNING, 0) == EINVAL &&
		auxinstall_journal_finish(&journal, AUXINSTALL_TX_ABORTED, -1) == EINVAL,
		"a terminal state is only written together with its result");
	before = journal_size();
	check(!auxinstall_journal_finish(&journal, AUXINSTALL_TX_ABORTED, 11) &&
		journal.state == AUXINSTALL_TX_ABORTED && journal.result == 11, "abort the transaction");
	full = journal_size();
	auxinstall_journal_close(&journal);
	check(before > 0 && full > before && journal_size() == full, "the abort is one record");
	bytes = malloc((size_t)full);
	fd = open(AUXINSTALL_JOURNAL_PATH, O_RDONLY);
	check(bytes && fd >= 0 && read(fd, bytes, (size_t)full) == full, "read the journal back");
	if (fd >= 0)
		close(fd);
	if (!bytes)
		return;
	for (off_t cut = before; cut < full; cut++) {
		if (!write_journal(bytes, (size_t)cut) || auxinstall_journal_view(&view) ||
			view.sequence != 2 || view.state != AUXINSTALL_TX_RUNNING || view.result)
			bad++;
	}
	check(!bad, "no cut of the final record shows a terminal state or a result");
	check(write_journal(bytes, (size_t)full) && !auxinstall_journal_view(&view) &&
		view.sequence == 3 && view.state == AUXINSTALL_TX_ABORTED && view.result == 11,
		"the whole record shows the terminal state with its result");
	free(bytes);
	for (unsigned index = 0; index < sizeof(malformed) / sizeof(malformed[0]); index++) {
		check(start_journal(&journal) &&
			!auxinstall_journal_append(&journal, AUXINSTALL_JOURNAL_STATE, malformed[index],
				strlen(malformed[index])), "append a malformed state record");
		auxinstall_journal_close(&journal);
		check(auxinstall_journal_view(&view) == EINVAL,
			"a terminal state lacking its result, or a result on another state, is refused");
	}
	check(start_journal(&journal) &&
		!auxinstall_journal_append(&journal, AUXINSTALL_JOURNAL_RETIRED_RESULT, "{\"code\":0}", 10),
		"append the retired result record");
	auxinstall_journal_close(&journal);
	check(auxinstall_journal_view(&view) == EINVAL, "the retired result record is refused");
	(void)unlink(AUXINSTALL_JOURNAL_PATH);
}

/* The next transaction gets a journal of its own once the last one is over. */
static void test_restart(void)
{
	struct auxinstall_journal journal, view;
	int fd;

	check(start_journal(&journal), "write the records of a running transaction");
	memcpy(journal.device_id, "vda:254:0", sizeof("vda:254:0"));
	check(auxinstall_journal_restart(&journal) == EINVAL, "an unfinished transaction keeps its journal");
	check(!auxinstall_journal_finish(&journal, AUXINSTALL_TX_COMPLETED, 0) &&
		auxinstall_journal_over(&journal), "complete the transaction");
	fd = open(AUXINSTALL_JOURNAL_NEXT_PATH, O_WRONLY | O_CREAT | O_TRUNC, 0600);
	check(fd >= 0 && write(fd, "stale", 5) == 5, "leave a stale next journal behind");
	if (fd >= 0)
		close(fd);
	check(!auxinstall_journal_restart(&journal) && journal.fd >= 0 && !journal.sequence &&
		journal.state == AUXINSTALL_TX_NEW && !strcmp(journal.device_id, "vda:254:0"),
		"a finished transaction makes room for the next one");
	check(journal_size() == 0 && access(AUXINSTALL_JOURNAL_NEXT_PATH, F_OK) < 0,
		"the new journal is empty and nothing is left beside it");
	check(!auxinstall_journal_binding(&journal, TEST_INSTALL_ID, 2, TEST_SHA256, 'a', 'b', "vda:254:0") &&
		!auxinstall_journal_state(&journal, AUXINSTALL_TX_RUNNING) &&
		!auxinstall_journal_finish(&journal, AUXINSTALL_TX_ABORTED, 11), "the next transaction begins");
	auxinstall_journal_close(&journal);
	check(!auxinstall_journal_view(&view) && view.sequence == 3 && view.manifest_version == 2 &&
		view.state == AUXINSTALL_TX_ABORTED, "its records start over at the first sequence number");
	check(!auxinstall_journal_open(&journal) && !auxinstall_journal_restart(&journal),
		"an aborted transaction makes room too");
	auxinstall_journal_close(&journal);
	(void)unlink(AUXINSTALL_JOURNAL_PATH);
}

/* A completed transaction raises the floor even when it was cut off before doing so itself. */
static void test_recover(void)
{
	struct auxinstall_journal journal, view;
	uint64_t floor = 0;

	(void)unlink(AUXINSTALL_FLOOR_PATH);
	(void)unlink(AUXINSTALL_FLOOR_INIT_PATH);
	(void)unlink(AUXINSTALL_JOURNAL_PATH);
	check(!auxinstall_journal_open(&journal) &&
		!auxinstall_journal_binding(&journal, TEST_INSTALL_ID, 5, TEST_SHA256, 'a', 'b', "vda:254:0") &&
		!auxinstall_journal_state(&journal, AUXINSTALL_TX_RUNNING), "start a transaction at version 5");
	auxinstall_journal_close(&journal);
	check(!auxinstall_journal_view(&view) && !auxinstall_floor_recover(&view) &&
		auxinstall_floor_read(&floor) == ENOENT,
		"an unfinished transaction leaves the missing floor rejected");
	check(!auxinstall_floor_provision() && !auxinstall_floor_read(&floor) && !floor,
		"the recovery test provisions its isolated initial floor");
	check(!auxinstall_journal_open(&journal) &&
		!auxinstall_journal_finish(&journal, AUXINSTALL_TX_COMPLETED, 0), "complete it");
	auxinstall_journal_close(&journal);
	check(!auxinstall_floor_write(3) && !auxinstall_journal_view(&view) &&
		!auxinstall_floor_recover(&view) && !auxinstall_floor_read(&floor) && floor == 5,
		"the cut-off floor is raised to the completed version");
	check(!auxinstall_floor_write(9) && !auxinstall_floor_recover(&view) &&
		!auxinstall_floor_read(&floor) && floor == 9, "a higher floor is never lowered");
	check(!auxinstall_journal_open(&journal) && !auxinstall_journal_restart(&journal) &&
		!auxinstall_journal_binding(&journal, TEST_INSTALL_ID, 12, TEST_SHA256, 'a', 'b', "vda:254:0") &&
		!auxinstall_journal_finish(&journal, AUXINSTALL_TX_ABORTED, 11), "abort a later transaction");
	auxinstall_journal_close(&journal);
	check(!auxinstall_journal_view(&view) && !auxinstall_floor_recover(&view) &&
		!auxinstall_floor_read(&floor) && floor == 9, "an aborted transaction leaves the floor alone");
	(void)unlink(AUXINSTALL_FLOOR_PATH);
	(void)unlink(AUXINSTALL_FLOOR_INIT_PATH);
	(void)unlink(AUXINSTALL_JOURNAL_PATH);
}

/* A new journal is only used once the directory entry that names it can be made durable. */
static void test_create(void)
{
	struct rlimit limit, tight;
	struct auxinstall_journal journal;
	int error;

	(void)unlink(AUXINSTALL_JOURNAL_PATH);
	check(!getrlimit(RLIMIT_NOFILE, &limit), "read the descriptor limit");
	tight = limit;
	tight.rlim_cur = 4;
	check(!setrlimit(RLIMIT_NOFILE, &tight), "leave room for the journal and nothing else");
	error = auxinstall_journal_open(&journal);
	(void)setrlimit(RLIMIT_NOFILE, &limit);
	check(error == EMFILE && journal.fd < 0 && access(AUXINSTALL_JOURNAL_PATH, F_OK) == 0,
		"a created journal whose directory cannot be synced is not handed out");
	check(!auxinstall_journal_open(&journal) && journal.fd >= 0 && !journal.sequence,
		"it opens once the directory can be synced");
	auxinstall_journal_close(&journal);
	(void)unlink(AUXINSTALL_JOURNAL_PATH);
}

/* Exactly one process owns the transaction, and the kernel ends that with the process. */
static void test_lock(void)
{
	int ready[2], go[2], status = -1, fd = -1;
	pid_t child, holder = -1;
	char byte = 0;

	(void)unlink(AUXINSTALL_WORKER_LOCK_PATH);
	check(!auxinstall_journal_holder(&holder) && !holder, "nobody owns a fresh transaction");
	check(!pipe(ready) && !pipe(go), "create the synchronisation pipes");
	child = fork();
	if (!child) {
		int own = -1;

		close(ready[0]);
		close(go[1]);
		byte = auxinstall_journal_lock(&own) ? 'x' : 'k';
		(void)write(ready[1], &byte, 1);
		(void)read(go[0], &byte, 1);
		_exit(0);
	}
	close(ready[1]);
	close(go[0]);
	check(child > 0 && read(ready[0], &byte, 1) == 1 && byte == 'k', "a worker takes the lock");
	check(auxinstall_journal_lock(&fd) == EBUSY, "a second process is refused");
	check(!auxinstall_journal_holder(&holder) && holder == child, "the lock names its owner");
	close(go[1]);
	close(ready[0]);
	check(waitpid(child, &status, 0) == child && status == 0, "the worker ends");
	check(!auxinstall_journal_lock(&fd), "the lock is free after its owner ended");
	if (fd >= 0)
		close(fd);
	(void)unlink(AUXINSTALL_WORKER_LOCK_PATH);
}

/* Abort stops the lock's owner through its pidfd and waits for it to end. */
static void test_stop(void)
{
	int ready[2], go[2], status = -1;
	pid_t child, holder = -1;
	char byte = 0;

	(void)unlink(AUXINSTALL_WORKER_LOCK_PATH);
	check(!auxinstall_journal_stop_holder(1000), "with nobody to stop nothing happens");
	check(!pipe(ready) && !pipe(go), "create the synchronisation pipes");
	child = fork();
	if (!child) {
		int own = -1;

		byte = auxinstall_journal_lock(&own) ? 'x' : 'k';
		(void)write(ready[1], &byte, 1);
		(void)read(go[0], &byte, 1);
		_exit(0);
	}
	check(child > 0 && read(ready[0], &byte, 1) == 1 && byte == 'k', "a worker takes the lock");
	check(!auxinstall_journal_stop_holder(5000), "the owner stops when asked");
	check(waitpid(child, &status, 0) == child && WIFSIGNALED(status) && WTERMSIG(status) == SIGTERM,
		"it was ended by SIGTERM");
	check(!auxinstall_journal_holder(&holder) && !holder, "nobody owns the transaction afterwards");
	close(ready[0]);
	close(ready[1]);
	close(go[0]);
	close(go[1]);
	(void)unlink(AUXINSTALL_WORKER_LOCK_PATH);
}

int main(void)
{
	check(make_directory("/auxos_meta") &&
		make_directory("/var") && make_directory("/var/lib") &&
		make_directory("/var/lib/auxinstall"), "create the state directory");
	test_floor();
	test_metadata_floor();
	test_view();
	test_terminal();
	test_restart();
	test_recover();
	test_create();
	test_lock();
	test_stop();
	(void)unlink(AUXINSTALL_FLOOR_PATH);
	(void)unlink(AUXINSTALL_FLOOR_PATH ".tmp");
	check(!umount2("/auxos_meta", 0), "unmount isolated metadata after journal tests");
	check(!rmdir("/auxos_meta"), "remove the isolated metadata mount point");
	printf("auxinstall journal: %u checks, %u failures\n", checks, failures);
	return failures != 0;
}
