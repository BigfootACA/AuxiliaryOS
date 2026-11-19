#define _FILE_OFFSET_BITS 64
#include <errno.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include "../mbr.h"

static int read_sector(void *context, uint64_t lba, void *buffer, size_t size)
{
	FILE *file = context;

	if (lba > (uint64_t)INT64_MAX / size ||
	    fseeko(file, (off_t)(lba * size), SEEK_SET))
		return EIO;
	return fread(buffer, 1, size, file) == size ? 0 : EIO;
}

int main(int argc, char **argv)
{
	struct partmgr_mbr table;
	struct stat statbuf;
	FILE *file;
	int error;

	if (argc != 2 || !(file = fopen(argv[1], "rb")))
		return 1;
	if (fstat(fileno(file), &statbuf) || statbuf.st_size < 0 || statbuf.st_size % 512) {
		fclose(file);
		return 1;
	}
	error = partmgr_mbr_read(read_sector, file, (uint64_t)statbuf.st_size / 512, 512, &table);
	fclose(file);
	if (error) {
		fprintf(stderr, "MBR read failed: %d\n", error);
		return 1;
	}
	for (size_t index = 0; index < table.count; index++) {
		const struct partmgr_mbr_partition *partition = &table.partitions[index];

		printf("%u %" PRIu64 " %" PRIu64 " %02x\n", partition->number,
		       partition->start, partition->count, partition->type);
	}
	return 0;
}
