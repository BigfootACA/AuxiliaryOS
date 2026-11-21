/* SPDX-License-Identifier: LGPL-3.0-or-later */
#include "auxfs.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

int auxfs_name_validate(const void *name, size_t length)
{
	const unsigned char *bytes = name;

	if (!bytes || !length || length > AUXFS_NAME_LIMIT)
		return -EINVAL;
	if ((length == 1 && bytes[0] == '.') ||
	    (length == 2 && bytes[0] == '.' && bytes[1] == '.'))
		return -EINVAL;
	for (size_t index = 0; index < length; index++) {
		if (bytes[index] < 0x21 || bytes[index] > 0x7e ||
		    bytes[index] == '/')
			return -EINVAL;
	}
	return 0;
}

int auxfs_catalog_add(struct auxfs_catalog *catalog, const char *name,
	size_t name_length, enum auxfs_file_kind kind, uint64_t plain_size,
	uint64_t provider_size)
{
	struct auxfs_file *file;

	if (!catalog || auxfs_name_validate(name, name_length) < 0 ||
	    (kind != AUXFS_FILE_PLAIN && kind != AUXFS_FILE_CHUNKED &&
	     kind != AUXFS_FILE_SEALED) || catalog->count >= AUXFS_FILE_LIMIT)
		return -EINVAL;
	if (auxfs_catalog_find(catalog, name, name_length))
		return -EEXIST;
	if (kind == AUXFS_FILE_PLAIN && plain_size != provider_size)
		return -EINVAL;
	if (kind == AUXFS_FILE_CHUNKED) {
		uint64_t chunks = plain_size / AUX_INSTALL_CHUNK_SIZE;
		uint64_t expected;

		if (plain_size % AUX_INSTALL_CHUNK_SIZE || !chunks)
			chunks++;
		if (chunks > (UINT64_MAX - plain_size) / AUX_INSTALL_TAG_SIZE)
			return -EOVERFLOW;
		expected = plain_size + chunks * AUX_INSTALL_TAG_SIZE;
		if (provider_size != expected)
			return -EINVAL;
	}
	if (kind == AUXFS_FILE_SEALED &&
	    (plain_size > UINT64_MAX - AUX_INSTALL_SEAL_OVERHEAD ||
	     provider_size != plain_size + AUX_INSTALL_SEAL_OVERHEAD))
		return -EINVAL;
	file = &catalog->files[catalog->count++];
	memset(file, 0, sizeof(*file));
	memcpy(file->name, name, name_length);
	file->name[name_length] = 0;
	file->name_length = name_length;
	file->kind = kind;
	file->plain_size = plain_size;
	file->provider_size = provider_size;
	file->generation = catalog->count;
	file->manifest_ready = 0;
	return 0;
}

const struct auxfs_file *auxfs_catalog_find(const struct auxfs_catalog *catalog,
	const char *name, size_t name_length)
{
	if (!catalog || !name || auxfs_name_validate(name, name_length) < 0)
		return NULL;
	for (size_t index = 0; index < catalog->count; index++) {
		const struct auxfs_file *file = &catalog->files[index];

		if (file->name_length == name_length &&
		    !memcmp(file->name, name, name_length))
			return file;
	}
	return NULL;
}

void auxfs_file_chunk_cache_clear(struct auxfs_file *file)
{
	if (!file)
		return;
	for (unsigned int index = 0; index < AUXFS_CHUNK_CACHE_COUNT; index++) {
		struct auxfs_chunk_cache *entry = &file->chunk_cache[index];

		if (!entry->data)
			continue;
		aux_install_wipe(entry->data, entry->size);
		free(entry->data);
		*entry = (struct auxfs_chunk_cache){0};
	}
	file->open_count = 0;
}

int auxfs_read_window(const struct auxfs_file *file, uint64_t offset,
	uint32_t requested, uint64_t *length)
{
	if (!file || !length || offset > file->plain_size)
		return -EINVAL;
	*length = file->plain_size - offset;
	if (*length > requested)
		*length = requested;
	return 0;
}

int auxfs_chunk_window(uint64_t plain_size, uint64_t offset, uint32_t requested,
	uint64_t *cipher_offset, uint64_t *plain_offset, uint64_t *length)
{
	uint64_t chunk, chunks, last_size;

	if (!cipher_offset || !plain_offset || !length || offset > plain_size)
		return -EINVAL;
	chunks = plain_size / AUX_INSTALL_CHUNK_SIZE;
	if (plain_size % AUX_INSTALL_CHUNK_SIZE || !chunks)
		chunks++;
	chunk = offset / AUX_INSTALL_CHUNK_SIZE;
	if (chunk == chunks && offset == plain_size)
		chunk--;
	if (chunk > UINT64_MAX / (AUX_INSTALL_CHUNK_SIZE + AUX_INSTALL_TAG_SIZE))
		return -EOVERFLOW;
	*plain_offset = chunk * AUX_INSTALL_CHUNK_SIZE;
	*cipher_offset = chunk * (AUX_INSTALL_CHUNK_SIZE + AUX_INSTALL_TAG_SIZE);
	last_size = plain_size - *plain_offset;
	if (last_size > AUX_INSTALL_CHUNK_SIZE)
		last_size = AUX_INSTALL_CHUNK_SIZE;
	*length = last_size;
	if (*length > requested)
		*length = requested;
	if (offset > *plain_offset) {
		uint64_t skip = offset - *plain_offset;

		*plain_offset = offset;
		if (skip > *length)
			*length = 0;
		else
			*length -= skip;
	}
	return 0;
}

void auxfs_catalog_dead(struct auxfs_catalog *catalog)
{
	if (catalog) {
		catalog->enforcing = -1;
		for (size_t index = 0; index < catalog->count; index++)
			auxfs_file_chunk_cache_clear(&catalog->files[index]);
		for (size_t index = 0; index < catalog->count; index++)
			aux_install_wipe(catalog->files[index].wrapped_cek,
				sizeof(catalog->files[index].wrapped_cek));
		for (size_t index = 0; index < catalog->count; index++)
			aux_install_wipe(catalog->files[index].cek,
				sizeof(catalog->files[index].cek));
		for (size_t index = 0; index < catalog->count; index++) {
			if (catalog->files[index].sealed_plain) {
				aux_install_wipe(catalog->files[index].sealed_plain,
					(size_t)catalog->files[index].plain_size);
				free(catalog->files[index].sealed_plain);
				catalog->files[index].sealed_plain = NULL;
			}
			if (catalog->files[index].hashtree_data) {
				aux_install_wipe(catalog->files[index].hashtree_data,
					catalog->files[index].hashtree_size);
				free(catalog->files[index].hashtree_data);
				catalog->files[index].hashtree_data = NULL;
				catalog->files[index].hashtree_size = 0;
				catalog->files[index].hashtree =
					(struct aux_install_hashtree){0};
				catalog->files[index].hashtree_ready = 0;
			}
			if (catalog->files[index].hashtree_leaf) {
				aux_install_wipe(catalog->files[index].hashtree_leaf,
					AUX_INSTALL_HASHTREE_LEAF_SIZE);
				free(catalog->files[index].hashtree_leaf);
				catalog->files[index].hashtree_leaf = NULL;
				catalog->files[index].hashtree_leaf_index = 0;
				catalog->files[index].hashtree_leaf_ready = 0;
			}
		}
	}
}
