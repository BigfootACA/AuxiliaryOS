// SPDX-License-Identifier: LGPL-3.0-or-later
#include "internal.h"
#include <auxinstall/crypto-params.h>
#include <auxinstall/hashtree.h>
#include <string.h>

static uint64_t leaf_count(uint64_t size)
{
	return size / AUX_INSTALL_HASHTREE_LEAF_SIZE + (size % AUX_INSTALL_HASHTREE_LEAF_SIZE != 0);
}

int aux_install_hashtree_size(uint64_t plain_size, uint64_t *file_size)
{
	uint64_t count = leaf_count(plain_size);

	if (!count || !file_size)
		return AUX_INSTALL_E_ARGUMENT;
	if (count > UINT32_MAX)
		return AUX_INSTALL_E_LIMIT;
	*file_size = AUX_INSTALL_HASHTREE_HEADER_SIZE + count * AUX_INSTALL_SHA256_SIZE;
	if (*file_size > AUX_INSTALL_HASHTREE_MAX_SIZE)
		return AUX_INSTALL_E_LIMIT;
	return AUX_INSTALL_OK;
}

static void parent_hash(uint8_t out[32], const uint8_t left[32], const uint8_t right[32])
{
	struct aux_install_sha256 sha;
	const uint8_t tag = 1;

	aux_install_sha256_init(&sha);
	aux_install_sha256_update(&sha, &tag, 1);
	aux_install_sha256_update(&sha, left, 32);
	aux_install_sha256_update(&sha, right, 32);
	aux_install_sha256_final(&sha, out);
}

static void merkle_root(uint8_t root[32], const uint8_t *hashes, uint32_t count)
{
	uint8_t peaks[32][32];
	uint32_t remaining = count;
	unsigned level = 0;

	for (uint32_t index = 0; index < count; index++, hashes += 32) {
		uint8_t current[32];
		unsigned height = 0;
		uint32_t occupied = index;

		memcpy(current, hashes, sizeof(current));
		while (occupied & 1) {
			parent_hash(current, peaks[height++], current);
			occupied >>= 1;
		}
		memcpy(peaks[height], current, sizeof(current));
	}

	/* Smaller peaks make up the right edge of the tree. */
	while (!(remaining & 1)) {
		remaining >>= 1;
		level++;
	}
	memcpy(root, peaks[level], 32);
	for (remaining >>= 1, level++; remaining; remaining >>= 1, level++)
		if (remaining & 1)
			parent_hash(root, peaks[level], root);
}

int aux_install_hashtree_open(const void *data, size_t size, uint64_t plain_size,
	const struct aux_install_hashtree_ref *expected, struct aux_install_hashtree *tree)
{
	const uint8_t *bytes = data;
	uint8_t root[32];
	uint64_t file_size;
	int error;

	if (!tree)
		return AUX_INSTALL_E_ARGUMENT;
	*tree = (struct aux_install_hashtree){0};
	if (!data || !expected || expected->leaf_size != AUX_INSTALL_HASHTREE_LEAF_SIZE)
		return AUX_INSTALL_E_ARGUMENT;
	error = aux_install_hashtree_size(plain_size, &file_size);
	if (error)
		return error;
	if (file_size > AUX_INSTALL_HASHTREE_MAX_SIZE || size != file_size ||
	    memcmp(bytes, AUX_INSTALL_HASHTREE_MAGIC, sizeof(AUX_INSTALL_HASHTREE_MAGIC) - 1) ||
	    aux_load_be(bytes + 9, 4) != expected->leaf_size ||
	    aux_load_be(bytes + 13, 8) != plain_size ||
	    aux_load_be(bytes + 21, 4) != leaf_count(plain_size))
		return AUX_INSTALL_E_FORMAT;
	bytes += AUX_INSTALL_HASHTREE_HEADER_SIZE;
	merkle_root(root, bytes, (uint32_t)leaf_count(plain_size));
	if (memcmp(root, expected->root, sizeof(root)))
		return AUX_INSTALL_E_DIGEST;
	*tree = (struct aux_install_hashtree){bytes, plain_size, (uint32_t)leaf_count(plain_size)};
	return AUX_INSTALL_OK;
}

int aux_install_hashtree_leaf_verify(const struct aux_install_hashtree *tree, uint32_t index,
	const void *data, size_t size)
{
	const uint8_t tag = 0;
	uint8_t digest[32];
	struct aux_install_sha256 sha;
	uint64_t offset, length;

	if (!tree || !tree->leaves || !data || index >= tree->leaf_count)
		return AUX_INSTALL_E_ARGUMENT;
	offset = (uint64_t)index * AUX_INSTALL_HASHTREE_LEAF_SIZE;
	length = tree->plain_size - offset;
	if (length > AUX_INSTALL_HASHTREE_LEAF_SIZE)
		length = AUX_INSTALL_HASHTREE_LEAF_SIZE;
	if (size != length)
		return AUX_INSTALL_E_FORMAT;
	aux_install_sha256_init(&sha);
	aux_install_sha256_update(&sha, &tag, 1);
	aux_install_sha256_update(&sha, data, size);
	aux_install_sha256_final(&sha, digest);
	return memcmp(digest, tree->leaves + (size_t)index * 32, sizeof(digest)) ?
		AUX_INSTALL_E_DIGEST : AUX_INSTALL_OK;
}
