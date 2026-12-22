/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include <auxinstall/gpt-shrink.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <gpt.h>

#define BLKSSZGET 0x1268U
#define BLKGETSIZE64 0x80081272U
#define BLKALIGNOFF 0x127aU
#define BLKPBSZGET 0x127bU
#define SHRINK_GPT_HEADER_SIZE 92U
#define SHRINK_GPT_ENTRY_SIZE 128U
#define SHRINK_GPT_MAX_BYTES (16U * 1024U * 1024U)
#define SHRINK_MAX_ENTRIES 4096U
#define SHRINK_MIN_BLOCKS 6U

#define SNAPSHOT_FIXED 148U
#define SNAP_OFF_MAGIC 0U
#define SNAP_OFF_VERSION 8U
#define SNAP_OFF_FIXED 10U
#define SNAP_OFF_GENERATION 12U
#define SNAP_OFF_SECTOR 20U
#define SNAP_OFF_ENTRY_COUNT 24U
#define SNAP_OFF_ENTRY_SIZE 28U
#define SNAP_OFF_OLD_END 32U
#define SNAP_OFF_NEW_END 40U
#define SNAP_OFF_FS_END 48U
#define SNAP_OFF_PRIMARY_HEADER 56U
#define SNAP_OFF_PRIMARY_ENTRIES 64U
#define SNAP_OFF_BACKUP_HEADER 72U
#define SNAP_OFF_BACKUP_ENTRIES 80U
#define SNAP_OFF_HEADER_BYTES 88U
#define SNAP_OFF_ENTRIES_BYTES 96U
#define SNAP_OFF_DISK_GUID 104U
#define SNAP_OFF_USERDATA_GUID 120U
#define SNAP_OFF_RESERVED32 136U
#define SNAP_OFF_RESERVED64 140U

typedef struct shrink_geom {
	uint64_t blocks,first_usable,last_usable;
}shrink_geom;

typedef struct gpt_copy_info {
	uint32_t header_size,entry_count,entry_size;
	uint64_t entries_lba,first_usable,last_usable,bytes,padded;
	uint8_t disk_guid[16];
}gpt_copy_info;

struct aux_gpt_shrink_plan {
	int fd;
	gpt *table;
	size_t userdata_index;
	struct aux_gpt_shrink_journal journal;
	bool committed;
};

static uint32_t crc32c(uint32_t crc,const void *data,size_t size)
{
	const uint8_t *bytes = data;

	while (size--) {
		crc ^= *bytes++;
		for (unsigned bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0x82f63b78U & -(crc & 1U));
	}
	return crc;
}

static uint32_t crc32_ieee_update(uint32_t crc,const void *data,size_t size)
{
	const uint8_t *bytes = data;

	while (size--) {
		crc ^= *bytes++;
		for (unsigned bit = 0; bit < 8; bit++)
			crc = (crc >> 1) ^ (0xedb88320U & -(crc & 1U));
	}
	return crc;
}

static uint32_t crc32_ieee(const void *data,size_t size)
{
	return crc32_ieee_update(UINT32_MAX,data,size) ^ UINT32_MAX;
}

static uint32_t gpt_header_crc(const uint8_t *header,size_t size)
{
	static const uint8_t zero[4];
	uint32_t crc = UINT32_MAX;

	crc = crc32_ieee_update(crc,header,16);
	crc = crc32_ieee_update(crc,zero,sizeof(zero));
	crc = crc32_ieee_update(crc,header + 20,size - 20);
	return crc ^ UINT32_MAX;
}

static uint16_t load16(const uint8_t *data)
{
	return (uint16_t)data[0] | (uint16_t)data[1] << 8;
}

static uint32_t load32(const uint8_t *data)
{
	return (uint32_t)data[0] | (uint32_t)data[1] << 8 |
		(uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
}

static uint64_t load64(const uint8_t *data)
{
	uint64_t value = 0;

	for (unsigned i = 0; i < 8; i++)
		value |= (uint64_t)data[i] << (i * 8);
	return value;
}

static void store16(uint8_t *data,uint16_t value)
{
	data[0] = (uint8_t)value;
	data[1] = (uint8_t)(value >> 8);
}

static void store32(uint8_t *data,uint32_t value)
{
	for (unsigned i = 0; i < 4; i++)
		data[i] = (uint8_t)(value >> (i * 8));
}

static void store64(uint8_t *data,uint64_t value)
{
	for (unsigned i = 0; i < 8; i++)
		data[i] = (uint8_t)(value >> (i * 8));
}

static bool zero_bytes(const uint8_t *data,size_t size)
{
	for (size_t i = 0; i < size; i++)
		if (data[i])
			return false;
	return true;
}

static bool entry_active(const uint8_t *entry)
{
	return !zero_bytes(entry,16);
}

static bool gpt_name_is(const uint8_t *entry,const char *name)
{
	size_t length = strlen(name);

	if (length > 36U)
		return false;
	for (size_t i = 0; i < length; i++) {
		uint16_t code = load16(entry + 56U + i * 2U);

		if (code != (uint8_t)name[i])
			return false;
	}
	for (size_t i = length; i < 36U; i++)
		if (load16(entry + 56U + i * 2U))
			return false;
	return true;
}

static int fail(int error)
{
	errno = error;
	return -1;
}

static int transfer(int fd,void *data,size_t size,uint64_t offset,bool write)
{
	uint8_t *bytes = data;

	/* Deliberately use the descriptor's normal page-cache path. The public API
	 * does not claim raw or O_DIRECT media readback semantics. */
	while (size) {
		ssize_t count = write ? pwrite(fd,bytes,size,(off_t)offset) :
			pread(fd,bytes,size,(off_t)offset);

		if (count < 0 && errno == EINTR)
			continue;
		if (count < 0)
			return -1;
		if (!count)
			return fail(EIO);
		bytes += count;
		offset += (uint64_t)count;
		size -= (size_t)count;
	}
	return 0;
}

static int check_fd_flags(int fd)
{
	int flags;

	if (fd < 0)
		return fail(EBADF);
	flags = fcntl(fd,F_GETFL);
	if (flags < 0)
		return -1;
	if (flags & O_APPEND)
		return fail(EINVAL);
	return 0;
}

static bool probe_error_fatal(int error)
{
	switch (error) {
	case EINVAL:
	case EILSEQ:
	case ENODATA:
	case ENOTBLK:
		return false;
	default:
		return true;
	}
}

static int detect_table(int fd,gpt **table,unsigned *sector)
{
	static const unsigned sectors[] = {4096U,2048U,1024U,512U};
	struct stat st;
	gpt *found = NULL;
	unsigned found_sector = 0;
	int saved = 0;

	if (fstat(fd,&st) < 0)
		return -1;
	if (S_ISBLK(st.st_mode)) {
		gpt *candidate = NULL;

		if (gpt_load(fd,0,&candidate) < 0)
			return -1;
		if (gpt_get_geometry(candidate,&found_sector,NULL,NULL,NULL,NULL,NULL) < 0) {
			int error = errno;

			gpt_free(candidate);
			return fail(error);
		}
		*table = candidate;
		*sector = found_sector;
		return 0;
	}
	if (!S_ISREG(st.st_mode))
		return fail(ENOTBLK);
	for (size_t i = 0; i < sizeof(sectors) / sizeof(*sectors); i++) {
		gpt *candidate = NULL;

		if (!gpt_load(fd,sectors[i],&candidate)) {
			if (found) {
				gpt_free(found);
				gpt_free(candidate);
				return fail(EINVAL);
			}
			found = candidate;
			found_sector = sectors[i];
			continue;
		}
		int error = errno;

		if (probe_error_fatal(error)) {
			gpt_free(found);
			return fail(error);
		}
		if (error == EILSEQ)
			saved = EILSEQ;
		else if (error == ENODATA && saved != EILSEQ)
			saved = ENODATA;
		else if (error == EINVAL && !saved)
			saved = EINVAL;
	}
	if (found) {
		*table = found;
		*sector = found_sector;
		return 0;
	}
	return fail(saved ? saved : EILSEQ);
}

static int snapshot_region(int fd,gpt_region region,uint8_t **out)
{
	uint8_t *data;

	*out = NULL;
	data = malloc(region.size);
	if (!data)
		return fail(ENOMEM);
	if (transfer(fd,data,region.size,region.offset,false) < 0) {
		int error = errno;

		free(data);
		return fail(error);
	}
	*out = data;
	return 0;
}

static int compare_region(int fd,const uint8_t *expected,gpt_region region)
{
	uint8_t *actual;
	int error;

	actual = malloc(region.size);
	if (!actual)
		return fail(ENOMEM);
	/* This compares through transfer(), so it may read cached file pages. */
	if (transfer(fd,actual,region.size,region.offset,false) < 0)
		error = errno;
	else if (memcmp(actual,expected,region.size))
		error = ESTALE;
	else
		error = 0;
	free(actual);
	return error ? fail(error) : 0;
}

static int userdata_index(gpt *table,size_t *index,gpt_entry *entry)
{
	bool found = false;

	for (size_t i = 0; i < gpt_count(table); i++) {
		gpt_entry current;

		if (gpt_get(table,i,&current) < 0) {
			if (errno == ENOENT)
				continue;
			return -1;
		}
		if (strcmp(current.name,"userdata"))
			continue;
		if (found)
			return fail(EINVAL);
		found = true;
		*index = i;
		if (entry)
			*entry = current;
	}
	return found ? 0 : fail(ENOENT);
}

static int gpt_header_check(const uint8_t *header,unsigned sector_size,
	uint64_t blocks,unsigned copy,uint64_t header_offset,size_t header_bytes,
	gpt_copy_info *out)
{
	gpt_copy_info info;
	uint64_t header_lba,alternate_lba,start,end,entry_blocks,disk_bytes;
	uint32_t header_size;

	if (!header || !out || copy > 1 ||
		sector_size < 512U || sector_size > 65536U ||
		(sector_size & (sector_size - 1U)) || blocks < SHRINK_MIN_BLOCKS ||
		blocks > UINT64_MAX / sector_size || header_bytes != sector_size)
		return fail(EINVAL);
	header_lba = copy ? blocks - 1U : 1U;
	alternate_lba = copy ? 1U : blocks - 1U;
	disk_bytes = blocks * sector_size;
	if (header_offset != header_lba * sector_size ||
		header_offset + header_bytes > disk_bytes ||
		memcmp(header,"EFI PART",8) || load32(header + 8) != 0x10000U)
		return fail(EILSEQ);
	memset(&info,0,sizeof(info));
	header_size = load32(header + 12);
	if (header_size < SHRINK_GPT_HEADER_SIZE || header_size > sector_size ||
		load32(header + 20) ||
		load32(header + 16) != gpt_header_crc(header,header_size))
		return fail(EILSEQ);
	if (load64(header + 24) != header_lba || load64(header + 32) != alternate_lba)
		return fail(EILSEQ);
	info.first_usable = load64(header + 40);
	info.last_usable = load64(header + 48);
	if (info.first_usable < 3U || info.first_usable > info.last_usable ||
		info.last_usable >= blocks - 2U)
		return fail(EILSEQ);
	memcpy(info.disk_guid,header + 56,16);
	if (zero_bytes(info.disk_guid,16))
		return fail(EILSEQ);
	info.entries_lba = load64(header + 72);
	info.entry_count = load32(header + 80);
	info.entry_size = load32(header + 84);
	if (!info.entry_count || info.entry_count > SHRINK_MAX_ENTRIES ||
		info.entry_size < SHRINK_GPT_ENTRY_SIZE || (info.entry_size & 7U) ||
		info.entry_count > SHRINK_GPT_MAX_BYTES / info.entry_size)
		return fail(EILSEQ);
	info.bytes = (uint64_t)info.entry_count * info.entry_size;
	if (info.bytes > UINT64_MAX - (sector_size - 1U))
		return fail(EILSEQ);
	info.padded = (info.bytes + sector_size - 1U) & ~(uint64_t)(sector_size - 1U);
	if (info.bytes > SIZE_MAX)
		return fail(EILSEQ);
	entry_blocks = info.padded / sector_size;
	if (copy) {
		start = info.last_usable + 1U;
		end = header_lba;
	} else {
		start = 2U;
		end = info.first_usable;
	}
	if (!entry_blocks || start >= end || info.entries_lba < start ||
		info.entries_lba >= end || entry_blocks > end - info.entries_lba ||
		info.entries_lba > UINT64_MAX / sector_size)
		return fail(EILSEQ);
	info.header_size = header_size;
	*out = info;
	return 0;
}

static bool gpt_header_sealed(const uint8_t *header,size_t limit)
{
	uint32_t header_size;

	if (!header || limit < SHRINK_GPT_HEADER_SIZE ||
		memcmp(header,"EFI PART",8) || load32(header + 8) != 0x10000U)
		return false;
	header_size = load32(header + 12);
	if (header_size < SHRINK_GPT_HEADER_SIZE || header_size > limit)
		return false;
	return load32(header + 16) == gpt_header_crc(header,header_size);
}

static int gpt_copy_check(const uint8_t *header,const uint8_t *entries,
	unsigned sector_size,uint64_t blocks,unsigned copy,
	uint64_t header_offset,uint64_t entries_offset,
	size_t header_bytes,size_t entries_bytes,gpt_copy_info *out)
{
	gpt_copy_info info;
	uint64_t disk_bytes;

	if (!header || !entries || !out || copy > 1 ||
		entries_bytes > AUX_GPT_SHRINK_SNAPSHOT_MAX)
		return fail(EINVAL);
	if (gpt_header_check(header,sector_size,blocks,copy,header_offset,
		header_bytes,&info) < 0)
		return -1;
	disk_bytes = blocks * sector_size;
	if (info.padded != entries_bytes ||
		info.entries_lba * sector_size != entries_offset ||
		entries_offset + entries_bytes > disk_bytes ||
		entries_offset + entries_bytes < entries_offset)
		return fail(EILSEQ);
	if (load32(header + 88) != crc32_ieee(entries,(size_t)info.bytes))
		return fail(EILSEQ);
	*out = info;
	return 0;
}

static int partition_map_check(const uint8_t *entries,uint32_t count,
	uint32_t stride,uint64_t first_usable,uint64_t last_usable,
	const uint8_t userdata_guid[16],size_t *userdata_index)
{
	bool found = false;
	size_t found_index = 0;

	if (!entries || !userdata_guid || !userdata_index || !count ||
		stride < SHRINK_GPT_ENTRY_SIZE || (stride & 7U))
		return fail(EINVAL);
	for (uint32_t i = 0; i < count; i++) {
		const uint8_t *entry = entries + (size_t)i * stride;
		uint64_t first,last;

		if (!entry_active(entry))
			continue;
		if (zero_bytes(entry + 16,16))
			return fail(EILSEQ);
		first = load64(entry + 32),last = load64(entry + 40);
		if (first < first_usable || first > last || last > last_usable)
			return fail(EILSEQ);
		for (uint32_t j = 0; j < i; j++) {
			const uint8_t *other = entries + (size_t)j * stride;
			uint64_t other_first,other_last;

			if (!entry_active(other))
				continue;
			other_first = load64(other + 32),other_last = load64(other + 40);
			if (first <= other_last && other_first <= last)
				return fail(EILSEQ);
			if (!memcmp(entry + 16,other + 16,16))
				return fail(EILSEQ);
		}
		if (!memcmp(entry + 16,userdata_guid,16)) {
			if (found || !gpt_name_is(entry,"userdata"))
				return fail(EILSEQ);
			found = true;
			found_index = i;
		} else if (gpt_name_is(entry,"userdata")) {
			return fail(EILSEQ);
		}
	}
	if (!found)
		return fail(EILSEQ);
	*userdata_index = found_index;
	return 0;
}

static int journal_check(const struct aux_gpt_shrink_journal *journal,
	size_t *total)
{
	uint64_t bytes,padded,entries_blocks,blocks,alignment,payload;
	uint64_t pe,be;

	if (!journal || journal->version != AUX_GPT_SHRINK_SNAPSHOT_VERSION ||
		!journal->generation || journal->sector_size < 512U ||
		journal->sector_size > 65536U ||
		(journal->sector_size & (journal->sector_size - 1U)) ||
		journal->header_bytes != journal->sector_size ||
		zero_bytes(journal->disk_guid,16) ||
		zero_bytes(journal->userdata_guid,16) ||
		!journal->entry_count || journal->entry_count > SHRINK_MAX_ENTRIES ||
		journal->entry_size < SHRINK_GPT_ENTRY_SIZE ||
		(journal->entry_size & 7U) ||
		journal->entry_count > SHRINK_GPT_MAX_BYTES / journal->entry_size)
		return EINVAL;
	bytes = (uint64_t)journal->entry_count * journal->entry_size;
	if (bytes > UINT64_MAX - (journal->sector_size - 1U))
		return EINVAL;
	padded = (bytes + journal->sector_size - 1U) &
		~(uint64_t)(journal->sector_size - 1U);
	if (journal->entries_bytes != padded ||
		journal->primary_header_offset != journal->sector_size ||
		!journal->backup_header_offset ||
		journal->backup_header_offset % journal->sector_size ||
		journal->primary_entries_offset % journal->sector_size ||
		journal->backup_entries_offset % journal->sector_size)
		return EINVAL;
	blocks = journal->backup_header_offset / journal->sector_size + 1U;
	if (blocks < SHRINK_MIN_BLOCKS || blocks > UINT64_MAX / journal->sector_size)
		return EINVAL;
	entries_blocks = padded / journal->sector_size;
	pe = journal->primary_entries_offset / journal->sector_size;
	be = journal->backup_entries_offset / journal->sector_size;
	if (!entries_blocks || pe < 2U || pe > blocks - 1U ||
		entries_blocks > (blocks - 1U) - pe || be < pe + entries_blocks ||
		be > blocks - 1U || entries_blocks > (blocks - 1U) - be)
		return EINVAL;
	if (journal->fs_end_lba > journal->new_userdata_last_lba ||
		journal->new_userdata_last_lba >= journal->old_userdata_last_lba ||
		journal->old_userdata_last_lba >= blocks - 2U ||
		journal->new_userdata_last_lba == UINT64_MAX)
		return EINVAL;
	alignment = (UINT64_C(1024) * 1024U) / journal->sector_size;
	if (!alignment || (journal->new_userdata_last_lba + 1U) % alignment)
		return EINVAL;
	payload = (uint64_t)SNAPSHOT_FIXED +
		(uint64_t)journal->header_bytes * 2U +
		(uint64_t)journal->entries_bytes * 2U + 4U;
	if (payload > AUX_GPT_SHRINK_SNAPSHOT_MAX || payload > SIZE_MAX)
		return E2BIG;
	if (total)
		*total = (size_t)payload;
	return 0;
}

static int journal_validate(const struct aux_gpt_shrink_journal *journal,
	shrink_geom *geom)
{
	struct gpt_copy_info primary,backup;
	const uint8_t *userdata;
	size_t index = 0;
	uint64_t blocks;
	int error;

	if ((error = journal_check(journal,NULL)))
		return fail(error);
	if (!journal->primary_header || !journal->primary_entries ||
		!journal->backup_header || !journal->backup_entries)
		return fail(EINVAL);
	blocks = journal->backup_header_offset / journal->sector_size + 1U;
	if (gpt_copy_check(journal->primary_header,journal->primary_entries,
		journal->sector_size,blocks,0,journal->primary_header_offset,
		journal->primary_entries_offset,journal->header_bytes,
		journal->entries_bytes,&primary) < 0)
		return -1;
	if (gpt_copy_check(journal->backup_header,journal->backup_entries,
		journal->sector_size,blocks,1,journal->backup_header_offset,
		journal->backup_entries_offset,journal->header_bytes,
		journal->entries_bytes,&backup) < 0)
		return -1;
	if (primary.header_size != backup.header_size ||
		primary.first_usable != backup.first_usable ||
		primary.last_usable != backup.last_usable ||
		primary.entry_count != backup.entry_count ||
		primary.entry_size != backup.entry_size ||
		memcmp(primary.disk_guid,backup.disk_guid,16) ||
		memcmp(journal->primary_header + SHRINK_GPT_HEADER_SIZE,
			journal->backup_header + SHRINK_GPT_HEADER_SIZE,
			primary.header_size - SHRINK_GPT_HEADER_SIZE) ||
		memcmp(journal->primary_entries,journal->backup_entries,
			(size_t)primary.bytes))
		return fail(EILSEQ);
	if (primary.entry_count != journal->entry_count ||
		primary.entry_size != journal->entry_size ||
		primary.padded != journal->entries_bytes ||
		memcmp(primary.disk_guid,journal->disk_guid,16) ||
		primary.first_usable < 3U || primary.last_usable >= blocks - 2U)
		return fail(EILSEQ);
	if (partition_map_check(journal->primary_entries,journal->entry_count,
		journal->entry_size,primary.first_usable,primary.last_usable,
		journal->userdata_guid,&index) < 0)
		return -1;
	userdata = journal->primary_entries + index * journal->entry_size;
	if (memcmp(userdata + 16,journal->userdata_guid,16) ||
		!gpt_name_is(userdata,"userdata") ||
		load64(userdata + 40) != journal->old_userdata_last_lba ||
		load64(userdata + 32) > journal->fs_end_lba ||
		journal->fs_end_lba > journal->new_userdata_last_lba ||
		journal->new_userdata_last_lba >= journal->old_userdata_last_lba ||
		journal->old_userdata_last_lba > primary.last_usable)
		return fail(EILSEQ);
	for (uint32_t i = 0; i < journal->entry_count; i++) {
		const uint8_t *entry =
			journal->primary_entries + (size_t)i * journal->entry_size;

		if (!entry_active(entry) || i == index)
			continue;
		if (load64(entry + 32) > journal->old_userdata_last_lba)
			return fail(EILSEQ);
	}
	if (geom) {
		geom->blocks = blocks;
		geom->first_usable = primary.first_usable;
		geom->last_usable = primary.last_usable;
	}
	return 0;
}

static int snapshot_new_copy(const struct aux_gpt_shrink_journal *snapshot,
	unsigned copy,uint8_t **header_out,uint8_t **entries_out)
{
	const uint8_t *old_header,*old_entries;
	uint8_t *header = NULL,*entries = NULL;
	size_t entry_offset = SIZE_MAX,header_size;
	int error = 0;

	if (!snapshot || copy > 1 || !header_out || !entries_out)
		return fail(EINVAL);
	*header_out = NULL,*entries_out = NULL;
	old_header = copy ? snapshot->backup_header : snapshot->primary_header;
	old_entries = copy ? snapshot->backup_entries : snapshot->primary_entries;
	header = malloc(snapshot->header_bytes);
	if (!header)
		return fail(ENOMEM);
	entries = malloc(snapshot->entries_bytes);
	if (!entries) {
		error = ENOMEM;
		goto fail;
	}
	memcpy(header,old_header,snapshot->header_bytes);
	memcpy(entries,old_entries,snapshot->entries_bytes);
	header_size = load32(header + 12);
	if (header_size < SHRINK_GPT_HEADER_SIZE || header_size > snapshot->header_bytes) {
		error = EILSEQ;
		goto fail;
	}
	for (uint32_t i = 0; i < snapshot->entry_count; i++) {
		uint8_t *entry = entries + (size_t)i * snapshot->entry_size;

		if (!entry_active(entry))
			continue;
		if (!memcmp(entry + 16,snapshot->userdata_guid,16)) {
			if (entry_offset != SIZE_MAX || !gpt_name_is(entry,"userdata") ||
				load64(entry + 40) != snapshot->old_userdata_last_lba) {
				error = EILSEQ;
				goto fail;
			}
			entry_offset = (size_t)i * snapshot->entry_size;
		}
	}
	if (entry_offset == SIZE_MAX || entry_offset + 48U > snapshot->entries_bytes) {
		error = EILSEQ;
		goto fail;
	}
	store64(entries + entry_offset + 40,snapshot->new_userdata_last_lba);
	store32(header + 88,crc32_ieee(entries,
		(size_t)snapshot->entry_count * snapshot->entry_size));
	store32(header + 16,0);
	store32(header + 16,crc32_ieee(header,header_size));
	*header_out = header,*entries_out = entries;
	return 0;
fail:
	free(header),free(entries);
	return fail(error ? error : ENOMEM);
}

static const uint8_t *journal_header(const struct aux_gpt_shrink_journal *journal,
	unsigned copy)
{
	return copy ? journal->backup_header : journal->primary_header;
}

static const uint8_t *journal_entries(const struct aux_gpt_shrink_journal *journal,
	unsigned copy)
{
	return copy ? journal->backup_entries : journal->primary_entries;
}

static uint64_t journal_header_offset(const struct aux_gpt_shrink_journal *journal,
	unsigned copy)
{
	return copy ? journal->backup_header_offset : journal->primary_header_offset;
}

static uint64_t journal_entries_offset(const struct aux_gpt_shrink_journal *journal,
	unsigned copy)
{
	return copy ? journal->backup_entries_offset : journal->primary_entries_offset;
}

static int block_geometry_check(int fd,unsigned logical)
{
	struct stat st;
	unsigned physical = 0;
	int alignment = 0;

	if (fstat(fd,&st) < 0)
		return -1;
	if (S_ISREG(st.st_mode))
		return 0;
	if (!S_ISBLK(st.st_mode))
		return fail(ENOTBLK);
	if (ioctl(fd,BLKPBSZGET,&physical) < 0 ||
		ioctl(fd,BLKALIGNOFF,&alignment) < 0)
		return -1;
	if (physical < logical || physical > UINT64_C(1024) * 1024U ||
		(physical & (physical - 1U)) || physical % logical ||
		(UINT64_C(1024) * 1024U) % physical || alignment != 0)
		return fail(EINVAL);
	return 0;
}

static int media_check(int fd,const struct aux_gpt_shrink_journal *journal,
	uint64_t blocks)
{
	struct stat st;
	uint64_t bytes;

	if (check_fd_flags(fd) < 0)
		return -1;
	if (blocks > UINT64_MAX / journal->sector_size)
		return fail(EINVAL);
	if (fstat(fd,&st) < 0)
		return -1;
	if (S_ISBLK(st.st_mode)) {
		int logical = 0;

		if (ioctl(fd,BLKSSZGET,&logical) < 0)
			return -1;
		if (logical <= 0 || (unsigned)logical != journal->sector_size)
			return fail(EINVAL);
		if (ioctl(fd,BLKGETSIZE64,&bytes) < 0)
			return -1;
		if (block_geometry_check(fd,journal->sector_size) < 0)
			return -1;
	} else if (S_ISREG(st.st_mode)) {
		if (st.st_size < 0)
			return fail(EINVAL);
		bytes = (uint64_t)st.st_size;
	} else {
		return fail(ENOTBLK);
	}
	if (bytes > INT64_MAX || bytes % journal->sector_size)
		return fail(EINVAL);
	if (bytes / journal->sector_size != blocks)
		return fail(EINVAL);
	return 0;
}

static int mbr_check(int fd)
{
	uint8_t mbr[512];
	bool protective = false,other = false;

	if (transfer(fd,mbr,sizeof(mbr),0,false) < 0)
		return -1;
	if (mbr[510] != 0x55U || mbr[511] != 0xaaU)
		return fail(EILSEQ);
	for (unsigned i = 0; i < 4; i++) {
		uint8_t type = mbr[450U + i * 16U];

		if (type == 0xeeU)
			protective = true;
		else if (type)
			other = true;
	}
	if (!protective)
		return fail(EILSEQ);
	if (other)
		return fail(EROFS);
	return 0;
}

static int shrink_state_check(const bool valid[2],const bool old[2],
	const bool next[2])
{
	if (!valid[0] && !valid[1])
		return fail(EUCLEAN);
	if (next[0] && old[1])
		return fail(EUCLEAN);
	return 0;
}

static int probe_live_copy(int fd,const struct aux_gpt_shrink_journal *journal,
	const shrink_geom *geom,unsigned copy,
	struct aux_gpt_shrink_current_copy *live,gpt_copy_info *info)
{
	uint64_t expected_header = journal_header_offset(journal,copy);
	uint64_t expected_entries = journal_entries_offset(journal,copy);
	uint32_t expected_header_size = load32(journal_header(journal,copy) + 12);

	live->header_offset = expected_header;
	live->entries_offset = expected_entries;
	live->header_bytes = journal->header_bytes;
	live->entries_bytes = journal->entries_bytes;
	live->valid = false;
	live->header = NULL;
	live->entries = NULL;
	live->header = malloc(journal->header_bytes);
	if (!live->header)
		return fail(ENOMEM);
	if (transfer(fd,(void *)live->header,journal->header_bytes,
		expected_header,false) < 0)
		return -1;
	if (gpt_header_check(live->header,journal->sector_size,geom->blocks,copy,
		expected_header,journal->header_bytes,info) < 0) {
		if (gpt_header_sealed(live->header,journal->header_bytes))
			return fail(EUCLEAN);
		return 1;
	}
	if (info->header_size != expected_header_size ||
		info->entry_count != journal->entry_count ||
		info->entry_size != journal->entry_size ||
		info->padded != journal->entries_bytes ||
		info->first_usable != geom->first_usable ||
		info->last_usable != geom->last_usable ||
		memcmp(info->disk_guid,journal->disk_guid,16) ||
		info->entries_lba * journal->sector_size != expected_entries)
		return fail(EUCLEAN);
	live->entries = malloc(journal->entries_bytes);
	if (!live->entries)
		return fail(ENOMEM);
	if (transfer(fd,(void *)live->entries,journal->entries_bytes,
		expected_entries,false) < 0)
		return -1;
	if (load32(live->header + 88) !=
		crc32_ieee(live->entries,(size_t)info->bytes)) {
		free((void *)live->entries);
		live->entries = NULL;
		return 1;
	}
	live->valid = true;
	return 0;
}

static int write_live_copy(int fd,const struct aux_gpt_shrink_current_copy *copy,
	const uint8_t *header,const uint8_t *entries)
{
	uint8_t *scratch;
	size_t size;
	int error = 0;

	if (!copy || !header || !entries)
		return fail(EINVAL);
	if (transfer(fd,(void *)entries,copy->entries_bytes,copy->entries_offset,true) < 0 ||
		transfer(fd,(void *)header,copy->header_bytes,copy->header_offset,true) < 0 ||
		fsync(fd) < 0)
		return -1;
	size = copy->entries_bytes > copy->header_bytes ?
		copy->entries_bytes : copy->header_bytes;
	scratch = malloc(size);
	if (!scratch)
		return fail(ENOMEM);
	if (transfer(fd,scratch,copy->entries_bytes,copy->entries_offset,false) < 0)
		error = errno;
	else if (memcmp(scratch,entries,copy->entries_bytes))
		error = EIO;
	else if (transfer(fd,scratch,copy->header_bytes,copy->header_offset,false) < 0)
		error = errno;
	else if (memcmp(scratch,header,copy->header_bytes))
		error = EIO;
	free(scratch);
	return error ? fail(error) : 0;
}

static int write_old_copy(int fd,const struct aux_gpt_shrink_journal *journal,
	const struct aux_gpt_shrink_current_copy *live,unsigned copy)
{
	return write_live_copy(fd,live,journal_header(journal,copy),
		journal_entries(journal,copy));
}

int aux_gpt_shrink_build(int fd,uint64_t fs_end_lba,
	uint64_t new_userdata_last_lba,struct aux_gpt_shrink_plan **out)
{
	struct aux_gpt_shrink_plan *plan;
	gpt_entry userdata = {0};
	unsigned sector = 0;
	uint64_t alignment;
	gpt_region header[2],entries[2];
	uint32_t count = 0,stride = 0;
	int error = 0;

	if (!out)
		return fail(EINVAL);
	*out = NULL;
	if (check_fd_flags(fd) < 0)
		return -1;
	plan = calloc(1,sizeof(*plan));
	if (!plan)
		return fail(ENOMEM);
	plan->fd = -1;
	plan->fd = fcntl(fd,F_DUPFD_CLOEXEC,0);
	if (plan->fd < 0) {
		error = errno;
		goto fail_plan;
	}
	if (detect_table(plan->fd,&plan->table,&sector) < 0) {
		error = errno;
		goto fail_plan;
	}
	if (block_geometry_check(plan->fd,sector) < 0) {
		error = errno;
		goto fail_plan;
	}
	if (gpt_validate(plan->table) < 0) {
		error = errno;
		goto fail_plan;
	}
	if (userdata_index(plan->table,&plan->userdata_index,&userdata) < 0) {
		error = errno;
		goto fail_plan;
	}
	if (gpt_get_geometry(plan->table,&sector,NULL,NULL,NULL,&count,&stride) < 0) {
		error = errno;
		goto fail_plan;
	}
	for (size_t i = 0; i < gpt_count(plan->table); i++) {
		gpt_entry entry;

		if (gpt_get(plan->table,i,&entry) < 0) {
			if (errno == ENOENT)
				continue;
			error = errno;
			goto fail_plan;
		}
		if (i != plan->userdata_index && entry.first_lba > userdata.last_lba) {
			error = EINVAL;
			goto fail_plan;
		}
	}
	if (fs_end_lba < userdata.first_lba || fs_end_lba > userdata.last_lba) {
		error = EINVAL;
		goto fail_plan;
	}
	if (new_userdata_last_lba > userdata.last_lba ||
		new_userdata_last_lba < fs_end_lba) {
		error = ENOSPC;
		goto fail_plan;
	}
	if (new_userdata_last_lba >= userdata.last_lba ||
		new_userdata_last_lba == UINT64_MAX) {
		error = EINVAL;
		goto fail_plan;
	}
	alignment = (UINT64_C(1024) * 1024U) / sector;
	if (!alignment || (new_userdata_last_lba + 1U) % alignment) {
		error = EINVAL;
		goto fail_plan;
	}
	if (gpt_regions(plan->table,GPT_COPY_PRIMARY,&header[0],&entries[0]) < 0 ||
		gpt_regions(plan->table,GPT_COPY_BACKUP,&header[1],&entries[1]) < 0) {
		error = errno;
		goto fail_plan;
	}
	if (header[0].size != header[1].size || entries[0].size != entries[1].size) {
		error = EINVAL;
		goto fail_plan;
	}
	plan->journal.sector_size = sector;
	plan->journal.version = AUX_GPT_SHRINK_SNAPSHOT_VERSION;
	plan->journal.generation = 1;
	if (gpt_get_disk_guid(plan->table,plan->journal.disk_guid) < 0 ||
		gpt_get(plan->table,plan->userdata_index,&userdata) < 0) {
		error = errno;
		goto fail_plan;
	}
	memcpy(plan->journal.userdata_guid,userdata.guid,16);
	plan->journal.old_userdata_last_lba = userdata.last_lba;
	plan->journal.new_userdata_last_lba = new_userdata_last_lba;
	plan->journal.fs_end_lba = fs_end_lba;
	plan->journal.entry_count = count;
	plan->journal.entry_size = stride;
	plan->journal.primary_header_offset = header[0].offset;
	plan->journal.primary_entries_offset = entries[0].offset;
	plan->journal.backup_header_offset = header[1].offset;
	plan->journal.backup_entries_offset = entries[1].offset;
	plan->journal.header_bytes = header[0].size;
	plan->journal.entries_bytes = entries[0].size;
	if ((error = journal_check(&plan->journal,NULL))) {
		goto fail_plan;
	}
	if (gpt_set_last_lba(plan->table,plan->userdata_index,
		new_userdata_last_lba) < 0 || gpt_validate(plan->table) < 0) {
		error = errno;
		goto fail_plan;
	}
	if (snapshot_region(plan->fd,header[0],
		(uint8_t **)&plan->journal.primary_header) < 0 ||
		snapshot_region(plan->fd,entries[0],
			(uint8_t **)&plan->journal.primary_entries) < 0 ||
		snapshot_region(plan->fd,header[1],
			(uint8_t **)&plan->journal.backup_header) < 0 ||
		snapshot_region(plan->fd,entries[1],
			(uint8_t **)&plan->journal.backup_entries) < 0) {
		error = errno;
		goto fail_plan;
	}
	if (journal_validate(&plan->journal,NULL) < 0) {
		error = errno;
		goto fail_plan;
	}
	if (gpt_check_commit(plan->table) < 0) {
		error = errno;
		goto fail_plan;
	}
	if (compare_region(plan->fd,plan->journal.primary_header,header[0]) < 0 ||
		compare_region(plan->fd,plan->journal.primary_entries,entries[0]) < 0 ||
		compare_region(plan->fd,plan->journal.backup_header,header[1]) < 0 ||
		compare_region(plan->fd,plan->journal.backup_entries,entries[1]) < 0) {
		error = errno;
		goto fail_plan;
	}
	*out = plan;
	return 0;
fail_plan:
	aux_gpt_shrink_free(plan);
	return fail(error ? error : EINVAL);
}

int aux_gpt_shrink_journal(const struct aux_gpt_shrink_plan *plan,
	struct aux_gpt_shrink_journal *journal)
{
	if (!plan || !journal)
		return fail(EINVAL);
	if (journal_validate(&plan->journal,NULL) < 0)
		return -1;
	*journal = plan->journal;
	return 0;
}

int aux_gpt_shrink_commit(struct aux_gpt_shrink_plan *plan)
{
	gpt_region regions[2][2];
	shrink_geom geom;

	if (!plan || plan->committed)
		return fail(plan ? EBUSY : EINVAL);
	if (journal_validate(&plan->journal,&geom) < 0)
		return -1;
	if (media_check(plan->fd,&plan->journal,geom.blocks) < 0)
		return -1;
	regions[0][0] = (gpt_region){plan->journal.primary_header_offset,
		plan->journal.header_bytes};
	regions[0][1] = (gpt_region){plan->journal.primary_entries_offset,
		plan->journal.entries_bytes};
	regions[1][0] = (gpt_region){plan->journal.backup_header_offset,
		plan->journal.header_bytes};
	regions[1][1] = (gpt_region){plan->journal.backup_entries_offset,
		plan->journal.entries_bytes};
	for (unsigned copy = 0; copy < 2; copy++)
		if (compare_region(plan->fd,journal_header(&plan->journal,copy),regions[copy][0]) < 0 ||
			compare_region(plan->fd,journal_entries(&plan->journal,copy),regions[copy][1]) < 0)
			return -1;
	if (gpt_check_commit(plan->table) < 0 || gpt_commit(plan->table) < 0)
		return -1;
	plan->committed = true;
	return 0;
}

int aux_gpt_shrink_restore(int fd,const struct aux_gpt_shrink_journal *journal)
{
	struct aux_gpt_shrink_current_copy live[2] = {{0}};
	uint8_t *new_header[2] = {0},*new_entries[2] = {0};
	bool valid[2] = {false,false},old[2] = {false,false},next[2] = {false,false};
	gpt_copy_info info;
	shrink_geom geom;
	int error = 0;

	if (!journal || fd < 0)
		return fail(EINVAL);
	if (journal_validate(journal,&geom) < 0)
		return -1;
	if (media_check(fd,journal,geom.blocks) < 0)
		return -1;
	if (mbr_check(fd) < 0)
		return -1;
	for (unsigned i = 0; i < 2; i++) {
		int probe = probe_live_copy(fd,journal,&geom,i,&live[i],&info);

		if (probe < 0) {
			error = errno;
			goto out;
		}
		if (!probe) {
			live[i].valid = true;
			valid[i] = true;
		}
	}
	for (unsigned i = 0; i < 2; i++) {
		if (snapshot_new_copy(journal,i,&new_header[i],&new_entries[i]) < 0) {
			error = errno;
			goto out;
		}
		if (gpt_copy_check(new_header[i],new_entries[i],journal->sector_size,
			geom.blocks,i,journal_header_offset(journal,i),
			journal_entries_offset(journal,i),journal->header_bytes,
			journal->entries_bytes,&info) < 0) {
			error = errno;
			goto out;
		}
	}
	for (unsigned i = 0; i < 2; i++) {
		if (!live[i].valid)
			continue;
		old[i] = !memcmp(live[i].header,journal_header(journal,i),journal->header_bytes) &&
			!memcmp(live[i].entries,journal_entries(journal,i),journal->entries_bytes);
		next[i] = !memcmp(live[i].header,new_header[i],journal->header_bytes) &&
			!memcmp(live[i].entries,new_entries[i],journal->entries_bytes);
		if (!old[i] && !next[i]) {
			error = ESTALE;
			goto out;
		}
	}
	if (shrink_state_check(valid,old,next) < 0) {
		error = errno;
		goto out;
	}
	if (old[0] && old[1])
		goto success;
	if (old[0] && next[1]) {
		if (write_old_copy(fd,journal,&live[1],1) < 0) {
			error = errno;
			goto out;
		}
		goto success;
	}
	if (old[0] && !valid[1]) {
		if (write_old_copy(fd,journal,&live[1],1) < 0) {
			error = errno;
			goto out;
		}
		goto success;
	}
	if (!valid[0] && old[1]) {
		if (write_old_copy(fd,journal,&live[0],0) < 0) {
			error = errno;
			goto out;
		}
		goto success;
	}
	if (!valid[0] && next[1]) {
		if (write_old_copy(fd,journal,&live[0],0) < 0) {
			error = errno;
			goto out;
		}
		if (write_old_copy(fd,journal,&live[1],1) < 0) {
			error = errno;
			goto out;
		}
		goto success;
	}
	if (next[0] && !valid[1]) {
		if (write_live_copy(fd,&live[1],new_header[1],new_entries[1]) < 0) {
			error = errno;
			goto out;
		}
		if (write_old_copy(fd,journal,&live[0],0) < 0) {
			error = errno;
			goto out;
		}
		if (write_old_copy(fd,journal,&live[1],1) < 0) {
			error = errno;
			goto out;
		}
		goto success;
	}
	if (next[0] && next[1]) {
		if (write_old_copy(fd,journal,&live[0],0) < 0) {
			error = errno;
			goto out;
		}
		if (write_old_copy(fd,journal,&live[1],1) < 0) {
			error = errno;
			goto out;
		}
		goto success;
	}
	error = EUCLEAN;
	goto out;
success:
	error = 0;
out:
	free((void *)live[0].header),free((void *)live[0].entries);
	free((void *)live[1].header),free((void *)live[1].entries);
	free(new_header[0]),free(new_entries[0]);
	free(new_header[1]),free(new_entries[1]);
	return error ? fail(error) : 0;
}

void aux_gpt_shrink_free(struct aux_gpt_shrink_plan *plan)
{
	if (!plan)
		return;
	gpt_free(plan->table);
	free((void *)plan->journal.primary_header);
	free((void *)plan->journal.primary_entries);
	free((void *)plan->journal.backup_header);
	free((void *)plan->journal.backup_entries);
	if (plan->fd >= 0)
		close(plan->fd);
	free(plan);
}

static int snapshot_header_decode(const uint8_t *data,size_t size,
	struct aux_gpt_shrink_journal *journal,size_t *total)
{
	uint64_t header_bytes,entries_bytes;
	int error;

	if (!data || !journal || size < SNAPSHOT_FIXED)
		return fail(EINVAL);
	if (memcmp(data + SNAP_OFF_MAGIC,AUX_GPT_SHRINK_SNAPSHOT_MAGIC,8) ||
		load16(data + SNAP_OFF_VERSION) != AUX_GPT_SHRINK_SNAPSHOT_VERSION ||
		load16(data + SNAP_OFF_FIXED) != SNAPSHOT_FIXED ||
		load32(data + SNAP_OFF_RESERVED32) ||
		load64(data + SNAP_OFF_RESERVED64))
		return fail(EINVAL);
	memset(journal,0,sizeof(*journal));
	header_bytes = load64(data + SNAP_OFF_HEADER_BYTES);
	entries_bytes = load64(data + SNAP_OFF_ENTRIES_BYTES);
	if (header_bytes > SIZE_MAX || entries_bytes > SIZE_MAX)
		return fail(EINVAL);
	journal->version = load16(data + SNAP_OFF_VERSION);
	journal->generation = load64(data + SNAP_OFF_GENERATION);
	journal->sector_size = load32(data + SNAP_OFF_SECTOR);
	journal->entry_count = load32(data + SNAP_OFF_ENTRY_COUNT);
	journal->entry_size = load32(data + SNAP_OFF_ENTRY_SIZE);
	journal->old_userdata_last_lba = load64(data + SNAP_OFF_OLD_END);
	journal->new_userdata_last_lba = load64(data + SNAP_OFF_NEW_END);
	journal->fs_end_lba = load64(data + SNAP_OFF_FS_END);
	journal->primary_header_offset = load64(data + SNAP_OFF_PRIMARY_HEADER);
	journal->primary_entries_offset = load64(data + SNAP_OFF_PRIMARY_ENTRIES);
	journal->backup_header_offset = load64(data + SNAP_OFF_BACKUP_HEADER);
	journal->backup_entries_offset = load64(data + SNAP_OFF_BACKUP_ENTRIES);
	journal->header_bytes = (size_t)header_bytes;
	journal->entries_bytes = (size_t)entries_bytes;
	memcpy(journal->disk_guid,data + SNAP_OFF_DISK_GUID,16);
	memcpy(journal->userdata_guid,data + SNAP_OFF_USERDATA_GUID,16);
	if ((error = journal_check(journal,total)))
		return fail(error);
	return 0;
}

int aux_gpt_shrink_snapshot_size(const void *page,size_t page_size,
	size_t *record_size)
{
	struct aux_gpt_shrink_journal journal;
	size_t total = 0;

	if (!page || !record_size || page_size < SNAPSHOT_FIXED ||
		page_size > 4096U)
		return fail(EINVAL);
	if (snapshot_header_decode(page,page_size,&journal,&total) < 0)
		return -1;
	*record_size = total;
	return 0;
}

int aux_gpt_shrink_snapshot_encode(
	const struct aux_gpt_shrink_journal *journal,uint8_t **out,size_t *size)
{
	uint8_t *encoded;
	size_t total,at;
	uint32_t checksum;
	int error;

	if (!journal || !out || !size)
		return fail(EINVAL);
	*out = NULL,*size = 0;
	if (journal_validate(journal,NULL) < 0)
		return -1;
	if ((error = journal_check(journal,&total)))
		return fail(error);
	encoded = calloc(1,total);
	if (!encoded)
		return fail(ENOMEM);
	memcpy(encoded + SNAP_OFF_MAGIC,AUX_GPT_SHRINK_SNAPSHOT_MAGIC,8);
	store16(encoded + SNAP_OFF_VERSION,(uint16_t)journal->version);
	store16(encoded + SNAP_OFF_FIXED,(uint16_t)SNAPSHOT_FIXED);
	store64(encoded + SNAP_OFF_GENERATION,journal->generation);
	store32(encoded + SNAP_OFF_SECTOR,journal->sector_size);
	store32(encoded + SNAP_OFF_ENTRY_COUNT,journal->entry_count);
	store32(encoded + SNAP_OFF_ENTRY_SIZE,journal->entry_size);
	store64(encoded + SNAP_OFF_OLD_END,journal->old_userdata_last_lba);
	store64(encoded + SNAP_OFF_NEW_END,journal->new_userdata_last_lba);
	store64(encoded + SNAP_OFF_FS_END,journal->fs_end_lba);
	store64(encoded + SNAP_OFF_PRIMARY_HEADER,journal->primary_header_offset);
	store64(encoded + SNAP_OFF_PRIMARY_ENTRIES,journal->primary_entries_offset);
	store64(encoded + SNAP_OFF_BACKUP_HEADER,journal->backup_header_offset);
	store64(encoded + SNAP_OFF_BACKUP_ENTRIES,journal->backup_entries_offset);
	store64(encoded + SNAP_OFF_HEADER_BYTES,journal->header_bytes);
	store64(encoded + SNAP_OFF_ENTRIES_BYTES,journal->entries_bytes);
	memcpy(encoded + SNAP_OFF_DISK_GUID,journal->disk_guid,16);
	memcpy(encoded + SNAP_OFF_USERDATA_GUID,journal->userdata_guid,16);
	at = SNAPSHOT_FIXED;
	memcpy(encoded + at,journal->primary_header,journal->header_bytes),at += journal->header_bytes;
	memcpy(encoded + at,journal->primary_entries,journal->entries_bytes),at += journal->entries_bytes;
	memcpy(encoded + at,journal->backup_header,journal->header_bytes),at += journal->header_bytes;
	memcpy(encoded + at,journal->backup_entries,journal->entries_bytes);
	checksum = crc32c(UINT32_MAX,encoded,total - 4U) ^ UINT32_MAX;
	store32(encoded + total - 4U,checksum);
	*out = encoded,*size = total;
	return 0;
}

int aux_gpt_shrink_snapshot_decode(const void *data,size_t size,
	struct aux_gpt_shrink_journal *journal)
{
	const uint8_t *encoded = data;
	size_t total,at;
	uint32_t expected,actual;
	int error = 0;

	if (!data || !journal || size < SNAPSHOT_FIXED + 4U ||
		size > AUX_GPT_SHRINK_SNAPSHOT_MAX)
		return fail(EINVAL);
	memset(journal,0,sizeof(*journal));
	if (snapshot_header_decode(encoded,size,journal,&total) < 0) {
		error = errno;
		memset(journal,0,sizeof(*journal));
		return fail(error);
	}
	if (total != size) {
		memset(journal,0,sizeof(*journal));
		return fail(EINVAL);
	}
	actual = load32(encoded + size - 4U);
	expected = crc32c(UINT32_MAX,encoded,size - 4U) ^ UINT32_MAX;
	if (actual != expected) {
		memset(journal,0,sizeof(*journal));
		return fail(EBADMSG);
	}
	at = SNAPSHOT_FIXED;
	journal->primary_header = malloc(journal->header_bytes);
	journal->primary_entries = malloc(journal->entries_bytes);
	journal->backup_header = malloc(journal->header_bytes);
	journal->backup_entries = malloc(journal->entries_bytes);
	if (!journal->primary_header || !journal->primary_entries ||
		!journal->backup_header || !journal->backup_entries) {
		error = ENOMEM;
		goto fail_decode;
	}
	memcpy((void *)journal->primary_header,encoded + at,journal->header_bytes),at += journal->header_bytes;
	memcpy((void *)journal->primary_entries,encoded + at,journal->entries_bytes),at += journal->entries_bytes;
	memcpy((void *)journal->backup_header,encoded + at,journal->header_bytes),at += journal->header_bytes;
	memcpy((void *)journal->backup_entries,encoded + at,journal->entries_bytes);
	if (journal_validate(journal,NULL) < 0) {
		error = errno;
		goto fail_decode;
	}
	return 0;
fail_decode:
	aux_gpt_shrink_snapshot_free(journal);
	return fail(error ? error : EINVAL);
}

void aux_gpt_shrink_snapshot_free(struct aux_gpt_shrink_journal *journal)
{
	if (!journal)
		return;
	free((void *)journal->primary_header);
	free((void *)journal->primary_entries);
	free((void *)journal->backup_header);
	free((void *)journal->backup_entries);
	memset(journal,0,sizeof(*journal));
}

int aux_gpt_shrink_recover(const struct aux_gpt_shrink_journal *snapshot,
	const struct aux_gpt_shrink_current *current,
	struct aux_gpt_shrink_recovery *recovery)
{
	uint8_t *new_header[2] = {0},*new_entries[2] = {0};
	bool valid[2] = {false,false},old[2] = {false,false},next[2] = {false,false};
	gpt_copy_info info;
	shrink_geom geom;
	int error = 0;

	if (!snapshot || !current || !recovery)
		return fail(EINVAL);
	memset(recovery,0,sizeof(*recovery));
	if (journal_validate(snapshot,&geom) < 0)
		return -1;
	if (current->sector_size != snapshot->sector_size)
		return fail(EINVAL);
	for (unsigned i = 0; i < 2; i++) {
		const struct aux_gpt_shrink_current_copy *copy = &current->copy[i];
		uint64_t expected_header = journal_header_offset(snapshot,i);
		uint64_t expected_entries = journal_entries_offset(snapshot,i);

		if (copy->header_bytes != snapshot->header_bytes ||
			copy->entries_bytes != snapshot->entries_bytes ||
			copy->header_offset != expected_header ||
			copy->entries_offset != expected_entries)
			return fail(EINVAL);
		if (!copy->valid)
			continue;
		if (!copy->header || !copy->entries)
			return fail(EINVAL);
		if (gpt_copy_check(copy->header,copy->entries,snapshot->sector_size,
			geom.blocks,i,copy->header_offset,copy->entries_offset,
			copy->header_bytes,copy->entries_bytes,&info) < 0) {
			error = errno;
			goto fail_recovery;
		}
		valid[i] = true;
		old[i] = !memcmp(copy->header,journal_header(snapshot,i),snapshot->header_bytes) &&
			!memcmp(copy->entries,journal_entries(snapshot,i),snapshot->entries_bytes);
	}
	if (!valid[0] && !valid[1])
		return fail(EUCLEAN);
	for (unsigned i = 0; i < 2; i++) {
		if (snapshot_new_copy(snapshot,i,&new_header[i],&new_entries[i]) < 0) {
			error = errno;
			goto fail_recovery;
		}
		if (gpt_copy_check(new_header[i],new_entries[i],snapshot->sector_size,
			geom.blocks,i,journal_header_offset(snapshot,i),
			journal_entries_offset(snapshot,i),snapshot->header_bytes,
			snapshot->entries_bytes,&info) < 0) {
			error = errno;
			goto fail_recovery;
		}
	}
	for (unsigned i = 0; i < 2; i++) {
		if (!valid[i])
			continue;
		next[i] = !memcmp(current->copy[i].header,new_header[i],snapshot->header_bytes) &&
			!memcmp(current->copy[i].entries,new_entries[i],snapshot->entries_bytes);
		if (!old[i] && !next[i]) {
			error = EUCLEAN;
			goto fail_recovery;
		}
	}
	if (shrink_state_check(valid,old,next) < 0) {
		error = errno;
		goto fail_recovery;
	}
	if (old[0] && old[1]) {
		recovery->state = AUX_GPT_SHRINK_RECOVERY_OLD;
		goto success;
	}
	if (next[0] && next[1]) {
		recovery->state = AUX_GPT_SHRINK_RECOVERY_NEW;
		goto success;
	}
	if ((old[0] && next[1]) || (!valid[0] && next[1])) {
		recovery->state = AUX_GPT_SHRINK_RECOVERY_ROLLFORWARD;
		recovery->write[0] = (struct aux_gpt_shrink_current_copy){true,
			current->copy[0].header_offset,current->copy[0].entries_offset,
			snapshot->header_bytes,snapshot->entries_bytes,
			new_header[0],new_entries[0]};
		recovery->owned[0] = true;
		new_header[0] = NULL,new_entries[0] = NULL;
		goto success;
	}
	if (old[0] && !valid[1]) {
		recovery->state = AUX_GPT_SHRINK_RECOVERY_ROLLBACK;
		recovery->write[1] = (struct aux_gpt_shrink_current_copy){true,
			current->copy[1].header_offset,current->copy[1].entries_offset,
			snapshot->header_bytes,snapshot->entries_bytes,
			journal_header(snapshot,1),journal_entries(snapshot,1)};
		goto success;
	}
	if (next[0] && !valid[1]) {
		recovery->state = AUX_GPT_SHRINK_RECOVERY_ROLLFORWARD;
		recovery->write[1] = (struct aux_gpt_shrink_current_copy){true,
			current->copy[1].header_offset,current->copy[1].entries_offset,
			snapshot->header_bytes,snapshot->entries_bytes,
			new_header[1],new_entries[1]};
		recovery->owned[1] = true;
		new_header[1] = NULL,new_entries[1] = NULL;
		goto success;
	}
	if (old[1] && !valid[0]) {
		recovery->state = AUX_GPT_SHRINK_RECOVERY_ROLLBACK;
		recovery->write[0] = (struct aux_gpt_shrink_current_copy){true,
			current->copy[0].header_offset,current->copy[0].entries_offset,
			snapshot->header_bytes,snapshot->entries_bytes,
			journal_header(snapshot,0),journal_entries(snapshot,0)};
		goto success;
	}
	error = EUCLEAN;
	goto fail_recovery;
success:
	free(new_header[0]),free(new_entries[0]);
	free(new_header[1]),free(new_entries[1]);
	return 0;
fail_recovery:
	free(new_header[0]),free(new_entries[0]);
	free(new_header[1]),free(new_entries[1]);
	memset(recovery,0,sizeof(*recovery));
	return fail(error ? error : EUCLEAN);
}

void aux_gpt_shrink_recovery_free(struct aux_gpt_shrink_recovery *recovery)
{
	if (!recovery)
		return;
	for (unsigned i = 0; i < 2; i++)
		if (recovery->owned[i])
			free((void *)recovery->write[i].header),
				free((void *)recovery->write[i].entries);
	memset(recovery,0,sizeof(*recovery));
}
