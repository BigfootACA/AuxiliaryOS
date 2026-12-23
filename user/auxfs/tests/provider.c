// SPDX-License-Identifier: LGPL-3.0-or-later
#include "../auxfs.h"

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <monocypher.h>
#include <monocypher-ed25519.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "auxinstall-vectors.h"

#define WIPE_LOG_LIMIT 128U

static size_t wipe_log[WIPE_LOG_LIMIT];
static size_t wipe_log_count;

void __real_aux_install_wipe(void *data, size_t size);

void __wrap_aux_install_wipe(void *data, size_t size)
{
	if (wipe_log_count < WIPE_LOG_LIMIT)
		wipe_log[wipe_log_count] = size;
	wipe_log_count++;
	__real_aux_install_wipe(data, size);
}

static void wipe_log_reset(void)
{
	wipe_log_count = 0;
}

static int wipe_log_has(size_t size)
{
	size_t limit = wipe_log_count < WIPE_LOG_LIMIT ? wipe_log_count : WIPE_LOG_LIMIT;

	for (size_t index = 0; index < limit; index++)
		if (wipe_log[index] == size)
			return 1;
	return 0;
}

struct fake_transport {
	uint8_t *input;
	size_t input_size;
	size_t input_offset;
	uint64_t clock;
	uint64_t first_deadline;
	int have_deadline;
	int deadline_changed;
	uint32_t request_id;
	unsigned int request_count;
	unsigned int read_count;
	uint64_t read_offsets[16];
	uint32_t read_lengths[16];
	uint16_t pending_type;
	int pending_frame;
};

static void put16(uint8_t *buffer, uint16_t value)
{
	buffer[0] = (uint8_t)value;
	buffer[1] = (uint8_t)(value >> 8);
}

static void put32(uint8_t *buffer, uint32_t value)
{
	for (unsigned int index = 0; index < 4; index++)
		buffer[index] = (uint8_t)(value >> (index * 8));
}

static void put64(uint8_t *buffer, uint64_t value)
{
	for (unsigned int index = 0; index < 8; index++)
		buffer[index] = (uint8_t)(value >> (index * 8));
}

static void put64be(uint8_t *buffer, uint64_t value)
{
	for (unsigned int index = 0; index < 8; index++)
		buffer[index] = (uint8_t)(value >> ((7 - index) * 8));
}

static uint32_t get32(const uint8_t *buffer)
{
	uint32_t value = 0;

	for (unsigned int index = 0; index < 4; index++)
		value |= (uint32_t)buffer[index] << (index * 8);
	return value;
}

static uint64_t get64(const uint8_t *buffer)
{
	uint64_t value = 0;

	for (unsigned int index = 0; index < 8; index++)
		value |= (uint64_t)buffer[index] << (index * 8);
	return value;
}

static size_t append_frame(uint8_t *buffer, size_t offset, uint16_t type,
	uint16_t flags, uint32_t request_id, const void *payload, size_t length)
{
	memcpy(buffer + offset, AUX_PROVIDER_MAGIC, 4);
	put16(buffer + offset + 4, type);
	put16(buffer + offset + 6, flags);
	put32(buffer + offset + 8, request_id);
	put32(buffer + offset + 12, (uint32_t)length);
	if (length)
		memcpy(buffer + offset + AUX_PROVIDER_HEADER_SIZE, payload, length);
	return offset + AUX_PROVIDER_HEADER_SIZE + length;
}

static int fake_read(void *context, void *buffer, size_t length,
	uint64_t deadline, size_t *transferred)
{
	struct fake_transport *fake = context;

	if (!fake->have_deadline) {
		fake->first_deadline = deadline;
		fake->have_deadline = 1;
	} else if (fake->first_deadline != deadline) {
		fake->deadline_changed = 1;
	}
	if (fake->input_offset + length > fake->input_size)
		return AUX_PROVIDER_E_IO;
	memcpy(buffer, fake->input + fake->input_offset, length);
	fake->input_offset += length;
	*transferred = length;
	fake->clock++;
	return AUX_PROVIDER_OK;
}

static int fake_write(void *context, const void *buffer, size_t length,
	uint64_t deadline, size_t *transferred)
{
	struct fake_transport *fake = context;
	const uint8_t *bytes = buffer;

	(void)deadline;
	if (length >= AUX_PROVIDER_HEADER_SIZE &&
		!memcmp(bytes, AUX_PROVIDER_MAGIC, 4)) {
		uint16_t type = (uint16_t)bytes[4] | ((uint16_t)bytes[5] << 8);

		fake->request_count++;
		fake->request_id = (uint32_t)bytes[8] |
			((uint32_t)bytes[9] << 8) |
			((uint32_t)bytes[10] << 16) |
			((uint32_t)bytes[11] << 24);
		fake->pending_type = type;
		fake->pending_frame = 1;
		if (type == AUX_PROVIDER_READ &&
			length >= AUX_PROVIDER_HEADER_SIZE + 20) {
			const uint8_t *request = bytes + AUX_PROVIDER_HEADER_SIZE;
			unsigned int index = fake->read_count++;

			if (index < sizeof(fake->read_offsets) /
				sizeof(fake->read_offsets[0])) {
				fake->read_offsets[index] = get64(request + 8);
				fake->read_lengths[index] = get32(request + 16);
			}
			fake->pending_frame = 0;
		}
	} else if (fake->pending_frame) {
		if (fake->pending_type == AUX_PROVIDER_READ && length >= 20) {
			unsigned int index = fake->read_count++;

			if (index < sizeof(fake->read_offsets) /
				sizeof(fake->read_offsets[0])) {
				fake->read_offsets[index] = get64(bytes + 8);
				fake->read_lengths[index] = get32(bytes + 16);
			}
		}
		fake->pending_frame = 0;
	}
	*transferred = length;
	fake->clock++;
	return AUX_PROVIDER_OK;
}

static uint64_t fake_clock(void *context)
{
	return ((struct fake_transport *)context)->clock++;
}

static void provider_init(struct auxfs_provider *provider,
	struct fake_transport *fake)
{
	memset(provider, 0, sizeof(*provider));
	provider->started = 1;
	provider->max_frame = AUX_PROVIDER_DEFAULT_MAX_FRAME;
	provider->next_request = 1;
	provider->transport = (struct auxfs_transport){
		.input = -1, .output = -1,
	};
	provider->wire = (struct aux_provider_transport){
		.context = fake,
		.read = fake_read,
		.write = fake_write,
		.clock = fake_clock,
		.timeout_ms = AUX_PROVIDER_DEFAULT_TIMEOUT_MS,
		.max_frame = provider->max_frame,
	};
}

static void provider_cleanup(struct auxfs_provider *provider,
	struct fake_transport *fake)
{
	(void)fake;
	auxfs_provider_destroy(provider);
}

static void bind_test_handle(struct auxfs_provider *provider,
	struct auxfs_file *file, uint64_t handle)
{
	provider->open_handles[0] = (typeof(provider->open_handles[0])){
		.handle = handle,
		.generation = file->generation,
		.file = file,
		.active = 1,
	};
	file->open_count = 1;
}

static void vector_hash(const void *data, size_t size,
	uint8_t output[AUX_INSTALL_SHA256_SIZE])
{
	struct aux_install_sha256 hash;

	aux_install_sha256_init(&hash);
	assert(aux_install_sha256_update(&hash, data, size) == 0);
	aux_install_sha256_final(&hash, output);
}

static void seal_test_chunk(uint8_t *cipher, const uint8_t *plain,
	size_t size, const uint8_t key[AUX_INSTALL_KEY_SIZE],
	const uint8_t artifact_id[AUX_INSTALL_UUID_SIZE], uint64_t total_size,
	uint64_t index)
{
	uint8_t nonce[AUX_INSTALL_NONCE_SIZE] = {0};
	uint8_t ad[sizeof(AUX_INSTALL_CHUNK_AD) - 1 + AUX_INSTALL_UUID_SIZE + 17] =
		AUX_INSTALL_CHUNK_AD;
	crypto_aead_ctx context;

	put64be(nonce + 4, index);
	memcpy(ad + sizeof(AUX_INSTALL_CHUNK_AD) - 1, artifact_id,
		AUX_INSTALL_UUID_SIZE);
	put64be(ad + sizeof(ad) - 17, total_size);
	put64be(ad + sizeof(ad) - 9, index);
	ad[sizeof(ad) - 1] = index + 1 ==
		total_size / AUX_INSTALL_CHUNK_SIZE +
		(total_size % AUX_INSTALL_CHUNK_SIZE != 0);
	crypto_aead_init_ietf(&context, key, nonce);
	crypto_aead_write(&context, cipher, cipher + size, ad, sizeof(ad),
		plain, size);
	crypto_wipe(&context, sizeof(context));
}

static const uint8_t *find_bytes(const uint8_t *buffer, size_t size,
	const char *needle)
{
	size_t needle_size = strlen(needle);

	for (size_t offset = 0; offset + needle_size <= size; offset++)
		if (!memcmp(buffer + offset, needle, needle_size))
			return buffer + offset;
	return NULL;
}

static void resign_manifest(uint8_t *buffer, size_t size)
{
	uint8_t key[64], public_key[32], seed[32];

	memcpy(seed, v_manifest_seed, sizeof(seed));
	crypto_ed25519_key_pair(key, public_key, seed);
	crypto_ed25519_sign(buffer + size - AUX_INSTALL_SIGNATURE_SIZE, key,
		buffer, size - AUX_INSTALL_SIGNATURE_SIZE);
	crypto_wipe(key, sizeof(key));
	crypto_wipe(seed, sizeof(seed));
}

static void sparse_leaf_hash(uint8_t leaf[AUX_INSTALL_SHA256_SIZE])
{
	uint8_t *zero = calloc(1, AUX_INSTALL_HASHTREE_LEAF_SIZE);
	struct aux_install_sha256 hash;
	const uint8_t tag = 0;

	assert(zero);
	aux_install_sha256_init(&hash);
	assert(!aux_install_sha256_update(&hash, &tag, 1));
	assert(!aux_install_sha256_update(&hash, zero,
		AUX_INSTALL_HASHTREE_LEAF_SIZE));
	aux_install_sha256_final(&hash, leaf);
	free(zero);
}

static void sparse_tree_root(uint8_t root[AUX_INSTALL_SHA256_SIZE])
{
	const uint32_t leaf_count = 4096;
	uint8_t *level = calloc(leaf_count, AUX_INSTALL_SHA256_SIZE);
	uint8_t leaf[AUX_INSTALL_SHA256_SIZE];
	uint8_t parent[AUX_INSTALL_SHA256_SIZE];
	struct aux_install_sha256 hash;
	uint32_t count = leaf_count;

	assert(level);
	sparse_leaf_hash(leaf);
	for (uint32_t index = 0; index < leaf_count; index++)
		memcpy(level + index * AUX_INSTALL_SHA256_SIZE, leaf,
			AUX_INSTALL_SHA256_SIZE);
	while (count > 1) {
		uint32_t next_count = (count + 1) / 2;
		uint8_t *next = calloc(next_count, AUX_INSTALL_SHA256_SIZE);

		assert(next);
		for (uint32_t index = 0; index < next_count; index++) {
			if (index * 2 + 1 == count) {
				memcpy(next + index * AUX_INSTALL_SHA256_SIZE,
					level + index * 2 * AUX_INSTALL_SHA256_SIZE,
					AUX_INSTALL_SHA256_SIZE);
				continue;
			}
			const uint8_t tag = 1;

			aux_install_sha256_init(&hash);
			assert(!aux_install_sha256_update(&hash, &tag, 1));
			assert(!aux_install_sha256_update(&hash,
				level + index * 2 * AUX_INSTALL_SHA256_SIZE,
				AUX_INSTALL_SHA256_SIZE));
			assert(!aux_install_sha256_update(&hash,
				level + (index * 2 + 1) * AUX_INSTALL_SHA256_SIZE,
				AUX_INSTALL_SHA256_SIZE));
			aux_install_sha256_final(&hash, parent);
			memcpy(next + index * AUX_INSTALL_SHA256_SIZE, parent,
				AUX_INSTALL_SHA256_SIZE);
		}
		free(level);
		level = next;
		count = next_count;
	}
	memcpy(root, level, AUX_INSTALL_SHA256_SIZE);
	free(level);
}

static uint8_t *make_sparse_tree(uint64_t plain_size, size_t *size_out)
{
	uint64_t tree_size;
	uint64_t leaf_count;
	uint8_t leaf[AUX_INSTALL_SHA256_SIZE];
	uint8_t *tree;

	assert(!aux_install_hashtree_size(plain_size, &tree_size));
	leaf_count = plain_size / AUX_INSTALL_HASHTREE_LEAF_SIZE;
	if (plain_size % AUX_INSTALL_HASHTREE_LEAF_SIZE)
		leaf_count++;
	assert(leaf_count <= UINT32_MAX);
	assert(tree_size <= SIZE_MAX);
	tree = calloc(1, (size_t)tree_size);
	assert(tree);
	memcpy(tree, AUX_INSTALL_HASHTREE_MAGIC,
		sizeof(AUX_INSTALL_HASHTREE_MAGIC) - 1);
	for (unsigned int index = 0; index < 4; index++)
		tree[9 + index] = (uint8_t)(AUX_INSTALL_HASHTREE_LEAF_SIZE >>
			((3 - index) * 8));
	for (unsigned int index = 0; index < 8; index++)
		tree[13 + index] = (uint8_t)(plain_size >> ((7 - index) * 8));
	for (unsigned int index = 0; index < 4; index++)
		tree[21 + index] = (uint8_t)(leaf_count >> ((3 - index) * 8));
	sparse_leaf_hash(leaf);
	for (uint64_t index = 0; index < tree_size - 25; index += 32)
		memcpy(tree + 25 + index, leaf, sizeof(leaf));
	*size_out = (size_t)tree_size;
	return tree;
}

static void hex_encode(const uint8_t *data, size_t size, char *text)
{
	static const char digits[] = "0123456789abcdef";

	for (size_t index = 0; index < size; index++) {
		text[index * 2] = digits[data[index] >> 4];
		text[index * 2 + 1] = digits[data[index] & 0xf];
	}
	text[size * 2] = 0;
}

static int replace_once(uint8_t *buffer, size_t *size, size_t capacity,
	const char *old, const char *replacement)
{
	size_t old_size = strlen(old);
	size_t replacement_size = strlen(replacement);
	size_t found = SIZE_MAX;

	for (size_t offset = 0; offset + old_size <= *size; offset++) {
		if (memcmp(buffer + offset, old, old_size))
			continue;
		if (found != SIZE_MAX)
			return -1;
		found = offset;
	}
	if (found == SIZE_MAX || replacement_size > capacity ||
		*size > capacity - replacement_size + old_size)
		return -1;
	memmove(buffer + found + replacement_size,
		buffer + found + old_size, *size - found - old_size);
	memcpy(buffer + found, replacement, replacement_size);
	*size += replacement_size - old_size;
	return 0;
}

static int replace_after(uint8_t *buffer, size_t *size, size_t capacity,
	const char *anchor, const char *old, const char *replacement)
{
	size_t anchor_size = strlen(anchor);
	size_t old_size = strlen(old);
	size_t replacement_size = strlen(replacement);
	size_t anchor_offset = SIZE_MAX;
	size_t found = SIZE_MAX;

	for (size_t offset = 0; offset + anchor_size <= *size; offset++) {
		if (!memcmp(buffer + offset, anchor, anchor_size)) {
			anchor_offset = offset + anchor_size;
			break;
		}
	}
	if (anchor_offset == SIZE_MAX)
		return -1;
	for (size_t offset = anchor_offset;
		offset + old_size <= *size; offset++) {
		if (memcmp(buffer + offset, old, old_size))
			continue;
		if (found != SIZE_MAX)
			return -1;
		found = offset;
	}
	if (found == SIZE_MAX || replacement_size > capacity ||
		*size > capacity - replacement_size + old_size)
		return -1;
	memmove(buffer + found + replacement_size,
		buffer + found + old_size, *size - found - old_size);
	memcpy(buffer + found, replacement, replacement_size);
	*size += replacement_size - old_size;
	return 0;
}

static int replace_root(uint8_t *buffer, size_t size, const char *root)
{
	static const char prefix[] = "\"root\":\"";
	size_t found = SIZE_MAX;

	for (size_t offset = 0; offset + sizeof(prefix) - 1 <= size; offset++) {
		if (memcmp(buffer + offset, prefix, sizeof(prefix) - 1))
			continue;
		if (found != SIZE_MAX)
			return -1;
		found = offset;
	}
	if (found == SIZE_MAX || found + sizeof(prefix) - 1 + 64 >= size ||
		buffer[found + sizeof(prefix) - 1 + 64] != '"')
		return -1;
	memcpy(buffer + found + sizeof(prefix) - 1, root, 64);
	return 0;
}

static uint8_t *make_sparse_manifest(size_t *size_out)
{
	const size_t signature_size = AUX_INSTALL_SIGNATURE_SIZE;
	const uint8_t *body_start;
	uint8_t *body, *envelope;
	uint8_t root[AUX_INSTALL_SHA256_SIZE];
	char root_text[AUX_INSTALL_SHA256_SIZE * 2 + 1];
	char header[128];
	const uint8_t *key_start;
	const uint8_t *key_end;
	size_t body_size, capacity, key_size;
	int header_size;
	size_t total_size;

	body_start = find_bytes(v_manifest, sizeof(v_manifest) - signature_size, "{");
	assert(body_start && body_start <
		v_manifest + sizeof(v_manifest) - signature_size);
	body_size = (size_t)(v_manifest + sizeof(v_manifest) - signature_size -
		body_start);
	capacity = body_size + 128;
	body = malloc(capacity);
	assert(body);
	memcpy(body, body_start, body_size);
	sparse_tree_root(root);
	hex_encode(root, sizeof(root), root_text);
	assert(!replace_once(body, &body_size, capacity,
		"\"plain_size\":2097189,\"cipher_size\":2097189",
		"\"plain_size\":4294967296,\"cipher_size\":4294967296"));
	assert(!replace_after(body, &body_size, capacity,
		"\"role\":\"windows-image\"",
		"\"partition_bytes\":2101285",
		"\"partition_bytes\":4294971392"));
	assert(!replace_after(body, &body_size, capacity,
		"\"role\":\"hash-tree\"",
		"\"partition_bytes\":121",
		"\"partition_bytes\":131097"));
	assert(!replace_once(body, &body_size, capacity,
		"\"plain_size\":121,\"cipher_size\":121",
		"\"plain_size\":131097,\"cipher_size\":131097"));
	assert(!replace_root(body, body_size, root_text));
	key_start = v_manifest + sizeof(AUX_INSTALL_MANIFEST_MAGIC) - 1;
	key_end = memchr(key_start, '\n', 32);
	assert(key_end && key_end > key_start);
	key_size = (size_t)(key_end - key_start);
	header_size = snprintf(header, sizeof(header),
		"AUXINSTALL1\n%.*s\n7\n%zu\n64\n",
		(int)key_size, key_start, body_size);
	assert(header_size > 0 && (size_t)header_size < sizeof(header));
	total_size = header_size + (int)body_size + (int)signature_size;
	envelope = calloc(1, (size_t)total_size);
	assert(envelope);
	memcpy(envelope, header, (size_t)header_size);
	memcpy(envelope + header_size, body, body_size);
	resign_manifest(envelope, total_size);
	free(body);
	*size_out = (size_t)total_size;
	return envelope;
}

static int vector_lookup(void *context,
	const uint8_t id[AUX_INSTALL_KEY_ID_SIZE],
	uint8_t public_key[AUX_INSTALL_PUBLIC_KEY_SIZE])
{
	uint8_t digest[AUX_INSTALL_SHA256_SIZE];

	vector_hash(context, AUX_INSTALL_PUBLIC_KEY_SIZE, digest);
	if (memcmp(id, digest, AUX_INSTALL_KEY_ID_SIZE))
		return AUX_INSTALL_E_KEY;
	memcpy(public_key, context, AUX_INSTALL_PUBLIC_KEY_SIZE);
	return AUX_INSTALL_OK;
}

static void test_manifest_defers_artifact_reads(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	struct aux_install_manifest manifest;
	struct aux_install_artifact artifact;
	struct auxfs_file *manifest_file;
	uint8_t *frames;
	uint8_t response[20];
	size_t frame_size = 0;

	assert(provider);
	provider_init(provider, &fake);
	assert(!aux_install_manifest_verify(v_manifest, sizeof(v_manifest), 0,
		vector_lookup, (void *)v_manifest_public, &manifest));
	assert(!auxfs_catalog_add(&provider->catalog,
		AUX_PROVIDER_MANIFEST_NAME, strlen(AUX_PROVIDER_MANIFEST_NAME),
		AUXFS_FILE_PLAIN, sizeof(v_manifest), sizeof(v_manifest)));
	manifest_file = &provider->catalog.files[provider->catalog.count - 1];
	vector_hash(v_manifest, sizeof(v_manifest), manifest_file->cipher_sha256);
	for (size_t index = 0; index < manifest.artifact_count; index++) {
		struct auxfs_file *file;
		enum auxfs_file_kind kind;

		assert(!aux_install_manifest_artifact(&manifest, index, &artifact));
		kind = artifact.encoding == AUX_INSTALL_PLAIN ? AUXFS_FILE_PLAIN :
			artifact.encoding == AUX_INSTALL_CHUNKED ? AUXFS_FILE_CHUNKED :
			AUXFS_FILE_SEALED;
		assert(!auxfs_catalog_add(&provider->catalog,
			(const char *)artifact.name.data, artifact.name.size, kind,
			artifact.plain_size, artifact.cipher_size));
		file = &provider->catalog.files[provider->catalog.count - 1];
		memcpy(file->cipher_sha256, artifact.cipher_sha256,
			sizeof(file->cipher_sha256));
	}
	frames = malloc(sizeof(v_manifest) + 3 * AUX_PROVIDER_HEADER_SIZE + 20);
	assert(frames);
	put64(response, 11);
	put64(response + 8, sizeof(v_manifest));
	put32(response + 16, AUX_PROVIDER_FILE_REGULAR);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1, response, sizeof(response));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 2, v_manifest, sizeof(v_manifest));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_CLOSE_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 3, NULL, 0);
	fake.input = frames;
	fake.input_size = frame_size;
	assert(auxfs_provider_verify_manifest(provider, 0, vector_lookup,
		(void *)v_manifest_public) == 0);
	assert(fake.input_offset == frame_size);
	assert(fake.request_count == 3);
	assert(auxfs_provider_verify_manifest(provider, 0, vector_lookup,
		(void *)v_manifest_public) == -EBUSY);
	assert(fake.request_count == 3);
	provider_cleanup(provider, &fake);
	free(provider);
	free(frames);
}

static void test_four_gib_manifest_defers_artifact_reads(void)
{
	const uint64_t four_gib = UINT64_C(4) * 1024 * 1024 * 1024;
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	struct aux_install_manifest manifest;
	struct aux_install_artifact artifact;
	struct auxfs_file *manifest_file;
	struct auxfs_file *large_file = NULL;
	uint8_t *manifest_data;
	uint8_t *frames;
	uint8_t *tree_data;
	uint8_t *leaf_data;
	uint8_t *data_frames;
	uint8_t response[20];
	uint8_t output[16];
	uint32_t large_file_count = 0;
	uint32_t received;
	uint32_t next_request;
	int verify_result;
	size_t manifest_size, frame_size = 0, tree_size, data_frame_size = 0;

	assert(provider);
	provider_init(provider, &fake);
	manifest_data = make_sparse_manifest(&manifest_size);
	assert(manifest_data);
	assert(!aux_install_manifest_verify(manifest_data, manifest_size, 0,
		vector_lookup, (void *)v_manifest_public, &manifest));
	assert(!auxfs_catalog_add(&provider->catalog,
		AUX_PROVIDER_MANIFEST_NAME, strlen(AUX_PROVIDER_MANIFEST_NAME),
		AUXFS_FILE_PLAIN, manifest_size, manifest_size));
	manifest_file = &provider->catalog.files[provider->catalog.count - 1];
	vector_hash(manifest_data, manifest_size, manifest_file->cipher_sha256);
	for (size_t index = 0; index < manifest.artifact_count; index++) {
		enum auxfs_file_kind kind;

		assert(!aux_install_manifest_artifact(&manifest, index, &artifact));
		kind = artifact.encoding == AUX_INSTALL_PLAIN ? AUXFS_FILE_PLAIN :
			artifact.encoding == AUX_INSTALL_CHUNKED ? AUXFS_FILE_CHUNKED :
			AUXFS_FILE_SEALED;
		assert(!auxfs_catalog_add(&provider->catalog,
			(const char *)artifact.name.data, artifact.name.size, kind,
			artifact.plain_size, artifact.cipher_size));
		memcpy(provider->catalog.files[provider->catalog.count - 1].cipher_sha256,
			artifact.cipher_sha256,
			sizeof(provider->catalog.files[provider->catalog.count - 1].cipher_sha256));
		if (artifact.role == AUX_INSTALL_ROLE_WINDOWS_IMAGE) {
			assert(artifact.plain_size == four_gib);
			large_file_count++;
		}
	}
	assert(large_file_count == 1);
	frames = malloc(manifest_size + 3 * AUX_PROVIDER_HEADER_SIZE + 20);
	assert(frames);
	put64(response, 11);
	put64(response + 8, manifest_size);
	put32(response + 16, AUX_PROVIDER_FILE_REGULAR);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1, response, sizeof(response));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 2, manifest_data, manifest_size);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_CLOSE_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 3, NULL, 0);
	fake.input = frames;
	fake.input_size = frame_size;
	verify_result = auxfs_provider_verify_manifest(provider, 0, vector_lookup,
		(void *)v_manifest_public);
	assert(verify_result == 0);
	assert(fake.input_offset == frame_size && fake.request_count == 3 &&
		fake.read_count == 1 && fake.read_offsets[0] == 0 &&
		fake.read_lengths[0] == manifest_size);
	for (size_t index = 0; index < provider->catalog.count; index++) {
		struct auxfs_file *file = &provider->catalog.files[index];

		if (file->manifest_artifact.role == AUX_INSTALL_ROLE_WINDOWS_IMAGE)
			large_file = file;
	}
	assert(large_file);
	next_request = provider->next_request;
	provider->open_handles[0] = (typeof(provider->open_handles[0])){
		.handle = 100,
		.generation = large_file->generation,
		.file = large_file,
		.active = 1,
	};
	large_file->open_count = 1;
	tree_data = make_sparse_tree(four_gib, &tree_size);
	leaf_data = calloc(1, AUX_INSTALL_HASHTREE_LEAF_SIZE);
	data_frames = malloc(tree_size + AUXFS_READ_LIMIT +
		4 * AUX_PROVIDER_HEADER_SIZE + 20);
	assert(tree_data && leaf_data && data_frames);
	put64(response, 101);
	put64(response + 8, tree_size);
	put32(response + 16, AUX_PROVIDER_FILE_REGULAR);
	data_frame_size = append_frame(data_frames, data_frame_size,
		AUX_PROVIDER_OPEN_REPLY, AUX_PROVIDER_FLAG_REPLY, next_request,
		response, sizeof(response));
	data_frame_size = append_frame(data_frames, data_frame_size,
		AUX_PROVIDER_READ_REPLY, AUX_PROVIDER_FLAG_REPLY, next_request + 1,
		tree_data, tree_size);
	data_frame_size = append_frame(data_frames, data_frame_size,
		AUX_PROVIDER_CLOSE_REPLY, AUX_PROVIDER_FLAG_REPLY, next_request + 2,
		NULL, 0);
	data_frame_size = append_frame(data_frames, data_frame_size,
		AUX_PROVIDER_READ_REPLY, AUX_PROVIDER_FLAG_REPLY, next_request + 3,
		leaf_data, AUXFS_READ_LIMIT);
	fake.input = data_frames;
	fake.input_size = data_frame_size;
	fake.input_offset = 0;
	assert(!auxfs_provider_prepare_file(provider, large_file));
	assert(fake.request_count == 6 && fake.read_count == 2 &&
		fake.read_offsets[1] == 0 && fake.read_lengths[1] == tree_size);
	assert(!auxfs_provider_read_file(provider, large_file, 100,
		2 * (uint64_t)AUXFS_READ_LIMIT, output, sizeof(output),
		&received) && received == sizeof(output));
	assert(!memcmp(output, leaf_data, sizeof(output)) && fake.request_count == 7 &&
		fake.read_count == 3 &&
		fake.read_offsets[2] == 2 * (uint64_t)AUXFS_READ_LIMIT &&
		fake.read_lengths[2] == AUXFS_READ_LIMIT);
	provider_cleanup(provider, &fake);
	free(provider);
	free(frames);
	free(manifest_data);
	free(tree_data);
	free(leaf_data);
	free(data_frames);
}

static void test_chunk_cache(void)
{
	const uint64_t plain_size = 2 * (uint64_t)AUX_INSTALL_CHUNK_SIZE;
	const size_t cipher_chunk = AUX_INSTALL_CHUNK_SIZE + AUX_INSTALL_TAG_SIZE;
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	struct auxfs_file *file;
	uint8_t *plain = malloc((size_t)plain_size);
	uint8_t *cipher = malloc(2 * cipher_chunk);
	uint8_t *frames = malloc(2 * cipher_chunk +
		6 * AUX_PROVIDER_HEADER_SIZE + 20);
	uint8_t response[20];
	uint8_t output[512];
	uint64_t handle, size;
	uint32_t received;
	size_t frame_size = 0;

	assert(provider && plain && cipher && frames);
	provider_init(provider, &fake);
	assert(!auxfs_catalog_add(&provider->catalog, "chunks", 6,
		AUXFS_FILE_CHUNKED, plain_size, 2 * cipher_chunk));
	file = &provider->catalog.files[0];
	file->has_cek = 1;
	memcpy(file->cek, v_wrap_0_cek, sizeof(file->cek));
	memcpy(file->artifact_id, v_wrap_0_artifact_id,
		sizeof(file->artifact_id));
	for (size_t index = 0; index < (size_t)plain_size; index++)
		plain[index] = (uint8_t)(index % 251);
	seal_test_chunk(cipher, plain, AUX_INSTALL_CHUNK_SIZE, file->cek,
		file->artifact_id, plain_size, 0);
	seal_test_chunk(cipher + cipher_chunk, plain + AUX_INSTALL_CHUNK_SIZE,
		AUX_INSTALL_CHUNK_SIZE, file->cek, file->artifact_id, plain_size, 1);
	put64(response, 0x99);
	put64(response + 8, 2 * cipher_chunk);
	put32(response + 16, AUX_PROVIDER_FILE_REGULAR);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1, response, sizeof(response));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY | AUX_PROVIDER_FLAG_MORE, 2, cipher,
		AUXFS_READ_LIMIT);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 2, cipher + AUXFS_READ_LIMIT,
		AUX_INSTALL_TAG_SIZE);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY | AUX_PROVIDER_FLAG_MORE, 3,
		cipher + cipher_chunk, AUXFS_READ_LIMIT);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 3,
		cipher + cipher_chunk + AUXFS_READ_LIMIT, AUX_INSTALL_TAG_SIZE);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_CLOSE_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 4, NULL, 0);
	fake.input = frames;
	fake.input_size = frame_size;
	assert(!auxfs_provider_open(provider, "chunks", 6, &handle, &size));
	assert(handle == 0x99 && size == 2 * cipher_chunk &&
		file->open_count == 1);
	assert(!auxfs_provider_read_file(provider, file, handle, 0, output,
		sizeof(output), &received) && received == sizeof(output) &&
		!memcmp(output, plain, sizeof(output)));
	assert(!auxfs_provider_read_file(provider, file, handle, 512, output,
		sizeof(output), &received) && received == sizeof(output) &&
		!memcmp(output, plain + 512, sizeof(output)));
	assert(!auxfs_provider_read_file(provider, file, handle,
		AUX_INSTALL_CHUNK_SIZE, output, sizeof(output), &received) &&
		received == sizeof(output) &&
		!memcmp(output, plain + AUX_INSTALL_CHUNK_SIZE, sizeof(output)));
	assert(!auxfs_provider_read_file(provider, file, handle,
		AUX_INSTALL_CHUNK_SIZE + 512, output, sizeof(output), &received) &&
		received == sizeof(output) &&
		!memcmp(output, plain + AUX_INSTALL_CHUNK_SIZE + 512,
			sizeof(output)));
	assert(!auxfs_provider_read_file(provider, file, handle, 0, output,
		sizeof(output), &received) && received == sizeof(output));
	assert(fake.read_count == 2 && fake.read_offsets[0] == 0 &&
		fake.read_offsets[1] == AUX_INSTALL_CHUNK_SIZE + AUX_INSTALL_TAG_SIZE);
	assert(file->chunk_cache[0].data || file->chunk_cache[1].data);
	provider->has_install_id = 1;
	assert(auxfs_provider_set_cek_wrap_key(provider, v_wrap_0_cek) == -EBUSY);
	assert(!auxfs_provider_read_file(provider, file, handle, 0, output,
		sizeof(output), &received) && received == sizeof(output));
	assert(fake.read_count == 2);
	assert(!auxfs_provider_close(provider, handle));
	assert(file->open_count == 0 && !file->chunk_cache[0].data &&
		!file->chunk_cache[1].data && fake.request_count == 4);
	assert(auxfs_provider_read_file(provider, file, handle, 0, output,
		sizeof(output), &received) == -EBADF);
	provider_cleanup(provider, &fake);
	free(provider);
	free(plain);
	free(cipher);
	free(frames);
}

static void test_chunk_authentication_error(void)
{
	const uint64_t plain_size = 37;
	const uint32_t cipher_size = plain_size + AUX_INSTALL_TAG_SIZE;
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	struct auxfs_file *file;
	uint8_t plain[37], cipher[cipher_size];
	uint8_t frames[3 * AUX_PROVIDER_HEADER_SIZE + 20 + cipher_size];
	uint8_t response[20], output[37];
	uint64_t handle, size;
	uint32_t received;
	size_t frame_size = 0;

	assert(provider);
	provider_init(provider, &fake);
	assert(!auxfs_catalog_add(&provider->catalog, "tampered", 8,
		AUXFS_FILE_CHUNKED, plain_size, cipher_size));
	file = &provider->catalog.files[0];
	file->has_cek = 1;
	memcpy(file->cek, v_wrap_0_cek, sizeof(file->cek));
	memcpy(file->artifact_id, v_wrap_0_artifact_id,
		sizeof(file->artifact_id));
	for (size_t index = 0; index < sizeof(plain); index++)
		plain[index] = (uint8_t)(index + 1);
	seal_test_chunk(cipher, plain, sizeof(plain), file->cek,
		file->artifact_id, plain_size, 0);
	cipher[0] ^= 0x80;
	put64(response, 0x44);
	put64(response + 8, cipher_size);
	put32(response + 16, AUX_PROVIDER_FILE_REGULAR);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1, response, sizeof(response));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 2, cipher, cipher_size);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_CLOSE_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 3, NULL, 0);
	fake.input = frames;
	fake.input_size = frame_size;
	assert(!auxfs_provider_open(provider, "tampered", 8, &handle, &size));
	assert(auxfs_provider_read_file(provider, file, handle, 0, output,
		sizeof(output), &received) == -EBADMSG);
	assert(provider->started == 1 && !file->chunk_cache[0].data);
	assert(!auxfs_provider_close(provider, handle));
	provider_cleanup(provider, &fake);
	free(provider);
}

static void test_chunk_transport_error(void)
{
	const uint64_t plain_size = 37;
	const uint32_t cipher_size = plain_size + AUX_INSTALL_TAG_SIZE;
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	struct auxfs_file *file;
	uint8_t plain[37], cipher[cipher_size];
	uint8_t frames[2 * AUX_PROVIDER_HEADER_SIZE + 20 + cipher_size];
	uint8_t response[20], output[37];
	uint64_t handle, size;
	uint32_t received;
	size_t frame_size = 0;

	assert(provider);
	provider_init(provider, &fake);
	assert(!auxfs_catalog_add(&provider->catalog, "short", 5,
		AUXFS_FILE_CHUNKED, plain_size, cipher_size));
	file = &provider->catalog.files[0];
	file->has_cek = 1;
	memcpy(file->cek, v_wrap_0_cek, sizeof(file->cek));
	memcpy(file->artifact_id, v_wrap_0_artifact_id,
		sizeof(file->artifact_id));
	for (size_t index = 0; index < sizeof(plain); index++)
		plain[index] = (uint8_t)(index + 1);
	seal_test_chunk(cipher, plain, sizeof(plain), file->cek,
		file->artifact_id, plain_size, 0);
	put64(response, 0x45);
	put64(response + 8, cipher_size);
	put32(response + 16, AUX_PROVIDER_FILE_REGULAR);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1, response, sizeof(response));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 2, cipher, cipher_size - 1);
	fake.input = frames;
	fake.input_size = frame_size;
	assert(!auxfs_provider_open(provider, "short", 5, &handle, &size));
	assert(auxfs_provider_read_file(provider, file, handle, 0, output,
		sizeof(output), &received) == -EIO);
	assert(provider->started < 0);
	provider_cleanup(provider, &fake);
	free(provider);
}

static void test_provider_read_wipes_staging(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	uint8_t payload[36] = {0};
	uint8_t frame[AUX_PROVIDER_HEADER_SIZE + sizeof(payload)];
	uint8_t output[37];
	uint32_t received;

	assert(provider);
	provider_init(provider, &fake);
	append_frame(frame, 0, AUX_PROVIDER_READ_REPLY, AUX_PROVIDER_FLAG_REPLY,
		1, payload, sizeof(payload));
	fake.input = frame;
	fake.input_size = sizeof(frame);
	wipe_log_reset();
	assert(auxfs_provider_read(provider, 1, 0, output, sizeof(output),
		&received) < 0);
	assert(provider->started < 0);
	assert(wipe_log_has(sizeof(output)) &&
		wipe_log_has(AUX_PROVIDER_DEFAULT_MAX_FRAME));
	provider_cleanup(provider, &fake);
	free(provider);
}

static void test_duplicate_handle(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	struct auxfs_file *file;
	uint8_t frames[4 * (AUX_PROVIDER_HEADER_SIZE + 20)];
	uint8_t response[20];
	uint64_t handle, size;
	size_t frame_size = 0;

	assert(provider);
	provider_init(provider, &fake);
	assert(!auxfs_catalog_add(&provider->catalog, "one", 3,
		AUXFS_FILE_PLAIN, 0, 0));
	file = &provider->catalog.files[0];
	put64(response, 7);
	put64(response + 8, 0);
	put32(response + 16, AUX_PROVIDER_FILE_REGULAR);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1, response, sizeof(response));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 2, response, sizeof(response));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_CLOSE_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 3, NULL, 0);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_CLOSE_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 4, NULL, 0);
	fake.input = frames;
	fake.input_size = frame_size;
	assert(!auxfs_provider_open(provider, "one", 3, &handle, &size));
	assert(auxfs_provider_open(provider, "one", 3, &handle, &size) == -EPROTO);
	assert(provider->started == 1 && file->open_count == 1 &&
		provider->open_handles[0].active);
	assert(!auxfs_provider_close(provider, 7));
	provider_cleanup(provider, &fake);
	free(provider);
}

static void test_hashtree_authentication_error(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	struct auxfs_file *file;
	struct aux_install_hashtree_ref ref = {
		.leaf_size = AUX_INSTALL_HASHTREE_LEAF_SIZE,
	};
	uint8_t data[37], tree[sizeof(v_one_leaf_tree)];
	uint8_t frame[AUX_PROVIDER_HEADER_SIZE + sizeof(data)];
	uint8_t output[sizeof(data)];
	uint32_t received;

	assert(provider);
	provider_init(provider, &fake);
	assert(!auxfs_catalog_add(&provider->catalog, "tree", 4,
		AUXFS_FILE_PLAIN, sizeof(data), sizeof(data)));
	file = &provider->catalog.files[0];
	memcpy(ref.root, v_one_leaf_root, sizeof(ref.root));
	file->manifest_artifact.hashtree.leaf_size = ref.leaf_size;
	memcpy(file->manifest_artifact.hashtree.root, ref.root,
		sizeof(ref.root));
	memcpy(tree, v_one_leaf_tree, sizeof(tree));
	file->hashtree_data = malloc(sizeof(tree));
	assert(file->hashtree_data);
	memcpy(file->hashtree_data, tree, sizeof(tree));
	file->hashtree_size = sizeof(tree);
	assert(aux_install_hashtree_open(file->hashtree_data, sizeof(tree),
		sizeof(data), &ref, &file->hashtree) == AUX_INSTALL_OK);
	file->hashtree_ready = 1;
	for (size_t index = 0; index < sizeof(data); index++)
		data[index] = (uint8_t)(index % 251);
	data[0] ^= 1;
	provider->open_handles[0] = (typeof(provider->open_handles[0])){
		.handle = 77,
		.generation = file->generation,
		.file = file,
		.active = 1,
	};
	file->open_count = 1;
	append_frame(frame, 0, AUX_PROVIDER_READ_REPLY, AUX_PROVIDER_FLAG_REPLY,
		1, data, sizeof(data));
	fake.input = frame;
	fake.input_size = sizeof(frame);
	assert(auxfs_provider_read_file(provider, file, 77, 0, output,
		sizeof(output), &received) == -EBADMSG);
	assert(provider->started == 1);
	provider_cleanup(provider, &fake);
	free(provider);
}

static void test_sealed_authentication_error(void)
{
	const size_t plain_size = sizeof(v_seal_2_plain);
	const size_t provider_size = sizeof(v_seal_2_sealed);
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	struct auxfs_file *file;
	uint8_t sealed[sizeof(v_seal_2_sealed)];
	uint8_t frames[5 * AUX_PROVIDER_HEADER_SIZE + 2 * 20 +
		sizeof(sealed)];
	uint8_t response[20], output[sizeof(v_seal_2_plain)];
	uint64_t handle, size;
	uint32_t received;
	size_t frame_size = 0;

	assert(provider);
	provider_init(provider, &fake);
	assert(!auxfs_catalog_add(&provider->catalog, "sealed", 6,
		AUXFS_FILE_SEALED, plain_size, provider_size));
	file = &provider->catalog.files[0];
	file->manifest_ready = 1;
	provider->has_stage2_key = 1;
	memcpy(provider->stage2_key, v_stage_key, sizeof(provider->stage2_key));
	memcpy(file->artifact_id, v_seal_2_artifact_id,
		sizeof(file->artifact_id));
	memcpy(sealed, v_seal_2_sealed, sizeof(sealed));
	sealed[sizeof(sealed) - 1] ^= 1;
	put64(response, 0x50);
	put64(response + 8, provider_size);
	put32(response + 16, AUX_PROVIDER_FILE_REGULAR);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1, response, sizeof(response));
	put64(response, 0x51);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 2, response, sizeof(response));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 3, sealed, sizeof(sealed));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_CLOSE_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 4, NULL, 0);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_CLOSE_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 5, NULL, 0);
	fake.input = frames;
	fake.input_size = frame_size;
	assert(!auxfs_provider_open(provider, "sealed", 6, &handle, &size));
	assert(auxfs_provider_read_file(provider, file, handle, 0, output,
		plain_size, &received) == -EBADMSG);
	assert(provider->started == 1 && file->sealed_plain == NULL &&
		provider->open_handles[0].active && !provider->open_handles[1].active);
	assert(!auxfs_provider_close(provider, handle));
	provider_cleanup(provider, &fake);
	free(provider);
}

static void test_sealed_size_mismatch(void)
{
	const size_t plain_size = sizeof(v_seal_2_plain);
	const size_t provider_size = sizeof(v_seal_2_sealed);
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	struct auxfs_file *file;
	uint8_t frames[4 * (AUX_PROVIDER_HEADER_SIZE + 20)];
	uint8_t response[20], output[sizeof(v_seal_2_plain)];
	uint64_t handle, size;
	uint32_t received;
	size_t frame_size = 0;

	assert(provider);
	provider_init(provider, &fake);
	assert(!auxfs_catalog_add(&provider->catalog, "sealed", 6,
		AUXFS_FILE_SEALED, plain_size, provider_size));
	file = &provider->catalog.files[0];
	file->manifest_ready = 1;
	provider->has_stage2_key = 1;
	memcpy(provider->stage2_key, v_stage_key, sizeof(provider->stage2_key));
	memcpy(file->artifact_id, v_seal_2_artifact_id,
		sizeof(file->artifact_id));
	put64(response, 0x52);
	put64(response + 8, provider_size);
	put32(response + 16, AUX_PROVIDER_FILE_REGULAR);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1, response, sizeof(response));
	put64(response, 0x53);
	put64(response + 8, provider_size + 1);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 2, response, sizeof(response));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_CLOSE_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 3, NULL, 0);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_CLOSE_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 4, NULL, 0);
	fake.input = frames;
	fake.input_size = frame_size;
	assert(!auxfs_provider_open(provider, "sealed", 6, &handle, &size));
	assert(auxfs_provider_read_file(provider, file, handle, 0, output,
		plain_size, &received) == -EIO);
	assert(provider->started == 1);
	assert(file->sealed_plain == NULL);
	assert(provider->open_handles[0].active);
	assert(!provider->open_handles[1].active);
	assert(fake.request_count == 3);
	assert(!auxfs_provider_close(provider, handle));
	provider_cleanup(provider, &fake);
	free(provider);
}

static int run_hashtree_prepare_error(int bad_header)
{
	static const uint8_t tree_name[] = "tree.hashtree";
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	struct auxfs_file *file, *tree_file;
	uint8_t tree_data[sizeof(v_one_leaf_tree)];
	uint8_t frames[3 * AUX_PROVIDER_HEADER_SIZE + 20 + sizeof(tree_data)];
	uint8_t response[20], output;
	uint32_t received;
	uint32_t frame_size = 0;

	assert(provider);
	provider_init(provider, &fake);
	assert(!auxfs_catalog_add(&provider->catalog, "tree", 4,
		AUXFS_FILE_PLAIN, 37, 37));
	assert(!auxfs_catalog_add(&provider->catalog, (const char *)tree_name,
		sizeof(tree_name) - 1, AUXFS_FILE_PLAIN, sizeof(tree_data),
		sizeof(tree_data)));
	file = &provider->catalog.files[0];
	tree_file = &provider->catalog.files[1];
	file->manifest_ready = 1;
	tree_file->manifest_ready = 1;
	tree_file->manifest_artifact.role = AUX_INSTALL_ROLE_HASH_TREE;
	file->manifest_artifact.hashtree.name.data = tree_name;
	file->manifest_artifact.hashtree.name.size = sizeof(tree_name) - 1;
	file->manifest_artifact.hashtree.leaf_size =
		AUX_INSTALL_HASHTREE_LEAF_SIZE;
	memcpy(file->manifest_artifact.hashtree.root, v_one_leaf_root,
		sizeof(file->manifest_artifact.hashtree.root));
	if (!bad_header)
		file->manifest_artifact.hashtree.root[0] ^= 1;
	memcpy(tree_data, v_one_leaf_tree, sizeof(tree_data));
	if (bad_header)
		tree_data[0] ^= 1;
	bind_test_handle(provider, file, 0x70);
	put64(response, 0x71);
	put64(response + 8, sizeof(tree_data));
	put32(response + 16, AUX_PROVIDER_FILE_REGULAR);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1, response, sizeof(response));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 2, tree_data, sizeof(tree_data));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_CLOSE_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 3, NULL, 0);
	fake.input = frames;
	fake.input_size = frame_size;
	assert(auxfs_provider_read_file(provider, file, 0x70, 0, &output, 1,
		&received) == -EBADMSG);
	assert(provider->started == 1 && !file->hashtree_ready &&
		provider->open_handles[0].active &&
		!provider->open_handles[1].active && !tree_file->hashtree_data);
	provider_cleanup(provider, &fake);
	free(provider);
	return 0;
}

static void test_hashtree_root_error(void)
{
	assert(!run_hashtree_prepare_error(0));
}

static void test_hashtree_header_error(void)
{
	assert(!run_hashtree_prepare_error(1));
}

static void test_handle_identity_errors(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct auxfs_file *first, *second;
	uint8_t output;
	uint32_t received;

	assert(provider);
	provider_init(provider, &(struct fake_transport){0});
	assert(!auxfs_catalog_add(&provider->catalog, "first", 5,
		AUXFS_FILE_PLAIN, 0, 0));
	assert(!auxfs_catalog_add(&provider->catalog, "second", 6,
		AUXFS_FILE_PLAIN, 0, 0));
	first = &provider->catalog.files[0];
	second = &provider->catalog.files[1];
	assert(auxfs_provider_read_file(provider, first, 0xdead, 0, &output, 1,
		&received) == -EBADF && provider->started == 1);
	bind_test_handle(provider, first, 0x72);
	assert(auxfs_provider_read_file(provider, second, 0x72, 0, &output, 1,
		&received) == -EBADF && provider->started == 1);
	provider->open_handles[1] = (typeof(provider->open_handles[0])){
		.handle = 0x73,
		.generation = first->generation,
		.file = first,
		.active = 1,
	};
	first->open_count++;
	first->generation++;
	assert(auxfs_provider_read_file(provider, first, 0x73, 0, &output, 1,
		&received) == -EBADF && provider->started == 1);
	provider_cleanup(provider, NULL);
	free(provider);
}

static void test_hashtree_role_uses_verified_data(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	struct auxfs_file *parent, *tree_file;
	static const uint8_t tree_name[] = "tree.hashtree";
	uint8_t good_tree[sizeof(v_one_leaf_tree)];
	uint8_t forged_tree[sizeof(good_tree)];
	uint8_t frames[4 * AUX_PROVIDER_HEADER_SIZE + 20 +
		2 * sizeof(good_tree)];
	uint8_t response[20], output[sizeof(good_tree)];
	uint32_t received;
	uint32_t frame_size = 0;

	assert(provider);
	provider_init(provider, &fake);
	assert(!auxfs_catalog_add(&provider->catalog, "parent", 6,
		AUXFS_FILE_PLAIN, 37, 37));
	assert(!auxfs_catalog_add(&provider->catalog, (const char *)tree_name,
		sizeof(tree_name) - 1, AUXFS_FILE_PLAIN, sizeof(good_tree),
		sizeof(good_tree)));
	parent = &provider->catalog.files[0];
	tree_file = &provider->catalog.files[1];
	parent->manifest_ready = 1;
	tree_file->manifest_ready = 1;
	tree_file->manifest_artifact.role = AUX_INSTALL_ROLE_HASH_TREE;
	parent->manifest_artifact.hashtree.name.data = tree_name;
	parent->manifest_artifact.hashtree.name.size = sizeof(tree_name) - 1;
	parent->manifest_artifact.hashtree.leaf_size =
		AUX_INSTALL_HASHTREE_LEAF_SIZE;
	memcpy(parent->manifest_artifact.hashtree.root, v_one_leaf_root,
		sizeof(parent->manifest_artifact.hashtree.root));
	memcpy(good_tree, v_one_leaf_tree, sizeof(good_tree));
	memcpy(forged_tree, good_tree, sizeof(forged_tree));
	forged_tree[sizeof(forged_tree) - 1] ^= 1;
	vector_hash(good_tree, sizeof(good_tree), tree_file->cipher_sha256);
	tree_file->open_count = 1;
	provider->open_handles[0] = (typeof(provider->open_handles[0])){
		.handle = 0x60,
		.generation = tree_file->generation,
		.file = tree_file,
		.active = 1,
	};
	put64(response, 0x61);
	put64(response + 8, sizeof(good_tree));
	put32(response + 16, AUX_PROVIDER_FILE_REGULAR);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1, response, sizeof(response));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 2, good_tree, sizeof(good_tree));
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_CLOSE_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 3, NULL, 0);
	frame_size = append_frame(frames, frame_size, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 4, forged_tree, sizeof(forged_tree));
	fake.input = frames;
	fake.input_size = frame_size;
	assert(auxfs_provider_read_file(provider, tree_file, 0x60, 0, output,
		sizeof(output), &received) == 0);
	assert(parent->hashtree_ready && parent->hashtree_data &&
		parent->hashtree_size == sizeof(good_tree));
	assert(received == sizeof(output) && !memcmp(output, good_tree,
		sizeof(output)) && fake.request_count == 3 &&
		fake.input_offset == 3 * AUX_PROVIDER_HEADER_SIZE + 20 + sizeof(good_tree));
	assert(provider->started == 1);
	provider_cleanup(provider, &fake);
	free(provider);
}

static void test_full_chunk_ciphertext(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	uint8_t *payload = malloc(AUXFS_READ_LIMIT + AUX_INSTALL_TAG_SIZE);
	uint8_t *frames = malloc(AUXFS_READ_LIMIT + AUX_INSTALL_TAG_SIZE +
		2 * AUX_PROVIDER_HEADER_SIZE);
	uint32_t received = 0;
	size_t offset;

	assert(provider && payload && frames);
	for (size_t index = 0; index < AUXFS_READ_LIMIT + AUX_INSTALL_TAG_SIZE;
		index++)
		payload[index] = (uint8_t)index;
	offset = append_frame(frames, 0, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY | AUX_PROVIDER_FLAG_MORE, 1, payload,
		AUXFS_READ_LIMIT);
	offset = append_frame(frames, offset, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1,
		payload + AUXFS_READ_LIMIT, AUX_INSTALL_TAG_SIZE);
	fake.input = frames;
	fake.input_size = offset;
	provider_init(provider, &fake);
	assert(auxfs_provider_read(provider, 1, 0, payload,
		AUXFS_READ_LIMIT + AUX_INSTALL_TAG_SIZE, &received) == 0);
	assert(received == AUXFS_READ_LIMIT + AUX_INSTALL_TAG_SIZE);
	assert(!memcmp(payload, frames + AUX_PROVIDER_HEADER_SIZE,
		AUXFS_READ_LIMIT));
	provider_cleanup(provider, &fake);
	free(provider);
	free(frames);
	free(payload);
}

static void test_deadline_and_fragment_limit(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	uint8_t *frames = malloc(4097 * (AUX_PROVIDER_HEADER_SIZE + 1));
	uint8_t value = 0x5a;
	uint8_t *output = malloc(4097);
	uint32_t received;
	size_t offset = 0;

	assert(provider && frames && output);
	for (size_t index = 0; index < 4096; index++)
		offset = append_frame(frames, offset, AUX_PROVIDER_READ_REPLY,
			AUX_PROVIDER_FLAG_REPLY | AUX_PROVIDER_FLAG_MORE, 1, &value, 1);
	offset = append_frame(frames, offset, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1, &value, 1);
	fake.input = frames;
	fake.input_size = offset;
	provider_init(provider, &fake);
	assert(auxfs_provider_read(provider, 1, 0, output, sizeof(output),
		&received) < 0);
	assert(!fake.deadline_changed);
	provider_cleanup(provider, &fake);
	free(provider);
	free(frames);
	free(output);
}

static void test_short_final_and_partial_error(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	uint8_t frames[2 * (AUX_PROVIDER_HEADER_SIZE + 4)];
	uint8_t output[4] = {0x7f, 0x7f, 0x7f, 0x7f};
	uint8_t short_data[3] = {1, 2, 3};
	uint8_t error[4];
	uint32_t received;
	size_t offset;

	offset = append_frame(frames, 0, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY, 1, short_data, sizeof(short_data));
	fake.input = frames;
	fake.input_size = offset;
	provider_init(provider, &fake);
	assert(auxfs_provider_read(provider, 1, 0, output, sizeof(output),
		&received) < 0);
	assert(output[0] == 0x7f && output[1] == 0x7f &&
		output[2] == 0x7f && output[3] == 0x7f);
	provider_cleanup(provider, &fake);

	put32(error, AUX_PROVIDER_E_RANGE);
	offset = append_frame(frames, 0, AUX_PROVIDER_READ_REPLY,
		AUX_PROVIDER_FLAG_REPLY | AUX_PROVIDER_FLAG_MORE, 1, short_data, 2);
	offset = append_frame(frames, offset, AUX_PROVIDER_ERROR,
		AUX_PROVIDER_FLAG_REPLY, 1, error, sizeof(error));
	fake = (struct fake_transport){.input = frames, .input_size = offset};
	memset(output, 0x7f, sizeof(output));
	provider_init(provider, &fake);
	assert(auxfs_provider_read(provider, 1, 0, output, sizeof(output),
		&received) == -EINVAL);
	assert(provider->started == 1 && output[0] == 0x7f && output[1] == 0x7f);
	provider_cleanup(provider, &fake);

	for (unsigned int index = 0; index < 2; index++) {
		uint32_t fatal_error = index ? AUX_PROVIDER_E_IO : AUX_PROVIDER_E_EOF;
		put32(error, fatal_error);
		offset = append_frame(frames, 0, AUX_PROVIDER_READ_REPLY,
			AUX_PROVIDER_FLAG_REPLY | AUX_PROVIDER_FLAG_MORE, 1, short_data, 2);
		offset = append_frame(frames, offset, AUX_PROVIDER_ERROR,
			AUX_PROVIDER_FLAG_REPLY, 1, error, sizeof(error));
		fake = (struct fake_transport){.input = frames, .input_size = offset};
		memset(output, 0x7f, sizeof(output));
		provider_init(provider, &fake);
		assert(auxfs_provider_read(provider, 1, 0, output, sizeof(output),
			&received) == -EIO);
		assert(provider->started < 0 && output[0] == 0x7f && output[1] == 0x7f);
		provider_cleanup(provider, &fake);
	}
	free(provider);
}

static void test_empty_eof(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	uint8_t frame[AUX_PROVIDER_HEADER_SIZE];
	uint8_t output;
	uint32_t received;

	append_frame(frame, 0, AUX_PROVIDER_READ_REPLY, AUX_PROVIDER_FLAG_REPLY,
		1, NULL, 0);
	fake.input = frame;
	fake.input_size = sizeof(frame);
	assert(provider);
	provider_init(provider, &fake);
	assert(auxfs_provider_read(provider, 1, 4096, &output, 0, &received) == 0);
	assert(received == 0 && fake.input_offset == sizeof(frame));
	provider_cleanup(provider, &fake);
	free(provider);
}

static void test_request_id_wrap(void)
{
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	struct fake_transport fake = {0};
	uint8_t frame[AUX_PROVIDER_HEADER_SIZE + 20];
	uint8_t response[20] = {0};
	uint64_t handle, size;
	size_t frame_size;

	put64(response, 7);
	put64(response + 8, 0);
	put32(response + 16, AUX_PROVIDER_FILE_REGULAR);
	frame_size = append_frame(frame, 0, AUX_PROVIDER_OPEN_REPLY,
		AUX_PROVIDER_FLAG_REPLY, UINT32_MAX, response, sizeof(response));
	fake.input = frame;
	fake.input_size = frame_size;
	assert(provider);
	provider_init(provider, &fake);
	provider->next_request = UINT32_MAX;
	assert(auxfs_provider_open(provider, "x", 1, &handle, &size) == 0);
	assert(fake.request_id == UINT32_MAX);
	assert(auxfs_provider_open(provider, "x", 1, &handle, &size) < 0);
	assert(fake.request_count == 1);
	assert(provider->started < 0);
	provider_cleanup(provider, &fake);
	free(provider);
}

static void test_read_past_eof(void)
{
	struct auxfs_file file = {
		.kind = AUXFS_FILE_PLAIN,
		.plain_size = 4,
		.provider_size = 4,
		.generation = 1,
	};
	struct auxfs_provider *provider = calloc(1, sizeof(*provider));
	uint8_t output = 0;
	uint32_t received = UINT32_MAX;

	assert(provider);
	provider->started = 1;
	provider->open_handles[0] = (typeof(provider->open_handles[0])){
		.handle = 1,
		.generation = file.generation,
		.file = &file,
		.active = 1,
	};
	assert(auxfs_provider_read_file(provider, &file, 1, 5, &output, 1,
		&received) == 0);
	assert(received == 0);
	free(provider);
}

int main(void)
{
	test_full_chunk_ciphertext();
	test_deadline_and_fragment_limit();
	test_short_final_and_partial_error();
	test_empty_eof();
	test_request_id_wrap();
	test_read_past_eof();
	test_manifest_defers_artifact_reads();
	test_four_gib_manifest_defers_artifact_reads();
	test_chunk_cache();
	test_chunk_authentication_error();
	test_chunk_transport_error();
	test_duplicate_handle();
	test_hashtree_authentication_error();
	test_provider_read_wipes_staging();
	test_sealed_authentication_error();
	test_sealed_size_mismatch();
	test_hashtree_root_error();
	test_hashtree_header_error();
	test_handle_identity_errors();
	test_hashtree_role_uses_verified_data();
	puts("auxfs provider: 20 regression groups passed");
	return 0;
}
