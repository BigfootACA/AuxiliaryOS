#include "../auxfs.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
	struct auxfs_catalog *catalog = calloc(1, sizeof(*catalog));
	const struct auxfs_file *file;
	uint64_t cipher_offset, plain_offset, length;
	assert(catalog);
	catalog->enforcing = 1;

	assert(auxfs_name_validate("boot.img", 8) == 0);
	assert(auxfs_name_validate("../boot.img", 11) == -EINVAL);
	assert(auxfs_name_validate("boot/img", 8) == -EINVAL);
	assert(auxfs_name_validate("", 0) == -EINVAL);
	assert(auxfs_catalog_add(catalog, "boot.img", 8, AUXFS_FILE_PLAIN,
		4096, 4096) == 0);
	assert(auxfs_catalog_add(catalog, "boot.img", 8, AUXFS_FILE_PLAIN,
		4096, 4096) == -EEXIST);
	assert(auxfs_catalog_add(catalog, "boot.enc", 8, AUXFS_FILE_CHUNKED,
		AUX_INSTALL_CHUNK_SIZE + 7, AUX_INSTALL_CHUNK_SIZE + 39) == 0);
	file = auxfs_catalog_find(catalog, "boot.enc", 8);
	assert(file && auxfs_read_window(file, AUX_INSTALL_CHUNK_SIZE + 2,
		16, &length) == 0 && length == 5);
	assert(auxfs_chunk_window(AUX_INSTALL_CHUNK_SIZE + 7,
		AUX_INSTALL_CHUNK_SIZE + 2, 16, &cipher_offset, &plain_offset,
		&length) == 0);
	assert(cipher_offset == AUX_INSTALL_CHUNK_SIZE + AUX_INSTALL_TAG_SIZE);
	assert(plain_offset == AUX_INSTALL_CHUNK_SIZE + 2 && length == 5);
	assert(auxfs_chunk_window(AUX_INSTALL_CHUNK_SIZE + 7, 0, 0,
		&cipher_offset, &plain_offset, &length) == 0 && length == 0);
	auxfs_catalog_dead(catalog);
	assert(catalog->enforcing < 0);
	free(catalog);
	return 0;
}
