/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <auxinstall/gpt-shrink.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <gpt.h>

#define BLKSSZGET 0x1268U
#define BLKPBSZGET 0x127bU
#define BLKALIGNOFF 0x127aU
#define INNER_BLOCKS 16384U
#define INNER_SECTOR 512U

static const uint8_t guid_512[16] = {
	0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,
	0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f,0x10,
};
static const uint8_t guid_4096[16] = {
	0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,
	0x19,0x1a,0x1b,0x1c,0x1d,0x1e,0x1f,0x20,
};
static const uint8_t guid_mixed[16] = {
	0x21,0x22,0x23,0x24,0x25,0x26,0x27,0x28,
	0x29,0x2a,0x2b,0x2c,0x2d,0x2e,0x2f,0x30,
};
static const uint8_t guid_misaligned[16] = {
	0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,
	0x39,0x3a,0x3b,0x3c,0x3d,0x3e,0x3f,0x40,
};
static const uint8_t guid_minio[16] = {
	0x51,0x52,0x53,0x54,0x55,0x56,0x57,0x58,
	0x59,0x5a,0x5b,0x5c,0x5d,0x5e,0x5f,0x60,
};

static unsigned passed, failed;

static bool check(bool ok, int error, const char *message)
{
	if (ok) {
		passed++;
		return true;
	}
	failed++;
	printf("FAIL: %s errno=%d\n", message, error);
	return false;
}

static bool read_all(int fd, void *buffer, size_t size, off_t offset)
{
	uint8_t *bytes = buffer;

	while (size) {
		ssize_t count = pread(fd, bytes, size, offset);

		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			return false;
		bytes += count;
		offset += count;
		size -= (size_t)count;
	}
	return true;
}

static bool write_all(int fd, const void *buffer, size_t size, off_t offset)
{
	const uint8_t *bytes = buffer;

	while (size) {
		ssize_t count = pwrite(fd, bytes, size, offset);

		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			return false;
		bytes += count;
		offset += count;
		size -= (size_t)count;
	}
	return true;
}

static bool disk_unchanged(int fd, const uint8_t *expected, size_t size)
{
	uint8_t *current = malloc(size);
	bool unchanged = false;

	if (current &&
		read_all(fd, current, size, 0) &&
		!memcmp(current, expected, size))
		unchanged = true;
	free(current);
	return unchanged;
}

static bool find_disk(const uint8_t guid[16], char *path, size_t size)
{
	for (char letter = 'a'; letter <= 'z'; letter++) {
		char candidate[32];
		uint8_t header[16];
		int fd, sector = 0;

		snprintf(candidate, sizeof(candidate), "/dev/vd%c", letter);
		fd = open(candidate, O_RDONLY | O_CLOEXEC);
		if (fd < 0)
			continue;
		if (ioctl(fd, BLKSSZGET, &sector) == 0 && sector >= 512 &&
			read_all(fd, header, sizeof(header), (off_t)sector + 56) &&
			!memcmp(header, guid, sizeof(header))) {
			close(fd);
			return snprintf(path, size, "%s", candidate) > 0;
		}
		close(fd);
	}
	return false;
}

static void check_geometry(const char *path, unsigned physical, int alignment)
{
	unsigned actual_physical = 0;
	int actual_alignment = 0, fd, rc, err;
	char message[160];

	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (!check(fd >= 0, errno, path)) {
		if (fd >= 0)
			close(fd);
		return;
	}
	errno = 0;
	rc = ioctl(fd, BLKPBSZGET, &actual_physical);
	err = errno;
	snprintf(message, sizeof(message), "%s physical block size got=%u want=%u",
		path, actual_physical, physical);
	check(rc == 0 && actual_physical == physical, err, message);
	errno = 0;
	rc = ioctl(fd, BLKALIGNOFF, &actual_alignment);
	err = errno;
	snprintf(message, sizeof(message), "%s alignment offset got=%d want=%d",
		path, actual_alignment, alignment);
	check(rc == 0 && actual_alignment == alignment, err, message);
	close(fd);
}

static void check_userdata(int fd, unsigned sector, uint64_t expected,
	const char *label, const char *phase)
{
	gpt *table = NULL, *degraded = NULL;
	gpt_entry entry = {0};
	unsigned status = 0;
	char message[160];
	int strict = gpt_load(fd, sector, &table);
	int lenient = gpt_load_ex(fd, sector, GPT_LOAD_DEGRADED, &degraded, &status);
	bool ok = strict == 0 && table &&
		gpt_get(table, 1, &entry) == 0 && entry.last_lba == expected;

	ok = ok && lenient == 0 && degraded &&
		(status & (GPT_STATUS_PRIMARY_VALID | GPT_STATUS_BACKUP_VALID)) ==
			(GPT_STATUS_PRIMARY_VALID | GPT_STATUS_BACKUP_VALID) &&
		gpt_get(degraded, 1, &entry) == 0 && entry.last_lba == expected;
	snprintf(message, sizeof(message), "%s %s userdata map", label, phase);
	check(ok, errno, message);
	if (table)
		gpt_free(table);
	if (degraded)
		gpt_free(degraded);
}

static void check_shrink(const char *path, unsigned sector, uint64_t old_last,
	uint64_t new_last, uint64_t fs_end, const char *label)
{
	struct aux_gpt_shrink_plan *plan = NULL;
	struct aux_gpt_shrink_journal journal = {0};
	char message[160];
	int fd, rc, err;

	fd = open(path, O_RDWR | O_CLOEXEC);
	if (!check(fd >= 0, errno, path)) {
		if (fd >= 0)
			close(fd);
		return;
	}
	errno = 0;
	rc = aux_gpt_shrink_build(fd, fs_end, new_last, &plan);
	err = errno;
	snprintf(message, sizeof(message), "%s build plan", label);
	if (!check(rc == 0 && plan, err, message))
		goto out;
	errno = 0;
	rc = aux_gpt_shrink_journal(plan, &journal);
	err = errno;
	snprintf(message, sizeof(message), "%s capture journal", label);
	if (!check(rc == 0, err, message))
		goto out;
	errno = 0;
	rc = aux_gpt_shrink_commit(plan);
	err = errno;
	snprintf(message, sizeof(message), "%s commit", label);
	if (!check(rc == 0, err, message))
		goto out;
	check_userdata(fd, sector, new_last, label, "commit");
	errno = 0;
	rc = aux_gpt_shrink_restore(fd, &journal);
	err = errno;
	snprintf(message, sizeof(message), "%s restore", label);
	if (!check(rc == 0, err, message))
		goto out;
	check_userdata(fd, sector, old_last, label, "restore");
out:
	aux_gpt_shrink_free(plan);
	close(fd);
}

static void check_misaligned(const char *path, uint64_t new_last,
	uint64_t fs_end)
{
	struct aux_gpt_shrink_plan *plan = NULL;
	struct aux_gpt_shrink_journal journal = {0};
	size_t size = INNER_BLOCKS * INNER_SECTOR;
	uint8_t *before = malloc(size);
	char tmp_path[] = "/tmp/gpt-shrink-inner.XXXXXX";
	bool tmp_owned = false;
	int fd = -1, copy = -1, rc, err;

	fd = open(path, O_RDWR | O_CLOEXEC);
	if (!check(fd >= 0 && before &&
		read_all(fd, before, size, 0), errno, "read misaligned partition"))
		goto out;
	errno = 0;
	rc = aux_gpt_shrink_build(fd, fs_end, new_last, &plan);
	err = errno;
	if (!check(rc < 0 && plan == NULL && err == EINVAL, err,
		"reject misaligned block partition in build"))
		goto out;
	if (!check(disk_unchanged(fd, before, size), 0,
		"build rejection leaves misaligned partition unchanged"))
		goto out;
	copy = mkstemp(tmp_path);
	if (!check(copy >= 0, errno, "create inner GPT regular fixture"))
		goto out;
	tmp_owned = true;
	if (!check(write_all(copy, before, size, 0) && fsync(copy) == 0, errno,
		"write inner GPT regular fixture"))
		goto out;
	plan = NULL;
	rc = aux_gpt_shrink_build(copy, fs_end, new_last, &plan);
	err = rc < 0 ? errno : 0;
	if (!check(rc == 0 && plan, err, "build regular inner GPT journal"))
		goto out;
	rc = aux_gpt_shrink_journal(plan, &journal);
	err = rc < 0 ? errno : 0;
	if (!check(rc == 0, err, "capture regular inner GPT journal"))
		goto out;
	close(copy), copy = -1;
	errno = 0;
	rc = aux_gpt_shrink_restore(fd, &journal);
	err = errno;
	check(rc < 0 && err == EINVAL, err,
		"reject misaligned block partition in restore");
	check(disk_unchanged(fd, before, size), 0,
		"restore rejection leaves misaligned partition unchanged");
out:
	if (tmp_owned)
		unlink(tmp_path);
	aux_gpt_shrink_free(plan);
	if (copy >= 0)
		close(copy);
	if (fd >= 0)
		close(fd);
	free(before);
}

int main(void)
{
	char disk512[32], disk4096[32], mixed[32], misaligned[32];
	char minio[32], mixed_part[40], mis_part[40], minio1[40], minio2[40];
	bool have512 = find_disk(guid_512, disk512, sizeof(disk512));
	bool have4096 = find_disk(guid_4096, disk4096, sizeof(disk4096));
	bool have_mixed = find_disk(guid_mixed, mixed, sizeof(mixed));
	bool have_mis = find_disk(guid_misaligned, misaligned, sizeof(misaligned));
	bool have_minio = find_disk(guid_minio, minio, sizeof(minio));

	check(have512, ENOENT, "find 512 GPT disk");
	check(have4096, ENOENT, "find 4096 GPT disk");
	check(have_mixed, ENOENT, "find mixed GPT disk");
	check(have_mis, ENOENT, "find misaligned GPT disk");
	check(have_minio, ENOENT, "find minimum-IO GPT disk");
	if (have_mixed)
		snprintf(mixed_part, sizeof(mixed_part), "%s2", mixed);
	if (have_mis)
		snprintf(mis_part, sizeof(mis_part), "%s2", misaligned);
	if (have_minio) {
		snprintf(minio1, sizeof(minio1), "%s1", minio);
		snprintf(minio2, sizeof(minio2), "%s2", minio);
	}
	if (have512) {
		check_geometry(disk512, 512U, 0);
		check_shrink(disk512, 512U, 28671U, 24575U, 24575U,
			"512 whole disk");
	}
	if (have4096) {
		check_geometry(disk4096, 4096U, 0);
		check_shrink(disk4096, 4096U, 3583U, 3071U, 3071U,
			"4096 whole disk");
	}
	if (have_mixed) {
		check_geometry(mixed, 4096U, 0);
		check_geometry(mixed_part, 4096U, 0);
		check_shrink(mixed, 512U, 20479U, 18431U, 18431U,
			"mixed whole disk");
		check_shrink(mixed_part, 512U, 14335U, 12287U, 12287U,
			"mixed aligned partition");
	}
	if (have_mis) {
		check_geometry(mis_part, 4096U, 3584);
		check_misaligned(mis_part, 12287U, 12287U);
	}
	if (have_minio) {
		check_geometry(minio, 4096U, 0);
		check_geometry(minio1, 4096U, 7168);
		check_geometry(minio2, 4096U, 4096);
	}
	printf("gpt-shrink live selftest: %u passed, %u failed\n", passed, failed);
	fflush(stdout);
	return failed != 0;
}
