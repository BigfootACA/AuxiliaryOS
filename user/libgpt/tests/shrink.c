/* SPDX-License-Identifier: LGPL-3.0-or-later */
#define _GNU_SOURCE
#include <auxinstall/gpt-shrink.h>
#include <crc.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <gpt.h>

#define TEST_FIXED 148U
#define TEST_BLKSSZGET 0x1268U
#define TEST_BLKGETSIZE64 0x80081272U
#define TEST_BLKALIGNOFF 0x127aU
#define TEST_BLKPBSZGET 0x127bU
#define SHRINK_TEST_MAX_BYTES (16U * 1024U * 1024U)

typedef struct test_part {
	unsigned index;
	uint8_t type[16],guid[16];
	uint64_t first,last;
	const char *name;
}test_part;

typedef struct shrink_fixture {
	char path[512];
	bool owned;
	unsigned sector;
	uint64_t blocks,old_end,new_end,fs_end;
	uint64_t neighbor_first,neighbor_last,userdata_first;
	uint8_t disk_guid[16],userdata_guid[16];
}shrink_fixture;

static const char *tmpdir;
static struct aux_gpt_shrink_journal *g_snapshot;
static struct aux_gpt_shrink_current *g_current;
static struct aux_gpt_shrink_current *g_mismatch_current;
static unsigned g_alloc_fail_at;
static unsigned check_count;
static unsigned failure_count;

static int fake_block_mode;
static unsigned fake_block_sector;
static uint64_t fake_block_blocks;
static unsigned fake_block_physical;
static int fake_block_align_offset;
static int fake_read_errno;

static unsigned write_calls;
static unsigned fail_write_list[16];
static unsigned fail_write_count;
static unsigned fail_write_from;
static int fail_write_errno = EIO;
static int fail_write_partial;

static unsigned read_calls;
static unsigned fail_read_at;
static unsigned corrupt_read_after_writes;
static int corrupted_once;

static unsigned fsync_calls;
static unsigned fail_fsync_at;
static unsigned fail_fsync_from;

static unsigned malloc_calls;
static unsigned malloc_fail_at;
static int track_alloc;
static void *tracked[512];
static size_t tracked_count;

extern ssize_t __real_pread(int fd,void *buffer,size_t size,off_t offset);
extern ssize_t __real_pwrite(int fd,const void *buffer,size_t size,off_t offset);
extern int __real_fsync(int fd);
extern int __real_fstat(int fd,struct stat *st);
extern int __real_ioctl(int fd,unsigned long request,...);
extern void *__real_malloc(size_t size);
extern void __real_free(void *ptr);

static void reset_faults(void)
{
	fake_block_mode = 0;
	fake_block_sector = 0;
	fake_block_blocks = 0;
	fake_block_physical = 0;
	fake_block_align_offset = 0;
	fake_read_errno = 0;
	write_calls = 0;
	fail_write_count = 0;
	fail_write_from = 0;
	fail_write_errno = EIO;
	fail_write_partial = 0;
	read_calls = 0;
	fail_read_at = 0;
	corrupt_read_after_writes = 0;
	corrupted_once = 0;
	fsync_calls = 0;
	fail_fsync_at = 0;
	fail_fsync_from = 0;
	malloc_calls = 0;
	malloc_fail_at = 0;
	track_alloc = 0;
	tracked_count = 0;
}

static int fail_write_index(unsigned index)
{
	if (fail_write_from && index >= fail_write_from)
		return 1;
	for (unsigned i = 0; i < fail_write_count; i++)
		if (fail_write_list[i] == index)
			return 1;
	return 0;
}

ssize_t __wrap_pread(int fd,void *buffer,size_t size,off_t offset)
{
	ssize_t result;

	if (fake_block_mode && fd >= 0 && fake_read_errno) {
		errno = fake_read_errno;
		return -1;
	}
	if (fail_read_at && write_calls > 0) {
		read_calls++;
		if (read_calls == fail_read_at) {
			fail_read_at = 0;
			errno = EIO;
			return -1;
		}
	}
	result = __real_pread(fd,buffer,size,offset);
	if (result > 0 && corrupt_read_after_writes &&
		write_calls >= corrupt_read_after_writes && !corrupted_once) {
		((uint8_t *)buffer)[0] ^= 1;
		corrupted_once = 1;
	}
	return result;
}

ssize_t __wrap_pwrite(int fd,const void *buffer,size_t size,off_t offset)
{
	write_calls++;
	if (fail_write_index(write_calls)) {
		if (fail_write_partial && size > 1) {
			__real_pwrite(fd,buffer,size / 2,offset);
		}
		errno = fail_write_errno;
		return -1;
	}
	return __real_pwrite(fd,buffer,size,offset);
}

int __wrap_fsync(int fd)
{
	fsync_calls++;
	if ((fail_fsync_from && fsync_calls >= fail_fsync_from) ||
		(fail_fsync_at && fsync_calls == fail_fsync_at)) {
		if (fail_fsync_at == fsync_calls)
			fail_fsync_at = 0;
		errno = EIO;
		return -1;
	}
	return __real_fsync(fd);
}

int __wrap_fstat(int fd,struct stat *st)
{
	int result = __real_fstat(fd,st);

	if (!result && fake_block_mode && fd >= 0) {
		st->st_mode = (st->st_mode & ~S_IFMT) | S_IFBLK;
		st->st_size = 0;
	}
	return result;
}

int __wrap_ioctl(int fd,unsigned long request,...)
{
	va_list args;

	va_start(args,request);
	if (fake_block_mode && fd >= 0) {
		if (request == TEST_BLKSSZGET) {
			int *value = va_arg(args,int *);

			va_end(args);
			if (!value) {
				errno = EFAULT;
				return -1;
			}
			*value = (int)fake_block_sector;
			return 0;
		}
		if (request == TEST_BLKGETSIZE64) {
			uint64_t *value = va_arg(args,uint64_t *);

			va_end(args);
			if (!value) {
				errno = EFAULT;
				return -1;
			}
			*value = fake_block_blocks * fake_block_sector;
			return 0;
		}
		if (request == TEST_BLKPBSZGET) {
			unsigned *value = va_arg(args,unsigned *);

			va_end(args);
			if (!value) {
				errno = EFAULT;
				return -1;
			}
			*value = fake_block_physical ? fake_block_physical : fake_block_sector;
			return 0;
		}
		if (request == TEST_BLKALIGNOFF) {
			int *value = va_arg(args,int *);

			va_end(args);
			if (!value) {
				errno = EFAULT;
				return -1;
			}
			*value = fake_block_align_offset;
			return 0;
		}
	}
	{
		unsigned long argument = va_arg(args,unsigned long);

		va_end(args);
		return __real_ioctl(fd,request,argument);
	}
}

void *__wrap_malloc(size_t size)
{
	void *ptr;

	if (malloc_fail_at) {
		malloc_calls++;
		if (malloc_calls == malloc_fail_at) {
			malloc_fail_at = 0;
			errno = ENOMEM;
			return NULL;
		}
	}
	ptr = __real_malloc(size);
	if (ptr && track_alloc && tracked_count < sizeof(tracked) / sizeof(*tracked))
		tracked[tracked_count++] = ptr;
	return ptr;
}

void __wrap_free(void *ptr)
{
	if (ptr && track_alloc) {
		for (size_t i = 0; i < tracked_count; i++)
			if (tracked[i] == ptr) {
				tracked[i] = tracked[--tracked_count];
				break;
			}
	}
	__real_free(ptr);
}

static int check(int condition,const char *group,const char *message)
{
	check_count++;
	if (condition)
		return 0;
	failure_count++;
	fprintf(stderr,"gpt-shrink: [%s] %s errno=%d\n",group,message,errno);
	return 1;
}

static int check_err(int condition,int error,const char *group,const char *message)
{
	if (condition) {
		check_count++;
		return 0;
	}
	errno = error;
	return check(0,group,message);
}

static int make_temp_path(const char *prefix,char *path,size_t capacity)
{
	char buffer[512];
	int written,fd;

	if (!tmpdir || !prefix || !path || capacity < 2U)
		return -1;
	*path = '\0';
	written = snprintf(buffer,sizeof(buffer),"%s/%s.XXXXXX",tmpdir,prefix);
	if (written < 0 || (size_t)written >= sizeof(buffer) ||
		(size_t)written >= capacity)
		return -1;
	fd = mkstemp(buffer);
	if (fd < 0)
		return -1;
	memcpy(path,buffer,(size_t)written + 1U);
	return fd;
}

static void unlink_fixture(shrink_fixture *fixture)
{
	if (!fixture)
		return;
	if (fixture->owned && fixture->path[0])
		unlink(fixture->path);
	fixture->owned = false;
	fixture->path[0] = '\0';
}

static int read_real(int fd,void *data,size_t size,uint64_t offset)
{
	uint8_t *bytes = data;

	while (size) {
		ssize_t count = __real_pread(fd,bytes,size,(off_t)offset);

		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			return -1;
		bytes += count;
		offset += (uint64_t)count;
		size -= (size_t)count;
	}
	return 0;
}

static int write_real(int fd,const void *data,size_t size,uint64_t offset)
{
	const uint8_t *bytes = data;

	while (size) {
		ssize_t count = __real_pwrite(fd,bytes,size,(off_t)offset);

		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			return -1;
		bytes += count;
		offset += (uint64_t)count;
		size -= (size_t)count;
	}
	return 0;
}

static void put32(uint8_t *data,uint32_t value)
{
	for (unsigned i = 0; i < 4; i++)
		data[i] = (uint8_t)(value >> (i * 8));
}

static void put64(uint8_t *data,uint64_t value)
{
	for (unsigned i = 0; i < 8; i++)
		data[i] = (uint8_t)(value >> (i * 8));
}

static uint64_t get64(const uint8_t *data)
{
	uint64_t value = 0;

	for (unsigned i = 0; i < 8; i++)
		value |= (uint64_t)data[i] << (i * 8);
	return value;
}

static void put_gpt_name(uint8_t *entry,const char *name)
{
	size_t length = strlen(name);

	memset(entry + 56,0,72);
	if (length > 36U)
		length = 36U;
	for (size_t i = 0; i < length; i++) {
		entry[56 + i * 2] = (uint8_t)name[i];
		entry[56 + i * 2 + 1] = 0;
	}
}

static int fill_gpt_entries(uint8_t *entries,uint32_t count,uint32_t stride,
	const test_part *parts,size_t part_count)
{
	memset(entries,0,(size_t)count * stride);
	for (size_t i = 0; i < part_count; i++) {
		uint8_t *entry;

		if (parts[i].index >= count || stride < 128U)
			return -1;
		entry = entries + (size_t)parts[i].index * stride;
		memcpy(entry,parts[i].type,16);
		memcpy(entry + 16,parts[i].guid,16);
		put64(entry + 32,parts[i].first);
		put64(entry + 40,parts[i].last);
		if (parts[i].name)
			put_gpt_name(entry,parts[i].name);
	}
	return 0;
}

static void fill_gpt_header_limits(uint8_t *header,unsigned sector,unsigned copy,
	uint64_t blocks,uint64_t entries_lba,uint32_t count,uint32_t stride,
	const uint8_t *entries,const uint8_t disk_guid[16],
	uint64_t first_usable,uint64_t last_usable)
{
	uint64_t my_lba = copy ? blocks - 1U : 1U;
	uint64_t alt_lba = copy ? 1U : blocks - 1U;

	memset(header,0,sector);
	memcpy(header,"EFI PART",8);
	put32(header + 8,0x10000U);
	put32(header + 12,92U);
	put64(header + 24,my_lba);
	put64(header + 32,alt_lba);
	put64(header + 40,first_usable);
	put64(header + 48,last_usable);
	memcpy(header + 56,disk_guid,16);
	put64(header + 72,entries_lba);
	put32(header + 80,count);
	put32(header + 84,stride);
	put32(header + 88,crc32(entries,(size_t)count * stride));
	put32(header + 16,crc32(header,92));
}

static void fill_gpt_header(uint8_t *header,unsigned sector,unsigned copy,
	uint64_t blocks,uint64_t entries_lba,uint32_t count,uint32_t stride,
	const uint8_t *entries,const uint8_t disk_guid[16])
{
	uint64_t entry_blocks = ((uint64_t)count * stride + sector - 1U) / sector;
	uint64_t first = 2U + entry_blocks,last = blocks - 2U - entry_blocks;

	fill_gpt_header_limits(header,sector,copy,blocks,entries_lba,count,stride,
		entries,disk_guid,first,last);
}

static void make_protective_mbr(uint8_t *mbr,uint64_t blocks)
{
	memset(mbr,0,512);
	mbr[447] = 0;
	mbr[448] = 2;
	mbr[449] = 0;
	mbr[450] = 0xee;
	mbr[451] = 0xff;
	mbr[452] = 0xff;
	mbr[453] = 0xff;
	put32(mbr + 454,1);
	put32(mbr + 458,blocks - 1U > UINT32_MAX ? UINT32_MAX : (uint32_t)(blocks - 1U));
	mbr[510] = 0x55;
	mbr[511] = 0xaa;
}

static int write_raw_gpt(const char *path,unsigned sector,uint64_t blocks,
	const uint8_t disk_guid[16],const test_part *parts,size_t part_count,
	uint32_t entry_count,uint32_t entry_size,int protective_mbr)
{
	uint8_t *entries = NULL,*primary = NULL,*backup = NULL,*mbr = NULL;
	uint64_t bytes,padded,entry_blocks;
	int fd = -1,failed = -1;

	if (sector < 512U || sector > 65536U || (sector & (sector - 1U)) ||
		blocks < 6U || blocks > INT64_MAX / sector ||
		entry_count < 1U || entry_size < 128U || (entry_size & 7U))
		return -1;
	bytes = (uint64_t)entry_count * entry_size;
	padded = (bytes + sector - 1U) & ~(uint64_t)(sector - 1U);
	if (padded > SHRINK_TEST_MAX_BYTES)
		return -1;
	entry_blocks = padded / sector;
	if (blocks < entry_blocks * 2U + 4U)
		return -1;
	entries = calloc(1,(size_t)padded);
	primary = calloc(1,sector);
	backup = calloc(1,sector);
	mbr = calloc(1,512);
	if (!entries || !primary || !backup || !mbr)
		goto out;
	if (fill_gpt_entries(entries,entry_count,entry_size,parts,part_count) < 0)
		goto out;
	fill_gpt_header(primary,sector,0,blocks,2U,entry_count,entry_size,entries,disk_guid);
	fill_gpt_header(backup,sector,1,blocks,blocks - 1U - entry_blocks,
		entry_count,entry_size,entries,disk_guid);
	if (protective_mbr)
		make_protective_mbr(mbr,blocks);
	fd = open(path,O_RDWR | O_CREAT | O_TRUNC,0600);
	if (fd < 0)
		goto out;
	if (ftruncate(fd,(off_t)(blocks * sector)) < 0 || write_real(fd,mbr,512,0) < 0 ||
		write_real(fd,primary,sector,sector) < 0 ||
		write_real(fd,entries,(size_t)padded,2U * sector) < 0 ||
		write_real(fd,entries,(size_t)padded,(blocks - 1U - entry_blocks) * sector) < 0 ||
		write_real(fd,backup,sector,(blocks - 1U) * sector) < 0 ||
		__real_fsync(fd) < 0)
		goto out;
	failed = 0;
out:
	if (fd >= 0)
		close(fd);
	__real_free(entries);
	__real_free(primary);
	__real_free(backup);
	__real_free(mbr);
	return failed;
}

static int write_layout_gpt(const char *path,unsigned sector,uint64_t blocks,
	const uint8_t disk_guid[16],const test_part *parts,size_t part_count,
	uint32_t entry_count,uint32_t entry_size,
	uint64_t primary_entries_lba,uint64_t backup_entries_lba,
	uint64_t first_usable,uint64_t last_usable,int protective_mbr)
{
	uint8_t *entries = NULL,*primary = NULL,*backup = NULL,*mbr = NULL;
	uint64_t bytes,padded,entry_blocks;
	int fd = -1,failed = -1;

	if (sector < 512U || sector > 65536U || (sector & (sector - 1U)) ||
		blocks < 6U || blocks > INT64_MAX / sector ||
		entry_count < 1U || entry_size < 128U || (entry_size & 7U))
		return -1;
	bytes = (uint64_t)entry_count * entry_size;
	padded = (bytes + sector - 1U) & ~(uint64_t)(sector - 1U);
	if (padded > SHRINK_TEST_MAX_BYTES)
		return -1;
	entry_blocks = padded / sector;
	if (first_usable < 3U || first_usable > last_usable ||
		last_usable >= blocks - 2U || primary_entries_lba < 2U ||
		primary_entries_lba >= first_usable ||
		entry_blocks > first_usable - primary_entries_lba ||
		backup_entries_lba <= last_usable || backup_entries_lba >= blocks - 1U ||
		entry_blocks > (blocks - 1U) - backup_entries_lba)
		return -1;
	entries = calloc(1,(size_t)padded);
	primary = calloc(1,sector);
	backup = calloc(1,sector);
	mbr = calloc(1,512);
	if (!entries || !primary || !backup || !mbr)
		goto out;
	if (fill_gpt_entries(entries,entry_count,entry_size,parts,part_count) < 0)
		goto out;
	fill_gpt_header_limits(primary,sector,0,blocks,primary_entries_lba,
		entry_count,entry_size,entries,disk_guid,first_usable,last_usable);
	fill_gpt_header_limits(backup,sector,1,blocks,backup_entries_lba,
		entry_count,entry_size,entries,disk_guid,first_usable,last_usable);
	if (protective_mbr)
		make_protective_mbr(mbr,blocks);
	fd = open(path,O_RDWR | O_CREAT | O_TRUNC,0600);
	if (fd < 0)
		goto out;
	if (ftruncate(fd,(off_t)(blocks * sector)) < 0 || write_real(fd,mbr,512,0) < 0 ||
		write_real(fd,primary,sector,sector) < 0 ||
		write_real(fd,entries,(size_t)padded,primary_entries_lba * sector) < 0 ||
		write_real(fd,entries,(size_t)padded,backup_entries_lba * sector) < 0 ||
		write_real(fd,backup,sector,(blocks - 1U) * sector) < 0 ||
		__real_fsync(fd) < 0)
		goto out;
	failed = 0;
out:
	if (fd >= 0)
		close(fd);
	__real_free(entries);
	__real_free(primary);
	__real_free(backup);
	__real_free(mbr);
	return failed;
}

static int write_fixture_sentinel(const char *path,unsigned sector,
	uint64_t neighbor_first)
{
	uint8_t sentinel[32];
	int fd = open(path,O_RDWR);

	if (fd < 0)
		return -1;
	for (unsigned i = 0; i < sizeof(sentinel); i++)
		sentinel[i] = (uint8_t)(0xa0U + i);
	if (write_real(fd,sentinel,sizeof(sentinel),
		(neighbor_first + 1U) * sector) < 0 || __real_fsync(fd) < 0) {
		close(fd);
		return -1;
	}
	close(fd);
	return 0;
}

static int check_fixture_sentinel(const char *path,unsigned sector,
	uint64_t neighbor_first)
{
	uint8_t sentinel[32];
	int fd = open(path,O_RDONLY);

	if (fd < 0)
		return 0;
	if (read_real(fd,sentinel,sizeof(sentinel),
		(neighbor_first + 1U) * sector) < 0) {
		close(fd);
		return 0;
	}
	close(fd);
	for (unsigned i = 0; i < sizeof(sentinel); i++)
		if (sentinel[i] != (uint8_t)(0xa0U + i))
			return 0;
	return 1;
}

static int write_fixture_like(const shrink_fixture *base,const char *path,
	const uint8_t disk_guid[16],uint64_t neighbor_first,uint64_t neighbor_last,
	uint64_t userdata_first,uint64_t userdata_last)
{
	test_part parts[2];

	memset(parts,0,sizeof(parts));
	parts[0] = (test_part){.index = 2,.first = neighbor_first,
		.last = neighbor_last,.name = "protected"};
	parts[0].type[0] = 0x20;
	parts[0].guid[0] = 0x60;
	parts[1] = (test_part){.index = 3,.first = userdata_first,
		.last = userdata_last,.name = "userdata"};
	parts[1].type[0] = 0x21;
	memcpy(parts[1].guid,base->userdata_guid,16);
	return write_raw_gpt(path,base->sector,base->blocks,disk_guid,
		parts,2,128,128,1);
}

static int write_dual_gpt(const char *path)
{
	static const unsigned sector512 = 512U,sector4096 = 4096U;
	static const uint64_t blocks512 = 131072U,blocks4096 = 16384U;
	uint8_t disk_guid512[16] = {1},userdata_guid512[16] = {2};
	uint8_t disk_guid4096[16] = {3},userdata_guid4096[16] = {4};
	test_part part512 = {.index = 0,.first = 2048U,.last = 70000U,.name = "userdata"};
	test_part part4096 = {.index = 0,.first = 256U,.last = 9000U,.name = "userdata"};
	uint8_t *entries512 = NULL,*entries4096 = NULL;
	uint8_t *h512p = NULL,*h512b = NULL,*h4096p = NULL,*h4096b = NULL;
	uint8_t mbr[512];
	int fd = -1,failed = -1;

	part512.type[0] = 0x11;
	memcpy(part512.guid,userdata_guid512,16);
	part4096.type[0] = 0x12;
	memcpy(part4096.guid,userdata_guid4096,16);
	entries512 = calloc(1,512);
	entries4096 = calloc(1,4096);
	h512p = calloc(1,512);
	h512b = calloc(1,512);
	h4096p = calloc(1,4096);
	h4096b = calloc(1,4096);
	if (!entries512 || !entries4096 || !h512p || !h512b || !h4096p || !h4096b)
		goto out;
	if (fill_gpt_entries(entries512,1,128,&part512,1) < 0 ||
		fill_gpt_entries(entries4096,1,128,&part4096,1) < 0)
		goto out;
	fill_gpt_header(h512p,sector512,0,blocks512,2U,1,128,entries512,disk_guid512);
	fill_gpt_header(h512b,sector512,1,blocks512,blocks512 - 2U,1,128,
		entries512,disk_guid512);
	fill_gpt_header(h4096p,sector4096,0,blocks4096,2U,1,128,entries4096,disk_guid4096);
	fill_gpt_header(h4096b,sector4096,1,blocks4096,blocks4096 - 2U,1,128,
		entries4096,disk_guid4096);
	make_protective_mbr(mbr,blocks512);
	fd = open(path,O_RDWR | O_CREAT | O_TRUNC,0600);
	if (fd < 0 || ftruncate(fd,(off_t)(blocks512 * sector512)) < 0 ||
		write_real(fd,mbr,sizeof(mbr),0) < 0 ||
		write_real(fd,h512p,512,512) < 0 ||
		write_real(fd,entries512,512,2U * sector512) < 0 ||
		write_real(fd,h4096p,4096,4096) < 0 ||
		write_real(fd,entries4096,4096,2U * sector4096) < 0 ||
		write_real(fd,entries4096,4096,(blocks4096 - 2U) * sector4096) < 0 ||
		write_real(fd,h4096b,4096,(blocks4096 - 1U) * sector4096) < 0 ||
		write_real(fd,entries512,512,(blocks512 - 2U) * sector512) < 0 ||
		write_real(fd,h512b,512,(blocks512 - 1U) * sector512) < 0 ||
		__real_fsync(fd) < 0)
		goto out;
	failed = 0;
out:
	if (fd >= 0)
		close(fd);
	__real_free(entries512);
	__real_free(entries4096);
	__real_free(h512p);
	__real_free(h512b);
	__real_free(h4096p);
	__real_free(h4096b);
	return failed;
}

static int corrupt_primary_crc(const char *path,unsigned sector)
{
	uint8_t *header;
	int fd;

	header = __real_malloc(sector);
	if (!header)
		return -1;
	fd = open(path,O_RDWR);
	if (fd < 0 || read_real(fd,header,sector,sector) < 0) {
		if (fd >= 0)
			close(fd);
		__real_free(header);
		return -1;
	}
	header[16] ^= 1;
	if (write_real(fd,header,sector,sector) < 0 || __real_fsync(fd) < 0) {
		close(fd);
		__real_free(header);
		return -1;
	}
	close(fd);
	__real_free(header);
	return 0;
}

static int init_shrink_fixture(shrink_fixture *fixture,unsigned sector)
{
	memset(fixture,0,sizeof(*fixture));
	fixture->sector = sector;
	fixture->blocks = (UINT64_C(512) * 1024U * 1024U) / sector;
	for (unsigned i = 0; i < 16; i++) {
		fixture->disk_guid[i] = (uint8_t)(i + 1U);
		fixture->userdata_guid[i] = (uint8_t)(0x40U + i);
	}
	if (sector == 4096U) {
		fixture->neighbor_first = 20000U;
		fixture->neighbor_last = 40000U;
		fixture->userdata_first = 65536U;
		fixture->old_end = 100000U;
		fixture->new_end = 99839U;
		fixture->fs_end = 90000U;
	} else if (sector == 512U) {
		fixture->neighbor_first = 200000U;
		fixture->neighbor_last = 400000U;
		fixture->userdata_first = 524288U;
		fixture->old_end = 1000000U;
		fixture->new_end = 999423U;
		fixture->fs_end = 900000U;
	} else {
		return -1;
	}
	return 0;
}

static void fixture_parts(const shrink_fixture *fixture,test_part parts[2])
{
	memset(parts,0,sizeof(test_part) * 2U);
	parts[0] = (test_part){.index = 2,.first = fixture->neighbor_first,
		.last = fixture->neighbor_last,.name = "protected"};
	parts[0].type[0] = 0x20;
	parts[0].guid[0] = 0x60;
	parts[1] = (test_part){.index = 3,.first = fixture->userdata_first,
		.last = fixture->old_end,.name = "userdata"};
	parts[1].type[0] = 0x21;
	memcpy(parts[1].guid,fixture->userdata_guid,16);
}

static int make_shrink_fixture(shrink_fixture *fixture,const char *prefix,
	unsigned sector)
{
	test_part parts[2];
	int fd;

	if (init_shrink_fixture(fixture,sector) < 0)
		return -1;
	fixture_parts(fixture,parts);
	fd = make_temp_path(prefix,fixture->path,sizeof(fixture->path));
	if (fd < 0)
		return -1;
	fixture->owned = true;
	close(fd);
	if (write_raw_gpt(fixture->path,sector,fixture->blocks,fixture->disk_guid,
		parts,2,128,128,1) < 0 ||
		write_fixture_sentinel(fixture->path,sector,fixture->neighbor_first) < 0) {
		unlink_fixture(fixture);
		return -1;
	}
	return 0;
}

typedef struct gapped_layout {
	uint64_t primary_original,primary_relocated;
	uint64_t backup_original,backup_relocated;
	uint64_t first_usable,last_usable;
}gapped_layout;

static void gapped_layout_calc(uint64_t blocks,uint64_t entry_blocks,
	gapped_layout *layout)
{
	layout->primary_relocated = 2U;
	layout->primary_original = 3U + entry_blocks;
	layout->first_usable = 3U + 2U * entry_blocks;
	layout->last_usable = blocks - 3U - 2U * entry_blocks;
	layout->backup_original = blocks - 2U - 2U * entry_blocks;
	layout->backup_relocated = blocks - 1U - entry_blocks;
}

static int make_gapped_fixture(shrink_fixture *fixture,gapped_layout *layout,
	const char *prefix,unsigned sector)
{
	uint64_t entry_blocks = (UINT64_C(128) * 128U + sector - 1U) / sector;
	test_part parts[2];
	int fd;

	if (init_shrink_fixture(fixture,sector) < 0)
		return -1;
	gapped_layout_calc(fixture->blocks,entry_blocks,layout);
	fixture_parts(fixture,parts);
	fd = make_temp_path(prefix,fixture->path,sizeof(fixture->path));
	if (fd < 0)
		return -1;
	fixture->owned = true;
	close(fd);
	if (write_layout_gpt(fixture->path,sector,fixture->blocks,
		fixture->disk_guid,parts,2,128,128,layout->primary_original,
		layout->backup_original,layout->first_usable,layout->last_usable,1) < 0 ||
		write_fixture_sentinel(fixture->path,sector,fixture->neighbor_first) < 0) {
		unlink_fixture(fixture);
		return -1;
	}
	return 0;
}

static int make_inactive_fixture(shrink_fixture *fixture,const char *prefix,
	unsigned sector,unsigned userdata_index,unsigned inactive_index,
	const char *inactive_name)
{
	test_part parts[3];
	int fd;

	if (init_shrink_fixture(fixture,sector) < 0)
		return -1;
	memset(parts,0,sizeof(parts));
	parts[0].index = 2;
	parts[0].first = fixture->neighbor_first;
	parts[0].last = fixture->neighbor_last;
	parts[0].type[0] = 0x20;
	parts[0].guid[0] = 0x60;
	parts[0].name = "protected";
	parts[1].index = inactive_index;
	parts[1].first = fixture->userdata_first;
	parts[1].last = fixture->old_end;
	memcpy(parts[1].guid,fixture->userdata_guid,16);
	parts[1].name = inactive_name;
	parts[2].index = userdata_index;
	parts[2].first = fixture->userdata_first;
	parts[2].last = fixture->old_end;
	parts[2].type[0] = 0x21;
	memcpy(parts[2].guid,fixture->userdata_guid,16);
	parts[2].name = "userdata";
	fd = make_temp_path(prefix,fixture->path,sizeof(fixture->path));
	if (fd < 0)
		return -1;
	fixture->owned = true;
	close(fd);
	if (write_raw_gpt(fixture->path,sector,fixture->blocks,fixture->disk_guid,
		parts,3,128,128,1) < 0 ||
		write_fixture_sentinel(fixture->path,sector,fixture->neighbor_first) < 0) {
		unlink_fixture(fixture);
		return -1;
	}
	return 0;
}

static int relocate_live_copy(const shrink_fixture *fixture,
	const struct aux_gpt_shrink_journal *journal,unsigned copy,
	uint64_t new_entries_lba,uint8_t pattern)
{
	uint8_t *header = NULL,*sentinel = NULL;
	uint64_t header_offset = copy ? journal->backup_header_offset :
		journal->primary_header_offset;
	uint64_t old_entries_offset = copy ? journal->backup_entries_offset :
		journal->primary_entries_offset;
	uint64_t new_entries_offset = new_entries_lba * journal->sector_size;
	uint32_t header_size;
	int fd = -1,error = 0;

	header = __real_malloc(journal->header_bytes);
	sentinel = __real_malloc(journal->entries_bytes);
	if (!header || !sentinel) {
		__real_free(header);
		__real_free(sentinel);
		return -1;
	}
	memcpy(header,copy ? journal->backup_header : journal->primary_header,
		journal->header_bytes);
	header_size = (uint32_t)header[12] | (uint32_t)header[13] << 8 |
		(uint32_t)header[14] << 16 | (uint32_t)header[15] << 24;
	put64(header + 72,new_entries_lba);
	put32(header + 16,0);
	put32(header + 16,crc32(header,header_size));
	memset(sentinel,pattern,journal->entries_bytes);
	fd = open(fixture->path,O_RDWR);
	if (fd < 0) {
		error = errno;
		goto out;
	}
	if (write_real(fd,copy ? journal->backup_entries : journal->primary_entries,
		journal->entries_bytes,new_entries_offset) < 0 ||
		write_real(fd,header,journal->header_bytes,header_offset) < 0 ||
		write_real(fd,sentinel,journal->entries_bytes,old_entries_offset) < 0 ||
		__real_fsync(fd) < 0) {
		error = errno ? errno : EIO;
		goto out;
	}
out:
	if (fd >= 0)
		close(fd);
	__real_free(header);
	__real_free(sentinel);
	return error ? -1 : 0;
}

static int check_disk_pattern(const char *path,uint64_t offset,size_t size,
	uint8_t pattern)
{
	uint8_t *data = __real_malloc(size);
	int fd,ok = 0;

	if (!data)
		return 0;
	fd = open(path,O_RDONLY);
	if (fd < 0) {
		__real_free(data);
		return 0;
	}
	if (read_real(fd,data,size,offset) == 0) {
		ok = 1;
		for (size_t i = 0; i < size; i++)
			if (data[i] != pattern) {
				ok = 0;
				break;
			}
	}
	close(fd);
	__real_free(data);
	return ok;
}

static int read_header_entries_lba(const char *path,uint64_t header_offset,
	uint64_t *entries_lba)
{
	uint8_t data[8];
	int fd = open(path,O_RDONLY);
	int ok;

	if (fd < 0)
		return -1;
	ok = read_real(fd,data,sizeof(data),header_offset + 72) == 0;
	close(fd);
	if (!ok)
		return -1;
	*entries_lba = get64(data);
	return 0;
}

static int snapshot_from_plan(const struct aux_gpt_shrink_plan *plan,
	struct aux_gpt_shrink_journal *snapshot,uint8_t **encoded_out,size_t *size_out)
{
	struct aux_gpt_shrink_journal journal = {0};
	uint8_t *encoded = NULL;
	size_t size = 0;

	if (aux_gpt_shrink_journal(plan,&journal) < 0)
		return -1;
	if (aux_gpt_shrink_snapshot_encode(&journal,&encoded,&size) < 0)
		return -1;
	if (aux_gpt_shrink_snapshot_decode(encoded,size,snapshot) < 0) {
		__real_free(encoded);
		return -1;
	}
	if (encoded_out)
		*encoded_out = encoded;
	else
		__real_free(encoded);
	if (size_out)
		*size_out = size;
	return 0;
}

static void track_begin(void)
{
	tracked_count = 0;
	track_alloc = 1;
}

static uint64_t copy_header_offset(const struct aux_gpt_shrink_journal *journal,
	unsigned copy)
{
	return copy ? journal->backup_header_offset : journal->primary_header_offset;
}

static uint64_t copy_entries_offset(const struct aux_gpt_shrink_journal *journal,
	unsigned copy)
{
	return copy ? journal->backup_entries_offset : journal->primary_entries_offset;
}

static uint32_t test_crc32c(uint32_t crc,const void *data,size_t size)
{
	const uint8_t *bytes = data;

	while (size--) {
		crc ^= *bytes++;
		for (unsigned bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0x82f63b78U & -(crc & 1U));
	}
	return crc;
}

static void snapshot_rewrite_crc(uint8_t *encoded,size_t size)
{
	put32(encoded + size - 4U,
		test_crc32c(UINT32_MAX,encoded,size - 4U) ^ UINT32_MAX);
}

static int expect_decode_fail(const uint8_t *encoded,size_t size,
	const char *message)
{
	struct aux_gpt_shrink_journal decoded;
	int rc;

	memset(&decoded,0,sizeof(decoded));
	rc = aux_gpt_shrink_snapshot_decode(encoded,size,&decoded);
	if (rc == 0)
		aux_gpt_shrink_snapshot_free(&decoded);
	return check(rc < 0,"MF3",message);
}

static void free_copy_buffers(uint8_t *header[2],uint8_t *entries[2])
{
	for (unsigned copy = 0; copy < 2; copy++) {
		__real_free(header[copy]);
		__real_free(entries[copy]);
		header[copy] = NULL;
		entries[copy] = NULL;
	}
}

static int read_disk_copy_buffers(const shrink_fixture *fixture,
	const struct aux_gpt_shrink_journal *journal,
	uint8_t *header[2],uint8_t *entries[2])
{
	int fd = open(fixture->path,O_RDONLY);

	header[0] = header[1] = NULL;
	entries[0] = entries[1] = NULL;
	if (fd < 0)
		return -1;
	for (unsigned copy = 0; copy < 2; copy++) {
		header[copy] = __real_malloc(journal->header_bytes);
		entries[copy] = __real_malloc(journal->entries_bytes);
		if (!header[copy] || !entries[copy] ||
			read_real(fd,header[copy],journal->header_bytes,
				copy_header_offset(journal,copy)) < 0 ||
			read_real(fd,entries[copy],journal->entries_bytes,
				copy_entries_offset(journal,copy)) < 0) {
			close(fd);
			free_copy_buffers(header,entries);
			return -1;
		}
	}
	close(fd);
	return 0;
}

static void free_current_buffers(struct aux_gpt_shrink_current *current)
{
	for (unsigned copy = 0; copy < 2; copy++) {
		__real_free((void *)current->copy[copy].header);
		__real_free((void *)current->copy[copy].entries);
	}
	memset(current,0,sizeof(*current));
}

static int read_current_from_disk(const shrink_fixture *fixture,
	const struct aux_gpt_shrink_journal *journal,
	struct aux_gpt_shrink_current *current)
{
	gpt *table = NULL;
	unsigned status = 0;
	int fd = open(fixture->path,O_RDONLY);

	memset(current,0,sizeof(*current));
	current->sector_size = journal->sector_size;
	if (fd < 0)
		return -1;
	for (unsigned copy = 0; copy < 2; copy++) {
		current->copy[copy].header_offset = copy_header_offset(journal,copy);
		current->copy[copy].entries_offset = copy_entries_offset(journal,copy);
		current->copy[copy].header_bytes = journal->header_bytes;
		current->copy[copy].entries_bytes = journal->entries_bytes;
		current->copy[copy].header = __real_malloc(journal->header_bytes);
		current->copy[copy].entries = __real_malloc(journal->entries_bytes);
		if (!current->copy[copy].header || !current->copy[copy].entries ||
			read_real(fd,(void *)current->copy[copy].header,journal->header_bytes,
				current->copy[copy].header_offset) < 0 ||
			read_real(fd,(void *)current->copy[copy].entries,journal->entries_bytes,
				current->copy[copy].entries_offset) < 0) {
			close(fd);
			free_current_buffers(current);
			return -1;
		}
	}
	if (gpt_load_ex(fd,journal->sector_size,GPT_LOAD_DEGRADED,&table,&status) == 0) {
		current->copy[0].valid = !!(status & GPT_STATUS_PRIMARY_VALID);
		current->copy[1].valid = !!(status & GPT_STATUS_BACKUP_VALID);
		if (table)
			gpt_free(table);
	}
	close(fd);
	return 0;
}

static int write_disk_copy(const shrink_fixture *fixture,
	const struct aux_gpt_shrink_journal *journal,unsigned copy,
	const uint8_t *header,const uint8_t *entries)
{
	int fd = open(fixture->path,O_RDWR);

	if (fd < 0)
		return -1;
	if (write_real(fd,entries,journal->entries_bytes,
		copy_entries_offset(journal,copy)) < 0 ||
		write_real(fd,header,journal->header_bytes,
			copy_header_offset(journal,copy)) < 0 ||
		__real_fsync(fd) < 0) {
		close(fd);
		return -1;
	}
	close(fd);
	return 0;
}

static int set_disk_state(const shrink_fixture *fixture,
	const struct aux_gpt_shrink_journal *journal,
	uint8_t *const old_h[2],uint8_t *const old_e[2],
	uint8_t *const new_h[2],uint8_t *const new_e[2],
	unsigned state0,unsigned state1)
{
	unsigned states[2] = {state0,state1};

	for (unsigned copy = 0; copy < 2; copy++) {
		const uint8_t *header = states[copy] == 0 ? old_h[copy] : new_h[copy];
		const uint8_t *entries = states[copy] == 0 ? old_e[copy] : new_e[copy];

		if (write_disk_copy(fixture,journal,copy,header,entries) < 0)
			return -1;
		if (states[copy] == 2) {
			uint8_t byte = header[16] ^ 1U;
			int fd = open(fixture->path,O_RDWR);

			if (fd < 0)
				return -1;
			if (write_real(fd,&byte,1,copy_header_offset(journal,copy) + 16) < 0 ||
				__real_fsync(fd) < 0) {
				close(fd);
				return -1;
			}
			close(fd);
		}
	}
	return 0;
}

static int apply_recovery_write(const shrink_fixture *fixture,
	const struct aux_gpt_shrink_recovery *recovery)
{
	int fd = open(fixture->path,O_RDWR);

	if (fd < 0)
		return -1;
	for (unsigned copy = 0; copy < 2; copy++) {
		if (!recovery->write[copy].valid)
			continue;
		if (write_real(fd,recovery->write[copy].entries,
			recovery->write[copy].entries_bytes,
			recovery->write[copy].entries_offset) < 0 ||
			write_real(fd,recovery->write[copy].header,
				recovery->write[copy].header_bytes,
				recovery->write[copy].header_offset) < 0) {
			close(fd);
			return -1;
		}
	}
	if (__real_fsync(fd) < 0) {
		close(fd);
		return -1;
	}
	close(fd);
	return 0;
}

static int prepare_plan_snapshot(const shrink_fixture *fixture,
	struct aux_gpt_shrink_plan **plan,struct aux_gpt_shrink_journal *snapshot)
{
	int fd = open(fixture->path,O_RDWR);

	if (fd < 0)
		return -1;
	if (aux_gpt_shrink_build(fd,fixture->fs_end,fixture->new_end,plan) < 0) {
		close(fd);
		return -1;
	}
	if (snapshot_from_plan(*plan,snapshot,NULL,NULL) < 0) {
		close(fd);
		return -1;
	}
	close(fd);
	return 0;
}

static int converge_after_recovery(const shrink_fixture *fixture,
	const struct aux_gpt_shrink_journal *snapshot,const char *group,
	const char *label,int expected)
{
	int failed = 0,observations = 0,final_state = 0;

	for (unsigned round = 0; round < 8; round++) {
		struct aux_gpt_shrink_current current;
		struct aux_gpt_shrink_recovery recovery;
		int rc;

		reset_faults();
		if (read_current_from_disk(fixture,snapshot,&current) < 0) {
			failed |= check(0,group,label);
			break;
		}
		memset(&recovery,0,sizeof(recovery));
		rc = aux_gpt_shrink_recover(snapshot,&current,&recovery);
		if (rc < 0) {
			failed |= check(0,group,label);
			aux_gpt_shrink_recovery_free(&recovery);
			free_current_buffers(&current);
			break;
		}
		if (recovery.state == AUX_GPT_SHRINK_RECOVERY_OLD ||
			recovery.state == AUX_GPT_SHRINK_RECOVERY_NEW) {
			failed |= check(!recovery.write[0].valid &&
				!recovery.write[1].valid && !recovery.owned[0] &&
				!recovery.owned[1],group,label);
			final_state = recovery.state;
			observations++;
			aux_gpt_shrink_recovery_free(&recovery);
			free_current_buffers(&current);
			if (observations >= 3)
				break;
			continue;
		}
		if (observations ||
			(recovery.state != AUX_GPT_SHRINK_RECOVERY_ROLLFORWARD &&
			recovery.state != AUX_GPT_SHRINK_RECOVERY_ROLLBACK) ||
			(!recovery.write[0].valid && !recovery.write[1].valid)) {
			failed |= check(0,group,label);
			aux_gpt_shrink_recovery_free(&recovery);
			free_current_buffers(&current);
			break;
		}
		if (apply_recovery_write(fixture,&recovery) < 0) {
			failed |= check(0,group,label);
			aux_gpt_shrink_recovery_free(&recovery);
			free_current_buffers(&current);
			break;
		}
		aux_gpt_shrink_recovery_free(&recovery);
		free_current_buffers(&current);
	}
	if (observations < 3)
		failed |= check(0,group,label);
	if (expected && final_state != expected)
		failed |= check(0,group,label);
	return failed;
}

static int restore_fault_case(const shrink_fixture *fixture,
	const struct aux_gpt_shrink_journal *snapshot,
	uint8_t *const old_h[2],uint8_t *const old_e[2],
	uint8_t *const new_h[2],uint8_t *const new_e[2],
	int kind,unsigned index,int partial,unsigned state0,unsigned state1,
	int expected,const char *label)
{
	int failed = 0,fd,rc,err;

	if (set_disk_state(fixture,snapshot,old_h,old_e,new_h,new_e,
		state0,state1) < 0)
		return check(0,"MF2",label);
	fd = open(fixture->path,O_RDWR);
	if (fd < 0)
		return check(0,"MF2",label);
	reset_faults();
	if (kind == 0) {
		fail_write_list[0] = index;
		fail_write_count = 1;
		fail_write_partial = partial;
	} else if (kind == 1) {
		fail_fsync_at = index;
	} else if (kind == 2) {
		fail_read_at = index;
	} else {
		corrupt_read_after_writes = index;
	}
	errno = 0;
	rc = aux_gpt_shrink_restore(fd,snapshot);
	err = errno;
	reset_faults();
	close(fd);
	failed |= check_err(rc < 0,err,"MF2",label);
	failed += converge_after_recovery(fixture,snapshot,"MF2",label,expected);
	return failed;
}

static int track_finish(const char *group,const char *message)
{
	int failed = 0;

	track_alloc = 0;
	if (tracked_count) {
		fprintf(stderr,"gpt-shrink: [%s] %s: %zu live allocations\n",
			group,message,tracked_count);
		for (size_t i = 0; i < tracked_count; i++)
			__real_free(tracked[i]);
		tracked_count = 0;
		failed = 1;
	}
	return failed;
}

static int isolated(const char *group,const char *name,int (*fn)(void))
{
	pid_t pid = fork();
	int status;

	if (pid < 0)
		return check(0,group,"fork failed");
	check_count++;
	if (!pid) {
		int rc = fn();

		fflush(NULL);
		_exit(rc ? 1 : 0);
	}
	if (waitpid(pid,&status,0) < 0)
		return check(0,group,"waitpid failed");
	if (WIFEXITED(status) && WEXITSTATUS(status) == 0)
		return 0;
	if (WIFSIGNALED(status))
		fprintf(stderr,"gpt-shrink: [%s] %s crashed with signal %d\n",
			group,name,WTERMSIG(status));
	else
		fprintf(stderr,"gpt-shrink: [%s] %s failed with exit %d\n",
			group,name,WEXITSTATUS(status));
	failure_count++;
	return 1;
}

static int journal_scalars_equal(const struct aux_gpt_shrink_journal *a,
	const struct aux_gpt_shrink_journal *b)
{
	return a->version == b->version && a->generation == b->generation &&
		a->sector_size == b->sector_size &&
		!memcmp(a->disk_guid,b->disk_guid,16) &&
		!memcmp(a->userdata_guid,b->userdata_guid,16) &&
		a->old_userdata_last_lba == b->old_userdata_last_lba &&
		a->new_userdata_last_lba == b->new_userdata_last_lba &&
		a->fs_end_lba == b->fs_end_lba &&
		a->entry_count == b->entry_count &&
		a->entry_size == b->entry_size &&
		a->primary_header_offset == b->primary_header_offset &&
		a->primary_entries_offset == b->primary_entries_offset &&
		a->backup_header_offset == b->backup_header_offset &&
		a->backup_entries_offset == b->backup_entries_offset &&
		a->header_bytes == b->header_bytes &&
		a->entries_bytes == b->entries_bytes;
}

static int journal_buffers_equal(const struct aux_gpt_shrink_journal *a,
	const struct aux_gpt_shrink_journal *b)
{
	if (!a->primary_header || !a->primary_entries ||
		!a->backup_header || !a->backup_entries ||
		!b->primary_header || !b->primary_entries ||
		!b->backup_header || !b->backup_entries)
		return 0;
	return !memcmp(a->primary_header,b->primary_header,a->header_bytes) &&
		!memcmp(a->primary_entries,b->primary_entries,a->entries_bytes) &&
		!memcmp(a->backup_header,b->backup_header,a->header_bytes) &&
		!memcmp(a->backup_entries,b->backup_entries,a->entries_bytes);
}

static int basic_roundtrip(unsigned sector)
{
	shrink_fixture fixture;
	struct aux_gpt_shrink_plan *plan = NULL;
	struct aux_gpt_shrink_journal journal = {0},decoded = {0};
	uint8_t *encoded = NULL;
	gpt_entry part;
	gpt *table = NULL;
	size_t encoded_size = 0,record_size = 0;
	int fd = -1,failed = 0;

	if (make_shrink_fixture(&fixture,"basic",sector) < 0) {
		failed |= check(0,"BASIC","create shrink fixture");
		return failed;
	}
	fd = open(fixture.path,O_RDWR);
	if (fd < 0) {
		failed |= check(0,"BASIC","open fixture");
		goto out;
	}
	failed |= check(!aux_gpt_shrink_build(fd,fixture.fs_end,fixture.new_end,&plan),
		"BASIC","build shrink plan");
	if (!plan) {
		failed |= check(0,"BASIC","plan published");
		goto out;
	}
	failed |= check(!aux_gpt_shrink_journal(plan,&journal),"BASIC","copy journal");
	failed |= check(journal.sector_size == sector &&
		journal.old_userdata_last_lba == fixture.old_end &&
		journal.new_userdata_last_lba == fixture.new_end &&
		journal.fs_end_lba == fixture.fs_end,"BASIC","journal fields");
	failed |= check(!aux_gpt_shrink_snapshot_encode(&journal,&encoded,&encoded_size),
		"BASIC","encode snapshot");
	if (!encoded) {
		failed |= check(0,"BASIC","encoded snapshot present");
		goto out;
	}
	failed |= check(!aux_gpt_shrink_snapshot_size(encoded,4096U,&record_size) &&
		record_size == encoded_size,"BASIC","snapshot prefix length");
	failed |= check(!aux_gpt_shrink_snapshot_decode(encoded,encoded_size,&decoded),
		"BASIC","decode snapshot");
	failed |= check(journal_scalars_equal(&journal,&decoded) &&
		journal_buffers_equal(&journal,&decoded),"BASIC","snapshot round-trip");
	failed |= check(!aux_gpt_shrink_commit(plan),"BASIC","commit shrink");
	failed |= check(!gpt_load(fd,sector,&table) && !gpt_get(table,3,&part) &&
		part.last_lba == fixture.new_end,"BASIC","read committed userdata end");
	gpt_free(table),table = NULL;
	failed |= check(!aux_gpt_shrink_restore(fd,&journal),"BASIC","restore raw GPT");
	failed |= check(!gpt_load(fd,sector,&table) && !gpt_get(table,3,&part) &&
		part.last_lba == fixture.old_end,"BASIC","read restored userdata end");
	gpt_free(table),table = NULL;
	failed |= check(fcntl(fd,F_GETFD) >= 0,"BASIC","caller fd remains open");
out:
	aux_gpt_shrink_snapshot_free(&decoded);
	aux_gpt_shrink_free(plan);
	if (fd >= 0)
		close(fd);
	__real_free(encoded);
	unlink_fixture(&fixture);
	return failed;
}

static int basic_group(void)
{
	int failed = 0;

	failed += basic_roundtrip(4096U);
	failed += basic_roundtrip(512U);
	return failed;
}

static int mf4_group(void)
{
	static const unsigned sectors[] = {4096U,512U};
	int failed = 0;

	for (size_t i = 0; i < sizeof(sectors) / sizeof(*sectors); i++) {
		unsigned sector = sectors[i];
		shrink_fixture fixture;
		struct aux_gpt_shrink_plan *plan = NULL;
		test_part parts[2],noop_parts[1];
		uint8_t guid[16] = {0};
		uint64_t old_end,new_end,fs_end,first,neighbor_first,neighbor_last;
		char path[512],noop_path[512];
		int fd = -1,rc;

		if (make_shrink_fixture(&fixture,"mf4",sector) < 0) {
			failed |= check(0,"MF4","create fixture");
			continue;
		}
		old_end = fixture.old_end;
		new_end = fixture.new_end;
		fs_end = fixture.fs_end;
		first = fixture.userdata_first;
		neighbor_first = old_end - (sector == 4096U ? 100U : 1000U);
		neighbor_last = old_end + (sector == 4096U ? 500U : 5000U);
		memset(parts,0,sizeof(parts));
		parts[0] = (test_part){.index = 2,.first = neighbor_first,
			.last = neighbor_last,.name = "protected"};
		parts[0].type[0] = 0x20;
		guid[0] = 0x70;
		memcpy(parts[0].guid,guid,16);
		parts[1] = (test_part){.index = 3,.first = first,.last = old_end,
			.name = "userdata"};
		parts[1].type[0] = 0x21;
		memcpy(parts[1].guid,fixture.userdata_guid,16);
		memset(noop_parts,0,sizeof(noop_parts));
		noop_parts[0] = (test_part){.index = 3,.first = first,.last = new_end,
			.name = "userdata"};
		noop_parts[0].type[0] = 0x21;
		memcpy(noop_parts[0].guid,fixture.userdata_guid,16);
		{
			int tmp = make_temp_path("mf4-overlap",path,sizeof(path));

			if (tmp < 0) {
				failed |= check(0,"MF4","create overlap fixture");
				unlink_fixture(&fixture);
				continue;
			}
			close(tmp);
		}
		if (write_raw_gpt(path,sector,fixture.blocks,fixture.disk_guid,
			parts,2,128,128,1) < 0) {
			failed |= check(0,"MF4","write overlap fixture");
			unlink(path);
			unlink_fixture(&fixture);
			continue;
		}
		fd = open(path,O_RDWR);
		if (fd < 0) {
			failed |= check(0,"MF4","open overlap fixture");
			unlink(path);
			unlink_fixture(&fixture);
			continue;
		}
		reset_faults();
		errno = 0;
		rc = aux_gpt_shrink_build(fd,fs_end,new_end,&plan);
		failed |= check_err(rc < 0 && plan == NULL && errno == EINVAL,errno,
			"MF4","reject overlapping protected neighbor");
		if (plan)
			aux_gpt_shrink_free(plan);
		plan = NULL;
		close(fd);
		unlink(path);
		fd = open(fixture.path,O_RDWR);
		if (fd < 0) {
			failed |= check(0,"MF4","reopen fixture");
		} else {
			errno = 0;
			rc = aux_gpt_shrink_build(fd,first - 1U,new_end,&plan);
			failed |= check_err(rc < 0 && plan == NULL && errno == EINVAL,errno,
				"MF4","reject filesystem end before userdata");
			if (plan)
				aux_gpt_shrink_free(plan);
			plan = NULL;
			close(fd);
		}
		memset(&parts[0],0,sizeof(parts[0]));
		parts[1].last = fixture.blocks - 3U;
		{
			int tmp = make_temp_path("mf4-oob",path,sizeof(path));
			int ofd;

			if (tmp < 0) {
				failed |= check(0,"MF4","create oob fixture");
			} else {
				close(tmp);
				if (write_raw_gpt(path,sector,fixture.blocks,
					fixture.disk_guid,parts,2,128,128,1) < 0) {
					failed |= check(0,"MF4","write oob fixture");
				} else if ((ofd = open(path,O_RDWR)) < 0) {
					failed |= check(0,"MF4","open oob fixture");
				} else {
					errno = 0;
					rc = aux_gpt_shrink_build(ofd,fs_end,new_end,&plan);
					failed |= check_err(rc < 0 && plan == NULL,errno,
						"MF4","reject out-of-bounds old end");
					if (plan)
						aux_gpt_shrink_free(plan);
					plan = NULL;
					close(ofd);
				}
				unlink(path);
			}
		}
		{
			int tmp = make_temp_path("mf4-noop",noop_path,sizeof(noop_path));

			if (tmp < 0) {
				failed |= check(0,"MF4","create no-op fixture");
			} else {
				close(tmp);
				if (write_raw_gpt(noop_path,sector,fixture.blocks,
					fixture.disk_guid,noop_parts,1,128,128,1) < 0) {
					failed |= check(0,"MF4","write no-op fixture");
				} else if ((fd = open(noop_path,O_RDWR)) < 0) {
					failed |= check(0,"MF4","open no-op fixture");
				} else {
					errno = 0;
					rc = aux_gpt_shrink_build(fd,fs_end,new_end,&plan);
					failed |= check_err(rc < 0 && plan == NULL &&
						errno == EINVAL,errno,"MF4",
						"reject equal old and new userdata ends");
					if (plan)
						aux_gpt_shrink_free(plan);
					plan = NULL;
					close(fd);
				}
				unlink(noop_path);
			}
		}
		unlink_fixture(&fixture);
	}
	return failed;
}

static int mf5_inactive_case(unsigned sector)
{
	static const struct {
		unsigned userdata_index,inactive_index;
		const char *name;
	}cases[] = {
		{5U,3U,"userdata"},
		{3U,5U,"userdata"},
		{5U,3U,"stale"},
		{3U,5U,"stale"},
	};
	int failed = 0;

	for (size_t ci = 0; ci < sizeof(cases) / sizeof(*cases); ci++) {
		shrink_fixture fixture = {0};
		struct aux_gpt_shrink_plan *plan = NULL;
		struct aux_gpt_shrink_journal journal = {0},decoded = {0};
		uint8_t *encoded = NULL,*new_h[2] = {0},*new_e[2] = {0};
		uint8_t *old_h[2] = {0},*old_e[2] = {0};
		size_t encoded_size = 0;
		gpt *table = NULL,*probe = NULL;
		gpt_entry entry;
		struct aux_gpt_shrink_current current;
		struct aux_gpt_shrink_recovery recovery;
		int fd = -1,rc,err,failed_case = 0;

		if (make_inactive_fixture(&fixture,"mf5-inactive",sector,
			cases[ci].userdata_index,cases[ci].inactive_index,
			cases[ci].name) < 0) {
			failed |= check(0,"MF5","create inactive-slot fixture");
			continue;
		}
		fd = open(fixture.path,O_RDWR);
		if (fd < 0 ||
			aux_gpt_shrink_build(fd,fixture.fs_end,fixture.new_end,&plan) < 0 ||
			aux_gpt_shrink_journal(plan,&journal) < 0) {
			failed |= check(0,"MF5","build inactive-slot plan");
			goto next_case;
		}
		failed_case |= check(!aux_gpt_shrink_snapshot_encode(&journal,&encoded,
			&encoded_size) && encoded,"MF5","encode inactive-slot snapshot");
		failed_case |= check(!aux_gpt_shrink_snapshot_decode(encoded,encoded_size,
			&decoded),"MF5","decode inactive-slot snapshot");
		failed_case |= check(journal_scalars_equal(&journal,&decoded) &&
			journal_buffers_equal(&journal,&decoded),"MF5",
			"inactive-slot snapshot round-trip");
		failed_case |= check(!aux_gpt_shrink_commit(plan),"MF5",
			"commit inactive-slot plan");
		failed_case |= check(!gpt_load(fd,sector,&table) &&
			!gpt_get(table,cases[ci].userdata_index,&entry) &&
			entry.last_lba == fixture.new_end &&
			gpt_get(table,cases[ci].inactive_index,&entry) < 0 &&
			errno == ENOENT,"MF5","reopen inactive-slot userdata map");
		if (table)
			gpt_free(table),table = NULL;
		failed_case |= check(!read_current_from_disk(&fixture,&decoded,&current),
			"MF5","read inactive-slot committed state");
		memset(&recovery,0,sizeof(recovery));
		rc = aux_gpt_shrink_recover(&decoded,&current,&recovery);
		err = errno;
		failed_case |= check_err(rc == 0 && recovery.state ==
			AUX_GPT_SHRINK_RECOVERY_NEW,err,"MF5",
			"recover inactive-slot NEW state");
		aux_gpt_shrink_recovery_free(&recovery);
		free_current_buffers(&current);
		old_h[0] = (uint8_t *)decoded.primary_header;
		old_h[1] = (uint8_t *)decoded.backup_header;
		old_e[0] = (uint8_t *)decoded.primary_entries;
		old_e[1] = (uint8_t *)decoded.backup_entries;
		failed_case |= check(!read_disk_copy_buffers(&fixture,&decoded,new_h,new_e),
			"MF5","read inactive-slot new copies");
		if (set_disk_state(&fixture,&decoded,old_h,old_e,new_h,new_e,1,2) < 0) {
			failed_case |= check(0,"MF5","set inactive-slot torn state");
		} else {
			unsigned pstatus = 0;
			int lr;

			failed_case |= check(!read_current_from_disk(&fixture,&decoded,
				&current),"MF5","read inactive-slot torn state");
			memset(&recovery,0,sizeof(recovery));
			rc = aux_gpt_shrink_recover(&decoded,&current,&recovery);
			err = errno;
			failed_case |= check_err(rc == 0 && recovery.state ==
				AUX_GPT_SHRINK_RECOVERY_ROLLFORWARD &&
				recovery.write[1].valid && recovery.owned[1],err,"MF5",
				"recover inactive-slot torn backup");
			if (apply_recovery_write(&fixture,&recovery) < 0)
				failed_case |= check(0,"MF5","apply inactive-slot recovery");
			aux_gpt_shrink_recovery_free(&recovery);
			free_current_buffers(&current);
			lr = gpt_load_ex(fd,sector,GPT_LOAD_DEGRADED,&probe,&pstatus);
			failed_case |= check(lr == 0 && probe &&
				(pstatus & (GPT_STATUS_PRIMARY_VALID |
				GPT_STATUS_BACKUP_VALID)),"MF5",
				"converge inactive-slot recovery");
			if (probe)
				gpt_free(probe),probe = NULL;
		}
		failed_case |= check(!aux_gpt_shrink_restore(fd,&decoded),"MF5",
			"restore inactive-slot snapshot");
		failed_case |= check(!gpt_load(fd,sector,&table) &&
			!gpt_get(table,cases[ci].userdata_index,&entry) &&
			entry.last_lba == fixture.old_end &&
			gpt_get(table,cases[ci].inactive_index,&entry) < 0 &&
			errno == ENOENT,"MF5","reopen restored inactive-slot map");
		if (table)
			gpt_free(table),table = NULL;
		failed |= failed_case;
next_case:
		free_copy_buffers(new_h,new_e);
		aux_gpt_shrink_snapshot_free(&decoded);
		aux_gpt_shrink_free(plan);
		if (fd >= 0)
			close(fd);
		unlink_fixture(&fixture);
		__real_free(encoded);
	}
	return failed;
}

static int mf5_group(void)
{
	int failed = 0;

	for (unsigned pass = 0; pass < 1; pass++) {
		shrink_fixture fixture;
		struct aux_gpt_shrink_plan *plan = NULL;
		struct aux_gpt_shrink_journal journal = {0},decoded = {0};
		struct aux_gpt_shrink_journal expected = {0};
		uint8_t *encoded = NULL,*saved[4] = {0};
		uint8_t staging[4096] = {0};
		size_t encoded_size = 0,record_size = 0,staged_size = 0;
		int fd = -1;

		if (make_shrink_fixture(&fixture,"mf5",4096U) < 0) {
			failed |= check(0,"MF5","create 4 KiB fixture");
			break;
		}
		fd = open(fixture.path,O_RDWR);
		if (fd < 0) {
			failed |= check(0,"MF5","open fixture");
			unlink_fixture(&fixture);
			break;
		}
		failed |= check(!aux_gpt_shrink_build(fd,fixture.fs_end,
			fixture.new_end,&plan),"MF5","build plan");
		if (!plan) {
			failed |= check(0,"MF5","plan returned");
			goto cleanup;
		}
		failed |= check(!aux_gpt_shrink_journal(plan,&journal),"MF5","copy journal");
		expected = journal;
		saved[0] = __real_malloc(journal.header_bytes);
		saved[1] = __real_malloc(journal.entries_bytes);
		saved[2] = __real_malloc(journal.header_bytes);
		saved[3] = __real_malloc(journal.entries_bytes);
		if (!saved[0] || !saved[1] || !saved[2] || !saved[3]) {
			failed |= check(0,"MF5","allocate saved buffers");
			goto cleanup;
		}
		memcpy(saved[0],journal.primary_header,journal.header_bytes);
		memcpy(saved[1],journal.primary_entries,journal.entries_bytes);
		memcpy(saved[2],journal.backup_header,journal.header_bytes);
		memcpy(saved[3],journal.backup_entries,journal.entries_bytes);
		failed |= check(!aux_gpt_shrink_snapshot_encode(&journal,&encoded,
			&encoded_size),"MF5","encode snapshot");
		if (!encoded) {
			failed |= check(0,"MF5","encoded snapshot");
			goto cleanup;
		}
		failed |= check(!aux_gpt_shrink_snapshot_size(encoded,4096U,&record_size) &&
			record_size == encoded_size,"MF5","prefix carries record length");
		memcpy(staging,encoded,encoded_size < sizeof(staging) ?
			encoded_size : sizeof(staging));
		failed |= check(!aux_gpt_shrink_snapshot_size(staging,sizeof(staging),
			&staged_size) && staged_size == encoded_size,"MF5",
			"staging prefix carries record length");
		failed |= check(aux_gpt_shrink_snapshot_size(staging,sizeof(staging) + 1U,
			&staged_size) < 0,"MF5","staging rejects oversized page");
		staging[8] ^= 1U;
		failed |= check(aux_gpt_shrink_snapshot_size(staging,sizeof(staging),
			&staged_size) < 0,"MF5","staging rejects modified version");
		aux_gpt_shrink_snapshot_free(&decoded);
		aux_gpt_shrink_free(plan),plan = NULL;
		failed |= check(!aux_gpt_shrink_snapshot_decode(encoded,encoded_size,&decoded),
			"MF5","decode snapshot after plan restart");
		expected.primary_header = saved[0];
		expected.primary_entries = saved[1];
		expected.backup_header = saved[2];
		expected.backup_entries = saved[3];
		failed |= check(journal_scalars_equal(&expected,&decoded) &&
			journal_buffers_equal(&expected,&decoded),
			"MF5","round-trip all fields including fs_end_lba");
		failed |= check(decoded.fs_end_lba == fixture.fs_end,
			"MF5","decode preserves inclusive filesystem end");
cleanup:
		aux_gpt_shrink_snapshot_free(&decoded);
		aux_gpt_shrink_free(plan);
		if (fd >= 0)
			close(fd);
		__real_free(encoded);
		for (unsigned i = 0; i < 4; i++)
			__real_free(saved[i]);
		unlink_fixture(&fixture);
		break;
	}
	{
		static const unsigned sectors[] = {4096U,512U};

		for (size_t i = 0; i < sizeof(sectors) / sizeof(*sectors); i++) {
			unsigned sector = sectors[i];
			test_part parts[2];
			uint8_t zero_guid[16] = {0},userdata_guid[16] = {0x55};
			char path[512];
			int fd,rc;

			memset(parts,0,sizeof(parts));
			parts[0] = (test_part){.index = 3,.first = sector == 4096U ? 256U : 2048U,
				.last = sector == 4096U ? 10000U : 70000U,.name = "userdata"};
			parts[0].type[0] = 0x21;
			memcpy(parts[0].guid,userdata_guid,16);
			fd = make_temp_path("mf5-zero-guid",path,sizeof(path));
			if (fd < 0) {
				failed |= check(0,"MF5","create zero-guid fixture");
				continue;
			}
			close(fd);
			if (write_raw_gpt(path,sector,
				sector == 4096U ? 16384U : 131072U,zero_guid,
				parts,1,128,128,1) < 0) {
				failed |= check(0,"MF5","write zero-guid fixture");
				unlink(path);
				continue;
			}
			fd = open(path,O_RDWR);
			if (fd < 0) {
				failed |= check(0,"MF5","open zero-guid fixture");
				unlink(path);
				continue;
			}
			{
				struct aux_gpt_shrink_plan *plan = NULL;
				uint64_t fs_end = sector == 4096U ? 9000U : 60000U;
				uint64_t new_end = sector == 4096U ? 9983U : 69631U;

				errno = 0;
				rc = aux_gpt_shrink_build(fd,fs_end,new_end,&plan);
				failed |= check(rc < 0 && plan == NULL,"MF5",
					"reject zero disk GUID before publishing plan");
				if (plan)
					aux_gpt_shrink_free(plan);
			}
			close(fd);
			unlink(path);
		}
	}
	{
		test_part parts[2];
		uint8_t disk_guid[16] = {1},userdata_guid[16] = {2};
		char path[512];
		int fd,rc;

		memset(parts,0,sizeof(parts));
		parts[0] = (test_part){.index = 2,.first = 256U,.last = 1000U,.name = "protected"};
		parts[0].type[0] = 0x20;
		parts[0].guid[0] = 0x60;
		parts[1] = (test_part){.index = 3,.first = 2000U,.last = 10000U,
			.name = "userdata"};
		parts[1].type[0] = 0x21;
		memcpy(parts[1].guid,userdata_guid,16);
		fd = make_temp_path("mf5-many-entries",path,sizeof(path));
		if (fd < 0) {
			failed |= check(0,"MF5","create many-entry fixture");
		} else {
			close(fd);
			if (write_raw_gpt(path,4096U,16384U,disk_guid,parts,2,
				4097U,128U,1) < 0) {
				failed |= check(0,"MF5","write many-entry fixture");
			} else if ((fd = open(path,O_RDWR)) < 0) {
				failed |= check(0,"MF5","open many-entry fixture");
			} else {
				struct aux_gpt_shrink_plan *plan = NULL;

				errno = 0;
				rc = aux_gpt_shrink_build(fd,9000U,9983U,&plan);
				failed |= check(rc < 0 && plan == NULL,"MF5",
					"reject more than 4096 GPT entries before plan");
				if (plan)
					aux_gpt_shrink_free(plan);
				close(fd);
			}
			unlink(path);
		}
	}
	failed += mf5_inactive_case(4096U);
	failed += mf5_inactive_case(512U);
	return failed;
}

static int mf7_group(void)
{
	int failed = 0;
	shrink_fixture fixture;
	char path[512];
	int fd,rc;

	if (make_shrink_fixture(&fixture,"mf7",4096U) < 0) {
		failed |= check(0,"MF7","create fixture");
		return failed;
	}
	fd = make_temp_path("mf7-dual",path,sizeof(path));
	if (fd < 0) {
		failed |= check(0,"MF7","create dual-geometry fixture");
		unlink_fixture(&fixture);
		return failed;
	}
	close(fd);
	if (write_dual_gpt(path) < 0) {
		failed |= check(0,"MF7","write dual-geometry fixture");
		unlink_fixture(&fixture);
		return failed;
	}
	fd = open(path,O_RDWR);
	if (fd < 0) {
		failed |= check(0,"MF7","open dual-geometry fixture");
	} else {
		struct aux_gpt_shrink_plan *plan = NULL;

		reset_faults();
		errno = 0;
		rc = aux_gpt_shrink_build(fd,8000U,8191U,&plan);
		failed |= check_err(rc < 0 && plan == NULL && errno == EINVAL,errno,
			"MF7","reject conflicting valid image geometries");
		if (plan)
			aux_gpt_shrink_free(plan);
		close(fd);
	}
	unlink(path);
	fd = open(fixture.path,O_RDWR);
	if (fd < 0) {
		failed |= check(0,"MF7","reopen fixture");
		unlink_fixture(&fixture);
		return failed;
	}
	reset_faults();
	fake_block_mode = 1;
	fake_block_sector = 4096U;
	fake_block_blocks = fixture.blocks;
	fake_read_errno = EIO;
	{
		struct aux_gpt_shrink_plan *plan = NULL;

		errno = 0;
		rc = aux_gpt_shrink_build(fd,fixture.fs_end,fixture.new_end,&plan);
		failed |= check_err(rc < 0 && plan == NULL && errno == EIO,errno,
			"MF7","preserve EIO from real block geometry");
		failed |= check(write_calls == 0,"MF7","no writes on geometry failure");
		if (plan)
			aux_gpt_shrink_free(plan);
	}
	{
		struct aux_gpt_shrink_plan *plan = NULL;
		struct aux_gpt_shrink_journal journal = {0};
		int err,writes;

		reset_faults();
		fake_block_mode = 1;
		fake_block_sector = 4096U;
		fake_block_blocks = fixture.blocks;
		fake_block_physical = 4096U;
		fake_block_align_offset = 0;
		errno = 0;
		rc = aux_gpt_shrink_build(fd,fixture.fs_end,fixture.new_end,&plan);
		err = errno;
		failed |= check_err(rc == 0 && plan != NULL,err,"MF7",
			"accept supported block physical geometry");
		if (plan && aux_gpt_shrink_journal(plan,&journal) == 0) {
			fake_block_physical = 3072U;
			write_calls = 0;
			errno = 0;
			rc = aux_gpt_shrink_restore(fd,&journal);
			err = errno;
			writes = (int)write_calls;
			failed |= check_err(rc < 0 && writes == 0 && err == EINVAL,err,
				"MF7","reject unsupported physical geometry in restore");
			fake_block_physical = 4096U;
		}
		if (plan)
			aux_gpt_shrink_free(plan);
		reset_faults();
		fake_block_mode = 1;
		fake_block_sector = 4096U;
		fake_block_blocks = fixture.blocks;
		fake_block_physical = 3072U;
		plan = NULL;
		errno = 0;
		rc = aux_gpt_shrink_build(fd,fixture.fs_end,fixture.new_end,&plan);
		err = errno;
		failed |= check_err(rc < 0 && plan == NULL && err == EINVAL &&
			write_calls == 0,err,"MF7","reject non-power-of-two physical sector");
		if (plan)
			aux_gpt_shrink_free(plan);
		reset_faults();
		fake_block_mode = 1;
		fake_block_sector = 4096U;
		fake_block_blocks = fixture.blocks;
		fake_block_physical = 4096U;
		fake_block_align_offset = 512;
		plan = NULL;
		errno = 0;
		rc = aux_gpt_shrink_build(fd,fixture.fs_end,fixture.new_end,&plan);
		err = errno;
		failed |= check_err(rc < 0 && plan == NULL && err == EINVAL &&
			write_calls == 0,err,"MF7","reject nonzero alignment offset");
		if (plan)
			aux_gpt_shrink_free(plan);
	}
	reset_faults();
	close(fd);
	unlink_fixture(&fixture);

	{
		shrink_fixture fixture512 = {0};

		if (make_shrink_fixture(&fixture512,"mf7-512",512U) < 0) {
			failed |= check(0,"MF7","create 512 block fixture");
		} else {
			int fd512 = open(fixture512.path,O_RDWR);
			struct aux_gpt_shrink_plan *plan = NULL;

			if (fd512 < 0) {
				failed |= check(0,"MF7","open 512 block fixture");
			} else {
				reset_faults();
				fake_block_mode = 1;
				fake_block_sector = 512U;
				fake_block_blocks = fixture512.blocks;
				fake_block_physical = 4096U;
				fake_block_align_offset = 0;
				errno = 0;
				rc = aux_gpt_shrink_build(fd512,fixture512.fs_end,
					fixture512.new_end,&plan);
				failed |= check_err(rc == 0 && plan != NULL,errno,"MF7",
					"accept 512 logical with 4096 physical sector");
				if (plan)
					aux_gpt_shrink_free(plan);
				reset_faults();
				close(fd512);
			}
			unlink_fixture(&fixture512);
		}
	}

	{
		test_part parts[1];
		uint8_t disk_guid[16] = {9},userdata_guid[16] = {10};

		memset(parts,0,sizeof(parts));
		parts[0] = (test_part){.index = 3,.first = 256U,.last = 10000U,
			.name = "userdata"};
		parts[0].type[0] = 0x21;
		memcpy(parts[0].guid,userdata_guid,16);
		fd = make_temp_path("mf7-bad-crc",path,sizeof(path));
		if (fd < 0) {
			failed |= check(0,"MF7","create bad-CRC fixture");
		} else {
			close(fd);
			if (write_raw_gpt(path,4096U,16384U,disk_guid,parts,1,128,128,0) < 0 ||
				corrupt_primary_crc(path,4096U) < 0) {
				failed |= check(0,"MF7","write bad-CRC fixture");
			} else {
				struct aux_gpt_shrink_plan *plan = NULL;

				fd = open(path,O_RDWR);
				if (fd < 0) {
					failed |= check(0,"MF7","open bad-CRC fixture");
				} else {
					reset_faults();
					errno = 0;
					rc = aux_gpt_shrink_build(fd,9000U,9983U,&plan);
					failed |= check_err(rc < 0 && plan == NULL &&
						errno == EILSEQ,errno,"MF7",
						"preserve EILSEQ instead of masking with EINVAL");
					failed |= check(write_calls == 0,"MF7",
						"no writes on bad GPT");
					if (plan)
						aux_gpt_shrink_free(plan);
					close(fd);
				}
			}
			unlink(path);
		}
	}
	if (make_shrink_fixture(&fixture,"mf7-crc",4096U) >= 0) {
		if (corrupt_primary_crc(fixture.path,4096U) < 0) {
			failed |= check(0,"MF7","corrupt primary CRC");
		} else {
			struct aux_gpt_shrink_plan *plan = NULL;

			fd = open(fixture.path,O_RDWR);
			if (fd >= 0) {
				reset_faults();
				errno = 0;
				rc = aux_gpt_shrink_build(fd,fixture.fs_end,
					fixture.new_end,&plan);
				failed |= check_err(rc < 0 && plan == NULL &&
					errno == EILSEQ,errno,"MF7",
					"bad GPT CRC preserves EILSEQ with valid MBR");
				if (plan)
					aux_gpt_shrink_free(plan);
				close(fd);
			} else {
				failed |= check(0,"MF7","open corrupted fixture");
			}
		}
		unlink_fixture(&fixture);
	} else {
		failed |= check(0,"MF7","create CRC fixture");
	}
	return failed;
}

static int check_disk_region(const char *path,uint64_t offset,
	const void *expected,size_t size)
{
	uint8_t *data = __real_malloc(size);
	int fd,ok = 0;

	if (!data)
		return 0;
	fd = open(path,O_RDONLY);
	if (fd >= 0) {
		if (read_real(fd,data,size,offset) == 0)
			ok = !memcmp(data,expected,size);
		close(fd);
	}
	__real_free(data);
	return ok;
}

static int write_gapped_state(const shrink_fixture *fixture,
	const gapped_layout *layout,uint64_t primary_lba,uint64_t backup_lba)
{
	test_part parts[2];

	fixture_parts(fixture,parts);
	if (write_layout_gpt(fixture->path,fixture->sector,fixture->blocks,
		fixture->disk_guid,parts,2,128,128,primary_lba,backup_lba,
		layout->first_usable,layout->last_usable,1) < 0 ||
		write_fixture_sentinel(fixture->path,fixture->sector,
			fixture->neighbor_first) < 0)
		return -1;
	return 0;
}

static int mf1_relocated_case(unsigned sector)
{
	shrink_fixture fixture = {0};
	struct aux_gpt_shrink_plan *plan = NULL;
	struct aux_gpt_shrink_journal journal = {0};
	gapped_layout layout;
	int failed = 0;

	if (make_gapped_fixture(&fixture,&layout,"mf1-gap",sector) < 0) {
		failed |= check(0,"MF1","create gapped fixture");
		goto out;
	}
	{
		int fd = open(fixture.path,O_RDWR);

		if (fd < 0 ||
			aux_gpt_shrink_build(fd,fixture.fs_end,fixture.new_end,&plan) < 0 ||
			aux_gpt_shrink_journal(plan,&journal) < 0) {
			if (fd >= 0)
				close(fd);
			failed |= check(0,"MF1","build gapped journal");
			goto out;
		}
		close(fd);
	}
	for (unsigned copy = 0; copy < 2; copy++) {
		uint64_t new_lba = copy ? layout.backup_relocated : layout.primary_relocated;
		uint64_t header_off = copy ? journal.backup_header_offset :
			journal.primary_header_offset;
		uint64_t old_off = copy ? journal.backup_entries_offset :
			journal.primary_entries_offset;
		uint64_t peer_header_off = copy ? journal.primary_header_offset :
			journal.backup_header_offset;
		uint64_t peer_entries_off = copy ? journal.primary_entries_offset :
			journal.backup_entries_offset;
		const uint8_t *peer_header = copy ? journal.primary_header :
			journal.backup_header;
		const uint8_t *peer_entries = copy ? journal.primary_entries :
			journal.backup_entries;
		const char *label = copy ? "reject relocated backup GPT" :
			"reject relocated primary GPT";
		uint64_t current_lba = 0;
		int fd,rc,err,writes;

		if (write_gapped_state(&fixture,&layout,layout.primary_original,
			layout.backup_original) < 0 ||
			relocate_live_copy(&fixture,&journal,copy,new_lba,0x5aU) < 0) {
			failed |= check(0,"MF1",label);
			continue;
		}
		fd = open(fixture.path,O_RDWR);
		if (fd < 0) {
			failed |= check(0,"MF1",label);
			continue;
		}
		reset_faults();
		errno = 0;
		rc = aux_gpt_shrink_restore(fd,&journal);
		err = errno;
		writes = (int)write_calls;
		reset_faults();
		close(fd);
		failed |= check_err(rc < 0 && writes == 0 && err == EUCLEAN,err,
			"MF1",label);
		failed |= check(check_disk_pattern(fixture.path,old_off,
			journal.entries_bytes,0x5aU),"MF1",
			copy ? "relocated backup sentinel unchanged" :
			"relocated primary sentinel unchanged");
		failed |= check(check_disk_region(fixture.path,peer_header_off,
			peer_header,journal.header_bytes) &&
			check_disk_region(fixture.path,peer_entries_off,
			peer_entries,journal.entries_bytes),"MF1",
			copy ? "untouched primary unchanged" :
			"untouched backup unchanged");
		failed |= check(read_header_entries_lba(fixture.path,header_off,
			&current_lba) == 0 && current_lba == new_lba,"MF1",
			copy ? "relocated backup header preserved" :
			"relocated primary header preserved");
	}
out:
	aux_gpt_shrink_free(plan);
	unlink_fixture(&fixture);
	return failed;
}

static int mf1_capacity_case(const shrink_fixture *fixture,
	const struct aux_gpt_shrink_journal *journal,int64_t delta)
{
	char path[512];
	uint64_t blocks;
	int fd,rc,err,writes;

	if (delta < 0)
		blocks = fixture->blocks - (uint64_t)(-delta);
	else
		blocks = fixture->blocks + (uint64_t)delta;
	fd = make_temp_path("mf1-cap",path,sizeof(path));
	if (fd < 0)
		return check(0,"MF1","create capacity fixture");
	if (ftruncate(fd,(off_t)(blocks * fixture->sector)) < 0) {
		close(fd);
		unlink(path);
		return check(0,"MF1","resize capacity fixture");
	}
	close(fd);
	fd = open(path,O_RDWR);
	if (fd < 0) {
		unlink(path);
		return check(0,"MF1","open capacity fixture");
	}
	reset_faults();
	errno = 0;
	rc = aux_gpt_shrink_restore(fd,journal);
	err = errno;
	writes = (int)write_calls;
	reset_faults();
	close(fd);
	unlink(path);
	return check_err(rc < 0 && writes == 0 && err == EINVAL,err,"MF1",
		delta < 0 ? "reject smaller capacity without writes" :
		"reject larger capacity without writes");
}

static int mf1_mbr_case(const shrink_fixture *fixture,
	const struct aux_gpt_shrink_journal *journal,
	const uint8_t mbr[512],int expected,const char *label)
{
	int fd,rc,err,writes;

	fd = open(fixture->path,O_RDWR);
	if (fd < 0)
		return check(0,"MF1",label);
	if (write_real(fd,mbr,512,0) < 0 || __real_fsync(fd) < 0) {
		close(fd);
		return check(0,"MF1",label);
	}
	reset_faults();
	errno = 0;
	rc = aux_gpt_shrink_restore(fd,journal);
	err = errno;
	writes = (int)write_calls;
	reset_faults();
	close(fd);
	return check_err(rc < 0 && writes == 0 && err == expected,err,"MF1",label);
}

static int mf1_group(void)
{
	static const unsigned sectors[] = {4096U,512U};
	int failed = 0;

	for (size_t i = 0; i < sizeof(sectors) / sizeof(*sectors); i++) {
		unsigned sector = sectors[i];
		shrink_fixture fixture;
		struct aux_gpt_shrink_plan *plan = NULL;
		struct aux_gpt_shrink_journal journal = {0},snap = {0};
		char path[512];
		uint8_t other_guid[16];
		int fd = -1,rc,err,writes;

		failed += mf1_relocated_case(sector);
		if (make_shrink_fixture(&fixture,"mf1",sector) < 0) {
			failed |= check(0,"MF1","create fixture");
			continue;
		}
		fd = open(fixture.path,O_RDWR);
		if (fd < 0 ||
			aux_gpt_shrink_build(fd,fixture.fs_end,fixture.new_end,&plan) < 0 ||
			aux_gpt_shrink_journal(plan,&journal) < 0 ||
			snapshot_from_plan(plan,&snap,NULL,NULL) < 0) {
			failed |= check(0,"MF1","prepare shrink plan and snapshot");
			goto next_sector;
		}
		close(fd),fd = -1;
		memcpy(other_guid,fixture.disk_guid,16);
		other_guid[0] ^= 1U;
		{
			int tmp = make_temp_path("mf1-wrong",path,sizeof(path));

			if (tmp < 0) {
				failed |= check(0,"MF1","create wrong-disk fixture");
			} else {
				close(tmp);
				if (write_fixture_like(&fixture,path,other_guid,
					fixture.neighbor_first,fixture.neighbor_last,
					fixture.userdata_first,fixture.old_end) < 0 ||
					write_fixture_sentinel(path,sector,fixture.neighbor_first) < 0) {
					failed |= check(0,"MF1","write wrong-disk fixture");
				} else if ((fd = open(path,O_RDWR)) < 0) {
					failed |= check(0,"MF1","open wrong-disk fixture");
				} else {
					reset_faults();
					errno = 0;
					rc = aux_gpt_shrink_restore(fd,&journal);
					err = errno;
					writes = (int)write_calls;
					failed |= check_err(rc < 0 && writes == 0,err,
						"MF1","reject restore on wrong disk without writes");
					failed |= check(check_fixture_sentinel(path,sector,
						fixture.neighbor_first),"MF1",
						"protected sentinel unchanged on wrong disk");
					close(fd),fd = -1;
				}
				unlink(path);
			}
		}
		{
			uint64_t neighbor_first = fixture.neighbor_first + sector;
			uint64_t neighbor_last = fixture.neighbor_last + sector;
			int tmp = make_temp_path("mf1-layout",path,sizeof(path));

			if (tmp < 0) {
				failed |= check(0,"MF1","create changed-layout fixture");
			} else {
				close(tmp);
				if (write_fixture_like(&fixture,path,fixture.disk_guid,
					neighbor_first,neighbor_last,fixture.userdata_first,
					fixture.old_end) < 0 ||
					write_fixture_sentinel(path,sector,neighbor_first) < 0) {
					failed |= check(0,"MF1","write changed-layout fixture");
				} else if ((fd = open(path,O_RDWR)) < 0) {
					failed |= check(0,"MF1","open changed-layout fixture");
				} else {
					reset_faults();
					errno = 0;
					rc = aux_gpt_shrink_restore(fd,&journal);
					err = errno;
					writes = (int)write_calls;
					failed |= check_err(rc < 0 && writes == 0,err,
						"MF1","reject restore after layout change without writes");
					failed |= check(check_fixture_sentinel(path,sector,
						neighbor_first),"MF1",
						"protected sentinel unchanged on layout change");
					close(fd),fd = -1;
				}
				unlink(path);
			}
		}
		{
			struct aux_gpt_shrink_journal bad = journal;

			bad.primary_entries_offset += sector;
			fd = open(fixture.path,O_RDWR);
			if (fd < 0) {
				failed |= check(0,"MF1","open fixture for offset test");
			} else {
				reset_faults();
				errno = 0;
				rc = aux_gpt_shrink_restore(fd,&bad);
				err = errno;
				writes = (int)write_calls;
				failed |= check_err(rc < 0 && writes == 0,err,
					"MF1","reject inconsistent journal offsets without writes");
				failed |= check(check_fixture_sentinel(fixture.path,sector,
					fixture.neighbor_first),"MF1",
					"protected sentinel unchanged on bad offsets");
				close(fd),fd = -1;
			}
		}
		{
			fd = open(fixture.path,O_RDWR | O_APPEND);
			if (fd < 0) {
				failed |= check(0,"MF1","open append-mode fixture");
			} else {
				reset_faults();
				errno = 0;
				rc = aux_gpt_shrink_restore(fd,&journal);
				err = errno;
				writes = (int)write_calls;
				failed |= check_err(rc < 0 && writes == 0 && err == EINVAL,err,
					"MF1","reject append-mode restore");
				close(fd),fd = -1;
			}
			fd = open(fixture.path,O_RDWR | O_APPEND);
			if (fd < 0) {
				failed |= check(0,"MF1","open append-mode build fixture");
			} else {
				struct aux_gpt_shrink_plan *bad_plan = NULL;

				reset_faults();
				errno = 0;
				rc = aux_gpt_shrink_build(fd,fixture.fs_end,
					fixture.new_end,&bad_plan);
				err = errno;
				failed |= check_err(rc < 0 && bad_plan == NULL &&
					err == EINVAL,err,"MF1","reject append-mode build");
				if (bad_plan)
					aux_gpt_shrink_free(bad_plan);
				close(fd),fd = -1;
			}
		}
		{
			struct aux_gpt_shrink_current current;
			struct aux_gpt_shrink_recovery recovery;

			memset(&current,0,sizeof(current));
			current.sector_size = snap.sector_size;
			for (unsigned copy = 0; copy < 2; copy++) {
				current.copy[copy].valid = true;
				current.copy[copy].header_offset = copy ?
					snap.backup_header_offset : snap.primary_header_offset;
				current.copy[copy].entries_offset = copy ?
					snap.backup_entries_offset : snap.primary_entries_offset;
				current.copy[copy].header_bytes = snap.header_bytes;
				current.copy[copy].entries_bytes = snap.entries_bytes;
				current.copy[copy].header = copy ?
					snap.backup_header : snap.primary_header;
				current.copy[copy].entries = copy ?
					snap.backup_entries : snap.primary_entries;
			}
			current.copy[0].entries_offset += sector;
			memset(&recovery,0,sizeof(recovery));
			errno = 0;
			rc = aux_gpt_shrink_recover(&snap,&current,&recovery);
			err = errno;
			failed |= check_err(rc < 0 && !recovery.write[0].valid &&
				!recovery.write[1].valid,err,"MF1",
				"recovery rejects inconsistent live offsets");
			aux_gpt_shrink_recovery_free(&recovery);
		}
		failed += mf1_capacity_case(&fixture,&journal,1);
		failed += mf1_capacity_case(&fixture,&journal,-1);
		{
			uint8_t mbr[512],bad[512];
			int mfd = open(fixture.path,O_RDONLY);
			int ok = mfd >= 0 && read_real(mfd,mbr,sizeof(mbr),0) == 0;

			if (mfd >= 0)
				close(mfd);
			if (!ok) {
				failed |= check(0,"MF1","read protective MBR");
			} else {
				memcpy(bad,mbr,sizeof(bad));
				bad[450U + 16U] = 0x83U;
				failed += mf1_mbr_case(&fixture,&journal,bad,EROFS,
					"reject hybrid PMBR without writes");
				memset(bad,0,sizeof(bad));
				bad[450] = 0x83U;
				bad[510] = 0x55U;
				bad[511] = 0xaaU;
				failed += mf1_mbr_case(&fixture,&journal,bad,EILSEQ,
					"reject non-protective MBR without writes");
				mfd = open(fixture.path,O_RDWR);
				if (mfd < 0 || write_real(mfd,mbr,sizeof(mbr),0) < 0 ||
					__real_fsync(mfd) < 0)
					failed |= check(0,"MF1","restore protective MBR");
				if (mfd >= 0)
					close(mfd);
			}
		}
next_sector:
		if (fd >= 0)
			close(fd);
		aux_gpt_shrink_snapshot_free(&snap);
		aux_gpt_shrink_free(plan);
		unlink_fixture(&fixture);
	}
	return failed;
}

static int child_mismatch_leak(void)
{
	struct aux_gpt_shrink_recovery recovery = {0};
	int failed = 0,rc,err;

	reset_faults();
	track_begin();
	errno = 0;
	rc = aux_gpt_shrink_recover(g_snapshot,g_mismatch_current,&recovery);
	err = errno;
	failed |= check_err(rc < 0 && err == EUCLEAN,err,"MF6",
		"reject mismatched backup identity");
	failed |= track_finish("MF6","recovery backup mismatch leak");
	aux_gpt_shrink_recovery_free(&recovery);
	return failed;
}

static int child_alloc_fail(void)
{
	struct aux_gpt_shrink_recovery recovery = {0};
	int failed = 0,rc,err;

	reset_faults();
	malloc_calls = 0;
	malloc_fail_at = g_alloc_fail_at;
	track_begin();
	errno = 0;
	rc = aux_gpt_shrink_recover(g_snapshot,g_current,&recovery);
	err = errno;
	failed |= check_err(rc < 0 && err == ENOMEM,err,"MF6",
		"allocation failure preserves ENOMEM");
	failed |= track_finish("MF6","recovery allocation failure leak");
	aux_gpt_shrink_recovery_free(&recovery);
	return failed;
}

static int child_encode_null(void)
{
	uint8_t *out = NULL;
	size_t size = 0;
	int rc,err;

	errno = 0;
	rc = aux_gpt_shrink_snapshot_encode(NULL,&out,&size);
	err = errno;
	return check_err(rc < 0 && out == NULL && size == 0 && err == EINVAL,err,
		"MF6","encode rejects NULL journal");
}

static int mf6_group(void)
{
	shrink_fixture fixture;
	struct aux_gpt_shrink_plan *plan = NULL;
	struct aux_gpt_shrink_journal snap = {0};
	struct aux_gpt_shrink_current current,mismatch;
	uint8_t *bad_header = NULL;
	int failed = 0,fd = -1;

	if (make_shrink_fixture(&fixture,"mf6",4096U) < 0) {
		failed |= check(0,"MF6","create fixture");
		return failed;
	}
	fd = open(fixture.path,O_RDWR);
	if (fd < 0 || aux_gpt_shrink_build(fd,fixture.fs_end,fixture.new_end,&plan) < 0 ||
		snapshot_from_plan(plan,&snap,NULL,NULL) < 0) {
		failed |= check(0,"MF6","prepare snapshot");
		goto out;
	}
	memset(&current,0,sizeof(current));
	current.sector_size = snap.sector_size;
	for (unsigned copy = 0; copy < 2; copy++) {
		current.copy[copy].valid = true;
		current.copy[copy].header_offset = copy ?
			snap.backup_header_offset : snap.primary_header_offset;
		current.copy[copy].entries_offset = copy ?
			snap.backup_entries_offset : snap.primary_entries_offset;
		current.copy[copy].header_bytes = snap.header_bytes;
		current.copy[copy].entries_bytes = snap.entries_bytes;
		current.copy[copy].header = copy ? snap.backup_header : snap.primary_header;
		current.copy[copy].entries = copy ? snap.backup_entries : snap.primary_entries;
	}
	mismatch = current;
	bad_header = __real_malloc(snap.header_bytes);
	if (!bad_header) {
		failed |= check(0,"MF6","allocate mismatched header");
		goto out;
	}
	memcpy(bad_header,snap.backup_header,snap.header_bytes);
	bad_header[56] ^= 1U;
	put32(bad_header + 16,0);
	put32(bad_header + 16,crc32(bad_header,92));
	mismatch.copy[1].header = bad_header;
	g_snapshot = &snap;
	g_current = &current;
	g_mismatch_current = &mismatch;
	failed += isolated("MF6","backup identity leak",child_mismatch_leak);
	g_alloc_fail_at = 1;
	failed += isolated("MF6","allocation failure 1",child_alloc_fail);
	g_alloc_fail_at = 2;
	failed += isolated("MF6","allocation failure 2",child_alloc_fail);
	failed += isolated("MF6","encode NULL journal",child_encode_null);
out:
	__real_free(bad_header);
	aux_gpt_shrink_snapshot_free(&snap);
	aux_gpt_shrink_free(plan);
	if (fd >= 0)
		close(fd);
	unlink_fixture(&fixture);
	return failed;
}

static int reset_shrink_fixture_file(const shrink_fixture *fixture)
{
	test_part parts[2];

	fixture_parts(fixture,parts);
	return write_raw_gpt(fixture->path,fixture->sector,fixture->blocks,
		fixture->disk_guid,parts,2,128,128,1);
}

static int reverse_restore_case(const shrink_fixture *fixture,
	const struct aux_gpt_shrink_journal *snapshot,
	uint8_t *const old_h[2],uint8_t *const old_e[2],
	uint8_t *const new_h[2],uint8_t *const new_e[2])
{
	uint8_t *bad_h[2] = {0},*bad_e[2] = {0};
	int fd,rc,err,writes,failed = 0;

	if (set_disk_state(fixture,snapshot,old_h,old_e,new_h,new_e,1,0) < 0)
		return check(0,"MF2","prepare reverse split restore");
	fd = open(fixture->path,O_RDWR);
	if (fd < 0)
		return check(0,"MF2","open reverse split restore");
	reset_faults();
	errno = 0;
	rc = aux_gpt_shrink_restore(fd,snapshot);
	err = errno;
	writes = (int)write_calls;
	reset_faults();
	close(fd);
	failed |= check_err(rc < 0 && writes == 0 && err == EUCLEAN,err,"MF2",
		"restore rejects reverse split without writes");
	if (read_disk_copy_buffers(fixture,snapshot,bad_h,bad_e) < 0) {
		failed |= check(0,"MF2","read reverse split copies");
	} else {
		failed |= check(!memcmp(bad_h[0],new_h[0],snapshot->header_bytes) &&
			!memcmp(bad_e[0],new_e[0],snapshot->entries_bytes) &&
			!memcmp(bad_h[1],old_h[1],snapshot->header_bytes) &&
			!memcmp(bad_e[1],old_e[1],snapshot->entries_bytes),"MF2",
			"reverse split raw copies unchanged");
		free_copy_buffers(bad_h,bad_e);
	}
	failed |= check(check_fixture_sentinel(fixture->path,fixture->sector,
		fixture->neighbor_first),"MF2","reverse split sentinel unchanged");
	return failed;
}

static int repair_fault_case(const shrink_fixture *fixture,unsigned sector,
	unsigned damaged_copy,unsigned position,int persistent)
{
	gpt *table = NULL,*probe = NULL,*strict = NULL;
	unsigned status = 0,probe_status = 0,source = damaged_copy ^ 1U;
	uint64_t header_offset = damaged_copy ?
		(fixture->blocks - 1U) * sector : sector;
	uint8_t valid_byte = 0,damaged_byte;
	int fd,rc,err,failed = 0;

	if (reset_shrink_fixture_file(fixture) < 0)
		return check(0,"MF2","reset repair fixture");
	fd = open(fixture->path,O_RDWR);
	if (fd < 0)
		return check(0,"MF2","open repair fixture");
	if (read_real(fd,&valid_byte,1,header_offset + 16U) < 0) {
		close(fd);
		return check(0,"MF2","read repair header crc");
	}
	damaged_byte = valid_byte ^ 1U;
	if (write_real(fd,&damaged_byte,1,header_offset + 16U) < 0 ||
		__real_fsync(fd) < 0) {
		close(fd);
		return check(0,"MF2","damage repair header");
	}
	if (gpt_load_ex(fd,sector,GPT_LOAD_DEGRADED,&table,&status) < 0 || !table ||
		!(status & (1U << source)) || (status & (1U << damaged_copy))) {
		failed |= check(0,"MF2","load sole valid repair source");
		goto out;
	}
	if (gpt_repair(table,source) < 0) {
		failed |= check(0,"MF2","stage repair from sole valid copy");
		goto out;
	}
	if (gpt_set_last_lba(table,3,fixture->new_end) < 0) {
		failed |= check(0,"MF2","stage last-lba edit during repair");
		goto out;
	}
	reset_faults();
	fail_write_list[0] = position;
	fail_write_count = 1;
	if (persistent)
		fail_write_from = position;
	fail_write_partial = 1;
	write_calls = 0;
	errno = 0;
	rc = gpt_commit(table);
	err = errno;
	reset_faults();
	failed |= check_err(rc < 0 && err == (persistent ? EUCLEAN : EIO),err,
		"MF2",persistent ? "repair persistent undo reports failure" :
		"repair write failure reports error");
	gpt_free(table),table = NULL;
	if (gpt_load_ex(fd,sector,GPT_LOAD_DEGRADED,&probe,&probe_status) < 0 ||
		!probe || !(probe_status & (GPT_STATUS_PRIMARY_VALID |
		GPT_STATUS_BACKUP_VALID))) {
		failed |= check(0,"MF2",persistent ?
			"repair persistent undo preserves a valid copy" :
			"repair undo preserves a valid copy");
		goto out;
	}
	{
		unsigned survivor = (probe_status & GPT_STATUS_PRIMARY_VALID) ? 0U : 1U;
		gpt_entry entry;

		if (!persistent)
			failed |= check(gpt_get(probe,3,&entry) == 0 &&
				entry.last_lba == fixture->old_end,"MF2",
				"repair undo restores original userdata end");
		if (gpt_repair(probe,survivor) < 0 ||
			gpt_commit(probe) < 0 ||
			gpt_load(fd,sector,&strict) < 0 || !strict) {
			failed |= check(0,"MF2","repair fault convergence");
		} else {
			failed |= check(1,"MF2","repair fault convergence");
		}
	}
out:
	if (strict)
		gpt_free(strict);
	if (probe)
		gpt_free(probe);
	if (table)
		gpt_free(table);
	close(fd);
	return failed;
}

static int repair_revert_fault_case(const shrink_fixture *fixture,unsigned sector,
	unsigned damaged_copy,unsigned position,int persistent)
{
	gpt *table = NULL,*probe = NULL;
	unsigned status = 0,probe_status = 0,source = damaged_copy ^ 1U;
	uint64_t header_offset = damaged_copy ?
		(fixture->blocks - 1U) * sector : sector;
	uint8_t valid_byte = 0,damaged_byte;
	int fd,rc,err,failed = 0;

	if (reset_shrink_fixture_file(fixture) < 0)
		return check(0,"MF2","reset repair revert fixture");
	fd = open(fixture->path,O_RDWR);
	if (fd < 0)
		return check(0,"MF2","open repair revert fixture");
	if (read_real(fd,&valid_byte,1,header_offset + 16U) < 0) {
		close(fd);
		return check(0,"MF2","read repair revert header crc");
	}
	damaged_byte = valid_byte ^ 1U;
	if (write_real(fd,&damaged_byte,1,header_offset + 16U) < 0 ||
		__real_fsync(fd) < 0) {
		close(fd);
		return check(0,"MF2","damage repair revert header");
	}
	if (gpt_load_ex(fd,sector,GPT_LOAD_DEGRADED,&table,&status) < 0 || !table ||
		!(status & (1U << source)) || (status & (1U << damaged_copy))) {
		failed |= check(0,"MF2","load sole valid repair revert source");
		goto out;
	}
	if (gpt_repair(table,source) < 0 || gpt_set_last_lba(table,3,fixture->new_end) < 0 ||
		gpt_commit(table) < 0) {
		failed |= check(0,"MF2","commit repair before revert test");
		goto out;
	}
	reset_faults();
	fail_write_list[0] = position;
	fail_write_count = 1;
	if (persistent)
		fail_write_from = position;
	fail_write_partial = 1;
	write_calls = 0;
	errno = 0;
	rc = gpt_revert(table);
	err = errno;
	reset_faults();
	failed |= check_err(rc < 0 && err == (persistent ? EUCLEAN : EIO),err,
		"MF2",persistent ? "repair revert persistent undo reports failure" :
		"repair revert write failure reports error");
	gpt_free(table),table = NULL;
	if (gpt_load_ex(fd,sector,GPT_LOAD_DEGRADED,&probe,&probe_status) < 0 || !probe ||
		!(probe_status & (GPT_STATUS_PRIMARY_VALID |
		GPT_STATUS_BACKUP_VALID))) {
		failed |= check(0,"MF2","repair revert preserves a valid copy");
	} else {
		failed |= check(1,"MF2","repair revert preserves a valid copy");
	}
out:
	if (probe)
		gpt_free(probe);
	if (table)
		gpt_free(table);
	close(fd);
	return failed;
}

static int mf2_repair_case(unsigned sector)
{
	shrink_fixture fixture = {0};
	int failed = 0;

	if (make_shrink_fixture(&fixture,"mf2-repair",sector) < 0)
		return check(0,"MF2","create repair fixture");
	for (unsigned damaged = 0; damaged < 2; damaged++)
		for (unsigned pos = 1; pos <= 4; pos++) {
			failed += repair_fault_case(&fixture,sector,damaged,pos,0);
			failed += repair_fault_case(&fixture,sector,damaged,pos,1);
			failed += repair_revert_fault_case(&fixture,sector,damaged,pos,0);
			failed += repair_revert_fault_case(&fixture,sector,damaged,pos,1);
		}
	unlink_fixture(&fixture);
	return failed;
}

static int mf2_group(void)
{
	static const unsigned sectors[] = {4096U,512U};
	static const int write_expected[4] = {
		AUX_GPT_SHRINK_RECOVERY_NEW,AUX_GPT_SHRINK_RECOVERY_NEW,
		AUX_GPT_SHRINK_RECOVERY_NEW,AUX_GPT_SHRINK_RECOVERY_OLD};
	static const int fsync_expected[2] = {
		AUX_GPT_SHRINK_RECOVERY_NEW,AUX_GPT_SHRINK_RECOVERY_OLD};
	static const int read_expected[4] = {
		AUX_GPT_SHRINK_RECOVERY_NEW,AUX_GPT_SHRINK_RECOVERY_NEW,
		AUX_GPT_SHRINK_RECOVERY_OLD,AUX_GPT_SHRINK_RECOVERY_OLD};
	static const struct {
		unsigned state0,state1;
		int reject,state,write_copy,old_target;
	}cases[] = {
		{0,0,0,AUX_GPT_SHRINK_RECOVERY_OLD,-1,0},
		{1,1,0,AUX_GPT_SHRINK_RECOVERY_NEW,-1,0},
		{0,1,0,AUX_GPT_SHRINK_RECOVERY_ROLLFORWARD,0,0},
		{1,0,1,0,-1,0},
		{0,2,0,AUX_GPT_SHRINK_RECOVERY_ROLLBACK,1,1},
		{1,2,0,AUX_GPT_SHRINK_RECOVERY_ROLLFORWARD,1,0},
		{2,0,0,AUX_GPT_SHRINK_RECOVERY_ROLLBACK,0,1},
		{2,1,0,AUX_GPT_SHRINK_RECOVERY_ROLLFORWARD,0,0},
		{2,2,1,0,-1,0},
	};
	int failed = 0;

	for (size_t si = 0; si < sizeof(sectors) / sizeof(*sectors); si++) {
		unsigned sector = sectors[si];
		shrink_fixture fixture;
		struct aux_gpt_shrink_plan *plan = NULL;
		struct aux_gpt_shrink_journal snap = {0};
		uint8_t *new_h[2] = {0},*new_e[2] = {0};
		uint8_t *old_h[2] = {0},*old_e[2] = {0};
		char label[128];

		failed += mf2_repair_case(sector);
		if (make_shrink_fixture(&fixture,"mf2",sector) < 0 ||
			prepare_plan_snapshot(&fixture,&plan,&snap) < 0) {
			failed |= check(0,"MF2","prepare fixture, plan and snapshot");
			goto cleanup;
		}
		if (aux_gpt_shrink_commit(plan) < 0 ||
			read_disk_copy_buffers(&fixture,&snap,new_h,new_e) < 0) {
			failed |= check(0,"MF2","commit plan and read new copies");
			goto cleanup;
		}
		old_h[0] = (uint8_t *)snap.primary_header;
		old_h[1] = (uint8_t *)snap.backup_header;
		old_e[0] = (uint8_t *)snap.primary_entries;
		old_e[1] = (uint8_t *)snap.backup_entries;
		for (unsigned pos = 1; pos <= 4; pos++) {
			snprintf(label,sizeof(label),"restore write failure %u",pos);
			failed += restore_fault_case(&fixture,&snap,old_h,old_e,
				new_h,new_e,0,pos,0,1,1,write_expected[pos - 1],label);
		}
		for (unsigned pos = 1; pos <= 2; pos++) {
			snprintf(label,sizeof(label),"restore fsync failure %u",pos);
			failed += restore_fault_case(&fixture,&snap,old_h,old_e,
				new_h,new_e,1,pos,0,1,1,fsync_expected[pos - 1],label);
		}
		for (unsigned pos = 1; pos <= 4; pos++) {
			snprintf(label,sizeof(label),"restore readback failure %u",pos);
			failed += restore_fault_case(&fixture,&snap,old_h,old_e,
				new_h,new_e,2,pos,0,1,1,read_expected[pos - 1],label);
		}
		for (unsigned corrupt = 0; corrupt < 2; corrupt++) {
			unsigned threshold = corrupt ? 4U : 2U;
			int expected = corrupt ? AUX_GPT_SHRINK_RECOVERY_OLD :
				AUX_GPT_SHRINK_RECOVERY_NEW;

			snprintf(label,sizeof(label),"restore readback corruption %u",threshold);
			failed += restore_fault_case(&fixture,&snap,old_h,old_e,
				new_h,new_e,3,threshold,0,1,1,expected,label);
		}
		failed += restore_fault_case(&fixture,&snap,old_h,old_e,new_h,new_e,
			0,1,1,2,1,AUX_GPT_SHRINK_RECOVERY_NEW,
			"restore preserves sole good backup");
		failed += reverse_restore_case(&fixture,&snap,old_h,old_e,new_h,new_e);
		{
			int fd,rc,err,lr;
			gpt *table = NULL,*probe = NULL;
			unsigned status = 0;
			gpt_entry entry;

			if (set_disk_state(&fixture,&snap,old_h,old_e,new_h,new_e,1,1) < 0) {
				failed |= check(0,"MF2","prepare transaction state");
			} else if ((fd = open(fixture.path,O_RDWR)) < 0) {
				failed |= check(0,"MF2","open transaction fixture");
			} else {
				if (gpt_load(fd,sector,&table) < 0 ||
					gpt_get(table,2,&entry) < 0 ||
					gpt_set_attributes(table,2,entry.attributes ^ 1U) < 0) {
					failed |= check(0,"MF2","prepare GPT transaction");
				} else {
					reset_faults();
					fail_write_list[0] = 4;
					fail_write_count = 1;
					fail_write_from = 5;
					fail_write_partial = 1;
					write_calls = 0;
					errno = 0;
					rc = gpt_commit(table);
					err = errno;
					reset_faults();
					failed |= check_err(rc < 0 && err == EUCLEAN,err,
						"MF2","transaction reports failed undo");
					lr = gpt_load_ex(fd,sector,GPT_LOAD_DEGRADED,&probe,&status);
					failed |= check(lr == 0 && (status &
						(GPT_STATUS_PRIMARY_VALID | GPT_STATUS_BACKUP_VALID)),
						"MF2","transaction undo preserves a valid GPT copy");
				}
				if (table)
					gpt_free(table);
				if (probe)
					gpt_free(probe);
				close(fd);
			}
		}
		for (size_t ci = 0; ci < sizeof(cases) / sizeof(*cases); ci++) {
			struct aux_gpt_shrink_current current;
			struct aux_gpt_shrink_recovery recovery;
			int rc,err,expected_final;

			if (set_disk_state(&fixture,&snap,old_h,old_e,new_h,new_e,
				cases[ci].state0,cases[ci].state1) < 0) {
				failed |= check(0,"MF2","set recovery matrix state");
				continue;
			}
			reset_faults();
			if (read_current_from_disk(&fixture,&snap,&current) < 0) {
				failed |= check(0,"MF2","read recovery matrix state");
				continue;
			}
			memset(&recovery,0,sizeof(recovery));
			errno = 0;
			rc = aux_gpt_shrink_recover(&snap,&current,&recovery);
			err = errno;
			if (cases[ci].reject) {
				failed |= check_err(rc < 0 && !recovery.write[0].valid &&
					!recovery.write[1].valid,err,"MF2",
					"recovery rejects reverse or double-invalid split");
				aux_gpt_shrink_recovery_free(&recovery);
				free_current_buffers(&current);
				continue;
			}
			failed |= check(rc == 0 && (int)recovery.state == cases[ci].state,
				"MF2","recovery state matrix");
			if (cases[ci].write_copy >= 0) {
				unsigned copy = (unsigned)cases[ci].write_copy;
				const uint8_t *target_h = cases[ci].old_target ?
					old_h[copy] : new_h[copy];
				const uint8_t *target_e = cases[ci].old_target ?
					old_e[copy] : new_e[copy];

				failed |= check(recovery.write[copy].valid &&
					!recovery.write[copy ^ 1U].valid &&
					recovery.write[copy].header_offset == copy_header_offset(&snap,copy) &&
					recovery.write[copy].entries_offset == copy_entries_offset(&snap,copy) &&
					recovery.write[copy].header_bytes == snap.header_bytes &&
					recovery.write[copy].entries_bytes == snap.entries_bytes &&
					!memcmp(recovery.write[copy].header,target_h,snap.header_bytes) &&
					!memcmp(recovery.write[copy].entries,target_e,snap.entries_bytes) &&
					recovery.owned[copy] == (cases[ci].old_target ? false : true),
					"MF2","recovery write binds live offsets and target bytes");
				if (apply_recovery_write(&fixture,&recovery) < 0)
					failed |= check(0,"MF2","apply recovery write");
			} else {
				failed |= check(!recovery.write[0].valid &&
					!recovery.write[1].valid && !recovery.owned[0] &&
					!recovery.owned[1],"MF2","terminal recovery has no writes");
			}
			aux_gpt_shrink_recovery_free(&recovery);
			free_current_buffers(&current);
			if (cases[ci].state == AUX_GPT_SHRINK_RECOVERY_OLD ||
				cases[ci].state == AUX_GPT_SHRINK_RECOVERY_NEW)
				expected_final = cases[ci].state;
			else if (cases[ci].state == AUX_GPT_SHRINK_RECOVERY_ROLLBACK)
				expected_final = AUX_GPT_SHRINK_RECOVERY_OLD;
			else
				expected_final = AUX_GPT_SHRINK_RECOVERY_NEW;
			failed += converge_after_recovery(&fixture,&snap,"MF2",
				"recovery matrix convergence",expected_final);
		}
cleanup:
		free_copy_buffers(new_h,new_e);
		aux_gpt_shrink_snapshot_free(&snap);
		aux_gpt_shrink_free(plan);
		unlink_fixture(&fixture);
	}
	return failed;
}

static int child_encode_missing_buffer(void)
{
	struct aux_gpt_shrink_journal journal = *g_snapshot;
	uint8_t *out = NULL;
	size_t size = 0;
	int rc,err;

	journal.primary_header = NULL;
	errno = 0;
	rc = aux_gpt_shrink_snapshot_encode(&journal,&out,&size);
	err = errno;
	__real_free(out);
	return check_err(rc < 0,err,"MF3","encode rejects missing embedded buffer");
}

static int child_recover_missing_buffer(void)
{
	struct aux_gpt_shrink_current current;
	struct aux_gpt_shrink_recovery recovery;
	int rc,err;

	memset(&current,0,sizeof(current));
	current.sector_size = g_snapshot->sector_size;
	for (unsigned copy = 0; copy < 2; copy++) {
		current.copy[copy].valid = true;
		current.copy[copy].header_offset = copy ?
			g_snapshot->backup_header_offset : g_snapshot->primary_header_offset;
		current.copy[copy].entries_offset = copy ?
			g_snapshot->backup_entries_offset : g_snapshot->primary_entries_offset;
		current.copy[copy].header_bytes = g_snapshot->header_bytes;
		current.copy[copy].entries_bytes = g_snapshot->entries_bytes;
		current.copy[copy].header = copy ?
			g_snapshot->backup_header : g_snapshot->primary_header;
		current.copy[copy].entries = copy ?
			g_snapshot->backup_entries : g_snapshot->primary_entries;
	}
	current.copy[0].header = NULL;
	memset(&recovery,0,sizeof(recovery));
	errno = 0;
	rc = aux_gpt_shrink_recover(g_snapshot,&current,&recovery);
	err = errno;
	aux_gpt_shrink_recovery_free(&recovery);
	return check_err(rc < 0 && err == EINVAL,err,"MF3",
		"recovery rejects missing current buffer");
}

static int mf3_group(void)
{
	shrink_fixture fixture;
	struct aux_gpt_shrink_plan *plan = NULL;
	struct aux_gpt_shrink_journal snap = {0};
	uint8_t *encoded = NULL,*scratch = NULL,*bad_header = NULL;
	size_t encoded_size = 0,ph,pe,bh,be,ud_off_p = SIZE_MAX,ud_off_b = SIZE_MAX;
	int failed = 0;

	if (make_shrink_fixture(&fixture,"mf3",4096U) < 0) {
		failed |= check(0,"MF3","prepare snapshot");
		goto out;
	}
	{
		int fd = open(fixture.path,O_RDWR);

		if (fd < 0 ||
			aux_gpt_shrink_build(fd,fixture.fs_end,fixture.new_end,&plan) < 0 ||
			snapshot_from_plan(plan,&snap,&encoded,&encoded_size) < 0) {
			if (fd >= 0)
				close(fd);
			failed |= check(0,"MF3","encode and decode snapshot");
			goto out;
		}
		close(fd);
	}
	ph = TEST_FIXED;
	pe = ph + snap.header_bytes;
	bh = pe + snap.entries_bytes;
	be = bh + snap.header_bytes;
	if (encoded_size != be + snap.entries_bytes + 4U) {
		failed |= check(0,"MF3","snapshot layout");
		goto out;
	}
	for (uint32_t i = 0; i < snap.entry_count; i++) {
		size_t p = pe + (size_t)i * snap.entry_size;
		size_t b = be + (size_t)i * snap.entry_size;

		if (!memcmp(encoded + p + 16,snap.userdata_guid,16))
			ud_off_p = p;
		if (!memcmp(encoded + b + 16,snap.userdata_guid,16))
			ud_off_b = b;
	}
	if (ud_off_p == SIZE_MAX || ud_off_b == SIZE_MAX) {
		failed |= check(0,"MF3","locate snapshot userdata entry");
		goto out;
	}
	for (unsigned mutation = 0; mutation < 7; mutation++) {
		const char *message;

		scratch = __real_malloc(encoded_size);
		if (!scratch) {
			failed |= check(0,"MF3","allocate mutation copy");
			goto out;
		}
		memcpy(scratch,encoded,encoded_size);
		switch (mutation) {
		case 0:
			scratch[ph + 16] ^= 1U;
			message = "reject embedded header CRC mismatch";
			break;
		case 1:
			put32(scratch + ph + 12,(uint32_t)snap.header_bytes + 1U);
			message = "reject embedded GPT header size";
			break;
		case 2:
			scratch[pe + 32] ^= 1U;
			message = "reject embedded entries CRC mismatch";
			break;
		case 3:
			put64(scratch + ph + 32,1U);
			put32(scratch + ph + 16,0);
			put32(scratch + ph + 16,crc32(scratch + ph,92));
			message = "reject non-reciprocal GPT LBAs";
			break;
		case 4:
			scratch[ud_off_b + 40] ^= 1U;
			put32(scratch + bh + 88,crc32(scratch + be,
				(size_t)snap.entry_count * snap.entry_size));
			put32(scratch + bh + 16,0);
			put32(scratch + bh + 16,crc32(scratch + bh,92));
			message = "reject disagreeing GPT entry arrays";
			break;
		case 5:
			scratch[ph + 56] ^= 1U;
			scratch[bh + 56] ^= 1U;
			put32(scratch + ph + 16,0);
			put32(scratch + ph + 16,crc32(scratch + ph,92));
			put32(scratch + bh + 16,0);
			put32(scratch + bh + 16,crc32(scratch + bh,92));
			message = "reject disk GUID mismatch";
			break;
		default:
			scratch[ud_off_p + 16] ^= 1U;
			scratch[ud_off_b + 16] ^= 1U;
			put32(scratch + ph + 88,crc32(scratch + pe,
				(size_t)snap.entry_count * snap.entry_size));
			put32(scratch + bh + 88,crc32(scratch + be,
				(size_t)snap.entry_count * snap.entry_size));
			put32(scratch + ph + 16,0);
			put32(scratch + ph + 16,crc32(scratch + ph,92));
			put32(scratch + bh + 16,0);
			put32(scratch + bh + 16,crc32(scratch + bh,92));
			message = "reject userdata GUID mismatch";
			break;
		}
		snapshot_rewrite_crc(scratch,encoded_size);
		failed += expect_decode_fail(scratch,encoded_size,message);
		__real_free(scratch),scratch = NULL;
	}
	{
		struct aux_gpt_shrink_journal bad = snap;
		uint8_t *bad_out = NULL;
		size_t bad_size = 0;
		int rc,err;

		bad_header = __real_malloc(snap.header_bytes);
		if (!bad_header) {
			failed |= check(0,"MF3","allocate bad header");
			goto out;
		}
		memcpy(bad_header,snap.primary_header,snap.header_bytes);
		bad_header[16] ^= 1U;
		bad.primary_header = bad_header;
		errno = 0;
		rc = aux_gpt_shrink_snapshot_encode(&bad,&bad_out,&bad_size);
		err = errno;
		failed |= check_err(rc < 0,err,"MF3",
			"encode validates embedded GPT buffers");
		__real_free(bad_out);
	}
	g_snapshot = &snap;
	failed += isolated("MF3","encode missing embedded buffer",
		child_encode_missing_buffer);
	failed += isolated("MF3","recover missing current buffer",
		child_recover_missing_buffer);
out:
	__real_free(scratch);
	__real_free(bad_header);
	__real_free(encoded);
	aux_gpt_shrink_snapshot_free(&snap);
	aux_gpt_shrink_free(plan);
	unlink_fixture(&fixture);
	return failed;
}

static int r3_fixture_cleanup_case(void)
{
	shrink_fixture fixture = {0};
	const char *saved;
	char root[600] = {0},longdir[600] = {0};
	char full[800] = {0},truncated[512] = {0};
	char dirs[8][600];
	char path[512];
	const char *text = "keep-me";
	size_t text_len = strlen(text);
	unsigned dir_count = 0,length = 0;
	uint8_t data[32];
	struct stat st;
	bool sentinel_owned = false;
	int fd = -1,rc,failed = 0;

	if (!tmpdir || strlen(tmpdir) + 32U >= 500U)
		return check(0,"R3","tmpdir short enough for truncation test");
	saved = tmpdir;
	rc = snprintf(root,sizeof(root),"%s/r3-cleanup.XXXXXX",saved);
	if (rc < 0 || (size_t)rc >= sizeof(root) || !mkdtemp(root))
		return check(0,"R3","create private temp directory");
	snprintf(longdir,sizeof(longdir),"%s",root);
	length = (unsigned)strlen(longdir);
	while (length < 500U) {
		unsigned remaining = 500U - length;
		unsigned chunk;

		if (remaining < 2U) {
			failed |= check(0,"R3","build long tmpdir");
			goto cleanup;
		}
		chunk = remaining - 1U;
		if (chunk > 200U)
			chunk = remaining == 202U ? 199U : 200U;
		if (length + 1U + chunk >= sizeof(longdir) - 1U ||
			dir_count >= sizeof(dirs) / sizeof(*dirs)) {
			failed |= check(0,"R3","build long tmpdir");
			goto cleanup;
		}
		longdir[length++] = '/';
		for (unsigned i = 0; i < chunk; i++)
			longdir[length++] = 'a';
		longdir[length] = '\0';
		memcpy(dirs[dir_count],longdir,length + 1U);
		if (mkdir(dirs[dir_count],0700) < 0) {
			failed |= check_err(0,errno,"R3","create long tmpdir");
			goto cleanup;
		}
		dir_count++;
	}
	rc = snprintf(full,sizeof(full),"%s/%s.XXXXXX",longdir,"r3-sentinel");
	if (length != 500U || rc < 0 || (size_t)rc <= 511U ||
		snprintf(truncated,sizeof(truncated),"%s/%s.XXXXXX",longdir,
			"r3-sentinel") <= 0 || strlen(truncated) != 511U) {
		failed |= check(0,"R3","construct truncated path");
		goto cleanup;
	}
	fd = open(truncated,O_RDWR | O_CREAT | O_EXCL,0600);
	if (fd < 0) {
		failed |= check_err(0,errno,"R3","create sentinel exclusively");
		goto cleanup;
	}
	sentinel_owned = true;
	if (write_real(fd,text,text_len,0) < 0 || __real_fsync(fd) < 0) {
		failed |= check_err(0,errno,"R3","write truncated sentinel");
		close(fd),fd = -1;
		goto cleanup;
	}
	close(fd),fd = -1;
	tmpdir = longdir;
	path[0] = 'x';
	fd = make_temp_path("r3-sentinel",path,sizeof(path));
	failed |= check_err(fd < 0 && path[0] == '\0',errno,"R3",
		"keep temp path empty on truncated name");
	if (fd >= 0)
		close(fd);
	fd = -1;
	rc = make_shrink_fixture(&fixture,"r3-sentinel",4096U);
	failed |= check(rc < 0 && !fixture.owned && fixture.path[0] == '\0',"R3",
		"fixture not owned after failed creation");
	unlink_fixture(&fixture);
	{
		shrink_fixture ownerless = {0};

		snprintf(ownerless.path,sizeof(ownerless.path),"%s",truncated);
		ownerless.owned = false;
		unlink_fixture(&ownerless);
	}
	fd = open(truncated,O_RDONLY);
	rc = fd >= 0 && fstat(fd,&st) == 0 && st.st_size == (off_t)text_len &&
		read_real(fd,data,text_len,0) == 0;
	if (fd >= 0)
		close(fd);
	fd = -1;
	failed |= check(rc && !memcmp(data,text,text_len),"R3",
		"truncated sentinel file unchanged");
	failed |= check(stat(root,&st) == 0 && S_ISDIR(st.st_mode) &&
		stat(dirs[dir_count - 1U],&st) == 0 && S_ISDIR(st.st_mode),"R3",
		"owned sentinel directory survives");
	{
		char missing[700];

		snprintf(missing,sizeof(missing),"%s/r3-does-not-exist",root);
		tmpdir = missing;
		path[0] = 'x';
		fd = make_temp_path("r3-sentinel",path,sizeof(path));
		failed |= check_err(fd < 0 && path[0] == '\0',errno,"R3",
			"keep temp path empty on failed mkstemp");
		if (fd >= 0)
			close(fd);
		fd = -1;
		tmpdir = saved;
	}
cleanup:
	tmpdir = saved;
	if (fd >= 0)
		close(fd);
	if (sentinel_owned && truncated[0])
		(void)unlink(truncated);
	for (unsigned i = dir_count; i > 0; i--)
		(void)rmdir(dirs[i - 1U]);
	if (root[0])
		(void)rmdir(root);
	return failed;
}

static int child_null_last_lba(void)
{
	int rc,err;

	errno = 0;
	rc = gpt_set_last_lba(NULL,0,0);
	err = errno;
	return check_err(rc < 0 && err == EINVAL,err,"R3",
		"gpt_set_last_lba rejects NULL table");
}

static int r3_group(void)
{
	int failed = 0;

	failed += r3_fixture_cleanup_case();
	failed += isolated("R3","NULL last-lba table",child_null_last_lba);
	return failed;
}

int main(int argc,char **argv)
{
	int failed = 0,matched = 0;
	const char *filter;

	if (argc < 2 || argc > 3) {
		fprintf(stderr,"usage: %s <tmpdir> [group]\n",argv[0]);
		return 2;
	}
	tmpdir = argv[1];
	filter = argc == 3 ? argv[2] : NULL;
	if (!filter || !strcmp(filter,"basic")) {
		failed += basic_group();
		matched = 1;
	}
	if (!filter || !strcmp(filter,"mf1")) {
		failed += mf1_group();
		matched = 1;
	}
	if (!filter || !strcmp(filter,"mf2")) {
		failed += mf2_group();
		matched = 1;
	}
	if (!filter || !strcmp(filter,"mf3")) {
		failed += mf3_group();
		matched = 1;
	}
	if (!filter || !strcmp(filter,"mf4")) {
		failed += mf4_group();
		matched = 1;
	}
	if (!filter || !strcmp(filter,"mf5")) {
		failed += mf5_group();
		matched = 1;
	}
	if (!filter || !strcmp(filter,"mf6")) {
		failed += mf6_group();
		matched = 1;
	}
	if (!filter || !strcmp(filter,"mf7")) {
		failed += mf7_group();
		matched = 1;
	}
	if (!filter || !strcmp(filter,"r3")) {
		failed += r3_group();
		matched = 1;
	}
	if (filter && !matched) {
		fprintf(stderr,"gpt-shrink: unknown group %s\n",filter);
		return 2;
	}
	if (!failed)
		puts("gpt-shrink tests passed");
	printf("gpt-shrink: checks=%u failures=%u\n",check_count,failure_count);
	return failed != 0;
}
